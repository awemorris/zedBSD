/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the C23 front end, part one: the translation of C23,
 * the C23 keywords, true and false, binary constants, digit separators,
 * u8 character constants and strings, static assertions without a
 * message, the refusal of decimal floating types and :: ([C23] 6.4,
 * 6.7.12).
 *
 * Every expectation is worked out by hand from the text of the standard
 * (the numbering of N3220), not from another compiler.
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

static int open_lexer(struct fe_test_unit *unit, const char *source, enum fe_standard standard);
static int open_unit(struct fe_test_unit *unit, const char *source, unsigned flags, enum fe_standard standard);
static void use_standard(struct fe_test_unit *unit, enum fe_standard standard);
static struct fe_token take(struct fe_test_unit *unit);
static void count_diagnostics(const char *source, enum fe_standard standard, unsigned flags, unsigned long *errors, unsigned long *warnings);
static unsigned long count_errors(const char *source, enum fe_standard standard);
static int diagnostics_have(const char *source, enum fe_standard standard, const char *text);
static int compile_standard(struct fe_test_unit *unit, const char *source, enum fe_standard standard);
static int run_program(const char *source, enum fe_standard standard, int *exit_status);
static void check_run(const char *source, int expected);
static const struct ir_symbol *find_symbol(const struct fe_test_unit *unit, const char *name);
static void check_assertion(const char *condition, unsigned long errors);
static void check_first_token(const char *source, enum fe_standard standard, enum fe_token_kind kind, enum fe_keyword keyword);
static int driver_status(const char *standard_option, const char *source);

static void test_c23_translate_gate(void);
static void test_c23_keywords(void);
static void test_true_false_type(void);
static void test_binary_constants(void);
static void test_digit_separators(void);
static void test_u8_char_constants(void);
static void test_u8_string_type(void);
static void test_utf16_char_constraint(void);
static void test_ucn_basic_in_literals(void);
static void test_static_assert_one_arg(void);
static void test_decimal_float_rejected(void);
static void test_typeof_spelling_ext(void);
static void test_coloncolon_token(void);
static void test_c23_extension_table(void);
static void test_bool_diagnostic_name(void);
static void test_constant_spelling(void);

/*
 * Opens source for reading tokens under standard: 0, or -1.
 */
static int
open_lexer(
	struct fe_test_unit *unit,
	const char *source,
	enum fe_standard standard)
{
	int status;

	/* Opens the preprocessor and the lexer over the text. */
	status = fe_test_lexer_open(unit, "x86_64", source);
	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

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
	if (standard == FE_STD_C23)
		unit->pp_options.standard = PP_STD_C23;
	else if (standard == FE_STD_C17)
		unit->pp_options.standard = PP_STD_C17;
	else if (standard == FE_STD_C11)
		unit->pp_options.standard = PP_STD_C11;
	else if (standard == FE_STD_C99)
		unit->pp_options.standard = PP_STD_C99;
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
 * Parses source under standard and returns the number of errors.
 */
static unsigned long
count_errors(
	const char *source,
	enum fe_standard standard)
{
	unsigned long errors;
	unsigned long warnings;

	count_diagnostics(source, standard, 0, &errors, &warnings);

	/* Succeeded: the number of errors. */
	return errors;
}

/*
 * Parses source under standard and tells whether a diagnostic holds text: 1 or 0.
 */
static int
diagnostics_have(
	const char *source,
	enum fe_standard standard,
	const char *text)
{
	struct fe_test_unit unit;
	int status;
	int found;

	status = open_unit(&unit, source, FE_TEST_NO_CODEGEN, standard);
	if (status != 0)
		return 0;

	/* The text is somewhere in what the front end said. */
	fe_test_parse(&unit);
	found = fe_test_diag_contains(&unit, text);
	fe_test_close(&unit);

	/* Succeeded: whether the text was found. */
	return found;
}

/*
 * Translates source under standard into unit->module: 0, or -1.
 */
static int
compile_standard(
	struct fe_test_unit *unit,
	const char *source,
	enum fe_standard standard)
{
	int status;

	/* Opens the unit with code generation on, then translates it. */
	status = open_unit(unit, source, 0, standard);
	if (status != 0)
		return -1;

	status = fe_test_compile(unit);
	if (status != 0) {
		fe_test_close(unit);
		return -1;
	}

	/* Succeeded: the module holds the unit; the caller closes it. */
	return 0;
}

/*
 * Compiles source under standard and runs main in the interpreter: 0, or -1
 * when the program does not translate or does not exit.
 */
static int
run_program(
	const char *source,
	enum fe_standard standard,
	int *exit_status)
{
	struct fe_test_unit unit;
	struct ir_interp_options options;
	struct ir_interp_result result;
	int status;
	int outcome;

	*exit_status = -1;

	/* Translates the unit. */
	status = compile_standard(&unit, source, standard);
	if (status != 0)
		return -1;

	/* Runs main; only a normal exit counts. */
	ir_interp_options_init(&options);
	status = ir_interp_run(&unit.module, &options, &result);
	if (status != 0) {
		fe_test_close(&unit);
		return -1;
	}

	outcome = -1;
	if (result.status == IR_INTERP_EXIT) {
		*exit_status = result.exit_code & 255;
		outcome = 0;
	}

	ir_interp_result_free(&result);
	fe_test_close(&unit);

	/* Succeeded when main exited. */
	return outcome;
}

/*
 * Checks that the C23 program source runs and exits with expected.
 */
static void
check_run(
	const char *source,
	int expected)
{
	int exit_status;
	int status;

	status = run_program(source, FE_STD_C23, &exit_status);
	CHECK_I64(status, 0);
	if (status == 0)
		CHECK_I64(exit_status, expected);
}

/*
 * Finds the module symbol called name of a translated unit, or NULL.
 */
static const struct ir_symbol *
find_symbol(
	const struct fe_test_unit *unit,
	const char *name)
{
	uint32_t index;

	index = ir_symbol_find(&unit->module, name);
	if (index == IR_NONE)
		return NULL;

	/* Succeeded: the symbol. */
	return ir_symbol_at(&unit->module, index);
}

/*
 * Checks that the C23 static assertion of condition holds when errors is 0, and fails when it is 1.
 *
 * The same condition is asserted true and, negated, asserted false, so a
 * condition that is not evaluated at all is found out.
 */
static void
check_assertion(
	const char *condition,
	unsigned long errors)
{
	char source[512];

	/* The condition as written. */
	sprintf(source, "static_assert(%s);\n", condition);
	CHECK_U64(count_errors(source, FE_STD_C23), errors);

	/* Its negation gives the other result. */
	sprintf(source, "static_assert(!(%s));\n", condition);
	CHECK_U64(count_errors(source, FE_STD_C23), 1 - errors);
}

/*
 * Checks that the first token of source under standard has the kind, and the keyword when it is one.
 */
static void
check_first_token(
	const char *source,
	enum fe_standard standard,
	enum fe_token_kind kind,
	enum fe_keyword keyword)
{
	struct fe_test_unit unit;
	struct fe_token token;
	int status;

	status = open_lexer(&unit, source, standard);
	if (status != 0)
		return;

	/* The word is a keyword or a name as the standard says. */
	token = take(&unit);
	CHECK_U64(token.kind, kind);
	if (kind == FE_T_KEYWORD)
		CHECK_U64(token.keyword, keyword);

