/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the #if expression.
 *
 * Every expectation is worked out by hand from the rules of C90 (the
 * draft's 3.8.1 for the directive, 3.3 and 3.4 for the operators and the
 * constant expressions, 3.1.3.2 and 3.1.3.4 for the constants): the
 * grammar's precedence, the usual arithmetic conversions at the width of
 * a long (64 bits on the three targets), and the values of the character
 * constants of each target's char.
 *
 * Each expression is the text of one line, opened as a file and read by
 * pp_eval_if directly, so that what is tested is the expression and not
 * the directives around it.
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

/*
 * The longest message of a run that a test keeps.
 */
#define MESSAGE_MAX	2048

/*
 * What one evaluation told: the return value, the truth of the
 * expression, how many errors and warnings were written, and the text of
 * the diagnostics.
 */
struct eval_result {
	int status;
	int value;
	unsigned long errors;
	unsigned long warnings;
	char messages[MESSAGE_MAX];
};

/*
 * What one evaluation is told: the target (NULL for none), the macros to
 * define as "-D..." texts, and the switches of the preprocessor.
 */
struct eval_config {
	const struct zc_target *target;
	const char *const *defines;
	unsigned define_count;
	int pedantic;
	int pedantic_errors;
};

static void eval_config_init(struct eval_config *config);
static void evaluate(const struct eval_config *config, const char *expression, struct eval_result *result);
static void expect_value(const char *expression, int value);
static void expect_value_with(const struct eval_config *config, const char *expression, int value, unsigned long errors, unsigned long warnings);
static void expect_error(const struct eval_config *config, const char *expression);
static void expect_warnings(const struct eval_config *config, const char *expression, int value, unsigned long warnings);

/*
 * Fills config with no target, no macros and no switches.
 */
static void
eval_config_init(
	struct eval_config *config)
{
	/* Zero is the default of everything. */
	memset(config, 0, sizeof(*config));
}

/*
 * Evaluates one expression as a #if line and records what happened.
 */
static void
evaluate(
	const struct eval_config *config,
	const char *expression,
	struct eval_result *result)
{
	struct pp_options options;
	struct zc_diag diag;
	struct pp_state *pp;
	struct pp_define *define;
	struct zc_loc loc;
	FILE *stream;
	char *text;
	size_t length;
	size_t read_count;
	unsigned index;

	memset(result, 0, sizeof(*result));

	/* Sets the options: C90, no directories, the target and switches asked for. */
	pp_options_init(&options, config->target);
	options.pedantic = config->pedantic;
	options.pedantic_errors = config->pedantic_errors;
	options.standard_dir = NULL;
	for (index = 0; index < config->define_count; index++) {
		define = zc_vec_push(&options.defines);
		define->undefine = 0;
		define->text = config->defines[index];
	}

	/* Sends the diagnostics to a scratch stream, which is read back afterwards. */
	stream = tmpfile();
	CHECK(stream != NULL);
	zc_diag_init(&diag, "test", stream);

	/* Opens the expression as the text of a file, ended by a new-line. */
	length = strlen(expression);
	text = zc_xmalloc(length + 2);
	memcpy(text, expression, length);
	text[length] = '\n';
	text[length + 1] = '\0';
	pp = pp_open_memory(&options, "t.c", text, length + 1, &diag);
	free(text);
	CHECK(pp != NULL);

	/* Evaluates the line. */
	loc.file = "t.c";
	loc.line = 1;
	loc.column = 1;
	result->value = -1;
	if (pp != NULL)
		result->status = pp_eval_if(pp, &loc, &result->value);

	/* Records the diagnostics. */
	result->errors = diag.error_count;
	result->warnings = diag.warning_count;
	fflush(stream);
	rewind(stream);
	read_count = fread(result->messages, 1, sizeof(result->messages) - 1, stream);
	result->messages[read_count] = '\0';

	/* Releases everything. */
	if (pp != NULL)
		pp_close(pp);
	pp_options_free(&options);
	fclose(stream);
}

/*
 * Checks that an expression evaluates to value with no diagnostic.
 */
static void
expect_value(
	const char *expression,
	int value)
{
	struct eval_config config;

	/* The defaults: no target, no macros. */
	eval_config_init(&config);
	expect_value_with(&config, expression, value, 0, 0);
}

