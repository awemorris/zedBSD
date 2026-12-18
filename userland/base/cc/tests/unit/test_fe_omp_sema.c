/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the data-sharing decisions (bindings), the clause
 * restrictions, and the references of each construct ([OMP52] 5.1, 5.3,
 * 5.4.1 to 5.4.5, 5.5.5, 5.5.8, 17.2).
 *
 * Each source is opened with fe_test_open (FE_TEST_NO_CODEGEN unless
 * stated) and openmp is set in both pp_options and options before the first
 * token is read; a C99 or later case sets the standard and initializes the
 * lexer again. Each rule has an accepted example and an erroneous one with
 * one error of its own.
 *
 * Each case has its expected values derived from the specification or by
 * hand (never from the compiler's output):
 * 1. A _Thread_local variable read inside parallel is accepted; private(t)
 *    and shared(t) are errors (threadprivate).
 * 2. Variables declared inside the construct (automatic and static) get no
 *    binding.
 * 3. The loop variable in private and lastprivate is accepted, and shared
 *    on parallel for (the parallel leaf); firstprivate and reduction of it
 *    are errors.
 * 4. firstprivate of a const int is accepted; private, lastprivate and
 *    reduction of it and private of a const array are errors.
 * 5. private of an incomplete array: error.
 * 6. private of a variable length array (C99): the not supported error.
 * 7. Reduction types: + on double, & on unsigned, max on double, && on
 *    _Bool accepted; & on double, max on a complex, + on a pointer and a
 *    struct, and an array (not supported) are errors.
 * 8. firstprivate with lastprivate of the same variable is accepted;
 *    private(x) shared(x), private(x, x) and parallel for shared(x)
 *    firstprivate(x) give one error each.
 * 9. Worksharing firstprivate of a variable shared in the enclosing
 *    parallel, and an orphaned one, are accepted; of a private one, and
 *    single firstprivate of a variable declared in the parallel, are
 *    errors.
 * 10. The same for lastprivate.
 * 11. Worksharing reduction of an implicitly shared variable is accepted;
 *     of a private one "must be shared in the enclosing parallel region".
 * 12. parallel for lastprivate(c): no error from the worksharing rule (c is
 *     shared on the parallel leaf).
 * 13. parallel private(a) firstprivate(b) shared(c) reduction(+:d):
 *     bindings PRIVATE, FIRSTPRIVATE, SHARED, REDUCTION (ADD), not
 *     implicit.
 * 14. for firstprivate(x) lastprivate(x) over i: FIRSTLASTPRIVATE for x and
 *     PRIVATE for i (implicit, original the outer i).
 * 15. default(firstprivate) and a use of y: FIRSTPRIVATE, implicit,
 *     original the outer y.
 * 16. After an error in a construct the next statements are parsed as
 *     usual.
 * R1. refs of parallel { a = b; }: a, b.
 * R2. parallel private(a) { a = b; }: b.
 * R3. parallel firstprivate(a) { a++; }: a (the original).
 * R4. A variable declared inside: not in refs.
 * R5. File scope and static variables: not in refs.
 * R6. parallel around for schedule(dynamic, ch): parallel ch, n; for none.
 * R7. parallel around for lastprivate(x) private(y): parallel x, n; for x.
 * R8. Outer parallel private(s), inner parallel reduction(+:s): inner refs
 *     the outer shadow, outer refs none.
 * R9. Outer default(private), inner parallel for lastprivate(x)
 *     schedule(dynamic, ch): the inner outer leaf refs the deferred shadows
 *     of x and ch, the inner leaf x, the outer parallel none.
 * R10. parallel sections over a and b: both leaves a, b.
 * R11. flush(a) inside parallel: a.
 * R12. Inner parallel if(a) num_threads(b): the outer refs a, b; the inner
 *      none.
 * R13. A parameter used inside parallel: the parameter.
 * R14. critical { a = 1; }: a; atomic a++: none.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"
#include "fe/fe_omp.h"
#include "tests/unit/fe_testlib.h"


/*
 * The head of f.  The locals i, a, b, c, d, e, x, y and s are ints (the
 * items of the first declaration, in that order); k and ka are const; v is
 * a variable length array; dbl, ui, bl, cx, ptr, st and ar are the types
 * the reduction cases name.
 */
#define PRELUDE "_Thread_local int t;\nextern int arr[];\nvoid g(void);\nvoid f(int n)\n{\nint i, a, b, c, d, e, x, y, s;\nconst int k = 1;\nconst int ka[2] = {1, 2};\nint v[n];\ndouble dbl;\nunsigned ui;\n_Bool bl;\n_Complex double cx;\nint *ptr;\nstruct S { int m; } st;\nint ar[4];\n"

/* The end of f. */
#define POSTLUDE "\n}\n"

/* The loop every case that needs one uses. */
#define LOOP "\nfor (i = 0; i < 8; i++) g();"

/* The source of the case under construction; a longer one is a failure of the test itself. */
static char source_text[8192];

/*
 * One translation unit of a case, parsed, with the body of f.
 */
struct sema_case {
	struct fe_test_unit unit;
	const struct fe_stmt *body;
};

/*
 * Builds "prelude body POSTLUDE" as C17 with openmp on in both option
 * structures before the first token is read, and parses it.  Returns 0, or
 * -1 when the unit or the body is missing.
 */
static int
open_with(
	struct sema_case *scase,
	const char *prelude,
	const char *body)
{
	size_t length;
	int status;

	/* The text must fit the buffer. */
	length = strlen(prelude) + strlen(body) + strlen(POSTLUDE) + 1;
	CHECK(length < sizeof(source_text));
	if (length >= sizeof(source_text))
		return -1;

	strcpy(source_text, prelude);
	strcat(source_text, body);
	strcat(source_text, POSTLUDE);

	status = fe_test_open(&scase->unit, "x86_64", source_text, FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	/* The preprocessor reads its options when it scans, so they are set before the first token. */
	scase->unit.options.standard = FE_STD_C17;
	scase->unit.pp_options.standard = PP_STD_C17;
	scase->unit.pp_options.openmp = 1;
	scase->unit.options.openmp = 1;
	fe_lexer_init(&scase->unit.ctx.lexer, scase->unit.pp, &scase->unit.ctx.arena, scase->unit.target, &scase->unit.options, &scase->unit.diag);

	fe_test_parse(&scase->unit);
	scase->body = fe_test_function_body(&scase->unit, "f");
	CHECK(scase->body != NULL);
	if (scase->body == NULL) {
		fe_test_close(&scase->unit);
		return -1;
	}

	/* Succeeded: the tree of f is ready. */
	return 0;
}

/*
 * Builds "PRELUDE body POSTLUDE" and parses it (see open_with).
 */
static int
open_case(
	struct sema_case *scase,
	const char *body)
{
	return open_with(scase, PRELUDE, body);
}

/*
 * Parses a case and checks the number of errors and, when text is given,
 * that the diagnostics contain it.
 */
static void
expect(
	const char *body,
	unsigned errors,
	const char *text)
{
	struct sema_case scase;
	int status;

	status = open_case(&scase, body);
	if (status != 0)
		return;

	CHECK_U64(fe_test_error_count(&scase.unit), errors);
	if (text != NULL)
		CHECK(fe_test_diag_contains(&scase.unit, text) != 0);

	fe_test_close(&scase.unit);
}

/*
 * Returns the construct of the number-th FE_S_OMP among the items of the
 * body of f, or NULL.
 */
static struct fe_omp *
nth_omp(
	const struct fe_stmt *body,
	unsigned number)
{
	unsigned index;

	/* Counts the construct items. */
	for (index = 0; index < body->item_count; index++) {
		if (body->items[index]->kind != FE_S_OMP)
			continue;

		if (number == 0)
			return body->items[index]->omp;

		number--;
	}

	return NULL;
}

/*
 * Returns the symbol of the index-th declarator of the first declaration of
 * the body of f (i, a, b, c, d, e, x, y, s), or NULL.
 */
static struct fe_symbol *
local_symbol(
	const struct fe_stmt *body,
	unsigned index)
{
	const struct fe_stmt *decl;

	/* The first item declares the locals. */
	if (body->item_count == 0)
		return NULL;

	decl = body->items[0];
	if (decl->kind != FE_S_DECL || index >= decl->decl_count)
		return NULL;

	return decl->decls[index].symbol;
}

/*
 * Returns the symbol an identifier expression names, through the
 * conversions sema inserts, or NULL.
 */
static struct fe_symbol *
ident_symbol(
	const struct fe_expr *expr)
{
	/* Looks through the implicit conversions. */
	while (expr != NULL && expr->kind == FE_E_CONVERT)
		expr = expr->left;

	if (expr == NULL || expr->kind != FE_E_IDENT)
		return NULL;

	return expr->symbol;
}

/*
 * Returns the symbol the init "name = value" of a for statement assigns, or
 * NULL.
 */
static struct fe_symbol *
for_init_symbol(
	const struct fe_stmt *stmt)
{
	/* Only a for statement with an expression init. */
	if (stmt == NULL || stmt->kind != FE_S_FOR || stmt->expr == NULL || stmt->expr->kind != FE_E_ASSIGN)
		return NULL;

	return ident_symbol(stmt->expr->left);
}

/*
 * Checks one binding of a leaf: its attribute, the variable, whether it has
 * a copy, whether it is implicit and the reduction operator.
 */
static void
check_binding(
	const struct fe_omp *leaf,
	unsigned index,
	enum fe_omp_ds ds,
	const struct fe_symbol *original,
	int has_shadow,
	int implicit,
	int red_op)
{
	/* The binding must exist. */
	CHECK(index < leaf->binding_count);
	if (index >= leaf->binding_count)
		return;

	CHECK_U64(leaf->bindings[index].ds, ds);
	CHECK(leaf->bindings[index].original == original);
	CHECK_U64(leaf->bindings[index].shadow != NULL, has_shadow);
	CHECK_U64(leaf->bindings[index].implicit, implicit);
	CHECK_I64(leaf->bindings[index].red_op, red_op);
}

/*
 * The cases 1 and 2: threadprivate variables, and variables declared inside
 * the construct.
 */
static void
test_predetermined(void)
{
	struct sema_case scase;
	struct fe_omp *omp;
	int status;

	/* Expected from [OMP52] 5.1.1 (a threadprivate variable is predetermined): reading one is fine. */
	expect("#pragma omp parallel\n{ t = 1; }", 0, NULL);

	/* Expected from [OMP52] 5.4.2 to 5.5.8 (a threadprivate variable cannot be in a data-sharing clause): one error each, naming the clause. */
	expect("#pragma omp parallel private(t)\n{ g(); }", 1, "'t' is threadprivate and cannot appear in a 'private' clause");
	expect("#pragma omp parallel shared(t)\n{ g(); }", 1, "'t' is threadprivate and cannot appear in a 'shared' clause");
	expect("#pragma omp parallel firstprivate(t)\n{ g(); }", 1, "'t' is threadprivate and cannot appear in a 'firstprivate' clause");
	expect("#pragma omp for lastprivate(t)" LOOP, 1, "'t' is threadprivate and cannot appear in a 'lastprivate' clause");
	expect("#pragma omp parallel reduction(+:t)\n{ g(); }", 1, "'t' is threadprivate and cannot appear in a 'reduction' clause");

	/* Expected from [OMP52] 5.1.1 (variables declared in the construct are private if automatic, shared if static): neither is named by a clause, so the construct decides nothing. */
	status = open_case(&scase, "#pragma omp parallel\n{ int yy; static int ss; yy = ss; }");
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL) {
			CHECK_U64(omp->binding_count, 0);
			CHECK_U64(omp->own.count, 0);
		}

		fe_test_close(&scase.unit);
	}
}

