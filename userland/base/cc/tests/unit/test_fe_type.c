/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of types and layout.
 *
 * Every expected value is worked out by hand from C90 6.1.2.5, 6.1.2.6,
 * 6.2.1.1, 6.2.1.5, 6.3.2.2 and 6.5.4.3, and from the layout rules of the
 * three psABIs (the offset of a member is the lowest one that has its
 * alignment; a bit-field lives in a unit of its declared type).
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
 * The names of the three targets, which share one layout of the types in
 * these tests except where a test says otherwise.
 */
static const char *const target_names[] = { "x86_64", "arm64", "riscv64" };

/*
 * The text of the last type written by print_of, kept so a check can compare it
 * with a string; it is overwritten by the next call.
 */
static char printed_text[512];

/*
 * What each target's psABI gives for the structs whose alignment an unnamed or
 * zero-width bit-field may decide, in the order of target_names: {char c; int
 * :4;} (unnamed), {char a; int :0; char b;} (zero width) and {char a; int :4;
 * short n:3;} (mixed).  Only arm64 lets the unnamed int's alignment of 4 count.
 */
static const unsigned unnamed_size[] = { 2, 4, 2 };
static const unsigned unnamed_align[] = { 1, 4, 1 };
static const unsigned zero_width_size[] = { 5, 8, 5 };
static const unsigned zero_width_align[] = { 1, 4, 1 };
static const unsigned mixed_size[] = { 2, 4, 2 };
static const unsigned mixed_align[] = { 2, 4, 2 };

/* union {char c; int :4;}: the same rule for a union. */
static const unsigned union_unnamed_size[] = { 1, 4, 1 };
static const unsigned union_unnamed_align[] = { 1, 4, 1 };

/* {char c; long long :0; char d;}: the zero width moves d to the next multiple of long long's alignment, and only arm64 lets that alignment count. */
static const unsigned long_zero_size[] = { 9, 16, 9 };
static const unsigned long_zero_align[] = { 1, 8, 1 };

/*
 * The six integer types left after the integral promotions, in the order the
 * usual arithmetic conversion tables below are indexed by.
 */
static const enum fe_type_kind arith_kinds[6] = {
	FE_TY_INT, FE_TY_UINT, FE_TY_LONG, FE_TY_ULONG, FE_TY_LLONG, FE_TY_ULLONG
};

/*
 * The common type of every ordered pair of arith_kinds on an LP64 target
 * (long is 64 bits wide, so long holds every unsigned int and long long does
 * not hold every unsigned long), worked out by hand from C99 6.3.1.8.
 */
static const enum fe_type_kind arith_lp64[6][6] = {
	{ FE_TY_INT, FE_TY_UINT, FE_TY_LONG, FE_TY_ULONG, FE_TY_LLONG, FE_TY_ULLONG },
	{ FE_TY_UINT, FE_TY_UINT, FE_TY_LONG, FE_TY_ULONG, FE_TY_LLONG, FE_TY_ULLONG },
	{ FE_TY_LONG, FE_TY_LONG, FE_TY_LONG, FE_TY_ULONG, FE_TY_LLONG, FE_TY_ULLONG },
	{ FE_TY_ULONG, FE_TY_ULONG, FE_TY_ULONG, FE_TY_ULONG, FE_TY_ULLONG, FE_TY_ULLONG },
	{ FE_TY_LLONG, FE_TY_LLONG, FE_TY_LLONG, FE_TY_ULLONG, FE_TY_LLONG, FE_TY_ULLONG },
	{ FE_TY_ULLONG, FE_TY_ULLONG, FE_TY_ULLONG, FE_TY_ULLONG, FE_TY_ULLONG, FE_TY_ULLONG }
};

/*
 * The same on an ILP32 target (long is 32 bits wide as int is, so unsigned int
 * and long give unsigned long and long long holds every unsigned long).  Only
 * the pairs (unsigned int, long) and (unsigned long, long long) differ from LP64.
 */
static const enum fe_type_kind arith_ilp32[6][6] = {
	{ FE_TY_INT, FE_TY_UINT, FE_TY_LONG, FE_TY_ULONG, FE_TY_LLONG, FE_TY_ULLONG },
	{ FE_TY_UINT, FE_TY_UINT, FE_TY_ULONG, FE_TY_ULONG, FE_TY_LLONG, FE_TY_ULLONG },
	{ FE_TY_LONG, FE_TY_ULONG, FE_TY_LONG, FE_TY_ULONG, FE_TY_LLONG, FE_TY_ULLONG },
	{ FE_TY_ULONG, FE_TY_ULONG, FE_TY_ULONG, FE_TY_ULONG, FE_TY_LLONG, FE_TY_ULLONG },
	{ FE_TY_LLONG, FE_TY_LLONG, FE_TY_LLONG, FE_TY_LLONG, FE_TY_LLONG, FE_TY_ULLONG },
	{ FE_TY_ULLONG, FE_TY_ULLONG, FE_TY_ULLONG, FE_TY_ULLONG, FE_TY_ULLONG, FE_TY_ULLONG }
};

/* The targets the usual arithmetic conversion tables are checked on, and which table each follows (1 for ILP32). */
static const struct {
	const char *name;
	int ilp32;
} arith_targets[] = {
	{ "x86_64", 0 }, { "arm64", 0 }, { "riscv64", 0 }, { "ppc64", 0 },
	{ "i386", 1 }, { "ppc32", 1 }, { "m68k", 1 }
};

static int open_unit(struct fe_test_unit *unit, const char *target);
static const struct fe_type *basic(struct fe_test_unit *unit, enum fe_type_kind kind);
static void set_member(struct fe_member *member, const char *name, const struct fe_type *type);
static void set_bitfield(struct fe_member *member, const char *name, const struct fe_type *type, unsigned width);
static struct fe_record *build_record_with(struct fe_test_unit *unit, enum fe_type_kind kind, const char *tag, const struct fe_member *members, unsigned count, int packed, unsigned forced_align, int *status);
static struct fe_record *build_record(struct fe_test_unit *unit, enum fe_type_kind kind, const char *tag, const struct fe_member *members, unsigned count);
static void check_size(struct fe_test_unit *unit, const struct fe_type *type, uint64_t size, unsigned align);
static void check_layout(const struct fe_record *record, uint64_t size, unsigned align);
static void check_member(const struct fe_record *record, unsigned index, uint64_t offset, unsigned bit_offset);
static const struct fe_type *make_function(struct fe_test_unit *unit, const struct fe_type *ret, const struct fe_type *const *types, unsigned count, int prototyped, int variadic, int old_style);
static const char *print_of(const struct fe_type *type);
static void check_leaf(const struct ir_agg *agg, unsigned index, uint64_t offset, enum ir_type type);
static void check_bit_leaf(const struct ir_agg *agg, unsigned index, uint64_t offset, enum ir_type type, unsigned bit_bytes);
static void check_bit(const struct fe_record *record, unsigned index, uint64_t offset, unsigned bit_offset, unsigned unit_bytes);
static unsigned pick(unsigned kind, unsigned i386, unsigned ppc32, unsigned ppc64, unsigned m68k);
static const struct fe_type *aligned_copy(struct fe_test_unit *unit, const struct fe_type *type, unsigned align);

/* Opens a unit with no source for target, which is the context the types are made in. */
static int
open_unit(
	struct fe_test_unit *unit,
	const char *target)
{
	int status;

	/* The unit has a context, a module and the target's basic types. */
	status = fe_test_open(unit, target, "", 0);
	CHECK_I64(status, 0);

	/* Succeeded: whether the unit opened. */
	return status;
}

/* Returns the shared basic type of kind. */
static const struct fe_type *
basic(
	struct fe_test_unit *unit,
	enum fe_type_kind kind)
{
	const struct fe_type *type;

	/* The type comes from the unit's context. */
	type = fe_type_basic(&unit->ctx, kind);

	/* Succeeded: the shared node. */
	return type;
}

/* Fills a plain member. */
static void
set_member(
	struct fe_member *member,
	const char *name,
	const struct fe_type *type)
{
	/* Everything not named is zero. */
	memset(member, 0, sizeof(*member));
	member->name = name;
	member->type = type;
}

/* Fills a bit-field member. */
static void
set_bitfield(
	struct fe_member *member,
	const char *name,
	const struct fe_type *type,
	unsigned width)
{
	/* A bit-field is a member with a width. */
	set_member(member, name, type);
	member->is_bitfield = 1;
	member->bit_width = width;
}

/* Makes and completes a record, reporting the completion status. */
static struct fe_record *
build_record_with(
	struct fe_test_unit *unit,
	enum fe_type_kind kind,
	const char *tag,
	const struct fe_member *members,
	unsigned count,
	int packed,
	unsigned forced_align,
	int *status)
{
	struct fe_record *record;

	/* The tag information is made first so that the attributes can be set. */
	record = fe_record_new(&unit->ctx, kind, tag, NULL);
	record->packed = packed;
	record->forced_align = forced_align;
	*status = fe_record_complete(&unit->ctx, record, members, count);

	/* Succeeded: the record. */
	return record;
}

/* Makes and completes a record that must lay out without a diagnostic. */
static struct fe_record *
build_record(
	struct fe_test_unit *unit,
	enum fe_type_kind kind,
	const char *tag,
	const struct fe_member *members,
	unsigned count)
{
	struct fe_record *record;
	int status;

	/* A plain record has no attributes. */
	record = build_record_with(unit, kind, tag, members, count, 0, 0, &status);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(unit), 0);

	/* Succeeded: the record. */
	return record;
}

/* Checks the size and the alignment of a type. */
static void
check_size(
	struct fe_test_unit *unit,
	const struct fe_type *type,
	uint64_t size,
	unsigned align)
{
	CHECK_U64(fe_type_size(&unit->ctx, type, NULL), size);
	CHECK_U64(fe_type_align(&unit->ctx, type), align);
}

/* Checks the size and the alignment of a record. */
static void
check_layout(
	const struct fe_record *record,
	uint64_t size,
	unsigned align)
{
	CHECK_I64(record->complete, 1);
	CHECK_U64(record->size, size);
	CHECK_U64(record->align, align);
}

/* Checks the place of a member. */
static void
check_member(
	const struct fe_record *record,
	unsigned index,
	uint64_t offset,
	unsigned bit_offset)
{
	CHECK_U64(record->members[index].offset, offset);
	CHECK_U64(record->members[index].bit_offset, bit_offset);
}

/* Makes a function type with the given parameter types. */
static const struct fe_type *
make_function(
	struct fe_test_unit *unit,
	const struct fe_type *ret,
	const struct fe_type *const *types,
	unsigned count,
	int prototyped,
	int variadic,
	int old_style)
{
	struct fe_func_info *info;
	struct fe_param *params;
	unsigned index;

	/* The parameter part lives in the unit's arena like the types. */
	info = zc_arena_alloc(&unit->ctx.arena, sizeof(*info), 8);
	params = zc_arena_alloc(&unit->ctx.arena, (size_t)count * sizeof(*params), 8);
	for (index = 0; index < count; index++)
		params[index].type = types[index];

	info->prototyped = prototyped;
	info->variadic = variadic;
	info->old_style = old_style;
	info->param_count = count;
	info->params = params;

	/* Succeeded: the function type. */
	return fe_type_function(&unit->ctx, ret, info);
}

/* Writes a type in words and returns the text, which the next call overwrites. */
static const char *
print_of(
	const struct fe_type *type)
{
	struct zc_buf out;

	/* The text is followed by a NUL that is not counted. */
	zc_buf_init(&out);
	fe_type_print(type, &out);
	CHECK_U64(out.data[out.length], 0);
	CHECK(out.length < sizeof(printed_text));
	memcpy(printed_text, out.data, out.length + 1);
	zc_buf_free(&out);

	/* Succeeded: the text. */
	return printed_text;
}

/* Checks one leaf of an aggregate layout that is not a bit-field. */
static void
check_leaf(
	const struct ir_agg *agg,
	unsigned index,
	uint64_t offset,
	enum ir_type type)
{
	check_bit_leaf(agg, index, offset, type, 0);
}

/* Checks one leaf of an aggregate layout, with the bytes of a bit-field's bits (0 for another leaf). */
static void
check_bit_leaf(
	const struct ir_agg *agg,
	unsigned index,
	uint64_t offset,
	enum ir_type type,
	unsigned bit_bytes)
{
	CHECK(index < agg->leaf_count);
	if (index >= agg->leaf_count)
		return;

	CHECK_U64(agg->leaves[index].offset, offset);
	CHECK_U64(agg->leaves[index].type, type);
	CHECK_U64(agg->leaves[index].bit_bytes, bit_bytes);
}

/* Returns a copy of a type that asks for an alignment, as a typedef with an aligned attribute does. */
static const struct fe_type *
aligned_copy(
	struct fe_test_unit *unit,
	const struct fe_type *type,
	unsigned align)
{
	struct fe_type *copy;

	/* A qualified copy is a fresh node; the copy is made plain again and given the alignment. */
	copy = zc_arena_alloc(&unit->ctx.arena, sizeof(*copy), 8);
	*copy = *type;
	copy->forced_align = align;

	/* Succeeded: the aligned type. */
	return copy;
}

