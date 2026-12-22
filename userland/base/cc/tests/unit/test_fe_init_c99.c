/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the C99 initializers: designations (C99 6.7.8) and
 * compound literals (6.5.2.5), checked against the examples of those
 * sections by the initializer items and by running the unit in the IR
 * interpreter.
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

/* The types and the structure the tests of a sub-aggregate without braces share. */
#define SUB_TYPES "struct D2 { double a, b; };\nstruct W { struct D2 x; int y; };\nstruct W2 { struct W w; int z; };\nstruct D2 g = { 1.25, 2.5 };\n"

/*
 * One expected store of a static object's image: width bytes of value,
 * least significant byte first, at offset.  A width of 0 ends a list.
 */
struct store {
	size_t offset;
	unsigned width;
	uint64_t value;
};

/*
 * One static object's expected image: the source, the object, its size and
 * the stores that are not zero.
 */
struct image_case {
	const char *source;
	const char *name;
	size_t size;
	struct store stores[12];
};

static int open_target(struct fe_test_unit *unit, const char *target, const char *source, unsigned flags, enum fe_standard standard);
static int open_standard(struct fe_test_unit *unit, const char *source, unsigned flags, enum fe_standard standard);
static unsigned long count_errors_with(const char *source, enum fe_standard standard, unsigned flags, unsigned long *warnings, const char *text, int *found);
static unsigned long count_errors(const char *source, enum fe_standard standard);
static int run_program(const char *source, int *exit_status);
static const struct ir_symbol *find_symbol(const struct fe_test_unit *unit, const char *name);
static void check_images(const struct image_case *cases, size_t count);
static const struct fe_init *local_init(const struct fe_test_unit *unit, const char *function, unsigned item);
static void check_value(const char *source, int expected);
static void check_item_count(const char *source, unsigned expected);
static void test_unbraced_sub_aggregate(void);

/*
 * Opens source for a translation for target under standard: 0, or -1.
 *
 * The test library opens every unit as C90, so the lexer is made again after
 * the standard is set.
 */
static int
open_target(
	struct fe_test_unit *unit,
	const char *target,
	const char *source,
	unsigned flags,
	enum fe_standard standard)
{
	int status;

	/* Opens the unit with the flags. */
	status = fe_test_open(unit, target, source, flags);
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

/* Opens source for a translation for x86_64 under standard: 0, or -1. */
static int
open_standard(
	struct fe_test_unit *unit,
	const char *source,
	unsigned flags,
	enum fe_standard standard)
{
	int status;

	status = open_target(unit, "x86_64", source, flags, standard);

	/* Succeeded or failed as the opening did. */
	return status;
}

/*
 * Reads source under standard with the checks on and no code generation and
 * counts the errors; the text, when not NULL, is searched in the diagnostics.
 */
static unsigned long
count_errors_with(
	const char *source,
	enum fe_standard standard,
	unsigned flags,
	unsigned long *warnings,
	const char *text,
	int *found)
{
	struct fe_test_unit unit;
	unsigned long errors;
	int status;

	errors = 0;
	if (warnings != NULL)
		*warnings = 0;

	if (found != NULL)
		*found = 0;

	/* Reads the whole unit. */
	status = open_standard(&unit, source, flags, standard);
	if (status != 0)
		return 0;

	fe_test_parse(&unit);
	errors = fe_test_error_count(&unit);
	if (warnings != NULL)
		*warnings = unit.diag.warning_count;

	if (text != NULL && found != NULL)
		*found = fe_test_diag_contains(&unit, text);

	fe_test_close(&unit);

	/* Succeeded: the number of errors. */
	return errors;
}

/* Reads source under standard and counts the errors. */
static unsigned long
count_errors(
	const char *source,
	enum fe_standard standard)
{
	unsigned long errors;

	errors = count_errors_with(source, standard, 0, NULL, NULL, NULL);

	/* Succeeded: the number of errors. */
	return errors;
}

/*
 * Compiles source as C99 and runs main in the interpreter: 0, or -1 when the
 * program does not translate or does not exit.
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

	/* Translates the unit. */
	status = open_standard(&unit, source, 0, FE_STD_C99);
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

/* Runs source as C99 and checks that main exits with expected. */
static void
check_value(
	const char *source,
	int expected)
{
	unsigned long before;
	int exit_status;
	int status;

	before = check_failures;
	status = run_program(source, &exit_status);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, expected);
	if (check_failures != before)
		printf("  in the source: %s\n", source);
}

/* Checks that the automatic object of the first declaration of f in source has an initializer of expected stores. */
static void
check_item_count(
	const char *source,
	unsigned expected)
{
	struct fe_test_unit unit;
	const struct fe_init *init;
	unsigned long before;
	int status;

	before = check_failures;
	status = open_standard(&unit, source, FE_TEST_NO_CODEGEN, FE_STD_C99);
	if (status != 0)
		return;

	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);
	init = local_init(&unit, "f", 0);
	CHECK(init != NULL);
	if (init != NULL)
		CHECK_U64(init->item_count, expected);

	if (check_failures != before)
		printf("  in the source: %s\n", source);

	fe_test_close(&unit);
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

/*
 * Returns the initializer of the first declarator of the item'th statement
 * of the body of function, or NULL.
 */
static const struct fe_init *
local_init(
	const struct fe_test_unit *unit,
	const char *function,
	unsigned item)
{
	const struct fe_stmt *body;

	body = fe_test_function_body((struct fe_test_unit *)(void *)unit, function);
	if (body == NULL || item >= body->item_count)
		return NULL;

	if (body->items[item]->kind != FE_S_DECL || body->items[item]->decl_count == 0)
		return NULL;

	/* Succeeded: the initializer. */
	return body->items[item]->decls[0].init;
}

/*
 * Checks the images of static objects, each in a unit of its own: the bytes
 * are zero except the stores of the case, and an image with no bytes is all
 * zero.
 */
static void
check_images(
	const struct image_case *cases,
	size_t count)
{
	struct fe_test_unit unit;
	const struct ir_symbol *symbol;
	unsigned char expected[128];
	unsigned long before;
	size_t index;
	size_t at;
	unsigned shift;
	int status;

	/* Each case is a unit of its own. */
	for (index = 0; index < count; index++) {
		before = check_failures;
		status = open_standard(&unit, cases[index].source, 0, FE_STD_C99);
		if (status != 0)
			continue;

		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);

		/* The bytes the standard's rules give, by hand: the stores over zeros. */
		CHECK(cases[index].size <= sizeof(expected));
		memset(expected, 0, sizeof(expected));
		for (at = 0; cases[index].stores[at].width != 0; at++) {
			for (shift = 0; shift < cases[index].stores[at].width; shift++)
				expected[cases[index].stores[at].offset + shift] = (unsigned char)(cases[index].stores[at].value >> (8 * shift));
		}

		symbol = find_symbol(&unit, cases[index].name);
		CHECK(symbol != NULL);
		if (symbol != NULL) {
			CHECK_U64(symbol->size, cases[index].size);
			CHECK(symbol->data != NULL);
			if (symbol->data != NULL && symbol->data->bytes.length != 0) {
				CHECK_U64(symbol->data->bytes.length, cases[index].size);
				if (symbol->data->bytes.length == cases[index].size)
					CHECK_MEM(symbol->data->bytes.data, expected, cases[index].size);
			} else if (symbol->data != NULL) {
				/* An image with no bytes is zeros: the case must have none that is not. */
				CHECK_U64(cases[index].stores[0].width, 0);
			}
		}

		if (check_failures != before)
			printf("  in the source: %s\n", cases[index].source);

		fe_test_close(&unit);
	}
}

