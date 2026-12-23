/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the parser's tokens.
 *
 * The expected values come from C90 6.1 (the lexical rules) and from
 * hand calculation of the IEEE 754 and x87 encodings; no compiler's output
 * is used as an answer.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"
#include "tests/unit/fe_testlib.h"

/*
 * One keyword and the spelling that must give it.
 */
struct keyword_case {
	const char *text;
	enum fe_keyword keyword;
};

/*
 * Every keyword of C90 6.1.1 with its spelling.  Constant for the life of
 * the program; the order is the order of the standard's list.
 */
static const struct keyword_case c90_keywords[] = {
	{ "auto", FE_KW_AUTO }, { "break", FE_KW_BREAK }, { "case", FE_KW_CASE },
	{ "char", FE_KW_CHAR }, { "const", FE_KW_CONST }, { "continue", FE_KW_CONTINUE },
	{ "default", FE_KW_DEFAULT }, { "do", FE_KW_DO }, { "double", FE_KW_DOUBLE },
	{ "else", FE_KW_ELSE }, { "enum", FE_KW_ENUM }, { "extern", FE_KW_EXTERN },
	{ "float", FE_KW_FLOAT }, { "for", FE_KW_FOR }, { "goto", FE_KW_GOTO },
	{ "if", FE_KW_IF }, { "int", FE_KW_INT }, { "long", FE_KW_LONG },
	{ "register", FE_KW_REGISTER }, { "return", FE_KW_RETURN }, { "short", FE_KW_SHORT },
	{ "signed", FE_KW_SIGNED }, { "sizeof", FE_KW_SIZEOF }, { "static", FE_KW_STATIC },
	{ "struct", FE_KW_STRUCT }, { "switch", FE_KW_SWITCH }, { "typedef", FE_KW_TYPEDEF },
	{ "union", FE_KW_UNION }, { "unsigned", FE_KW_UNSIGNED }, { "void", FE_KW_VOID },
	{ "volatile", FE_KW_VOLATILE }, { "while", FE_KW_WHILE }
};

/*
 * The punctuators of C90 6.1.5 and 6.1.6 in the order the test source
 * writes them.  Constant for the life of the program.
 */
static const enum fe_punct punct_expected[] = {
	FE_P_LBRACKET, FE_P_RBRACKET, FE_P_LPAREN, FE_P_RPAREN, FE_P_LBRACE, FE_P_RBRACE,
	FE_P_DOT, FE_P_ARROW, FE_P_INC, FE_P_DEC, FE_P_AMP, FE_P_STAR, FE_P_PLUS,
	FE_P_MINUS, FE_P_TILDE, FE_P_BANG, FE_P_SLASH, FE_P_PERCENT, FE_P_SHL, FE_P_SHR,
	FE_P_LT, FE_P_GT, FE_P_LE, FE_P_GE, FE_P_EQ, FE_P_NE, FE_P_CARET, FE_P_PIPE,
	FE_P_ANDAND, FE_P_OROR, FE_P_QUESTION, FE_P_COLON, FE_P_ASSIGN,
	FE_P_MUL_ASSIGN, FE_P_DIV_ASSIGN, FE_P_MOD_ASSIGN, FE_P_ADD_ASSIGN,
	FE_P_SUB_ASSIGN, FE_P_SHL_ASSIGN, FE_P_SHR_ASSIGN, FE_P_AND_ASSIGN,
	FE_P_XOR_ASSIGN, FE_P_OR_ASSIGN, FE_P_COMMA, FE_P_SEMICOLON, FE_P_ELLIPSIS
};

/*
 * Opens source on target for reading tokens, and checks that it opened.
 */
static void
open_source(
	struct fe_test_unit *unit,
	const char *target,
	const char *source)
{
	int status;

	/* Opens the preprocessor and the lexer over the text. */
	status = fe_test_lexer_open(unit, target, source);
	CHECK_I64(status, 0);
}

/*
 * Starts the lexer again after the test changed the unit's options.
 */
static void
restart_lexer(
	struct fe_test_unit *unit)
{
	/* The keyword table depends on the options, so it is built again. */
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
 * Checks that the next token is the end of the input.
 */
static void
expect_eof(
	struct fe_test_unit *unit)
{
	struct fe_token token;

	/* Takes the next token and looks at its kind. */
	token = take(unit);
	CHECK_U64(token.kind, FE_T_EOF);
}

/*
 * Tells the source of a failed case, so a failure line can be traced.
 */
static void
show_case(
	unsigned long failures_before,
	const char *target,
	const char *source)
{
	/* Names the case only when a check failed in it. */
	if (check_failures != failures_before)
		printf("  in case: %s: %s\n", target, source);
}

/*
 * Checks that source is one integer constant with the value and type.
 */
static void
check_int(
	const char *target,
	const char *source,
	uint64_t value,
	enum fe_int_const_type type)
{
	struct fe_test_unit unit;
	struct fe_token token;
	unsigned long before;

	before = check_failures;
	open_source(&unit, target, source);
	token = take(&unit);

	/* The token is one integer constant with the expected value and type. */
	CHECK_U64(token.kind, FE_T_INT_CONST);
	CHECK_U64(token.int_value, value);
	CHECK_U64(token.int_type, type);
	CHECK_U64(fe_test_error_count(&unit), 0);
	expect_eof(&unit);

