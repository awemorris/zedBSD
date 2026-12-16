/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the split of combined constructs into leaves: where each
 * clause goes, the shared clauses added on the outer leaf, nowait on a
 * combined construct, and the links between the leaves ([OMP52] 17.2,
 * 17.4).
 *
 * Each source is opened with fe_test_open (FE_TEST_NO_CODEGEN unless
 * stated) and openmp is set in both pp_options and options before the first
 * token is read; a C99 or later case sets the standard and initializes the
 * lexer again. The loops are canonical and the nesting right, so that later
 * passes add no error.
 *
 * Cases, each with its expected values derived from the specification or
 * by hand (never from the compiler's output):
 * 1. parallel for with private, firstprivate, lastprivate, reduction,
 *    shared, default, if, num_threads, proc_bind, schedule and order: outer
 *    gets shared, default, if, num_threads, proc_bind and the added shared
 *    of the firstprivate, lastprivate and reduction variables; inner gets
 *    private, firstprivate, lastprivate, reduction, schedule and order;
 *    leaf of each clause per the table.
 * 2. parallel sections with the same clauses but schedule and order: the
 *    same split, inner kind SECTIONS.
 * 3. parallel masked private firstprivate reduction filter(1): outer gets
 *    the data-sharing clauses, inner the filter, nothing added.
 * 4. parallel master: inner MASKED with master_spelling 1, no clause.
 * 5. parallel for nowait, parallel sections nowait, parallel masked nowait:
 *    one error each "'nowait' cannot appear on ...", split_outer stays
 *    NULL.
 * 6. firstprivate(x) lastprivate(x): one added shared item.
 * 7. shared(x) reduction(+:x): only the duplicate error of the data-sharing
 *    checks (no shared added).
 * 8. if(parallel: n): on the outer leaf, modifiers 1.
 * 9. private(a) default(private): inner own holds the shadows of a and i,
 *    outer own the deferred shadow of y.
 * 10. The tree of 1: outer body is the inner FE_S_OMP, inner body the
 *     original body, loop pointers equal, parents and scope depths as
 *     described.
 * 11. parallel, for and sections alone: split_outer is NULL.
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


/* The head of f: i, a, b, c, d, e, x and y are the locals (the items of the first declaration, in that order). */
#define PRELUDE "void g(void);\nvoid f(int n)\n{\nint i, a, b, c, d, e, x, y;\n"

/* The end of f. */
#define POSTLUDE "\n}\n"

/* The loop every case that needs one uses. */
#define LOOP "\nfor (i = 0; i < 8; i++) g();"

/* The source of the case under construction; a longer one is a failure of the test itself. */
static char source_text[8192];

/*
 * One translation unit of a case, parsed, with the body of f.
 */
struct split_case {
	struct fe_test_unit unit;
	const struct fe_stmt *body;
};

/*
 * Builds "PRELUDE body POSTLUDE" as C17 with openmp on in both option
 * structures before the first token is read, and parses it.  Returns 0, or
 * -1 when the unit or the body is missing.
 */
static int
open_case(
	struct split_case *scase,
	const char *body)
{
	size_t length;
	int status;

	/* The text must fit the buffer. */
	length = strlen(PRELUDE) + strlen(body) + strlen(POSTLUDE) + 1;
	CHECK(length < sizeof(source_text));
	if (length >= sizeof(source_text))
		return -1;

	strcpy(source_text, PRELUDE);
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
 * Returns the construct of the first FE_S_OMP among the items of the body of
 * f, or NULL.
 */
static struct fe_omp *
first_omp(
	const struct fe_stmt *body)
{
	unsigned index;

	/* The first item that is a construct. */
	for (index = 0; index < body->item_count; index++) {
		if (body->items[index]->kind == FE_S_OMP)
			return body->items[index]->omp;
	}

	return NULL;
}

/*
 * Returns the symbol of the index-th declarator of the first declaration of
 * the body of f (i, a, b, c, d, e, x, y), or NULL.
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
 * Checks the kind, the item count and the leaf of a clause and returns it,
 * or NULL when there is none.
 */
static const struct fe_omp_clause *
check_clause(
	const struct fe_omp *omp,
	unsigned index,
	enum fe_omp_clause_kind kind,
	unsigned item_count,
	unsigned leaf)
{
	/* The clause must exist. */
	CHECK(index < omp->clause_count);
	if (index >= omp->clause_count)
		return NULL;

	CHECK_U64(omp->clauses[index].kind, kind);
	CHECK_U64(omp->clauses[index].item_count, item_count);
	CHECK_U64(omp->clauses[index].leaf, leaf);
	return &omp->clauses[index];
}

/*
 * Checks that an item of a clause names the symbol.
 */
static void
check_item_is(
	const struct fe_omp_clause *clause,
	unsigned index,
	const struct fe_symbol *original)
{
	/* The item must exist. */
	if (clause == NULL || index >= clause->item_count || original == NULL) {
		CHECK(0);
		return;
	}

	CHECK(clause->items[index].original == original);
	CHECK_STR(clause->items[index].name, original->name);
}

/*
 * The cases 1 and 10: parallel for with every clause, where each goes, and
 * the tree of the leaves.
 */
static void
test_parallel_for(void)
{
	struct split_case scase;
	struct fe_omp *omp;
	struct fe_omp *outer;
	struct fe_omp *inner;
	const struct fe_omp_clause *clause;
	struct fe_symbol *a;
	struct fe_symbol *b;
	struct fe_symbol *c;
	struct fe_symbol *d;
	struct fe_symbol *e;
	unsigned index;
	int status;

	/*
	 * Expected from [OMP52] 17.2 (the clauses of parallel for): private, firstprivate,
	 * lastprivate, reduction, schedule and order go to the for construct; shared, default,
	 * if, num_threads and proc_bind to the parallel construct, which also shares the
	 * variables of firstprivate, lastprivate and reduction.
	 */
	status = open_case(&scase, "#pragma omp parallel for private(a) firstprivate(b) lastprivate(c) reduction(+:d) shared(e) default(shared) if(n) num_threads(2) proc_bind(close) schedule(static) order(concurrent)" LOOP);
	if (status != 0)
		return;

	CHECK_U64(fe_test_error_count(&scase.unit), 0);
	omp = first_omp(scase.body);
	CHECK(omp != NULL);
	a = local_symbol(scase.body, 1);
	b = local_symbol(scase.body, 2);
	c = local_symbol(scase.body, 3);
	d = local_symbol(scase.body, 4);
	e = local_symbol(scase.body, 5);
	if (omp != NULL && a != NULL && e != NULL) {
		CHECK_U64(omp->kind, FE_OMP_PARALLEL_FOR);
		CHECK_U64(omp->clause_count, 11);

		/* The leaf of each written clause: 1 the outer leaf, 2 the inner one. */
		CHECK_U64(omp->clauses[0].leaf, 2);
		CHECK_U64(omp->clauses[1].leaf, 2);
		CHECK_U64(omp->clauses[2].leaf, 2);
		CHECK_U64(omp->clauses[3].leaf, 2);
		CHECK_U64(omp->clauses[4].leaf, 1);
		CHECK_U64(omp->clauses[5].leaf, 1);
		CHECK_U64(omp->clauses[6].leaf, 1);
		CHECK_U64(omp->clauses[7].leaf, 1);
		CHECK_U64(omp->clauses[8].leaf, 1);
		CHECK_U64(omp->clauses[9].leaf, 2);
		CHECK_U64(omp->clauses[10].leaf, 2);

		outer = omp->split_outer;
		inner = omp->split_inner;
		CHECK(outer != NULL);
		CHECK(inner != NULL);
		if (outer != NULL && inner != NULL) {
			CHECK_U64(outer->kind, FE_OMP_PARALLEL);
			CHECK_U64(inner->kind, FE_OMP_FOR);

			/* The outer leaf: shared, default, if, num_threads, proc_bind and the added shared. */
			CHECK_U64(outer->clause_count, 6);
			clause = check_clause(outer, 0, FE_OMP_C_SHARED, 1, 1);
			check_item_is(clause, 0, e);
			check_clause(outer, 1, FE_OMP_C_DEFAULT, 0, 1);
			check_clause(outer, 2, FE_OMP_C_IF, 0, 1);
			check_clause(outer, 3, FE_OMP_C_NUM_THREADS, 0, 1);
			check_clause(outer, 4, FE_OMP_C_PROC_BIND, 0, 1);

			/* The added shared clause lists b, c and d, once each, with no copy. */
			clause = check_clause(outer, 5, FE_OMP_C_SHARED, 3, 1);
			check_item_is(clause, 0, b);
			check_item_is(clause, 1, c);
			check_item_is(clause, 2, d);
			if (clause != NULL && clause->item_count == 3) {
				for (index = 0; index < 3; index++) {
					CHECK(clause->items[index].shadow == NULL);
					CHECK_U64(clause->items[index].original_depth, 1);
				}

				CHECK_U64(clause->loc.line, omp->loc.line);
			}

			/* The inner leaf: the data-sharing clauses that copy, schedule and order. */
			CHECK_U64(inner->clause_count, 6);
			clause = check_clause(inner, 0, FE_OMP_C_PRIVATE, 1, 2);
			check_item_is(clause, 0, a);
			CHECK(clause != NULL && clause->items[0].shadow != NULL);
			clause = check_clause(inner, 1, FE_OMP_C_FIRSTPRIVATE, 1, 2);
			check_item_is(clause, 0, b);
			clause = check_clause(inner, 2, FE_OMP_C_LASTPRIVATE, 1, 2);
			check_item_is(clause, 0, c);
			clause = check_clause(inner, 3, FE_OMP_C_REDUCTION, 1, 2);
			check_item_is(clause, 0, d);
			CHECK(clause != NULL && clause->value == FE_OMP_RED_ADD);
			check_clause(inner, 4, FE_OMP_C_SCHEDULE, 0, 2);
			check_clause(inner, 5, FE_OMP_C_ORDER, 0, 2);

			/*
			 * Expected from [OMP52] 17.2: the outer leaf is the parallel construct of the
			 * directive, its associated statement is the for construct, whose statement is
			 * the loop; the leaves sit where the directive was.
			 */
			CHECK(outer->stmt == omp->stmt);
			CHECK(outer->body != NULL && outer->body->kind == FE_S_OMP);
			CHECK(outer->body != NULL && outer->body->omp == inner);
			CHECK(inner->stmt == outer->body);
			CHECK(inner->body == omp->body);
			CHECK(inner->stmt->body == inner->body);
			CHECK(inner->loop == omp->loop);
			CHECK(inner->parent == outer);
			CHECK(outer->parent == omp->parent);
			CHECK(outer->scope == NULL);
			CHECK(inner->scope == NULL);
			CHECK_U64(outer->scope_depth, omp->scope_depth);
			CHECK_U64(inner->scope_depth, omp->scope_depth);
			CHECK_U64(inner->place, FE_OMP_AS_BODY);
			CHECK_U64(outer->place, omp->place);
			CHECK(omp->stmt->omp == omp);
			CHECK_U64(inner->master_spelling, 0);
		}
	}

	fe_test_close(&scase.unit);
}

/*
 * The case 2: parallel sections.
 */
static void
test_parallel_sections(void)
{
	struct split_case scase;
	struct fe_omp *omp;
	const struct fe_omp_clause *clause;
	struct fe_symbol *b;
	struct fe_symbol *c;
	struct fe_symbol *d;
	int status;

	/* Expected from [OMP52] 17.2: parallel sections splits like parallel for (it has no schedule or order). */
	status = open_case(&scase, "#pragma omp parallel sections private(a) firstprivate(b) lastprivate(c) reduction(+:d) shared(e) default(shared) if(n) num_threads(2) proc_bind(close)\n{\n#pragma omp section\ng();\n#pragma omp section\ng();\n}");
	if (status != 0)
		return;

	CHECK_U64(fe_test_error_count(&scase.unit), 0);
	omp = first_omp(scase.body);
	b = local_symbol(scase.body, 2);
	c = local_symbol(scase.body, 3);
	d = local_symbol(scase.body, 4);
	CHECK(omp != NULL);
	if (omp != NULL && omp->split_outer != NULL && omp->split_inner != NULL) {
		CHECK_U64(omp->split_outer->kind, FE_OMP_PARALLEL);
		CHECK_U64(omp->split_inner->kind, FE_OMP_SECTIONS);
		CHECK_U64(omp->split_outer->clause_count, 6);
		CHECK_U64(omp->split_inner->clause_count, 4);
		clause = check_clause(omp->split_outer, 5, FE_OMP_C_SHARED, 3, 1);
		check_item_is(clause, 0, b);
		check_item_is(clause, 1, c);
		check_item_is(clause, 2, d);
		check_clause(omp->split_inner, 0, FE_OMP_C_PRIVATE, 1, 2);
		check_clause(omp->split_inner, 3, FE_OMP_C_REDUCTION, 1, 2);
		CHECK(omp->split_inner->body == omp->body);
		CHECK_U64(omp->split_inner->body->kind, FE_S_COMPOUND);
		CHECK(omp->split_inner->loop == NULL);
	}

	fe_test_close(&scase.unit);
}

/*
 * The cases 3 and 4: parallel masked and parallel master.
 */
static void
test_parallel_masked(void)
{
	struct split_case scase;
	struct fe_omp *omp;
	const struct fe_omp_clause *clause;
	struct fe_symbol *a;
	struct fe_symbol *b;
	struct fe_symbol *d;
	int status;

	/* Expected from [OMP52] 17.2: masked accepts no data-sharing clause, so the parallel construct takes them all and only filter goes to masked; nothing is shared. */
	status = open_case(&scase, "#pragma omp parallel masked private(a) firstprivate(b) reduction(+:d) filter(1)\n{ g(); }");
	if (status != 0)
		return;

	CHECK_U64(fe_test_error_count(&scase.unit), 0);
	omp = first_omp(scase.body);
	a = local_symbol(scase.body, 1);
	b = local_symbol(scase.body, 2);
	d = local_symbol(scase.body, 4);
	CHECK(omp != NULL);
	if (omp != NULL && omp->split_outer != NULL && omp->split_inner != NULL) {
		CHECK_U64(omp->split_outer->kind, FE_OMP_PARALLEL);
		CHECK_U64(omp->split_inner->kind, FE_OMP_MASKED);
		CHECK_U64(omp->split_outer->clause_count, 3);
		clause = check_clause(omp->split_outer, 0, FE_OMP_C_PRIVATE, 1, 1);
		check_item_is(clause, 0, a);
		clause = check_clause(omp->split_outer, 1, FE_OMP_C_FIRSTPRIVATE, 1, 1);
		check_item_is(clause, 0, b);
		clause = check_clause(omp->split_outer, 2, FE_OMP_C_REDUCTION, 1, 1);
		check_item_is(clause, 0, d);
		CHECK_U64(omp->split_inner->clause_count, 1);
		check_clause(omp->split_inner, 0, FE_OMP_C_FILTER, 0, 2);

		/* The shadows of the data-sharing clauses stay with the parallel leaf. */
		CHECK_U64(omp->split_outer->own.count, 3);
		CHECK_U64(omp->split_inner->own.count, 0);
		CHECK_U64(omp->split_inner->master_spelling, 0);
	}

	fe_test_close(&scase.unit);

	/* Expected from [OMP52] 10.5 (master is the deprecated synonym of masked) and 17.2: the inner leaf is masked, spelled master, with no clause. */
	status = open_case(&scase, "#pragma omp parallel master\n{ g(); }");
	if (status != 0)
		return;

	CHECK_U64(fe_test_error_count(&scase.unit), 0);
	omp = first_omp(scase.body);
	CHECK(omp != NULL);
	if (omp != NULL && omp->split_outer != NULL && omp->split_inner != NULL) {
		CHECK_U64(omp->split_inner->kind, FE_OMP_MASKED);
		CHECK_U64(omp->split_inner->master_spelling, 1);
		CHECK_U64(omp->split_inner->clause_count, 0);
		CHECK_U64(omp->split_outer->clause_count, 0);
		CHECK_U64(omp->split_outer->kind, FE_OMP_PARALLEL);
	}

	fe_test_close(&scase.unit);
}

/*
 * Parses source, gives its first construct a nowait clause by hand, runs
 * the split on a copy and checks the error: one error with the text, the
 * return value -1 and no leaves.
 */
static void
test_split_nowait_by_hand(
	const char *body,
	const char *text)
{
	struct split_case scase;
	struct fe_omp *omp;
	struct fe_omp copy;
	struct fe_omp_clause clause;
	int status;
	int result;

	status = open_case(&scase, body);
	if (status != 0)
		return;

	CHECK_U64(fe_test_error_count(&scase.unit), 0);
	omp = first_omp(scase.body);
	CHECK(omp != NULL);
	if (omp != NULL) {
		copy = *omp;
		memset(&clause, 0, sizeof(clause));
		clause.kind = FE_OMP_C_NOWAIT;
		clause.loc = omp->loc;
		copy.clauses = &clause;
		copy.clause_count = 1;
		copy.split_outer = NULL;
		copy.split_inner = NULL;
		result = fe_omp_split(&scase.unit.ctx, &copy);
		CHECK_I64(result, -1);
		CHECK_U64(fe_test_error_count(&scase.unit), 1);
		CHECK(fe_test_diag_contains(&scase.unit, text) != 0);
		CHECK(copy.split_outer == NULL);
	}

	fe_test_close(&scase.unit);
}

/*
 * Parses a parallel for, gives a copy of its construct a canonical loop
 * description by hand, splits the copy and checks that the inner leaf holds
 * the same description (a pointer, not a copy of it).
 */
static void
test_loop_pointer(void)
{
	struct split_case scase;
	struct fe_omp *omp;
	struct fe_omp copy;
	struct fe_omp_loop description;
	int status;
	int result;

	status = open_case(&scase, "#pragma omp parallel for" LOOP);
	if (status != 0)
		return;

	omp = first_omp(scase.body);
	CHECK(omp != NULL);
	if (omp != NULL) {
		copy = *omp;
		memset(&description, 0, sizeof(description));
		copy.loop = &description;
		copy.split_outer = NULL;
		copy.split_inner = NULL;
		result = fe_omp_split(&scase.unit.ctx, &copy);
		CHECK_I64(result, 0);
		CHECK(copy.split_inner != NULL);
		if (copy.split_inner != NULL)
			CHECK(copy.split_inner->loop == &description);
	}

	fe_test_close(&scase.unit);
}

/*
 * The case 5: nowait on a combined construct.
 */
static void
test_nowait(void)
{
	struct split_case scase;
	struct fe_omp *omp;
	int status;

	/* Expected from [OMP52] 17.4 (a combined parallel construct cannot take nowait): one error naming the directive, and no split. */
	status = open_case(&scase, "#pragma omp parallel for nowait" LOOP);
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&scase.unit), 1);
		CHECK(fe_test_diag_contains(&scase.unit, "'nowait' cannot appear on 'parallel for'") != 0);
		omp = first_omp(scase.body);
		CHECK(omp != NULL);
		if (omp != NULL) {
			CHECK(omp->split_outer == NULL);
			CHECK(omp->split_inner == NULL);
		}

		fe_test_close(&scase.unit);
	}

	status = open_case(&scase, "#pragma omp parallel sections nowait\n{\n#pragma omp section\ng();\n}");
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&scase.unit), 1);
		CHECK(fe_test_diag_contains(&scase.unit, "'nowait' cannot appear on 'parallel sections'") != 0);
		omp = first_omp(scase.body);
		CHECK(omp != NULL);
		if (omp != NULL)
			CHECK(omp->split_outer == NULL);

		fe_test_close(&scase.unit);
	}

	/* masked and master take no nowait clause at all, so the reader stops them before the split is run. */
	status = open_case(&scase, "#pragma omp parallel masked nowait\n{ g(); }");
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&scase.unit), 1);
		CHECK(fe_test_diag_contains(&scase.unit, "nowait") != 0);
		omp = first_omp(scase.body);
		CHECK(omp != NULL);
		if (omp != NULL)
			CHECK(omp->split_outer == NULL);

		fe_test_close(&scase.unit);
	}

	/* The split itself names the masked and master spellings: a nowait clause is put on a parsed construct by hand. */
	test_split_nowait_by_hand("#pragma omp parallel masked\n{ g(); }", "'nowait' cannot appear on 'parallel masked'");
	test_split_nowait_by_hand("#pragma omp parallel master\n{ g(); }", "'nowait' cannot appear on 'parallel master'");

	/* Expected from [OMP52] 11.5 (for accepts nowait): the clause on for alone is fine. */
	status = open_case(&scase, "#pragma omp for nowait" LOOP);
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		fe_test_close(&scase.unit);
	}
}