	fe_test_close(&unit);
}

/*
 * Runs the driver of the host build as cc with the option on a file holding source: its exit status, or -1 when the tools were not built.
 */
static int
driver_status(
	const char *standard_option,
	const char *source)
{
	char directory[256];
	char command[1024];
	char path[300];
	const char *host_bin;
	const char *temporary;
	FILE *file;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP driver_status: ZCC_HOST_BIN is not set\n");
		return -1;
	}

	/* A private directory holds the source and the object. */
	temporary = getenv("TMPDIR");
	if (temporary == NULL || temporary[0] == '\0')
		temporary = "/tmp";

	CHECK(strlen(temporary) + 40 < sizeof(directory));
	sprintf(directory, "%s/zcc-test-fe-c23-XXXXXX", temporary);
	CHECK(mkdtemp(directory) != NULL);

	sprintf(path, "%s/r.c", directory);
	file = fopen(path, "w");
	CHECK(file != NULL);
	if (file == NULL)
		return -1;

	fputs(source, file);
	fclose(file);

	/* Runs the driver in the directory. */
	CHECK(strlen(directory) + strlen(host_bin) + strlen(standard_option) + 100 < sizeof(command));
	sprintf(command, "cd '%s' && '%s/cc' --target x86_64 --sysroot /s -c %s r.c > out.txt 2> err.txt", directory, host_bin, standard_option);
	status = system(command);

	/* Succeeded: the exit status of the shell, which is the driver's. */
	if (status == -1)
		return -1;

	return (status >> 8) & 255;
}

/*
 * Checks that C23 is translated.
 *
 * Values referenced: [C23] 5.1.2.3.4 (a program that returns from main
 * with 0 ends successfully), 6.10.10.2 (the edition of C23 is 202311L, which
 * the options of the driver carry to the front end).
 */
static void
test_c23_translate_gate(void)
{
	int status;

	/* The smallest program has no error and runs. */
	CHECK_U64(count_errors("int main(void) { return 0; }\n", FE_STD_C23), 0);
	check_run("int main(void) { return 7; }\n", 7);

	/* The driver takes the standard to the front end: a C23 word is translated, and the same word is not a keyword before. */
	status = driver_status("-std=c23", "int r;\nint f(void) { return true; }\n");
	if (status != -1)
		CHECK_I64(status, 0);

	status = driver_status("-std=c17", "int r;\nint f(void) { return true; }\n");
	if (status != -1)
		CHECK(status != 0);
}

/*
 * Checks the C23 keyword spellings.
 *
 * Values referenced: [C23] 6.4.1 paragraph 1 and 3 (bool, true, false,
 * alignas, alignof, static_assert and thread_local are keywords, the spellings
 * with an underscore are alternatives), 6.7.2 (the alignment of double on
 * x86_64 is 8).
 */
static void
test_c23_keywords(void)
{
	struct fe_test_unit unit;
	const struct ir_symbol *symbol;
	int status;

	/* bool is the type _Bool, and true is its value 1. */
	status = open_unit(&unit, "bool b = true;\n", FE_TEST_NO_CODEGEN, FE_STD_C23);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		CHECK_STR(fe_test_type_of(&unit, "b"), "_Bool");
		fe_test_close(&unit);
	}

	check_run("bool b = true;\nint main(void) { return b; }\n", 1);

	/* alignas asks for an alignment of 8 for an int. */
	status = compile_standard(&unit, "alignas(8) int a;\n", FE_STD_C23);
	CHECK_I64(status, 0);
	if (status == 0) {
		symbol = find_symbol(&unit, "a");
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK_U64(symbol->align, 8);

		fe_test_close(&unit);
	}

	/* alignof gives the alignment, and its negation fails. */
	check_assertion("alignof(double) == 8", 0);

	/* static_assert is a declaration. */
	CHECK_U64(count_errors("static_assert(1);\n", FE_STD_C23), 0);
	CHECK_U64(count_errors("static_assert(1, \"message\");\n", FE_STD_C23), 0);

	/* thread_local is _Thread_local: the object is a thread-local one. */
	status = compile_standard(&unit, "thread_local static int t;\nint f(void) { return t; }\n", FE_STD_C23);
	CHECK_I64(status, 0);
	if (status == 0) {
		symbol = find_symbol(&unit, "t");
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK_I64(symbol->thread_local, 1);

		fe_test_close(&unit);
	}

	/* The old spellings are still keywords. */
	CHECK_U64(count_errors("_Bool b;\n_Alignas(8) int a;\n_Static_assert(_Alignof(char) == 1, \"a\");\n_Thread_local static int t;\n", FE_STD_C23), 0);

	/* Before C23 the new words are names: every one of them can be declared. */
	CHECK_U64(count_errors("int bool, true, false, alignas, alignof, static_assert, thread_local;\nint nullptr, typeof, typeof_unqual, constexpr, _BitInt, _Decimal32, _Decimal64, _Decimal128;\n", FE_STD_C17), 0);
	CHECK_U64(count_errors("int bool;\n", FE_STD_C17), 0);
	CHECK_U64(count_errors("int bool, true, false, alignas, alignof, static_assert, thread_local;\n", FE_STD_C99), 0);

	/* From C23 they are keywords, so the declaration of a name that is one is an error; one that may be a specifier after int leaves a declaration with no name, which only warns. */
	CHECK(count_errors("int bool;\n", FE_STD_C23) != 0);
	CHECK(count_errors("int true;\n", FE_STD_C23) != 0);
	CHECK(count_errors("int false;\n", FE_STD_C23) != 0);
	CHECK(count_errors("int alignof;\n", FE_STD_C23) != 0);
	CHECK(count_errors("int thread_local = 1;\n", FE_STD_C23) != 0);
	CHECK(count_errors("int nullptr;\n", FE_STD_C23) != 0);

	/* Keyword tokens: the spelling of each new keyword. */
	check_first_token("bool", FE_STD_C23, FE_T_KEYWORD, FE_KW_BOOL);
	check_first_token("true", FE_STD_C23, FE_T_KEYWORD, FE_KW_TRUE);
	check_first_token("false", FE_STD_C23, FE_T_KEYWORD, FE_KW_FALSE);
	check_first_token("alignas", FE_STD_C23, FE_T_KEYWORD, FE_KW_ALIGNAS);
	check_first_token("alignof", FE_STD_C23, FE_T_KEYWORD, FE_KW_ALIGNOF);
	check_first_token("static_assert", FE_STD_C23, FE_T_KEYWORD, FE_KW_STATIC_ASSERT);
	check_first_token("thread_local", FE_STD_C23, FE_T_KEYWORD, FE_KW_THREAD_LOCAL);
	check_first_token("nullptr", FE_STD_C23, FE_T_KEYWORD, FE_KW_NULLPTR);
	check_first_token("constexpr", FE_STD_C23, FE_T_KEYWORD, FE_KW_CONSTEXPR);
	check_first_token("_BitInt", FE_STD_C23, FE_T_KEYWORD, FE_KW_BITINT);
	check_first_token("_Decimal32", FE_STD_C23, FE_T_KEYWORD, FE_KW_DECIMAL32);
	check_first_token("_Decimal64", FE_STD_C23, FE_T_KEYWORD, FE_KW_DECIMAL64);
	check_first_token("_Decimal128", FE_STD_C23, FE_T_KEYWORD, FE_KW_DECIMAL128);
	check_first_token("bool", FE_STD_C17, FE_T_IDENT, FE_KW_NONE);
	check_first_token("true", FE_STD_C17, FE_T_IDENT, FE_KW_NONE);
	check_first_token("_Decimal64", FE_STD_C17, FE_T_IDENT, FE_KW_NONE);
	check_first_token("nullptr", FE_STD_C17, FE_T_IDENT, FE_KW_NONE);
}