/* Checks type sizes. */
static void
test_type_sizes(void)
{
	struct fe_test_unit unit;
	const struct fe_type *type;
	const struct fe_type *element;
	const struct fe_type *other;
	struct fe_record *record;
	unsigned index;

	/* The sizes and alignments of the basic types: the same on the three targets, LP64. */
	for (index = 0; index < ZC_COUNTOF(target_names); index++) {
		open_unit(&unit, target_names[index]);
		check_size(&unit, basic(&unit, FE_TY_BOOL), 1, 1);
		check_size(&unit, basic(&unit, FE_TY_CHAR), 1, 1);
		check_size(&unit, basic(&unit, FE_TY_SCHAR), 1, 1);
		check_size(&unit, basic(&unit, FE_TY_UCHAR), 1, 1);
		check_size(&unit, basic(&unit, FE_TY_SHORT), 2, 2);
		check_size(&unit, basic(&unit, FE_TY_USHORT), 2, 2);
		check_size(&unit, basic(&unit, FE_TY_INT), 4, 4);
		check_size(&unit, basic(&unit, FE_TY_UINT), 4, 4);
		check_size(&unit, basic(&unit, FE_TY_LONG), 8, 8);
		check_size(&unit, basic(&unit, FE_TY_ULONG), 8, 8);
		check_size(&unit, basic(&unit, FE_TY_LLONG), 8, 8);
		check_size(&unit, basic(&unit, FE_TY_ULLONG), 8, 8);
		check_size(&unit, basic(&unit, FE_TY_FLOAT), 4, 4);
		check_size(&unit, basic(&unit, FE_TY_DOUBLE), 8, 8);
		check_size(&unit, basic(&unit, FE_TY_LDOUBLE), 16, 16);
		check_size(&unit, basic(&unit, FE_TY_COMPLEX_FLOAT), 8, 4);
		check_size(&unit, basic(&unit, FE_TY_COMPLEX_DOUBLE), 16, 8);
		check_size(&unit, basic(&unit, FE_TY_COMPLEX_LDOUBLE), 32, 16);

		/* A pointer is 8 bytes whatever it points to. */
		type = fe_type_pointer(&unit.ctx, basic(&unit, FE_TY_CHAR));
		check_size(&unit, type, 8, 8);

		/* An array is its length times its element, with the element's alignment. */
		type = fe_type_array(&unit.ctx, basic(&unit, FE_TY_INT), 10, 1);
		check_size(&unit, type, 40, 4);
		type = fe_type_array(&unit.ctx, basic(&unit, FE_TY_CHAR), 3, 1);
		check_size(&unit, type, 3, 1);
		element = fe_type_array(&unit.ctx, basic(&unit, FE_TY_INT), 3, 1);
		type = fe_type_array(&unit.ctx, element, 2, 1);
		check_size(&unit, type, 24, 4);
		type = fe_type_array(&unit.ctx, basic(&unit, FE_TY_DOUBLE), 0, 1);
		check_size(&unit, type, 0, 8);

		/* An enumeration has the size of int once its list has been seen. */
		record = fe_record_new(&unit.ctx, FE_TY_ENUM, "E", NULL);
		CHECK_I64(fe_type_is_complete(record->type), 0);
		CHECK_U64(fe_type_size(&unit.ctx, record->type, NULL), 1);
		CHECK_U64(fe_test_error_count(&unit), 1);
		CHECK_I64(fe_test_diag_contains(&unit, "'enum E'"), 1);
		record->complete = 1;
		CHECK_I64(fe_type_is_complete(record->type), 1);
		check_size(&unit, record->type, 4, 4);

		fe_test_close(&unit);
	}

	/* A qualified type has the size of the plain one. */
	open_unit(&unit, "x86_64");
	type = fe_type_qualified(&unit.ctx, basic(&unit, FE_TY_LONG), FE_QUAL_CONST | FE_QUAL_VOLATILE);
	check_size(&unit, type, 8, 8);

	/* An alignment asked for on a typedef replaces the alignment, lower or higher as in GCC, and not the size. */
	type = aligned_copy(&unit, basic(&unit, FE_TY_INT), 16);
	check_size(&unit, type, 4, 16);
	type = aligned_copy(&unit, basic(&unit, FE_TY_LONG), 2);
	check_size(&unit, type, 8, 2);
	type = fe_type_aligned(&unit.ctx, fe_type_qualified(&unit.ctx, basic(&unit, FE_TY_LONG), FE_QUAL_CONST), 32);
	check_size(&unit, type, 8, 32);
	check_size(&unit, type->unqualified, 8, 32);
	CHECK_U64(type->quals, FE_QUAL_CONST);
	CHECK_U64(type->unqualified->quals, 0);

	/* A type without a size is reported, and 1 is returned so that translation goes on. */
	CHECK_U64(fe_test_error_count(&unit), 0);
	CHECK_U64(fe_type_size(&unit.ctx, basic(&unit, FE_TY_VOID), NULL), 1);
	CHECK_U64(fe_test_error_count(&unit), 1);
	CHECK_I64(fe_test_diag_contains(&unit, "size of incomplete type 'void' is not known"), 1);

	type = fe_type_array(&unit.ctx, basic(&unit, FE_TY_INT), 0, 0);
	CHECK_I64(fe_type_is_complete(type), 0);
	CHECK_U64(fe_type_size(&unit.ctx, type, NULL), 1);
	CHECK_U64(fe_test_error_count(&unit), 2);
	CHECK_I64(fe_test_diag_contains(&unit, "'array[] of int'"), 1);

	record = fe_record_new(&unit.ctx, FE_TY_STRUCT, "S", NULL);
	CHECK_U64(fe_type_size(&unit.ctx, record->type, NULL), 1);
	CHECK_U64(fe_test_error_count(&unit), 3);
	CHECK_I64(fe_test_diag_contains(&unit, "'struct S'"), 1);

	type = make_function(&unit, basic(&unit, FE_TY_INT), NULL, 0, 1, 0, 0);
	CHECK_U64(fe_type_size(&unit.ctx, type, NULL), 1);
	CHECK_U64(fe_test_error_count(&unit), 4);
	CHECK_I64(fe_test_diag_contains(&unit, "size of function type"), 1);

	/* An array too big for 64 bits is reported, not wrapped. */
	other = fe_type_array(&unit.ctx, basic(&unit, FE_TY_LONG), (uint64_t)1 << 61, 1);
	CHECK_U64(fe_type_size(&unit.ctx, other, NULL), 1);
	CHECK_U64(fe_test_error_count(&unit), 5);
	CHECK_I64(fe_test_diag_contains(&unit, "is too large"), 1);
	fe_test_close(&unit);

	/* The classification of the kinds. */
	open_unit(&unit, "x86_64");
	CHECK_I64(fe_type_is_integer(basic(&unit, FE_TY_BOOL)), 1);
	CHECK_I64(fe_type_is_integer(basic(&unit, FE_TY_ULLONG)), 1);
	CHECK_I64(fe_type_is_integer(basic(&unit, FE_TY_FLOAT)), 0);
	CHECK_I64(fe_type_is_integer(basic(&unit, FE_TY_VOID)), 0);
	record = fe_record_new(&unit.ctx, FE_TY_ENUM, "E", NULL);
	CHECK_I64(fe_type_is_integer(record->type), 1);
	CHECK_I64(fe_type_is_arithmetic(record->type), 1);
	CHECK_I64(fe_type_is_arithmetic(basic(&unit, FE_TY_LDOUBLE)), 1);
	CHECK_I64(fe_type_is_arithmetic(fe_type_pointer(&unit.ctx, basic(&unit, FE_TY_INT))), 0);
	CHECK_I64(fe_type_is_scalar(fe_type_pointer(&unit.ctx, basic(&unit, FE_TY_INT))), 1);
	CHECK_I64(fe_type_is_scalar(basic(&unit, FE_TY_DOUBLE)), 1);
	CHECK_I64(fe_type_is_scalar(fe_type_array(&unit.ctx, basic(&unit, FE_TY_INT), 2, 1)), 0);
	CHECK_I64(fe_type_is_scalar(basic(&unit, FE_TY_VOID)), 0);
	CHECK_I64(fe_type_is_object(basic(&unit, FE_TY_VOID)), 1);
	type = make_function(&unit, basic(&unit, FE_TY_INT), NULL, 0, 0, 0, 0);
	CHECK_I64(fe_type_is_object(type), 0);
	CHECK_I64(fe_type_is_complete(type), 0);
	CHECK_I64(fe_type_is_complete(basic(&unit, FE_TY_VOID)), 0);
	CHECK_I64(fe_type_is_complete(basic(&unit, FE_TY_INT)), 1);
	CHECK_I64(fe_type_is_complex(basic(&unit, FE_TY_COMPLEX_DOUBLE)), 1);
	CHECK_I64(fe_type_is_complex(basic(&unit, FE_TY_DOUBLE)), 0);

	/* The integer conversion rank. */
	CHECK_U64(fe_type_rank(basic(&unit, FE_TY_BOOL)), 0);
	CHECK_U64(fe_type_rank(basic(&unit, FE_TY_CHAR)), 1);
	CHECK_U64(fe_type_rank(basic(&unit, FE_TY_UCHAR)), 1);
	CHECK_U64(fe_type_rank(basic(&unit, FE_TY_SHORT)), 2);
	CHECK_U64(fe_type_rank(basic(&unit, FE_TY_INT)), 3);
	CHECK_U64(fe_type_rank(basic(&unit, FE_TY_UINT)), 3);
	CHECK_U64(fe_type_rank(record->type), 3);
	CHECK_U64(fe_type_rank(basic(&unit, FE_TY_LONG)), 4);
	CHECK_U64(fe_type_rank(basic(&unit, FE_TY_ULONG)), 4);
	CHECK_U64(fe_type_rank(basic(&unit, FE_TY_LLONG)), 5);
	CHECK_U64(fe_type_rank(basic(&unit, FE_TY_ULLONG)), 5);

	/* Plain char is signed on x86_64 only; the other targets' psABIs make it unsigned. */
	CHECK_I64(fe_type_is_signed(&unit.ctx, basic(&unit, FE_TY_CHAR)), 1);
	CHECK_I64(fe_type_is_signed(&unit.ctx, basic(&unit, FE_TY_SCHAR)), 1);
	CHECK_I64(fe_type_is_signed(&unit.ctx, basic(&unit, FE_TY_UCHAR)), 0);
	CHECK_I64(fe_type_is_signed(&unit.ctx, basic(&unit, FE_TY_BOOL)), 0);
	CHECK_I64(fe_type_is_signed(&unit.ctx, basic(&unit, FE_TY_UINT)), 0);
	CHECK_I64(fe_type_is_signed(&unit.ctx, basic(&unit, FE_TY_LLONG)), 1);
	CHECK_I64(fe_type_is_signed(&unit.ctx, record->type), 1);
	CHECK_I64(fe_type_is_signed(&unit.ctx, basic(&unit, FE_TY_DOUBLE)), 1);
	CHECK_I64(fe_type_is_signed(&unit.ctx, fe_type_pointer(&unit.ctx, basic(&unit, FE_TY_INT))), 0);
	fe_test_close(&unit);

	open_unit(&unit, "arm64");
	CHECK_I64(fe_type_is_signed(&unit.ctx, basic(&unit, FE_TY_CHAR)), 0);
	fe_test_close(&unit);

	open_unit(&unit, "riscv64");
	CHECK_I64(fe_type_is_signed(&unit.ctx, basic(&unit, FE_TY_CHAR)), 0);
	fe_test_close(&unit);

	/* wchar_t is a signed int on x86_64 and riscv64, an unsigned int on arm64. */
	open_unit(&unit, "x86_64");
	CHECK(unit.ctx.wchar_type == basic(&unit, FE_TY_INT));
	CHECK(unit.ctx.size_type == basic(&unit, FE_TY_ULONG));
	CHECK(unit.ctx.ptrdiff_type == basic(&unit, FE_TY_LONG));
	fe_test_close(&unit);
	open_unit(&unit, "arm64");
	CHECK(unit.ctx.wchar_type == basic(&unit, FE_TY_UINT));
	fe_test_close(&unit);
	open_unit(&unit, "riscv64");
	CHECK(unit.ctx.wchar_type == basic(&unit, FE_TY_INT));
	fe_test_close(&unit);
}

/* Checks type struct layout. */
static void
test_type_struct_layout(void)
{
	struct fe_test_unit unit;
	struct fe_member members[4];
	struct fe_record *record;
	struct fe_record *inner;
	struct fe_record *outer;
	const struct fe_member *found;
	const struct fe_type *type;
	uint64_t offset;
	unsigned index;
	int status;

	/* The layout of aggregates is the same on the three targets. */
	for (index = 0; index < ZC_COUNTOF(target_names); index++) {
		open_unit(&unit, target_names[index]);

		/* {char c; int i;}: i follows 3 bytes of padding. */
		set_member(&members[0], "c", basic(&unit, FE_TY_CHAR));
		set_member(&members[1], "i", basic(&unit, FE_TY_INT));
		record = build_record(&unit, FE_TY_STRUCT, "A", members, 2);
		check_layout(record, 8, 4);
		check_member(record, 0, 0, 0);
		check_member(record, 1, 4, 0);
		CHECK_U64(record->member_count, 2);
		CHECK_I64(fe_type_is_complete(record->type), 1);
		check_size(&unit, record->type, 8, 4);

		/* {char a; double d; char b;}: 0, 8, 16, and the size is padded to a multiple of 8. */
		set_member(&members[0], "a", basic(&unit, FE_TY_CHAR));
		set_member(&members[1], "d", basic(&unit, FE_TY_DOUBLE));
		set_member(&members[2], "b", basic(&unit, FE_TY_CHAR));
		record = build_record(&unit, FE_TY_STRUCT, "B", members, 3);
		check_layout(record, 24, 8);
		check_member(record, 0, 0, 0);
		check_member(record, 1, 8, 0);
		check_member(record, 2, 16, 0);

		/* {char c;}: 1 byte, alignment 1. */
		set_member(&members[0], "c", basic(&unit, FE_TY_CHAR));
		record = build_record(&unit, FE_TY_STRUCT, "C", members, 1);
		check_layout(record, 1, 1);

		/* union {char c[5]; int i;}: every member at 0, the size padded to int's alignment. */
		type = fe_type_array(&unit.ctx, basic(&unit, FE_TY_CHAR), 5, 1);
		set_member(&members[0], "c", type);
		set_member(&members[1], "i", basic(&unit, FE_TY_INT));
		record = build_record(&unit, FE_TY_UNION, "U", members, 2);
		check_layout(record, 8, 4);
		check_member(record, 0, 0, 0);
		check_member(record, 1, 0, 0);

		/* union {char c[9]; double d;}: 9 rounded up to 16. */
		type = fe_type_array(&unit.ctx, basic(&unit, FE_TY_CHAR), 9, 1);
		set_member(&members[0], "c", type);
		set_member(&members[1], "d", basic(&unit, FE_TY_DOUBLE));
		record = build_record(&unit, FE_TY_UNION, "V", members, 2);
		check_layout(record, 16, 8);

		/* A struct inside a struct: {char a; struct {char x; short y;} s; char b;}. */
		set_member(&members[0], "x", basic(&unit, FE_TY_CHAR));
		set_member(&members[1], "y", basic(&unit, FE_TY_SHORT));
		inner = build_record(&unit, FE_TY_STRUCT, "I", members, 2);
		check_layout(inner, 4, 2);
		check_member(inner, 1, 2, 0);
		set_member(&members[0], "a", basic(&unit, FE_TY_CHAR));
		set_member(&members[1], "s", inner->type);
		set_member(&members[2], "b", basic(&unit, FE_TY_CHAR));
		outer = build_record(&unit, FE_TY_STRUCT, "O", members, 3);
		check_layout(outer, 8, 2);
		check_member(outer, 1, 2, 0);
		check_member(outer, 2, 6, 0);

		/* An array member takes the element's alignment: {char c; short s[3];}. */
		type = fe_type_array(&unit.ctx, basic(&unit, FE_TY_SHORT), 3, 1);
		set_member(&members[0], "c", basic(&unit, FE_TY_CHAR));
		set_member(&members[1], "s", type);
		record = build_record(&unit, FE_TY_STRUCT, "D", members, 2);
		check_layout(record, 8, 2);
		check_member(record, 1, 2, 0);

		/* A pointer is 8 bytes aligned to 8. */
		set_member(&members[0], "c", basic(&unit, FE_TY_CHAR));
		set_member(&members[1], "p", fe_type_pointer(&unit.ctx, basic(&unit, FE_TY_CHAR)));
		record = build_record(&unit, FE_TY_STRUCT, "P", members, 2);
		check_layout(record, 16, 8);
		check_member(record, 1, 8, 0);

		/* A long double is 16 bytes aligned to 16. */
		set_member(&members[0], "c", basic(&unit, FE_TY_CHAR));
		set_member(&members[1], "l", basic(&unit, FE_TY_LDOUBLE));
		record = build_record(&unit, FE_TY_STRUCT, "L", members, 2);
		check_layout(record, 32, 16);
		check_member(record, 1, 16, 0);

		/* Looking a member up by name gives its place. */
		set_member(&members[0], "c", basic(&unit, FE_TY_CHAR));
		set_member(&members[1], "i", basic(&unit, FE_TY_INT));
		record = build_record(&unit, FE_TY_STRUCT, "F", members, 2);
		found = fe_record_find_member(record, "i", &offset);
		CHECK(found == &record->members[1]);
		CHECK_U64(offset, 4);
		found = fe_record_find_member(record, "none", &offset);
		CHECK(found == NULL);

		fe_test_close(&unit);
	}

	/* A const member, directly, through an array and through a nested struct, makes the struct not assignable. */
	open_unit(&unit, "x86_64");
	set_member(&members[0], "a", basic(&unit, FE_TY_INT));
	record = build_record(&unit, FE_TY_STRUCT, "N", members, 1);
	CHECK_I64(record->has_const_member, 0);

	set_member(&members[0], "a", fe_type_qualified(&unit.ctx, basic(&unit, FE_TY_INT), FE_QUAL_CONST));
	record = build_record(&unit, FE_TY_STRUCT, "K", members, 1);
	CHECK_I64(record->has_const_member, 1);

	type = fe_type_array(&unit.ctx, fe_type_qualified(&unit.ctx, basic(&unit, FE_TY_INT), FE_QUAL_CONST), 2, 1);
	set_member(&members[0], "a", type);
	inner = build_record(&unit, FE_TY_STRUCT, "J", members, 1);
	CHECK_I64(inner->has_const_member, 1);
	set_member(&members[0], "x", basic(&unit, FE_TY_INT));
	set_member(&members[1], "in", inner->type);
	outer = build_record(&unit, FE_TY_STRUCT, "M", members, 2);
	CHECK_I64(outer->has_const_member, 1);
	CHECK_I64(outer->has_flexible_member, 0);

	/* A volatile member alone does not. */
	set_member(&members[0], "a", fe_type_qualified(&unit.ctx, basic(&unit, FE_TY_INT), FE_QUAL_VOLATILE));
	record = build_record(&unit, FE_TY_STRUCT, "W", members, 1);
	CHECK_I64(record->has_const_member, 0);
	fe_test_close(&unit);

	/* A struct with no named member is refused, once. */
	open_unit(&unit, "x86_64");
	set_bitfield(&members[0], NULL, basic(&unit, FE_TY_INT), 3);
	record = build_record_with(&unit, FE_TY_STRUCT, "Z", members, 1, 0, 0, &status);
	CHECK_I64(status, -1);
	CHECK_U64(fe_test_error_count(&unit), 1);
	CHECK_I64(fe_test_diag_contains(&unit, "struct has no named members"), 1);

	/* A member of incomplete type is refused. */
	inner = fe_record_new(&unit.ctx, FE_TY_STRUCT, "Inc", NULL);
	set_member(&members[0], "m", inner->type);
	record = build_record_with(&unit, FE_TY_STRUCT, "Y", members, 1, 0, 0, &status);
	CHECK_I64(status, -1);
	CHECK_U64(fe_test_error_count(&unit), 2);
	CHECK_I64(fe_test_diag_contains(&unit, "field 'm' has incomplete type"), 1);

	/* A member of function type is refused. */
	type = make_function(&unit, basic(&unit, FE_TY_INT), NULL, 0, 1, 0, 0);
	set_member(&members[0], "f", type);
	record = build_record_with(&unit, FE_TY_UNION, "X", members, 1, 0, 0, &status);
	CHECK_I64(status, -1);
	CHECK_U64(fe_test_error_count(&unit), 3);
	CHECK_I64(fe_test_diag_contains(&unit, "field 'f' has function type"), 1);

	/* A union with no member at all is refused too. */
	record = build_record_with(&unit, FE_TY_UNION, "Empty", members, 0, 0, 0, &status);
	CHECK_I64(status, -1);
	CHECK_I64(fe_test_diag_contains(&unit, "union has no named members"), 1);
	fe_test_close(&unit);
}

