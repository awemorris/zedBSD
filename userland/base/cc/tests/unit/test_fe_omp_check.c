/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the placement, nesting, branch, va_start, order(concurrent)
 * and atomic checks ([OMP52] 3.1, 4.3, 4.3.1.3, 10.3, 15.8.4, 17.1).
 *
 * Each source is opened with fe_test_open (FE_TEST_NO_CODEGEN unless
 * stated) and openmp is set in both pp_options and options before the first
 * token is read; a C99 or later case sets the standard and initializes the
 * lexer again. Each case fixes the number of errors and checks part of the
 * message.
 *
 * Cases to write, each with its expected values derived from the
 * specification or by hand (never from the compiler's output):
 * 1. A barrier as the then statement: 1 (stand-alone directive).
 * 2. A barrier after a label in C17 and in C23: 1 each.
 * 3. A flush as a while body: 1.
 * 4. A barrier as a block item and as the body of parallel: 0.
 * 5. single inside for: 1.
 * 6. barrier inside parallel for: 1.
 * 7. barrier inside critical: 1.
 * 8. for inside masked: 1.
 * 9. masked inside for: 1.
 * 10. single inside a section: 1.
 * 11. single inside a parallel inside for: 0.
 * 12. critical(a) in critical(a), critical in critical, critical(b) in
 *     critical(a): 1, 1, 0.
 * 13. return inside parallel: 1.
 * 14. break and continue leaving parallel: 1 each.
 * 15. break and continue of loops and a switch inside parallel: 0.
 * 16. break of the loop of for: 1.
 * 17. continue of that loop and break of an inner loop: 0.
 * 18. A case label of an enclosing switch inside parallel: 1.
 * 19. A switch of its own inside parallel: 0.
 * 20. goto into parallel: 1.
 * 21. goto out of parallel: 1.
 * 22. goto inside parallel: 0.
 * 23. goto between two sections: 1.
 * 24. va_start inside parallel: 1.
 * 25. va_start before parallel, va_arg inside: 0.
 * 26. omp_get_thread_num() inside for order(concurrent): 1.
 * 27. Every accepted atomic form for int, double and int pointer x: 0.
 * 28. Atomic form errors: read of a non-lvalue, write of x++, update
 *     without x, update whose expression uses x, capture of another
 *     variable, read of a struct: 1 each.
 * 29. atomic read release and atomic write acquire: 1 each.
 * 30. requires atomic_default_mem_order(acq_rel) then atomic read and
 *     write: 0.
 * 31. Compare forms: 1 each (not supported).
 * 32. return inside an inner construct: 1 (not repeated by the outer).
 * 33. openmp 0 with the inputs of 13, 20 and 24: as before.
 * 34. return inside a section: 1.
 * 35. A case label of an enclosing switch inside a section: 1.
 * 36. break and continue leaving sections from a section: 1 each.
 * 37. break of a loop inside a section: 0.
 * 38. Capture with a write (v = x = 5, { v = x; x = 5; }, { x = y; v = x;
 *     }): 1 each "OpenMP atomic capture with a write is not supported".
 * 39. Capture with an update (v = x = x + 1, { v = x; x = x * 2; }, { x +=
 *     2; v = x; }): 0.
 * 40. atomic on a bit-field and on a _BitInt (C23): 1 each.
 * 41. atomic on long double and _Complex double, read into a bit-field v:
 *     0.
 * 42. va_start in single inside parallel: 1 (found through the parent
 *     chain).
 * 43. omp_get_thread_num() in parallel inside for order(concurrent): 1.
 * 44. critical, atomic and single inside for order(concurrent): 1 each.
 * 45. barrier inside for order(concurrent), masked inside parallel for
 *     order(concurrent): 1 each.
 * 46. parallel and parallel for inside for order(concurrent): 0.
 * 47. single inside parallel inside for order(concurrent): 1.
 *
 * More cases, from the same rules: every pair of an inner construct (for,
 * sections, single, barrier, masked, critical) and a region around it
 * (for, sections, single, critical, masked); the combined parallel
 * constructs as regions; the critical names along the chain; a return,
 * break, continue or va_start in each kind of statement and expression;
 * a goto out of an else branch, a loop and a switch; every operand shape
 * of the atomic checks and the words of the form error.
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
 * The head of f: the variables the cases use (all of type int but dx and dv
 * (double), p (pointer), sv and st (structure) and sb (a bit-field and a
 * member)), and a function of the runtime's family.
 */
#define PRELUDE "int omp_get_thread_num(void);\nvoid g(void);\nint n, i, j, x, y, e, v;\ndouble dx, dv;\nint *p;\nint *q;\nint pa[8];\nstruct S { int m; } st, sv;\nstruct B { int bf : 3; int w; } sb;\nlong double ld;\nstruct T { int a, b; } tt, tu;\nstruct B *pb;\nint h(int);\nvoid ompute(void);\nvoid f(void)\n{\n"

/* The end of f. */
#define POSTLUDE "\n}\n"

/* The source of the case under construction; a longer one is a failure of the test itself. */
static char source_text[4096];

static struct fe_omp *parse_atomic(struct fe_test_unit *unit, const char *body);
static void expect_atomic_record(const char *body, enum fe_omp_atomic_op op, int capture_new, int value_on_left, enum fe_punct binop, const char *x, const char *v, const char *expr);

/*
 * Opens source with the standards given and openmp as given in both option
 * structures before the first token is read.  Returns 0, or -1.
 */
static int
open_unit(
	struct fe_test_unit *unit,
	const char *source,
	enum fe_standard standard,
	enum pp_standard pp_standard,
	int openmp)
{
	int status;

	status = fe_test_open(unit, "x86_64", source, FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	/* The preprocessor reads its options when it scans, so they are set before the first token. */
	unit->options.standard = standard;
	unit->pp_options.standard = pp_standard;
	unit->pp_options.openmp = openmp;
	unit->options.openmp = openmp;
	fe_lexer_init(&unit->ctx.lexer, unit->pp, &unit->ctx.arena, unit->target, &unit->options, &unit->diag);

	/* Succeeded: the unit is ready. */
	return 0;
}

/*
 * Parses source as the standard says with openmp on or off and checks the
 * number of errors and, when text is given, that the diagnostics contain it.
 */
static void
expect_unit(
	const char *source,
	enum fe_standard standard,
	enum pp_standard pp_standard,
	int openmp,
	unsigned errors,
	const char *text)
{
	struct fe_test_unit unit;
	int status;

	status = open_unit(&unit, source, standard, pp_standard, openmp);
	if (status != 0)
		return;

	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), errors);
	if (text != NULL)
		CHECK(fe_test_diag_contains(&unit, text) != 0);

	fe_test_close(&unit);
}

/*
 * Parses PRELUDE, body and POSTLUDE as C17 and checks the number of errors
 * and part of the message.
 */
static void
expect(
	const char *body,
	unsigned errors,
	const char *text)
{
	size_t length;

	/* The text must fit the buffer. */
	length = strlen(PRELUDE) + strlen(body) + strlen(POSTLUDE) + 1;
	CHECK(length < sizeof(source_text));
	if (length >= sizeof(source_text))
		return;

	strcpy(source_text, PRELUDE);
	strcat(source_text, body);
	strcat(source_text, POSTLUDE);
	expect_unit(source_text, FE_STD_C17, PP_STD_C17, 1, errors, text);
}

/*
 * Parses PRELUDE, body and POSTLUDE as the standard says and checks the
 * number of errors and part of the message.
 */
static void
expect_standard(
	const char *prelude,
	const char *body,
	enum fe_standard standard,
	enum pp_standard pp_standard,
	unsigned errors,
	const char *text)
{
	size_t length;

	length = strlen(prelude) + strlen(body) + strlen(POSTLUDE) + 1;
	CHECK(length < sizeof(source_text));
	if (length >= sizeof(source_text))
		return;

	strcpy(source_text, prelude);
	strcat(source_text, body);
	strcat(source_text, POSTLUDE);
	expect_unit(source_text, standard, pp_standard, 1, errors, text);
}