/*
 * The case 3: the iteration variable.
 */
static void
test_loop_variable(void)
{
	/* Expected from [OMP52] 5.1.1 (the iteration variable is private; only private and lastprivate may name it): these are accepted. */
	expect("#pragma omp for private(i)" LOOP, 0, NULL);
	expect("#pragma omp for lastprivate(i)" LOOP, 0, NULL);
	expect("#pragma omp parallel for private(i)" LOOP, 0, NULL);
	expect("#pragma omp parallel for lastprivate(i)" LOOP, 0, NULL);

	/* Expected from [OMP52] 17.2 (shared goes to the parallel construct, which has no iteration variable): accepted. */
	expect("#pragma omp parallel for shared(i)" LOOP, 0, NULL);

	/* Expected from [OMP52] 5.1.1: firstprivate and reduction of the iteration variable are errors. */
	expect("#pragma omp for firstprivate(i)" LOOP, 1, "the loop iteration variable 'i' cannot appear in a 'firstprivate' clause");
	expect("#pragma omp for reduction(+:i)" LOOP, 1, "the loop iteration variable 'i' cannot appear in a 'reduction' clause");
	expect("#pragma omp parallel for firstprivate(i)" LOOP, 1, "the loop iteration variable 'i' cannot appear in a 'firstprivate' clause");

	/* Expected from [OMP52] 5.1.1: another variable in the clause is fine. */
	expect("#pragma omp for firstprivate(x)" LOOP, 0, NULL);
}

/*
 * The cases 4, 5 and 6: const, incomplete and variably modified types.
 */
static void
test_types(void)
{
	/* Expected from [OMP52] 5.3 (a const variable cannot be in a copy clause; firstprivate may name it, as the copy is initialized, not assigned): accepted. */
	expect("#pragma omp parallel firstprivate(k)\n{ g(); }", 0, NULL);
	expect("#pragma omp parallel firstprivate(ka)\n{ g(); }", 0, NULL);

	/* Expected from [OMP52] 5.3: private, lastprivate and reduction of a const variable, and of an array of const elements, are errors. */
	expect("#pragma omp parallel private(k)\n{ g(); }", 1, "'k' has a const-qualified type and cannot appear in a 'private' clause");
	expect("#pragma omp for lastprivate(k)" LOOP, 1, "'k' has a const-qualified type and cannot appear in a 'lastprivate' clause");
	expect("#pragma omp parallel reduction(+:k)\n{ g(); }", 1, "'k' has a const-qualified type and cannot appear in a 'reduction' clause");
	expect("#pragma omp parallel private(ka)\n{ g(); }", 1, "'ka' has a const-qualified type and cannot appear in a 'private' clause");

	/* Expected from [OMP52] 5.3 (the type of a list item cannot be incomplete): an array of unknown length. */
	expect("#pragma omp parallel private(arr)\n{ g(); }", 1, "'arr' has an incomplete type and cannot appear in a 'private' clause");
	expect("#pragma omp parallel firstprivate(arr)\n{ g(); }", 1, "'arr' has an incomplete type and cannot appear in a 'firstprivate' clause");

	/* Expected from the C99 variable length array being outside the supported set: the error says so. */
	expect("#pragma omp parallel private(v)\n{ g(); }", 1, "OpenMP clause 'private' with a variably modified type is not supported");
	expect("#pragma omp parallel firstprivate(v)\n{ g(); }", 1, "OpenMP clause 'firstprivate' with a variably modified type is not supported");
}

/*
 * The case 7: the reduction identifiers and the types they take.
 */
