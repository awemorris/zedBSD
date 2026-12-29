/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the C99 lexical and declaration rules of the front end:
 * the keywords of C99, the types of integer constants (C99 6.4.4.1), the
 * hexadecimal floating constants (C99 6.4.4.2), universal character names
 * in identifiers and literals (C99 6.4.3), and the diagnostics that change
 * with the standard (implicit int, implicit function declarations, the
 * extensions C99 makes standard).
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

/* A 64-bit constant written from its two 32-bit halves (ISO C90 has no 64-bit constants). */
#define BITS64(high, low) ((((uint64_t)(high)) << 32) | (uint64_t)(low))

static int open_lexer(struct fe_test_unit *unit, const char *source, enum fe_standard standard, unsigned pedantic);
static int open_unit(struct fe_test_unit *unit, const char *source, unsigned flags, enum fe_standard standard);
static void use_standard(struct fe_test_unit *unit, enum fe_standard standard);
static struct fe_token take(struct fe_test_unit *unit);
static void count_diagnostics(const char *source, enum fe_standard standard, unsigned flags, unsigned long *errors, unsigned long *warnings);
static void check_float_token(const struct fe_token *token, enum fe_float_const_type type, enum zc_fp_format format, uint64_t high, uint64_t low);
static void check_float_value(const struct fe_token *token, int32_t exponent, uint64_t high, uint64_t low);
static void check_string_bytes(const char *source, const unsigned char *bytes, size_t count);
static void check_symbol_exists(struct fe_test_unit *unit, const char *name);
static int convert_number(struct fe_test_unit *unit, const char *text, struct fe_token *token);
static int convert_literal(struct fe_test_unit *unit, enum pp_token_kind kind, const char *text, struct fe_token *token);

/*
 * Opens source for reading tokens under standard; pedantic is 0, 1 for
 * -pedantic or 2 for -pedantic-errors: 0, or -1.
 */
static int
open_lexer(
	struct fe_test_unit *unit,
	const char *source,
	enum fe_standard standard,
	unsigned pedantic)
{
	int status;

	/* Opens the preprocessor and the lexer over the text. */
	status = fe_test_lexer_open(unit, "x86_64", source);
	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	/* The options the test asks for, then a lexer that knows the keywords of the standard. */
	unit->options.pedantic = 0;
	unit->options.pedantic_errors = 0;
	if (pedantic == 1)
		unit->options.pedantic = 1;
	if (pedantic == 2)
		unit->options.pedantic_errors = 1;

	use_standard(unit, standard);

	/* Succeeded: the lexer is ready. */
	return 0;
}

/*
 * Opens source for a full parse under standard with the fe_test flags: 0, or -1.
 */
static int
open_unit(
	struct fe_test_unit *unit,
	const char *source,
	unsigned flags,
	enum fe_standard standard)
{
	int status;

	/* Opens the translation unit with the options of the flags. */
	status = fe_test_open(unit, "x86_64", source, flags);
	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	/* Switches the unit to the standard. */
	use_standard(unit, standard);

	/* Succeeded: the unit is ready to be parsed. */
	return 0;
}

/*
 * Makes the preprocessor and the front end of a unit follow standard.
 *
 * The test library opens every unit as C90, so the keyword table is built
 * again after the options change.
 */
static void
use_standard(
	struct fe_test_unit *unit,
	enum fe_standard standard)
{
	/* The preprocessor reads its options when it scans, so changing them before the first token is enough. */
	unit->options.standard = standard;
	if (standard == FE_STD_C99)
		unit->pp_options.standard = PP_STD_C99;
	else if (standard == FE_STD_C17)
		unit->pp_options.standard = PP_STD_C17;
	else
		unit->pp_options.standard = PP_STD_C89;

	/* The keyword table depends on the standard. */
	fe_lexer_init(&unit->ctx.lexer, unit->pp, &unit->ctx.arena, unit->target, &unit->options, &unit->diag);
}

/*
 * Takes the current token as a copy and consumes it.
 */
static struct fe_token
take(
	struct fe_test_unit *unit)
{
	struct fe_token token;
	const struct fe_token *current;

	/* Copies the token out of the ring, which the next advance reuses. */
	current = fe_peek(&unit->ctx.lexer, 0);
	token = *current;
	fe_advance(&unit->ctx.lexer);

	/* Succeeded: the caller owns the copy. */
	return token;
}

/*
 * Parses source under standard and reports how many errors and warnings it gave.
 */
static void
count_diagnostics(
	const char *source,
	enum fe_standard standard,
	unsigned flags,
	unsigned long *errors,
	unsigned long *warnings)
{
	struct fe_test_unit unit;
	int status;

	*errors = 0;
	*warnings = 0;

	/* Opens the unit, parses it, and reads the counts the diagnostic sink kept. */
	status = open_unit(&unit, source, flags | FE_TEST_NO_CODEGEN, standard);
	if (status != 0)
		return;

	fe_test_parse(&unit);
	*errors = fe_test_error_count(&unit);
	*warnings = unit.diag.warning_count;
	fe_test_close(&unit);
}

/*
 * Checks the type and the encoding of a floating constant token: high is bytes 8 and 9, low bytes 0 to 7.
 */
static void
check_float_token(
	const struct fe_token *token,
	enum fe_float_const_type type,
	enum zc_fp_format format,
	uint64_t high,
	uint64_t low)
{
	unsigned char bytes[16];
	uint64_t actual_low;
	uint64_t actual_high;
	unsigned index;

	/* The constant is a floating constant of the written type, written in hexadecimal. */
	CHECK_U64(token->kind, FE_T_FLOAT_CONST);
	CHECK_U64(token->float_type, type);
	CHECK_I64(token->hex_float, 1);

	/* Encodes the value in the format and reads the bytes back as two integers. */
	memset(bytes, 0, sizeof(bytes));
	zc_fp_encode(&token->float_value, format, bytes);
	actual_low = 0;
	actual_high = 0;
	for (index = 0; index < 8; index++)
		actual_low = actual_low | ((uint64_t)bytes[index] << (8 * index));

	for (index = 0; index < 8; index++)
		actual_high = actual_high | ((uint64_t)bytes[8 + index] << (8 * index));

	CHECK_U64(actual_low, low);
	CHECK_U64(actual_high, high);
}