/*
 * Parses a body that every one of the forms in the list must accept: no
 * error.
 */
static void
expect_all_accepted(
	const char *const *bodies)
{
	size_t index;

	for (index = 0; bodies[index] != NULL; index++)
		expect(bodies[index], 0, NULL);
}

/*
 * The cases 1 to 4: where a stand-alone directive may stand.
 */
static void
test_stand_alone(void)
{
	/* Expected from [OMP52] 3.1: a stand-alone directive cannot be the substatement of an if, nor of a loop. */
	expect("if (n)\n#pragma omp barrier\nx = 1;", 1, "a stand-alone directive cannot be used as a substatement or after a label");
	expect("while (n)\n#pragma omp flush\n", 1, "a stand-alone directive cannot be used as a substatement or after a label");

	/* Expected from [OMP52] 3.1: it cannot follow a label, in C17 and in C23. */
	expect("L:\n#pragma omp barrier\nx = 1;", 1, "after a label");
	expect_standard(PRELUDE, "L:\n#pragma omp barrier\nint z = 0;", FE_STD_C23, PP_STD_C23, 1, "after a label");

	/* Expected from [OMP52] 3.1 and 4.3: a block item and the associated statement of parallel are places where a statement may stand. */
	expect("{\n#pragma omp barrier\n}", 0, NULL);
	expect("#pragma omp parallel\n#pragma omp barrier\n", 0, NULL);
}

/*
 * The cases 5 to 12: closely nested regions and critical names.
 */
static void
test_nesting(void)
{
	/* Expected from [OMP52] 17.1: a worksharing region (single) cannot be closely nested in the region of for. */
	expect("#pragma omp parallel\n{\n#pragma omp for\nfor (i = 0; i < n; i++) {\n#pragma omp single\ng();\n}\n}",
	       1, "a 'single' region cannot be closely nested inside a 'for' region");

	/* Expected from [OMP52] 17.1: a barrier cannot be closely nested in a worksharing region; parallel for counts as its inner for. */
	expect("#pragma omp parallel for\nfor (i = 0; i < n; i++) {\n#pragma omp barrier\n}",
	       1, "a 'barrier' region cannot be closely nested inside a 'parallel for' region");

	/* Expected from [OMP52] 17.1: a barrier cannot be closely nested in a critical region. */
	expect("#pragma omp parallel\n{\n#pragma omp critical\n{\n#pragma omp barrier\n}\n}",
	       1, "a 'barrier' region cannot be closely nested inside a 'critical' region");

	/* Expected from [OMP52] 17.1: a worksharing region cannot be closely nested in a masked region. */
	expect("#pragma omp parallel\n{\n#pragma omp masked\n{\n#pragma omp for\nfor (i = 0; i < n; i++) g();\n}\n}",
	       1, "a 'for' region cannot be closely nested inside a 'masked' region");

	/* Expected from [OMP52] 17.1: a masked region cannot be closely nested in a worksharing region. */
	expect("#pragma omp parallel\n{\n#pragma omp for\nfor (i = 0; i < n; i++) {\n#pragma omp masked\ng();\n}\n}",
	       1, "a 'masked' region cannot be closely nested inside a 'for' region");

	/* Expected from [OMP52] 17.1: a section is a part of the sections region, so single in it is closely nested in sections. */
	expect("#pragma omp parallel\n{\n#pragma omp sections\n{\n#pragma omp section\n{\n#pragma omp single\ng();\n}\n}\n}",
	       1, "a 'single' region cannot be closely nested inside a 'sections' region");

	/* Expected from [OMP52] 17.1: a parallel region in between starts a new team, so the nesting is allowed. */
	expect("#pragma omp parallel\n{\n#pragma omp for\nfor (i = 0; i < n; i++) {\n#pragma omp parallel\n{\n#pragma omp single\ng();\n}\n}\n}",
	       0, NULL);

	/* Expected from [OMP52] 17.1: critical regions of the same name cannot be nested; two unnamed ones have the same name; different names may. */
	expect("#pragma omp critical(a)\n{\n#pragma omp critical(a)\ng();\n}", 1, "a critical construct cannot be nested inside a critical construct with the same name");
	expect("#pragma omp critical\n{\n#pragma omp critical\ng();\n}", 1, "a critical construct cannot be nested inside a critical construct with the same name");
	expect("#pragma omp critical(a)\n{\n#pragma omp critical(b)\ng();\n}", 0, NULL);
}

/*
 * The cases 13 to 19 and 32: return, break, continue, case and default
 * labels.
 */
static void
test_branches(void)
{
	/* Expected from [OMP52] 4.3: a return cannot leave a structured block. */
	expect("#pragma omp parallel\n{ return; }", 1, "a return statement cannot leave an OpenMP structured block");

	/* Expected from [OMP52] 4.3: a break or continue of a loop around the construct cannot leave it. */
	expect("for (;;) {\n#pragma omp parallel\n{ break; }\n}", 1, "a break statement cannot leave an OpenMP structured block");
	expect("for (;;) {\n#pragma omp parallel\n{ continue; }\n}", 1, "a continue statement cannot leave an OpenMP structured block");

	/* Expected from [OMP52] 4.3: a break and a continue that stay inside loops and a switch of the block are fine. */
	expect("#pragma omp parallel\n{ for (;;) { break; } while (n) { continue; } switch (n) { case 1: break; } }", 0, NULL);

	/* Expected from [OMP52] 4.4.1 (printed page 90): the final loop body does not contain a break that terminates the loop. */
	expect("#pragma omp for\nfor (i = 0; i < n; i++) {\nif (i) break;\n}", 1, "a break statement cannot terminate the loop of a 'for' construct");
	expect("#pragma omp parallel for\nfor (i = 0; i < n; i++) {\nif (i) break;\n}", 1, "a break statement cannot terminate the loop of a 'parallel for' construct");

	/* Expected from [OMP52] 4.4.1: a continue of the loop and a break of an inner loop are fine. */
	expect("#pragma omp for\nfor (i = 0; i < n; i++) {\nif (i) continue;\nfor (;;) break;\n}", 0, NULL);

	/* Expected from [OMP52] 4.3: a break of a switch inside the loop does not end the loop. */
	expect("#pragma omp for\nfor (i = 0; i < n; i++) {\nswitch (x) { case 1: break; }\n}", 0, NULL);

	/* Expected from [OMP52] 4.3: a case label of a switch outside the construct would be entered from outside. */
	expect("switch (n) {\ncase 0:\n;\n#pragma omp parallel\n{\ncase 1:\ng();\n}\n}", 1,
	       "a case or default label of an enclosing switch cannot be inside an OpenMP structured block");
	expect("switch (n) {\ncase 0:\n;\n#pragma omp parallel\n{\ndefault:\ng();\n}\n}", 1,
	       "a case or default label of an enclosing switch cannot be inside an OpenMP structured block");

	/* Expected from [OMP52] 4.3: a switch of its own inside the block has its own labels. */
	expect("switch (n) {\ncase 0:\n;\n#pragma omp parallel\n{\nswitch (x) {\ncase 1:\ng();\n}\n}\n}", 0, NULL);

	/* Expected from [OMP52] 4.3: the return of an inner construct is reported once, by the inner construct. */
	expect("#pragma omp parallel\n{\n#pragma omp single\n{ return; }\n}", 1, "a return statement cannot leave");
}

/*
 * The cases 20 to 23: goto into, out of and inside blocks.
 */
