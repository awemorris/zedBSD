/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the OpenMP entries of statements, block items and external
 * declarations, the directive and clause syntax, the recovery after errors,
 * the construct scopes and shadows, and the implicit binding of
 * default(private), default(firstprivate) and default(none) ([OMP52] 3.1,
 * 4.3, 5.1.1, 5.4.1, 10.1, 11.1, 11.3, 11.5, 10.5, 15.2, 15.3.1, 15.8.4,
 * 15.8.5, 8.2, 17.3).
 *
 * Each source is opened with fe_test_open (FE_TEST_NO_CODEGEN unless
 * stated) and openmp is set in both pp_options and options before the first
 * token is read; a C99 or later case sets the standard and initializes the
 * lexer again. The body of f is dumped with fe_stmt_dump and compared with
 * a tree written by hand. A case that a later checking pass turns into an
 * error does not count errors; it only checks that its own diagnostics are
 * absent and the tree. Every accepted case uses input that every later pass
 * accepts too (a canonical loop of int i, the right atomic forms, no nowait
 * on a combined construct, right nesting).
 *
 * Cases to write, each with its expected values derived from the
 * specification or by hand (never from the compiler's output):
 * 1. "#pragma omp parallel" then "{ g(); }": (omp parallel item (block
 *    ...)), no error.
 * 2. A barrier after an if statement: a separate block item.
 * 3. parallel for after "if (n) { }": the next item is (omp parallel-for
 *    item (for ...)).
 * 4. A barrier before "}": the last item of the inner block.
 * 5. A barrier between the then statement and else: one error "OpenMP
 *    directive cannot appear here".
 * 6. _Pragma("omp barrier") inside an expression (C99): one error, the
 *    same.
 * 7. A barrier after a label (C17): the label's statement is (omp barrier
 *    label -); errors not counted.
 * 8. A barrier as the then statement: (omp barrier substmt -), then the
 *    next item; errors not counted.
 * 9. A barrier as the body of parallel: (omp barrier body -).
 * 10. parallel followed by a declaration (C99): "expected a statement after
 *     the OpenMP directive", the declaration is read.
 * 11. A barrier at the end of the file: "OpenMP directive 'barrier' cannot
 *     appear at file scope".
 * 12. A file that ends inside a body after a barrier: two errors, the
 *     pragma diagnosed once.
 * 13. "barrier nowait" then "x = 1;": one error, x = 1 stays an item.
 * 14. parallel before "}" then another function h: one error, h is
 *     declared.
 * 15. threadprivate(undeclared) at file scope then "int w;": one error (not
 *     supported), w is int.
 * 16. C89: a barrier between declarations: "a declaration after a statement
 *     is not allowed in C90".
 * 17. C89: a parallel construct between declarations: the same error.
 * 18. C89: an unknown directive between declarations: only the unknown
 *     directive error.
 * 19. C23: a label, a barrier and a declaration: the tree of 7 (the
 *     shortcut to a null statement is not taken for an omp pragma); the
 *     same tree in C17.
 * 20. C23: a label before a declaration with no pragma: as before.
 * 21. num_threads(sizeof("ab")): no error, the clause holds the sizeof
 *     expression.
 * 22. Every directive of the supported set alone and with each clause: the
 *     dump of each, no error.
 * 23. Combined constructs with clauses of both leaves, parallel master,
 *     parallel masked filter(1): kind and clause order, no error.
 * 24. Unsupported directives (task, simd, for simd, parallel loop, ordered,
 *     target) and clauses (copyin, collapse, linear, allocate,
 *     schedule(simd: static), lastprivate(conditional: x), reduction(task,
 *     +: x), atomic compare): one error each; the associated statement
 *     stays an ordinary statement.
 * 25. Unknown directive and unknown clause: "unknown OpenMP directive
 *     'foo'", "clause 'foo' cannot appear on directive 'parallel'".
 * 26. Repeated clauses, two atomic clauses, two memory orders, read with
 *     capture, both monotonic and nonmonotonic: one error each.
 * 27. requires inside a function, parallel at file scope, section outside
 *     sections: one error each.
 * 28. num_threads(0), num_threads(-1), num_threads(1.5), schedule(dynamic,
 *     0), schedule(auto, 4), default(foo), proc_bind(x), reduction(foo: x),
 *     if(task: n): one error each.
 * 29. private(nosuch) and private(g) for a function g: "undeclared
 *     identifier 'nosuch'", "'g' is not a variable".
 * 30. critical(lk), critical, critical hint(0), critical(lk) hint(1): no
 *     error (name lk or none); critical hint(1): one error.
 * 31. flush, flush acquire, flush(x, y): no error; flush relaxed, flush
 *     release (x): one error each.
 * 32. atomic with x++ gets (atomic update); atomic update capture gets
 *     (atomic capture).
 * 33. requires atomic_default_mem_order(acq_rel) at file scope, then atomic
 *     read: the clause (mem_order acq_rel implicit) is added, no error.
 * 34. requires given twice with different orders, requires
 *     unified_shared_memory, atomic_default_mem_order(acquire) and
 *     (release): one error each.
 * 35. sections with an undirected first sequence, a section of two
 *     statements and an empty last section: three section statements; the
 *     body of each FE_S_OMP is omp->body.
 * 36. sections followed by a statement that is not "{": "expected '{' after
 *     the sections directive".
 * 37. "section nowait": one error (extra tokens).
 * 38. "barrier )": one error (extra tokens).
 * 39. Commas between clauses: no error.
 * 40. num_threads(NT) with "#define NT 4": the clause holds 4.
 * 41. The inputs of 1 to 4 with openmp 0: the trees as before, no error.
 * 42. A construct scope: "int i;", parallel with "{ int i; i = 1; }", then
 *     "i = 2;": no error and the scope depth is back.
 * 43. num_threads(2, 3), if(n, 1), schedule(dynamic, 2, 3): one error each
 *     ("expected ')'"), the statement is read.
 * 44. reduction(+: a[0:10]): "OpenMP clause 'reduction' with an array
 *     section is not supported".
 * 45. stmt->body equals stmt->omp->body for the trees of 1 and 9; NULL for
 *     a barrier.
 * 46. C99 goto into a block of a parallel construct that declares a
 *     variable length array: the existing "jump into the scope of a
 *     variable length array" error is given; errors not counted.
 * 47. FE_TEST_SYNTAX_ONLY: clauses with expressions and critical hint(1)
 *     give no error.
 * S1. Shadows: parallel for over an outer "int i": the for init uses a
 *     shadow (own holds it) and "i = 5;" after the loop the outer i.
 * S2. for inside parallel over the outer i: the shadow is in the for
 *     construct's own, the parallel's own is empty.
 * S3. parallel private(x): x inside is the shadow, after the construct the
 *     original.
 * S4. firstprivate(x) lastprivate(x): one shadow shared by both items.
 * S5. for with a declaration in its init (C99): own is empty.
 * S6. for private(i) over i: one shadow (the clause's).
 * S7. A _Thread_local loop variable (C11): "the loop iteration variable 't'
 *     cannot be threadprivate", own empty.
 * S8. default(private) and two uses of x: the same deferred shadow, own
 *     holds one, implicit_firstprivate empty.
 * S9. default(firstprivate): own and implicit_firstprivate hold the same
 *     shadow.
 * S10. default(none) and two uses of x: one error.
 * S11. default(none) shared(x): no error, x is the original.
 * S12. default(private) and a file scope variable: "must be listed in a
 *      data-sharing clause".
 * S13. Outer default(firstprivate), inner default(shared): the inner x is
 *      the outer deferred shadow.
 * S14. Outer default(private), inner private(x): the inner shadow's
 *      original is the original x; the outer own is empty.
 * S15. default(private) num_threads(n): n in the clause is the original, n
 *      inside a deferred shadow.
 * S16. Outer default(none), inner firstprivate(x): one error; inner
 *      private(x): none.
 * S17. default(none) and __func__: no error.
 * S18. An undeclared loop variable: only the usual undeclared identifier
 *      error.
 * S19. firstprivate of a const int: the shadow has the same type pointer.
 * S20. default(private) around sections: both uses of x are the parallel's
 *      deferred shadow.
 * S21. parallel for lastprivate(i): one shadow, the for init uses the
 *      item's shadow.
 * S22. original_depth of a body variable: 1 (file scope 0, the parameters
 *      and the body share depth 1).
 * S23. openmp 0 with the inputs of S1, S8 and S10: as before.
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
 * The declarations every case starts with, then the head of f.  The loop
 * variable i, the atomic variables x, v and the reduction variable s are
 * ints.
 */
#define PRELUDE "int n, x, y, v, i, s, a[10];\nvoid g(void);\nvoid f(void)\n{\n"

/* The end of f. */
#define POSTLUDE "\n}\n"

/*
 * The source of the case under construction, in one buffer: the capacity is
 * far above every case, and a longer one is a failure of the test itself.
 */
static char source_text[8192];

/*
 * Builds the source "PRELUDE body POSTLUDE" in source_text and returns it.
 */
static const char *
make_source(
	const char *body)
{
	size_t length;

	/* The text must fit the buffer. */
	length = strlen(PRELUDE) + strlen(body) + strlen(POSTLUDE) + 1;
	CHECK(length < sizeof(source_text));
	if (length >= sizeof(source_text))
		return "";

	strcpy(source_text, PRELUDE);
	strcat(source_text, body);
	strcat(source_text, POSTLUDE);

	/* Succeeded: the source. */
	return source_text;
}

/*
 * Opens source under standard with openmp on (or off) in both option
 * structures, before any token is read, and the lexer made again for the
 * standard.  Returns 0, or -1 when the unit did not open.
 */
static int
open_case(
	struct fe_test_unit *unit,
	const char *source,
	unsigned flags,
	enum fe_standard standard,
	int openmp)
{
	int status;

	/* The unit opens as C90. */
	status = fe_test_open(unit, "x86_64", source, flags);
	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	/* The preprocessor reads its options when it scans, so they are set before the first token. */
	unit->options.standard = standard;
	unit->pp_options.standard = PP_STD_C89;
	if (standard == FE_STD_C99)
		unit->pp_options.standard = PP_STD_C99;
	if (standard == FE_STD_C11)
		unit->pp_options.standard = PP_STD_C11;
	if (standard == FE_STD_C17)
		unit->pp_options.standard = PP_STD_C17;
	if (standard == FE_STD_C23)
		unit->pp_options.standard = PP_STD_C23;

	unit->pp_options.openmp = openmp;
	unit->options.openmp = openmp;
	fe_lexer_init(&unit->ctx.lexer, unit->pp, &unit->ctx.arena, unit->target, &unit->options, &unit->diag);

	/* Succeeded: the unit is ready. */
	return 0;
}

/*
 * Parses source (the text of a whole translation unit) and checks the dump
 * of the body of f, the number of errors (not checked when errors is
 * negative), a text that must be in the diagnostics and one that must not
 * (each NULL for none).
 */
static void
check_unit(
	const char *source,
	enum fe_standard standard,
	unsigned flags,
	int openmp,
	const char *expected,
	long errors,
	const char *present,
	const char *absent)
{
	struct fe_test_unit unit;
	struct zc_buf dump;
	const struct fe_stmt *body;
	int status;

	/* Opens and parses the unit. */
	status = open_case(&unit, source, flags, standard, openmp);
	if (status != 0)
		return;

	fe_test_parse(&unit);

	/* The tree of the body of f, when the case gives one. */
	if (expected != NULL) {
		body = fe_test_function_body(&unit, "f");
		CHECK(body != NULL);
		if (body != NULL) {
			zc_buf_init(&dump);
			fe_stmt_dump(body, &dump);
			zc_buf_putc(&dump, 0);
			CHECK_STR((const char *)dump.data, expected);
			zc_buf_free(&dump);
		}
	}

	/* The errors and the diagnostics. */
	if (errors >= 0)
		CHECK_U64(fe_test_error_count(&unit), (unsigned long)errors);

	if (present != NULL)
		CHECK(fe_test_diag_contains(&unit, present) != 0);

	if (absent != NULL)
		CHECK(fe_test_diag_contains(&unit, absent) == 0);

	fe_test_close(&unit);
}

/*
 * Parses the function body body (PRELUDE and POSTLUDE around it) as C17.
 */
static void
check_body(
	const char *body,
	const char *expected,
	long errors,
	const char *present,
	const char *absent)
{
	check_unit(make_source(body), FE_STD_C17, FE_TEST_NO_CODEGEN, 1, expected, errors, present, absent);
}

/*
 * The cases 1 to 4: where a directive stands among block items.
 */
static void
test_block_items(void)
{
	/* Expected from [OMP52] 3.1 and 10.1: a parallel construct is a block item whose associated statement is the block. */
	check_body("#pragma omp parallel\n{ g(); }",
		   "(block (omp parallel item (block (expr (call (convert <pointer to function(void) returning void> g))))))", 0, NULL, NULL);

	/* Expected from [OMP52] 15.3.1: a barrier is a stand-alone directive, so the statement after it is the next item, not its body. */
	check_body("if (n) x = 1;\n#pragma omp barrier\ny = 2;",
		   "(block (if n (expr (= x 1))) (omp barrier item -) (expr (= y 2)))", 0, NULL, NULL);

	/* Expected from [OMP52] 17.3 and 11.5.1: the construct after an if statement is an item of its own with the loop as its statement. */
	check_body("if (n) { }\n#pragma omp parallel for\nfor (i = 0; i < n; i++) g();",
		   "(block (if n (block)) (omp parallel-for item (for (= i 0) (< i n) (post++ i) (expr (call (convert <pointer to function(void) returning void> g))))))", 0, NULL, NULL);

	/* Expected from [OMP52] 3.1: a directive before the closing brace of a block is the last item of that block. */
	check_body("{ g();\n#pragma omp barrier\n}",
		   "(block (block (expr (call (convert <pointer to function(void) returning void> g))) (omp barrier item -)))", 0, NULL, NULL);
}

/*
 * The cases 5 and 6: a directive where no item or statement starts.
 */
static void
test_misplaced(void)
{
	/* Expected from [OMP52] 3.1: a directive between the then statement and else is in the middle of a statement, so it is an error. */
	check_body("if (n) x = 1;\n#pragma omp barrier\nelse x = 2;",
		   NULL, 1, "OpenMP directive cannot appear here", NULL);

	/* Expected from [OMP52] 3.1 and [C99] 6.10.9: a _Pragma inside an expression gives a directive in the middle of an expression, an error. */
	check_unit(make_source("x = _Pragma(\"omp barrier\") 1;"), FE_STD_C99, FE_TEST_NO_CODEGEN, 1,
		   NULL, 1, "OpenMP directive cannot appear here", NULL);
}

/*
 * The cases 7 to 9: a stand-alone directive as a labeled statement, a
 * substatement and a body.  Also a directive after the attributes of a
 * substatement.
 */
static void
test_places(void)
{
	/* Expected from [OMP52] 3.1: a barrier after a label is the label's statement, at the place "label"; the position error is for a later check. */
	check_body("L:\n#pragma omp barrier\nx = 1;",
		   "(block (label L (omp barrier label -)) (expr (= x 1)))", -1, NULL, "OpenMP directive cannot appear here");

	/* Expected from [OMP52] 3.1: a barrier as the substatement of an if is its then statement, at the place "substmt"; the next statement is the next item. */
	check_body("if (n)\n#pragma omp barrier\nx = 1;",
		   "(block (if n (omp barrier substmt -)) (expr (= x 1)))", -1, NULL, "OpenMP directive cannot appear here");

	/* Attributes before the directive change nothing: it stands where the statement they begin does. */
	check_body("if (n) __attribute__((unused))\n#pragma omp barrier\nx = 1;",
		   "(block (if n (omp barrier substmt -)) (expr (= x 1)))", -1, NULL, "OpenMP directive cannot appear here");
	check_body("if (n) __attribute__((unused))\n#pragma omp parallel\nx = 1;",
		   "(block (if n (omp parallel substmt (expr (= x 1)))))", 0, NULL, "OpenMP directive cannot appear here");

	/* Expected from [OMP52] 4.3: the statement of a parallel construct may be another directive; it is the body, at the place "body". */
	check_body("#pragma omp parallel\n#pragma omp barrier",
		   "(block (omp parallel item (omp barrier body -)))", 0, NULL, NULL);
}

/*
 * The cases 10 to 15: errors and what is still read after them.
 */
static void
test_recovery(void)
{
	struct fe_test_unit unit;
	const char *text;
	int status;

	/* Expected from [OMP52] 4.3: a declaration is not a statement, so it cannot be the statement of a construct; it is read as the next item. */
	check_unit(make_source("#pragma omp parallel\nint z = n;\nz = 1;"), FE_STD_C99, FE_TEST_NO_CODEGEN, 1,
		   "(block (omp parallel item -) <decl z : int = init> (expr (= z 1)))", 1,
		   "expected a statement after the OpenMP directive", NULL);

	/* Expected from [OMP52] 3.1: a stand-alone directive between external declarations is not a declaration; at file scope it is one error. */
	check_unit("void f(void) { }\n#pragma omp barrier\n", FE_STD_C17, FE_TEST_NO_CODEGEN, 1,
		   NULL, 1, "OpenMP directive 'barrier' cannot appear at file scope", NULL);

	/* Expected from [OMP52] 3.1: a file that ends inside a body gives the missing brace and, after it, the directive once at file scope. */
	check_unit("int x;\nvoid f(void) { x = 1;\n#pragma omp barrier\n", FE_STD_C17, FE_TEST_NO_CODEGEN, 1,
		   NULL, 2, "expected '}' at the end of the input", "OpenMP directive cannot appear here");

	/* Expected from [OMP52] 15.3.1: a barrier takes no nowait clause; the next statement stays an item. */
	check_body("#pragma omp barrier nowait\nx = 1;",
		   "(block (omp barrier item -) (expr (= x 1)))", 1,
		   "clause 'nowait' cannot appear on directive 'barrier'", NULL);

	/* Expected from [OMP52] 4.3: a parallel before the closing brace has no statement; the next function is declared. */
	status = open_case(&unit, "void g(void);\nvoid f(void) { g();\n#pragma omp parallel\n}\nint h(void) { return 0; }\n",
			   FE_STD_C17, FE_TEST_NO_CODEGEN, 1);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 1);
		CHECK(fe_test_diag_contains(&unit, "expected a statement after the OpenMP directive") != 0);
		text = fe_test_type_of(&unit, "h");
		CHECK(strstr(text, "returning int") != NULL);
		fe_test_close(&unit);
	}

	/* Expected from [OMP52] 5.2: threadprivate is not supported in this part, so the line is one error and the declaration after it is read. */
	status = open_case(&unit, "void f(void) { }\n#pragma omp threadprivate(undeclared)\nint w;\n",
			   FE_STD_C17, FE_TEST_NO_CODEGEN, 1);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 1);
		CHECK(fe_test_diag_contains(&unit, "OpenMP directive 'threadprivate' is not supported") != 0);
		text = fe_test_type_of(&unit, "w");
		CHECK_STR(text, "int");
		fe_test_close(&unit);
	}
}