static void
test_reduction_types(void)
{
	/* Expected from [OMP52] 5.5.5 (Table 5.1 and the restrictions): + - * | & && || on arithmetic types, & | ^ on integer types, max and min on real types. */
	expect("#pragma omp parallel reduction(+: dbl)\n{ g(); }", 0, NULL);
	expect("#pragma omp parallel reduction(-: dbl)\n{ g(); }", 0, NULL);
	expect("#pragma omp parallel reduction(*: ui)\n{ g(); }", 0, NULL);
	expect("#pragma omp parallel reduction(&: ui)\n{ g(); }", 0, NULL);
	expect("#pragma omp parallel reduction(|: ui)\n{ g(); }", 0, NULL);
	expect("#pragma omp parallel reduction(^: ui)\n{ g(); }", 0, NULL);
	expect("#pragma omp parallel reduction(max: dbl)\n{ g(); }", 0, NULL);
	expect("#pragma omp parallel reduction(min: ui)\n{ g(); }", 0, NULL);
	expect("#pragma omp parallel reduction(&&: bl)\n{ g(); }", 0, NULL);
	expect("#pragma omp parallel reduction(||: dbl)\n{ g(); }", 0, NULL);

	/* Expected from [C17] 6.2.5p11 (complex types are floating types, so arithmetic) and [OMP52] 5.5.5: + takes a complex type. */
	expect("#pragma omp parallel reduction(+: cx)\n{ g(); }", 0, NULL);

	/* Expected from [OMP52] 5.5.5: & on a floating type, max on a complex type, + on a pointer and on a struct are errors. */
	expect("#pragma omp parallel reduction(&: dbl)\n{ g(); }", 1, "reduction identifier '&' cannot be used with the type of 'dbl'");
	expect("#pragma omp parallel reduction(|: dbl)\n{ g(); }", 1, "reduction identifier '|' cannot be used with the type of 'dbl'");
	expect("#pragma omp parallel reduction(^: dbl)\n{ g(); }", 1, "reduction identifier '^' cannot be used with the type of 'dbl'");
	expect("#pragma omp parallel reduction(max: cx)\n{ g(); }", 1, "reduction identifier 'max' cannot be used with the type of 'cx'");
	expect("#pragma omp parallel reduction(min: cx)\n{ g(); }", 1, "reduction identifier 'min' cannot be used with the type of 'cx'");
	expect("#pragma omp parallel reduction(+: ptr)\n{ g(); }", 1, "reduction identifier '+' cannot be used with the type of 'ptr'");
	expect("#pragma omp parallel reduction(*: ptr)\n{ g(); }", 1, "reduction identifier '*' cannot be used with the type of 'ptr'");
	expect("#pragma omp parallel reduction(-: st)\n{ g(); }", 1, "reduction identifier '-' cannot be used with the type of 'st'");
	expect("#pragma omp parallel reduction(&&: st)\n{ g(); }", 1, "reduction identifier '&&' cannot be used with the type of 'st'");
	expect("#pragma omp parallel reduction(||: ptr)\n{ g(); }", 1, "reduction identifier '||' cannot be used with the type of 'ptr'");
	expect("#pragma omp parallel reduction(+: st)\n{ g(); }", 1, "reduction identifier '+' cannot be used with the type of 'st'");

	/* An array is not supported by the front end. */
	expect("#pragma omp parallel reduction(+: ar)\n{ g(); }", 1, "OpenMP clause 'reduction' with an array is not supported");
}

/*
 * The case 8: a variable in two data-sharing clauses.
 */
static void
test_duplicates(void)
{
	/* Expected from [OMP52] 5.4 (a list item can be in firstprivate and lastprivate together): accepted. */
	expect("#pragma omp for firstprivate(x) lastprivate(x)" LOOP, 0, NULL);
	expect("#pragma omp for lastprivate(x) firstprivate(x)" LOOP, 0, NULL);

	/* Expected from [OMP52] 5.4 (a list item can be in only one other pair of clauses of a directive): one error for each. */
	expect("#pragma omp parallel private(x) shared(x)\n{ g(); }", 1, "'x' appears in more than one data-sharing clause");
	expect("#pragma omp parallel private(x, x)\n{ g(); }", 1, "'x' appears in more than one data-sharing clause");
	expect("#pragma omp parallel for shared(x) firstprivate(x)" LOOP, 1, "'x' appears in more than one data-sharing clause");
	expect("#pragma omp for private(x) firstprivate(x) lastprivate(x)" LOOP, 1, "'x' appears in more than one data-sharing clause");
	expect("#pragma omp for firstprivate(x) lastprivate(x) private(x)" LOOP, 1, "'x' appears in more than one data-sharing clause");
	expect("#pragma omp parallel firstprivate(x) firstprivate(x)\n{ g(); }", 1, "'x' appears in more than one data-sharing clause");

	/* Expected from [OMP52] 5.4: two different variables are two errors, one each. */
	expect("#pragma omp parallel private(x, y) shared(x, y)\n{ g(); }", 2, "'y' appears in more than one data-sharing clause");

	/* Expected from [OMP52] 5.4: a variable in clauses of two different directives is fine. */
	expect("#pragma omp parallel private(x)\n{\n#pragma omp for firstprivate(y)" LOOP "\n}", 0, NULL);
}

/*
 * The cases 9 and 10: worksharing firstprivate and lastprivate.
 */
static void
test_worksharing_copies(void)
{
	/* Expected from [OMP52] 5.4.4 and 5.4.5 (a variable that is private in the parallel region cannot be in a worksharing firstprivate or lastprivate): accepted when it is shared there, or when there is no parallel region. */
	expect("#pragma omp parallel shared(x)\n{\n#pragma omp for firstprivate(x)" LOOP "\n}", 0, NULL);
	expect("#pragma omp parallel\n{\n#pragma omp for firstprivate(x)" LOOP "\n}", 0, NULL);
	expect("#pragma omp for firstprivate(x)" LOOP, 0, NULL);
	expect("#pragma omp parallel shared(x)\n{\n#pragma omp for lastprivate(x)" LOOP "\n}", 0, NULL);
	expect("#pragma omp for lastprivate(x)" LOOP, 0, NULL);
	expect("#pragma omp parallel\n{\n#pragma omp sections lastprivate(x)\n{\n#pragma omp section\nx = 1;\n}\n}", 0, NULL);

	/* A static variable declared in the region is shared, and one with linkage too. */
	expect("#pragma omp parallel\n{\nstatic int sv;\n#pragma omp single firstprivate(sv)\ng();\n}", 0, NULL);
	expect("#pragma omp parallel\n{\nextern int ev;\n#pragma omp single firstprivate(ev)\ng();\n}", 0, NULL);

	/* The nearest parallel region decides: x is private in the outer region but shared in the inner one. */
	expect("#pragma omp parallel private(x)\n{\n#pragma omp parallel shared(x)\n{\n#pragma omp for firstprivate(x)" LOOP "\n}\n}", 0, NULL);

	/* private on a worksharing construct has no such restriction. */
	expect("#pragma omp parallel private(x)\n{\n#pragma omp for private(x)" LOOP "\n}", 0, NULL);

	/* Expected from [OMP52] 5.4.4: a variable private in the region (by private, firstprivate, default(private) or a declaration inside it) is an error. */
	expect("#pragma omp parallel private(x)\n{\n#pragma omp for firstprivate(x)" LOOP "\n}", 1, "'x' is private in the enclosing parallel region and cannot appear in a 'firstprivate' clause");
	expect("#pragma omp parallel firstprivate(x)\n{\n#pragma omp for firstprivate(x)" LOOP "\n}", 1, "'x' is private in the enclosing parallel region and cannot appear in a 'firstprivate' clause");
	expect("#pragma omp parallel default(private)\n{\n#pragma omp single firstprivate(x)\ng();\n}", 1, "'x' is private in the enclosing parallel region and cannot appear in a 'firstprivate' clause");
	expect("#pragma omp parallel\n{\nint z;\n#pragma omp single firstprivate(z)\ng();\n}", 1, "'z' is private in the enclosing parallel region and cannot appear in a 'firstprivate' clause");
	expect("#pragma omp parallel private(x)\n{\n#pragma omp sections firstprivate(x)\n{\n#pragma omp section\ng();\n}\n}", 1, "'x' is private in the enclosing parallel region and cannot appear in a 'firstprivate' clause");
	expect("#pragma omp parallel shared(x)\n{\n#pragma omp parallel private(x)\n{\n#pragma omp for firstprivate(x)" LOOP "\n}\n}", 1, "'x' is private in the enclosing parallel region and cannot appear in a 'firstprivate' clause");

	/* Expected from [OMP52] 5.4.5: the same for lastprivate. */
	expect("#pragma omp parallel private(x)\n{\n#pragma omp for lastprivate(x)" LOOP "\n}", 1, "'x' is private in the enclosing parallel region and cannot appear in a 'lastprivate' clause");
	expect("#pragma omp parallel\n{\nint z;\n#pragma omp sections lastprivate(z)\n{\n#pragma omp section\nz = 1;\n}\n}", 1, "'z' is private in the enclosing parallel region and cannot appear in a 'lastprivate' clause");
}