static void
test_goto(void)
{
	/* Expected from [OMP52] 4.3: a goto into the block is an error. */
	expect("goto L;\n#pragma omp parallel\n{\nL: g();\n}", 1, "a goto statement cannot jump into or out of an OpenMP structured block");

	/* Expected from [OMP52] 4.3: a goto out of the block is an error. */
	expect("#pragma omp parallel\n{\ngoto L;\n}\nL: ;", 1, "a goto statement cannot jump into or out of an OpenMP structured block");

	/* Expected from [OMP52] 4.3: a goto and its label in the same block are fine. */
	expect("#pragma omp parallel\n{\ngoto L;\nL: ;\n}", 0, NULL);

	/* Expected from [OMP52] 4.3: each section is a structured block of its own. */
	expect("#pragma omp parallel\n{\n#pragma omp sections\n{\n{ goto L; }\n#pragma omp section\n{ L: g(); }\n}\n}", 1,
	       "a goto statement cannot jump into or out of an OpenMP structured block");
}

/*
 * The cases 24, 25 and 42: va_start in a parallel region.
 */
static void
test_va_start(void)
{
	/* Expected from the structured block of a parallel region being a function of its own: va_start in it is an error. */
	expect_unit("#include <stdarg.h>\nvoid f(int n, ...)\n{\nva_list ap;\n#pragma omp parallel\n{ va_start(ap, n); va_end(ap); }\n}\n",
		    FE_STD_C17, PP_STD_C17, 1, 1, "va_start cannot be used inside a parallel region");

	/* Expected: va_start before the region and va_arg inside it are fine. */
	expect_unit("#include <stdarg.h>\nint x;\nvoid f(int n, ...)\n{\nva_list ap;\nva_start(ap, n);\n#pragma omp parallel\n{ x = va_arg(ap, int); }\nva_end(ap);\n}\n",
		    FE_STD_C17, PP_STD_C17, 1, 0, NULL);

	/* Expected: single inside parallel is still in the parallel region, found through the chain of constructs. */
	expect_unit("#include <stdarg.h>\nvoid f(int n, ...)\n{\nva_list ap;\n#pragma omp parallel\n{\n#pragma omp single\n{ va_start(ap, n); va_end(ap); }\n}\n}\n",
		    FE_STD_C17, PP_STD_C17, 1, 1, "va_start cannot be used inside a parallel region");

	/* Expected: va_start in a construct that is not in a parallel region is an ordinary use. */
	expect_unit("#include <stdarg.h>\nvoid f(int n, ...)\n{\nva_list ap;\n#pragma omp critical\n{ va_start(ap, n); va_end(ap); }\n}\n",
		    FE_STD_C17, PP_STD_C17, 1, 0, NULL);
}

/*
 * The cases 26, 43 to 47: regions with order(concurrent).
 */
static void
test_order_concurrent(void)
{
	/* Expected from [OMP52] 10.3: a region with order(concurrent) does not call the OpenMP runtime routines. */
	expect("#pragma omp for order(concurrent)\nfor (i = 0; i < n; i++) x = omp_get_thread_num();", 1,
	       "OpenMP runtime routines cannot be called in a region with order(concurrent)");

	/* Expected from [OMP52] 10.3: the same through a parallel region met in it; the parallel construct itself is allowed. */
	expect("#pragma omp for order(concurrent)\nfor (i = 0; i < n; i++) {\n#pragma omp parallel\n{ x = omp_get_thread_num(); }\n}", 1,
	       "OpenMP runtime routines cannot be called");

	/* Expected: a call of a routine whose name does not start with omp_ is fine, and so is a loop without order. */
	expect("#pragma omp for order(concurrent)\nfor (i = 0; i < n; i++) g();", 0, NULL);
	expect("#pragma omp for\nfor (i = 0; i < n; i++) x = omp_get_thread_num();", 0, NULL);

	/* Expected from [OMP52] 10.3 (printed page 233): only loop, parallel and simd constructs and the constructs that start with parallel may be encountered; this front end does not read loop and simd there. */
	expect("#pragma omp for order(concurrent)\nfor (i = 0; i < n; i++) {\n#pragma omp critical\ng();\n}", 1,
	       "a 'critical' construct cannot be encountered inside a region with order(concurrent)");
	expect("#pragma omp for order(concurrent)\nfor (i = 0; i < n; i++) {\n#pragma omp atomic\nx++;\n}", 1,
	       "a 'atomic' construct cannot be encountered inside a region with order(concurrent)");
	expect("#pragma omp for order(concurrent)\nfor (i = 0; i < n; i++) {\n#pragma omp single\ng();\n}", 1,
	       "a 'single' construct cannot be encountered inside a region with order(concurrent)");

	/* Expected: the construct is reported for the order region only, not again for the nesting. */
	expect("#pragma omp for order(concurrent)\nfor (i = 0; i < n; i++) {\n#pragma omp barrier\n}", 1,
	       "a 'barrier' construct cannot be encountered inside a region with order(concurrent)");
	expect("#pragma omp parallel for order(concurrent)\nfor (i = 0; i < n; i++) {\n#pragma omp masked\ng();\n}", 1,
	       "a 'masked' construct cannot be encountered inside a region with order(concurrent)");

	/* Expected from [OMP52] 10.3: parallel and the combined constructs that start with parallel are allowed. */
	expect("#pragma omp for order(concurrent)\nfor (i = 0; i < n; i++) {\n#pragma omp parallel\n{ g(); }\n}", 0, NULL);
	expect("#pragma omp for order(concurrent)\nfor (i = 0; i < n; i++) {\n#pragma omp parallel for\nfor (j = 0; j < n; j++) g();\n}", 0, NULL);

	/* Expected: single inside the parallel region met in it is still in the order(concurrent) region. */
	expect("#pragma omp for order(concurrent)\nfor (i = 0; i < n; i++) {\n#pragma omp parallel\n{\n#pragma omp single\ng();\n}\n}", 1,
	       "a 'single' construct cannot be encountered inside a region with order(concurrent)");
}

/*
 * The cases 27 to 31, 38 to 41: the forms of the statement of atomic.
 */
