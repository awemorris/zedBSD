/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the ms_abi and sysv_abi attributes in the front end, and of
 * the byte order mark at the start of a source.
 *
 * The expectations are written by hand from the rules the attributes follow:
 * the convention goes on the first function type that stripping the pointers
 * and the arrays from the declared type reaches, wherever it was written
 * (the specifiers, the declarator before the star or after the name, a
 * typedef, a member, a parameter); two different conventions in one
 * declaration are an error; a function of the Microsoft convention does not
 * take or return a long double and is not defined with a variable argument
 * list; a convention that differs makes two function types differ; another
 * target than x86_64 warns and ignores the attributes.  The printed form of a
 * type carries the Microsoft convention as " __attribute__((ms_abi))" after
 * the parameter list, and no word for the System V one.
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
static void check_error_text(const char *source, const char *text);
static void check_expression_type(const char *declarations, const char *expression, const char *expected);
static void check_ir(const char *source, const char *wanted, int present);

static void test_places(void);
static void test_underscored_names(void);
static void test_declarator_forms(void);
static void test_nested_declarator(void);
static void test_typedef_convention(void);
static void test_not_a_function(void);
static void test_conflicts(void);
static void test_pointer_compatibility(void);
static void test_redeclaration(void);
static void test_standard_syntax(void);
static void test_other_targets(void);
static void test_ms_type_rules(void);
static void test_ir_convention(void);
static void test_byte_order_mark(void);

/*
 * Checks that the declaration source makes the symbol name have the printed type expected.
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

	status = fe_test_open(&unit, "x86_64", source, FE_TEST_NO_CODEGEN);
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
 * Checks that source gives at least one error on x86_64 under C99, and that the diagnostics contain text when text is not NULL; how many messages one break causes is not part of the rule.
 */
