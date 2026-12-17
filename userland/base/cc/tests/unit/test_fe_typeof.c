/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of typeof, nullptr, auto and unreachable ([C23] 6.7.3.6,
 * 6.4.4.6, 6.3.2.4, 6.7.10, 7.21).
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

/* The globals the parameter operand programs count with: c counts calls of g, lg logs the calls of r in decimal digits. */
#define PARAM_PRELUDE "int c;\nint lg;\nint g(void)\n{\n\treturn ++c;\n}\nint r(int v)\n{\n\tlg = lg * 10 + v;\n\treturn 3;\n}\n"

static void test_typeof_basic(void);
static void test_typeof_no_conversion(void);
static void test_typeof_not_evaluated(void);
static void test_typeof_vla_size_kept(void);
static void test_typeof_vla_borrowed_copies(void);
static void test_typeof_parameter_operand(void);
static void test_typeof_type_name_operand(void);
static void test_typeof_errors(void);
static void test_nullptr_basic(void);
static void test_nullptr_errors(void);
static void test_nullptr_conditional(void);
static void test_nullptr_static_init(void);
static void test_auto_inference(void);
static void test_auto_scope(void);
static void test_auto_errors(void);
static void test_unreachable_builtin(void);

static void use_standard(struct fe_test_unit *unit, enum fe_standard standard);
static int open_unit(struct fe_test_unit *unit, const char *source, enum fe_standard standard, unsigned flags);
static void print_diagnostics(struct fe_test_unit *unit, const char *source);
static unsigned long count_errors(const char *source, enum fe_standard standard);
static void check_errors(const char *source, enum fe_standard standard, unsigned long expected);
static void check_type(const char *source, const char *name, const char *expected);
static void check_dump(const char *source, const char *expected);
static void check_flags(const char *source, enum fe_standard standard, unsigned flags, unsigned long expected);
static void check_message(const char *source, enum fe_standard standard, unsigned flags, unsigned long errors, const char *text);
static int run_program(const char *source, int *exit_status);
static void check_run(const char *source, int expected);
static const struct ir_symbol *find_symbol(const struct fe_test_unit *unit, const char *name);
static int image_is_zero(const struct ir_symbol *symbol);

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
 * Checks that the expression statement of the body of f in the C23 source is dumped as expected.
 */
static void
check_dump(
	const char *source,
	const char *expected)
{
	struct fe_test_unit unit;
	const struct fe_stmt *body;
	struct zc_buf text;
	int status;

	status = open_unit(&unit, source, FE_STD_C23, FE_TEST_NO_CODEGEN);
	if (status != 0)
		return;

	/* The first statement of the body is the expression. */
	fe_test_parse(&unit);
	body = fe_test_function_body(&unit, "f");
	CHECK(body != NULL);
	if (body != NULL) {
		CHECK(body->item_count == 1);
		if (body->item_count == 1) {
			zc_buf_init(&text);
			fe_expr_dump(body->items[0]->expr, &text);
			zc_buf_putc(&text, 0);
			CHECK_STR((const char *)text.data, expected);
			zc_buf_free(&text);
		}
	}

	fe_test_close(&unit);
}

/*
 * Checks that source gives exactly expected errors under standard with the fe_test flags.
 */