static void
test_atomic_forms(void)
{
	static const char *const int_forms[] = {
		"#pragma omp atomic read\nv = x;",
		"#pragma omp atomic write\nx = e;",
		"#pragma omp atomic\nx++;",
		"#pragma omp atomic\nx--;",
		"#pragma omp atomic\n++x;",
		"#pragma omp atomic\n--x;",
		"#pragma omp atomic\nx += e;",
		"#pragma omp atomic\nx -= e;",
		"#pragma omp atomic\nx *= e;",
		"#pragma omp atomic\nx /= e;",
		"#pragma omp atomic\nx &= e;",
		"#pragma omp atomic\nx ^= e;",
		"#pragma omp atomic\nx |= e;",
		"#pragma omp atomic\nx <<= e;",
		"#pragma omp atomic\nx >>= e;",
		"#pragma omp atomic update\nx = x + e;",
		"#pragma omp atomic\nx = e + x;",
		"#pragma omp atomic\nx = x - e;",
		"#pragma omp atomic\nx = e - x;",
		"#pragma omp atomic\nx = e / x;",
		"#pragma omp atomic\nx = x << e;",
		"#pragma omp atomic\nx = e >> x;",
		"#pragma omp atomic capture\nv = x++;",
		"#pragma omp atomic capture\nv = x--;",
		"#pragma omp atomic capture\nv = ++x;",
		"#pragma omp atomic capture\nv = --x;",
		"#pragma omp atomic capture\nv = x += e;",
		"#pragma omp atomic capture\nv = x = x + e;",
		"#pragma omp atomic capture\nv = x = e - x;",
		"#pragma omp atomic capture\n{ v = x; x++; }",
		"#pragma omp atomic capture\n{ v = x; x += e; }",
		"#pragma omp atomic capture\n{ v = x; x = x + e; }",
		"#pragma omp atomic capture\n{ x++; v = x; }",
		"#pragma omp atomic capture\n{ x -= e; v = x; }",
		"#pragma omp atomic capture\n{ x = e - x; v = x; }",
		NULL
	};
	static const char *const double_forms[] = {
		"#pragma omp atomic read\ndv = dx;",
		"#pragma omp atomic write\ndx = 1.5;",
		"#pragma omp atomic\ndx += 2.0;",
		"#pragma omp atomic\ndx = dx * 2.0;",
		"#pragma omp atomic\ndx = 2.0 - dx;",
		"#pragma omp atomic\ndx++;",
		"#pragma omp atomic capture\ndv = dx -= 1.0;",
		"#pragma omp atomic capture\n{ dv = dx; dx *= 3.0; }",
		NULL
	};
	static const char *const pointer_forms[] = {
		"#pragma omp atomic read\nq = p;",
		"#pragma omp atomic write\np = q;",
		"#pragma omp atomic\np += 2;",
		"#pragma omp atomic\np -= 2;",
		"#pragma omp atomic\np++;",
		"#pragma omp atomic\np = p + 2;",
		"#pragma omp atomic\np = 2 + p;",
		"#pragma omp atomic capture\nq = p++;",
		"#pragma omp atomic capture\n{ q = p; p += 2; }",
		NULL
	};

	/* Expected from [OMP52] 4.3.1.3: every form of the tables of read, write, update and capture is accepted for int, double and pointer x. */
	expect_all_accepted(int_forms);
	expect_all_accepted(double_forms);
	expect_all_accepted(pointer_forms);

	/* Expected from [OMP52] 4.3.1.3: x must be an lvalue; 1 is not. */
	expect("#pragma omp atomic read\nx = 1;", 1, "the x of an atomic construct must be an lvalue of scalar type");

	/* Expected from [OMP52] 4.3.1.3: x++ is not a write form. */
	expect("#pragma omp atomic write\nx++;", 1, "the statement of an atomic write construct must have the form");

	/* Expected from [OMP52] 4.3.1.3: x = y + 1 has no x on the right, so it is no update form. */
	expect("#pragma omp atomic\nx = y + 1;", 1, "the statement of an atomic update construct must have the form");

	/* Expected from [OMP52] 4.3.1.3: in x = x * x the expression x * ... would be x, which expr must not access. */
	expect("#pragma omp atomic\nx = x * x;", 1, "the expression of an atomic construct must not access x");

	/* Expected from [OMP52] 4.3.1.3: the update of the capture block must update the x that v = x reads. */
	expect("#pragma omp atomic capture\n{ v = x; y++; }", 1, "the statement of an atomic capture construct must have the form");

	/* Expected from [OMP52] 4.3.1.3: a structure is not of scalar type. */
	expect("#pragma omp atomic read\nsv = st;", 1, "the x of an atomic construct must be an lvalue of scalar type");

	/* Expected from [OMP52] 4.3.1.3: the expression of a write does not access x, and v of a read is not x. */
	expect("#pragma omp atomic write\nx = x;", 1, "the expression of an atomic construct must not access x");
	expect("#pragma omp atomic read\nx = x;", 1, "the expression of an atomic construct must not access x");

	/* Expected from [OMP52] 4.3.1.3 (capture, printed page 82): the capture statement is an update or a write expression statement; this front end reports the writes as not supported. */
	expect("#pragma omp atomic capture\nv = x = 5;", 1, "OpenMP atomic capture with a write is not supported");
	expect("#pragma omp atomic capture\n{ v = x; x = 5; }", 1, "OpenMP atomic capture with a write is not supported");
	expect("#pragma omp atomic capture\n{ x = y; v = x; }", 1, "OpenMP atomic capture with a write is not supported");

	/* Expected from [OMP52] 4.3.1.3: the captured updates x = x + 1, x = x * 2 and x += 2 are update expressions, not writes. */
	expect("#pragma omp atomic capture\nv = x = x + 1;", 0, NULL);
	expect("#pragma omp atomic capture\n{ v = x; x = x * 2; }", 0, NULL);
	expect("#pragma omp atomic capture\n{ x += 2; v = x; }", 0, NULL);

	/* Expected from the conditional update forms of [OMP52] 4.3.1.3 being outside what this front end reads. */
	expect("#pragma omp atomic\nif (x < e) x = e;", 1, "OpenMP atomic compare forms are not supported");
	expect("#pragma omp atomic\nx = x < e ? e : x;", 1, "OpenMP atomic compare forms are not supported");

	/* Expected: a write of a conditional expression is an ordinary write. */
	expect("#pragma omp atomic write\nx = y < e ? e : y;", 0, NULL);

	/* Expected: a bit-field x, and a _BitInt x in C23, are not read. */
	expect("#pragma omp atomic\nsb.bf++;", 1, "OpenMP atomic on a bit-field or a bit-precise integer is not supported");
	expect_standard("_BitInt(7) b;\nvoid f(void)\n{\n", "#pragma omp atomic\nb++;", FE_STD_C23, PP_STD_C23, 1,
			"OpenMP atomic on a bit-field or a bit-precise integer is not supported");

	/* Expected: a long double x, a _Complex x and a bit-field v are read. */
	expect("#pragma omp atomic\nld += 1;", 0, NULL);
	expect_standard("_Complex double cd;\nvoid f(void)\n{\n", "#pragma omp atomic\ncd += 1;", FE_STD_C99, PP_STD_C99, 0, NULL);
	expect("#pragma omp atomic read\nsb.bf = x;", 0, NULL);

	/* Expected: x as a member and as an element of an array, and the same x on both sides of the update. */
	expect("#pragma omp atomic\nst.m += e;", 0, NULL);
	expect("#pragma omp atomic\nst.m = st.m + e;", 0, NULL);
	expect("#pragma omp atomic\np[2] = p[2] * e;", 0, NULL);
	expect("#pragma omp atomic\np[2] = p[3] * e;", 1, "the statement of an atomic update construct must have the form");
}

/*
 * The cases 29 and 30: the memory order of atomic.
 */
static void
test_atomic_memory_order(void)
{
	/* Expected from [OMP52] 15.8.4 (Restrictions): atomic read does not have release; atomic write does not have acquire. */
	expect("#pragma omp atomic read release\nv = x;", 1, "an atomic read cannot have the release memory-order clause");
	expect("#pragma omp atomic write acquire\nx = 1;", 1, "an atomic write cannot have the acquire memory-order clause");

	/* Expected from [OMP52] 15.8.4: the other pairs are allowed. */
	expect("#pragma omp atomic read acquire\nv = x;", 0, NULL);
	expect("#pragma omp atomic write release\nx = 1;", 0, NULL);
	expect("#pragma omp atomic seq_cst read\nv = x;", 0, NULL);
	expect("#pragma omp atomic update release\nx++;", 0, NULL);
	expect("#pragma omp atomic update acquire\nx++;", 0, NULL);

	/* Expected from [OMP52] 8.2.1: an acq_rel default order is not one of the restricted pairs for read and write; the implied clause is not checked. */
	expect_unit("#pragma omp requires atomic_default_mem_order(acq_rel)\nint x, v;\nvoid f(void)\n{\n#pragma omp atomic read\nv = x;\n#pragma omp atomic write\nx = 1;\n}\n",
		    FE_STD_C17, PP_STD_C17, 1, 0, NULL);
}


/*
 * One region around a construct: the text before and after the inner
 * construct.
 */
struct region_text {
	const char *name;
	const char *before;
	const char *after;
};

/*
 * One inner construct: its text, and the errors it gets inside each of the
 * regions of the table (for, sections, single, critical, masked).
 */
struct inner_text {
	const char *name;
	const char *text;
	unsigned errors[5];
};

/*
 * Every pair of an inner construct and a region around it.
 */