/*
 * Checks the reading of designations.
 *
 * Values referenced: [C99] 6.7.8 (designation: a designator list and '=';
 * an index is an integer constant expression, not negative; a member is an
 * identifier), 6.4.2.1.
 */
static void
test_designation_parse(void)
{
	char deep[512];
	size_t at;
	unsigned step;
	unsigned long errors;
	int found;

	/* An index, a member, a chain of members and elements, and an index then a member are read. */
	CHECK_U64(count_errors("int a[3] = { [2] = 1 };\n", FE_STD_C99), 0);
	CHECK_U64(count_errors("struct { int a; } s = { .a = 1 };\n", FE_STD_C99), 0);
	CHECK_U64(count_errors("struct { struct { int b[4]; } a; } s = { .a.b[3] = 1 };\n", FE_STD_C99), 0);
	CHECK_U64(count_errors("struct { int x; } t[2] = { [1].x = 2 };\n", FE_STD_C99), 0);
	CHECK_U64(count_errors("int a[3] = { [1 + 1] = 1, };\n", FE_STD_C17), 0);

	/* Without '=' (the older GNU form) the designation is an error. */
	errors = count_errors_with("int a[3] = { [1] };\n", FE_STD_C99, 0, NULL, "expected", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);
	CHECK_U64(count_errors("struct { int x; } s = { .x 1 };\n", FE_STD_C99), 1);

	/* A '.' with no name after it is an error. */
	CHECK_U64(count_errors("struct { int a; } s = { . = 1 };\n", FE_STD_C99), 1);

	/* A negative index and an index that is not constant are errors. */
	errors = count_errors_with("int a[3] = { [-1] = 0 };\n", FE_STD_C99, 0, NULL, "negative", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);
	errors = count_errors_with("int n;\nint a[3] = { [n] = 0 };\n", FE_STD_C99, 0, NULL, "integer constant expression", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);

	/* Each size of signed integer is negative by its own sign bit: -128, -32768, -2^31 and -2^63 have no other bit set. */
	errors = count_errors_with("int a[3] = { [(signed char)-128] = 0 };\n", FE_STD_C99, 0, NULL, "negative", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);
	errors = count_errors_with("int a[3] = { [(short)-32768] = 0 };\n", FE_STD_C99, 0, NULL, "negative", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);
	errors = count_errors_with("int a[3] = { [-2147483647 - 1] = 0 };\n", FE_STD_C99, 0, NULL, "negative", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);
	errors = count_errors_with("int a[3] = { [-9223372036854775807L - 1] = 0 };\n", FE_STD_C99, 0, NULL, "negative", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);

	/* An unsigned index, and a signed one with the sign bit of a smaller size set, is large and not negative: it is beyond the bounds. */
	errors = count_errors_with("int a[3] = { [4294967295U] = 0 };\n", FE_STD_C99, 0, NULL, "exceeds", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);
	errors = count_errors_with("int a[3] = { [2147483648] = 0 };\n", FE_STD_C99, 0, NULL, "exceeds", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);

	/* A designator list that stops before its closing bracket. */
	CHECK_U64(count_errors("int a[3] = { [1 = 0 };\n", FE_STD_C99), 1);

	/* A designator list of 32 steps is read; one of 33 is too deep. */
	at = 0;
	at += (size_t)sprintf(deep + at, "int a[1] = { ");
	for (step = 0; step < 32; step++)
		at += (size_t)sprintf(deep + at, "[0]");

	at += (size_t)sprintf(deep + at, " = 1 };\n");
	errors = count_errors_with(deep, FE_STD_C99, 0, NULL, "designator too deep", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 0);
	at = 0;
	at += (size_t)sprintf(deep + at, "int a[1] = { ");
	for (step = 0; step < 33; step++)
		at += (size_t)sprintf(deep + at, "[0]");

	at += (size_t)sprintf(deep + at, " = 1 };\n");
	errors = count_errors_with(deep, FE_STD_C99, 0, NULL, "designator too deep", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);

	/* C90 has no designations. */
	errors = count_errors_with("int a[1] = { [0] = 1 };\n", FE_STD_C89, 0, NULL, "require C99", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);
}

/*
 * Checks designated array elements.
 *
 * Values referenced: [C99] 6.7.8p17 (the next initializer is for the element
 * after the designated one), example 9 of 6.7.8; the layout of int (4 bytes)
 * and of a pointer (8 bytes) on x86_64.
 */
static void
test_designated_array(void)
{
	static const struct image_case cases[] = {
		{ "int a[5] = { [4] = 9, [1] = 3 };\n", "a", 20, { { 4, 4, 3 }, { 16, 4, 9 } } },
		{ "int b[4] = { [1] = 1, 2 };\n", "b", 16, { { 4, 4, 1 }, { 8, 4, 2 } } },
		{ "int c[3][2] = { [1][1] = 5 };\n", "c", 24, { { 12, 4, 5 } } },
		{ "char d[4] = { [2] = 'x' };\n", "d", 4, { { 2, 1, 0x78 } } }
	};
	struct fe_test_unit unit;
	const struct ir_symbol *symbol;
	const struct ir_symbol *pointee;
	const struct ir_data_reloc *reloc;
	int status;

	check_images(cases, ZC_COUNTOF(cases));

	/* Example 9: the strings are at the elements the enumerators name, whatever the order they are written in. */
	status = open_standard(&unit, "enum { member_one, member_two };\nconst char *nm[] = { [member_two] = \"member two\", [member_one] = \"member one\", };\n", 0, FE_STD_C99);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		symbol = find_symbol(&unit, "nm");
		CHECK(symbol != NULL);
		if (symbol != NULL) {
			CHECK_U64(symbol->size, 16);
			CHECK(symbol->data != NULL);
			if (symbol->data != NULL && symbol->data->relocs.count == 2) {
				reloc = zc_vec_at(&symbol->data->relocs, 0);
				CHECK_U64(reloc->offset, 0);
				pointee = ir_symbol_at(&unit.module, reloc->symbol);
				CHECK_U64(pointee->data->bytes.length, 11);
				CHECK_MEM(pointee->data->bytes.data, "member one", 11);
				reloc = zc_vec_at(&symbol->data->relocs, 1);
				CHECK_U64(reloc->offset, 8);
				pointee = ir_symbol_at(&unit.module, reloc->symbol);
				CHECK_U64(pointee->data->bytes.length, 11);
				CHECK_MEM(pointee->data->bytes.data, "member two", 11);
			} else {
				CHECK(symbol->data == NULL || symbol->data->relocs.count == 2);
			}
		}

		fe_test_close(&unit);
	}
}

