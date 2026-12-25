/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the complex types of the front end (C99 6.2.5, 6.3.1.6
 * to 6.3.1.8, 6.5): their sizes, the usual arithmetic conversions, the
 * operators' constraints, the __zcc_complex builtin, and the arithmetic
 * run in the IR interpreter on values whose results are exact.
 */

#include <stdio.h>
#include <stdlib.h>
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

static int open_standard(struct fe_test_unit *unit, const char *source, unsigned flags, enum fe_standard standard);
static unsigned long count_errors(const char *source, enum fe_standard standard);
static int run_program(const char *source, enum fe_standard standard, int *exit_status);
static int run_lines(const char *const *lines, int *exit_status);
static int expression_type(const char *declarations, const char *expression, struct zc_buf *type_text);
static unsigned long count_expression_errors(const char *declarations, const char *statement);
static const struct ir_symbol *find_symbol(const struct fe_test_unit *unit, const char *name);
static void check_object_bytes(const char *source, const char *name, const unsigned char *expected, size_t length);
static void check_run(const char *source, int expected);
static void check_type(const char *declarations, const char *expression, const char *expected);
static void check_error_text(const char *source, const char *text);
static void check_error_text_std(const char *source, const char *text, enum fe_standard standard);

/*
 * Opens source for a translation under standard: 0, or -1.
 *
 * The test library opens every unit as C90, so the keyword table is made
 * again after the standard is set.
 */
static int
open_standard(
	struct fe_test_unit *unit,
	const char *source,
	unsigned flags,
	enum fe_standard standard)
{
	int status;

	/* Opens the unit with the flags. */
	status = fe_test_open(unit, "x86_64", source, flags);
	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	/* The preprocessor and the lexer follow the standard. */
	unit->options.standard = standard;
	if (standard == FE_STD_C99)
		unit->pp_options.standard = PP_STD_C99;
	else if (standard == FE_STD_C17)
		unit->pp_options.standard = PP_STD_C17;
	else
		unit->pp_options.standard = PP_STD_C89;

	fe_lexer_init(&unit->ctx.lexer, unit->pp, &unit->ctx.arena, unit->target, &unit->options, &unit->diag);

	/* Succeeded: the unit is ready. */
	return 0;
}

/* Reads source under standard with the checks on and no code generation and counts the errors. */
static unsigned long
count_errors(
	const char *source,
	enum fe_standard standard)
{
	struct fe_test_unit unit;
	unsigned long errors;
	int status;

	/* Reads the whole unit. */
	status = open_standard(&unit, source, FE_TEST_NO_CODEGEN, standard);
	if (status != 0)
		return 0;

	fe_test_parse(&unit);
	errors = fe_test_error_count(&unit);
	fe_test_close(&unit);

	/* Succeeded: the number of errors. */
	return errors;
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
	status = open_standard(&unit, source, 0, standard);
	if (status != 0)
		return -1;