/* Checks type bitfield layout. */
static void
test_type_bitfield_layout(void)
{
	struct fe_test_unit unit;
	struct fe_member members[4];
	struct fe_record *record;
	const struct fe_type *plain_int;
	const struct fe_type *plain_uint;
	const struct fe_type *plain_char;
	unsigned index;
	int status;

	for (index = 0; index < ZC_COUNTOF(target_names); index++) {
		open_unit(&unit, target_names[index]);
		plain_int = basic(&unit, FE_TY_INT);
		plain_uint = basic(&unit, FE_TY_UINT);
		plain_char = basic(&unit, FE_TY_CHAR);

		/* {unsigned a:3; unsigned b:5; unsigned c:30;}: a and b share the first unit; c would cross it, so it starts the next. */
		set_bitfield(&members[0], "a", plain_uint, 3);
		set_bitfield(&members[1], "b", plain_uint, 5);
		set_bitfield(&members[2], "c", plain_uint, 30);
		record = build_record(&unit, FE_TY_STRUCT, "A", members, 3);
		check_layout(record, 8, 4);
		check_member(record, 0, 0, 0);
		check_member(record, 1, 0, 3);
		check_member(record, 2, 4, 0);

		/* {char c; int x:8;}: x is bits 8 to 15 of the unit that holds c, but c is another memory location, so x has the unit of 1 byte at offset 1. */
		set_member(&members[0], "c", plain_char);
		set_bitfield(&members[1], "x", plain_int, 8);
		record = build_record(&unit, FE_TY_STRUCT, "B", members, 2);
		check_layout(record, 4, 4);
		check_member(record, 1, 1, 0);

		/* {int a:1; int :0; int b:1;}: the zero width moves b to the next int. */
		set_bitfield(&members[0], "a", plain_int, 1);
		set_bitfield(&members[1], NULL, plain_int, 0);
		set_bitfield(&members[2], "b", plain_int, 1);
		record = build_record(&unit, FE_TY_STRUCT, "C", members, 3);
		check_layout(record, 8, 4);
		check_member(record, 0, 0, 0);
		check_member(record, 2, 4, 0);

		/* {char c; int :4;}: the unnamed int gives its alignment to the struct on arm64 only (AAPCS64 10.1.8; the x86_64 psABI says it does not, the riscv64 psABI is silent). */
		set_member(&members[0], "c", plain_char);
		set_bitfield(&members[1], NULL, plain_int, 4);
		record = build_record(&unit, FE_TY_STRUCT, "D", members, 2);
		check_member(record, 1, 0, 8);
		check_layout(record, unnamed_size[index], unnamed_align[index]);

		/* {char a; int :0; char b;}: b moves to offset 4; the zero width gives int's alignment to the struct on arm64 only. */
		set_member(&members[0], "a", plain_char);
		set_bitfield(&members[1], NULL, plain_int, 0);
		set_member(&members[2], "b", plain_char);
		record = build_record(&unit, FE_TY_STRUCT, "E", members, 3);
		check_member(record, 2, 4, 0);
		check_layout(record, zero_width_size[index], zero_width_align[index]);

		/* A named and an unnamed bit-field mixed: {char a; int :4; short n:3;}, n is bits 12 to 14 of the short unit that starts at bit 0, which covers a, so n has the unit of 1 byte at offset 1, at bit 4. */
		set_member(&members[0], "a", plain_char);
		set_bitfield(&members[1], NULL, plain_int, 4);
		set_bitfield(&members[2], "n", basic(&unit, FE_TY_SHORT), 3);
		record = build_record(&unit, FE_TY_STRUCT, "Mix", members, 3);
		check_member(record, 1, 0, 8);
		check_member(record, 2, 1, 4);
		check_layout(record, mixed_size[index], mixed_align[index]);

		/* The named one first: {short n:3; char :0; char b;}, b at 1; the char container of the zero width adds nothing to short's alignment. */
		set_bitfield(&members[0], "n", basic(&unit, FE_TY_SHORT), 3);
		set_bitfield(&members[1], NULL, plain_char, 0);
		set_member(&members[2], "b", plain_char);
		record = build_record(&unit, FE_TY_STRUCT, "Mix2", members, 3);
		check_member(record, 2, 1, 0);
		check_layout(record, 2, 2);

		/* A named int bit-field after an unnamed char one: {char :2; int x:3;}, x in the int unit at bit 2; every target gives the struct int's alignment. */
		set_bitfield(&members[0], NULL, plain_char, 2);
		set_bitfield(&members[1], "x", plain_int, 3);
		record = build_record(&unit, FE_TY_STRUCT, "Mix3", members, 2);
		check_member(record, 1, 0, 2);
		check_layout(record, 4, 4);

		/* {char c; long long :0; char d;}: d moves to offset 8. */
		set_member(&members[0], "c", plain_char);
		set_bitfield(&members[1], NULL, basic(&unit, FE_TY_LLONG), 0);
		set_member(&members[2], "d", plain_char);
		record = build_record(&unit, FE_TY_STRUCT, "LZ", members, 3);
		check_member(record, 2, 8, 0);
		check_layout(record, long_zero_size[index], long_zero_align[index]);

		/* union {char c; int :4;}: the unnamed int gives its alignment to the union on arm64 only. */
		set_member(&members[0], "c", plain_char);
		set_bitfield(&members[1], NULL, plain_int, 4);
		record = build_record(&unit, FE_TY_UNION, "UN", members, 2);
		check_layout(record, union_unnamed_size[index], union_unnamed_align[index]);

		/* {char c:3; char d:6;}: d would cross the end of its byte, so it starts the next byte. */
		set_bitfield(&members[0], "c", plain_char, 3);
		set_bitfield(&members[1], "d", plain_char, 6);
		record = build_record(&unit, FE_TY_STRUCT, "F", members, 2);
		check_layout(record, 2, 1);
		check_member(record, 0, 0, 0);
		check_member(record, 1, 1, 0);

		/* {short a:9; short b:9;}: 9 + 9 does not fit 16 bits. */
		set_bitfield(&members[0], "a", basic(&unit, FE_TY_SHORT), 9);
		set_bitfield(&members[1], "b", basic(&unit, FE_TY_SHORT), 9);
		record = build_record(&unit, FE_TY_STRUCT, "G", members, 2);
		check_layout(record, 4, 2);
		check_member(record, 1, 2, 0);

		/* {long x:40; char y;}: y follows the 5 bytes x uses; the struct has the alignment of long. */
		set_bitfield(&members[0], "x", basic(&unit, FE_TY_LONG), 40);
		set_member(&members[1], "y", plain_char);
		record = build_record(&unit, FE_TY_STRUCT, "H", members, 2);
		check_layout(record, 8, 8);
		check_member(record, 0, 0, 0);
		check_member(record, 1, 5, 0);

		/* {int a:31; int b:2;}: b would cross bit 32. */
		set_bitfield(&members[0], "a", plain_int, 31);
		set_bitfield(&members[1], "b", plain_int, 2);
		record = build_record(&unit, FE_TY_STRUCT, "I", members, 2);
		check_layout(record, 8, 4);
		check_member(record, 1, 4, 0);

		/* {int a; char b:3; char c:5;}: the two bit-fields fill one byte after a. */
		set_member(&members[0], "a", plain_int);
		set_bitfield(&members[1], "b", plain_char, 3);
		set_bitfield(&members[2], "c", plain_char, 5);
		record = build_record(&unit, FE_TY_STRUCT, "J", members, 3);
		check_layout(record, 8, 4);
		check_member(record, 1, 4, 0);
		check_member(record, 2, 4, 3);

		/* {_Bool f:1; int g:1;}: g sits in the unit of f's byte, at bit 1. */
		set_bitfield(&members[0], "f", basic(&unit, FE_TY_BOOL), 1);
		set_bitfield(&members[1], "g", plain_int, 1);
		record = build_record(&unit, FE_TY_STRUCT, "K", members, 2);
		check_layout(record, 4, 4);
		check_member(record, 1, 0, 1);

		/* {unsigned a:20; unsigned b:20;}: b cannot straddle bit 32. */
		set_bitfield(&members[0], "a", plain_uint, 20);
		set_bitfield(&members[1], "b", plain_uint, 20);
		record = build_record(&unit, FE_TY_STRUCT, "L", members, 2);
		check_layout(record, 8, 4);
		check_member(record, 1, 4, 0);

		/* A bit-field in a union starts at bit 0 of offset 0; its size is the bytes of its bits, its alignment its type's. */
		set_bitfield(&members[0], "a", plain_int, 3);
		set_member(&members[1], "b", plain_char);
		record = build_record(&unit, FE_TY_UNION, "M", members, 2);
		check_layout(record, 4, 4);
		check_member(record, 0, 0, 0);

		/* A bit-field wider than its type is refused. */
		set_bitfield(&members[0], "w", plain_char, 9);
		record = build_record_with(&unit, FE_TY_STRUCT, "N", members, 1, 0, 0, &status);
		CHECK_I64(status, -1);
		CHECK_I64(fe_test_diag_contains(&unit, "exceeds its type"), 1);

		fe_test_close(&unit);
	}
}

/* Checks the place of a bit-field: the byte offset and the bit position of its unit, and the size of the unit. */
static void
check_bit(
	const struct fe_record *record,
	unsigned index,
	uint64_t offset,
	unsigned bit_offset,
	unsigned unit_bytes)
{
	CHECK_U64(record->members[index].offset, offset);
	CHECK_U64(record->members[index].bit_offset, bit_offset);
	CHECK_U64(record->members[index].bit_unit, unit_bytes);
}

/* Returns the value for the target of a kind: 0 i386, 1 ppc32, 2 ppc64, 3 m68k. */
static unsigned
pick(
	unsigned kind,
	unsigned i386,
	unsigned ppc32,
	unsigned ppc64,
	unsigned m68k)
{
	/* The four values are in the order of the kinds. */
	if (kind == 0)
		return i386;

	if (kind == 1)
		return ppc32;

	if (kind == 2)
		return ppc64;

	return m68k;
}

/* The types a target gives size_t and ptrdiff_t: the unsigned and signed types of 8 bytes (long) on LP64 and 4 bytes (int) on ILP32. */
static void
test_type_size_types(void)
{
	static const char *const names[] = { "x86_64", "arm64", "riscv64", "i386", "ppc32", "ppc64", "m68k" };
	static const enum fe_type_kind size_kinds[] = { FE_TY_ULONG, FE_TY_ULONG, FE_TY_ULONG, FE_TY_UINT, FE_TY_UINT, FE_TY_ULONG, FE_TY_UINT };
	static const enum fe_type_kind diff_kinds[] = { FE_TY_LONG, FE_TY_LONG, FE_TY_LONG, FE_TY_INT, FE_TY_INT, FE_TY_LONG, FE_TY_INT };
	static const unsigned sizes[] = { 8, 8, 8, 4, 4, 8, 4 };
	static const unsigned aligns[] = { 8, 8, 8, 4, 4, 8, 2 };
	struct fe_test_unit unit;
	struct zc_buf type_text;
	struct zc_buf diagnostics;
	unsigned index;
	int status;

	for (index = 0; index < ZC_COUNTOF(names); index++) {
		open_unit(&unit, names[index]);
		CHECK_U64(unit.ctx.size_type->kind, size_kinds[index]);
		CHECK_U64(unit.ctx.ptrdiff_type->kind, diff_kinds[index]);
		check_size(&unit, unit.ctx.size_type, sizes[index], aligns[index]);
		check_size(&unit, unit.ctx.ptrdiff_type, sizes[index], aligns[index]);
		check_size(&unit, fe_type_pointer(&unit.ctx, basic(&unit, FE_TY_VOID)), sizes[index], aligns[index]);
		CHECK_U64(fe_type_ir(&unit.ctx, unit.ctx.size_type), sizes[index] == 8 ? IR_I64 : IR_I32);
		fe_test_close(&unit);

		/* sizeof gives size_t and the difference of two pointers gives ptrdiff_t. */
		zc_buf_init(&type_text);
		zc_buf_init(&diagnostics);
		status = fe_test_expr_type(names[index], "", "sizeof(int)", &type_text, &diagnostics);
		CHECK_I64(status, 0);
		zc_buf_putc(&type_text, 0);
		CHECK_STR((const char *)type_text.data, sizes[index] == 8 ? "unsigned long" : "unsigned int");
		zc_buf_free(&type_text);
		zc_buf_free(&diagnostics);

		zc_buf_init(&type_text);
		zc_buf_init(&diagnostics);
		status = fe_test_expr_type(names[index], "char *p; char *q;", "p - q", &type_text, &diagnostics);
		CHECK_I64(status, 0);
		zc_buf_putc(&type_text, 0);
		CHECK_STR((const char *)type_text.data, sizes[index] == 8 ? "long" : "int");
		zc_buf_free(&type_text);
		zc_buf_free(&diagnostics);
	}
}

/*
 * Bit-field positions on i386 (little endian), ppc32, ppc64 and m68k (big endian), with every value worked out by hand.
 *
 * bit_offset counts from the least significant bit of the unit's value.  A
 * little endian target gives out bits from the least significant end, so the
 * first field is at 0.  A big endian target gives them out from the most
 * significant end, so the field at bit position start (from the top) of a
 * unit of 8 * U bits and width w is at 8 * U - start - w.  m68k lets a field
 * lie in any window of its type's size that starts at a multiple of the
 * type's alignment (2, or 1 for char); the unit it reads and writes is the
 * smallest of 1, 2, 4 and 8 bytes that covers the bytes the field touches,
 * ending at the field's last byte unless that goes before the struct.
 */