static void
check_flags(
	const char *source,
	enum fe_standard standard,
	unsigned flags,
	unsigned long expected)
{
	struct fe_test_unit unit;
	unsigned long found;
	int status;

	status = open_unit(&unit, source, standard, flags | FE_TEST_NO_CODEGEN);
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
 * Checks the types typeof gives.
 *
 * Values referenced: [C23] 6.7.3.6 EXAMPLE 1 (the type of 1+1 is int), EXAMPLE 2
 * (typeof_unqual removes const and _Atomic, typeof keeps them, and the
 * array keeps its length of 3 from the initializer), EXAMPLE 6 (an array
 * of typeof of a pointer type is an array of pointers), EXAMPLE 7 (the types
 * of g, h, k, C, D and E), 6.7.4.1 and 6.7.3.6p5 (the unqualified
 * version of an array has an unqualified element).
 */
static void
test_typeof_basic(void)
{
	/* EXAMPLE 1: the type of 1+1 is int, so main returns int. */
	check_type("typeof(1+1) f(void);\n", "f", "function(void) returning int");

	/* EXAMPLE 2: the five declarations, written at file scope. */
	check_type("const _Atomic int purr = 0;\ntypeof_unqual(purr) plain_purr;\n", "plain_purr", "int");
	check_type("const int meow = 1;\ntypeof(_Atomic typeof(meow)) atomic_meow;\n", "atomic_meow", "const _Atomic int");
	check_type("const char *const animals[] = { \"aardvark\", \"bluejay\", \"catte\" };\ntypeof(animals) animals_array;\n", "animals_array", "array[3] of const pointer to const char");
	check_type("const char *const animals[] = { \"aardvark\", \"bluejay\", \"catte\" };\ntypeof_unqual(animals) animals2_array;\n", "animals2_array", "array[3] of pointer to const char");
	check_type("const int meow = 1;\ntypeof_unqual(meow) f(void);\n", "f", "function(void) returning int");

	/* EXAMPLE 6: an array of four pointers to const char. */
	check_type("typeof(typeof(const char *)[4]) y;\n", "y", "array[4] of pointer to const char");

	/* EXAMPLE 7: function, pointer and array types by typeof. */
	check_type("void f(int);\ntypeof(f(5)) g(double x);\ntypeof(g) *h;\n", "h", "pointer to function(double) returning void");
	check_type("void g(double x);\ntypeof(1 ? g : nullptr) k;\n", "k", "pointer to function(double) returning void");
	check_type("extern double D[];\ntypeof(D) C = { 0.7, 99 };\n", "C", "array[2] of double");
	check_type("extern double D[];\ntypeof(D) D = { 5, 8.9, 0.1, 99 };\ntypeof(D) E;\n", "E", "array[4] of double");

	/* The type of the operand name, with a type name as the operand, and of the reserved spelling in every standard. */
	check_type("typeof(int *) p;\n", "p", "pointer to int");
	check_type("typeof_unqual(const volatile int) v;\n", "v", "int");
	check_errors("__typeof__(1) v;\n", FE_STD_C17, 0);
	check_errors("__typeof_unqual__(1) v;\n", FE_STD_C17, 0);

	/* typeof is not a keyword before C23. */
	CHECK(count_errors("typeof(1) v;\n", FE_STD_C17) != 0);

	/* In a block, as a declaration and as a cast (EXAMPLE 4 returns the value cast to int). */
	check_run("int main(void)\n{\n\tdouble x = 2.0;\n\ttypeof(x) y = 7.5;\n\treturn (int)y;\n}\n", 7);
	check_run("int main(void)\n{\n\tfloat val = 6.0f;\n\treturn (typeof(typeof_unqual(typeof(int))))val;\n}\n", 6);
	check_run("int main(void)\n{\n\tdouble x = 0;\n\treturn (typeof(x))3.9 + 1;\n}\n", 4);
}

/*
 * Checks that typeof keeps the operand's type.
 *
 * Values referenced: [C23] 6.7.3.6p4 (the type is that of the operand, with
 * no conversion: an array stays an array, a function stays a function),
 * 6.7.3.6p5 (typeof_unqual removes the qualifiers), 6.3.2.1p1 (an lvalue
 * of an array type is not converted here).
 */
static void
test_typeof_no_conversion(void)
{
	/* An array is not turned into a pointer: b has four ints, 16 bytes. */
	check_run("int a[4];\ntypeof(a) b;\nint main(void)\n{\n\treturn sizeof b;\n}\n", 16);
	check_type("int a[4];\ntypeof(a) b;\n", "b", "array[4] of int");

	/* A function is not turned into a pointer, so typeof(f) * is a pointer to the function. */
	check_errors("int f(int);\ntypeof(f) *p = f;\n", FE_STD_C23, 0);
	check_type("int f(int);\ntypeof(f) *p = f;\n", "p", "pointer to function(int) returning int");

	/* typeof keeps const, so a second assignment is an error. */
	check_errors("void g(void)\n{\n\tconst int c = 0;\n\ttypeof(c) d = 1;\n\td = 2;\n}\n", FE_STD_C23, 1);

	/* typeof_unqual drops it, so the assignment is allowed. */
	check_errors("void g(void)\n{\n\tconst int c = 0;\n\ttypeof_unqual(c) e;\n\te = 2;\n}\n", FE_STD_C23, 0);

	/* The array of a const element loses the const of the element with typeof_unqual only. */
	check_type("const int a[2] = { 1, 2 };\ntypeof(a) b = { 3, 4 };\n", "b", "array[2] of const int");
	check_type("const int a[2] = { 1, 2 };\ntypeof_unqual(a) b;\n", "b", "array[2] of int");

	/* _Atomic is removed by typeof_unqual and kept by typeof. */
	check_type("_Atomic int a;\ntypeof(a) b;\n", "b", "_Atomic int");
	check_type("_Atomic int a;\ntypeof_unqual(a) b;\n", "b", "int");

	/* volatile and a qualified pointer are removed from the object itself, and not from what is pointed to. */
	check_type("const int *const p = 0;\ntypeof_unqual(p) q;\n", "q", "pointer to const int");

	/* A parameter of an array type has the adjusted pointer type. */
	check_type("void j(double A[5], typeof(A) *B);\ntypeof(j) *pj;\n", "pj", "pointer to function(pointer to double, pointer to pointer to double) returning void");
}

/*
 * Checks when the operand of typeof is evaluated.
 *
 * Values referenced: [C23] 6.7.3.6p4 (the operand is evaluated only when its
 * type is a variably modified type, so n++ in typeof(n++) is not evaluated),
 * EXAMPLE 5 (typeof_unqual of a variable length array type does its work
 * when the program runs).
 */
static void
test_typeof_not_evaluated(void)
{
	/* The operand of an ordinary type is not evaluated: n stays 0. */
	check_run("int main(void)\n{\n\tint n = 0;\n\ttypeof(n++) x = 0;\n\treturn n + x;\n}\n", 0);

	/* The type of v[k++] is int, not variably modified, so k stays 0. */
	check_run("int main(void)\n{\n\tint m = 3;\n\tint v[m];\n\tint k = 0;\n\ttypeof(v[k++]) w = 0;\n\treturn k + w;\n}\n", 0);

	/* A type name that is variably modified is evaluated where it is: m is 4, y has 4 ints of 4 bytes, 16. */
	check_run("int main(void)\n{\n\tint m = 3;\n\ttypeof(int[++m]) y;\n\treturn (int)sizeof y * 10 + m;\n}\n", 164);

	/* An expression whose type is a pointer to a variable length array is evaluated: n goes from 2 to 3. */
	check_run("int main(void)\n{\n\tint n = 2;\n\tint (*p)[n] = 0;\n\ttypeof((n++, p)) q;\n\treturn n;\n}\n", 3);

	/* EXAMPLE 5: the size of the unqualified variable length array is 13 when n is 10. */
	check_run("typedef unsigned long size_t;\nsize_t vla_size(int n)\n{\n\ttypedef char vla_type[n + 3];\n\tvla_type b;\n\treturn sizeof(typeof_unqual(b));\n}\nint main(void)\n{\n\treturn (int)vla_size(10);\n}\n", 13);

	/* EXAMPLE 3: the size of the type of an expression is the size of the expression. */
	check_errors("int main(int argc, char *argv[])\n{\n\t_Static_assert(sizeof(typeof('p')) == sizeof(int), \"a\");\n\t_Static_assert(sizeof(typeof((char)'p')) == sizeof(char), \"b\");\n\t_Static_assert(sizeof(typeof(\"meow\")) == sizeof(char[5]), \"c\");\n\t_Static_assert(sizeof(typeof(argv)) == sizeof(char **), \"d\");\n\t_Static_assert(sizeof(typeof_unqual(argc)) == sizeof(argc), \"e\");\n\treturn 0;\n}\n", FE_STD_C23, 0);
}

/*
 * Checks that typeof and auto of a variable length array type read the size
 * the declaration took, and do not evaluate it again.
 *
 * Values referenced: [C23] 6.7.3.6p4 (the operand of typeof is evaluated
 * when its type is variably modified, and a typeof of a type name when the
 * type name is), 6.7.10 (auto takes the type of the initializer), [C17]
 * 6.7.6.2p5 (the size expression of a variable length array is evaluated
 * each time the declaration is reached, and the size of the type never
 * changes afterwards), 6.7.7p3 (a typedef evaluates it once, where the
 * typedef is).
 */
static void
test_typeof_vla_size_kept(void)
{
	/* The size of a variable length array is fixed where it is declared: typeof of the object reads it, so w has 3 ints although n is 5 now (3 * 10 + 3). */
	check_run("int main(void)\n{\n\tint n = 3;\n\tint vv[n];\n\tn = 5;\n\ttypeof(vv) w;\n\treturn (int)(sizeof vv / sizeof vv[0]) * 10 + (int)(sizeof w / sizeof w[0]);\n}\n", 33);

	/* A qualified use of the type reads the same size. */
	check_run("int main(void)\n{\n\tint n = 3;\n\tint vv[n];\n\tn = 5;\n\tconst typeof(vv) w;\n\treturn (int)(sizeof vv / sizeof vv[0]) * 10 + (int)(sizeof w / sizeof w[0]);\n}\n", 33);

	/* typeof_unqual of a constant element rebuilds the array and keeps the size. */
	check_run("int main(void)\n{\n\tint n = 3;\n\tconst int vv[n];\n\tn = 5;\n\ttypeof_unqual(vv) w;\n\treturn (int)(sizeof vv / sizeof vv[0]) * 10 + (int)(sizeof w / sizeof w[0]);\n}\n", 33);

	/* A typedef of typeof of an object does not take the size of the object. */
	check_run("int main(void)\n{\n\tint n = 3;\n\tint vv[n];\n\tn = 5;\n\ttypedef typeof(vv) T;\n\tT w;\n\treturn (int)(sizeof vv / sizeof vv[0]) * 10 + (int)(sizeof w / sizeof w[0]);\n}\n", 33);

	/* sizeof of typeof of an object reads the size. */
	check_run("int main(void)\n{\n\tint n = 3;\n\tint vv[n];\n\tn = 5;\n\treturn (int)(sizeof vv / 4) * 10 + (int)(sizeof(typeof(vv)) / 4);\n}\n", 33);

	/* A two-dimensional array: the type of m[0] and of m keep the sizes of the declaration (n = 3, k = 2; then 5 and 4). */
	check_run("int main(void)\n{\n\tint n = 3;\n\tint k = 2;\n\tint m[n][k];\n\tn = 5;\n\tk = 4;\n\ttypeof(m[0]) r;\n\ttypeof(m) q;\n\treturn (sizeof m / 4 == 6) * 100 + (int)(sizeof q / 4) * 10 + (int)(sizeof r / 4);\n}\n", 162);

	/* A pointer to a variable length array: typeof of the pointer and of its target. */
	check_run("int main(void)\n{\n\tint n = 2;\n\tint a[n];\n\tint (*p)[n] = &a;\n\tn = 5;\n\ttypeof(p) q = p;\n\ttypeof(*p) r;\n\treturn (int)(sizeof *p / 4) * 100 + (int)(sizeof *q / 4) * 10 + (int)(sizeof r / 4);\n}\n", 222);

	/* A cast to a pointer to typeof of an object reads the size. */
	check_run("int main(void)\n{\n\tint n = 3;\n\tint vv[n];\n\tn = 5;\n\ttypeof(vv) *p = (typeof(vv) *)&vv;\n\treturn (int)(sizeof vv / 4) * 10 + (int)(sizeof *p / 4);\n}\n", 33);

	/* auto takes the type of the pointer the array decays to: the element is 2 ints of 4 bytes, 8. */
	check_run("int main(void)\n{\n\tint n = 3;\n\tint k = 2;\n\tint m[n][k];\n\tk = 4;\n\tauto p = m;\n\treturn (int)((char *)(p + 1) - (char *)p);\n}\n", 8);

	/* A parameter: the size in the type of the parameter is taken when the function is entered. */
	check_run("int f(int n, int (*p)[n])\n{\n\tn = 9;\n\ttypeof(*p) w;\n\treturn (int)(sizeof *p / 4) * 10 + (int)(sizeof w / 4);\n}\nint main(void)\n{\n\tint a[3];\n\treturn f(3, &a);\n}\n", 33);

	/* A type name that two declarators share is evaluated once: n is 2 afterwards and both have 1 int (1 * 100 + 1 * 10 + 2). */
	check_run("int main(void)\n{\n\tint n = 1;\n\ttypeof(int[n++]) a, b;\n\treturn (int)(sizeof a / 4) * 100 + (int)(sizeof b / 4) * 10 + n;\n}\n", 112);

	/* A cast inside the operand of typeof is evaluated once, in the expression. */
	check_run("int main(void)\n{\n\tint n = 3;\n\ttypeof((int (*)[n++])0) q;\n\treturn n * 10 + (int)(sizeof *q / 4);\n}\n", 43);

	/* auto of a cast does the same. */
	check_run("int main(void)\n{\n\tint n = 3;\n\tauto p = (int (*)[n++])0;\n\treturn n * 10 + (int)(sizeof *p / 4);\n}\n", 43);

	/* The initializer is evaluated before the type is read: the pointer is to 7 ints. */
	check_run("int main(void)\n{\n\tint n = 3;\n\tauto p = (n = 7, (int (*)[n])0);\n\treturn (int)(sizeof *p / 4);\n}\n", 7);

	/* A loop runs the declaration each time: the type of a is read again for b (1, 2, 3). */
	check_run("int main(void)\n{\n\tint s = 0;\n\tint i;\n\tfor (i = 1; i <= 3; i++) {\n\t\tint a[i];\n\t\ttypeof(a) b;\n\t\ts = s * 10 + (int)(sizeof b / 4);\n\t}\n\treturn s;\n}\n", 123);

	/* The type name of a declaration is evaluated each time the loop body runs. */
	check_run("int main(void)\n{\n\tint s = 0;\n\tint i;\n\tfor (i = 1; i <= 3; i++) {\n\t\ttypeof(int[i]) a, b;\n\t\ts = s * 10 + (int)(sizeof b / 4);\n\t}\n\treturn s;\n}\n", 123);

	/* A jump back to the label runs the declaration again. */
	check_run("int main(void)\n{\n\tint s = 0;\n\tint n = 1;\nL:\n\t{\n\t\tint a[n];\n\t\tn++;\n\t\t{\n\t\t\ttypeof(a) b;\n\t\t\ts = s * 10 + (int)(sizeof b / 4);\n\t\t}\n\t}\n\tif (n <= 3)\n\t\tgoto L;\n\treturn s;\n}\n", 123);

	/* The composite type of a conditional reads the sizes of the two arrays (1 and 2) and the pointer is to the first. */
	check_run("int main(void)\n{\n\tint n = 1;\n\tint a[n];\n\tn = 2;\n\tint b[n];\n\tn = 7;\n\ttypeof(1 ? &a : &b) p;\n\treturn (int)(sizeof a / 4) * 100 + (int)(sizeof b / 4) * 10 + (int)(sizeof *p / 4);\n}\n", 121);

	/* An array of the type of an object: the element is the object's array, the length is the new n (2 * 3 elements of 3 ints is 6 ints: 6 * 10 + 3). */
	check_run("int main(void)\n{\n\tint n = 3;\n\tint vv[n];\n\tn = 2;\n\ttypeof(vv) w[n];\n\treturn (int)(sizeof w / 4) * 10 + (int)(sizeof w[0] / 4);\n}\n", 63);

	/* typedefs in a loop: a typedef of a type name and a typedef of typeof of an object (1 + 1, then 2 + 2). */
	check_run("int main(void)\n{\n\tint s = 0;\n\tint i;\n\tfor (i = 1; i <= 2; i++) {\n\t\ttypedef typeof(int[i]) T;\n\t\tT a;\n\t\tint b[i];\n\t\ttypedef typeof(b) U;\n\t\tU c;\n\t\ts = s * 10 + (int)(sizeof a / 4) + (int)(sizeof c / 4);\n\t}\n\treturn s;\n}\n", 24);
}

/*
 * Checks that a copy of a variable length array type that typeof of an
 * expression took, a typeof inside a type name, and a typeof in the
 * specifiers of a parameter all read the size the operand's evaluation filled.
 *
 * Values referenced: [C23] 6.7.3.6p4 (the operand of typeof is evaluated
 * when its type is variably modified, and a typeof of a type name when the
 * type name is), 6.7.3.6p5 (typeof_unqual takes away the qualifiers), [C17]
 * 6.7.6.3p12 (the size expressions of a parameter are evaluated when the
 * function is entered).
 */
static void
test_typeof_vla_borrowed_copies(void)
{
	/* typeof_unqual of a cast: n++ is evaluated once, and w has 3 ints (4 * 10 + 3). */
	check_run("int main(void)\n{\n\tint n = 3;\n\ttypeof_unqual(*(const int (*)[n++])0) w;\n\treturn n * 10 + (int)(sizeof w / 4);\n}\n", 43);

	/* A qualified use of typeof of a cast reads the size the cast took. */
	check_run("int main(void)\n{\n\tint n = 3;\n\tconst typeof(*(int (*)[n++])0) w;\n\treturn n * 10 + (int)(sizeof w / 4);\n}\n", 43);

	/* Two dimensions: n and k are each evaluated once (n == 4, k == 3, then 3 * 2 = 6 ints of 3 rows: 1 * 100 + 6 * 10 + 2). */
	check_run("int main(void)\n{\n\tint n = 3;\n\tint k = 2;\n\ttypeof_unqual(*(const int (*)[n++][k++])0) w;\n\treturn (n == 4 && k == 3) * 100 + (int)(sizeof w / 4) * 10 + (int)(sizeof w[0] / 4);\n}\n", 162);

	/* A typedef of typeof_unqual of a cast evaluates the operand once, where the typedef is. */
	check_run("int main(void)\n{\n\tint n = 3;\n\ttypedef typeof_unqual(*(const int (*)[n++])0) T;\n\tT w;\n\treturn n * 10 + (int)(sizeof w / 4);\n}\n", 43);

	/* A chain of copies reads the node the first one was copied from. */
	check_run("int main(void)\n{\n\tint n = 3;\n\tconst typeof(*(int (*)[n++])0) w;\n\ttypeof_unqual(w) x;\n\tvolatile typeof(x) y;\n\treturn n * 10 + (int)(sizeof y / 4);\n}\n", 43);

	/* Two declarators of one specifier share the operand, evaluated once. */
	check_run("int main(void)\n{\n\tint n = 3;\n\tconst typeof(*(int (*)[n++])0) w, x;\n\treturn (n == 4) * 100 + (int)(sizeof w / 4) * 10 + (int)(sizeof x / 4);\n}\n", 133);

	/* A loop declares them again on each pass (1, 2, 3). */
	check_run("int main(void)\n{\n\tint s = 0;\n\tint i;\n\tfor (i = 1; i <= 3; i++) {\n\t\tconst typeof(*(int (*)[i])0) w;\n\t\ttypeof_unqual(w) x;\n\t\ts = s * 10 + (int)(sizeof x / 4);\n\t}\n\treturn s;\n}\n", 123);

	/* A static pointer to the qualified type. */
	check_run("int main(void)\n{\n\tint n = 3;\n\tstatic const typeof(*(int (*)[n++])0) *p;\n\treturn n * 10 + (int)(sizeof *p / 4);\n}\n", 43);

	/* A typeof of a type name that is a typeof of a cast: the operand is evaluated once. */
	check_run("int main(void)\n{\n\tint n = 3;\n\ttypeof(typeof(*(int (*)[n++])0)) w;\n\treturn n * 10 + (int)(sizeof w / 4);\n}\n", 43);

	/* The inner typeof_unqual of a constant element. */
	check_run("int main(void)\n{\n\tint n = 3;\n\ttypeof(typeof_unqual(*(const int (*)[n++])0)) w;\n\treturn n * 10 + (int)(sizeof w / 4);\n}\n", 43);

	/* Two declarators share the operand of the inner typeof. */
	check_run("int main(void)\n{\n\tint n = 3;\n\ttypeof(typeof(*(int (*)[n++])0)) a, b;\n\treturn (n == 4) * 100 + (int)(sizeof a / 4) * 10 + (int)(sizeof b / 4);\n}\n", 133);

	/* The inner typeof is the element of an array whose length is evaluated too (n == 4, m == 3, 3 * 3 ints, element 3 ints). */
	check_run("int main(void)\n{\n\tint n = 3;\n\tint m = 2;\n\ttypeof(typeof(*(int (*)[n++])0)[m++]) w;\n\treturn (n == 4 && m == 3) * 100 + (int)(sizeof w / 4) * 10 + (int)(sizeof w[0] / 4);\n}\n", 163);

	/* The side effect of the operand happens once: g is called once, and the pointer is to 3 ints (1 * 10 + 3). */
	check_run("int c;\nint g(void)\n{\n\treturn ++c;\n}\nint main(void)\n{\n\tint n = 3;\n\ttypeof(typeof((g(), (int (*)[n])0))) q;\n\treturn c * 10 + (int)(sizeof *q / 4);\n}\n", 13);

	/* A typeof of a cast in the specifiers of a parameter is evaluated on entry: n is 9 afterwards, the type still has 3 ints. */
	check_run("int f(int n, typeof(*(int (*)[n])0) *p)\n{\n\tn = 9;\n\ttypeof(*p) w;\n\treturn (int)(sizeof *p / 4) * 10 + (int)(sizeof w / 4);\n}\nint main(void)\n{\n\treturn f(3, 0);\n}\n", 33);

	/* A qualified one does the same. */
	check_run("int f(int n, const typeof(*(int (*)[n])0) *p)\n{\n\tn = 9;\n\treturn (int)(sizeof *p / 4);\n}\nint main(void)\n{\n\treturn f(3, 0);\n}\n", 3);

	/* A parameter does not take a node another parameter owns: p and r are evaluated once each, and q reads p (1 * 100 + 2 * 10 + 1). */
	check_run("int f(int n, int (*p)[n++], int (*r)[n++], typeof(p) q)\n{\n\treturn (int)(sizeof *p / 4) * 100 + (int)(sizeof *r / 4) * 10 + (int)(sizeof *q / 4);\n}\nint main(void)\n{\n\treturn f(1, 0, 0, 0);\n}\n", 121);
}

/*
 * Checks that the operand of a typeof in the specifiers of a parameter is evaluated when the function is entered.
 *
 * Values referenced: [C23] 6.9.2p11 (the size expressions of each variably
 * modified parameter and the typeof operators used in the declarations of
 * the parameters are evaluated on entry), 6.7.3.6p4 (the operand is
 * evaluated when its type is variably modified).  The parameters go in
 * order, and within one the operand comes before its declarator's sizes.
 */
static void
test_typeof_parameter_operand(void)
{
	/* The operand in a parameter list is evaluated on entry, though the type is not used: g is called once and the pointer is to 3 ints (1 * 10 + 3). */
	check_run(PARAM_PRELUDE "int f(int n, typeof((g(), (int (*)[n])0)) p) { return c * 10 + (int)(sizeof *p / 4); }\nint main(void) { return f(3, 0); }\n", 13);

	/* A side effect on a parameter inside the operand happens once (4 * 10 + 3). */
	check_run(PARAM_PRELUDE "int f(int n, typeof((int (*)[n++])0) p) { return n * 10 + (int)(sizeof *p / 4); }\nint main(void) { return f(3, 0); }\n", 43);

	/* The operands and the sizes are evaluated in the order of the parameters, and within one parameter the operand comes before its own sizes (1, 2, 3). */
	check_run(PARAM_PRELUDE "int f(int n, int (*a)[r(1)], typeof((r(2), (int (*)[n])0)) p, int (*b)[r(3)]) { return lg; }\nint main(void) { return f(3, 0, 0, 0); }\n", 123);

	/* Within a parameter the operand of the typeof comes before the size of the declarator (1, 2). */
	check_run(PARAM_PRELUDE "int f(int n, typeof((r(1), (int (*)[n])0)) (*p)[r(2)]) { return lg; }\nint main(void) { return f(3, 0); }\n", 12);

	/* A parameter with no name evaluates its operand too, once (1 * 10 + 4). */
	check_run(PARAM_PRELUDE "int f(int n, typeof((g(), (int (*)[n++])0))) { return c * 10 + n; }\nint main(void) { return f(3, 0); }\n", 14);

	/* A qualified type of a dereferenced operand: once (1 * 100 + 4 * 10 + 3). */
	check_run(PARAM_PRELUDE "int f(int n, const typeof(*(g(), (int (*)[n++])0)) *p) { return c * 100 + n * 10 + (int)(sizeof *p / 4); }\nint main(void) { return f(3, 0); }\n", 143);

	/* A typeof of a typeof: once. */
	check_run(PARAM_PRELUDE "int f(int n, typeof(typeof((g(), (int (*)[n++])0))) p) { return c * 100 + n * 10 + (int)(sizeof *p / 4); }\nint main(void) { return f(3, 0); }\n", 143);

	/* An operand whose type is not variably modified is not evaluated. */
	check_run(PARAM_PRELUDE "int f(int n, typeof(g()) p) { return c * 10 + n + p; }\nint main(void) { return f(3, 0); }\n", 3);

	/* Each call to the function evaluates the operand again. */
	check_run(PARAM_PRELUDE "int f(int n, typeof((g(), (int (*)[n])0)) p) { return c * 10 + (int)(sizeof *p / 4); }\nint main(void) { f(3, 0); return f(3, 0); }\n", 23);

	/* A definition after a prototype of the same function evaluates the operand as well. */
	check_run(PARAM_PRELUDE "int f(int n, typeof((g(), (int (*)[n])0)) p);\nint f(int n, typeof((g(), (int (*)[n])0)) p) { return c * 10 + (int)(sizeof *p / 4); }\nint main(void) { return f(3, 0); }\n", 13);

	/* An operand that changes a parameter is evaluated before the sizes that read it: n is 13 by then (13 * 10 + 13). */
	check_run(PARAM_PRELUDE "int f(int n, typeof((n += 10, (int (*)[n])0)) p) { return n * 10 + (int)(sizeof *p / 4); }\nint main(void) { return f(3, 0); }\n", 143);

	/* Two parameters each evaluate their own operand, in order (2 * 100 + 3 * 10 + 4). */
	check_run(PARAM_PRELUDE "int f(int n, typeof((g(), (int (*)[n])0)) p, typeof((g(), (int (*)[n + 1])0)) q) { return c * 100 + (int)(sizeof *p / 4) * 10 + (int)(sizeof *q / 4); }\nint main(void) { return f(3, 0, 0); }\n", 234);

	/* An atomic type specifier passes the operand of its type name on (1 * 100 + 4 * 10 + 3). */
	check_run(PARAM_PRELUDE "int f(int n, _Atomic(typeof((g(), (int (*)[n++])0))) p) { return c * 100 + n * 10 + (int)(sizeof *p / 4); }\nint main(void) { return f(3, 0); }\n", 143);

	/* A type name that is a typeof of a cast reads the size its cast filled: 3 ints. */
	check_run("int main(void)\n{\n\tint n = 3;\n\treturn (int)(sizeof(typeof(*(int (*)[n])0)) / 4);\n}\n", 3);

	/* A typeof inside the type name of a typeof is evaluated once. */
	check_run(PARAM_PRELUDE "int f(int n, typeof(typeof((g(), (int (*)[n++])0)) *) p) { return c * 100 + n * 10 + (int)(sizeof **p / 4); }\nint main(void) { int a[3]; int (*ap)[3] = &a; return f(3, &ap); }\n", 143);

	/* An operand that is an expression on a cast is evaluated once (4 * 10 + 3). */
	check_run(PARAM_PRELUDE "int f(int n, typeof((int (*)[n++])0 + 1) p) { return n * 10 + (int)(sizeof *p / 4); }\nint main(void) { return f(3, 0); }\n", 43);

	/* Operands that are variably modified are evaluated and the others are not: three calls. */
	check_run(PARAM_PRELUDE "int f(int n, typeof((g(), (int (*)[n])0)) p, typeof((g(), (int (*)[n])0)) q, typeof(g()) s, typeof((g(), (int (*)[n])0)) t) { return c; }\nint main(void) { return f(3, 0, 0, 0, 0); }\n", 3);

	/* A cast to a variably modified type inside the operand evaluates its own size before its operand (1, 2). */
	check_run(PARAM_PRELUDE "int f(int n, typeof((int (*)[r(1)])(r(2), (void *)0)) p) { return lg; }\nint main(void) { return f(3, 0); }\n", 12);

	/* A parameter adjusted to a pointer to a type that is no longer variably modified still evaluates the operand (1 * 10 + 2). */
	check_run(PARAM_PRELUDE "int f(int n, typeof(*(g(), (int (*)[n])0)) a) { n = 9; return c * 10 + (int)(sizeof a / sizeof a[0]); }\nint main(void) { int x[3]; return f(3, x); }\n", 12);

	/* A parameter with no name evaluates the size of the array it was declared as (4). */
	check_run("int f(int n, int [n++]) { return n; }\nint main(void) { return f(3, 0); }\n", 4);

	/* The operand of the typeof comes before the size of the declared array (1, 2). */
	check_run(PARAM_PRELUDE "int f(int n, typeof((r(1), (int (*)[n])0)) a[r(2)]) { return lg; }\nint main(void) { return f(3, 0); }\n", 12);

	/* The same with no name (1, 2). */
	check_run(PARAM_PRELUDE "int f(int n, typeof((r(1), (int (*)[n])0)) [r(2)]) { return lg; }\nint main(void) { return f(3, 0); }\n", 12);

	/* The operand, the declared array's size, then the size of the adjusted type (1, 2, 3). */
	check_run(PARAM_PRELUDE "int f(int n, typeof((r(1), (int (*)[n])0)) a[r(2)][r(3)]) { return lg; }\nint main(void) { return f(3, 0); }\n", 123);

	/* A typeof of a type name has a size of its own, evaluated once (4). */
	check_run("int f(int n, typeof(int[n++]) a) { return n; }\nint main(void) { return f(3, 0); }\n", 4);

	/* A typeof of an expression has the size its operand made: the sizes are not taken again (1 * 10 + 4). */
	check_run(PARAM_PRELUDE "int f(int n, typeof(*(g(), (int (*)[n++])0)) a) { return c * 10 + n; }\nint main(void) { return f(3, 0); }\n", 14);

	/* An atomic type specifier in a block passes the operand on as well (1 * 100 + 4 * 10 + 3). */
	check_run(PARAM_PRELUDE "int main(void) { int n = 3; _Atomic(typeof((g(), (int (*)[n++])0))) w = 0; return c * 100 + n * 10 + (int)(sizeof *w / 4); }\n", 143);
}

/*
 * Checks the operand of a typeof in a type name inside an expression.
 *
 * Procedure referenced: [C23] 6.7.3.6p4 (the operand is evaluated when its
 * type is variably modified), 6.5.3.4p2 (a type name is evaluated by a
 * sizeof of a variable length array and by a cast).  The operand comes
 * before the sizes of the type name itself.
 */
static void
test_typeof_type_name_operand(void)
{
	/* sizeof of a type name whose typeof operand has a side effect: g runs once, n++ once (1, 4, 3). */
	check_run(PARAM_PRELUDE "int main(void) { int n = 3; int s = (int)sizeof(typeof(*(g(), (int (*)[n++])0))) / 4; return c * 100 + n * 10 + s; }\n", 143);

	/* A cast to the type of such an operand evaluates the operand (1, 4, pointer is null). */
	check_run(PARAM_PRELUDE "int main(void) { int n = 3; int (*q)[3] = (typeof((g(), (int (*)[n++])0)))0; return c * 100 + n * 10 + (q == 0); }\n", 141);

	/* A typeof of a typeof passes the operand on, in sizeof and in a cast. */
	check_run(PARAM_PRELUDE "int main(void) { int n = 3; int s = (int)sizeof(typeof(typeof(*(g(), (int (*)[n++])0)))) / 4; return c * 100 + n * 10 + s; }\n", 143);
	check_run(PARAM_PRELUDE "int main(void) { int n = 3; int (*q)[3] = (typeof(typeof((g(), (int (*)[n++])0))))0; return c * 100 + n * 10 + (q == 0); }\n", 141);

	/* Each time the expression is reached the operand is evaluated again: n is 5, g ran twice, the sizes are 3 and 4. */
	check_run(PARAM_PRELUDE "int main(void) { int n = 3; int s = 0; int i; for (i = 0; i < 2; i++) s += (int)sizeof(typeof(*(g(), (int (*)[n++])0))) / 4; return (n == 5) * 100 + c * 10 + s; }\n", 127);

	/* The operand that does not make the size gives the size it had (n is changed after the pointer was made). */
	check_run(PARAM_PRELUDE "int main(void) { int n = 3; int (*p)[n] = 0; int s; n = 7; s = (int)sizeof(typeof(*(g(), p))) / 4; return c * 100 + n * 10 + s; }\n", 173);
	check_run(PARAM_PRELUDE "int main(void) { int n = 3; int a[3]; auto x = (int (*)[n++])a; int s; n = 7; s = (int)sizeof(typeof(*x)) / 4; return n * 10 + s; }\n", 73);

	/* The operand comes before the operand of the cast: the cast's operand sees g's effect (10) and the pointer is null (100). */
	check_run(PARAM_PRELUDE "int main(void) { int n = 3; int k = 0; void *q = (typeof((g(), (int (*)[n++])0)))(k = c * 10, (void *)0); return k + (q == 0) * 100; }\n", 110);

	/* The operand comes before the sizes of the type name itself, in a cast and in sizeof (1, 2 and 12, 9). */
	check_run(PARAM_PRELUDE "int main(void) { int n = 3; void *q = (typeof((r(1), (int (*)[n])0)) (*)[r(2)])0; return lg + (q == 0) * 100; }\n", 112);
	check_run(PARAM_PRELUDE "int main(void) { int n = 3; int s = (int)sizeof(typeof(*(r(1), (int (*)[n])0)) [r(2)]) / 4; return lg * 10 + s; }\n", 129);

	/* An element array that the operand made is read, not evaluated again: n++ once, in sizeof (1, 4, 9) and in a cast (1, 4, 2). */
	check_run(PARAM_PRELUDE "int main(void) { int n = 3; int s = (int)sizeof(typeof(*(g(), (int (*)[n++])0)) [r(2)]) / 4; return c * 100 + n * 10 + s; }\n", 149);
	check_run(PARAM_PRELUDE "int main(void) { int n = 3; void *q = (typeof(*(g(), (int (*)[n++])0)) (*)[r(2)])0; return c * 100 + n * 10 + lg + (q != 0); }\n", 142);

	/* Two dimensions and typeof_unqual: n++ and k++ once each (1, n 4 and k 3, 24 / 8). */
	check_run(PARAM_PRELUDE "int main(void) { int n = 3; int k = 2; int s = (int)sizeof(typeof_unqual(*(g(), (const int (*)[n++][k++])0))); return c * 100 + (n == 4 && k == 3) * 10 + s / 8; }\n", 113);

	/* A typeof of a type name has its own size, evaluated once with the arrays outside it (2 and 3, n is 4). */
	check_run(PARAM_PRELUDE "int main(void) { int n = 3; int s = (int)sizeof(typeof(int[n++]) [r(2)]) / 4; return lg * 10 + n + s; }\n", 33);

	/* The guards: a sizeof whose type is not a variable length array, an _Alignof and an _Alignas do not evaluate the operand. */
	check_run(PARAM_PRELUDE "int main(void) { int n = 3; int s = sizeof(typeof((g(), (int (*)[n++])0))) == sizeof(void *); return c * 100 + n * 10 + s; }\n", 31);
	check_run(PARAM_PRELUDE "int main(void) { int n = 3; int s = (int)_Alignof(typeof(*(g(), (int (*)[n++])0))); return c * 100 + n * 10 + s; }\n", 34);
	check_run(PARAM_PRELUDE "int main(void) { int n = 3; _Alignas(typeof(*(g(), (int (*)[n++])0))) int x = 0; return c * 100 + n * 10 + x; }\n", 30);
	check_run(PARAM_PRELUDE "int main(void) { int n = 3; void *q = (typeof(int[n++]) *)0; return n * 10 + (q == 0); }\n", 41);

	/* A parameter with no name, a pointer to an array of the element the operand made, evaluates the operand once and reads the element (1, 4, 2). */
	check_run(PARAM_PRELUDE "int f(int n, typeof(*(g(), (int (*)[n++])0)) (*)[r(2)]) { return c * 100 + n * 10 + lg; }\nint main(void) { return f(3, 0); }\n", 142);
}

/*
 * Checks the errors of typeof.
 *
 * Values referenced: [C23] 6.7.3.6p3 (the operand is not an expression that
 * designates a bit-field member), 6.7.3.1 (typeof is a type specifier that
 * does not combine with another type specifier).
 */
static void
test_typeof_errors(void)
{
	/* A bit-field has no type of its own to take. */
	check_errors("struct { int b : 3; } s;\ntypeof(s.b) x;\n", FE_STD_C23, 1);

	/* typeof(int) is a type specifier of its own, so long after it is a bad combination. */
	check_errors("typeof(int) long y;\n", FE_STD_C23, 1);

	/* A missing parenthesis is one error. */
	check_errors("typeof 1 y;\n", FE_STD_C23, 1);

	/* An expression of a type that is not an object type may still be an operand: a void expression. */
	check_errors("void f(void);\ntypeof(f()) g(void);\n", FE_STD_C23, 0);

	/* The message names the bit-field. */
	check_message("struct { int b : 3; } s;\ntypeof(s.b) x;\n", FE_STD_C23, 0, 1, "bit-field");

	/* In the syntax-only mode the operand is passed over and the declaration is read. */
	check_flags("int a;\ntypeof(a + 1) x;\ntypeof(int *) y;\ntypeof_unqual(a) z = 1;\n", FE_STD_C23, FE_TEST_SYNTAX_ONLY, 0);
	check_flags("int a;\nauto n = 1;\nvoid f(void)\n{\n\tauto m = 2;\n\ttypeof(m) k = m;\n}\n", FE_STD_C23, FE_TEST_SYNTAX_ONLY, 0);

	/* The declared names are in scope afterwards, and a block needs the type specifier that typeof is. */
	check_flags("void f(void)\n{\n\ttypeof(1) k;\n\tk;\n\tauto m = 2;\n\tm;\n}\n", FE_STD_C23, FE_TEST_SYNTAX_ONLY, 0);

	/* The operand is passed over, so a name in it need not be declared, and a typedef of the specifier is a type. */
	check_flags("typeof(unknown_name) x;\n", FE_STD_C23, FE_TEST_SYNTAX_ONLY, 0);
	check_flags("typedef typeof(unknown_name) T;\nT v;\nvoid f(void)\n{\n\tT w;\n}\n", FE_STD_C23, FE_TEST_SYNTAX_ONLY, 0);
	check_flags("void f(void)\n{\n\ttypeof(unknown_name) w;\n}\n", FE_STD_C23, FE_TEST_SYNTAX_ONLY, 0);

	/* A missing parenthesis is one error. */
	check_errors("typeof(1 y;\n", FE_STD_C23, 1);

	/* The operand of a variably modified type is evaluated once for the declaration, not once for each declarator. */
	check_run("int main(void)\n{\n\tint n = 2;\n\tint (*p)[n] = 0;\n\ttypeof((n++, p)) q, r;\n\treturn n;\n}\n", 3);}

/*
 * Checks nullptr and its conversions.
 *
 * Values referenced: [C23] 6.4.4.6 (nullptr has the type nullptr_t and is a
 * null pointer constant), 6.2.5p26 and 7.21.2p3 (nullptr_t has the size and
 * alignment of a character pointer; 8 on a target with 8-byte pointers),
 * 6.3.2.4 (the value is a null pointer, converts to a pointer and to bool as
 * false), 6.5.10 (equality), 6.8.5.2 (a controlling expression compared
 * equal to 0).
 */
static void
test_nullptr_basic(void)
{
	/* The size of nullptr_t is that of a pointer. */
	check_run("int main(void)\n{\n\treturn sizeof(nullptr);\n}\n", 8);

	/* A pointer initialized by nullptr is a null pointer. */
	check_run("int main(void)\n{\n\tint *p = nullptr;\n\treturn p == 0;\n}\n", 1);
	check_run("int main(void)\n{\n\tvoid (*fp)(void) = nullptr;\n\treturn fp == 0;\n}\n", 1);

	/* nullptr is false as a condition and true under !. */
	check_run("int main(void)\n{\n\tint r;\n\tif (nullptr)\n\t\tr = 1;\n\telse\n\t\tr = 2;\n\treturn r;\n}\n", 2);
	check_run("int main(void)\n{\n\treturn !nullptr;\n}\n", 1);

	/* nullptr_t compares equal to itself, to a null pointer and not to the address of an object. */
	check_run("int main(void)\n{\n\treturn nullptr == nullptr;\n}\n", 1);
	check_run("int main(void)\n{\n\tint *p = 0;\n\treturn p == nullptr;\n}\n", 1);
	check_run("int main(void)\n{\n\tint x;\n\tint *p = &x;\n\treturn p == nullptr;\n}\n", 0);
	check_run("int main(void)\n{\n\tint x;\n\tint *p = &x;\n\treturn nullptr != p;\n}\n", 1);

	/* The conversion to bool is false, in a cast and in an initialization or assignment. */
	check_run("int main(void)\n{\n\tbool b = nullptr;\n\tbool c = true;\n\tc = nullptr;\n\treturn b + c;\n}\n", 0);
	check_run("int main(void)\n{\n\treturn (bool)nullptr;\n}\n", 0);

	/* An object of type nullptr_t takes 0 and nullptr, and converts to a pointer as null. */
	check_run("int main(void)\n{\n\ttypeof(nullptr) n = 0;\n\treturn n == nullptr;\n}\n", 1);
	check_run("int main(void)\n{\n\ttypeof(nullptr) m = nullptr;\n\tvoid *q = m;\n\treturn q == 0;\n}\n", 1);
	check_run("int main(void)\n{\n\ttypeof(nullptr) m = nullptr;\n\treturn (void *)m == 0;\n}\n", 1);

	/* nullptr_t is a scalar type, so it is a valid operand of the logical operators. */
	check_run("int main(void)\n{\n\treturn nullptr || 1;\n}\n", 1);
	check_run("int main(void)\n{\n\treturn nullptr && 1;\n}\n", 0);

	/* A function takes nullptr as a pointer argument. */
	check_run("int f(int *p)\n{\n\treturn p == 0;\n}\nint main(void)\n{\n\treturn f(nullptr);\n}\n", 1);

	/* nullptr is a null pointer constant, so it is also the third operand of a conditional with a pointer and in a comparison with an object of its type. */
	check_run("int main(void)\n{\n\ttypeof(nullptr) n = nullptr;\n\treturn n == 0 && 0 == n && n == n;\n}\n", 1);

	/* The syntax tree prints it by its spelling. */
	check_dump("void f(void)\n{\n\tnullptr;\n}\n", "nullptr");
}

/*
 * Checks the errors of nullptr.
 *
 * Values referenced: [C23] 6.3.2.4 (nullptr_t converts only to void, bool
 * and pointer types), 6.5.5 (a cast to nullptr_t needs a null pointer
 * constant or a nullptr_t), 6.5.17.2 (a simple assignment), 6.5.9 (a
 * relational operator takes real types or pointers, not nullptr_t),
 * 6.5.16p3 footnote (a conditional with nullptr_t and 0 has no common
 * type).
 */
static void
test_nullptr_errors(void)
{
	/* nullptr is not an integer. */
	check_errors("void f(void)\n{\n\tint i = nullptr;\n}\n", FE_STD_C23, 1);
	check_errors("void f(void)\n{\n\t(int)nullptr;\n}\n", FE_STD_C23, 1);
	check_errors("void f(void)\n{\n\t(long)nullptr;\n}\n", FE_STD_C23, 1);

	/* nullptr is not ordered against a pointer. */
	check_errors("void f(int *p)\n{\n\tnullptr < p;\n}\n", FE_STD_C23, 1);

	/* The two operands of the conditional have no common type. */
	check_errors("void f(int c)\n{\n\tc ? nullptr : 0;\n}\n", FE_STD_C23, 1);

	/* An object of nullptr_t takes a null pointer constant and nothing else. */
	check_errors("typeof(nullptr) n = 0;\n", FE_STD_C23, 0);
	check_errors("typeof(nullptr) m = (void *)0;\n", FE_STD_C23, 0);
	check_errors("int *p;\ntypeof(nullptr) q = p;\n", FE_STD_C23, 1);
	check_errors("typeof(nullptr) r = 1;\n", FE_STD_C23, 1);

	/* An equality needs a pointer, a null pointer constant or nullptr_t on the other side. */
	check_errors("void f(void)\n{\n\tnullptr == 1;\n}\n", FE_STD_C23, 1);
	check_errors("void f(void)\n{\n\t1 == nullptr;\n}\n", FE_STD_C23, 1);
	check_errors("void f(void)\n{\n\tnullptr == 0;\n\t0 != nullptr;\n}\n", FE_STD_C23, 0);
	check_errors("void f(int i)\n{\n\ti == nullptr;\n}\n", FE_STD_C23, 1);

	/* A cast to nullptr_t of what is not a null pointer constant, with the message. */
	check_message("void f(void)\n{\n\t(typeof(nullptr))1;\n}\n", FE_STD_C23, 0, 1, "null pointer constant");
	check_errors("void f(int *p)\n{\n\t(typeof(nullptr))p;\n}\n", FE_STD_C23, 1);
	check_type("typeof((typeof(nullptr))0) v;\n", "v", "nullptr_t");
	check_type("typeof((int *)nullptr) v;\n", "v", "pointer to int");

	/* The value of nullptr and of a cast of it is not an lvalue. */
	check_errors("void f(void)\n{\n\t&nullptr;\n}\n", FE_STD_C23, 1);
	check_errors("void f(void)\n{\n\t&(int *)nullptr;\n}\n", FE_STD_C23, 1);
	check_errors("void f(void)\n{\n\t&(typeof(nullptr))0;\n}\n", FE_STD_C23, 1);

	/* A static object takes a constant: a cast of nullptr is one, an object of the type is not. */
	check_errors("static int *p = (int *)nullptr;\nstatic typeof(nullptr) n = (typeof(nullptr))0;\n", FE_STD_C23, 0);
	check_errors("typeof(nullptr) v;\nstatic int *q = v;\n", FE_STD_C23, 1);

	/* A cast to void, to bool and to a pointer is allowed. */
	check_errors("void f(void)\n{\n\t(void)nullptr;\n\t(bool)nullptr;\n\t(char *)nullptr;\n\t(typeof(nullptr))nullptr;\n}\n", FE_STD_C23, 0);

	/* nullptr is not a keyword before C23, so it is an undeclared name. */
	CHECK(count_errors("void *p = nullptr;\n", FE_STD_C17) != 0);
}

/*
 * Checks nullptr in a conditional expression.
 *
 * Values referenced: [C23] 6.5.16p4 (when one operand is a pointer and the
 * other is a null pointer constant or nullptr_t, the result has the pointer
 * type; both nullptr_t give nullptr_t).
 */
static void
test_nullptr_conditional(void)
{
	/* A pointer and nullptr give the pointer type, in either order. */
	check_type("int c;\nint *p;\ntypeof(c ? nullptr : p) r;\n", "r", "pointer to int");
	check_type("int c;\nint *p;\ntypeof(c ? p : nullptr) r;\n", "r", "pointer to int");

	/* An object of the type nullptr_t is no constant, and it gives the same types. */
	check_type("int c;\nint *p;\ntypeof(nullptr) n;\ntypeof(c ? n : p) r;\n", "r", "pointer to int");
	check_type("int c;\nint *p;\ntypeof(nullptr) n;\ntypeof(c ? p : n) r;\n", "r", "pointer to int");
	check_type("int c;\ntypeof(nullptr) n;\ntypeof(c ? n : n) r;\n", "r", "nullptr_t");

	/* Two nullptr give nullptr_t. */
	check_type("int c;\ntypeof(c ? nullptr : nullptr) r;\n", "r", "nullptr_t");

	/* Run: the pointer branch is taken, then the null branch. */
	check_run("int main(void)\n{\n\tint x;\n\tint *p = &x;\n\tint *r = 1 ? p : nullptr;\n\treturn r == p;\n}\n", 1);
	check_run("int main(void)\n{\n\tint x;\n\tint *p = &x;\n\tint *r = 0 ? p : nullptr;\n\treturn r == 0;\n}\n", 1);
}

/*
 * Checks nullptr in static initializers.
 *
 * Values referenced: [C23] 6.6p9 (an address constant is a null pointer
 * constant, which includes nullptr), 7.21.2p3 (the value of an object of
 * nullptr_t is a null pointer representation, all zero here).
 */
static void
test_nullptr_static_init(void)
{
	struct fe_test_unit unit;
	const struct ir_symbol *symbol;
	int status;

	/* A pointer and a nullptr_t object of static storage are 8 zero bytes. */
	status = open_unit(&unit, "static void *g = nullptr;\nstatic typeof(nullptr) h;\nstatic typeof(nullptr) i = nullptr;\nstatic typeof(nullptr) j = 0;\n", FE_STD_C23, 0);
	if (status == 0) {
		status = fe_test_compile(&unit);
		if (status != 0)
			print_diagnostics(&unit, "static initializers\n");

		CHECK_I64(status, 0);
		symbol = find_symbol(&unit, "g");
		CHECK(symbol != NULL);
		if (symbol != NULL) {
			CHECK_U64(symbol->size, 8);
			CHECK_I64(image_is_zero(symbol), 1);
		}

		symbol = find_symbol(&unit, "h");
		CHECK(symbol != NULL);
		if (symbol != NULL) {
			CHECK_U64(symbol->size, 8);
			CHECK_I64(image_is_zero(symbol), 1);
		}

		/* An initializer written as nullptr, or as 0, gives the same image. */
		symbol = find_symbol(&unit, "i");
		CHECK(symbol != NULL);
		if (symbol != NULL) {
			CHECK_U64(symbol->size, 8);
			CHECK_I64(image_is_zero(symbol), 1);
		}

		symbol = find_symbol(&unit, "j");
		CHECK(symbol != NULL);
		if (symbol != NULL) {
			CHECK_U64(symbol->size, 8);
			CHECK_I64(image_is_zero(symbol), 1);
		}

		fe_test_close(&unit);
	}

	/* The program reads the objects back. */
	check_run("static void *g = nullptr;\nstatic typeof(nullptr) h = nullptr;\nint main(void)\n{\n\treturn g == 0 && h == nullptr;\n}\n", 1);
}

/*
 * Checks type inference with auto.
 *
 * Values referenced: [C23] 6.7.10p2 (the type is that of the initializer
 * after the lvalue, array and function conversions, with the qualifiers of
 * the declaration), EXAMPLE 1 (static auto a = 3.5; auto p = &a; give double
 * and double *), 6.7.2p2 (auto with a storage class), 6.7.1p12 (two
 * declarators are not accepted here).
 */
static void
test_auto_inference(void)
{
	/* EXAMPLE 1. */
	check_type("static auto a = 3.5;\nauto p = &a;\n", "a", "double");
	check_type("static auto a = 3.5;\nauto p = &a;\n", "p", "pointer to double");

	/* An array of char becomes a pointer, a qualifier of the declaration is kept, a function becomes a pointer. */
	check_type("auto s = \"ab\";\n", "s", "pointer to char");
	check_type("const auto c = 1;\n", "c", "const int");
	check_type("int main(void)\n{\n\treturn 0;\n}\nauto f = main;\n", "f", "pointer to function(void) returning int");

	/* An integer constant has the type its suffix and size give. */
	check_type("auto u = 1u;\n", "u", "unsigned int");
	check_type("auto l = 1l;\n", "l", "long");
	check_type("auto d = 2.0f;\n", "d", "float");

	/* The declarator is a name alone, also in parentheses. */
	check_type("auto (z) = 7;\n", "z", "int");

	/* In a block, the objects take their types and run. */
	check_run("int main(void)\n{\n\tauto x = 5;\n\tauto y = x * 2;\n\treturn y;\n}\n", 10);
	check_run("int main(void)\n{\n\tdouble d = 2.5;\n\tauto e = d;\n\treturn (int)(e * 2);\n}\n", 5);
	check_run("int main(void)\n{\n\tauto (z) = 7;\n\treturn z;\n}\n", 7);
	check_run("int main(void)\n{\n\tint arr[3] = { 1, 2, 3 };\n\tauto q = arr;\n\treturn q[1];\n}\n", 2);
	check_run("struct s { int a; int b; };\nint main(void)\n{\n\tstruct s v = { 3, 4 };\n\tauto w = v;\n\treturn w.a * 10 + w.b;\n}\n", 34);

	/* The qualifiers of the initializer's object are not kept, so the new object is assignable. */
	check_errors("void f(void)\n{\n\tconst int ci = 4;\n\tauto cj = ci;\n\tcj = 5;\n}\n", FE_STD_C23, 0);

	/* A qualifier written with auto is kept, so the object is not assignable. */
	check_errors("void f(void)\n{\n\tconst auto ck = 4;\n\tck = 5;\n}\n", FE_STD_C23, 1);

	/* auto goes with another storage class. */
	check_errors("void f(void)\n{\n\tregister auto r = 3;\n\tstatic auto s = 4;\n}\n", FE_STD_C23, 0);

	/* The declarators are one: a second is an error. */
	check_errors("auto u = 1u, d = 2.0;\n", FE_STD_C23, 1);
}

/*
 * Checks the scope of an inferred identifier.
 *
 * Values referenced: [C23] 6.2.1p7 (the scope of an identifier declared
 * with a type that is inferred begins after the initializer), 6.7.10
 * EXAMPLE 2 (auto a = a * a; is invalid, the outer a is not visible in the
 * initializer).
 */
static void
test_auto_scope(void)
{
	/* EXAMPLE 2: the outer a is hidden from its own initializer, and the use of the new one is an error. */
	check_errors("void f(void)\n{\n\tdouble a = 7;\n\t{\n\t\tauto a = a * a;\n\t}\n}\n", FE_STD_C23, 1);

	/* With no outer name the use is still an error, once. */
	check_errors("void f(void)\n{\n\tauto z = z;\n}\n", FE_STD_C23, 1);

	/* A name other than the declared one is visible: c is 9 * 9. */
	check_run("int main(void)\n{\n\tdouble b = 9;\n\t{\n\t\tauto c = b * b;\n\t\treturn (int)c;\n\t}\n}\n", 81);

	/* After the declaration the new name is the visible one: x is the double 2.5 and 2.5 * 2 is 5. */
	check_run("int main(void)\n{\n\tint x = 1;\n\t{\n\t\tauto x = 2.5;\n\t\treturn (int)(x * 2);\n\t}\n}\n", 5);

	/* The name is in scope for the code that follows, but not in the initializer of the next one. */
	check_run("int main(void)\n{\n\tauto a = 3;\n\tauto b = a + 1;\n\treturn b;\n}\n", 4);

	/* At file scope the same applies. */
	check_errors("auto g = g;\n", FE_STD_C23, 1);
}

/*
 * Checks the errors of type inference.
 *
 * Values referenced: [C23] 6.7.10p2 (the declarator is an identifier with
 * an initializer that is an assignment expression), 6.7.10p3 NOTE 1 (a type
 * defined in the initializer), 6.7.2p4 (auto with typedef), 6.7.2p2 (auto
 * with a type specifier is the storage class), C17 6.7.2p2 (a declaration
 * has a type specifier).
 */
static void
test_auto_errors(void)
{
	/* The declarator is a plain identifier with an initializer; each break is one error. */
	check_errors("void f(void)\n{\n\tint x = 0;\n\tauto *p = &x;\n}\n", FE_STD_C23, 1);
	check_errors("void f(void)\n{\n\tauto a[] = { 1 };\n}\n", FE_STD_C23, 1);
	check_errors("void f(void)\n{\n\tauto x;\n}\n", FE_STD_C23, 1);
	check_errors("void f(void)\n{\n\tauto y = { 1 };\n}\n", FE_STD_C23, 1);
	check_errors("void f(void)\n{\n\tauto q = (struct { int x; } *)0;\n}\n", FE_STD_C23, 1);
	check_errors("typedef auto T = 1;\n", FE_STD_C23, 1);

	/* The messages say which rule broke. */
	check_message("void f(void)\n{\n\tauto y = { 1 };\n}\n", FE_STD_C23, 0, 1, "type inference requires a plain identifier");
	check_message("void f(void)\n{\n\tauto x;\n}\n", FE_STD_C23, 0, 1, "type inference requires a plain identifier");
	check_message("void f(void)\n{\n\tauto a = 1, b = 2;\n}\n", FE_STD_C23, 0, 1, "type inference requires a single declarator");
	check_message("void f(void)\n{\n\tauto z = z;\n}\n", FE_STD_C23, 0, 1, "'z' is used in its own type-inferred initializer");

	/* A structure that the initializer defines, however far in the type: behind a pointer, an array, a function result or a parameter, on a later line. */
	check_errors("void f(void)\n{\n\tauto q = (struct { int x; } *)0;\n}\n", FE_STD_C23, 1);
	check_errors("void f(void)\n{\n\tauto q = (struct { int x; } (*)[2])0;\n}\n", FE_STD_C23, 1);
	check_errors("void f(void)\n{\n\tauto q = (union { int x; } (*)(void))0;\n}\n", FE_STD_C23, 1);
	check_errors("void f(void)\n{\n\tauto q = (void (*)(struct { int x; } *))0;\n}\n", FE_STD_C23, 1);
	check_errors("void f(void)\n{\n\tauto q = (struct {\n\t\tint x;\n\t} *)0;\n}\n", FE_STD_C23, 1);

	/* The keyword on a line after the declarator is as late as one on the same line. */
	check_errors("void f(void)\n{\n\tauto q = (\n\t\tstruct { int x; } *)0;\n}\n", FE_STD_C23, 1);

	/* A structure that a header declared is another file's, and the initializer only names it. */
	check_errors("#include <time.h>\nvoid f(void)\n{\n\tauto q = (struct tm *)0;\n}\n", FE_STD_C23, 0);

	/* A structure that was declared before, complete or not, is only named by the initializer. */
	check_errors("struct s { int x; };\nvoid f(void)\n{\n\tauto q = (struct s *)0;\n\tauto r = (struct s (*)(void))0;\n}\n", FE_STD_C23, 0);
	check_errors("struct t;\nvoid f(void)\n{\n\tauto q = (struct t *)0;\n}\n", FE_STD_C23, 0);

	/* A failed initializer leaves one error even when the name is declared already, and no more for a later use of the name. */
	check_errors("void f(void)\n{\n\tint a = 0;\n\tauto a = unknown_name;\n}\n", FE_STD_C23, 1);
	check_errors("void f(void)\n{\n\tauto z = z;\n\tint w = z;\n}\n", FE_STD_C23, 1);

	/* auto cannot be written twice or with typedef, in either order, and it is no inference then. */
	check_message("auto auto x = 1;\n", FE_STD_C23, 0, 1, "duplicate 'auto'");
	check_message("auto typedef int T;\n", FE_STD_C23, 0, 1, "multiple storage classes");
	check_message("typedef auto int T;\n", FE_STD_C23, 0, 1, "multiple storage classes");
	check_message("typedef auto T = 1;\n", FE_STD_C23, 0, 1, "multiple storage classes");

	/* The initializer of an inferred object of static storage is a constant. */
	check_message("int y;\nauto z = y;\n", FE_STD_C23, 0, 1, "not constant");
	check_message("int y;\nvoid f(void)\n{\n\tstatic auto z = y;\n}\n", FE_STD_C23, 0, 1, "not constant");

	/* With a type specifier auto cannot stand with another storage class; the old rule of an automatic object holds at file scope. */
	check_errors("void f(void)\n{\n\tstatic auto int s = 1;\n}\n", FE_STD_C23, 1);
	check_errors("void f(void)\n{\n\tauto register int r = 1;\n}\n", FE_STD_C23, 1);
	check_errors("auto int g;\n", FE_STD_C23, 1);

	/* A void expression has no type to take. */
	check_errors("void v(void);\nvoid f(void)\n{\n\tauto t = v();\n}\n", FE_STD_C23, 1);

	/* A function is not a declarator of this form. */
	check_errors("auto f(void) = 1;\n", FE_STD_C23, 1);

	/* With a type specifier, auto is the storage class of a block, as before. */
	check_errors("void f(void)\n{\n\tauto int k = 1;\n}\n", FE_STD_C23, 0);

	/* Before C23 there is no inference: the declaration has no type specifier. */
	check_errors("void f(void)\n{\n\tauto x = 1;\n}\n", FE_STD_C17, 1);
	check_errors("void f(void)\n{\n\tauto int k = 1;\n}\n", FE_STD_C17, 0);
}

/*
 * Checks the unreachable builtin.
 *
 * Values referenced: [C23] 7.21.1 (unreachable() marks a point that is
 * never reached, of type void).
 */
static void
test_unreachable_builtin(void)
{
	struct fe_test_unit unit;
	struct zc_buf text;
	const char *found;
	unsigned count;
	int status;

	/* The builtin gives one unreachable instruction in the IR. */
	status = open_unit(&unit, "int f(int x)\n{\n\tif (x)\n\t\treturn 1;\n\t__zcc_unreachable();\n}\n", FE_STD_C23, 0);
	if (status == 0) {
		status = fe_test_compile(&unit);
		if (status != 0)
			print_diagnostics(&unit, "unreachable\n");

		CHECK_I64(status, 0);
		if (status == 0) {
			zc_buf_init(&text);
			ir_print(&unit.module, &text);
			zc_buf_putc(&text, 0);

			/* Counts the occurrences of the instruction's name in the printed module. */
			count = 0;
			found = strstr((const char *)text.data, "unreachable");
			while (found != NULL) {
				count++;
				found = strstr(found + 1, "unreachable");
			}

			CHECK_U64(count, 1);
			zc_buf_free(&text);
		}

		fe_test_close(&unit);
	}

	/* The path that returns is taken. */
	check_run("int f(int x)\n{\n\tif (x)\n\t\treturn 1;\n\t__zcc_unreachable();\n}\nint main(void)\n{\n\treturn f(1);\n}\n", 1);

	/* The builtin takes no argument. */
	check_errors("void f(void)\n{\n\t__zcc_unreachable(1);\n}\n", FE_STD_C23, 1);

	/* The value of the call is not an lvalue. */
	check_errors("void f(void)\n{\n\t&__zcc_unreachable();\n}\n", FE_STD_C23, 1);

	/* It is an expression of type void. */
	check_errors("void f(void)\n{\n\t__zcc_unreachable();\n\tint x = 0;\n}\n", FE_STD_C23, 0);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_typeof_basic();
	test_typeof_no_conversion();
	test_typeof_not_evaluated();
	test_typeof_vla_size_kept();
	test_typeof_vla_borrowed_copies();
	test_typeof_parameter_operand();
	test_typeof_type_name_operand();
	test_typeof_errors();
	test_nullptr_basic();
	test_nullptr_errors();
	test_nullptr_conditional();
	test_nullptr_static_init();
	test_auto_inference();
	test_auto_scope();
	test_auto_errors();
	test_unreachable_builtin();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_typeof");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