/*
 * The cases 16 to 20: C90 declarations after directives, and C23 labels.
 */
static void
test_standards(void)
{
	/* Expected from [C90] 6.6.2: a barrier is a statement, so a declaration after it is an error. */
	check_unit(make_source("int a;\n#pragma omp barrier\nint b;"), FE_STD_C89, FE_TEST_NO_CODEGEN, 1,
		   NULL, 1, "a declaration after a statement is not allowed in C90", NULL);

	/* Expected from [C90] 6.6.2: a parallel construct is a statement too. */
	check_unit(make_source("int a;\n#pragma omp parallel\n{}\nint b;"), FE_STD_C89, FE_TEST_NO_CODEGEN, 1,
		   NULL, 1, "a declaration after a statement is not allowed in C90", NULL);

	/* Expected from [OMP52] 3.1: an unknown directive makes no statement, so the declaration after it is allowed and the only error is the directive. */
	check_unit(make_source("int a;\n#pragma omp foo\nint b;"), FE_STD_C89, FE_TEST_NO_CODEGEN, 1,
		   NULL, 1, "unknown OpenMP directive 'foo'", "a declaration after a statement");

	/* Expected from [C23] 6.8.2 and [OMP52] 3.1: a label followed by a directive labels the directive in C23 as in C17; the declaration after it is the next item. */
	check_unit(make_source("L:\n#pragma omp barrier\nint z = 0;"), FE_STD_C23, FE_TEST_NO_CODEGEN, 1,
		   "(block (label L (omp barrier label -)) <decl z : int = init>)", -1, NULL, "OpenMP directive cannot appear here");
	check_unit(make_source("L:\n#pragma omp barrier\nint z = 0;"), FE_STD_C17, FE_TEST_NO_CODEGEN, 1,
		   "(block (label L (omp barrier label -)) <decl z : int = init>)", -1, NULL, "OpenMP directive cannot appear here");

	/* Expected from [C23] 6.8.3: without a directive a C23 label before a declaration labels a null statement. */
	check_unit(make_source("L:\nint z = 0;"), FE_STD_C23, FE_TEST_NO_CODEGEN, 1,
		   "(block (label L (null)) <decl z : int = init>)", 0, NULL, NULL);
}

/*
 * The case 21: a string literal in a clause expression.
 */
static void
test_string_in_clause(void)
{
	/* Expected from [OMP52] 3.1: clause arguments are C expressions, sizeof("ab") included; it is an integer, so num_threads takes it. */
	check_body("#pragma omp parallel num_threads(sizeof(\"ab\"))\ng();",
		   "(block (omp parallel item (num_threads 3) (expr (call (convert <pointer to function(void) returning void> g)))))", 0, NULL, NULL);
}

/*
 * One accepted directive line: the source after PRELUDE and the dump of
 * the single item the body of f holds.
 */
struct accepted {
	const char *body;
	const char *expected;
};

/* The loop that follows a directive of a loop construct, and its dump. */
#define LOOP "\nfor (i = 0; i < n; i++) g();"
#define LOOP_DUMP "(for (= i 0) (< i n) (post++ i) (expr (call (convert <pointer to function(void) returning void> g))))"

/* The statement g(); and its dump. */
#define CALL "\ng();"
#define CALL_DUMP "(expr (call (convert <pointer to function(void) returning void> g)))"

/*
 * The lines of case 22: every directive of the supported set alone, then
 * every clause once.  Each line is valid for every later check (a
 * canonical loop of the int i, the right forms of atomic, nothing nested).
 *
 * Expected from [OMP52] 10.1 (parallel), 11.5.1 (for), 11.3 (sections),
 * 11.1 (single), 10.5 (masked and master), 15.2 (critical), 15.8.4
 * (atomic), 15.3.1 (barrier), 15.8.5 (flush), 17.3 (the combined names) and
 * the clause sections 3.4, 10.1.2, 5.4.1, 5.4.2 to 5.4.5, 5.5.8, 10.1.4,
 * 11.5.3, 10.3, 15.6, 10.5.1, 15.1.2 and 15.8.1 to 15.8.4.
 */
static const struct accepted accepted_lines[] = {
	{"#pragma omp parallel" CALL, "(block (omp parallel item " CALL_DUMP "))"},
	{"#pragma omp parallel for" LOOP, "(block (omp parallel-for item " LOOP_DUMP "))"},
	{"#pragma omp parallel sections\n{ g(); }", "(block (omp parallel-sections item (block (omp section body (block " CALL_DUMP ")))))"},
	{"#pragma omp parallel masked" CALL, "(block (omp parallel-masked item " CALL_DUMP "))"},
	{"#pragma omp parallel master" CALL, "(block (omp parallel-master item " CALL_DUMP "))"},
	{"#pragma omp for" LOOP, "(block (omp for item " LOOP_DUMP "))"},
	{"#pragma omp sections\n{ g(); }", "(block (omp sections item (block (omp section body (block " CALL_DUMP ")))))"},
	{"#pragma omp single" CALL, "(block (omp single item " CALL_DUMP "))"},
	{"#pragma omp masked" CALL, "(block (omp masked item " CALL_DUMP "))"},
	{"#pragma omp master" CALL, "(block (omp master item " CALL_DUMP "))"},
	{"#pragma omp critical" CALL, "(block (omp critical item - " CALL_DUMP "))"},
	{"#pragma omp atomic\nx++;", "(block (omp atomic item (atomic update) (expr (post++ x))))"},
	{"#pragma omp barrier", "(block (omp barrier item -))"},
	{"#pragma omp flush", "(block (omp flush item -))"},
	{"#pragma omp parallel if(n)" CALL, "(block (omp parallel item (if n) " CALL_DUMP "))"},
	{"#pragma omp parallel if(parallel: n)" CALL, "(block (omp parallel item (if parallel: n) " CALL_DUMP "))"},
	{"#pragma omp parallel num_threads(2)" CALL, "(block (omp parallel item (num_threads 2) " CALL_DUMP "))"},
	{"#pragma omp parallel default(shared)" CALL, "(block (omp parallel item (default shared) " CALL_DUMP "))"},
	{"#pragma omp parallel default(none)\n{ g(); }", "(block (omp parallel item (default none) (block " CALL_DUMP ")))"},
	{"#pragma omp parallel default(private)" CALL, "(block (omp parallel item (default private) " CALL_DUMP "))"},
	{"#pragma omp parallel default(firstprivate)" CALL, "(block (omp parallel item (default firstprivate) " CALL_DUMP "))"},
	{"#pragma omp parallel private(x)" CALL, "(block (omp parallel item (private x) " CALL_DUMP "))"},
	{"#pragma omp parallel private(x, y)" CALL, "(block (omp parallel item (private x y) " CALL_DUMP "))"},
	{"#pragma omp parallel firstprivate(x)" CALL, "(block (omp parallel item (firstprivate x) " CALL_DUMP "))"},
	{"#pragma omp parallel shared(x)" CALL, "(block (omp parallel item (shared x) " CALL_DUMP "))"},
	{"#pragma omp for lastprivate(s)" LOOP, "(block (omp for item (lastprivate s) " LOOP_DUMP "))"},
	{"#pragma omp parallel reduction(+: s)" CALL, "(block (omp parallel item (reduction + s) " CALL_DUMP "))"},
	{"#pragma omp parallel reduction(-: s)" CALL, "(block (omp parallel item (reduction - s) " CALL_DUMP "))"},
	{"#pragma omp parallel reduction(*: s)" CALL, "(block (omp parallel item (reduction * s) " CALL_DUMP "))"},
	{"#pragma omp parallel reduction(&: s)" CALL, "(block (omp parallel item (reduction & s) " CALL_DUMP "))"},
	{"#pragma omp parallel reduction(|: s)" CALL, "(block (omp parallel item (reduction | s) " CALL_DUMP "))"},
	{"#pragma omp parallel reduction(^: s)" CALL, "(block (omp parallel item (reduction ^ s) " CALL_DUMP "))"},
	{"#pragma omp parallel reduction(&&: s)" CALL, "(block (omp parallel item (reduction && s) " CALL_DUMP "))"},
	{"#pragma omp parallel reduction(||: s)" CALL, "(block (omp parallel item (reduction || s) " CALL_DUMP "))"},
	{"#pragma omp parallel reduction(max: s)" CALL, "(block (omp parallel item (reduction max s) " CALL_DUMP "))"},
	{"#pragma omp parallel reduction(min: s)" CALL, "(block (omp parallel item (reduction min s) " CALL_DUMP "))"},
	{"#pragma omp parallel reduction(default, +: s)" CALL, "(block (omp parallel item (reduction + s) " CALL_DUMP "))"},
	{"#pragma omp parallel proc_bind(primary)" CALL, "(block (omp parallel item (proc_bind primary) " CALL_DUMP "))"},
	{"#pragma omp parallel proc_bind(master)" CALL, "(block (omp parallel item (proc_bind master) " CALL_DUMP "))"},
	{"#pragma omp parallel proc_bind(close)" CALL, "(block (omp parallel item (proc_bind close) " CALL_DUMP "))"},
	{"#pragma omp parallel proc_bind(spread)" CALL, "(block (omp parallel item (proc_bind spread) " CALL_DUMP "))"},
	{"#pragma omp for schedule(static)" LOOP, "(block (omp for item (schedule static) " LOOP_DUMP "))"},
	{"#pragma omp for schedule(dynamic)" LOOP, "(block (omp for item (schedule dynamic) " LOOP_DUMP "))"},
	{"#pragma omp for schedule(guided, 3)" LOOP, "(block (omp for item (schedule guided 3) " LOOP_DUMP "))"},
	{"#pragma omp for schedule(auto)" LOOP, "(block (omp for item (schedule auto) " LOOP_DUMP "))"},
	{"#pragma omp for schedule(runtime)" LOOP, "(block (omp for item (schedule runtime) " LOOP_DUMP "))"},
	{"#pragma omp for schedule(monotonic: static, 4)" LOOP, "(block (omp for item (schedule static monotonic 4) " LOOP_DUMP "))"},
	{"#pragma omp for schedule(nonmonotonic: dynamic)" LOOP, "(block (omp for item (schedule dynamic nonmonotonic) " LOOP_DUMP "))"},
	{"#pragma omp for order(concurrent)" LOOP, "(block (omp for item (order concurrent) " LOOP_DUMP "))"},
	{"#pragma omp for order(reproducible: concurrent)" LOOP, "(block (omp for item (order reproducible concurrent) " LOOP_DUMP "))"},
	{"#pragma omp for order(unconstrained: concurrent)" LOOP, "(block (omp for item (order unconstrained concurrent) " LOOP_DUMP "))"},
	{"#pragma omp for nowait" LOOP, "(block (omp for item (nowait) " LOOP_DUMP "))"},
	{"#pragma omp sections nowait\n{ g(); }", "(block (omp sections item (nowait) (block (omp section body (block " CALL_DUMP ")))))"},
	{"#pragma omp single nowait" CALL, "(block (omp single item (nowait) " CALL_DUMP "))"},
	{"#pragma omp masked filter(1)" CALL, "(block (omp masked item (filter 1) " CALL_DUMP "))"},
	{"#pragma omp critical(lk) hint(1)" CALL, "(block (omp critical item lk (hint 1) " CALL_DUMP "))"},
	{"#pragma omp atomic seq_cst\nx++;", "(block (omp atomic item (mem_order seq_cst) (atomic update) (expr (post++ x))))"},
	{"#pragma omp atomic acq_rel\nx++;", "(block (omp atomic item (mem_order acq_rel) (atomic update) (expr (post++ x))))"},
	{"#pragma omp atomic release\nx++;", "(block (omp atomic item (mem_order release) (atomic update) (expr (post++ x))))"},
	{"#pragma omp atomic acquire\nx++;", "(block (omp atomic item (mem_order acquire) (atomic update) (expr (post++ x))))"},
	{"#pragma omp atomic relaxed\nx++;", "(block (omp atomic item (mem_order relaxed) (atomic update) (expr (post++ x))))"},
	{"#pragma omp atomic hint(0)\nx++;", "(block (omp atomic item (hint 0) (atomic update) (expr (post++ x))))"},
	{"#pragma omp atomic read\nv = x;", "(block (omp atomic item (atomic read) (expr (= v x))))"},
	{"#pragma omp atomic write\nx = 1;", "(block (omp atomic item (atomic write) (expr (= x 1))))"},
	{"#pragma omp atomic update\nx++;", "(block (omp atomic item (atomic update) (expr (post++ x))))"},
	{"#pragma omp atomic capture\nv = x++;", "(block (omp atomic item (atomic capture) (expr (= v (post++ x)))))"}
};