static void
test_nesting_table(void)
{
	static const struct region_text regions[5] = {
		{ "for", "#pragma omp for\nfor (i = 0; i < n; i++) {\n", "\n}" },
		{ "sections", "#pragma omp sections\n{\n", "\n}" },
		{ "single", "#pragma omp single\n{\n", "\n}" },
		{ "critical", "#pragma omp critical(c)\n{\n", "\n}" },
		{ "masked", "#pragma omp masked\n{\n", "\n}" }
	};
	static const struct inner_text inners[6] = {
		{ "for", "#pragma omp for\nfor (j = 0; j < n; j++) g();", { 1, 1, 1, 1, 1 } },
		{ "sections", "#pragma omp sections\n{ g(); }", { 1, 1, 1, 1, 1 } },
		{ "single", "#pragma omp single\ng();", { 1, 1, 1, 1, 1 } },
		{ "barrier", "#pragma omp barrier\n", { 1, 1, 1, 1, 1 } },
		{ "masked", "#pragma omp masked\ng();", { 1, 1, 1, 0, 0 } },
		{ "critical", "#pragma omp critical(d)\ng();", { 0, 0, 0, 0, 0 } }
	};
	char body[1024];
	char text[128];
	unsigned region;
	unsigned inner;

	/*
	 * Expected from [OMP52] 17.1: a worksharing region or a barrier cannot be closely nested in a
	 * worksharing, critical or masked region; a masked region cannot be closely nested in a
	 * worksharing region; a critical region may be nested anywhere (the names differ here).
	 */
	for (region = 0; region < 5; region++) {
		for (inner = 0; inner < 6; inner++) {
			strcpy(body, "#pragma omp parallel\n{\n");
			strcat(body, regions[region].before);
			strcat(body, inners[inner].text);
			strcat(body, regions[region].after);
			strcat(body, "\n}");
			strcpy(text, "a '");
			strcat(text, inners[inner].name);
			strcat(text, "' region cannot be closely nested inside a '");
			strcat(text, regions[region].name);
			strcat(text, "' region");
			expect(body, inners[inner].errors[region], inners[inner].errors[region] != 0 ? text : NULL);
		}
	}
}

/*
 * More regions and critical names.
 */
static void
test_nesting_more(void)
{
	/* Expected from [OMP52] 17.1 and 17.3: the combined constructs count as their inner leaf for what is closely nested in them. */
	expect("#pragma omp parallel sections\n{\n#pragma omp barrier\n}", 1, "a 'barrier' region cannot be closely nested inside a 'parallel sections' region");
	expect("#pragma omp parallel masked\n{\n#pragma omp for\nfor (i = 0; i < n; i++) g();\n}", 1, "a 'for' region cannot be closely nested inside a 'parallel masked' region");
	expect("#pragma omp parallel master\n{\n#pragma omp single\ng();\n}", 1, "a 'single' region cannot be closely nested inside a 'parallel master' region");
	expect("#pragma omp parallel for\nfor (i = 0; i < n; i++) {\n#pragma omp masked\ng();\n}", 1, "a 'masked' region cannot be closely nested inside a 'parallel for' region");

	/* Expected from [OMP52] 17.1: the spelling master is masked. */
	expect("#pragma omp parallel\n{\n#pragma omp for\nfor (i = 0; i < n; i++) {\n#pragma omp master\ng();\n}\n}", 1, "a 'master' region cannot be closely nested inside a 'for' region");

	/* Expected from [OMP52] 17.1: nothing but the atomic statement may be in an atomic region. */
	expect("#pragma omp atomic\n#pragma omp masked\ng();", 2, "a 'masked' region cannot be closely nested inside a 'atomic' region");
	expect("#pragma omp atomic\n#pragma omp barrier\n", 2, "a 'barrier' region cannot be closely nested inside a 'atomic' region");

	/* Expected from [OMP52] 17.1: a critical region of one name in one of another name, none in a named one and a named one in an unnamed one are fine. */
	expect("#pragma omp critical\n{\n#pragma omp critical(a)\ng();\n}", 0, NULL);
	expect("#pragma omp critical(a)\n{\n#pragma omp critical\ng();\n}", 0, NULL);

	/* Expected from [OMP52] 17.1: the names are compared along the whole chain, through a parallel region and through another critical region. */
	expect("#pragma omp critical(a)\n{\n#pragma omp parallel\n{\n#pragma omp critical(a)\ng();\n}\n}", 1, "with the same name");
	expect("#pragma omp critical(a)\n{\n#pragma omp critical(b)\n{\n#pragma omp critical(a)\ng();\n}\n}", 1, "with the same name");
}

/*
 * The statements and expressions a return, a branch and va_start are
 * found in.
 */
static void
test_walk_positions(void)
{
	static const char *const returns[] = {
		"if (n) g(); else return;",
		"if (n) return;",
		"while (n) return;",
		"do return; while (n);",
		"for (j = 0; j < n; j++) return;",
		"switch (n) { case 1: return; }",
		"switch (n) { default: return; }",
		"L: return;",
		"{ { return; } }",
		NULL
	};
	static const char *const va_bodies[] = {
		"if ((va_start(ap, n), 1)) g();",
		"while ((va_start(ap, n), 0)) g();",
		"do g(); while ((va_start(ap, n), 0));",
		"for (x = (va_start(ap, n), 0); x < 1; x++) g();",
		"for (x = 0; (va_start(ap, n), x < 1); x++) g();",
		"for (x = 0; x < 1; x = (va_start(ap, n), 1)) g();",
		"switch ((va_start(ap, n), 1)) { case 1: g(); }",
		"{ int t = (va_start(ap, n), 0); (void)t; }",
		"{ int t[1] = { (va_start(ap, n), 0) }; (void)t; }",
		"g2((va_start(ap, n), 1));",
		"x = y ? (va_start(ap, n), 1) : 2;",
		"x = y ? 2 : (va_start(ap, n), 1);",
		"x = 1 + (va_start(ap, n), 1);",
		"x = ((int[]){ (va_start(ap, n), 0) })[0];",
		"x = _Generic(y, int: (va_start(ap, n), 1), default: 2);",
		NULL
	};
	char body[512];
	size_t index;

	/* Expected from [OMP52] 4.3: a return is an error in every kind of statement of the block. */
	for (index = 0; returns[index] != NULL; index++) {
		strcpy(body, "#pragma omp parallel\n{\n");
		strcat(body, returns[index]);
		strcat(body, "\n}");
		expect(body, 1, "a return statement cannot leave an OpenMP structured block");
	}

	/* Expected: va_start is found in every kind of statement and expression of a parallel region. */
	for (index = 0; va_bodies[index] != NULL; index++) {
		strcpy(source_text, "#include <stdarg.h>\nint x, y, j;\nvoid g(void);\nvoid g2(int);\nvoid f(int n, ...)\n{\nva_list ap;\n#pragma omp parallel\n{\n");
		strcat(source_text, va_bodies[index]);
		strcat(source_text, "\n}\n}\n");
		expect_unit(source_text, FE_STD_C17, PP_STD_C17, 1, 1, "va_start cannot be used inside a parallel region");
	}

	/* Expected from [OMP52] 4.3: a goto out of an else branch, a loop body and a switch is a goto out of the block. */
	expect("#pragma omp parallel\n{\nif (n) g(); else goto L;\n}\nL: ;", 1, "a goto statement cannot jump into or out of an OpenMP structured block");
	expect("#pragma omp parallel\n{\nwhile (n) goto L;\n}\nL: ;", 1, "a goto statement cannot jump into or out of an OpenMP structured block");
	expect("#pragma omp parallel\n{\nswitch (n) { case 1: goto L; }\n}\nL: ;", 1, "a goto statement cannot jump into or out of an OpenMP structured block");
	expect("#pragma omp parallel\n{\nfor (j = 0; j < n; j++) goto L;\n}\nL: ;", 1, "a goto statement cannot jump into or out of an OpenMP structured block");

	/* Expected from [OMP52] 4.3: a label inside a nested construct is a label of that construct's block; a goto from the outer block into it is an error. */
	expect("#pragma omp parallel\n{\ngoto L;\n#pragma omp single\n{\nL: g();\n}\n}", 1, "a goto statement cannot jump into or out of an OpenMP structured block");

	/* Expected from [OMP52] 10.3: a call is found in every part of an expression, and a name that only starts with omp is not a routine of the runtime. */
	expect("#pragma omp for order(concurrent)\nfor (i = 0; i < n; i++) {\nif (omp_get_thread_num()) g();\n}", 1, "OpenMP runtime routines cannot be called");
	expect("#pragma omp for order(concurrent)\nfor (i = 0; i < n; i++) {\nx = 1 + h(omp_get_thread_num());\n}", 1, "OpenMP runtime routines cannot be called");
	expect("#pragma omp for order(concurrent)\nfor (i = 0; i < n; i++) {\nompute();\n}", 0, NULL);
}

