/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the bit-precise integer types in the front end: layout,
 * the range of N, ranks, promotions, constants, constant folding and
 * bit-fields ([C23] 6.2.5, 6.3.1.1, 6.4.4.2, 6.7.3.1).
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

static void test_bitint_layout(void);
static void test_bitint_range_errors(void);
static void test_bitint_distinct_types(void);
static void test_bitint_no_promotion(void);
static void test_bitint_rank(void);
static void test_bitint_constants(void);
static void test_bitint_constant_folding(void);
static void test_bitint_conversions_const(void);
static void test_bitint_bitfield(void);
static void test_bitint_generic_specifier(void);
static void test_bitint_atomic(void);
static void test_bitint_enum_rejected(void);

static void use_standard(struct fe_test_unit *unit, enum fe_standard standard);
static int open_unit(struct fe_test_unit *unit, const char *source, enum fe_standard standard, unsigned flags);
static void print_diagnostics(struct fe_test_unit *unit, const char *source);
static void check_errors(const char *source, enum fe_standard standard, unsigned long expected);
static void check_type(const char *source, const char *name, const char *expected);
static void check_recovered(const char *source);
static void check_warning(const char *source, int expected);
static void check_message(const char *source, unsigned flags, unsigned long errors, const char *text);
static void check_flags(const char *source, unsigned flags, unsigned long expected);
static void check_leaves(struct fe_test_unit *unit, const char *tag);
static void check_layout(struct fe_test_unit *unit, unsigned width, int is_unsigned, uint64_t size, unsigned align);
static void check_key_order(struct fe_test_unit *unit, const struct fe_type *lower, const struct fe_type *higher, const char *what);
static void check_arith_type(const char *target, const char *declarations, const char *expression, const char *expected);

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
 * Checks that source gives exactly one error and that the object x is then int, which is the type a refused _BitInt falls back to.
 */
static void
check_recovered(
	const char *source)
{
	struct fe_test_unit unit;
	const char *text;
	unsigned long found;
	int status;

	status = open_unit(&unit, source, FE_STD_C23, FE_TEST_NO_CODEGEN);
	if (status != 0)
		return;

	/* One error, then the object has the fall-back type. */
	fe_test_parse(&unit);
	found = fe_test_error_count(&unit);
	if (found != 1)
		print_diagnostics(&unit, source);

	CHECK_U64(found, 1);
	text = fe_test_type_of(&unit, "x");
	if (text == NULL)
		print_diagnostics(&unit, source);

	CHECK(text != NULL);
	if (text != NULL)
		CHECK_STR(text, "int");

	fe_test_close(&unit);
}

/*
 * Checks that source has no error, and that the diagnostics hold the warning about incompatible pointer types exactly when expected is 1.
 */
static void
check_warning(
	const char *source,
	int expected)
{
	struct fe_test_unit unit;
	unsigned long found;
	int has_text;
	int status;

	status = open_unit(&unit, source, FE_STD_C23, FE_TEST_NO_CODEGEN);
	if (status != 0)
		return;

	/* The unit has no error; the warning is judged by its words. */
	fe_test_parse(&unit);
	found = fe_test_error_count(&unit);
	has_text = fe_test_diag_contains(&unit, "incompatible pointer types");
	if (found != 0 || has_text != expected)
		print_diagnostics(&unit, source);

	CHECK_U64(found, 0);
	CHECK_I64(has_text, expected);
	fe_test_close(&unit);
}

/*
 * Checks that source gives exactly errors errors under C23 with the fe_test flags, and that a diagnostic holds text.
 */