/*
 * The case 22: every directive and clause of the supported set, once.
 */
static void
test_accepted(void)
{
	unsigned index;

	/* Every line reads without an error and has the tree written for it. */
	for (index = 0; index < ZC_COUNTOF(accepted_lines); index++)
		check_body(accepted_lines[index].body, accepted_lines[index].expected, 0, NULL, NULL);
}

/*
 * The case 23: combined constructs with the clauses of both parts.
 */
static void
test_combined(void)
{
	/* Expected from [OMP52] 17.3: the clauses of parallel and for are both accepted, and the tree keeps them in the order written. */
	check_body("#pragma omp parallel for if(parallel: n) num_threads(2) default(shared) shared(y) reduction(+: s) schedule(dynamic, 2) order(concurrent) lastprivate(v)" LOOP,
		   "(block (omp parallel-for item (if parallel: n) (num_threads 2) (default shared) (shared y) (reduction + s) (schedule dynamic 2) (order concurrent) (lastprivate v) " LOOP_DUMP "))",
		   0, NULL, NULL);

	/* Expected from [OMP52] 17.3: parallel sections takes the clauses of sections too. */
	check_body("#pragma omp parallel sections num_threads(2) private(x) lastprivate(y)\n{ g(); }",
		   "(block (omp parallel-sections item (num_threads 2) (private x) (lastprivate y) (block (omp section body (block " CALL_DUMP ")))))",
		   0, NULL, NULL);

	/* Expected from [OMP52] 10.5: master is the deprecated spelling of masked and takes the clauses of parallel only; masked takes filter. */
	check_body("#pragma omp parallel master num_threads(2)" CALL,
		   "(block (omp parallel-master item (num_threads 2) " CALL_DUMP "))", 0, NULL, NULL);
	check_body("#pragma omp parallel masked filter(1)" CALL,
		   "(block (omp parallel-masked item (filter 1) " CALL_DUMP "))", 0, NULL, NULL);
}

/*
 * One line that is not supported or not valid: the source after PRELUDE
 * and the text its one error contains.
 */
struct rejected {
	const char *body;
	const char *text;
};

/*
 * The cases 24 to 29, 34 and 43: every line has one error with the text
 * written for it.
 *
 * Expected from [OMP52] 5.2 (the directive names), the Clauses lines of
 * each directive's section, and the restrictions of 3.4, 10.1.2, 11.5.3,
 * 5.4.1, 10.1.4, 5.5.8, 15.8.4, 15.2 and 15.8.5 that the text names.
 */
static const struct rejected rejected_lines[] = {
	{"#pragma omp task" CALL, "OpenMP directive 'task' is not supported"},
	{"#pragma omp simd" LOOP, "OpenMP directive 'simd' is not supported"},
	{"#pragma omp for simd" LOOP, "OpenMP directive 'for' is not supported"},
	{"#pragma omp parallel loop" LOOP, "OpenMP directive 'parallel' is not supported"},
	{"#pragma omp ordered" CALL, "OpenMP directive 'ordered' is not supported"},
	{"#pragma omp target" CALL, "OpenMP directive 'target' is not supported"},
	{"#pragma omp parallel masked taskloop" LOOP, "OpenMP directive 'parallel' is not supported"},
	{"#pragma omp parallel copyin(x)" CALL, "OpenMP clause 'copyin' is not supported"},
	{"#pragma omp for collapse(2)" LOOP, "OpenMP clause 'collapse' is not supported"},
	{"#pragma omp for linear(x)" LOOP, "OpenMP clause 'linear' is not supported"},
	{"#pragma omp parallel allocate(x)" CALL, "OpenMP clause 'allocate' is not supported"},
	{"#pragma omp for schedule(simd: static)" LOOP, "OpenMP clause 'schedule' with the 'simd' modifier is not supported"},
	{"#pragma omp for lastprivate(conditional: s)" LOOP, "OpenMP clause 'lastprivate' with the 'conditional' modifier is not supported"},
	{"#pragma omp parallel reduction(task, +: s)" CALL, "OpenMP clause 'reduction' with the 'task' modifier is not supported"},
	{"#pragma omp parallel reduction(inscan, +: s)" CALL, "OpenMP clause 'reduction' with the 'inscan' modifier is not supported"},
	{"#pragma omp atomic compare\nx++;", "OpenMP clause 'compare' is not supported"},
	{"#pragma omp single copyprivate(x)" CALL, "OpenMP clause 'copyprivate' is not supported"},
	{"#pragma omp foo" CALL, "unknown OpenMP directive 'foo'"},
	{"#pragma omp parallel foo(1)" CALL, "clause 'foo' cannot appear on directive 'parallel'"},
	{"#pragma omp for num_threads(2)" LOOP, "clause 'num_threads' cannot appear on directive 'for'"},
	{"#pragma omp parallel master filter(1)" CALL, "clause 'filter' cannot appear on directive 'parallel master'"},
	{"#pragma omp parallel if(n) if(n)" CALL, "clause 'if' appears more than once"},
	{"#pragma omp parallel num_threads(2) num_threads(3)" CALL, "clause 'num_threads' appears more than once"},
	{"#pragma omp atomic read write\nv = x;", "more than one atomic clause"},
	{"#pragma omp atomic update update\nx++;", "more than one atomic clause"},
	{"#pragma omp atomic seq_cst relaxed\nx++;", "more than one memory-order clause"},
	{"#pragma omp atomic read capture\nv = x;", "'capture' cannot be combined with 'read'"},
	{"#pragma omp atomic write capture\nx = 1;", "'capture' cannot be combined with 'write'"},
	{"#pragma omp atomic capture capture\nv = x++;", "clause 'capture' appears more than once"},
	{"#pragma omp for schedule(monotonic, nonmonotonic: static)" LOOP, "monotonic and nonmonotonic cannot both be given"},
	{"#pragma omp requires atomic_default_mem_order(seq_cst)" CALL, "the requires directive must appear at file scope"},
	{"{\n#pragma omp section\ng();\n}", "the section directive must appear inside a sections construct"},
	{"#pragma omp parallel num_threads(0)" CALL, "the argument of 'num_threads' must be positive"},
	{"#pragma omp parallel num_threads(-1)" CALL, "the argument of 'num_threads' must be positive"},
	{"#pragma omp parallel num_threads(1.5)" CALL, "the argument of 'num_threads' must have integer type"},
	{"#pragma omp masked filter(1.5)" CALL, "the argument of 'filter' must have integer type"},
	{"#pragma omp for schedule(dynamic, 0)" LOOP, "the argument of 'schedule' must be positive"},
	{"#pragma omp for schedule(auto, 4)" LOOP, "a chunk size cannot be given with schedule(auto)"},
	{"#pragma omp for schedule(runtime, 4)" LOOP, "a chunk size cannot be given with schedule(runtime)"},
	{"#pragma omp for schedule(foo)" LOOP, "unknown argument 'foo' for clause 'schedule'"},
	{"#pragma omp parallel default(foo)" CALL, "unknown argument 'foo' for clause 'default'"},
	{"#pragma omp parallel proc_bind(x)" CALL, "unknown argument 'x' for clause 'proc_bind'"},
	{"#pragma omp for order(foo)" LOOP, "unknown argument 'foo' for clause 'order'"},
	{"#pragma omp parallel reduction(foo: s)" CALL, "unknown reduction identifier 'foo'"},
	{"#pragma omp parallel if(task: n)" CALL, "if clause modifier 'task' is not allowed here"},
	{"#pragma omp for if(parallel: n)" LOOP, "clause 'if' cannot appear on directive 'for'"},
	{"#pragma omp parallel private(nosuch)" CALL, "undeclared identifier 'nosuch'"},
	{"#pragma omp parallel private(g)" CALL, "'g' is not a variable"},
	{"#pragma omp parallel private(1)" CALL, "'1' is not a variable"},
	{"#pragma omp parallel private(x" CALL, "expected ')'"},
	{"#pragma omp parallel num_threads" CALL, "expected '('"},
	{"#pragma omp critical hint(1)" CALL, "a critical construct with a hint must have a name"},
	{"#pragma omp critical(1)" CALL, "expected an identifier in the critical directive"},
	{"#pragma omp flush relaxed", "the flush directive cannot have the relaxed memory-order clause"},
	{"#pragma omp flush release (x)", "the flush directive cannot have both a memory-order clause and a list"},
	{"#pragma omp parallel num_threads(2, 3)" CALL, "expected ')'"},
	{"#pragma omp parallel if(n, 1)" CALL, "expected ')'"},
	{"#pragma omp for schedule(dynamic, 2, 3)" LOOP, "expected ')'"},
	{"#pragma omp parallel reduction(+: a[0:10])" CALL, "OpenMP clause 'reduction' with an array section is not supported"},
	{"#pragma omp barrier )", "extra tokens after the OpenMP directive"},
	{"#pragma omp parallel num_threads(2) )" CALL, "extra tokens after the OpenMP directive"},
	{"#pragma omp", "expected an OpenMP directive name"},
	{"#pragma omp 7" CALL, "expected an OpenMP directive name"},
	{"#pragma omp for order(concurrent) order(concurrent)" LOOP, "clause 'order' appears more than once"},
	{"#pragma omp for nowait nowait" LOOP, "clause 'nowait' appears more than once"},
	{"#pragma omp parallel default(shared) default(none)" CALL, "clause 'default' appears more than once"},
	{"#pragma omp parallel proc_bind(close) proc_bind(spread)" CALL, "clause 'proc_bind' appears more than once"},
	{"#pragma omp critical(lk) hint(1) hint(2)" CALL, "clause 'hint' appears more than once"},
	{"#pragma omp parallel num_threads(-1L)" CALL, "the argument of 'num_threads' must be positive"},
	{"#pragma omp parallel num_threads(1 / 0)" CALL, NULL},
	{"#pragma omp parallel reduction(foo, +: s)" CALL, "unknown argument 'foo' for clause 'reduction'"},
	{"#pragma omp parallel private(a[0])" CALL, "expected ')'"},
	{"#pragma omp for schedule(monotonic, monotonic, monotonic: static)" LOOP, "expected ':'"},
	{"#pragma omp atomic capture read\nv = x;", "'capture' cannot be combined with 'read'"}
};