/*
 * Checks designated members of a structure.
 *
 * Values referenced: [C99] 6.7.8p17, example 10 of 6.7.8; int is 4 bytes.
 */
static void
test_designated_struct(void)
{
	static const struct image_case cases[] = {
		{ "struct { int quot, rem; } answer = { .quot = 2, .rem = -1 };\n", "answer", 8, { { 0, 4, 2 }, { 4, 4, 0xffffffffUL } } },
		{ "struct { int x, y, z; } s = { .y = 5, 6 };\n", "s", 12, { { 4, 4, 5 }, { 8, 4, 6 } } },
		{ "struct { char c; int i; short h; } t = { .h = 7, .c = 1 };\n", "t", 12, { { 0, 1, 1 }, { 8, 2, 7 } } },
		{ "struct { int a:3; int b:5; } u = { .b = 9 };\n", "u", 4, { { 0, 4, 9 << 3 } } },
		{ "struct { int a:3; int b:5; int c; } v = { .a = 1, .c = 9, .b = 2, .a = 4 };\n", "v", 8, { { 0, 4, 4 | (2 << 3) }, { 4, 4, 9 } } }
	};

	check_images(cases, ZC_COUNTOF(cases));
}

/*
 * Checks nested designations and the continuation of the list after one.
 *
 * Values referenced: [C99] 6.7.8p17 (the initializers after a designation
 * continue from the next subobject), p20, example 11 of 6.7.8.
 */
static void
test_designated_nested(void)
{
	static const struct image_case cases[] = {
		{ "struct { int a[3], b; } w[] = { [0].a = {1}, [1].a[0] = 2 };\n", "w", 32, { { 0, 4, 1 }, { 16, 4, 2 } } },
		{ "struct { int a[3], b; } v = { .a[1] = 1, 2, 3 };\n", "v", 16, { { 4, 4, 1 }, { 8, 4, 2 }, { 12, 4, 3 } } },
		{ "struct { struct { int p, q; } in; int r; } n = { .in.q = 4, 5 };\n", "n", 12, { { 4, 4, 4 }, { 8, 4, 5 } } },
		{ "struct { int a[2]; int b[2]; } m = { .b[1] = 7, .a = { 1, 2 } };\n", "m", 16, { { 0, 4, 1 }, { 4, 4, 2 }, { 12, 4, 7 } } },
		{ "int g[2][3] = { [1] = { [2] = 6 }, [0][1] = 4 };\n", "g", 24, { { 4, 4, 4 }, { 20, 4, 6 } } }
	};

	check_images(cases, ZC_COUNTOF(cases));
}

/*
 * Checks that a later initializer replaces an earlier one for the same object.
 *
 * Values referenced: [C99] 6.7.8p19 (each initializer overrides any
 * previously listed for the same subobject), p23 (the order of evaluation is
 * unspecified).
 */
static void
test_designated_override(void)
{
	static const struct image_case cases[] = {
		{ "int a[3] = { [0] = 1, [0] = 2 };\n", "a", 12, { { 0, 4, 2 } } },
		{ "struct { int x, y; } s = { .y = 1, .x = 2, 3 };\n", "s", 8, { { 0, 4, 2 }, { 4, 4, 3 } } },
		{ "struct P { int a, b; } t[1] = { [0] = { 1, 2 }, [0].b = 5 };\n", "t", 8, { { 0, 4, 1 }, { 4, 4, 5 } } },
		{ "struct P { int a, b; } t[1] = { [0].b = 5, [0] = { 1 } };\n", "t", 8, { { 0, 4, 1 } } },
		{ "int h[3] = { [0] = 1, [1] = 2, [0] = 3, 4 };\n", "h", 12, { { 0, 4, 3 }, { 4, 4, 4 } } },
		{ "struct { char s[4]; int n; } r = { .s = \"ab\", .n = 1, .s = \"c\" };\n", "r", 8, { { 0, 1, 0x63 }, { 4, 4, 1 } } },
		{ "struct { char s[4]; int n; } q = { .s[1] = 'z', .s = \"ab\" };\n", "q", 8, { { 0, 1, 0x61 }, { 1, 1, 0x62 } } },
		{ "int h2[3] = { [0] = 1, [1] = 2, [2] = 3, [0] = 9 };\n", "h2", 12, { { 0, 4, 9 }, { 4, 4, 2 }, { 8, 4, 3 } } },
		{ "int h3[3] = { [0] = 1, [1] = 2, [1] = 3 };\n", "h3", 12, { { 0, 4, 1 }, { 4, 4, 3 } } },
		{ "struct { char a[4]; char b[4]; } m = { .a = \"x\", .b = \"y\", .a = \"z\" };\n", "m", 8, { { 0, 1, 0x7a }, { 4, 1, 0x79 } } },
		{ "struct { char a[2]; char b[2]; } n = { .a = \"x\", .b = \"y\", .b = \"z\" };\n", "n", 4, { { 0, 1, 0x78 }, { 2, 1, 0x7a } } }
	};

	check_images(cases, ZC_COUNTOF(cases));

	/* In an automatic object the stores of what was named again are gone: one store is left for it, whatever its size. */
	check_item_count("void f(void) { int a[3] = { [0] = 1, [0] = 2 }; }\n", 1);
	check_item_count("void f(void) { char d[4] = { [2] = 'x', [2] = 'y' }; }\n", 1);
	check_item_count("void f(void) { struct P { int a, b; } t[1] = { [0] = { 1, 2 }, [0].b = 5 }; }\n", 2);
}

/*
 * Checks designations of the members next to a bit-field, which lie in the
 * bit-field's unit: naming them keeps the bit-field's value, on a target
 * that fills a unit from its low bit and on one that fills it from its high
 * bit.
 *
 * Values referenced: [C99] 6.7.8p19 (an initializer overrides only the
 * earlier initializer of the same subobject); the layouts by the x86_64
 * psABI (bit-fields from the low bit, little-endian) and the 64-bit ELF
 * ABI of Power (bit-fields from the high bit, big-endian), with unsigned
 * int 4, short 2 and char 1.
 */