/*
 * Checks the type of true and false.
 *
 * Values referenced: [C23] 6.4.4.6 paragraph 3 (true and false are constants
 * of type bool with the values 1 and 0), 6.3.1.1 paragraph 2 (a bool promotes
 * to int), 6.5.1.1 (a generic selection takes the type of its controlling
 * expression), 6.2.5 (bool has the size of one byte on x86_64).
 */
static void
test_true_false_type(void)
{
	/* The type is bool, not int. */
	check_run("int main(void) { return _Generic(true, bool: 1, int: 2); }\n", 1);
	check_run("int main(void) { return _Generic(false, bool: 5, int: 6); }\n", 5);

	/* An operand of arithmetic is promoted to int. */
	check_run("int main(void) { return _Generic(false + 0, int: 1, default: 2); }\n", 1);
	check_run("int main(void) { return _Generic(-true, int: 3, default: 4); }\n", 3);

	/* The size is that of bool. */
	check_run("int main(void) { return sizeof(true); }\n", 1);
	check_run("int main(void) { return sizeof(false) + sizeof(bool); }\n", 2);

	/* The values are 1 and 0. */
	check_run("int main(void) { return true; }\n", 1);
	check_run("int main(void) { return false; }\n", 0);
	check_run("int main(void) { return true + true + true; }\n", 3);
	check_assertion("true == 1 && false == 0", 0);

	/* They are constants of any constant expression. */
	CHECK_U64(count_errors("int a[true + 1];\n_Static_assert(sizeof(a) == 2 * sizeof(int), \"length\");\n", FE_STD_C23), 0);
	check_run("int main(void) { bool b = true; b = !b; return b; }\n", 0);
}

/*
 * Checks binary integer constants.
 *
 * Values referenced: [C23] 6.4.4.2 paragraph 1 (the prefix 0b or 0B and the
 * digits 0 and 1), paragraph 6 (a binary constant without a suffix has the
 * first of int, unsigned int, long int, unsigned long int, long long int and
 * unsigned long long int that holds its value; with u the first of the
 * unsigned types), 6.2.5 (int is 32 bits and long 64 bits on x86_64), Annex
 * J.5 of C17 (binary constants are a common extension).
 */
static void
test_binary_constants(void)
{
	unsigned long errors;
	unsigned long warnings;

	/* Values and types of the binary constants. */
	check_assertion("0b101 == 5", 0);
	check_assertion("0B1111'1111 == 255", 0);
	check_assertion("0b0 == 0 && 0b1 == 1 && 0b10 == 2", 0);
	check_assertion("_Generic(0b101, int: 1, default: 0)", 0);

	/* 32 ones do not fit in int, so the type is unsigned int. */
	check_assertion("_Generic(0b11111111111111111111111111111111, unsigned int: 1, default: 0)", 0);
	check_assertion("0b11111111111111111111111111111111 == 4294967295u", 0);

	/* 31 ones are the largest int. */
	check_assertion("_Generic(0b1111111111111111111111111111111, int: 1, default: 0)", 0);

	/* A 1 and thirty-two zeros (2 to the 32) is a long. */
	check_assertion("_Generic(0b100000000000000000000000000000000, long: 1, default: 0)", 0);

	/* 2 to the 63 does not fit in long, so it is unsigned long. */
	check_assertion("_Generic(0b1000000000000000000000000000000000000000000000000000000000000000, unsigned long: 1, default: 0)", 0);

	/* The suffixes. */
	check_assertion("_Generic(0b1u, unsigned int: 1, default: 0)", 0);
	check_assertion("_Generic(0b1L, long: 1, default: 0)", 0);
	check_assertion("_Generic(0b1ul, unsigned long: 1, default: 0)", 0);
	check_assertion("_Generic(0b1ll, long long: 1, default: 0)", 0);

	/* Used as a value at run time. */
	check_run("int main(void) { return 0b1010; }\n", 10);

	/* A binary constant is an extension before C23: -pedantic warns once, and without it nothing is said. */
	count_diagnostics("int x = 0b101;\nint y = 0b11;\n", FE_STD_C17, FE_TEST_PEDANTIC, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 1);

	count_diagnostics("int x = 0b101;\n", FE_STD_C17, 0, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 0);

	count_diagnostics("int x = 0b101;\n", FE_STD_C99, FE_TEST_PEDANTIC, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 1);

	/* In C23 it is standard, so there is nothing to say. */
	count_diagnostics("int x = 0b101;\n", FE_STD_C23, FE_TEST_PEDANTIC, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 0);

	/* A digit that is not 0 or 1, an empty constant and a bad suffix are errors. */
	CHECK_U64(count_errors("int x = 0b2;\n", FE_STD_C23), 1);
	CHECK_U64(count_errors("int x = 0b12;\n", FE_STD_C23), 1);
	CHECK_U64(count_errors("int x = 0b;\n", FE_STD_C23), 1);
	CHECK_U64(count_errors("int x = 0b1q;\n", FE_STD_C23), 1);

	/* The binary constant has no exponent letter: e is a suffix error, not a floating constant. */
	CHECK_U64(count_errors("int x = 0b1e1;\n", FE_STD_C23), 1);
}

/*
 * Checks digit separators in constants.
 *
 * Values referenced: [C23] 6.4.4.2 paragraph 1 (a digit separator is written
 * between two digits of a digit sequence, in decimal, octal, hexadecimal and
 * binary constants), 6.4.4.3 paragraph 1 (in the digit sequences of a
 * floating constant, the fractional part, the exponent and the hexadecimal
 * digits), 6.4.4.2 paragraph 2 (the separator does not change the value).
 */
static void
test_digit_separators(void)
{
	/* The value is that of the digits alone. */
	check_assertion("1'000'000 == 1000000", 0);
	check_assertion("0x1'2'3'4AB'C'D == 0x1234ABCD", 0);
	check_assertion("0'7'7 == 63", 0);
	check_assertion("0b1'0'1 == 5", 0);
	check_assertion("1'2 == 12", 0);

	/* A decimal floating constant: 10.50, whose hundredfold is 1050 (a product of floating constants is not an integer constant expression, so the program runs). */
	check_run("int main(void) { return (int)(1'0.5'0 * 100) == 1050; }\n", 1);

	/* A hexadecimal floating constant: 16 times 2 to the 10 is 16384. */
	check_assertion("(int)0x1'0p1'0 == 16384", 0);

	/* 10 times 10 to the 10 is 100000000000. */
	check_assertion("(long)1'0e1'0 == 100000000000L", 0);

	/* The separator is in the fractional digits and in the integral digits of a hexadecimal fraction. */
	check_run("int main(void) { return (int)(0x1.8'0p1 * 4) == 12; }\n", 1);
	check_run("int main(void) { return (int)(1.2'5 * 4) == 5; }\n", 1);

	/* A constant with separators is usable at run time. */
	check_run("int main(void) { return 1'0'0; }\n", 100);

	/* A separator that has no digit on one of its sides is an error. */
	CHECK_U64(count_errors("int x = 0x'1;\n", FE_STD_C23), 1);
	CHECK_U64(count_errors("int x = 1'u;\n", FE_STD_C23), 1);
	CHECK_U64(count_errors("int x = 0b'1;\n", FE_STD_C23), 1);
	CHECK_U64(count_errors("double x = 1.'5;\n", FE_STD_C23), 1);
	CHECK(count_errors("double x = 1'.5;\n", FE_STD_C23) != 0);
	CHECK_U64(count_errors("double x = 1e'5;\n", FE_STD_C23), 1);
	CHECK_U64(count_errors("double x = 0x1p'3;\n", FE_STD_C23), 1);

	/* The exponent of a hexadecimal constant has decimal digits, so a letter is not a digit there. */
	CHECK_U64(count_errors("double x = 0x1p1'a;\n", FE_STD_C23), 1);

	/* A hexadecimal digit before the exponent letter may be a letter. */
	CHECK_U64(count_errors("int x = 0xA'b;\n", FE_STD_C23), 0);

	/* The messages tell what is wrong. */
	CHECK_I64(diagnostics_have("int x = 0x'1;\n", FE_STD_C23, "invalid digit separator in an integer constant"), 1);
	CHECK_I64(diagnostics_have("double x = 1.'5;\n", FE_STD_C23, "invalid digit separator in a floating constant"), 1);
}