/*
 * The cases 6, 7 and 8: the shared clause added to the outer leaf.
 */
static void
test_added_shared(void)
{
	struct split_case scase;
	struct fe_omp *omp;
	const struct fe_omp_clause *clause;
	struct fe_symbol *x;
	int status;

	/* Expected from [OMP52] 17.2 and 5.4.4: x is in firstprivate and lastprivate, so the parallel construct shares it once. */
	status = open_case(&scase, "#pragma omp parallel for firstprivate(x) lastprivate(x)" LOOP);
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		omp = first_omp(scase.body);
		x = local_symbol(scase.body, 6);
		CHECK(omp != NULL);
		if (omp != NULL && omp->split_outer != NULL && omp->split_inner != NULL) {
			CHECK_U64(omp->split_outer->clause_count, 1);
			clause = check_clause(omp->split_outer, 0, FE_OMP_C_SHARED, 1, 1);
			check_item_is(clause, 0, x);
			CHECK_U64(omp->split_inner->clause_count, 2);
		}

		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 17.2 and 5.4: x is already shared by the user, so none is added, and x is in two data-sharing clauses: one error. */
	status = open_case(&scase, "#pragma omp parallel for shared(x) reduction(+:x)" LOOP);
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&scase.unit), 1);
		CHECK(fe_test_diag_contains(&scase.unit, "'x' appears in more than one data-sharing clause") != 0);
		omp = first_omp(scase.body);
		CHECK(omp != NULL);
		if (omp != NULL && omp->split_outer != NULL) {
			CHECK_U64(omp->split_outer->clause_count, 1);
			CHECK_U64(omp->split_outer->clauses[0].item_count, 1);
		}

		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 17.2: private is not shared on the parallel construct, so the outer leaf has no clause. */
	status = open_case(&scase, "#pragma omp parallel for private(a)" LOOP);
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		omp = first_omp(scase.body);
		CHECK(omp != NULL);
		if (omp != NULL && omp->split_outer != NULL && omp->split_inner != NULL) {
			CHECK_U64(omp->split_outer->clause_count, 0);
			CHECK(omp->split_outer->clauses == NULL);
			CHECK_U64(omp->split_inner->clause_count, 1);
		}

		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 3.4 (if with the parallel modifier): the clause goes to the parallel construct with the modifier kept. */
	status = open_case(&scase, "#pragma omp parallel for if(parallel: n)" LOOP);
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		omp = first_omp(scase.body);
		CHECK(omp != NULL);
		if (omp != NULL && omp->split_outer != NULL && omp->split_inner != NULL) {
			CHECK_U64(omp->split_outer->clause_count, 1);
			clause = check_clause(omp->split_outer, 0, FE_OMP_C_IF, 0, 1);
			CHECK(clause != NULL && clause->modifiers == 1);
			CHECK_U64(omp->split_inner->clause_count, 0);
		}

		fe_test_close(&scase.unit);
	}
}