	status = fe_test_compile(&unit);
	if (status != 0) {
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
 * Joins the lines of a C99 program, which end with a NULL, and runs it:
 * 0, or -1 when the program does not translate or does not exit.
 *
 * A string literal is limited in length in C90, so a long program is
 * written as one literal for each line.
 */
static int
run_lines(
	const char *const *lines,
	int *exit_status)
{
	struct zc_buf source;
	unsigned index;
	int status;

	/* Puts the lines one after the other. */
	zc_buf_init(&source);
	for (index = 0;
	     lines[index] != NULL;
	     index++)
		zc_buf_puts(&source, lines[index]);

	zc_buf_putc(&source, 0);

	/* Runs the whole program. */
	status = run_program((const char *)source.data, FE_STD_C99, exit_status);
	zc_buf_free(&source);

	/* Reports whether main exited. */
	if (status != 0)
		return -1;

	/* Succeeded: main exited. */
	return 0;
}

/*
 * Types "(expression);" in a C99 function after declarations and writes
 * the printed type of its root: 0, or -1.
 */
static int
expression_type(
	const char *declarations,
	const char *expression,
	struct zc_buf *type_text)
{
	struct fe_test_unit unit;
	struct zc_buf source;
	const struct fe_stmt *body;
	const struct fe_stmt *last;
	int status;

	/* Makes the text of a function whose body is the declarations and then the expression as a statement. */
	zc_buf_init(&source);
	zc_buf_puts(&source, "void fe_test_expression(void)\n{\n");
	zc_buf_puts(&source, declarations);
	zc_buf_puts(&source, "\n(");
	zc_buf_puts(&source, expression);
	zc_buf_puts(&source, ");\n}\n");
	zc_buf_putc(&source, 0);

	/* Opens it with the checks on and no code generation. */
	status = open_standard(&unit, (const char *)source.data, FE_TEST_NO_CODEGEN, FE_STD_C99);
	zc_buf_free(&source);
	if (status != 0)
		return -1;

	fe_test_parse(&unit);

	/* The expression is the last statement of the body. */
	body = fe_test_function_body(&unit, "fe_test_expression");
	if (body == NULL || body->item_count == 0) {
		fe_test_close(&unit);
		return -1;
	}

	last = body->items[body->item_count - 1];
	if (last->kind != FE_S_EXPR || last->expr == NULL || last->expr->type == NULL) {
		fe_test_close(&unit);
		return -1;
	}

	/* Writes the type of the root. */
	fe_type_print(last->expr->type, type_text);
	fe_test_close(&unit);

	/* Succeeded: the type is written. */
	return 0;
}

/* Counts the errors of one statement in a C99 function after declarations. */
static unsigned long
count_expression_errors(
	const char *declarations,
	const char *statement)
{
	struct zc_buf source;
	unsigned long errors;

	/* Makes the text of a function whose body is the declarations and then the statement. */
	zc_buf_init(&source);
	zc_buf_puts(&source, "void fe_test_function(void)\n{\n");
	zc_buf_puts(&source, declarations);
	zc_buf_puts(&source, "\n");
	zc_buf_puts(&source, statement);
	zc_buf_puts(&source, "\n}\n");
	zc_buf_putc(&source, 0);

	errors = count_errors((const char *)source.data, FE_STD_C99);
	zc_buf_free(&source);

	/* Succeeded: the number of errors. */
	return errors;
}

/* Finds the module symbol called name of a translated unit, or NULL. */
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

/* Checks that the printed type of an expression is the expected text. */
static void
check_type(
	const char *declarations,
	const char *expression,
	const char *expected)
{
	struct zc_buf type_text;
	int status;

	zc_buf_init(&type_text);
	status = expression_type(declarations, expression, &type_text);
	CHECK_I64(status, 0);
	if (status == 0) {
		zc_buf_putc(&type_text, 0);
		CHECK_STR((const char *)type_text.data, expected);
	}

	zc_buf_free(&type_text);
}

/* Checks that translating a source of the standard reports an error whose message contains text. */
static void
check_error_text_std(
	const char *source,
	const char *text,
	enum fe_standard standard)
{
	struct fe_test_unit unit;
	int found;
	int status;

	/* Reads the whole unit. */
	status = open_standard(&unit, source, FE_TEST_NO_CODEGEN, standard);
	if (status != 0)
		return;

	fe_test_parse(&unit);
	found = fe_test_diag_contains(&unit, text);
	CHECK_I64(found, 1);
	fe_test_close(&unit);
}

/* Checks that translating a C99 source reports an error whose message contains text. */
static void
check_error_text(
	const char *source,
	const char *text)
{
	check_error_text_std(source, text, FE_STD_C99);
}

/*
 * Checks that a C99 program's main returns expected.
 *
 * The programs return the number of the first check that failed, so an
 * expected 0 means every check held.
 */
static void
check_run(
	const char *source,
	int expected)
{
	int exit_status;
	int status;

	status = run_program(source, FE_STD_C99, &exit_status);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, expected);
}

/* Checks that the static object name of a translated C99 unit holds the bytes. */
static void
check_object_bytes(
	const char *source,
	const char *name,
	const unsigned char *expected,
	size_t length)
{
	struct fe_test_unit unit;
	const struct ir_symbol *symbol;
	unsigned char *zero_bytes;
	int status;

	/* Translates the unit. */
	status = open_standard(&unit, source, 0, FE_STD_C99);
	if (status != 0)
		return;

	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	if (status != 0) {
		fe_test_close(&unit);
		return;
	}

	/* The object has the image of the expected bytes. */
	symbol = find_symbol(&unit, name);
	CHECK(symbol != NULL);
	if (symbol != NULL) {
		CHECK(symbol->data != NULL);
		CHECK_U64(symbol->size, length);
	}

	if (symbol != NULL && symbol->data != NULL) {
		/* An image that is all zero is kept as no bytes at all. */
		if (symbol->data->bytes.length == 0) {
			zero_bytes = (unsigned char *)calloc(length, 1);
			CHECK(zero_bytes != NULL);
			if (zero_bytes != NULL) {
				CHECK_MEM(zero_bytes, expected, length);
				free(zero_bytes);
			}
		} else {
			CHECK_U64(symbol->data->bytes.length, length);
			if (symbol->data->bytes.length == length)
				CHECK_MEM(symbol->data->bytes.data, expected, length);
		}
	}

	fe_test_close(&unit);
}

/*
 * Checks complex types.
 *
 * Values referenced: [C99] 6.2.5 paragraphs 11 to 13 (float _Complex,
 * double _Complex and long double _Complex are laid out as two elements of
 * their real type: 2 * 4, 2 * 8 and 2 * 16 bytes on x86_64 with the
 * alignment of the real type), 6.7.2 paragraph 2 (an integer type does not
 * go with _Complex).
 */
static void
test_complex_types(void)
{
	struct fe_test_unit unit;
	const struct fe_type *part;
	int status;

	/* The sizes: 8, 16 and 32 bytes. */
	check_run("int main(void) { return (int)sizeof(float _Complex); }\n", 8);
	check_run("int main(void) { return (int)sizeof(double _Complex); }\n", 16);
	check_run("int main(void) { return (int)sizeof(long double _Complex); }\n", 32);

	/* The alignments are those of the real types: 4, 8 and 16 bytes, seen as the offset after a char. */
	check_run("struct s { char c; float _Complex z; };\nint main(void) { return (int)__builtin_offsetof(struct s, z); }\n", 4);
	check_run("struct s { char c; double _Complex z; };\nint main(void) { return (int)__builtin_offsetof(struct s, z); }\n", 8);
	check_run("struct s { char c; long double _Complex z; };\nint main(void) { return (int)__builtin_offsetof(struct s, z); }\n", 16);

	/* The real type of each complex type. */
	status = open_standard(&unit, "int x;\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	if (status == 0) {
		part = fe_type_complex_part(&unit.ctx, unit.ctx.basic[FE_TY_COMPLEX_FLOAT]);
		CHECK(part == unit.ctx.basic[FE_TY_FLOAT]);
		part = fe_type_complex_part(&unit.ctx, unit.ctx.basic[FE_TY_COMPLEX_DOUBLE]);
		CHECK(part == unit.ctx.basic[FE_TY_DOUBLE]);
		part = fe_type_complex_part(&unit.ctx, unit.ctx.basic[FE_TY_COMPLEX_LDOUBLE]);
		CHECK(part == unit.ctx.basic[FE_TY_LDOUBLE]);
		fe_test_close(&unit);
	}

	/* An integer type does not take _Complex. */
	CHECK_U64(count_errors("int _Complex x;\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("float _Complex x;\n", FE_STD_C99), 0);
}

/*
 * Checks complex usual conversions.
 *
 * Values referenced: [C99] 6.3.1.8 paragraph 1 (the common real type of the
 * corresponding real types; a complex operand makes the result complex),
 * 6.5.9 paragraph 3 (the result of == is an int), 6.5.15 paragraph 5.
 */
static void
test_complex_usual_conversions(void)
{
	const char *declarations;

	declarations = "double _Complex z; float _Complex f; long double _Complex ld; double r; float s; int i;";

	/* float complex and double give double complex. */
	check_type(declarations, "f + 1.0", "double _Complex");

	/* float complex and int give float complex. */
	check_type(declarations, "f * 2", "float _Complex");

	/* double complex and long double complex give long double complex. */
	check_type(declarations, "z + ld", "long double _Complex");

	/* float complex and float stay float complex. */
	check_type(declarations, "f + 1.0f", "float _Complex");

	/* An int and a double complex give double complex. */
	check_type(declarations, "1 + z", "double _Complex");

	/* A float complex and a long double give long double complex. */
	check_type(declarations, "f - (long double)1", "long double _Complex");

	/* Division follows the same rule on both sides. */
	check_type(declarations, "i / f", "float _Complex");
	check_type(declarations, "z / r", "double _Complex");

	/* The comparison gives an int whatever the operands are. */
	check_type(declarations, "f == 1", "int");
	check_type(declarations, "z != ld", "int");

	/* The unary operators keep the type of a complex operand. */
	check_type(declarations, "-f", "float _Complex");
	check_type(declarations, "+z", "double _Complex");
	check_type(declarations, "!z", "int");

	/* The conditional operator makes a real operand complex too. */
	check_type(declarations, "i ? z : r", "double _Complex");
	check_type(declarations, "i ? f : r", "double _Complex");
	check_type(declarations, "i ? f : s", "float _Complex");
	check_type(declarations, "i ? r : z", "double _Complex");
	check_type(declarations, "i ? s : f", "float _Complex");
	check_type(declarations, "i ? r : s", "double");
	check_type(declarations, "i ? z : f", "double _Complex");
	check_type(declarations, "i ? f : z", "double _Complex");

	/* An assignment has the type of its left operand. */
	check_type(declarations, "f = z", "float _Complex");
	check_type(declarations, "r = z", "double");
	check_type(declarations, "z = r", "double _Complex");
	check_type(declarations, "f += 1.0", "float _Complex");
	check_type(declarations, "r += z", "double");

	/* A cast gives its own type. */
	check_type(declarations, "(double _Complex)i", "double _Complex");
	check_type(declarations, "(int)z", "int");
}

/*
 * Checks complex constraints.
 *
 * Values referenced: [C99] 6.5.5 paragraph 2 (* and / take arithmetic
 * operands, % takes integers), 6.5.7 paragraph 2, 6.5.8 paragraph 2 (the
 * relational operators take real operands), 6.5.2.4 paragraph 1 (++ and -- take real operands), 6.5.10
 * paragraph 2 (& takes integers), 6.5.3.3 paragraph 5, 6.5.15 paragraph 2,
 * 6.8.4.1 paragraph 1 (a scalar controls the conditions).
 */
static void
test_complex_constraints(void)
{
	const char *declarations;

	declarations = "double _Complex z, w; int i; double r; int *p;";

	/* The operators that take integers or real operands refuse a complex operand. */
	CHECK_U64(count_expression_errors(declarations, "i = (int)(z % 2);"), 1);
	CHECK_U64(count_expression_errors(declarations, "i = z < w;"), 1);
	CHECK_U64(count_expression_errors(declarations, "i = z > 1;"), 1);
	CHECK_U64(count_expression_errors(declarations, "i = 1 <= z;"), 1);
	CHECK_U64(count_expression_errors(declarations, "i = z >= w;"), 1);
	CHECK_U64(count_expression_errors(declarations, "w = z << 1;"), 1);
	CHECK_U64(count_expression_errors(declarations, "w = z >> 1;"), 1);
	CHECK_U64(count_expression_errors(declarations, "z++;"), 1);
	CHECK_U64(count_expression_errors(declarations, "--z;"), 1);
	CHECK_U64(count_expression_errors(declarations, "w = z & 1;"), 1);
	CHECK_U64(count_expression_errors(declarations, "w = z | 1;"), 1);
	CHECK_U64(count_expression_errors(declarations, "w = z ^ 1;"), 1);
	CHECK_U64(count_expression_errors(declarations, "z %= 2;"), 1);
	CHECK_U64(count_expression_errors(declarations, "z <<= 1;"), 1);
	CHECK_U64(count_expression_errors(declarations, "z &= 1;"), 1);
	CHECK_U64(count_expression_errors(declarations, "i %= z;"), 1);

	/* A pointer and a complex number are not mixed. */
	CHECK_U64(count_expression_errors(declarations, "w = z + p;"), 1);
	CHECK_U64(count_expression_errors(declarations, "w = z * p;"), 1);
	CHECK_U64(count_expression_errors(declarations, "i = z == p;"), 1);
	CHECK_U64(count_expression_errors(declarations, "p = (int *)z;"), 1);
	CHECK_U64(count_expression_errors(declarations, "w = (double _Complex)p;"), 1);

	/* The operators and conditions that take a scalar accept one. */
	CHECK_U64(count_expression_errors(declarations, "i = !z;"), 0);
	CHECK_U64(count_expression_errors(declarations, "i = z ? 1 : 2;"), 0);
	CHECK_U64(count_expression_errors(declarations, "if (z) i = 1;"), 0);
	CHECK_U64(count_expression_errors(declarations, "while (z) i = 1;"), 0);
	CHECK_U64(count_expression_errors(declarations, "i = z && w;"), 0);
	CHECK_U64(count_expression_errors(declarations, "i = z || 0;"), 0);
	CHECK_U64(count_expression_errors(declarations, "i = z == w;"), 0);
	CHECK_U64(count_expression_errors(declarations, "i = z != 1;"), 0);
	CHECK_U64(count_expression_errors(declarations, "w = z + w * r / 2 - 1;"), 0);
	CHECK_U64(count_expression_errors(declarations, "w += z; w -= 1; w *= r; w /= z;"), 0);
	CHECK_U64(count_expression_errors(declarations, "r += z; i -= w;"), 0);
	CHECK_U64(count_expression_errors(declarations, "w = +z; w = -z;"), 0);
	CHECK_U64(count_expression_errors(declarations, "w = r; r = z; i = z; z = i;"), 0);

	/* The result of an operation is not an lvalue. */
	CHECK_U64(count_expression_errors(declarations, "z + w = z;"), 1);
	CHECK_U64(count_expression_errors(declarations, "-z = w;"), 1);

	/* A structure is not a complex operand. */
	CHECK_U64(count_expression_errors("struct s { int a; } v; double _Complex z;", "z = z + v;"), 1);
	CHECK_U64(count_expression_errors("struct s { int a; } v; double _Complex z; int i;", "i = (i ? v : z) == z;"), 1);
}

/*
 * Checks complex builtin constant.
 *
 * Values referenced: [C99] 6.2.5 paragraph 13 (the real part first),
 * 7.3.1 paragraph 4, 6.6 paragraph 8 (an arithmetic constant expression);
 * [IEEE754] 1.0 is 0x3FF0000000000000, 2.0 is 0x4000000000000000, 1.0f is
 * 0x3F800000, 2.0f is 0x40000000, 0.5f is 0x3F000000 and 2.5f is
 * 0x40200000, written least significant byte first.
 */
static void
test_complex_builtin_constant(void)
{
	static const unsigned char double_bytes[16] = {
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xF0, 0x3F,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40
	};
	static const unsigned char float_bytes[8] = {
		0x00, 0x00, 0x80, 0x3F, 0x00, 0x00, 0x00, 0x40
	};
	static const unsigned char float_from_float[8] = {
		0x00, 0x00, 0x00, 0x3F, 0x00, 0x00, 0x20, 0x40
	};

	/* Two double arguments give a double complex of the two parts. */
	check_object_bytes("static double _Complex c = __zcc_complex(1.0, 2.0);\n", "c", double_bytes, 16);

	/* Two integers count as double, and the value goes to a float complex object. */
	check_object_bytes("static float _Complex g = __zcc_complex(1, 2);\n", "g", float_bytes, 8);

	/* The common type of a float and an integer is double. */
	check_object_bytes("static double _Complex d = __zcc_complex(1.0f, 2);\n", "d", double_bytes, 16);

	/* A call of two float arguments is a float complex. */
	check_object_bytes("static float _Complex h = __zcc_complex(0.5f, 2.5f);\n", "h", float_from_float, 8);

	/* The arguments are real numbers: a complex argument or a pointer is an error. */
	CHECK_U64(count_errors("double _Complex z; double _Complex y = __zcc_complex(z, 1.0);\n", FE_STD_C99), 1);
	check_error_text("double _Complex z; double _Complex y = __zcc_complex(z, 1.0);\n", "is not a real number");
	check_error_text("double _Complex z; double _Complex y = __zcc_complex(1.0, z);\n", "is not a real number");
	check_error_text("int *p; double _Complex y = __zcc_complex(p, 1.0);\n", "is not a real number");
	CHECK_U64(count_errors("int *p; double _Complex y = __zcc_complex(1.0, p);\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("double _Complex z; double _Complex y = __zcc_complex(1.0, z);\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("double _Complex y = __zcc_complex(1.0);\n", FE_STD_C99), 1);

	/* A function the program declares with that name is an ordinary function, and an undeclared call stays implicit in C90. */
	CHECK_U64(count_errors("int __zcc_complex(int a);\nint f(void) { return __zcc_complex(1); }\n", FE_STD_C99), 0);
	CHECK_U64(count_errors("int f(void) { return g(); }\n", FE_STD_C89), 0);
	CHECK_U64(count_errors("double _Complex y = __zcc_complex(1.0, 2.0, 3.0);\n", FE_STD_C99), 1);

	/* The type of the call is the complex type of the common real type. */
	check_type("", "__zcc_complex(1.0, 2.0)", "double _Complex");
	check_type("", "__zcc_complex(1.0f, 2.0f)", "float _Complex");
	check_type("", "__zcc_complex(1, 2)", "double _Complex");
	check_type("", "__zcc_complex(1.0L, 2.0f)", "long double _Complex");
	check_type("", "__zcc_complex(1.0f, 2.0L)", "long double _Complex");
	check_type("", "__zcc_complex(1.0f, 2)", "double _Complex");
	check_type("", "__zcc_complex(1, 2.0f)", "double _Complex");
}

/*
 * Checks the imaginary constants (GNU): a floating constant with the suffix
 * i, I, j or J is the complex number of real part +0 whose imaginary part is
 * the constant, of the complex type of its real type.
 *
 * Values referenced: [IEEE754] 1.0 is 0x3FF0000000000000, 2.0 is
 * 0x4000000000000000, 1.0f is 0x3F800000, 2.0f is 0x40000000, -0.0 is
 * 0x8000000000000000 and -1.0 is 0xBFF0000000000000, written least
 * significant byte first.
 */
static void
test_complex_imaginary_constants(void)
{
	static const unsigned char double_bytes[16] = {
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xF0, 0x3F,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40
	};
	static const unsigned char float_bytes[8] = {
		0x00, 0x00, 0x80, 0x3F, 0x00, 0x00, 0x00, 0x40
	};
	static const unsigned char negated_bytes[16] = {
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xF0, 0xBF
	};

	/* A sum with an imaginary constant is a constant expression. */
	check_object_bytes("static double _Complex c = 1.0 + 2.0i;\n", "c", double_bytes, 16);
	check_object_bytes("static float _Complex g = 1.0f + 2.0fj;\n", "g", float_bytes, 8);

	/* The real part is +0, so the negation has -0 there. */
	check_object_bytes("static double _Complex n = -1.0i;\n", "n", negated_bytes, 16);

	/* The other letters of the suffix choose the type, on either side of the i. */
	check_type("", "1.0i", "double _Complex");
	check_type("", "1.J", "double _Complex");
	check_type("", "1e1fi", "float _Complex");
	check_type("", "1.0iF", "float _Complex");
	check_type("", "1.0Li", "long double _Complex");
	check_type("", "1.0il", "long double _Complex");
	check_type("", "0x1p0i", "double _Complex");
	check_type("", "0x1p0fI", "float _Complex");

	/* i times i is -1. */
	check_run("int main(void) { double _Complex z = 2.0i * 3.0j; return (int)-((double *)&z)[0]; }\n", 6);

	/* There are no complex integers, a second suffix is wrong, and the suffix comes last. */
	check_error_text("double _Complex a = 2i;\n", "imaginary integer constant");
	CHECK_U64(count_errors("double _Complex a = 0x1i;\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("double _Complex a = 1.0ij;\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("double _Complex a = 1i.0;\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("double _Complex a = 1.0iu;\n", FE_STD_C99), 1);
}

/*
 * Checks ~ of a complex number, its conjugate (GNU).
 *
 * Values referenced: the conjugate of a + bi is a - bi, with a changed in
 * nothing; [IEEE754] 1.0 is 0x3FF0000000000000, -2.0 is 0xC000000000000000,
 * 1.0f is 0x3F800000, -2.0f is 0xC0000000 and -0.0 is 0x8000000000000000,
 * written least significant byte first.
 */
static void
test_complex_conjugate(void)
{
	/* 1 - 2i. */
	static const unsigned char double_bytes[16] = {
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xF0, 0x3F,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xC0
	};
	static const unsigned char float_bytes[8] = {
		0x00, 0x00, 0x80, 0x3F, 0x00, 0x00, 0x00, 0xC0
	};

	/* 1 - 0i: the zero of the imaginary part changes its sign too. */
	static const unsigned char negative_zero[16] = {
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xF0, 0x3F,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80
	};

	/* The operand is read once; every type of complex number is taken. */
	static const char *const program[] = {
		"int calls;\n",
		"double _Complex next(void)\n",
		"{\n",
		"\tcalls++;\n",
		"\treturn __zcc_complex(1.0, 2.0);\n",
		"}\n",
		"int main(void)\n",
		"{\n",
		"\tdouble _Complex z;\n",
		"\tfloat _Complex f;\n",
		"\tlong double _Complex l;\n",
		"\tz = ~next();\n",
		"\tif (__real__ z != 1.0 || __imag__ z != -2.0 || calls != 1) return 1;\n",
		"\tz = ~z;\n",
		"\tif (__real__ z != 1.0 || __imag__ z != 2.0) return 2;\n",
		"\tz = z * ~z;\n",
		"\tif (__real__ z != 5.0 || __imag__ z != 0.0) return 3;\n",
		"\tf = __zcc_complex(-3.0f, -4.0f);\n",
		"\tf = ~f;\n",
		"\tif (__real__ f != -3.0f || __imag__ f != 4.0f) return 4;\n",
		"\tl = __zcc_complex(0.5L, 0.25L);\n",
		"\tl = ~l;\n",
		"\tif (__real__ l != 0.5L || __imag__ l != -0.25L) return 5;\n",
		"\tif (__imag__ ~__zcc_complex(1.0, 3.0) != -3.0) return 6;\n",
		"\treturn 0;\n",
		"}\n",
		NULL
	};
	static const char in_system_header[] =
		"# 1 \"system.h\" 1 3\n"
		"#define CONJUGATE(z) (~(z))\n"
		"# 2 \"user.c\" 2\n"
		"double _Complex f(double _Complex z) { return CONJUGATE(z); }\n";
	struct fe_test_unit unit;
	const char *declarations;
	int exit_status;
	int status;

	/* The conjugate has the type of the operand, and is not an lvalue. */
	declarations = "const float _Complex f; double _Complex z; long double _Complex l; double r;";
	check_type(declarations, "~f", "float _Complex");
	check_type(declarations, "~z", "double _Complex");
	check_type(declarations, "~l", "long double _Complex");
	CHECK_U64(count_expression_errors(declarations, "~z = z;"), 1);

	/* A real number that is no integer still has no complement. */
	CHECK_U64(count_expression_errors(declarations, "z = ~r;"), 1);

	/* The conjugate of a constant is a constant. */
	check_object_bytes("static double _Complex a = ~__zcc_complex(1.0, 2.0);\n", "a", double_bytes, 16);
	check_object_bytes("static float _Complex b = ~(1.0f + 2.0fi);\n", "b", float_bytes, 8);
	check_object_bytes("static double _Complex c = ~__zcc_complex(1.0, 0.0);\n", "c", negative_zero, 16);

	/* The program computes the conjugates that are not constant. */
	status = run_lines(program, &exit_status);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 0);

	/* -pedantic reports the extension as a warning. */
	status = open_standard(&unit, "double _Complex f(double _Complex z) { return ~z; }\n", FE_TEST_PEDANTIC | FE_TEST_NO_CODEGEN, FE_STD_C17);
	if (status != 0)
		return;
	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);
	CHECK(fe_test_diag_contains(&unit, "ISO C17 does not support '~' for the conjugate of a complex number"));
	fe_test_close(&unit);

	/* It says nothing of an operator that a macro of a system header holds; the flag 3 of a line marker makes the lines after it such a header. */
	status = open_standard(&unit, in_system_header, FE_TEST_PEDANTIC | FE_TEST_NO_CODEGEN, FE_STD_C17);
	if (status != 0)
		return;
	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);
	CHECK(!fe_test_diag_contains(&unit, "conjugate"));
	fe_test_close(&unit);
}

/*
 * Checks complex static initializers.
 *
 * Values referenced: [C99] 6.7.8 paragraph 4 (a static initializer is a
 * constant expression), 6.6 paragraph 8, 6.3.1.7 paragraph 1 (a real value
 * converted to a complex type has the imaginary part +0), 6.5.5, 6.5.6;
 * [IEEE754] 2.5 is 0x4004000000000000, -1.0 is 0xBFF0000000000000, -2.0 is
 * 0xC000000000000000, 4.0 is 0x4010000000000000, -5.0 is
 * 0xC014000000000000, 10.0 is 0x4024000000000000, 3.0 is
 * 0x4008000000000000, 3.0f is 0x40400000.
 */
static void
test_complex_static_initializers(void)
{
	/* 2.5 + 0i. */
	static const unsigned char real_value[16] = {
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x40,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
	};

	/* -1 - 2i. */
	static const unsigned char negated[16] = {
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xF0, 0xBF,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xC0
	};

	/* 2 + 4i. */
	static const unsigned char scaled[16] = {
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x40
	};

	/* 1 + 2i. */
	static const unsigned char unit_form[16] = {
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xF0, 0x3F,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40
	};

	/* (1 + 2i)(3 + 4i) = -5 + 10i. */
	static const unsigned char product[16] = {
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x14, 0xC0,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x24, 0x40
	};

	/* (2 + 4i) / (1 + 1i) = 3 + 1i. */
	static const unsigned char quotient[16] = {
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08, 0x40,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xF0, 0x3F
	};

	/* 1 - (1 + 2i) = +0 - 2i: the real part has no sign bit and the imaginary part is negated. */
	static const unsigned char real_minus[16] = {
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xC0
	};

	/* -(-1 - 2i) = 1 + 2i. */
	static const unsigned char double_negated[16] = {
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xF0, 0x3F,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40
	};

	/* (1 + 2i) / 2 = 0.5 + 1i; 0.5 is 0x3FE0000000000000. */
	static const unsigned char half[16] = {
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xE0, 0x3F,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xF0, 0x3F
	};

	/* 4 / (1 + 1i) = 2 - 2i. */
	static const unsigned char real_quotient[16] = {
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xC0
	};

	/* (8 + 16i) / (2 + 2i) = 6 + 2i; 6.0 is 0x4018000000000000. */
	static const unsigned char big_quotient[16] = {
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0x40,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40
	};

	/* (1 + 2i) + (3 + 4i) = 4 + 6i. */
	static const unsigned char sum[16] = {
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x40,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0x40
	};

	/* (1 + 2i) - (3 + 4i) = -2 - 2i. */
	static const unsigned char difference[16] = {
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xC0,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xC0
	};

	/* (1 + 2i) - 1 = +0 + 2i. */
	static const unsigned char minus_real[16] = {
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40
	};

	/* 2 * (3 + 4i) = 6 + 8i; 8.0 is 0x4020000000000000. */
	static const unsigned char real_times[16] = {
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0x40,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x20, 0x40
	};

	/* 4 / (2 + 2i) = 1 - 1i. */
	static const unsigned char real_over[16] = {
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xF0, 0x3F,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xF0, 0xBF
	};

	/* 5 / (4 + 2i) = 1 - 0.5i; -0.5 is 0xBFE0000000000000. */
	static const unsigned char real_over_uneven[16] = {
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xF0, 0x3F,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xE0, 0xBF
	};

	/* (1 - 0i) * 2 = 2 - 0i: scaling keeps the sign of a zero imaginary part; -0.0 is 0x8000000000000000. */
	static const unsigned char scaled_negative_zero[16] = {
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80
	};

	/* 5, 0 and 1 as ints, least significant byte first. */
	static const unsigned char five[4] = { 0x05, 0x00, 0x00, 0x00 };
	static const unsigned char zero_int[4] = { 0x00, 0x00, 0x00, 0x00 };
	static const unsigned char one_int[4] = { 0x01, 0x00, 0x00, 0x00 };

	/* An integer becomes 3.0f + 0i. */
	static const unsigned char from_integer[8] = {
		0x00, 0x00, 0x40, 0x40, 0x00, 0x00, 0x00, 0x00
	};

	/* A real constant gives its value and an imaginary part of +0. */
	check_object_bytes("static double _Complex r = 2.5;\n", "r", real_value, 16);

	/* The unary minus negates both parts. */
	check_object_bytes("static double _Complex s = -__zcc_complex(1.0, 2.0);\n", "s", negated, 16);

	/* A product by a real number scales both parts. */
	check_object_bytes("static double _Complex t = __zcc_complex(1.0, 2.0) * 2.0;\n", "t", scaled, 16);

	/* The form 1.0 + 2.0 * I, with I the imaginary unit of float type. */
	check_object_bytes("static double _Complex u = 1.0 + 2.0 * __zcc_complex(0.0f, 1.0f);\n", "u", unit_form, 16);

	/* The product and the quotient of two complex constants. */
	check_object_bytes("static double _Complex q = __zcc_complex(1.0, 2.0) * __zcc_complex(3.0, 4.0);\n", "q", product, 16);
	check_object_bytes("static double _Complex v = __zcc_complex(2.0, 4.0) / __zcc_complex(1.0, 1.0);\n", "v", quotient, 16);

	/* A real number minus a complex number negates the imaginary part. */
	check_object_bytes("static double _Complex w = 1.0 - __zcc_complex(1.0, 2.0);\n", "w", real_minus, 16);

	/* An integer is converted to the real part of a float complex. */
	check_object_bytes("static float _Complex n = 3;\n", "n", from_integer, 8);

	/* The negative parts are negated back, the quotients follow the formulas. */
	check_object_bytes("static double _Complex x1 = -__zcc_complex(-1.0, -2.0);\n", "x1", double_negated, 16);
	check_object_bytes("static double _Complex x2 = __zcc_complex(1.0, 2.0) / 2.0;\n", "x2", half, 16);
	check_object_bytes("static double _Complex x3 = 4.0 / __zcc_complex(1.0, 1.0);\n", "x3", real_quotient, 16);
	check_object_bytes("static double _Complex x4 = __zcc_complex(8.0, 16.0) / __zcc_complex(2.0, 2.0);\n", "x4", big_quotient, 16);

	/* Sums, differences and products with a real number. */
	check_object_bytes("static double _Complex y1 = __zcc_complex(1.0, 2.0) + __zcc_complex(3.0, 4.0);\n", "y1", sum, 16);
	check_object_bytes("static double _Complex y2 = __zcc_complex(1.0, 2.0) - __zcc_complex(3.0, 4.0);\n", "y2", difference, 16);
	check_object_bytes("static double _Complex y3 = __zcc_complex(1.0, 2.0) - 1.0;\n", "y3", minus_real, 16);
	check_object_bytes("static double _Complex y4 = 2.0 * __zcc_complex(3.0, 4.0);\n", "y4", real_times, 16);
	check_object_bytes("static double _Complex y5 = 4.0 / __zcc_complex(2.0, 2.0);\n", "y5", real_over, 16);

	check_object_bytes("static double _Complex y7 = __zcc_complex(1.0, -0.0) * 2.0;\n", "y7", scaled_negative_zero, 16);
	check_object_bytes("static double _Complex y6 = 5.0 / __zcc_complex(4.0, 2.0);\n", "y6", real_over_uneven, 16);

	/* A complex value in a condition is true when either part is not zero. */
	check_object_bytes("static int m = __zcc_complex(0.0, 1.0) ? 5 : 6;\n", "m", five, 4);
	check_object_bytes("static int n = !__zcc_complex(0.0, 1.0);\n", "n", zero_int, 4);
	check_object_bytes("static int o = !__zcc_complex(0.0, 0.0);\n", "o", one_int, 4);

	/* A value that is not constant is refused. */
	CHECK_U64(count_errors("double _Complex a; static double _Complex b = a;\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("static int e = __zcc_complex(1.0, 2.0) == __zcc_complex(1.0, 2.0);\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("int k; static double _Complex c = k ? __zcc_complex(1.0, 2.0) : 1.0;\n", FE_STD_C99), 1);
}

/*
 * Checks complex arith run.
 *
 * Each program returns the number of the first check that failed, and 0 when
 * all held, so the exit status names the operation that went wrong.
 *
 * Values referenced: [C99] 6.5.5 and 6.5.6 (the usual formulas), worked by
 * hand with z1 = 1 + 2i and z2 = 3 + 4i: z1 + z2 = 4 + 6i; z1 - z2 =
 * -2 - 2i; z1 z2 = (3 - 8) + (4 + 6)i = -5 + 10i; (2 + 4i) / (1 + 1i) =
 * ((2 + 4) / 2) + ((4 - 2) / 2)i = 3 + 1i; z1 * 2 = 2 + 4i; z1 / 2 =
 * 0.5 + 1i; 4 / (1 + 1i) = (4 / 2) + (-4 / 2)i = 2 - 2i; -z1 = -1 - 2i;
 * 5 - z1 = 4 - 2i; 5 + z1 = 6 + 2i; z1 - 0.5 = 0.5 + 2i;
 * (3 + 4i) + (1 + 2i) - (1 + 2i) = 3 + 4i; (3 + 4i)(1 + 2i) = -5 + 10i;
 * (-5 + 10i) / (1 + 2i) = ((-5 + 20) / 5) + ((10 + 10) / 5)i = 3 + 4i;
 * (4 + 6i)(-2 - 2i) = (-8 + 12) + (-8 - 12)i = 4 - 20i.
 */
static void
test_complex_arith_run(void)
{
	int exit_status;
	int status;

	static const char *const program[] = {
		"int same(double _Complex *z, double re, double im)\n",
		"{\n",
		"\tdouble *p;\n",
		"\tp = (double *)z;\n",
		"\tif (p[0] != re)\n",
		"\t\treturn 0;\n",
		"\tif (p[1] != im)\n",
		"\t\treturn 0;\n",
		"\treturn 1;\n",
		"}\n",
		"int main(void)\n",
		"{\n",
		"\tdouble _Complex z1, z2, r, q;\n",
		"\tfloat _Complex f;\n",
		"\tunsigned long long *bits;\n",
		"\tdouble d;\n",
		"\tz1 = __zcc_complex(1.0, 2.0);\n",
		"\tz2 = __zcc_complex(3.0, 4.0);\n",
		"\tr = z1 + z2;\n",
		"\tif (!same(&r, 4.0, 6.0)) return 1;\n",
		"\tr = z1 - z2;\n",
		"\tif (!same(&r, -2.0, -2.0)) return 2;\n",
		"\tr = z1 * z2;\n",
		"\tif (!same(&r, -5.0, 10.0)) return 3;\n",
		"\tq = __zcc_complex(2.0, 4.0);\n",
		"\tr = q / __zcc_complex(1.0, 1.0);\n",
		"\tif (!same(&r, 3.0, 1.0)) return 4;\n",
		"\tr = z1 * 2.0;\n",
		"\tif (!same(&r, 2.0, 4.0)) return 5;\n",
		"\tr = z1 / 2.0;\n",
		"\tif (!same(&r, 0.5, 1.0)) return 6;\n",
		"\tr = 4.0 / __zcc_complex(1.0, 1.0);\n",
		"\tif (!same(&r, 2.0, -2.0)) return 7;\n",
		"\tr = -z1;\n",
		"\tif (!same(&r, -1.0, -2.0)) return 8;\n",
		"\tr = 5.0 - z1;\n",
		"\tif (!same(&r, 4.0, -2.0)) return 9;\n",
		"\tr = 5.0 + z1;\n",
		"\tif (!same(&r, 6.0, 2.0)) return 10;\n",
		"\tr = z1 - 0.5;\n",
		"\tif (!same(&r, 0.5, 2.0)) return 11;\n",
		"\tr = 2.0 * z1;\n",
		"\tif (!same(&r, 2.0, 4.0)) return 12;\n",
		"\tr = z1 + 1;\n",
		"\tif (!same(&r, 2.0, 2.0)) return 13;\n",
		"\tr = +z1;\n",
		"\tif (!same(&r, 1.0, 2.0)) return 14;\n",
		"\tr = z1;\n",
		"\tr += z2;\n",
		"\tif (!same(&r, 4.0, 6.0)) return 15;\n",
		"\tr -= z1;\n",
		"\tif (!same(&r, 3.0, 4.0)) return 16;\n",
		"\tr *= z1;\n",
		"\tif (!same(&r, -5.0, 10.0)) return 17;\n",
		"\tr /= z1;\n",
		"\tif (!same(&r, 3.0, 4.0)) return 18;\n",
		"\tr = z1;\n",
		"\tr += 1.0;\n",
		"\tif (!same(&r, 2.0, 2.0)) return 19;\n",
		"\tr *= 3;\n",
		"\tif (!same(&r, 6.0, 6.0)) return 20;\n",
		"\td = 10.0;\n",
		"\td += z1;\n",
		"\tif (d != 11.0) return 21;\n",
		"\td *= z2;\n",
		"\tif (d != 33.0) return 22;\n",
		"\td -= z1;\n",
		"\tif (d != 32.0) return 23;\n",
		"\td = 25.0;\n",
		"\td /= z2;\n",
		"\tif (d != 3.0) return 24;\n",
		"\tf = __zcc_complex(1.0f, 2.0f);\n",
		"\tr = f + 1.0;\n",
		"\tif (!same(&r, 2.0, 2.0)) return 25;\n",
		"\tr = (z1 + z2) * (z1 - z2);\n",
		"\tif (!same(&r, 4.0, -20.0)) return 26;\n",
		"\tbits = (unsigned long long *)&r;\n",
		"\tr = 5.0 - __zcc_complex(1.0, 0.0);\n",
		"\tif (bits[1] != 0x8000000000000000ULL) return 27;\n",
		"\tr = __zcc_complex(1.0, -0.0) + 2.0;\n",
		"\tif (bits[0] != 0x4008000000000000ULL || bits[1] != 0x8000000000000000ULL) return 28;\n",
		"\tf = __zcc_complex(1.0f, 2.0f);\n",
		"\tr = z2 + f;\n",
		"\tif (!same(&r, 4.0, 6.0)) return 29;\n",
		"\tr = f * z2;\n",
		"\tif (!same(&r, -5.0, 10.0)) return 30;\n",
		"\tr = __zcc_complex(8.0, 16.0) / __zcc_complex(2.0, 2.0);\n",
		"\tif (!same(&r, 6.0, 2.0)) return 31;\n",
		"\tr = 4.0 / __zcc_complex(2.0, 2.0);\n",
		"\tif (!same(&r, 1.0, -1.0)) return 32;\n",
		"\tr = 5.0 / __zcc_complex(4.0, 2.0);\n",
		"\tif (!same(&r, 1.0, -0.5)) return 38;\n",
		"\tq = z1;\n",
		"\tr = (q += z2);\n",
		"\tif (!same(&r, 4.0, 6.0)) return 33;\n",
		"\tif (!same(&q, 4.0, 6.0)) return 34;\n",
		"\tr = z2 - z1 * z1;\n",
		"\tif (!same(&r, 6.0, 0.0)) return 35;\n",
		"\tf = __zcc_complex(1.0f, 2.0f);\n",
		"\tf += 1.0;\n",
		"\tif (((float *)&f)[0] != 2.0f || ((float *)&f)[1] != 2.0f) return 36;\n",
		"\tf *= 2.0f;\n",
		"\tif (((float *)&f)[0] != 4.0f || ((float *)&f)[1] != 4.0f) return 37;\n",
		"\treturn 0;\n",

		"}\n",
		NULL
	};

	/* Every check holds. */
	status = run_lines(program, &exit_status);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 0);
}

/*
 * Checks complex compare run.
 *
 * Values referenced: [C99] 6.5.9 paragraph 3 (== and != give 0 or 1) and 4
 * (the usual arithmetic conversions), 6.5.3.3 paragraph 5 (! compares with
 * 0), 6.5.15 paragraph 4, 6.3.1.2 (a complex number is 0 when both parts
 * are), 6.5.13 and 6.5.14 (the operands of && and || compare with 0);
 * [IEEE754] 5.11 (a NaN is unequal to everything, itself included).
 */
static void
test_complex_compare_run(void)
{
	int exit_status;
	int status;

	static const char *const program[] = {
		"int main(void)\n",
		"{\n",
		"\tdouble _Complex z1, z2, nan;\n",
		"\tstruct { int pad; double _Complex z; } holder;\n",
		"\tdouble zero, n;\n",
		"\tint i;\n",
		"\tz1 = __zcc_complex(1.0, 2.0);\n",
		"\tz2 = __zcc_complex(3.0, 4.0);\n",
		"\tif ((z1 == z1) != 1) return 1;\n",
		"\tif ((z1 == z2) != 0) return 2;\n",
		"\tif ((z1 != __zcc_complex(1.0, 3.0)) != 1) return 3;\n",
		"\tif ((z1 != z1) != 0) return 4;\n",
		"\tif ((__zcc_complex(1.0, 0.0) == 1.0) != 1) return 5;\n",
		"\tif ((1.0 == __zcc_complex(1.0, 0.0)) != 1) return 6;\n",
		"\tif ((__zcc_complex(1.0, 2.0) == 1.0) != 0) return 7;\n",
		"\tif ((__zcc_complex(1.0, 2.0) != 1.0) != 1) return 8;\n",
		"\tif ((__zcc_complex(1.0, 0.0) != 1) != 0) return 9;\n",
		"\tif ((!__zcc_complex(0.0, 0.0)) != 1) return 10;\n",
		"\tif ((!__zcc_complex(0.0, 1.0)) != 0) return 11;\n",
		"\tif ((!__zcc_complex(1.0, 0.0)) != 0) return 12;\n",
		"\tif ((__zcc_complex(0.0, -0.0) ? 1 : 2) != 2) return 13;\n",
		"\tif ((__zcc_complex(0.0, 1.0) ? 1 : 2) != 1) return 14;\n",
		"\tif ((__zcc_complex(1.0, 0.0) ? 1 : 2) != 1) return 15;\n",
		"\ti = 0;\n",
		"\tif (__zcc_complex(0.0, 1.0)) i = 1;\n",
		"\tif (i != 1) return 16;\n",
		"\ti = 0;\n",
		"\tif (__zcc_complex(0.0, 0.0)) i = 1;\n",
		"\tif (i != 0) return 17;\n",
		"\tif ((z1 && z2) != 1) return 18;\n",
		"\tif ((z1 && __zcc_complex(0.0, 0.0)) != 0) return 19;\n",
		"\tif ((__zcc_complex(0.0, 0.0) || __zcc_complex(0.0, 5.0)) != 1) return 20;\n",
		"\tif ((__zcc_complex(0.0, 0.0) || 0) != 0) return 21;\n",
		"\ti = 0;\n",
		"\twhile (__zcc_complex(0.0, 1.0)) { i = i + 1; if (i == 3) break; }\n",
		"\tif (i != 3) return 22;\n",
		"\tzero = 0.0;\n",
		"\tn = zero / zero;\n",
		"\tnan = __zcc_complex(n, 1.0);\n",
		"\tif ((nan == nan) != 0) return 23;\n",
		"\tif ((nan != nan) != 1) return 24;\n",
		"\tif ((__zcc_complex(1.0, n) == 1.0) != 0) return 25;\n",
		"\tif ((__zcc_complex(1.0, n) != 1.0) != 1) return 26;\n",
		"\tholder.pad = 1;\n",
		"\tholder.z = __zcc_complex(0.0, 1.0);\n",
		"\ti = 0;\n",
		"\tif (holder.z) i = 1;\n",
		"\tif (i != 1) return 27;\n",
		"\tif (!holder.z) return 28;\n",
		"\tif ((holder.z && 1) != 1) return 29;\n",
		"\tif ((holder.z == __zcc_complex(0.0, 1.0)) != 1) return 30;\n",
		"\tzero = 2.5;\n",
		"\tif ((1 && holder.z) != 1) return 34;\n",
		"\tif ((0 || holder.z) != 1) return 35;\n",
		"\tif (!zero) return 31;\n",
		"\tzero = 0.0;\n",
		"\tif (!zero != 1) return 32;\n",
		"\ti = 5;\n",
		"\tif (!i) return 33;\n",
		"\treturn 0;\n",

		"}\n",
		NULL
	};

	/* Every check holds. */
	status = run_lines(program, &exit_status);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 0);
}

/*
 * Checks complex convert run.
 *
 * Values referenced: [C99] 6.3.1.6 (complex to complex, part by part),
 * 6.3.1.7 (a real value gets the imaginary part +0; a complex value
 * converted to a real type loses the imaginary part), 6.3.1.2 (to _Bool:
 * 0 when equal to 0), 6.3.1.4 (a real part converted to an integer is
 * truncated toward zero), 6.5.15 paragraph 5; [IEEE754] 2.5 is
 * 0x4004000000000000 and 2.0 is 0x4000000000000000.
 */
static void
test_complex_convert_run(void)
{
	int exit_status;
	int status;

	static const char *const program[] = {
		"int main(void)\n",
		"{\n",
		"\tdouble _Complex z1, z, k, m;\n",
		"\tfloat _Complex f;\n",
		"\tlong double _Complex l;\n",
		"\tunsigned long long *bits;\n",
		"\tdouble *dp;\n",
		"\tfloat *fp;\n",
		"\tlong double *lp;\n",
		"\tdouble d;\n",
		"\tint i, n;\n",
		"\tz1 = __zcc_complex(1.0, 2.0);\n",
		"\tif ((double)z1 != 1.0) return 1;\n",
		"\tif ((int)__zcc_complex(3.9, 7.0) != 3) return 2;\n",
		"\tif ((_Bool)__zcc_complex(0.0, 1.0) != 1) return 3;\n",
		"\tif ((_Bool)__zcc_complex(0.0, 0.0) != 0) return 4;\n",
		"\tif ((_Bool)__zcc_complex(2.0, 0.0) != 1) return 5;\n",
		"\tz = 2.5;\n",
		"\tbits = (unsigned long long *)&z;\n",
		"\tif (bits[0] != 0x4004000000000000ULL) return 6;\n",
		"\tif (bits[1] != 0ULL) return 7;\n",
		"\tf = z1;\n",
		"\tfp = (float *)&f;\n",
		"\tif (fp[0] != 1.0f) return 8;\n",
		"\tif (fp[1] != 2.0f) return 9;\n",
		"\tl = z1;\n",
		"\tlp = (long double *)&l;\n",
		"\tif (lp[0] != 1.0L) return 10;\n",
		"\tif (lp[1] != 2.0L) return 11;\n",
		"\tk = 7;\n",
		"\tdp = (double *)&k;\n",
		"\tif (dp[0] != 7.0) return 12;\n",
		"\tif (dp[1] != 0.0) return 13;\n",
		"\td = z1;\n",
		"\tif (d != 1.0) return 14;\n",
		"\ti = z1;\n",
		"\tif (i != 1) return 15;\n",
		"\tn = (long)__zcc_complex(-3.7, 1.0);\n",
		"\tif (n != -3) return 16;\n",
		"\tif ((float)z1 != 1.0f) return 17;\n",
		"\tm = f;\n",
		"\tdp = (double *)&m;\n",
		"\tif (dp[0] != 1.0 || dp[1] != 2.0) return 18;\n",
		"\tm = (n ? z1 : 2.0);\n",
		"\tif (dp[0] != 1.0 || dp[1] != 2.0) return 19;\n",
		"\tn = 0;\n",
		"\tm = (n ? z1 : 2.0);\n",
		"\tbits = (unsigned long long *)&m;\n",
		"\tif (bits[0] != 0x4000000000000000ULL) return 20;\n",
		"\tif (bits[1] != 0ULL) return 21;\n",
		"\tf = __zcc_complex(1.5, 2.5);\n",
		"\tif (fp[0] != 1.5f) return 22;\n",
		"\tif (fp[1] != 2.5f) return 23;\n",
		"\treturn 0;\n",
		"}\n",
		NULL
	};

	/* Every check holds. */
	status = run_lines(program, &exit_status);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 0);
}

/*
 * Checks complex call run.
 *
 * Values referenced: [C99] 6.5.2.2 paragraph 7 (an argument is converted as
 * by assignment to the parameter) and 6.8.6.4 paragraph 3 (the return value
 * is converted as by assignment), with z1 = 1 + 2i and z2 = 3 + 4i:
 * z1 + z2 = 4 + 6i, 1.0 + z2 = 4 + 4i, (4 + 6i)(2 + 4i) = (8 - 24) +
 * (16 + 12)i = -16 + 28i.
 */
static void
test_complex_call_run(void)
{
	int exit_status;
	int status;

	static const char *const program[] = {
		"double _Complex add(double _Complex a, double _Complex b)\n",
		"{\n",
		"\treturn a + b;\n",
		"}\n",
		"float _Complex addf(float _Complex a, float _Complex b)\n",
		"{\n",
		"\treturn a + b;\n",
		"}\n",
		"long double _Complex addl(long double _Complex a, long double _Complex b)\n",
		"{\n",
		"\treturn a + b;\n",
		"}\n",
		"double _Complex scale(double r)\n",
		"{\n",
		"\treturn r;\n",
		"}\n",
		"int main(void)\n",
		"{\n",
		"\tdouble _Complex z1, z2, r;\n",
		"\tfloat _Complex f1, f2, fr;\n",
		"\tlong double _Complex l1, l2, lr;\n",
		"\tdouble _Complex table[2];\n",
		"\tdouble *p;\n",
		"\tfloat *fp;\n",
		"\tlong double *lp;\n",
		"\tz1 = __zcc_complex(1.0, 2.0);\n",
		"\tz2 = __zcc_complex(3.0, 4.0);\n",
		"\tr = add(z1, z2);\n",
		"\tp = (double *)&r;\n",
		"\tif (p[0] != 4.0 || p[1] != 6.0) return 1;\n",
		"\tf1 = __zcc_complex(1.0f, 2.0f);\n",
		"\tf2 = __zcc_complex(3.0f, 4.0f);\n",
		"\tfr = addf(f1, f2);\n",
		"\tfp = (float *)&fr;\n",
		"\tif (fp[0] != 4.0f || fp[1] != 6.0f) return 2;\n",
		"\tl1 = __zcc_complex(1.0L, 2.0L);\n",
		"\tl2 = __zcc_complex(3.0L, 4.0L);\n",
		"\tlr = addl(l1, l2);\n",
		"\tlp = (long double *)&lr;\n",
		"\tif (lp[0] != 4.0L || lp[1] != 6.0L) return 3;\n",
		"\tr = add(1.0, z2);\n",
		"\tif (p[0] != 4.0 || p[1] != 4.0) return 4;\n",
		"\tr = scale(2.5);\n",
		"\tif (p[0] != 2.5 || p[1] != 0.0) return 5;\n",
		"\tr = add(z1, z2) * add(z1, z1);\n",
		"\tif (p[0] != -16.0 || p[1] != 28.0) return 6;\n",
		"\ttable[0] = z1;\n",
		"\ttable[1] = table[0] + z2;\n",
		"\tr = table[1];\n",
		"\tif (p[0] != 4.0 || p[1] != 6.0) return 7;\n",
		"\treturn 0;\n",
		"}\n",
		NULL
	};

	/* Every check holds. */
	status = run_lines(program, &exit_status);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 0);

	/* A complex array takes one initializer for each element and the rest is zero. */
	check_run(
	    "int main(void)\n"
	    "{\n"
	    "\tdouble _Complex a[3] = { 2.5, __zcc_complex(1.0, 2.0) };\n"
	    "\tdouble *p;\n"
	    "\tp = (double *)a;\n"
	    "\tif (p[0] != 2.5 || p[1] != 0.0) return 1;\n"
	    "\tif (p[2] != 1.0 || p[3] != 2.0) return 2;\n"
	    "\tif (p[4] != 0.0 || p[5] != 0.0) return 3;\n"
	    "\treturn 0;\n"
	    "}\n", 0);
}

/*
 * Checks __real__ and __imag__.
 *
 * Values referenced: the GNU extension (the real and the imaginary part of a
 * complex number are objects of the real type, the real part first; they are
 * lvalues when the operand is; the real part of a real number is the number
 * and its imaginary part is zero).  The values are worked out by hand: with
 * z = 1.5 + 2.5i, adding 1.0 to the real part gives 2.5 + 2.5i, the imaginary
 * part set to twice the real part is 5, and an increment of the real part gives
 * 3.5.  The part of a call is read from the returned object.
 */
static void
test_complex_parts(void)
{
	static const unsigned char one[8] = {
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xF0, 0x3F
	};
	static const unsigned char two[8] = {
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40
	};
	static const unsigned char zero[8] = {
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
	};

	static const char *const program[] = {
		"double _Complex mk(double r, double i) { return __zcc_complex(r, i); }\n",
		"int main(void)\n",
		"{\n",
		"\tdouble _Complex z = mk(1.5, 2.5);\n",
		"\tfloat _Complex w;\n",
		"\tdouble x = 3.0;\n",
		"\tint k = 7;\n",
		"\tdouble *p;\n",
		"\tdouble *q;\n",
		"\t__real__ w = 4.0f;\n",
		"\t__imag__ w = 5.0f;\n",
		"\tif (__real__ w != 4.0f || __imag__ w != 5.0f) return 1;\n",
		"\t__real__ z += 1.0;\n",
		"\tif (__real__ z != 2.5 || __imag__ z != 2.5) return 2;\n",
		"\t__imag__ z = __real__ z * 2.0;\n",
		"\tif (__imag__ z != 5.0) return 3;\n",
		"\tif (__real__ mk(7.0, 8.0) != 7.0 || __imag__ mk(7.0, 8.0) != 8.0) return 4;\n",
		"\tif (__real__ x != 3.0 || __imag__ x != 0.0) return 5;\n",
		"\t__real__ x = 6.0;\n",
		"\tif (x != 6.0) return 6;\n",
		"\tif (__real__ k != 7 || __imag__ k != 0) return 7;\n",
		"\tp = &__real__ z;\n",
		"\tq = &__imag__ z;\n",
		"\tif (q - p != 1) return 8;\n",
		"\t*q = 9.0;\n",
		"\tif (__imag__ z != 9.0) return 9;\n",
		"\t++__real__ z;\n",
		"\tif (__real__ z != 3.5) return 10;\n",
		"\tif (sizeof(__real__ z) != sizeof(double) || sizeof(__imag__ w) != sizeof(float)) return 11;\n",
		"\tif (__real__ (z + __zcc_complex(1.0, 1.0)) != 4.5) return 12;\n",
		"\treturn 0;\n",
		"}\n",
		NULL
	};
	int exit_status;
	int status;

	status = run_lines(program, &exit_status);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 0);

