/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of initializers.
 *
 * Each case is a translation unit of static objects.  The unit is read with
 * the data of the objects built, and the bytes of an object's image, its
 * relocations, its size, alignment and linkage are compared with what C90
 * 6.5.7 and the target's data layout give by hand: little-endian integers at
 * their sizes, IEEE 754 formats, structure padding and bit-field positions of
 * the LP64 psABIs, and the zero fill of whatever the initializer leaves out.
 * An object whose image is all zeros and writable has no bytes (it lives in
 * .bss).
 *
 * Values referenced: [C90] 6.5.7 (initialization) and its examples,
 * 6.5.2.1 (bit-fields), 6.1.4 (string literals), G.3.5 (integers); the
 * little-endian formats of IEEE 754 for float and double.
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

/*
 * One object's expected image: the source, the object, and its bytes.  A
 * length of 0 stands for an image with no bytes (.bss) of the given size.
 */
struct image_case {
	const char *source;
	const char *name;
	size_t size;
	size_t length;
	unsigned char bytes[64];
};

/*
 * One expected relocation: the offset it patches, the name of the object it
 * points into and the offset to add.  A name that ends in a dot stands for
 * any object whose name starts with it (the numbered statics and strings).
 */
struct reloc_case {
	unsigned long offset;
	const char *name;
	long addend;
};

static const struct ir_symbol *find_object(const struct fe_test_unit *unit, const char *name);
static void check_images(const char *target, const struct image_case *cases, size_t count);
static void check_relocs(const char *target, const char *source, const char *name, const struct reloc_case *expected, size_t count);
static void check_errors(const char *target, const char *source, unsigned flags, unsigned long errors, unsigned long warnings);
static void test_init_deep(void);

/*
 * The initial values of scalars and what they are converted to.
 */
static const struct image_case scalar_cases[] = {
	{ "static int a = 5;", "a", 4, 4, { 5, 0, 0, 0 } },
	{ "static int b = { 6 };", "b", 4, 4, { 6, 0, 0, 0 } },
	{ "static char c = 'x';", "c", 1, 1, { 0x78 } },
	{ "static short s = -2;", "s", 2, 2, { 0xfe, 0xff } },
	{ "static unsigned char u = 300;", "u", 1, 1, { 0x2c } },
	{ "static long l = -1;", "l", 8, 8, { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff } },
	{ "static int e = 1 + 2 * 3;", "e", 4, 4, { 7, 0, 0, 0 } },
	{ "static unsigned big = 4294967295u;", "big", 4, 4, { 0xff, 0xff, 0xff, 0xff } },
	{ "static int neg = -1;", "neg", 4, 4, { 0xff, 0xff, 0xff, 0xff } },
	{ "static float f = 1.5f;", "f", 4, 4, { 0x00, 0x00, 0xc0, 0x3f } },
	{ "static double d = 2.0;", "d", 8, 8, { 0, 0, 0, 0, 0, 0, 0, 0x40 } },
	{ "static _Bool flag = 5;", "flag", 1, 1, { 1 } },
	{ "enum E { A = 3 };\nstatic enum E v = A;", "v", 4, 4, { 3, 0, 0, 0 } },
	{ "static int z = 0;", "z", 4, 0, { 0 } },
	{ "static char *np = 0;", "np", 8, 0, { 0 } },
	{ "static int *pz = (int *)0;", "pz", 8, 0, { 0 } },
	{ "static double zd = 0.0;", "zd", 8, 0, { 0 } },
	{ "static const int kz = 0;", "kz", 4, 4, { 0, 0, 0, 0 } }
};

/*
 * Arrays: the elements given, then zeros; an array of unknown length takes
 * the number of elements given.
 */
static const struct image_case array_cases[] = {
	{ "static int a[4] = { 1, 2 };", "a", 16, 16, { 1, 0, 0, 0, 2, 0, 0, 0 } },
	{ "static int b[] = { 1, 2, 3 };", "b", 12, 12, { 1, 0, 0, 0, 2, 0, 0, 0, 3, 0, 0, 0 } },
	{ "static char c[5] = { 'a', 'b' };", "c", 5, 5, { 0x61, 0x62, 0, 0, 0 } },
	{ "static short d[3] = { 1, -1, 2 };", "d", 6, 6, { 1, 0, 0xff, 0xff, 2, 0 } },
	{ "static int f[] = { 1, 2, };", "f", 8, 8, { 1, 0, 0, 0, 2, 0, 0, 0 } },
	{ "static double g[2] = { 1.0, 2.0 };", "g", 16, 16, { 0, 0, 0, 0, 0, 0, 0xf0, 0x3f, 0, 0, 0, 0, 0, 0, 0, 0x40 } },
	{ "static int h[3] = { 0 };", "h", 12, 0, { 0 } },
	{ "static int i[2] = {};", "i", 8, 0, { 0 } }
};

/*
 * Brace elision (6.5.7), with the examples of the standard.
 */
static const struct image_case elision_cases[] = {
	{ "static int m[2][2] = { 1, 2, 3, 4 };", "m", 16, 16, { 1, 0, 0, 0, 2, 0, 0, 0, 3, 0, 0, 0, 4, 0, 0, 0 } },
	{ "static int m[2][2] = { { 1 }, { 3, 4 } };", "m", 16, 16, { 1, 0, 0, 0, 0, 0, 0, 0, 3, 0, 0, 0, 4, 0, 0, 0 } },
	{ "static struct { int a; int b[2]; int c; } s = { 1, 2, 3, 4 };", "s", 16, 16, { 1, 0, 0, 0, 2, 0, 0, 0, 3, 0, 0, 0, 4, 0, 0, 0 } },
	{ "static struct { int a[2]; } t[2] = { 1, 2, 3 };", "t", 16, 16, { 1, 0, 0, 0, 2, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0 } },
	{ "static struct { int a[3], b; } w[] = { { 1 }, 2 };", "w", 32, 32, { 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 } },
	{ "static float z[4][3] = { { 1 }, { 2 }, { 3 }, { 4 } };", "z", 48, 48, {
		0x00, 0x00, 0x80, 0x3f, 0, 0, 0, 0, 0, 0, 0, 0,
		0x00, 0x00, 0x00, 0x40, 0, 0, 0, 0, 0, 0, 0, 0,
		0x00, 0x00, 0x40, 0x40, 0, 0, 0, 0, 0, 0, 0, 0,
		0x00, 0x00, 0x80, 0x40, 0, 0, 0, 0, 0, 0, 0, 0 } },
	{ "static struct { int x, y; } ps[2] = { { 1, 2 }, { 3, 4 } };", "ps", 16, 16, { 1, 0, 0, 0, 2, 0, 0, 0, 3, 0, 0, 0, 4, 0, 0, 0 } },
	{ "static struct { char name[4]; int n; } r = { \"ab\", 7 };", "r", 8, 8, { 0x61, 0x62, 0, 0, 7, 0, 0, 0 } },
	{ "static struct { char name[4]; int n; } r = { { 'a', 'b' }, 7 };", "r", 8, 8, { 0x61, 0x62, 0, 0, 7, 0, 0, 0 } },
	{ "static struct { char name[4]; int n; } r = { 'a', 'b', 'c', 'd', 7 };", "r", 8, 8, { 0x61, 0x62, 0x63, 0x64, 7, 0, 0, 0 } },
	{ "static struct { struct { int a, b; } in; int c; } n = { 1, 2, 3 };", "n", 12, 12, { 1, 0, 0, 0, 2, 0, 0, 0, 3, 0, 0, 0 } },
	{ "static struct { struct { int a, b; } in; int c; } n = { { 1 }, 3 };", "n", 12, 12, { 1, 0, 0, 0, 0, 0, 0, 0, 3, 0, 0, 0 } }
};