/*
 * The case 11: worksharing reduction.
 */
static void
test_worksharing_reduction(void)
{
	/* Expected from [OMP52] 5.5.8 (a reduction variable of a worksharing construct must be shared in the parallel region): accepted when shared, implicitly or not, or orphaned. */
	expect("#pragma omp parallel\n{\n#pragma omp for reduction(+:s)\nfor (i = 0; i < 8; i++) s += i;\n}", 0, NULL);
	expect("#pragma omp parallel shared(s)\n{\n#pragma omp for reduction(+:s)\nfor (i = 0; i < 8; i++) s += i;\n}", 0, NULL);
	expect("#pragma omp for reduction(+:s)\nfor (i = 0; i < 8; i++) s += i;", 0, NULL);

	/* Expected from [OMP52] 5.5.8: private in the region is an error. */
	expect("#pragma omp parallel private(s)\n{\n#pragma omp for reduction(+:s)\nfor (i = 0; i < 8; i++) s += i;\n}", 1, "'s' must be shared in the enclosing parallel region");
	expect("#pragma omp parallel\n{\nint z;\n#pragma omp for reduction(+:z)\nfor (i = 0; i < 8; i++) z += i;\n}", 1, "'z' must be shared in the enclosing parallel region");
	expect("#pragma omp parallel\n{\nint z;\n#pragma omp sections reduction(+:z)\n{\n#pragma omp section\nz += 1;\n}\n}", 1, "'z' must be shared in the enclosing parallel region");

	/* Expected from [OMP52] 17.2: on a combined construct the reduction is on the for leaf, whose parallel leaf shares the variable: accepted. */
	expect("#pragma omp parallel for reduction(+:s)\nfor (i = 0; i < 8; i++) s += i;", 0, NULL);
	expect("#pragma omp parallel for lastprivate(c)" LOOP, 0, NULL);
	expect("#pragma omp parallel for firstprivate(x)" LOOP, 0, NULL);
	expect("#pragma omp parallel sections lastprivate(c)\n{\n#pragma omp section\nc = 1;\n}", 0, NULL);
}

/*
 * The case 13: the bindings of a parallel construct.
 */
static void
test_bindings(void)
{
	struct sema_case scase;
	struct fe_omp *omp;
	struct fe_symbol *shadow;
	int status;

	/* Expected from [OMP52] 5.4.2 to 5.5.8: one binding per listed variable, in the clauses' order. */
	status = open_case(&scase, "#pragma omp parallel private(a) firstprivate(b) shared(c) reduction(+:d)\n{ g(); }");
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL) {
			CHECK_U64(omp->binding_count, 4);
			check_binding(omp, 0, FE_OMP_DS_PRIVATE, local_symbol(scase.body, 1), 1, 0, 0);
			check_binding(omp, 1, FE_OMP_DS_FIRSTPRIVATE, local_symbol(scase.body, 2), 1, 0, 0);
			check_binding(omp, 2, FE_OMP_DS_SHARED, local_symbol(scase.body, 3), 0, 0, 0);
			check_binding(omp, 3, FE_OMP_DS_REDUCTION, local_symbol(scase.body, 4), 1, 0, FE_OMP_RED_ADD);
			if (omp->binding_count == 4) {
				CHECK(omp->bindings[0].shadow == omp->clauses[0].items[0].shadow);
				CHECK(omp->bindings[1].shadow == omp->clauses[1].items[0].shadow);
				CHECK(omp->bindings[3].shadow == omp->clauses[3].items[0].shadow);
			}
		}

		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 5.5.5 (Table 5.1): the other operators are kept as the identifier. */
	status = open_case(&scase, "#pragma omp parallel reduction(max: x) reduction(&&: y) reduction(-: s)\n{ g(); }");
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL) {
			CHECK_U64(omp->binding_count, 3);
			check_binding(omp, 0, FE_OMP_DS_REDUCTION, local_symbol(scase.body, 6), 1, 0, FE_OMP_RED_MAX);
			check_binding(omp, 1, FE_OMP_DS_REDUCTION, local_symbol(scase.body, 7), 1, 0, FE_OMP_RED_LAND);
			check_binding(omp, 2, FE_OMP_DS_REDUCTION, local_symbol(scase.body, 8), 1, 0, FE_OMP_RED_SUB);
		}

		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 5.4.4 and 5.4.5: one copy serves firstprivate and lastprivate, in either order, and the loop variable is private on its own. */
	status = open_case(&scase, "#pragma omp for firstprivate(x) lastprivate(x)" LOOP);
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL) {
			CHECK_U64(omp->binding_count, 2);
			check_binding(omp, 0, FE_OMP_DS_FIRSTLASTPRIVATE, local_symbol(scase.body, 6), 1, 0, 0);
			shadow = for_init_symbol(omp->body);
			CHECK(shadow != NULL);
			check_binding(omp, 1, FE_OMP_DS_PRIVATE, local_symbol(scase.body, 0), 1, 1, 0);
			if (omp->binding_count == 2) {
				CHECK(omp->bindings[1].shadow == shadow);
				CHECK(omp->bindings[0].shadow == omp->clauses[0].items[0].shadow);
			}
		}

		fe_test_close(&scase.unit);
	}

	status = open_case(&scase, "#pragma omp for lastprivate(x) firstprivate(x)" LOOP);
	if (status == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL) {
			CHECK_U64(omp->binding_count, 2);
			check_binding(omp, 0, FE_OMP_DS_FIRSTLASTPRIVATE, local_symbol(scase.body, 6), 1, 0, 0);
		}

		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 5.1.1: a loop variable named by private(i) has the clause's binding, not an implicit one. */
	status = open_case(&scase, "#pragma omp for private(i)" LOOP);
	if (status == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL) {
			CHECK_U64(omp->binding_count, 1);
			check_binding(omp, 0, FE_OMP_DS_PRIVATE, local_symbol(scase.body, 0), 1, 0, 0);
		}

		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 11.1 and 5.4.3: single and sections decide their private variables the same way, and a masked construct decides none. */
	status = open_case(&scase, "#pragma omp single private(a)\ng();\n#pragma omp sections private(b)\n{\n#pragma omp section\ng();\n}\n#pragma omp masked\ng();");
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL) {
			CHECK_U64(omp->binding_count, 1);
			check_binding(omp, 0, FE_OMP_DS_PRIVATE, local_symbol(scase.body, 1), 1, 0, 0);
		}

		omp = nth_omp(scase.body, 1);
		CHECK(omp != NULL);
		if (omp != NULL) {
			CHECK_U64(omp->binding_count, 1);
			check_binding(omp, 0, FE_OMP_DS_PRIVATE, local_symbol(scase.body, 2), 1, 0, 0);
		}

		omp = nth_omp(scase.body, 2);
		CHECK(omp != NULL);
		if (omp != NULL) {
			CHECK_U64(omp->binding_count, 0);
			CHECK(omp->bindings == NULL);
		}

		fe_test_close(&scase.unit);
	}
}

/*
 * The case 15: the bindings the default clause makes.
 */