	/* A part of a constant complex number is a constant. */
	check_object_bytes("static double r = __real__ __zcc_complex(1.0, 2.0);\n", "r", one, 8);
	check_object_bytes("static double i = __imag__ __zcc_complex(1.0, 2.0);\n", "i", two, 8);

	/* The operand has to be a number, and the part is assigned only where the operand can be. */
	check_error_text("struct S { int a; }; int f(struct S s) { return __real__ s; }\n", "the operand of '__real__' is not arithmetic");
	check_error_text("struct S { int a; }; int f(struct S s) { return __imag__ s; }\n", "the operand of '__imag__' is not arithmetic");
	check_error_text("void f(void) { const double _Complex c = 0; __real__ c = 1.0; }\n", "is not a modifiable lvalue");
	check_error_text("double _Complex g(void); void f(void) { __real__ g() = 1.0; }\n", "is not a modifiable lvalue");
	check_error_text("void f(void) { double x = 1.0; __imag__ x = 1.0; }\n", "is not a modifiable lvalue");

	/* The imaginary part of a constant real number is a constant zero. */
	check_object_bytes("static double d = __imag__ 1.0;\n", "d", zero, 8);
	check_object_bytes("static float f = __imag__ 2.5f;\n", "f", zero, 4);
	check_run("int main(void) { switch (0) { case __imag__ 3: return 5; default: return 1; } }\n", 5);
	check_run("int main(void) { int a[(int)__imag__ 2.0 + 3]; return (int)(sizeof a / sizeof a[0]); }\n", 3);