/*
 * The three equivalent forms of the standard's example of a three-dimensional
 * array: minimal, incompletely and fully bracketed.  Each gives the same 48
 * bytes, the values 1 2 3 4 5 6 at the elements the example names.
 */
static const char *const q_sources[] = {
	"static short q[4][3][2] = { 1, 0, 0, 0, 0, 0, 2, 3, 0, 0, 0, 0, 4, 5, 6 };",
	"static short q[4][3][2] = { { 1 }, { 2, 3 }, { 4, 5, 6 } };",
	"static short q[4][3][2] = { { { 1 }, }, { { 2, 3 }, }, { { 4, 5 }, { 6 }, } };"
};

/*
 * String literals as initial values.
 */
static const struct image_case string_cases[] = {
	{ "static char a[] = \"hi\";", "a", 3, 3, { 0x68, 0x69, 0 } },
	{ "static char b[2] = \"hi\";", "b", 2, 2, { 0x68, 0x69 } },
	{ "static char d[2][3] = { \"ab\", \"cd\" };", "d", 6, 6, { 0x61, 0x62, 0, 0x63, 0x64, 0 } },
	{ "char e[] = \"abc\";", "e", 4, 4, { 0x61, 0x62, 0x63, 0 } },
	{ "static char f[6] = \"ab\";", "f", 6, 6, { 0x61, 0x62, 0, 0, 0, 0 } },
	{ "static char g[] = { \"xy\" };", "g", 3, 3, { 0x78, 0x79, 0 } },
	{ "static char g2[] = { \"xy\", };", "g2", 3, 3, { 0x78, 0x79, 0 } },
	{ "static char g3[2][3] = { { \"ab\", }, { \"c\", }, };", "g3", 6, 6, { 0x61, 0x62, 0, 0x63, 0, 0 } },
	{ "static unsigned char h[3] = \"abc\";", "h", 3, 3, { 0x61, 0x62, 0x63 } },
	{ "static char s[2][4] = { \"a\", \"bc\" };", "s", 8, 8, { 0x61, 0, 0, 0, 0x62, 0x63, 0, 0 } },
	{ "static char k[] = \"a\" \"bc\";", "k", 4, 4, { 0x61, 0x62, 0x63, 0 } },
	{ "static char empty[3] = \"\";", "empty", 3, 0, { 0 } }
};

/*
 * A wide string literal, in an array of the target's wchar_t: int on
 * x86_64 and riscv64, unsigned int on arm64.
 */
static const struct image_case wide_signed_cases[] = {
	{ "static int w[] = L\"ab\";", "w", 12, 12, { 0x61, 0, 0, 0, 0x62, 0, 0, 0, 0, 0, 0, 0 } }
};

static const struct image_case wide_unsigned_cases[] = {
	{ "static unsigned w[] = L\"ab\";", "w", 12, 12, { 0x61, 0, 0, 0, 0x62, 0, 0, 0, 0, 0, 0, 0 } },
	{ "static unsigned w[2] = L\"ab\";", "w", 8, 8, { 0x61, 0, 0, 0, 0x62, 0, 0, 0 } }
};

/*
 * Unions: the first member only.
 */
static const struct image_case union_cases[] = {
	{ "static union { int i; char c[8]; } u = { 0x01020304 };", "u", 8, 8, { 4, 3, 2, 1, 0, 0, 0, 0 } },
	{ "union U { char c; int i; };\nstatic union U v = { 'a' };", "v", 4, 4, { 0x61, 0, 0, 0 } },
	{ "static struct { int k; union { int a; float b; } u; } w = { 1, { 2 } };", "w", 8, 8, { 1, 0, 0, 0, 2, 0, 0, 0 } },
	{ "static struct { int k; union { int a; float b; } u; } w = { 1, 2 };", "w", 8, 8, { 1, 0, 0, 0, 2, 0, 0, 0 } },
	{ "union F { float f; int i; };\nstatic union F x = { 1.0f };", "x", 4, 4, { 0, 0, 0x80, 0x3f } },
	{ "static union { char c; double d; } z = { 0 };", "z", 8, 0, { 0 } }
};

/*
 * Bit-fields: the value shifted to the field's place in its unit, from the
 * least significant bit, and cut to the field's width.
 */
static const struct image_case bitfield_cases[] = {
	{ "static struct { unsigned a:3; unsigned b:5; } s = { 5, 9 };", "s", 4, 4, { 0x4d, 0, 0, 0 } },
	{ "static struct { int x:4; int y:4; } t = { -1, 2 };", "t", 4, 4, { 0x2f, 0, 0, 0 } },
	{ "static struct { int a; unsigned f:12; unsigned g:4; int z; } m = { 1, 0xabc, 0xd, 2 };", "m", 12, 12, { 1, 0, 0, 0, 0xbc, 0xda, 0, 0, 2, 0, 0, 0 } },
	{ "static struct { int a:4; int :4; int b:8; } u = { 1, 2 };", "u", 4, 4, { 0x01, 0x02, 0, 0 } },
	{ "static struct { unsigned a:3; unsigned b:5; } s = { 9 };", "s", 4, 4, { 0x01, 0, 0, 0 } }
};

/*
 * Flexible array members (an extension) and unnamed members.
 */