static void
test_designated_bitfield_neighbour(void)
{
	static const struct {
		const char *target;
		const char *source;
		unsigned char bytes[4];
	} cases[] = {
		{ "x86_64", "struct { unsigned a:4, b:4; char c; short s; } v = { .a = 1, .b = 2, .c = 3, .s = 4 };\n", { 0x21, 3, 4, 0 } },
		{ "ppc64", "struct { unsigned a:4, b:4; char c; short s; } v = { .a = 1, .b = 2, .c = 3, .s = 4 };\n", { 0x12, 3, 0, 4 } },
		{ "x86_64", "struct { char c; unsigned x:3; char d; } v = { .c = 1, .x = 7, .d = 2 };\n", { 1, 7, 2, 0 } },
		{ "ppc64", "struct { char c; unsigned x:3; char d; } v = { .c = 1, .x = 7, .d = 2 };\n", { 1, 0xe0, 2, 0 } },
		{ "x86_64", "struct { unsigned len:12; unsigned char type; } v = { .len = 100, .type = 3 };\n", { 0x64, 0, 3, 0 } },
		{ "ppc64", "struct { unsigned len:12; unsigned char type; } v = { .len = 100, .type = 3 };\n", { 0x06, 0x40, 3, 0 } }
	};
	struct fe_test_unit unit;
	const struct ir_symbol *symbol;
	unsigned long before;
	size_t index;
	int status;

	/* The image of each static object has every member's value. */
	for (index = 0; index < ZC_COUNTOF(cases); index++) {
		before = check_failures;
		status = open_target(&unit, cases[index].target, cases[index].source, 0, FE_STD_C99);
		if (status != 0)
			continue;

		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		symbol = find_symbol(&unit, "v");
		CHECK(symbol != NULL);
		if (symbol != NULL) {
			CHECK_U64(symbol->size, 4);
			CHECK(symbol->data != NULL);
			if (symbol->data != NULL) {
				CHECK_U64(symbol->data->bytes.length, 4);
				if (symbol->data->bytes.length == 4)
					CHECK_MEM(symbol->data->bytes.data, cases[index].bytes, 4);
			}
		}

		if (check_failures != before)
			printf("  in the source for %s: %s\n", cases[index].target, cases[index].source);

		fe_test_close(&unit);
	}

	/* An automatic object keeps a store for each member, and holds the values when it runs. */
	check_item_count("void f(void) { struct { unsigned a:4, b:4; char c; short s; } v = { .a = 1, .b = 2, .c = 3, .s = 4 }; }\n", 4);
	check_item_count("void f(void) { struct { char c; unsigned x:3; char d; } v = { .c = 1, .x = 7, .d = 2 }; }\n", 3);
	check_value("int main(void) { struct { unsigned a:4, b:4; char c; short s; } v = { .a = 1, .b = 2, .c = 3, .s = 4 }; return v.a * 64 + v.b * 16 + v.c * 4 + v.s; }\n", 112);
	check_value("int main(void) { struct { char c; unsigned x:3; char d; } v = { .c = 1, .x = 7, .d = 2 }; return v.c * 100 + v.x * 10 + v.d; }\n", 172);
	check_value("int main(void) { struct { unsigned len:12; unsigned char type; } v = { .len = 100, .type = 3 }; return v.len + v.type; }\n", 103);
}

/*
 * Checks arrays of unknown length that designators lengthen.
 *
 * Values referenced: [C99] 6.7.8p22 (the size is the largest index plus
 * one), example 12 of 6.7.8.
 */
static void
test_designated_unknown_size(void)
{
	static const struct image_case cases[] = {
		{ "enum { MAX = 10 };\nint a[] = { 1, 3, 5, 7, 9, [MAX-5] = 8, 6, 4, 2, 0 };\n", "a", 40,
			{ { 0, 4, 1 }, { 4, 4, 3 }, { 8, 4, 5 }, { 12, 4, 7 }, { 16, 4, 9 }, { 20, 4, 8 }, { 24, 4, 6 }, { 28, 4, 4 }, { 32, 4, 2 } } },
		{ "enum { MAX = 8 };\nint a[MAX] = { 1, 3, 5, 7, 9, [MAX-5] = 8, 6, 4, 2, 0 };\n", "a", 32,
			{ { 0, 4, 1 }, { 4, 4, 3 }, { 8, 4, 5 }, { 12, 4, 8 }, { 16, 4, 6 }, { 20, 4, 4 }, { 24, 4, 2 } } },
		{ "int b[] = { [9] = 1 };\n", "b", 40, { { 36, 4, 1 } } },
		{ "int c[] = { [2] = 1, [0] = 2 };\n", "c", 12, { { 0, 4, 2 }, { 8, 4, 1 } } }
	};

	check_images(cases, ZC_COUNTOF(cases));
}

/*
 * Checks designated members of unions.
 *
 * Values referenced: [C99] 6.7.8 example 13 (a union member chosen by a
 * designator), p19 (a later initializer for the union replaces the earlier);
 * IEEE 754 binary64 of 2.5 is 0x4004000000000000.
 */
static void
test_designated_union(void)
{
	static const struct image_case cases[] = {
		{ "union { int i; double d; } u = { .d = 2.5 };\n", "u", 8, { { 0, 8, ((uint64_t)0x40040000UL << 32) } } },
		{ "union { int i; double d; } v = { .d = 2.5, .i = 1 };\n", "v", 8, { { 0, 4, 1 } } },
		{ "union { int i; double d; } w[2] = { [1].d = 2.5, [1].i = 7 };\n", "w", 16, { { 8, 4, 7 } } },
		{ "struct { int k; union { char c; int i; } u; } s = { .u.c = 3, .u.i = 5 };\n", "s", 8, { { 4, 4, 5 } } },
		{ "union { double d; int a:3; } b = { .d = 2.5, .a = 1 };\n", "b", 8, { { 0, 4, 1 } } }
	};
	struct fe_test_unit unit;
	const struct fe_init *init;
	int status;

	/* The union's member chosen again leaves one store, of the last member, also when that member is a bit-field. */
	check_images(cases, ZC_COUNTOF(cases));

	/* The union is the last member of its structure, so an initializer after the designated one has no member left. */
	CHECK_U64(count_errors("struct { int k; union { char c; int i; } u; } s = { .u.c = 3, .u.i = 5, 9 };\n", FE_STD_C99), 1);

	/* In an automatic object only the store of the last member is left. */
	status = open_standard(&unit, "void f(void) { union { int i; double d; } v = { .d = 2.5, .i = 1 }; }\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		init = local_init(&unit, "f", 0);
		CHECK(init != NULL);
		if (init != NULL) {
			CHECK_U64(init->item_count, 1);
			if (init->item_count == 1) {
				CHECK_U64(init->items[0].offset, 0);
				CHECK_U64(init->items[0].type->kind, FE_TY_INT);
			}
		}

		fe_test_close(&unit);
	}

	/* The union runs as one member: the low four bytes are 1 and the rest 0. */
	check_value("int main(void) { union { int i; double d; } u = { .d = 2.5, .i = 1 }; unsigned char *b = (unsigned char *)&u; return u.i * 10 + b[4] + b[7]; }\n", 10);
	check_value("int main(void) { union { int i; double d; } u = { .d = 2.5 }; unsigned char *b = (unsigned char *)&u; return b[6] == 4 && b[7] == 0x40; }\n", 1);
}