/*
 * Checks u8 character constants.
 *
 * Values referenced: [C23] 6.4.4.5 paragraph 9 (an escape of a u8 constant
 * is in the range of char8_t, 0 to 255), paragraph 10 (a u8 constant has one
 * character whose value is one code unit), paragraph 12 (a UTF-8 character
 * constant has type char8_t, which is unsigned char: 7.30 paragraph 3, and
 * its value is the code point when it fits, else the escape's value);
 * the code point of a is 61 in hexadecimal.
 */
static void
test_u8_char_constants(void)
{
	/* The value and the type of a constant of one code unit. */
	check_assertion("u8'a' == 0x61", 0);
	check_assertion("_Generic(u8'a', unsigned char: 1, default: 0)", 0);
	check_assertion("sizeof(u8'a') == 1", 0);

	/* An escape is a code unit as it is, 0 to 255, and the type does not widen it into a negative value. */
	check_assertion("u8'\\xff' == 255", 0);
	check_assertion("u8'\\377' == 255", 0);
	check_assertion("u8'\\0' == 0", 0);
	check_assertion("u8'\\n' == 10", 0);
	check_assertion("u8'\\x7f' == 127", 0);

	/* The unsigned type promotes by value. */
	check_run("int main(void) { return u8'\\xff' == 255; }\n", 1);

	/* A character of two code units does not fit. */
	CHECK_U64(count_errors("int x = u8'\xC3\xA9';\n", FE_STD_C23), 1);
	CHECK_I64(diagnostics_have("int x = u8'\xC3\xA9';\n", FE_STD_C23, "does not fit in one UTF-8 code unit"), 1);
	CHECK_U64(count_errors("int x = u8'\\u00e9';\n", FE_STD_C23), 1);

	/* Two characters are not one. */
	CHECK_U64(count_errors("int x = u8'ab';\n", FE_STD_C23), 1);
	CHECK_I64(diagnostics_have("int x = u8'ab';\n", FE_STD_C23, "more than one character"), 1);

	/* An octal escape above 255 is out of range, and an empty constant has no value. */
	CHECK_U64(count_errors("int x = u8'\\400';\n", FE_STD_C23), 1);
	CHECK_U64(count_errors("int x = u8'';\n", FE_STD_C23), 1);

	/* A plain constant of the same text is still an int. */
	check_assertion("_Generic('a', int: 1, default: 0)", 0);
}

/*
 * Checks the element type of u8 strings.
 *
 * Values referenced: [C23] 6.4.5 paragraph 6 (the elements of a UTF-8 string
 * literal have type char8_t, which is unsigned char: 7.30 paragraph 3), 6.7.11
 * paragraph 15 (an array of character type may be initialized by a character
 * string literal or a UTF-8 string literal), UTF-8 of U+00E9 is C3 A9, [C17]
 * 6.4.5 paragraph 6 (the elements of a u8 literal are char before C23).
 */
static void
test_u8_string_type(void)
{
	struct fe_test_unit unit;
	struct fe_token token;
	unsigned long errors;
	unsigned long warnings;
	int status;

	/* The element is an unsigned char, so the first selection wins. */
	check_assertion("_Generic(u8\"x\"[0], unsigned char: 1, char: 2) == 1", 0);
	check_assertion("_Generic(u8\"x\", unsigned char *: 1, default: 0)", 0);
	check_assertion("sizeof(u8\"ab\") == 3", 0);
	check_assertion("sizeof(u8\"\") == 1", 0);

	/* The bytes of the string are those of UTF-8, and the array takes its length from them. */
	check_run("unsigned char a[] = u8\"\xC3\xA9\";\nint main(void) { return sizeof(a) == 3 && a[0] == 0xC3 && a[1] == 0xA9 && a[2] == 0 ? 7 : 1; }\n", 7);
	check_run("unsigned char a[] = u8\"\\u00e9\";\nint main(void) { return sizeof(a) == 3 && a[0] == 0xC3 && a[1] == 0xA9 && a[2] == 0 ? 7 : 1; }\n", 7);

	/* Any array of a character type takes a u8 string: a plain char one too. */
	check_run("int main(void) { char c[] = u8\"x\"; return sizeof(c) == 2 && c[0] == 'x' && c[1] == 0 ? 5 : 1; }\n", 5);
	CHECK_U64(count_errors("char c[] = u8\"x\";\n", FE_STD_C23), 0);
	CHECK_U64(count_errors("signed char c[] = u8\"x\";\nunsigned char d[2] = u8\"y\";\n", FE_STD_C23), 0);

	/* A wide element does not take it. */
	CHECK_U64(count_errors("int c[] = u8\"x\";\n", FE_STD_C23), 1);

	/* The string joined to a plain one keeps its prefix, so its elements are unsigned. */
	check_assertion("_Generic(u8\"a\" \"b\", unsigned char *: 1, default: 0)", 0);

	/* The lexer holds the bytes of the string: C3 A9 and the terminator. */
	status = open_lexer(&unit, "u8\"\xC3\xA9\"", FE_STD_C23);
	if (status == 0) {
		token = take(&unit);
		CHECK_U64(token.kind, FE_T_STRING);
		CHECK_U64(token.char_kind, FE_CHAR_UTF8);
		CHECK_U64(token.element_size, 1);
		CHECK_U64(token.element_count, 3);
		if (token.element_count == 3) {
			CHECK_U64(token.bytes[0], 0xC3);
			CHECK_U64(token.bytes[1], 0xA9);
			CHECK_U64(token.bytes[2], 0);
		}

		fe_test_close(&unit);
	}

	/* A pointer to char is not a pointer to unsigned char: the initialization is a warning, not an error (the constraint of simple assignment is diagnosed). */
	count_diagnostics("char *p = u8\"x\";\n", FE_STD_C23, 0, &errors, &warnings);
	CHECK_U64(errors + warnings, 1);
	CHECK_I64(diagnostics_have("char *p = u8\"x\";\n", FE_STD_C23, "from 'pointer to unsigned char' to 'pointer to char'"), 1);
	CHECK_U64(errors, 0);

	/* Before C23 the elements are char, so the same line is clean and the selection picks char. */
	count_diagnostics("char *p = u8\"x\";\n", FE_STD_C17, 0, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 0);
	CHECK_U64(count_errors("_Static_assert(_Generic(u8\"x\"[0], char: 2, default: 1) == 2, \"c17\");\n", FE_STD_C17), 0);
}