/*
 * Checks that a floating constant token holds exactly the value with this exponent of the leading bit and this 128-bit significand.
 */
static void
check_float_value(
	const struct fe_token *token,
	int32_t exponent,
	uint64_t high,
	uint64_t low)
{
	/* A finite positive value of the exact weight and bits. */
	CHECK_U64(token->float_value.kind, ZC_FP_FINITE);
	CHECK_I64(token->float_value.negative, 0);
	CHECK_I64(token->float_value.exponent, exponent);
	CHECK_U64(token->float_value.significand_high, high);
	CHECK_U64(token->float_value.significand_low, low);
}

/*
 * Checks that the first token of source (C99) is a string literal with exactly these element bytes, terminating zero included.
 */
static void
check_string_bytes(
	const char *source,
	const unsigned char *bytes,
	size_t count)
{
	struct fe_test_unit unit;
	struct fe_token token;
	int status;

	status = open_lexer(&unit, source, FE_STD_C99, 0);
	if (status != 0)
		return;

	/* The literal has the bytes, and nothing was diagnosed. */
	token = take(&unit);
	CHECK_U64(token.kind, FE_T_STRING);
	CHECK_U64(token.element_size, 1);
	CHECK_U64(token.element_count, count);
	if (token.element_count == count)
		CHECK_MEM(token.bytes, bytes, count);

	CHECK_U64(fe_test_error_count(&unit), 0);
	fe_test_close(&unit);
}

/*
 * Checks that a name is declared in the file scope of the unit.
 */
static void
check_symbol_exists(
	struct fe_test_unit *unit,
	const char *name)
{
	struct fe_symbol *symbol;

	/* Looks the name up by its bytes. */
	symbol = fe_scope_lookup(&unit->ctx, name);
	CHECK(symbol != NULL);
}

/*
 * Converts the pp-number text with the unit's lexer, as the lexer does for a number token: 1, or 0 after a diagnostic.
 */
static int
convert_number(
	struct fe_test_unit *unit,
	const char *text,
	struct fe_token *token)
{
	struct pp_token pp_token;
	int status;

	/* A preprocessing number of that spelling, with no place. */
	memset(&pp_token, 0, sizeof(pp_token));
	pp_token.kind = PP_TOKEN_PP_NUMBER;
	pp_token.spelling = text;
	pp_token.length = strlen(text);

	/* Converts it. */
	status = fe_convert_pp_number(&unit->ctx.lexer, &pp_token, token);

	/* Succeeded: what the converter reported. */
	return status;
}

/*
 * Converts the character constant or string literal text (kind says which) with the unit's lexer: 1, or 0 after a diagnostic.
 */
static int
convert_literal(
	struct fe_test_unit *unit,
	enum pp_token_kind kind,
	const char *text,
	struct fe_token *token)
{
	struct pp_token pp_token;
	int status;

	/* A preprocessing token of that spelling, with no place. */
	memset(&pp_token, 0, sizeof(pp_token));
	pp_token.kind = kind;
	pp_token.spelling = text;
	pp_token.length = strlen(text);

	/* A constant and a literal are converted by different functions. */
	if (kind == PP_TOKEN_CHAR_CONSTANT)
		status = fe_convert_char_constant(&unit->ctx.lexer, &pp_token, token);
	else
		status = fe_convert_string(&unit->ctx.lexer, &pp_token, 1, token);

	/* Succeeded: what the converter reported. */
	return status;
}

/*
 * Checks the keywords of C99 and the C90 reading of the same words.
 *
 * Values referenced: [C99] 6.4.1 (the keyword list: inline, restrict, _Bool,
 * _Complex; _Alignas is a keyword of C11).
 */
static void
test_c99_keywords(void)
{
	struct fe_test_unit unit;
	struct fe_token token;
	unsigned long errors;
	unsigned long warnings;
	int status;

	/* C99 has restrict, inline, _Bool and _Complex as keywords, and _Alignas is only a name. */
	status = open_lexer(&unit, "restrict inline _Bool _Complex _Alignas", FE_STD_C99, 0);
	if (status == 0) {
		token = take(&unit);
		CHECK_U64(token.keyword, FE_KW_RESTRICT);
		token = take(&unit);
		CHECK_U64(token.keyword, FE_KW_INLINE);
		token = take(&unit);
		CHECK_U64(token.keyword, FE_KW_BOOL);
		token = take(&unit);
		CHECK_U64(token.keyword, FE_KW_COMPLEX);
		token = take(&unit);
		CHECK_U64(token.kind, FE_T_IDENT);
		fe_test_close(&unit);
	}

	/* In C90 restrict is a name: "int restrict;" declares an object, and in C99 it declares nothing. */
	count_diagnostics("int restrict;", FE_STD_C89, 0, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 0);
	count_diagnostics("int restrict;", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 1);
}

/*
 * Checks the types of integer constants against the table of C99 6.4.4.1 on an LP64 target.
 *
 * Every expected type is read from the table by hand: int is 32 bits, long
 * and long long are 64.
 */