/*
 * More operand shapes and the words of the form errors of atomic.
 */
static void
test_atomic_more(void)
{
	/* Expected from [OMP52] 4.3.1.3: expr cannot access x, in any part of it. */
	expect("#pragma omp atomic\nx += x + 1;", 1, "the expression of an atomic construct must not access x");
	expect("#pragma omp atomic\nx += 1 + x;", 1, "the expression of an atomic construct must not access x");
	expect("#pragma omp atomic\nx += y ? 1 : x;", 1, "the expression of an atomic construct must not access x");
	expect("#pragma omp atomic\nx += h(x);", 1, "the expression of an atomic construct must not access x");
	expect("#pragma omp atomic\nx += ((int[]){ x })[0];", 1, "the expression of an atomic construct must not access x");
	expect("#pragma omp atomic\nx += _Generic(y, int: x, default: 2);", 1, "the expression of an atomic construct must not access x");

	/* Expected from [OMP52] 4.3.1.3: v is not x either. */
	expect("#pragma omp atomic capture\nx = x++;", 1, "the expression of an atomic construct must not access x");

	/* Expected from [OMP52] 4.3.1.3: x as a member of a pointed-to structure, a bit-field through a pointer, and a structure member of another name than the one on the right. */
	expect("#pragma omp atomic\npb->bf++;", 1, "OpenMP atomic on a bit-field or a bit-precise integer is not supported");
	expect("#pragma omp atomic\npb->w++;", 0, NULL);
	expect("#pragma omp atomic\ntt.a = tt.a + e;", 0, NULL);
	expect("#pragma omp atomic\ntt.a = tt.b + e;", 1, "the statement of an atomic update construct must have the form");

	/* Expected from [OMP52] 4.3.1.3: x as an indirection: the same on both sides is an update, another pointer is not. */
	expect("#pragma omp atomic\n*p = *p + e;", 0, NULL);
	expect("#pragma omp atomic\n*p = *q + e;", 1, "the statement of an atomic update construct must have the form");
	expect("#pragma omp atomic\n*(&x) = *(&x) + e;", 0, NULL);
	expect("#pragma omp atomic\n*(&x) = *(&y) + e;", 1, "the statement of an atomic update construct must have the form");

	/* Expected from [OMP52] 4.3.1.3: x with a side effect in the index is no update form (it would be evaluated twice). */
	expect("#pragma omp atomic\np[i++] = p[i++] + e;", 1, "the statement of an atomic update construct must have the form");

	/* Expected from [OMP52] 4.3.1.3: the form error of each operation names it and the first form of its row. */
	expect("#pragma omp atomic read\nx++;", 1, "the statement of an atomic read construct must have the form v = x;");
	expect("#pragma omp atomic write\nx++;", 1, "the statement of an atomic write construct must have the form x = expr;");
	expect("#pragma omp atomic\nx %= e;", 1, "the statement of an atomic update construct must have the form x++;");
	expect("#pragma omp atomic capture\nx++;", 1, "the statement of an atomic capture construct must have the form v = x++;");
	expect("#pragma omp atomic capture\nv = x;", 1, "the statement of an atomic capture construct must have the form v = x++;");
	expect("#pragma omp atomic\n{ x++; }", 1, "the statement of an atomic update construct must have the form");
	expect("#pragma omp atomic capture\n{ v = x; }", 1, "the statement of an atomic capture construct must have the form");
	expect("#pragma omp atomic capture\n{ v = x; x++; y++; }", 1, "the statement of an atomic capture construct must have the form");
	expect("#pragma omp atomic capture\n{ v = x; g(); }", 1, "the statement of an atomic capture construct must have the form");

	/* Expected from the conditional update forms being outside what this front end reads: in every operation and in a capture. */
	expect("#pragma omp atomic read\nif (x) v = x;", 1, "OpenMP atomic compare forms are not supported");
	expect("#pragma omp atomic capture\nif (x < e) x = e;", 1, "OpenMP atomic compare forms are not supported");
	expect("#pragma omp atomic capture\nv = x = x < e ? e : x;", 1, "OpenMP atomic compare forms are not supported");
	expect("#pragma omp atomic capture\n{ v = x; if (x < e) x = e; }", 1, "OpenMP atomic compare forms are not supported");

	/* Expected: x as an array element and a member in a capture. */
	expect("#pragma omp atomic capture\nv = p[1]++;", 0, NULL);
	expect("#pragma omp atomic capture\n{ v = st.m; st.m += 1; }", 0, NULL);
}

/*
 * Cases that pin down the loop constructs with order, the combined
 * constructs as parallel regions, and the shapes of the branches.
 */
static void
test_more_regions(void)
{
	static const char *const combined[] = {
		"#pragma omp parallel sections\n{ { va_start(ap, n); } }",
		"#pragma omp parallel masked\n{ va_start(ap, n); }",
		"#pragma omp parallel master\n{ va_start(ap, n); }",
		"#pragma omp parallel for\nfor (j = 0; j < 4; j++) { va_start(ap, n); }",
		"#pragma omp parallel\n{\n#pragma omp critical\n{\n#pragma omp masked\n{ va_start(ap, n); }\n}\n}",
		NULL
	};
	size_t index;

	/* Expected from [OMP52] 10.3: parallel for with order(concurrent) is itself such a region; flush is not a construct it may encounter. */
	expect("#pragma omp parallel for order(concurrent)\nfor (i = 0; i < n; i++) x = omp_get_thread_num();", 1,
	       "OpenMP runtime routines cannot be called in a region with order(concurrent)");
	expect("#pragma omp for order(concurrent)\nfor (i = 0; i < n; i++) {\n#pragma omp flush\n}", 1,
	       "a 'flush' construct cannot be encountered inside a region with order(concurrent)");

	/* Expected from [OMP52] 10.3 and 17.3: the combined constructs that start with parallel may be encountered. */
	expect("#pragma omp for order(concurrent)\nfor (i = 0; i < n; i++) {\n#pragma omp parallel sections\n{ g(); }\n}", 0, NULL);
	expect("#pragma omp for order(concurrent)\nfor (i = 0; i < n; i++) {\n#pragma omp parallel masked\ng();\n}", 0, NULL);

	/* Expected: the structured block of every construct that starts with parallel, and a construct some levels inside one, is in a parallel region. */
	for (index = 0; combined[index] != NULL; index++) {
		strcpy(source_text, "#include <stdarg.h>\nint j;\nvoid f(int n, ...)\n{\nva_list ap;\n");
		strcat(source_text, combined[index]);
		strcat(source_text, "\n}\n");
		expect_unit(source_text, FE_STD_C17, PP_STD_C17, 1, 1, "va_start cannot be used inside a parallel region");
	}

	/* Expected from [OMP52] 4.3: a continue in a switch of the block with no loop in it leaves the block; a case label in a loop of the block with no switch in it is a label of the outer switch. */
	expect("for (;;) {\n#pragma omp parallel\n{ switch (n) { case 1: continue; } }\n}", 1,
	       "a continue statement cannot leave an OpenMP structured block");
	expect("switch (n) {\ncase 0:\n;\n#pragma omp parallel\n{ while (n) { case 1: g(); } }\n}", 1,
	       "a case or default label of an enclosing switch cannot be inside an OpenMP structured block");

	/* Expected from [OMP52] 4.3: the value of a return and the declaration of a for statement are in the block; the return itself is one more error. */
	expect_unit("#include <stdarg.h>\nint f(int n, ...)\n{\nva_list ap;\n#pragma omp parallel\n{ return (va_start(ap, n), 1); }\n}\n",
		    FE_STD_C17, PP_STD_C17, 1, 2, "va_start cannot be used inside a parallel region");
	expect_unit("#include <stdarg.h>\nvoid g(void);\nvoid f(int n, ...)\n{\nva_list ap;\n#pragma omp parallel\n{ for (int t = (va_start(ap, n), 0); t < 1; t++) g(); }\n}\n",
		    FE_STD_C99, PP_STD_C99, 1, 1, "va_start cannot be used inside a parallel region");

	/* Expected from [C23] 6.7.3.6: the operand of a typeof of a variably modified type is evaluated in the block. */
	expect_unit("#include <stdarg.h>\nvoid f(int n, ...)\n{\nva_list ap;\nint vla[n];\n#pragma omp parallel\n{ typeof(*(va_start(ap, n), &vla)) b; (void)b; }\n}\n",
		    FE_STD_C23, PP_STD_C23, 1, 1, "va_start cannot be used inside a parallel region");
}

