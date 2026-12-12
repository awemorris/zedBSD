/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of constant expressions.
 *
 * An integral constant expression (C90 6.4) is folded in the width and
 * signedness of its type: the tests type an expression in a function body and
 * ask for its value, so the value, its type, the status of the folding and
 * the reports it makes are compared with what hand calculation gives (two's
 * complement at 32 and 64 bits, division that truncates toward zero, shifts
 * that must stay below the width).  The places that need a constant (array
 * sizes, enumerators, static assertions, case labels) are read as source
 * text, and the declared type, the value or the number of errors is
 * compared.
 *
 * Values referenced: [C90] 6.4 (constant expressions), 6.3.3 to 6.3.17
 * (the operators), 6.5.2.2 (enumeration specifiers), 6.5.4.2 (array
 * declarators), 6.6.4.2 (the switch statement), G.3.5 (integers).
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
#include "tests/unit/fe_testlib.h"

/*
 * One expression, the status of folding it as an integral constant
 * expression (1 constant, 0 not constant, -1 an error in the folding), the
 * value and the type when it is constant, and the number of errors the
 * folding reports.
 */
struct value_case {
	const char *expression;
	int status;
	int64_t value;
	const char *type;
	unsigned errors;
};

/*
 * What folding one expression gave.
 */
struct evaluation {
	int opened;
	int status;
	uint64_t bits;
	char type[128];
	unsigned long typing_errors;
	unsigned long errors;
};

static void evaluate(const char *target, const char *declarations, const char *expression, struct evaluation *result);
static void check_values(const char *declarations, const struct value_case *cases, size_t count);
static int open_source(struct fe_test_unit *unit, const char *target, const char *source, unsigned flags);
static const struct fe_stmt *nth_switch(const struct fe_stmt *body, unsigned number);
static const struct fe_case *case_at(const struct fe_switch_info *info, size_t index);
static void check_declared_type(const char *source, const char *name, const char *type, unsigned long errors);
static void check_enum_values(const char *source, const char *const *names, const int64_t *values, size_t count, unsigned long errors);
static const char *type_text(const struct fe_type *type);

/*
 * Integral constant expressions that fold to a value, in the order of the
 * rules of C90 6.4.
 */