	/* The parts of an atomic complex number are not reached. */
	check_error_text_std("_Atomic double _Complex az; void f(void) { __real__ az += 1.0; }\n", "accessing a part of an atomic complex number", FE_STD_C17);
	check_error_text_std("_Atomic double _Complex az; double *f(void) { return &__imag__ az; }\n", "accessing a part of an atomic complex number", FE_STD_C17);
}

/*
 * Counts the instructions of one opcode in the function f of a source.
 *
 * Returns the count, or -1 when the source does not compile.
 */
static int
count_opcode(
	const char *source,
	enum ir_op op)
{
	struct fe_test_unit unit;
	const struct ir_symbol *symbol;
	const struct ir_block *block;
	uint32_t block_index;
	uint32_t inst_index;
	int count;
	int status;

	status = open_standard(&unit, source, 0, FE_STD_C17);
	if (status != 0)
		return -1;

	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	symbol = find_symbol(&unit, "f");
	if (status != 0 || symbol == NULL || symbol->func == NULL) {
		fe_test_close(&unit);
		return -1;
	}

	count = 0;
	for (block_index = 0; block_index < ir_block_count(symbol->func); block_index++) {
		block = ir_block_at(symbol->func, block_index);
		for (inst_index = 0; inst_index < ir_inst_count(block); inst_index++) {
			if (ir_inst_at(block, inst_index)->op == op)
				count++;
		}
	}