static void
check_error_text(
	const char *source,
	const char *text)
{
	struct fe_test_unit unit;
	int status;

	status = fe_test_open(&unit, "x86_64", source, FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	/* _Complex is a keyword from C99 on; the keyword table is built again after the standard changes. */
	unit.options.standard = FE_STD_C99;
	unit.pp_options.standard = PP_STD_C99;
	fe_lexer_init(&unit.ctx.lexer, unit.pp, &unit.ctx.arena, unit.target, &unit.options, &unit.diag);
	fe_test_parse(&unit);
	CHECK(fe_test_error_count(&unit) >= 1);
	if (text != NULL)
		CHECK_I64(fe_test_diag_contains(&unit, text), 1);

	fe_test_close(&unit);
}

/*
 * Checks the printed type of an expression written after declarations.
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

	status = fe_test_expr_type("x86_64", declarations, expression, &type_text, &diagnostics);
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
	const char *source,
	const char *wanted,
	int present)
{
	struct fe_test_unit unit;
	struct zc_buf text;
	int status;
	int found;

	status = fe_test_open(&unit, "x86_64", source, 0);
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
 * Checks where the attribute may stand: the specifiers, after the declarator, in a typedef, in a member, in a parameter, and in an array of pointers.
 */
static void
test_places(void)
{
	/* In the specifiers, before the name: the function itself has the convention. */
	check_type("int __attribute__((ms_abi)) f(int);\n", "f", "function(int) __attribute__((ms_abi)) returning int");

	/* After the declarator. */
	check_type("int g(int) __attribute__((ms_abi));\n", "g", "function(int) __attribute__((ms_abi)) returning int");

	/* Inside the parentheses of a pointer to function, before the star. */
	check_type("int (__attribute__((ms_abi)) *p)(int);\n", "p", "pointer to function(int) __attribute__((ms_abi)) returning int");

	/* After the star. */
	check_type("int (* __attribute__((ms_abi)) q)(int);\n", "q", "pointer to function(int) __attribute__((ms_abi)) returning int");

	/* Before the star of a pointer with a qualifier, the qualifier is kept. */
	check_type("int (__attribute__((ms_abi)) * const r)(int);\n", "r", "const pointer to function(int) __attribute__((ms_abi)) returning int");

	/* Through an array of pointers. */
	check_type("int (__attribute__((ms_abi)) *t[2])(int);\n", "t", "array[2] of pointer to function(int) __attribute__((ms_abi)) returning int");

	/* A pointer to a pointer to function. */
	check_type("int (__attribute__((ms_abi)) **pp)(int);\n", "pp", "pointer to pointer to function(int) __attribute__((ms_abi)) returning int");

	/* A typedef carries it to the objects declared with the typedef name. */
	check_type("typedef int (__attribute__((ms_abi)) *fn_t)(int);\nfn_t v;\n", "v", "pointer to function(int) __attribute__((ms_abi)) returning int");
	check_type("typedef int __attribute__((ms_abi)) fun_t(int);\nfun_t w;\n", "w", "function(int) __attribute__((ms_abi)) returning int");

	/* A parameter of pointer to function type. */
	check_type("void h(int (__attribute__((ms_abi)) *cb)(int));\n", "h", "function(pointer to function(int) __attribute__((ms_abi)) returning int) returning void");

	/* A member of a structure, read through the structure. */
	check_expression_type("struct S { int (__attribute__((ms_abi)) *cb)(int); } s;\n", "s.cb", "pointer to function(int) __attribute__((ms_abi)) returning int");

	/* An abstract declarator in a cast. */
	check_expression_type("int (*src)(int);\n", "(int (__attribute__((ms_abi)) *)(int))src", "pointer to function(int) __attribute__((ms_abi)) returning int");

	/* The result type of a function is not the function: the convention is on the function that is declared. */
	check_type("int *__attribute__((ms_abi)) rp(void);\n", "rp", "function(void) __attribute__((ms_abi)) returning pointer to int");
}

/*
 * Checks that the underscored spellings are the same attributes, and that sysv_abi is recorded without a word in the type.
 */
static void
test_underscored_names(void)
{
	check_type("int __attribute__((__ms_abi__)) f(int);\n", "f", "function(int) __attribute__((ms_abi)) returning int");
	check_type("int (__attribute__((__ms_abi__)) *p)(int);\n", "p", "pointer to function(int) __attribute__((ms_abi)) returning int");
	check_type("int __attribute__((sysv_abi)) g(int);\n", "g", "function(int) returning int");
	check_type("int __attribute__((__sysv_abi__)) h(int);\n", "h", "function(int) returning int");
	check_counts("x86_64", "int __attribute__((ms_abi, noinline)) f(int);\n", 0, 0, NULL);
}

/*
 * Checks the declarators that start with an attribute where a name or a star is expected.
 */
static void
test_declarator_forms(void)
{
	/* An attribute, then a star, then the name, in a parameter of a prototype. */
	check_counts("x86_64", "int apply(int (__attribute__((ms_abi)) *f)(int), int x);\n", 0, 0, NULL);

	/* Two attributes before the star. */
	check_counts("x86_64", "int (__attribute__((ms_abi)) __attribute__((unused)) *f)(int);\n", 0, 0, NULL);

	/* An attribute between two stars. */
	check_type("int (* __attribute__((ms_abi)) *f)(int);\n", "f", "pointer to pointer to function(int) __attribute__((ms_abi)) returning int");

	/* An abstract parameter. */
	check_type("int apply(int (__attribute__((ms_abi)) *)(int));\n", "apply", "function(pointer to function(int) __attribute__((ms_abi)) returning int) returning int");

	/* Pointers that were written before and after an attribute keep their order: a pointer to a const pointer. */
	check_type("int (* const __attribute__((ms_abi)) * f)(int);\n", "f", "pointer to const pointer to function(int) __attribute__((ms_abi)) returning int");
}

/*
 * Checks the attributes inside a nested declarator: they go on the type the
 * nested declarator receives, not on the function that is declared.
 */
static void
test_nested_declarator(void)
{
	/* A function that returns a pointer to a function of the convention: the function itself keeps none. */
	check_type("typedef int U;\nU (__attribute__((ms_abi)) *lookup(int k))(U, U);\n", "lookup", "function(int) returning pointer to function(int, int) __attribute__((ms_abi)) returning int");
	check_type("typedef int U;\nU (* __attribute__((ms_abi)) lookup(int))(U, U);\n", "lookup", "function(int) returning pointer to function(int, int) __attribute__((ms_abi)) returning int");

	/* The convention written after the whole declarator, or among the specifiers, is the function's own. */
	check_type("typedef int U;\nU (*lookup(int k))(U, U) __attribute__((ms_abi));\n", "lookup", "function(int) __attribute__((ms_abi)) returning pointer to function(int, int) returning int");
	check_type("typedef int U;\nU __attribute__((ms_abi)) (*lookup(int k))(U, U);\n", "lookup", "function(int) __attribute__((ms_abi)) returning pointer to function(int, int) returning int");

	/* Both at once: each goes on its own function. */
	check_type("typedef int U;\nU __attribute__((ms_abi)) (__attribute__((sysv_abi)) *lookup(int k))(U, U);\n", "lookup", "function(int) __attribute__((ms_abi)) returning pointer to function(int, int) returning int");

	/* A convention in a nested declarator that reaches no function warns. */
	check_counts("x86_64", "int (__attribute__((ms_abi)) *p);\n", 0, 1, "'ms_abi' attribute only applies to function types; ignored");
}

/*
 * Checks a convention written over the convention a typedef carries.
 */
static void
test_typedef_convention(void)
{
	/* The same convention again is fine. */
	check_counts("x86_64", "typedef int __attribute__((ms_abi)) FN(int);\n__attribute__((ms_abi)) FN f;\n", 0, 0, NULL);

	/* Another one is an error, for a typedef of a function and for one of a pointer to function. */
	check_counts("x86_64", "typedef int __attribute__((ms_abi)) FN(int);\n__attribute__((sysv_abi)) FN f;\n", 1, 0, "'ms_abi' and 'sysv_abi' attributes are not compatible");
	check_counts("x86_64", "typedef int (__attribute__((ms_abi)) *FP)(int);\n__attribute__((sysv_abi)) FP g;\n", 1, 0, "'ms_abi' and 'sysv_abi' attributes are not compatible");
	check_counts("x86_64", "typedef int __attribute__((sysv_abi)) FN(int);\n__attribute__((ms_abi)) FN f;\n", 1, 0, "'ms_abi' and 'sysv_abi' attributes are not compatible");
}

/*
 * Checks the attributes on something that is not a function.
 */
static void
test_not_a_function(void)
{
	check_counts("x86_64", "int __attribute__((ms_abi)) x;\n", 0, 1, "'ms_abi' attribute only applies to function types; ignored");
	check_counts("x86_64", "int __attribute__((sysv_abi)) y;\n", 0, 1, "'sysv_abi' attribute only applies to function types; ignored");
	check_counts("x86_64", "int *__attribute__((ms_abi)) z;\n", 0, 1, NULL);
	check_type("int __attribute__((ms_abi)) x;\n", "x", "int");
}

/*
 * Checks that two different conventions are an error, wherever they stand.
 */
static void
test_conflicts(void)
{
	/* In one attribute list. */
	check_counts("x86_64", "int __attribute__((ms_abi, sysv_abi)) f(void);\n", 1, 0, "'ms_abi' and 'sysv_abi' attributes are not compatible");

	/* In two lists of the specifiers. */
	check_counts("x86_64", "int __attribute__((ms_abi)) __attribute__((sysv_abi)) f(void);\n", 1, 0, "'ms_abi' and 'sysv_abi' attributes are not compatible");

	/* One in the specifiers and one in the declarator. */
	check_counts("x86_64", "int __attribute__((ms_abi)) f(void) __attribute__((sysv_abi));\n", 1, 0, "'ms_abi' and 'sysv_abi' attributes are not compatible");

	/* One inside the nested declarator and one outside it. */
	check_counts("x86_64", "int (__attribute__((ms_abi)) *p)(void) __attribute__((sysv_abi));\n", 1, 0, "'ms_abi' and 'sysv_abi' attributes are not compatible");

	/* The same convention twice is not a conflict. */
	check_counts("x86_64", "int __attribute__((ms_abi)) f(void) __attribute__((ms_abi));\n", 0, 0, NULL);
}

/*
 * Checks that a different convention makes a different type: an assignment between pointers that differ warns, a cast is allowed, and the same convention does not warn.
 */
static void
test_pointer_compatibility(void)
{
	/* An assignment from the Microsoft convention to the default one has pointer types that are not compatible. */
	check_counts("x86_64", "int (*plain)(int);\nint (__attribute__((ms_abi)) *ms)(int);\nvoid k(void) { plain = ms; }\n", 0, 1, "incompatible pointer types in assignment");

	/* And the other way. */
	check_counts("x86_64", "int (*plain)(int);\nint (__attribute__((ms_abi)) *ms)(int);\nvoid k(void) { ms = plain; }\n", 0, 1, "incompatible pointer types in assignment");

	/* The System V convention is the default one on this target. */
	check_counts("x86_64", "int (*plain)(int);\nint (__attribute__((sysv_abi)) *sysv)(int);\nvoid k(void) { plain = sysv; sysv = plain; }\n", 0, 0, NULL);

	/* The same convention on both sides is compatible. */
	check_counts("x86_64", "int (__attribute__((ms_abi)) *a)(int);\nint (__attribute__((ms_abi)) *b)(int);\nvoid k(void) { a = b; }\n", 0, 0, NULL);

	/* A cast is allowed. */
	check_counts("x86_64", "int (*plain)(int);\nint (__attribute__((ms_abi)) *ms)(int);\nvoid k(void) { plain = (int (*)(int))ms; }\n", 0, 0, NULL);

	/* A function name converts to a pointer of its own convention. */
	check_counts("x86_64", "int __attribute__((ms_abi)) f(int);\nint (__attribute__((ms_abi)) *a)(int) = f;\n", 0, 0, NULL);
	check_counts("x86_64", "int __attribute__((ms_abi)) f(int);\nint (*a)(int) = f;\n", 0, 1, "incompatible pointer types");
}

/*
 * Checks the declarations of one function: a later one that names no convention has the earlier one, and one that names another is a conflict.
 */
static void
test_redeclaration(void)
{
	/* A definition after a declaration of the convention is of the convention. */
	check_counts("x86_64", "int __attribute__((ms_abi)) f(int);\nint f(int x) { return x; }\n", 0, 0, NULL);
	check_type("int __attribute__((ms_abi)) f(int);\nint f(int x) { return x; }\n", "f", "function(int) __attribute__((ms_abi)) returning int");

	/* So is another declaration. */
	check_type("int __attribute__((ms_abi)) f(int);\nint f(int);\n", "f", "function(int) __attribute__((ms_abi)) returning int");

	/* The convention written again is fine. */
	check_counts("x86_64", "int __attribute__((ms_abi)) f(int);\nint __attribute__((ms_abi)) f(int);\n", 0, 0, NULL);

	/* A declaration of the convention after one that names none is a conflict. */
	check_counts("x86_64", "int f(int);\nint __attribute__((ms_abi)) f(int);\n", 1, 0, "conflicting types for 'f'");

	/* So is the System V convention written after the Microsoft one. */
	check_counts("x86_64", "int __attribute__((ms_abi)) f(int);\nint __attribute__((sysv_abi)) f(int);\n", 1, 0, "conflicting types for 'f'");

	/* The System V convention written first and then nothing agree. */
	check_counts("x86_64", "int __attribute__((sysv_abi)) f(int);\nint f(int);\n", 0, 0, NULL);

	/* A prototype of the convention and a definition with an identifier list of the convention agree too. */
	check_counts("x86_64", "int __attribute__((ms_abi)) f(int);\nint __attribute__((ms_abi)) f(x) int x; { return x; }\n", 0, 0, NULL);
}

/*
 * Checks the GNU attributes in the standard attribute syntax: they are not
 * read, so ms_abi, which would change the calls, is an error, and sysv_abi,
 * the convention the function has already, is a warning.
 */
static void
test_standard_syntax(void)
{
	struct fe_test_unit unit;
	int status;

	status = fe_test_open(&unit, "x86_64", "[[gnu::ms_abi]] int f(int);\n[[__gnu__::__sysv_abi__]] int g(int);\n[[gnu::noinline]] int h(int);\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	unit.options.standard = FE_STD_C23;
	unit.pp_options.standard = PP_STD_C23;
	fe_lexer_init(&unit.ctx.lexer, unit.pp, &unit.ctx.arena, unit.target, &unit.options, &unit.diag);
	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 1);
	CHECK_U64(unit.diag.warning_count, 1);
	CHECK_I64(fe_test_diag_contains(&unit, "attribute 'gnu::ms_abi' is not supported"), 1);
	CHECK_I64(fe_test_diag_contains(&unit, "attribute '__gnu__::__sysv_abi__' is ignored"), 1);
	CHECK_STR(fe_test_type_of(&unit, "g"), "function(int) returning int");
	fe_test_close(&unit);
}

/*
 * Checks the targets that have no second convention.
 */
static void
test_other_targets(void)
{
	check_counts("arm64", "int __attribute__((ms_abi)) f(int);\n", 0, 1, "'ms_abi' attribute is ignored on this target");
	check_counts("arm64", "int (__attribute__((sysv_abi)) *p)(int);\n", 0, 1, "'sysv_abi' attribute is ignored on this target");
	check_counts("riscv64", "int __attribute__((ms_abi)) f(int);\n", 0, 1, "'ms_abi' attribute is ignored on this target");

	/* The type has no convention, so both pointers are compatible. */
	check_counts("arm64", "int (*a)(int);\nint (__attribute__((ms_abi)) *b)(int);\nvoid k(void) { a = b; }\n", 0, 1, NULL);
}

/*
 * Checks what a function of the Microsoft convention may not be.
 */
static void
test_ms_type_rules(void)
{
	/* A long double is not passed or returned. */
	check_counts("x86_64", "long double __attribute__((ms_abi)) f(void);\n", 1, 0, "'long double' cannot be passed to or returned from an ms_abi function");
	check_counts("x86_64", "int __attribute__((ms_abi)) f(long double);\n", 1, 0, "'long double' cannot be passed to or returned from an ms_abi function");
	check_error_text("long double _Complex __attribute__((ms_abi)) f(void);\n", "'long double' cannot be passed to or returned from an ms_abi function");
	check_counts("x86_64", "int (__attribute__((ms_abi)) *p)(long double);\n", 1, 0, "'long double' cannot be passed to or returned from an ms_abi function");

	/* The System V convention and the default one do. */
	check_counts("x86_64", "long double __attribute__((sysv_abi)) f(long double);\n", 0, 0, NULL);

	/* A long double is not passed in the variable part or without a prototype either. */
	check_counts("x86_64", "int __attribute__((ms_abi)) v(int n, ...);\nlong double ld;\nint k(void) { return v(1, ld); }\n", 1, 0, "'long double' cannot be passed to or returned from an ms_abi function");
	check_counts("x86_64", "int __attribute__((ms_abi)) u();\nlong double ld;\nint k(void) { return u(ld); }\n", 1, 0, "'long double' cannot be passed to or returned from an ms_abi function");
	check_counts("x86_64", "int v(int n, ...);\nlong double ld;\nint k(void) { return v(1, ld); }\n", 0, 0, NULL);
	check_counts("x86_64", "int __attribute__((ms_abi)) v(int n, ...);\ndouble d;\nint k(void) { return v(1, d); }\n", 0, 0, NULL);

	/* A variable argument list is only called. */
	check_counts("x86_64", "int __attribute__((ms_abi)) v(int n, ...);\n", 0, 0, NULL);
	check_counts("x86_64", "int __attribute__((ms_abi)) v(int n, ...) { return n; }\n", 1, 0, "a variadic function with the ms_abi attribute cannot be defined");
	check_counts("x86_64", "int __attribute__((sysv_abi)) v(int n, ...) { return n; }\n", 0, 0, NULL);
}

/*
 * Checks the convention in the IR: a function of the convention and a call of one by name or through a pointer carry the word, and the default ones do not.
 */
static void
test_ir_convention(void)
{
	/* A definition has it on its head. */
	check_ir("int __attribute__((ms_abi)) f(int x) { return x; }\n", "func $f global msabi (", 1);
	check_ir("int f(int x) { return x; }\n", "msabi", 0);
	check_ir("int __attribute__((sysv_abi)) f(int x) { return x; }\n", "msabi", 0);

	/* A call by name takes the convention of the declaration. */
	check_ir("int __attribute__((ms_abi)) c(int);\nint d(int x) { return c(x); }\n", "= call.i32 $c(i32 v4) msabi", 1);
	check_ir("int c(int);\nint d(int x) { return c(x); }\n", "msabi", 0);

	/* A call through a pointer takes the convention of the pointed function type. */
	check_ir("int d(int (__attribute__((ms_abi)) *p)(int), int x) { return p(x); }\n", "msabi", 1);
	check_ir("int d(int (*p)(int), int x) { return p(x); }\n", "msabi", 0);

	/* A definition that took the convention from an earlier declaration has it. */
	check_ir("int __attribute__((ms_abi)) f(int);\nint f(int x) { return x; }\n", "func $f global msabi (", 1);
}

/*
 * Checks that a byte order mark at the start of the source, or of an included file, is skipped, and that one in the middle is not.
 */
static void
test_byte_order_mark(void)
{
	struct fe_test_unit unit;
	char path[512];
	char source[640];
	const char *directory;
	FILE *file;
	int status;

	/* At the start of the main source: no error and the declaration is there. */
	check_counts("x86_64", "\xEF\xBB\xBF" "int a;\n", 0, 0, NULL);
	check_type("\xEF\xBB\xBF" "int b;\n", "b", "int");

	/* A source that is only the mark is empty. */
	check_counts("x86_64", "\xEF\xBB\xBF", 0, 0, NULL);

	/* Two marks: the second is no space character and no identifier, so it is an error. */
	check_error_text("\xEF\xBB\xBF\xEF\xBB\xBF" "int a;\n", NULL);

	/* A mark in the middle of the text is not skipped. */
	check_error_text("int a;\n\xEF\xBB\xBF" "int b;\n", NULL);

	/* At the start of an included file. */
	directory = getenv("TMPDIR");
	if (directory == NULL)
		directory = ".";

	snprintf(path, sizeof(path), "%s/test_fe_ms_abi_bom.h", directory);
	file = fopen(path, "wb");
	CHECK(file != NULL);
	if (file == NULL)
		return;

	fputs("\xEF\xBB\xBF" "int from_header;\n", file);
	fclose(file);
	snprintf(source, sizeof(source), "#include \"%s\"\nint other;\n", path);
	status = fe_test_open(&unit, "x86_64", source, FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		CHECK_STR(fe_test_type_of(&unit, "from_header"), "int");
		fe_test_close(&unit);
	}

	remove(path);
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
	test_underscored_names();
	test_declarator_forms();
	test_nested_declarator();
	test_typedef_convention();
	test_not_a_function();
	test_conflicts();
	test_pointer_compatibility();
	test_redeclaration();
	test_standard_syntax();
	test_other_targets();
	test_ms_type_rules();
	test_ir_convention();
	test_byte_order_mark();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_ms_abi");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