static const struct value_case integer_cases[] = {
	{ "1 << 4", 1, 16, "int", 0 },
	{ "(1 << 4) * 3 - 1", 1, 47, "int", 0 },
	{ "sizeof(int) * 2", 1, 8, "unsigned long", 0 },
	{ "sizeof(char)", 1, 1, "unsigned long", 0 },
	{ "sizeof(long)", 1, 8, "unsigned long", 0 },
	{ "sizeof(int[10])", 1, 40, "unsigned long", 0 },
	{ "sizeof \"abc\"", 1, 4, "unsigned long", 0 },
	{ "sizeof(struct S)", 1, 8, "unsigned long", 0 },
	{ "sizeof(struct S) * 2", 1, 16, "unsigned long", 0 },
	{ "(unsigned char)300", 1, 44, "unsigned char", 0 },
	{ "-1 >> 1", 1, -1, "int", 0 },
	{ "-8 >> 2", 1, -2, "int", 0 },
	{ "8 >> 2", 1, 2, "int", 0 },
	{ "(unsigned)-1 / 2", 1, 2147483647, "unsigned int", 0 },
	{ "(unsigned)-1 >> 31", 1, 1, "unsigned int", 0 },
	{ "5 / -2", 1, -2, "int", 0 },
	{ "5 % -2", 1, 1, "int", 0 },
	{ "-5 / 2", 1, -2, "int", 0 },
	{ "-5 % 2", 1, -1, "int", 0 },
	{ "7 / 2", 1, 3, "int", 0 },
	{ "7 % 4", 1, 3, "int", 0 },
	{ "6 & 3", 1, 2, "int", 0 },
	{ "6 | 3", 1, 7, "int", 0 },
	{ "6 ^ 3", 1, 5, "int", 0 },
	{ "1 ? 2 : 3 / 0", 1, 2, "int", 0 },
	{ "0 ? 3 / 0 : 4", 1, 4, "int", 0 },
	{ "1 ? 2 : 3u", 1, 2, "unsigned int", 0 },
	{ "0 && 1 / 0", 1, 0, "int", 0 },
	{ "1 || 1 / 0", 1, 1, "int", 0 },
	{ "1 && 2", 1, 1, "int", 0 },
	{ "0 || 0", 1, 0, "int", 0 },
	{ "!5", 1, 0, "int", 0 },
	{ "!0", 1, 1, "int", 0 },
	{ "~0", 1, -1, "int", 0 },
	{ "~0u", 1, 4294967295L, "unsigned int", 0 },
	{ "-(-5)", 1, 5, "int", 0 },
	{ "+5", 1, 5, "int", 0 },
	{ "-5", 1, -5, "int", 0 },
	{ "3 == 3", 1, 1, "int", 0 },
	{ "3 != 3", 1, 0, "int", 0 },
	{ "-1 < 0", 1, 1, "int", 0 },
	{ "-1 < 0u", 1, 0, "int", 0 },
	{ "-1 > 0u", 1, 1, "int", 0 },
	{ "2 <= 2", 1, 1, "int", 0 },
	{ "2 >= 2", 1, 1, "int", 0 },
	{ "2 < 2", 1, 0, "int", 0 },
	{ "2 > 2", 1, 0, "int", 0 },
	{ "1 < 2", 1, 1, "int", 0 },
	{ "(unsigned long)-1 > 1", 1, 1, "int", 0 },
	{ "(unsigned long)-1 < 1", 1, 0, "int", 0 },
	{ "0 && x", 0, 0, NULL, 0 },
	{ "1 || x", 0, 0, NULL, 0 },
	{ "2 >= 3", 1, 0, "int", 0 },
	{ "'a'", 1, 97, "int", 0 },
	{ "'a' + 1", 1, 98, "int", 0 },
	{ "(char)200", 1, -56, "char", 0 },
	{ "(signed char)200", 1, -56, "signed char", 0 },
	{ "(unsigned short)-1", 1, 65535, "unsigned short", 0 },
	{ "(int)3000000000u", 1, -1294967296L, "int", 0 },
	{ "(long)(int)-1", 1, -1, "long", 0 },
	{ "(unsigned long)-1 >> 60", 1, 15, "unsigned long", 0 },
	{ "(_Bool)5", 1, 1, "_Bool", 0 },
	{ "(_Bool)0", 1, 0, "_Bool", 0 },
	{ "(_Bool)256", 1, 1, "_Bool", 0 },
	{ "(_Bool)0.5", 1, 1, "_Bool", 0 },
	{ "(_Bool)0.0", 1, 0, "_Bool", 0 },
	{ "1 + 1L", 1, 2, "long", 0 },
	{ "1 < 2", 1, 1, "int", 0 },
	{ "(int)3.9", 1, 3, "int", 0 },
	{ "(int)3.9f", 1, 3, "int", 0 },
	{ "(unsigned char)255.0", 1, 255, "unsigned char", 0 },
	{ "(long)1e18", 1, 1000000000000000000L, "long", 0 },
	{ "(unsigned)4294967295.0", 1, 4294967295L, "unsigned int", 0 },
	{ "EA + EB", 1, 7, "int", 0 },
	{ "__builtin_offsetof(struct S, i)", 1, 4, "unsigned long", 0 },
	{ "__builtin_offsetof(struct N, s[2].i)", 1, 24, "unsigned long", 0 },
	{ "__builtin_offsetof(struct N, s)", 1, 4, "unsigned long", 0 },
	{ "(int)1e10", -1, 0, NULL, 1 },
	{ "x + 1", 0, 0, NULL, 0 },
	{ "(x, 1)", 0, 0, NULL, 0 },
	{ "f()", 0, 0, NULL, 0 },
	{ "x = 1", 0, 0, NULL, 0 },
	{ "x++", 0, 0, NULL, 0 },
	{ "&x", 0, 0, NULL, 0 },
	{ "(char *)0", 0, 0, NULL, 0 },
	{ "1.0", 0, 0, NULL, 0 },
	{ "1 + 1.0", 0, 0, NULL, 0 },
	{ "(int)x", 0, 0, NULL, 0 },
	{ "(int)-3.9", 0, 0, NULL, 0 },
	{ "\"abc\"", 0, 0, NULL, 0 },
	{ "1 ? x : 2", 0, 0, NULL, 0 },
	{ "0 ? x : 2", 0, 0, NULL, 0 },
	{ "x ? 1 : 2", 0, 0, NULL, 0 },
	{ "1 && x", 0, 0, NULL, 0 },
	{ "p == q", 0, 0, NULL, 0 },
	{ "sizeof(x)", 1, 4, "unsigned long", 0 }
};