/*
 * Checks designations that go into a member of a union the initializer has
 * written already.
 *
 * Values referenced: [C17] 6.7.9p17 and p19 (each initializer overrides only
 * the earlier initializer of the same subobject; the subobjects not
 * initialized explicitly are zero), 6.7.2.1p13 (the members of an unnamed
 * structure or union are members of the containing one), 6.7.2.1p16 (a union
 * holds at most one member); the offsets by the x86_64 alignments (int 4,
 * long 8, short 2) and float 1.0 as 0x3f800000.
 */
static void
test_designated_union_member_again(void)
{
	static const struct image_case cases[] = {
		/* The same member of an unnamed union named twice, through its unnamed structure: both stay. */
		{ "struct { char k; union { struct { int x; int y; }; long p[2]; }; int last; } n = { .k = 'k', .x = 10, .y = 20, .last = 30 };\n", "n", 32, { { 0, 1, 'k' }, { 8, 4, 10 }, { 12, 4, 20 }, { 24, 4, 30 } } },
		/* The same with named members. */
		{ "struct { char k; union { struct { int x; int y; } s; long p[2]; } u; int last; } m = { .k = 'k', .u.s.x = 10, .u.s.y = 20, .last = 30 };\n", "m", 32, { { 0, 1, 'k' }, { 8, 4, 10 }, { 12, 4, 20 }, { 24, 4, 30 } } },
		/* A union inside an element of an array of structures, with another member of the element between. */
		{ "struct e { int t; union { struct { short a, b; } s; int w; } u; } arr[2] = { [1].u.s.a = 1, [1].t = 5, [1].u.s.b = 2 };\n", "arr", 16, { { 8, 4, 5 }, { 12, 2, 1 }, { 14, 2, 2 } } },
		/* Another member and back: the switch drops the first member's stores, the way back the second's. */
		{ "union { struct { short a, b; } s; int w; } v = { .s.a = 1, .w = 0x70007, .s.b = 2 };\n", "v", 4, { { 2, 2, 2 } } },
		{ "union { struct { short a, b; } s; int w; } v = { .s.a = 1, .w = 0x70007 };\n", "v", 4, { { 0, 4, 0x70007 } } },
		/* A union at the same offset inside the member of another union: the outer union keeps its member and the other subobject. */
		{ "union { struct { union { int a; float f; } u2; int z; } m; long q; } x = { .m.z = 5, .m.u2.f = 1.0f, .m.u2.a = 3 };\n", "x", 8, { { 0, 4, 3 }, { 4, 4, 5 } } },
		/* The inner union switched under an outer member chosen again keeps the outer one's other subobject. */
		{ "union { struct { union { int a; float f; } u2; int z; } m; long q; } y = { .m.u2.f = 1.0f, .m.z = 5, .m.u2.f = 2.0f };\n", "y", 8, { { 0, 4, 0x40000000 }, { 4, 4, 5 } } }
	};

	check_images(cases, ZC_COUNTOF(cases));

	/* In automatic objects: 10 + 20 + 30; a = 0 after the switch and back with b = 2; t = 2, a = 1, b = 2 and the element 0 zero. */
	check_value("int main(void) { struct { char k; union { struct { int x; int y; }; long p[2]; }; int last; } n = { .k = 'k', .x = 10, .y = 20, .last = 30 }; return n.x + n.y + n.last; }\n", 60);
	check_value("int main(void) { union { struct { short a, b; } s; int w; } v = { .s.a = 1, .w = 0x70007, .s.b = 2 }; return v.s.a * 10 + v.s.b; }\n", 2);
	check_value("int main(void) { struct e { int t; union { struct { short a, b; } s; int w; } u; } arr[2] = { [1].u.s.a = 1, [1].t = 2, [1].u.s.b = 2 }; return arr[1].t * 100 + arr[1].u.s.a * 10 + arr[1].u.s.b + arr[0].t; }\n", 212);
}

/*
 * Checks designators that name members of unnamed structures and unions.
 *
 * Values referenced: [C11] 6.7.2.1p13 (the members of an unnamed union are
 * members of the containing structure), 6.7.9p7; an unnamed member is an
 * extension in C99; float 1.0 is 0x3f800000.
 */
static void
test_designated_anonymous_member(void)
{
	static const struct image_case cases[] = {
		{ "struct { int k; union { int a; float f; }; } s = { .f = 1.0f, .k = 3 };\n", "s", 8, { { 0, 4, 3 }, { 4, 4, 0x3f800000 } } },
		{ "struct { int k; struct { short p, q; }; int z; } t = { .q = 2, 9 };\n", "t", 12, { { 6, 2, 2 }, { 8, 4, 9 } } },
		{ "struct { union { int a; float f; }; int k; } u = { .f = 1.0f, .k = 5 };\n", "u", 8, { { 0, 4, 0x3f800000 }, { 4, 4, 5 } } }
	};
	unsigned long errors;
	unsigned long warnings;

	check_images(cases, ZC_COUNTOF(cases));

	/* With -pedantic the unnamed member is reported once, as the extension it is in C99. */
	errors = count_errors_with(cases[0].source, FE_STD_C99, FE_TEST_PEDANTIC, &warnings, NULL, NULL);
	CHECK_U64(errors, 0);
	CHECK_U64(warnings, 1);
}

/*
 * Checks the errors of designators.
 *
 * Values referenced: [C99] 6.7.8p6 (the current object has a member or an
 * element of that name or index), p7, p17.
 */