/*
 * Checks that an expression evaluates to value with the given numbers of errors and warnings.
 */
static void
expect_value_with(
	const struct eval_config *config,
	const char *expression,
	int value,
	unsigned long errors,
	unsigned long warnings)
{
	struct eval_result result;

	/* Evaluates and compares; a message that failed the check says which expression it was. */
	evaluate(config, expression, &result);
	if (result.value != value || result.errors != errors || result.warnings != warnings)
		printf("expression: %s\n%s", expression, result.messages);
	CHECK_I64(result.value, value);
	CHECK_U64(result.errors, errors);
	CHECK_U64(result.warnings, warnings);
	if (errors == 0)
		CHECK_I64(result.status, 0);
}

/*
 * Checks that an expression is an error: one diagnostic, -1 and the value 0.
 */
static void
expect_error(
	const struct eval_config *config,
	const char *expression)
{
	struct eval_result result;

	/* Evaluates and compares. */
	evaluate(config, expression, &result);
	if (result.errors != 1 || result.status != -1)
		printf("expression: %s\n%s", expression, result.messages);
	CHECK_I64(result.status, -1);
	CHECK_I64(result.value, 0);
	CHECK_U64(result.errors, 1);
}

/*
 * Checks that an expression gives value and exactly the given number of warnings and no error.
 */
static void
expect_warnings(
	const struct eval_config *config,
	const char *expression,
	int value,
	unsigned long warnings)
{
	/* A warning is not an error: the expression still has its value. */
	expect_value_with(config, expression, value, 0, warnings);
}

/* Checks arithmetic. */
static void
test_arithmetic(void)
{
	struct eval_config config;

	eval_config_init(&config);

	/* The precedence of C90 3.3.5 to 3.3.14: * before +, + before ==. */
	expect_value("1 + 2 * 3 == 7", 1);
	expect_value("(1 + 2) * 3 == 9", 1);
	expect_value("10 - 4 - 3 == 3", 1);
	expect_value("100 / 5 / 4 == 5", 1);
	expect_value("1 + 2 == 3", 1);
	expect_value("1 + 2 == 4", 0);

	/* The conditional operator, nested to the right. */
	expect_value("(1 ? 2 : 3) == 2", 1);
	expect_value("(0 ? 2 : 3) == 3", 1);
	expect_value("(0 ? 1 : 0 ? 2 : 3) == 3", 1);
	expect_value("(1 ? 1 ? 5 : 6 : 7) == 5", 1);

	/* Division and remainder truncate toward zero; the remainder takes the dividend's sign (C90 3.3.5). */
	expect_value("10 / 3 == 3", 1);
	expect_value("-7 / 2 == -3", 1);
	expect_value("-7 % 3 == -1", 1);
	expect_value("7 % -3 == 1", 1);

	/* A negative number is less than 0 as a long, and as an unsigned long it is the largest. */
	expect_value("-1 < 0", 1);
	expect_value("-1 < 0u", 0);
	expect_value("-1 > 0u", 1);
	expect_value("0u - 1 > 0", 1);
	expect_value("-1u == 0xffffffffffffffff", 1);

	/* A hexadecimal constant above LONG_MAX is unsigned, so it compares equal to -1 after the conversion. */
	expect_value("0xffffffffffffffff == -1", 1);
	expect_value("0xffffffffffffffff > 0", 1);
	expect_value("18446744073709551615 == 0xffffffffffffffff", 1);
	expect_value("0x7fffffffffffffff > 0", 1);

	/* A shift left into the sign bit gives a negative number without a warning. */
	expect_value("1 << 63 < 0", 1);
	expect_value("1 << 2 + 1 == 8", 1);
	expect_value("-1 >> 1 == -1", 1);
	expect_value("0x8000000000000000 >> 63 == 1", 1);
	expect_value("0xffffffffffffffff / 2 == 0x7fffffffffffffff", 1);

	/* The bit operators and their precedence: & above ^ above |. */
	expect_value("(1 | 2 ^ 3 & 4) == 3", 1);
	expect_value("(6 & 3) == 2", 1);
	expect_value("(6 ^ 3) == 5", 1);
	expect_value("(6 | 3) == 7", 1);
	expect_value("~0 == -1", 1);
	expect_value("~0u == 0xffffffffffffffff", 1);

	/* The result of ! and of a comparison is a signed int whatever the operand's type. */
	expect_value("-1 < !0u", 1);
	expect_value("-1 < (1u == 1u)", 1);
	expect_value("-1 < (1u && 1u)", 1);
	expect_value("-1 < (2u < 3u)", 1);

	/* The logical operators: && above ||, and a result of 0 or 1. */
	expect_value("1 || 0 && 0", 1);
	expect_value("(1 || 0) && 0", 0);
	expect_value("!0 == 1", 1);
	expect_value("!5 == 0", 1);
	expect_value("!!7 == 1", 1);
	expect_value("(2 && 3) == 1", 1);
	expect_value("(0 || 4) == 1", 1);

	/* The comparisons give 0 or 1 whatever the operands' type. */
	expect_value("(3 < 4) == 1", 1);
	expect_value("(4 <= 4) + (4 >= 5) == 1", 1);
	expect_value("3 != 4", 1);
	expect_value("3 != 3", 0);

	/* Unary plus and minus; an octal and a hexadecimal constant. */
	expect_value("+3 == 3", 1);
	expect_value("-(-3) == 3", 1);
	expect_value("010 == 8", 1);
	expect_value("0X1f == 31", 1);
	expect_value("0x1F == 31", 1);
	expect_value("0 == 0x0", 1);
	expect_value("00 == 0", 1);

	/* A signed result that does not fit is undefined in C90: a warning, with the wrapped value. */
	expect_warnings(&config, "9223372036854775807 + 1", 1, 1);
	expect_warnings(&config, "0x7fffffffffffffff * 2", 1, 1);
	expect_warnings(&config, "-(-9223372036854775807 - 1)", 1, 1);
	expect_warnings(&config, "-9223372036854775807 - 2", 1, 1);

	/* Unsigned arithmetic wraps without a diagnostic. */
	expect_warnings(&config, "0xffffffffffffffff + 1 == 0", 1, 0);
	expect_warnings(&config, "0u - 1 == 0xffffffffffffffff", 1, 0);

	/* A shift count outside 0 to 63 is undefined: a warning. */
	expect_warnings(&config, "1 << 64", 0, 1);
	expect_warnings(&config, "1 << -1", 0, 1);

	/* The constant of an expression too large to be read is an error. */
	expect_error(&config, "18446744073709551616");
}