/*
 * Expressions the folding reports an error for: a signed result outside the
 * range, a division by zero, a shift count that is negative or not below the
 * width.
 */
static const struct value_case overflow_cases[] = {
	{ "2147483647 + 1", -1, 0, NULL, 1 },
	{ "-2147483647 - 1", 1, -2147483648L, "int", 0 },
	{ "-(-2147483647 - 1)", -1, 0, NULL, 1 },
	{ "2147483647 * 2", -1, 0, NULL, 1 },
	{ "65536 * 65536", -1, 0, NULL, 1 },
	{ "65536u * 65536u", 1, 0, "unsigned int", 0 },
	{ "0xffffffffu + 1", 1, 0, "unsigned int", 0 },
	{ "0u - 1", 1, 4294967295L, "unsigned int", 0 },
	{ "(-2147483647 - 1) / -1", -1, 0, NULL, 1 },
	{ "9223372036854775807L + 1", -1, 0, NULL, 1 },
	{ "9223372036854775807L * 2", -1, 0, NULL, 1 },
	{ "18446744073709551615UL + 1", 1, 0, "unsigned long", 0 },
	{ "1 / 0", -1, 0, NULL, 1 },
	{ "1 % 0", -1, 0, NULL, 1 },
	{ "1u / 0", -1, 0, NULL, 1 },
	{ "1u << 32", -1, 0, NULL, 1 },
	{ "1 << 32", -1, 0, NULL, 1 },
	{ "1 >> 32", -1, 0, NULL, 1 },
	{ "1 << -1", -1, 0, NULL, 1 },
	{ "1L << 64", -1, 0, NULL, 1 },
	{ "1 << 4294967296", -1, 0, NULL, 1 },
	{ "1UL << 63", 1, -9223372036854775807L - 1, "unsigned long", 0 },
	{ "1 << 31", 1, -2147483647L - 1, "int", 0 },
	{ "-1 << 1", 1, -2, "int", 0 },
	{ "1L << 32", 1, 4294967296L, "long", 0 },
	{ "1 ? 2 : 1 / 0", 1, 2, "int", 0 },
	{ "0 ? 1 << 40 : 5", 1, 5, "int", 0 },
	{ "1 ? 1 / 0 : 2", -1, 0, NULL, 1 },
	{ "0 && (1 << 40)", 1, 0, "int", 0 },
	{ "1 || (2147483647 + 1)", 1, 1, "int", 0 },
	{ "1 && (1 / 0)", -1, 0, NULL, 1 },
	{ "0 || (1 / 0)", -1, 0, NULL, 1 }
};

/* Folds one expression typed after its declarations and gathers what it gave. */
static void
evaluate(
	const char *target,
	const char *declarations,
	const char *expression,
	struct evaluation *result)
{
	struct fe_test_unit unit;
	struct fe_const constant;
	struct zc_buf source;
	const struct fe_stmt *body;
	const struct fe_stmt *last;
	const struct fe_expr *root;
	unsigned long before;
	int status;

	memset(result, 0, sizeof(*result));

	/* Makes a function whose last statement is the expression. */
	zc_buf_init(&source);
	zc_buf_puts(&source, declarations);
	zc_buf_puts(&source, "\nvoid fe_test_expression(void)\n{\n(");
	zc_buf_puts(&source, expression);
	zc_buf_puts(&source, ");\n}\n");
	zc_buf_putc(&source, 0);

	status = open_source(&unit, target, (const char *)source.data, FE_TEST_NO_CODEGEN);
	zc_buf_free(&source);
	if (status != 0)
		return;

	/* Takes the typed root of the expression statement. */
	body = fe_test_function_body(&unit, "fe_test_expression");
	if (body == NULL || body->item_count == 0) {
		fe_test_close(&unit);
		return;
	}

	last = body->items[body->item_count - 1];
	root = last->expr;
	if (root == NULL) {
		fe_test_close(&unit);
		return;
	}

