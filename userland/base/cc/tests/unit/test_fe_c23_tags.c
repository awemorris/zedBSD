/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of C23 tags and enumerations: fixed underlying types,
 * values beyond int, tag redefinition and compatibility ([C23] 6.7.3.3,
 * 6.7.3.4, 6.2.7).
 *
 * Every expectation is worked out by hand from the text of the standard
 * (the numbering of N3220), not from another compiler.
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

static void use_standard(struct fe_test_unit *unit, enum fe_standard standard);
static void count_diagnostics(const char *source, enum fe_standard standard, unsigned long *errors, unsigned long *warnings);
static void print_diagnostics(const char *source, enum fe_standard standard);
static void check_errors(const char *source, enum fe_standard standard, unsigned long expected);
static void check_some_error(const char *source, enum fe_standard standard);
static void check_warnings(const char *source, enum fe_standard standard, unsigned long expected_errors, unsigned long expected_warnings);
static int run_program(const char *source, enum fe_standard standard, int *exit_status);
static void check_run_std(const char *source, enum fe_standard standard, int expected);
static void check_run(const char *source, int expected);

static void test_enum_fixed_underlying(void);
static void test_enum_fixed_errors(void);
static void test_enum_fixed_forward(void);
static void test_enum_bool_underlying(void);
static void test_enum_beyond_int(void);
static void test_enum_member_types_during(void);
static void test_tag_redefinition_same_scope(void);
static void test_tag_redefinition_mismatch(void);
static void test_tag_compatible_across_scopes(void);
static void test_tag_self_reference(void);
static void test_enum_regression_c17(void);
static void test_enum_packed(void);
static void test_enum_underlying_before_c23(void);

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
 * Parses source under standard with analysis and no code generation and reports how many errors and warnings it gave.
 */