/*
 * The cases 24 to 29, 34 and 43: one error each.
 */
static void
test_rejected(void)
{
	unsigned index;

	/* Every line has exactly one error, with its text. */
	for (index = 0; index < ZC_COUNTOF(rejected_lines); index++)
		check_body(rejected_lines[index].body, NULL, 1, rejected_lines[index].text, NULL);
}

/*
 * The cases 24 and 43: the statement after a rejected line is still read.
 */
static void
test_rejected_statements(void)
{
	/* Expected from [OMP52] 3.1: a directive that is not read leaves its statement to the block as an ordinary statement. */
	check_body("#pragma omp task" CALL, "(block " CALL_DUMP ")", 1, NULL, NULL);
	check_body("#pragma omp for simd" LOOP, "(block " LOOP_DUMP ")", 1, NULL, NULL);
	check_body("#pragma omp foo" CALL, "(block " CALL_DUMP ")", 1, NULL, NULL);

	/* Expected from [OMP52] 4.3: an error in the clauses leaves the construct with the statement it was written for. */
	check_body("#pragma omp parallel copyin(x)" CALL, "(block (omp parallel item " CALL_DUMP "))", 1, NULL, NULL);
	check_body("#pragma omp parallel num_threads(2, 3)" CALL, "(block (omp parallel item " CALL_DUMP "))", 1, NULL, NULL);
	check_body("#pragma omp parallel num_threads(2) ) " CALL, "(block (omp parallel item (num_threads 2) " CALL_DUMP "))", 1, NULL, NULL);

	/* Expected from [OMP52] 17.3: one error in the clauses stops the reading, so the clauses after it are not in the tree. */
	check_body("#pragma omp parallel foo(1) num_threads(2)" CALL, "(block (omp parallel item " CALL_DUMP "))", 1, NULL, NULL);
}

/*
 * The directives that are not valid at file scope, in a whole file.
 */
static void
test_file_scope(void)
{
	/* Expected from [OMP52] 3.1: a construct at file scope is one error, naming it as written. */
	check_unit("int x;\n#pragma omp parallel\nvoid f(void) { }\n", FE_STD_C17, FE_TEST_NO_CODEGEN, 1,
		   NULL, 1, "OpenMP directive 'parallel' cannot appear at file scope", NULL);
	check_unit("int x;\n#pragma omp parallel for\nvoid f(void) { }\n", FE_STD_C17, FE_TEST_NO_CODEGEN, 1,
		   NULL, 1, "OpenMP directive 'parallel for' cannot appear at file scope", NULL);

	/* Expected from [OMP52] 3.1: a directive between external declarations does not end the declarations before and after it. */
	check_unit("int x;\n#pragma omp barrier\nint y;\nvoid f(void) { y = x; }\n", FE_STD_C17, FE_TEST_NO_CODEGEN, 1,
		   "(block (expr (= y x)))", 1, NULL, NULL);

	/* Expected from [OMP52] 3.1: an unknown name at file scope is the unknown-directive error, not the file-scope one. */
	check_unit("int x;\n#pragma omp foo\nvoid f(void) { }\n", FE_STD_C17, FE_TEST_NO_CODEGEN, 1,
		   NULL, 1, "unknown OpenMP directive 'foo'", "cannot appear at file scope");

	/* Expected from [OMP52] 3.1: two directives at the end of the file are both read, each diagnosed once. */
	check_unit("void f(void) { }\n#pragma omp barrier\n#pragma omp flush\n", FE_STD_C17, FE_TEST_NO_CODEGEN, 1,
		   NULL, 2, "OpenMP directive 'flush' cannot appear at file scope", "OpenMP directive cannot appear here");

	/* Expected from [OMP52] 3.1: a directive at the start of the file is read at file scope. */
	check_unit("#pragma omp barrier\nvoid f(void) { }\n", FE_STD_C17, FE_TEST_NO_CODEGEN, 1,
		   NULL, 1, "OpenMP directive 'barrier' cannot appear at file scope", NULL);
}

/*
 * The cases 30 to 32: critical, flush and atomic.
 */
static void
test_named_forms(void)
{
	/* Expected from [OMP52] 15.2: the name of critical is in parentheses; without one the region is unnamed (a dash). */
	check_body("#pragma omp critical(lk)" CALL, "(block (omp critical item lk " CALL_DUMP "))", 0, NULL, NULL);
	check_body("#pragma omp critical" CALL, "(block (omp critical item - " CALL_DUMP "))", 0, NULL, NULL);
	check_body("#pragma omp critical hint(0)" CALL, "(block (omp critical item - (hint 0) " CALL_DUMP "))", 0, NULL, NULL);
	check_body("#pragma omp critical (lk), hint(1)" CALL, "(block (omp critical item lk (hint 1) " CALL_DUMP "))", 0, NULL, NULL);

	/* Expected from [OMP52] 15.1.2: any hint but 0 (omp_sync_hint_none) needs a name, whatever its value or type. */
	check_body("#pragma omp critical hint(2 + 3)" CALL, "(block (omp critical item - (hint 5) " CALL_DUMP "))", 1,
		   "a critical construct with a hint must have a name", NULL);

	/* Expected from [OMP52] 15.8.5: flush takes a memory-order clause or a list of variables. */
	check_body("#pragma omp flush", "(block (omp flush item -))", 0, NULL, NULL);
	check_body("#pragma omp flush acquire", "(block (omp flush item (mem_order acquire) -))", 0, NULL, NULL);
	check_body("#pragma omp flush(x, y)", "(block (omp flush item (flush x y) -))", 0, NULL, NULL);
	check_body("#pragma omp flush seq_cst", "(block (omp flush item (mem_order seq_cst) -))", 0, NULL, NULL);

	/* Expected from [OMP52] 15.8.4: an atomic construct without an atomic clause is an update; capture with update is a capture. */
	check_body("#pragma omp atomic\nx++;", "(block (omp atomic item (atomic update) (expr (post++ x))))", 0, NULL, NULL);
	check_body("#pragma omp atomic update capture\nv = x++;", "(block (omp atomic item (atomic capture) (expr (= v (post++ x)))))", 0, NULL, NULL);
	check_body("#pragma omp atomic capture update\nv = x++;", "(block (omp atomic item (atomic capture) (expr (= v (post++ x)))))", 0, NULL, NULL);
	check_body("#pragma omp atomic seq_cst read\nv = x;", "(block (omp atomic item (mem_order seq_cst) (atomic read) (expr (= v x))))", 0, NULL, NULL);
}

/*
 * The cases 33 and 34: requires and the memory order it gives atomic.
 */
static void
test_requires(void)
{
	/* Expected from [OMP52] 8.2.1 and 15.8.4: atomic_default_mem_order gives an atomic construct its memory order as if written; it is marked as implied, after the clauses written. */
	check_unit("int x, v;\n#pragma omp requires atomic_default_mem_order(acq_rel)\nvoid f(void)\n{\n#pragma omp atomic read\nv = x;\n}\n",
		   FE_STD_C17, FE_TEST_NO_CODEGEN, 1,
		   "(block (omp atomic item (atomic read) (mem_order acq_rel implicit) (expr (= v x))))", 0, NULL, NULL);

	/* Expected from [OMP52] 15.8.4: a written memory-order clause replaces the implied one. */
	check_unit("int x;\n#pragma omp requires atomic_default_mem_order(seq_cst)\nvoid f(void)\n{\n#pragma omp atomic relaxed\nx++;\n}\n",
		   FE_STD_C17, FE_TEST_NO_CODEGEN, 1,
		   "(block (omp atomic item (mem_order relaxed) (atomic update) (expr (post++ x))))", 0, NULL, NULL);

	/* Expected from [OMP52] 15.8.4: with no clause at all both the order and the update are implied. */
	check_unit("int x;\n#pragma omp requires atomic_default_mem_order(relaxed)\nvoid f(void)\n{\n#pragma omp atomic\nx++;\n}\n",
		   FE_STD_C17, FE_TEST_NO_CODEGEN, 1,
		   "(block (omp atomic item (mem_order relaxed implicit) (atomic update) (expr (post++ x))))", 0, NULL, NULL);

	/* Expected from [OMP52] 8.2: the same argument again is accepted; another one is an error. */
	check_unit("int x;\n#pragma omp requires atomic_default_mem_order(seq_cst)\n#pragma omp requires atomic_default_mem_order(seq_cst)\nvoid f(void) { x = 1; }\n",
		   FE_STD_C17, FE_TEST_NO_CODEGEN, 1, NULL, 0, NULL, NULL);
	check_unit("#pragma omp requires atomic_default_mem_order(seq_cst)\n#pragma omp requires atomic_default_mem_order(relaxed)\nvoid f(void) { }\n",
		   FE_STD_C17, FE_TEST_NO_CODEGEN, 1, NULL, 1,
		   "requires atomic_default_mem_order must give the same argument as before", NULL);

	/* Expected from [OMP52] 8.2: the other clauses of requires are not supported. */
	check_unit("#pragma omp requires unified_shared_memory\nvoid f(void) { }\n",
		   FE_STD_C17, FE_TEST_NO_CODEGEN, 1, NULL, 1, "OpenMP clause 'unified_shared_memory' is not supported", NULL);
	check_unit("#pragma omp requires atomic_default_mem_order(acquire)\nvoid f(void) { }\n",
		   FE_STD_C17, FE_TEST_NO_CODEGEN, 1, NULL, 1, "unknown argument 'acquire' for clause 'atomic_default_mem_order'", NULL);
	check_unit("#pragma omp requires atomic_default_mem_order(release)\nvoid f(void) { }\n",
		   FE_STD_C17, FE_TEST_NO_CODEGEN, 1, NULL, 1, "unknown argument 'release' for clause 'atomic_default_mem_order'", NULL);
	check_unit("#pragma omp requires atomic_default_mem_order(seq_cst) atomic_default_mem_order(seq_cst)\nvoid f(void) { }\n",
		   FE_STD_C17, FE_TEST_NO_CODEGEN, 1, NULL, 1, "clause 'atomic_default_mem_order' appears more than once", NULL);
}

/*
 * The case 35: sections with an undirected first sequence, a section of two
 * statements and an empty last section.
 */
static void
test_sections(void)
{
	struct fe_test_unit unit;
	const struct fe_stmt *body;
	const struct fe_stmt *sections;
	const struct fe_stmt *block;
	unsigned index;
	int status;

	/* Expected from [OMP52] 11.3: the first sequence needs no directive, each later one starts at a section directive; an empty sequence is allowed. */
	check_body("#pragma omp sections\n{ g();\n#pragma omp section\nx = 1; y = 2;\n#pragma omp section\n}",
		   "(block (omp sections item (block (omp section body (block (expr (call (convert <pointer to function(void) returning void> g))))) (omp section body (block (expr (= x 1)) (expr (= y 2)))) (omp section body (block)))))",
		   0, NULL, NULL);

	/* Expected from [OMP52] 11.3: the first sequence may be left out, the first section directive then starts the first section. */
	check_body("#pragma omp sections\n{\n#pragma omp section\ng();\n#pragma omp section\nx = 1;\n}",
		   "(block (omp sections item (block (omp section body (block (expr (call (convert <pointer to function(void) returning void> g))))) (omp section body (block (expr (= x 1)))))))",
		   0, NULL, NULL);

	/* Expected from [OMP52] 11.3: a sections construct with no section at all is an empty block. */
	check_body("#pragma omp sections\n{ }", "(block (omp sections item (block)))", 0, NULL, NULL);

	/* Expected from [OMP52] 3.1: a directive before the closing brace belongs to the last sequence. The barrier in a sections region is an error of the nesting check ([OMP52] 17.1), so the number of errors is not counted here. */
	check_body("#pragma omp sections\n{ g();\n#pragma omp barrier\n}",
		   "(block (omp sections item (block (omp section body (block (expr (call (convert <pointer to function(void) returning void> g))) (omp barrier item -))))))",
		   -1, NULL, NULL);

	/* The body pointers: the statement of the construct and of each section have the body of their construct. */
	status = open_case(&unit, make_source("#pragma omp sections\n{ g();\n#pragma omp section\nx = 1;\n#pragma omp section\n}"),
			   FE_TEST_NO_CODEGEN, FE_STD_C17, 1);
	if (status == 0) {
		fe_test_parse(&unit);
		body = fe_test_function_body(&unit, "f");
		CHECK(body != NULL);
		if (body != NULL && body->item_count == 1) {
			sections = body->items[0];
			CHECK_U64(sections->kind, FE_S_OMP);
			CHECK_U64(sections->omp->kind, FE_OMP_SECTIONS);
			CHECK(sections->body == sections->omp->body);
			CHECK(sections->omp->stmt == sections);
			block = sections->body;
			CHECK(block != NULL);
			if (block != NULL) {
				CHECK_U64(block->kind, FE_S_COMPOUND);
				CHECK_U64(block->item_count, 3);
				for (index = 0; index < block->item_count; index++) {
					CHECK_U64(block->items[index]->kind, FE_S_OMP);
					CHECK_U64(block->items[index]->omp->kind, FE_OMP_SECTION);
					CHECK_U64(block->items[index]->omp->place, FE_OMP_AS_BODY);
					CHECK(block->items[index]->omp->parent == sections->omp);
					CHECK(block->items[index]->omp->scope == NULL);
					CHECK(block->items[index]->body == block->items[index]->omp->body);
					CHECK(block->items[index]->omp->body != NULL);
				}
			}
		}

		fe_test_close(&unit);
	}

	/* Expected from [OMP52] 11.3: the block must be in braces. */
	check_body("#pragma omp sections\ng();", "(block (omp sections item " CALL_DUMP "))", 1,
		   "expected '{' after the sections directive", NULL);

	/* Expected from [OMP52] 3.1: nothing follows the name of a section directive. */
	check_body("#pragma omp sections\n{\n#pragma omp section nowait\ng();\n}",
		   NULL, 1, "extra tokens after the OpenMP directive", NULL);
}