static const struct image_case flexible_cases[] = {
	{ "struct D { int n; char name[]; };\nstatic struct D d = { 3 };", "d", 4, 4, { 3, 0, 0, 0 } },
	{ "struct A { int a; union { int b; float c; }; };\nstatic struct A x = { 1, { 2 } };", "x", 8, 8, { 1, 0, 0, 0, 2, 0, 0, 0 } },
	{ "struct A { int a; union { int b; float c; }; };\nstatic struct A x = { 1, 2 };", "x", 8, 8, { 1, 0, 0, 0, 2, 0, 0, 0 } },
	{ "struct B { int a; struct { char p; char q; }; int r; };\nstatic struct B y = { 1, { 2, 3 }, 4 };", "y", 12, 12, { 1, 0, 0, 0, 2, 3, 0, 0, 4, 0, 0, 0 } }
};

/* Returns the object the module holds under name, or NULL. */
static const struct ir_symbol *
find_object(
	const struct fe_test_unit *unit,
	const char *name)
{
	uint32_t number;

	/* Looks the name up in the module. */
	number = ir_symbol_find(&unit->module, name);
	if (number == IR_NONE)
		return NULL;

	/* Succeeded: the symbol. */
	return ir_symbol_at(&unit->module, number);
}

/* Reads each case's source and compares the object's size and image with the expected ones, on one target. */
static void
check_images(
	const char *target,
	const struct image_case *cases,
	size_t count)
{
	struct fe_test_unit unit;
	const struct ir_symbol *symbol;
	unsigned long before;
	size_t index;
	int status;

	/* Each case is a unit of its own. */
	for (index = 0; index < count; index++) {
		before = check_failures;
		status = fe_test_open(&unit, target, cases[index].source, 0);
		CHECK_I64(status, 0);
		if (status != 0)
			continue;

		fe_test_parse(&unit);
		CHECK_U64(unit.diag.error_count, 0);
		symbol = find_object(&unit, cases[index].name);
		CHECK(symbol != NULL);
		if (symbol != NULL) {
			CHECK(symbol->defined != 0);
			CHECK_U64(symbol->size, cases[index].size);
			CHECK(symbol->data != NULL);
			if (symbol->data != NULL) {
				CHECK_U64(symbol->data->bytes.length, cases[index].length);
				if (symbol->data->bytes.length == cases[index].length && cases[index].length != 0)
					CHECK_MEM(symbol->data->bytes.data, cases[index].bytes, cases[index].length);
			}
		}

		if (check_failures != before)
			printf("  in the source: %s\n", cases[index].source);

		fe_test_close(&unit);
	}
}

/* Reads source and compares the relocations of the object name with the expected ones. */
static void
check_relocs(
	const char *target,
	const char *source,
	const char *name,
	const struct reloc_case *expected,
	size_t count)
{
	struct fe_test_unit unit;
	const struct ir_symbol *symbol;
	const struct ir_symbol *pointee;
	const struct ir_data_reloc *reloc;
	unsigned long before;
	size_t index;
	size_t length;
	int status;

	before = check_failures;
	status = fe_test_open(&unit, target, source, 0);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	fe_test_parse(&unit);
	CHECK_U64(unit.diag.error_count, 0);
	symbol = find_object(&unit, name);
	CHECK(symbol != NULL);
	if (symbol == NULL || symbol->data == NULL) {
		fe_test_close(&unit);
		return;
	}

	/* The same number of relocations, in order of offset. */
	CHECK_U64(symbol->data->relocs.count, count);
	for (index = 0; index < count && index < symbol->data->relocs.count; index++) {
		reloc = zc_vec_at(&symbol->data->relocs, index);
		CHECK_U64(reloc->offset, expected[index].offset);
		CHECK_I64(reloc->addend, expected[index].addend);
		pointee = ir_symbol_at(&unit.module, reloc->symbol);
		length = strlen(expected[index].name);
		if (expected[index].name[length - 1] == '.')
			CHECK(strncmp(pointee->name, expected[index].name, length) == 0);
		else
			CHECK_STR(pointee->name, expected[index].name);
	}

	if (check_failures != before)
		printf("  in the source: %s\n", source);

	fe_test_close(&unit);
}

/* Reads source and compares how many errors and warnings it gets. */
static void
check_errors(
	const char *target,
	const char *source,
	unsigned flags,
	unsigned long errors,
	unsigned long warnings)
{
	struct fe_test_unit unit;
	unsigned long before;
	int status;

	before = check_failures;
	status = fe_test_open(&unit, target, source, flags);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	fe_test_parse(&unit);
	CHECK_U64(unit.diag.error_count, errors);
	CHECK_U64(unit.diag.warning_count, warnings);
	if (check_failures != before)
		printf("  in the source: %s\n", source);

	fe_test_close(&unit);
}

