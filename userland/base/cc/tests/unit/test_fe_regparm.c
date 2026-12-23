/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the regparm attribute in the front end.
 *
 * The expectations are written by hand from the rules the attribute follows:
 * on an i386 target regparm(n) goes on the first function type that
 * stripping the pointers and the arrays from the declared type reaches,
 * wherever it was written (the specifiers, after the declarator, a typedef, a
 * member, a parameter); a number above 3 and two different numbers in one
 * declaration are errors; 0 is the ordinary convention; a function type with
 * another number is another type; a later declaration that names no number
 * has the one an earlier declaration named; any other target warns and
 * ignores the attribute whatever its number.  The printed form of a type
 * carries " __attribute__((regparm(n)))" after the parameter list, and the IR
 * text carries "regparm1" to "regparm3" on a function and on a call that is
 * not variadic.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"
#include "tests/unit/fe_testlib.h"

static void check_type(const char *source, const char *name, const char *expected);
static void check_counts(const char *target, const char *source, unsigned long errors, unsigned long warnings, const char *text);
static void check_expression_type(const char *declarations, const char *expression, const char *expected);
static void check_ir(const char *target, const char *source, const char *wanted, int present);

static void test_places(void);
static void test_range(void);
static void test_conflicts(void);
static void test_not_a_function(void);
static void test_pointer_compatibility(void);
static void test_redeclaration(void);
static void test_other_targets(void);
static void test_ir_convention(void);

/*
 * Checks that the declaration source makes the symbol name have the printed type expected, on i386.
 */