/*
 * The cases 39 to 41: separators, macros and openmp off.
 */
static void
test_syntax_details(void)
{
	/* Expected from [OMP52] 3.1: commas between clauses are optional. */
	check_body("#pragma omp parallel num_threads(2), if(n) , default(shared)" CALL,
		   "(block (omp parallel item (num_threads 2) (if n) (default shared) " CALL_DUMP "))", 0, NULL, NULL);

	/* Expected from [C90] 6.8.3: the tokens of a directive are macro expanded, so the argument is 4. */
	check_unit("#define NT 4\n" PRELUDE "#pragma omp parallel num_threads(NT)" CALL POSTLUDE, FE_STD_C17, FE_TEST_NO_CODEGEN, 1,
		   "(block (omp parallel item (num_threads 4) " CALL_DUMP "))", 0, NULL, NULL);

	/* Expected from [OMP52] 1.1 (without -fopenmp the directives are ignored): the trees are those of the source without its pragma lines. */
	check_unit(make_source("#pragma omp parallel\n{ g(); }"), FE_STD_C17, FE_TEST_NO_CODEGEN, 0,
		   "(block (block (expr (call (convert <pointer to function(void) returning void> g)))))", 0, NULL, NULL);
	check_unit(make_source("if (n) x = 1;\n#pragma omp barrier\ny = 2;"), FE_STD_C17, FE_TEST_NO_CODEGEN, 0,
		   "(block (if n (expr (= x 1))) (expr (= y 2)))", 0, NULL, NULL);
	check_unit(make_source("if (n) { }\n#pragma omp parallel for\nfor (i = 0; i < n; i++) g();"), FE_STD_C17, FE_TEST_NO_CODEGEN, 0,
		   "(block (if n (block)) " LOOP_DUMP ")", 0, NULL, NULL);
	check_unit(make_source("{ g();\n#pragma omp barrier\n}"), FE_STD_C17, FE_TEST_NO_CODEGEN, 0,
		   "(block (block (expr (call (convert <pointer to function(void) returning void> g)))))", 0, NULL, NULL);
	check_unit(make_source("#pragma omp foo bar(\n#pragma omp parallel num_threads(0)\ng();"), FE_STD_C17, FE_TEST_NO_CODEGEN, 0,
		   "(block " CALL_DUMP ")", 0, NULL, NULL);
}

/*
 * The case 42: the scope of a construct.
 */
static void
test_scope(void)
{
	struct fe_test_unit unit;
	const struct fe_stmt *body;
	const struct fe_stmt *inner;
	int status;

	/* Expected from [OMP52] 3.1 and [C90] 6.1.2.1: a variable declared inside the construct's block hides the outer one only there, and the scopes are all closed afterwards. */
	status = open_case(&unit, make_source("#pragma omp parallel\n{ int i; i = 1; }\ni = 2;"), FE_TEST_NO_CODEGEN, FE_STD_C17, 1);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		CHECK(unit.ctx.scope == unit.ctx.file_scope);
		CHECK(unit.ctx.omp_innermost == NULL);
		fe_test_close(&unit);
	}

	/* The construct has a scope of its own around its statement, one level inside the enclosing block. */
	status = open_case(&unit, make_source("#pragma omp parallel\n{ g(); }"), FE_TEST_NO_CODEGEN, FE_STD_C17, 1);
	if (status == 0) {
		fe_test_parse(&unit);
		body = fe_test_function_body(&unit, "f");
		CHECK(body != NULL);
		if (body != NULL && body->item_count == 1) {
			CHECK_U64(body->items[0]->omp->scope_depth, 2);
			CHECK(body->items[0]->omp->parent == NULL);
		}

		fe_test_close(&unit);
	}

	/* A nested construct names the one around it as its parent. */
	status = open_case(&unit, make_source("#pragma omp parallel\n{\n#pragma omp critical\ng();\n}"), FE_TEST_NO_CODEGEN, FE_STD_C17, 1);
	if (status == 0) {
		fe_test_parse(&unit);
		body = fe_test_function_body(&unit, "f");
		CHECK(body != NULL);
		if (body != NULL && body->item_count == 1 && body->items[0]->body != NULL && body->items[0]->body->item_count == 1) {
			inner = body->items[0]->body->items[0];
			CHECK_U64(inner->kind, FE_S_OMP);
			CHECK(inner->omp->parent == body->items[0]->omp);
			CHECK_U64(inner->omp->scope_depth, 4);
		}

		fe_test_close(&unit);
	}
}

/*
 * The case 45: the statement of a construct has the body of the construct.
 */
static void
test_stmt_body(void)
{
	struct fe_test_unit unit;
	const struct fe_stmt *body;
	int status;

	/* Expected from the tree's contract for FE_S_OMP: stmt->body is omp->body, NULL for a stand-alone directive. */
	status = open_case(&unit, make_source("#pragma omp parallel\n{ g(); }\n#pragma omp barrier\n#pragma omp parallel\n#pragma omp barrier"),
			   FE_TEST_NO_CODEGEN, FE_STD_C17, 1);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		body = fe_test_function_body(&unit, "f");
		CHECK(body != NULL);
		if (body != NULL && body->item_count == 3) {
			CHECK_U64(body->items[0]->kind, FE_S_OMP);
			CHECK(body->items[0]->body != NULL);
			CHECK(body->items[0]->body == body->items[0]->omp->body);
			CHECK(body->items[0]->omp->stmt == body->items[0]);
			CHECK(body->items[1]->body == NULL);
			CHECK(body->items[1]->omp->body == NULL);
			CHECK_U64(body->items[2]->omp->body->kind, FE_S_OMP);
			CHECK(body->items[2]->body == body->items[2]->omp->body);
			CHECK_U64(body->items[2]->body->omp->kind, FE_OMP_BARRIER);
			CHECK_U64(body->items[2]->body->omp->place, FE_OMP_AS_BODY);
			CHECK(body->items[2]->body->omp->parent == body->items[2]->omp);
		}

		fe_test_close(&unit);
	}
}

/*
 * The case 46: the existing goto check goes into a construct.
 */
static void
test_goto_into_construct(void)
{
	/* Expected from [C99] 6.8.6.1p1: a goto may not jump into the scope of a variable length array, also when the array is in a construct's block. */
	check_unit("void f(int n)\n{\n goto L;\n#pragma omp parallel\n{ int v[n]; L: v[0] = 1; }\n}\n", FE_STD_C99, FE_TEST_NO_CODEGEN, 1,
		   NULL, -1, "jump into the scope of a variable length array", NULL);
}

/*
 * The case 47: the syntax-only mode does not type or evaluate the clauses.
 */
static void
test_syntax_only(void)
{
	/* Expected from the syntax-only mode (no typing, no constants): clause expressions are only parsed, and a hint is not looked at. */
	check_unit(make_source("#pragma omp parallel num_threads(n + 1) if(n)\n{ }"), FE_STD_C17, FE_TEST_SYNTAX_ONLY, 1,
		   "(block (omp parallel item (num_threads (+ n 1)) (if n) (block)))", 0, NULL, NULL);
	check_unit(make_source("#pragma omp critical hint(1)" CALL), FE_STD_C17, FE_TEST_SYNTAX_ONLY, 1,
		   "(block (omp critical item - (hint 0) (expr (call g))))", 0, NULL, NULL);
	check_unit(make_source("#pragma omp parallel num_threads(0)" CALL), FE_STD_C17, FE_TEST_SYNTAX_ONLY, 1,
		   "(block (omp parallel item (num_threads 0) (expr (call g))))", 0, NULL, NULL);
}

/*
 * A directive or pragma on a token that error recovery drops is dropped
 * with it, without a second diagnostic.
 */
static void
test_skipped_pragmas(void)
{
	/* Expected from [C17] 6.8 (the statement is skipped after its error): the pragma on a token of the skipped rest is dropped silently, whichever token it is. */
	check_unit(make_source("x = )\n#pragma omp barrier\ny;"), FE_STD_C17, FE_TEST_NO_CODEGEN, 1,
		   NULL, 1, NULL, "OpenMP directive cannot appear here");
	check_unit(make_source("x = )\n#pragma omp barrier\n;"), FE_STD_C17, FE_TEST_NO_CODEGEN, 1,
		   NULL, 1, NULL, "OpenMP directive cannot appear here");
	check_unit(make_source("x = )\n#pragma omp barrier\n{ g(); }"), FE_STD_C17, FE_TEST_NO_CODEGEN, 1,
		   NULL, 1, NULL, "OpenMP directive cannot appear here");
	check_unit(make_source("x = ) {\n#pragma omp barrier\n}"), FE_STD_C17, FE_TEST_NO_CODEGEN, 1,
		   NULL, 1, NULL, "OpenMP directive cannot appear here");

	/* Expected from [C90] 6.6.5.3 (a declaration is not allowed in the header of a for): the header is skipped and a pragma inside it is dropped silently. */
	check_unit(make_source("for (int\n#pragma omp barrier\nk = 0; k < n; k++) g();"), FE_STD_C89, FE_TEST_NO_CODEGEN, 1,
		   NULL, 1, NULL, "OpenMP directive cannot appear here");
	check_unit(make_source("for (int k = 0; k < n; k++\n#pragma omp barrier\n) g();"), FE_STD_C89, FE_TEST_NO_CODEGEN, 1,
		   NULL, 1, NULL, "OpenMP directive cannot appear here");

	/* Expected from [C17] 6.9 (an external declaration is skipped after its error): the same at file scope. */
	check_unit("int = 3\n#pragma omp barrier\n3;\nint w;\n", FE_STD_C17, FE_TEST_NO_CODEGEN, 1,
		   NULL, -1, NULL, "OpenMP directive cannot appear here");
	check_unit("int = 3\n#pragma omp barrier\n;\nint w;\n", FE_STD_C17, FE_TEST_NO_CODEGEN, 1,
		   NULL, -1, NULL, "OpenMP directive cannot appear here");
	check_unit("int = {\n#pragma omp barrier\n};\nint w;\n", FE_STD_C17, FE_TEST_NO_CODEGEN, 1,
		   NULL, -1, NULL, "OpenMP directive cannot appear here");
}

/*
 * Cases found by deliberately breaking the front end: the place read once,
 * the scope of a section, an empty file with a directive, an end of input
 * after a directive, loop pragmas beside OpenMP ones, and the links of the
 * tree.
 */