static void
test_implicit_bindings(void)
{
	struct sema_case scase;
	struct fe_omp *omp;
	int status;

	/* Expected from [OMP52] 5.1.1 and 5.4.1 (default(firstprivate)): y gets a copy that starts from the original, named by no clause. */
	status = open_case(&scase, "#pragma omp parallel default(firstprivate)\n{ y = 1; }");
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL) {
			CHECK_U64(omp->binding_count, 1);
			check_binding(omp, 0, FE_OMP_DS_FIRSTPRIVATE, local_symbol(scase.body, 7), 1, 1, 0);
			if (omp->binding_count == 1)
				CHECK(omp->bindings[0].shadow == omp->own.symbols[0]);
		}

		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 5.4.1 (default(private)): a private copy; a variable in a clause keeps the clause's binding, and the rest are in the order the construct declared them. */
	status = open_case(&scase, "#pragma omp parallel default(private) shared(b)\n{ y = a; s = 1; b = 2; }");
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL) {
			CHECK_U64(omp->binding_count, 4);
			check_binding(omp, 0, FE_OMP_DS_SHARED, local_symbol(scase.body, 2), 0, 0, 0);
			check_binding(omp, 1, FE_OMP_DS_PRIVATE, local_symbol(scase.body, 7), 1, 1, 0);
			check_binding(omp, 2, FE_OMP_DS_PRIVATE, local_symbol(scase.body, 1), 1, 1, 0);
			check_binding(omp, 3, FE_OMP_DS_PRIVATE, local_symbol(scase.body, 8), 1, 1, 0);
		}

		fe_test_close(&scase.unit);
	}
}

/*
 * The bindings of the leaves of a combined construct.
 */
static void
test_combined_bindings(void)
{
	struct sema_case scase;
	struct fe_omp *omp;
	struct fe_symbol *shadow;
	int status;

	/*
	 * Expected from [OMP52] 17.2: the parallel leaf shares what the for leaf copies; the for
	 * leaf has the copies in the clauses' order and the loop variable; the combined
	 * construct itself decides nothing.
	 */
	status = open_case(&scase, "#pragma omp parallel for firstprivate(b) reduction(+:d) lastprivate(c) private(a) shared(e)" LOOP);
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL && omp->split_outer != NULL && omp->split_inner != NULL) {
			CHECK_U64(omp->binding_count, 0);
			CHECK(omp->bindings == NULL);
			CHECK_U64(omp->split_outer->binding_count, 4);
			check_binding(omp->split_outer, 0, FE_OMP_DS_SHARED, local_symbol(scase.body, 5), 0, 0, 0);
			check_binding(omp->split_outer, 1, FE_OMP_DS_SHARED, local_symbol(scase.body, 2), 0, 0, 0);
			check_binding(omp->split_outer, 2, FE_OMP_DS_SHARED, local_symbol(scase.body, 4), 0, 0, 0);
			check_binding(omp->split_outer, 3, FE_OMP_DS_SHARED, local_symbol(scase.body, 3), 0, 0, 0);
			CHECK_U64(omp->split_inner->binding_count, 5);
			check_binding(omp->split_inner, 0, FE_OMP_DS_FIRSTPRIVATE, local_symbol(scase.body, 2), 1, 0, 0);
			check_binding(omp->split_inner, 1, FE_OMP_DS_REDUCTION, local_symbol(scase.body, 4), 1, 0, FE_OMP_RED_ADD);
			check_binding(omp->split_inner, 2, FE_OMP_DS_LASTPRIVATE, local_symbol(scase.body, 3), 1, 0, 0);
			check_binding(omp->split_inner, 3, FE_OMP_DS_PRIVATE, local_symbol(scase.body, 1), 1, 0, 0);
			check_binding(omp->split_inner, 4, FE_OMP_DS_PRIVATE, local_symbol(scase.body, 0), 1, 1, 0);
			shadow = for_init_symbol(omp->split_inner->body);
			if (omp->split_inner->binding_count == 5)
				CHECK(omp->split_inner->bindings[4].shadow == shadow);
		}

		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 17.2: with parallel masked the parallel leaf copies the variable and masked decides none. */
	status = open_case(&scase, "#pragma omp parallel masked private(a) firstprivate(b)\n{ g(); }");
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL && omp->split_outer != NULL && omp->split_inner != NULL) {
			CHECK_U64(omp->split_outer->binding_count, 2);
			check_binding(omp->split_outer, 0, FE_OMP_DS_PRIVATE, local_symbol(scase.body, 1), 1, 0, 0);
			check_binding(omp->split_outer, 1, FE_OMP_DS_FIRSTPRIVATE, local_symbol(scase.body, 2), 1, 0, 0);
			CHECK_U64(omp->split_inner->binding_count, 0);
		}

		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 5.4.1 and 17.2: the default clause belongs to the parallel leaf, so its copy is a binding there and not on the for leaf. */
	status = open_case(&scase, "#pragma omp parallel for default(firstprivate)\nfor (i = 0; i < 8; i++) y = 1;");
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL && omp->split_outer != NULL && omp->split_inner != NULL) {
			CHECK_U64(omp->split_outer->binding_count, 1);
			check_binding(omp->split_outer, 0, FE_OMP_DS_FIRSTPRIVATE, local_symbol(scase.body, 7), 1, 1, 0);
			CHECK_U64(omp->split_inner->binding_count, 1);
			check_binding(omp->split_inner, 0, FE_OMP_DS_PRIVATE, local_symbol(scase.body, 0), 1, 1, 0);
		}

		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 17.2 and 5.1.1: parallel sections splits the same way and has no iteration variable. */
	status = open_case(&scase, "#pragma omp parallel sections lastprivate(c)\n{\n#pragma omp section\nc = 1;\n}");
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL && omp->split_outer != NULL && omp->split_inner != NULL) {
			CHECK_U64(omp->split_outer->binding_count, 1);
			check_binding(omp->split_outer, 0, FE_OMP_DS_SHARED, local_symbol(scase.body, 3), 0, 0, 0);
			CHECK_U64(omp->split_inner->binding_count, 1);
			check_binding(omp->split_inner, 0, FE_OMP_DS_LASTPRIVATE, local_symbol(scase.body, 3), 1, 0, 0);
		}

		fe_test_close(&scase.unit);
	}
}

/*
 * The value fe_omp_sema returns: 0 for a construct without an error, -1
 * with one.
 */
static void
test_return_value(void)
{
	struct sema_case scase;
	struct fe_omp *omp;
	int status;
	int result;

	/* A construct that passed has 0. */
	status = open_case(&scase, "#pragma omp parallel private(a)\n{ g(); }");
	if (status == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL) {
			result = fe_omp_sema(&scase.unit.ctx, omp);
			CHECK_I64(result, 0);
		}

		fe_test_close(&scase.unit);
	}

	/* One with an error in a clause has -1, and one with a duplicate has -1 even when its items are fine. */
	status = open_case(&scase, "#pragma omp parallel private(k)\n{ g(); }");
	if (status == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL) {
			result = fe_omp_sema(&scase.unit.ctx, omp);
			CHECK_I64(result, -1);
		}

		fe_test_close(&scase.unit);
	}

	status = open_case(&scase, "#pragma omp parallel private(x) shared(x)\n{ g(); }");
	if (status == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL) {
			result = fe_omp_sema(&scase.unit.ctx, omp);
			CHECK_I64(result, -1);
		}

		fe_test_close(&scase.unit);
	}

	/* A combined construct is -1 when one of its leaves has an error. */
	status = open_case(&scase, "#pragma omp parallel for firstprivate(i)" LOOP);
	if (status == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL) {
			result = fe_omp_sema(&scase.unit.ctx, omp);
			CHECK_I64(result, -1);
		}

		fe_test_close(&scase.unit);
	}
}

/*
 * The case 16: after an error the next statements are read as usual.
 */
static void
test_recovery(void)
{
	struct sema_case scase;
	struct fe_omp *omp;
	int status;

	/* The error of the first construct does not stop the second one from being checked and bound. */
	status = open_case(&scase, "#pragma omp parallel private(t)\n{ g(); }\nx = 3;\n#pragma omp parallel private(a)\n{ g(); }\n#pragma omp parallel private(k)\n{ g(); }");
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&scase.unit), 2);
		CHECK(fe_test_diag_contains(&scase.unit, "'t' is threadprivate") != 0);
		CHECK(fe_test_diag_contains(&scase.unit, "'k' has a const-qualified type") != 0);
		omp = nth_omp(scase.body, 1);
		CHECK(omp != NULL);
		if (omp != NULL) {
			CHECK_U64(omp->binding_count, 1);
			CHECK_U64(omp->bindings[0].ds, FE_OMP_DS_PRIVATE);
		}

		/* The first construct made no binding for the item with the error. */
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL)
			CHECK_U64(omp->binding_count, 0);

		fe_test_close(&scase.unit);
	}
}