/*
 * Cases that pin down the checks of atomic: how a statement is read, which
 * operators are binary operators of the forms, and what makes two x the same.
 */
static void
test_atomic_shapes(void)
{
	/* Expected from [OMP52] 4.3.1.3: binop is one of + * - / & ^ | << >>; % and the comparisons are not. */
	expect("#pragma omp atomic\nx = x % e;", 1, "the statement of an atomic update construct must have the form");
	expect("#pragma omp atomic\nx = x < e;", 1, "the statement of an atomic update construct must have the form");
	expect("#pragma omp atomic\nx = e % x;", 1, "the statement of an atomic update construct must have the form");

	/* Expected from [OMP52] 4.3.1.3: a capture block is the read and the update of one x, in either order. */
	expect("#pragma omp atomic capture\n{ y++; v = x; }", 1, "the statement of an atomic capture construct must have the form");
	expect("#pragma omp atomic capture\n{ if (x < e) x = e; v = x; }", 1, "OpenMP atomic compare forms are not supported");
	expect("#pragma omp atomic capture\n{ v = x; while (n) g(); }", 1, "the statement of an atomic capture construct must have the form");
	expect("#pragma omp atomic capture\n{ while (n) g(); v = x; }", 1, "the statement of an atomic capture construct must have the form");

	/* Expected: only an expression statement has the form of the operations; the condition of a loop is not the statement. */
	expect("#pragma omp atomic read\nwhile (v = x) ;", 1, "the statement of an atomic read construct must have the form");
	expect("#pragma omp atomic write\nwhile (x = 1) ;", 1, "the statement of an atomic write construct must have the form");

	/* Expected: the same x on both sides is decided by the operators, the operands, the members and the indirections. */
	expect("#pragma omp atomic\np[i + 1] = p[i + 1] * e;", 0, NULL);
	expect("#pragma omp atomic\np[i + 1] = p[i - 1] * e;", 1, "the statement of an atomic update construct must have the form");
	expect("#pragma omp atomic\np[i + 1] = p[j + 1] * e;", 1, "the statement of an atomic update construct must have the form");
	expect("#pragma omp atomic\np[i] = p[i] * e;", 0, NULL);
	expect("#pragma omp atomic\np[0] = p[i] * e;", 1, "the statement of an atomic update construct must have the form");
	expect("#pragma omp atomic\npa[i] = pa[i] * e;", 0, NULL);
	expect("#pragma omp atomic\npa[2] = pa[2] + e;", 0, NULL);
	expect("#pragma omp atomic\ntt.a = tu.a + e;", 1, "the statement of an atomic update construct must have the form");
	expect("#pragma omp atomic\npb->w = pb->w + e;", 0, NULL);
	expect("#pragma omp atomic\npb->w = pb->bf + e;", 1, "the statement of an atomic update construct must have the form");
}

/*
 * The atomic record of the forms --x and v = --x, and the statements that
 * were not read.
 */
static void
test_atomic_edge(void)
{
	struct fe_test_unit unit;
	struct fe_omp *omp;
	struct fe_omp_clause clauses[2];
	unsigned long errors;
	int status;

	/* Expected from [OMP52] 4.3.1.3: v = --x captures the new value and subtracts one. */
	expect_atomic_record("#pragma omp atomic capture\nv = --x;", FE_OMP_AT_CAPTURE, 1, 0, FE_P_MINUS, "x", "v", "");
	expect_atomic_record("#pragma omp atomic capture\nv = x--;", FE_OMP_AT_CAPTURE, 0, 0, FE_P_MINUS, "x", "v", "");
	expect_atomic_record("#pragma omp atomic capture\n{ x++; v = x; }", FE_OMP_AT_CAPTURE, 1, 0, FE_P_PLUS, "x", "v", "");

	/* Expected: a construct without a statement is the error of the reader only, and nothing here reads it. */
	expect("#pragma omp atomic\n", 1, "expected a statement after the OpenMP directive");
	expect("#pragma omp parallel\n", 1, "expected a statement after the OpenMP directive");

	/* Expected from [OMP52] 15.8.4: the release of a clause that requires implies is not one of the restricted pairs, the one the program wrote is. */
	omp = parse_atomic(&unit, "#pragma omp atomic read\nv = x;");
	CHECK(omp != NULL);
	if (omp == NULL)
		return;

	memset(clauses, 0, sizeof(clauses));
	clauses[0].kind = FE_OMP_C_ATOMIC_OP;
	clauses[0].value = FE_OMP_AT_READ;
	clauses[1].kind = FE_OMP_C_MEM_ORDER;
	clauses[1].value = FE_OMP_MO_RELEASE;
	clauses[1].modifiers = 1;
	omp->clauses = clauses;
	omp->clause_count = 2;
	errors = fe_test_error_count(&unit);
	status = fe_omp_check(&unit.ctx, omp);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), errors);

	clauses[1].modifiers = 0;
	status = fe_omp_check(&unit.ctx, omp);
	CHECK_I64(status, -1);
	CHECK_U64(fe_test_error_count(&unit), errors + 1);

	fe_test_close(&unit);
}

/*
 * The cases 33: the same inputs without openmp.
 */
static void
test_without_openmp(void)
{
	/* Expected: without openmp no pragma is a directive, so the return, the goto and the va_start are ordinary C. */
	expect_unit(PRELUDE "#pragma omp parallel\n{ return; }" POSTLUDE, FE_STD_C17, PP_STD_C17, 0, 0, NULL);
	expect_unit(PRELUDE "goto L;\n#pragma omp parallel\n{\nL: g();\n}" POSTLUDE, FE_STD_C17, PP_STD_C17, 0, 0, NULL);
	expect_unit("#include <stdarg.h>\nvoid f(int n, ...)\n{\nva_list ap;\n#pragma omp parallel\n{ va_start(ap, n); va_end(ap); }\n}\n",
		    FE_STD_C17, PP_STD_C17, 0, 0, NULL);
}

/*
 * The cases 34 to 37: the statements of a section are the sections
 * construct's own.
 */