static void
test_gaps(void)
{
	struct fe_test_unit unit;
	const struct fe_stmt *body;
	const struct fe_stmt *sections;
	const struct fe_stmt *block;
	const struct fe_stmt *section;
	const struct fe_stmt *inner;
	unsigned index;
	int status;

	/* Expected from [OMP52] 3.1: the place of a directive is read once, so the directive that is the substatement of an if inside a construct has the place of a substatement. */
	check_body("#pragma omp parallel\nif (n)\n#pragma omp critical\nx = 1;",
		   "(block (omp parallel item (if n (omp critical substmt - (expr (= x 1))))))", 0, NULL, NULL);

	/* Expected from [OMP52] 11.3 and [C17] 6.2.1: each section is a sequence of its own, so the same name can be declared in two of them. */
	check_body("#pragma omp sections\n{\n#pragma omp section\nint k = 1; x = k;\n#pragma omp section\nint k = 2; y = k;\n}", NULL, 0, NULL, NULL);

	/* Expected from [OMP52] 3.1: a directive line with no name inside sections is the one error of the name. */
	check_body("#pragma omp sections\n{\n#pragma omp\ng();\n}", NULL, 1, "expected an OpenMP directive name", NULL);

	/* Expected from [OMP52] 8.2: a file with only a requires directive has no declaration. */
	check_unit("#pragma omp requires atomic_default_mem_order(seq_cst)\n", FE_STD_C89, FE_TEST_NO_CODEGEN | FE_TEST_PEDANTIC, 1,
		   NULL, -1, "an empty translation unit", NULL);

	/* Expected from [OMP52] 4.3: an input that ends right after the directive of a substatement has no statement for it. */
	check_unit("void f(void) { if (1)\n#pragma omp parallel\n", FE_STD_C17, FE_TEST_NO_CODEGEN, 1,
		   NULL, -1, "expected a statement after the OpenMP directive", NULL);

	/* Expected from [OMP52] 4.3: constants in the clauses are read in the type they have. */
	check_body("#pragma omp parallel num_threads(2147483648u)" CALL, NULL, 0, NULL, NULL);
	check_body("#pragma omp parallel num_threads(1L)" CALL, NULL, 0, NULL, NULL);
	check_body("#pragma omp masked filter(0)" CALL, "(block (omp masked item (filter 0) " CALL_DUMP "))", 0, NULL, NULL);

	/* Expected from [OMP52] 15.2: the hint is the value of an int constant; one outside the range of an int is not zero. */
	check_body("#pragma omp critical(lk) hint(-1)" CALL, "(block (omp critical item lk (hint -1) " CALL_DUMP "))", 0, NULL, NULL);
	check_body("#pragma omp critical(lk) hint(2147483647)" CALL, "(block (omp critical item lk (hint 2147483647) " CALL_DUMP "))", 0, NULL, NULL);
	check_body("#pragma omp critical(lk) hint(4294967296)" CALL, "(block (omp critical item lk (hint 1) " CALL_DUMP "))", 0, NULL, NULL);

	/* Expected from [OMP52] 10.1.2: an argument whose folding fails is one error and the clause is not kept. */
	check_body("#pragma omp parallel num_threads(1 / 0)" CALL, "(block (omp parallel item " CALL_DUMP "))", 1, NULL, NULL);

	/* Expected from [OMP52] 15.2: a hint that is not a constant is an error and is not kept. */
	check_body("#pragma omp critical(lk) hint(n)" CALL, "(block (omp critical item lk " CALL_DUMP "))", 1, NULL, NULL);

	/* Expected from [OMP52] 15.8.4: capture goes with update in either order. */
	check_body("#pragma omp atomic capture update\nv = x++;", "(block (omp atomic item (atomic capture) (expr (= v (post++ x)))))", 0, NULL, NULL);

	/* Expected from [OMP52] 3.4: the condition of if is a scalar, as in an if statement. */
	check_unit("struct S { int a; } st;\nvoid f(void)\n{\n#pragma omp parallel if(st)\n{ }\n}\n", FE_STD_C17, FE_TEST_NO_CODEGEN, 1,
		   NULL, 1, "the controlling expression is not a scalar", NULL);

	/* Expected from [OMP52] 3.1: a loop pragma is not an OpenMP directive: at a statement and at the end of the input it is ignored with a warning. */
	status = open_case(&unit, make_source("#pragma ivdep\nx = 1;"), FE_TEST_NO_CODEGEN, FE_STD_C17, 1);
	if (status == 0) {
		unit.pp_options.loop_pragmas = 1;
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		CHECK(fe_test_diag_contains(&unit, "unknown OpenMP directive") == 0);
		fe_test_close(&unit);
	}

	status = open_case(&unit, "void f(void) { }\n#pragma ivdep\n", FE_TEST_NO_CODEGEN, FE_STD_C17, 1);
	if (status == 0) {
		unit.pp_options.loop_pragmas = 1;
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		CHECK(fe_test_diag_contains(&unit, "pragma ignored here") != 0);
		fe_test_close(&unit);
	}

	/* The tree's links: a section has the scope depth and the statement of its own, and a construct inside a section has the section as its parent. */
	status = open_case(&unit, make_source("#pragma omp sections\n{\n#pragma omp section\n{\n#pragma omp critical\ng();\n}\n#pragma omp section\ng();\n}"),
			   FE_TEST_NO_CODEGEN, FE_STD_C17, 1);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		body = fe_test_function_body(&unit, "f");
		CHECK(body != NULL);
		if (body != NULL && body->item_count == 1) {
			sections = body->items[0];
			block = sections->body;
			CHECK(block != NULL);
			if (block != NULL) {
				CHECK_U64(block->item_count, 2);
				for (index = 0; index < block->item_count; index++) {
					section = block->items[index];
					CHECK(section->omp->stmt == section);
					CHECK_U64(section->omp->scope_depth, sections->omp->scope_depth);
				}

				section = block->items[0];
				if (section->body != NULL && section->body->item_count == 1 && section->body->items[0]->item_count == 1) {
					inner = section->body->items[0]->items[0];
					CHECK_U64(inner->kind, FE_S_OMP);
					CHECK(inner->omp->parent == section->omp);
				}
			}
		}

		fe_test_close(&unit);
	}

	/* The list item keeps the symbol the name meant. */
	status = open_case(&unit, make_source("#pragma omp parallel private(x)\n{ g(); }"), FE_TEST_NO_CODEGEN, FE_STD_C17, 1);
	if (status == 0) {
		fe_test_parse(&unit);
		body = fe_test_function_body(&unit, "f");
		CHECK(body != NULL);
		if (body != NULL && body->item_count == 1) {
			CHECK_U64(body->items[0]->omp->clause_count, 1);
			CHECK_U64(body->items[0]->omp->clauses[0].item_count, 1);
			CHECK(body->items[0]->omp->clauses[0].items[0].original != NULL);
			if (body->items[0]->omp->clauses[0].items[0].original != NULL)
				CHECK_STR(body->items[0]->omp->clauses[0].items[0].original->name, "x");
		}

		fe_test_close(&unit);
	}
}

/*
 * The symbol sets.
 */
static void
test_symbol_sets(void)
{
	struct fe_test_unit unit;
	struct fe_omp_symbols set;
	struct fe_symbol first;
	struct fe_symbol second;
	struct fe_symbol third;
	struct fe_symbol fourth;
	struct fe_symbol fifth;
	struct fe_symbol absent;
	int status;

	/* Expected from the contract of the set: first-insertion order, no duplicates, growth from 4 by doubling. */
	status = open_case(&unit, "int x;\n", FE_TEST_NO_CODEGEN, FE_STD_C17, 1);
	if (status != 0)
		return;

	memset(&set, 0, sizeof(set));
	CHECK_U64(fe_omp_symbols_has(&set, &first), 0);

	fe_omp_symbols_add(&unit.ctx, &set, &first);
	CHECK_U64(set.count, 1);
	CHECK_U64(set.capacity, 4);
	fe_omp_symbols_add(&unit.ctx, &set, &second);
	fe_omp_symbols_add(&unit.ctx, &set, &first);
	CHECK_U64(set.count, 2);
	fe_omp_symbols_add(&unit.ctx, &set, &third);
	fe_omp_symbols_add(&unit.ctx, &set, &fourth);
	CHECK_U64(set.count, 4);
	CHECK_U64(set.capacity, 4);
	fe_omp_symbols_add(&unit.ctx, &set, &fifth);
	CHECK_U64(set.count, 5);
	CHECK_U64(set.capacity, 8);
	fe_omp_symbols_add(&unit.ctx, &set, &second);
	CHECK_U64(set.count, 5);

	CHECK(set.symbols[0] == &first);
	CHECK(set.symbols[1] == &second);
	CHECK(set.symbols[2] == &third);
	CHECK(set.symbols[3] == &fourth);
	CHECK(set.symbols[4] == &fifth);
	CHECK_U64(fe_omp_symbols_has(&set, &first), 1);
	CHECK_U64(fe_omp_symbols_has(&set, &fifth), 1);
	CHECK_U64(fe_omp_symbols_has(&set, &absent), 0);

	fe_test_close(&unit);
}

/*
 * The head of f the shadow cases use: i, x and y are the locals (items of
 * the first declaration, in that order), n is a parameter.
 */
#define LOCAL_PRELUDE "void g(void);\nvoid f(int n)\n{\nint i, x, y;\n"

/*
 * One translation unit of a shadow case, parsed, with the body of f.
 */
struct shadow_case {
	struct fe_test_unit unit;
	const struct fe_stmt *body;
};

/*
 * Builds "prefix body }" in source_text, opens and parses it as C17 with
 * openmp on or off and takes the body of f.  Returns 0, or -1 when the
 * unit or the body is missing (the unit is closed then).
 */
static int
shadow_open(
	struct shadow_case *scase,
	const char *prefix,
	const char *body,
	int openmp)
{
	size_t length;
	int status;

	/* The text must fit the buffer. */
	length = strlen(prefix) + strlen(body) + strlen(POSTLUDE) + 1;
	CHECK(length < sizeof(source_text));
	if (length >= sizeof(source_text))
		return -1;

	strcpy(source_text, prefix);
	strcat(source_text, body);
	strcat(source_text, POSTLUDE);

	status = open_case(&scase->unit, source_text, FE_TEST_NO_CODEGEN, FE_STD_C17, openmp);
	if (status != 0)
		return -1;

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
 * Returns the item index of the compound statement stmt, or NULL.
 */
static const struct fe_stmt *
item_at(
	const struct fe_stmt *stmt,
	unsigned index)
{
	/* Only a compound has items. */
	if (stmt == NULL || stmt->kind != FE_S_COMPOUND || index >= stmt->item_count)
		return NULL;

	/* Succeeded: the item. */
	return stmt->items[index];
}

/*
 * Returns the symbol of the index-th declarator of the first declaration
 * of the body of f (i, x, y), or NULL.
 */
static struct fe_symbol *
local_symbol(
	const struct fe_stmt *body,
	unsigned index)
{
	const struct fe_stmt *decl;

	/* The first item declares the locals. */
	decl = item_at(body, 0);
	if (decl == NULL || decl->kind != FE_S_DECL || index >= decl->decl_count)
		return NULL;

	/* Succeeded: the symbol. */
	return decl->decls[index].symbol;
}

/*
 * Returns the number-th construct statement among the items of the body of
 * f, or NULL.
 */
static const struct fe_stmt *
nth_omp(
	const struct fe_stmt *body,
	unsigned number)
{
	unsigned index;

	/* Counts the FE_S_OMP items. */
	for (index = 0; index < body->item_count; index++) {
		if (body->items[index]->kind != FE_S_OMP)
			continue;

		if (number == 0)
			return body->items[index];

		number--;
	}

	/* There are not so many. */
	return NULL;
}

/*
 * Returns the symbol of an identifier expression, through the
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

	/* Succeeded: what the name was bound to. */
	return expr->symbol;
}

/*
 * Returns the symbol assigned by the statement "name = value;", or NULL.
 */
static struct fe_symbol *
assigned_symbol(
	const struct fe_stmt *stmt)
{
	/* Only an assignment expression statement. */
	if (stmt == NULL || stmt->kind != FE_S_EXPR || stmt->expr == NULL || stmt->expr->kind != FE_E_ASSIGN)
		return NULL;

	/* Succeeded: the left side. */
	return ident_symbol(stmt->expr->left);
}

/*
 * Returns the symbol read on the right of the statement "name = name;", or
 * NULL.
 */
static struct fe_symbol *
read_symbol(
	const struct fe_stmt *stmt)
{
	/* Only an assignment expression statement. */
	if (stmt == NULL || stmt->kind != FE_S_EXPR || stmt->expr == NULL || stmt->expr->kind != FE_E_ASSIGN)
		return NULL;

	/* Succeeded: the right side. */
	return ident_symbol(stmt->expr->right);
}

/*
 * Returns the symbol of the init "name = value" of a for statement, or NULL.
 */
static struct fe_symbol *
for_init_symbol(
	const struct fe_stmt *stmt)
{
	/* Only a for statement with an expression init. */
	if (stmt == NULL || stmt->kind != FE_S_FOR || stmt->expr == NULL || stmt->expr->kind != FE_E_ASSIGN)
		return NULL;

	/* Succeeded: the variable assigned. */
	return ident_symbol(stmt->expr->left);
}

/*
 * The cases S1 to S7 and S19, S21 and S22: the shadows of clauses and of
 * the loop variable.
 */