/*
 * The head of f for the reference cases: a file-scope variable gv and a
 * static one sv, the parameter p, the locals a, b, n, ch, x, y, i and s (the
 * items of the first declaration, in that order), and the static local ls.
 */
#define REFS_PRELUDE "int gv;\nstatic int sv;\nvoid g(void);\nvoid use(int);\nvoid f(int p)\n{\nint a, b, n, ch, x, y, i, s;\nstatic int ls;\n"

/* The locals of REFS_PRELUDE by their place in its first declaration. */
#define L_A	0
#define L_B	1
#define L_N	2
#define L_CH	3
#define L_X	4
#define L_Y	5
#define L_I	6
#define L_S	7

/*
 * Returns the number-th FE_S_OMP among the items of the block that is the
 * body of parent, or NULL.
 */
static struct fe_omp *
child_omp(
	const struct fe_omp *parent,
	unsigned number)
{
	unsigned index;

	if (parent->body == NULL || parent->body->kind != FE_S_COMPOUND)
		return NULL;

	for (index = 0; index < parent->body->item_count; index++) {
		if (parent->body->items[index]->kind != FE_S_OMP)
			continue;

		if (number == 0)
			return parent->body->items[index]->omp;

		number--;
	}

	return NULL;
}

/*
 * Returns the shadow of the given name among the symbols a construct
 * declared, or NULL.
 */
static struct fe_symbol *
own_named(
	const struct fe_omp *omp,
	const char *name)
{
	unsigned index;

	for (index = 0; index < omp->own.count; index++) {
		if (strcmp(omp->own.symbols[index]->name, name) == 0)
			return omp->own.symbols[index];
	}

	return NULL;
}

/*
 * Checks that the references are exactly the given symbols (at most three),
 * in that order.
 */
static void
check_refs(
	const struct fe_omp *omp,
	unsigned count,
	const struct fe_symbol *s0,
	const struct fe_symbol *s1,
	const struct fe_symbol *s2)
{
	const struct fe_symbol *want[3];
	unsigned index;

	want[0] = s0;
	want[1] = s1;
	want[2] = s2;

	CHECK_U64(omp->refs.count, count);
	for (index = 0; index < count && index < 3 && index < omp->refs.count; index++)
		CHECK(omp->refs.symbols[index] == want[index]);
}

/*
 * Returns the symbol of the given name declared by a declaration statement
 * among the items of the body of f (after the first), or NULL.
 */
static struct fe_symbol *
named_symbol(
	const struct fe_stmt *body,
	const char *name)
{
	unsigned item;
	unsigned decl;

	for (item = 0; item < body->item_count; item++) {
		if (body->items[item]->kind != FE_S_DECL)
			continue;

		for (decl = 0; decl < body->items[item]->decl_count; decl++) {
			if (body->items[item]->decls[decl].symbol != NULL && strcmp(body->items[item]->decls[decl].symbol->name, name) == 0)
				return body->items[item]->decls[decl].symbol;
		}
	}

	return NULL;
}

/*
 * The cases R1 to R5: the names in the block.
 */
static void
test_refs_block(void)
{
	struct sema_case scase;
	struct fe_omp *omp;
	struct fe_symbol *p;

	/* Expected from [OMP52] 5.1.1 (a construct refers to the variables its block names): a = b names a then b. */
	if (open_with(&scase, REFS_PRELUDE, "#pragma omp parallel\n{ a = b; }") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL) {
			check_refs(omp, 2, local_symbol(scase.body, L_A), local_symbol(scase.body, L_B), NULL);
			CHECK_U64(omp->split_outer == NULL, 1);
		}

		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 5.4.3 (a private variable is a new one in the construct): a is the shadow, so only b is referred to. */
	if (open_with(&scase, REFS_PRELUDE, "#pragma omp parallel private(a)\n{ a = b; }") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL)
			check_refs(omp, 1, local_symbol(scase.body, L_B), NULL, NULL);

		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 5.4.4 (firstprivate reads the original): a is referred to though the block names the copy. */
	if (open_with(&scase, REFS_PRELUDE, "#pragma omp parallel firstprivate(a)\n{ a++; }") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL)
			check_refs(omp, 1, local_symbol(scase.body, L_A), NULL, NULL);

		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 5.1.1 (a variable declared in the construct is private to it): t is not referred to, a is. */
	if (open_with(&scase, REFS_PRELUDE, "#pragma omp parallel\n{ int t = a; t++; }") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL)
			check_refs(omp, 1, local_symbol(scase.body, L_A), NULL, NULL);

		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 5.1.1 (static storage and linkage give a variable one place for every thread): gv, sv and ls are reached by name, so only a is referred to. */
	if (open_with(&scase, REFS_PRELUDE, "#pragma omp parallel\n{ a = gv + sv + ls; }") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL)
			check_refs(omp, 1, local_symbol(scase.body, L_A), NULL, NULL);

		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 5.1.1: a parameter is an automatic variable like any other. */
	if (open_with(&scase, REFS_PRELUDE, "#pragma omp parallel\n{ p = 1; }") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL && omp->body != NULL && omp->body->item_count == 1) {
			p = ident_symbol(omp->body->items[0]->expr->left);
			CHECK(p != NULL);
			if (p != NULL) {
				CHECK_STR(p->name, "p");
				CHECK_U64(p->is_param, 1);
				check_refs(omp, 1, p, NULL, NULL);
			}
		}

		fe_test_close(&scase.unit);
	}
}

/*
 * The cases R6 to R9: the constructs inside.
 */
static void
test_refs_nested(void)
{
	struct sema_case scase;
	struct fe_omp *omp;
	struct fe_omp *child;
	struct fe_symbol *s1;
	struct fe_symbol *x0;
	struct fe_symbol *c0;

	/* Expected from [OMP52] 11.5.3 (the chunk expression refers to the variables of the enclosing constructs) and 5.1.1: the parallel refers to ch from the clause, then n from the loop; the for refers to n, which its loop names (i is its own shadow). */
	if (open_with(&scase, REFS_PRELUDE, "#pragma omp parallel\n{\n#pragma omp for schedule(dynamic, ch)\nfor (i = 0; i < n; i++) g();\n}") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL) {
			check_refs(omp, 2, local_symbol(scase.body, L_CH), local_symbol(scase.body, L_N), NULL);
			child = child_omp(omp, 0);
			CHECK(child != NULL);
			if (child != NULL)
				check_refs(child, 1, local_symbol(scase.body, L_N), NULL, NULL);
		}

		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 5.4.5 and 5.1.1: the parallel refers to x (the lastprivate original, a clause of the for) then n; private(y) is not a reference; the for refers to its own lastprivate original x and to n. */
	if (open_with(&scase, REFS_PRELUDE, "#pragma omp parallel\n{\n#pragma omp for lastprivate(x) private(y)\nfor (i = 0; i < n; i++) x = y;\n}") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL) {
			check_refs(omp, 2, local_symbol(scase.body, L_X), local_symbol(scase.body, L_N), NULL);
			child = child_omp(omp, 0);
			CHECK(child != NULL);
			if (child != NULL)
				check_refs(child, 2, local_symbol(scase.body, L_X), local_symbol(scase.body, L_N), NULL);
		}

		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 5.4.3, 5.5.8 and 5.1.1: inside, s is the copy of the outer shadow S1, and S1 is outside the inner region, so the inner refers to S1 and the outer, which declares S1, to nothing. */
	if (open_with(&scase, REFS_PRELUDE, "#pragma omp parallel private(s)\n{\n#pragma omp parallel reduction(+:s)\n{ s++; }\nuse(s);\n}") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL) {
			CHECK_U64(omp->own.count, 1);
			s1 = omp->own.symbols[0];
			check_refs(omp, 0, NULL, NULL, NULL);
			child = child_omp(omp, 0);
			CHECK(child != NULL);
			if (child != NULL) {
				CHECK(child->clauses[0].items[0].original == s1);
				check_refs(child, 1, s1, NULL, NULL);
			}
		}

		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 5.4.1, 5.4.5, 11.5.3 and 17.2: x and ch are the deferred shadows X0 and C0 of default(private); the parallel leaf of the combined construct refers to X0 (the lastprivate goes to the for leaf, shared to the parallel) and C0 (the chunk), the for leaf to X0, and the outer parallel declares both. */
	if (open_with(&scase, REFS_PRELUDE, "#pragma omp parallel default(private)\n{\n#pragma omp parallel for lastprivate(x) schedule(dynamic, ch)\nfor (i = 0; i < 10; i++) x = i;\n}") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL) {
			x0 = own_named(omp, "x");
			c0 = own_named(omp, "ch");
			CHECK(x0 != NULL);
			CHECK(c0 != NULL);
			check_refs(omp, 0, NULL, NULL, NULL);
			child = child_omp(omp, 0);
			CHECK(child != NULL);
			if (child != NULL && x0 != NULL && c0 != NULL) {
				CHECK(child->split_outer != NULL);
				CHECK(child->split_inner != NULL);
				check_refs(child, 0, NULL, NULL, NULL);
				if (child->split_outer != NULL)
					check_refs(child->split_outer, 2, x0, c0, NULL);

				if (child->split_inner != NULL)
					check_refs(child->split_inner, 1, x0, NULL, NULL);
			}
		}

		fe_test_close(&scase.unit);
	}
}