static void
test_type_bitfield_targets(void)
{
	static const char *const names[] = { "i386", "ppc32", "ppc64", "m68k" };
	struct fe_test_unit unit;
	struct fe_member members[4];
	struct fe_record *record;
	const struct fe_type *plain_int;
	const struct fe_type *plain_uint;
	const struct fe_type *plain_char;
	const struct fe_type *plain_short;
	const struct fe_type *ull;
	const struct ir_agg *agg;
	unsigned kind;
	int status;

	for (kind = 0; kind < ZC_COUNTOF(names); kind++) {
		open_unit(&unit, names[kind]);
		plain_int = basic(&unit, FE_TY_INT);
		plain_uint = basic(&unit, FE_TY_UINT);
		plain_char = basic(&unit, FE_TY_CHAR);
		plain_short = basic(&unit, FE_TY_SHORT);
		ull = basic(&unit, FE_TY_ULLONG);

		/* {unsigned a:3; b:5; c:30}: a and b share a unit.  Big endian: 32 - 0 - 3 = 29, 32 - 3 - 5 = 24, c in the next unit 32 - 0 - 30 = 2.  m68k: a and b in byte 0 (8 - 0 - 3 = 5, 8 - 3 - 5 = 0); c does not fit the window [0, 32) from bit 8, so starts at bit 16 (byte 2) and the unit is the 4 bytes 2..5 (2). */
		set_bitfield(&members[0], "a", plain_uint, 3);
		set_bitfield(&members[1], "b", plain_uint, 5);
		set_bitfield(&members[2], "c", plain_uint, 30);
		record = build_record(&unit, FE_TY_STRUCT, "A", members, 3);
		check_layout(record, pick(kind, 8, 8, 8, 6), pick(kind, 4, 4, 4, 2));
		check_bit(record, 0, 0, pick(kind, 0, 29, 29, 5), pick(kind, 4, 4, 4, 1));
		check_bit(record, 1, 0, pick(kind, 3, 24, 24, 0), pick(kind, 4, 4, 4, 1));
		check_bit(record, 2, pick(kind, 4, 4, 4, 2), pick(kind, 0, 2, 2, 2), 4);

		/* {char c; int x:8}: x is bits 8 to 15 of the unit, but c is another memory location, so every target gives x the unit of 1 byte at offset 1, at bit 0 (on m68k the struct is 2 bytes). */
		set_member(&members[0], "c", plain_char);
		set_bitfield(&members[1], "x", plain_int, 8);
		record = build_record(&unit, FE_TY_STRUCT, "B", members, 2);
		check_layout(record, pick(kind, 4, 4, 4, 2), pick(kind, 4, 4, 4, 2));
		check_bit(record, 1, 1, 0, 1);

		/* {short a:9; short b:9}: b does not fit 16 bits, so it starts the second short.  Big endian: 16 - 0 - 9 = 7 for both. */
		set_bitfield(&members[0], "a", plain_short, 9);
		set_bitfield(&members[1], "b", plain_short, 9);
		record = build_record(&unit, FE_TY_STRUCT, "C", members, 2);
		check_layout(record, 4, 2);
		check_bit(record, 0, 0, pick(kind, 0, 7, 7, 7), 2);
		check_bit(record, 1, 2, pick(kind, 0, 7, 7, 7), 2);

		/* {int a; char b:3; char c:5}: b and c fill the byte after a.  Big endian: 8 - 0 - 3 = 5 and 8 - 3 - 5 = 0.  m68k: the struct holds an int, so its alignment is 2 and its size 6. */
		set_member(&members[0], "a", plain_int);
		set_bitfield(&members[1], "b", plain_char, 3);
		set_bitfield(&members[2], "c", plain_char, 5);
		record = build_record(&unit, FE_TY_STRUCT, "D", members, 3);
		check_layout(record, pick(kind, 8, 8, 8, 6), pick(kind, 4, 4, 4, 2));
		check_bit(record, 1, 4, pick(kind, 0, 5, 5, 5), 1);
		check_bit(record, 2, 4, pick(kind, 3, 0, 0, 0), 1);

		/* {unsigned a:17; b:17}: i386 and ppc put b in a second unit.  Big endian: 32 - 17 = 15 for each.  m68k: b in the window that starts at byte 2 (bits 16 to 48); it touches bytes 2 to 4, so the unit is the 4 bytes 1..4 and b is at 32 - 9 - 17 = 6; a touches bytes 0 to 2, so its 4-byte unit starts at 0 and a is at 32 - 0 - 17 = 15; the struct is 6 bytes. */
		set_bitfield(&members[0], "a", plain_uint, 17);
		set_bitfield(&members[1], "b", plain_uint, 17);
		record = build_record(&unit, FE_TY_STRUCT, "E", members, 2);
		check_layout(record, pick(kind, 8, 8, 8, 6), pick(kind, 4, 4, 4, 2));
		check_bit(record, 0, 0, pick(kind, 0, 15, 15, 15), 4);
		check_bit(record, 1, pick(kind, 4, 4, 4, 1), pick(kind, 0, 15, 15, 6), 4);

		/* {char c; unsigned a:31}: a does not fit the unit after c.  i386 and ppc: the next unit, byte 4 (big endian 32 - 31 = 1).  m68k: from bit 16, bytes 2..5, bit 1; 6 bytes. */
		set_member(&members[0], "c", plain_char);
		set_bitfield(&members[1], "a", plain_uint, 31);
		record = build_record(&unit, FE_TY_STRUCT, "F", members, 2);
		check_layout(record, pick(kind, 8, 8, 8, 6), pick(kind, 4, 4, 4, 2));
		check_bit(record, 1, pick(kind, 4, 4, 4, 2), pick(kind, 0, 1, 1, 1), 4);

		/* {short s; unsigned a:20}: i386 and ppc: byte 4 (big endian 32 - 20 = 12).  m68k: the window [16, 48) holds it from bit 16; it touches bytes 2..4 and a unit of 4 that ends at byte 4 would cover s, so the unit is bytes 2..5 and a is at 32 - 0 - 20 = 12; 6 bytes. */
		set_member(&members[0], "s", plain_short);
		set_bitfield(&members[1], "a", plain_uint, 20);
		record = build_record(&unit, FE_TY_STRUCT, "G", members, 2);
		check_layout(record, pick(kind, 8, 8, 8, 6), pick(kind, 4, 4, 4, 2));
		check_bit(record, 1, pick(kind, 4, 4, 4, 2), pick(kind, 0, 12, 12, 12), 4);

		/* {char x[3]; unsigned a:9}: i386 and ppc: byte 4 (big endian 32 - 9 = 23), 8 bytes.  m68k: bit 24 fits the window [16, 48); it touches bytes 3 and 4, so the unit is the 2 bytes 3..4 and a is at 16 - 0 - 9 = 7; 6 bytes. */
		set_member(&members[0], "x", fe_type_array(&unit.ctx, plain_char, 3, 1));
		set_bitfield(&members[1], "a", plain_uint, 9);
		record = build_record(&unit, FE_TY_STRUCT, "H", members, 2);
		check_layout(record, pick(kind, 8, 8, 8, 6), pick(kind, 4, 4, 4, 2));
		check_bit(record, 1, pick(kind, 4, 4, 4, 3), pick(kind, 0, 23, 23, 7), pick(kind, 4, 4, 4, 2));

		/* {unsigned a:3}: a 4-byte unit with a at 32 - 3 = 29 (big endian), and on m68k a 1-byte unit with a at 5 in a struct of 2 bytes (the window reaches past the struct). */
		set_bitfield(&members[0], "a", plain_uint, 3);
		record = build_record(&unit, FE_TY_STRUCT, "I", members, 1);
		check_layout(record, pick(kind, 4, 4, 4, 2), pick(kind, 4, 4, 4, 2));
		check_bit(record, 0, 0, pick(kind, 0, 29, 29, 5), pick(kind, 4, 4, 4, 1));
		agg = fe_type_agg(&unit.ctx, record->type);
		CHECK_U64(agg->leaf_count, 1);
		check_bit_leaf(agg, 0, 0, IR_I32, 1);

		/* {unsigned char a:3}: a byte with a at 8 - 3 = 5 (big endian), size 1. */
		set_bitfield(&members[0], "a", basic(&unit, FE_TY_UCHAR), 3);
		record = build_record(&unit, FE_TY_STRUCT, "J", members, 1);
		check_layout(record, 1, 1);
		check_bit(record, 0, 0, pick(kind, 0, 5, 5, 5), 1);

		/* {char c; unsigned :4; char d}: the unnamed field does not raise the alignment, so d is at 2 and the struct is 3 bytes of alignment 1. */
		set_member(&members[0], "c", plain_char);
		set_bitfield(&members[1], NULL, plain_uint, 4);
		set_member(&members[2], "d", plain_char);
		record = build_record(&unit, FE_TY_STRUCT, "K", members, 3);
		check_layout(record, 3, 1);
		check_member(record, 2, 2, 0);

		/* {char x; int :0; char y}: the zero width moves y to the next unit: byte 4, or byte 2 on m68k (the alignment of int is 2). */
		set_member(&members[0], "x", plain_char);
		set_bitfield(&members[1], NULL, plain_int, 0);
		set_member(&members[2], "y", plain_char);
		record = build_record(&unit, FE_TY_STRUCT, "L", members, 3);
		check_member(record, 2, pick(kind, 4, 4, 4, 2), 0);
		check_layout(record, pick(kind, 5, 5, 5, 3), 1);

		/* {char c; unsigned long long a:60}: ppc puts a in the next 8-byte unit (16 bytes, alignment 8, big endian 64 - 60 = 4).  i386 aligns long long to 4, and bits 8..68 lie within the window of 8 bytes that starts at the multiple of 4 at byte 4 (clang and gcc -m32 agree): the unit is bytes 4..11, 12 bytes, alignment 4.  m68k: bit 16 (the window [0, 64) does not hold bits 8..68), bytes 2..9, 64 - 0 - 60 = 4, 10 bytes. */
		set_member(&members[0], "c", plain_char);
		set_bitfield(&members[1], "a", ull, 60);
		record = build_record(&unit, FE_TY_STRUCT, "M", members, 2);
		check_layout(record, pick(kind, 12, 16, 16, 10), pick(kind, 4, 8, 8, 2));
		check_bit(record, 1, pick(kind, 4, 8, 8, 2), pick(kind, 0, 4, 4, 4), 8);

		/* {char c; long long :0; char d}: the zero width moves d to the next multiple of long long's alignment: byte 4 on i386 (alignment 4), byte 8 on ppc, byte 2 on m68k (alignment 2); no unnamed field gives its alignment to the struct. */
		set_member(&members[0], "c", plain_char);
		set_bitfield(&members[1], NULL, basic(&unit, FE_TY_LLONG), 0);
		set_member(&members[2], "d", plain_char);
		record = build_record(&unit, FE_TY_STRUCT, "LZ", members, 3);
		check_member(record, 2, pick(kind, 4, 8, 8, 2), 0);
		check_layout(record, pick(kind, 5, 9, 9, 3), 1);

		/* {int f:20; long long g:1}: g shares the first 4 bytes on i386 (a 1-byte unit at byte 2, bit 4) and on m68k (byte 2, 8 - 4 - 1 = 3), where the window of 8 bytes reaches past the struct; ppc keeps the whole 8-byte unit (big endian 64 - 20 - 1 = 43). */
		set_bitfield(&members[0], "f", plain_int, 20);
		set_bitfield(&members[1], "g", basic(&unit, FE_TY_LLONG), 1);
		record = build_record(&unit, FE_TY_STRUCT, "LG", members, 2);
		check_layout(record, pick(kind, 4, 8, 8, 4), pick(kind, 4, 8, 8, 2));
		check_bit(record, 1, pick(kind, 2, 0, 0, 2), pick(kind, 4, 43, 43, 3), pick(kind, 1, 8, 8, 1));

		/* {unsigned long long a:64}: 8 bytes, the whole unit, on every target. */
		set_bitfield(&members[0], "a", ull, 64);
		record = build_record(&unit, FE_TY_STRUCT, "O", members, 1);
		check_bit(record, 0, 0, 0, 8);

		/* A union starts its bit-field at the first bit of the unit: {unsigned a:3; char b} is 4 bytes with a at 29 (big endian), and on m68k 2 bytes with a 1-byte unit at 5. */
		set_bitfield(&members[0], "a", plain_uint, 3);
		set_member(&members[1], "b", plain_char);
		record = build_record(&unit, FE_TY_UNION, "P", members, 2);
		check_layout(record, pick(kind, 4, 4, 4, 2), pick(kind, 4, 4, 4, 2));
		check_bit(record, 0, 0, pick(kind, 0, 29, 29, 5), pick(kind, 4, 4, 4, 1));

		/* {unsigned a:17; char c} in a union: a touches 3 bytes, so m68k reads 4 (32 - 17 = 15); size 4, alignment 2. */
		set_bitfield(&members[0], "a", plain_uint, 17);
		record = build_record(&unit, FE_TY_UNION, "Q", members, 2);
		check_layout(record, 4, pick(kind, 4, 4, 4, 2));
		check_bit(record, 0, 0, pick(kind, 0, 15, 15, 15), 4);

		/* {unsigned long long a:40}: 5 bytes.  m68k has no unit of 1, 2, 4 or 8 bytes that stays inside a 6-byte struct, so its unit of 8 reaches beyond and 6 bytes of it are read and written; the others place it in the unit of 8. */
		set_bitfield(&members[0], "a", ull, 40);
		record = build_record_with(&unit, FE_TY_STRUCT, "N", members, 1, 0, 0, &status);
		CHECK_I64(status, 0);
		check_layout(record, pick(kind, 8, 8, 8, 6), pick(kind, 4, 8, 8, 2));
		check_bit(record, 0, 0, pick(kind, 0, 24, 24, 24), 8);
		CHECK_U64(record->members[0].bit_avail, pick(kind, 0, 0, 0, 6));

		fe_test_close(&unit);
	}
}

/* Checks type packed aligned. */
static void
test_type_packed_aligned(void)
{
	struct fe_test_unit unit;
	struct fe_member members[3];
	struct fe_record *record;
	const struct fe_type *plain_int;
	const struct fe_type *plain_char;
	int status;

	open_unit(&unit, "x86_64");
	plain_int = basic(&unit, FE_TY_INT);
	plain_char = basic(&unit, FE_TY_CHAR);

	/* A packed {char c; int i;} has no padding: i at 1, size 5, alignment 1. */
	set_member(&members[0], "c", plain_char);
	set_member(&members[1], "i", plain_int);
	record = build_record_with(&unit, FE_TY_STRUCT, "A", members, 2, 1, 0, &status);
	CHECK_I64(status, 0);
	check_layout(record, 5, 1);
	check_member(record, 1, 1, 0);

	/* aligned(4) on the packed struct raises the alignment and pads the size. */
	record = build_record_with(&unit, FE_TY_STRUCT, "B", members, 2, 1, 4, &status);
	CHECK_I64(status, 0);
	check_layout(record, 8, 4);
	check_member(record, 1, 1, 0);

	/* aligned(2), which is less than the natural alignment, does not reduce it. */
	set_member(&members[0], "i", plain_int);
	record = build_record_with(&unit, FE_TY_STRUCT, "C", members, 1, 0, 2, &status);
	CHECK_I64(status, 0);
	check_layout(record, 4, 4);

	/* aligned(16) on a tag. */
	set_member(&members[0], "c", plain_char);
	record = build_record_with(&unit, FE_TY_STRUCT, "D", members, 1, 0, 16, &status);
	CHECK_I64(status, 0);
	check_layout(record, 16, 16);

	/* aligned(8) on a member raises the offset of that member and the alignment of the struct. */
	set_member(&members[0], "c", plain_char);
	set_member(&members[1], "i", plain_int);
	members[1].forced_align = 8;
	record = build_record_with(&unit, FE_TY_STRUCT, "E", members, 2, 0, 0, &status);
	CHECK_I64(status, 0);
	check_layout(record, 16, 8);
	check_member(record, 1, 8, 0);

	/* A member that is aligned inside a packed struct keeps the request: {char c; int i aligned(4)}. */
	members[1].forced_align = 4;
	record = build_record_with(&unit, FE_TY_STRUCT, "F", members, 2, 1, 0, &status);
	CHECK_I64(status, 0);
	check_layout(record, 8, 4);
	check_member(record, 1, 4, 0);

	/* A member whose type was given an alignment, as a typedef does. */
	set_member(&members[0], "c", plain_char);
	set_member(&members[1], "d", aligned_copy(&unit, plain_int, 8));
	record = build_record_with(&unit, FE_TY_STRUCT, "G", members, 2, 0, 0, &status);
	CHECK_I64(status, 0);
	check_layout(record, 16, 8);
	check_member(record, 1, 8, 0);

	/* A packed union has the alignment 1 and the size of its largest member. */
	set_member(&members[0], "c", plain_char);
	set_member(&members[1], "i", plain_int);
	record = build_record_with(&unit, FE_TY_UNION, "H", members, 2, 1, 0, &status);
	CHECK_I64(status, 0);
	check_layout(record, 4, 1);

	CHECK_U64(fe_test_error_count(&unit), 0);
	fe_test_close(&unit);
}

/* Checks the leaves of bit-fields whose unit holds bytes without their bits, as the x86_64 and RISC-V classifications see them. */
static void
test_type_bitfield_leaves(void)
{
	struct fe_test_unit unit;
	struct fe_member members[2];
	struct fe_record *record;
	const struct ir_agg *agg;
	int status;

	/* x86_64, packed {double d; unsigned x:24;}: 11 bytes; x's unit of 4 starts at byte 8, its bits in bytes 8-10, and 3 bytes of it lie before the end. */
	open_unit(&unit, "x86_64");
	set_member(&members[0], "d", basic(&unit, FE_TY_DOUBLE));
	set_bitfield(&members[1], "x", basic(&unit, FE_TY_UINT), 24);
	record = build_record_with(&unit, FE_TY_STRUCT, "S1", members, 2, 1, 0, &status);
	CHECK_I64(status, 0);
	check_layout(record, 11, 1);
	check_bit(record, 1, 8, 0, 4);
	CHECK_U64(record->members[1].bit_avail, 3);
	agg = fe_type_agg(&unit.ctx, record->type);
	CHECK_U64(agg->leaf_count, 2);
	check_leaf(agg, 0, 0, IR_F64);
	check_bit_leaf(agg, 1, 8, IR_I32, 3);

	/* packed {double d; unsigned long long x:40;}: the unit of 8 is at byte 5, the bits in bytes 8-12. */
	set_bitfield(&members[1], "x", basic(&unit, FE_TY_ULLONG), 40);
	record = build_record_with(&unit, FE_TY_STRUCT, "S5", members, 2, 1, 0, &status);
	CHECK_I64(status, 0);
	check_layout(record, 13, 1);
	agg = fe_type_agg(&unit.ctx, record->type);
	CHECK_U64(agg->leaf_count, 2);
	check_leaf(agg, 0, 0, IR_F64);
	check_bit_leaf(agg, 1, 8, IR_I64, 5);
	CHECK_U64(fe_test_error_count(&unit), 0);
	fe_test_close(&unit);

	/* riscv64, packed {float f; unsigned x:24;}: 7 bytes; x's unit of 4 is at byte 3, its bits in bytes 4-6. */
	open_unit(&unit, "riscv64");
	set_member(&members[0], "f", basic(&unit, FE_TY_FLOAT));
	set_bitfield(&members[1], "x", basic(&unit, FE_TY_UINT), 24);
	record = build_record_with(&unit, FE_TY_STRUCT, "T1", members, 2, 1, 0, &status);
	CHECK_I64(status, 0);
	check_layout(record, 7, 1);
	agg = fe_type_agg(&unit.ctx, record->type);
	CHECK_U64(agg->leaf_count, 2);
	check_leaf(agg, 0, 0, IR_F32);
	check_bit_leaf(agg, 1, 4, IR_I32, 3);

	/* packed {unsigned x:8; float f;}: x is byte 0, though its declared type would reach into the float. */
	set_bitfield(&members[0], "x", basic(&unit, FE_TY_UINT), 8);
	set_member(&members[1], "f", basic(&unit, FE_TY_FLOAT));
	record = build_record_with(&unit, FE_TY_STRUCT, "T2", members, 2, 1, 0, &status);
	CHECK_I64(status, 0);
	check_layout(record, 5, 1);
	agg = fe_type_agg(&unit.ctx, record->type);
	CHECK_U64(agg->leaf_count, 2);
	check_bit_leaf(agg, 0, 0, IR_I32, 1);
	check_leaf(agg, 1, 1, IR_F32);

	/* Not packed, {float f; unsigned long long x:24;}: x's unit of 8 is at byte 0, its bits in bytes 4-6. */
	set_member(&members[0], "f", basic(&unit, FE_TY_FLOAT));
	set_bitfield(&members[1], "x", basic(&unit, FE_TY_ULLONG), 24);
	record = build_record(&unit, FE_TY_STRUCT, "T3", members, 2);
	check_layout(record, 8, 8);
	agg = fe_type_agg(&unit.ctx, record->type);
	CHECK_U64(agg->leaf_count, 2);
	check_leaf(agg, 0, 0, IR_F32);
	check_bit_leaf(agg, 1, 4, IR_I64, 3);

	/* {float f; unsigned :4;}: the unnamed bit-field is an integer leaf on riscv64, over byte 4. */
	set_member(&members[0], "f", basic(&unit, FE_TY_FLOAT));
	set_bitfield(&members[1], NULL, basic(&unit, FE_TY_UINT), 4);
	record = build_record(&unit, FE_TY_STRUCT, "T4", members, 2);
	check_layout(record, 8, 4);
	agg = fe_type_agg(&unit.ctx, record->type);
	CHECK_U64(agg->leaf_count, 2);
	check_leaf(agg, 0, 0, IR_F32);
	check_bit_leaf(agg, 1, 4, IR_I32, 1);

	/* {float f; unsigned :0;}: a zero-width one is no leaf. */
	set_bitfield(&members[1], NULL, basic(&unit, FE_TY_UINT), 0);
	record = build_record(&unit, FE_TY_STRUCT, "T5", members, 2);
	check_layout(record, 4, 4);
	agg = fe_type_agg(&unit.ctx, record->type);
	CHECK_U64(agg->leaf_count, 1);
	check_leaf(agg, 0, 0, IR_F32);
	CHECK_U64(fe_test_error_count(&unit), 0);
	fe_test_close(&unit);
}