/*
 * Checks the u character constant that needs two code units.
 *
 * Values referenced: [C23] 6.4.4.5 paragraph 10 (the value of a UTF-16
 * constant shall be representable with one code unit), [C17] 6.4.4.4
 * paragraph 11 (the first surrogate is kept); RFC 2781 clause 2.1 (U+1F600
 * is the surrogate pair D83D DE00); the code point of e acute is E9.
 */
static void
test_utf16_char_constraint(void)
{
	unsigned long errors;
	unsigned long warnings;

	/* A character above FFFF is an error in C23. */
	CHECK_U64(count_errors("int x = u'\\U0001F600';\n", FE_STD_C23), 1);
	CHECK_I64(diagnostics_have("int x = u'\\U0001F600';\n", FE_STD_C23, "does not fit in one char16_t code unit"), 1);

	/* In C17 it is a warning, and the value is the first surrogate. */
	count_diagnostics("_Static_assert(u'\\U0001F600' == 0xD83D, \"surrogate\");\n", FE_STD_C17, 0, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 1);

	/* A character that fits is fine, and so is a U constant of any code point. */
	CHECK_U64(count_errors("_Static_assert(u'\\u00e9' == 0xE9, \"e acute\");\n", FE_STD_C23), 0);
	CHECK_U64(count_errors("_Static_assert(U'\\U0001F600' == 0x1F600, \"U\");\n", FE_STD_C23), 0);
	CHECK_U64(count_errors("_Static_assert(u'\\uFFFF' == 0xFFFF, \"edge\");\n", FE_STD_C23), 0);

	/* Two characters are an error too. */
	CHECK_U64(count_errors("int x = u'ab';\n", FE_STD_C23), 1);
}

/*
 * Checks the universal character names below 00A0 in constants and literals.
 *
 * Values referenced: [C23] 6.4.3 paragraph 2 (only D800 to DFFF and the
 * values above 10FFFF are forbidden everywhere; the control characters and
 * the basic character set only outside a character constant or string
 * literal); [C17] 6.4.3 paragraph 2 (no value below 00A0 other than 0024,
 * 0040 and 0060).
 */
static void
test_ucn_basic_in_literals(void)
{
	/* In C23 a name of the basic set or a control character stands for its code point inside a constant or literal. */
	CHECK_U64(count_errors("_Static_assert(u'\\u0041' == 0x41, \"u\");\n", FE_STD_C23), 0);
	CHECK_U64(count_errors("_Static_assert(U'\\U00000041' == 'A', \"U\");\n", FE_STD_C23), 0);
	CHECK_U64(count_errors("_Static_assert('\\u0041' == 'A', \"plain\");\n", FE_STD_C23), 0);
	CHECK_U64(count_errors("_Static_assert(u8'\\u007F' == 0x7F, \"u8\");\n", FE_STD_C23), 0);
	CHECK_U64(count_errors("_Static_assert(L'\\u0000' == 0, \"L\");\n", FE_STD_C23), 0);
	CHECK_U64(count_errors("_Static_assert(sizeof(\"\\u0000\\u0024\\u007F\\u009F\") == 6, \"bytes\");\n", FE_STD_C23), 0);
	check_run("int main(void) { const char *p = \"\\u0041\\u0009\\u0080\"; return p[0] == 'A' && p[1] == '\\t' && (unsigned char)p[2] == 0xC2 && (unsigned char)p[3] == 0x80 && p[4] == 0 ? 7 : 1; }\n", 7);

	/* The surrogates and the values above 10FFFF stay errors in C23. */
	CHECK_U64(count_errors("int x = U'\\uDFFF';\n", FE_STD_C23), 1);
	CHECK_U64(count_errors("char *s = \"\\U00110000\";\n", FE_STD_C23), 1);

	/* Outside a literal C23 forbids every name below 00A0, $ included. */
	CHECK_U64(count_errors("int a\\u0041;\n", FE_STD_C23), 1);
	CHECK_I64(diagnostics_have("int a\\u0024;\n", FE_STD_C23, "universal character name \\u0024 is not allowed"), 1);

	/* Before C23 a name below 00A0 other than $, @ and ` is an error in a literal too. */
	CHECK_U64(count_errors("char *s = \"\\u0041\";\n", FE_STD_C17), 1);
	CHECK_U64(count_errors("int x = u'\\u0041';\n", FE_STD_C17), 1);
	CHECK_I64(diagnostics_have("int x = U'\\u0000';\n", FE_STD_C17, "universal character name \\u0000 is not allowed"), 1);
	CHECK_U64(count_errors("int a\\u0024;\n", FE_STD_C17), 0);
}

/*
 * Checks static assertions without a message.
 *
 * Values referenced: [C23] 6.7.12 paragraph 1 (the string literal is
 * optional), paragraph 2 (the expression is an integer constant expression,
 * and a zero value is a constraint violation that is diagnosed); [C17]
 * 6.7.10 (the string literal is required); sizeof(int) is 4 on x86_64.
 */
static void
test_static_assert_one_arg(void)
{
	unsigned long errors;
	unsigned long warnings;

	/* A true condition and a false one. */
	CHECK_U64(count_errors("static_assert(sizeof(int) == 4);\n", FE_STD_C23), 0);
	CHECK_U64(count_errors("static_assert(0);\n", FE_STD_C23), 1);
	CHECK_U64(count_errors("static_assert(sizeof(int) == 8);\n", FE_STD_C23), 1);

	/* A failed assertion without a message says so, and the message is not named. */
	CHECK_I64(diagnostics_have("static_assert(0);\n", FE_STD_C23, "static assertion failed"), 1);
	CHECK_I64(diagnostics_have("static_assert(0);\n", FE_STD_C23, "static assertion failed:"), 0);

	/* A failed assertion with a message names it. */
	CHECK_I64(diagnostics_have("static_assert(0, \"boom\");\n", FE_STD_C23, "static assertion failed: boom"), 1);

	/* The old spelling takes both forms. */
	CHECK_U64(count_errors("_Static_assert(1);\n", FE_STD_C23), 0);
	CHECK_U64(count_errors("_Static_assert(0);\n", FE_STD_C23), 1);

	/* In a block and in a structure. */
	CHECK_U64(count_errors("void f(void) { static_assert(1); static_assert(0); }\n", FE_STD_C23), 1);
	CHECK_U64(count_errors("struct S { int a; static_assert(1); int b; };\n", FE_STD_C23), 0);

	/* A condition that is not constant is still an error, and a missing parenthesis is one. */
	CHECK_U64(count_errors("int n;\nstatic_assert(n);\n", FE_STD_C23), 1);
	CHECK_U64(count_errors("static_assert(1;\n", FE_STD_C23), 1);
	CHECK_U64(count_errors("static_assert(1,);\n", FE_STD_C23), 1);

	/* The assertion is an extension before C23: -pedantic warns once. */
	count_diagnostics("_Static_assert(1);\n_Static_assert(1);\n", FE_STD_C17, FE_TEST_PEDANTIC, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 1);

	count_diagnostics("_Static_assert(1);\n", FE_STD_C17, 0, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 0);

	/* The form with a message is not an extension of C17. */
	count_diagnostics("_Static_assert(1, \"m\");\n", FE_STD_C17, FE_TEST_PEDANTIC, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 0);

	/* C17 does not know the new spelling. */
	CHECK(count_errors("static_assert(1);\n", FE_STD_C17) != 0);
}

