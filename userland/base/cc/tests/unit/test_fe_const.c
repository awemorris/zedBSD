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
	int kind;
	uint64_t bits;
	char type[128];
	char symbol[64];
	int has_string;
	int64_t offset;
	unsigned long typing_errors;
	unsigned long errors;
};

/*
 * One expression folded as an initializer: what kind of constant it is, the
 * type it has, and for an address the name it is relative to ("" for none, ".str" for
 * a string literal), the offset, and for an integer its bits.
 */
struct address_case {
	const char *expression;
	int kind;
	const char *type;
	const char *symbol;
	int64_t offset;
};

/*
 * One object's expected image, as in the tests of initializers: a length of 0
 * stands for an image with no bytes (.bss).
 */
struct image_case {
	const char *source;
	const char *name;
	size_t size;
	size_t length;
	unsigned char bytes[32];
};

static void evaluate(const char *target, const char *declarations, const char *expression, struct evaluation *result);
static void evaluate_in(const char *target, const char *declarations, const char *expression, enum fe_const_context context, struct evaluation *result);
static void check_addresses(const char *declarations, const struct address_case *cases, size_t count);
static void check_images(const char *target, const struct image_case *cases, size_t count, unsigned long errors, unsigned flags);
static const struct ir_symbol *find_object(const struct fe_test_unit *unit, const char *name);
static void check_errors_plain(const char *source, unsigned long errors, unsigned long warnings);
static void check_errors_pedantic(const char *source, unsigned long errors, unsigned long warnings);
static void check_errors_with(const char *source, unsigned long errors, unsigned long warnings, unsigned flags);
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
	/* An integral constant expression is what the places that need a number ask for. */
	evaluate_in(target, declarations, expression, FE_CONST_INTEGRAL, result);
}