/* Checks defined. */
static void
test_defined(void)
{
	static const char *const macros[] = {
		"X",
		"Y=",
		"f(a)=a",
		"V=3",
		"D=defined(X)",
		"DEF=defined"
	};
	struct eval_config config;

	eval_config_init(&config);
	config.defines = macros;
	config.define_count = 6;

	/* defined in its two forms, with white space inside the parentheses. */
	expect_value_with(&config, "defined X", 1, 0, 0);
	expect_value_with(&config, "defined(X)", 1, 0, 0);
	expect_value_with(&config, "defined ( X )", 1, 0, 0);
	expect_value_with(&config, "!defined X", 0, 0, 0);
	expect_value_with(&config, "defined Z", 0, 0, 0);
	expect_value_with(&config, "defined(Z)", 0, 0, 0);
	expect_value_with(&config, "!defined(Z)", 1, 0, 0);
	expect_value_with(&config, "defined X && defined Y", 1, 0, 0);
	expect_value_with(&config, "defined X && defined Z", 0, 0, 0);
	expect_value_with(&config, "defined X || defined Z", 1, 0, 0);

	/* A macro defined as nothing is still defined; the built-in macros are defined. */
	expect_value_with(&config, "defined Y", 1, 0, 0);
	expect_value_with(&config, "defined __LINE__", 1, 0, 0);
	expect_value_with(&config, "defined f", 1, 0, 0);

	/* The operand of defined is not expanded: V stands for 3 but is the name looked up. */
	expect_value_with(&config, "defined V", 1, 0, 0);

	/* Any identifier that is not a macro is 0 (C90 3.8.1), keywords included. */
	expect_value_with(&config, "Z == 0", 1, 0, 0);
	expect_value_with(&config, "Z + 1 == 1", 1, 0, 0);
	expect_value_with(&config, "int == 0", 1, 0, 0);

	/* An object-like macro is replaced before the evaluation; a function-like name alone is an identifier. */
	expect_value_with(&config, "V * 2 == 6", 1, 0, 0);
	expect_value_with(&config, "f == 0", 1, 0, 0);

	/* The whole line is expanded at once, so a macro call may contain defined. */
	expect_value_with(&config, "f(defined X)", 1, 0, 0);
	expect_value_with(&config, "f(defined Z)", 0, 0, 0);
	expect_value_with(&config, "f(defined(X)) && f(defined Y)", 1, 0, 0);

	/* A defined that comes out of an expansion is undefined in C90: an error. */
	expect_error(&config, "D");
	expect_error(&config, "DEF == 0");

	/* A defined without its operand is an error. */
	expect_error(&config, "defined");
	expect_error(&config, "defined 1");
	expect_error(&config, "defined(X");
	expect_error(&config, "defined()");
}