/* Checks the bit-fields of packed structs and unions on a little and a big endian target and on arm64. */
static void
test_type_packed_bitfield(void)
{
	struct fe_test_unit unit;
	struct fe_member members[3];
	struct fe_record *record;
	const struct ir_agg *agg;
	const struct fe_type *plain_uint;
	const struct fe_type *plain_char;
	int status;

	open_unit(&unit, "x86_64");
	plain_uint = basic(&unit, FE_TY_UINT);
	plain_char = basic(&unit, FE_TY_CHAR);

	/* {unsigned a:3, b:7, c:22}: 4 bytes, alignment 1; b touches bytes 0-1 (a unit of 2, bit 3), c bytes 1-3 (a unit of 4 at 0, bit 10). */
	set_bitfield(&members[0], "a", plain_uint, 3);
	set_bitfield(&members[1], "b", plain_uint, 7);
	set_bitfield(&members[2], "c", plain_uint, 22);
	record = build_record_with(&unit, FE_TY_STRUCT, "A", members, 3, 1, 0, &status);
	CHECK_I64(status, 0);
	check_layout(record, 4, 1);
	check_bit(record, 0, 0, 0, 1);
	check_bit(record, 1, 0, 3, 2);
	check_bit(record, 2, 0, 10, 4);

	/* {char c; unsigned a:7, b:2}: 3 bytes; b crosses into byte 2 and has a unit of 2 at byte 1; each bit-field is a leaf of its declared type over the bytes of its bits. */
	set_member(&members[0], "c", plain_char);
	set_bitfield(&members[1], "a", plain_uint, 7);
	set_bitfield(&members[2], "b", plain_uint, 2);
	record = build_record_with(&unit, FE_TY_STRUCT, "B", members, 3, 1, 0, &status);
	CHECK_I64(status, 0);
	check_layout(record, 3, 1);
	check_bit(record, 1, 1, 0, 1);
	check_bit(record, 2, 1, 7, 2);
	agg = fe_type_agg(&unit.ctx, record->type);
	CHECK_U64(agg->leaf_count, 3);
	check_leaf(agg, 0, 0, IR_I8);
	check_bit_leaf(agg, 1, 1, IR_I32, 1);
	check_bit_leaf(agg, 2, 1, IR_I32, 2);

	/* {unsigned a:3; int :0; unsigned b:3}: the zero width still moves b to byte 4, but gives no alignment; 5 bytes. */
	set_bitfield(&members[0], "a", plain_uint, 3);
	set_bitfield(&members[1], NULL, basic(&unit, FE_TY_INT), 0);
	set_bitfield(&members[2], "b", plain_uint, 3);
	record = build_record_with(&unit, FE_TY_STRUCT, "C", members, 3, 1, 0, &status);
	CHECK_I64(status, 0);
	check_layout(record, 5, 1);
	check_bit(record, 2, 4, 0, 1);

	/* {unsigned a:4, b:32}: b touches 5 bytes of a 5-byte struct, which no unit within it covers; its unit of 8 starts at byte 0 and 5 bytes of it lie within the struct. */
	set_bitfield(&members[0], "a", plain_uint, 4);
	set_bitfield(&members[1], "b", plain_uint, 32);
	record = build_record_with(&unit, FE_TY_STRUCT, "D", members, 2, 1, 0, &status);
	CHECK_I64(status, 0);
	check_layout(record, 5, 1);
	check_bit(record, 1, 0, 4, 8);
	CHECK_U64(record->members[1].bit_avail, 5);
	CHECK_U64(record->members[0].bit_avail, 0);
	agg = fe_type_agg(&unit.ctx, record->type);
	CHECK_U64(agg->leaf_count, 2);
	check_bit_leaf(agg, 1, 0, IR_I32, 5);

	/* {char c; long long b:40 packed; char e}: b touches bytes 1-5 of 7; its unit of 8 starts at byte 1 and 5 bytes of it, up to e, are read and written. */
	set_member(&members[0], "c", plain_char);
	set_bitfield(&members[1], "b", basic(&unit, FE_TY_LLONG), 40);
	members[1].is_packed = 1;
	set_member(&members[2], "e", plain_char);
	record = build_record_with(&unit, FE_TY_STRUCT, "D2", members, 3, 0, 0, &status);
	CHECK_I64(status, 0);
	check_layout(record, 7, 1);
	check_bit(record, 1, 1, 0, 8);
	CHECK_U64(record->members[1].bit_avail, 5);

	/* A packed union {unsigned a:20}: 3 bytes, a unit of 4 of which 3 bytes lie within the union. */
	set_bitfield(&members[0], "a", plain_uint, 20);
	record = build_record_with(&unit, FE_TY_UNION, "D3", members, 1, 1, 0, &status);
	CHECK_I64(status, 0);
	check_layout(record, 3, 1);
	check_bit(record, 0, 0, 0, 4);
	CHECK_U64(record->members[0].bit_avail, 3);
	CHECK_U64(fe_test_error_count(&unit), 0);

	/* A field that touches 9 bytes is still an error: {unsigned a:4; unsigned long long b:64}. */
	set_bitfield(&members[0], "a", plain_uint, 4);
	set_bitfield(&members[1], "b", basic(&unit, FE_TY_ULLONG), 64);
	record = build_record_with(&unit, FE_TY_STRUCT, "D4", members, 2, 1, 0, &status);
	CHECK_I64(fe_test_diag_contains(&unit, "spans 9 bytes"), 1);
	CHECK_U64(fe_test_error_count(&unit), 1);

	/* A packed union {unsigned a:3; unsigned short b:9}: 2 bytes, alignment 1, units of 1 and 2. */
	set_bitfield(&members[0], "a", plain_uint, 3);
	set_bitfield(&members[1], "b", basic(&unit, FE_TY_USHORT), 9);
	record = build_record_with(&unit, FE_TY_UNION, "E", members, 2, 1, 0, &status);
	CHECK_I64(status, 0);
	check_layout(record, 2, 1);
	check_bit(record, 0, 0, 0, 1);
	check_bit(record, 1, 0, 0, 2);
	fe_test_close(&unit);

	/* Big endian: the bits are given out from the most significant end, so b is 16 - 3 - 7 = 6 and c 32 - 10 - 22 = 0. */
	open_unit(&unit, "ppc32");
	plain_uint = basic(&unit, FE_TY_UINT);
	set_bitfield(&members[0], "a", plain_uint, 3);
	set_bitfield(&members[1], "b", plain_uint, 7);
	set_bitfield(&members[2], "c", plain_uint, 22);
	record = build_record_with(&unit, FE_TY_STRUCT, "F", members, 3, 1, 0, &status);
	CHECK_I64(status, 0);
	check_layout(record, 4, 1);
	check_bit(record, 0, 0, 5, 1);
	check_bit(record, 1, 0, 6, 2);
	check_bit(record, 2, 0, 0, 4);

	/* In memory order a is bits 0-2, b bits 3-9 and c bits 10-31, so their leaves are at bytes 0, 0 and 1. */
	agg = fe_type_agg(&unit.ctx, record->type);
	CHECK_U64(agg->leaf_count, 3);
	check_bit_leaf(agg, 0, 0, IR_I32, 1);
	check_bit_leaf(agg, 1, 0, IR_I32, 2);
	check_bit_leaf(agg, 2, 1, IR_I32, 3);
	CHECK_U64(fe_test_error_count(&unit), 0);

	/* {unsigned a:4, b:32}: b is bits 4-35 from the most significant end of a unit of 8, so 64 - 4 - 32 = 28, of which 5 bytes lie within the struct. */
	set_bitfield(&members[0], "a", plain_uint, 4);
	set_bitfield(&members[1], "b", plain_uint, 32);
	record = build_record_with(&unit, FE_TY_STRUCT, "F2", members, 2, 1, 0, &status);
	CHECK_I64(status, 0);
	check_layout(record, 5, 1);
	check_bit(record, 1, 0, 28, 8);
	CHECK_U64(record->members[1].bit_avail, 5);
	CHECK_U64(fe_test_error_count(&unit), 0);
	fe_test_close(&unit);

	/* arm64: a zero-width bit-field gives its type's alignment even in a packed struct or union, a named one does not. */
	open_unit(&unit, "arm64");
	plain_uint = basic(&unit, FE_TY_UINT);
	set_bitfield(&members[0], "a", plain_uint, 3);
	set_bitfield(&members[1], NULL, basic(&unit, FE_TY_INT), 0);
	set_bitfield(&members[2], "b", plain_uint, 3);
	record = build_record_with(&unit, FE_TY_STRUCT, "G", members, 3, 1, 0, &status);
	CHECK_I64(status, 0);
	check_layout(record, 8, 4);
	check_bit(record, 2, 4, 0, 1);
	record = build_record_with(&unit, FE_TY_STRUCT, "H", &members[2], 1, 1, 0, &status);
	CHECK_I64(status, 0);
	check_layout(record, 1, 1);
	record = build_record_with(&unit, FE_TY_UNION, "I", &members[1], 2, 1, 0, &status);
	CHECK_I64(status, 0);
	check_layout(record, 4, 4);
	CHECK_U64(fe_test_error_count(&unit), 0);
	fe_test_close(&unit);
}

/* Checks the place and the unit of the bit-fields that lie next to members that are not bit-fields, and across a zero width, on little and big endian targets. */
static void
test_type_bitfield_room(void)
{
	struct fe_test_unit unit;
	struct fe_member members[3];
	struct fe_record *record;
	const struct fe_type *plain_uint;
	const struct fe_type *plain_char;
	int status;

	open_unit(&unit, "x86_64");
	plain_uint = basic(&unit, FE_TY_UINT);
	plain_char = basic(&unit, FE_TY_CHAR);

	/* {char c; unsigned x:24;}: x is bits 8 to 31 of the unit of 4, which covers c; it starts at byte 1, and 3 bytes of its unit lie within the struct. */
	set_member(&members[0], "c", plain_char);
	set_bitfield(&members[1], "x", plain_uint, 24);
	record = build_record_with(&unit, FE_TY_STRUCT, "A", members, 2, 0, 0, &status);
	CHECK_I64(status, 0);
	check_layout(record, 4, 4);
	check_bit(record, 1, 1, 0, 4);
	CHECK_U64(record->members[1].bit_avail, 3);

	/* {char c; unsigned x:8; char d;}: x is byte 1, a unit of 1 byte. */
	set_bitfield(&members[1], "x", plain_uint, 8);
	set_member(&members[2], "d", plain_char);
	record = build_record_with(&unit, FE_TY_STRUCT, "B", members, 3, 0, 0, &status);
	CHECK_I64(status, 0);
	check_layout(record, 4, 4);
	check_bit(record, 1, 1, 0, 1);
	CHECK_U64(record->members[1].bit_avail, 0);

	/* {char c; unsigned x:16;}: x is bytes 1 and 2, a unit of 2 bytes that is not at a multiple of its size. */
	set_bitfield(&members[1], "x", plain_uint, 16);
	record = build_record_with(&unit, FE_TY_STRUCT, "C", members, 2, 0, 0, &status);
	CHECK_I64(status, 0);
	check_layout(record, 4, 4);
	check_bit(record, 1, 1, 0, 2);
	CHECK_U64(record->members[1].bit_avail, 0);

	/* {unsigned x:24; char d;}: x is bytes 0 to 2 of 4; the unit of 4 would cover d, so 3 bytes of it are read and written. */
	set_bitfield(&members[0], "x", plain_uint, 24);
	set_member(&members[1], "d", plain_char);
	record = build_record_with(&unit, FE_TY_STRUCT, "D", members, 2, 0, 0, &status);
	CHECK_I64(status, 0);
	check_layout(record, 4, 4);
	check_bit(record, 0, 0, 0, 4);
	CHECK_U64(record->members[0].bit_avail, 3);

	/* {unsigned a:3; unsigned b:5;}: both are in the unit of 4 and nothing else is, so the places stay. */
	set_bitfield(&members[0], "a", plain_uint, 3);
	set_bitfield(&members[1], "b", plain_uint, 5);
	record = build_record_with(&unit, FE_TY_STRUCT, "E", members, 2, 0, 0, &status);
	CHECK_I64(status, 0);
	check_layout(record, 4, 4);
	check_bit(record, 0, 0, 0, 4);
	check_bit(record, 1, 0, 3, 4);
	CHECK_U64(record->members[0].bit_avail, 0);
	CHECK_U64(record->members[1].bit_avail, 0);

	/* The same with the struct packed: {char c; unsigned x:24;} and {char c; unsigned x:24; char d;}, 4 and 5 bytes. */
	set_member(&members[0], "c", plain_char);
	set_bitfield(&members[1], "x", plain_uint, 24);
	record = build_record_with(&unit, FE_TY_STRUCT, "F", members, 2, 1, 0, &status);
	CHECK_I64(status, 0);
	check_layout(record, 4, 1);
	check_bit(record, 1, 1, 0, 4);
	CHECK_U64(record->members[1].bit_avail, 3);
	set_member(&members[2], "d", plain_char);
	record = build_record_with(&unit, FE_TY_STRUCT, "G", members, 3, 1, 0, &status);
	CHECK_I64(status, 0);
	check_layout(record, 5, 1);
	check_bit(record, 1, 1, 0, 4);
	CHECK_U64(record->members[1].bit_avail, 3);

	/* {unsigned short a:4; unsigned char :0; unsigned short b:4;}: the zero width separates a and b, so each has the byte of its own bits. */
	set_bitfield(&members[0], "a", basic(&unit, FE_TY_USHORT), 4);
	set_bitfield(&members[1], NULL, basic(&unit, FE_TY_UCHAR), 0);
	set_bitfield(&members[2], "b", basic(&unit, FE_TY_USHORT), 4);
	record = build_record_with(&unit, FE_TY_STRUCT, "Z", members, 3, 0, 0, &status);
	CHECK_I64(status, 0);
	check_layout(record, 2, 2);
	check_bit(record, 0, 0, 0, 1);
	check_bit(record, 2, 1, 0, 1);
	CHECK_U64(fe_test_error_count(&unit), 0);
	fe_test_close(&unit);

	/* ppc32, big endian: {char c; unsigned x:24;} has x at bits 8 to 31 from the top of the unit, so its unit of 4 starts at byte 1 and x is at 32 - 0 - 24 = 8 from the bottom. */
	open_unit(&unit, "ppc32");
	set_member(&members[0], "c", basic(&unit, FE_TY_CHAR));
	set_bitfield(&members[1], "x", basic(&unit, FE_TY_UINT), 24);
	record = build_record_with(&unit, FE_TY_STRUCT, "H", members, 2, 0, 0, &status);
	CHECK_I64(status, 0);
	check_layout(record, 4, 4);
	check_bit(record, 1, 1, 8, 4);
	CHECK_U64(record->members[1].bit_avail, 3);
	CHECK_U64(fe_test_error_count(&unit), 0);
	fe_test_close(&unit);

	/* m68k: the window of x starts at bit 8 and gives the same unit and bit position. */
	open_unit(&unit, "m68k");
	set_member(&members[0], "c", basic(&unit, FE_TY_CHAR));
	set_bitfield(&members[1], "x", basic(&unit, FE_TY_UINT), 24);
	record = build_record_with(&unit, FE_TY_STRUCT, "I", members, 2, 0, 0, &status);
	CHECK_I64(status, 0);
	check_layout(record, 4, 2);
	check_bit(record, 1, 1, 8, 4);
	CHECK_U64(record->members[1].bit_avail, 3);
	CHECK_U64(fe_test_error_count(&unit), 0);
	fe_test_close(&unit);
}