/*
 * Checks the refusal of decimal floating types.
 *
 * Values referenced: [C23] 6.7.3.1 paragraph 3 (a decimal floating type shall
 * not be used when the implementation does not support it), 6.4.4.3
 * paragraph 1 (the suffixes df, dd, dl, DF, DD and DL), 6.10.10.4 (the
 * support is conditional).
 */
static void
test_decimal_float_rejected(void)
{
	/* A type that is not supported is one error. */
	CHECK_U64(count_errors("_Decimal64 d;\n", FE_STD_C23), 1);
	CHECK_U64(count_errors("_Decimal32 d;\n", FE_STD_C23), 1);
	CHECK_U64(count_errors("_Decimal128 d;\n", FE_STD_C23), 1);
	CHECK_I64(diagnostics_have("_Decimal64 d;\n", FE_STD_C23, "decimal floating types are not supported"), 1);

	/* Where a type name stands: a cast, a sizeof and a parameter. */
	CHECK_U64(count_errors("int f(void) { return (int)(_Decimal64)1; }\n", FE_STD_C23), 1);
	CHECK_U64(count_errors("unsigned long n = sizeof(_Decimal32);\n", FE_STD_C23), 1);
	CHECK_U64(count_errors("void g(_Decimal128 p);\n", FE_STD_C23), 1);

	/* A constant with the suffix of a decimal type. */
	CHECK_U64(count_errors("double x = 1.0dd;\n", FE_STD_C23), 1);
	CHECK_U64(count_errors("double x = 1.0df;\n", FE_STD_C23), 1);
	CHECK_U64(count_errors("double x = 1.0DL;\n", FE_STD_C23), 1);
	CHECK_U64(count_errors("double x = 1e5DD;\n", FE_STD_C23), 1);
	CHECK_I64(diagnostics_have("double x = 1.0dd;\n", FE_STD_C23, "decimal floating constants are not supported"), 1);

	/* A suffix that mixes the cases is not a suffix of any kind, and it is told as an invalid constant. */
	CHECK_U64(count_errors("double x = 1.0dD;\n", FE_STD_C23), 1);
	CHECK_I64(diagnostics_have("double x = 1.0dD;\n", FE_STD_C23, "invalid floating constant"), 1);

	/* A constant that is wrong in another way is not named as a decimal one. */
	CHECK_I64(diagnostics_have("double x = 1.0fdd;\n", FE_STD_C23, "invalid floating constant"), 1);

	/* The binary suffixes are fine. */
	CHECK_U64(count_errors("double x = 1.0; float y = 1.0f; long double z = 1.0l; long double w = 1.0L;\n", FE_STD_C23), 0);

	/* Before C23 the words are names. */
	CHECK_U64(count_errors("int _Decimal64;\n", FE_STD_C17), 0);
	CHECK_U64(count_errors("int _Decimal32, _Decimal128;\n", FE_STD_C99), 0);
}

/*
 * Checks the typeof keyword spellings.
 *
 * Values referenced: [C23] 6.4.1 paragraph 1 (typeof and typeof_unqual are
 * keywords); the spellings with two underscores are reserved names that
 * every standard accepts here as extensions.
 */
static void
test_typeof_spelling_ext(void)
{
	/* Keywords in C23. */
	check_first_token("typeof", FE_STD_C23, FE_T_KEYWORD, FE_KW_TYPEOF);
	check_first_token("typeof_unqual", FE_STD_C23, FE_T_KEYWORD, FE_KW_TYPEOF_UNQUAL);
	check_first_token("__typeof__", FE_STD_C23, FE_T_KEYWORD, FE_KW_TYPEOF);
	check_first_token("__typeof", FE_STD_C23, FE_T_KEYWORD, FE_KW_TYPEOF);
	check_first_token("__typeof_unqual__", FE_STD_C23, FE_T_KEYWORD, FE_KW_TYPEOF_UNQUAL);
	check_first_token("__typeof_unqual", FE_STD_C23, FE_T_KEYWORD, FE_KW_TYPEOF_UNQUAL);

	/* In C17 typeof is a name and the reserved spellings are keywords. */
	check_first_token("typeof", FE_STD_C17, FE_T_IDENT, FE_KW_NONE);
	check_first_token("typeof_unqual", FE_STD_C17, FE_T_IDENT, FE_KW_NONE);
	check_first_token("__typeof__", FE_STD_C17, FE_T_KEYWORD, FE_KW_TYPEOF);
	check_first_token("__typeof", FE_STD_C17, FE_T_KEYWORD, FE_KW_TYPEOF);
	check_first_token("__typeof_unqual__", FE_STD_C17, FE_T_KEYWORD, FE_KW_TYPEOF_UNQUAL);
	check_first_token("__typeof_unqual", FE_STD_C17, FE_T_KEYWORD, FE_KW_TYPEOF_UNQUAL);
	check_first_token("__typeof__", FE_STD_C89, FE_T_KEYWORD, FE_KW_TYPEOF);

	/* typeof is a name where it is not a keyword, so a declaration of it reads. */
	CHECK_U64(count_errors("int typeof;\n", FE_STD_C17), 0);
}

/*
 * Checks the :: token.
 *
 * Values referenced: [C23] 6.4.6 paragraph 1 (:: is a punctuator); before
 * C23 the two colons are two punctuators.
 */
static void
test_coloncolon_token(void)
{
	struct fe_test_unit unit;
	struct fe_token token;
	int status;

	/* One token between two names. */
	status = open_lexer(&unit, "a::b", FE_STD_C23);
	if (status == 0) {
		token = take(&unit);
		CHECK_U64(token.kind, FE_T_IDENT);
		token = take(&unit);
		CHECK_U64(token.kind, FE_T_PUNCT);
		CHECK_U64(token.punct, FE_P_COLONCOLON);
		token = take(&unit);
		CHECK_U64(token.kind, FE_T_IDENT);
		token = take(&unit);
		CHECK_U64(token.kind, FE_T_EOF);
		fe_test_close(&unit);
	}

	/* A colon with a space is two colons, and a single colon stays one. */
	status = open_lexer(&unit, "a : : b ?c:d", FE_STD_C23);
	if (status == 0) {
		token = take(&unit);
		token = take(&unit);
		CHECK_U64(token.punct, FE_P_COLON);
		token = take(&unit);
		CHECK_U64(token.punct, FE_P_COLON);
		token = take(&unit);
		token = take(&unit);
		CHECK_U64(token.punct, FE_P_QUESTION);
		token = take(&unit);
		token = take(&unit);
		CHECK_U64(token.punct, FE_P_COLON);
		fe_test_close(&unit);
	}

	/* Before C23 the two colons are two tokens. */
	status = open_lexer(&unit, "a::b", FE_STD_C17);
	if (status == 0) {
		token = take(&unit);
		token = take(&unit);
		CHECK_U64(token.punct, FE_P_COLON);
		token = take(&unit);
		CHECK_U64(token.punct, FE_P_COLON);
		token = take(&unit);
		CHECK_U64(token.kind, FE_T_IDENT);
		fe_test_close(&unit);
	}
}