static void
test_shadows(void)
{
	struct shadow_case scase;
	const struct fe_stmt *stmt;
	const struct fe_omp *omp;
	struct fe_symbol *outer;
	struct fe_symbol *shadow;
	int status;

	/*
	 * Expected from [OMP52] 5.1.1 (the iteration variable of the associated loop is private):
	 * the init of the for uses a shadow that is the construct's own, and "i = 5" after the
	 * loop names the variable outside.
	 */
	status = shadow_open(&scase, LOCAL_PRELUDE, "#pragma omp parallel for\nfor (i = 0; i < n; i++) g();\ni = 5;", 1);
	if (status == 0) {
		outer = local_symbol(scase.body, 0);
		stmt = nth_omp(scase.body, 0);
		CHECK(outer != NULL);
		CHECK(stmt != NULL);
		if (outer != NULL && stmt != NULL) {
			omp = stmt->omp;
			CHECK_U64(omp->own.count, 1);
			shadow = for_init_symbol(stmt->body);
			CHECK(shadow != NULL);
			CHECK(shadow != outer);
			if (shadow != NULL) {
				CHECK(shadow->shadowed == outer);
				CHECK(omp->own.count == 1 && omp->own.symbols[0] == shadow);
				CHECK_U64(shadow->kind, FE_SYM_OBJECT);
				CHECK_U64(shadow->linkage, FE_LINK_NONE);
				CHECK_U64(shadow->defined, 1);
				CHECK_U64(shadow->is_thread_local, 0);
				CHECK(shadow->type == outer->type);
			}

			CHECK(assigned_symbol(item_at(scase.body, scase.body->item_count - 1)) == outer);
		}

		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 5.1.1: a for inside parallel owns the shadow of its loop variable; the parallel has none. */
	status = shadow_open(&scase, LOCAL_PRELUDE, "#pragma omp parallel\n{\n#pragma omp for\nfor (i = 0; i < n; i++) g();\n}\ni = 5;", 1);
	if (status == 0) {
		outer = local_symbol(scase.body, 0);
		stmt = nth_omp(scase.body, 0);
		CHECK(stmt != NULL);
		if (stmt != NULL) {
			CHECK_U64(stmt->omp->own.count, 0);
			stmt = item_at(stmt->body, 0);
			CHECK(stmt != NULL);
			if (stmt != NULL && stmt->kind == FE_S_OMP) {
				CHECK_U64(stmt->omp->own.count, 1);
				shadow = for_init_symbol(stmt->body);
				CHECK(shadow != NULL);
				CHECK(shadow != outer);
				if (shadow != NULL) {
					CHECK(shadow->shadowed == outer);
					CHECK(stmt->omp->own.symbols[0] == shadow);
				}
			}
		}

		CHECK(assigned_symbol(item_at(scase.body, scase.body->item_count - 1)) == outer);
		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 5.4.3: inside the construct the name is the private copy, after it the variable outside. */
	status = shadow_open(&scase, LOCAL_PRELUDE, "#pragma omp parallel private(x)\n{ x = 1; }\nx = 2;", 1);
	if (status == 0) {
		outer = local_symbol(scase.body, 1);
		stmt = nth_omp(scase.body, 0);
		CHECK(stmt != NULL && outer != NULL);
		if (stmt != NULL && outer != NULL) {
			omp = stmt->omp;
			CHECK_U64(omp->own.count, 1);
			CHECK_U64(omp->clause_count, 1);
			shadow = assigned_symbol(item_at(stmt->body, 0));
			CHECK(shadow != NULL);
			CHECK(shadow != outer);
			if (shadow != NULL) {
				CHECK(shadow->shadowed == outer);
				CHECK(omp->own.symbols[0] == shadow);
				CHECK(omp->clauses[0].items[0].shadow == shadow);
				CHECK(omp->clauses[0].items[0].original == outer);
			}

			CHECK(assigned_symbol(item_at(scase.body, scase.body->item_count - 1)) == outer);
		}

		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		fe_test_close(&scase.unit);
	}

	/*
	 * Expected from [OMP52] 5.4.4 and 5.4.5 (a variable may be in both firstprivate and
	 * lastprivate): one copy serves both items, and the C99 loop variable declared in the
	 * init is the loop's own (private by 5.1.1), so own holds only x.
	 */
	status = shadow_open(&scase, LOCAL_PRELUDE, "#pragma omp parallel for firstprivate(x) lastprivate(x)\nfor (int j = 0; j < n; j++) g();", 1);
	if (status == 0) {
		stmt = nth_omp(scase.body, 0);
		CHECK(stmt != NULL);
		if (stmt != NULL) {
			omp = stmt->omp;
			CHECK_U64(omp->own.count, 1);
			CHECK_U64(omp->clause_count, 2);
			CHECK(omp->clauses[0].items[0].shadow != NULL);
			CHECK(omp->clauses[0].items[0].shadow == omp->clauses[1].items[0].shadow);
			CHECK(omp->own.symbols[0] == omp->clauses[0].items[0].shadow);
		}

		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 5.1.1 (the loop variable declared in the init of the loop is private to the loop): no shadow. */
	status = shadow_open(&scase, LOCAL_PRELUDE, "#pragma omp for\nfor (int j = 0; j < n; j++) g();", 1);
	if (status == 0) {
		stmt = nth_omp(scase.body, 0);
		CHECK(stmt != NULL);
		if (stmt != NULL)
			CHECK_U64(stmt->omp->own.count, 0);

		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 5.4.3 and 5.1.1: a loop variable named in private shares the clause's copy. */
	status = shadow_open(&scase, LOCAL_PRELUDE, "#pragma omp for private(i)\nfor (i = 0; i < n; i++) g();", 1);
	if (status == 0) {
		stmt = nth_omp(scase.body, 0);
		CHECK(stmt != NULL);
		if (stmt != NULL) {
			omp = stmt->omp;
			CHECK_U64(omp->own.count, 1);
			shadow = for_init_symbol(stmt->body);
			CHECK(shadow != NULL);
			CHECK(shadow != local_symbol(scase.body, 0));
			CHECK(omp->own.symbols[0] == shadow);
			CHECK(omp->clauses[0].items[0].shadow == shadow);
		}

		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 4.4.1 (printed pages 85 to 90: the iteration variable may not be threadprivate): one error, no copy. */
	status = shadow_open(&scase, "static _Thread_local int t;\n" LOCAL_PRELUDE, "#pragma omp for\nfor (t = 0; t < n; t++) g();", 1);
	if (status == 0) {
		stmt = nth_omp(scase.body, 0);
		CHECK(stmt != NULL);
		if (stmt != NULL)
			CHECK_U64(stmt->omp->own.count, 0);

		CHECK(fe_test_diag_contains(&scase.unit, "the loop iteration variable 't' cannot be threadprivate") != 0);
		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 5.1.1 (a threadprivate variable is predetermined): private(t) makes no copy. */
	status = shadow_open(&scase, "static _Thread_local int t;\n" LOCAL_PRELUDE, "#pragma omp parallel private(t)\n{ t = 1; }", 1);
	if (status == 0) {
		stmt = nth_omp(scase.body, 0);
		CHECK(stmt != NULL);
		if (stmt != NULL) {
			CHECK_U64(stmt->omp->own.count, 0);
			CHECK(stmt->omp->clauses[0].items[0].shadow == NULL);
		}

		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 5.4.4: firstprivate may name a const variable, and the copy has the type of the variable, qualifiers included. */
	status = shadow_open(&scase, LOCAL_PRELUDE, "const int c = 1;\n#pragma omp parallel firstprivate(c)\n{ g(); }", 1);
	if (status == 0) {
		stmt = nth_omp(scase.body, 0);
		CHECK(stmt != NULL);
		if (stmt != NULL) {
			omp = stmt->omp;
			outer = omp->clauses[0].items[0].original;
			shadow = omp->clauses[0].items[0].shadow;
			CHECK(outer != NULL && shadow != NULL);
			if (outer != NULL && shadow != NULL) {
				CHECK(shadow != outer);
				CHECK(shadow->type == outer->type);
				CHECK(shadow->shadowed == outer);
			}
		}

		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 5.1.1 and 5.4.5 (an iteration variable may be lastprivate): the loop uses the lastprivate item's copy and it is the only one. */
	status = shadow_open(&scase, LOCAL_PRELUDE, "#pragma omp parallel for lastprivate(i)\nfor (i = 0; i < n; i++) g();", 1);
	if (status == 0) {
		stmt = nth_omp(scase.body, 0);
		CHECK(stmt != NULL);
		if (stmt != NULL) {
			omp = stmt->omp;
			CHECK_U64(omp->own.count, 1);
			shadow = for_init_symbol(stmt->body);
			CHECK(shadow != NULL);
			CHECK(omp->clauses[0].items[0].shadow == shadow);
			CHECK(omp->own.symbols[0] == shadow);
			CHECK(shadow->shadowed == local_symbol(scase.body, 0));
		}

		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 5.5.8: a reduction variable is private to the construct, so the name inside is the copy. */
	status = shadow_open(&scase, LOCAL_PRELUDE, "#pragma omp parallel reduction(+: x)\n{ x = 1; }", 1);
	if (status == 0) {
		stmt = nth_omp(scase.body, 0);
		CHECK(stmt != NULL);
		if (stmt != NULL) {
			omp = stmt->omp;
			CHECK_U64(omp->own.count, 1);
			shadow = assigned_symbol(item_at(stmt->body, 0));
			CHECK(shadow != NULL);
			CHECK(shadow != local_symbol(scase.body, 1));
			CHECK(omp->clauses[0].items[0].shadow == shadow);
		}

		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		fe_test_close(&scase.unit);
	}

	/*
	 * Expected from [OMP52] 4.4.1 (the init of a canonical loop is "var = lb"): a loop whose
	 * init is not of that form makes no shadow (the loop check reports it); neither does a
	 * loop that is the statement of a construct written before it, whose own directive
	 * makes its shadow.
	 */
	status = shadow_open(&scase, LOCAL_PRELUDE, "#pragma omp for\nfor (i += 0; i < n; i++) g();", 1);
	if (status == 0) {
		stmt = nth_omp(scase.body, 0);
		CHECK(stmt != NULL);
		if (stmt != NULL)
			CHECK_U64(stmt->omp->own.count, 0);

		fe_test_close(&scase.unit);
	}

	status = shadow_open(&scase, LOCAL_PRELUDE, "#pragma omp for\n#pragma omp critical\nfor (i = 0; i < n; i++) g();", 1);
	if (status == 0) {
		stmt = nth_omp(scase.body, 0);
		CHECK(stmt != NULL);
		if (stmt != NULL)
			CHECK_U64(stmt->omp->own.count, 0);

		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 4.4.1: only a loop statement starting with "for ( variable =" gets a shadow; another statement or a name that is not a variable gets none (the loop check reports it). */
	status = shadow_open(&scase, LOCAL_PRELUDE, "#pragma omp for\nwhile (i = 0) g();", 1);
	if (status == 0) {
		stmt = nth_omp(scase.body, 0);
		CHECK(stmt != NULL);
		if (stmt != NULL)
			CHECK_U64(stmt->omp->own.count, 0);

		fe_test_close(&scase.unit);
	}

	status = shadow_open(&scase, LOCAL_PRELUDE, "#pragma omp for\nfor n i = 0; i < n; i++) g();", 1);
	if (status == 0) {
		stmt = nth_omp(scase.body, 0);
		CHECK(stmt != NULL);
		if (stmt != NULL)
			CHECK_U64(stmt->omp->own.count, 0);

		fe_test_close(&scase.unit);
	}

	status = shadow_open(&scase, LOCAL_PRELUDE, "#pragma omp for\nfor (g = 0; i < n; i++) g();", 1);
	if (status == 0) {
		stmt = nth_omp(scase.body, 0);
		CHECK(stmt != NULL);
		if (stmt != NULL)
			CHECK_U64(stmt->omp->own.count, 0);

		fe_test_close(&scase.unit);
	}

	/* Expected from [C17] 6.7.5 and [OMP52] 5.4.3: the copy keeps the alignment the variable was declared with. */
	status = shadow_open(&scase, LOCAL_PRELUDE, "_Alignas(16) int al;\n#pragma omp parallel private(al)\n{ g(); }", 1);
	if (status == 0) {
		stmt = nth_omp(scase.body, 0);
		CHECK(stmt != NULL);
		if (stmt != NULL) {
			outer = stmt->omp->clauses[0].items[0].original;
			shadow = stmt->omp->clauses[0].items[0].shadow;
			CHECK(outer != NULL && shadow != NULL);
			if (outer != NULL && shadow != NULL) {
				CHECK_U64(outer->alignas, 16);
				CHECK_U64(shadow->alignas, 16);
			}
		}

		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		fe_test_close(&scase.unit);
	}

	/*
	 * Expected from the scope rules of [C17] 6.2.1 (the parameters and the outermost block of
	 * a function share one scope, the file scope is 0): a local of f has depth 1, a file
	 * variable 0, and a variable the enclosing construct made private is declared in that
	 * construct's scope.
	 */
	status = shadow_open(&scase, "int gv;\n" LOCAL_PRELUDE,
			     "#pragma omp parallel private(x)\n{ g(); }\n#pragma omp parallel private(gv)\n{ g(); }\n#pragma omp parallel default(firstprivate)\n{\n#pragma omp parallel firstprivate(x)\n{ g(); }\n}", 1);
	if (status == 0) {
		stmt = nth_omp(scase.body, 0);
		CHECK(stmt != NULL);
		if (stmt != NULL)
			CHECK_U64(stmt->omp->clauses[0].items[0].original_depth, 1);

		stmt = nth_omp(scase.body, 1);
		CHECK(stmt != NULL);
		if (stmt != NULL)
			CHECK_U64(stmt->omp->clauses[0].items[0].original_depth, 0);

		stmt = nth_omp(scase.body, 2);
		CHECK(stmt != NULL);
		if (stmt != NULL) {
			omp = stmt->omp;
			stmt = item_at(stmt->body, 0);
			CHECK(stmt != NULL && stmt->kind == FE_S_OMP);
			if (stmt != NULL && stmt->kind == FE_S_OMP) {
				CHECK_U64(stmt->omp->clauses[0].items[0].original_depth, omp->scope_depth);
				CHECK(omp->own.count == 1 && stmt->omp->clauses[0].items[0].original == omp->own.symbols[0]);
			}
		}

		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		fe_test_close(&scase.unit);
	}
}

/*
 * The cases S8 to S17, S18 and S20: the shadows made when a name is
 * looked up inside a construct.
 */
static void
test_deferred_shadows(void)
{
	struct shadow_case scase;
	const struct fe_stmt *stmt;
	const struct fe_stmt *inner;
	const struct fe_stmt *section;
	const struct fe_omp *omp;
	struct fe_symbol *outer;
	struct fe_symbol *shadow;
	int status;

	/*
	 * Expected from [OMP52] 5.1.1 and 5.4.1 (default(private) gives every referenced variable
	 * a private copy): both uses name one copy, the construct owns it, it is not initialized
	 * from the original, and the use after the construct is the variable outside.
	 */
	status = shadow_open(&scase, LOCAL_PRELUDE, "#pragma omp parallel default(private)\n{ x = 1; x = 2; }\nx = 3;", 1);
	if (status == 0) {
		outer = local_symbol(scase.body, 1);
		stmt = nth_omp(scase.body, 0);
		CHECK(stmt != NULL && outer != NULL);
		if (stmt != NULL && outer != NULL) {
			omp = stmt->omp;
			CHECK_U64(omp->own.count, 1);
			CHECK_U64(omp->implicit_firstprivate.count, 0);
			shadow = assigned_symbol(item_at(stmt->body, 0));
			CHECK(shadow != NULL);
			CHECK(shadow != outer);
			CHECK(assigned_symbol(item_at(stmt->body, 1)) == shadow);
			if (shadow != NULL) {
				CHECK(shadow->shadowed == outer);
				CHECK(omp->own.symbols[0] == shadow);
				CHECK_U64(shadow->linkage, FE_LINK_NONE);
				CHECK_U64(shadow->defined, 1);
			}

			CHECK(assigned_symbol(item_at(scase.body, scase.body->item_count - 1)) == outer);
		}

		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		fe_test_close(&scase.unit);
	}

	/*
	 * Expected from [OMP52] 5.1.1 and [C17] 6.2.1: the copy belongs to the construct's scope,
	 * not to the inner block where the name is first used, so a use in the inner block and a
	 * use after it name one copy; a variable declared inside the construct is predetermined
	 * private (5.1.1) and gets no copy.
	 */
	status = shadow_open(&scase, LOCAL_PRELUDE, "#pragma omp parallel default(private)\n{ { x = 1; } x = 2; { int z; z = 1; } }", 1);
	if (status == 0) {
		stmt = nth_omp(scase.body, 0);
		CHECK(stmt != NULL);
		if (stmt != NULL) {
			CHECK_U64(stmt->omp->own.count, 1);
			shadow = assigned_symbol(item_at(item_at(stmt->body, 0), 0));
			CHECK(shadow != NULL);
			CHECK(shadow != local_symbol(scase.body, 1));
			CHECK(assigned_symbol(item_at(stmt->body, 1)) == shadow);
		}

		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 5.4.1 (default(firstprivate)): the copy is also an implicit firstprivate of the construct. */
	status = shadow_open(&scase, LOCAL_PRELUDE, "#pragma omp parallel default(firstprivate)\n{ x = 1; }", 1);
	if (status == 0) {
		stmt = nth_omp(scase.body, 0);
		CHECK(stmt != NULL);
		if (stmt != NULL) {
			omp = stmt->omp;
			CHECK_U64(omp->own.count, 1);
			CHECK_U64(omp->implicit_firstprivate.count, 1);
			shadow = assigned_symbol(item_at(stmt->body, 0));
			CHECK(shadow != NULL);
			CHECK(shadow != local_symbol(scase.body, 1));
			CHECK(omp->own.symbols[0] == shadow);
			CHECK(omp->implicit_firstprivate.symbols[0] == shadow);
		}

		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 5.4.1 (default(none): every referenced variable needs an attribute): one error however many uses. */
	status = shadow_open(&scase, LOCAL_PRELUDE, "#pragma omp parallel default(none)\n{ x = 1; x = 2; }", 1);
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&scase.unit), 1);
		CHECK(fe_test_diag_contains(&scase.unit, "'x' must have a data-sharing attribute on a construct with default(none)") != 0);
		stmt = nth_omp(scase.body, 0);
		CHECK(stmt != NULL);
		if (stmt != NULL)
			CHECK_U64(stmt->omp->own.count, 0);

		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 5.4.1 and 5.4.2: a variable listed in shared satisfies default(none) and stays the variable outside. */
	status = shadow_open(&scase, LOCAL_PRELUDE, "#pragma omp parallel default(none) shared(x)\n{ x = 1; }", 1);
	if (status == 0) {
		stmt = nth_omp(scase.body, 0);
		CHECK(stmt != NULL);
		if (stmt != NULL) {
			CHECK(assigned_symbol(item_at(stmt->body, 0)) == local_symbol(scase.body, 1));
			CHECK_U64(stmt->omp->own.count, 0);
		}

		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 5.4.1 (restriction: a variable with static storage at file scope must be listed under default(private) and default(firstprivate)). */
	status = shadow_open(&scase, "int gv;\n" LOCAL_PRELUDE, "#pragma omp parallel default(private)\n{ gv = 1; gv = 2; }", 1);
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&scase.unit), 1);
		CHECK(fe_test_diag_contains(&scase.unit, "'gv' must be listed in a data-sharing clause on a construct with default(private)") != 0);
		stmt = nth_omp(scase.body, 0);
		CHECK(stmt != NULL);
		if (stmt != NULL)
			CHECK_U64(stmt->omp->own.count, 0);

		fe_test_close(&scase.unit);
	}

	status = shadow_open(&scase, "int gv;\n" LOCAL_PRELUDE, "#pragma omp parallel default(firstprivate)\n{ gv = 1; }", 1);
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&scase.unit), 1);
		CHECK(fe_test_diag_contains(&scase.unit, "default(firstprivate)") != 0);
		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 5.4.1 (restriction): a variable of static storage at file scope, internal or external, and an extern declaration in a block must be listed; each is reported once. */
	status = shadow_open(&scase, "static int sv;\n" LOCAL_PRELUDE, "extern int e;\n#pragma omp parallel default(private)\n{ sv = 1; sv = 2; e = 1; e = 2; }", 1);
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&scase.unit), 2);
		CHECK(fe_test_diag_contains(&scase.unit, "'sv' must be listed in a data-sharing clause") != 0);
		CHECK(fe_test_diag_contains(&scase.unit, "'e' must be listed in a data-sharing clause") != 0);
		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 5.1.1 (a threadprivate variable is predetermined): default(private) makes no copy and reports nothing. */
	status = shadow_open(&scase, "static _Thread_local int t;\n" LOCAL_PRELUDE, "#pragma omp parallel default(private)\n{ t = 1; }", 1);
	if (status == 0) {
		stmt = nth_omp(scase.body, 0);
		CHECK(stmt != NULL);
		if (stmt != NULL)
			CHECK_U64(stmt->omp->own.count, 0);

		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 5.1.1 (the outer construct decides first): an inner default(shared) passes the outer copy on, and only the outer construct owns it. */
	status = shadow_open(&scase, LOCAL_PRELUDE, "#pragma omp parallel default(firstprivate)\n{\n#pragma omp parallel default(shared)\n{ x = 1; }\n}", 1);
	if (status == 0) {
		outer = local_symbol(scase.body, 1);
		stmt = nth_omp(scase.body, 0);
		CHECK(stmt != NULL && outer != NULL);
		if (stmt != NULL && outer != NULL) {
			inner = item_at(stmt->body, 0);
			CHECK(inner != NULL && inner->kind == FE_S_OMP);
			if (inner != NULL && inner->kind == FE_S_OMP) {
				CHECK_U64(stmt->omp->own.count, 1);
				CHECK_U64(stmt->omp->implicit_firstprivate.count, 1);
				CHECK_U64(inner->omp->own.count, 0);
				shadow = assigned_symbol(item_at(inner->body, 0));
				CHECK(shadow != NULL);
				CHECK(shadow != outer);
				CHECK(shadow == stmt->omp->own.symbols[0]);
			}
		}

		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		fe_test_close(&scase.unit);
	}

	/*
	 * Expected from [OMP52] 5.4.3 (private is not a reference to the variable): the inner
	 * private(x) copies the variable outside both constructs, the outer default(private) makes
	 * no copy for it, and the inner copy hides the variable outside.
	 */
	status = shadow_open(&scase, LOCAL_PRELUDE, "#pragma omp parallel default(private)\n{\n#pragma omp parallel private(x)\n{ x = 1; }\n}", 1);
	if (status == 0) {
		outer = local_symbol(scase.body, 1);
		stmt = nth_omp(scase.body, 0);
		CHECK(stmt != NULL && outer != NULL);
		if (stmt != NULL && outer != NULL) {
			inner = item_at(stmt->body, 0);
			CHECK(inner != NULL && inner->kind == FE_S_OMP);
			if (inner != NULL && inner->kind == FE_S_OMP) {
				CHECK_U64(stmt->omp->own.count, 0);
				CHECK_U64(inner->omp->own.count, 1);
				shadow = assigned_symbol(item_at(inner->body, 0));
				CHECK(shadow != NULL);
				CHECK(shadow == inner->omp->own.symbols[0]);
				if (shadow != NULL)
					CHECK(shadow->shadowed == outer);

				CHECK(inner->omp->clauses[0].items[0].original == outer);
			}
		}

		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 10.1.2 and 5.1.1: the expression of num_threads is evaluated outside the construct, so n there is the variable outside while n inside is the copy. */
	status = shadow_open(&scase, LOCAL_PRELUDE, "#pragma omp parallel default(private) num_threads(n)\n{ y = n; }", 1);
	if (status == 0) {
		stmt = nth_omp(scase.body, 0);
		CHECK(stmt != NULL);
		if (stmt != NULL) {
			omp = stmt->omp;
			CHECK_U64(omp->clause_count, 2);
			outer = NULL;
			if (omp->clause_count == 2 && omp->clauses[1].expr != NULL)
				outer = ident_symbol(omp->clauses[1].expr);

			CHECK(outer != NULL);
			shadow = read_symbol(item_at(stmt->body, 0));
			CHECK(shadow != NULL);
			if (outer != NULL && shadow != NULL) {
				CHECK_STR(outer->name, "n");
				CHECK(shadow != outer);
				CHECK(shadow->shadowed == outer);
				CHECK_U64(fe_omp_symbols_has(&omp->own, outer), 0);
				CHECK_U64(fe_omp_symbols_has(&omp->own, shadow), 1);
			}

			CHECK_U64(omp->own.count, 2);
		}

		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 5.1.1 and 5.4.1: a firstprivate list refers to the variable, so an outer default(none) is an error for it; private does not refer to it. */
	status = shadow_open(&scase, LOCAL_PRELUDE, "#pragma omp parallel default(none)\n{\n#pragma omp parallel firstprivate(x)\n{ g(); }\n}", 1);
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&scase.unit), 1);
		CHECK(fe_test_diag_contains(&scase.unit, "'x' must have a data-sharing attribute on a construct with default(none)") != 0);
		fe_test_close(&scase.unit);
	}

	status = shadow_open(&scase, LOCAL_PRELUDE, "#pragma omp parallel default(none)\n{\n#pragma omp parallel private(x)\n{ x = 1; }\n}", 1);
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 5.1.1 (__func__ is predetermined shared, and the declaration inside the construct is private): no error under default(none). */
	status = shadow_open(&scase, LOCAL_PRELUDE, "#pragma omp parallel default(none)\n{ const char *p = __func__; }", 1);
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		fe_test_close(&scase.unit);
	}

	/* Expected from [C17] 6.5.1 (an undeclared identifier is a constraint violation) and [OMP52] 4.4.1: the loop with an undeclared variable has the usual error only, once. */
	status = shadow_open(&scase, LOCAL_PRELUDE, "#pragma omp for\nfor (nosuch = 0; i < n; i++) g();", 1);
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&scase.unit), 1);
		CHECK(fe_test_diag_contains(&scase.unit, "undeclared identifier 'nosuch'") != 0);
		fe_test_close(&scase.unit);
	}

	/* Expected from [OMP52] 11.3 and 5.4.1: a section is not a construct with its own scope, so uses in two sections name the parallel's one copy. */
	status = shadow_open(&scase, LOCAL_PRELUDE, "#pragma omp parallel default(private)\n{\n#pragma omp sections\n{ x = 1;\n#pragma omp section\nx = 2; }\n}", 1);
	if (status == 0) {
		stmt = nth_omp(scase.body, 0);
		CHECK(stmt != NULL);
		if (stmt != NULL) {
			CHECK_U64(stmt->omp->own.count, 1);
			inner = item_at(stmt->body, 0);
			CHECK(inner != NULL && inner->kind == FE_S_OMP);
			if (inner != NULL && inner->kind == FE_S_OMP) {
				CHECK_U64(inner->omp->own.count, 0);
				section = item_at(inner->body, 0);
				CHECK(section != NULL && section->kind == FE_S_OMP);
				shadow = NULL;
				if (section != NULL && section->kind == FE_S_OMP)
					shadow = assigned_symbol(item_at(section->body, 0));

				CHECK(shadow != NULL);
				CHECK(shadow == stmt->omp->own.symbols[0]);
				section = item_at(inner->body, 1);
				CHECK(section != NULL && section->kind == FE_S_OMP);
				if (section != NULL && section->kind == FE_S_OMP)
					CHECK(assigned_symbol(item_at(section->body, 0)) == shadow);
			}
		}

		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		fe_test_close(&scase.unit);
	}
}