	fe_test_close(&unit);

	/* Succeeded: the number of instructions. */
	return count;
}

/*
 * Checks that the operand of __imag__ of a real number, which is thrown away,
 * is still read when it is volatile or atomic.
 *
 * Values referenced: the operand of the imaginary part is evaluated for its
 * effects (a volatile object is read once, an atomic one by one atomic load),
 * and a comma expression reads a volatile or atomic left operand as an
 * expression statement does.
 */
static void
test_complex_part_reads(void)
{
	/* A volatile operand is read once, by an ordinary load. */
	CHECK_I64(count_opcode("volatile int vx; int f(void) { return __imag__ vx; }\n", IR_LOAD), 1);
	CHECK_I64(count_opcode("volatile int vx; int f(void) { return (vx, 0); }\n", IR_LOAD), 1);

	/* An atomic operand is read by one atomic load. */
	CHECK_I64(count_opcode("_Atomic int ai; int f(void) { return __imag__ ai; }\n", IR_ATOMIC_LOAD), 1);

	/* An operand that is not volatile is not read when its value is not used. */
	CHECK_I64(count_opcode("int gx; int f(void) { return (gx, 0); }\n", IR_LOAD), 0);
}

/*
 * Checks complex ir shape.
 *
 * Values referenced: [C99] 6.2.5 paragraph 13 (two elements of the real
 * type, real part first), 6.5.5 (the product (ac - bd) + (ad + bc)i has four
 * multiplications, one subtraction and one addition).
 */