/* Checks short circuit. */
static void
test_short_circuit(void)
{
	struct eval_config config;

	eval_config_init(&config);

	/* An operand that is not evaluated is parsed, but its division by zero is not an error. */
	expect_value_with(&config, "0 && 1/0", 0, 0, 0);
	expect_value_with(&config, "1 || 1/0", 1, 0, 0);
	expect_value_with(&config, "1 ? 1 : 1/0", 1, 0, 0);
	expect_value_with(&config, "0 ? 1/0 : 2", 1, 0, 0);
	expect_value_with(&config, "1 || (1/0 && 1/0)", 1, 0, 0);
	expect_value_with(&config, "0 && (1/0 || 1/0)", 0, 0, 0);

	/* Overflow and shift counts in an unevaluated operand are not warned about. */
	expect_value_with(&config, "0 && 0x7fffffffffffffff + 1", 0, 0, 0);
	expect_value_with(&config, "1 || 1 << 64", 1, 0, 0);
	expect_value_with(&config, "1 ? 2 : 1 << -1", 1, 0, 0);

	/* An operand that is evaluated is checked. */
	expect_error(&config, "1/0");
	expect_error(&config, "1 && 1/0");
	expect_error(&config, "0 || 1/0");
	expect_error(&config, "0 ? 1 : 1/0");
	expect_error(&config, "1 ? 1/0 : 1");
	expect_error(&config, "5 % 0");
	expect_error(&config, "-1 / (1 - 1)");

	/* The evaluation does not leak into the operand that follows the skipped one. */
	expect_error(&config, "(0 && 1/0) || 1/0");
	expect_error(&config, "(1 || 1/0) && 1/0");

	/* An operand that is skipped must still be well formed. */
	expect_error(&config, "0 && (1");
	expect_error(&config, "1 || 1.5");
}