static void
test_designator_errors(void)
{
	unsigned long errors;
	int found;

	/* An index beyond a known length. */
	errors = count_errors_with("int a[2] = { [2] = 1 };\n", FE_STD_C99, 0, NULL, "exceeds array bounds", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);

	/* A name that is no member. */
	errors = count_errors_with("struct { int x; } s = { .y = 1 };\n", FE_STD_C99, 0, NULL, "no member named 'y'", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);

	/* A designator for a scalar. */
	errors = count_errors_with("int i = { .x = 1 };\n", FE_STD_C99, 0, NULL, "scalar object", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);
	CHECK_U64(count_errors("int a[2] = { [0].x = 1 };\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("int a[2] = { [0][1] = 1 };\n", FE_STD_C99), 1);

	/* A member designator for an array and an index designator for a structure. */
	CHECK_U64(count_errors("int a[2] = { .x = 1 };\n", FE_STD_C99), 1);
	CHECK_U64(count_errors("struct { int x; } s = { [0] = 1 };\n", FE_STD_C99), 1);

	/* The members of a named structure member are not members of the structure. */
	errors = count_errors_with("struct { struct { int p; } in; } s = { .p = 1 };\n", FE_STD_C99, 0, NULL, "no member named 'p'", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);

	/* A static initializer must still be constant. */
	CHECK_U64(count_errors("int n;\nstruct { int x; } s = { .x = n };\n", FE_STD_C99), 1);
}

/*
 * Checks compound literals inside functions.
 *
 * Values referenced: [C99] 6.5.2.5p5 (automatic storage in a block), example
 * 3 (f((struct point){ .x = 1, .y = 1 }, ...)); 1 * 1000 + 4 is 1004.
 */
static void
test_compound_literal_block(void)
{
	/* Example 3: two structures passed by value; the result 1004 is told by comparing, since an exit status has 8 bits. */
	check_value("struct point { int x, y; };\nint f(struct point a, struct point b) { return a.x * 1000 + b.y; }\nint main(void) { return f((struct point){ .x = 1, .y = 1 }, (struct point){ .x = 3, .y = 4 }) == 1004 ? 7 : 0; }\n", 7);

	/* A pointer to an array literal reads its elements. */
	check_value("int main(void) { int *p = (int[]){ 1, 2, 3 }; return p[2]; }\n", 3);

	/* A scalar literal, a literal in a loop that is initialized on each pass, and a literal with a computed element. */
	check_value("int main(void) { int s = 0, i; for (i = 0; i < 4; i++) s += (int){ i }; return s; }\n", 6);
	check_value("int main(void) { int k = 5; int *p = (int[]){ k, k + 1 }; return p[0] * 10 + p[1]; }\n", 56);

	/* A literal initializes the zero rest: the elements it does not name are zero. */
	check_value("int main(void) { int *p = (int[4]){ [2] = 5 }; return p[0] + p[1] + p[2] * 10 + p[3]; }\n", 50);

	/* A compound literal is a postfix expression: a member of one, and a string literal's array. */
	check_value("struct point { int x, y; };\nint main(void) { return (struct point){ 1, 2 }.y; }\n", 2);
	check_value("int main(void) { char *s = (char[]){ \"abc\" }; return s[1]; }\n", 98);
}

/*
 * Checks compound literals outside functions.
 *
 * Values referenced: [C99] 6.5.2.5p6 (static storage outside a function),
 * p3 (the initializer is constant), example 1 (int *p = (int []){2, 4};).
 */
static void
test_compound_literal_file_scope(void)
{
	struct fe_test_unit unit;
	const struct ir_symbol *symbol;
	const struct ir_symbol *object;
	const struct ir_data_reloc *reloc;
	unsigned long errors;
	int status;

	/* Example 1: p points to an unnamed array of the module with the elements 2 and 4. */
	status = open_standard(&unit, "int *p = (int []){ 2, 4 };\nint *q = (int []){ 6 };\n", 0, FE_STD_C99);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		object = find_symbol(&unit, ".compound.0");
		CHECK(object != NULL);
		if (object != NULL) {
			CHECK_U64(object->size, 8);
			CHECK_U64(object->linkage, IR_LINK_INTERNAL);
			CHECK(object->data != NULL);
			if (object->data != NULL && object->data->bytes.length == 8) {
				CHECK_U64(object->data->bytes.data[0], 2);
				CHECK_U64(object->data->bytes.data[4], 4);
			} else {
				CHECK(object->data == NULL || object->data->bytes.length == 8);
			}
		}

		object = find_symbol(&unit, ".compound.1");
		CHECK(object != NULL);
		if (object != NULL) {
			CHECK_U64(object->size, 4);
			CHECK(object->data != NULL && object->data->bytes.length == 4 && object->data->bytes.data[0] == 6);
		}

		symbol = find_symbol(&unit, "p");
		CHECK(symbol != NULL);
		if (symbol != NULL && symbol->data != NULL) {
			CHECK_U64(symbol->data->relocs.count, 1);
			if (symbol->data->relocs.count == 1) {
				reloc = zc_vec_at(&symbol->data->relocs, 0);
				CHECK_U64(reloc->offset, 0);
				CHECK_I64(reloc->addend, 0);
				CHECK(find_symbol(&unit, ".compound.0") == ir_symbol_at(&unit.module, reloc->symbol));
			}
		}

		fe_test_close(&unit);
	}

	/* Without code generation no data is made for the literal. */
	status = open_standard(&unit, "int *p = (int []){ 2, 4 };\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		CHECK(find_symbol(&unit, ".compound.0") == NULL);
		fe_test_close(&unit);
	}

	/* An element that is not constant is an error, as in any static initializer. */
	errors = count_errors("int x;\nint *q = (int[]){ x };\n", FE_STD_C99);
	CHECK_U64(errors, 1);

	/* An element's address is a constant; a literal of a structure type has the address of its member. */
	status = open_standard(&unit, "struct s { int a, b; };\nint *r = &(struct s){ 1, 2 }.b;\nconst char *t = (const char[]){ \"hi\" };\n", 0, FE_STD_C99);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		symbol = find_symbol(&unit, "r");
		CHECK(symbol != NULL);
		if (symbol != NULL && symbol->data != NULL && symbol->data->relocs.count == 1) {
			reloc = zc_vec_at(&symbol->data->relocs, 0);
			CHECK_I64(reloc->addend, 4);
		}

		object = find_symbol(&unit, ".compound.1");
		CHECK(object != NULL);
		if (object != NULL) {
			CHECK_U64(object->size, 3);
			CHECK_U64(object->read_only, 1);
		}

		fe_test_close(&unit);
	}
}

/*
 * Checks that a compound literal is an lvalue and a postfix expression.
 *
 * Values referenced: [C99] 6.5.2.5p5 (a compound literal is an lvalue), p4
 * and example 5 (the type of (const char []){"abc"} is const char[4]),
 * example 8 (one object for the literal in a given scope: f returns 1),
 * 6.5.3.4 (sizeof of an array is its length times the element size).
 */