/*
 * The case 9: the symbols the directive declared go to the leaf that
 * privatizes them.
 */
static void
test_own(void)
{
	struct split_case scase;
	struct fe_omp *omp;
	struct fe_symbol *shadow;
	struct fe_symbol *y;
	struct fe_symbol *a;
	struct fe_symbol *i;
	int status;

	/*
	 * Expected from [OMP52] 5.1.1, 5.4.1 and 17.2: a is private to the for construct with
	 * the iteration variable; y is named by the default(private) of the parallel construct.
	 */
	status = open_case(&scase, "#pragma omp parallel for private(a) default(private)\nfor (i = 0; i < 8; i++) y = a;");
	if (status != 0)
		return;

	CHECK_U64(fe_test_error_count(&scase.unit), 0);
	omp = first_omp(scase.body);
	a = local_symbol(scase.body, 1);
	i = local_symbol(scase.body, 0);
	y = local_symbol(scase.body, 7);
	CHECK(omp != NULL);
	if (omp != NULL && omp->split_outer != NULL && omp->split_inner != NULL) {
		CHECK_U64(omp->own.count, 3);

		/* The inner leaf: the clause's shadow of a, then the shadow of the iteration variable. */
		CHECK_U64(omp->split_inner->own.count, 2);
		CHECK(omp->split_inner->clauses[0].items[0].shadow == omp->split_inner->own.symbols[0]);
		CHECK(omp->split_inner->own.symbols[0]->shadowed == a);
		shadow = for_init_symbol(omp->split_inner->body);
		CHECK(shadow != NULL);
		CHECK(omp->split_inner->own.symbols[1] == shadow);
		if (shadow != NULL)
			CHECK(shadow->shadowed == i);

		/* The outer leaf: the deferred shadow of y. */
		CHECK_U64(omp->split_outer->own.count, 1);
		CHECK(omp->split_outer->own.symbols[0]->shadowed == y);
	}

	fe_test_close(&scase.unit);

	/* Expected from [OMP52] 5.4.1 (default(none) reports a variable once per construct): the report set goes with the parallel leaf, the one with the default clause. */
	status = open_case(&scase, "#pragma omp parallel for default(none)\nfor (i = 0; i < 8; i++) y = 1;");
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&scase.unit), 1);
		omp = first_omp(scase.body);
		CHECK(omp != NULL);
		if (omp != NULL && omp->split_outer != NULL && omp->split_inner != NULL) {
			CHECK_U64(omp->none_reported.count, 1);
			CHECK_U64(omp->split_outer->none_reported.count, 1);
			CHECK_U64(omp->split_inner->none_reported.count, 0);
			CHECK(omp->split_outer->none_reported.symbols[0] == omp->none_reported.symbols[0]);
		}

		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 5.4.3, 5.4.4 and 17.2: with parallel masked the parallel construct owns the shadows (private, and the copy default(firstprivate) makes), masked none. */
	status = open_case(&scase, "#pragma omp parallel masked private(a) default(firstprivate)\ny = a;");
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		omp = first_omp(scase.body);
		CHECK(omp != NULL);
		if (omp != NULL && omp->split_outer != NULL && omp->split_inner != NULL) {
			CHECK_U64(omp->split_outer->own.count, 2);
			CHECK_U64(omp->split_inner->own.count, 0);
			CHECK_U64(omp->split_outer->implicit_firstprivate.count, 1);
			CHECK_U64(omp->split_inner->implicit_firstprivate.count, 0);
			CHECK(omp->split_outer->implicit_firstprivate.symbols[0] == omp->split_outer->own.symbols[1]);
		}

		fe_test_close(&scase.unit);
	}
}