static void
test_sections(void)
{
	/* Expected from [OMP52] 4.3 and 11.3: a return in a section leaves the structured block. */
	expect("#pragma omp parallel\n{\n#pragma omp sections\n{\n#pragma omp section\n{ return; }\n}\n}", 1,
	       "a return statement cannot leave an OpenMP structured block");

	/* Expected from [OMP52] 4.3: a case label of a switch around the sections is outside the block. */
	expect("switch (n) {\ncase 0:\n;\n#pragma omp sections\n{\n#pragma omp section\n{ case 1: g(); }\n}\n}", 1,
	       "a case or default label of an enclosing switch cannot be inside an OpenMP structured block");

	/* Expected from [OMP52] 4.3: a break out of the second section and a continue out of the first sequence leave the block. */
	expect("for (;;) {\n#pragma omp sections\n{\ng();\n#pragma omp section\nbreak;\n}\n}", 1,
	       "a break statement cannot leave an OpenMP structured block");
	expect("for (;;) {\n#pragma omp sections\n{\ncontinue;\n}\n}", 1,
	       "a continue statement cannot leave an OpenMP structured block");

	/* Expected from [OMP52] 4.3: a break of a loop inside a section stays in the block. */
	expect("#pragma omp sections\n{\n#pragma omp section\n{ for (;;) break; }\n}", 0, NULL);

	/* Expected: a parallel sections construct is checked the same way. */
	expect("#pragma omp parallel sections\n{\n#pragma omp section\n{ return; }\n}", 1,
	       "a return statement cannot leave an OpenMP structured block");
}

/*
 * Returns the construct of the first FE_S_OMP among the items of the body
 * of f, or NULL.
 */
static struct fe_omp *
first_omp(
	const struct fe_stmt *body)
{
	unsigned index;

	/* The first construct item. */
	for (index = 0; index < body->item_count; index++) {
		if (body->items[index]->kind == FE_S_OMP)
			return body->items[index]->omp;
	}

	return NULL;
}

/*
 * Returns the name an expression names through its conversions, or "" when
 * it is not an identifier.
 */
static const char *
name_of(
	const struct fe_expr *expr)
{
	/* Looks through the implicit conversions. */
	while (expr != NULL && expr->kind == FE_E_CONVERT)
		expr = expr->left;

	if (expr == NULL || expr->kind != FE_E_IDENT)
		return "";

	return expr->name;
}

/*
 * Parses an atomic construct and returns its record through *unit; the
 * construct is NULL when the source did not parse.
 */
static struct fe_omp *
parse_atomic(
	struct fe_test_unit *unit,
	const char *body)
{
	const struct fe_stmt *function_body;
	int status;

	strcpy(source_text, PRELUDE);
	strcat(source_text, body);
	strcat(source_text, POSTLUDE);
	status = open_unit(unit, source_text, FE_STD_C17, PP_STD_C17, 1);
	if (status != 0)
		return NULL;

	fe_test_parse(unit);
	function_body = fe_test_function_body(unit, "f");
	CHECK(function_body != NULL);
	if (function_body == NULL)
		return NULL;

	return first_omp(function_body);
}

/*
 * Checks omp->atomic of one accepted statement: operation, capture order,
 * operand order, operator and the names of x, v and expr ("" for none).
 */
static void
expect_atomic_record(
	const char *body,
	enum fe_omp_atomic_op op,
	int capture_new,
	int value_on_left,
	enum fe_punct binop,
	const char *x,
	const char *v,
	const char *expr)
{
	struct fe_test_unit unit;
	struct fe_omp *omp;

	omp = parse_atomic(&unit, body);
	CHECK(omp != NULL);
	if (omp == NULL)
		return;

	CHECK_U64(fe_test_error_count(&unit), 0);
	CHECK(omp->atomic != NULL);
	if (omp->atomic != NULL) {
		CHECK_I64(omp->atomic->op, op);
		CHECK_I64(omp->atomic->capture_new, capture_new);
		CHECK_I64(omp->atomic->value_on_left, value_on_left);
		CHECK_I64(omp->atomic->binop, binop);
		CHECK_STR(name_of(omp->atomic->x), x);
		CHECK_STR(name_of(omp->atomic->v), v);
		CHECK_STR(name_of(omp->atomic->expr), expr);
		if (omp->atomic->v == NULL)
			CHECK_STR("", v);
	}

	fe_test_close(&unit);
}

/*
 * The record the checks leave for the translation.
 */
static void
test_atomic_record(void)
{
	struct fe_test_unit unit;
	struct fe_omp *omp;

	/* Expected from [OMP52] 4.3.1.3: v = x reads x into v. */
	expect_atomic_record("#pragma omp atomic read\nv = x;", FE_OMP_AT_READ, 0, 0, FE_P_NONE, "x", "v", "");

	/* Expected: x = e writes e to x. */
	expect_atomic_record("#pragma omp atomic write\nx = e;", FE_OMP_AT_WRITE, 0, 0, FE_P_NONE, "x", "", "e");

	/* Expected: x++ adds one, x-- and --x subtract one; there is no expression. */
	expect_atomic_record("#pragma omp atomic\nx++;", FE_OMP_AT_UPDATE, 0, 0, FE_P_PLUS, "x", "", "");
	expect_atomic_record("#pragma omp atomic\n--x;", FE_OMP_AT_UPDATE, 0, 0, FE_P_MINUS, "x", "", "");

	/* Expected: x binop= e and x = x binop e have x on the left; x = e binop x has the value on the left. */
	expect_atomic_record("#pragma omp atomic\nx *= e;", FE_OMP_AT_UPDATE, 0, 0, FE_P_STAR, "x", "", "e");
	expect_atomic_record("#pragma omp atomic\nx = x << e;", FE_OMP_AT_UPDATE, 0, 0, FE_P_SHL, "x", "", "e");
	expect_atomic_record("#pragma omp atomic\nx = e - x;", FE_OMP_AT_UPDATE, 0, 1, FE_P_MINUS, "x", "", "e");

	/* Expected: v = x++ captures the old value, v = ++x and v = x += e the new one. */
	expect_atomic_record("#pragma omp atomic capture\nv = x++;", FE_OMP_AT_CAPTURE, 0, 0, FE_P_PLUS, "x", "v", "");
	expect_atomic_record("#pragma omp atomic capture\nv = ++x;", FE_OMP_AT_CAPTURE, 1, 0, FE_P_PLUS, "x", "v", "");
	expect_atomic_record("#pragma omp atomic capture\nv = x += e;", FE_OMP_AT_CAPTURE, 1, 0, FE_P_PLUS, "x", "v", "e");
	expect_atomic_record("#pragma omp atomic capture\nv = x = e - x;", FE_OMP_AT_CAPTURE, 1, 1, FE_P_MINUS, "x", "v", "e");

	/* Expected: { v = x; update } captures the old value, { update v = x; } the new one. */
	expect_atomic_record("#pragma omp atomic capture\n{ v = x; x += e; }", FE_OMP_AT_CAPTURE, 0, 0, FE_P_PLUS, "x", "v", "e");
	expect_atomic_record("#pragma omp atomic capture\n{ x -= e; v = x; }", FE_OMP_AT_CAPTURE, 1, 0, FE_P_MINUS, "x", "v", "e");
	expect_atomic_record("#pragma omp atomic capture\n{ v = x; x--; }", FE_OMP_AT_CAPTURE, 0, 0, FE_P_MINUS, "x", "v", "");

	/* Expected: a statement that is not accepted leaves no record. */
	omp = parse_atomic(&unit, "#pragma omp atomic\nx = y + 1;");
	CHECK(omp != NULL);
	if (omp != NULL)
		CHECK(omp->atomic == NULL);

	fe_test_close(&unit);
}

/*
 * Runs the cases and reports the result.
 */
int
main(void)
{
	int status;

	test_stand_alone();
	test_nesting();
	test_branches();
	test_goto();
	test_va_start();
	test_order_concurrent();
	test_atomic_forms();
	test_atomic_memory_order();
	test_without_openmp();
	test_sections();
	test_atomic_record();
	test_nesting_table();
	test_nesting_more();
	test_walk_positions();
	test_atomic_more();
	test_more_regions();
	test_atomic_shapes();
	test_atomic_edge();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_omp_check");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