/* Checks init scalars. */
static void
test_init_scalars(void)
{
	struct fe_test_unit unit;
	const struct ir_symbol *symbol;
	const struct fe_stmt *body;
	const struct fe_init *init;
	int status;

	/* The bytes of every scalar on the three targets, which agree for these. */
	check_images("x86_64", scalar_cases, ZC_COUNTOF(scalar_cases));
	check_images("arm64", scalar_cases, ZC_COUNTOF(scalar_cases));
	check_images("riscv64", scalar_cases, ZC_COUNTOF(scalar_cases));

	/* A const object is read only, and a writable one is not; a zero const object keeps its zero bytes. */
	status = fe_test_open(&unit, "x86_64", "static const int k = 7;\nstatic int w = 7;\nstatic const int kz = 0;\nstatic int wz = 0;\nint g = 9;\nstatic int h = 1;\nstatic double dd = 1.0;\nstatic char buf[16] = { 1 };\nstatic char small[4] = { 1 };\n", 0);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(unit.diag.error_count, 0);

		symbol = find_object(&unit, "k");
		CHECK(symbol != NULL);
		if (symbol != NULL) {
			CHECK_U64(symbol->read_only, 1);
			CHECK_U64(symbol->defined, 1);
			CHECK_U64(symbol->discardable, 0);
		}

		symbol = find_object(&unit, "w");
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK_U64(symbol->read_only, 0);

		symbol = find_object(&unit, "kz");
		CHECK(symbol != NULL);
		if (symbol != NULL) {
			CHECK_U64(symbol->read_only, 1);
			CHECK_U64(symbol->data->bytes.length, 4);
		}

		symbol = find_object(&unit, "wz");
		CHECK(symbol != NULL);
		if (symbol != NULL) {
			CHECK_U64(symbol->read_only, 0);
			CHECK_U64(symbol->data->bytes.length, 0);
		}

		/* External linkage for an object with it, internal for a static one. */
		symbol = find_object(&unit, "g");
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK_U64(symbol->linkage, IR_LINK_EXTERNAL);

		symbol = find_object(&unit, "h");
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK_U64(symbol->linkage, IR_LINK_INTERNAL);

		/* An object is aligned as its type is; an array of 16 bytes or more is aligned to 16 on x86_64 (the psABI's rule for array variables). */
		symbol = find_object(&unit, "dd");
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK_U64(symbol->align, 8);

		symbol = find_object(&unit, "buf");
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK_U64(symbol->align, 16);

		symbol = find_object(&unit, "small");
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK_U64(symbol->align, 1);

		fe_test_close(&unit);
	}

	/* An automatic scalar keeps one store, and an automatic aggregate is marked as one with the rest zero. */
	status = fe_test_open(&unit, "x86_64", "void f(void) { int s = 3; int a[4] = { 1 }; }\n", 0);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(unit.diag.error_count, 0);
		body = fe_test_function_body(&unit, "f");
		CHECK(body != NULL);
		if (body != NULL && body->item_count == 2 && body->items[0]->decl_count == 1 && body->items[1]->decl_count == 1) {
			init = body->items[0]->decls[0].init;
			CHECK(init != NULL);
			if (init != NULL) {
				CHECK_U64(init->is_aggregate, 0);
				CHECK_U64(init->item_count, 1);
				CHECK_U64(init->items[0].offset, 0);
				CHECK_U64(init->items[0].bit_width, 0);
			}

			init = body->items[1]->decls[0].init;
			CHECK(init != NULL);
			if (init != NULL) {
				CHECK_U64(init->is_aggregate, 1);
				CHECK_U64(init->item_count, 1);
				CHECK_U64(init->strings.count, 0);
			}
		}

		fe_test_close(&unit);
	}

	/* The other targets do not raise the alignment of an array. */
	status = fe_test_open(&unit, "arm64", "static char buf[16] = { 1 };\n", 0);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		symbol = find_object(&unit, "buf");
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK_U64(symbol->align, 1);

		fe_test_close(&unit);
	}
}

/* Checks init arrays. */
static void
test_init_arrays(void)
{
	struct fe_test_unit unit;
	int status;

	/* The elements given, then zeros. */
	check_images("x86_64", array_cases, ZC_COUNTOF(array_cases));
	check_images("riscv64", array_cases, ZC_COUNTOF(array_cases));

	/* An array of unknown length is as long as its list, and the declared type says so. */
	status = fe_test_open(&unit, "x86_64", "static int b[] = { 1, 2, 3 };\nstatic char s[] = \"abcd\";\nstatic int two[][2] = { 1, 2, 3 };\n", 0);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(unit.diag.error_count, 0);
		CHECK_STR(fe_test_type_of(&unit, "b"), "array[3] of int");
		CHECK_STR(fe_test_type_of(&unit, "s"), "array[5] of char");
		CHECK_STR(fe_test_type_of(&unit, "two"), "array[2] of array[2] of int");
		fe_test_close(&unit);
	}

	/* More elements than the array has is an error, once. */
	check_errors("x86_64", "static int e[2] = { 1, 2, 3 };\n", 0, 1, 0);
	check_errors("x86_64", "static int e[2] = { 1, 2, 3, 4, 5 };\n", 0, 1, 0);
}

/* Checks init brace elision. */
static void
test_init_brace_elision(void)
{
	struct fe_test_unit unit;
	const struct ir_symbol *symbol;
	size_t index;
	int status;

	/* Brace elision and the examples of 6.5.7. */
	check_images("x86_64", elision_cases, ZC_COUNTOF(elision_cases));
	check_images("arm64", elision_cases, ZC_COUNTOF(elision_cases));

	/* The three brackettings of the standard's three-dimensional example are one object: 1 at [0][0][0], 2 and 3 at [1][0][*], 4 5 6 at [2][0][0] [2][0][1] [2][1][0]. */
	for (index = 0; index < ZC_COUNTOF(q_sources); index++) {
		status = fe_test_open(&unit, "x86_64", q_sources[index], 0);
		CHECK_I64(status, 0);
		if (status != 0)
			continue;

		fe_test_parse(&unit);
		CHECK_U64(unit.diag.error_count, 0);
		symbol = find_object(&unit, "q");
		CHECK(symbol != NULL);
		if (symbol != NULL && symbol->data != NULL) {
			CHECK_U64(symbol->size, 48);
			CHECK_U64(symbol->data->bytes.length, 48);
			if (symbol->data->bytes.length == 48) {
				CHECK_U64(symbol->data->bytes.data[0], 1);
				CHECK_U64(symbol->data->bytes.data[12], 2);
				CHECK_U64(symbol->data->bytes.data[14], 3);
				CHECK_U64(symbol->data->bytes.data[24], 4);
				CHECK_U64(symbol->data->bytes.data[26], 5);
				CHECK_U64(symbol->data->bytes.data[28], 6);
				CHECK_U64(symbol->data->bytes.data[2], 0);
				CHECK_U64(symbol->data->bytes.data[30], 0);
				CHECK_U64(symbol->data->bytes.data[47], 0);
			}
		}

		fe_test_close(&unit);
	}

	/* The inconsistently bracketed example of the standard gives an array of two structures. */
	status = fe_test_open(&unit, "x86_64", "static struct { int a[3], b; } w[] = { { 1 }, 2 };\n", 0);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(unit.diag.error_count, 0);
		fe_test_close(&unit);
	}

	/* An initializer past the last member is an error even through elided braces. */
	check_errors("x86_64", "static int m[2][2] = { 1, 2, 3, 4, 5 };\n", 0, 1, 0);
	check_errors("x86_64", "static struct { int a[2]; int b; } s = { 1, 2, 3, 4 };\n", 0, 1, 0);
	check_errors("x86_64", "static struct { int a[2]; int b; } s = { { 1, 2, 3 }, 4 };\n", 0, 1, 0);
}