static void
count_diagnostics(
	const char *source,
	enum fe_standard standard,
	unsigned long *errors,
	unsigned long *warnings)
{
	struct fe_test_unit unit;
	int status;

	*errors = 0;
	*warnings = 0;

	/* Opens the unit and parses it. */
	status = fe_test_open(&unit, "x86_64", source, FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	use_standard(&unit, standard);
	fe_test_parse(&unit);
	*errors = fe_test_error_count(&unit);
	*warnings = unit.diag.warning_count;
	fe_test_close(&unit);
}

/*
 * Prints the source and the diagnostics the front end gives it under standard, to help read a failure.
 */
static void
print_diagnostics(
	const char *source,
	enum fe_standard standard)
{
	struct fe_test_unit unit;
	char chunk[512];
	size_t count;
	int status;

	printf("  source: %s", source);

	/* Parses the source again. */
	status = fe_test_open(&unit, "x86_64", source, FE_TEST_NO_CODEGEN);
	if (status != 0)
		return;

	use_standard(&unit, standard);
	fe_test_parse(&unit);

	/* Reads back everything written to the diagnostics file and prints it. */
	fflush(unit.diag.stream);
	fseek(unit.diag.stream, 0, SEEK_SET);
	printf("  diagnostics:\n");
	for (;;) {
		count = fread(chunk, 1, sizeof(chunk) - 1, unit.diag.stream);
		if (count == 0)
			break;

		chunk[count] = 0;
		printf("%s", chunk);
	}

	fe_test_close(&unit);
}

/*
 * Checks that source gives exactly expected errors under standard.
 */
static void
check_errors(
	const char *source,
	enum fe_standard standard,
	unsigned long expected)
{
	unsigned long errors;
	unsigned long warnings;

	count_diagnostics(source, standard, &errors, &warnings);
	if (errors != expected)
		print_diagnostics(source, standard);

	CHECK_U64(errors, expected);
}

/*
 * Checks that source gives at least one error under standard: the rule is broken, and how many messages one break causes is not part of it.
 */
static void
check_some_error(
	const char *source,
	enum fe_standard standard)
{
	unsigned long errors;
	unsigned long warnings;

	count_diagnostics(source, standard, &errors, &warnings);
	if (errors == 0)
		print_diagnostics(source, standard);

	CHECK(errors >= 1);
}

/*
 * Checks that source gives exactly the errors and the warnings expected under standard.
 */
static void
check_warnings(
	const char *source,
	enum fe_standard standard,
	unsigned long expected_errors,
	unsigned long expected_warnings)
{
	unsigned long errors;
	unsigned long warnings;

	count_diagnostics(source, standard, &errors, &warnings);
	if (errors != expected_errors || warnings != expected_warnings)
		print_diagnostics(source, standard);

	CHECK_U64(errors, expected_errors);
	CHECK_U64(warnings, expected_warnings);
}

/*
 * Compiles source for x86_64 under standard and runs main in the interpreter: 0, or -1 when the program does not translate or does not exit.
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
	status = fe_test_open(&unit, "x86_64", source, 0);
	if (status != 0)
		return -1;

	use_standard(&unit, standard);
	status = fe_test_compile(&unit);
	if (status != 0) {
		printf("  translation failed: %s", source);
		fe_test_close(&unit);
		return -1;
	}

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
 * Checks that the program source runs under standard and exits with expected.
 */
static void
check_run_std(
	const char *source,
	enum fe_standard standard,
	int expected)
{
	int exit_status;
	int status;

	status = run_program(source, standard, &exit_status);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	if (exit_status != expected)
		printf("  source: %s", source);

	CHECK_I64(exit_status, expected);
}

/*
 * Checks that the C23 program source runs and exits with expected.
 */
static void
check_run(
	const char *source,
	int expected)
{
	check_run_std(source, FE_STD_C23, expected);
}

/*
 * Checks enumerations with a fixed underlying type.
 *
 * Expectations: [C23] 6.7.3.3p16 (the enumerated type is compatible with
 * the underlying type and has its size, alignment, promotion and
 * arithmetic), EXAMPLE 4 (the _Generic selections), and the size and
 * alignment of unsigned char (1, 1) and long long (8, 8) on x86_64.
 */
static void
test_enum_fixed_underlying(void)
{
	/* sizeof is the size of unsigned char, and the alignment is its alignment. */
	check_run("enum E : unsigned char { A, B = 255 };\nint main(void) { return sizeof(enum E); }\n", 1);
	check_run("enum E : unsigned char { A, B = 255 };\nint main(void) { return _Alignof(enum E); }\n", 1);

	/* long long: 8 and 8, so 8 * 10 + 8. */
	check_run("enum L : long long { X = 1LL << 40 };\nint main(void) { return sizeof(enum L) * 10 + _Alignof(enum L); }\n", 88);

	/* The constant has the enumerated type, and the enumerated type is compatible with its underlying type. */
	check_run("enum E : unsigned char { A, B = 255 };\nint main(void) { return _Generic(A, enum E: 1, default: 2); }\n", 1);
	check_run("enum E : unsigned char { A, B = 255 };\nint main(void) { return _Generic((enum E)0, unsigned char: 1, default: 2); }\n", 1);

	/* An unsigned char promotes to int, so the sum is an int. */
	check_run("enum E : unsigned char { A, B = 255 };\nint main(void) { return _Generic((enum E)0 + 0, int: 1, default: 2); }\n", 1);
	check_run("enum E : unsigned char { A, B = 255 };\nint main(void) { enum E e = B; return e + 1 == 256; }\n", 1);

	/* EXAMPLE 4: without a fixed type a constant is an int; with one it is the enumerated type, compatible with unsigned char. */
	check_run("enum no_underlying { a0 };\nint main(void) { return _Generic(a0, int: 2, unsigned char: 1, default: 0); }\n", 2);
	check_run("enum underlying : unsigned char { b0 };\nint main(void) { return _Generic(b0, int: 2, unsigned char: 1, default: 0); }\n", 1);

	/* The value of a constant that needs 64 bits. */
	check_run("enum L : long long { X = 1LL << 40 };\nint main(void) { return (X >> 40) == 1 && X == 1099511627776LL; }\n", 1);

	/* A signed underlying type holds negative values. */
	check_run("enum S : signed char { N = -128, M = 127 };\nint main(void) { return (N == -128) + (M == 127) + (sizeof(enum S) == 1); }\n", 3);
	check_run("enum E : int { A = -1 };\nint main(void) { return A < 0; }\n", 1);

	/* An unsigned int underlying type does its arithmetic as unsigned int: 4294967295 + 1 wraps to 0. */
	check_run("enum U : unsigned int { M = 4294967295u };\nint main(void) { return M + 1 == 0; }\n", 1);

	/* A bit-field of a fixed signed type reads as that type, though no enumerator is negative: -1 stored in 3 bits reads back as -1. */
	check_run("enum S : int { P };\nstruct T { enum S f : 3; };\nint main(void) { struct T t; t.f = -1; return t.f == -1; }\n", 1);
}

/*
 * Checks the errors of fixed underlying types.
 *
 * Expectations: [C23] 6.7.3.3p3 (a value is representable, an implicit step
 * does not pass the maximum), p5 (an integer type that is neither an
 * enumeration nor bit-precise), p6, p7, EXAMPLE 2 and EXAMPLE 3.
 */
static void
test_enum_fixed_errors(void)
{
	/* 256 is not an unsigned char; neither is -1. */
	check_errors("enum E : unsigned char { A = 256 };\n", FE_STD_C23, 1);
	check_errors("enum E : unsigned char { A = -1 };\n", FE_STD_C23, 1);
	check_errors("enum E : unsigned char { A = 255, B = 0 };\n", FE_STD_C23, 0);
	check_errors("enum S : signed char { N = -128, M = 127 };\n", FE_STD_C23, 0);

	/* One past the maximum of the underlying type by the implicit step. */
	check_errors("enum E : unsigned char { A = 255, B };\n", FE_STD_C23, 1);
	check_errors("enum B : bool { F, T };\n", FE_STD_C23, 0);
	check_errors("enum B : bool { F, T, X };\n", FE_STD_C23, 1);

	/* A negative value is not representable in bool, and a damaged specifier list gives one error. */
	check_errors("enum B : bool { X = -1 };\n", FE_STD_C23, 1);
	check_errors("enum E : unsigned float { A };\n", FE_STD_C23, 1);
	check_errors("enum E : short long { A };\n", FE_STD_C23, 1);

	/* A bit-precise integer type is not an underlying type (it is an error already where the front end does not know the type). */
	check_some_error("enum E : _BitInt(8) { A };\n", FE_STD_C23);

	/* EXAMPLE 2: us_violation and us_violation_2 (the sum is an int, 65536) are errors; the cast version is fine. */
	check_errors("enum us : unsigned short { us_max = 65535, us_violation, us_violation_2 = us_max + 1, us_wraparound_to_zero = (unsigned short)(65535 + 1) };\n", FE_STD_C23, 2);

	/* EXAMPLE 2: for unsigned int only ui_violation is one; ui_max + 1 is unsigned arithmetic and gives 0. */
	check_errors("enum ui : unsigned int { ui_max = 4294967295u, ui_violation, ui_no_violation = ui_max + 1, ui_wraparound_to_zero = (unsigned int)(4294967295u + 1) };\n", FE_STD_C23, 1);

	/* EXAMPLE 3: sizeof of the enumeration being defined is fine with a fixed type; the wraparound at the maximum is not. */
	check_errors("enum E4 : unsigned long long { m40 = sizeof(enum E4), m41 = 18446744073709551615ull, m42 };\n", FE_STD_C23, 1);

	/* The underlying type is an integer type that is not an enumeration. */
	check_errors("enum E : float { A };\n", FE_STD_C23, 1);
	check_errors("enum F : enum G { A };\n", FE_STD_C23, 1);
	check_errors("enum E : void { A };\n", FE_STD_C23, 1);

	/* A storage class or an alignment specifier is not part of a specifier-qualifier list. */
	check_errors("enum E : static int { A };\n", FE_STD_C23, 1);
	check_errors("enum E : _Alignas(4) int { A };\n", FE_STD_C23, 1);

	/* Qualifiers and typedef names are fine: the underlying type is the unqualified one. */
	check_errors("typedef unsigned char u8;\nenum E : const u8 { A = 255 };\n", FE_STD_C23, 0);

	/* The form with a type but no list stands alone in its declaration (6.7.3.3p6). */
	check_errors("enum E : int x;\n", FE_STD_C23, 1);

	/* Two specifiers of one type have the same underlying type (p7). */
	check_errors("enum E : int;\nenum E : long;\n", FE_STD_C23, 1);
	check_errors("enum E : int;\nenum E : int;\n", FE_STD_C23, 0);

	/* A type that is not allowed is the one error: it is not compared with the first specifier as well. */
	check_errors("enum E : short;\nenum E : float;\n", FE_STD_C23, 1);
}

/*
 * Checks the declaration of a fixed enumeration without its list.
 *
 * Expectations: [C23] 6.7.3.4p6 (complete from the specifier on), 6.7.3.3p8,
 * EXAMPLE 3 and EXAMPLE 5.
 */
static void
test_enum_fixed_forward(void)
{
	/* The type is complete at once: the size is the size of int. */
	check_run("enum E : int;\nenum E *p;\nint main(void) { return sizeof(enum E); }\n", 4);

	/* A forward declaration, then the definition with the same underlying type. */
	check_run("enum E : short;\nenum E : short { A, B };\nint main(void) { enum E x = B; return x + sizeof(enum E) * 10; }\n", 21);

	/* p8: a fixed enumeration is defined with its type, and an enumeration without one never gets one. */
	check_errors("enum E : int;\nenum E { A };\n", FE_STD_C23, 1);
	check_errors("enum F { X };\nenum F : int;\n", FE_STD_C23, 1);

	/* A second definition of a fixed enumeration has to be the same. */
	check_errors("enum E : int { A };\nenum E : int { A };\n", FE_STD_C23, 0);
	check_errors("enum E1 : short;\nenum E2 : short;\nenum E2 : long { m };\n", FE_STD_C23, 1);

	/* A colon followed by a width is a bit-field: the unnamed bit-field of an enumeration type (R-C23-13). */
	check_errors("enum G { Z };\nstruct { int a; enum G : 4; } t;\n", FE_STD_C23, 0);
	check_errors("enum G : int { Z };\nstruct { int a; enum G : 4; } t;\n", FE_STD_C23, 0);
	check_errors("enum G { Z };\nstruct { int a; enum G : 4; int b; } t;\n", FE_STD_C23, 0);

	/* EXAMPLE 5: the declaration with the enum type specifier and a member's colon is an error. */
	check_errors("struct s1 { int x; enum e : int : 1; int y; };\n", FE_STD_C23, 1);

	/* Before C23 a colon and a type are an enum type specifier too, as GCC and Clang read them. */
	check_errors("enum E : int { A };\n", FE_STD_C17, 0);

	/* An enumeration of an inner scope with the tag of an outer one is a new type, whatever the outer one is. */
	check_run("enum E { A };\nint main(void) { enum E : int { B = 7 }; return B; }\n", 7);
	check_run("enum E : int { A };\nint main(void) { enum E : long { B = 7 }; return B + sizeof(enum E) * 10; }\n", 87);
}

/*
 * Checks an enumeration over bool.
 *
 * Expectations: [C23] 6.7.3.3p16 and footnote 141 (conversion to the
 * enumerated type is the conversion to bool: any nonzero value is 1), 6.3.1.2.
 */
static void
test_enum_bool_underlying(void)
{
	/* In a function: 2 converts to 1; 0 stays 0. */
	check_run("enum B : bool { F, T };\nint main(void) { enum B b = (enum B)2; return b; }\n", 1);
	check_run("enum B : bool { F, T };\nint main(void) { enum B b = (enum B)0; return b; }\n", 0);

	/* The conversion folded for an initializer is the same: an integer 2 and a floating 0.5 both give 1. */
	check_run("enum B : bool { F, T };\nstatic enum B v = (enum B)2;\nstatic enum B w = (enum B)0.5;\nint main(void) { return v * 10 + w; }\n", 11);

	/* A fixed address is folded the same way: 8 is not zero, 0 is. */
	check_run("enum B : bool { F, T };\nstatic enum B a = (enum B)(char *)8;\nstatic enum B z = (enum B)(char *)0;\nint main(void) { return a * 10 + z; }\n", 10);

	/* An enumeration that has no fixed type folds as an int does. */
	check_run("enum E { A, B };\nstatic enum E v = (enum E)1;\nstatic enum E w = (enum E)1.5;\nint main(void) { return v * 10 + w; }\n", 11);
	check_run_std("enum E { A, B };\nstatic enum E v = (enum E)1;\nstatic enum E w = (enum E)1.5;\nint main(void) { return v * 10 + w; }\n", FE_STD_C17, 11);

	/* A value of the enumerated type promotes as bool does: to int. */
	check_run("enum B : bool { F, T };\nint main(void) { return (enum B)5 + 1; }\n", 2);
	check_run("enum B : bool { F, T };\nint main(void) { return _Generic((enum B)0 + 0, int: 1, default: 2); }\n", 1);

	/* The size is the size of bool. */
	check_run("enum B : bool { F, T };\nint main(void) { return sizeof(enum B); }\n", 1);
}

/*
 * Checks enumerations with values beyond int.
 *
 * Expectations: [C23] 6.7.3.3p12 (the type of a constant while the list is
 * read), p13 (the compatible type holds every value; the choice is ours: unsigned
 * int, long, unsigned long, long long, unsigned long long in this order),
 * p15 (the constants are of the enumerated type after the list), p4 (some
 * type holds every value).  x86_64: int 4 bytes, long 8 bytes.
 */
static void
test_enum_beyond_int(void)
{
	struct fe_test_unit unit;
	unsigned long errors;
	int status;

	/* 0x80000000 is an unsigned int; every value is non-negative and fits unsigned int. */
	check_run("enum U { a = 0x80000000 };\nint main(void) { return _Generic((enum U)0, unsigned int: 1, default: 2); }\n", 1);
	check_run("enum U { a = 0x80000000 };\nint main(void) { return _Generic(a, unsigned int: 1, default: 2); }\n", 1);
	check_run("enum U { a = 0x80000000 };\nint main(void) { return sizeof(enum U); }\n", 4);
	check_run("enum U { a = 0x80000000 };\nint main(void) { return a == 2147483648u; }\n", 1);

	/* A negative value and 0x80000000 need a type that is signed and wider: long. */
	check_run("enum S { b = -1, c = 0x80000000 };\nint main(void) { return _Generic((enum S)0, long: 1, default: 2); }\n", 1);
	check_run("enum S { b = -1, c = 0x80000000 };\nint main(void) { return sizeof(enum S); }\n", 8);
	check_run("enum S { b = -1, c = 0x80000000 };\nint main(void) { return b < 0 && c > 0; }\n", 1);

	/* The step past INT_MAX: e is 2147483648 and fits unsigned int, so the enumeration is compatible with it. */
	check_run("enum T { d = 0x7fffffff, e };\nint main(void) { return _Generic(e, unsigned int: 1, default: 2); }\n", 1);
	check_run("enum T { d = 0x7fffffff, e };\nint main(void) { return e == 2147483648u && d == 2147483647; }\n", 1);

	/* A value below the range of unsigned long and long, and one that needs unsigned long. */
	check_run("enum N { n = -2147483649LL };\nint main(void) { return sizeof(enum N) == 8 && n < 0; }\n", 1);
	check_run("enum Z { z = 18446744073709551615ull };\nint main(void) { return _Generic((enum Z)0, unsigned long: 1, default: 2); }\n", 1);
	check_run("enum Z { z = 18446744073709551615ull };\nint main(void) { return z == 18446744073709551615ull; }\n", 1);

	/* Values that fit int keep int and the constants stay int. */
	check_run("enum I { i0 = -5, i1 = 2147483647 };\nint main(void) { return _Generic((enum I)0, int: 1, default: 2); }\n", 1);
	check_run("enum I { i0 = -5, i1 = 2147483647 };\nint main(void) { return _Generic(i1, int: 1, default: 2); }\n", 1);

	/* No type holds both the least long long and the greatest unsigned long long (p4). */
	check_errors("enum Q { lo = -9223372036854775807LL - 1, hi = 18446744073709551615ull };\n", FE_STD_C23, 1);

	/* The step past the greatest unsigned long long has no type either. */
	check_errors("enum O { big = 18446744073709551615ull, over };\n", FE_STD_C23, 1);

	/* The step past the largest long takes unsigned long, as GCC does, silently unless -pedantic asks. */
	check_run("enum W { big = 9223372036854775807L, next };\nint main(void) { return (next == 9223372036854775808ull) * 100 + (int)sizeof(enum W) * 10 + _Generic((enum W)0 + 1, unsigned long: 5, default: 0); }\n", 185);
	check_warnings("enum W { big = 9223372036854775807L, next };\n", FE_STD_C23, 0, 0);
	check_errors("enum W { n = -1, big = 9223372036854775807L, next };\n", FE_STD_C23, 1);
	status = fe_test_open(&unit, "x86_64", "enum W { big = 9223372036854775807L, next };\n", FE_TEST_NO_CODEGEN | FE_TEST_PEDANTIC);
	CHECK_I64(status, 0);
	if (status == 0) {
		use_standard(&unit, FE_STD_C23);
		fe_test_parse(&unit);
		errors = fe_test_error_count(&unit);
		CHECK_U64(errors, 0);
		CHECK_U64(unit.diag.warning_count, 1);
		fe_test_close(&unit);
	}

	/* C17: a value outside int is an error. */
	check_errors("enum U { a = 0x80000000 };\n", FE_STD_C17, 1);

	/* 4294967296 needs long: the first of the ladder that is signed and wide enough. */
	check_run("enum W { w = 4294967296 };\nint main(void) { return _Generic((enum W)0, long: 1, default: 2); }\n", 1);

	/* An enumerator of the type of an enumeration with a fixed type has the underlying type of it while the list is read. */
	check_run("enum F : unsigned long long { big = 4294967296ull };\nenum G { g = big, k = _Generic(g, unsigned long long: 1, default: 2) };\nint main(void) { return k; }\n", 1);

	/* An enumeration whose type stays int converts as an int. */
	check_run("enum E { A, B };\nint main(void) { enum E e = B; e = (enum E)(e + 2); return e; }\n", 3);
	check_run_std("enum E { A, B };\nint main(void) { enum E e = B; e = (enum E)(e + 2); return e; }\n", FE_STD_C17, 3);

	/* C17: after a value outside int the next value starts again from the recovery, and a constant is an int whatever its expression. */
	check_errors("enum E { A = 2147483648, B };\n", FE_STD_C17, 1);
	check_run_std("enum E { A = 5L };\nint main(void) { return _Generic(A, int: 1, default: 2); }\n", FE_STD_C17, 1);
}

/*
 * Checks the types of enumeration constants during the list.
 *
 * Expectations: [C23] 6.7.3.3p12: the constant after INT_MAX by an implicit
 * step is a long, the one after an unsigned int is an unsigned long, and the
 * constant of an explicit int value is an int.
 */
static void
test_enum_member_types_during(void)
{
	/* m2 is 2147483648 as a long while the list is read, so sizeof(m2) is 8. */
	check_run("enum M { m1 = 0x7fffffff, m2, m3 = sizeof(m2) };\nint main(void) { return m3; }\n", 8);

	/* After the list the constants are of the enumerated type, compatible with unsigned int here. */
	check_run("enum M { m1 = 0x7fffffff, m2, m3 = sizeof(m2) };\nint main(void) { return _Generic(m2, unsigned int: 1, default: 2); }\n", 1);

	/* A negative constant makes the compatible type long, and the steps are as before. */
	check_run("enum P { p1 = -1, p2 = 2147483647, p3, p4 = sizeof(p3) };\nint main(void) { return p4 + sizeof(enum P); }\n", 16);

	/* An unsigned int constant steps to unsigned long: r2 is 4294967296 and sizeof is 8. */
	check_run("enum R { r1 = 0xffffffff, r2, r3 = sizeof(r2) };\nint main(void) { return r3 == 8 && r2 == 4294967296ul; }\n", 1);

	/* An explicit value that fits int is an int whatever came before. */
	check_run("enum V { v1 = 0x7fffffff, v2, v3 = 5, v4 = sizeof(v3) };\nint main(void) { return v4; }\n", 4);
}

/*
 * Checks the redefinition of a tag in the same scope.
 *
 * Expectations: [C23] 6.7.3.4 EXAMPLE 1 (six allowed redeclarations), and
 * 6.7.3.4p1; the same text is an error in C17 (6.7.2.3p1: the content is
 * defined once).
 */
static void
test_tag_redefinition_same_scope(void)
{
	static const char *const sources[] = {
		"struct foo { struct { int x; }; };\nstruct foo { struct { int x; }; };\n",
		"union bar { int x; float y; };\nunion bar { int x; float y; };\n",
		"typedef struct q { int x; } q_t;\ntypedef struct q { int x; } q_t;\n",
		"void foo(void)\n{\n\tstruct S { int x; };\n\tstruct T { struct S s; };\n\tstruct S { int x; };\n\tstruct T { struct S s; };\n}\n",
		"enum X { A = 1, B = 1 + 1 };\nenum X { B = 2, A = 1 };\n",
		"enum Q { C = 1 };\nenum Q { C = C };\n"
	};
	unsigned index;

	/* C23 accepts all six. */
	for (index = 0; index < 6; index++)
		check_errors(sources[index], FE_STD_C23, 0);

	/* C17 refuses every one. */
	for (index = 0; index < 6; index++)
		check_some_error(sources[index], FE_STD_C17);

	/* The two definitions declare one type, whose uses see its members and constants. */
	check_run("struct P { int x; };\nstruct P { int x; };\nint main(void) { struct P p; p.x = 3; return sizeof(struct P) + p.x; }\n", 7);
	check_run("enum X { A = 1, B = 1 + 1 };\nenum X { B = 2, A = 1 };\nint main(void) { return A * 10 + B; }\n", 12);

	/* The constants of the second list are the constants of the first: the type of C stays the one of its enumeration. */
	check_run("enum Q { C = 1 };\nenum Q { C = C };\nint main(void) { return C + sizeof(enum Q); }\n", 5);

	/* A fixed enumeration may be defined twice as well. */
	check_errors("enum E : unsigned char { A = 1, B = 2 };\nenum E : unsigned char { B = 2, A = 1 };\n", FE_STD_C23, 0);

	/*
	 * A typedef name may be defined again for the same type from C11 on ([C17]
	 * 6.7p3, [C23] 6.7.1p4), but not in C99, and not for a variably modified type.
	 */
	check_errors("typedef int T;\ntypedef int T;\n", FE_STD_C11, 0);
	check_errors("typedef int T;\ntypedef int T;\n", FE_STD_C17, 0);
	check_errors("typedef int T;\ntypedef int T;\n", FE_STD_C99, 1);
	check_errors("typedef int T;\ntypedef long T;\n", FE_STD_C23, 1);
	check_errors("void f(int n)\n{\n\ttypedef int V[n];\n\ttypedef int V[n];\n}\n", FE_STD_C23, 1);

	/* A member that is a struct redefined in the same way is the same type. */
	check_errors("struct in { int a; };\nstruct out { struct in m; };\nstruct out { struct in m; };\n", FE_STD_C23, 0);
	check_errors("struct n { struct n *next; int v; };\nstruct n { struct n *next; int v; };\n", FE_STD_C23, 0);

	/* A definition inside the list of the same tag is an error in C23 as well, and does not stop the compiler. */
	check_errors("struct s { struct s { int a; } m; };\n", FE_STD_C23, 1);
	check_errors("struct s { typeof(struct s { int a; }) m; };\n", FE_STD_C23, 1);
	check_errors("enum e : int { A = sizeof(enum e : int { B }) };\n", FE_STD_C23, 1);
	check_errors("enum e : int;\nenum e : int { A = sizeof(enum e : int { B }) };\n", FE_STD_C23, 1);
	check_errors("struct s { int a; };\nstruct s { struct s { int a; } m; };\n", FE_STD_C23, 1);

	/* Array, function pointer and qualified struct members are the same type in both definitions. */
	check_errors("struct s { int a[3]; };\nstruct s { int a[3]; };\n", FE_STD_C23, 0);
	check_errors("struct s { void (*f)(int); };\nstruct s { void (*f)(int); };\n", FE_STD_C23, 0);
	check_errors("typedef void F(int);\nstruct s { F *f; };\nstruct s { F *f; };\n", FE_STD_C23, 0);
	check_errors("struct in { int a; };\nstruct out { const struct in m; };\nstruct out { const struct in m; };\n", FE_STD_C23, 0);
}

/*
 * Checks redefinitions whose content differs.
 *
 * Expectations: [C23] 6.7.3.4 EXAMPLE 2 (invalid redeclarations: each is one
 * error), EXAMPLE 1's last line, 6.2.7p1 (members, order, names, widths,
 * alignment specifiers, values) and 6.7.3.4p1 (the same, not only
 * compatible, member types).
 */
static void
test_tag_redefinition_mismatch(void)
{
	/* The type, the name, the width, the value, and the number of members differ. */
	check_errors("struct s { int a; };\nstruct s { long a; };\n", FE_STD_C23, 1);

	/* A definition nested in the second definition is as wrong as one nested in the first. */
	check_errors("struct s { int a[4]; };\nstruct s { int a[sizeof(struct s { int a[4]; }) / 4]; };\n", FE_STD_C23, 1);
	check_errors("enum X { A = 1 };\nenum X { A = sizeof(enum X { B = 1 }) / 4 };\n", FE_STD_C23, 1);

	/* The other parts of a member. */
	check_errors("struct s { int a; };\nstruct s { int b; };\n", FE_STD_C23, 1);
	check_errors("struct s { int a : 3; };\nstruct s { int a : 4; };\n", FE_STD_C23, 1);
	check_errors("struct s { int a; };\nstruct s { int a; int b; };\n", FE_STD_C23, 1);
	check_errors("enum X { A = 1 };\nenum X { A = 2 };\n", FE_STD_C23, 1);

	/* A qualifier or an alignment specifier on one member only. */
	check_errors("struct s { int a; };\nstruct s { const int a; };\n", FE_STD_C23, 1);
	check_errors("struct s { int a; };\nstruct s { _Alignas(8) int a; };\n", FE_STD_C23, 1);

	/* EXAMPLE 2: compatible but not the same member type. */
	check_errors("struct foo { int (*p)[3]; };\nstruct foo { int (*p)[]; };\n", FE_STD_C23, 1);

	/* EXAMPLE 2: a member with another name; members in another order. */
	check_errors("union bar { int x; float y; };\nunion bar { int z; float y; };\n", FE_STD_C23, 1);
	check_errors("union purr { int x; float y; };\nunion purr { float y; int x; };\n", FE_STD_C23, 1);

	/* EXAMPLE 2: a tag-less struct is a new type each time, so a typedef of it twice is not the same type. */
	check_errors("typedef struct { int x; } q_t;\ntypedef struct { int x; } q_t;\n", FE_STD_C23, 1);

	/* EXAMPLE 2: the member is a struct of another scope the second time. */
	check_errors("struct S { int x; };\nvoid foo(void)\n{\n\tstruct T { struct S s; };\n\tstruct S { int x; };\n\tstruct T { struct S s; };\n}\n", FE_STD_C23, 1);

	/* EXAMPLE 2: enumerators with other values; a constant already used by another enumeration. */
	check_errors("enum X { A = 1, B = 2 };\nenum X { A = 1, B = 3 };\n", FE_STD_C23, 1);
	check_errors("enum R { C = 1 };\nenum Q { C = 1 };\n", FE_STD_C23, 1);

	/* EXAMPLE 1: the constant used again with the same value is fine. */
	check_errors("enum Q { C = 1 };\nenum Q { C = C };\n", FE_STD_C23, 0);

	/* Fixed enumerations: another underlying type is an error (p7), and so is a different list. */
	check_errors("enum E : int { A };\nenum E : long { A };\n", FE_STD_C23, 1);
	check_errors("enum E : int { A };\nenum E : int { A, B };\n", FE_STD_C23, 1);

	/* A different kind of tag is its own error. */
	check_errors("struct s { int a; };\nunion s { int a; };\n", FE_STD_C23, 1);

	/* An alignment specifier that does not change the layout, an unnamed bit-field the second one adds, and a member that is another function or array. */
	check_errors("struct s { int a; };\nstruct s { _Alignas(4) int a; };\n", FE_STD_C23, 1);
	check_errors("struct s { int a : 3; };\nstruct s { int a : 3; int : 2; };\n", FE_STD_C23, 1);
	check_errors("struct s { void (*f)(int); };\nstruct s { void (*f)(long); };\n", FE_STD_C23, 1);
	check_errors("struct s { int a[3]; };\nstruct s { int a[4]; };\n", FE_STD_C23, 1);

	/* An unnamed member whose own content or kind differs. */
	check_errors("struct s { struct { int x; }; };\nstruct s { struct { int y; }; };\n", FE_STD_C23, 1);
	check_errors("struct s { struct { int x; }; };\nstruct s { union { int x; }; };\n", FE_STD_C23, 1);

	/* The qualifiers of an unnamed member are part of its type: one side only, another one, one written after the specifier, and nested. */
	check_errors("struct s { const struct { int a; }; int b; };\nstruct s { struct { int a; }; int b; };\n", FE_STD_C23, 1);
	check_errors("struct s { struct { int a; }; };\nstruct s { volatile struct { int a; }; };\n", FE_STD_C23, 1);
	check_errors("struct s { struct { int a; } const; };\nstruct s { struct { int a; }; };\n", FE_STD_C23, 1);
	check_errors("union s { const union { int a; }; };\nunion s { volatile union { int a; }; };\n", FE_STD_C23, 1);
	check_errors("struct s { struct { const struct { int a; }; }; };\nstruct s { struct { struct { int a; }; }; };\n", FE_STD_C23, 1);

	/* The same qualifiers, before or after the specifier, are the same type. */
	check_errors("struct s { const struct { int a; }; };\nstruct s { const struct { int a; }; };\n", FE_STD_C23, 0);
	check_errors("struct s { const volatile struct { int a; }; };\nstruct s { struct { int a; } volatile const; };\n", FE_STD_C23, 0);
	check_errors("struct s { struct { volatile union { int a; }; }; };\nstruct s { struct { volatile union { int a; }; }; };\n", FE_STD_C23, 0);

	/* A negative value is not representable in bool: no second definition rescues it. */
	check_errors("enum B : bool { X = -1 };\nenum B : bool { X = -1 };\n", FE_STD_C23, 2);
}

/*
 * Checks tag compatibility across scopes.
 *
 * Expectations: [C23] 6.2.7p1 (complete types of the same tag whose members
 * satisfy the requirements are compatible; tag-less types are not), so a pointer
 * to one converts to a pointer to the other with no diagnostic; otherwise
 * the conversion is an incompatible pointer conversion, a warning.
 */
static void
test_tag_compatible_across_scopes(void)
{
	/* The same tag and the same members in an inner scope: compatible. */
	check_warnings("struct P { int x; } *g;\nvoid f(void) { struct P { int x; } *l = g; }\n", FE_STD_C23, 0, 0);

	/* C17: the two types are distinct. */
	check_warnings("struct P { int x; } *g;\nvoid f(void) { struct P { int x; } *l = g; }\n", FE_STD_C17, 0, 1);

	/* Without a tag the types are never compatible in one translation unit. */
	check_warnings("typedef struct { int x; } A;\ntypedef struct { int x; } B;\nA *pa;\nvoid f(void) { B *pb = pa; }\n", FE_STD_C23, 0, 1);

	/* Other members: not compatible. */
	check_warnings("struct P { int x; } *g;\nvoid f(void) { struct P { long x; } *l = g; }\n", FE_STD_C23, 0, 1);
	check_warnings("struct P { int x; } *g;\nvoid f(void) { struct P { int y; } *l = g; }\n", FE_STD_C23, 0, 1);

	/* Compatible, not identical, member types are fine across scopes (unlike a redefinition in one scope). */
	check_warnings("struct P { int (*q)[3]; } *g;\nvoid f(void) { struct P { int (*q)[]; } *l = g; }\n", FE_STD_C23, 0, 0);

	/* Unions and enumerations follow the same rule. */
	check_warnings("union U { int a; float b; } *g;\nvoid f(void) { union U { int a; float b; } *l = g; }\n", FE_STD_C23, 0, 0);
	check_warnings("union U { int a; float b; } *g;\nvoid f(void) { union U { float b; int a; } *l = g; }\n", FE_STD_C23, 0, 1);
	check_warnings("enum E { A = 1 } *g;\nvoid f(void) { enum E { A = 1 } *l = g; }\n", FE_STD_C23, 0, 0);
	check_warnings("enum E { A = 1 } *g;\nvoid f(void) { enum E { A = 2 } *l = g; }\n", FE_STD_C23, 0, 1);

	/* An incomplete type of the same tag is not compatible with a complete one by this rule. */
	check_warnings("struct P { int x; } *g;\nvoid f(void) { struct P; struct P *l = g; }\n", FE_STD_C23, 0, 1);

	/* A struct in a struct: the members are compared by the same rule, down to the end. */
	check_warnings("struct I { int a; };\nstruct O { struct I i; } *g;\nvoid f(void) { struct I { int a; }; struct O { struct I i; } *l = g; }\n", FE_STD_C23, 0, 0);
	check_warnings("struct I { int a; };\nstruct O { struct I i; } *g;\nvoid f(void) { struct I { long a; }; struct O { struct I i; } *l = g; }\n", FE_STD_C23, 0, 1);

	/* An unnamed member counts as a regular member of the struct that holds it. */
	check_warnings("struct P { struct { int x; }; int y; } *g;\nvoid f(void) { struct P { struct { int x; }; int y; } *l = g; }\n", FE_STD_C23, 0, 0);

	/* The qualifiers of an unnamed member are part of it, in _Generic and in an assignment. */
	check_run("struct P { const struct { int a; }; } *g;\nint main(void) { struct P { struct { int a; }; } *l; return _Generic(g, typeof(l): 1, default: 2); }\n", 2);
	check_run("struct P { struct { struct { int a; }; }; } *g;\nint main(void) { struct P { struct { volatile struct { int a; }; }; } *l; return _Generic(g, typeof(l): 1, default: 2); }\n", 2);
	check_run("struct P { struct { int a; } const; } *g;\nint main(void) { struct P { const struct { int a; }; } *l; return _Generic(g, typeof(l): 1, default: 2); }\n", 1);
	check_warnings("struct P { struct { int a; }; } *g;\nvoid f(void) { struct P { const struct { int a; }; } *l = g; }\n", FE_STD_C23, 0, 1);

	/* The widths of bit-fields are part of the content. */
	check_warnings("struct P { int x : 3; } *g;\nvoid f(void) { struct P { int x : 4; } *l = g; }\n", FE_STD_C23, 0, 1);

	/* The tag, the kind, an alignment specifier, a name that is missing and the kind of an unnamed member are part of it as well. */
	check_warnings("struct P { int x; } *g;\nvoid f(void) { struct Q { int x; } *l = g; }\n", FE_STD_C23, 0, 1);
	check_warnings("struct P { int x; } *g;\nvoid f(void) { union P { int x; } *l = g; }\n", FE_STD_C23, 0, 1);
	check_warnings("struct P { int x; } *g;\nvoid f(void) { struct P { _Alignas(4) int x; } *l = g; }\n", FE_STD_C23, 0, 1);
	check_warnings("struct P { int a; int : 3; } *g;\nvoid f(void) { struct P { int a; int b : 3; } *l = g; }\n", FE_STD_C23, 0, 1);
	check_warnings("struct P { struct { int x; }; } *g;\nvoid f(void) { struct P { union { int x; }; } *l = g; }\n", FE_STD_C23, 0, 1);

	/* Enumerations: the number of enumerators, the names, the fixed underlying types; the order is free. */
	check_warnings("enum E { A = 1 } *g;\nvoid f(void) { enum E { A = 1, B = 2 } *l = g; }\n", FE_STD_C23, 0, 1);
	check_warnings("enum E { A = 1, B = 2 } *g;\nvoid f(void) { enum E { A = 1 } *l = g; }\n", FE_STD_C23, 0, 1);
	check_warnings("enum E { A = 1, B = 2 } *g;\nvoid f(void) { enum E { A = 1, C = 2 } *l = g; }\n", FE_STD_C23, 0, 1);
	check_warnings("enum E { A = 1, B = 2 } *g;\nvoid f(void) { enum E { B = 2, A = 1 } *l = g; }\n", FE_STD_C23, 0, 0);
	check_warnings("enum E : int { A = 1 } *g;\nvoid f(void) { enum E : long { A = 1 } *l = g; }\n", FE_STD_C23, 0, 1);
	check_warnings("enum E : int { A = 1 } *g;\nvoid f(void) { enum E : int { A = 1 } *l = g; }\n", FE_STD_C23, 0, 0);
}

/*
 * Checks the comparison of a self-referencing tag.
 *
 * Expectations: [C23] 6.2.7p1: the types are compatible when the members
 * are, and a member that points to the struct is compatible when the
 * struct is; the comparison ends (it assumes the pair already being compared
 * is compatible).
 */
static void
test_tag_self_reference(void)
{
	/* A list node and the node of an inner scope. */
	check_warnings("struct N { struct N *next; int v; };\nstruct N *h;\nvoid f(void) { struct N { struct N *next; int v; } *p = h; }\n", FE_STD_C23, 0, 0);

	/* The inner node with another member type is not compatible, however the pointer goes round. */
	check_warnings("struct N { struct N *next; int v; };\nstruct N *h;\nvoid f(void) { struct N { struct N *next; long v; } *p = h; }\n", FE_STD_C23, 0, 1);

	/* Two structs that point to each other. */
	check_warnings("struct A { struct B *b; };\nstruct B { struct A *a; };\nstruct A *g;\nvoid f(void) { struct B; struct A { struct B *b; }; struct B { struct A *a; }; struct A *l = g; }\n", FE_STD_C23, 0, 0);

	/* A function pointer that takes the struct. */
	check_warnings("struct F { void (*cb)(struct F *); };\nstruct F *g;\nvoid f(void) { struct F { void (*cb)(struct F *); } *l = g; }\n", FE_STD_C23, 0, 0);

	/* A self-reference through an array of pointers. */
	check_warnings("struct R { struct R *kids[2]; };\nstruct R *g;\nvoid f(void) { struct R { struct R *kids[2]; } *l = g; }\n", FE_STD_C23, 0, 0);
}

/*
 * Checks that the C17 enumeration rules hold.
 *
 * Expectations: [C17] 6.7.2.2 (the constants have type int, the enumeration is
 * compatible with a type that holds the values, here int), 6.7.2.3p1 (a
 * tag's content is defined once).
 */
static void
test_enum_regression_c17(void)
{
	/* An enumeration of int values is int-sized and its constants are int; its type is unsigned int, or int when a value is negative. */
	check_run_std("enum E { A, B = 5, C };\nint main(void) { return sizeof(enum E) * 10 + C; }\n", FE_STD_C17, 46);
	check_run_std("enum E { A, B = 5, C };\nint main(void) { return _Generic(A, int: 1, default: 2); }\n", FE_STD_C17, 1);
	check_run_std("enum E { A, B = 5, C };\nint main(void) { return _Generic((enum E)0, unsigned int: 1, default: 2); }\n", FE_STD_C17, 1);
	check_run_std("enum E { A, B = 5, C };\nint main(void) { return _Generic((enum E)0, unsigned int: 1, default: 2); }\n", FE_STD_C23, 1);
	check_run_std("enum E { A, B };\nunsigned int f(enum E *e) { unsigned int *p = e; return *p; }\nint main(void) { enum E e = B; e -= 2; return e > 0 && f(&e) > 5; }\n", FE_STD_C17, 1);
	check_run_std("enum E { A = -1, B };\nint main(void) { return _Generic((enum E)0, int: 1, default: 2); }\n", FE_STD_C17, 1);
	check_run_std("enum E { A = -1, B };\nint main(void) { return _Generic((enum E)0, int: 1, default: 2); }\n", FE_STD_C23, 1);
	check_run_std("enum E { A = -1, B };\nint main(void) { return A + B; }\n", FE_STD_C17, 255);

	/* A value out of int's range is an error, and so is the step past INT_MAX. */
	check_errors("enum E { A = 2147483648 };\n", FE_STD_C17, 1);
	check_errors("enum E { A = 2147483647, B };\n", FE_STD_C17, 1);
	check_errors("enum E { A = -2147483649LL };\n", FE_STD_C17, 1);
	check_errors("enum E { A = 2147483647, B = -2147483647 - 1 };\n", FE_STD_C17, 0);

	/* A second definition of one tag is an error, and a tag of another kind is an error. */
	check_some_error("enum E { A };\nenum E { A };\n", FE_STD_C17);
	check_some_error("struct s { int a; };\nstruct s { int a; };\n", FE_STD_C17);
	check_some_error("enum E { A };\nstruct E { int a; };\n", FE_STD_C17);

	/* Before C23 a constant of an enumeration cannot be declared again. */
	check_errors("enum X { A };\nenum Y { A };\n", FE_STD_C17, 1);
}

/*
 * Checks enumerations with a fixed underlying type in the revisions before C23,
 * where they are an extension with the meaning of C23.
 *
 * Procedure referenced: [C23] 6.7.3.3 and 6.7.3.4p6; GCC 14 and Clang 19 read
 * the type specifier in every revision.
 */
static void
test_enum_underlying_before_c23(void)
{
	static const enum fe_standard standards[3] = { FE_STD_C89, FE_STD_C17, FE_STD_C23 };
	enum fe_standard standard;
	struct fe_test_unit unit;
	unsigned long errors;
	unsigned index;
	int status;

	for (index = 0; index < 3; index++) {
		standard = standards[index];

		/* The enumeration has the size of its underlying type, and its constants have the enumerated type. */
		check_run_std("enum E : unsigned char { A = 1 };\nint main(void) { return (int)sizeof(A) * 10 + (int)sizeof(enum E); }\n", standard, 11);
		if (standard != FE_STD_C89)
			check_run_std("enum E : unsigned char { A = 1 };\nint main(void) { return _Generic(A, enum E: 1, default: 2); }\n", standard, 1);
		check_run_std("enum E : unsigned int { A = 0xffffffffu };\nint main(void) { return A == 0xffffffffu && A > 0; }\n", standard, 1);

		/* A declaration without a list may precede and follow the definition. */
		check_run_std("enum E : int;\nenum E : int { A = 7 };\nenum E : int;\nint main(void) { return A; }\n", standard, 7);
		check_errors("enum E : long long { A = 0x7fffffffffLL };\n", standard, 0);

		/* The values have to be representable, and the type has to be the same every time. */
		check_errors("enum E : unsigned char { A = 255, B };\n", standard, 1);
		check_errors("enum E : unsigned char { A = 256 };\n", standard, 1);
		check_some_error("enum E { A };\nenum E : int;\n", standard);
		check_some_error("enum E : int;\nenum E { A };\n", standard);
		check_some_error("enum E : int x;\n", standard);

		/* A colon that no type follows is a bit-field's. */
		check_errors("struct s { enum { A } : 4; int b; };\n", standard, 0);
		check_errors("enum E { B = 3 };\nstruct t { enum E : 4; int x; };\n", standard, 0);
	}

	/* A second list for a fixed enumeration is compared from C23 on; before it, it redefines the tag. */
	check_errors("enum E : int { A };\nenum E : int { A };\n", FE_STD_C23, 0);
	check_some_error("enum E : int { A };\nenum E : int { A };\n", FE_STD_C17);

	/* -pedantic reports the type specifier before C23 and not in C23. */
	for (index = 0; index < 3; index++) {
		standard = standards[index];
		status = fe_test_open(&unit, "x86_64", "enum E : int { A };\n", FE_TEST_NO_CODEGEN);
		CHECK_I64(status, 0);
		if (status != 0)
			continue;

		use_standard(&unit, standard);
		unit.options.pedantic = 1;
		fe_test_parse(&unit);
		errors = fe_test_error_count(&unit);
		CHECK_U64(errors, 0);
		if (standard == FE_STD_C23)
			CHECK_U64(unit.diag.warning_count, 0);
		else
			CHECK_U64(unit.diag.warning_count, 1);

		fe_test_close(&unit);
	}
}

/*
 * Checks the packed attribute on an enumeration, before C23 and in C23.
 *
 * Expectations: the packed attribute of GCC on an enumerated type (the
 * narrowest integer type that holds every value, unsigned when no value is
 * negative; the constants keep the type int when their value fits it; a fixed
 * underlying type is kept and the attribute is ignored with a warning); every
 * value was compared with GCC 14 and Clang 19.
 */
static void
test_enum_packed(void)
{
	static const enum fe_standard standards[2] = { FE_STD_C17, FE_STD_C23 };
	enum fe_standard standard;
	unsigned index;

	for (index = 0; index < 2; index++) {
		standard = standards[index];

		/* 0 and 1 fit unsigned char: size 1, alignment 1, unsigned. */
		check_run_std("enum __attribute__((packed)) A { A0, A1 };\nint main(void) { return sizeof(enum A) * 100 + _Alignof(enum A) * 10 + ((enum A)-1 > 0); }\n", standard, 111);

		/* After the list, with a negative value: signed char. */
		check_run_std("enum B { B0 = -1, B1 = 100 } __attribute__((packed));\nint main(void) { return sizeof(enum B) * 10 + ((enum B)-1 < 0); }\n", standard, 11);

		/* 255 still fits unsigned char; 300 and -200 need two bytes; 128 with -1 needs a signed short; 70000 needs four. */
		check_run_std("enum __attribute__((__packed__)) G { G0 = 255 };\nint main(void) { return sizeof(enum G); }\n", standard, 1);
		check_run_std("enum __attribute__((packed)) C { C0 = 300 };\nint main(void) { return sizeof(enum C) * 10 + _Alignof(enum C); }\n", standard, 22);
		check_run_std("enum __attribute__((packed)) D { D0 = -200 };\nint main(void) { return sizeof(enum D); }\n", standard, 2);
		check_run_std("enum __attribute__((packed)) I { I0 = 128, I1 = -1 };\nint main(void) { return sizeof(enum I); }\n", standard, 2);
		check_run_std("enum __attribute__((packed)) E { E0 = 70000 };\nint main(void) { return sizeof(enum E); }\n", standard, 4);

		/* A typedef of an anonymous enumeration with the attribute after the list. */
		check_run_std("typedef enum { T0 } __attribute__((packed)) T;\nint main(void) { return sizeof(T); }\n", standard, 1);

		/* The constants stay int. */
		check_run_std("enum __attribute__((packed)) A { A0 };\nint main(void) { return sizeof(A0); }\n", standard, 4);

		/* A bit-field of a packed enumeration takes one byte, and the next member follows it. */
		check_run_std("enum __attribute__((packed)) Q2 { Q0, Q1 };\nstruct Q { enum Q2 q : 2; char c; };\nint main(void) { struct Q s; s.q = Q1; s.c = 5; return sizeof(struct Q) * 10 + s.q + s.c; }\n", standard, 26);

		/* Without the attribute the size is that of int. */
		check_run_std("enum N { N0 };\nint main(void) { return sizeof(enum N); }\n", standard, 4);
	}

	/* In C23 the enumeration is compatible with the narrow type, and a constant that fits int is still an int. */
	check_run("enum __attribute__((packed)) A { A0 };\nint main(void) { return _Generic((enum A)0, unsigned char: 1, default: 2); }\n", 1);
	check_run("enum __attribute__((packed)) B { B0 = -1 };\nint main(void) { return _Generic((enum B)0, signed char: 1, default: 2); }\n", 1);
	check_run("enum __attribute__((packed)) A { A0 };\nint main(void) { return _Generic(A0, int: 1, default: 2); }\n", 1);

	/* A value past every int: the type is the one that holds it either way. */
	check_run("enum __attribute__((packed)) F { F0 = 0x100000000 };\nint main(void) { return sizeof(enum F); }\n", 8);

	/* A fixed underlying type is kept, and the attribute is ignored with a warning wherever it is written. */
	check_warnings("enum __attribute__((packed)) X : int { X0 };\n", FE_STD_C23, 0, 1);
	check_warnings("enum Y : int { Y0 } __attribute__((packed));\n", FE_STD_C23, 0, 1);
	check_run("enum __attribute__((packed)) X : int { X0 };\nint main(void) { return sizeof(enum X); }\n", 4);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_enum_fixed_underlying();
	test_enum_fixed_errors();
	test_enum_fixed_forward();
	test_enum_bool_underlying();
	test_enum_beyond_int();
	test_enum_member_types_during();
	test_tag_redefinition_same_scope();
	test_tag_redefinition_mismatch();
	test_tag_compatible_across_scopes();
	test_tag_self_reference();
	test_enum_regression_c17();
	test_enum_packed();
	test_enum_underlying_before_c23();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_c23_tags");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