static void
check_message(
	const char *source,
	unsigned flags,
	unsigned long errors,
	const char *text)
{
	struct fe_test_unit unit;
	unsigned long found;
	int has_text;
	int status;

	status = open_unit(&unit, source, FE_STD_C23, flags | FE_TEST_NO_CODEGEN);
	if (status != 0)
		return;

	/* The count and the words of the message are both judged. */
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
 * Checks that source gives exactly expected errors under C23 with the fe_test flags.
 */
static void
check_flags(
	const char *source,
	unsigned flags,
	unsigned long expected)
{
	struct fe_test_unit unit;
	unsigned long found;
	int status;

	status = open_unit(&unit, source, FE_STD_C23, flags | FE_TEST_NO_CODEGEN);
	if (status != 0)
		return;

	/* The whole unit is read. */
	fe_test_parse(&unit);
	found = fe_test_error_count(&unit);
	if (found != expected)
		print_diagnostics(&unit, source);

	CHECK_U64(found, expected);
	fe_test_close(&unit);
}

/*
 * Checks the size and alignment of the bit-precise type of width bits.
 */
static void
check_layout(
	struct fe_test_unit *unit,
	unsigned width,
	int is_unsigned,
	uint64_t size,
	unsigned align)
{
	const struct fe_type *type;
	struct zc_loc loc;
	uint64_t actual_size;
	unsigned actual_align;

	/* The type is the shared node of its width and sign. */
	type = fe_type_bitint(&unit->ctx, width, is_unsigned);
	CHECK(type != NULL);
	if (type == NULL)
		return;

	memset(&loc, 0, sizeof(loc));
	actual_size = fe_type_size(&unit->ctx, type, &loc);
	actual_align = fe_type_align(&unit->ctx, type);
	if (actual_size != size || actual_align != align)
		printf("  _BitInt(%u) unsigned %d: size %lu align %u\n", width, is_unsigned, (unsigned long)actual_size, actual_align);

	CHECK_U64(actual_size, size);
	CHECK_U64(actual_align, align);
}

/*
 * Checks the leaves of the struct whose first member is _BitInt(5) and second unsigned _BitInt(20): an I8 at 0 and an I32 at 4.
 */
static void
check_leaves(
	struct fe_test_unit *unit,
	const char *tag)
{
	const struct fe_symbol *symbol;
	const struct ir_agg *agg;

	ZC_UNUSED_PARAMETER(tag);

	/* The object v has the struct type. */
	symbol = fe_scope_lookup(&unit->ctx, "v");
	CHECK(symbol != NULL);
	if (symbol == NULL)
		return;

	agg = fe_type_agg(&unit->ctx, symbol->type);
	CHECK(agg != NULL);
	if (agg == NULL)
		return;

	CHECK_U64(agg->size, 8);
	CHECK_U64(agg->leaf_count, 2);
	if (agg->leaf_count == 2) {
		CHECK_U64(agg->leaves[0].offset, 0);
		CHECK_U64(agg->leaves[0].type, IR_I8);
		CHECK_U64(agg->leaves[1].offset, 4);
		CHECK_U64(agg->leaves[1].type, IR_I32);
	}
}

/*
 * Checks that the key of lower is below the key of higher on the unit's target.
 */
static void
check_key_order(
	struct fe_test_unit *unit,
	const struct fe_type *lower,
	const struct fe_type *higher,
	const char *what)
{
	unsigned low_key;
	unsigned high_key;

	/* The ranks are compared through their keys. */
	low_key = fe_type_rank_key(&unit->ctx, lower);
	high_key = fe_type_rank_key(&unit->ctx, higher);
	if (low_key >= high_key)
		printf("  rank order failed: %s (%u, %u)\n", what, low_key, high_key);

	CHECK(low_key < high_key);
}

/*
 * Checks that the expression, written after the declarations in a function of the target, has the printed type expected.
 */
static void
check_arith_type(
	const char *target,
	const char *declarations,
	const char *expression,
	const char *expected)
{
	struct zc_buf type_text;
	struct zc_buf diagnostics;
	int status;

	/* Types the expression; the unit is read as C90, so only the types of the standard integers are asked. */
	zc_buf_init(&type_text);
	zc_buf_init(&diagnostics);
	status = fe_test_expr_type(target, declarations, expression, &type_text, &diagnostics);
	CHECK_I64(status, 0);
	if (status == 0) {
		zc_buf_putc(&type_text, 0);
		if (strcmp((const char *)type_text.data, expected) != 0)
			printf("  %s: (%s) has type %s, expected %s\n", target, expression, (const char *)type_text.data, expected);

		CHECK_STR((const char *)type_text.data, expected);
	}

	zc_buf_free(&type_text);
	zc_buf_free(&diagnostics);
}

/* Checks the size and alignment of bit-precise types. */
static void
test_bitint_layout(void)
{
	struct fe_test_unit unit;
	int status;

	/* The unit gives the context whose target decides the sizes. */
	status = open_unit(&unit, "int x;\n", FE_STD_C23, FE_TEST_NO_CODEGEN);
	if (status != 0)
		return;

	/* The container is the smallest of 1, 2, 4 and 8 bytes that holds N bits ([X64], [AAPCS64]). */
	check_layout(&unit, 2, 0, 1, 1);
	check_layout(&unit, 8, 0, 1, 1);
	check_layout(&unit, 9, 0, 2, 2);
	check_layout(&unit, 16, 0, 2, 2);
	check_layout(&unit, 17, 0, 4, 4);
	check_layout(&unit, 32, 0, 4, 4);
	check_layout(&unit, 33, 0, 8, 8);
	check_layout(&unit, 64, 0, 8, 8);
	check_layout(&unit, 1, 1, 1, 1);
	check_layout(&unit, 8, 1, 1, 1);
	check_layout(&unit, 9, 1, 2, 2);
	check_layout(&unit, 64, 1, 8, 8);

	/* The IR type is the integer of the container. */
	CHECK_U64(fe_type_ir(&unit.ctx, fe_type_bitint(&unit.ctx, 2, 0)), IR_I8);
	CHECK_U64(fe_type_ir(&unit.ctx, fe_type_bitint(&unit.ctx, 8, 1)), IR_I8);
	CHECK_U64(fe_type_ir(&unit.ctx, fe_type_bitint(&unit.ctx, 9, 0)), IR_I16);
	CHECK_U64(fe_type_ir(&unit.ctx, fe_type_bitint(&unit.ctx, 16, 1)), IR_I16);
	CHECK_U64(fe_type_ir(&unit.ctx, fe_type_bitint(&unit.ctx, 17, 0)), IR_I32);
	CHECK_U64(fe_type_ir(&unit.ctx, fe_type_bitint(&unit.ctx, 32, 1)), IR_I32);
	CHECK_U64(fe_type_ir(&unit.ctx, fe_type_bitint(&unit.ctx, 33, 0)), IR_I64);
	CHECK_U64(fe_type_ir(&unit.ctx, fe_type_bitint(&unit.ctx, 64, 1)), IR_I64);
	fe_test_close(&unit);

	/* A struct of them has one leaf for each, of the IR type of its container. */
	status = open_unit(&unit, "struct s { _BitInt(5) a; unsigned _BitInt(20) b; };\nstruct s v;\n", FE_STD_C23, FE_TEST_NO_CODEGEN);
	if (status == 0) {
		fe_test_parse(&unit);
		check_leaves(&unit, "s");
		fe_test_close(&unit);
	}

	/* The same through sizeof and _Alignof, and a struct made of them. */
	check_errors("_Static_assert(sizeof(_BitInt(2)) == 1 && _Alignof(_BitInt(2)) == 1, \"\");\n"
	    "_Static_assert(sizeof(_BitInt(9)) == 2 && _Alignof(_BitInt(9)) == 2, \"\");\n"
	    "_Static_assert(sizeof(unsigned _BitInt(1)) == 1, \"\");\n"
	    "_Static_assert(sizeof(_BitInt(33)) == 8 && _Alignof(_BitInt(33)) == 8, \"\");\n"
	    "struct s { char c; _BitInt(17) i; };\n"
	    "_Static_assert(sizeof(struct s) == 8 && _Alignof(struct s) == 4, \"\");\n", FE_STD_C23, 0);

	/* A wrong claim is refused, so the assertions above are not vacuous. */
	check_errors("_Static_assert(sizeof(_BitInt(9)) == 1, \"\");\n", FE_STD_C23, 1);

	/* A type with no wb is a plain name before C23. */
	check_errors("int _BitInt;\n", FE_STD_C17, 0);
}

/* Checks the range of N. */
static void
test_bitint_range_errors(void)
{
	/* A width outside the range is one error each. */
	check_errors("_BitInt(1) x;\n", FE_STD_C23, 1);
	check_errors("_BitInt(0) x;\n", FE_STD_C23, 1);
	check_errors("_BitInt(65) x;\n", FE_STD_C23, 1);
	check_errors("_BitInt(-1) x;\n", FE_STD_C23, 1);
	check_errors("unsigned _BitInt(0) x;\n", FE_STD_C23, 1);
	check_errors("unsigned _BitInt(65) x;\n", FE_STD_C23, 1);
	check_errors("int n = 3;\n_BitInt(n) x;\n", FE_STD_C23, 1);

	/* The widths at the edges are accepted; unsigned allows 1, signed starts at 2. */
	check_errors("_BitInt(2) a;\n_BitInt(64) b;\nunsigned _BitInt(1) c;\nunsigned _BitInt(64) d;\nsigned _BitInt(2) e;\n", FE_STD_C23, 0);

	/* The message says which end of the range is violated. */
	check_message("unsigned _BitInt(0) x;\n", 0, 1, "at least 1");
	check_message("_BitInt(1) x;\n", 0, 1, "at least 2");
	check_message("_BitInt(65) x;\n", 0, 1, "more than 64");

	/* After an error the type is int, so the rest of the unit sees one error and no more. */
	check_recovered("_BitInt(1) x;\n");
	check_recovered("unsigned _BitInt(65) x;\n");
	check_recovered("unsigned _BitInt(0) x;\n");

	/* A refused operand is skipped to its closing parenthesis, so one error is all a use of the type gives. */
	check_errors("int n = 3;\nunsigned long a = sizeof(_BitInt(n)) + 1;\nint b;\n", FE_STD_C23, 1);
	check_errors("unsigned long a = sizeof(_BitInt()) + 1;\nint b;\n", FE_STD_C23, 1);
	check_errors("unsigned long a = sizeof(_BitInt(2 3)) + 1;\nint b;\n", FE_STD_C23, 1);
	check_errors("unsigned long a = sizeof(_BitInt(2 3 4 5)) + 1;\nint b;\n", FE_STD_C23, 1);
	check_errors("unsigned long a = sizeof(_BitInt) + 1;\nint b;\n", FE_STD_C23, 1);

	/* The syntax-only mode does not know N, and reports nothing for a width it cannot judge. */
	check_errors("_BitInt(5) x;\nunsigned _BitInt(9) y;\n", FE_STD_C23, 0);
	check_flags("_BitInt(5) x;\nunsigned _BitInt(9) y;\n", FE_TEST_SYNTAX_ONLY, 0);

	/* The width is an integer constant expression, so a constant expression of any form counts. */
	check_errors("enum { N = 5 };\n_BitInt(N + 3) x;\n_Static_assert(sizeof(x) == 1, \"\");\n", FE_STD_C23, 0);

	/* A declaration in a block, a type name in sizeof and in a cast start with the word too. */
	check_errors("int f(int e)\n{\n\t_BitInt(7) x;\n\tx = (_BitInt(7))e;\n\treturn sizeof(_BitInt(7)) + (x != 0);\n}\n", FE_STD_C23, 0);
	check_errors("int f(int e)\n{\n\t_BitInt(1) x;\n\treturn x;\n}\n", FE_STD_C23, 1);
}

/* Checks that each N is a distinct type. */
static void
test_bitint_distinct_types(void)
{
	/* _Generic tells the types apart by N. */
	check_errors("_Static_assert(_Generic((_BitInt(7))0, _BitInt(7): 1, _BitInt(8): 2, default: 3) == 1, \"\");\n", FE_STD_C23, 0);
	check_errors("_Static_assert(_Generic((_BitInt(8))0, _BitInt(7): 1, _BitInt(8): 2) == 2, \"\");\n", FE_STD_C23, 0);
	check_errors("_Static_assert(_Generic((unsigned _BitInt(8))0, _BitInt(8): 1, unsigned _BitInt(8): 2, unsigned _BitInt(7): 3) == 2, \"\");\n", FE_STD_C23, 0);
	check_errors("_Static_assert(_Generic((_BitInt(8))0, signed char: 1, default: 2) == 2, \"\");\n", FE_STD_C23, 0);
	check_errors("_Static_assert(_Generic((_BitInt(32))0, int: 1, default: 2) == 2, \"\");\n", FE_STD_C23, 0);
	check_errors("_Static_assert(_Generic((unsigned _BitInt(8))0, unsigned char: 1, default: 2) == 2, \"\");\n", FE_STD_C23, 0);

	/* A qualified type is still the same type. */
	check_errors("const _BitInt(7) c = 1;\n_Static_assert(_Generic(c, _BitInt(7): 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);

	/* The type is not compatible with the standard type of the same size: the pointers differ. */
	check_warning("_BitInt(7) *p;\nsigned char *q;\nvoid f(void)\n{\n\tq = p;\n}\n", 1);
	check_warning("_BitInt(7) *p;\n_BitInt(7) *q;\nvoid f(void)\n{\n\tq = p;\n}\n", 0);
	check_warning("_BitInt(7) *p;\n_BitInt(8) *q;\nvoid f(void)\n{\n\tq = p;\n}\n", 1);

	/* Two declarations of one object with different N are a conflict; with the same N they agree. */
	check_errors("extern const _BitInt(7) x;\nextern const _BitInt(7) x;\n", FE_STD_C23, 0);
	check_errors("extern const _BitInt(7) x;\nextern const _BitInt(8) x;\n", FE_STD_C23, 1);
	check_errors("extern _BitInt(7) x;\nextern _BitInt(8) x;\n", FE_STD_C23, 1);
	check_errors("extern _BitInt(7) x;\nextern signed _BitInt(7) x;\n", FE_STD_C23, 0);
	check_errors("extern _BitInt(7) x;\nextern signed char x;\n", FE_STD_C23, 1);
}

/* Checks that bit-precise types are not promoted. */
static void
test_bitint_no_promotion(void)
{
	/* A bit-precise operand is not promoted, so the sum of two is the type itself. */
	check_errors("_Static_assert(_Generic((_BitInt(7))1 + (_BitInt(7))1, _BitInt(7): 1, int: 2) == 1, \"\");\n", FE_STD_C23, 0);

	/* With an int the type of the greater rank wins (6.3.1.8): int, its rank is above that of a narrower _BitInt. */
	check_errors("_Static_assert(_Generic((unsigned _BitInt(8))1 + 0, int: 1, default: 2) == 1, \"\");\n"
	    "_Static_assert(_Generic((_BitInt(7))1 + 1, int: 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);

	/* A wider _BitInt has the greater rank and holds an unsigned int: it wins. */
	check_errors("_Static_assert(_Generic((_BitInt(40))1 + 1u, _BitInt(40): 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);

	/* int cannot hold every value of unsigned _BitInt(32), and the unsigned type has the lower rank: unsigned int. */
	check_errors("_Static_assert(_Generic((unsigned _BitInt(32))1 + 1, unsigned int: 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);

	/* int holds every value of an unsigned type of up to 31 bits, and not of 32. */
	check_errors("_Static_assert(_Generic((unsigned _BitInt(30))1 + 1, int: 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);
	check_errors("_Static_assert(_Generic((unsigned _BitInt(31))1 + 1, int: 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);
	check_errors("_Static_assert(_Generic((unsigned _BitInt(32))1 + 1, unsigned int: 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);

	/* Two different widths of one sign: the wider. */
	check_errors("_Static_assert(_Generic((_BitInt(7))1 + (_BitInt(9))1, _BitInt(9): 1, default: 2) == 1, \"\");\n"
	    "_Static_assert(_Generic((unsigned _BitInt(7))1 + (unsigned _BitInt(9))1, unsigned _BitInt(9): 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);

	/* Mixed signs: the unsigned one when its rank is not less, the signed one when it holds all, else the unsigned of the signed. */
	check_errors("_Static_assert(_Generic((_BitInt(7))1 + (unsigned _BitInt(7))1, unsigned _BitInt(7): 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);
	check_errors("_Static_assert(_Generic((_BitInt(9))1 + (unsigned _BitInt(7))1, _BitInt(9): 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);
	check_errors("_Static_assert(_Generic((unsigned _BitInt(9))1 + (_BitInt(7))1, unsigned _BitInt(9): 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);
	check_errors("_Static_assert(_Generic((_BitInt(33))1 + 1u, _BitInt(33): 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);
	check_errors("_Static_assert(_Generic((unsigned _BitInt(33))1 + 1ll, long long: 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);

	/* The unary operators and the shifts do not promote either: the result keeps the type, and a shift takes the type of the left operand. */
	check_errors("_Static_assert(_Generic(-(_BitInt(7))1, _BitInt(7): 1, default: 2) == 1, \"\");\n"
	    "_Static_assert(_Generic(~(unsigned _BitInt(7))1, unsigned _BitInt(7): 1, default: 2) == 1, \"\");\n"
	    "_Static_assert(_Generic((_BitInt(7))1 << 1, _BitInt(7): 1, default: 2) == 1, \"\");\n"
	    "_Static_assert(_Generic(1 << (_BitInt(7))1, int: 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);

	/* A call without a prototype passes it as it is. */
	check_errors("void g(int, ...);\nvoid f(_BitInt(7) x)\n{\n\tg(0, x);\n}\n", FE_STD_C23, 0);

	/* The standard types in the same rules, read on the ILP32 targets as well (6.3.1.8, and the same results as before on LP64). */
	check_arith_type("x86_64", "unsigned int u; long l;", "u + l", "long");
	check_arith_type("x86_64", "unsigned long u; long long l;", "u + l", "unsigned long long");
	check_arith_type("i386", "unsigned int u; long l;", "u + l", "unsigned long");
	check_arith_type("i386", "unsigned long u; long long l;", "u + l", "long long");
	check_arith_type("ppc32", "unsigned long u; long long l;", "u + l", "long long");
	check_arith_type("m68k", "unsigned long u; long long l;", "u + l", "long long");
	check_arith_type("i386", "unsigned long long u; long l;", "u + l", "unsigned long long");
	check_arith_type("x86_64", "unsigned char c; short s;", "c + s", "int");
}

/* Checks the conversion ranks of bit-precise types. */
static void
test_bitint_rank(void)
{
	struct fe_test_unit unit;
	const struct fe_type *schar;
	const struct fe_type *int_type;
	const struct fe_type *long_type;
	const struct fe_type *llong_type;
	const struct fe_type *bool_type;
	unsigned first;
	unsigned second;
	int status;

	status = open_unit(&unit, "int x;\n", FE_STD_C23, FE_TEST_NO_CODEGEN);
	if (status != 0)
		return;

	schar = fe_type_basic(&unit.ctx, FE_TY_SCHAR);
	int_type = fe_type_basic(&unit.ctx, FE_TY_INT);
	long_type = fe_type_basic(&unit.ctx, FE_TY_LONG);
	llong_type = fe_type_basic(&unit.ctx, FE_TY_LLONG);
	bool_type = fe_type_basic(&unit.ctx, FE_TY_BOOL);

	/* A bit-precise type is above a standard type of less width and below one of the same or more width (6.3.1.1p1). */
	check_key_order(&unit, fe_type_bitint(&unit.ctx, 8, 0), schar, "_BitInt(8) < signed char");
	check_key_order(&unit, schar, fe_type_bitint(&unit.ctx, 9, 0), "signed char < _BitInt(9)");
	check_key_order(&unit, fe_type_bitint(&unit.ctx, 32, 0), int_type, "_BitInt(32) < int");
	check_key_order(&unit, int_type, fe_type_bitint(&unit.ctx, 33, 0), "int < _BitInt(33)");
	check_key_order(&unit, fe_type_bitint(&unit.ctx, 64, 0), long_type, "_BitInt(64) < long");
	check_key_order(&unit, long_type, llong_type, "long < long long");

	/* The width decides between bit-precise types. */
	check_key_order(&unit, fe_type_bitint(&unit.ctx, 7, 0), fe_type_bitint(&unit.ctx, 8, 0), "_BitInt(7) < _BitInt(8)");
	check_key_order(&unit, fe_type_bitint(&unit.ctx, 8, 1), fe_type_bitint(&unit.ctx, 9, 0), "unsigned _BitInt(8) < _BitInt(9)");

	/* bool is below every other standard type, and a bit-precise type of two bits is above it. */
	check_key_order(&unit, bool_type, schar, "bool < signed char");
	check_key_order(&unit, bool_type, fe_type_bitint(&unit.ctx, 2, 0), "bool < _BitInt(2)");

	/* bool is a standard type of one bit, so it is above unsigned _BitInt(1), the bit-precise type of the same width. */
	check_key_order(&unit, fe_type_bitint(&unit.ctx, 1, 1), bool_type, "unsigned _BitInt(1) < bool");

	/* An unsigned type has the key of its signed partner; the three char types share one. */
	first = fe_type_rank_key(&unit.ctx, int_type);
	second = fe_type_rank_key(&unit.ctx, fe_type_basic(&unit.ctx, FE_TY_UINT));
	CHECK_U64(first, second);
	first = fe_type_rank_key(&unit.ctx, fe_type_bitint(&unit.ctx, 13, 0));
	second = fe_type_rank_key(&unit.ctx, fe_type_bitint(&unit.ctx, 13, 1));
	CHECK_U64(first, second);
	first = fe_type_rank_key(&unit.ctx, fe_type_basic(&unit.ctx, FE_TY_CHAR));
	second = fe_type_rank_key(&unit.ctx, fe_type_basic(&unit.ctx, FE_TY_UCHAR));
	CHECK_U64(first, second);
	first = fe_type_rank_key(&unit.ctx, schar);
	CHECK_U64(first, second);

	/* The query for a bit-precise type tells true only for those. */
	CHECK_I64(fe_type_is_bitint(fe_type_bitint(&unit.ctx, 5, 0)), 1);
	CHECK_I64(fe_type_is_bitint(fe_type_bitint(&unit.ctx, 5, 1)), 1);
	CHECK_I64(fe_type_is_bitint(int_type), 0);
	CHECK_I64(fe_type_is_bitint(fe_type_qualified(&unit.ctx, fe_type_bitint(&unit.ctx, 5, 1), FE_QUAL_CONST)), 1);

	/* Two uses of one width are one node. */
	CHECK(fe_type_bitint(&unit.ctx, 5, 0) == fe_type_bitint(&unit.ctx, 5, 0));
	CHECK(fe_type_bitint(&unit.ctx, 5, 0) != fe_type_bitint(&unit.ctx, 5, 1));
	CHECK(fe_type_bitint(&unit.ctx, 5, 0) != fe_type_bitint(&unit.ctx, 6, 0));
	fe_test_close(&unit);
}

/* Checks the types of wb constants. */
static void
test_bitint_constants(void)
{
	/* The examples of [C23] 6.4.4.2 paragraph 8. */
	check_errors("_Static_assert(_Generic(3wb, _BitInt(3): 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);
	check_errors("_Static_assert(_Generic(-3wb, _BitInt(3): 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);
	check_errors("_Static_assert(_Generic(-0x3wb, _BitInt(3): 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);
	check_errors("_Static_assert(_Generic(3uwb, unsigned _BitInt(2): 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);
	check_errors("_Static_assert(_Generic(-3uwb, unsigned _BitInt(2): 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);
	check_errors("_Static_assert(-3wb == -3, \"\");\n", FE_STD_C23, 0);
	check_errors("_Static_assert(-3uwb == 1, \"\");\n", FE_STD_C23, 0);

	/* The smallest width that holds the value and its sign bit, at least 2; unsigned at least 1. */
	check_errors("_Static_assert(_Generic(0wb, _BitInt(2): 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);
	check_errors("_Static_assert(_Generic(1wb, _BitInt(2): 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);
	check_errors("_Static_assert(_Generic(2wb, _BitInt(3): 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);
	check_errors("_Static_assert(_Generic(4wb, _BitInt(4): 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);
	check_errors("_Static_assert(_Generic(0uwb, unsigned _BitInt(1): 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);
	check_errors("_Static_assert(_Generic(1uwb, unsigned _BitInt(1): 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);
	check_errors("_Static_assert(_Generic(2uwb, unsigned _BitInt(2): 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);
	check_errors("_Static_assert(_Generic(0x7fffffffffffffffwb, _BitInt(64): 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);
	check_errors("_Static_assert(_Generic(0xffffffffffffffffuwb, unsigned _BitInt(64): 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);
	check_errors("_Static_assert(_Generic(0b101wb, _BitInt(4): 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);
	check_errors("_Static_assert(_Generic(017wb, _BitInt(5): 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);

	/* The spellings of the suffix: wb or WB, with u or U on either side. */
	check_errors("_Static_assert(_Generic(1WB, _BitInt(2): 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);
	check_errors("_Static_assert(_Generic(1Uwb, unsigned _BitInt(1): 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);
	check_errors("_Static_assert(_Generic(1uWB, unsigned _BitInt(1): 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);
	check_errors("_Static_assert(_Generic(1wbu, unsigned _BitInt(1): 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);
	check_errors("_Static_assert(_Generic(1WBU, unsigned _BitInt(1): 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);
	check_errors("_Static_assert(_Generic(1wbU, unsigned _BitInt(1): 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);

	/* A value that needs more than 64 bits with its sign has no type: an error. */
	check_errors("int x = 0x8000000000000000wb;\n", FE_STD_C23, 1);
	check_errors("int x = 18446744073709551615wb;\n", FE_STD_C23, 1);

	/* A suffix that is not written as the grammar says is an error. */
	check_errors("int x = 1wB;\n", FE_STD_C23, 1);
	check_errors("int x = 1Wb;\n", FE_STD_C23, 1);
	check_errors("int x = 1lwb;\n", FE_STD_C23, 1);
	check_errors("int x = 1wbl;\n", FE_STD_C23, 1);
	check_errors("int x = 1wbwb;\n", FE_STD_C23, 1);
	check_errors("int x = 1uwbu;\n", FE_STD_C23, 1);
	check_errors("int x = 1w;\n", FE_STD_C23, 1);

	/* Before C23 the suffix is not one. */
	check_errors("int x = 1wb;\n", FE_STD_C17, 1);
}

/* Checks constant folding of bit-precise values. */
static void
test_bitint_constant_folding(void)
{
	/* An unsigned sum wraps at N bits: 7 + 1 is 0 in 3 bits. */
	check_errors("_Static_assert((unsigned _BitInt(3))7 + (unsigned _BitInt(3))1 == 0, \"\");\n", FE_STD_C23, 0);
	check_errors("_Static_assert((unsigned _BitInt(3))7 + (unsigned _BitInt(3))1 == 8, \"\");\n", FE_STD_C23, 1);

	/* The array length is the wrapped value: 15 + 2 is 1 in 4 bits. */
	check_errors("int a[(unsigned _BitInt(4))15 + (unsigned _BitInt(4))2];\n_Static_assert(sizeof(a) == sizeof(int), \"\");\n", FE_STD_C23, 0);

	/* The other unsigned operations wrap at N too. */
	check_errors("_Static_assert((unsigned _BitInt(4))3 * (unsigned _BitInt(4))6 == 2, \"\");\n"
	    "_Static_assert((unsigned _BitInt(4))2 - (unsigned _BitInt(4))3 == 15, \"\");\n"
	    "_Static_assert(-(unsigned _BitInt(3))1 == 7, \"\");\n"
	    "_Static_assert(~(unsigned _BitInt(3))1 == 6, \"\");\n"
	    "_Static_assert((unsigned _BitInt(6))0x21 << 1 == 2, \"\");\n"
	    "_Static_assert((unsigned _BitInt(6))0x20 << 1 == 0, \"\");\n", FE_STD_C23, 0);

	/* A signed result outside the range of N is not a constant expression (6.6p4). */
	check_errors("static _BitInt(4) x = (_BitInt(4))7 + (_BitInt(4))1;\n", FE_STD_C23, 1);
	check_errors("_Static_assert((_BitInt(4))7 + (_BitInt(4))1 == -8, \"\");\n", FE_STD_C23, 1);
	check_errors("_Static_assert(-(_BitInt(4))-8 == 8, \"\");\n", FE_STD_C23, 1);

	/* A signed result inside the range is folded. */
	check_errors("_Static_assert((_BitInt(4))7 + (_BitInt(4))-8 == -1, \"\");\n"
	    "_Static_assert((_BitInt(4))-8 / (_BitInt(4))2 == -4, \"\");\n"
	    "_Static_assert(((_BitInt(4))-1 >> 1) == -1, \"\");\n", FE_STD_C23, 0);

	/* A shift count that is not below N is not a constant expression, though it is below the width of the container. */
	check_errors("_Static_assert((unsigned _BitInt(6))1 << 6 == 0, \"\");\n", FE_STD_C23, 1);

	/* A bit-precise value in a mixed expression takes the common type first: 7wb is _BitInt(4), 1 is int, the sum is int. */
	check_errors("_Static_assert(7wb + 1 == 8, \"\");\n", FE_STD_C23, 0);

	/* A bit-precise value compares in its own type. */
	check_errors("_Static_assert((unsigned _BitInt(4))15 > (unsigned _BitInt(4))14, \"\");\n"
	    "_Static_assert((_BitInt(4))-1 < (_BitInt(4))0, \"\");\n", FE_STD_C23, 0);
}

/* Checks constant conversions to bit-precise types. */
static void
test_bitint_conversions_const(void)
{
	/* A value outside the range is reduced modulo 2^N, and a signed result takes its sign from bit N - 1 (the same rule as the standard types). */
	check_errors("_Static_assert((_BitInt(4))15 == -1, \"\");\n"
	    "_Static_assert((unsigned _BitInt(4))-1 == 15, \"\");\n"
	    "_Static_assert((_BitInt(4))-9 == 7, \"\");\n"
	    "_Static_assert((_BitInt(4))8 == -8, \"\");\n"
	    "_Static_assert((unsigned _BitInt(5))33 == 1, \"\");\n"
	    "_Static_assert((unsigned _BitInt(1))3 == 1, \"\");\n", FE_STD_C23, 0);

	/* A conversion from one bit-precise type to another goes through the value. */
	check_errors("_Static_assert((unsigned _BitInt(7))(_BitInt(7))-1 == 127, \"\");\n"
	    "_Static_assert((_BitInt(10))(_BitInt(4))-3 == -3, \"\");\n"
	    "_Static_assert((int)(_BitInt(4))15 == -1, \"\");\n"
	    "_Static_assert((unsigned int)(_BitInt(4))15 == 4294967295u, \"\");\n", FE_STD_C23, 0);

	/* A floating constant that is the operand of the cast truncates toward zero; a value that does not fit N is an error. */
	check_errors("_Static_assert((unsigned _BitInt(5))31.9 == 31, \"\");\n", FE_STD_C23, 0);
	check_errors("_Static_assert((_BitInt(5))15.5 == 15, \"\");\n", FE_STD_C23, 0);
	check_errors("_Static_assert((unsigned _BitInt(5))32.0 == 0, \"\");\n", FE_STD_C23, 1);

	/* A conversion to bool tells whether the value is zero. */
	check_errors("_Static_assert((bool)(_BitInt(4))-8 == 1, \"\");\n", FE_STD_C23, 0);
	check_errors("_Static_assert(!(bool)(unsigned _BitInt(4))0, \"\");\n", FE_STD_C23, 0);
}

/* Checks bit-precise bit-fields. */
static void
test_bitint_bitfield(void)
{
	/* A bit-precise bit-field of a width up to N is accepted; its value has the bit-precise type (footnote 50). */
	check_errors("struct { unsigned _BitInt(7) a : 2; _BitInt(10) b : 10; } s;\n", FE_STD_C23, 0);
	check_errors("struct { unsigned _BitInt(7) a : 2; _BitInt(10) b : 10; } s;\n"
	    "_Static_assert(_Generic(s.a, unsigned _BitInt(7): 1, default: 2) == 1, \"\");\n"
	    "_Static_assert(_Generic(s.a + 0, int: 1, default: 2) == 1, \"\");\n"
	    "_Static_assert(_Generic(s.b, _BitInt(10): 1, default: 2) == 1, \"\");\n"
	    "_Static_assert(_Generic(s.b + s.b, _BitInt(10): 1, default: 2) == 1, \"\");\n", FE_STD_C23, 0);

	/* A width above N is an error, even when the container would hold it. */
	check_errors("struct { _BitInt(4) c : 5; } s;\n", FE_STD_C23, 1);
	check_errors("struct { unsigned _BitInt(9) c : 10; } s;\n", FE_STD_C23, 1);
	check_errors("struct { _BitInt(9) c : 9; } s;\n", FE_STD_C23, 0);

	/* The storage unit is the container: two 7-bit fields of an 8-bit container share a struct of two bytes. */
	check_errors("struct t { unsigned _BitInt(7) a : 3; unsigned _BitInt(7) b : 5; };\n"
	    "_Static_assert(sizeof(struct t) == 1, \"\");\n"
	    "struct u { unsigned _BitInt(7) a : 3; unsigned _BitInt(7) b : 6; };\n"
	    "_Static_assert(sizeof(struct u) == 2, \"\");\n", FE_STD_C23, 0);
}

/* Checks the specifier combinations of _BitInt. */
static void
test_bitint_generic_specifier(void)
{
	/* signed _BitInt(N) is _BitInt(N); unsigned gives the unsigned type. */
	check_type("signed _BitInt(5) v;\n", "v", "_BitInt(5)");
	check_type("_BitInt(5) v;\n", "v", "_BitInt(5)");
	check_type("unsigned _BitInt(5) v;\n", "v", "unsigned _BitInt(5)");
	check_type("_BitInt(5) signed v;\n", "v", "_BitInt(5)");
	check_type("_BitInt(5) unsigned v;\n", "v", "unsigned _BitInt(5)");
	check_type("const _BitInt(5) v = 0;\n", "v", "const _BitInt(5)");
	check_type("_BitInt(5) *v;\n", "v", "pointer to _BitInt(5)");
	check_type("typedef unsigned _BitInt(12) t;\nt v;\n", "v", "unsigned _BitInt(12)");

	/* The word stands with no other type word. */
	check_errors("long _BitInt(5) w;\n", FE_STD_C23, 1);
	check_errors("_BitInt(5) long w;\n", FE_STD_C23, 1);
	check_errors("short _BitInt(5) w;\n", FE_STD_C23, 1);
	check_errors("int _BitInt(5) w;\n", FE_STD_C23, 1);
	check_errors("_BitInt(5) int w;\n", FE_STD_C23, 1);
	check_errors("char _BitInt(5) w;\n", FE_STD_C23, 1);
	check_errors("_BitInt(5) char w;\n", FE_STD_C23, 1);
	check_errors("float _BitInt(5) w;\n", FE_STD_C23, 1);
	check_errors("double _BitInt(5) w;\n", FE_STD_C23, 1);
	check_errors("bool _BitInt(5) w;\n", FE_STD_C23, 1);
	check_errors("_BitInt(5) _BitInt(5) w;\n", FE_STD_C23, 1);
	check_errors("signed unsigned _BitInt(5) w;\n", FE_STD_C23, 1);
	check_errors("struct s { int a; } _BitInt(5) w;\n", FE_STD_C23, 1);
	check_errors("typedef int t;\nt _BitInt(5) w;\n", FE_STD_C23, 1);

	/* The parentheses and the width are required. */
	check_errors("_BitInt x;\n", FE_STD_C23, 1);
	check_errors("_BitInt() x;\n", FE_STD_C23, 1);
}

/* Checks an atomic bit-precise type. */
static void
test_bitint_atomic(void)
{
	/* _Atomic keeps the size and alignment of the container: 20 bits are held in 4 bytes. */
	check_errors("_Atomic _BitInt(20) a;\n"
	    "_Static_assert(sizeof(a) == 4 && _Alignof(_Atomic _BitInt(20)) == 4, \"\");\n"
	    "_Atomic(_BitInt(20)) b;\n"
	    "_Static_assert(sizeof(b) == 4 && _Alignof(_Atomic(_BitInt(20))) == 4, \"\");\n"
	    "_Atomic(unsigned _BitInt(3)) c;\n"
	    "_Static_assert(sizeof(c) == 1 && _Alignof(_Atomic(unsigned _BitInt(3))) == 1, \"\");\n", FE_STD_C23, 0);

	/* An atomic bit-field is refused as it is for the other types. */
	check_errors("struct { _Atomic _BitInt(8) f : 3; } s;\n", FE_STD_C23, 1);
}

/*
 * Checks which atomic operations take a bit-precise object that does not fill its bytes.
 *
 * The standard has its atomic operations for every integer type.  The GNU names are for the integers that fill their bytes.
 *
 * Values referenced: [C23] 6.2.5 (the bit-precise types are integer types), 7.17.7.5 (atomic_fetch and modify).
 */
static void
test_bitint_atomic_operations(void)
{
	static const char *const gnu_names[] = {
		"__atomic_fetch_add(&v, 1, 5)", "__atomic_fetch_sub(&v, 1, 5)", "__atomic_fetch_and(&v, 1, 5)", "__atomic_fetch_or(&v, 1, 5)",
		"__atomic_fetch_xor(&v, 1, 5)", "__atomic_fetch_nand(&v, 1, 5)", "__atomic_add_fetch(&v, 1, 5)", "__atomic_sub_fetch(&v, 1, 5)",
		"__atomic_and_fetch(&v, 1, 5)", "__atomic_or_fetch(&v, 1, 5)", "__atomic_xor_fetch(&v, 1, 5)", "__atomic_nand_fetch(&v, 1, 5)",
		"__sync_fetch_and_add(&v, 1)", "__sync_sub_and_fetch(&v, 1)", "__sync_fetch_and_nand(&v, 1)", "__sync_bool_compare_and_swap(&v, 1, 2)",
		"__sync_val_compare_and_swap(&v, 1, 2)", "__sync_lock_test_and_set(&v, 1)", "__sync_lock_release(&v)"
	};
	static const char *const accepted[] = {
		"__atomic_load_n(&v, 5)", "__atomic_store_n(&v, 1, 5)", "__atomic_exchange_n(&v, 1, 5)", "__sync_fetch_and_add_1(&v, 1)",
		"__sync_lock_release_1(&v)", "__zcc_atomic_fetch_add(&v, 1, 5)", "__zcc_atomic_fetch_xor(&v, 1, 5)"
	};
	char source[256];
	unsigned index;

	/* A GNU operation is refused on 7 bits, and accepted on the 8 and 32 bits that fill the bytes. */
	for (index = 0;
	     index < sizeof(gnu_names) / sizeof(gnu_names[0]);
	     index++) {
		snprintf(source, sizeof(source), "_BitInt(7) v;\nvoid f(void) { %s; }\n", gnu_names[index]);
		check_message(source, 0, 1, "is _BitInt(7), which does not fill its bytes");
		snprintf(source, sizeof(source), "unsigned _BitInt(40) v;\nvoid f(void) { %s; }\n", gnu_names[index]);
		check_message(source, 0, 1, "is unsigned _BitInt(40), which does not fill its bytes");
		snprintf(source, sizeof(source), "_BitInt(8) v;\nvoid f(void) { %s; }\n", gnu_names[index]);
		check_errors(source, FE_STD_C23, 0);
		snprintf(source, sizeof(source), "unsigned _BitInt(32) v;\nvoid f(void) { %s; }\n", gnu_names[index]);
		check_errors(source, FE_STD_C23, 0);
	}

	/* What does no arithmetic, a name with a size, which takes a standard integer, and the names of the header are accepted. */
	for (index = 0;
	     index < sizeof(accepted) / sizeof(accepted[0]);
	     index++) {
		snprintf(source, sizeof(source), "_BitInt(7) v;\nvoid f(void) { %s; }\n", accepted[index]);
		check_errors(source, FE_STD_C23, 0);
	}

	/* A bit-precise value given to an object of a standard type is converted, and an array or a structure is still refused by the header's names. */
	check_errors("int v;\nvoid f(_BitInt(7) x) { __atomic_fetch_add(&v, x, 5); __sync_fetch_and_add(&v, x); }\n", FE_STD_C23, 0);
	check_errors("_Atomic struct { long long a, b; } v;\nvoid f(void) { __zcc_atomic_fetch_add(&v, 1, 5); }\n", FE_STD_C23, 1);
}

/* Checks a bit-precise underlying type of an enumeration. */
static void
test_bitint_enum_rejected(void)
{
	/* The underlying type of an enumeration is not a bit-precise type (6.7.3.3p5). */
	check_errors("enum E : _BitInt(8) { A };\n", FE_STD_C23, 1);
	check_errors("enum F : unsigned _BitInt(8) { B };\n", FE_STD_C23, 1);

	/* A standard type is accepted there, so the error is about the bit-precise type. */
	check_errors("enum G : unsigned char { C };\n", FE_STD_C23, 0);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_bitint_layout();
	test_bitint_range_errors();
	test_bitint_distinct_types();
	test_bitint_no_promotion();
	test_bitint_rank();
	test_bitint_constants();
	test_bitint_constant_folding();
	test_bitint_conversions_const();
	test_bitint_bitfield();
	test_bitint_generic_specifier();
	test_bitint_atomic();
	test_bitint_atomic_operations();
	test_bitint_enum_rejected();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_bitint");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