/* Checks init strings. */
static void
test_init_strings(void)
{
	struct fe_test_unit unit;
	const struct fe_stmt *body;
	const struct fe_init *init;
	const struct fe_init_string *entries;
	int status;

	/* A string initializes a character array, with or without braces, cutting the zero when it does not fit. */
	check_images("x86_64", string_cases, ZC_COUNTOF(string_cases));
	check_images("arm64", string_cases, ZC_COUNTOF(string_cases));
	check_images("x86_64", wide_signed_cases, ZC_COUNTOF(wide_signed_cases));
	check_images("arm64", wide_unsigned_cases, ZC_COUNTOF(wide_unsigned_cases));
	check_images("riscv64", wide_signed_cases, ZC_COUNTOF(wide_signed_cases));

	/* A string longer than the array, and a literal of the wrong width, are errors. */
	check_errors("x86_64", "static char c[1] = \"hi\";\n", 0, 1, 0);
	check_errors("x86_64", "static char c[2] = \"hij\";\n", 0, 1, 0);
	check_errors("x86_64", "static char c[3] = L\"ab\";\n", 0, 1, 0);
	check_errors("x86_64", "static int j[3] = \"ab\";\n", 0, 1, 0);
	check_errors("arm64", "static int j[3] = L\"ab\";\n", 0, 1, 0);

	/* An array of other things is not initialized by a string, and a plain expression does not initialize an array. */
	check_errors("x86_64", "static int w[2] = 5;\n", 0, 1, 0);

	/* An automatic array keeps its strings with the bytes to copy: the whole object when it is the string, an offset inside a bigger one. */
	status = fe_test_open(&unit, "x86_64", "void f(void) { char s[] = \"ab\"; char t[2][4] = { \"x\", \"yz\" }; char u[3] = \"abc\"; }\n", 0);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		body = fe_test_function_body(&unit, "f");
		CHECK(body != NULL);
		if (body != NULL && body->item_count == 3) {
			init = body->items[0]->decls[0].init;
			CHECK(init != NULL);
			if (init != NULL) {
				CHECK(init->string != NULL);
				CHECK_U64(init->string_offset, 0);
				CHECK_U64(init->strings.count, 1);
				CHECK_U64(init->item_count, 0);
				entries = init->strings.items;
				if (init->strings.count == 1) {
					CHECK_U64(entries[0].offset, 0);
					CHECK_U64(entries[0].length, 3);
					CHECK(entries[0].string == init->string);
				}
			}

			init = body->items[1]->decls[0].init;
			CHECK(init != NULL);
			if (init != NULL) {
				CHECK(init->string == NULL);
				CHECK_U64(init->strings.count, 2);
				entries = init->strings.items;
				if (init->strings.count == 2) {
					CHECK_U64(entries[0].offset, 0);
					CHECK_U64(entries[0].length, 2);
					CHECK_U64(entries[1].offset, 4);
					CHECK_U64(entries[1].length, 3);
				}
			}
		}

		fe_test_close(&unit);
	}
}

/* Checks init unions. */
static void
test_init_unions(void)
{
	/* Only the first member of a union is initialized. */
	check_images("x86_64", union_cases, ZC_COUNTOF(union_cases));
	check_images("riscv64", union_cases, ZC_COUNTOF(union_cases));

	/* A second initializer for a union is one too many. */
	check_errors("x86_64", "static union { int i; char c; } u = { 1, 2 };\n", 0, 1, 0);
}

/* Checks init bitfields. */
static void
test_init_bitfields(void)
{
	/* Each field's bits in its unit, and the neighbours untouched. */
	check_images("x86_64", bitfield_cases, ZC_COUNTOF(bitfield_cases));
	check_images("arm64", bitfield_cases, ZC_COUNTOF(bitfield_cases));
}

/*
 * The images of static objects on the 32-bit and big endian targets, with every byte worked out by hand.
 *
 * A little endian target writes the least significant byte first, a big
 * endian one the most significant first.  0x01020304 is 04 03 02 01 or 01 02
 * 03 04; 1.0f is 0x3f800000 and 2.5 is 0x4004000000000000.  The bit-fields
 * {unsigned a:3; b:5; c:9} holding 5, 17, 300 make the unit 0x12c8d on a
 * little endian target and 0xb1960000 on a big endian one (m68k: the bytes
 * b1 96 00).  {unsigned a:17; b:17} holding 0x1ffff and 0x15555 is two units
 * of 0x0001ffff and 0x00015555 (little endian), of 0xffff8000 and 0xaaaa8000
 * (big endian) or, on m68k, 6 bytes ff ff d5 55 40 00.
 */