static void
test_complex_ir_shape(void)
{
	struct fe_test_unit unit;
	const struct ir_symbol *symbol;
	const struct ir_func *func;
	const struct ir_param *param;
	const struct ir_block *block;
	const struct ir_inst *inst;
	uint32_t block_index;
	uint32_t inst_index;
	unsigned multiplies;
	unsigned subtracts;
	unsigned adds;
	int status;

	status = open_standard(&unit, "double _Complex f(double _Complex a, double _Complex b) { return a * b; }\n", 0, FE_STD_C99);
	if (status != 0)
		return;

	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	if (status != 0) {
		fe_test_close(&unit);
		return;
	}

	symbol = find_symbol(&unit, "f");
	CHECK(symbol != NULL);
	if (symbol == NULL || symbol->func == NULL) {
		fe_test_close(&unit);
		return;
	}

	func = symbol->func;

	/* The parameter is an aggregate of two double leaves, marked as complex. */
	CHECK_U64(func->params.count, 2);
	param = ir_param_at(func, 0);
	CHECK_I64(param->type, IR_BLK);
	CHECK(param->agg != NULL);
	if (param->agg != NULL) {
		CHECK_U64(param->agg->size, 16);
		CHECK_U64(param->agg->flags & IR_AGG_COMPLEX, IR_AGG_COMPLEX);
		CHECK_U64(param->agg->leaf_count, 2);
		CHECK_I64(param->agg->leaves[0].type, IR_F64);
		CHECK_U64(param->agg->leaves[0].offset, 0);
		CHECK_I64(param->agg->leaves[1].type, IR_F64);
		CHECK_U64(param->agg->leaves[1].offset, 8);
	}

	/* The result is the same aggregate. */
	CHECK_I64(func->ret_type, IR_BLK);
	CHECK(func->ret_agg != NULL);
	if (func->ret_agg != NULL)
		CHECK_U64(func->ret_agg->flags & IR_AGG_COMPLEX, IR_AGG_COMPLEX);

	/* Counts the arithmetic instructions of the body. */
	multiplies = 0;
	subtracts = 0;
	adds = 0;
	for (block_index = 0;
	     block_index < ir_block_count(func);
	     block_index++) {
		block = ir_block_at(func, block_index);
		for (inst_index = 0;
		     inst_index < ir_inst_count(block);
		     inst_index++) {
			inst = ir_inst_at(block, inst_index);
			if (inst->op == IR_FMUL)
				multiplies++;
			else if (inst->op == IR_FSUB)
				subtracts++;
			else if (inst->op == IR_FADD)
				adds++;
		}
	}

	CHECK_U64(multiplies, 4);
	CHECK_U64(subtracts, 1);
	CHECK_U64(adds, 1);

	fe_test_close(&unit);
}