/* Checks type compatible. */
static void
test_type_compatible(void)
{
	struct fe_test_unit unit;
	struct fe_member members[1];
	struct fe_record *first;
	struct fe_record *second;
	struct fe_record *enumeration;
	const struct fe_type *plain_int;
	const struct fe_type *plain_char;
	const struct fe_type *const_int;
	const struct fe_type *left;
	const struct fe_type *right;
	const struct fe_type *types[3];
	const struct fe_type *left_types[3];

	open_unit(&unit, "x86_64");
	plain_int = basic(&unit, FE_TY_INT);
	plain_char = basic(&unit, FE_TY_CHAR);
	const_int = fe_type_qualified(&unit.ctx, plain_int, FE_QUAL_CONST);

	/* The same basic kind is compatible; different kinds are not, even at the same size. */
	CHECK_I64(fe_type_compatible(plain_int, plain_int), 1);
	CHECK_I64(fe_type_compatible(plain_int, basic(&unit, FE_TY_UINT)), 0);
	CHECK_I64(fe_type_compatible(plain_int, basic(&unit, FE_TY_LONG)), 0);
	CHECK_I64(fe_type_compatible(plain_char, basic(&unit, FE_TY_SCHAR)), 0);
	CHECK_I64(fe_type_compatible(basic(&unit, FE_TY_LONG), basic(&unit, FE_TY_LLONG)), 0);

	/* Qualifiers must agree, and the unqualified comparison ignores them. */
	CHECK_I64(fe_type_compatible(plain_int, const_int), 0);
	CHECK_I64(fe_type_compatible_unqualified(plain_int, const_int), 1);
	CHECK_I64(fe_type_compatible(const_int, fe_type_qualified(&unit.ctx, plain_int, FE_QUAL_CONST)), 1);
	CHECK_I64(fe_type_compatible(const_int, fe_type_qualified(&unit.ctx, plain_int, FE_QUAL_CONST | FE_QUAL_VOLATILE)), 0);

	/* Pointers: the pointed-to types, qualifiers included. */
	left = fe_type_pointer(&unit.ctx, plain_int);
	right = fe_type_pointer(&unit.ctx, const_int);
	CHECK_I64(fe_type_compatible(left, fe_type_pointer(&unit.ctx, plain_int)), 1);
	CHECK_I64(fe_type_compatible(left, right), 0);
	CHECK_I64(fe_type_compatible(right, fe_type_pointer(&unit.ctx, fe_type_qualified(&unit.ctx, plain_int, FE_QUAL_CONST))), 1);
	CHECK_I64(fe_type_compatible(left, fe_type_pointer(&unit.ctx, plain_char)), 0);
	CHECK_I64(fe_type_compatible(fe_type_pointer(&unit.ctx, left), fe_type_pointer(&unit.ctx, left)), 1);
	CHECK_I64(fe_type_compatible(left, fe_type_qualified(&unit.ctx, left, FE_QUAL_CONST)), 0);

	/* Arrays: the elements, and the lengths when both are known. */
	left = fe_type_array(&unit.ctx, plain_int, 0, 0);
	right = fe_type_array(&unit.ctx, plain_int, 3, 1);
	CHECK_I64(fe_type_compatible(left, right), 1);
	CHECK_I64(fe_type_compatible(right, left), 1);
	CHECK_I64(fe_type_compatible(fe_type_array(&unit.ctx, plain_int, 2, 1), right), 0);
	CHECK_I64(fe_type_compatible(fe_type_array(&unit.ctx, plain_int, 3, 1), right), 1);
	CHECK_I64(fe_type_compatible(fe_type_array(&unit.ctx, plain_char, 3, 1), right), 0);
	CHECK_I64(fe_type_compatible(fe_type_array(&unit.ctx, plain_int, 3, 1), fe_type_pointer(&unit.ctx, plain_int)), 0);

	/* Functions: int() against int(int) agree, since int survives the promotions. */
	types[0] = plain_int;
	left = make_function(&unit, plain_int, NULL, 0, 0, 0, 0);
	right = make_function(&unit, plain_int, types, 1, 1, 0, 0);
	CHECK_I64(fe_type_compatible(left, right), 1);
	CHECK_I64(fe_type_compatible(right, left), 1);

	/* int() against int(char): char does not survive the promotions, so they disagree. */
	types[0] = plain_char;
	right = make_function(&unit, plain_int, types, 1, 1, 0, 0);
	CHECK_I64(fe_type_compatible(left, right), 0);

	/* int() against int(float): float does not survive either. */
	types[0] = basic(&unit, FE_TY_FLOAT);
	right = make_function(&unit, plain_int, types, 1, 1, 0, 0);
	CHECK_I64(fe_type_compatible(left, right), 0);

	/* int() against int(int, ...): an ellipsis never agrees with an empty list. */
	types[0] = plain_int;
	right = make_function(&unit, plain_int, types, 1, 1, 1, 0);
	CHECK_I64(fe_type_compatible(left, right), 0);

	/* int() against int(char *) and int(double): both survive. */
	types[0] = fe_type_pointer(&unit.ctx, plain_char);
	right = make_function(&unit, plain_int, types, 1, 1, 0, 0);
	CHECK_I64(fe_type_compatible(left, right), 1);
	types[0] = basic(&unit, FE_TY_DOUBLE);
	right = make_function(&unit, plain_int, types, 1, 1, 0, 0);
	CHECK_I64(fe_type_compatible(left, right), 1);

	/* A different return type disagrees. */
	right = make_function(&unit, plain_char, NULL, 0, 0, 0, 0);
	CHECK_I64(fe_type_compatible(left, right), 0);

	/* Two prototypes: the counts, the ellipses and the parameter types, qualifiers of the parameters dropped. */
	types[0] = plain_int;
	types[1] = plain_char;
	left_types[0] = const_int;
	left_types[1] = plain_char;
	left = make_function(&unit, plain_int, left_types, 2, 1, 0, 0);
	right = make_function(&unit, plain_int, types, 2, 1, 0, 0);
	CHECK_I64(fe_type_compatible(left, right), 1);
	right = make_function(&unit, plain_int, types, 1, 1, 0, 0);
	CHECK_I64(fe_type_compatible(left, right), 0);
	right = make_function(&unit, plain_int, types, 2, 1, 1, 0);
	CHECK_I64(fe_type_compatible(left, right), 0);
	types[1] = plain_int;
	right = make_function(&unit, plain_int, types, 2, 1, 0, 0);
	CHECK_I64(fe_type_compatible(left, right), 0);

	/* int(void) is a prototype with no parameter, so it disagrees with int(int). */
	left = make_function(&unit, plain_int, NULL, 0, 1, 0, 0);
	types[0] = plain_int;
	right = make_function(&unit, plain_int, types, 1, 1, 0, 0);
	CHECK_I64(fe_type_compatible(left, right), 0);
	right = make_function(&unit, plain_int, NULL, 0, 0, 0, 0);
	CHECK_I64(fe_type_compatible(left, right), 1);

	/* A prototype against an old-style definition: the definition holds the promoted types. */
	types[0] = plain_int;
	types[1] = fe_type_pointer(&unit.ctx, plain_char);
	left = make_function(&unit, plain_int, types, 2, 1, 0, 0);
	right = make_function(&unit, plain_int, types, 2, 0, 0, 1);
	CHECK_I64(fe_type_compatible(left, right), 1);
	CHECK_I64(fe_type_compatible(right, left), 1);

	/* int f(char) does not agree with f(c) char c;, whose parameter is an int. */
	left_types[0] = plain_char;
	left_types[1] = types[1];
	left = make_function(&unit, plain_int, left_types, 2, 1, 0, 0);
	CHECK_I64(fe_type_compatible(left, right), 0);

	/* A prototype with an ellipsis, or with another count, never agrees with a definition that has a list of names. */
	left = make_function(&unit, plain_int, types, 2, 1, 1, 0);
	CHECK_I64(fe_type_compatible(left, right), 0);
	left = make_function(&unit, plain_int, types, 1, 1, 0, 0);
	CHECK_I64(fe_type_compatible(left, right), 0);

	/* Tagged types: the same tag only. */
	set_member(&members[0], "a", plain_int);
	first = build_record(&unit, FE_TY_STRUCT, "S", members, 1);
	second = build_record(&unit, FE_TY_STRUCT, "S", members, 1);
	CHECK_I64(fe_type_compatible(first->type, first->type), 1);
	CHECK_I64(fe_type_compatible(first->type, second->type), 0);
	CHECK_I64(fe_type_compatible(first->type, fe_type_qualified(&unit.ctx, first->type, FE_QUAL_CONST)), 0);
	CHECK_I64(fe_type_compatible_unqualified(first->type, fe_type_qualified(&unit.ctx, first->type, FE_QUAL_CONST)), 1);
	CHECK_I64(fe_type_compatible(fe_type_qualified(&unit.ctx, first->type, FE_QUAL_CONST), fe_type_qualified(&unit.ctx, first->type, FE_QUAL_CONST)), 1);
	second = build_record(&unit, FE_TY_UNION, "S", members, 1);
	CHECK_I64(fe_type_compatible(first->type, second->type), 0);

	/* An enumeration is compatible with int and with nothing else, and a different enumeration is a different type. */
	enumeration = fe_record_new(&unit.ctx, FE_TY_ENUM, "E", NULL);
	enumeration->complete = 1;
	CHECK_I64(fe_type_compatible(enumeration->type, plain_int), 1);
	CHECK_I64(fe_type_compatible(plain_int, enumeration->type), 1);
	CHECK_I64(fe_type_compatible(enumeration->type, basic(&unit, FE_TY_UINT)), 0);
	CHECK_I64(fe_type_compatible(enumeration->type, const_int), 0);
	CHECK_I64(fe_type_compatible_unqualified(fe_type_qualified(&unit.ctx, enumeration->type, FE_QUAL_CONST), plain_int), 1);
	second = fe_record_new(&unit.ctx, FE_TY_ENUM, "F", NULL);
	CHECK_I64(fe_type_compatible(enumeration->type, second->type), 0);
	CHECK_I64(fe_type_compatible(fe_type_pointer(&unit.ctx, enumeration->type), fe_type_pointer(&unit.ctx, plain_int)), 1);
	fe_test_close(&unit);
}

/* Checks type composite. */
static void
test_type_composite(void)
{
	struct fe_test_unit unit;
	const struct fe_type *plain_int;
	const struct fe_type *plain_long;
	const struct fe_type *left;
	const struct fe_type *right;
	const struct fe_type *result;
	const struct fe_type *types[2];
	const struct fe_type *other_types[2];

	open_unit(&unit, "x86_64");
	plain_int = basic(&unit, FE_TY_INT);
	plain_long = basic(&unit, FE_TY_LONG);

	/* An array takes the known length, whichever side has it. */
	left = fe_type_array(&unit.ctx, plain_int, 0, 0);
	right = fe_type_array(&unit.ctx, plain_int, 3, 1);
	result = fe_type_composite(&unit.ctx, left, right);
	CHECK_STR(print_of(result), "array[3] of int");
	result = fe_type_composite(&unit.ctx, right, left);
	CHECK_STR(print_of(result), "array[3] of int");
	CHECK(fe_type_composite(&unit.ctx, right, right) == right);

	/* int() and int(long) give int(long). */
	types[0] = plain_long;
	left = make_function(&unit, plain_int, NULL, 0, 0, 0, 0);
	right = make_function(&unit, plain_int, types, 1, 1, 0, 0);
	result = fe_type_composite(&unit.ctx, left, right);
	CHECK_STR(print_of(result), "function(long) returning int");
	result = fe_type_composite(&unit.ctx, right, left);
	CHECK_STR(print_of(result), "function(long) returning int");

	/* The composite of two pointers is a pointer to the composite. */
	left = fe_type_pointer(&unit.ctx, fe_type_array(&unit.ctx, plain_int, 0, 0));
	right = fe_type_pointer(&unit.ctx, fe_type_array(&unit.ctx, plain_int, 3, 1));
	result = fe_type_composite(&unit.ctx, left, right);
	CHECK_STR(print_of(result), "pointer to array[3] of int");

	/* A qualified type keeps its qualifiers. */
	left = fe_type_qualified(&unit.ctx, fe_type_pointer(&unit.ctx, fe_type_array(&unit.ctx, plain_int, 0, 0)), FE_QUAL_CONST);
	right = fe_type_qualified(&unit.ctx, fe_type_pointer(&unit.ctx, fe_type_array(&unit.ctx, plain_int, 3, 1)), FE_QUAL_CONST);
	result = fe_type_composite(&unit.ctx, left, right);
	CHECK_STR(print_of(result), "const pointer to array[3] of int");

	/* Two prototypes combine their parameters: int(int (*)[], const int) with int(int (*)[3], int). */
	types[0] = fe_type_pointer(&unit.ctx, fe_type_array(&unit.ctx, plain_int, 0, 0));
	types[1] = fe_type_qualified(&unit.ctx, plain_int, FE_QUAL_CONST);
	other_types[0] = fe_type_pointer(&unit.ctx, fe_type_array(&unit.ctx, plain_int, 3, 1));
	other_types[1] = plain_int;
	left = make_function(&unit, plain_int, types, 2, 1, 0, 0);
	right = make_function(&unit, plain_int, other_types, 2, 1, 0, 0);
	result = fe_type_composite(&unit.ctx, left, right);
	CHECK_STR(print_of(result), "function(pointer to array[3] of int, const int) returning int");
	CHECK_I64(fe_type_compatible(result, left), 1);

	/* The return types combine too: a function returning a pointer to an unsized array. */
	left = make_function(&unit, types[0], NULL, 0, 0, 0, 0);
	right = make_function(&unit, other_types[0], NULL, 0, 0, 0, 0);
	result = fe_type_composite(&unit.ctx, left, right);
	CHECK_STR(print_of(result), "function() returning pointer to array[3] of int");

	/* Types that need no combining are returned as they are. */
	CHECK(fe_type_composite(&unit.ctx, plain_int, plain_int) == plain_int);
	CHECK(fe_type_composite(&unit.ctx, left, left) == left);
	right = make_function(&unit, types[0], NULL, 0, 0, 0, 0);
	CHECK(fe_type_composite(&unit.ctx, left, right) == left);
	fe_test_close(&unit);
}

/* Checks type promotions. */
static void
test_type_promotions(void)
{
	static const enum fe_type_kind narrow[] = {
		FE_TY_BOOL, FE_TY_CHAR, FE_TY_SCHAR, FE_TY_UCHAR, FE_TY_SHORT, FE_TY_USHORT
	};
	static const enum fe_type_kind unchanged[] = {
		FE_TY_INT, FE_TY_UINT, FE_TY_LONG, FE_TY_ULONG, FE_TY_LLONG, FE_TY_ULLONG
	};
	struct fe_test_unit unit;
	struct fe_record *enumeration;
	const struct fe_type *type;
	unsigned index;

	open_unit(&unit, "x86_64");

	/* Types narrower than int, and enumerations, become int. */
	for (index = 0; index < ZC_COUNTOF(narrow); index++) {
		type = fe_type_promote(&unit.ctx, basic(&unit, narrow[index]));
		CHECK(type == basic(&unit, FE_TY_INT));
	}

	enumeration = fe_record_new(&unit.ctx, FE_TY_ENUM, "E", NULL);
	CHECK(fe_type_promote(&unit.ctx, enumeration->type) == basic(&unit, FE_TY_INT));

	/* int and wider types stay, and the value has no qualifiers. */
	for (index = 0; index < ZC_COUNTOF(unchanged); index++) {
		type = fe_type_promote(&unit.ctx, basic(&unit, unchanged[index]));
		CHECK(type == basic(&unit, unchanged[index]));
		type = fe_type_qualified(&unit.ctx, basic(&unit, unchanged[index]), FE_QUAL_CONST);
		CHECK(fe_type_promote(&unit.ctx, type) == basic(&unit, unchanged[index]));
	}

	type = fe_type_qualified(&unit.ctx, basic(&unit, FE_TY_SHORT), FE_QUAL_VOLATILE);
	CHECK(fe_type_promote(&unit.ctx, type) == basic(&unit, FE_TY_INT));

	/* A type that is not integral is returned as it is. */
	CHECK(fe_type_promote(&unit.ctx, basic(&unit, FE_TY_FLOAT)) == basic(&unit, FE_TY_FLOAT));
	type = fe_type_pointer(&unit.ctx, basic(&unit, FE_TY_CHAR));
	CHECK(fe_type_promote(&unit.ctx, type) == type);

	/* The default argument promotions add float to double. */
	CHECK(fe_type_default_arg(&unit.ctx, basic(&unit, FE_TY_FLOAT)) == basic(&unit, FE_TY_DOUBLE));
	CHECK(fe_type_default_arg(&unit.ctx, basic(&unit, FE_TY_DOUBLE)) == basic(&unit, FE_TY_DOUBLE));
	CHECK(fe_type_default_arg(&unit.ctx, basic(&unit, FE_TY_LDOUBLE)) == basic(&unit, FE_TY_LDOUBLE));
	CHECK(fe_type_default_arg(&unit.ctx, basic(&unit, FE_TY_CHAR)) == basic(&unit, FE_TY_INT));
	CHECK(fe_type_default_arg(&unit.ctx, basic(&unit, FE_TY_USHORT)) == basic(&unit, FE_TY_INT));
	CHECK(fe_type_default_arg(&unit.ctx, basic(&unit, FE_TY_UINT)) == basic(&unit, FE_TY_UINT));
	CHECK(fe_type_default_arg(&unit.ctx, type) == type);

	/* An array or function decays to a pointer to its element or to itself. */
	type = fe_type_array(&unit.ctx, basic(&unit, FE_TY_INT), 3, 1);
	CHECK_STR(print_of(fe_type_decay(&unit.ctx, type)), "pointer to int");
	type = make_function(&unit, basic(&unit, FE_TY_VOID), NULL, 0, 1, 0, 0);
	CHECK_STR(print_of(fe_type_decay(&unit.ctx, type)), "pointer to function(void) returning void");
	CHECK(fe_type_decay(&unit.ctx, basic(&unit, FE_TY_INT)) == basic(&unit, FE_TY_INT));
	fe_test_close(&unit);
}