/* Checks char constants. */
static void
test_char_constants(void)
{
	struct eval_config config;

	/* x86_64: char is signed, so 0xff is -1 as an int. */
	eval_config_init(&config);
	config.target = &zc_target_x86_64;
	expect_value_with(&config, "'\\377' < 0", 1, 0, 0);
	expect_value_with(&config, "'\\377' == -1", 1, 0, 0);
	expect_value_with(&config, "'\\x80' == -128", 1, 0, 0);
	expect_value_with(&config, "'\\x7f' == 127", 1, 0, 0);

	/* arm64 and riscv64: char is unsigned. */
	config.target = &zc_target_arm64;
	expect_value_with(&config, "'\\377' == 255", 1, 0, 0);
	expect_value_with(&config, "'\\377' > 0", 1, 0, 0);
	config.target = &zc_target_riscv64;
	expect_value_with(&config, "'\\377' == 255", 1, 0, 0);

	/* The values that do not depend on the target. */
	eval_config_init(&config);
	config.target = &zc_target_x86_64;
	expect_value_with(&config, "'a' == 97", 1, 0, 0);
	expect_value_with(&config, "'\\n' == 10", 1, 0, 0);
	expect_value_with(&config, "'\\0' == 0", 1, 0, 0);
	expect_value_with(&config, "'\\101' == 65", 1, 0, 0);
	expect_value_with(&config, "'\\x41' == 65", 1, 0, 0);
	expect_value_with(&config, "'\\'' == 39", 1, 0, 0);
	expect_value_with(&config, "'\\\\' == 92", 1, 0, 0);
	expect_value_with(&config, "'\\\"' == 34", 1, 0, 0);
	expect_value_with(&config, "'\\?' == 63", 1, 0, 0);
	expect_value_with(&config, "'\\a' == 7", 1, 0, 0);
	expect_value_with(&config, "'\\b' == 8", 1, 0, 0);
	expect_value_with(&config, "'\\f' == 12", 1, 0, 0);
	expect_value_with(&config, "'\\r' == 13", 1, 0, 0);
	expect_value_with(&config, "'\\t' == 9", 1, 0, 0);
	expect_value_with(&config, "'\\v' == 11", 1, 0, 0);
	expect_value_with(&config, "'\\1' == 1", 1, 0, 0);
	expect_value_with(&config, "'\\12' == 10", 1, 0, 0);

	/* A character constant of several characters is implementation-defined; here big endian, with a warning. */
	expect_value_with(&config, "'ab' == 0x6162", 1, 0, 1);
	expect_value_with(&config, "'abcd' == 0x61626364", 1, 0, 1);
	expect_value_with(&config, "'\\377\\377\\377\\377' == -1", 1, 0, 1);

	/* More characters than an int has bytes: the last four remain, with a second warning and no error. */
	expect_value_with(&config, "'abcde' == 0x62636465", 1, 0, 2);
	expect_value_with(&config, "'abcdef' == 0x63646566", 1, 0, 2);
	expect_value_with(&config, "'\\1\\2\\3\\4\\5\\6\\7\\10\\11' == 0x06070809", 1, 0, 2);

	/* An escape that C90 does not define is a warning and stands for the character. */
	expect_value_with(&config, "'\\q' == 113", 1, 0, 1);

	/* C90 has no universal character names: \\u is an unknown escape, and the rest are characters. */
	expect_value_with(&config, "'\\u0041' == 0x30303431", 1, 0, 3);

	/* A wide constant is the value of its one element as a wchar_t: signed on x86_64, unsigned on arm64. */
	expect_value_with(&config, "L'a' == 97", 1, 0, 0);
	expect_value_with(&config, "L'\\xffffffff' < 0", 1, 0, 0);
	config.target = &zc_target_arm64;
	expect_value_with(&config, "L'a' == 97", 1, 0, 0);
	expect_value_with(&config, "L'\\xffffffff' > 0", 1, 0, 0);
	expect_value_with(&config, "L'\\xffffffff' == 4294967295", 1, 0, 0);
	expect_value_with(&config, "L'\\xffffffff' == -1", 0, 0, 0);

	/* A wide element is a UTF-8 code point: two, three and four byte sequences, as the front end reads them. */
	expect_value_with(&config, "L'\303\251' == 233", 1, 0, 0);
	expect_value_with(&config, "L'\342\202\254' == 8364", 1, 0, 0);
	expect_value_with(&config, "L'\360\237\230\200' == 128512", 1, 0, 0);

	/* A byte string that is no UTF-8 sequence is read byte by byte: a lone lead byte is its own value, and two elements are a warning. */
	expect_value_with(&config, "L'\303' == 195", 1, 0, 0);
	expect_value_with(&config, "L'\300\200' == 192", 1, 0, 1);
	expect_value_with(&config, "L'\355\240\200' == 237", 1, 0, 1);
	expect_value_with(&config, "L'ab' == 97", 1, 0, 1);
	expect_value_with(&config, "L'\340\200\200' == 224", 1, 0, 1);

	/* A narrow constant keeps the bytes as they are. */
	expect_value_with(&config, "'\303\251' == 0xc3a9", 1, 0, 1);
	config.target = &zc_target_x86_64;
	expect_value_with(&config, "L'\303\251' == 233", 1, 0, 0);

	/* A character constant that cannot be a value is an error. */
	expect_error(&config, "''");
	expect_error(&config, "'\\x100'");
	expect_error(&config, "'\\x'");
	expect_error(&config, "'\\777'");
	expect_error(&config, "L'\\x100000000'");
}