	show_case(before, target, source);
	fe_test_close(&unit);
}

/*
 * Checks that source gives one error and an int constant of value 0.
 */
static void
check_bad_number(
	const char *source)
{
	struct fe_test_unit unit;
	struct fe_token token;
	unsigned long before;

	before = check_failures;
	open_source(&unit, "x86_64", source);
	token = take(&unit);

	/* A diagnosed number stays an int constant of value 0. */
	CHECK_U64(token.kind, FE_T_INT_CONST);
	CHECK_U64(token.int_value, 0);
	CHECK_U64(token.int_type, FE_ICT_INT);
	CHECK_U64(fe_test_error_count(&unit), 1);
	expect_eof(&unit);

	show_case(before, "x86_64", source);
	fe_test_close(&unit);
}

/*
 * Checks that source is one floating constant of type whose value encodes to the bytes.
 */
static void
check_float(
	const char *target,
	const char *source,
	enum fe_float_const_type type,
	const unsigned char *expected,
	size_t size)
{
	struct fe_test_unit unit;
	struct fe_token token;
	enum zc_fp_format format;
	unsigned char bytes[16];
	unsigned long before;
	size_t index;

	before = check_failures;
	open_source(&unit, target, source);
	token = take(&unit);

	/* The token is one floating constant of the expected type. */
	CHECK_U64(token.kind, FE_T_FLOAT_CONST);
	CHECK_U64(token.float_type, type);
	CHECK_U64(fe_test_error_count(&unit), 0);

	/* The suffix gives the format the value was rounded to. */
	format = ZC_FP_BINARY64;
	if (type == FE_FCT_FLOAT)
		format = ZC_FP_BINARY32;
	else if (type == FE_FCT_LONG_DOUBLE)
		format = unit.target->long_double_format;

	/* The object bytes are the expected ones, and the rest of the 16 bytes is zero. */
	zc_fp_encode(&token.float_value, format, bytes);
	CHECK_MEM(bytes, expected, size);
	for (index = size; index < 16; index++)
		CHECK_U64(bytes[index], 0);

	expect_eof(&unit);
	show_case(before, target, source);
	fe_test_close(&unit);
}

/*
 * Checks that source is a double constant with the 64 bits.
 */
static void
check_double(
	const char *source,
	uint64_t bits)
{
	unsigned char expected[8];
	unsigned index;

	/* Lays the bits out little endian. */
	for (index = 0; index < 8; index++)
		expected[index] = (unsigned char)((bits >> (8 * index)) & 0xff);

	check_float("x86_64", source, FE_FCT_DOUBLE, expected, 8);
}

/*
 * Checks that source is a float constant with the 32 bits.
 */
static void
check_single(
	const char *source,
	uint32_t bits)
{
	unsigned char expected[4];
	unsigned index;

	/* Lays the bits out little endian. */
	for (index = 0; index < 4; index++)
		expected[index] = (unsigned char)((bits >> (8 * index)) & 0xff);

	check_float("x86_64", source, FE_FCT_FLOAT, expected, 4);
}

/*
 * Checks that source gives one error and an int constant of value 0 for a bad floating constant.
 */
static void
check_bad_float(
	const char *source)
{
	/* A bad floating constant is diagnosed the same way as a bad integer one. */
	check_bad_number(source);
}

/*
 * Checks that source is one character constant with the value, without errors.
 */
static void
check_char(
	const char *target,
	const char *source,
	int64_t value,
	int wide)
{
	struct fe_test_unit unit;
	struct fe_token token;
	unsigned long before;

	before = check_failures;
	open_source(&unit, target, source);
	token = take(&unit);

	/* The token is one character constant with the value as an int, sign-extended. */
	CHECK_U64(token.kind, FE_T_CHAR_CONST);
	CHECK_I64((int64_t)token.int_value, value);
	CHECK_U64(token.int_type, FE_ICT_INT);
	CHECK_U64(token.wide, wide);
	CHECK_U64(fe_test_error_count(&unit), 0);
	CHECK_U64(unit.diag.warning_count, 0);
	expect_eof(&unit);

	show_case(before, target, source);
	fe_test_close(&unit);
}

/*
 * Checks that source is a character constant with the value, the number of warnings and no error.
 */
static void
check_char_warning(
	const char *source,
	int64_t value,
	const char *message,
	unsigned long warnings)
{
	struct fe_test_unit unit;
	struct fe_token token;
	unsigned long before;

	before = check_failures;
	open_source(&unit, "x86_64", source);

	token = take(&unit);

	CHECK_U64(token.kind, FE_T_CHAR_CONST);
	CHECK_I64((int64_t)token.int_value, value);
	CHECK_U64(fe_test_error_count(&unit), 0);
	CHECK_U64(unit.diag.warning_count, warnings);
	CHECK_I64(fe_test_diag_contains(&unit, message), 1);
	expect_eof(&unit);

	show_case(before, "x86_64", source);
	fe_test_close(&unit);
}

/*
 * Checks that source gives one error and a character constant of value 0.
 */
static void
check_bad_char(
	const char *source)
{
	struct fe_test_unit unit;
	struct fe_token token;
	unsigned long before;

	before = check_failures;
	open_source(&unit, "x86_64", source);
	token = take(&unit);

	/* A diagnosed constant keeps the value 0. */
	CHECK_U64(token.kind, FE_T_CHAR_CONST);
	CHECK_U64(token.int_value, 0);
	CHECK_U64(fe_test_error_count(&unit), 1);
	expect_eof(&unit);

	show_case(before, "x86_64", source);
	fe_test_close(&unit);
}

/*
 * Checks that an unclosed literal is diagnosed as one by the lexer and by the
 * preprocessor, and not as a bad escape.
 */
static void
check_open_literal(
	const char *source)
{
	struct fe_test_unit unit;
	unsigned long before;

	before = check_failures;
	open_source(&unit, "x86_64", source);
	take(&unit);

	/* The preprocessor's error and the lexer's, which names the literal. */
	CHECK_U64(fe_test_error_count(&unit), 2);
	CHECK_I64(fe_test_diag_contains(&unit, "unterminated literal"), 1);
	CHECK_I64(fe_test_diag_contains(&unit, "escape"), 0);
	expect_eof(&unit);

	show_case(before, "x86_64", source);
	fe_test_close(&unit);
}

static void check_string_on(const char *target, const char *source, const unsigned char *expected, size_t element_count, unsigned element_size, int wide);

/*
 * Checks that source is one string with the element bytes, count and element size.
 */
static void
check_string(
	const char *source,
	const unsigned char *expected,
	size_t element_count,
	unsigned element_size,
	int wide)
{
	/* The string is read for x86_64. */
	check_string_on("x86_64", source, expected, element_count, element_size, wide);
}

/*
 * Checks that source is one string of the target with the element bytes, count and element size.
 */
static void
check_string_on(
	const char *target,
	const char *source,
	const unsigned char *expected,
	size_t element_count,
	unsigned element_size,
	int wide)
{
	struct fe_test_unit unit;
	struct fe_token token;
	unsigned long before;

	before = check_failures;
	open_source(&unit, target, source);
	token = take(&unit);

	/* The token is one string whose elements end with a zero. */
	CHECK_U64(token.kind, FE_T_STRING);
	CHECK_U64(token.element_count, element_count);
	CHECK_U64(token.element_size, element_size);
	CHECK_U64(token.wide, wide);
	CHECK_U64(fe_test_error_count(&unit), 0);
	if (token.bytes != NULL)
		CHECK_MEM(token.bytes, expected, element_count * element_size);
	else
		CHECK(token.bytes != NULL);

	expect_eof(&unit);
	show_case(before, "x86_64", source);
	fe_test_close(&unit);
}

/*
 * Checks that plain inline is a keyword in a system header and a name in a user file under -pedantic.
 */
static void
check_inline_in_system_header(void)
{
	struct fe_test_unit unit;
	struct fe_token token;
	const char **directory;
	const char *temporary;
	char name[64];
	char source[160];
	char *path;
	int error;

	/* Writes a header with plain inline and a reserved spelling into the temporary directory. */
	temporary = getenv("TMPDIR");
	if (temporary == NULL || temporary[0] == '\0')
		temporary = "/tmp";

	sprintf(name, "zcc-fe-tok-%lu.h", (unsigned long)getpid());
	path = zc_path_join(temporary, name);
	error = zc_file_write(path, "inline __inline\n", 16, 0644);
	CHECK_U64(error, 0);

	/* Includes it as a system header, after the plain inline of the user's own text. */
	sprintf(source, "inline\n#include <%s>\ninline\n", name);
	open_source(&unit, "x86_64", source);
	directory = zc_vec_push(&unit.pp_options.system_dirs);
	*directory = temporary;
	unit.options.pedantic = 1;
	restart_lexer(&unit);

	/* The user's inline is a name; the header's is a keyword; the user's after the header is a name again. */
	token = take(&unit);
	CHECK_U64(token.kind, FE_T_IDENT);
	CHECK_U64(token.from_system_header, 0);
	token = take(&unit);
	CHECK_U64(token.kind, FE_T_KEYWORD);
	CHECK_U64(token.keyword, FE_KW_INLINE);
	CHECK_U64(token.from_system_header, 1);
	token = take(&unit);
	CHECK_U64(token.keyword, FE_KW_INLINE);
	CHECK_U64(token.from_system_header, 1);
	token = take(&unit);
	CHECK_U64(token.kind, FE_T_IDENT);
	CHECK_U64(token.from_system_header, 0);
	expect_eof(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);
	fe_test_close(&unit);

	/* Removes the header this test made. */
	error = remove(path);
	CHECK_U64(error, 0);
	free(path);
}

/*
 * Checks the keywords of C90, the extensions and the later standards' keywords.
 */
static void
test_tok_keywords(void)
{
	struct fe_test_unit unit;
	struct fe_token token;
	unsigned count;
	unsigned index;
	const char *text;

	/* Every C90 keyword is a keyword token with its own value. */
	count = (unsigned)(sizeof(c90_keywords) / sizeof(c90_keywords[0]));
	for (index = 0; index < count; index++) {
		open_source(&unit, "x86_64", c90_keywords[index].text);
		token = take(&unit);
		CHECK_U64(token.kind, FE_T_KEYWORD);
		CHECK_U64(token.keyword, c90_keywords[index].keyword);
		CHECK_U64(token.length, strlen(c90_keywords[index].text));
		expect_eof(&unit);
		fe_test_close(&unit);
	}

	/* The extensions and the identifiers that look like keywords. */
	text = "int while __restrict inline __inline__ _Static_assert __attribute__ __extension__ "
	    "__signed __const__ __volatile__ __builtin_va_list __builtin_va_start __builtin_va_arg "
	    "__builtin_va_end __builtin_va_copy __builtin_offsetof _Bool "
	    "__builtin_bswap32 restrict whilex _Complex _Alignas Int";
	open_source(&unit, "x86_64", text);
	token = take(&unit);
	CHECK_U64(token.keyword, FE_KW_INT);
	token = take(&unit);
	CHECK_U64(token.keyword, FE_KW_WHILE);
	token = take(&unit);
	CHECK_U64(token.keyword, FE_KW_RESTRICT);
	token = take(&unit);
	CHECK_U64(token.keyword, FE_KW_INLINE);
	token = take(&unit);
	CHECK_U64(token.keyword, FE_KW_INLINE);
	token = take(&unit);
	CHECK_U64(token.keyword, FE_KW_STATIC_ASSERT);
	token = take(&unit);
	CHECK_U64(token.keyword, FE_KW_ATTRIBUTE);
	token = take(&unit);
	CHECK_U64(token.keyword, FE_KW_EXTENSION);
	token = take(&unit);
	CHECK_U64(token.keyword, FE_KW_SIGNED_ALT);
	token = take(&unit);
	CHECK_U64(token.keyword, FE_KW_CONST_ALT);
	token = take(&unit);
	CHECK_U64(token.keyword, FE_KW_VOLATILE_ALT);
	token = take(&unit);
	CHECK_U64(token.keyword, FE_KW_VA_LIST);
	token = take(&unit);
	CHECK_U64(token.keyword, FE_KW_VA_START);
	token = take(&unit);
	CHECK_U64(token.keyword, FE_KW_VA_ARG);
	token = take(&unit);
	CHECK_U64(token.keyword, FE_KW_VA_END);
	token = take(&unit);
	CHECK_U64(token.keyword, FE_KW_VA_COPY);
	token = take(&unit);
	CHECK_U64(token.keyword, FE_KW_OFFSETOF);
	token = take(&unit);
	CHECK_U64(token.keyword, FE_KW_BOOL);

	/* A function-like builtin, plain restrict in C89, a longer name, and the later keywords are names in C89. */
	token = take(&unit);
	CHECK_U64(token.kind, FE_T_IDENT);
	CHECK_STR(token.spelling, "__builtin_bswap32");
	token = take(&unit);
	CHECK_U64(token.kind, FE_T_IDENT);
	token = take(&unit);
	CHECK_U64(token.kind, FE_T_IDENT);
	token = take(&unit);
	CHECK_U64(token.kind, FE_T_IDENT);
	token = take(&unit);
	CHECK_U64(token.kind, FE_T_IDENT);
	token = take(&unit);
	CHECK_U64(token.kind, FE_T_IDENT);
	expect_eof(&unit);
	fe_test_close(&unit);

	/* With -pedantic, plain inline is a name, and the reserved spellings stay keywords. */
	open_source(&unit, "x86_64", "inline __inline __inline__");
	unit.options.pedantic = 1;
	restart_lexer(&unit);
	token = take(&unit);
	CHECK_U64(token.kind, FE_T_IDENT);
	token = take(&unit);
	CHECK_U64(token.keyword, FE_KW_INLINE);
	token = take(&unit);
	CHECK_U64(token.keyword, FE_KW_INLINE);
	expect_eof(&unit);
	fe_test_close(&unit);

	/* -pedantic-errors hides plain inline too. */
	open_source(&unit, "x86_64", "inline");
	unit.options.pedantic_errors = 1;
	restart_lexer(&unit);
	token = take(&unit);
	CHECK_U64(token.kind, FE_T_IDENT);
	fe_test_close(&unit);

	/* _Bool is a name when the extension is off. */
	open_source(&unit, "x86_64", "_Bool");
	unit.options.allow_bool = 0;
	restart_lexer(&unit);
	token = take(&unit);
	CHECK_U64(token.kind, FE_T_IDENT);
	fe_test_close(&unit);

	/* C99 adds restrict, inline, _Bool and _Complex, even with -pedantic. */
	open_source(&unit, "x86_64", "restrict inline _Bool _Complex _Alignas");
	unit.options.standard = FE_STD_C99;
	unit.options.pedantic = 1;
	unit.options.allow_bool = 0;
	restart_lexer(&unit);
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

	/* C17 adds the C11 keywords. */
	open_source(&unit, "x86_64", "_Alignas _Alignof _Atomic _Generic _Noreturn _Thread_local");
	unit.options.standard = FE_STD_C17;
	restart_lexer(&unit);
	token = take(&unit);
	CHECK_U64(token.keyword, FE_KW_ALIGNAS);
	token = take(&unit);
	CHECK_U64(token.keyword, FE_KW_ALIGNOF);
	token = take(&unit);
	CHECK_U64(token.keyword, FE_KW_ATOMIC);
	token = take(&unit);
	CHECK_U64(token.keyword, FE_KW_GENERIC);
	token = take(&unit);
	CHECK_U64(token.keyword, FE_KW_NORETURN);
	token = take(&unit);
	CHECK_U64(token.keyword, FE_KW_THREAD_LOCAL);
	expect_eof(&unit);
	fe_test_close(&unit);

	/* Plain inline under -pedantic depends on where the token was spelled. */
	check_inline_in_system_header();
}

/*
 * Checks the types of decimal integer constants (C90 6.1.3.2).
 */
static void
test_tok_int_decimal(void)
{
	/* The first type of int, long, unsigned long that holds the value. */
	check_int("x86_64", "2147483647", 0x7fffffffU, FE_ICT_INT);
	check_int("x86_64", "2147483648", 0x80000000U, FE_ICT_LONG);
	check_int("x86_64", "9223372036854775807", 0x7fffffffffffffffUL, FE_ICT_LONG);
	check_int("x86_64", "9223372036854775808", 0x8000000000000000UL, FE_ICT_ULONG);
	check_int("x86_64", "18446744073709551615", 0xffffffffffffffffUL, FE_ICT_ULONG);
	check_int("x86_64", "0", 0, FE_ICT_INT);
	check_int("x86_64", "1", 1, FE_ICT_INT);
	check_int("x86_64", "4294967295", 0xffffffffU, FE_ICT_LONG);

	/* The same lists on the other targets, whose int and long have the same sizes. */
	check_int("arm64", "2147483648", 0x80000000U, FE_ICT_LONG);
	check_int("riscv64", "9223372036854775808", 0x8000000000000000UL, FE_ICT_ULONG);

	/* A value past 64 bits is an error. */
	check_bad_number("18446744073709551616");
	check_bad_number("99999999999999999999999");
}

/*
 * Checks the types of hexadecimal and octal integer constants.
 */
static void
test_tok_int_hex_octal(void)
{
	struct fe_test_unit unit;
	struct fe_token token;

	/* The list int, unsigned int, long, unsigned long for hexadecimal and octal constants. */
	check_int("x86_64", "0x7fffffff", 0x7fffffffU, FE_ICT_INT);
	check_int("x86_64", "0x80000000", 0x80000000U, FE_ICT_UINT);
	check_int("x86_64", "0xffffffff", 0xffffffffU, FE_ICT_UINT);
	check_int("x86_64", "0x100000000", 0x100000000UL, FE_ICT_LONG);
	check_int("x86_64", "0x7fffffffffffffff", 0x7fffffffffffffffUL, FE_ICT_LONG);
	check_int("x86_64", "0x8000000000000000", 0x8000000000000000UL, FE_ICT_ULONG);
	check_int("x86_64", "0XFFFFFFFFFFFFFFFF", 0xffffffffffffffffUL, FE_ICT_ULONG);
	check_int("x86_64", "0xAbCdEf", 0xabcdefU, FE_ICT_INT);
	check_int("x86_64", "017", 15, FE_ICT_INT);
	check_int("x86_64", "0777", 511, FE_ICT_INT);
	check_int("x86_64", "020000000000", 0x80000000U, FE_ICT_UINT);
	check_int("x86_64", "01777777777777777777777", 0xffffffffffffffffUL, FE_ICT_ULONG);
	check_int("arm64", "0x80000000", 0x80000000U, FE_ICT_UINT);

	/* An 8 or 9 in an octal constant is diagnosed as that, not as a value too large. */
	open_source(&unit, "x86_64", "0178");
	token = take(&unit);
	CHECK_U64(token.int_value, 0);
	CHECK_U64(fe_test_error_count(&unit), 1);
	CHECK_I64(fe_test_diag_contains(&unit, "invalid digit '8' in octal constant"), 1);
	fe_test_close(&unit);

	/* Malformed numbers and values past 64 bits. */
	check_bad_number("08");
	check_bad_number("019");
	check_bad_number("0x");
	check_bad_number("0xg");
	check_bad_number("0x10000000000000000");
	check_bad_number("02000000000000000000000");
	check_bad_number("1x");
	check_bad_number("123abc");
}

/*
 * Checks the suffixes of integer constants.
 */
static void
test_tok_int_suffix(void)
{
	/* u and l in either order and case; u alone starts the list at unsigned int. */
	check_int("x86_64", "1u", 1, FE_ICT_UINT);
	check_int("x86_64", "1U", 1, FE_ICT_UINT);
	check_int("x86_64", "4294967295u", 0xffffffffU, FE_ICT_UINT);
	check_int("x86_64", "4294967296u", 0x100000000UL, FE_ICT_ULONG);
	check_int("x86_64", "1l", 1, FE_ICT_LONG);
	check_int("x86_64", "1L", 1, FE_ICT_LONG);
	check_int("x86_64", "9223372036854775808l", 0x8000000000000000UL, FE_ICT_ULONG);
	check_int("x86_64", "1ul", 1, FE_ICT_ULONG);
	check_int("x86_64", "1lu", 1, FE_ICT_ULONG);
	check_int("x86_64", "1UL", 1, FE_ICT_ULONG);
	check_int("x86_64", "1Lu", 1, FE_ICT_ULONG);
	check_int("x86_64", "0x7fffffffl", 0x7fffffffU, FE_ICT_LONG);

	/* The long long extension: ll, LL with the same case twice. */
	check_int("x86_64", "1ll", 1, FE_ICT_LLONG);
	check_int("x86_64", "1LL", 1, FE_ICT_LLONG);
	check_int("x86_64", "1ull", 1, FE_ICT_ULLONG);
	check_int("x86_64", "1LLU", 1, FE_ICT_ULLONG);
	check_int("x86_64", "1llu", 1, FE_ICT_ULLONG);
	check_int("x86_64", "9223372036854775808ll", 0x8000000000000000UL, FE_ICT_ULLONG);

	/* Forms the standard does not have. */
	check_bad_number("1lL");
	check_bad_number("1Ll");
	check_bad_number("1lul");
	check_bad_number("1uu");
	check_bad_number("1lll");
	check_bad_number("1ulul");
	check_bad_number("1f");
	check_bad_number("1.0u");
	check_bad_number("1ullu");
}

/*
 * Checks floating constants: values, types and errors (C90 6.1.3.1).
 */
static void
test_tok_float(void)
{
	static const unsigned char x87_one[10] = { 0, 0, 0, 0, 0, 0, 0, 0x80, 0xff, 0x3f };
	static const unsigned char binary128_one[16] = {
		0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0x3f
	};
	static const unsigned char x87_half[10] = { 0, 0, 0, 0, 0, 0, 0, 0x80, 0xfe, 0x3f };
	static const unsigned char x87_one_plus[10] = { 1, 0, 0, 0, 0, 0, 0, 0x80, 0xff, 0x3f };
	static const unsigned char binary128_one_plus[16] = {
		0, 0x10, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0x3f
	};
	struct fe_test_unit unit;
	struct fe_token token;

	/* Exact values of a double: 1.0, 0.5, and the forms with a missing part. */
	check_double("1.0", 0x3ff0000000000000UL);
	check_double("0.5", 0x3fe0000000000000UL);
	check_double(".5", 0x3fe0000000000000UL);
	check_double("1.", 0x3ff0000000000000UL);
	check_double("1e0", 0x3ff0000000000000UL);
	check_double("0.0", 0);
	check_double("0e5", 0);

	/* Values that need rounding to nearest, ties to even, worked by hand. */
	check_double("1e10", 0x4202a05f20000000UL);
	check_double("0.1", 0x3fb999999999999aUL);
	check_double("3.14159", 0x400921f9f01b866eUL);
	check_double("123456.789e-3", 0x405edd3c07ee0b0bUL);
	check_double("1e-5", 0x3ee4f8b588e368f1UL);
	check_double("1E+2", 0x4059000000000000UL);
	check_double("1.7976931348623157e308", 0x7fefffffffffffffUL);

	/* Below the range is zero or subnormal and not an error. */
	check_double("1e-400", 0);
	check_double("4.9e-324", 1);

	/* A float suffix rounds to binary32. */
	check_single("1.5f", 0x3fc00000U);
	check_single("1.5F", 0x3fc00000U);
	check_single("0.1f", 0x3dcccccdU);
	check_single("3.14159f", 0x40490fd0U);
	check_single("16777217.0f", 0x4b800000U);
	check_single("1e2f", 0x42c80000U);

	/* A value just above a binary32 tie rounds up; rounding through a double first would give the tie, then the even neighbour. */
	check_single("1.000000059604644775390625000001f", 0x3f800001U);

	/* 1 + 2^-63 is exact in the x87 format and rounds to 1.0 in a double; 1 + 2^-100 is exact in binary128. */
	check_float("x86_64", "1.000000000000000000108420217248550443400745280086994171142578125L", FE_FCT_LONG_DOUBLE, x87_one_plus, 10);
	check_float("arm64", "1.0000000000000000000000000000007888609052210118054117285652827862296732064351090230047702789306640625L", FE_FCT_LONG_DOUBLE, binary128_one_plus, 16);

	/* A long double on x86_64 is the x87 extended format; on the other targets binary128. */
	check_float("x86_64", "1.0L", FE_FCT_LONG_DOUBLE, x87_one, 10);
	check_float("x86_64", "0.5l", FE_FCT_LONG_DOUBLE, x87_half, 10);
	check_float("arm64", "1.0L", FE_FCT_LONG_DOUBLE, binary128_one, 16);
	check_float("riscv64", "1.0l", FE_FCT_LONG_DOUBLE, binary128_one, 16);

	/* A double value is a double on every target. */
	check_float("arm64", "1.0", FE_FCT_DOUBLE, (const unsigned char *)"\000\000\000\000\000\000\360\077", 8);

	/* A value past the range, and every malformed form, is an error. */
	check_bad_float("1e400");
	check_bad_float("1.8e308");
	check_bad_float("1e");
	check_bad_float("1e+");
	check_bad_float("1.2.3");
	check_bad_float("1.0ff");
	check_bad_float("1.0fl");
	check_bad_float("1.0_x");
	check_bad_float("0x1p3");
	check_bad_float("0x1.8p1");

	/* A float constant has the position and the spelling of its token. */
	open_source(&unit, "x86_64", "  \n  2.5f");
	token = take(&unit);
	CHECK_U64(token.kind, FE_T_FLOAT_CONST);
	CHECK_U64(token.loc.line, 2);
	CHECK_U64(token.loc.column, 3);
	CHECK_STR(token.spelling, "2.5f");
	CHECK_U64(token.length, 4);
	fe_test_close(&unit);
}

/*
 * Checks character constants: escapes, signs, several characters, wide (C90 6.1.3.4).
 */
static void
test_tok_char(void)
{
	/* Plain characters and the simple escapes. */
	check_char("x86_64", "'a'", 97, 0);
	check_char("x86_64", "'\\n'", 10, 0);
	check_char("x86_64", "'\\0'", 0, 0);
	check_char("x86_64", "'\\''", 39, 0);
	check_char("x86_64", "'\\\"'", 34, 0);
	check_char("x86_64", "'\\?'", 63, 0);
	check_char("x86_64", "'\\\\'", 92, 0);
	check_char("x86_64", "'\\a'", 7, 0);
	check_char("x86_64", "'\\b'", 8, 0);
	check_char("x86_64", "'\\f'", 12, 0);
	check_char("x86_64", "'\\r'", 13, 0);
	check_char("x86_64", "'\\t'", 9, 0);
	check_char("x86_64", "'\\v'", 11, 0);

	/* Octal and hexadecimal escapes. */
	check_char("x86_64", "'\\101'", 65, 0);
	check_char("x86_64", "'\\x41'", 65, 0);
	check_char("x86_64", "'\\x0041'", 65, 0);
	check_char("x86_64", "'\\7'", 7, 0);
	check_char("x86_64", "'\\377'", -1, 0);
	check_char("x86_64", "'\\xff'", -1, 0);

	/* A character with the high bit is negative when char is signed (x86_64), and not when it is unsigned. */
	check_char("x86_64", "'\\200'", -128, 0);
	check_char("arm64", "'\\377'", 255, 0);
	check_char("riscv64", "'\\377'", 255, 0);
	check_char("arm64", "'\\200'", 128, 0);
	check_char("x86_64", "'\xc3'", -61, 0);
	check_char("arm64", "'\xc3'", 195, 0);

	/* A wide constant is a wchar_t: signed int on x86_64 and riscv64, unsigned int on arm64. */
	check_char("x86_64", "L'a'", 97, 1);
	check_char("x86_64", "L'\\xffffffff'", -1, 1);
	check_char("riscv64", "L'\\xffffffff'", -1, 1);
	check_char("arm64", "L'\\xffffffff'", 0xffffffffU, 1);
	check_char("x86_64", "L'\\x100'", 256, 1);
	check_char("x86_64", "L'\\377'", 255, 1);

	/* A wide source character is decoded as UTF-8: U+00E9, U+20AC, U+1F600. */
	check_char("x86_64", "L'\303\251'", 0xe9, 1);
	check_char("x86_64", "L'\342\202\254'", 0x20ac, 1);
	check_char("x86_64", "L'\360\237\230\200'", 0x1f600, 1);

	/* Several characters in a narrow constant: the bytes big endian, wrapped to 32 bits as an int. */
	check_char_warning("'\\1011'", 0x4131, "multi-character", 1);
	check_char_warning("'\xc3\xa9'", 0xc3a9, "multi-character", 1);
	check_char_warning("'\\377\\377\\377\\377'", -1, "multi-character", 1);

	/* A constant of several characters is always warned about, and a wide one too. */
	check_char_warning("'ab'", 0x6162, "multi-character", 1);
	check_char_warning("'abcd'", 0x61626364, "multi-character", 1);
	check_char_warning("L'ab'", 97, "more than one character", 1);

	/* More characters than an int has bytes: the last four remain, one more warning, no error. */
	check_char_warning("'abcde'", 0x62636465, "too long for its type", 2);
	check_char_warning("'abcdef'", 0x63646566, "multi-character", 2);

	/* A broken UTF-8 sequence in a wide constant is its bytes, one element each. */
	check_char_warning("L'\303('", 0xc3, "more than one character", 1);
	check_char_warning("L'\300\200'", 0xc0, "more than one character", 1);
	check_char_warning("L'\340\200\200'", 0xe0, "more than one character", 1);
	check_char_warning("L'\355\240\200'", 0xed, "more than one character", 1);

	/* An escape C90 does not define warns, and stands for the character. */
	check_char_warning("'\\q'", 113, "unknown escape sequence", 1);
	check_char_warning("'\\e'", 101, "unknown escape sequence", 1);

	/* Errors: empty, a value too large for a character, an escape with no digits. */
	check_bad_char("''");
	check_bad_char("'\\x100'");
	check_bad_char("'\\400'");
	check_bad_char("'\\x'");
	check_bad_char("L'\\x100000000'");
	check_bad_char("L''");

	/* A quote after an odd run of backslashes does not close the literal. */
	check_open_literal("'\\'");
	check_open_literal("'\\\\\\'");
	check_open_literal("L'a\\'");
	check_open_literal("\"a\\\"");
	check_open_literal("'");
}

/*
 * Checks string literals and their concatenation (C90 6.1.4).
 */
static void
test_tok_string(void)
{
	static const unsigned char abc[] = { 0x61, 0x62, 0x63, 0 };
	static const unsigned char a_nul_b[] = { 0x61, 0, 0x62, 0 };
	static const unsigned char wide_ab[] = { 0x61, 0, 0, 0, 0x62, 0, 0, 0, 0, 0, 0, 0 };
	static const unsigned char wide_ab_big[] = { 0, 0, 0, 0x61, 0, 0, 0, 0x62, 0, 0, 0, 0 };
	static const unsigned char wide_escape_big[] = { 0xff, 0xff, 0xff, 0xff, 0, 0, 0, 0 };
	static const unsigned char ab_narrow[] = { 0x61, 0x62, 0 };
	static const unsigned char hex_octal[] = { 0x41, 0x41, 0 };
	static const unsigned char empty[] = { 0 };
	static const unsigned char escapes[] = { 7, 8, 12, 10, 13, 9, 11, 92, 63, 39, 34, 0 };
	static const unsigned char high[] = { 0xc3, 0xa9, 0 };
	static const unsigned char wide_utf8[] = { 0xe9, 0, 0, 0, 0xac, 0x20, 0, 0, 0, 0, 0, 0 };
	static const unsigned char wide_escape[] = { 0xff, 0xff, 0xff, 0xff, 0, 0, 0, 0 };
	struct fe_test_unit unit;
	struct fe_token token;

	/* Adjacent literals are one string, ended by one zero. */
	check_string("\"ab\" \"c\"", abc, 4, 1, 0);
	check_string("\"ab\"\n  \"c\"", abc, 4, 1, 0);
	check_string("\"a\" \"b\" \"c\"", abc, 4, 1, 0);
	check_string("\"abc\"", abc, 4, 1, 0);
	check_string("\"\"", empty, 1, 1, 0);
	check_string("\"\" \"\"", empty, 1, 1, 0);

	/* A zero byte by escape is an element; escapes give their values. */
	check_string("\"a\\0b\"", a_nul_b, 4, 1, 0);
	check_string("\"\\x41\\101\"", hex_octal, 3, 1, 0);
	check_string("\"\\a\\b\\f\\n\\r\\t\\v\\\\\\?\\'\\\"\"", escapes, 12, 1, 0);
	check_string("\"\303\251\"", high, 3, 1, 0);

	/* A wide string has four bytes per element, little endian, and a zero element at the end. */
	check_string("L\"ab\"", wide_ab, 3, 4, 1);
	check_string("L\"\303\251\342\202\254\"", wide_utf8, 3, 4, 1);
	check_string("L\"\\xffffffff\"", wide_escape, 2, 4, 1);
	check_string("L\"a\" L\"b\"", wide_ab, 3, 4, 1);

	/* A big endian target writes the most significant byte of each element first; a little endian 32-bit target keeps the order. */
	check_string_on("ppc32", "L\"ab\"", wide_ab_big, 3, 4, 1);
	check_string_on("ppc64", "L\"ab\"", wide_ab_big, 3, 4, 1);
	check_string_on("m68k", "L\"\\xffffffff\"", wide_escape_big, 2, 4, 1);
	check_string_on("i386", "L\"ab\"", wide_ab, 3, 4, 1);
	check_string_on("ppc32", "\"ab\"", ab_narrow, 3, 1, 0);

	/* A string is followed by the next token, which is not lost. */
	open_source(&unit, "x86_64", "\"a\" \"b\" name \"c\" ;");
	token = take(&unit);
	CHECK_U64(token.kind, FE_T_STRING);
	CHECK_U64(token.element_count, 3);
	CHECK_STR(token.spelling, "\"a\"");
	token = take(&unit);
	CHECK_U64(token.kind, FE_T_IDENT);
	CHECK_STR(token.spelling, "name");
	token = take(&unit);
	CHECK_U64(token.kind, FE_T_STRING);
	CHECK_U64(token.element_count, 2);
	token = take(&unit);
	CHECK_U64(token.kind, FE_T_PUNCT);
	CHECK_U64(token.punct, FE_P_SEMICOLON);
	expect_eof(&unit);
	fe_test_close(&unit);

	/* A string at the very end of the input is followed by the end. */
	open_source(&unit, "x86_64", "\"z\"");
	token = take(&unit);
	CHECK_U64(token.kind, FE_T_STRING);
	expect_eof(&unit);
	expect_eof(&unit);
	fe_test_close(&unit);

	/* Mixing narrow and wide is an error and leaves an empty string. */
	open_source(&unit, "x86_64", "\"a\" L\"b\"");
	token = take(&unit);
	CHECK_U64(token.kind, FE_T_STRING);
	CHECK_U64(token.element_count, 1);
	CHECK_U64(fe_test_error_count(&unit), 1);
	expect_eof(&unit);
	fe_test_close(&unit);

	open_source(&unit, "x86_64", "L\"a\" \"b\"");
	token = take(&unit);
	CHECK_U64(token.kind, FE_T_STRING);
	CHECK_U64(fe_test_error_count(&unit), 1);
	expect_eof(&unit);
	fe_test_close(&unit);

	/* A bad escape in a string is an error and leaves an empty string. */
	open_source(&unit, "x86_64", "\"ab\\x100\"");
	token = take(&unit);
	CHECK_U64(token.kind, FE_T_STRING);
	CHECK_U64(token.element_count, 1);
	CHECK_U64(fe_test_error_count(&unit), 1);
	expect_eof(&unit);
	fe_test_close(&unit);

	/* An unknown escape in a string only warns. */
	open_source(&unit, "x86_64", "\"a\\qb\"");
	token = take(&unit);
	CHECK_U64(token.element_count, 4);
	CHECK_U64(fe_test_error_count(&unit), 0);
	CHECK_U64(unit.diag.warning_count, 1);
	CHECK_MEM(token.bytes, "aqb", 4);
	fe_test_close(&unit);

	/* The first literal's spelling and place stand for the whole string. */
	open_source(&unit, "x86_64", "\n\"ab\" \"c\"");
	token = take(&unit);
	CHECK_STR(token.spelling, "\"ab\"");
	CHECK_U64(token.loc.line, 2);
	CHECK_U64(token.loc.column, 1);
	fe_test_close(&unit);
}

/*
 * Checks every punctuator and what the parser does not take.
 */
static void
test_tok_punct(void)
{
	struct fe_test_unit unit;
	struct fe_token token;
	unsigned count;
	unsigned index;

	/* Every punctuator, written in the order of the table, is the matching value. */
	open_source(&unit, "x86_64",
	    "[ ] ( ) { } . -> ++ -- & * + - ~ ! / % << >> < > <= >= == != ^ | && || ? : = "
	    "*= /= %= += -= <<= >>= &= ^= |= , ; ...");
	count = (unsigned)(sizeof(punct_expected) / sizeof(punct_expected[0]));
	CHECK_U64(count, 46);
	for (index = 0; index < count; index++) {
		token = take(&unit);
		CHECK_U64(token.kind, FE_T_PUNCT);
		CHECK_U64(token.punct, punct_expected[index]);
	}

	expect_eof(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);
	fe_test_close(&unit);

	/* Maximal munch is the preprocessor's: a+++b is a ++ + b. */
	open_source(&unit, "x86_64", "a+++b");
	token = take(&unit);
	CHECK_U64(token.kind, FE_T_IDENT);
	token = take(&unit);
	CHECK_U64(token.punct, FE_P_INC);
	token = take(&unit);
	CHECK_U64(token.punct, FE_P_PLUS);
	token = take(&unit);
	CHECK_U64(token.kind, FE_T_IDENT);
	fe_test_close(&unit);
}

/*
 * Checks the lookahead, the accept and expect helpers, and the end of the input.
 */
static void
test_tok_lookahead(void)
{
	struct fe_test_unit unit;
	const struct fe_token *token;
	struct fe_token copy;
	int status;

	/* The first four tokens are visible at once, and nothing is consumed by looking. */
	open_source(&unit, "x86_64", "a b c d e");
	token = fe_peek(&unit.ctx.lexer, 3);
	CHECK_STR(token->spelling, "d");
	token = fe_peek(&unit.ctx.lexer, 0);
	CHECK_STR(token->spelling, "a");
	token = fe_peek(&unit.ctx.lexer, 1);
	CHECK_STR(token->spelling, "b");
	token = fe_peek(&unit.ctx.lexer, 2);
	CHECK_STR(token->spelling, "c");
	token = fe_peek(&unit.ctx.lexer, 3);
	CHECK_STR(token->spelling, "d");

	/* After one advance the ring slides: b to e. */
	fe_advance(&unit.ctx.lexer);
	token = fe_peek(&unit.ctx.lexer, 0);
	CHECK_STR(token->spelling, "b");
	token = fe_peek(&unit.ctx.lexer, 3);
	CHECK_STR(token->spelling, "e");

	/* Past the last token every distance is the end, again and again. */
	fe_advance(&unit.ctx.lexer);
	fe_advance(&unit.ctx.lexer);
	fe_advance(&unit.ctx.lexer);
	token = fe_peek(&unit.ctx.lexer, 0);
	CHECK_STR(token->spelling, "e");
	token = fe_peek(&unit.ctx.lexer, 1);
	CHECK_U64(token->kind, FE_T_EOF);
	token = fe_peek(&unit.ctx.lexer, 3);
	CHECK_U64(token->kind, FE_T_EOF);
	fe_advance(&unit.ctx.lexer);
	fe_advance(&unit.ctx.lexer);
	fe_advance(&unit.ctx.lexer);
	token = fe_peek(&unit.ctx.lexer, 0);
	CHECK_U64(token->kind, FE_T_EOF);
	token = fe_peek(&unit.ctx.lexer, 2);
	CHECK_U64(token->kind, FE_T_EOF);
	CHECK_U64(fe_test_error_count(&unit), 0);
	fe_test_close(&unit);

	/* An empty input is the end at once. */
	open_source(&unit, "x86_64", "");
	token = fe_peek(&unit.ctx.lexer, 0);
	CHECK_U64(token->kind, FE_T_EOF);
	fe_test_close(&unit);

	/* Tokens carry their place: line and column of the first character. */
	open_source(&unit, "x86_64", "ab\n  cd");
	copy = *fe_peek(&unit.ctx.lexer, 0);
	CHECK_U64(copy.loc.line, 1);
	CHECK_U64(copy.loc.column, 1);
	fe_advance(&unit.ctx.lexer);
	copy = *fe_peek(&unit.ctx.lexer, 0);
	CHECK_U64(copy.loc.line, 2);
	CHECK_U64(copy.loc.column, 3);
	CHECK_STR(copy.loc.file, "test.c");
	fe_test_close(&unit);

	/* accept and expect take a matching token and leave anything else where it is. */
	open_source(&unit, "x86_64", "( int x )");
	status = fe_accept_punct(&unit.ctx.lexer, FE_P_RPAREN);
	CHECK_I64(status, 0);
	status = fe_accept_punct(&unit.ctx.lexer, FE_P_LPAREN);
	CHECK_I64(status, 1);
	status = fe_accept_keyword(&unit.ctx.lexer, FE_KW_CHAR);
	CHECK_I64(status, 0);
	status = fe_accept_keyword(&unit.ctx.lexer, FE_KW_INT);
	CHECK_I64(status, 1);
	status = fe_accept_punct(&unit.ctx.lexer, FE_P_LPAREN);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);