/* Checks type usual arith. */
static void
test_type_usual_arith(void)
{
	struct fe_test_unit unit;
	struct fe_record *enumeration;
	const struct fe_type *const_int;
	const struct fe_type *volatile_uint;
	const struct fe_type *const_long;
	const struct fe_type *volatile_ulong;
	const enum fe_type_kind (*table)[6];
	const enum fe_type_kind enum_bases[3] = { FE_TY_UINT, FE_TY_LONG, FE_TY_ULONG };
	const enum fe_type_kind narrow_kinds[4] = { FE_TY_CHAR, FE_TY_SHORT, FE_TY_USHORT, FE_TY_BOOL };
	unsigned target_index;
	unsigned row;
	unsigned column;
	unsigned base_index;
	unsigned narrow_index;

	open_unit(&unit, "x86_64");

	/* The integer pairs of C90 6.2.1.5 with long long as an extension. */
	CHECK(fe_type_usual_arith(&unit.ctx, basic(&unit, FE_TY_INT), basic(&unit, FE_TY_UINT)) == basic(&unit, FE_TY_UINT));
	CHECK(fe_type_usual_arith(&unit.ctx, basic(&unit, FE_TY_UINT), basic(&unit, FE_TY_INT)) == basic(&unit, FE_TY_UINT));
	CHECK(fe_type_usual_arith(&unit.ctx, basic(&unit, FE_TY_INT), basic(&unit, FE_TY_INT)) == basic(&unit, FE_TY_INT));
	CHECK(fe_type_usual_arith(&unit.ctx, basic(&unit, FE_TY_UINT), basic(&unit, FE_TY_UINT)) == basic(&unit, FE_TY_UINT));
	CHECK(fe_type_usual_arith(&unit.ctx, basic(&unit, FE_TY_LONG), basic(&unit, FE_TY_UINT)) == basic(&unit, FE_TY_LONG));
	CHECK(fe_type_usual_arith(&unit.ctx, basic(&unit, FE_TY_UINT), basic(&unit, FE_TY_LONG)) == basic(&unit, FE_TY_LONG));
	CHECK(fe_type_usual_arith(&unit.ctx, basic(&unit, FE_TY_LONG), basic(&unit, FE_TY_INT)) == basic(&unit, FE_TY_LONG));
	CHECK(fe_type_usual_arith(&unit.ctx, basic(&unit, FE_TY_ULONG), basic(&unit, FE_TY_LONG)) == basic(&unit, FE_TY_ULONG));
	CHECK(fe_type_usual_arith(&unit.ctx, basic(&unit, FE_TY_LONG), basic(&unit, FE_TY_ULONG)) == basic(&unit, FE_TY_ULONG));
	CHECK(fe_type_usual_arith(&unit.ctx, basic(&unit, FE_TY_ULONG), basic(&unit, FE_TY_UINT)) == basic(&unit, FE_TY_ULONG));
	CHECK(fe_type_usual_arith(&unit.ctx, basic(&unit, FE_TY_ULONG), basic(&unit, FE_TY_ULONG)) == basic(&unit, FE_TY_ULONG));
	CHECK(fe_type_usual_arith(&unit.ctx, basic(&unit, FE_TY_ULONG), basic(&unit, FE_TY_LLONG)) == basic(&unit, FE_TY_ULLONG));
	CHECK(fe_type_usual_arith(&unit.ctx, basic(&unit, FE_TY_LLONG), basic(&unit, FE_TY_ULONG)) == basic(&unit, FE_TY_ULLONG));
	CHECK(fe_type_usual_arith(&unit.ctx, basic(&unit, FE_TY_LLONG), basic(&unit, FE_TY_UINT)) == basic(&unit, FE_TY_LLONG));
	CHECK(fe_type_usual_arith(&unit.ctx, basic(&unit, FE_TY_LLONG), basic(&unit, FE_TY_LONG)) == basic(&unit, FE_TY_LLONG));
	CHECK(fe_type_usual_arith(&unit.ctx, basic(&unit, FE_TY_LONG), basic(&unit, FE_TY_LLONG)) == basic(&unit, FE_TY_LLONG));
	CHECK(fe_type_usual_arith(&unit.ctx, basic(&unit, FE_TY_ULLONG), basic(&unit, FE_TY_LLONG)) == basic(&unit, FE_TY_ULLONG));
	CHECK(fe_type_usual_arith(&unit.ctx, basic(&unit, FE_TY_ULLONG), basic(&unit, FE_TY_UINT)) == basic(&unit, FE_TY_ULLONG));
	CHECK(fe_type_usual_arith(&unit.ctx, basic(&unit, FE_TY_ULLONG), basic(&unit, FE_TY_ULLONG)) == basic(&unit, FE_TY_ULLONG));

	/* Narrow types are promoted first. */
	CHECK(fe_type_usual_arith(&unit.ctx, basic(&unit, FE_TY_CHAR), basic(&unit, FE_TY_CHAR)) == basic(&unit, FE_TY_INT));
	CHECK(fe_type_usual_arith(&unit.ctx, basic(&unit, FE_TY_UCHAR), basic(&unit, FE_TY_SHORT)) == basic(&unit, FE_TY_INT));
	CHECK(fe_type_usual_arith(&unit.ctx, basic(&unit, FE_TY_USHORT), basic(&unit, FE_TY_USHORT)) == basic(&unit, FE_TY_INT));
	CHECK(fe_type_usual_arith(&unit.ctx, basic(&unit, FE_TY_BOOL), basic(&unit, FE_TY_UINT)) == basic(&unit, FE_TY_UINT));
	enumeration = fe_record_new(&unit.ctx, FE_TY_ENUM, "E", NULL);
	CHECK(fe_type_usual_arith(&unit.ctx, enumeration->type, basic(&unit, FE_TY_UINT)) == basic(&unit, FE_TY_UINT));
	CHECK(fe_type_usual_arith(&unit.ctx, enumeration->type, enumeration->type) == basic(&unit, FE_TY_INT));

	/* A floating operand wins, the wider format first. */
	CHECK(fe_type_usual_arith(&unit.ctx, basic(&unit, FE_TY_FLOAT), basic(&unit, FE_TY_INT)) == basic(&unit, FE_TY_FLOAT));
	CHECK(fe_type_usual_arith(&unit.ctx, basic(&unit, FE_TY_ULLONG), basic(&unit, FE_TY_FLOAT)) == basic(&unit, FE_TY_FLOAT));
	CHECK(fe_type_usual_arith(&unit.ctx, basic(&unit, FE_TY_FLOAT), basic(&unit, FE_TY_DOUBLE)) == basic(&unit, FE_TY_DOUBLE));
	CHECK(fe_type_usual_arith(&unit.ctx, basic(&unit, FE_TY_DOUBLE), basic(&unit, FE_TY_LDOUBLE)) == basic(&unit, FE_TY_LDOUBLE));
	CHECK(fe_type_usual_arith(&unit.ctx, basic(&unit, FE_TY_LDOUBLE), basic(&unit, FE_TY_CHAR)) == basic(&unit, FE_TY_LDOUBLE));
	CHECK(fe_type_usual_arith(&unit.ctx, basic(&unit, FE_TY_INT), basic(&unit, FE_TY_DOUBLE)) == basic(&unit, FE_TY_DOUBLE));

	/* The result has no qualifiers. */
	const_int = fe_type_qualified(&unit.ctx, basic(&unit, FE_TY_INT), FE_QUAL_CONST);
	volatile_uint = fe_type_qualified(&unit.ctx, basic(&unit, FE_TY_UINT), FE_QUAL_VOLATILE);
	CHECK(fe_type_usual_arith(&unit.ctx, const_int, volatile_uint) == basic(&unit, FE_TY_UINT));
	CHECK(fe_type_usual_arith(&unit.ctx, const_int, const_int) == basic(&unit, FE_TY_INT));
	fe_test_close(&unit);

	/* Every ordered pair of the six integer types, on each LP64 and ILP32 target. */
	for (target_index = 0; target_index < ZC_COUNTOF(arith_targets); target_index++) {
		open_unit(&unit, arith_targets[target_index].name);
		if (arith_targets[target_index].ilp32 != 0)
			table = arith_ilp32;
		else
			table = arith_lp64;

		for (row = 0; row < 6; row++) {
			for (column = 0; column < 6; column++) {
				CHECK(fe_type_usual_arith(&unit.ctx, basic(&unit, arith_kinds[row]), basic(&unit, arith_kinds[column])) == basic(&unit, table[row][column]));
			}
		}

		/* An enumeration whose underlying type is unsigned int, long or unsigned long meets the same table through its underlying type. */
		for (base_index = 0; base_index < 3; base_index++) {
			enumeration = fe_record_new(&unit.ctx, FE_TY_ENUM, "B", NULL);
			enumeration->enum_underlying = basic(&unit, enum_bases[base_index]);
			row = 1 + base_index;
			for (column = 0; column < 6; column++) {
				CHECK(fe_type_usual_arith(&unit.ctx, enumeration->type, basic(&unit, arith_kinds[column])) == basic(&unit, table[row][column]));
				CHECK(fe_type_usual_arith(&unit.ctx, basic(&unit, arith_kinds[column]), enumeration->type) == basic(&unit, table[column][row]));
			}
		}

		/* A type that is promoted first (char, short, _Bool) is int, so it meets unsigned int and long as int does. */
		for (narrow_index = 0; narrow_index < 4; narrow_index++) {
			for (column = 0; column < 6; column++) {
				CHECK(fe_type_usual_arith(&unit.ctx, basic(&unit, narrow_kinds[narrow_index]), basic(&unit, arith_kinds[column])) == basic(&unit, table[0][column]));
				CHECK(fe_type_usual_arith(&unit.ctx, basic(&unit, arith_kinds[column]), basic(&unit, narrow_kinds[narrow_index])) == basic(&unit, table[column][0]));
			}
		}

		/* The qualifiers of the operands are not in the result, whichever way the pair goes. */
		const_long = fe_type_qualified(&unit.ctx, basic(&unit, FE_TY_LONG), FE_QUAL_CONST);
		volatile_uint = fe_type_qualified(&unit.ctx, basic(&unit, FE_TY_UINT), FE_QUAL_VOLATILE);
		volatile_ulong = fe_type_qualified(&unit.ctx, basic(&unit, FE_TY_ULONG), FE_QUAL_VOLATILE);
		CHECK(fe_type_usual_arith(&unit.ctx, const_long, volatile_uint) == basic(&unit, table[2][1]));
		CHECK(fe_type_usual_arith(&unit.ctx, volatile_uint, const_long) == basic(&unit, table[1][2]));
		CHECK(fe_type_usual_arith(&unit.ctx, volatile_ulong, basic(&unit, FE_TY_LLONG)) == basic(&unit, table[3][4]));
		CHECK(fe_type_usual_arith(&unit.ctx, const_long, const_long) == basic(&unit, FE_TY_LONG));
		fe_test_close(&unit);
	}
}

/* Checks type ir. */
static void
test_type_ir(void)
{
	struct fe_test_unit unit;
	struct fe_member members[1];
	struct fe_record *record;
	struct fe_record *enumeration;
	unsigned index;

	for (index = 0; index < ZC_COUNTOF(target_names); index++) {
		open_unit(&unit, target_names[index]);

		/* The integer types are integers of their size. */
		CHECK_U64(fe_type_ir(&unit.ctx, basic(&unit, FE_TY_BOOL)), IR_I8);
		CHECK_U64(fe_type_ir(&unit.ctx, basic(&unit, FE_TY_CHAR)), IR_I8);
		CHECK_U64(fe_type_ir(&unit.ctx, basic(&unit, FE_TY_SCHAR)), IR_I8);
		CHECK_U64(fe_type_ir(&unit.ctx, basic(&unit, FE_TY_UCHAR)), IR_I8);
		CHECK_U64(fe_type_ir(&unit.ctx, basic(&unit, FE_TY_SHORT)), IR_I16);
		CHECK_U64(fe_type_ir(&unit.ctx, basic(&unit, FE_TY_USHORT)), IR_I16);
		CHECK_U64(fe_type_ir(&unit.ctx, basic(&unit, FE_TY_INT)), IR_I32);
		CHECK_U64(fe_type_ir(&unit.ctx, basic(&unit, FE_TY_UINT)), IR_I32);
		CHECK_U64(fe_type_ir(&unit.ctx, basic(&unit, FE_TY_LONG)), IR_I64);
		CHECK_U64(fe_type_ir(&unit.ctx, basic(&unit, FE_TY_ULONG)), IR_I64);
		CHECK_U64(fe_type_ir(&unit.ctx, basic(&unit, FE_TY_LLONG)), IR_I64);
		CHECK_U64(fe_type_ir(&unit.ctx, basic(&unit, FE_TY_ULLONG)), IR_I64);
		CHECK_U64(fe_type_ir(&unit.ctx, fe_type_pointer(&unit.ctx, basic(&unit, FE_TY_INT))), IR_I64);

		/* An enumeration is an int. */
		enumeration = fe_record_new(&unit.ctx, FE_TY_ENUM, "E", NULL);
		CHECK_U64(fe_type_ir(&unit.ctx, enumeration->type), IR_I32);

		/* The floating types; long double has the format of the target. */
		CHECK_U64(fe_type_ir(&unit.ctx, basic(&unit, FE_TY_FLOAT)), IR_F32);
		CHECK_U64(fe_type_ir(&unit.ctx, basic(&unit, FE_TY_DOUBLE)), IR_F64);
		if (index == 0)
			CHECK_U64(fe_type_ir(&unit.ctx, basic(&unit, FE_TY_LDOUBLE)), IR_F80);
		else
			CHECK_U64(fe_type_ir(&unit.ctx, basic(&unit, FE_TY_LDOUBLE)), IR_F128);

		/* Aggregates are blocks in memory, void has no value. */
		set_member(&members[0], "a", basic(&unit, FE_TY_INT));
		record = build_record(&unit, FE_TY_STRUCT, "S", members, 1);
		CHECK_U64(fe_type_ir(&unit.ctx, record->type), IR_BLK);
		record = build_record(&unit, FE_TY_UNION, "U", members, 1);
		CHECK_U64(fe_type_ir(&unit.ctx, record->type), IR_BLK);
		CHECK_U64(fe_type_ir(&unit.ctx, fe_type_array(&unit.ctx, basic(&unit, FE_TY_INT), 2, 1)), IR_BLK);
		CHECK_U64(fe_type_ir(&unit.ctx, basic(&unit, FE_TY_COMPLEX_FLOAT)), IR_BLK);
		CHECK_U64(fe_type_ir(&unit.ctx, basic(&unit, FE_TY_VOID)), IR_VOID);

		fe_test_close(&unit);
	}
}

/* Checks type agg. */
static void
test_type_agg(void)
{
	struct fe_test_unit unit;
	struct fe_member members[3];
	struct fe_record *record;
	struct fe_record *inner;
	const struct ir_agg *agg;
	const struct ir_agg *again;
	const struct ir_agg *over;
	const struct ir_agg *under;
	const struct fe_type *type;
	const struct fe_type *plain_int;
	unsigned index;

	open_unit(&unit, "x86_64");
	plain_int = basic(&unit, FE_TY_INT);

	/* {int a; float b; double c;}: three scalar leaves at their offsets. */
	set_member(&members[0], "a", plain_int);
	set_member(&members[1], "b", basic(&unit, FE_TY_FLOAT));
	set_member(&members[2], "c", basic(&unit, FE_TY_DOUBLE));
	record = build_record(&unit, FE_TY_STRUCT, "A", members, 3);
	agg = fe_type_agg(&unit.ctx, record->type);
	CHECK_U64(agg->size, 16);
	CHECK_U64(agg->align, 8);
	CHECK_U64(agg->leaf_count, 3);
	CHECK_U64(agg->flags, 0);
	check_leaf(agg, 0, 0, IR_I32);
	check_leaf(agg, 1, 4, IR_F32);
	check_leaf(agg, 2, 8, IR_F64);

	/* The layout of a struct is made once. */
	again = fe_type_agg(&unit.ctx, record->type);
	CHECK(again == agg);
	again = fe_type_agg(&unit.ctx, fe_type_qualified(&unit.ctx, record->type, FE_QUAL_CONST));
	CHECK(again == agg);

	/*
	 * {int a, b, c;} through typedefs aligned to 16 and to 1: the lower
	 * alignment has a layout of its own, the higher one shares the layout of
	 * the plain tag, and that keeps the natural alignment whichever type is
	 * asked for first.
	 */
	set_member(&members[0], "a", plain_int);
	set_member(&members[1], "b", plain_int);
	set_member(&members[2], "c", plain_int);
	record = build_record(&unit, FE_TY_STRUCT, "S", members, 3);
	over = fe_type_agg(&unit.ctx, fe_type_aligned(&unit.ctx, record->type, 16));
	CHECK_U64(over->size, 12);
	CHECK_U64(over->align, 4);
	CHECK_U64(over->leaf_count, 3);
	agg = fe_type_agg(&unit.ctx, record->type);
	CHECK_U64(agg->size, 12);
	CHECK_U64(agg->align, 4);
	CHECK_U64(agg->leaf_count, 3);
	check_leaf(agg, 2, 8, IR_I32);
	under = fe_type_agg(&unit.ctx, fe_type_aligned(&unit.ctx, record->type, 1));
	CHECK_U64(under->align, 1);
	CHECK_U64(under->leaf_count, 3);

	/* The calling conventions see the tag's alignment, which the lowering typedef does not change. */
	CHECK_U64(under->abi_align, 4);
	CHECK_U64(agg->abi_align, 4);
	CHECK(over == agg);
	CHECK(under != agg);
	again = fe_type_agg(&unit.ctx, fe_type_aligned(&unit.ctx, record->type, 16));
	CHECK(again == over);
	again = fe_type_agg(&unit.ctx, fe_type_aligned(&unit.ctx, record->type, 1));
	CHECK(again == under);
	again = fe_type_agg(&unit.ctx, fe_type_qualified(&unit.ctx, record->type, FE_QUAL_CONST));
	CHECK(again == agg);

	/* The same with the lower alignment asked for first. */
	record = build_record(&unit, FE_TY_STRUCT, "S2", members, 3);
	under = fe_type_agg(&unit.ctx, fe_type_aligned(&unit.ctx, record->type, 1));
	CHECK_U64(under->align, 1);
	CHECK_U64(under->abi_align, 4);
	agg = fe_type_agg(&unit.ctx, record->type);
	CHECK_U64(agg->align, 4);
	CHECK(under != agg);

	/* union {int i; float f;}: both members at 0, and the union flag. */
	set_member(&members[0], "i", plain_int);
	set_member(&members[1], "f", basic(&unit, FE_TY_FLOAT));
	record = build_record(&unit, FE_TY_UNION, "U", members, 2);
	agg = fe_type_agg(&unit.ctx, record->type);
	CHECK_U64(agg->size, 4);
	CHECK_U64(agg->align, 4);
	CHECK_U64(agg->leaf_count, 2);
	CHECK_U64(agg->flags, IR_AGG_UNION);
	check_leaf(agg, 0, 0, IR_I32);
	check_leaf(agg, 1, 0, IR_F32);

	/* A struct that holds a union has the flag too. */
	set_member(&members[0], "tag", plain_int);
	set_member(&members[1], "u", record->type);
	inner = build_record(&unit, FE_TY_STRUCT, "H", members, 2);
	agg = fe_type_agg(&unit.ctx, inner->type);
	CHECK_U64(agg->size, 8);
	CHECK_U64(agg->flags, IR_AGG_UNION);
	CHECK_U64(agg->leaf_count, 3);
	check_leaf(agg, 0, 0, IR_I32);
	check_leaf(agg, 1, 4, IR_I32);
	check_leaf(agg, 2, 4, IR_F32);

	/* {char c[3];}: three one-byte leaves. */
	type = fe_type_array(&unit.ctx, basic(&unit, FE_TY_CHAR), 3, 1);
	set_member(&members[0], "c", type);
	record = build_record(&unit, FE_TY_STRUCT, "C", members, 1);
	agg = fe_type_agg(&unit.ctx, record->type);
	CHECK_U64(agg->size, 3);
	CHECK_U64(agg->align, 1);
	CHECK_U64(agg->leaf_count, 3);
	check_leaf(agg, 0, 0, IR_I8);
	check_leaf(agg, 1, 1, IR_I8);
	check_leaf(agg, 2, 2, IR_I8);

	/* Up to 64 bytes the leaves are listed; above, there are none. */
	type = fe_type_array(&unit.ctx, basic(&unit, FE_TY_CHAR), 64, 1);
	set_member(&members[0], "c", type);
	record = build_record(&unit, FE_TY_STRUCT, "D", members, 1);
	agg = fe_type_agg(&unit.ctx, record->type);
	CHECK_U64(agg->size, 64);
	CHECK_U64(agg->leaf_count, 64);
	check_leaf(agg, 63, 63, IR_I8);
	type = fe_type_array(&unit.ctx, basic(&unit, FE_TY_CHAR), 72, 1);
	set_member(&members[0], "c", type);
	record = build_record(&unit, FE_TY_STRUCT, "E", members, 1);
	agg = fe_type_agg(&unit.ctx, record->type);
	CHECK_U64(agg->size, 72);
	CHECK_U64(agg->align, 1);
	CHECK_U64(agg->leaf_count, 0);

	/* Each bit-field is a leaf of its own, over the bytes of its bits, even in one unit: {unsigned a:3; unsigned b:5;}. */
	set_bitfield(&members[0], "a", basic(&unit, FE_TY_UINT), 3);
	set_bitfield(&members[1], "b", basic(&unit, FE_TY_UINT), 5);
	record = build_record(&unit, FE_TY_STRUCT, "F", members, 2);
	agg = fe_type_agg(&unit.ctx, record->type);
	CHECK_U64(agg->size, 4);
	CHECK_U64(agg->leaf_count, 2);
	check_bit_leaf(agg, 0, 0, IR_I32, 1);
	check_bit_leaf(agg, 1, 0, IR_I32, 1);

	/* An unnamed bit-field holds no data: {int a:3; int :5; char c;}. */
	set_bitfield(&members[0], "a", plain_int, 3);
	set_bitfield(&members[1], NULL, plain_int, 5);
	set_member(&members[2], "c", basic(&unit, FE_TY_CHAR));
	record = build_record(&unit, FE_TY_STRUCT, "G", members, 3);
	agg = fe_type_agg(&unit.ctx, record->type);
	CHECK_U64(agg->leaf_count, 2);
	check_bit_leaf(agg, 0, 0, IR_I32, 1);
	check_leaf(agg, 1, 1, IR_I8);

	/* An unnamed bit-field of another unit holds no data either: {char c; int :4;}. */
	set_member(&members[0], "c", basic(&unit, FE_TY_CHAR));
	set_bitfield(&members[1], NULL, plain_int, 4);
	record = build_record(&unit, FE_TY_STRUCT, "G2", members, 2);
	agg = fe_type_agg(&unit.ctx, record->type);
	CHECK_U64(agg->leaf_count, 1);
	check_leaf(agg, 0, 0, IR_I8);

	/* A struct in a struct: {struct {int a; float b;} s; double d;}. */
	set_member(&members[0], "a", plain_int);
	set_member(&members[1], "b", basic(&unit, FE_TY_FLOAT));
	inner = build_record(&unit, FE_TY_STRUCT, "I", members, 2);
	set_member(&members[0], "s", inner->type);
	set_member(&members[1], "d", basic(&unit, FE_TY_DOUBLE));
	record = build_record(&unit, FE_TY_STRUCT, "J", members, 2);
	agg = fe_type_agg(&unit.ctx, record->type);
	CHECK_U64(agg->leaf_count, 3);
	check_leaf(agg, 0, 0, IR_I32);
	check_leaf(agg, 1, 4, IR_F32);
	check_leaf(agg, 2, 8, IR_F64);

	/* An array member: {int a[2]; char c;}. */
	type = fe_type_array(&unit.ctx, plain_int, 2, 1);
	set_member(&members[0], "a", type);
	set_member(&members[1], "c", basic(&unit, FE_TY_CHAR));
	record = build_record(&unit, FE_TY_STRUCT, "K", members, 2);
	agg = fe_type_agg(&unit.ctx, record->type);
	CHECK_U64(agg->size, 12);
	CHECK_U64(agg->leaf_count, 3);
	check_leaf(agg, 0, 0, IR_I32);
	check_leaf(agg, 1, 4, IR_I32);
	check_leaf(agg, 2, 8, IR_I8);

	/* A pointer is an integer leaf: {void *p; double d;}. */
	set_member(&members[0], "p", fe_type_pointer(&unit.ctx, basic(&unit, FE_TY_VOID)));
	set_member(&members[1], "d", basic(&unit, FE_TY_DOUBLE));
	record = build_record(&unit, FE_TY_STRUCT, "L", members, 2);
	agg = fe_type_agg(&unit.ctx, record->type);
	check_leaf(agg, 0, 0, IR_I64);
	check_leaf(agg, 1, 8, IR_F64);

	/* An array type of its own: int[3]. */
	type = fe_type_array(&unit.ctx, plain_int, 3, 1);
	agg = fe_type_agg(&unit.ctx, type);
	CHECK_U64(agg->size, 12);
	CHECK_U64(agg->align, 4);
	CHECK_U64(agg->leaf_count, 3);
	for (index = 0; index < 3; index++)
		check_leaf(agg, index, index * 4, IR_I32);

	/* A flexible array member adds no leaf. */
	type = fe_type_array(&unit.ctx, basic(&unit, FE_TY_CHAR), 0, 0);
	set_member(&members[0], "a", plain_int);
	set_member(&members[1], "c", type);
	members[1].is_flexible = 1;
	record = build_record(&unit, FE_TY_STRUCT, "M", members, 2);
	agg = fe_type_agg(&unit.ctx, record->type);
	CHECK_U64(agg->size, 4);
	CHECK_U64(agg->leaf_count, 1);
	check_leaf(agg, 0, 0, IR_I32);

	/* A complex value is two real leaves with the complex flag. */
	agg = fe_type_agg(&unit.ctx, basic(&unit, FE_TY_COMPLEX_DOUBLE));
	CHECK_U64(agg->size, 16);
	CHECK_U64(agg->align, 8);
	CHECK_U64(agg->flags, IR_AGG_COMPLEX);
	CHECK_U64(agg->leaf_count, 2);
	check_leaf(agg, 0, 0, IR_F64);
	check_leaf(agg, 1, 8, IR_F64);
	agg = fe_type_agg(&unit.ctx, basic(&unit, FE_TY_COMPLEX_LDOUBLE));
	CHECK_U64(agg->size, 32);
	check_leaf(agg, 0, 0, IR_F80);
	check_leaf(agg, 1, 16, IR_F80);
	fe_test_close(&unit);
}