static void
test_compound_literal_lvalue(void)
{
	struct fe_test_unit unit;
	const struct fe_stmt *body;
	const struct fe_stmt *last;
	struct zc_buf text;
	unsigned long errors;
	int status;

	/* An lvalue may be assigned to and have its address taken. */
	CHECK_U64(count_errors("int f(void) { (int){ 5 } = 7; return 0; }\n", FE_STD_C99), 0);
	CHECK_U64(count_errors("int *g(void) { return &(int){ 5 }; }\n", FE_STD_C99), 0);
	CHECK_U64(count_errors("int h(void) { return ((int[]){ 1, 2 })[1]; }\n", FE_STD_C17), 0);
	check_value("int main(void) { int v = ((int){ 5 } = 7); return v; }\n", 7);
	check_value("int main(void) { int *p = &(int){ 5 }; *p = 9; return *p; }\n", 9);

	/* A subscript, a member and sizeof take the literal: 12 is 3 ints. */
	check_value("int main(void) { return (int[]){ 1, 2, 3 }[1]; }\n", 2);
	check_value("struct point { int x, y; };\nint main(void) { return (struct point){ 1, 2 }.y; }\n", 2);
	check_value("int main(void) { return sizeof (int[]){ 1, 2, 3 }; }\n", 12);
	check_value("int main(void) { return sizeof(int[]){ 1, 2, 3 } / sizeof(int); }\n", 3);
	check_value("int main(void) { return sizeof (char[]){ \"abc\" }; }\n", 4);

	/* Example 8: the literal is one object each time it is reached, so p and q point to the same place. */
	check_value("struct s { int i; };\nint f(void)\n{\n\tstruct s *p = 0, *q;\n\tint j = 0;\nagain:\n\tq = p, p = &((struct s){ j++ });\n\tif (j < 2) goto again;\n\treturn p == q && q->i == 1;\n}\nint main(void) { return f(); }\n", 1);

	/* Example 5: the type is const char[4]. */
	status = open_standard(&unit, "void t(void) { ((const char []){ \"abc\" }); }\n", FE_TEST_NO_CODEGEN, FE_STD_C99);
	if (status == 0) {
		fe_test_parse(&unit);
		errors = fe_test_error_count(&unit);
		CHECK_U64(errors, 0);
		body = fe_test_function_body(&unit, "t");
		CHECK(body != NULL);
		if (body != NULL && body->item_count == 1) {
			last = body->items[0];
			if (last->kind == FE_S_EXPR && last->expr != NULL && last->expr->type != NULL) {
				zc_buf_init(&text);
				fe_type_print(last->expr->type, &text);
				zc_buf_putc(&text, 0);
				CHECK_STR((const char *)text.data, "array[4] of const char");
				zc_buf_free(&text);
			} else {
				CHECK(0);
			}
		}

		fe_test_close(&unit);
	}
}

/*
 * Checks the errors of compound literals.
 *
 * Values referenced: [C99] 6.5.2.5p1 (a complete object type or an array of
 * unknown size, never a variable length array), 6.5.2.5p1 constraint on the
 * initializer list; C90 has no compound literals.
 */
static void
test_compound_literal_errors(void)
{
	unsigned long errors;
	int found;

	/* A variable length array type is not a compound literal's. */
	errors = count_errors("int f(int n) { int *p = (int[n]){ 1 }; return 0; }\n", FE_STD_C99);
	CHECK_U64(errors, 1);

	/* void has no object, and a function type is not an object type. */
	errors = count_errors_with("void f(void) { (void){ 0 }; }\n", FE_STD_C99, 0, NULL, "complete object type", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);
	CHECK_U64(count_errors("int f(void) { void (*p)(void) = (void (void)){ 0 }; return 0; }\n", FE_STD_C99), 1);

	/* A structure that is not defined is incomplete. */
	CHECK_U64(count_errors("struct u;\nint f(void) { struct u *p = &(struct u){ 0 }; return 0; }\n", FE_STD_C99), 1);

	/* An excess element is an error as in any initializer. */
	CHECK_U64(count_errors("int f(void) { int *p = (int[2]){ 1, 2, 3 }; return *p; }\n", FE_STD_C99), 1);

	/* The syntax-only mode reads the list over, with any suffixes after it. */
	errors = count_errors_with("int f(void) { return ((int[]){ 1, 2 })[1] + sizeof (int[]){ 3 }; }\n", FE_STD_C99, FE_TEST_SYNTAX_ONLY, NULL, NULL, NULL);
	CHECK_U64(errors, 0);
	errors = count_errors_with("int f(void) { return (int[]){ 1, 2 }[1]; }\n", FE_STD_C99, FE_TEST_SYNTAX_ONLY, NULL, NULL, NULL);
	CHECK_U64(errors, 0);
	errors = count_errors_with("struct S { int x, y; };\nint f(void) { return (struct S){ 1, 2 }.y; }\n", FE_STD_C99, FE_TEST_SYNTAX_ONLY, NULL, NULL, NULL);
	CHECK_U64(errors, 0);

	/* C90 reads the brace after the cast as an expression that is missing. */
	CHECK_U64(count_errors("int f(void) { int a = (int){ 1 }; return a; }\n", FE_STD_C89), 1);
}

/*
 * Checks that the flexible array member takes no initializer.
 *
 * Values referenced: [C99] 6.7.2.1p16 (the flexible array member), 6.7.8p2
 * (no initializer for an entity that is not contained in the initialized
 * object).
 */
static void
test_flexible_member_initializer_error(void)
{
	unsigned long errors;
	int found;

	/* An initializer for it is an error, a list that stops before it is not. */
	errors = count_errors_with("struct s { int n; int d[]; };\nstruct s x = { 1, { 2, 3 } };\n", FE_STD_C99, 0, NULL, "flexible array member", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);
	CHECK_U64(count_errors("struct s { int n; int d[]; };\nstruct s y = { 1 };\n", FE_STD_C99), 0);

	/* The designated form is an error too, once. */
	errors = count_errors_with("struct s { int n; int d[]; };\nstruct s z = { .d = { 1 } };\n", FE_STD_C99, 0, NULL, "flexible array member", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);
	CHECK_U64(count_errors("struct s { int n; int d[]; };\nstruct s w = { .n = 1, .d[0] = 2 };\n", FE_STD_C99), 1);
}

/*
 * Checks designated initializers and compound literals as the program runs them.
 *
 * Values referenced: [C99] 6.7.8p10 (the members of an automatic object that
 * the initializer does not name are zero), p17, 6.6p6 (a designator's index is
 * an integer constant expression).
 */