static void
test_c99_integer_constant_types(void)
{
	static const char source[] =
		"2147483647 2147483648 4294967295 0xFFFFFFFF 0x80000000 "
		"0x7FFFFFFFFFFFFFFF 0x8000000000000000 9223372036854775807 "
		"1ll 0xFFFFFFFFFFFFFFFFll 4294967296u 1ull 9223372036854775807L "
		"4294967295u 0x7FFFFFFF 0 10l 0x8000000000000000ll 0xFFFFFFFFFFFFFFFF";
	static const enum fe_int_const_type expected[] = {
		FE_ICT_INT, FE_ICT_LONG, FE_ICT_LONG, FE_ICT_UINT, FE_ICT_UINT,
		FE_ICT_LONG, FE_ICT_ULONG, FE_ICT_LONG,
		FE_ICT_LLONG, FE_ICT_ULLONG, FE_ICT_ULONG, FE_ICT_ULLONG, FE_ICT_LONG,
		FE_ICT_UINT, FE_ICT_INT, FE_ICT_INT, FE_ICT_LONG, FE_ICT_ULLONG, FE_ICT_ULONG
	};
	struct fe_test_unit unit;
	struct fe_token token;
	size_t index;
	int status;

	/* Reads the constants one after another and compares each type. */
	status = open_lexer(&unit, source, FE_STD_C99, 0);
	if (status != 0)
		return;

	for (index = 0; index < sizeof(expected) / sizeof(expected[0]); index++) {
		token = take(&unit);
		CHECK_U64(token.kind, FE_T_INT_CONST);
		CHECK_U64(token.int_type, expected[index]);
	}

	CHECK_U64(fe_test_error_count(&unit), 0);
	fe_test_close(&unit);

	/* The value of a constant that has the type of its table row is kept. */
	status = open_lexer(&unit, "4294967295 0x8000000000000000", FE_STD_C99, 0);
	if (status != 0)
		return;

	token = take(&unit);
	CHECK_U64(token.int_value, 4294967295UL);
	token = take(&unit);
	CHECK_U64(token.int_value, BITS64(0x80000000, 0x00000000UL));
	fe_test_close(&unit);
}

/*
 * Checks a decimal constant too large for every type of its list.
 *
 * Values referenced: [C99] 6.4.4p2 (a constant shall be representable) and
 * 6.4.4.1 (the list for a decimal constant has no unsigned type): the
 * constant gets unsigned long long and a diagnostic; C90 lists unsigned
 * long, which holds it.
 */
static void
test_c99_unrepresentable_decimal(void)
{
	struct fe_test_unit unit;
	struct fe_token token;
	int status;

	/* C99: a warning and unsigned long long. */
	status = open_lexer(&unit, "9223372036854775808", FE_STD_C99, 0);
	if (status == 0) {
		token = take(&unit);
		CHECK_U64(token.int_type, FE_ICT_ULLONG);
		CHECK_U64(token.int_value, BITS64(0x80000000, 0x00000000UL));
		CHECK_U64(unit.diag.warning_count, 1);
		CHECK_U64(unit.diag.error_count, 0);
		fe_test_close(&unit);
	}

	/* -pedantic-errors makes it an error. */
	status = open_lexer(&unit, "9223372036854775808", FE_STD_C99, 2);
	if (status == 0) {
		token = take(&unit);
		CHECK_U64(token.int_type, FE_ICT_ULLONG);
		CHECK_U64(unit.diag.error_count, 1);
		fe_test_close(&unit);
	}

	/* The same value with u needs no diagnostic. */
	status = open_lexer(&unit, "9223372036854775808u", FE_STD_C99, 0);
	if (status == 0) {
		token = take(&unit);
		CHECK_U64(token.int_type, FE_ICT_ULONG);
		CHECK_U64(unit.diag.warning_count, 0);
		fe_test_close(&unit);
	}

	/* C90: unsigned long, no warning. */
	status = open_lexer(&unit, "9223372036854775808", FE_STD_C89, 0);
	if (status == 0) {
		token = take(&unit);
		CHECK_U64(token.int_type, FE_ICT_ULONG);
		CHECK_U64(unit.diag.warning_count, 0);
		fe_test_close(&unit);
	}
}

/*
 * Checks hexadecimal floating constants: value, type and the hexadecimal mark.
 *
 * Values referenced: [C99] 6.4.4.2 paragraph 4 (no suffix is double, f is
 * float, l is long double).  The expected bytes are worked out by hand: 0.25
 * is 2^-2, so the binary64 exponent field is 1021 (0x3FD), the binary32 one
 * 125 (0x7D), and the x87 one 16381 (0x3FFD) with the integer bit set.
 */