/*
 * The cases R10 to R14, and the order and the forms of statement and
 * expression.
 */
static void
test_refs_forms(void)
{
	struct sema_case scase;
	struct fe_omp *omp;
	struct fe_omp *child;

	/* Expected from [OMP52] 11.3 and 17.2: both leaves of parallel sections refer to a (the first statement) and b (the section's). */
	if (open_with(&scase, REFS_PRELUDE, "#pragma omp parallel sections\n{ a = 1;\n#pragma omp section\nb = 2; }") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL) {
			CHECK_U64(omp->refs.count, 0);
			CHECK(omp->split_outer != NULL);
			CHECK(omp->split_inner != NULL);
			if (omp->split_outer != NULL)
				check_refs(omp->split_outer, 2, local_symbol(scase.body, L_A), local_symbol(scase.body, L_B), NULL);

			if (omp->split_inner != NULL)
				check_refs(omp->split_inner, 2, local_symbol(scase.body, L_A), local_symbol(scase.body, L_B), NULL);
		}

		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 15.8.5 and 5.1.1: the variable of the flush list of a construct inside is referred to. */
	if (open_with(&scase, REFS_PRELUDE, "#pragma omp parallel\n{\n#pragma omp flush(a)\n}") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL)
			check_refs(omp, 1, local_symbol(scase.body, L_A), NULL, NULL);

		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 10.1.1 and 3.4: the clause expressions of the construct inside are referred to by the outer one, and not by itself. */
	if (open_with(&scase, REFS_PRELUDE, "#pragma omp parallel\n{\n#pragma omp parallel if(a) num_threads(b)\n{ }\n}") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL) {
			check_refs(omp, 2, local_symbol(scase.body, L_A), local_symbol(scase.body, L_B), NULL);
			child = child_omp(omp, 0);
			CHECK(child != NULL);
			if (child != NULL)
				check_refs(child, 0, NULL, NULL, NULL);
		}

		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 15.2: critical refers to the variables of its block; atomic is not a construct with a region of its own. */
	if (open_with(&scase, REFS_PRELUDE, "#pragma omp critical\n{ a = 1; }\n#pragma omp atomic\na++;") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL)
			check_refs(omp, 1, local_symbol(scase.body, L_A), NULL, NULL);

		omp = nth_omp(scase.body, 1);
		CHECK(omp != NULL);
		if (omp != NULL)
			check_refs(omp, 0, NULL, NULL, NULL);

		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 5.4.2, 5.4.3, 5.4.4 and 5.1.1: of the clauses of a construct inside, shared and firstprivate list their variables in the order written and private lists none. */
	if (open_with(&scase, REFS_PRELUDE, "#pragma omp parallel\n{\n#pragma omp parallel private(x) shared(y) firstprivate(a)\n{ g(); }\n}") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL)
			check_refs(omp, 2, local_symbol(scase.body, L_Y), local_symbol(scase.body, L_A), NULL);

		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 5.4.4, 5.4.5 and 5.5.8: a construct refers to the originals of its own firstprivate, lastprivate and reduction in the order of its clauses (here with no parallel around it). */
	if (open_with(&scase, REFS_PRELUDE, "#pragma omp for lastprivate(x) firstprivate(y) reduction(+:s)\nfor (i = 0; i < 8; i++) g();") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL)
			check_refs(omp, 3, local_symbol(scase.body, L_X), local_symbol(scase.body, L_Y), local_symbol(scase.body, L_S));

		fe_test_close(&scase.unit);
	}

	/* Expected from [C17] 6.8.5 (the declaration of a for statement, its test, its body) and 6.5.15 (the operands of the conditional operator): j is declared inside; the references come in the order of the source. */
	if (open_with(&scase, REFS_PRELUDE, "#pragma omp parallel\n{ for (int j = a; j < b; j++) s += j; }") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL)
			check_refs(omp, 3, local_symbol(scase.body, L_A), local_symbol(scase.body, L_B), local_symbol(scase.body, L_S));

		fe_test_close(&scase.unit);
	}

	if (open_with(&scase, REFS_PRELUDE, "#pragma omp parallel\n{ use(a ? b : x); }") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL)
			check_refs(omp, 3, local_symbol(scase.body, L_A), local_symbol(scase.body, L_B), local_symbol(scase.body, L_X));

		fe_test_close(&scase.unit);
	}

	/* Expected from [C23] 6.7.3.6p4 and 6.5.3.4p2: the operand of a typeof in the type name of a sizeof of a variable length array is evaluated, so it is referred to, before the length of the array. */
	if (open_with(&scase, REFS_PRELUDE, "#pragma omp parallel\n{ use((int)sizeof(__typeof__(*(a++, (int (*)[n])0)))); }") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL)
			check_refs(omp, 2, local_symbol(scase.body, L_A), local_symbol(scase.body, L_N), NULL);

		fe_test_close(&scase.unit);
	}

	/* Expected from [C17] 6.8.4.1, 6.8.5.2: the condition of a do statement is read after its body; an if statement reads the condition, the then and the else. */
	if (open_with(&scase, REFS_PRELUDE, "#pragma omp parallel\n{ do { x++; } while (y); if (a) b = 1; else s = 2; }") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL) {
			CHECK_U64(omp->refs.count, 5);
			if (omp->refs.count == 5) {
				CHECK(omp->refs.symbols[0] == local_symbol(scase.body, L_X));
				CHECK(omp->refs.symbols[1] == local_symbol(scase.body, L_Y));
				CHECK(omp->refs.symbols[2] == local_symbol(scase.body, L_A));
				CHECK(omp->refs.symbols[3] == local_symbol(scase.body, L_B));
				CHECK(omp->refs.symbols[4] == local_symbol(scase.body, L_S));
			}
		}

		fe_test_close(&scase.unit);
	}

	/* Expected from [C17] 6.8.5.1 and 6.8.4.2: a while statement reads its condition then its body; a switch statement reads its controlling expression then its body. */
	if (open_with(&scase, REFS_PRELUDE, "#pragma omp parallel\n{ while (a) b++; switch (x) { default: s = 1; } }") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL) {
			CHECK_U64(omp->refs.count, 4);
			if (omp->refs.count == 4) {
				CHECK(omp->refs.symbols[0] == local_symbol(scase.body, L_A));
				CHECK(omp->refs.symbols[1] == local_symbol(scase.body, L_B));
				CHECK(omp->refs.symbols[2] == local_symbol(scase.body, L_X));
				CHECK(omp->refs.symbols[3] == local_symbol(scase.body, L_S));
			}
		}

		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 10.5 and 17.2: both leaves of parallel masked refer to the variables of the block. */
	if (open_with(&scase, REFS_PRELUDE, "#pragma omp parallel masked\n{ a = b; }") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL) {
			CHECK_U64(omp->refs.count, 0);
			CHECK(omp->split_outer != NULL);
			CHECK(omp->split_inner != NULL);
			if (omp->split_outer != NULL)
				check_refs(omp->split_outer, 2, local_symbol(scase.body, L_A), local_symbol(scase.body, L_B), NULL);

			if (omp->split_inner != NULL)
				check_refs(omp->split_inner, 2, local_symbol(scase.body, L_A), local_symbol(scase.body, L_B), NULL);
		}

		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 11.1, 5.4.4 and 5.1.1: single refers to the original of its firstprivate first, then to the names of its block; the parallel around it refers to the same variables in the same order. */
	if (open_with(&scase, REFS_PRELUDE, "#pragma omp parallel\n{\n#pragma omp single firstprivate(a)\n{ x = b; }\n}") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL) {
			check_refs(omp, 3, local_symbol(scase.body, L_A), local_symbol(scase.body, L_X), local_symbol(scase.body, L_B));
			child = child_omp(omp, 0);
			CHECK(child != NULL);
			if (child != NULL)
				check_refs(child, 3, local_symbol(scase.body, L_A), local_symbol(scase.body, L_X), local_symbol(scase.body, L_B));
		}

		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 5.4.2 (a shared variable is the original, so the construct has no copy to make): the construct's own shared clause is not a reference. */
	if (open_with(&scase, REFS_PRELUDE, "#pragma omp parallel shared(y)\n{ g(); }") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL)
			check_refs(omp, 0, NULL, NULL, NULL);

		fe_test_close(&scase.unit);
	}

	/* Expected from [C17] 6.2.1 (the scope of a declaration in a substatement): variables declared in the then, the else and the body of a loop are inside; the others are referred to in source order. */
	if (open_with(&scase, REFS_PRELUDE, "#pragma omp parallel\n{ if (a) { int t1 = 1; t1++; } else { int t2 = 2; t2++; } while (b) { int t3 = 3; t3++; } for (int j = 0; j < 2; x++) { int t4; t4 = j; } }") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL)
			check_refs(omp, 3, local_symbol(scase.body, L_A), local_symbol(scase.body, L_B), local_symbol(scase.body, L_X));

		fe_test_close(&scase.unit);
	}

	/* Expected from [C17] 6.4.4.3 (an enumeration constant is a constant, not an object): it is not a reference. */
	if (open_with(&scase, REFS_PRELUDE, "enum { EK = 3 };\n#pragma omp parallel\n{ a = EK; }") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL)
			check_refs(omp, 1, local_symbol(scase.body, L_A), NULL, NULL);

		fe_test_close(&scase.unit);
	}

	/* Expected from [C17] 6.5.2.5p7 (the initializer of a compound literal is evaluated each time it is reached): a and b in its initializer are referred to after s. */
	if (open_with(&scase, REFS_PRELUDE, "#pragma omp parallel\n{ s = ((int[2]){ a, b })[0]; }") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL)
			check_refs(omp, 3, local_symbol(scase.body, L_S), local_symbol(scase.body, L_A), local_symbol(scase.body, L_B));

		fe_test_close(&scase.unit);
	}

	/* Expected from [C17] 6.7.6.2p5 (a size expression of a variable length array is evaluated when the declaration is reached): n is referred to before the body's a; t is inside. */
	if (open_with(&scase, REFS_PRELUDE, "#pragma omp parallel\n{ int t[n]; t[0] = a; }") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL)
			check_refs(omp, 2, local_symbol(scase.body, L_N), local_symbol(scase.body, L_A), NULL);

		fe_test_close(&scase.unit);
	}

	/* Expected from [C17] 6.7.6.2p5: an array of arrays and a pointer to an array evaluate each of their lengths, in order. */
	if (open_with(&scase, REFS_PRELUDE, "#pragma omp parallel\n{ int m[n][ch]; int (*pp)[x]; m[0][0] = 1; }") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL)
			check_refs(omp, 3, local_symbol(scase.body, L_N), local_symbol(scase.body, L_CH), local_symbol(scase.body, L_X));

		fe_test_close(&scase.unit);
	}

	/* Expected from [C17] 6.7.8p3 (a typedef evaluates its size expression at the typedef): the typedef declared inside refers to n; an object of a typedef declared outside refers to nothing. */
	if (open_with(&scase, REFS_PRELUDE, "#pragma omp parallel\n{ typedef int T[n]; T tt; tt[0] = 1; }") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL)
			check_refs(omp, 1, local_symbol(scase.body, L_N), NULL, NULL);

		fe_test_close(&scase.unit);
	}

	if (open_with(&scase, REFS_PRELUDE, "typedef int T[n];\n#pragma omp parallel\n{ T tt; tt[0] = 1; }") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL)
			check_refs(omp, 0, NULL, NULL, NULL);

		fe_test_close(&scase.unit);
	}

	/* Expected from [C23] 6.7.3.6p4 (the operand of typeof is evaluated when its type is variably modified): vv is referred to, once; w is inside, and its type is vv's, whose length was evaluated at vv. */
	if (open_with(&scase, REFS_PRELUDE, "int vv[n];\n#pragma omp parallel\n{ __typeof__(vv) w; w[0] = 1; }") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL)
			check_refs(omp, 1, named_symbol(scase.body, "vv"), NULL, NULL);

		fe_test_close(&scase.unit);
	}

	/* Expected from [C17] 6.5.1.1p3 (the controlling expression of _Generic is not evaluated, and the result is the chosen association): b is int, so the result is x; b and y are not referred to. */
	if (open_with(&scase, REFS_PRELUDE, "#pragma omp parallel\n{ a = _Generic(b, int: x, default: y); }") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL)
			check_refs(omp, 2, local_symbol(scase.body, L_A), local_symbol(scase.body, L_X), NULL);

		fe_test_close(&scase.unit);
	}

	/* Expected from [C17] 6.5.3.4p2 (the operand of sizeof is evaluated only when its type is a variable length array): sizeof(b) and sizeof(int) refer to nothing; sizeof(int[n]) refers to n; sizeof of a variable length array refers to the array. */
	if (open_with(&scase, REFS_PRELUDE, "#pragma omp parallel\n{ s = sizeof(b) + sizeof(int); }") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL)
			check_refs(omp, 1, local_symbol(scase.body, L_S), NULL, NULL);

		fe_test_close(&scase.unit);
	}

	if (open_with(&scase, REFS_PRELUDE, "#pragma omp parallel\n{ s = sizeof(int[n]); }") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL)
			check_refs(omp, 2, local_symbol(scase.body, L_S), local_symbol(scase.body, L_N), NULL);

		fe_test_close(&scase.unit);
	}

	if (open_with(&scase, REFS_PRELUDE, "int vv[n];\n#pragma omp parallel\n{ s = sizeof(vv); }") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL)
			check_refs(omp, 2, local_symbol(scase.body, L_S), named_symbol(scase.body, "vv"), NULL);

		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 5.5.8 and 5.1.1: the variable of the reduction clause of a construct inside is referred to. */
	if (open_with(&scase, REFS_PRELUDE, "#pragma omp parallel\n{\n#pragma omp for reduction(+:s)\nfor (i = 0; i < 8; i++) g();\n}") == 0) {
		omp = nth_omp(scase.body, 0);
		CHECK(omp != NULL);
		if (omp != NULL)
			check_refs(omp, 1, local_symbol(scase.body, L_S), NULL, NULL);

		fe_test_close(&scase.unit);
	}
}

/*
 * Runs the cases and reports the result.
 */
int
main(void)
{
	int status;

	test_predetermined();
	test_loop_variable();
	test_types();
	test_reduction_types();
	test_duplicates();
	test_worksharing_copies();
	test_worksharing_reduction();
	test_bindings();
	test_implicit_bindings();
	test_combined_bindings();
	test_return_value();
	test_recovery();
	test_refs_block();
	test_refs_nested();
	test_refs_forms();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_omp_sema");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