static void
test_init_c99_run(void)
{
	/* The index of a designator is a constant: a variable is an error. */
	CHECK_U64(count_errors("int f(int k) { int a[4] = { [k & 1] = 7, [3] = k }; return a[0] * 100 + a[1] * 10 + a[3]; }\n", FE_STD_C99), 1);

	/* k = 2: a = 3 and b = 2 whatever the order the members are named in; 3 * 10 + 2 is 32. */
	check_value("int g(int k) { struct { int a, b; } s = { .b = k, .a = k + 1 }; return s.a * 10 + s.b; }\nint main(void) { return g(2); }\n", 32);

	/* a = {0, 1, 2}, b = 3: 1 * 100 + 2 * 10 + 3. */
	check_value("int main(void) { struct { int a[3], b; } v = { .a[1] = 1, 2, 3 }; return v.a[0] * 1000 + v.a[1] * 100 + v.a[2] * 10 + v.b; }\n", 123);

	/* A designated element in the middle, the rest zero: 5 * 10. */
	check_value("int main(void) { int a[4] = { [2] = 5 }; return a[0] + a[1] + a[2] * 10 + a[3]; }\n", 50);

	/* A later designation replaces an earlier one: y = 3 and x = 2. */
	check_value("int main(void) { struct { int x, y; } s = { .y = 1, .x = 2, 3 }; return s.x * 10 + s.y; }\n", 23);

	/* A string at a designated member, and the member after it. */
	check_value("int main(void) { struct { char n[4]; int z; } r = { .z = 7, .n = \"ab\" }; return r.n[1] + r.z; }\n", 105);

	/* Nested literals: a pointer member of a literal points to another. */
	check_value("struct a { int *p; };\nint main(void) { struct a v = { .p = (int[]){ 4, 5 } }; return v.p[1]; }\n", 5);
}

/*
 * Checks a structure or union without braces that is initialized by one
 * expression of its own type, and the members it is taken for when the type
 * is another.
 *
 * Values referenced: [C99] 6.7.8p13 (the initializer of a structure or union
 * may be a single expression of a compatible type), p20 (a sub-aggregate
 * whose initializer does not begin with a left brace takes as many
 * initializers as it has members).
 */
static void
test_unbraced_sub_aggregate(void)
{
	unsigned long errors;
	int found;

	/* g = {1.25, 2.5}: a * 4 is 5 and b * 4 is 10 wherever the expression puts g. */
	check_value(SUB_TYPES "int main(void) { struct W t = { g, 1 }; return (int)(t.x.a * 4) * 10 + (int)(t.x.b * 4) + t.y * 100; }\n", 160);
	check_value(SUB_TYPES "int main(void) { struct W t = { .x = g }; return (int)(t.x.a * 4) * 10 + (int)(t.x.b * 4) + t.y; }\n", 60);
	check_value(SUB_TYPES "int main(void) { struct D2 a[2] = { g, g }; return (int)(a[0].a * 4) + (int)(a[0].b * 4) + (int)(a[1].a * 4) * 10 + (int)(a[1].b * 4) * 10; }\n", 165);
	check_value(SUB_TYPES "int main(void) { struct D2 a[] = { g, 1.5, 2.5, g }; return (int)(sizeof a / sizeof a[0]) * 10 + (int)(a[1].a * 2) + (int)(a[1].b * 2) + (int)(a[2].b * 4) - 10; }\n", 38);

	/* Two levels down before the type matches, and the elided members as before: 5 + 10 + 2 * 10 + 3 * 100. */
	check_value(SUB_TYPES "int main(void) { struct W2 t = { g, 2, 3 }; return (int)(t.w.x.a * 4) + (int)(t.w.x.b * 4) + t.w.y * 10 + t.z * 50; }\n", 185);
	check_value(SUB_TYPES "int main(void) { struct W2 t = { 7.0, 8.0, 9, 10 }; return (int)t.w.x.a * 10 + (int)t.w.x.b + t.w.y + t.z; }\n", 97);

	/* A union of the type whole, and a union whose first member takes the structure. */
	check_value(SUB_TYPES "union U { struct D2 d; long i; };\nstruct T { union U u; int k; };\nint main(void) { union U v = { { 3.5, 4.5 } }; struct T t = { v, 4 }; return (int)(t.u.d.a * 2) * 10 + (int)(t.u.d.b * 2) + t.k; }\n", 83);
	check_value(SUB_TYPES "union U { struct D2 d; long i; };\nstruct T { union U u; int k; };\nint main(void) { struct T t = { g, 5 }; return (int)(t.u.d.a * 4) * 10 + (int)(t.u.d.b * 4) + t.k; }\n", 65);

	/* A string still goes into the character array inside: 'b' is 98. */
	check_value("struct S { char s[4]; int n; };\nstruct SS { struct S s; int m; };\nint main(void) { struct SS t = { \"abc\", 6, 7 }; return t.s.s[1] + t.s.n + t.m; }\n", 111);

	/* A designation that goes down to the structure, and a structure in the middle of its parent. */
	check_value(SUB_TYPES "int main(void) { struct W2 t = { .w.x = g, .z = 11 }; return (int)(t.w.x.a * 4) * 10 + (int)(t.w.x.b * 4) + t.w.y + t.z; }\n", 71);
	check_value(SUB_TYPES "struct P { int i; struct D2 d; char c; };\nint main(void) { struct P t = { 1, g, 'q' }; return t.i + (int)(t.d.a * 4) + (int)(t.d.b * 4) + t.c - 100; }\n", 29);
	check_value(SUB_TYPES "struct W sw = { { 1.0, 2.0 }, 3 };\nint main(void) { struct W2 t = { sw, 12 }; return (int)t.w.x.a * 100 + (int)t.w.x.b * 10 + t.w.y + t.z; }\n", 135);

	/* A list in braces is for the members, and an expression of another structure goes to the first scalar: each is refused. */
	errors = count_errors_with(SUB_TYPES "void f(void) { struct D2 v = { g }; (void)v; }\n", FE_STD_C99, 0, NULL, "incompatible types", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);
	errors = count_errors_with(SUB_TYPES "struct E { int i; } e;\nvoid f(void) { struct W t = { e, 1 }; (void)t; }\n", FE_STD_C99, 0, NULL, "incompatible types", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);
	errors = count_errors_with(SUB_TYPES "void f(void) { struct W t = { { g }, 1 }; (void)t; }\n", FE_STD_C99, 0, NULL, "incompatible types", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);

	/* A static object needs a constant, and a member too many is still too many. */
	errors = count_errors_with(SUB_TYPES "static struct W s = { g, 1 };\n", FE_STD_C99, 0, NULL, "not constant", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);
	errors = count_errors_with(SUB_TYPES "void f(void) { struct W t = { g, 1, 2 }; (void)t; }\n", FE_STD_C99, 0, NULL, "excess elements", &found);
	CHECK_U64(errors, 1);
	CHECK_I64(found, 1);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_designation_parse();
	test_designated_array();
	test_designated_struct();
	test_designated_nested();
	test_designated_override();
	test_designated_bitfield_neighbour();
	test_designated_unknown_size();
	test_designated_union();
	test_designated_union_member_again();
	test_designated_anonymous_member();
	test_designator_errors();
	test_compound_literal_block();
	test_compound_literal_file_scope();
	test_compound_literal_lvalue();
	test_compound_literal_errors();
	test_flexible_member_initializer_error();
	test_init_c99_run();
	test_unbraced_sub_aggregate();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_init_c99");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