/* A complex part is converted like a real value: a change of format quiets a NaN and rounds a number. */
static void
test_complex_converted_parts(void)
{
	static const unsigned char complex_float[8] = { 0x00, 0x00, 0xc0, 0x7f, 0x00, 0x00, 0x80, 0x3f };
	static const unsigned char complex_double[16] = { 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0xf8, 0x7f, 0, 0, 0, 0, 0, 0, 0, 0 };
	static const unsigned char int_one[4] = { 1, 0, 0, 0 };

	check_object_bytes("static float _Complex z = __builtin_complex(__builtin_nans(\"3\"), 1.0);\n", "z", complex_float, 8);
	check_object_bytes("static double _Complex z = __builtin_nansf(\"1\");\n", "z", complex_double, 16);
	check_object_bytes("static int x = __real__ (float _Complex)__builtin_complex(1.1, 1.0) == 1.1f;\n", "x", int_one, 4);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_complex_types();
	test_complex_usual_conversions();
	test_complex_constraints();
	test_complex_builtin_constant();
	test_complex_imaginary_constants();
	test_complex_conjugate();
	test_complex_static_initializers();
	test_complex_converted_parts();
	test_complex_arith_run();
	test_complex_compare_run();
	test_complex_convert_run();
	test_complex_call_run();
	test_complex_parts();
	test_complex_part_reads();
	test_complex_ir_shape();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_complex");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