static void
test_init_target_images(void)
{
	static const struct image_case little32[] = {
		{ "static int a = 0x01020304;", "a", 4, 4, { 4, 3, 2, 1 } },
		{ "static short h = 0x0a0b;", "h", 2, 2, { 0x0b, 0x0a } },
		{ "static long long q = 0x0102030405060708LL;", "q", 8, 8, { 8, 7, 6, 5, 4, 3, 2, 1 } },
		{ "static float f = 1.0f;", "f", 4, 4, { 0, 0, 0x80, 0x3f } },
		{ "static double d = 2.5;", "d", 8, 8, { 0, 0, 0, 0, 0, 0, 4, 0x40 } },
		{ "static void *fixed = (void *)0x1000;", "fixed", 4, 4, { 0, 0x10, 0, 0 } },
		{ "static char *offs = (char *)0 + 3;", "offs", 4, 4, { 3, 0, 0, 0 } },
		{ "static int w[] = L\"ab\";", "w", 12, 12, { 0x61, 0, 0, 0, 0x62, 0, 0, 0, 0, 0, 0, 0 } },
		{ "static struct { unsigned a:3; unsigned b:5; unsigned c:9; } s = { 5, 17, 300 };", "s", 4, 4, { 0x8d, 0x2c, 1, 0 } },
		{ "static struct { unsigned a:17; unsigned b:17; } s = { 0x1ffff, 0x15555 };", "s", 8, 8, { 0xff, 0xff, 1, 0, 0x55, 0x55, 1, 0 } },
		{ "static union { int i; char c[4]; } u = { 0x01020304 };", "u", 4, 4, { 4, 3, 2, 1 } },
		{ "struct S { int a; int m; };\nstatic int *pm = &((struct S *)0)->m;", "pm", 4, 4, { 4, 0, 0, 0 } },
		{ "static char *c = (char *)8 + 1;", "c", 4, 4, { 9, 0, 0, 0 } }
	};
	static const struct image_case big32[] = {
		{ "static int a = 0x01020304;", "a", 4, 4, { 1, 2, 3, 4 } },
		{ "static short h = 0x0a0b;", "h", 2, 2, { 0x0a, 0x0b } },
		{ "static long long q = 0x0102030405060708LL;", "q", 8, 8, { 1, 2, 3, 4, 5, 6, 7, 8 } },
		{ "static float f = 1.0f;", "f", 4, 4, { 0x3f, 0x80, 0, 0 } },
		{ "static double d = 2.5;", "d", 8, 8, { 0x40, 4, 0, 0, 0, 0, 0, 0 } },
		{ "static void *fixed = (void *)0x1000;", "fixed", 4, 4, { 0, 0, 0x10, 0 } },
		{ "static char *offs = (char *)0 + 3;", "offs", 4, 4, { 0, 0, 0, 3 } },
		{ "static int w[] = L\"ab\";", "w", 12, 12, { 0, 0, 0, 0x61, 0, 0, 0, 0x62, 0, 0, 0, 0 } },
		{ "static struct { unsigned a:3; unsigned b:5; unsigned c:9; } s = { 5, 17, 300 };", "s", 4, 4, { 0xb1, 0x96, 0, 0 } },
		{ "static union { int i; char c[4]; } u = { 0x01020304 };", "u", 4, 4, { 1, 2, 3, 4 } },
		{ "struct S { int a; int m; };\nstatic int *pm = &((struct S *)0)->m;", "pm", 4, 4, { 0, 0, 0, 4 } },
		{ "static char *c = (char *)8 + 1;", "c", 4, 4, { 0, 0, 0, 9 } }
	};
	static const struct image_case ppc32_only[] = {
		{ "static struct { unsigned a:17; unsigned b:17; } s = { 0x1ffff, 0x15555 };", "s", 8, 8, { 0xff, 0xff, 0x80, 0, 0xaa, 0xaa, 0x80, 0 } }
	};
	static const struct image_case m68k_only[] = {
		{ "static struct { unsigned a:17; unsigned b:17; } s = { 0x1ffff, 0x15555 };", "s", 6, 6, { 0xff, 0xff, 0xd5, 0x55, 0x40, 0 } },
		{ "static struct { unsigned a:3; } s = { 5 };", "s", 2, 2, { 0xa0, 0 } },
		{ "static struct { char x[3]; unsigned a:9; } s = { { 1, 2, 3 }, 0x1ff };", "s", 6, 6, { 1, 2, 3, 0xff, 0x80, 0 } }
	};
	static const struct image_case ppc64_only[] = {
		{ "static void *fixed = (void *)0x1000;", "fixed", 8, 8, { 0, 0, 0, 0, 0, 0, 0x10, 0 } },
		{ "static long a = 0x0102030405060708L;", "a", 8, 8, { 1, 2, 3, 4, 5, 6, 7, 8 } },
		{ "struct S { int a; int m; };\nstatic int *pm = &((struct S *)0)->m;", "pm", 8, 8, { 0, 0, 0, 0, 0, 0, 0, 4 } }
	};
	static const struct reloc_case names32[] = {
		{ 0, ".str.", 0 },
		{ 4, ".str.", 0 }
	};
	static const struct reloc_case links32[] = {
		{ 4, "n2", 0 }
	};
	static const struct reloc_case members32[] = {
		{ 0, "t", 8 },
		{ 4, "t", 0 }
	};
	static const struct reloc_case elements32[] = {
		{ 0, "arr", 8 },
		{ 4, "arr", 4 }
	};

	/* The images of the scalars, the bit-fields, the wide string and the fixed addresses. */
	check_images("i386", little32, ZC_COUNTOF(little32));
	check_images("ppc32", big32, ZC_COUNTOF(big32));
	check_images("ppc64", big32 + 1, 4);
	check_images("m68k", big32, ZC_COUNTOF(big32));
	check_images("ppc32", ppc32_only, ZC_COUNTOF(ppc32_only));
	check_images("m68k", m68k_only, ZC_COUNTOF(m68k_only));
	check_images("ppc64", ppc64_only, ZC_COUNTOF(ppc64_only));

	/* A pointer is 4 bytes: the relocations are 4 bytes apart, and the member offsets and element sizes of the target are in the addends. */
	check_relocs("i386", "static char *names[] = { \"a\", \"b\" };\n", "names", names32, ZC_COUNTOF(names32));
	check_relocs("ppc32", "static char *names[] = { \"a\", \"b\" };\n", "names", names32, ZC_COUNTOF(names32));
	check_relocs("m68k", "static char *names[] = { \"a\", \"b\" };\n", "names", names32, ZC_COUNTOF(names32));
	check_relocs("i386", "struct N { int v; struct N *next; };\nstatic struct N n2;\nstatic struct N n1 = { 1, &n2 };\n", "n1", links32, ZC_COUNTOF(links32));
	check_relocs("ppc32", "struct T { char c; int v[2]; };\nstatic struct T t;\nstatic int *pm[2] = { &t.v[1], &t.v[0] - 1 };\n", "pm", members32, ZC_COUNTOF(members32));
	check_relocs("i386", "static int arr[4];\nstatic int *p1[2] = { &arr[2], arr + 1 };\n", "p1", elements32, ZC_COUNTOF(elements32));
}