/*
 * The case 11: constructs that are not combined are not split.
 */
static void
test_not_combined(void)
{
	struct split_case scase;
	struct fe_omp *omp;
	int status;

	/* Expected from [OMP52] 17.2: only the combined constructs have leaves. */
	status = open_case(&scase, "#pragma omp parallel\n{ g(); }");
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		omp = first_omp(scase.body);
		CHECK(omp != NULL);
		if (omp != NULL) {
			CHECK(omp->split_outer == NULL);
			CHECK(omp->split_inner == NULL);
		}

		fe_test_close(&scase.unit);
	}

	status = open_case(&scase, "#pragma omp for" LOOP);
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		omp = first_omp(scase.body);
		CHECK(omp != NULL);
		if (omp != NULL) {
			CHECK(omp->split_outer == NULL);
			CHECK(omp->split_inner == NULL);
		}

		fe_test_close(&scase.unit);
	}

	status = open_case(&scase, "#pragma omp sections\n{\n#pragma omp section\ng();\n}");
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		omp = first_omp(scase.body);
		CHECK(omp != NULL);
		if (omp != NULL) {
			CHECK(omp->split_outer == NULL);
			CHECK(omp->split_inner == NULL);
		}

		fe_test_close(&scase.unit);
	}

	status = open_case(&scase, "#pragma omp masked\n{ g(); }");
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		omp = first_omp(scase.body);
		CHECK(omp != NULL);
		if (omp != NULL)
			CHECK(omp->split_outer == NULL);

		fe_test_close(&scase.unit);
	}
}