/*
 * Checks the extension diagnostics of C23.
 *
 * Values referenced: [C23] 6.9 paragraph 1 (a translation unit has at least
 * one external declaration, so an empty one stays an extension), 6.4.4.2 and
 * 6.7.12 (binary constants and the assertion without a message are standard),
 * 6.8.3p1 (a label is a block item, so a declaration or the end of the block
 * may follow it).
 */
static void
test_c23_extension_table(void)
{
	static const char labels[] = "void f(int x) { switch (x) { case 1: int y; y = x; (void)y; break; default: int z; z = x; (void)z; l: } if (x) goto l; }\n";
	unsigned long errors;
	unsigned long warnings;

	/* Binary constants and the assertion without a message are in the language. */
	count_diagnostics("int x = 0b101;\nstatic_assert(1);\n_Static_assert(1);\n", FE_STD_C23, FE_TEST_PEDANTIC, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 0);

	/* Nor are bool, true, long long or the inline word extensions. */
	count_diagnostics("bool b = true;\nlong long l;\ninline int f(void) { return 0; }\n", FE_STD_C23, FE_TEST_PEDANTIC, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 0);

	/* A label may stand before a declaration or the end of its block, which is an extension of the earlier revisions. */
	count_diagnostics(labels, FE_STD_C23, FE_TEST_PEDANTIC, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 0);
	count_diagnostics(labels, FE_STD_C17, FE_TEST_PEDANTIC, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 2);
	count_diagnostics(labels, FE_STD_C89, FE_TEST_PEDANTIC, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 2);
	count_diagnostics(labels, FE_STD_C17, 0, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 0);

	/* A label before a statement, another label or a statement of attributes is no extension. */
	count_diagnostics("void f(int x) { switch (x) { case 1: case 2: x++; __attribute__((fallthrough)); case 3: __attribute__((fallthrough)); default: ; } }\n", FE_STD_C17, FE_TEST_PEDANTIC, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 0);

	/* An empty translation unit is an extension of C23 too. */
	count_diagnostics("", FE_STD_C23, FE_TEST_PEDANTIC, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 1);

	/* Without -pedantic the empty unit is accepted silently. */
	count_diagnostics("", FE_STD_C23, 0, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 0);
}

/*
 * Checks that the diagnostics name the boolean type as the standard spells it.
 *
 * Values referenced: [C23] 6.4.1 paragraph 3 (bool is the spelling of _Bool in
 * C23); the words of a type are those fe_type_print writes.
 */
static void
test_bool_diagnostic_name(void)
{
	/* A conversion between pointers names both types. */
	CHECK_I64(diagnostics_have("bool *p;\nint *q = p;\n", FE_STD_C23, "from 'pointer to bool' to 'pointer to int'"), 1);
	CHECK_I64(diagnostics_have("int *p;\nbool *q = p;\n", FE_STD_C23, "from 'pointer to int' to 'pointer to bool'"), 1);
	CHECK_I64(diagnostics_have("_Bool *p;\nint *q = p;\n", FE_STD_C17, "from 'pointer to _Bool' to 'pointer to int'"), 1);
	CHECK_I64(diagnostics_have("_Bool *p;\nint *q = p;\n", FE_STD_C23, "from 'pointer to bool' to 'pointer to int'"), 1);

	/* A word that only starts like the type is not changed, and a qualifier or a list of parameters is between words. */
	CHECK_I64(diagnostics_have("const bool *p;\nint *q = p;\n", FE_STD_C23, "from 'pointer to const bool' to 'pointer to int'"), 1);
	CHECK_I64(diagnostics_have("bool (*f)(bool, int);\nint *q = f;\n", FE_STD_C23, "from 'pointer to function(bool, int) returning bool' to 'pointer to int'"), 1);
	CHECK_I64(diagnostics_have("struct _Boolean { int a; };\nstruct _Boolean *p;\nint *q = p;\n", FE_STD_C23, "from 'pointer to struct _Boolean' to 'pointer to int'"), 1);

	/* The type as the last parameter of a list, with a parenthesis after it. */
	CHECK_I64(diagnostics_have("void (*f)(bool);\nint *q = f;\n", FE_STD_C23, "from 'pointer to function(bool) returning void' to 'pointer to int'"), 1);
	CHECK_I64(diagnostics_have("void (*f)(_Bool);\nint *q = f;\n", FE_STD_C17, "from 'pointer to function(_Bool) returning void' to 'pointer to int'"), 1);

	/* A tag that has the letters of the type inside or after them is a name. */
	CHECK_I64(diagnostics_have("struct x_Bool { int a; };\nstruct x_Bool *p;\nint *q = p;\n", FE_STD_C23, "from 'pointer to struct x_Bool' to 'pointer to int'"), 1);
	CHECK_I64(diagnostics_have("struct _Boolx { int a; };\nstruct _Boolx *p;\nint *q = p;\n", FE_STD_C23, "from 'pointer to struct _Boolx' to 'pointer to int'"), 1);
	CHECK_I64(diagnostics_have("struct _Booz { int a; };\nstruct _Booz *p;\nint *q = p;\n", FE_STD_C23, "from 'pointer to struct _Booz' to 'pointer to int'"), 1);
	CHECK_I64(diagnostics_have("struct _Booz { int a; };\nstruct _Booz **p;\nint *q = p;\n", FE_STD_C23, "from 'pointer to pointer to struct _Booz' to 'pointer to int'"), 1);

	/* The size of an incomplete array and of a function type. */
	CHECK_I64(diagnostics_have("extern bool a[];\nunsigned long n = sizeof(a);\n", FE_STD_C23, "size of incomplete type 'array[] of bool'"), 1);
	CHECK_I64(diagnostics_have("extern _Bool a[];\nunsigned long n = sizeof(a);\n", FE_STD_C17, "size of incomplete type 'array[] of _Bool'"), 1);
	CHECK_I64(diagnostics_have("unsigned long n = sizeof(bool(bool));\n", FE_STD_C23, "size of function type 'function(bool) returning bool'"), 1);
	CHECK_I64(diagnostics_have("unsigned long n = sizeof(_Bool(_Bool));\n", FE_STD_C17, "size of function type 'function(_Bool) returning _Bool'"), 1);

	/* The messages that name the type of one operand, of two operands and of an ordered comparison. */
	CHECK_I64(diagnostics_have("int f(bool b) { return *b; }\n", FE_STD_C23, "(have 'bool')"), 1);
	CHECK_I64(diagnostics_have("int f(int i, bool b) { return i[b]; }\n", FE_STD_C23, "(have 'int' and 'bool')"), 1);
	CHECK_I64(diagnostics_have("int f(int i, bool b) { return b[i]; }\n", FE_STD_C23, "(have 'bool' and 'int')"), 1);
	CHECK_I64(diagnostics_have("int f(void *v, bool *p) { return v < p; }\n", FE_STD_C23, "(have 'pointer to void' and 'pointer to bool')"), 1);
	CHECK_I64(diagnostics_have("int f(bool *p, void *v) { return p < v; }\n", FE_STD_C23, "(have 'pointer to bool' and 'pointer to void')"), 1);
	CHECK_I64(diagnostics_have("int f(bool b) { return *b; }\n", FE_STD_C17, "(have '_Bool')"), 0);
}