/* Checks init static relocs. */
static void
test_init_static_relocs(void)
{
	static const struct reloc_case names[] = {
		{ 0, ".str.", 0 },
		{ 8, ".str.", 0 }
	};
	static const struct reloc_case functions[] = {
		{ 0, "f", 0 }
	};
	static const struct reloc_case elements[] = {
		{ 0, "arr", 8 },
		{ 8, "arr", 4 }
	};
	static const struct reloc_case links[] = {
		{ 8, "n2", 0 }
	};
	static const struct reloc_case selves[] = {
		{ 8, "self", 0 }
	};
	static const struct reloc_case strings[] = {
		{ 0, ".str.", 2 }
	};
	static const struct reloc_case wide[] = {
		{ 0, "arr", 4 }
	};
	static const struct reloc_case members[] = {
		{ 0, "t", 8 },
		{ 8, "t", 0 }
	};
	static const struct image_case fixed[] = {
		{ "static void *fixed = (void *)0x1000;", "fixed", 8, 8, { 0, 0x10, 0, 0, 0, 0, 0, 0 } },
		{ "static char *offs = (char *)0 + 3;", "offs", 8, 8, { 3, 0, 0, 0, 0, 0, 0, 0 } }
	};
	struct fe_test_unit unit;
	const struct ir_symbol *symbol;
	const struct ir_symbol *pointee;
	const struct ir_data_reloc *reloc;
	int status;

	/* Pointers to strings: one relocation each, to its own string object, with no bytes of the address in the image. */
	check_relocs("x86_64", "static char *names[] = { \"a\", \"b\" };\n", "names", names, ZC_COUNTOF(names));
	check_relocs("arm64", "static char *names[] = { \"a\", \"b\" };\n", "names", names, ZC_COUNTOF(names));

	/* A function's address, with a null pointer beside it that needs no relocation. */
	check_relocs("x86_64", "int f(void);\nstatic int (*fp[2])(void) = { f, 0 };\n", "fp", functions, ZC_COUNTOF(functions));

	/* The address of an element, with the element size multiplied in. */
	check_relocs("x86_64", "static int arr[4];\nstatic int *p1[2] = { &arr[2], arr + 1 };\n", "p1", elements, ZC_COUNTOF(elements));

	/* A pointer to another object, to the object itself, and to a string with an offset. */
	check_relocs("x86_64", "struct N { int v; struct N *next; };\nstatic struct N n2;\nstatic struct N n1 = { 1, &n2 };\n", "n1", links, ZC_COUNTOF(links));
	check_relocs("x86_64", "struct N { int v; struct N *next; };\nstatic struct N self = { 2, &self };\n", "self", selves, ZC_COUNTOF(selves));
	check_relocs("x86_64", "static char *q = \"abc\" + 2;\n", "q", strings, ZC_COUNTOF(strings));

	/* A pointer cast to an integer of the width of a pointer stays an address; a member's address adds its offset. */
	check_relocs("x86_64", "static int arr[4];\nstatic long ll = (long)&arr[1];\n", "ll", wide, ZC_COUNTOF(wide));
	check_relocs("x86_64", "struct T { char c; int v[2]; };\nstatic struct T t;\nstatic int *pm[2] = { &t.v[1], &t.v[0] - 1 };\n", "pm", members, ZC_COUNTOF(members));

	/* A const object is read only whether or not it holds a relocation; the section that holds it is chosen at emission. */
	status = fe_test_open(&unit, "x86_64", "static char *const cp = \"a\";\nstatic const char ca[2] = \"b\";\nstatic const char *const cc2[1] = { \"c\" };\n", 0);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(unit.diag.error_count, 0);
		symbol = find_object(&unit, "cp");
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK_U64(symbol->read_only, 1);

		symbol = find_object(&unit, "ca");
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK_U64(symbol->read_only, 1);

		symbol = find_object(&unit, "cc2");
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK_U64(symbol->read_only, 1);

		fe_test_close(&unit);
	}

	/* A fixed address is bytes, not a relocation. */
	check_images("x86_64", fixed, ZC_COUNTOF(fixed));

	/* The image of a pointer to a string is zeros the size of the object (the relocation fills it in). */
	status = fe_test_open(&unit, "x86_64", "static char *names[] = { \"a\", \"b\" };\n", 0);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		symbol = find_object(&unit, "names");
		CHECK(symbol != NULL);
		if (symbol != NULL && symbol->data != NULL) {
			CHECK_U64(symbol->size, 16);
			CHECK_U64(symbol->data->bytes.length, 16);
		}

		fe_test_close(&unit);
	}

	/* A wide string literal is an object of its own elements, as wide as they are. */
	status = fe_test_open(&unit, "x86_64", "static int *pw = L\"ab\";\n", 0);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(unit.diag.error_count, 0);
		symbol = find_object(&unit, "pw");
		CHECK(symbol != NULL);
		if (symbol != NULL && symbol->data != NULL && symbol->data->relocs.count == 1) {
			reloc = zc_vec_at(&symbol->data->relocs, 0);
			pointee = ir_symbol_at(&unit.module, reloc->symbol);
			CHECK_U64(pointee->size, 12);
			CHECK_U64(pointee->align, 4);
			CHECK_U64(pointee->data->bytes.length, 12);
			CHECK_U64(pointee->data->bytes.data[4], 0x62);
		}

		fe_test_close(&unit);
	}

	status = fe_test_open(&unit, "x86_64", "static char *names[] = { \"a\", \"b\" };\n", 0);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		symbol = find_object(&unit, "names");
		/* The strings are internal, read only and hold what was written. */
		if (symbol != NULL && symbol->data != NULL && symbol->data->relocs.count == 2) {
			reloc = zc_vec_at(&symbol->data->relocs, 1);
			pointee = ir_symbol_at(&unit.module, reloc->symbol);
			CHECK_U64(pointee->string_literal, 1);
			CHECK_U64(pointee->read_only, 1);
			CHECK_U64(pointee->linkage, IR_LINK_INTERNAL);
			CHECK_U64(pointee->size, 2);
			CHECK_U64(pointee->data->bytes.length, 2);
			CHECK_U64(pointee->data->bytes.data[0], 0x62);
			CHECK_U64(pointee->data->bytes.data[1], 0);
		}

		fe_test_close(&unit);
	}

	/* A static object of a block gets a numbered name, and a pointer to another static of the block points at that name. */
	status = fe_test_open(&unit, "x86_64", "int fn(void)\n{\n\tstatic int cnt;\n\tstatic int *pc = &cnt;\n\treturn 0;\n}\n", 0);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(unit.diag.error_count, 0);
		symbol = find_object(&unit, "pc.1");
		CHECK(symbol != NULL);
		if (symbol != NULL && symbol->data != NULL && symbol->data->relocs.count == 1) {
			reloc = zc_vec_at(&symbol->data->relocs, 0);
			pointee = ir_symbol_at(&unit.module, reloc->symbol);
			CHECK_STR(pointee->name, "cnt.0");
			CHECK_U64(pointee->linkage, IR_LINK_INTERNAL);
		}

		fe_test_close(&unit);
	}

	/* A static object of a block with no initializer is defined as zeros where it is declared, under a name of its own in each block. */
	status = fe_test_open(&unit, "x86_64", "int one(void) { static int n; static char buf[20]; static const int k; return 0; }\nint two(void) { static int n; extern int ex; return 0; }\nstatic int tentative;\n", 0);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(unit.diag.error_count, 0);
		symbol = find_object(&unit, "n.0");
		CHECK(symbol != NULL);
		if (symbol != NULL) {
			CHECK_U64(symbol->defined, 1);
			CHECK_U64(symbol->size, 4);
			CHECK_U64(symbol->align, 4);
			CHECK_U64(symbol->linkage, IR_LINK_INTERNAL);
			CHECK_U64(symbol->data->bytes.length, 0);
		}

		symbol = find_object(&unit, "buf.1");
		CHECK(symbol != NULL);
		if (symbol != NULL) {
			CHECK_U64(symbol->defined, 1);
			CHECK_U64(symbol->size, 20);
			CHECK_U64(symbol->align, 16);
		}

		symbol = find_object(&unit, "k.2");
		CHECK(symbol != NULL);
		if (symbol != NULL) {
			CHECK_U64(symbol->defined, 1);
			CHECK_U64(symbol->read_only, 1);
		}

		symbol = find_object(&unit, "n.3");
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK_U64(symbol->defined, 1);

		/* A block's extern declaration defines nothing; neither does a tentative definition at file scope, which the end of the unit completes. */
		symbol = find_object(&unit, "ex");
		CHECK(symbol == NULL);
		symbol = find_object(&unit, "tentative");
		CHECK(symbol == NULL);
		fe_test_close(&unit);
	}

	/* The same object is not defined when the unit is only parsed or has no code generation. */
	status = fe_test_open(&unit, "x86_64", "int one(void) { static int n; return 0; }\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(unit.diag.error_count, 0);
		symbol = find_object(&unit, "n.0");
		CHECK(symbol == NULL);
		fe_test_close(&unit);
	}
}