static void
test_c99_hex_float_constants(void)
{
	struct fe_test_unit unit;
	struct fe_token token;
	int status;

	status = open_lexer(&unit, "0x1p-2 0x1p-2f 0x1p-2L 0x.8p1 0X1.8P+1", FE_STD_C99, 0);
	if (status != 0)
		return;

	/* 0.25 in the three formats. */
	token = take(&unit);
	check_float_token(&token, FE_FCT_DOUBLE, ZC_FP_BINARY64, 0, BITS64(0x3fd00000, 0x00000000UL));
	token = take(&unit);
	check_float_token(&token, FE_FCT_FLOAT, ZC_FP_BINARY32, 0, 0x3e800000UL);
	token = take(&unit);
	check_float_token(&token, FE_FCT_LONG_DOUBLE, ZC_FP_X87_80, 0x3ffd, BITS64(0x80000000, 0x00000000UL));

	/* 0.5 * 2 is 1.0 and 1.5 * 2 is 3.0 in binary64. */
	token = take(&unit);
	check_float_token(&token, FE_FCT_DOUBLE, ZC_FP_BINARY64, 0, BITS64(0x3ff00000, 0x00000000UL));
	token = take(&unit);
	check_float_token(&token, FE_FCT_DOUBLE, ZC_FP_BINARY64, 0, BITS64(0x40080000, 0x00000000UL));

	/* The suffix picks the format the value is rounded to: 1 + 2^-24 ties to even in float, 1 + 2^-53 in double, 1 + 2^-64 in the x87 long double. */
	fe_test_close(&unit);
	status = open_lexer(&unit, "0x1.000001p0f 0x1.000001p0 0x1.00000000000008p0 0x1.00000000000008p0f 0x1.0000000000000001p0L 0x1.0000000000000001p0", FE_STD_C99, 0);
	if (status != 0)
		return;

	token = take(&unit);
	check_float_value(&token, 0, BITS64(0x80000000, 0x00000000UL), 0);
	token = take(&unit);
	check_float_value(&token, 0, BITS64(0x80000080, 0x00000000UL), 0);
	token = take(&unit);
	check_float_value(&token, 0, BITS64(0x80000000, 0x00000000UL), 0);
	token = take(&unit);
	check_float_value(&token, 0, BITS64(0x80000000, 0x00000000UL), 0);
	token = take(&unit);
	check_float_value(&token, 0, BITS64(0x80000000, 0x00000000UL), 0);
	token = take(&unit);
	check_float_value(&token, 0, BITS64(0x80000000, 0x00000000UL), 0x0);

	/* A decimal floating constant is not marked as hexadecimal. */
	CHECK_U64(fe_test_error_count(&unit), 0);
	fe_test_close(&unit);

	status = open_lexer(&unit, "0.25", FE_STD_C99, 0);
	if (status == 0) {
		token = take(&unit);
		CHECK_U64(token.kind, FE_T_FLOAT_CONST);
		CHECK_I64(token.hex_float, 0);
		fe_test_close(&unit);
	}
}

/*
 * Checks the diagnostics of hexadecimal floating constants.
 *
 * Values referenced: [C99] 6.4.4.2 paragraph 2 (the binary exponent is
 * required, with at least one digit).
 */
static void
test_c99_hex_float_errors(void)
{
	struct fe_test_unit unit;
	struct fe_token token;
	int status;

	/* C90 has no hexadecimal floating constant. */
	status = open_lexer(&unit, "0x1p-2", FE_STD_C89, 0);
	if (status == 0) {
		token = take(&unit);
		CHECK_U64(token.kind, FE_T_INT_CONST);
		CHECK_U64(fe_test_error_count(&unit), 1);
		CHECK(fe_test_diag_contains(&unit, "requires C99") != 0);
		fe_test_close(&unit);
	}

	/* 2^1024 is past the largest double, as a decimal constant would be. */
	status = open_lexer(&unit, "0x1p1024", FE_STD_C99, 0);
	if (status == 0) {
		token = take(&unit);
		CHECK_U64(fe_test_error_count(&unit), 1);
		CHECK(fe_test_diag_contains(&unit, "out of range") != 0);
		fe_test_close(&unit);
	}

	/* A missing exponent is an error, and a point with no exponent digits too. */
	status = open_lexer(&unit, "0x1.p", FE_STD_C99, 0);
	if (status == 0) {
		token = take(&unit);
		CHECK_U64(fe_test_error_count(&unit), 1);
		CHECK(fe_test_diag_contains(&unit, "invalid hexadecimal floating constant") != 0);
		fe_test_close(&unit);
	}

	status = open_lexer(&unit, "0x1.8", FE_STD_C99, 0);
	if (status == 0) {
		token = take(&unit);
		CHECK_U64(fe_test_error_count(&unit), 1);
		fe_test_close(&unit);
	}

	/* A suffix that is not f or l is invalid. */
	status = open_lexer(&unit, "0x1p1u", FE_STD_C99, 0);
	if (status == 0) {
		token = take(&unit);
		CHECK_U64(fe_test_error_count(&unit), 1);
		fe_test_close(&unit);
	}

	/* The converter reports 1 for a good constant and 0 after an error, and a failed constant is an int constant of value 0. */
	status = open_lexer(&unit, "", FE_STD_C99, 0);
	if (status == 0) {
		CHECK_I64(convert_number(&unit, "0x1p-2", &token), 1);
		CHECK_U64(token.kind, FE_T_FLOAT_CONST);
		CHECK_I64(convert_number(&unit, "0x1.8p1L", &token), 1);
		CHECK_I64(convert_number(&unit, "0x1p1024", &token), 0);
		CHECK_U64(token.kind, FE_T_INT_CONST);
		CHECK_U64(token.int_value, 0);
		CHECK_I64(convert_number(&unit, "0x1.p", &token), 0);
		CHECK_U64(token.kind, FE_T_INT_CONST);
		CHECK_I64(convert_number(&unit, "0x1.8", &token), 0);
		CHECK_U64(token.kind, FE_T_INT_CONST);
		CHECK_I64(convert_number(&unit, "0x1p1u", &token), 0);
		CHECK_U64(token.kind, FE_T_INT_CONST);
		CHECK_I64(convert_number(&unit, "0x1p1ff", &token), 0);
		CHECK_U64(token.kind, FE_T_INT_CONST);
		CHECK_U64(fe_test_error_count(&unit), 5);
		fe_test_close(&unit);
	}
}

/*
 * Checks universal character names in identifiers: the name is its UTF-8 spelling.
 *
 * Values referenced: [C99] 6.4.2.1 (an identifier may contain universal
 * character names), 6.4.3; RFC 3629 (U+00E9 is 000 1110 1001, which makes
 * the two bytes 110 00011 and 10 101001, C3 A9; U+1F600 makes F0 9F 98 80).
 */
