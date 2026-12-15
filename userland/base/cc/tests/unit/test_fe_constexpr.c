/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of constexpr and of storage-class specifiers in compound
 * literals ([C23] 6.7.2, 6.6, 6.5.3.6).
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

static void test_constexpr_ice(void);
static void test_constexpr_struct_member(void);
static void test_constexpr_scope(void);
static void test_constexpr_exactness(void);
static void test_constexpr_type_errors(void);
static void test_constexpr_implicit_const(void);
static void test_constexpr_linkage(void);
static void test_constexpr_array_not_constant(void);
static void test_constexpr_union_member(void);
static void test_constexpr_null_pointer(void);
static void test_compound_literal_storage(void);
static void test_constexpr_float_named(void);

static void use_standard(struct fe_test_unit *unit, enum fe_standard standard);
static int open_unit(struct fe_test_unit *unit, const char *source, enum fe_standard standard, unsigned flags);
static void print_diagnostics(struct fe_test_unit *unit, const char *source);
static unsigned long count_errors(const char *source, enum fe_standard standard);
static void check_errors(const char *source, enum fe_standard standard, unsigned long expected);
static void check_type(const char *source, const char *name, const char *expected);
static void check_message(const char *source, enum fe_standard standard, unsigned flags, unsigned long errors, const char *text);
static int run_program(const char *source, int *exit_status);
static void check_run(const char *source, int expected);
static const struct ir_symbol *find_symbol(const struct fe_test_unit *unit, const char *name);
static int image_is_zero(const struct ir_symbol *symbol);
static double image_double(const struct ir_symbol *symbol);
static uint32_t image_u32(const struct ir_symbol *symbol);
static unsigned count_thread_local(const struct fe_test_unit *unit);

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
	else
		unit->pp_options.standard = PP_STD_C99;

	/* The keyword table depends on the standard. */
	fe_lexer_init(&unit->ctx.lexer, unit->pp, &unit->ctx.arena, unit->target, &unit->options, &unit->diag);
}

/*
 * Opens source under standard with the fe_test flags: 0, or -1.
 */
static int
open_unit(
	struct fe_test_unit *unit,
	const char *source,
	enum fe_standard standard,
	unsigned flags)
{
	int status;

	/* Opens the unit; the caller parses or translates it. */
	status = fe_test_open(unit, "x86_64", source, flags);
	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	use_standard(unit, standard);

	/* Succeeded: the unit is open. */
	return 0;
}

/*
 * Prints the source and the diagnostics of a unit, to help read a failure.
 */
static void
print_diagnostics(
	struct fe_test_unit *unit,
	const char *source)
{
	char chunk[512];
	size_t count;

	printf("  source: %s", source);

	/* Reads back everything written to the diagnostics file and prints it. */
	fflush(unit->diag.stream);
	fseek(unit->diag.stream, 0, SEEK_SET);
	printf("  diagnostics:\n");

	/* Prints the file a chunk at a time until it ends. */
	for (;;) {
		count = fread(chunk, 1, sizeof(chunk) - 1, unit->diag.stream);
		if (count == 0)
			break;

		chunk[count] = 0;
		printf("%s", chunk);
	}
}

/*
 * Parses source under standard, without code generation, and returns the number of errors.
 */
static unsigned long
count_errors(
	const char *source,
	enum fe_standard standard)
{
	struct fe_test_unit unit;
	unsigned long found;
	int status;

	status = open_unit(&unit, source, standard, FE_TEST_NO_CODEGEN);
	if (status != 0)
		return 0;

	/* The whole unit is parsed and checked. */
	fe_test_parse(&unit);
	found = fe_test_error_count(&unit);
	fe_test_close(&unit);

	/* Succeeded: the number of errors. */
	return found;
}

/*
 * Checks that source gives exactly expected errors under standard, and prints what was said when it does not.
 */
static void
check_errors(
	const char *source,
	enum fe_standard standard,
	unsigned long expected)
{
	struct fe_test_unit unit;
	unsigned long found;
	int status;

	status = open_unit(&unit, source, standard, FE_TEST_NO_CODEGEN);
	if (status != 0)
		return;

	/* The whole unit is parsed and checked. */
	fe_test_parse(&unit);
	found = fe_test_error_count(&unit);
	if (found != expected)
		print_diagnostics(&unit, source);

	CHECK_U64(found, expected);
	fe_test_close(&unit);
}

/*
 * Checks that source gives exactly errors errors under standard with the fe_test flags, and that a diagnostic holds text.
 */
static void
check_message(
	const char *source,
	enum fe_standard standard,
	unsigned flags,
	unsigned long errors,
	const char *text)
{
	struct fe_test_unit unit;
	unsigned long found;
	int status;
	int has_text;

	status = open_unit(&unit, source, standard, flags | FE_TEST_NO_CODEGEN);
	if (status != 0)
		return;

	/* The whole unit is parsed; the count and the message are both judged. */
	fe_test_parse(&unit);
	found = fe_test_error_count(&unit);
	has_text = fe_test_diag_contains(&unit, text);
	if (found != errors || has_text == 0)
		print_diagnostics(&unit, source);

	CHECK_U64(found, errors);
	CHECK_I64(has_text, 1);
	fe_test_close(&unit);
}

/*
 * Checks that the C23 source has no error and that the file-scope name has the printed type expected.
 */