/*
 * Checks that a constant keeps its spelling as written and that the form of a rejected one is told.
 *
 * Values referenced: [C23] 6.4.4.2 and 6.4.4.3 (the digit separators and the
 * suffixes of the constants), 6.4.4.3 paragraph 1 (the decimal suffixes).
 */
static void
test_constant_spelling(void)
{
	struct fe_test_unit unit;
	struct fe_token token;
	unsigned long errors;
	unsigned long warnings;
	int status;

	/* The text of an integer, a decimal floating and a hexadecimal floating constant is the one written. */
	status = open_lexer(&unit, "1'000 1'0.5 0x1'0p1'0", FE_STD_C23);
	if (status == 0) {
		token = take(&unit);
		CHECK_U64(token.kind, FE_T_INT_CONST);
		CHECK_STR(token.spelling, "1'000");
		CHECK_U64(token.length, 5);
		CHECK_U64(token.int_value, 1000);
		token = take(&unit);
		CHECK_U64(token.kind, FE_T_FLOAT_CONST);
		CHECK_STR(token.spelling, "1'0.5");
		CHECK_U64(token.length, 5);
		token = take(&unit);
		CHECK_U64(token.kind, FE_T_FLOAT_CONST);
		CHECK_STR(token.spelling, "0x1'0p1'0");
		CHECK_U64(token.length, 9);
		fe_test_close(&unit);
	}

	/* A separator next to a letter that is no digit there is told as a separator. */
	CHECK_I64(diagnostics_have("double x = 0x1p1'a;\n", FE_STD_C23, "invalid digit separator in a floating constant"), 1);
	CHECK_I64(diagnostics_have("int x = 1'a;\n", FE_STD_C23, "invalid digit separator in an integer constant"), 1);
	CHECK_I64(diagnostics_have("int x = 0x1'g;\n", FE_STD_C23, "invalid digit separator in an integer constant"), 1);

	/* A number that starts with 0 and has an exponent is a floating constant, not a binary or octal one, and a cut-off exponent is a plain invalid constant. */
	check_run("int main(void) { return (int)07e1 == 70 && (int)0e1 == 0 && (int)0E2 == 0; }\n", 1);
	CHECK_I64(diagnostics_have("double x = 1e;\n", FE_STD_C23, "invalid floating constant"), 1);
	CHECK_I64(diagnostics_have("double x = 1e;\n", FE_STD_C23, "decimal floating constants are not supported"), 0);

	/* A binary constant with no digit and one with an exponent letter are told as what they are. */
	CHECK_I64(diagnostics_have("int x = 0b;\n", FE_STD_C23, "invalid integer constant"), 1);
	CHECK_I64(diagnostics_have("int x = 0b1e1;\n", FE_STD_C23, "invalid suffix"), 1);
	CHECK_I64(diagnostics_have("int x = 0B2;\n", FE_STD_C23, "invalid integer constant"), 1);

	/* Every spelling of the decimal suffixes is told, and before C23 they are plain invalid suffixes. */
	CHECK_I64(diagnostics_have("double x = 1.0dd;\n", FE_STD_C23, "decimal floating constants are not supported"), 1);
	CHECK_I64(diagnostics_have("double x = 1.0df;\n", FE_STD_C23, "decimal floating constants are not supported"), 1);
	CHECK_I64(diagnostics_have("double x = 1.0dl;\n", FE_STD_C23, "decimal floating constants are not supported"), 1);
	CHECK_I64(diagnostics_have("double x = 1.0DD;\n", FE_STD_C23, "decimal floating constants are not supported"), 1);
	CHECK_I64(diagnostics_have("double x = 1.0DF;\n", FE_STD_C23, "decimal floating constants are not supported"), 1);
	CHECK_I64(diagnostics_have("double x = 1.0DL;\n", FE_STD_C23, "decimal floating constants are not supported"), 1);
	CHECK_I64(diagnostics_have("double x = 1e5dd;\n", FE_STD_C23, "decimal floating constants are not supported"), 1);
	CHECK_I64(diagnostics_have("double x = 1.0dD;\n", FE_STD_C23, "decimal floating constants are not supported"), 0);
	CHECK_I64(diagnostics_have("double x = 1.0dd;\n", FE_STD_C17, "invalid floating constant"), 1);
	CHECK_I64(diagnostics_have("double x = 1.0dd;\n", FE_STD_C17, "decimal floating constants are not supported"), 0);

	/* A binary constant is told only where it is one: another number in -pedantic C17 is silent, and the prefix of either case is told once. */
	count_diagnostics("int x = 10;\nint y = 0x1b;\nint z = 0;\nint w = 07;\n", FE_STD_C17, FE_TEST_PEDANTIC, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 0);
	count_diagnostics("int x = 0B1;\n", FE_STD_C17, FE_TEST_PEDANTIC, &errors, &warnings);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 1);
	count_diagnostics("int x = 0b1;\n", FE_STD_C17, FE_TEST_PEDANTIC, &errors, &warnings);
	CHECK_U64(warnings, 1);
	count_diagnostics("int x = 1b;\n", FE_STD_C17, FE_TEST_PEDANTIC, &errors, &warnings);
	CHECK_U64(errors, 1);
	CHECK_U64(warnings, 0);

	/* A binary constant of 64 digits fits and one of 65 does not. */
	check_assertion("0b1111111111111111111111111111111111111111111111111111111111111111 == 18446744073709551615ul", 0);
	CHECK_U64(count_errors("unsigned long x = 0b10000000000000000000000000000000000000000000000000000000000000000;\n", FE_STD_C23), 1);
	CHECK_I64(diagnostics_have("unsigned long x = 0b10000000000000000000000000000000000000000000000000000000000000000;\n", FE_STD_C23, "is too large"), 1);

	/* After a missing comma the assertion is skipped, so the next declaration is read on its own. */
	CHECK_U64(count_errors("static_assert(1 2);\nint x = y;\n", FE_STD_C23), 2);
	CHECK_U64(count_errors("static_assert(1, 2);\nint x = y;\n", FE_STD_C23), 2);

	/* The error of a message that is no string is at the message. */
	CHECK_I64(diagnostics_have("static_assert(1, 2);\n", FE_STD_C23, ":1:18: error: expected a string literal in the static assertion"), 1);

	/* A message that is a wide string is accepted, and a failed assertion with it names no text of it. */
	CHECK_I64(diagnostics_have("static_assert(0, L\"w\");\n", FE_STD_C23, "failed: w"), 0);
	CHECK_U64(count_errors("static_assert(1, L\"w\");\n", FE_STD_C23), 0);
	CHECK_I64(diagnostics_have("static_assert(0, L\"w\");\n", FE_STD_C23, "static assertion failed:"), 1);
	CHECK_I64(diagnostics_have("static_assert(1, 2);\n", FE_STD_C23, "expected a string literal in the static assertion"), 1);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_c23_translate_gate();
	test_c23_keywords();
	test_true_false_type();
	test_binary_constants();
	test_digit_separators();
	test_u8_char_constants();
	test_u8_string_type();
	test_utf16_char_constraint();
	test_ucn_basic_in_literals();
	test_static_assert_one_arg();
	test_decimal_float_rejected();
	test_typeof_spelling_ext();
	test_coloncolon_token();
	test_c23_extension_table();
	test_bool_diagnostic_name();
	test_constant_spelling();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_c23");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