/*
 * The leaves of a combined construct inside another construct hang off the
 * right parents.
 */
static void
test_nested(void)
{
	struct split_case scase;
	struct fe_omp *omp;
	struct fe_omp *combined;
	int status;

	/* Expected from [OMP52] 17.2 and 10.1: the leaves of a combined construct inside a parallel construct are linked to the parallel construct as the combined one was. */
	status = open_case(&scase, "#pragma omp parallel\n{\n#pragma omp parallel for" LOOP "\n}");
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		omp = first_omp(scase.body);
		CHECK(omp != NULL);
		if (omp != NULL && omp->body != NULL && omp->body->item_count == 1) {
			combined = omp->body->items[0]->omp;
			CHECK(combined != NULL && combined->kind == FE_OMP_PARALLEL_FOR);
			if (combined != NULL && combined->split_outer != NULL) {
				CHECK(combined->parent == omp);
				CHECK(combined->split_outer->parent == omp);
				CHECK(combined->split_inner->parent == combined->split_outer);
				CHECK(combined->split_outer->scope_depth > omp->scope_depth);
			}
		}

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

	test_parallel_for();
	test_parallel_sections();
	test_parallel_masked();
	test_loop_pointer();
	test_nowait();
	test_added_shared();
	test_own();
	test_not_combined();
	test_nested();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_omp_split");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