static void
check_type(
	const char *source,
	const char *name,
	const char *expected)
{
	struct fe_test_unit unit;
	const char *text;
	unsigned long found;
	int status;

	status = open_unit(&unit, source, FE_STD_C23, FE_TEST_NO_CODEGEN);
	if (status != 0)
		return;

	/* The unit has no error, and the type of the name is the one the standard gives. */
	fe_test_parse(&unit);
	found = fe_test_error_count(&unit);
	if (found != 0)
		print_diagnostics(&unit, source);

	CHECK_U64(found, 0);
	text = fe_test_type_of(&unit, name);
	CHECK(text != NULL);
	if (text != NULL)
		CHECK_STR(text, expected);

	fe_test_close(&unit);
}

/*
 * Compiles the C23 source and runs main in the interpreter: 0, or -1 when the program does not translate or does not exit.
 */
static int
run_program(
	const char *source,
	int *exit_status)
{
	struct fe_test_unit unit;
	struct ir_interp_options options;
	struct ir_interp_result result;
	int status;
	int outcome;

	*exit_status = -1;

	/* Opens the unit with code generation on, then translates it. */
	status = open_unit(&unit, source, FE_STD_C23, 0);
	if (status != 0)
		return -1;

	status = fe_test_compile(&unit);
	if (status != 0) {
		print_diagnostics(&unit, source);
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
 * Checks that the C23 program source runs and exits with expected.
 */
static void
check_run(
	const char *source,
	int expected)
{
	int exit_status;
	int status;

	status = run_program(source, &exit_status);
	if (status != 0 || exit_status != expected)
		printf("  source: %s", source);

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
 * Tells whether the initial image of an object is all zeros with no pointer in it: 1 or 0.
 */
static int
image_is_zero(
	const struct ir_symbol *symbol)
{
	const unsigned char *bytes;
	size_t index;

	if (symbol->data == NULL)
		return 0;

	if (symbol->data->relocs.count != 0)
		return 0;

	/* Every byte that is kept is zero; an image with no bytes is zero-filled. */
	bytes = (const unsigned char *)symbol->data->bytes.data;
	for (index = 0; index < symbol->data->bytes.length; index++) {
		if (bytes[index] != 0)
			return 0;
	}

	/* Succeeded: nothing but zeros. */
	return 1;
}

/*
 * Reads the first eight bytes of the initial image of an object as a double.
 *
 * An image that is shorter than eight bytes is zero-filled, as the section of
 * the object would be.
 */
static double
image_double(
	const struct ir_symbol *symbol)
{
	unsigned char bytes[8];
	double value;
	size_t index;
	size_t length;

	/* The bytes that are kept are copied; the rest of the object is zero. */
	memset(bytes, 0, sizeof(bytes));
	if (symbol->data != NULL) {
		length = symbol->data->bytes.length;
		if (length > sizeof(bytes))
			length = sizeof(bytes);

		for (index = 0; index < length; index++)
			bytes[index] = ((const unsigned char *)symbol->data->bytes.data)[index];
	}

	memcpy(&value, bytes, sizeof(value));

	/* Succeeded: the value in the first eight bytes. */
	return value;
}

/*
 * Reads the first four bytes of the initial image of an object as a little-endian integer.
 */
static uint32_t
image_u32(
	const struct ir_symbol *symbol)
{
	const unsigned char *bytes;
	uint32_t value;
	size_t index;
	size_t length;

	value = 0;

	/* Each byte that is kept is placed from the lowest; the rest is zero. */
	if (symbol->data != NULL) {
		bytes = (const unsigned char *)symbol->data->bytes.data;
		length = symbol->data->bytes.length;
		if (length > 4)
			length = 4;

		for (index = 0; index < length; index++)
			value |= (uint32_t)bytes[index] << (8 * index);
	}

	/* Succeeded: the value in the first four bytes. */
	return value;
}

/*
 * Counts the object symbols of a translated unit that are thread-local.
 */
static unsigned
count_thread_local(
	const struct fe_test_unit *unit)
{
	const struct ir_symbol *symbol;
	uint32_t index;
	uint32_t total;
	unsigned count;

	count = 0;
	total = ir_symbol_count(&unit->module);

	/* Each symbol that is a thread-local object is counted. */
	for (index = 0; index < total; index++) {
		symbol = ir_symbol_at(&unit->module, index);
		if (symbol->kind == IR_SYM_OBJECT && symbol->thread_local != 0)
			count++;
	}

	/* Succeeded: the number of thread-local objects. */
	return count;
}

/*
 * Checks a constexpr integer in integer constant expressions.
 *
 * Values referenced: [C23] 6.6p7 and 6.6p8 (a named constant of integer
 * type is an operand of an integer constant expression), 6.7.2p3 (the
 * object is constexpr), 6.7.7 (an array length that is an integer constant
 * expression gives an array that is not variably modified), 6.8.5 (a case
 * label takes an integer constant expression).
 */
static void
test_constexpr_ice(void)
{
	/* The length of an array is the named constant, at file scope and in a block. */
	check_type("constexpr int N = 4;\nint a[N];\n", "a", "array[4] of int");
	check_run("int main(void)\n{\n\tconstexpr int N = 3;\n\tint a[N];\n\t_Static_assert(sizeof(int[N]) == 12, \"\");\n\treturn sizeof a;\n}\n", 12);

	/* An enumeration constant takes the value of an expression over the named constant: 4 * 2. */
	check_type("constexpr int N = 4;\nenum { E = N * 2 };\nint a[E];\n", "a", "array[8] of int");

	/* A static assertion takes it, and fails exactly when the value says. */
	check_errors("constexpr int N = 4;\n_Static_assert(N == 4, \"\");\n", FE_STD_C23, 0);
	check_errors("constexpr int N = 4;\n_Static_assert(N == 5, \"\");\n", FE_STD_C23, 1);

	/* A case label takes it. */
	check_run("int main(void)\n{\n\tconstexpr int N = 4;\n\tswitch (4) {\n\tcase N:\n\t\treturn 9;\n\t}\n\treturn 1;\n}\n", 9);

	/* A bit-field width takes it. */
	check_errors("constexpr int N = 3;\nstruct s { unsigned b : N; };\n", FE_STD_C23, 0);

	/* The name is a constant that was written 'constexpr auto' too: the type is that of the initializer. */
	check_type("constexpr auto K = 3;\nint a[K];\n", "a", "array[3] of int");

	/* constexpr is not a keyword before C23. */
	CHECK(count_errors("constexpr int N = 4;\n", FE_STD_C17) != 0);
}

/*
 * Checks members of constexpr structures.
 *
 * Values referenced: [C23] 6.6p7 (a member of a named constant of structure
 * type, reached with '.', is a named constant), 6.7.2 EXAMPLE 1 (a
 * structure object is initialized from a constexpr structure object of the
 * same type, and a null pointer member stays a null pointer).
 */
static void
test_constexpr_struct_member(void)
{
	struct fe_test_unit unit;
	const struct ir_symbol *symbol;
	int status;

	/* The member S.a is 1, so the array has two elements. */
	check_type("constexpr struct s { int a; double b; } S = {1, 2.5};\nint arr[S.a + 1];\n", "arr", "array[2] of int");

	/* A copy of a constexpr structure is a constexpr structure with the same members. */
	check_type("constexpr struct t { int v; } T1 = {5};\nconstexpr struct t T2 = T1;\nint arr2[T2.v];\n", "arr2", "array[5] of int");

	/* EXAMPLE 1: A holds a null pointer and B copies it. */
	check_errors("struct s { void *p; };\nconstexpr struct s A = { nullptr };\nconstexpr struct s B = A;\n", FE_STD_C23, 0);

	/* The null pointer member of the copy initializes a pointer of static storage with 8 zero bytes. */
	status = open_unit(&unit, "struct s { void *p; };\nconstexpr struct s A = { nullptr };\nconstexpr struct s B = A;\nstatic void *q = B.p;\n", FE_STD_C23, 0);
	if (status == 0) {
		status = fe_test_compile(&unit);
		if (status != 0)
			print_diagnostics(&unit, "example 1\n");

		CHECK_I64(status, 0);
		symbol = find_symbol(&unit, "q");
		CHECK(symbol != NULL);
		if (symbol != NULL) {
			CHECK_U64(symbol->size, 8);
			CHECK_I64(image_is_zero(symbol), 1);
		}

		fe_test_close(&unit);
	}

	/* A nested member is reached through two '.': the inner value 7 gives seven elements. */
	check_type("constexpr struct o { int x; struct i { int y; } in; } O = {1, {7}};\nint arr3[O.in.y];\n", "arr3", "array[7] of int");

	/* A member of a block-scope constant, read in a block. */
	check_run("int main(void)\n{\n\tconstexpr struct p { int a; int b; } P = {3, 4};\n\tint arr[P.b];\n\treturn sizeof arr / sizeof arr[0] + P.a;\n}\n", 7);

	/* A member the initializer leaves out is zero, of an integer, a floating and a complex type: 0 + 2, (int)0.0 + 3. */
	check_type("constexpr struct { int a; int b; } P = {1};\nint arr[P.b + 2];\n", "arr", "array[2] of int");
	check_type("constexpr struct { double d; int i; } F = {.i = 1};\nint arr[(int)F.d + 3];\n", "arr", "array[3] of int");
	check_type("constexpr struct { int a; } E = {};\nint arr[E.a + 1];\n", "arr", "array[1] of int");
	check_errors("constexpr struct { _Complex double z; int i; } C = {.i = 1};\nstatic _Complex double w = C.z;\n", FE_STD_C23, 0);

	/* The floating members of every width are named constants: (int)2.5f is 2 and (int)3.5L is 3. */
	check_type("constexpr struct { float f; long double l; } W = {2.5f, 3.5L};\nint arr[(int)W.f + (int)W.l];\n", "arr", "array[5] of int");

	/* Bit-fields in one storage unit are told apart: 17 and 5; a negative signed field is sign-extended, so -2 + 4 is 2. */
	check_type("constexpr struct { unsigned a : 3; unsigned b : 5; } B = {5, 17};\nint arr[B.b];\n", "arr", "array[17] of int");
	check_type("constexpr struct { unsigned a : 3; unsigned b : 5; } B = {5, 17};\nint arr[B.a];\n", "arr", "array[5] of int");
	check_type("constexpr struct { int a : 3; } N = {-2};\nint arr[N.a + 4];\n", "arr", "array[2] of int");

	/* Two bit-fields of one width are told apart by their positions: 1 and 2. */
	check_type("constexpr struct { unsigned a : 3; unsigned b : 3; } D = {1, 2};\nint arr[D.b];\n", "arr", "array[2] of int");
	check_type("constexpr struct { unsigned a : 3; unsigned b : 3; } D = {1, 2};\nint arr[D.a];\n", "arr", "array[1] of int");

	/* A copy of a part of a constant: a nested structure, a structure with bit-fields, and a structure with a string. */
	check_type("constexpr struct o { int x; struct i { int y; } in; } O = {1, {7}};\nconstexpr struct i I2 = O.in;\nint arr[I2.y];\n", "arr", "array[7] of int");
	check_type("constexpr struct bf { unsigned a : 3; unsigned b : 5; } B1 = {5, 17};\nconstexpr struct bf B2 = B1;\nint arr[B2.b];\n", "arr", "array[17] of int");
	status = open_unit(&unit, "struct st { char c[4]; };\nconstexpr struct w { int p; struct st s; } W = {1, {\"ab\"}};\nconstexpr struct st S3 = W.s;\nconst struct st *g(void)\n{\n\treturn &S3;\n}\n", FE_STD_C23, 0);
	if (status == 0) {
		status = fe_test_compile(&unit);
		if (status != 0)
			print_diagnostics(&unit, "copy with a string\n");

		CHECK_I64(status, 0);
		symbol = find_symbol(&unit, "S3");
		CHECK(symbol != NULL);
		if (symbol != NULL) {
			CHECK_U64(symbol->size, 4);
			CHECK_U64(image_u32(symbol), 0x6261);
		}

		fe_test_close(&unit);
	}
}

/*
 * Checks the scope of a constexpr identifier.
 *
 * Values referenced: [C23] 6.2.1p7 (the scope of an identifier that is a
 * constexpr object begins just after its declarator: the identifier is
 * not declared in its own initializer, though the name is visible), 6.7.2p5
 * (the initializer is a constant expression), 6.6p7.
 */
static void
test_constexpr_scope(void)
{
	/* The name in its own initializer is no constant: an error, exactly one. */
	check_errors("int n = 1;\nvoid f(void)\n{\n\tconstexpr int n = n + 1;\n}\n", FE_STD_C23, 1);

	/* A later declarator of the same declaration may use an earlier one: b is 1 + 1. */
	check_type("constexpr int a = 1, b = a + 1;\nint c[b];\n", "c", "array[2] of int");

	/* An inner constexpr hides the outer one only after its declarator. */
	check_run("constexpr int n = 5;\nint main(void)\n{\n\tconstexpr int m = n + 1;\n\treturn m;\n}\n", 6);
}

/*
 * Checks the exact representation of constexpr values.
 *
 * Values referenced: [C23] 6.7.2p5 and 6.7.2p6 (the value of the initializer
 * is exactly representable in the type of the object, and an
 * initializer that would change when converted is a constraint
 * violation), 5.2.4.2.2 (float and double formats), 6.3.1.2 (_Bool).
 */
static void
test_constexpr_exactness(void)
{
	/* An integer outside the range of its type changes when converted: 256 is not an unsigned char, 200 is not a signed char. */
	check_errors("constexpr unsigned char c = 256;\n", FE_STD_C23, 1);
	check_errors("constexpr signed char s = 200;\n", FE_STD_C23, 1);

	/* The limits themselves are exact. */
	check_errors("constexpr unsigned char c = 255;\nconstexpr signed char s = -128;\nconstexpr signed char t = 127;\n", FE_STD_C23, 0);

	/* A fraction is lost in an integer; 0.1 is not representable in a float; 1e39 is beyond a float. */
	check_errors("constexpr int i = 1.5;\n", FE_STD_C23, 1);
	check_errors("constexpr float f = 0.1;\n", FE_STD_C23, 1);
	check_errors("constexpr float f = 1e39;\n", FE_STD_C23, 1);

	/* A bool holds only 0 and 1. */
	check_errors("constexpr bool b = 2;\n", FE_STD_C23, 1);
	check_errors("constexpr bool b = 1;\n", FE_STD_C23, 0);

	/* Values that are exact: 0.5 is a power of two, 1 fits a double, 'a' is 97. */
	check_errors("constexpr float g = 0.5;\n", FE_STD_C23, 0);
	check_errors("constexpr double d = 1;\n", FE_STD_C23, 0);
	check_errors("constexpr long l = 'a';\n", FE_STD_C23, 0);

	/* A float literal is already a float, so 0.1f is exact in a float; 0.1 is exact in a double. */
	check_errors("constexpr float h = 0.1f;\nconstexpr double e = 0.1;\n", FE_STD_C23, 0);

	/* An element of an array and a member of a structure are judged like a single object. */
	check_errors("constexpr unsigned char a[2] = {1, 256};\n", FE_STD_C23, 1);

	/* A negative value is not in an unsigned type, 0 is; an unsigned value above the range of a signed type is not in it. */
	check_errors("constexpr unsigned char n = -1;\n", FE_STD_C23, 1);
	check_errors("constexpr unsigned char z = 0;\n", FE_STD_C23, 0);
	check_errors("constexpr unsigned int u = -1;\n", FE_STD_C23, 1);
	check_errors("constexpr long l = 18446744073709551615ull;\n", FE_STD_C23, 1);
	check_errors("constexpr long l = 9223372036854775807;\n", FE_STD_C23, 0);

	/* The message says what went wrong: a value that changes, a pointer that is not null, and an initializer that is no constant. */
	check_message("constexpr unsigned char c = 256;\n", FE_STD_C23, 0, 1, "changes value");
	check_message("constexpr int *p = 1;\n", FE_STD_C23, 0, 1, "not a null pointer");
	check_message("int v;\nconstexpr int c = v;\n", FE_STD_C23, 0, 1, "not constant");
	check_errors("constexpr struct { signed char c; } s = {200};\n", FE_STD_C23, 1);

	/* A bit-field is judged by its width: 8 does not fit three bits, 7 does. */
	check_errors("constexpr struct { unsigned b : 3; } s = {8};\n", FE_STD_C23, 1);
	check_errors("constexpr struct { unsigned b : 3; } s = {7};\n", FE_STD_C23, 0);

	/* A pointer must be null, so the value does not change. */
	check_errors("constexpr int *p = 0;\n", FE_STD_C23, 0);
	check_errors("int x;\nconstexpr int *p = &x;\n", FE_STD_C23, 1);

	/* A string literal initializes a char array when every byte keeps its value. */
	check_errors("constexpr char s[] = \"abc\";\n", FE_STD_C23, 0);
	check_errors("constexpr unsigned char s[] = \"abc\";\n", FE_STD_C23, 0);

	/* A character with its high bit set is negative in a signed char (as here) and above the range of an unsigned char: "\x80" and "\xff" do not fit, "\x7f" does. */
	check_errors("constexpr unsigned char s[] = \"\\x80\";\n", FE_STD_C23, 1);
	check_errors("constexpr unsigned char s[] = \"\\xff\";\n", FE_STD_C23, 1);
	check_errors("constexpr unsigned char s[] = \"\\x7f\";\n", FE_STD_C23, 0);
	check_errors("constexpr signed char s[] = \"\\xff\";\n", FE_STD_C23, 0);
	check_errors("constexpr char s[] = \"\\xff\";\n", FE_STD_C23, 0);

	/* The same through a structure, an array of structures and an array of arrays: the element that holds the byte is the one judged. */
	check_errors("constexpr struct { int p; unsigned char c[2]; } s = {1, \"\\xff\"};\n", FE_STD_C23, 1);
	check_errors("constexpr struct { int p; unsigned char c[2]; } s = {1, \"a\"};\n", FE_STD_C23, 0);
	check_errors("constexpr unsigned char s[2][3] = {\"ab\", \"\\xff\"};\n", FE_STD_C23, 1);
	check_errors("constexpr struct { char a[2]; unsigned char b[2]; } s = {\"x\", \"\\xff\"};\n", FE_STD_C23, 1);
	check_errors("constexpr struct { unsigned char a[2]; char b[2]; } s = {\"x\", \"\\xff\"};\n", FE_STD_C23, 0);
	check_errors("constexpr char s[2][3] = {\"ab\", \"\\xff\"};\n", FE_STD_C23, 0);

	/* A UTF-8 string has unsigned characters in C23: they fit an unsigned char and not a signed one. */
	check_errors("constexpr unsigned char s[] = u8\"\\xff\";\n", FE_STD_C23, 0);
	check_errors("constexpr signed char s[] = u8\"\\xff\";\n", FE_STD_C23, 1);

	/* A pointer takes null only: 1 is no null pointer. */
	check_errors("constexpr int *p = 1;\n", FE_STD_C23, 1);

	/* A signed bit-field of three bits holds -4 to 3. */
	check_errors("constexpr struct { int a : 3; } s = {-4};\n", FE_STD_C23, 0);
	check_errors("constexpr struct { int a : 3; } s = {4};\n", FE_STD_C23, 1);
	check_errors("constexpr struct { int a : 3; } s = {-5};\n", FE_STD_C23, 1);

	/* A complex object is judged by the format of its parts: 0.5f is exact in a float, 0.1 is not. */
	check_errors("constexpr float _Complex z = 0.5f;\n", FE_STD_C23, 0);
	check_message("constexpr float _Complex z = 0.1;\n", FE_STD_C23, 0, 1, "changes value");
}

/*
 * Checks the types and specifiers constexpr refuses.
 *
 * Values referenced: [C23] 6.7.2p2 (constexpr with auto, register or static
 * only; an object, not a function), 6.7.2p3 (the type has none of the
 * qualifiers or properties atomic, volatile, restrict and variably
 * modified), 6.7.2p4 (an initializer is required).
 */
static void
test_constexpr_type_errors(void)
{
	/* The refused types, each once. */
	check_errors("constexpr _Atomic int a = 0;\n", FE_STD_C23, 1);
	check_errors("constexpr volatile int v = 0;\n", FE_STD_C23, 1);
	check_errors("constexpr int *restrict r = 0;\n", FE_STD_C23, 1);
	check_errors("constexpr struct { volatile int v; } s = {0};\n", FE_STD_C23, 1);
	check_errors("void f(int n)\n{\n\tconstexpr int a[n] = {0};\n}\n", FE_STD_C23, 1);

	/* An initializer is required. */
	check_errors("constexpr int x;\n", FE_STD_C23, 1);

	/* The reasons are the ones the standard gives. */
	check_message("constexpr thread_local int x = 1;\n", FE_STD_C23, 0, 1, "thread_local");
	check_message("typedef constexpr int T;\n", FE_STD_C23, 0, 1, "typedef");
	check_message("constexpr volatile int v = 0;\n", FE_STD_C23, 0, 1, "volatile");
	check_message("struct s { constexpr int x; };\n", FE_STD_C23, 0, 1, "storage class");
	check_message("constexpr constexpr int x = 1;\n", FE_STD_C23, 0, 1, "duplicate");
	check_errors("constexpr volatile int v = 0, w = 1;\n", FE_STD_C23, 1);

	/* The refused storage classes and entities. */
	check_errors("extern constexpr int y = 0;\n", FE_STD_C23, 1);
	check_errors("constexpr int f(void);\n", FE_STD_C23, 1);
	check_errors("constexpr int f(void) { return 0; }\n", FE_STD_C23, 1);
	check_errors("typedef constexpr int T;\n", FE_STD_C23, 1);
	check_errors("void f(constexpr int x);\n", FE_STD_C23, 1);

	/* The allowed storage classes. */
	check_errors("static constexpr int z = 0;\n", FE_STD_C23, 0);
	check_errors("void f(void)\n{\n\tregister constexpr int w = 0;\n}\n", FE_STD_C23, 0);
	check_errors("void f(void)\n{\n\tstatic constexpr int w = 0;\n\tauto constexpr int u = 1;\n}\n", FE_STD_C23, 0);
}

/*
 * Checks that a constexpr object is const.
 *
 * Values referenced: [C23] 6.7.2p5 (the object is const-qualified as if the
 * qualifier were written), 6.5.17.2p2 (the left operand of an assignment is
 * not const), 6.5.4.2 (the address of an object).
 */
static void
test_constexpr_implicit_const(void)
{
	/* Assigning to it is an error, once. */
	check_errors("void f(void)\n{\n\tconstexpr int k = 1;\n\tk = 2;\n}\n", FE_STD_C23, 1);

	/* Its address is a pointer to const int: no error to take it, and none to store it in a pointer to const. */
	check_errors("void f(void)\n{\n\tconstexpr int k = 1;\n\tconst int *p = &k;\n}\n", FE_STD_C23, 0);

	/* The type shows the qualifier, on the element for an array. */
	check_type("constexpr int K = 1;\n", "K", "const int");
	check_type("constexpr int t[2] = {1, 2};\n", "t", "array[2] of const int");
}

/*
 * Checks the linkage of a file-scope constexpr object.
 *
 * Values referenced: [C23] 6.7.2p2 (a constexpr object at file scope has
 * internal linkage), 6.2.2p3 (a file-scope const object keeps external
 * linkage with no storage-class specifier).
 */
static void
test_constexpr_linkage(void)
{
	struct fe_test_unit unit;
	const struct ir_symbol *symbol;
	int status;

	/* Takes the address so that the object is emitted, and writes a const object beside it for contrast. */
	status = open_unit(&unit, "constexpr int K = 3;\nconst int E = 4;\nconst int *get(void)\n{\n\treturn &K;\n}\nconst int *gete(void)\n{\n\treturn &E;\n}\n", FE_STD_C23, 0);
	if (status == 0) {
		status = fe_test_compile(&unit);
		if (status != 0)
			print_diagnostics(&unit, "linkage\n");

		CHECK_I64(status, 0);
		symbol = find_symbol(&unit, "K");
		CHECK(symbol != NULL);
		if (symbol != NULL) {
			CHECK_I64(symbol->linkage, IR_LINK_INTERNAL);
			CHECK_U64(image_u32(symbol), 3);
		}

		symbol = find_symbol(&unit, "E");
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK_I64(symbol->linkage, IR_LINK_EXTERNAL);

		fe_test_close(&unit);
	}
}

/*
 * Checks that an array element is not a named constant.
 *
 * Values referenced: [C23] 6.6p7 (only the object itself, a member of a
 * structure or union object, and a compound literal are named constants;
 * an element of an array is not), 6.7.7p4 (a length that is not an integer
 * constant expression makes a variable length array).
 */
static void
test_constexpr_array_not_constant(void)
{
	/* In a block the array would be variable, which a static assertion on its size tells. */
	check_errors("void f(void)\n{\n\tconstexpr int t[2] = {1, 2};\n\t_Static_assert(sizeof(int[t[0]]) == 4, \"\");\n}\n", FE_STD_C23, 1);

	/* A named scalar gives a constant size: the same static assertion holds. */
	check_errors("void f(void)\n{\n\tconstexpr int n = 1;\n\t_Static_assert(sizeof(int[n]) == 4, \"\");\n}\n", FE_STD_C23, 0);

	/* At file scope a length that is not constant is an error. */
	check_errors("constexpr int t[2] = {1, 2};\nint u[t[0]];\n", FE_STD_C23, 1);
}

/*
 * Checks members of constexpr unions.
 *
 * Values referenced: [C23] 6.6p16 (a union member is a constant only when it
 * is the member the initializer gave), 6.7.2p5.
 */
static void
test_constexpr_union_member(void)
{
	/* The member i was initialized, so U.i is 3 and the array has three elements. */
	check_type("constexpr union { int i; float f; } U = { .i = 3 };\nint a[U.i];\n", "a", "array[3] of int");

	/* The member f was not, so (int)U.f is no constant, and the length is an error, once. */
	check_message("constexpr union { int i; float f; } U = { .i = 3 };\nint b[(int)U.f];\n", FE_STD_C23, 0, 1, "not the one its initializer sets");

	/* With no designation the first member is the one: U.i is 0, 0 + 2 elements. */
	check_type("constexpr union { int i; float f; } V = { 2 };\nint c[V.i];\n", "c", "array[2] of int");

	/* The other member, when it is the one set, is a constant of its own type: (int)W.f is 4. */
	check_type("constexpr union { int i; float f; } W = { .f = 4.0f };\nint d[(int)W.f];\n", "d", "array[4] of int");

	/* With an empty initializer the first member is zero and the other is not set: 0 + 1 elements, and an error for the other. */
	check_type("constexpr union { int i; float f; } E = {};\nint e[E.i + 1];\n", "e", "array[1] of int");
	check_type("constexpr struct { int p; union { int i; float f; } u; } E2 = {1};\nint e2[E2.u.i + 1];\n", "e2", "array[1] of int");
	check_type("constexpr struct { int p; union { int i; float f; } u; } E3 = {1, { .f = 2.0f }};\nint e3[(int)E3.u.f];\n", "e3", "array[2] of int");
	check_message("constexpr union { int i; float f; } E = {};\nint f[(int)E.f + 1];\n", FE_STD_C23, 0, 1, "not the one its initializer sets");

	/* An aggregate member is the one set when it holds every store: s.b is 2. */
	check_type("constexpr union { struct { int a; int b; } s; int c; } A = { .s = {1, 2} };\nint g[A.s.b];\n", "g", "array[2] of int");

	/* A union inside a structure at an offset: the stores are found at that offset. */
	check_type("constexpr struct { int p; union { int i; float f; } u; } N = {1, { .i = 6 }};\nint m[N.u.i];\n", "m", "array[6] of int");

	/* An aggregate member is refused when a store lies outside it: t holds both stores, s only the first. */
	check_type("constexpr union { struct { int a; } s; struct { int a; int b; } t; } T = { .t = {1, 2} };\nint n[T.t.b];\n", "n", "array[2] of int");
	check_message("constexpr union { struct { int a; } s; struct { int a; int b; } t; } T = { .t = {1, 2} };\nint n[T.s.a];\n", FE_STD_C23, 0, 1, "not the one its initializer sets");

	/* A store that follows the union in its structure is not a store of the union: the member s is still the one. */
	check_type("constexpr struct { union { struct { int a; } s; float f; } u; int q; } X = { { .s = {2} }, 5 };\nint o[X.u.s.a];\n", "o", "array[2] of int");
	check_message("constexpr struct { int p; union { int i; float f; } u; } N = {1, { .i = 6 }};\nint m[(int)N.u.f];\n", FE_STD_C23, 0, 1, "not the one its initializer sets");
}

/*
 * Checks null pointers from named constants.
 *
 * Values referenced: [C23] 6.3.2.3p3 (an integer constant expression with the
 * value 0 is a null pointer constant, and so is nullptr), 6.6p7 (a named
 * constant of integer type is an integer constant expression; a named
 * constant of pointer type is not an integer constant expression, so it is
 * not a null pointer constant), 6.5.17.2p1 (a pointer of one object type
 * is not assigned to another).
 */
static void
test_constexpr_null_pointer(void)
{
	/* A named integer zero is a null pointer constant. */
	check_errors("constexpr int Z = 0;\nint *p = Z;\n", FE_STD_C23, 0);

	/* A named nullptr in a void pointer converts to any object pointer. */
	check_errors("constexpr void *V = nullptr;\nint *q = V;\n", FE_STD_C23, 0);

	/* A named null char pointer is not a null pointer constant, so the pointer types differ: the diagnostic names them, and it is no error. */
	check_message("constexpr char *C = nullptr;\nint *r = C;\n", FE_STD_C23, 0, 0, "incompatible pointer types");

	/* A named null pointer is no integer constant expression: it cannot size an array. */
	check_errors("constexpr void *V = nullptr;\nint a[(long)V + 1];\n", FE_STD_C23, 1);
}

/*
 * Checks storage-class specifiers of compound literals.
 *
 * Values referenced: [C23] 6.5.3.6p3 (a compound literal may begin with
 * storage-class specifiers constexpr, register, static and thread_local,
 * and no other), 6.5.3.6p4 (static: static storage duration), 6.5.3.6p10
 * (a compound literal with constexpr is a constant with its value),
 * 6.7.2p5.
 */
static void
test_compound_literal_storage(void)
{
	struct fe_test_unit unit;
	int status;

	/* A static compound literal in a function is one object: both calls give the same address, and the value is 5. */
	check_run("int *f(void)\n{\n\treturn &(static int){5};\n}\nint main(void)\n{\n\treturn f() == f() && *f() == 5;\n}\n", 1);

	/* A constexpr compound literal is a constant: seven elements. */
	check_type("int a[(constexpr int){7}];\n", "a", "array[7] of int");

	/* The storage classes that are refused. */
	check_errors("void f(void)\n{\n\t(void)(extern int){1};\n}\n", FE_STD_C23, 1);
	check_errors("void f(void)\n{\n\t(void)(typedef int){1};\n}\n", FE_STD_C23, 1);
	check_errors("void f(void)\n{\n\t(void)(auto int){1};\n}\n", FE_STD_C23, 1);

	/* The ones that are allowed. */
	check_errors("void f(void)\n{\n\t(void)(register int){1};\n\t(void)(static int){1};\n\t(void)(constexpr int){1};\n\t(void)(static thread_local int){1};\n}\n", FE_STD_C23, 0);

	/* A thread_local literal in a block needs static; static and register, and constexpr and thread_local, do not go together. */
	check_errors("void f(void)\n{\n\t(void)(thread_local int){1};\n}\n", FE_STD_C23, 1);
	check_errors("void f(void)\n{\n\t(void)(static register int){1};\n}\n", FE_STD_C23, 1);
	check_errors("void f(void)\n{\n\t(void)(constexpr thread_local int){1};\n}\n", FE_STD_C23, 1);

	/* A literal with thread_local is a thread-local object, and a static one is not. */
	status = open_unit(&unit, "int *f(void)\n{\n\treturn &(static thread_local int){5};\n}\n", FE_STD_C23, 0);
	if (status == 0) {
		status = fe_test_compile(&unit);
		if (status != 0)
			print_diagnostics(&unit, "thread_local literal\n");

		CHECK_I64(status, 0);
		CHECK_U64(count_thread_local(&unit), 1);
		fe_test_close(&unit);
	}

	status = open_unit(&unit, "int *f(void)\n{\n\treturn &(static int){5};\n}\n", FE_STD_C23, 0);
	if (status == 0) {
		status = fe_test_compile(&unit);
		CHECK_I64(status, 0);
		CHECK_U64(count_thread_local(&unit), 0);
		fe_test_close(&unit);
	}

	/* A constexpr literal is const; assigning to it is an error. */
	check_errors("void f(void)\n{\n\t(constexpr int){1} = 2;\n}\n", FE_STD_C23, 1);

	/* The size of a literal that begins with a storage class: one int, and an array of three. */
	check_run("int main(void)\n{\n\treturn sizeof (static int){1};\n}\n", 4);
	check_run("int main(void)\n{\n\treturn sizeof (constexpr int[]){1, 2, 3};\n}\n", 12);

	/* The members of a constexpr literal of a structure type are named constants. */
	check_type("int a[(constexpr struct { int n; }){4}.n];\n", "a", "array[4] of int");

	/* A named floating literal constant under a cast: (int)2.5 is 2. */
	check_type("int a[(int)(constexpr double){2.5}];\n", "a", "array[2] of int");

	/* The values of a constexpr literal have to be exact in its type, as for an object. */
	check_errors("void f(void)\n{\n\t(void)(constexpr unsigned char){256};\n}\n", FE_STD_C23, 1);
	check_errors("void f(void)\n{\n\t(void)(constexpr unsigned char){255};\n}\n", FE_STD_C23, 0);

	/* A literal that begins with a storage class still needs its braces. */
	check_message("void f(void)\n{\n\t(void)(static int)3;\n}\n", FE_STD_C23, 0, 1, "needs a list in braces");

	/* The type of a constexpr literal is judged like the type of a constexpr object, in its first member too. */
	check_message("void f(void)\n{\n\t(void)(constexpr volatile int){1};\n}\n", FE_STD_C23, 0, 1, "volatile");
	check_errors("void f(void)\n{\n\t(void)(constexpr struct { volatile int v; int w; }){0, 1};\n}\n", FE_STD_C23, 1);
	check_errors("void f(void)\n{\n\t(void)(constexpr struct { int w; volatile int v; }){0, 1};\n}\n", FE_STD_C23, 1);

	/* The address of a register literal is refused (6.5.4.2p1), and that of a static one is not. */
	check_errors("void f(void)\n{\n\t(void)&(register int){1};\n}\n", FE_STD_C23, 1);
	check_errors("void f(void)\n{\n\t(void)&(static int){1};\n}\n", FE_STD_C23, 0);

	/* Before C23 the specifiers do not belong to a compound literal. */
	CHECK(count_errors("void f(void)\n{\n\t(void)(static int){1};\n}\n", FE_STD_C17) != 0);
}

/*
 * Checks named floating constants.
 *
 * Values referenced: [C23] 6.6p7 and 6.6p8 (a floating named constant is an
 * operand of an arithmetic constant expression, and in an integer constant
 * expression only as the immediate operand of a cast), 6.6p10 (an
 * arithmetic constant expression is allowed in an initializer of static
 * storage), 5.2.4.2.2 (0.5 * 2 is 1.0 in binary64).
 */
static void
test_constexpr_float_named(void)
{
	struct fe_test_unit unit;
	const struct ir_symbol *symbol;
	int status;

	/* A static double takes 0.5 * 2, which is 1.0, with the bytes of binary64. */
	status = open_unit(&unit, "constexpr double H = 0.5;\nstatic double x = H * 2;\nstatic float y = H;\n", FE_STD_C23, 0);
	if (status == 0) {
		status = fe_test_compile(&unit);
		if (status != 0)
			print_diagnostics(&unit, "float named\n");

		CHECK_I64(status, 0);
		symbol = find_symbol(&unit, "x");
		CHECK(symbol != NULL);
		if (symbol != NULL) {
			CHECK_U64(symbol->size, 8);
			CHECK(image_double(symbol) == 1.0);
		}

		/* 0.5 as a binary32 is 0x3f000000. */
		symbol = find_symbol(&unit, "y");
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK_U64(image_u32(symbol), 0x3f000000u);

		fe_test_close(&unit);
	}

	/* The cast to int of a named double is an integer constant expression: (int)0.5 + 1 is 1. */
	check_type("constexpr double H = 0.5;\nint a[(int)H + 1];\n", "a", "array[1] of int");

	/* The cast of a larger value: (int)2.75 is 2. */
	check_type("constexpr double G = 2.75;\nint a[(int)G];\n", "a", "array[2] of int");

	/* A floating named constant that is not the immediate operand of a cast is no integer constant expression. */
	check_errors("constexpr double H = 0.5;\nint b[H > 0.25];\n", FE_STD_C23, 1);
	check_errors("constexpr double H = 0.5;\nint c[(int)(H * 4)];\n", FE_STD_C23, 1);

	/* A named floating constant converts to an integer in a static initializer: 2.0 + 1.0 is 3.0, stored in an int as 3. */
	status = open_unit(&unit, "constexpr double H = 2.0;\nstatic int k = (int)(H + 1.0);\n", FE_STD_C23, 0);
	if (status == 0) {
		status = fe_test_compile(&unit);
		if (status != 0)
			print_diagnostics(&unit, "float named static\n");

		CHECK_I64(status, 0);
		symbol = find_symbol(&unit, "k");
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK_U64(image_u32(symbol), 3);

		fe_test_close(&unit);
	}
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_constexpr_ice();
	test_constexpr_struct_member();
	test_constexpr_scope();
	test_constexpr_exactness();
	test_constexpr_type_errors();
	test_constexpr_implicit_const();
	test_constexpr_linkage();
	test_constexpr_array_not_constant();
	test_constexpr_union_member();
	test_constexpr_null_pointer();
	test_compound_literal_storage();
	test_constexpr_float_named();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_constexpr");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