	/* A missing punctuator is diagnosed, and the token stays. */
	status = fe_expect_punct(&unit.ctx.lexer, FE_P_RPAREN, "the parameter list");
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 1);
	CHECK_I64(fe_test_diag_contains(&unit, "expected ')' after the parameter list"), 1);
	token = fe_peek(&unit.ctx.lexer, 0);
	CHECK_STR(token->spelling, "x");
	fe_advance(&unit.ctx.lexer);
	status = fe_expect_punct(&unit.ctx.lexer, FE_P_RPAREN, "the parameter list");
	CHECK_I64(status, 1);
	CHECK_U64(fe_test_error_count(&unit), 1);

	/* At the end, accepting nothing is not an error, and expecting is. */
	status = fe_accept_punct(&unit.ctx.lexer, FE_P_SEMICOLON);
	CHECK_I64(status, 0);
	status = fe_expect_punct(&unit.ctx.lexer, FE_P_SEMICOLON, "the statement");
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 2);
	fe_test_close(&unit);

	/* The diagnostics file starts empty for each unit. */
	open_source(&unit, "x86_64", "x");
	CHECK_I64(fe_test_diag_contains(&unit, "expected"), 0);
	fe_test_close(&unit);
}

/*
 * Checks the tokens the parser cannot take: each is one error and the next token is still read.
 */