/* Checks type print. */
static void
test_type_print(void)
{
	struct fe_test_unit unit;
	struct fe_member members[1];
	struct fe_record *record;
	struct fe_record *anonymous;
	struct fe_record *enumeration;
	const struct fe_type *plain_int;
	const struct fe_type *plain_char;
	const struct fe_type *type;
	const struct fe_type *types[2];
	struct zc_buf out;

	open_unit(&unit, "x86_64");
	plain_int = basic(&unit, FE_TY_INT);
	plain_char = basic(&unit, FE_TY_CHAR);

	/* The basic types are named by their keywords. */
	CHECK_STR(print_of(basic(&unit, FE_TY_VOID)), "void");
	CHECK_STR(print_of(basic(&unit, FE_TY_BOOL)), "_Bool");
	CHECK_STR(print_of(plain_char), "char");
	CHECK_STR(print_of(basic(&unit, FE_TY_SCHAR)), "signed char");
	CHECK_STR(print_of(basic(&unit, FE_TY_UCHAR)), "unsigned char");
	CHECK_STR(print_of(basic(&unit, FE_TY_SHORT)), "short");
	CHECK_STR(print_of(basic(&unit, FE_TY_USHORT)), "unsigned short");
	CHECK_STR(print_of(plain_int), "int");
	CHECK_STR(print_of(basic(&unit, FE_TY_UINT)), "unsigned int");
	CHECK_STR(print_of(basic(&unit, FE_TY_LONG)), "long");
	CHECK_STR(print_of(basic(&unit, FE_TY_ULONG)), "unsigned long");
	CHECK_STR(print_of(basic(&unit, FE_TY_LLONG)), "long long");
	CHECK_STR(print_of(basic(&unit, FE_TY_ULLONG)), "unsigned long long");
	CHECK_STR(print_of(basic(&unit, FE_TY_FLOAT)), "float");
	CHECK_STR(print_of(basic(&unit, FE_TY_DOUBLE)), "double");
	CHECK_STR(print_of(basic(&unit, FE_TY_LDOUBLE)), "long double");
	CHECK_STR(print_of(basic(&unit, FE_TY_COMPLEX_DOUBLE)), "double _Complex");

	/* Qualifiers come before the type they qualify. */
	CHECK_STR(print_of(fe_type_qualified(&unit.ctx, plain_int, FE_QUAL_VOLATILE)), "volatile int");
	CHECK_STR(print_of(fe_type_qualified(&unit.ctx, plain_int, FE_QUAL_CONST | FE_QUAL_VOLATILE)), "const volatile int");
	type = fe_type_qualified(&unit.ctx, fe_type_qualified(&unit.ctx, plain_int, FE_QUAL_CONST), FE_QUAL_VOLATILE);
	CHECK_STR(print_of(type), "const volatile int");
	CHECK(type->unqualified == plain_int);
	CHECK(fe_type_qualified(&unit.ctx, type, FE_QUAL_CONST) == type);

	/* Pointers and arrays. */
	type = fe_type_pointer(&unit.ctx, fe_type_qualified(&unit.ctx, plain_char, FE_QUAL_CONST));
	CHECK_STR(print_of(type), "pointer to const char");
	type = fe_type_qualified(&unit.ctx, fe_type_pointer(&unit.ctx, plain_int), FE_QUAL_CONST);
	CHECK_STR(print_of(type), "const pointer to int");
	type = fe_type_qualified(&unit.ctx, fe_type_pointer(&unit.ctx, plain_int), FE_QUAL_RESTRICT);
	CHECK_STR(print_of(type), "restrict pointer to int");
	type = fe_type_array(&unit.ctx, fe_type_pointer(&unit.ctx, plain_int), 3, 1);
	CHECK_STR(print_of(type), "array[3] of pointer to int");
	type = fe_type_array(&unit.ctx, plain_int, 0, 0);
	CHECK_STR(print_of(type), "array[] of int");
	type = fe_type_array(&unit.ctx, fe_type_array(&unit.ctx, plain_int, 3, 1), 2, 1);
	CHECK_STR(print_of(type), "array[2] of array[3] of int");
	type = fe_type_array(&unit.ctx, fe_type_qualified(&unit.ctx, plain_int, FE_QUAL_CONST), 2, 1);
	CHECK_STR(print_of(type), "array[2] of const int");
	type = fe_type_qualified(&unit.ctx, fe_type_array(&unit.ctx, plain_int, 2, 1), FE_QUAL_CONST);
	CHECK_STR(print_of(type), "array[2] of const int");

	/* Functions: no parameter information, an empty prototype, parameters and an ellipsis. */
	type = make_function(&unit, basic(&unit, FE_TY_VOID), NULL, 0, 0, 0, 0);
	CHECK_STR(print_of(type), "function() returning void");
	type = make_function(&unit, basic(&unit, FE_TY_VOID), NULL, 0, 1, 0, 0);
	CHECK_STR(print_of(type), "function(void) returning void");
	types[0] = plain_int;
	type = make_function(&unit, plain_int, types, 1, 1, 1, 0);
	CHECK_STR(print_of(type), "function(int, ...) returning int");
	types[0] = fe_type_pointer(&unit.ctx, plain_char);
	types[1] = basic(&unit, FE_TY_LONG);
	type = make_function(&unit, fe_type_qualified(&unit.ctx, plain_int, FE_QUAL_CONST), types, 2, 1, 0, 0);
	CHECK_STR(print_of(type), "function(pointer to char, long) returning const int");
	type = fe_type_pointer(&unit.ctx, make_function(&unit, plain_int, types, 1, 1, 0, 0));
	CHECK_STR(print_of(type), "pointer to function(pointer to char) returning int");

	/* Tagged types: the keyword and the tag, or "<anonymous>". */
	set_member(&members[0], "a", plain_int);
	record = build_record(&unit, FE_TY_STRUCT, "S", members, 1);
	CHECK_STR(print_of(record->type), "struct S");
	CHECK_STR(print_of(fe_type_qualified(&unit.ctx, record->type, FE_QUAL_CONST)), "const struct S");
	anonymous = build_record(&unit, FE_TY_UNION, NULL, members, 1);
	CHECK_STR(print_of(anonymous->type), "union <anonymous>");
	enumeration = fe_record_new(&unit.ctx, FE_TY_ENUM, "E", NULL);
	CHECK_STR(print_of(enumeration->type), "enum E");

	/* Writing appends, and the text stays a string for the next call. */
	zc_buf_init(&out);
	fe_type_print(plain_int, &out);
	zc_buf_puts(&out, " and ");
	fe_type_print(plain_char, &out);
	CHECK_STR((const char *)out.data, "int and char");
	CHECK_U64(out.length, 12);
	zc_buf_free(&out);
	fe_test_close(&unit);
}

/* Checks type anonymous flexible. */
static void
test_type_anonymous_flexible(void)
{
	struct fe_test_unit unit;
	struct fe_member members[3];
	struct fe_record *record;
	struct fe_record *inner;
	struct fe_record *deeper;
	const struct fe_member *found;
	const struct ir_agg *agg;
	const struct fe_type *type;
	const struct fe_type *plain_int;
	uint64_t offset;

	open_unit(&unit, "x86_64");
	plain_int = basic(&unit, FE_TY_INT);

	/* struct {int a; union {int b; float c;}; int d;}: the unnamed union is one member of 4 bytes at 4. */
	set_member(&members[0], "b", plain_int);
	set_member(&members[1], "c", basic(&unit, FE_TY_FLOAT));
	inner = build_record(&unit, FE_TY_UNION, NULL, members, 2);
	set_member(&members[0], "a", plain_int);
	set_member(&members[1], NULL, inner->type);
	members[1].is_anonymous = 1;
	set_member(&members[2], "d", plain_int);
	record = build_record(&unit, FE_TY_STRUCT, "S", members, 3);
	check_layout(record, 12, 4);
	check_member(record, 1, 4, 0);
	check_member(record, 2, 8, 0);

	/* Looking through the unnamed member: c is at 4. */
	found = fe_record_find_member(record, "c", &offset);
	CHECK(found == &inner->members[1]);
	CHECK_U64(offset, 4);
	found = fe_record_find_member(record, "b", &offset);
	CHECK(found == &inner->members[0]);
	CHECK_U64(offset, 4);
	found = fe_record_find_member(record, "d", &offset);
	CHECK(found == &record->members[2]);
	CHECK_U64(offset, 8);
	found = fe_record_find_member(record, "a", NULL);
	CHECK(found == &record->members[0]);
	found = fe_record_find_member(record, "z", &offset);
	CHECK(found == NULL);
	found = fe_record_find_member(record, NULL, &offset);
	CHECK(found == NULL);

	/* union {struct {char x; char y;}; short z;}: y is at 1, and the union is 2 bytes. */
	set_member(&members[0], "x", basic(&unit, FE_TY_CHAR));
	set_member(&members[1], "y", basic(&unit, FE_TY_CHAR));
	inner = build_record(&unit, FE_TY_STRUCT, NULL, members, 2);
	set_member(&members[0], NULL, inner->type);
	members[0].is_anonymous = 1;
	set_member(&members[1], "z", basic(&unit, FE_TY_SHORT));
	record = build_record(&unit, FE_TY_UNION, "V", members, 2);
	check_layout(record, 2, 2);
	found = fe_record_find_member(record, "y", &offset);
	CHECK(found == &inner->members[1]);
	CHECK_U64(offset, 1);

	/* Unnamed members nest: the offsets add. */
	set_member(&members[0], "p", plain_int);
	set_member(&members[1], "q", plain_int);
	deeper = build_record(&unit, FE_TY_STRUCT, NULL, members, 2);
	set_member(&members[0], "r", plain_int);
	set_member(&members[1], NULL, deeper->type);
	members[1].is_anonymous = 1;
	inner = build_record(&unit, FE_TY_STRUCT, NULL, members, 2);
	set_member(&members[0], "t", basic(&unit, FE_TY_CHAR));
	set_member(&members[1], NULL, inner->type);
	members[1].is_anonymous = 1;
	record = build_record(&unit, FE_TY_STRUCT, "W", members, 2);
	check_member(record, 1, 4, 0);
	found = fe_record_find_member(record, "q", &offset);
	CHECK(found == &deeper->members[1]);
	CHECK_U64(offset, 4 + 4 + 4);
	found = fe_record_find_member(record, "r", &offset);
	CHECK(found == &inner->members[0]);
	CHECK_U64(offset, 4);

	/* A flexible array member adds nothing to the size: {char a; int b[];} is 4 bytes, b at 4. */
	type = fe_type_array(&unit.ctx, plain_int, 0, 0);
	set_member(&members[0], "a", basic(&unit, FE_TY_CHAR));
	set_member(&members[1], "b", type);
	members[1].is_flexible = 1;
	record = build_record(&unit, FE_TY_STRUCT, "F", members, 2);
	check_layout(record, 4, 4);
	check_member(record, 1, 4, 0);
	CHECK_I64(record->has_flexible_member, 1);

	/* {int a; char c[];}: c at 4, 4 bytes in all. */
	type = fe_type_array(&unit.ctx, basic(&unit, FE_TY_CHAR), 0, 0);
	set_member(&members[0], "a", plain_int);
	set_member(&members[1], "c", type);
	members[1].is_flexible = 1;
	record = build_record(&unit, FE_TY_STRUCT, "G", members, 2);
	check_layout(record, 4, 4);
	check_member(record, 1, 4, 0);
	agg = fe_type_agg(&unit.ctx, record->type);
	CHECK_U64(agg->leaf_count, 1);
	check_leaf(agg, 0, 0, IR_I32);

	/* {char a; short b[];}: b at 2 and the size 2 (the padding before it counts). */
	type = fe_type_array(&unit.ctx, basic(&unit, FE_TY_SHORT), 0, 0);
	set_member(&members[0], "a", basic(&unit, FE_TY_CHAR));
	set_member(&members[1], "b", type);
	members[1].is_flexible = 1;
	record = build_record(&unit, FE_TY_STRUCT, "H", members, 2);
	check_layout(record, 2, 2);
	check_member(record, 1, 2, 0);

	/* A struct with an ordinary last member has no flexible member. */
	set_member(&members[0], "a", plain_int);
	record = build_record(&unit, FE_TY_STRUCT, "I", members, 1);
	CHECK_I64(record->has_flexible_member, 0);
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
	test_type_sizes();
	test_type_struct_layout();
	test_type_bitfield_layout();
	test_type_size_types();
	test_type_bitfield_targets();
	test_type_packed_aligned();
	test_type_packed_bitfield();
	test_type_bitfield_room();
	test_type_bitfield_leaves();
	test_type_compatible();
	test_type_composite();
	test_type_promotions();
	test_type_usual_arith();
	test_type_ir();
	test_type_agg();
	test_type_print();
	test_type_anonymous_flexible();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_type");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