static void
test_c99_ucn_identifiers(void)
{
	struct fe_test_unit unit;
	struct fe_token token;
	struct fe_token second;
	struct fe_token third;
	uint32_t index;
	int status;

	/* caf followed by the two UTF-8 bytes of U+00E9, and the upper-case spelling of the digits names the same object. */
	status = open_unit(&unit, "int caf\\u00e9 = 1;\nint f(void) { return caf\\u00E9; }\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		check_symbol_exists(&unit, "caf\xc3\xa9");
		fe_test_close(&unit);
	}

	/* The token of the name is the converted spelling, five bytes for caf and U+00E9, and the same token for either case of the digits. */
	status = open_lexer(&unit, "caf\\u00e9 caf\\u00E9 a\\U0001F600", FE_STD_C99, 0);
	if (status == 0) {
		token = take(&unit);
		CHECK_U64(token.kind, FE_T_IDENT);
		CHECK_U64(token.length, 5);
		CHECK_MEM(token.spelling, "caf\xc3\xa9", 5);
		second = take(&unit);
		CHECK(second.spelling == token.spelling);
		third = take(&unit);
		CHECK_U64(third.length, 5);
		CHECK_MEM(third.spelling, "a\xf0\x9f\x98\x80", 5);
		fe_test_close(&unit);
	}

	/* A letter from outside the basic plane has four bytes. */
	status = open_unit(&unit, "int a\\U0001F600;\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		check_symbol_exists(&unit, "a\xf0\x9f\x98\x80");
		fe_test_close(&unit);
	}

	/* A name may begin with a universal character name. */
	status = open_unit(&unit, "int \\U0001F600x;\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		check_symbol_exists(&unit, "\xf0\x9f\x98\x80x");
		fe_test_close(&unit);
	}

	/* U+0024 is allowed and is the character $. */
	status = open_unit(&unit, "int a\\u0024;\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		check_symbol_exists(&unit, "a$");
		fe_test_close(&unit);
	}

	/* The external name in the module is the UTF-8 spelling whichever name wrote it, so objects link with other compilers' (definition). */
	status = open_unit(&unit, "int \\u00e9clair = 1;\nextern int \\U000000E9clair;\nint f(void) { return \\U000000e9clair + \\u00E9clair; }\n", 0, FE_STD_C99);
	if (status == 0) {
		status = fe_test_compile(&unit);
		CHECK_I64(status, 0);
		CHECK_U64(fe_test_error_count(&unit), 0);
		index = ir_symbol_find(&unit.module, "\xc3\xa9" "clair");
		CHECK(index != IR_NONE);
		if (index != IR_NONE)
			CHECK_I64(ir_symbol_at(&unit.module, index)->defined, 1);
		CHECK(ir_symbol_find(&unit.module, "\\u00e9clair") == IR_NONE);
		CHECK(ir_symbol_find(&unit.module, "\\u00E9clair") == IR_NONE);
		fe_test_close(&unit);
	}

	/* The same name for a declaration only (a reference to another unit's object). */
	status = open_unit(&unit, "extern int \\U000000E9clair;\nint f(void) { return \\u00e9clair; }\n", 0, FE_STD_C99);
	if (status == 0) {
		status = fe_test_compile(&unit);
		CHECK_I64(status, 0);
		CHECK_U64(fe_test_error_count(&unit), 0);
		index = ir_symbol_find(&unit.module, "\xc3\xa9" "clair");
		CHECK(index != IR_NONE);
		if (index != IR_NONE)
			CHECK_I64(ir_symbol_at(&unit.module, index)->defined, 0);
		fe_test_close(&unit);
	}
}

/*
 * Checks that a forbidden universal character name in an identifier is diagnosed once.
 *
 * Values referenced: [C99] 6.4.3 paragraph 2.  The preprocessor reports
 * the name; the front end must not report it again.
 */