static void
test_tok_errors(void)
{
	struct fe_test_unit unit;
	struct fe_token token;

	/* A # that is not in a directive is diagnosed and dropped. */
	open_source(&unit, "x86_64", "a # b");
	token = take(&unit);
	CHECK_STR(token.spelling, "a");
	token = take(&unit);
	CHECK_U64(token.kind, FE_T_IDENT);
	CHECK_STR(token.spelling, "b");
	CHECK_U64(fe_test_error_count(&unit), 1);
	CHECK_I64(fe_test_diag_contains(&unit, "stray '#' in program"), 1);
	expect_eof(&unit);
	fe_test_close(&unit);

	/* A ## likewise. */
	open_source(&unit, "x86_64", "a ## b");
	token = take(&unit);
	CHECK_STR(token.spelling, "a");
	token = take(&unit);
	CHECK_STR(token.spelling, "b");
	CHECK_U64(fe_test_error_count(&unit), 1);
	CHECK_I64(fe_test_diag_contains(&unit, "stray '##' in program"), 1);
	fe_test_close(&unit);

	/* A character that is not part of C is diagnosed and dropped. */
	open_source(&unit, "x86_64", "a @ b");
	token = take(&unit);
	CHECK_STR(token.spelling, "a");
	token = take(&unit);
	CHECK_U64(token.kind, FE_T_IDENT);
	CHECK_STR(token.spelling, "b");
	CHECK_U64(fe_test_error_count(&unit), 1);
	CHECK_I64(fe_test_diag_contains(&unit, "stray '@' in program"), 1);
	fe_test_close(&unit);

	/* Two in a row are two errors, and the tokens around them survive. */
	open_source(&unit, "x86_64", "a ` @ b ;");
	token = take(&unit);
	CHECK_STR(token.spelling, "a");
	token = take(&unit);
	CHECK_STR(token.spelling, "b");
	token = take(&unit);
	CHECK_U64(token.punct, FE_P_SEMICOLON);
	CHECK_U64(fe_test_error_count(&unit), 2);
	fe_test_close(&unit);

	/* A stray character at the very start or end is also dropped. */
	open_source(&unit, "x86_64", "@ a #");
	token = take(&unit);
	CHECK_STR(token.spelling, "a");
	expect_eof(&unit);
	CHECK_U64(fe_test_error_count(&unit), 2);
	fe_test_close(&unit);

	/* A token that failed to convert stays in the stream as a constant with the value 0. */
	open_source(&unit, "x86_64", "x = 08 + 1;");
	token = take(&unit);
	token = take(&unit);
	CHECK_U64(token.punct, FE_P_ASSIGN);
	token = take(&unit);
	CHECK_U64(token.kind, FE_T_INT_CONST);
	CHECK_U64(token.int_value, 0);
	token = take(&unit);
	CHECK_U64(token.punct, FE_P_PLUS);
	token = take(&unit);
	CHECK_U64(token.int_value, 1);
	CHECK_U64(fe_test_error_count(&unit), 1);
	fe_test_close(&unit);

	/* A token of the user's own file is not marked as coming from a system header. */
	open_source(&unit, "x86_64", "x 1 'a' \"s\" +");
	token = take(&unit);
	CHECK_U64(token.from_system_header, 0);
	token = take(&unit);
	CHECK_U64(token.from_system_header, 0);
	token = take(&unit);
	CHECK_U64(token.from_system_header, 0);
	token = take(&unit);
	CHECK_U64(token.from_system_header, 0);
	token = take(&unit);
	CHECK_U64(token.from_system_header, 0);
	fe_test_close(&unit);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_tok_keywords();
	test_tok_int_decimal();
	test_tok_int_hex_octal();
	test_tok_int_suffix();
	test_tok_float();
	test_tok_char();
	test_tok_string();
	test_tok_punct();
	test_tok_lookahead();
	test_tok_errors();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_tok");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