/* Folds one expression typed after its declarations as a constant of context and gathers what it gave. */
static void
evaluate_in(
	const char *target,
	const char *declarations,
	const char *expression,
	enum fe_const_context context,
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
	result->status = fe_const_eval(&unit.ctx, root, context, &constant);
	result->errors = unit.diag.error_count - before;
	if (result->status == 1) {
		result->kind = (int)constant.kind;
		result->bits = constant.bits;
		result->offset = constant.offset;
		strncpy(result->type, type_text(constant.type), sizeof(result->type) - 1);
		if (constant.symbol != NULL)
			strncpy(result->symbol, constant.symbol->name, sizeof(result->symbol) - 1);

		if (constant.string != NULL)
			result->has_string = 1;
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

/* Reads a source text with the data of its objects built and compares how many errors and warnings it gets (-pedantic when asked). */
static void
check_errors_with(
	const char *source,
	unsigned long errors,
	unsigned long warnings,
	unsigned flags)
{
	struct fe_test_unit unit;
	unsigned long before;
	int status;

	before = check_failures;
	status = fe_test_open(&unit, "x86_64", source, flags);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	fe_test_parse(&unit);
	CHECK_U64(unit.diag.error_count, errors);
	CHECK_U64(unit.diag.warning_count, warnings);
	if (check_failures != before)
		printf("  in the source: %s\n", source);

	fe_test_close(&unit);
}

/* Returns the object the module holds under name, or NULL. */
static const struct ir_symbol *
find_object(
	const struct fe_test_unit *unit,
	const char *name)
{
	uint32_t number;

	/* Looks the name up in the module. */
	number = ir_symbol_find(&unit->module, name);
	if (number == IR_NONE)
		return NULL;

	/* Succeeded: the symbol. */
	return ir_symbol_at(&unit->module, number);
}

/* Reads each case's source with the data of its objects built and compares the object's size and image on one target. */
static void
check_images(
	const char *target,
	const struct image_case *cases,
	size_t count,
	unsigned long errors,
	unsigned flags)
{
	struct fe_test_unit unit;
	const struct ir_symbol *symbol;
	unsigned long before;
	size_t index;
	int status;

	/* Each case is a unit of its own. */
	for (index = 0; index < count; index++) {
		before = check_failures;
		status = fe_test_open(&unit, target, cases[index].source, flags);
		CHECK_I64(status, 0);
		if (status != 0)
			continue;

		fe_test_parse(&unit);
		CHECK_U64(unit.diag.error_count, errors);
		symbol = find_object(&unit, cases[index].name);
		CHECK(symbol != NULL);
		if (symbol != NULL) {
			CHECK(symbol->defined != 0);
			CHECK_U64(symbol->size, cases[index].size);
			CHECK(symbol->data != NULL);
			if (symbol->data != NULL) {
				CHECK_U64(symbol->data->bytes.length, cases[index].length);
				if (symbol->data->bytes.length == cases[index].length && cases[index].length != 0)
					CHECK_MEM(symbol->data->bytes.data, cases[index].bytes, cases[index].length);
			}
		}

		if (check_failures != before)
			printf("  in [%s] the source: %s\n", target, cases[index].source);

		fe_test_close(&unit);
	}
}

/* Folds each expression of a table in the context of an initializer and compares the kind, the type, the object and the offset. */
static void
check_addresses(
	const char *declarations,
	const struct address_case *cases,
	size_t count)
{
	struct evaluation result;
	unsigned long before;
	size_t index;

	/* Folds each expression in turn. */
	for (index = 0; index < count; index++) {
		before = check_failures;
		evaluate_in("x86_64", declarations, cases[index].expression, FE_CONST_INITIALIZER, &result);
		CHECK(result.opened != 0);
		CHECK_U64(result.typing_errors, 0);
		CHECK_U64(result.errors, 0);
		if (cases[index].type == NULL) {
			CHECK_I64(result.status, 0);
		} else {
			CHECK_I64(result.status, 1);
			CHECK_I64(result.kind, cases[index].kind);
			CHECK_STR(result.type, cases[index].type);
			if (cases[index].kind == FE_CONST_INT) {
				CHECK_I64(result.bits, cases[index].offset);
			} else {
				CHECK_I64(result.offset, cases[index].offset);
				if (strcmp(cases[index].symbol, ".str") == 0) {
					CHECK_U64(result.has_string, 1);
					CHECK_STR(result.symbol, "");
				} else {
					CHECK_U64(result.has_string, 0);
					CHECK_STR(result.symbol, cases[index].symbol);
				}
			}
		}

		if (check_failures != before)
			printf("  in [%s] the expression: %s\n", declarations, cases[index].expression);
	}
}

/* Compares the errors and warnings of a source read by default. */
static void
check_errors_plain(
	const char *source,
	unsigned long errors,
	unsigned long warnings)
{
	/* No flag: every object's data is built, nothing is pedantic. */
	check_errors_with(source, errors, warnings, 0);
}

/* Compares the errors and warnings of a source read under -pedantic. */
static void
check_errors_pedantic(
	const char *source,
	unsigned long errors,
	unsigned long warnings)
{
	/* Only -pedantic differs. */
	check_errors_with(source, errors, warnings, FE_TEST_PEDANTIC);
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

	/* A zero length is accepted as an extension; a negative length is an error. */
	check_declared_type("int a[0];\n", "a", "array[0] of int", 0);
	check_declared_type("int b[-1];\n", "b", NULL, 1);
	check_declared_type("int s[1 - 1];\n", "s", "array[0] of int", 0);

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

/*
 * Floating constants as the initial values of objects: the bytes of IEEE
 * 754 binary32 and binary64 (little endian), worked out by hand.  1/3 in
 * binary64 is 0x3fd5555555555555 (1/3 = 0.0101...b, rounded to even); 0.1
 * rounded to binary64 and then to binary32 is 0x3dcccccd; 2^24 + 1 does not
 * fit the 24 bits of a float, and the tie goes to the even 2^24 = 0x4b800000.
 */
static const struct image_case float_cases[] = {
	{ "static double d = 1.0 / 3.0;", "d", 8, 8, { 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0xd5, 0x3f } },
	{ "static float f = 0.1;", "f", 4, 4, { 0xcd, 0xcc, 0xcc, 0x3d } },
	{ "static float f = 0.1f;", "f", 4, 4, { 0xcd, 0xcc, 0xcc, 0x3d } },
	{ "static int i = 2.9;", "i", 4, 4, { 2, 0, 0, 0 } },
	{ "static int t = (int)-3.9;", "t", 4, 4, { 0xfd, 0xff, 0xff, 0xff } },
	{ "static unsigned ui = 3000000000.0;", "ui", 4, 4, { 0x00, 0x5e, 0xd0, 0xb2 } },
	{ "static double neg = -2.5;", "neg", 8, 8, { 0, 0, 0, 0, 0, 0, 0x04, 0xc0 } },
	{ "static double sum = 1.5 + 2.25;", "sum", 8, 8, { 0, 0, 0, 0, 0, 0, 0x0e, 0x40 } },
	{ "static double quo = 7.0 / 2.0;", "quo", 8, 8, { 0, 0, 0, 0, 0, 0, 0x0c, 0x40 } },
	{ "static double dif = 5.0 - 1.5;", "dif", 8, 8, { 0, 0, 0, 0, 0, 0, 0x0c, 0x40 } },
	{ "static double one = 2.0 * 0.5;", "one", 8, 8, { 0, 0, 0, 0, 0, 0, 0xf0, 0x3f } },
	{ "static double iv = 3;", "iv", 8, 8, { 0, 0, 0, 0, 0, 0, 0x08, 0x40 } },
	{ "static double uv = 4000000000u;", "uv", 8, 8, { 0, 0, 0, 0, 0x65, 0xcd, 0xed, 0x41 } },
	{ "static float big = 16777217;", "big", 4, 4, { 0x00, 0x00, 0x80, 0x4b } },
	{ "static double wid = (float)0.1;", "wid", 8, 8, { 0x00, 0x00, 0x00, 0xa0, 0x99, 0x99, 0xb9, 0x3f } },
	{ "static int c1 = 1.5 < 2.5;", "c1", 4, 4, { 1, 0, 0, 0 } },
	{ "static int c2 = 2.5 < 1.5;", "c2", 4, 0, { 0 } },
	{ "static int c3 = 1.5 == 1.5;", "c3", 4, 4, { 1, 0, 0, 0 } },
	{ "static int c4 = !0.0;", "c4", 4, 4, { 1, 0, 0, 0 } },
	{ "static int c7 = 1.5 >= 1.5;", "c7", 4, 4, { 1, 0, 0, 0 } },
	{ "static int c8 = 1.5 <= 1.5;", "c8", 4, 4, { 1, 0, 0, 0 } },
	{ "static int c9 = 1.5 != 2.5;", "c9", 4, 4, { 1, 0, 0, 0 } },
	{ "static int c10 = 1.5 != 1.5;", "c10", 4, 0, { 0 } },
	{ "static int c11 = 0.0 == -0.0;", "c11", 4, 4, { 1, 0, 0, 0 } },
	{ "static int c12 = 2.5 > 1.5;", "c12", 4, 4, { 1, 0, 0, 0 } },
	{ "static float fq = 1.0f / 3.0f;", "fq", 4, 4, { 0xab, 0xaa, 0xaa, 0x3e } },
	{ "static int c5 = 0.5 && 0.0;", "c5", 4, 0, { 0 } },
	{ "static int c6 = 1.5 >= 2.5 || 0.25;", "c6", 4, 4, { 1, 0, 0, 0 } },
	{ "static double sel = 1 ? 2.5 : 0.0;", "sel", 8, 8, { 0, 0, 0, 0, 0, 0, 0x04, 0x40 } },
	{ "static double sel = 0.0 ? 1.0 : 3.0;", "sel", 8, 8, { 0, 0, 0, 0, 0, 0, 0x08, 0x40 } },
	{ "static double inf = 1.0 / 0.0;", "inf", 8, 8, { 0, 0, 0, 0, 0, 0, 0xf0, 0x7f } },
	{ "static double nz = -0.0;", "nz", 8, 8, { 0, 0, 0, 0, 0, 0, 0, 0x80 } },
	{ "static double pz = 0.0;", "pz", 8, 0, { 0 } },
	{ "static double dv[2] = { 1, 2.5f };", "dv", 16, 16, { 0, 0, 0, 0, 0, 0, 0xf0, 0x3f, 0, 0, 0, 0, 0, 0, 0x04, 0x40 } }
};

/*
 * long double: the x87 80-bit extended format padded to 16 bytes on x86_64
 * (1.0 has the exponent 0x3fff and the explicit integer bit), binary128 on
 * arm64 and riscv64 (1.0 is 0x3fff followed by zeros).
 */
static const struct image_case x87_cases[] = {
	{ "static long double ld = 1.0;", "ld", 16, 16, { 0, 0, 0, 0, 0, 0, 0, 0x80, 0xff, 0x3f, 0, 0, 0, 0, 0, 0 } },
	{ "static long double ld = 2.5L;", "ld", 16, 16, { 0, 0, 0, 0, 0, 0, 0, 0xa0, 0x00, 0x40, 0, 0, 0, 0, 0, 0 } },
	{ "static long double ld = -1;", "ld", 16, 16, { 0, 0, 0, 0, 0, 0, 0, 0x80, 0xff, 0xbf, 0, 0, 0, 0, 0, 0 } },
	{ "static long double lq = 1.0L / 3.0L;", "lq", 16, 16, { 0xab, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xfd, 0x3f, 0, 0, 0, 0, 0, 0 } }
};

static const struct image_case quad_cases[] = {
	{ "static long double ld = 1.0;", "ld", 16, 16, { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0x3f } },
	{ "static long double ld = 2.5L;", "ld", 16, 16, { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x40, 0x00, 0x40 } },
	{ "static long double lq = 1.0L / 3.0L;", "lq", 16, 16, { 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0xfd, 0x3f } }
};

/* Checks floating constants: arithmetic constant expressions in initializers, folded in the format of their type. */
static void
test_const_float(void)
{
	static const struct value_case integral_cases[] = {
		{ "1.5 + 2.5", 0, 0, NULL, 0 },
		{ "1.5 < 2.5", 0, 0, NULL, 0 },
		{ "!0.0", 0, 0, NULL, 0 },
		{ "1.5 ? 2 : 3", 0, 0, NULL, 0 },
		{ "(int)(1.5 + 2.5)", 0, 0, NULL, 0 },
		{ "(int)1.5", 1, 1, "int", 0 },
		{ "(int)-1.5", 0, 0, NULL, 0 },
		{ "(long)2.9e3", 1, 2900, "long", 0 }
	};
	struct evaluation result;

	/* The format of each type and the rounding at every step, on every target that has the same layout. */
	check_images("x86_64", float_cases, ZC_COUNTOF(float_cases), 0, 0);
	check_images("arm64", float_cases, ZC_COUNTOF(float_cases), 0, 0);
	check_images("riscv64", float_cases, ZC_COUNTOF(float_cases), 0, 0);
	check_images("x86_64", x87_cases, ZC_COUNTOF(x87_cases), 0, 0);
	check_images("arm64", quad_cases, ZC_COUNTOF(quad_cases), 0, 0);
	check_images("riscv64", quad_cases, ZC_COUNTOF(quad_cases), 0, 0);

	/* A value that does not fit the integer, and a value that is not constant, are reported once. */
	check_errors_plain("static int j = 1e20;\n", 1, 0);
	check_errors_plain("static int j = -1e20;\n", 1, 0);
	check_errors_plain("static unsigned j = -1.5;\n", 1, 0);
	check_errors_plain("double v;\nstatic double w = v;\n", 1, 0);
	check_errors_plain("double v;\nstatic double w = v + 1.0;\n", 1, 0);
	check_errors_plain("double v;\nstatic int c = v < 1.0;\n", 1, 0);

	/* An exceptional result is the IEEE one, without a report. */
	check_errors_plain("static double inf = 1.0 / 0.0;\nstatic double nan = 0.0 / 0.0;\n", 0, 0);
	check_errors_pedantic("static double inf = 1.0 / 0.0;\nstatic double nan = 0.0 / 0.0;\n", 0, 0);

	/* An integral constant expression takes no floating operation, only a floating constant cast directly. */
	check_values("", integral_cases, ZC_COUNTOF(integral_cases));

	/* The same expression as an arithmetic constant is a float constant of the right type and value. */
	evaluate_in("x86_64", "", "1.5 + 2.25", FE_CONST_ARITHMETIC, &result);
	CHECK_I64(result.status, 1);
	CHECK_I64(result.kind, FE_CONST_FLOAT);
	CHECK_STR(result.type, "double");

	evaluate_in("x86_64", "", "1.5f * 2", FE_CONST_ARITHMETIC, &result);
	CHECK_I64(result.status, 1);
	CHECK_I64(result.kind, FE_CONST_FLOAT);
	CHECK_STR(result.type, "float");

	evaluate_in("x86_64", "", "1.5 < 2.5", FE_CONST_ARITHMETIC, &result);
	CHECK_I64(result.status, 1);
	CHECK_I64(result.kind, FE_CONST_INT);
	CHECK_I64(result.bits, 1);
	CHECK_STR(result.type, "int");

	evaluate_in("x86_64", "double v;", "v * 2.0", FE_CONST_ARITHMETIC, &result);
	CHECK_I64(result.status, 0);
}

/*
 * Address constants as the initial values of objects: the bytes of a fixed
 * address and the pointer an offset from a null base gives; an address of an
 * object is a relocation, which the tests of initializers check.
 */
static const struct image_case address_image_cases[] = {
	{ "static void *vp = (void *)0x1000;", "vp", 8, 8, { 0, 0x10, 0, 0, 0, 0, 0, 0 } },
	{ "static int *z = 0;", "z", 8, 0, { 0 } },
	{ "struct S { int a; int m; };\nstatic long o = (long)&((struct S *)0)->m;", "o", 8, 8, { 4, 0, 0, 0, 0, 0, 0, 0 } },
	{ "struct S { int a; int m; };\nstatic int o = (int)&((struct S *)0)->m;", "o", 4, 4, { 4, 0, 0, 0 } },
	{ "struct S { int a; int m[3]; };\nstatic unsigned long o = (unsigned long)&((struct S *)0)->m[2];", "o", 8, 8, { 12, 0, 0, 0, 0, 0, 0, 0 } },
	{ "static char *c = (char *)8 + 1;", "c", 8, 8, { 9, 0, 0, 0, 0, 0, 0, 0 } },
	{ "static long l = (long)(char *)0;", "l", 8, 0, { 0 } },
	{ "static char c = (char)(char *)0x1ff;", "c", 1, 1, { 0xff } },
	{ "struct S { int a; int m; };\nstatic int *pm = &((struct S *)0)->m;", "pm", 8, 8, { 4, 0, 0, 0, 0, 0, 0, 0 } }
};

/*
 * Address constants folded on their own, in the context of an initializer:
 * what kind of constant, its type, the object it is relative to and the
 * offset.  Sizes are those of the LP64 targets: int 4, struct S { char c;
 * int v[2]; } has v at offset 4.
 */
static const struct address_case address_cases[] = {
	{ "&x", FE_CONST_ADDRESS, "pointer to int", "x", 0 },
	{ "arr", FE_CONST_ADDRESS, "array[4] of int", "arr", 0 },
	{ "arr + 2", FE_CONST_ADDRESS, "pointer to int", "arr", 8 },
	{ "2 + arr", FE_CONST_ADDRESS, "pointer to int", "arr", 8 },
	{ "arr + 3 - 1", FE_CONST_ADDRESS, "pointer to int", "arr", 8 },
	{ "&arr[3]", FE_CONST_ADDRESS, "pointer to int", "arr", 12 },
	{ "&arr[0] + 1", FE_CONST_ADDRESS, "pointer to int", "arr", 4 },
	{ "&arr", FE_CONST_ADDRESS, "pointer to array[4] of int", "arr", 0 },
	{ "&t.v[1]", FE_CONST_ADDRESS, "pointer to int", "t", 8 },
	{ "&t.c", FE_CONST_ADDRESS, "pointer to char", "t", 0 },
	{ "t.v", FE_CONST_ADDRESS, "array[2] of int", "t", 4 },
	{ "&t", FE_CONST_ADDRESS, "pointer to struct S", "t", 0 },
	{ "&ts[1]", FE_CONST_ADDRESS, "pointer to struct S", "ts", 12 },
	{ "&ts[1].v[1]", FE_CONST_ADDRESS, "pointer to int", "ts", 20 },
	{ "f", FE_CONST_ADDRESS, "function(void) returning int", "f", 0 },
	{ "&f", FE_CONST_ADDRESS, "pointer to function(void) returning int", "f", 0 },
	{ "\"abc\" + 1", FE_CONST_ADDRESS, "pointer to char", ".str", 1 },
	{ "\"abc\"", FE_CONST_ADDRESS, "array[4] of char", ".str", 0 },
	{ "\"abc\" + 0", FE_CONST_ADDRESS, "pointer to char", ".str", 0 },
	{ "(char *)0", FE_CONST_INT, "pointer to char", "", 0 },
	{ "(void *)16", FE_CONST_INT, "pointer to void", "", 16 },
	{ "(long)&x", FE_CONST_ADDRESS, "long", "x", 0 },
	{ "(unsigned long)&arr[1]", FE_CONST_ADDRESS, "unsigned long", "arr", 4 },
	{ "(char *)&x", FE_CONST_ADDRESS, "pointer to char", "x", 0 },
	{ "(char *)(long)&x", FE_CONST_ADDRESS, "pointer to char", "x", 0 },
	{ "1 ? &x : 0", FE_CONST_ADDRESS, "pointer to int", "x", 0 },
	{ "0 ? &x : arr", FE_CONST_ADDRESS, "pointer to int", "arr", 0 },
	{ "&((struct S *)0)->v", FE_CONST_ADDRESS, "pointer to array[2] of int", "", 4 },
	{ "&((struct S *)0)->v[1]", FE_CONST_ADDRESS, "pointer to int", "", 8 },
	{ "&((struct S *)8)->v[1]", FE_CONST_ADDRESS, "pointer to int", "", 16 },
	{ "(char)(char *)0x1ff", FE_CONST_INT, "char", "", -1 },
	{ "(long)&((struct S *)0)->v[1]", FE_CONST_INT, "long", "", 8 },
	{ "(int)&((struct S *)0)->v[1]", FE_CONST_INT, "int", "", 8 },
	{ "&*arr", FE_CONST_ADDRESS, "pointer to int", "arr", 0 },
	{ "x", 0, NULL, NULL, 0 },
	{ "*arr", 0, NULL, NULL, 0 },
	{ "p", 0, NULL, NULL, 0 },
	{ "p + 1", 0, NULL, NULL, 0 },
	{ "&p->c", 0, NULL, NULL, 0 },
	{ "&p[1]", 0, NULL, NULL, 0 },
	{ "(int)&x", 0, NULL, NULL, 0 },
	{ "(char)&x", 0, NULL, NULL, 0 },
	{ "(_Bool)&x", 0, NULL, NULL, 0 },
	{ "&x - &x", 0, NULL, NULL, 0 },
	{ "(long)&x + 1", 0, NULL, NULL, 0 },
	{ "&x == &x", 0, NULL, NULL, 0 },
	{ "f()", 0, NULL, NULL, 0 },
	{ "&arr[x]", 0, NULL, NULL, 0 }
};

/* Checks address constants: which expressions are one, what they are relative to, and which are not constant. */
static void
test_const_address(void)
{
	static const struct value_case integral_cases[] = {
		{ "(long)&x", 0, 0, NULL, 0 },
		{ "(long)(char *)0", 0, 0, NULL, 0 },
		{ "(int)&((struct S *)0)->v", 0, 0, NULL, 0 },
		{ "sizeof(struct S)", 1, 12, "unsigned long", 0 }
	};
	struct evaluation result;

	/* Each expression folded on its own in the context of an initializer. */
	check_addresses("int x; int arr[4]; struct S { char c; int v[2]; } t; struct S ts[3]; struct S *p; int f(void); int r;", address_cases, ZC_COUNTOF(address_cases));

	/* The kinds of address and fixed addresses as the bytes of objects. */
	check_images("x86_64", address_image_cases, ZC_COUNTOF(address_image_cases), 0, 0);
	check_images("arm64", address_image_cases, ZC_COUNTOF(address_image_cases), 0, 0);

	/* The same expression is not an integral constant expression, in which no address is. */
	check_values("int x; struct S { char c; int v[2]; };", integral_cases, ZC_COUNTOF(integral_cases));
	evaluate_in("x86_64", "int x;", "&x", FE_CONST_ARITHMETIC, &result);
	CHECK_I64(result.status, 0);

	/* What is not a constant is reported once where a constant is needed. */
	check_errors_plain("int y;\nstatic int z = y;\n", 1, 0);
	check_errors_plain("static int a[4];\nstatic int n = (int)&a[1];\n", 1, 0);
	check_errors_plain("static int a[4];\nstatic char n = (char)&a[1];\n", 1, 0);
	check_errors_plain("static int a[4];\nstatic _Bool n = (_Bool)&a[1];\n", 1, 0);
	check_errors_plain("int *p;\nstatic int *q = p;\n", 1, 0);
	check_errors_plain("int *p;\nstatic int *q = p + 1;\n", 1, 0);
	check_errors_plain("void g(void) { int x; static int *p = &x; }\n", 1, 0);
	check_errors_plain("void g(int x) { static int *p = &x; }\n", 1, 0);
	check_errors_plain("static int a[4];\nstatic long dd = (long)&a[2] - (long)&a[0];\n", 1, 0);
	check_errors_plain("int f(void);\nstatic int v = f();\n", 1, 0);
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