/* Checks errors. */
static void
test_errors(void)
{
	static const char *const macros[] = { "NAME=1" };
	struct eval_config config;
	char deep[1024];
	size_t index;

	eval_config_init(&config);
	config.defines = macros;
	config.define_count = 1;

	/* A constant that is not an integer, and a string. */
	expect_error(&config, "1.0");
	expect_error(&config, "1e5");
	expect_error(&config, ".5");
	expect_error(&config, "\"s\"");
	expect_error(&config, "L\"s\"");

	/* The operators that a constant expression may not contain (C90 3.4). */
	expect_error(&config, "1,2");
	expect_error(&config, "x = 1");
	expect_error(&config, "x += 1");
	expect_error(&config, "++1");
	expect_error(&config, "1++");
	expect_error(&config, "sizeof(int)");
	expect_error(&config, "(int)1");
	expect_error(&config, "f(1)");
	expect_error(&config, "a[1]");
	expect_error(&config, "a.b");
	expect_error(&config, "&x");
	expect_error(&config, "*x");

	/* Missing operands and operators. */
	expect_error(&config, "(1");
	expect_error(&config, "1)");
	expect_error(&config, "()");
	expect_error(&config, "1 +");
	expect_error(&config, "+");
	expect_error(&config, "1 2");
	expect_error(&config, "NAME NAME");
	expect_error(&config, "? 1 : 2");
	expect_error(&config, "1 ? 2");
	expect_error(&config, "1 ? 2 : ");
	expect_error(&config, "1 ? : 2");
	expect_error(&config, "1 +* 2");
	expect_error(&config, "#");
	expect_error(&config, "1 == == 2");

	/* A line with no expression. */
	expect_error(&config, "");
	expect_error(&config, "   ");

	/* An expression nested past the limit is an error rather than an overflow of the stack. */
	for (index = 0; index < 300; index++)
		deep[index] = '(';
	deep[300] = '1';
	for (index = 0; index < 300; index++)
		deep[301 + index] = ')';
	deep[601] = '\0';
	expect_error(&config, deep);

	/* A moderate depth is fine. */
	strcpy(deep, "((((((((((1))))))))))");
	expect_value_with(&config, deep, 1, 0, 0);
}

/* Checks suffixes. */
static void
test_suffixes(void)
{
	struct eval_config config;
	struct eval_result result;

	/* The suffixes of C90 3.1.3.2 give the same value. */
	eval_config_init(&config);
	expect_value_with(&config, "1u == 1", 1, 0, 0);
	expect_value_with(&config, "1U == 1", 1, 0, 0);
	expect_value_with(&config, "1l == 1", 1, 0, 0);
	expect_value_with(&config, "1L == 1", 1, 0, 0);
	expect_value_with(&config, "1ul == 1", 1, 0, 0);
	expect_value_with(&config, "1UL == 1", 1, 0, 0);
	expect_value_with(&config, "1lu == 1", 1, 0, 0);
	expect_value_with(&config, "1LU == 1", 1, 0, 0);
	expect_value_with(&config, "0x10u == 16", 1, 0, 0);
	expect_value_with(&config, "010l == 8", 1, 0, 0);

	/* A u suffix makes the constant unsigned. */
	expect_value_with(&config, "-1 < 1u", 0, 0, 0);
	expect_value_with(&config, "-1 < 1", 1, 0, 0);

	/* The long long suffixes of the extension E1 are accepted, warned about only under -pedantic. */
	expect_value_with(&config, "1ULL == 1", 1, 0, 0);
	expect_value_with(&config, "1ll == 1", 1, 0, 0);
	expect_value_with(&config, "1llu == 1", 1, 0, 0);
	config.pedantic = 1;
	expect_value_with(&config, "1ULL == 1", 1, 0, 1);
	expect_value_with(&config, "1LL == 1", 1, 0, 1);
	expect_value_with(&config, "1u == 1", 1, 0, 0);
	config.pedantic_errors = 1;
	expect_error(&config, "1ULL == 1");

	/* A suffix that is not one of them, or a malformed number, is an error. */
	eval_config_init(&config);
	expect_error(&config, "1f");
	expect_error(&config, "1lul");
	expect_error(&config, "1lL");
	expect_error(&config, "1uu");
	expect_error(&config, "1lll");
	expect_error(&config, "0x");
	expect_error(&config, "08");
	evaluate(&config, "08", &result);
	CHECK(strstr(result.messages, "octal") != NULL);
	expect_error(&config, "0x1p3");
	expect_error(&config, "0xg");
	expect_error(&config, "12abc");
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_arithmetic();
	test_defined();
	test_short_circuit();
	test_char_constants();
	test_errors();
	test_suffixes();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_pp_expr");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