static void
test_c99_ucn_identifier_errors(void)
{
	struct fe_test_unit unit;
	unsigned long errors;
	unsigned long warnings;
	int status;

	/* U+0041 is a basic character and U+D800 a surrogate. */
	count_diagnostics("int \\u0041;\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 1);
	count_diagnostics("int x\\uD800;\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 1);

	/* The first allowed character after the gap below U+00A0, and the last one before the surrogates. */
	count_diagnostics("int x\\u00A0;\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 0);
	count_diagnostics("int x\\u009F;\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 1);
	count_diagnostics("int x\\uD7FF;\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 0);
	count_diagnostics("int x\\uE000;\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 0);

	/* The name is still its converted spelling after the error, so the error does not repeat: U+007F is the byte 7F. */
	status = open_unit(&unit, "int a\\u007F;\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 1);
		check_symbol_exists(&unit, "a\x7f");
		fe_test_close(&unit);
	}

	/* U+0080 is the first value with two bytes (C2 80). */
	status = open_unit(&unit, "int a\\u0080;\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 1);
		check_symbol_exists(&unit, "a\xc2\x80");
		fe_test_close(&unit);
	}
}

/*
 * Checks universal character names in character constants and string literals.
 *
 * Values referenced: [C99] 6.4.3, 6.4.4.4, 6.4.5, 5.2.1.2 (multibyte
 * characters: the execution character set here is UTF-8).  The expected
 * bytes are worked out by hand from the layouts of RFC 3629: U+07FF is
 * DF BF, U+0800 is E0 A0 80, U+FFFF is EF BF BF, U+10000 is F0 90 80 80 and
 * U+10FFFF is F4 8F BF BF.
 */
static void
test_c99_ucn_literals(void)
{
	static const unsigned char e_acute[] = { 0xc3, 0xa9, 0 };
	static const unsigned char mixed[] = { 0x41, 0xc3, 0xa9, 0 };
	static const unsigned char dollar[] = { 0x24, 0 };
	static const unsigned char nbsp[] = { 0xc2, 0xa0, 0 };
	static const unsigned char u07ff[] = { 0xdf, 0xbf, 0 };
	static const unsigned char u0800[] = { 0xe0, 0xa0, 0x80, 0 };
	static const unsigned char uffff[] = { 0xef, 0xbf, 0xbf, 0 };
	static const unsigned char u10000[] = { 0xf0, 0x90, 0x80, 0x80, 0 };
	static const unsigned char u10ffff[] = { 0xf4, 0x8f, 0xbf, 0xbf, 0 };
	static const unsigned char wide_e_acute[] = { 0xe9, 0, 0, 0, 0, 0, 0, 0 };
	struct fe_test_unit unit;
	struct fe_token token;
	unsigned long errors;
	unsigned long warnings;
	int status;

	/* Narrow strings hold the UTF-8 bytes. */
	check_string_bytes("\"\\u00e9\"", e_acute, 3);
	check_string_bytes("\"\\x41\\u00e9\"", mixed, 4);
	check_string_bytes("\"\\u0024\"", dollar, 2);
	check_string_bytes("\"\\u00A0\"", nbsp, 3);
	check_string_bytes("\"\\u07ff\"", u07ff, 3);
	check_string_bytes("\"\\u0800\"", u0800, 4);
	check_string_bytes("\"\\uffff\"", uffff, 4);
	check_string_bytes("\"\\U00010000\"", u10000, 5);
	check_string_bytes("\"\\U0010FFFF\"", u10ffff, 5);

	/* A wide string holds the code point as one element, then the terminator (wchar_t is 4 bytes). */
	status = open_lexer(&unit, "L\"\\u00e9\"", FE_STD_C99, 0);
	if (status == 0) {
		token = take(&unit);
		CHECK_U64(token.element_size, 4);
		CHECK_U64(token.element_count, 2);
		CHECK_MEM(token.bytes, wide_e_acute, 8);
		CHECK_U64(fe_test_error_count(&unit), 0);
		fe_test_close(&unit);
	}

	/* A wide character constant is the code point. */
	status = open_lexer(&unit, "L'\\U0001F600'", FE_STD_C99, 0);
	if (status == 0) {
		token = take(&unit);
		CHECK_U64(token.kind, FE_T_CHAR_CONST);
		CHECK_U64(token.int_value, 0x1f600);
		CHECK_U64(unit.diag.warning_count, 0);
		fe_test_close(&unit);
	}

	/* A narrow constant of one multibyte character is a constant of two characters: C3 A9 and a warning. */
	status = open_lexer(&unit, "'\\u00e9'", FE_STD_C99, 0);
	if (status == 0) {
		token = take(&unit);
		CHECK_U64(token.kind, FE_T_CHAR_CONST);
		CHECK_U64(token.int_value, 0xc3a9);
		CHECK_U64(unit.diag.warning_count, 1);
		CHECK_U64(fe_test_error_count(&unit), 0);
		fe_test_close(&unit);
	}

	/* The converters report 1 for a good literal and 0 after an error, naming the forbidden value as it was written. */
	status = open_lexer(&unit, "", FE_STD_C99, 0);
	if (status == 0) {
		CHECK_I64(convert_literal(&unit, PP_TOKEN_STRING_LITERAL, "\"\\u00e9\"", &token), 1);
		CHECK_I64(convert_literal(&unit, PP_TOKEN_CHAR_CONSTANT, "'\\u00e9'", &token), 1);
		CHECK_U64(fe_test_error_count(&unit), 0);
		CHECK_I64(convert_literal(&unit, PP_TOKEN_STRING_LITERAL, "\"\\u0041\"", &token), 0);
		CHECK(fe_test_diag_contains(&unit, "universal character name \\u0041 is not allowed") != 0);
		CHECK_I64(convert_literal(&unit, PP_TOKEN_CHAR_CONSTANT, "'\\U0000D800'", &token), 0);
		CHECK(fe_test_diag_contains(&unit, "universal character name \\U0000D800 is not allowed") != 0);
		CHECK_I64(convert_literal(&unit, PP_TOKEN_STRING_LITERAL, "\"\\u12g4\"", &token), 0);
		CHECK(fe_test_diag_contains(&unit, "incomplete universal character name") != 0);
		CHECK_I64(convert_literal(&unit, PP_TOKEN_STRING_LITERAL, "\"\\u00\"", &token), 0);
		CHECK_U64(fe_test_error_count(&unit), 4);
		fe_test_close(&unit);
	}

	/* The constraint of 6.4.3 holds in literals: U+0041, a surrogate, a value past U+10FFFF and a name cut short. */
	count_diagnostics("char *s = \"\\u0041\";\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 1);
	count_diagnostics("char *s = \"\\uDFFF\";\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 1);
	count_diagnostics("char *s = \"\\U00110000\";\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 1);
	count_diagnostics("char *s = \"\\u00e\";\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 1);
	count_diagnostics("char *s = \"\\uE000\";\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 0);
	count_diagnostics("char *s = \"\\u009F\";\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 1);
	count_diagnostics("char *s = \"\\u007F\";\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 1);
	count_diagnostics("char *s = \"\\u0061\";\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 1);
	count_diagnostics("char *s = \"\\uD800\";\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 1);
	count_diagnostics("char *s = \"\\uD7FF\";\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 0);
	count_diagnostics("char *s = \"\\u00A0\";\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 0);
	count_diagnostics("char *s = \"\\u0040\\u0060\";\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 0);

	/* C90 has no universal character names: the escape is unknown and only warned about. */
	count_diagnostics("char *s = \"\\u0041\";\n", FE_STD_C89, 0, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 1);
}

/*
 * Checks which extensions of C90 are part of the language of C99 and C17.
 *
 * Values referenced: [C99] 6.4.4.1 (long long), 6.7.4 (inline), 6.2.5
 * (_Bool); _Static_assert and anonymous members are C11 features, so C99
 * still calls them extensions and C17 does not.
 */
static void
test_c99_extension_table(void)
{
	struct fe_test_unit unit;
	unsigned long errors;
	unsigned long warnings;
	int status;

	/* In C99 long long, _Bool and inline are the language, even with -pedantic. */
	count_diagnostics("long long x; _Bool b; inline int f(void);\n", FE_STD_C99, FE_TEST_PEDANTIC, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 0);

	/* _Static_assert is an extension of C99, named against ISO C99. */
	status = open_unit(&unit, "_Static_assert(1, \"\");\n", FE_TEST_PEDANTIC | FE_TEST_NO_CODEGEN, FE_STD_C99);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(unit.diag.warning_count, 1);
		CHECK(fe_test_diag_contains(&unit, "ISO C99 does not support") != 0);
		fe_test_close(&unit);
	}

	/* An anonymous union member too. */
	count_diagnostics("struct { union { int a; }; } s;\n", FE_STD_C99, FE_TEST_PEDANTIC, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 1);

	/* C17 has both. */
	count_diagnostics("_Static_assert(1, \"\");\nstruct { union { int a; }; } s;\n", FE_STD_C17, FE_TEST_PEDANTIC, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 0);

	/* An empty translation unit stays an extension in C99. */
	count_diagnostics("", FE_STD_C99, FE_TEST_PEDANTIC, &errors, &warnings);
	CHECK_U64(warnings, 1);

	/* C90 still warns about long long, naming ISO C90. */
	status = open_unit(&unit, "long long x;\n", FE_TEST_PEDANTIC | FE_TEST_NO_CODEGEN, FE_STD_C89);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(unit.diag.warning_count, 1);
		CHECK(fe_test_diag_contains(&unit, "ISO C90 does not support") != 0);
		fe_test_close(&unit);
	}

	/* -pedantic-errors turns the C99 diagnostic into an error, and without -pedantic nothing is said. */
	status = open_unit(&unit, "_Static_assert(1, \"\");\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	if (status == 0) {
		unit.options.pedantic_errors = 1;
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 1);
		CHECK_U64(unit.diag.warning_count, 0);
		fe_test_close(&unit);
	}

	count_diagnostics("_Static_assert(1, \"\");\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 0);
}

/*
 * Checks that a declaration without a type specifier is an error in C99 and not in C90.
 *
 * Values referenced: [C99] 6.7.2 paragraph 2 (at least one type specifier
 * shall be given), 6.9.1 paragraph 6 (every parameter of an old-style
 * definition shall be declared).
 */
static void
test_c99_implicit_int_error(void)
{
	unsigned long errors;
	unsigned long warnings;

	/* An object with no type specifier. */
	count_diagnostics("static x;\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 1);
	count_diagnostics("static x;\n", FE_STD_C89, 0, &errors, &warnings);
	CHECK_U64(errors, 0);

	/* A function with no result type. */
	count_diagnostics("f() { return 0; }\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 1);
	count_diagnostics("f() { return 0; }\n", FE_STD_C89, 0, &errors, &warnings);
	CHECK_U64(errors, 0);

	/* A parameter of an identifier list that no declaration describes. */
	count_diagnostics("int g(a) { return a; }\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 1);
	count_diagnostics("int g(a) { return a; }\n", FE_STD_C89, 0, &errors, &warnings);
	CHECK_U64(errors, 0);

	/* A parameter that is declared is fine. */
	count_diagnostics("int h(a) int a; { return a; }\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 0);
}

/*
 * Checks that calling a function with no declaration is an error in C99 and a warning of -Wall in C90.
 *
 * Values referenced: [C99] 6.5.1 paragraph 2 (an identifier shall be
 * declared), Foreword (the implicit function declaration of C90 is removed).
 */
static void
test_c99_implicit_function_error(void)
{
	unsigned long errors;
	unsigned long warnings;

	/* C99 gives an error without -Wall, once for one name. */
	count_diagnostics("int f(void) { return g(); }\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 1);
	CHECK_U64(warnings, 0);
	count_diagnostics("int f(void) { return g() + g(); }\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 1);

	/* C90 accepts the call, and -Wall warns about it. */
	count_diagnostics("int f(void) { return g(); }\n", FE_STD_C89, 0, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 0);
	count_diagnostics("int f(void) { return g(); }\n", FE_STD_C89, FE_TEST_WALL, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 1);

	/* A declared function is fine. */
	count_diagnostics("int g(void); int f(void) { return g(); }\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 0);
}

/*
 * Checks that the front end translates C99 and C17.
 */
static void
test_c99_translate_gate(void)
{
	struct fe_test_unit unit;
	uint32_t index;
	int status;

	/* A C99 unit becomes IR: main is defined with a body. */
	status = open_unit(&unit, "int main(void) { return 0; }\n", 0, FE_STD_C99);
	if (status == 0) {
		status = fe_test_compile(&unit);
		CHECK_I64(status, 0);
		CHECK_U64(fe_test_error_count(&unit), 0);
		index = ir_symbol_find(&unit.module, "main");
		CHECK(index != IR_NONE);
		if (index != IR_NONE) {
			CHECK_I64(ir_symbol_at(&unit.module, index)->defined, 1);
			CHECK(ir_symbol_at(&unit.module, index)->func != NULL);
		}

		fe_test_close(&unit);
	}

	/* A C17 unit is translated as well. */
	status = open_unit(&unit, "int main(void) { return 0; }\n", 0, FE_STD_C17);
	if (status == 0) {
		status = fe_test_compile(&unit);
		CHECK_I64(status, 0);
		CHECK_U64(fe_test_error_count(&unit), 0);
		CHECK(fe_test_diag_contains(&unit, "can be translated") == 0);
		fe_test_close(&unit);
	}
}

/*
 * Checks the qualifier rules of C99 and the array declarators that need no variable length arrays.
 *
 * Values referenced: [C99] 6.7.3 paragraph 4 (the same qualifier more than
 * once in one list is the same as once), paragraph 2 (restrict only on a
 * pointer to an object or incomplete type), 6.7.5.2 (array declarators).
 */
static void
test_c99_qualifiers(void)
{
	static const char *const forms[] = {
		"void f(int a[static 3]); int next; int g(void) { return next; }\n",
		"void f(int a[*]); int next; int g(void) { return next; }\n",
		"void f(int a[const 3]); int next; int g(void) { return next; }\n",
		"void f(int a[restrict]); int next; int g(void) { return next; }\n",
		"void f(int a[3][static 3]); int next; int g(void) { return next; }\n"
	};
	static const unsigned long form_errors[] = { 0, 0, 0, 0, 1 };
	struct fe_test_unit unit;
	unsigned long errors;
	unsigned long warnings;
	size_t index;
	int status;

	/* A repeated qualifier is an error in C90 and not in C99. */
	count_diagnostics("const const int x = 1;\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 0);
	count_diagnostics("const const int x = 1;\n", FE_STD_C89, 0, &errors, &warnings);
	CHECK_U64(errors, 1);

	/* restrict belongs to a pointer. */
	count_diagnostics("int restrict r;\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 1);
	count_diagnostics("restrict int *p;\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 1);
	count_diagnostics("int *restrict p;\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 0);
	count_diagnostics("void *restrict p;\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 0);
	count_diagnostics("typedef int *IP; IP restrict q;\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 0);
	count_diagnostics("void (*restrict fp)(void);\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 1);

	/* Arrays of a constant length and of no length read as in C90. */
	status = open_unit(&unit, "int a[4]; int b[] = { 1, 2 }; int c[2][3];\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		CHECK_STR(fe_test_type_of(&unit, "a"), "array[4] of int");
		CHECK_STR(fe_test_type_of(&unit, "b"), "array[2] of int");
		CHECK_STR(fe_test_type_of(&unit, "c"), "array[2] of array[3] of int");
		fe_test_close(&unit);
	}

	/* A length that is an enumeration constant or a sizeof is constant. */
	count_diagnostics("enum { N = 3 }; int a[N]; int b[sizeof(int)];\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 0);

	/* A length known only at run time is a variable length array. */
	status = open_unit(&unit, "void f(int n) { int v[n]; }\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		fe_test_close(&unit);
	}

	/* The forms with a qualifier, static or * in the brackets of a parameter are read, and the declarations after them too. */
	for (index = 0; index < sizeof(forms) / sizeof(forms[0]); index++) {
		status = open_unit(&unit, forms[index], FE_TEST_NO_CODEGEN, FE_STD_C99);
		if (status == 0) {
			fe_test_parse(&unit);
			CHECK_U64(fe_test_error_count(&unit), form_errors[index]);
			CHECK_STR(fe_test_type_of(&unit, "next"), "int");
			CHECK(fe_test_function_body(&unit, "g") != NULL);
			fe_test_close(&unit);
		}
	}

	/* A missing bracket and a division by zero are one error each, with the rest of the unit read. */
	count_diagnostics("int a[3;\nint b;\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 1);
	count_diagnostics("int a[1 / 0];\nint b;\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 1);

	/* The syntax-only mode reads every form without evaluating the length. */
	status = open_unit(&unit, "int a[4]; int b[]; int c[2][3]; extern int d[N];\n", FE_TEST_SYNTAX_ONLY, FE_STD_C99);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		fe_test_close(&unit);
	}

	status = open_unit(&unit, "int a[;\n", FE_TEST_SYNTAX_ONLY, FE_STD_C99);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK(fe_test_error_count(&unit) >= 1);
		fe_test_close(&unit);
	}

	/* A negative length is an error; a zero length is accepted unless -pedantic-errors is given. */
	count_diagnostics("int z[-1];\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 1);
	count_diagnostics("int z[0];\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 0);
}

/*
 * Checks that declarations and statements mix in a block.
 *
 * Values referenced: [C99] 6.8.2 (a block item is a declaration or a
 * statement).
 */
static void
test_c99_block_items(void)
{
	struct fe_test_unit unit;
	const struct fe_stmt *body;
	unsigned long errors;
	unsigned long warnings;
	int status;

	/* A declaration after a statement is read, and the block has four items. */
	status = open_unit(&unit, "int f(void) { int a = 1; a++; int b = a; return b; }\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		body = fe_test_function_body(&unit, "f");
		CHECK(body != NULL);
		if (body != NULL) {
			CHECK_U64(body->item_count, 4);
			CHECK_U64(body->items[0]->kind, FE_S_DECL);
			CHECK_U64(body->items[1]->kind, FE_S_EXPR);
			CHECK_U64(body->items[2]->kind, FE_S_DECL);
			CHECK_U64(body->items[3]->kind, FE_S_RETURN);
		}

		fe_test_close(&unit);
	}

	/* C90 still refuses it. */
	count_diagnostics("int f(void) { int a = 1; a++; int b = a; return b; }\n", FE_STD_C89, 0, &errors, &warnings);
	CHECK_U64(errors, 1);

	/* The statement of a label cannot be a declaration where only one statement fits. */
	count_diagnostics("int f(int a) { if (a) L: int x = 0; return a; }\n", FE_STD_C99, 0, &errors, &warnings);
	CHECK(errors >= 1);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_c99_keywords();
	test_c99_integer_constant_types();
	test_c99_unrepresentable_decimal();
	test_c99_hex_float_constants();
	test_c99_hex_float_errors();
	test_c99_ucn_identifiers();
	test_c99_ucn_identifier_errors();
	test_c99_ucn_literals();
	test_c99_extension_table();
	test_c99_implicit_int_error();
	test_c99_implicit_function_error();
	test_c99_translate_gate();
	test_c99_qualifiers();
	test_c99_block_items();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_c99");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