	/* Folds it and counts the reports the folding made. */
	result->opened = 1;
	result->typing_errors = unit.diag.error_count;
	before = unit.diag.error_count;
	result->status = fe_const_eval(&unit.ctx, root, FE_CONST_INTEGRAL, &constant);
	result->errors = unit.diag.error_count - before;
	if (result->status == 1) {
		result->bits = constant.bits;
		strncpy(result->type, type_text(constant.type), sizeof(result->type) - 1);
	}

	fe_test_close(&unit);
}

/* Checks every case of a table: the status, the value, the type and the reports. */
static void
check_values(
	const char *declarations,
	const struct value_case *cases,
	size_t count)
{
	struct evaluation result;
	unsigned long before;
	size_t index;

	/* Folds each expression in turn. */
	for (index = 0; index < count; index++) {
		before = check_failures;
		evaluate("x86_64", declarations, cases[index].expression, &result);
		CHECK(result.opened != 0);
		CHECK_U64(result.typing_errors, 0);
		CHECK_I64(result.status, cases[index].status);
		CHECK_U64(result.errors, cases[index].errors);
		if (result.status == 1 && cases[index].status == 1) {
			CHECK_I64(result.bits, cases[index].value);
			CHECK_STR(result.type, cases[index].type);
		}

		if (check_failures != before)
			printf("  in [%s] the expression: %s\n", declarations, cases[index].expression);
	}
}

/* Opens a source text, parses it and returns 0, or -1 when it could not be opened. */
static int
open_source(
	struct fe_test_unit *unit,
	const char *target,
	const char *source,
	unsigned flags)
{
	int status;

	/* Opens the unit with the checks of the expressions on, then reads it. */
	status = fe_test_open(unit, target, source, flags);
	if (status != 0)
		return -1;

	fe_test_parse(unit);

	/* Succeeded: the unit is read. */
	return 0;
}

/* Returns the switch statement of a block that is the number-th one (from 0) among its items, or NULL. */
static const struct fe_stmt *
nth_switch(
	const struct fe_stmt *body,
	unsigned number)
{
	unsigned index;

	/* Looks at each item of the block. */
	if (body == NULL)
		return NULL;

	for (index = 0; index < body->item_count; index++) {
		if (body->items[index]->kind != FE_S_SWITCH)
			continue;

		if (number == 0)
			return body->items[index];

		number--;
	}

	/* The block has no such switch. */
	return NULL;
}

/* Returns the entry of a switch's case list at index. */
static const struct fe_case *
case_at(
	const struct fe_switch_info *info,
	size_t index)
{
	const struct fe_case *entries;

	/* The list is frozen: an array of entries in the order of the source. */
	entries = (const struct fe_case *)info->cases.items;

	/* Succeeded: the entry. */
	return &entries[index];
}

/* Reads a source text and checks the type declared for a name and the number of errors. */
static void
check_declared_type(
	const char *source,
	const char *name,
	const char *type,
	unsigned long errors)
{
	struct fe_test_unit unit;
	const char *text;
	int status;

	/* Reads the source with the checks on. */
	status = open_source(&unit, "x86_64", source, FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, errors);
	if (type != NULL) {
		text = fe_test_type_of(&unit, name);
		CHECK(text != NULL);
		if (text != NULL)
			CHECK_STR(text, type);
	}

	fe_test_close(&unit);
}

/* Reads a source text and checks the values of enumeration constants and the number of errors. */
static void
check_enum_values(
	const char *source,
	const char *const *names,
	const int64_t *values,
	size_t count,
	unsigned long errors)
{
	struct fe_test_unit unit;
	const struct fe_symbol *symbol;
	size_t index;
	int status;

	/* Reads the source with the checks on. */
	status = open_source(&unit, "x86_64", source, FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, errors);

	/* Each enumeration constant is a symbol of the file scope with its value. */
	for (index = 0; index < count; index++) {
		symbol = fe_scope_lookup(&unit.ctx, names[index]);
		CHECK(symbol != NULL);
		if (symbol != NULL) {
			CHECK_U64(symbol->kind, FE_SYM_ENUM_CONST);
			CHECK_I64(symbol->enum_value, values[index]);
		}
	}

	fe_test_close(&unit);
}