/*
 * The case S23: without openmp the pragmas are ignored and no name is
 * bound to a copy.
 */
static void
test_shadows_without_openmp(void)
{
	struct shadow_case scase;
	const struct fe_stmt *stmt;
	struct fe_symbol *outer;
	int status;

	/* Expected from [C17] 6.10.6 (an unrecognized pragma is ignored): the loop and the uses name the variables outside. */
	status = shadow_open(&scase, LOCAL_PRELUDE, "#pragma omp parallel for\nfor (i = 0; i < n; i++) g();\ni = 5;", 0);
	if (status == 0) {
		outer = local_symbol(scase.body, 0);
		CHECK(outer != NULL);
		stmt = item_at(scase.body, 1);
		CHECK(stmt != NULL);
		if (stmt != NULL)
			CHECK(for_init_symbol(stmt) == outer);

		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		fe_test_close(&scase.unit);
	}

	status = shadow_open(&scase, LOCAL_PRELUDE, "#pragma omp parallel default(private)\n{ x = 1; x = 2; }", 0);
	if (status == 0) {
		outer = local_symbol(scase.body, 1);
		stmt = item_at(scase.body, 1);
		CHECK(outer != NULL && stmt != NULL);
		if (stmt != NULL && outer != NULL) {
			CHECK(assigned_symbol(item_at(stmt, 0)) == outer);
			CHECK(assigned_symbol(item_at(stmt, 1)) == outer);
		}

		CHECK_U64(fe_test_error_count(&scase.unit), 0);
		fe_test_close(&scase.unit);
	}

	status = shadow_open(&scase, LOCAL_PRELUDE, "#pragma omp parallel default(none)\n{ x = 1; x = 2; }", 0);
	if (status == 0) {
		CHECK_U64(fe_test_error_count(&scase.unit), 0);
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

	test_block_items();
	test_misplaced();
	test_places();
	test_recovery();
	test_standards();
	test_string_in_clause();
	test_accepted();
	test_combined();
	test_rejected();
	test_rejected_statements();
	test_file_scope();
	test_named_forms();
	test_requires();
	test_sections();
	test_syntax_details();
	test_scope();
	test_stmt_body();
	test_goto_into_construct();
	test_syntax_only();
	test_skipped_pragmas();
	test_gaps();
	test_symbol_sets();
	test_shadows();
	test_deferred_shadows();
	test_shadows_without_openmp();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_omp_parse");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