static void
check_type(
	const char *source,
	const char *name,
	const char *expected)
{
	struct fe_test_unit unit;
	const char *printed;
	int status;

	status = fe_test_open(&unit, "i386", source, FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	fe_test_parse(&unit);
	printed = fe_test_type_of(&unit, name);
	if (printed == NULL || strcmp(printed, expected) != 0)
		printf("  source: %s  printed: %s\n", source, printed != NULL ? printed : "(none)");

	CHECK_U64(fe_test_error_count(&unit), 0);
	CHECK_STR(printed, expected);
	fe_test_close(&unit);
}

/*
 * Checks the number of errors and warnings of source on target, and that the diagnostics contain text when text is not NULL.
 */
static void
check_counts(
	const char *target,
	const char *source,
	unsigned long errors,
	unsigned long warnings,
	const char *text)
{
	struct fe_test_unit unit;
	unsigned long found;
	int status;

	status = fe_test_open(&unit, target, source, FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	fe_test_parse(&unit);
	found = fe_test_error_count(&unit);
	if (found != errors || unit.diag.warning_count != warnings)
		printf("  source: %s  errors %lu warnings %lu\n", source, found, (unsigned long)unit.diag.warning_count);

	CHECK_U64(found, errors);
	CHECK_U64(unit.diag.warning_count, warnings);
	if (text != NULL)
		CHECK_I64(fe_test_diag_contains(&unit, text), 1);

	fe_test_close(&unit);
}

/*
 * Checks the printed type of an expression written after declarations, on i386.
 */
static void
check_expression_type(
	const char *declarations,
	const char *expression,
	const char *expected)
{
	struct zc_buf type_text;
	struct zc_buf diagnostics;
	int status;

	status = fe_test_expr_type("i386", declarations, expression, &type_text, &diagnostics);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	CHECK_STR((const char *)type_text.data, expected);
	zc_buf_free(&type_text);
	zc_buf_free(&diagnostics);
}

/*
 * Checks that the IR text of a translated source contains wanted (present 1) or does not (present 0).
 */
static void
check_ir(
	const char *target,
	const char *source,
	const char *wanted,
	int present)
{
	struct fe_test_unit unit;
	struct zc_buf text;
	int status;
	int found;

	status = fe_test_open(&unit, target, source, 0);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	if (status == 0) {
		zc_buf_init(&text);
		ir_print(&unit.module, &text);
		zc_buf_putc(&text, 0);
		found = strstr((const char *)text.data, wanted) != NULL;
		if (found != present)
			printf("  source: %s  IR:\n%s", source, (const char *)text.data);

		CHECK_I64(found, present);
		zc_buf_free(&text);
	}

	fe_test_close(&unit);
}

/*
 * Checks where the attribute may stand: the specifiers, after the declarator, a pointer, a typedef, a member and a parameter.
 */
static void
test_places(void)
{
	/* In the specifiers, before the name: the function itself has the convention. */
	check_type("int __attribute__((regparm(2))) f(int, int);\n", "f", "function(int, int) __attribute__((regparm(2))) returning int");

	/* After the declarator. */
	check_type("int g(int) __attribute__((regparm(1)));\n", "g", "function(int) __attribute__((regparm(1))) returning int");

	/* The underscored spelling. */
	check_type("int __attribute__((__regparm__(3))) h(int, int, int);\n", "h", "function(int, int, int) __attribute__((regparm(3))) returning int");

	/* Inside the parentheses of a pointer to function, before the star. */
	check_type("int (__attribute__((regparm(2))) *p)(int, int);\n", "p", "pointer to function(int, int) __attribute__((regparm(2))) returning int");

	/* A typedef carries it to the objects declared with the typedef name. */
	check_type("typedef int (__attribute__((regparm(1))) *fn_t)(int);\nfn_t v;\n", "v", "pointer to function(int) __attribute__((regparm(1))) returning int");
	check_type("typedef int __attribute__((regparm(3))) fun_t(int, int, int);\nfun_t w;\n", "w", "function(int, int, int) __attribute__((regparm(3))) returning int");

	/* A parameter of pointer to function type. */
	check_type("void h2(int (__attribute__((regparm(2))) *cb)(int, int));\n", "h2", "function(pointer to function(int, int) __attribute__((regparm(2))) returning int) returning void");

	/* A member of a structure, read through the structure. */
	check_expression_type("struct S { int (__attribute__((regparm(1))) *cb)(int); } s;\n", "s.cb", "pointer to function(int) __attribute__((regparm(1))) returning int");

	/* Another attribute in the same list is no hindrance. */
	check_counts("i386", "int __attribute__((regparm(2), noinline)) f(int, int);\n", 0, 0, NULL);
}

/*
 * Checks the number: 0 is the ordinary convention, 3 is the most, 4 and above are errors, and the argument is needed.
 */
static void
test_range(void)
{
	check_type("int __attribute__((regparm(0))) f(int);\n", "f", "function(int) returning int");
	check_counts("i386", "int __attribute__((regparm(4))) f(int);\n", 1, 0, "'regparm' parameter must be between 0 and 3 inclusive");
	check_counts("i386", "int __attribute__((regparm(100))) f(int);\n", 1, 0, "'regparm' parameter must be between 0 and 3 inclusive");
	check_counts("i386", "int __attribute__((regparm)) f(int);\n", 1, 0, NULL);
}

/*
 * Checks that two different numbers are an error, wherever they stand.
 */
static void
test_conflicts(void)
{
	/* In one attribute list. */
	check_counts("i386", "int __attribute__((regparm(1), regparm(2))) f(int);\n", 1, 0, "conflicting 'regparm' attributes");

	/* In two lists of the specifiers. */
	check_counts("i386", "int __attribute__((regparm(1))) __attribute__((regparm(2))) f(int);\n", 1, 0, "conflicting 'regparm' attributes");

	/* One in the specifiers and one in the declarator. */
	check_counts("i386", "int __attribute__((regparm(1))) f(int) __attribute__((regparm(2)));\n", 1, 0, "conflicting 'regparm' attributes");

	/* Another number over the one a typedef carries. */
	check_counts("i386", "typedef int __attribute__((regparm(1))) FN(int);\n__attribute__((regparm(2))) FN f;\n", 1, 0, "conflicting 'regparm' attributes");

	/* The same number twice is not a conflict, and neither is 0 beside another number. */
	check_counts("i386", "int __attribute__((regparm(2))) f(int, int) __attribute__((regparm(2)));\n", 0, 0, NULL);
	check_counts("i386", "int __attribute__((regparm(0), regparm(2))) f(int, int);\n", 0, 0, NULL);
}

/*
 * Checks the attribute on something that is not a function.
 */
static void
test_not_a_function(void)
{
	check_counts("i386", "int __attribute__((regparm(1))) x;\n", 0, 1, "'regparm' attribute only applies to function types; ignored");
	check_type("int __attribute__((regparm(1))) x;\n", "x", "int");
	check_counts("i386", "int (__attribute__((regparm(1))) *p);\n", 0, 1, "'regparm' attribute only applies to function types; ignored");
}

/*
 * Checks that a different number makes a different type: an assignment between pointers that differ warns, a cast is allowed, and the same number does not warn.
 */
static void
test_pointer_compatibility(void)
{
	check_counts("i386", "int (*plain)(int);\nint (__attribute__((regparm(1))) *rp)(int);\nvoid k(void) { plain = rp; }\n", 0, 1, "incompatible pointer types in assignment");
	check_counts("i386", "int (*plain)(int);\nint (__attribute__((regparm(1))) *rp)(int);\nvoid k(void) { rp = plain; }\n", 0, 1, "incompatible pointer types in assignment");
	check_counts("i386", "int (__attribute__((regparm(1))) *a)(int);\nint (__attribute__((regparm(2))) *b)(int);\nvoid k(void) { a = b; }\n", 0, 1, "incompatible pointer types in assignment");
	check_counts("i386", "int (__attribute__((regparm(2))) *a)(int);\nint (__attribute__((regparm(2))) *b)(int);\nvoid k(void) { a = b; }\n", 0, 0, NULL);

	/* The warning names the number in both types. */
	check_counts("i386", "int (*plain)(int);\nint (__attribute__((regparm(1))) *rp)(int);\nvoid k(void) { plain = rp; }\n", 0, 1, "from 'pointer to function(int) __attribute__((regparm(1))) returning int' to 'pointer to function(int) returning int'");

	/* A cast is allowed. */
	check_counts("i386", "int (*plain)(int);\nint (__attribute__((regparm(1))) *rp)(int);\nvoid k(void) { plain = (int (*)(int))rp; }\n", 0, 0, NULL);

	/* A function name converts to a pointer of its own number. */
	check_counts("i386", "int __attribute__((regparm(2))) f(int, int);\nint (__attribute__((regparm(2))) *a)(int, int) = f;\n", 0, 0, NULL);
	check_counts("i386", "int __attribute__((regparm(2))) f(int, int);\nint (*a)(int, int) = f;\n", 0, 1, "incompatible pointer types");
}

/*
 * Checks the declarations of one function: a later one that names no number has the earlier one, and one that names another is a conflict.
 */
static void
test_redeclaration(void)
{
	/* A definition after a declaration of regparm is of regparm. */
	check_counts("i386", "int __attribute__((regparm(2))) f(int, int);\nint f(int x, int y) { return x + y; }\n", 0, 0, NULL);
	check_type("int __attribute__((regparm(2))) f(int, int);\nint f(int x, int y) { return x + y; }\n", "f", "function(int, int) __attribute__((regparm(2))) returning int");

	/* So is another declaration. */
	check_type("int __attribute__((regparm(2))) f(int, int);\nint f(int, int);\n", "f", "function(int, int) __attribute__((regparm(2))) returning int");

	/* The number written again is fine. */
	check_counts("i386", "int __attribute__((regparm(2))) f(int, int);\nint __attribute__((regparm(2))) f(int, int);\n", 0, 0, NULL);

	/* A declaration of regparm after one that names none is a conflict, and so is another number. */
	check_counts("i386", "int f(int);\nint __attribute__((regparm(1))) f(int);\n", 1, 0, "conflicting types for 'f'");
	check_counts("i386", "int __attribute__((regparm(1))) f(int);\nint __attribute__((regparm(2))) f(int);\n", 1, 0, "conflicting types for 'f'");
}

/*
 * Checks the targets that have no regparm: the attribute warns and is skipped, whatever its number.
 */
static void
test_other_targets(void)
{
	check_counts("x86_64", "int __attribute__((regparm(1))) f(int);\n", 0, 1, "'regparm' attribute is ignored on this target");
	check_counts("x86_64", "int __attribute__((regparm(4))) f(int);\n", 0, 1, "'regparm' attribute is ignored on this target");
	check_counts("arm64", "int __attribute__((regparm(2))) f(int, int);\n", 0, 1, "'regparm' attribute is ignored on this target");
	check_counts("riscv64", "int (__attribute__((regparm(3))) *p)(int, int, int);\n", 0, 1, "'regparm' attribute is ignored on this target");

	/* The type has no convention, so both pointers are compatible. */
	check_counts("arm64", "int (*a)(int);\nint (__attribute__((regparm(1))) *b)(int);\nvoid k(void) { a = b; }\n", 0, 1, NULL);
}

/*
 * Checks the convention in the IR: a function of regparm and a call of one by name or through a pointer carry the word, a variadic one and the default ones do not.
 */
static void
test_ir_convention(void)
{
	/* A definition has it on its head. */
	check_ir("i386", "int __attribute__((regparm(2))) f(int x, int y) { return x + y; }\n", "func $f global regparm2 (", 1);
	check_ir("i386", "int f(int x) { return x; }\n", "regparm", 0);
	check_ir("i386", "int __attribute__((regparm(0))) f(int x) { return x; }\n", "regparm", 0);

	/* A call by name takes the number of the declaration. */
	check_ir("i386", "int __attribute__((regparm(3))) c(int, int, int);\nint d(int x) { return c(x, x, x); }\n", "regparm3", 1);
	check_ir("i386", "int c(int);\nint d(int x) { return c(x); }\n", "regparm", 0);

	/* A call through a pointer takes the number of the pointed function type. */
	check_ir("i386", "int d(int (__attribute__((regparm(1))) *p)(int), int x) { return p(x); }\n", " regparm1", 1);

	/* A definition that took the number from an earlier declaration has it. */
	check_ir("i386", "int __attribute__((regparm(2))) f(int, int);\nint f(int x, int y) { return x + y; }\n", "func $f global regparm2 (", 1);

	/* A variadic function has none in the IR, the type keeps it. */
	check_ir("i386", "int __attribute__((regparm(2))) v(int n, ...);\nint d(void) { return v(1, 2); }\n", "regparm", 0);
	check_ir("i386", "int __attribute__((regparm(2))) v(int n, ...) { return n; }\n", "regparm", 0);

	/* Another target has none. */
	check_ir("x86_64", "int __attribute__((regparm(2))) f(int x, int y) { return x + y; }\n", "regparm", 0);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_places();
	test_range();
	test_conflicts();
	test_not_a_function();
	test_pointer_compatibility();
	test_redeclaration();
	test_other_targets();
	test_ir_convention();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_regparm");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