/* Checks init errors. */
static void
test_init_errors(void)
{
	struct fe_test_unit unit;
	const struct ir_symbol *symbol;
	int status;

	/* More than one initializer for a scalar, and braces around braces. */
	check_errors("x86_64", "static int x = { 1, 2 };\n", 0, 1, 0);
	check_errors("x86_64", "static int y = { { 1 } };\n", 0, 0, 1);
	check_errors("x86_64", "static int y = { 1, };\n", 0, 0, 0);

	/* A static object needs constants, however deep, and the error does not spread to the next declaration. */
	check_errors("x86_64", "int v;\nstatic int w = v;\n", 0, 1, 0);
	check_errors("x86_64", "int v;\nstatic int a2[2] = { 1, v };\n", 0, 1, 0);
	check_errors("x86_64", "int v;\nstatic int bad = v;\nstatic int good = 3;\n", 0, 1, 0);
	check_errors("x86_64", "static int bad = { 1, 2 };\nstatic int good = 3;\n", 0, 1, 0);

	/* An automatic aggregate takes non-constants as an extension that -pedantic mentions once. */
	check_errors("x86_64", "void f(int v) { int a[1] = { v }; int b[2] = { v, v + 1 }; }\n", 0, 0, 0);
	check_errors("x86_64", "void f(int v) { int a[1] = { v }; int b[2] = { v, v + 1 }; }\n", FE_TEST_PEDANTIC, 0, 1);

	/* An automatic scalar takes any expression, and an automatic structure takes one of its own type. */
	check_errors("x86_64", "int g(void);\nvoid f(void) { int a = g(); struct S { int a; } t = { 1 }; struct S u = t; }\n", FE_TEST_PEDANTIC, 0, 0);

	/* The wrong kinds of initializer: an expression for an array, a number for a structure, a structure of another type. */
	check_errors("x86_64", "int t[2] = 5;\n", 0, 1, 0);
	check_errors("x86_64", "struct S { int a; };\nstatic struct S s1 = 3;\n", 0, 1, 0);
	check_errors("x86_64", "struct S { int a; };\nstruct T { int a; };\nvoid f(struct T t) { struct S s = t; }\n", 0, 1, 0);
	check_errors("x86_64", "struct S { int a; };\nstruct S s0;\nstatic struct S s3 = s0;\n", 0, 1, 0);

	/* More initializers than members. */
	check_errors("x86_64", "static struct { int a; } e1 = { 1, 2 };\n", 0, 1, 0);
	check_errors("x86_64", "static struct { int a; int :4; } e2 = { 1, 2 };\n", 0, 1, 0);

	/* A broken expression is reported once. */
	check_errors("x86_64", "static int bad = 1 +;\n", 0, 1, 0);
	check_errors("x86_64", "static int arr[3] = { 1, +, 3 };\n", 0, 1, 0);

	/* A pointer in an integer that is too narrow, a difference of addresses, and an address of an automatic object are not constants. */
	check_errors("x86_64", "static int arr[4];\nstatic int n = (int)&arr[1];\n", 0, 1, 0);
	check_errors("x86_64", "static int arr[4];\nstatic long dd = (long)&arr[2] - (long)&arr[0];\n", 0, 1, 0);
	check_errors("x86_64", "void g2(void) { int x; static int *p = &x; }\n", 0, 1, 0);

	/* An array initialized without its length and without elements has no length. */
	check_errors("x86_64", "static int none[] = { };\n", 0, 1, 0);

	/* An object defined twice is reported once, by the declaration. */
	check_errors("x86_64", "int d = 1;\nint d = 2;\n", 0, 1, 0);

	/* After a failed initializer the next declarator of the same declaration is still read and defined. */
	status = fe_test_open(&unit, "x86_64", "static int bad[2] = 5, ok = 4;\nstatic int after = 6;\n", 0);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(unit.diag.error_count, 1);
		symbol = find_object(&unit, "ok");
		CHECK(symbol != NULL);
		if (symbol != NULL && symbol->data != NULL) {
			CHECK_U64(symbol->data->bytes.length, 4);
			CHECK_U64(symbol->data->bytes.data[0], 4);
		}

		symbol = find_object(&unit, "after");
		CHECK(symbol != NULL);
		fe_test_close(&unit);
	}
}

/* Checks init flexible. */
static void
test_init_flexible(void)
{
	/* A flexible array member takes no initializer; an unnamed member is initialized as any other. */
	check_images("x86_64", flexible_cases, ZC_COUNTOF(flexible_cases));

	/* An initializer for the flexible member is one too many. */
	check_errors("x86_64", "struct D { int n; char name[]; };\nstatic struct D e = { 3, \"x\" };\n", 0, 1, 0);
	check_errors("x86_64", "struct D { int n; char name[]; };\nstatic struct D e = { 3, { 1, 2 } };\n", 0, 1, 0);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_init_scalars();
	test_init_arrays();
	test_init_brace_elision();
	test_init_strings();
	test_init_unions();
	test_init_bitfields();
	test_init_static_relocs();
	test_init_target_images();
	test_init_errors();
	test_init_flexible();
	test_init_deep();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_init");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}

/*
 * Checks a struct a hundred levels deep whose first scalar is given
 * without the braces of the levels between.
 */
static void
test_init_deep(void)
{
	char source[8192];
	size_t used;
	unsigned level;

	/* Each level holds the one before it. */
	used = (size_t)snprintf(source, sizeof(source), "struct s0 { int x; };\n");
	for (level = 1; level <= 100U; level++)
		used += (size_t)snprintf(source + used, sizeof(source) - used, "struct s%u { struct s%u m; };\n", level, level - 1U);

	snprintf(source + used, sizeof(source) - used, "struct s100 v = { 1 };\n");
	check_errors("x86_64", source, 0, 0, 0);
}