/* Prints a type in words into a static buffer, for a check. */
static const char *
type_text(
	const struct fe_type *type)
{
	static char text[256];
	struct zc_buf buffer;
	size_t length;

	/* Writes the type, then copies it out of the buffer that is freed. */
	zc_buf_init(&buffer);
	fe_type_print(type, &buffer);
	length = buffer.length;
	if (length >= sizeof(text))
		length = sizeof(text) - 1;

	memcpy(text, buffer.data, length);
	text[length] = '\0';
	zc_buf_free(&buffer);

	/* Succeeded: the text. */
	return text;
}

/* Checks integral constant expressions: values, types, what is not constant, and the case labels of a switch. */
static void
test_const_integer(void)
{
	static const char switch_source[] =
		"int f(int c)\n"
		"{\n"
		"\tswitch (c) {\n"
		"\tcase 1: return 1;\n"
		"\tcase (2 + 3): return 5;\n"
		"\tcase 'a': return 97;\n"
		"\tcase (unsigned char)300: return 44;\n"
		"\tdefault: return 0;\n"
		"\t}\n"
		"}\n";
	static const char unsigned_source[] =
		"int f(unsigned u, unsigned char uc, long l)\n"
		"{\n"
		"\tswitch (u) {\n"
		"\tcase -1: return 1;\n"
		"\tcase 0: return 2;\n"
		"\t}\n"
		"\tswitch (uc) {\n"
		"\tcase 300: return 3;\n"
		"\t}\n"
		"\tswitch (l) {\n"
		"\tcase 4294967296: return 4;\n"
		"\tcase -1: return 5;\n"
		"\t}\n"
		"\treturn 0;\n"
		"}\n";
	struct fe_test_unit unit;
	const struct fe_stmt *body;
	const struct fe_stmt *stmt;
	const struct fe_switch_info *info;
	unsigned index;
	int status;

	/* Every integral constant expression folds in the width and sign of its type. */
	check_values("struct S { char c; int i; }; struct N { int a; struct S s[3]; }; enum { EA = 3, EB };\nint x; int *p, *q; int f(void);", integer_cases, ZC_COUNTOF(integer_cases));

	/* The case labels are folded, converted to the promoted type of the controlling expression, and kept in order. */
	status = open_source(&unit, "x86_64", switch_source, FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 0);
	body = fe_test_function_body(&unit, "f");
	stmt = nth_switch(body, 0);
	CHECK(stmt != NULL);
	if (stmt != NULL) {
		info = stmt->switch_info;
		CHECK_STR(type_text(info->control_type), "int");
		CHECK_U64(info->cases.count, 5);
		CHECK_U64(info->has_default, 1);
		if (info->cases.count == 5) {
			CHECK_I64(case_at(info, 0)->value, 1);
			CHECK_I64(case_at(info, 1)->value, 5);
			CHECK_I64(case_at(info, 2)->value, 97);
			CHECK_I64(case_at(info, 3)->value, 44);
			CHECK_U64(case_at(info, 4)->is_default, 1);
			for (index = 0; index < 5; index++)
				CHECK(case_at(info, index)->stmt != NULL);

			/* Each case statement points at its own entry in the frozen list. */
			CHECK(case_at(info, 0)->stmt->case_entry == case_at(info, 0));
			CHECK(case_at(info, 3)->stmt->case_entry == case_at(info, 3));
		}
	}

	fe_test_close(&unit);

	/* A value is wrapped to the promoted type: -1 is 4294967295 for an unsigned int, and a narrow type is promoted to int. */
	status = open_source(&unit, "x86_64", unsigned_source, FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 0);
	body = fe_test_function_body(&unit, "f");
	stmt = nth_switch(body, 0);
	CHECK(stmt != NULL);
	if (stmt != NULL) {
		info = stmt->switch_info;
		CHECK_STR(type_text(info->control_type), "unsigned int");
		CHECK_U64(info->cases.count, 2);
		if (info->cases.count == 2) {
			CHECK_U64(case_at(info, 0)->value, 4294967295U);
			CHECK_U64(case_at(info, 1)->value, 0);
		}
	}

	/* An unsigned char is promoted to int, so its labels are ints and 300 is kept. */
	stmt = nth_switch(body, 1);
	CHECK(stmt != NULL);
	if (stmt != NULL) {
		info = stmt->switch_info;
		CHECK_STR(type_text(info->control_type), "int");
		CHECK_U64(info->cases.count, 1);
		if (info->cases.count == 1)
			CHECK_U64(case_at(info, 0)->value, 300);
	}

	/* A long keeps its labels in 64 bits, and -1 is all ones there. */
	stmt = nth_switch(body, 2);
	CHECK(stmt != NULL);
	if (stmt != NULL) {
		info = stmt->switch_info;
		CHECK_STR(type_text(info->control_type), "long");
		CHECK_U64(info->cases.count, 2);
		if (info->cases.count == 2) {
			CHECK_U64(case_at(info, 0)->value, 4294967296UL);
			CHECK_I64(case_at(info, 1)->value, -1);
		}
	}

	fe_test_close(&unit);

	/* Two labels of one value are an error, also after the conversion to the type: -1 and 4294967295u are one value for an unsigned int. */
	status = open_source(&unit, "x86_64", "void f(unsigned u) { switch (u) { case -1: ; case 4294967295u: ; } }\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 1);
	fe_test_close(&unit);

	status = open_source(&unit, "x86_64", "void f(int i) { switch (i) { case 1: ; case 0x1: ; case 2: ; case 1 + 1: ; } }\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 2);
	fe_test_close(&unit);

	status = open_source(&unit, "x86_64", "void f(int i) { switch (i) { case 1: ; case 2: ; default: ; } }\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 0);
	fe_test_close(&unit);

	/* A label that is not constant is reported once. */
	status = open_source(&unit, "x86_64", "void f(int c, int x) { switch (c) { case x: ; } }\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 1);
	CHECK(fe_test_diag_contains(&unit, "case label is not an integer constant expression") != 0);
	fe_test_close(&unit);

	status = open_source(&unit, "x86_64", "void f(int c) { switch (c) { case undeclared_name: ; } }\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 1);
	fe_test_close(&unit);

	/* A label that overflows is reported once. */
	status = open_source(&unit, "x86_64", "void f(int c) { switch (c) { case 2147483647 + 1: ; } }\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 1);
	fe_test_close(&unit);
}

/* Checks the values the folding reports as errors, and that the same mistake is not reported twice. */
static void
test_const_overflow(void)
{
	struct fe_test_unit unit;
	int status;

	/* A signed result outside the range, a division by zero and a bad shift are reported; an unsigned result wraps. */
	check_values("", overflow_cases, ZC_COUNTOF(overflow_cases));

	/* Where a constant is needed, one report is made and no other follows from the value it leaves behind. */
	check_declared_type("int a[2147483647 + 1];\n", "a", NULL, 1);
	check_declared_type("int a[1 / 0];\n", "a", NULL, 1);
	check_declared_type("int a[f(undeclared_name)];\n", "a", NULL, 1);
	check_declared_type("int a[1 % 0];\n", "a", NULL, 1);
	check_declared_type("int a[1u << 32];\n", "a", NULL, 1);
	check_declared_type("int a[(1 << 31) - 1 + 1 + 1];\n", "a", NULL, 1);
	check_declared_type("enum { X = 0x7fffffff + 1 };\n", "X", NULL, 1);
	check_declared_type("enum { X = 1 / 0 };\n", "X", NULL, 1);

	/* A name that is not declared is reported by the typing, and the array size then needs no second report. */
	status = open_source(&unit, "x86_64", "int a[undeclared_name];\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 1);
	CHECK(fe_test_diag_contains(&unit, "undeclared identifier") != 0);
	CHECK(fe_test_diag_contains(&unit, "greater than zero") == 0);
	CHECK(fe_test_diag_contains(&unit, "not an integer constant expression") == 0);
	fe_test_close(&unit);

	status = open_source(&unit, "x86_64", "int a[1 + undeclared_name];\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 1);
	CHECK(fe_test_diag_contains(&unit, "greater than zero") == 0);
	fe_test_close(&unit);

	status = open_source(&unit, "x86_64", "enum { X = undeclared_name, Y };\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 1);
	fe_test_close(&unit);

	/* A division by zero in the arm that is not taken is not an error. */
	check_declared_type("int a[1 ? 2 : 3 / 0];\n", "a", "array[2] of int", 0);
	check_declared_type("int a[0 ? 1 << 40 : 3];\n", "a", "array[3] of int", 0);
	check_declared_type("int a[0xffffffffu + 1 + 2];\n", "a", "array[2] of int", 0);
}

/* Checks the values of enumeration constants and what an enumerator may be. */
static void
test_const_enum(void)
{
	static const char *const sequence_names[] = { "A", "B", "C" };
	static const int64_t sequence_values[] = { 0, 1, 2 };
	static const char *const based_names[] = { "E1", "E2", "E3" };
	static const int64_t based_values[] = { 0, 5, 6 };
	static const char *const negative_names[] = { "Neg", "After" };
	static const int64_t negative_values[] = { -5, -4 };
	static const char *const computed_names[] = { "M", "K", "U", "T", "L" };
	static const int64_t computed_values[] = { 4, 97, 255, 2, -2147483648L };
	static const char *const edge_names[] = { "Max" };
	static const int64_t edge_values[] = { 2147483647 };
	struct fe_test_unit unit;
	int status;

	/* Values count up from the last one, or are set by a constant expression that may use the earlier ones. */
	check_enum_values("enum E { A, B, C };\n", sequence_names, sequence_values, ZC_COUNTOF(sequence_names), 0);
	check_enum_values("enum { E1, E2 = E1 + 5, E3 };\n", based_names, based_values, ZC_COUNTOF(based_names), 0);
	check_enum_values("enum { Neg = -5, After };\n", negative_names, negative_values, ZC_COUNTOF(negative_names), 0);
	check_enum_values("enum { M = sizeof(int), K = 'a', U = (unsigned char)255, T = 1 ? 2 : 3 / 0, L = -2147483648 };\n", computed_names, computed_values, ZC_COUNTOF(computed_names), 0);
	check_enum_values("enum { Max = 2147483647 };\n", edge_names, edge_values, ZC_COUNTOF(edge_names), 0);

	/* An enumeration constant is usable in later constant expressions. */
	check_declared_type("enum { SZ = 3 };\nint arr[SZ];\n", "arr", "array[3] of int", 0);

	/* A trailing comma is accepted silently, and -pedantic says it is an extension, once. */
	status = open_source(&unit, "x86_64", "enum { P, Q, };\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 0);
	CHECK_U64(unit.diag.warning_count, 0);
	fe_test_close(&unit);

	status = open_source(&unit, "x86_64", "enum { P, Q, };\nenum { R, };\n", FE_TEST_NO_CODEGEN | FE_TEST_PEDANTIC);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 0);
	CHECK_U64(unit.diag.warning_count, 1);
	fe_test_close(&unit);

	/* A value outside the range of int is an error, whether written or counted up to. */
	status = open_source(&unit, "x86_64", "enum { Z = 2147483648 };\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 1);
	CHECK(fe_test_diag_contains(&unit, "outside the range") != 0);
	fe_test_close(&unit);

	status = open_source(&unit, "x86_64", "enum { Over = 2147483647, Next };\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 1);
	fe_test_close(&unit);

	status = open_source(&unit, "x86_64", "enum { Low = -2147483648 - 1 };\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 1);
	fe_test_close(&unit);

	/* An enumerator that is not constant is reported once. */
	status = open_source(&unit, "x86_64", "int x;\nenum { Bad = x };\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 1);
	CHECK(fe_test_diag_contains(&unit, "enumerator value is not an integer constant expression") != 0);
	fe_test_close(&unit);

	status = open_source(&unit, "x86_64", "enum { Bad = 1.5 };\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 1);
	fe_test_close(&unit);
}

/* Checks static assertions: a true one is silent, a false one reports its message, a bad condition is reported once. */
static void
test_const_static_assert(void)
{
	struct fe_test_unit unit;
	int status;

	/* A condition that holds is silent. */
	status = open_source(&unit, "x86_64", "_Static_assert(sizeof(int) == 4, \"x\");\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 0);
	CHECK_U64(unit.diag.warning_count, 0);
	fe_test_close(&unit);

	/* One that does not hold reports its message. */
	status = open_source(&unit, "x86_64", "_Static_assert(0, \"boom\");\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 1);
	CHECK(fe_test_diag_contains(&unit, "boom") != 0);
	fe_test_close(&unit);

	/* The condition is a constant expression of the earlier declarations. */
	status = open_source(&unit, "x86_64", "enum { A = 2 };\n_Static_assert(A * 2 == 4, \"e\");\n_Static_assert(sizeof(long) >= sizeof(int), \"l\");\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 0);
	fe_test_close(&unit);

	/* A condition that cannot be folded is reported once, without a second report about the assertion. */
	status = open_source(&unit, "x86_64", "_Static_assert(1 / 0, \"d\");\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 1);
	CHECK(fe_test_diag_contains(&unit, "static assertion failed") == 0);
	fe_test_close(&unit);

	status = open_source(&unit, "x86_64", "int x;\n_Static_assert(x, \"n\");\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 1);
	CHECK(fe_test_diag_contains(&unit, "static assertion is not an integer constant expression") != 0);
	fe_test_close(&unit);

	status = open_source(&unit, "x86_64", "_Static_assert(undeclared_name, \"u\");\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 1);
	fe_test_close(&unit);

	/* A static assertion in a block works the same way. */
	status = open_source(&unit, "x86_64", "void f(void) { _Static_assert(sizeof(long) == 8, \"l\"); }\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 0);
	fe_test_close(&unit);

	status = open_source(&unit, "x86_64", "void g(void) { _Static_assert(sizeof(char) == 2, \"c\"); }\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 1);
	fe_test_close(&unit);

	/* _Static_assert is an extension of C89, which -pedantic says once. */
	status = open_source(&unit, "x86_64", "_Static_assert(1, \"m\");\n_Static_assert(1, \"n\");\n", FE_TEST_NO_CODEGEN | FE_TEST_PEDANTIC);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 0);
	CHECK_U64(unit.diag.warning_count, 1);
	fe_test_close(&unit);
}

/* Checks the length of an array: it is an integral constant expression greater than zero. */
static void
test_const_array_size(void)
{
	struct fe_test_unit unit;
	int status;

	/* A length is a constant expression, folded in its own type, and the declared type shows it. */
	check_declared_type("int c[3 * 2 + 1];\n", "c", "array[7] of int", 0);
	check_declared_type("int d[sizeof(int) * 2];\n", "d", "array[8] of int", 0);
	check_declared_type("char e[(unsigned char)300];\n", "e", "array[44] of char", 0);
	check_declared_type("int i[2][3];\n", "i", "array[2] of array[3] of int", 0);
	check_declared_type("int j['a'];\n", "j", "array[97] of int", 0);
	check_declared_type("char o[10 > 5 ? 3 : 4];\n", "o", "array[3] of char", 0);
	check_declared_type("int p[1 ? 2 : 3 / 0];\n", "p", "array[2] of int", 0);
	check_declared_type("struct S { char c; int i; };\nint m[sizeof(struct S)];\n", "m", "array[8] of int", 0);
	check_declared_type("int n[(int)3.7];\n", "n", "array[3] of int", 0);
	check_declared_type("int q[-1 + 2];\n", "q", "array[1] of int", 0);
	check_declared_type("int r[4294967296];\n", "r", "array[4294967296] of int", 0);

	/* A length that is zero or negative is an error. */
	check_declared_type("int a[0];\n", "a", NULL, 1);
	check_declared_type("int b[-1];\n", "b", NULL, 1);
	check_declared_type("int s[1 - 1];\n", "s", NULL, 1);

	/* A mistake in the text of the length is reported by the parser, and the 0 it leaves behind is not reported as a length again. */
	status = open_source(&unit, "x86_64", "int a[(];\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.error_count, 1);
	CHECK(fe_test_diag_contains(&unit, "expected an expression") != 0);
	CHECK(fe_test_diag_contains(&unit, "greater than zero") == 0);
	fe_test_close(&unit);

	status = open_source(&unit, "x86_64", "enum { E = (, F };\nint b[(];\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK(fe_test_diag_contains(&unit, "greater than zero") == 0);
	fe_test_close(&unit);

	/* A length that is not an integral constant expression is reported once. */
	check_declared_type("int f[1.5];\n", "f", NULL, 1);
	check_declared_type("int x;\nint g[x];\n", "g", NULL, 1);
	check_declared_type("int h[sizeof(int) * x];\nint x;\n", "h", NULL, 1);
}

/* Checks floating constants, which belong to a later part of the front end. */
static void
test_const_float(void)
{
	CHECK_TODO();
}

/* Checks address constants, which belong to a later part of the front end. */
static void
test_const_address(void)
{
	CHECK_TODO();
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_const_integer();
	test_const_overflow();
	test_const_enum();
	test_const_static_assert();
	test_const_array_size();
	test_const_float();
	test_const_address();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_const");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
