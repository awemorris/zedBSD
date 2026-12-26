/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C types: construction and sharing, sizes and alignments from the target,
 * struct and union layout with bit-fields by the psABI rules, compatibility
 * and composite types (C90 6.1.2.6), the conversions' result types, and the
 * IR types and aggregate layouts the code generators classify.
 *
 * A type is a node in the translation unit's arena.  A qualified type is a
 * copy of the plain node with its own qualifier set, and every copy points
 * back to the plain node, so a comparison that ignores qualifiers can start
 * from the plain one.  A struct, union or enum node does not hold its members:
 * all nodes of one tag share one record, which is how two spellings of the
 * same tag are the same type.
 *
 * Procedure referenced: [C90] 6.1.2.5 (types), 6.1.2.6 (compatible type and
 * composite type), 6.2.1.1 (integral promotions), 6.2.1.5 (usual arithmetic
 * conversions), 6.3.2.2 (default argument promotions), 6.5.2.1 (structure
 * and union layout), 6.5.3 (type qualifiers), 6.5.4.3 (function
 * declarators).
 * Values referenced: [X64] 3.1.2 "Aggregates and Unions" and "Bit-Fields"
 * (a member takes the lowest offset that has its alignment, a bit-field lives
 * in a storage unit of its declared type, unnamed bit-fields do not change the
 * alignment of the aggregate); [AAPCS64] 10.1.8 "Bit-fields" (the container
 * rule; the container of an unnamed or zero-width bit-field does change the
 * alignment); [RVPSABI] "C/C++ type details" (a bit-field that would span
 * the alignment boundary of its type starts at the next boundary).
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"

/*
 * The outcomes of asking for the size of a type without a diagnostic.
 */
#define SIZE_OK			0
#define SIZE_INCOMPLETE		1
#define SIZE_FUNCTION		2
#define SIZE_TOO_LARGE		3

/*
 * The largest size, in bytes, a struct or union may have.  It keeps the
 * layout arithmetic, which counts in bits, far from overflowing.
 */
#define RECORD_SIZE_LIMIT	((uint64_t)1 << 48)

/*
 * The most bytes an aggregate may have and still be described by leaves;
 * larger ones are passed in memory by every target.
 */
#define AGG_LEAF_LIMIT		64

/*
 * One pair of tagged types the compatibility test is in the middle of comparing.
 *
 * The pairs form a chain on the C stack, innermost first, so that a type
 * that contains a pointer to itself meets the pair it started from again and
 * the comparison stops there instead of going round for ever.
 */
struct compat_pair {
	const struct fe_record *left;
	const struct fe_record *right;
	const struct compat_pair *outer;
	unsigned depth;			/* the pairs on the chain, this one included */
};

static struct fe_type *type_new(struct fe_ctx *ctx, enum fe_type_kind kind);
static uint64_t round_up(uint64_t value, uint64_t align);
static unsigned basic_size(struct fe_ctx *ctx, enum fe_type_kind kind);
static enum fe_type_kind unsigned_kind_of(enum fe_type_kind kind);
static unsigned basic_align(struct fe_ctx *ctx, enum fe_type_kind kind);
static int func_compatible(const struct fe_type *left, const struct fe_type *right, const struct compat_pair *outer);
static int params_survive_promotion(const struct fe_func_info *info);
static int old_style_matches(const struct fe_func_info *prototype, const struct fe_func_info *old_style);
static void layout_struct(struct fe_ctx *ctx, struct fe_record *record, struct fe_member *members, unsigned count);
static void layout_union(struct fe_ctx *ctx, struct fe_record *record, struct fe_member *members, unsigned count);
static int place_bitfield(struct fe_ctx *ctx, struct fe_member *member, uint64_t *bit_cursor, unsigned *record_align, int packed, unsigned pack_align);
static void place_window_bitfield(struct fe_member *member, uint64_t *bit_cursor, uint64_t unit_bytes, unsigned align);
static int bitfield_uses_window(struct fe_ctx *ctx, const struct fe_member *member);
static void choose_window_units(struct fe_ctx *ctx, const struct fe_record *record, struct fe_member *members, unsigned count);
static void bitfield_room(struct fe_ctx *ctx, const struct fe_record *record, const struct fe_member *members, unsigned count, unsigned index, uint64_t *low, uint64_t *high);
static unsigned covering_unit(uint64_t span);
static int place_union_bitfield(struct fe_ctx *ctx, struct fe_member *member, int packed, unsigned pack_align);
static int member_has_const(const struct fe_type *type);
static void agg_collect(struct fe_ctx *ctx, const struct fe_type *type, uint64_t base, struct zc_vec *leaves);
static void agg_sort(struct zc_vec *leaves);
static void print_type(const struct fe_type *type, struct zc_buf *out, const char *bool_name);
static void layout_flexible_member(struct fe_ctx *ctx, struct fe_record *record, struct fe_member *member, uint64_t *bit_cursor);
static enum zc_ctype basic_ctype(enum fe_type_kind kind);
static enum zc_ctype bitint_container_ctype(unsigned width);
static unsigned type_precision(struct fe_ctx *ctx, const struct fe_type *type);
static unsigned rank_standard_order(enum fe_type_kind kind);
static int type_size_status(struct fe_ctx *ctx, const struct fe_type *type, uint64_t *size);
static unsigned type_natural_align(struct fe_ctx *ctx, const struct fe_type *type);
static unsigned atomic_size_align(struct fe_ctx *ctx, const struct fe_type *type);
static unsigned member_alignment(struct fe_ctx *ctx, const struct fe_member *member, int packed, unsigned pack_align);
static int member_packed(const struct fe_record *record, const struct fe_member *member);
static const struct fe_record *record_holding(const struct fe_record *record, const struct fe_member *member);
static int types_match(const struct fe_type *left, const struct fe_type *right, const struct compat_pair *outer);
static int types_compatible_in(const struct fe_type *left, const struct fe_type *right, const struct compat_pair *outer);
static enum fe_type_kind enum_base_kind(const struct fe_type *type);
static int tags_compatible(const struct fe_record *left, const struct fe_record *right, const struct compat_pair *outer);
static int record_content_matches(const struct fe_record *left, const struct fe_record *right, const struct compat_pair *outer);
static int enum_content_matches(const struct fe_record *left, const struct fe_record *right);
static const struct fe_type *composite_function(struct fe_ctx *ctx, const struct fe_type *left, const struct fe_type *right);
static int param_survives(const struct fe_type *type);
static enum ir_type int_ir_type(unsigned size);
static enum ir_type long_double_ir_type(struct fe_ctx *ctx);
static int type_contains_union(const struct fe_type *type);
static void leaf_add(struct zc_vec *leaves, uint64_t offset, enum ir_type type);
static void bitfield_leaf_add(struct fe_ctx *ctx, const struct fe_member *member, uint64_t base, struct zc_vec *leaves);
static void print_qualifiers(unsigned quals, struct zc_buf *out);
static const char *basic_name(enum fe_type_kind kind);
static int has_named_member(const struct fe_member *members, unsigned count);
static const char *member_label(const struct fe_member *member);
static int member_is_flexible_last(const struct fe_member *members, unsigned count);

/*
 * Returns the shared unqualified basic type of kind.
 */
const struct fe_type *
fe_type_basic(
	struct fe_ctx *ctx,
	enum fe_type_kind kind)
{
	const struct fe_type *type;

	/* Refuses a kind that has no shared node: derived types and tagged types are built, not shared. */
	if ((unsigned)kind >= (unsigned)FE_TY_COUNT)
		zc_internal_error(__FILE__, __LINE__, "type kind out of range");

	type = ctx->basic[kind];
	if (type == NULL)
		zc_internal_error(__FILE__, __LINE__, "no shared type of this kind");

	/* Succeeded: the shared node. */
	return type;
}

/*
 * Returns type with the qualifiers quals added.
 *
 * The qualifiers of an array belong to its elements, so qualifying an array
 * qualifies the element type (C90 6.5.3).  A function type takes none.
 */
const struct fe_type *
fe_type_qualified(
	struct fe_ctx *ctx,
	const struct fe_type *type,
	unsigned quals)
{
	struct fe_type *copy;
	const struct fe_type *element;
	unsigned merged;
	unsigned atomic_align;

	/* A function type cannot be qualified; it stays as it is. */
	if (type->kind == FE_TY_FUNCTION)
		return type;

	/* Moves the qualifiers of an array to its element type. */
	if (type->kind == FE_TY_ARRAY) {
		element = fe_type_qualified(ctx, type->base, quals);
		if (element == type->base)
			return type;

		copy = type_new(ctx, FE_TY_ARRAY);
		*copy = *type;
		copy->unqualified = copy;
		copy->base = element;

		/* A copy of a variable length array has the size of the node it was copied from, held in that node's register. */
		if (copy->is_vla != 0 && copy->vla_origin == NULL)
			copy->vla_origin = type;

		/* Succeeded: a new array type of the qualified elements. */
		return copy;
	}

	/* Adding nothing new leaves the type itself. */
	merged = type->quals | quals;
	if (merged == type->quals)
		return type;

	/* Makes the qualified copy that points back to the plain node. */
	copy = type_new(ctx, type->kind);
	*copy = *type;
	copy->quals = merged;
	copy->unqualified = type->unqualified;

	/*
	 * _Atomic gives the type its atomic alignment again when a typedef had
	 * lowered it, as GCC and clang do, so that an instruction can do the
	 * access; a higher alignment stays, and so does the one that a typedef of
	 * the atomic type itself asks for.
	 */
	if (copy->forced_align != 0 && (type->quals & FE_QUAL_ATOMIC) == 0) {
		atomic_align = atomic_size_align(ctx, copy);
		if (atomic_align > copy->forced_align)
			copy->forced_align = 0;
	}

	/* Succeeded: the qualified node. */
	return copy;
}

/*
 * Returns type with the alignment align, which replaces its own.
 *
 * The aligned attribute of a typedef sets the alignment of the type it names,
 * lower or higher than the natural one, as GCC and clang do; the size stays.
 * A qualified type gets a plain version of the same alignment, so that taking
 * off the qualifiers keeps it.
 */
const struct fe_type *
fe_type_aligned(
	struct fe_ctx *ctx,
	const struct fe_type *type,
	unsigned align)
{
	struct fe_type *copy;
	const struct fe_type *plain;

	/* A type that has the alignment already is the type itself. */
	if (type->forced_align == align)
		return type;

	/* The plain version comes first, for the qualified copy to point back to. */
	plain = NULL;
	if (type->unqualified != type)
		plain = fe_type_aligned(ctx, type->unqualified, align);

	copy = type_new(ctx, type->kind);
	*copy = *type;
	copy->forced_align = align;
	copy->unqualified = copy;
	if (plain != NULL)
		copy->unqualified = plain;

	/* A copy of a variable length array has the size of the node it was copied from, held in that node's register. */
	if (copy->kind == FE_TY_ARRAY && copy->is_vla != 0 && copy->vla_origin == NULL)
		copy->vla_origin = type;

	/* Succeeded: the type of the alignment. */
	return copy;
}

/*
 * Returns the type pointer to pointee.
 */
const struct fe_type *
fe_type_pointer(
	struct fe_ctx *ctx,
	const struct fe_type *pointee)
{
	struct fe_type *type;

	/* A pointer type is a fresh node over its pointee. */
	type = type_new(ctx, FE_TY_POINTER);
	type->base = pointee;
	type->depth = fe_type_depth(pointee) + 1;

	/* Succeeded: the pointer type. */
	return type;
}

/*
 * Returns the type array of length element (complete 0: unknown length).
 */
const struct fe_type *
fe_type_array(
	struct fe_ctx *ctx,
	const struct fe_type *element,
	uint64_t length,
	int complete)
{
	struct fe_type *type;

	/* An array type is a fresh node over its element type. */
	type = type_new(ctx, FE_TY_ARRAY);
	type->base = element;
	type->depth = fe_type_depth(element) + 1;
	type->array_length = length;
	type->array_complete = 0;
	if (complete != 0)
		type->array_complete = 1;

	/* Succeeded: the array type. */
	return type;
}

/*
 * Returns the type function returning ret with the parameter part info.
 */
const struct fe_type *
fe_type_function(
	struct fe_ctx *ctx,
	const struct fe_type *ret,
	const struct fe_func_info *info)
{
	struct fe_type *type;
	unsigned depth;
	unsigned index;
	unsigned part;

	/* A function type is a fresh node over its return type; info is shared, not copied. */
	type = type_new(ctx, FE_TY_FUNCTION);
	type->base = ret;
	type->func = info;

	/* It is one level above the deepest of the return type and the parameter types. */
	depth = fe_type_depth(ret);
	for (index = 0; index < info->param_count; index++) {
		part = fe_type_depth(info->params[index].type);
		if (part > depth)
			depth = part;
	}

	type->depth = depth + 1;

	/* Succeeded: the function type. */
	return type;
}

/*
 * Returns the first function type that stripping pointers and arrays from
 * type reaches, or NULL when there is none.
 */
const struct fe_type *
fe_type_reached_function(
	const struct fe_type *type)
{
	/* Pointers and arrays are stripped one after the other. */
	while (type != NULL && (type->kind == FE_TY_POINTER || type->kind == FE_TY_ARRAY))
		type = type->base;

	if (type != NULL && type->kind == FE_TY_FUNCTION)
		return type;

	/* Succeeded: nothing reaches a function. */
	return NULL;
}

/*
 * Returns type with the calling convention cc on the function type it
 * reaches through pointers and arrays, or type itself when it reaches none.
 */
const struct fe_type *
fe_type_with_call_conv(
	struct fe_ctx *ctx,
	const struct fe_type *type,
	unsigned cc)
{
	struct fe_type *copy;
	struct fe_func_info *info;
	const struct fe_type *inner;
	const struct fe_type *plain;

	/* A function type becomes a copy that has a parameter part of its own. */
	if (type->kind == FE_TY_FUNCTION) {
		info = zc_arena_alloc(&ctx->arena, sizeof(*info), 8);
		if (type->func != NULL)
			*info = *type->func;

		info->call_conv = cc;
		copy = type_new(ctx, FE_TY_FUNCTION);
		*copy = *type;
		copy->unqualified = copy;
		copy->func = info;

		/* Succeeded: the function type with the convention. */
		return copy;
	}

	if (type->kind != FE_TY_POINTER && type->kind != FE_TY_ARRAY)
		return type;

	/* A qualified pointer is rebuilt from its plain node, and qualified again. */
	if (type->quals != 0 && type->kind == FE_TY_POINTER) {
		plain = fe_type_with_call_conv(ctx, type->unqualified, cc);
		if (plain == type->unqualified)
			return type;

		return fe_type_qualified(ctx, plain, type->quals);
	}

	/* The pointer or the array is copied over the changed type below it. */
	inner = fe_type_with_call_conv(ctx, type->base, cc);
	if (inner == type->base)
		return type;

	copy = type_new(ctx, type->kind);
	*copy = *type;
	copy->unqualified = copy;
	copy->base = inner;

	/* A copy of a variable length array has the size of the node it was copied from, held in that node's register. */
	if (copy->kind == FE_TY_ARRAY && copy->is_vla != 0 && copy->vla_origin == NULL)
		copy->vla_origin = type;

	/* Succeeded: the type over the function type that has the convention. */
	return copy;
}

/*
 * Creates the incomplete tag information of a new struct, union or enum, with its type.
 */
struct fe_record *
fe_record_new(
	struct fe_ctx *ctx,
	enum fe_type_kind kind,
	const char *tag,
	const struct zc_loc *loc)
{
	struct fe_record *record;
	struct fe_type *type;

	/* Only the three tagged kinds have a record. */
	if (kind != FE_TY_STRUCT && kind != FE_TY_UNION && kind != FE_TY_ENUM)
		zc_internal_error(__FILE__, __LINE__, "a record is a struct, union or enum");

	/* Starts the record incomplete, with the tag and the place of its first mention. */
	record = zc_arena_alloc(&ctx->arena, sizeof(*record), 8);
	record->kind = kind;
	record->tag = tag;
	record->align = 1;
	if (loc != NULL)
		record->loc = *loc;

	/* An enum has the size of an int whether or not its list is seen. */
	if (kind == FE_TY_ENUM) {
		record->size = basic_size(ctx, FE_TY_ENUM);
		record->align = basic_align(ctx, FE_TY_ENUM);
	}

	/* Makes the unqualified type that every use of the tag shares. */
	type = type_new(ctx, kind);
	type->record = record;
	record->type = type;

	/* Succeeded: the new incomplete tag. */
	return record;
}

/*
 * Returns the levels of derivations and members below type: a struct or union
 * has the depth of its record, which is 0 while the record is incomplete.
 */
unsigned
fe_type_depth(
	const struct fe_type *type)
{
	/* A struct or union is as deep as the members its record holds. */
	if (type->kind == FE_TY_STRUCT || type->kind == FE_TY_UNION)
		return type->record->depth;

	return type->depth;
}

/*
 * Completes a struct or union with its members and lays it out by the target's psABI rules: 0, or -1 after a diagnostic.
 *
 * The record's packed flag and tag alignment are set before this call; the
 * members arrive with their types and widths, and leave with their offsets.
 */
int
fe_record_complete(
	struct fe_ctx *ctx,
	struct fe_record *record,
	const struct fe_member *members,
	unsigned member_count)
{
	struct fe_member *copy;
	struct fe_member *member;
	unsigned index;
	unsigned long errors_before;
	uint64_t size;
	unsigned depth;
	unsigned part;
	int status;
	int has_named;
	int has_const;
	const char *kind_name;

	/* Only a struct or union that is not yet complete can be completed. */
	if (record->kind != FE_TY_STRUCT && record->kind != FE_TY_UNION)
		zc_internal_error(__FILE__, __LINE__, "only a struct or union has members");

	if (record->complete != 0)
		zc_internal_error(__FILE__, __LINE__, "the record is complete already");

	kind_name = "struct";
	if (record->kind == FE_TY_UNION)
		kind_name = "union";

	errors_before = ctx->diag->error_count;

	/* Keeps a copy of the members in the arena, where the layout writes the offsets. */
	copy = zc_arena_alloc(&ctx->arena, (size_t)member_count * sizeof(*copy), 8);
	if (member_count != 0)
		memcpy(copy, members, (size_t)member_count * sizeof(*copy));

	/* Refuses a member that has no size: only a flexible last member may have an unknown length. */
	for (index = 0; index < member_count; index++) {
		member = &copy[index];
		if (member->type->kind == FE_TY_FUNCTION) {
			zc_error(ctx->diag, &member->loc, "field '%s' has function type", member_label(member));
			continue;
		}

		if (member->is_flexible != 0)
			continue;

		status = type_size_status(ctx, member->type, &size);
		if (status == SIZE_INCOMPLETE)
			zc_error(ctx->diag, &member->loc, "field '%s' has incomplete type", member_label(member));
		else if (status == SIZE_TOO_LARGE)
			zc_error(ctx->diag, &member->loc, "field '%s' is too large", member_label(member));
	}

	/* A struct or union without any named member is refused. */
	has_named = has_named_member(copy, member_count);
	if (has_named == 0)
		zc_error(ctx->diag, &record->loc, "%s has no named members", kind_name);

	/* Places every member. */
	if (record->kind == FE_TY_STRUCT)
		layout_struct(ctx, record, copy, member_count);
	else
		layout_union(ctx, record, copy, member_count);

	/* Finds out whether a member is const, which makes the whole struct not assignable. */
	has_const = 0;
	for (index = 0; index < member_count; index++) {
		status = member_has_const(copy[index].type);
		if (status != 0)
			has_const = 1;
	}

	/* The record is one level above its deepest member type. */
	depth = 0;
	for (index = 0; index < member_count; index++) {
		part = fe_type_depth(copy[index].type);
		if (part > depth)
			depth = part;
	}

	/* Publishes the members and the facts about them. */
	record->depth = depth + 1;
	record->members = copy;
	record->member_count = member_count;
	record->has_const_member = has_const;
	record->has_flexible_member = member_is_flexible_last(copy, member_count);
	record->complete = 1;

	/* Reports a layout that was refused after the diagnostic. */
	if (ctx->diag->error_count != errors_before)
		return -1;

	/* Succeeded: the record has its size, alignment and member offsets. */
	return 0;
}

/*
 * Char..ullong, bool, enum (C90 6.1.2.5 "integral types").
 */
int
fe_type_is_integer(
	const struct fe_type *type)
{
	/* The integral types are the kinds from _Bool through unsigned long long, and the enumerations. */
	if (type->kind >= FE_TY_BOOL && type->kind <= FE_TY_ULLONG)
		return 1;

	/* So are the 128-bit integers. */
	if (type->kind == FE_TY_INT128 || type->kind == FE_TY_UINT128)
		return 1;

	if (type->kind == FE_TY_ENUM)
		return 1;

	/* So are the bit-precise types. */
	if (type->kind == FE_TY_BITINT || type->kind == FE_TY_UBITINT)
		return 1;

	/* Everything else is not integral. */
	return 0;
}

/*
 * Tells whether type is an integral or floating type: 1 or 0.
 */
int
fe_type_is_arithmetic(
	const struct fe_type *type)
{
	int integer;

	/* An integral type is arithmetic. */
	integer = fe_type_is_integer(type);
	if (integer != 0)
		return 1;

	/* So are the real floating types. */
	if (type->kind >= FE_TY_FLOAT && type->kind <= FE_TY_LDOUBLE)
		return 1;

	/* Everything else is not arithmetic. */
	return 0;
}

/*
 * Tells whether type is arithmetic, a pointer or nullptr_t: 1 or 0.
 */
int
fe_type_is_scalar(
	const struct fe_type *type)
{
	int arithmetic;

	/* A pointer is a scalar. */
	if (type->kind == FE_TY_POINTER)
		return 1;

	/*
	 * So is nullptr_t.
	 *
	 * Values referenced: [C23] 6.2.5p26 (arithmetic types, pointer types and
	 * the nullptr_t type are collectively called scalar types).
	 */
	if (type->kind == FE_TY_NULLPTR)
		return 1;

	/* So is an arithmetic type. */
	arithmetic = fe_type_is_arithmetic(type);
	if (arithmetic != 0)
		return 1;

	/* Everything else is not a scalar. */
	return 0;
}

/*
 * Plain char by target.
 *
 * An enumeration has the sign of the integer type it is compatible with
 * (int before C23); a floating type is signed too.  A pointer, _Bool and the
 * other unsigned types are not.
 */
int
fe_type_is_signed(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	enum fe_type_kind kind;

	/* An enumeration has the sign of the integer type it is compatible with. */
	kind = type->kind;
	if (kind == FE_TY_ENUM)
		kind = enum_base_kind(type);

	/* The signedness of plain char is the target's. */
	if (kind == FE_TY_CHAR) {
		if (ctx->target->char_is_signed != 0)
			return 1;

		return 0;
	}

	/* The kinds that are signed whatever the target. */
	switch (kind) {
	case FE_TY_SCHAR:
	case FE_TY_SHORT:
	case FE_TY_INT:
	case FE_TY_LONG:
	case FE_TY_LLONG:
	case FE_TY_INT128:
	case FE_TY_ENUM:
	case FE_TY_BITINT:
	case FE_TY_FLOAT:
	case FE_TY_DOUBLE:
	case FE_TY_LDOUBLE:
		return 1;

	default:
		break;
	}

	/* Everything else is unsigned or has no sign. */
	return 0;
}

/*
 * Tells whether a bit-field of type reads as signed: 1 or 0.
 *
 * Values referenced: [AAPCS64] "Enumerated types" (an enumeration is an
 * unsigned int unless it has a negative enumerator); gcc and clang give a C
 * enumeration with no negative enumerator the type unsigned int.
 */
int
fe_type_bitfield_signed(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	/* An enumeration without a negative enumerator is unsigned, unless its underlying type is fixed: then it behaves as that type ([C23] 6.7.3.3p16). */
	if (type->kind == FE_TY_ENUM && type->record->enum_unsigned != 0 && type->record->enum_fixed == 0)
		return 0;

	/* Every other type is as fe_type_is_signed says. */
	return fe_type_is_signed(ctx, type);
}

/*
 * Tells whether the size of type is known: 1 or 0.
 */
int
fe_type_is_complete(
	const struct fe_type *type)
{
	/* An array is complete once its length is known. */
	if (type->kind == FE_TY_ARRAY) {
		if (type->array_complete != 0)
			return 1;

		return 0;
	}

	/* A tagged type is complete once its list of members or enumerators has been seen. */
	if (type->kind == FE_TY_STRUCT || type->kind == FE_TY_UNION || type->kind == FE_TY_ENUM) {
		if (type->record->complete != 0)
			return 1;

		return 0;
	}

	/* void has no size and a function has none either. */
	if (type->kind == FE_TY_VOID || type->kind == FE_TY_FUNCTION)
		return 0;

	/* Every other type has its size from the target. */
	return 1;
}

/*
 * Tells whether type is an object type, that is not a function type: 1 or 0.
 */
int
fe_type_is_object(
	const struct fe_type *type)
{
	/* A function type is the only type that is not an object type. */
	if (type->kind == FE_TY_FUNCTION)
		return 0;

	/* Everything else describes an object, complete or not. */
	return 1;
}

/*
 * Returns the size of type in bytes, or reports that it has none and returns 1.
 *
 * An incomplete type, void and a function type have no size; the 1 keeps the
 * compiler going after the diagnostic.
 */
uint64_t
fe_type_size(
	struct fe_ctx *ctx,
	const struct fe_type *type,
	const struct zc_loc *loc)
{
	struct zc_buf text;
	const char *bool_name;
	uint64_t size;
	int status;

	/* Asks for the size without a diagnostic first. */
	status = type_size_status(ctx, type, &size);
	if (status == SIZE_OK)
		return size;

	/* Names the type in the diagnostic, with the spelling of the standard. */
	zc_buf_init(&text);
	bool_name = "_Bool";
	if (ctx->options->standard >= FE_STD_C23)
		bool_name = "bool";

	print_type(type, &text, bool_name);
	zc_buf_putc(&text, 0);
	text.length--;

	/* Reports why the type has no size. */
	if (status == SIZE_INCOMPLETE)
		zc_error(ctx->diag, loc, "size of incomplete type '%s' is not known", (const char *)text.data);
	else if (status == SIZE_FUNCTION)
		zc_error(ctx->diag, loc, "size of function type '%s' is not defined", (const char *)text.data);
	else
		zc_error(ctx->diag, loc, "size of '%s' is too large", (const char *)text.data);

	zc_buf_free(&text);

	/* Reports 1 so that the caller carries on after the error. */
	return 1;
}

/*
 * Returns the alignment of type in bytes.
 *
 * A type of unknown size has the alignment 1.
 */
unsigned
fe_type_align(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	unsigned align;

	/* The alignment of a typedef's aligned attribute replaces the natural one, lower or higher. */
	if (type->forced_align != 0)
		return type->forced_align;

	align = type_natural_align(ctx, type);

	/* Succeeded: the alignment. */
	return align;
}

/*
 * Tells whether an atomic operation of size bytes on the object a pointer to type names is done by one instruction: 1 or 0.
 *
 * An instruction needs an object aligned to its size, and the type is all
 * that is known of it.  An integer, a pointer or a floating object of that
 * size is accepted with the alignment the ABI gives its type, which on i386
 * is 4 for an 8 byte one; a typedef that lowers the alignment leaves it out,
 * as a structure, a union, an array or a complex object less aligned than its
 * size is left out.
 *
 * Values referenced: the GCC user documentation of __atomic_always_lock_free
 * (the type of the pointer tells the alignment of the object), and what GCC
 * 14 and clang 19 answer for such types on x86_64.
 */
int
fe_type_atomic_is_inline(
	struct fe_ctx *ctx,
	const struct fe_type *type,
	uint64_t size)
{
	uint64_t type_size;
	unsigned align;
	unsigned natural_align;
	int is_single;
	int status;

	/* The instructions have the sizes of the integer types. */
	if (size != 1 && size != 2 && size != 4 && size != 8)
		return 0;

	/* An object aligned to the size is accessed by one whatever it is. */
	align = fe_type_align(ctx, type);
	if (align >= size)
		return 1;

	/* A less aligned one has to be a single value of the size. */
	is_single = fe_type_is_integer(type);
	if (type->kind == FE_TY_POINTER || type->kind == FE_TY_NULLPTR ||
	    type->kind == FE_TY_FLOAT || type->kind == FE_TY_DOUBLE || type->kind == FE_TY_LDOUBLE)
		is_single = 1;

	if (is_single == 0)
		return 0;

	status = type_size_status(ctx, type, &type_size);
	if (status != SIZE_OK || type_size != size)
		return 0;

	/* The alignment of such a value is lower than the size only by the ABI, not by an attribute. */
	natural_align = type_natural_align(ctx, type);
	if (align < natural_align)
		return 0;

	/* Succeeded: an instruction does the operation. */
	return 1;
}

/* Returns the alignment a type has by its kind and by _Atomic, without the aligned attribute of a typedef. */
static unsigned
type_natural_align(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	enum zc_ctype ctype;
	unsigned align;
	unsigned atomic_align;

	/* Takes the natural alignment of the kind. */
	switch (type->kind) {
	case FE_TY_ARRAY:
		align = fe_type_align(ctx, type->base);
		break;

	case FE_TY_STRUCT:
	case FE_TY_UNION:
		align = 1;
		if (type->record->complete != 0)
			align = type->record->align;
		break;

	case FE_TY_VOID:
	case FE_TY_FUNCTION:
		align = 1;
		break;

	case FE_TY_ENUM:
		/* An enumeration aligns as the integer type it is compatible with. */
		align = basic_align(ctx, enum_base_kind(type));
		break;

	case FE_TY_BITINT:
	case FE_TY_UBITINT:
		/* A bit-precise type aligns as the integer type that is its container. */
		ctype = bitint_container_ctype(type->bit_width);
		align = ctx->target->align[ctype];
		break;

	default:
		align = basic_align(ctx, type->kind);
		break;
	}

	/* An atomic type is aligned to its size at least, where it has to be. */
	atomic_align = atomic_size_align(ctx, type);
	if (atomic_align > align)
		align = atomic_align;

	/* Succeeded: the natural alignment. */
	return align;
}

/*
 * Returns the alignment _Atomic asks for by the size of the type, or 0 when
 * it asks for none or the type is not atomic.
 *
 * An atomic type of a size the target can access in one piece is aligned to
 * its size, so that the access cannot straddle a boundary; a target whose
 * atomic_align_to_size is 0 (m68k) keeps the alignment of the type.
 *
 * Values referenced: [C17] 6.2.5p27 (the size, representation and
 * alignment of an atomic type need not be those of the unqualified type).
 * The sizes 1, 2, 4, 8 and 16 are the ones the target accesses in one
 * piece; the alignment of any other size is that of its type, an
 * implementation-defined layout.
 */
static unsigned
atomic_size_align(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	uint64_t size;
	int status;

	/* The qualifier of an array belongs to its elements. */
	if ((type->quals & FE_QUAL_ATOMIC) == 0 || type->kind == FE_TY_ARRAY ||
	    ctx->target->atomic_align_to_size == 0)
		return 0;

	/* Only the sizes of one access count. */
	status = type_size_status(ctx, type, &size);
	if (status != SIZE_OK)
		return 0;

	if (size != 1 && size != 2 && size != 4 && size != 8 && size != 16)
		return 0;

	/* Succeeded: the size is the alignment. */
	return (unsigned)size;
}

/*
 * Returns the alignment __alignof__ gives a type.
 *
 * The i386 ABI aligns double and long long to 4 bytes, but GCC and clang
 * prefer 8 for an object of those types that is not in a record, and
 * __alignof__ reports that preference; the element of an array, the real
 * type of a complex type and the underlying type of an enumeration count as
 * the type.  A type whose alignment the aligned attribute of a typedef set
 * (or an array of one) has that alignment and no preference, as in GCC.
 * Every other target has no such preference.
 *
 * Values referenced: [I386ABI] 2.1.1 Table 2.1 (long long and double are
 * aligned to 4); the preferred alignment is the one GCC's and clang's
 * __alignof__ give (8), which _Alignof does not.
 */
unsigned
fe_type_preferred_align(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	const struct fe_type *element;
	enum fe_type_kind kind;
	enum zc_ctype ctype;
	unsigned align;

	align = fe_type_align(ctx, type);

	/* Only i386 prefers more than its ABI asks. */
	if (ctx->target->arch != ZC_ARCH_I386)
		return align;

	/* The preference is that of the element of an array; an alignment a typedef set on the way is kept as it is. */
	element = type;
	while (element->kind == FE_TY_ARRAY) {
		if (element->forced_align != 0)
			return align;

		element = element->base;
	}

	if (element->forced_align != 0)
		return align;

	/* An enumeration is its underlying type. */
	kind = element->kind;
	if (kind == FE_TY_ENUM)
		kind = enum_base_kind(element);

	/* double, long long and the complex double are preferred at their (real part's) size. */
	switch (kind) {
	case FE_TY_DOUBLE:
	case FE_TY_COMPLEX_DOUBLE:
		ctype = ZC_CT_DOUBLE;
		break;

	case FE_TY_LLONG:
	case FE_TY_ULLONG:
		ctype = ZC_CT_LONG_LONG;
		break;

	default:
		/* Any other type has no preference. */
		return align;
	}

	if (ctx->target->size[ctype] > align)
		align = ctx->target->size[ctype];

	/* Succeeded: the preferred alignment. */
	return align;
}

/*
 * Finds the record whose member list holds member: record, or one of its
 * unnamed members of struct or union type.  Returns NULL when none does.
 */
static const struct fe_record *
record_holding(
	const struct fe_record *record,
	const struct fe_member *member)
{
	const struct fe_member *candidate;
	const struct fe_record *found;
	unsigned index;

	/* A record that has no member list holds nothing. */
	if (record == NULL || record->complete == 0)
		return NULL;

	/* Looks at each member, and into each unnamed member of record type. */
	for (index = 0; index < record->member_count; index++) {
		candidate = &record->members[index];
		if (candidate == member)
			return record;

		if (candidate->is_anonymous == 0)
			continue;

		if (candidate->type->kind != FE_TY_STRUCT && candidate->type->kind != FE_TY_UNION)
			continue;

		found = record_holding(candidate->type->record, member);
		if (found != NULL)
			return found;
	}

	/* The member is not one of this record's. */
	return NULL;
}

/*
 * Returns the alignment a member has in its record.
 *
 * The record that holds the member (record_type's, or that of an unnamed
 * member of it) tells whether the member is packed.
 */
unsigned
fe_member_align(
	struct fe_ctx *ctx,
	const struct fe_type *record_type,
	const struct fe_member *member)
{
	const struct fe_record *holder;
	unsigned align;
	unsigned pack_align;
	int packed;

	/* Finds the record whose list the member is in. */
	holder = record_holding(record_type->record, member);
	packed = 0;
	pack_align = 0;
	if (holder != NULL) {
		if (holder->packed != 0)
			packed = 1;

		pack_align = holder->pack_align;
	}

	align = member_alignment(ctx, member, packed, pack_align);

	/* Succeeded: the alignment of the member. */
	return align;
}

/*
 * Integer conversion order: bool 0, char 1, short 2, int 3, long 4, llong 5,
 * __int128 6.
 */
unsigned
fe_type_rank(
	const struct fe_type *type)
{
	enum fe_type_kind kind;

	/* An enumeration has the rank of the integer type it is compatible with. */
	kind = type->kind;
	if (kind == FE_TY_ENUM)
		kind = enum_base_kind(type);

	/* The rank of each integral kind. */
	switch (kind) {
	case FE_TY_BOOL:
		return 0;

	case FE_TY_CHAR:
	case FE_TY_SCHAR:
	case FE_TY_UCHAR:
		return 1;

	case FE_TY_SHORT:
	case FE_TY_USHORT:
		return 2;

	case FE_TY_INT:
	case FE_TY_UINT:
		return 3;

	case FE_TY_LONG:
	case FE_TY_ULONG:
		return 4;

	case FE_TY_LLONG:
	case FE_TY_ULLONG:
		return 5;

	case FE_TY_INT128:
	case FE_TY_UINT128:
		return 6;

	default:
		break;
	}

	/* A type that is not integral has no rank. */
	return 0;
}

/*
 * Tells whether two types are compatible, qualifiers included (C90 6.1.2.6): 1 or 0.
 */
int
fe_type_compatible(
	const struct fe_type *left,
	const struct fe_type *right)
{
	int match;

	/* No tagged types are being compared yet. */
	match = types_compatible_in(left, right, NULL);

	/* Succeeded: whether the types agree. */
	return match;
}

/*
 * Tells whether the unqualified versions of two types are compatible: 1 or 0.
 */
int
fe_type_compatible_unqualified(
	const struct fe_type *left,
	const struct fe_type *right)
{
	int match;

	/* Compares the plain nodes. */
	match = fe_type_compatible(left->unqualified, right->unqualified);

	/* Succeeded: whether the plain types agree. */
	return match;
}

/*
 * Returns the composite type of two compatible types (C90 6.1.2.6).
 *
 * Precondition: the types are compatible.  The result takes the known length
 * of an array and the parameter types of a prototype.
 */
const struct fe_type *
fe_type_composite(
	struct fe_ctx *ctx,
	const struct fe_type *left,
	const struct fe_type *right)
{
	const struct fe_type *plain;
	const struct fe_type *base;
	const struct fe_type *result;
	uint64_t length;
	int complete;

	/* The same node needs no combining. */
	if (left == right)
		return left;

	/* Combines the plain types and then puts the qualifiers back. */
	if (left->quals != 0) {
		plain = fe_type_composite(ctx, left->unqualified, right->unqualified);
		result = fe_type_qualified(ctx, plain, left->quals);

		/* Succeeded: the qualified composite. */
		return result;
	}

	/* Different kinds are an enumeration against int, which stays as it is. */
	if (left->kind != right->kind)
		return left;

	/* Combines the pointed-to types. */
	if (left->kind == FE_TY_POINTER) {
		base = fe_type_composite(ctx, left->base, right->base);
		if (base == left->base)
			return left;

		result = fe_type_pointer(ctx, base);

		/* Succeeded: a pointer to the composite. */
		return result;
	}

	/*
	 * Combines the element types and takes whichever length is known.
	 *
	 * Procedure referenced: [C99] 6.2.7p3 (an array of known constant size
	 * gives its size; otherwise a variable length array is the composite).
	 */
	if (left->kind == FE_TY_ARRAY) {
		if (left->is_vla != 0 && (right->is_vla != 0 || right->array_complete == 0))
			return left;

		if (right->is_vla != 0 && left->is_vla == 0 && left->array_complete == 0)
			return right;

		if (left->is_vla != 0) {
			result = fe_type_composite(ctx, right, left);
			return result;
		}

		base = fe_type_composite(ctx, left->base, right->base);
		if (base == left->base && left->array_complete != 0)
			return left;

		length = left->array_length;
		complete = left->array_complete;
		if (complete == 0) {
			length = right->array_length;
			complete = right->array_complete;
		}

		result = fe_type_array(ctx, base, length, complete);

		/* Succeeded: an array of the composite elements. */
		return result;
	}

	/* Combines the return types and the parameters. */
	if (left->kind == FE_TY_FUNCTION) {
		result = composite_function(ctx, left, right);

		/* Succeeded: the composite function type. */
		return result;
	}

	/* The basic types and the tagged types are their own composite. */
	return left;
}

/*
 * Returns the type of an integral value after the integral promotions (C90 6.2.1.1).
 *
 * Types narrower than int become int, since int holds every value of them,
 * and an enumeration promotes as the integer type it is compatible with (int
 * before C23); any other integral type is unchanged, with no qualifiers; a
 * type that is not integral is returned as it is.
 */
const struct fe_type *
fe_type_promote(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	const struct fe_type *promoted;
	enum fe_type_kind kind;
	int integer;

	/* An enumeration promotes as the integer type it is compatible with ([C23] 6.7.3.3p16). */
	kind = type->kind;
	if (kind == FE_TY_ENUM)
		kind = enum_base_kind(type);

	/* The narrow types become int. */
	switch (kind) {
	case FE_TY_BOOL:
	case FE_TY_CHAR:
	case FE_TY_SCHAR:
	case FE_TY_UCHAR:
	case FE_TY_SHORT:
	case FE_TY_USHORT:
		promoted = fe_type_basic(ctx, FE_TY_INT);

		/* Succeeded: int. */
		return promoted;

	default:
		break;
	}

	/* An enumeration at least as wide as int becomes its own compatible type. */
	if (type->kind == FE_TY_ENUM) {
		promoted = fe_type_basic(ctx, kind);

		/* Succeeded: the compatible type, unqualified. */
		return promoted;
	}

	/* The value of an integral type has no qualifiers. */
	integer = fe_type_is_integer(type);
	if (integer != 0)
		return type->unqualified;

	/* Succeeded: not an integral type, unchanged. */
	return type;
}

/*
 * Returns the type of an argument that has no parameter type to meet (C90 6.3.2.2).
 *
 * The integral promotions, and float becomes double.
 */
const struct fe_type *
fe_type_default_arg(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	const struct fe_type *promoted;

	/* float is passed as double. */
	if (type->kind == FE_TY_FLOAT) {
		promoted = fe_type_basic(ctx, FE_TY_DOUBLE);

		/* Succeeded: double. */
		return promoted;
	}

	/* The integral promotions do the rest. */
	promoted = fe_type_promote(ctx, type);

	/* Succeeded: the promoted type. */
	return promoted;
}

/*
 * Returns the common type of the operands of an arithmetic operator.
 *
 * Procedure referenced: [C23] 6.3.1.8 (the usual arithmetic conversions: the
 * widest floating type; otherwise the integer promotions, then the same
 * type, then the type of the greater rank when the signedness agrees, the
 * unsigned type when its rank is not less, the signed type when it holds
 * every value of the unsigned one, and otherwise the unsigned type that
 * corresponds to the signed one).  The ranks are those of
 * fe_type_rank_key and what a signed type holds is read from the precision
 * of the two types, so the rules serve every target and the bit-precise types.
 */
const struct fe_type *
fe_type_usual_arith(
	struct fe_ctx *ctx,
	const struct fe_type *left,
	const struct fe_type *right)
{
	const struct fe_type *left_type;
	const struct fe_type *right_type;
	const struct fe_type *result;
	const struct fe_type *signed_type;
	const struct fe_type *unsigned_type;
	unsigned left_rank;
	unsigned right_rank;
	unsigned signed_bits;
	unsigned unsigned_bits;
	int left_integer;
	int right_integer;
	int left_signed;
	int right_signed;
	int same;

	/* If either operand is a floating type, the widest floating type wins. */
	if (left->kind == FE_TY_LDOUBLE || right->kind == FE_TY_LDOUBLE) {
		result = fe_type_basic(ctx, FE_TY_LDOUBLE);
		return result;
	}

	if (left->kind == FE_TY_DOUBLE || right->kind == FE_TY_DOUBLE) {
		result = fe_type_basic(ctx, FE_TY_DOUBLE);
		return result;
	}

	if (left->kind == FE_TY_FLOAT || right->kind == FE_TY_FLOAT) {
		result = fe_type_basic(ctx, FE_TY_FLOAT);
		return result;
	}

	/* Both operands are integral: promotes them first. */
	left_integer = fe_type_is_integer(left);
	right_integer = fe_type_is_integer(right);
	if (left_integer == 0 || right_integer == 0)
		zc_internal_error(__FILE__, __LINE__, "usual arithmetic conversions of a type that is not arithmetic");

	left_type = fe_type_promote(ctx, left);
	right_type = fe_type_promote(ctx, right);

	/* The same type needs no conversion. */
	same = fe_type_compatible(left_type, right_type);
	if (same != 0)
		return left_type;

	left_rank = fe_type_rank_key(ctx, left_type);
	right_rank = fe_type_rank_key(ctx, right_type);

	/* Two types of the same signedness: the one of the higher rank. */
	left_signed = fe_type_is_signed(ctx, left_type);
	right_signed = fe_type_is_signed(ctx, right_type);
	if (left_signed == right_signed) {
		if (left_rank > right_rank)
			return left_type;

		return right_type;
	}

	/* Splits the pair into its signed type and its unsigned type. */
	if (left_signed != 0) {
		signed_type = left_type;
		unsigned_type = right_type;
		if (right_rank >= left_rank)
			return unsigned_type;
	} else {
		signed_type = right_type;
		unsigned_type = left_type;
		if (left_rank >= right_rank)
			return unsigned_type;
	}

	/* The signed type holds every value of the unsigned one when it has more bits: it wins. */
	signed_bits = type_precision(ctx, signed_type);
	unsigned_bits = type_precision(ctx, unsigned_type);
	if (signed_bits > unsigned_bits)
		return signed_type;

	/* Otherwise the unsigned type that corresponds to the signed one. */
	if (signed_type->kind == FE_TY_BITINT) {
		result = fe_type_bitint(ctx, signed_type->bit_width, 1);
		return result;
	}

	result = fe_type_basic(ctx, unsigned_kind_of(signed_type->kind));

	/* Succeeded: the shared type of that kind. */
	return result;
}

/*
 * Returns the type an expression of type has in a value context: arrays and functions become pointers (C90 6.2.2.1).
 */
const struct fe_type *
fe_type_decay(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	const struct fe_type *pointer;

	/* An array becomes a pointer to its element type. */
	if (type->kind == FE_TY_ARRAY) {
		pointer = fe_type_pointer(ctx, type->base);

		/* Succeeded: pointer to the element. */
		return pointer;
	}

	/* A function becomes a pointer to the function. */
	if (type->kind == FE_TY_FUNCTION) {
		pointer = fe_type_pointer(ctx, type);

		/* Succeeded: pointer to the function. */
		return pointer;
	}

	/* Every other type stays. */
	return type;
}

/*
 * Returns the scalar IR type of type, IR_BLK for an aggregate, or IR_VOID.
 *
 * A function type has no IR type; asking for it is a bug of the caller.
 */
enum ir_type
fe_type_ir(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	enum ir_type ir_type;
	enum fe_type_kind kind;
	unsigned size;

	/* The kinds that are not an integer of their size. */
	switch (type->kind) {
	case FE_TY_VOID:
		return IR_VOID;

	case FE_TY_FLOAT:
		return IR_F32;

	case FE_TY_DOUBLE:
		return IR_F64;

	case FE_TY_LDOUBLE:
		ir_type = long_double_ir_type(ctx);

		/* Succeeded: the long double format of the target. */
		return ir_type;

	case FE_TY_ARRAY:
	case FE_TY_STRUCT:
	case FE_TY_UNION:
	case FE_TY_COMPLEX_FLOAT:
	case FE_TY_COMPLEX_DOUBLE:
	case FE_TY_COMPLEX_LDOUBLE:
		return IR_BLK;

	case FE_TY_FUNCTION:
		zc_internal_error(__FILE__, __LINE__, "a function type has no IR type");
		return IR_VOID;

	default:
		break;
	}

	/* A bit-precise type is the integer of its container. */
	if (type->kind == FE_TY_BITINT || type->kind == FE_TY_UBITINT) {
		size = ctx->target->size[bitint_container_ctype(type->bit_width)];
		ir_type = int_ir_type(size);

		/* Succeeded: the container's integer type. */
		return ir_type;
	}

	/* The integral types, enumerations and pointers are integers of their size. */
	kind = type->kind;
	if (kind == FE_TY_ENUM)
		kind = enum_base_kind(type);

	size = basic_size(ctx, kind);
	ir_type = int_ir_type(size);

	/* Succeeded: the integer type. */
	return ir_type;
}

/*
 * Returns the layout of a struct, union or array for the code generators to classify.
 *
 * The leaves are the scalar parts in offset order; an aggregate larger than 64
 * bytes has none.  The layout of a struct or union is kept in its record: one
 * of the natural alignment of the tag, and one for each lower alignment a type
 * of the tag has.
 */
const struct ir_agg *
fe_type_agg(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	struct zc_vec leaves;
	const struct ir_agg *agg;
	struct ir_agg *flagged;
	struct fe_record *record;
	struct fe_record_agg *other;
	uint64_t size;
	unsigned align;
	unsigned flags;
	int status;
	int has_union;
	int is_complex;

	/*
	 * The code generators take the alignment of the layout for the alignment
	 * of the object, so a type whose aligned attribute lowers it has a layout
	 * of its own.  A higher alignment (an aligned attribute of a typedef, or
	 * an atomic type aligned to its size) keeps the layout of the plain tag:
	 * the object is aligned at least that much.  The calling conventions pass
	 * and return every such type as the plain tag, as clang does: by the
	 * tag's alignment, which the layout records apart (abi_align).
	 */
	align = fe_type_align(ctx, type);

	/* A struct or union that was laid out before for this alignment has its answer. */
	record = NULL;
	if (type->kind == FE_TY_STRUCT || type->kind == FE_TY_UNION) {
		record = type->record;
		if (align > record->align)
			align = record->align;

		/* The layout of the natural alignment is the one most types share. */
		if (align == record->align && record->agg != NULL)
			return record->agg;

		/* So does one laid out before for another alignment. */
		for (other = record->aligned_aggs;
		     other != NULL;
		     other = other->next) {
			if (other->align == align)
				return other->agg;
		}
	}

	/* The layout needs the size, so the type must be complete. */
	status = type_size_status(ctx, type, &size);
	if (status != SIZE_OK)
		zc_internal_error(__FILE__, __LINE__, "aggregate layout of a type with no size");

	/* Collects the scalar leaves of an aggregate small enough to be described by them. */
	zc_vec_init(&leaves, sizeof(struct ir_agg_leaf));
	if (size <= AGG_LEAF_LIMIT) {
		agg_collect(ctx, type, 0, &leaves);
		agg_sort(&leaves);
	}

	/* Builds the layout in the module, which sorts and copies the leaves. */
	agg = ir_agg_new(ctx->module, size, align, (unsigned)leaves.count, leaves.items);
	zc_vec_free(&leaves);

	/* The construction function takes no flags, so they are set on the new layout. */
	has_union = type_contains_union(type);
	is_complex = fe_type_is_complex(type);
	flags = 0;
	if (has_union != 0)
		flags |= IR_AGG_UNION;

	if (is_complex != 0)
		flags |= IR_AGG_COMPLEX;

	flagged = (struct ir_agg *)agg;
	flagged->flags = flags;

	/* The calling conventions place a struct or union by the alignment of its tag, which a typedef may have lowered. */
	if (record != NULL)
		flagged->abi_align = record->align;

	/* Keeps the layout of a tagged type with its record, under the alignment it was built for. */
	if (record != NULL && align == record->align) {
		record->agg = agg;
	} else if (record != NULL) {
		other = zc_arena_alloc(&ctx->arena, sizeof(*other), 8);
		other->align = align;
		other->agg = agg;
		other->next = record->aligned_aggs;
		record->aligned_aggs = other;
	}

	/* Succeeded: the layout. */
	return agg;
}

/*
 * Finds a member by name, also through the unnamed struct and union members.
 *
 * The direct members are looked at first; then each unnamed member is searched
 * in declaration order, depth first.  *offset gets the byte offset of the
 * member from the start of record.
 */
const struct fe_member *
fe_record_find_member(
	const struct fe_record *record,
	const char *name,
	uint64_t *offset)
{
	const struct fe_member *member;
	const struct fe_member *found;
	uint64_t inner_offset;
	unsigned index;
	int different;

	/* Nothing is found by no name or in a record that has no member list. */
	if (name == NULL || record == NULL || record->complete == 0)
		return NULL;

	/* Looks at the direct members first. */
	for (index = 0; index < record->member_count; index++) {
		member = &record->members[index];
		if (member->name == NULL)
			continue;

		different = strcmp(member->name, name);
		if (different != 0)
			continue;

		/* Succeeded: the member is a direct one. */
		if (offset != NULL)
			*offset = member->offset;

		return member;
	}

	/* Looks through the unnamed struct and union members, each from its own start. */
	for (index = 0; index < record->member_count; index++) {
		member = &record->members[index];
		if (member->is_anonymous == 0)
			continue;

		if (member->type->record == NULL)
			continue;

		found = fe_record_find_member(member->type->record, name, &inner_offset);
		if (found == NULL)
			continue;

		/* Succeeded: the member is inside an unnamed member. */
		if (offset != NULL)
			*offset = member->offset + inner_offset;

		return found;
	}

	/* No member has that name. */
	return NULL;
}

/*
 * Gets the const and volatile qualifiers of the unnamed members on the way to
 * a member: the member has them, as it has those of the object it is a part
 * of.  0 for a direct member and for a name the record does not have.
 */
unsigned
fe_record_member_quals(
	const struct fe_record *record,
	const char *name)
{
	const struct fe_member *member;
	const struct fe_member *found;
	unsigned quals;
	unsigned index;
	int different;

	/* Nothing is found by no name or in a record that has no member list. */
	if (name == NULL || record == NULL || record->complete == 0)
		return 0;

	/* A direct member passes through no unnamed one. */
	for (index = 0; index < record->member_count; index++) {
		member = &record->members[index];
		if (member->name == NULL)
			continue;

		different = strcmp(member->name, name);
		if (different == 0)
			return 0;
	}

	/* The unnamed member that holds the name gives its own qualifiers and those below it. */
	for (index = 0; index < record->member_count; index++) {
		member = &record->members[index];
		if (member->is_anonymous == 0 || member->type->record == NULL)
			continue;

		found = fe_record_find_member(member->type->record, name, NULL);
		if (found == NULL)
			continue;

		quals = member->type->quals & (FE_QUAL_CONST | FE_QUAL_VOLATILE);
		quals |= fe_record_member_quals(member->type->record, name);

		/* Succeeded: the qualifiers on the path to the member. */
		return quals;
	}

	/* No member has that name. */
	return 0;
}

/*
 * Writes type in words to out, such as "pointer to const int", for diagnostics and tests.
 *
 * The text is followed by a NUL that is not counted in out->length, so
 * out->data can be used as a string until more is appended.  Returns 0.
 */
int
fe_type_print(
	const struct fe_type *type,
	struct zc_buf *out)
{
	/* Writes the words. */
	print_type(type, out, "_Bool");

	/* Ends the text with a NUL that is not part of the length. */
	zc_buf_putc(out, 0);
	out->length--;

	/* Succeeded: the type is written. */
	return 0;
}

/*
 * Any VLA in the derivation chain (C99 6.7.5), found by walking base and is_vla.
 */
int
fe_type_is_variably_modified(
	const struct fe_type *type)
{
	const struct fe_type *current;

	/* Follows the derivation from the outermost type down to the innermost. */
	current = type;
	while (current != NULL) {
		if (current->kind == FE_TY_ARRAY && current->is_vla != 0)
			return 1;

		if (current->kind != FE_TY_POINTER && current->kind != FE_TY_ARRAY && current->kind != FE_TY_FUNCTION)
			break;

		current = current->base;
	}

	/* No array of variable length was found. */
	return 0;
}

/*
 * FE_TY_COMPLEX_*.
 */
int
fe_type_is_complex(
	const struct fe_type *type)
{
	/* The three complex kinds are consecutive. */
	if (type->kind >= FE_TY_COMPLEX_FLOAT && type->kind <= FE_TY_COMPLEX_LDOUBLE)
		return 1;

	/* Every other kind is not complex. */
	return 0;
}

/*
 * Makes a new variable length array type of element (header contract).
 *
 * Procedure referenced: [C99] 6.7.5.2p4 (an array whose size is not a
 * constant, or whose element type has no constant size, is a variable
 * length array type; one with size * is of unspecified size and is
 * complete).  The node is complete and its size is not known here, so its
 * array_length stays 0 and fe_type_size gives 0.
 */
const struct fe_type *
fe_type_vla(
	struct fe_ctx *ctx,
	const struct fe_type *element,
	struct fe_expr *length)
{
	struct fe_type *type;

	/* Every call makes its own node, so two declarations never share a run-time size. */
	type = type_new(ctx, FE_TY_ARRAY);
	type->base = element;
	type->depth = fe_type_depth(element) + 1;
	type->array_complete = 1;
	type->is_vla = 1;
	type->vla_length = length;

	/* Succeeded: the variable length array type. */
	return type;
}

/*
 * Returns the real type of a complex type: float for float _Complex, double
 * for double _Complex and long double for long double _Complex.
 *
 * The type is the shared unqualified node, so the qualifiers of the complex
 * type play no part.
 *
 * Values referenced: [C99] 6.2.5 paragraphs 11 to 13 (a complex type is
 * named after the real floating type of its two parts).
 */
const struct fe_type *
fe_type_complex_part(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	const struct fe_type *part;

	/* The part type is chosen by the kind of the complex type. */
	switch (type->kind) {
	case FE_TY_COMPLEX_FLOAT:
		part = ctx->basic[FE_TY_FLOAT];
		break;

	case FE_TY_COMPLEX_DOUBLE:
		part = ctx->basic[FE_TY_DOUBLE];
		break;

	case FE_TY_COMPLEX_LDOUBLE:
		part = ctx->basic[FE_TY_LDOUBLE];
		break;

	default:
		/* The caller promised a complex type. */
		zc_internal_error(__FILE__, __LINE__, "the real type of a type that is not complex");
		part = ctx->basic[FE_TY_DOUBLE];
		break;
	}

	/* Succeeded: the shared node of the part type. */
	return part;
}

/*
 * Returns the atomic type _Atomic(type): type with the atomic qualifier added
 * to the qualifiers it has.
 *
 * Procedure referenced: [C17] 6.7.2.4p4 and 6.7.3p3 (the atomic qualifier
 * shall not be applied to an array type or a function type, and the type
 * name of the specifier shall not be one that is already atomic); the
 * caller has diagnosed those, and such a type is returned unchanged.
 */
const struct fe_type *
fe_type_atomic(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	const struct fe_type *result;

	/* An array, a function and an atomic type take no new qualifier. */
	if (type->kind == FE_TY_ARRAY || type->kind == FE_TY_FUNCTION)
		return type;

	if ((type->quals & FE_QUAL_ATOMIC) != 0)
		return type;

	/* The other qualifiers stay. */
	result = fe_type_qualified(ctx, type, type->quals | FE_QUAL_ATOMIC);

	/* Succeeded: the atomic type. */
	return result;
}

/*
 * Returns the bit-precise integer type _BitInt(width), or unsigned
 * _BitInt(width) when is_unsigned is nonzero.
 */
const struct fe_type *
fe_type_bitint(
	struct fe_ctx *ctx,
	unsigned width,
	int is_unsigned)
{
	struct fe_type *type;
	unsigned slot;

	/* The caller has checked the width against the constraint; one that is outside it here is a bug. */
	if (width < 1 || width > FE_BITINT_MAXWIDTH)
		zc_internal_error(__FILE__, __LINE__, "bit-precise width out of range");

	if (is_unsigned == 0 && width < 2)
		zc_internal_error(__FILE__, __LINE__, "signed bit-precise width below 2");

	/* Takes the node made for this width and signedness before, so that two uses compare equal. */
	slot = 0;
	if (is_unsigned != 0)
		slot = 1;

	if (ctx->bitint_types[slot][width] != NULL)
		return ctx->bitint_types[slot][width];

	/* Makes the node once; it is unqualified and its own plain version. */
	if (is_unsigned != 0)
		type = type_new(ctx, FE_TY_UBITINT);
	else
		type = type_new(ctx, FE_TY_BITINT);

	type->bit_width = width;
	ctx->bitint_types[slot][width] = type;

	/* Succeeded: the shared node. */
	return type;
}

/*
 * Tells whether type is a bit-precise integer type: 1 or 0.
 */
int
fe_type_is_bitint(
	const struct fe_type *type)
{
	/* The two kinds are the bit-precise types, qualified or not. */
	if (type->kind == FE_TY_BITINT || type->kind == FE_TY_UBITINT)
		return 1;

	/* Everything else, an enumeration included, is not. */
	return 0;
}

/*
 * Tells whether type is __int128 or unsigned __int128: 1 or 0.
 */
int
fe_type_is_int128(
	const struct fe_type *type)
{
	/* The two kinds are the 128-bit integers, qualified or not. */
	if (type->kind == FE_TY_INT128 || type->kind == FE_TY_UINT128)
		return 1;

	/* Everything else is not. */
	return 0;
}

/*
 * Returns a key that orders the integer conversion ranks of the target.
 *
 * Procedure referenced: [C23] 6.3.1.1p1 (a greater width gives a greater
 * rank; a standard integer type is above a bit-precise type of the same
 * width; bool is below every other standard type; unsigned types and
 * enumerations take the rank of their signed or compatible type; char,
 * signed char and unsigned char are equal).  The key is the width, then
 * one bit for a standard type, then the order of the standard types that
 * share a width (bool, char, short, int, long, long long).
 */
unsigned
fe_type_rank_key(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	enum fe_type_kind kind;
	unsigned width;
	unsigned key;

	/* An enumeration has the rank of the integer type it is compatible with. */
	kind = type->kind;
	if (kind == FE_TY_ENUM)
		kind = enum_base_kind(type);

	/* A bit-precise type has its width, and no standard bit. */
	if (kind == FE_TY_BITINT || kind == FE_TY_UBITINT) {
		key = type->bit_width << 4;
		return key;
	}

	/* Only the integer kinds have a rank. */
	if ((kind < FE_TY_BOOL || kind > FE_TY_ULLONG) && kind != FE_TY_INT128 && kind != FE_TY_UINT128)
		zc_internal_error(__FILE__, __LINE__, "the rank of a type that is not an integer type");

	/* bool has one value bit; the others have their size in bits. */
	width = 1;
	if (kind != FE_TY_BOOL)
		width = basic_size(ctx, kind) * 8;

	key = (width << 4) | 8 | rank_standard_order(kind);

	/* Succeeded: the key. */
	return key;
}

/* Returns the order of a standard integer kind among the standard kinds of one width: bool 0, char 1, short 2, int 3, long 4, long long 5, __int128 6. */
static unsigned
rank_standard_order(
	enum fe_type_kind kind)
{
	/* The order is the one of C90 6.2.1.1 with long long above long. */
	switch (kind) {
	case FE_TY_CHAR:
	case FE_TY_SCHAR:
	case FE_TY_UCHAR:
		return 1;

	case FE_TY_SHORT:
	case FE_TY_USHORT:
		return 2;

	case FE_TY_INT:
	case FE_TY_UINT:
		return 3;

	case FE_TY_LONG:
	case FE_TY_ULONG:
		return 4;

	case FE_TY_LLONG:
	case FE_TY_ULLONG:
		return 5;

	case FE_TY_INT128:
	case FE_TY_UINT128:
		return 6;

	default:
		break;
	}

	/* Succeeded: bool is the lowest. */
	return 0;
}

/*
 * Returns the C type whose size and alignment a bit-precise type of width
 * bits has: the smallest of char, short, int and long long that holds it.
 *
 * Values referenced: [X64] and [AAPCS64] (_BitInt(N) for N up to 64 has the
 * size and alignment of the smallest integer type that holds N bits).
 */
static enum zc_ctype
bitint_container_ctype(
	unsigned width)
{
	/* Each container holds the widths up to its own. */
	if (width <= 8)
		return ZC_CT_CHAR;

	if (width <= 16)
		return ZC_CT_SHORT;

	if (width <= 32)
		return ZC_CT_INT;

	/* Succeeded: long long, the container of the widest. */
	return ZC_CT_LONG_LONG;
}

/* Returns the precision of an integer type in bits: the value bits and the sign bit. */
static unsigned
type_precision(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	enum fe_type_kind kind;

	/* A bit-precise type has the width it was declared with. */
	if (type->kind == FE_TY_BITINT || type->kind == FE_TY_UBITINT)
		return type->bit_width;

	/* An enumeration has the precision of the integer type it is compatible with. */
	kind = type->kind;
	if (kind == FE_TY_ENUM)
		kind = enum_base_kind(type);

	/* bool has one bit. */
	if (kind == FE_TY_BOOL)
		return 1;

	/* Succeeded: the standard types fill their size. */
	return basic_size(ctx, kind) * 8;
}

/* Returns a new zero-filled type node (arena) */
static struct fe_type *
type_new(
	struct fe_ctx *ctx,
	enum fe_type_kind kind)
{
	struct fe_type *type;

	/* The node comes from the translation unit's arena, zero filled. */
	type = zc_arena_alloc(&ctx->arena, sizeof(*type), 8);
	type->kind = kind;

	/* A node with no qualifiers is its own plain version. */
	type->unqualified = type;

	/* Succeeded: the new node. */
	return type;
}

/* Align is a power of two. */
static uint64_t
round_up(
	uint64_t value,
	uint64_t align)
{
	uint64_t mask;

	/* Adds the largest possible padding and clears the low bits. */
	mask = align - 1;
	return (value + mask) & ~mask;
}

/* Returns the size of a basic type from target->size. */
static unsigned
basic_size(
	struct fe_ctx *ctx,
	enum fe_type_kind kind)
{
	enum zc_ctype ctype;
	unsigned size;

	/* _Bool is one byte whatever char is. */
	if (kind == FE_TY_BOOL)
		return 1;

	/* A 128-bit integer is 16 bytes on every target that has it. */
	if (kind == FE_TY_INT128 || kind == FE_TY_UINT128)
		return 16;

	/* The size from the target's table; a complex type is two of its real type. */
	ctype = basic_ctype(kind);
	size = ctx->target->size[ctype];
	if (kind >= FE_TY_COMPLEX_FLOAT && kind <= FE_TY_COMPLEX_LDOUBLE)
		size = size * 2;

	/* Succeeded: the size in bytes. */
	return size;
}

/* Returns the unsigned integer kind that corresponds to a signed kind of int, long, long long or __int128. */
static enum fe_type_kind
unsigned_kind_of(
	enum fe_type_kind kind)
{
	/* The unsigned kind of each signed kind that can lose the contest. */
	switch (kind) {
	case FE_TY_LONG:
		return FE_TY_ULONG;

	case FE_TY_LLONG:
		return FE_TY_ULLONG;

	case FE_TY_INT128:
		return FE_TY_UINT128;

	default:
		break;
	}

	/* Succeeded: int, the only other signed kind left after the promotions. */
	return FE_TY_UINT;
}

/* Returns the alignment of a basic type from the target. */
static unsigned
basic_align(
	struct fe_ctx *ctx,
	enum fe_type_kind kind)
{
	enum zc_ctype ctype;

	/* _Bool is one byte whatever char is. */
	if (kind == FE_TY_BOOL)
		return 1;

	/* A 128-bit integer is aligned to its 16 bytes on every target that has it. */
	if (kind == FE_TY_INT128 || kind == FE_TY_UINT128)
		return 16;

	/* The alignment from the target's table; a complex type aligns as its real type. */
	ctype = basic_ctype(kind);
	return ctx->target->align[ctype];
}

/* Tells whether two function types agree, return type and parameters (C90 6.5.4.3). */
static int
func_compatible(
	const struct fe_type *left,
	const struct fe_type *right,
	const struct compat_pair *outer)
{
	const struct fe_func_info *left_info;
	const struct fe_func_info *right_info;
	unsigned index;
	int left_prototyped;
	int right_prototyped;
	int match;

	/* The return types must agree. */
	match = types_compatible_in(left->base, right->base, outer);
	if (match == 0)
		return 0;

	left_info = left->func;
	right_info = right->func;

	/* Functions of different calling conventions are not the same type. */
	if (FE_FUNC_IS_MS(left_info) != FE_FUNC_IS_MS(right_info))
		return 0;
	if (FE_FUNC_REGPARM(left_info) != FE_FUNC_REGPARM(right_info))
		return 0;

	left_prototyped = 0;
	right_prototyped = 0;
	if (left_info != NULL && left_info->prototyped != 0)
		left_prototyped = 1;

	if (right_info != NULL && right_info->prototyped != 0)
		right_prototyped = 1;

	/* With no parameter information on either side nothing more can disagree. */
	if (left_prototyped == 0 && right_prototyped == 0)
		return 1;

	/* Two prototypes: the same count, the same ellipsis, and compatible parameters once qualifiers are dropped. */
	if (left_prototyped != 0 && right_prototyped != 0) {
		if (left_info->param_count != right_info->param_count)
			return 0;

		if (left_info->variadic != right_info->variadic)
			return 0;

		for (index = 0; index < left_info->param_count; index++) {
			match = types_compatible_in(left_info->params[index].type->unqualified, right_info->params[index].type->unqualified, outer);
			if (match == 0)
				return 0;
		}

		return 1;
	}

	/* A prototype against an identifier-list definition. */
	if (left_prototyped != 0 && right_info != NULL && right_info->old_style != 0) {
		match = old_style_matches(left_info, right_info);
		return match;
	}

	if (right_prototyped != 0 && left_info != NULL && left_info->old_style != 0) {
		match = old_style_matches(right_info, left_info);
		return match;
	}

	/* A prototype against a declaration with no parameter list: every parameter must survive the default promotions. */
	if (left_prototyped != 0) {
		match = params_survive_promotion(left_info);
		return match;
	}

	match = params_survive_promotion(right_info);
	return match;
}

/* Every type equals its default promotion, no ellipsis. */
static int
params_survive_promotion(
	const struct fe_func_info *info)
{
	unsigned index;
	int survives;

	/* An ellipsis cannot be matched by a call that has no prototype. */
	if (info->variadic != 0)
		return 0;

	/* Each parameter type must be one the default promotions leave alone. */
	for (index = 0; index < info->param_count; index++) {
		survives = param_survives(info->params[index].type);
		if (survives == 0)
			return 0;
	}

	/* Succeeded: no parameter is changed by the promotions. */
	return 1;
}

/* Tells whether an old-style definition agrees with a prototype (C90 6.5.4.3) */
static int
old_style_matches(
	const struct fe_func_info *prototype,
	const struct fe_func_info *old_style)
{
	unsigned index;
	int match;

	/* The counts must agree and the prototype has no ellipsis. */
	if (prototype->variadic != 0)
		return 0;

	if (prototype->param_count != old_style->param_count)
		return 0;

	/* Each prototype parameter is compatible with the promoted type of the definition's parameter. */
	for (index = 0; index < prototype->param_count; index++) {
		match = fe_type_compatible_unqualified(prototype->params[index].type, old_style->params[index].type);
		if (match == 0)
			return 0;
	}

	/* Succeeded: the definition agrees with the prototype. */
	return 1;
}

/* Lays out a struct's members with padding and bit-fields. */
static void
layout_struct(
	struct fe_ctx *ctx,
	struct fe_record *record,
	struct fe_member *members,
	unsigned count)
{
	struct fe_member *member;
	uint64_t cursor;
	uint64_t offset;
	uint64_t size;
	unsigned align;
	unsigned index;
	int status;

	/* The running alignment of the struct is kept in the record while the members are placed. */
	cursor = 0;
	record->align = 1;
	record->size = 0;

	/* Places the members in order; cursor counts bits from the start of the struct. */
	for (index = 0; index < count; index++) {
		member = &members[index];
		if (member->is_flexible != 0) {
			layout_flexible_member(ctx, record, member, &cursor);
			continue;
		}

		if (member->is_bitfield != 0) {
			place_bitfield(ctx, member, &cursor, &record->align, member_packed(record, member), record->pack_align);
			continue;
		}

		/* An ordinary member takes the lowest offset that has its alignment. */
		align = member_alignment(ctx, member, record->packed, record->pack_align);
		status = type_size_status(ctx, member->type, &size);
		if (status != SIZE_OK)
			size = 0;

		offset = round_up((cursor + 7) / 8, align);
		if (offset > RECORD_SIZE_LIMIT || size > RECORD_SIZE_LIMIT - offset) {
			zc_error(ctx->diag, &record->loc, "struct is too large");
			return;
		}

		member->offset = offset;
		cursor = (offset + size) * 8;
		if (align > record->align)
			record->align = align;
	}

	/* The alignment requested on the tag raises the struct's alignment. */
	if (record->forced_align > record->align)
		record->align = record->forced_align;

	/* The size is a multiple of the alignment. */
	record->size = round_up((cursor + 7) / 8, record->align);

	/* The units of the windowed bit-fields are chosen once the size is known. */
	choose_window_units(ctx, record, members, count);
}

/* Lays out a union's members at offset 0. */
static void
layout_union(
	struct fe_ctx *ctx,
	struct fe_record *record,
	struct fe_member *members,
	unsigned count)
{
	struct fe_member *member;
	uint64_t largest;
	uint64_t size;
	unsigned align;
	unsigned index;
	int affects_align;
	int status;

	/* Every member starts at the start of the union. */
	largest = 0;
	record->align = 1;
	record->size = 0;

	/* Finds the largest member and the strictest alignment. */
	for (index = 0; index < count; index++) {
		member = &members[index];
		member->offset = 0;
		member->bit_offset = 0;
		if (member->is_flexible != 0)
			continue;

		size = 0;
		if (member->is_bitfield != 0) {
			/* A bit-field counts the bytes of its bits; only a named one sets the alignment, except on arm64, where the container type counts without exception for an unnamed bit-field ([AAPCS64] "Bit-fields"); in a packed union only a zero-width one on arm64 does. */
			size = (member->bit_width + 7) / 8;
			place_union_bitfield(ctx, member, member_packed(record, member), record->pack_align);
			affects_align = 0;
			if (member->name != NULL || ctx->target->arch == ZC_ARCH_ARM64)
				affects_align = 1;

			if (member_packed(record, member) != 0 && member->bit_width != 0)
				affects_align = 0;

			if (affects_align != 0) {
				align = fe_type_align(ctx, member->type);
				if (member->bit_width != 0 && record->pack_align != 0 && align > record->pack_align)
					align = record->pack_align;

				if (align > record->align)
					record->align = align;
			}

			/* An alignment asked for on a named field is the union's too, capped by #pragma pack. */
			if (member->name != NULL && member->forced_align != 0) {
				align = member->forced_align;
				if (record->pack_align != 0 && align > record->pack_align)
					align = record->pack_align;

				if (align > record->align)
					record->align = align;
			}
		} else {
			align = member_alignment(ctx, member, record->packed, record->pack_align);
			status = type_size_status(ctx, member->type, &size);
			if (status != SIZE_OK)
				size = 0;

			if (align > record->align)
				record->align = align;
		}

		if (size > largest)
			largest = size;
	}

	/* The alignment requested on the tag raises the union's alignment. */
	if (record->forced_align > record->align)
		record->align = record->forced_align;

	/* The size is a multiple of the alignment. */
	record->size = round_up(largest, record->align);

	/* The units of the windowed bit-fields are chosen once the size is known. */
	choose_window_units(ctx, record, members, count);
}

/*
 * Places one bit-field in a storage unit by the psABI rules: 0, or -1 after a diagnostic.
 *
 * Every target puts a bit-field in a unit of its declared type and starts it
 * at the next unit boundary when it would cross the end of the unit.  The
 * general rule is a window: a field of a type of size S and alignment A lies
 * where it fits in a window of S bytes that starts at a multiple of A, else
 * it starts at the next multiple of A (GCC's excess_unit_span in
 * stor-layout.c and the test (FieldOffset & (FieldAlign - 1)) + FieldSize >
 * StorageUnitSize of clang's ItaniumRecordLayoutBuilder::LayoutBitField).
 * Where A equals S (every integer type of x86_64, arm64, riscv64 and ppc64,
 * and of ppc32 and i386 but long long) the window is the S-aligned unit, and
 * the code below places the field in it.  Where A is below S (long long on
 * i386, and every type on m68k) place_window_bitfield places it and
 * choose_window_units picks the unit that is read and written.  Where A is
 * above S (a typedef that raises the alignment of an integer type) the code
 * below follows clang: the field lies in the S-aligned unit of S bytes and
 * moves to the next multiple of A only when it would cross the end of that
 * unit, while the type still gives A to the struct.  GCC differs there:
 * S / A is 0 in its excess_unit_span, so every such field starts at the next
 * multiple of A.  With I16 an int aligned to 16, struct { char c; I16 b : 4; }
 * has size 16 in clang and here, and 32 in GCC.
 *
 * The targets differ in two things.
 *
 * Whether an unnamed or zero-width bit-field gives its type's alignment to
 * the struct:
 * - x86_64: no ([X64] 3.1.2 "Bit-Fields": unnamed bit-fields' types do not
 *   affect the alignment of a structure or union);
 * - arm64: yes ([AAPCS64] "Bit-fields": the container type contributes to
 *   the alignment of the aggregate without exception for zero-sized or
 *   anonymous bit-fields);
 * - riscv64: no ([RVPSABI] "Bit-Fields": unnamed nonzero length bit-fields
 *   do not affect the alignment of the struct, and a zero length bit-field
 *   is aligned by its declared type and does not affect the alignment);
 * - the other targets: no, as on x86_64.
 *
 * The order in which the bits of a unit are given out: a little endian
 * target starts at the least significant bit of the unit; a big endian
 * target starts at the most significant bit ([PPCABI] 3 "Bit-fields",
 * [ELFV2] 2.1.2.3).  The position kept in the member counts from the least
 * significant bit of the unit's value in both, so the code that reads and
 * writes a field needs one set of shifts.
 *
 * In a packed struct, and when the bit-field itself is declared packed, a
 * bit-field takes the next bit, whatever its type, and a named or unnamed
 * one gives the struct no alignment (GCC's update_alignment_for_field
 * limits a packed field to one byte).  A
 * zero-width bit-field is not packed: it still moves the next member to the
 * next multiple of its type's alignment, and gives that alignment to the
 * struct where an unnamed bit-field does so (arm64).  The unit that is read
 * and written is chosen by choose_window_units, as for a window.
 *
 * The unit a bit-field is placed in may cover bytes of members that are not
 * bit-fields ({char c; unsigned x:24;} places x in the unit of 4 bytes at
 * offset 0 after c's byte, and {char c; unsigned x:8; char d;} in a unit of 4
 * that holds c and d).  Those bytes are other memory locations ([C11] 3.14),
 * so choose_window_units narrows the unit of every named bit-field of a
 * struct that does not lie where it may be written.
 */
static int
place_bitfield(
	struct fe_ctx *ctx,
	struct fe_member *member,
	uint64_t *bit_cursor,
	unsigned *record_align,
	int packed,
	unsigned pack_align)
{
	uint64_t unit_bytes;
	uint64_t unit_bits;
	uint64_t unit_start;
	uint64_t start;
	unsigned align;
	unsigned forced;
	unsigned width;
	int affects_align;
	int uses_window;
	int status;

	/* The storage unit has the size of the declared type. */
	status = type_size_status(ctx, member->type, &unit_bytes);
	if (status != SIZE_OK)
		unit_bytes = 1;

	member->bit_unit = (unsigned)unit_bytes;
	member->bit_avail = 0;
	align = fe_type_align(ctx, member->type);
	width = member->bit_width;
	unit_bits = unit_bytes * 8;
	if (width > unit_bits) {
		zc_error(ctx->diag, &member->loc, "width of bit-field '%s' exceeds its type", member_label(member));
		return -1;
	}

	/* A named bit-field's type sets the alignment of the struct; an unnamed or zero-width one does so only where the target says. */
	affects_align = 0;
	if (member->name != NULL && width != 0)
		affects_align = 1;

	if (ctx->target->arch == ZC_ARCH_ARM64)
		affects_align = 1;

	if (packed != 0 && width != 0)
		affects_align = 0;

	/* A zero width moves the next member to the next boundary of the type's alignment and takes no bits. */
	if (width == 0) {
		*bit_cursor = round_up(*bit_cursor, (uint64_t)align * 8);

		member->offset = *bit_cursor / 8;
		member->bit_offset = 0;
		if (affects_align != 0 && align > *record_align)
			*record_align = align;

		/* Succeeded: the boundary is passed. */
		return 0;
	}

	/* An alignment asked for on the field moves its first bit to a multiple of it, packed or not, capped by #pragma pack; a named field gives that alignment to the struct. */
	if (member->forced_align != 0) {
		forced = member->forced_align;
		if (pack_align != 0 && forced > pack_align)
			forced = pack_align;

		*bit_cursor = round_up(*bit_cursor, (uint64_t)forced * 8);
		if (member->name != NULL && forced > *record_align)
			*record_align = forced;
	}

	/* A packed field or one under #pragma pack starts at the next bit; its unit is chosen with the size of the struct. */
	if (packed != 0 || pack_align != 0) {
		member->offset = *bit_cursor / 8;
		member->bit_offset = (unsigned)(*bit_cursor % 8);
		member->bit_unit = 1;
		*bit_cursor = *bit_cursor + width;
		if (packed == 0 && affects_align != 0) {
			if (align > pack_align)
				align = pack_align;

			if (align > *record_align)
				*record_align = align;
		}

		/* Succeeded: the bit-field is placed. */
		return 0;
	}

	/* A type aligned to less than its size gives a field a window at any multiple of the alignment. */
	uses_window = bitfield_uses_window(ctx, member);
	if (uses_window != 0) {
		place_window_bitfield(member, bit_cursor, unit_bytes, align);

		if (affects_align != 0 && align > *record_align)
			*record_align = align;

		/* Succeeded: the bit-field is placed. */
		return 0;
	}

	/* A bit-field that would cross the end of its unit starts at the next unit that has its alignment. */
	unit_start = (*bit_cursor / unit_bits) * unit_bits;
	if (*bit_cursor + width > unit_start + unit_bits)
		*bit_cursor = round_up(*bit_cursor, (uint64_t)align * 8);

	/* The member is the unit that holds its first bit, and the bit offset counts from the unit value's low end. */
	member->offset = (*bit_cursor / unit_bits) * unit_bytes;
	start = *bit_cursor - member->offset * 8;
	if (ctx->target->big_endian != 0)
		member->bit_offset = (unsigned)(unit_bits - start - width);
	else
		member->bit_offset = (unsigned)start;

	*bit_cursor = *bit_cursor + width;
	if (affects_align != 0 && align > *record_align)
		*record_align = align;

	/* Succeeded: the bit-field is placed. */
	return 0;
}

/*
 * Tells whether a bit-field is placed in a window of its type's size at any
 * multiple of the type's alignment: 1 when the target is m68k or the type is
 * aligned to less than its size (long long on i386), else 0.
 *
 * Values referenced: the struct layouts that the GCC of the tree's m68k
 * toolchain gives, observed on sample structs (WS428's m68k notes); for i386
 * the layouts of clang and of gcc -m32.
 */
static int
bitfield_uses_window(
	struct fe_ctx *ctx,
	const struct fe_member *member)
{
	uint64_t size;
	int status;

	/* m68k aligns every type to at most 2 bytes. */
	if (ctx->target->arch == ZC_ARCH_M68K)
		return 1;

	/* A type of unknown size keeps the unit of one byte. */
	status = type_size_status(ctx, member->type, &size);
	if (status != SIZE_OK)
		return 0;

	/* A type aligned to less than its size has a window that is not its aligned unit. */
	if (fe_type_align(ctx, member->type) < size)
		return 1;

	return 0;
}

/*
 * Places a non-empty bit-field of a windowed type.
 *
 * Bits are given out from the least significant end of the first byte and
 * a field of type T goes where it lies within a window of sizeof(T) bytes
 * that starts at a multiple of the alignment of T, else it starts at the
 * next such multiple.
 *
 * The window can reach beyond the struct (a struct holding one unsigned
 * bit-field of 3 bits is 2 bytes on m68k), so the unit that is read and
 * written is chosen by choose_window_units when the size is known.  Until
 * then member->offset and bit_offset give the first bit as a byte and the
 * bit within it.
 */
static void
place_window_bitfield(
	struct fe_member *member,
	uint64_t *bit_cursor,
	uint64_t unit_bytes,
	unsigned align)
{
	uint64_t window_start;
	unsigned width;

	/* The field starts where it fits in the window, or at the next multiple of the alignment. */
	width = member->bit_width;
	window_start = (*bit_cursor / 8 / align) * align;
	if (*bit_cursor + width > window_start * 8 + unit_bytes * 8)
		*bit_cursor = round_up(*bit_cursor, (uint64_t)align * 8);

	/* Provisional: the first bit. */
	member->offset = *bit_cursor / 8;
	member->bit_offset = (unsigned)(*bit_cursor % 8);
	member->bit_unit = 1;
	*bit_cursor = *bit_cursor + width;
}

/*
 * Picks the unit that reads and writes each named bit-field of a struct, and
 * each windowed or packed bit-field of a union, once the size of the record
 * is known.
 *
 * A bit-field is one memory location together with the bit-fields next to it
 * that no zero-width bit-field separates, and a member that is not a
 * bit-field is another ([C11] 3.14 and 6.7.2.1p11), so the unit must not
 * cover a byte of a member that is not a bit-field nor cross a zero-width
 * bit-field: reading and writing such a byte would write back the value it
 * had, which loses a concurrent store to it and is more than a volatile
 * access of the field.  The padding between the members may be written
 * (6.2.6.1p6).  bitfield_room gives the bytes the unit may lie in.
 *
 * The bytes the field touches decide the unit.  The unit of a field that is
 * not windowed or packed stays where it was placed when it lies in the room.
 * Otherwise the choice is, in this order:
 * - the smallest of 1, 2, 4 and 8 bytes that covers the field's bytes, set
 *   to end at the field's last byte when the record has the bytes before it,
 *   or else to start at the record, when it lies in the room;
 * - a unit of 1, 2, 4 or 8 bytes that is at a multiple of its size and covers
 *   the field's bytes, the smallest first, when it lies in the room;
 * - the smallest unit that covers the field's bytes, starting at the first
 *   byte when it lies in the room, else ending at the last byte;
 * - a unit that starts at the field's first byte and reaches beyond the
 *   room: member->bit_avail gives the bytes of it that lie in the room, which
 *   are the only ones read and written, and the field's bits are all in them.
 * A field that touches 9 bytes, which only a packed record has, is an error.
 * An unnamed field is never read or written and keeps no unit.
 */
static void
choose_window_units(
	struct fe_ctx *ctx,
	const struct fe_record *record,
	struct fe_member *members,
	unsigned count)
{
	struct fe_member *member;
	uint64_t first_bit;
	uint64_t first;
	uint64_t last;
	uint64_t span;
	uint64_t start;
	uint64_t low;
	uint64_t high;
	unsigned avail;
	unsigned candidate;
	unsigned unit;
	unsigned index;
	int provisional;
	int chosen;

	for (index = 0; index < count; index++) {
		member = &members[index];
		if (member->is_bitfield == 0 || member->bit_width == 0 || member->name == NULL)
			continue;

		/* A windowed, packed or #pragma pack bit-field has only its first bit; any other has the unit it was placed in. */
		provisional = bitfield_uses_window(ctx, member);
		if (member_packed(record, member) != 0 || record->pack_align != 0)
			provisional = 1;

		if (provisional == 0 && record->kind != FE_TY_STRUCT)
			continue;

		/* The first bit in memory order, before the member is changed. */
		if (provisional != 0 || ctx->target->big_endian == 0)
			first_bit = member->offset * 8 + member->bit_offset;
		else
			first_bit = member->offset * 8 + (uint64_t)member->bit_unit * 8 - member->bit_offset - member->bit_width;

		first = first_bit / 8;
		last = (first_bit + member->bit_width - 1) / 8;
		span = last - first + 1;
		if (span > 8) {
			if (member_packed(record, member) != 0)
				zc_error(ctx->diag, &member->loc, "packed bit-field '%s' spans %u bytes, which no access of 1, 2, 4 or 8 bytes within the record covers", member_label(member), (unsigned)span);
			else
				zc_error(ctx->diag, &member->loc, "bit-field '%s' spans %u bytes, which this target does not support", member_label(member), (unsigned)span);

			continue;
		}

		bitfield_room(ctx, record, members, count, index, &low, &high);

		/* The unit now: the one placed, or the one that covers the field's bytes and ends at the last byte when the record has the bytes before it, or else starts at the record. */
		if (provisional == 0) {
			unit = member->bit_unit;
			start = member->offset;
		} else {
			unit = covering_unit(span);
			start = first;
			if (span != unit) {
				if (last + 1 >= unit)
					start = last + 1 - unit;
				else
					start = 0;
			}
		}

		avail = 0;
		chosen = 0;
		if (start >= low && start + unit <= high)
			chosen = 1;

		/* Unchanged: a field that was placed in a unit that lies in the room keeps it. */
		if (chosen != 0 && provisional == 0)
			continue;

		/* A unit at a multiple of its size, the smallest first. */
		for (candidate = covering_unit(span); chosen == 0 && candidate <= 8; candidate *= 2) {
			start = first - first % candidate;
			if (start + candidate > last && start >= low && start + candidate <= high) {
				chosen = 1;
				unit = candidate;
			}
		}

		/* A unit at the first byte, or ending at the last byte, that is not at a multiple of its size. */
		if (chosen == 0) {
			unit = covering_unit(span);
			if (first + unit <= high) {
				start = first;
				chosen = 1;
			} else if (last + 1 >= low + unit) {
				start = last + 1 - unit;
				chosen = 1;
			}
		}

		/* No unit lies in the room: the unit starts at the first byte, and the bytes of it in the room are read and written in pieces. */
		if (chosen == 0) {
			start = first;
			avail = (unsigned)(high - start);
		}

		member->offset = start;
		member->bit_unit = unit;
		member->bit_avail = avail;
		if (ctx->target->big_endian != 0)
			member->bit_offset = (unsigned)((uint64_t)unit * 8 - (first_bit - start * 8) - member->bit_width);
		else
			member->bit_offset = (unsigned)(first_bit - start * 8);
	}
}

/*
 * Finds the bytes a bit-field's unit may lie in: [*low, *high) of the record.
 *
 * The room is bounded by the nearest member before the field that is not a
 * bit-field (its end) or is a zero-width bit-field (its offset), and by the
 * nearest one after it that is either (its offset); the bit-fields between
 * are one memory location with the field and are skipped.  A union's members
 * share every byte, so its room is the whole record.
 */
static void
bitfield_room(
	struct fe_ctx *ctx,
	const struct fe_record *record,
	const struct fe_member *members,
	unsigned count,
	unsigned index,
	uint64_t *low,
	uint64_t *high)
{
	const struct fe_member *other;
	uint64_t size;
	unsigned scan;
	int status;

	/* The whole record unless a neighbor says otherwise. */
	*low = 0;
	*high = record->size;
	if (record->kind != FE_TY_STRUCT)
		return;

	/* The nearest member before that is a boundary. */
	for (scan = index; scan > 0; scan--) {
		other = &members[scan - 1];
		if (other->is_bitfield != 0) {
			if (other->bit_width != 0)
				continue;

			*low = other->offset;
			break;
		}

		status = type_size_status(ctx, other->type, &size);
		if (status != SIZE_OK)
			size = 0;

		*low = other->offset + size;
		break;
	}

	/* The nearest member after that is a boundary. */
	for (scan = index + 1; scan < count; scan++) {
		other = &members[scan];
		if (other->is_bitfield != 0 && other->bit_width != 0)
			continue;

		*high = other->offset;
		break;
	}
}

/*
 * Returns the size in bytes (1, 2, 4 or 8) of the smallest unit that holds
 * span bytes (1 to 8): the sizes the IR can load.  A span of 5, 6 or 7
 * bytes uses the unit of 8, which the caller checks against the record.
 */
static unsigned
covering_unit(
	uint64_t span)
{
	/* The sizes the IR can load. */
	if (span <= 1)
		return 1;

	if (span == 2)
		return 2;

	if (span <= 4)
		return 4;

	return 8;
}

/*
 * Gives a union's bit-field its unit and bit position.
 *
 * A bit-field in a union starts at the unit's first bit (the least
 * significant on a little endian target, the most significant on a big
 * endian one).  The unit of a windowed type or of a packed union is chosen
 * by choose_window_units.  Returns 0, or -1 after a diagnostic.
 */
static int
place_union_bitfield(
	struct fe_ctx *ctx,
	struct fe_member *member,
	int packed,
	unsigned pack_align)
{
	uint64_t unit_bytes;
	unsigned unit;
	int uses_window;
	int status;

	/* The unit is the declared type's size. */
	status = type_size_status(ctx, member->type, &unit_bytes);
	if (status != SIZE_OK)
		unit_bytes = 1;

	unit = (unsigned)unit_bytes;
	member->bit_unit = unit;
	member->bit_avail = 0;
	if (member->bit_width > unit * 8) {
		zc_error(ctx->diag, &member->loc, "width of bit-field '%s' exceeds its type", member_label(member));
		return -1;
	}

	/* A windowed type or a packed or #pragma pack union gets the unit from choose_window_units, which knows the size of the union. */
	uses_window = bitfield_uses_window(ctx, member);
	if ((uses_window != 0 || packed != 0 || pack_align != 0) && member->bit_width != 0) {
		member->bit_unit = 1;
		return 0;
	}

	member->bit_unit = unit;
	member->bit_offset = 0;
	if (ctx->target->big_endian != 0)
		member->bit_offset = unit * 8 - member->bit_width;

	/* Succeeded: the bit-field is placed. */
	return 0;
}

/* Const anywhere in a member (recursively) */
static int
member_has_const(
	const struct fe_type *type)
{
	int has_const;

	/* A const member makes the struct not assignable. */
	if ((type->quals & FE_QUAL_CONST) != 0)
		return 1;

	/* An array of const elements, or elements that contain const. */
	if (type->kind == FE_TY_ARRAY) {
		has_const = member_has_const(type->base);
		return has_const;
	}

	/* A struct or union that holds a const member. */
	if (type->kind == FE_TY_STRUCT || type->kind == FE_TY_UNION) {
		if (type->record->has_const_member != 0)
			return 1;
	}

	/* No const inside. */
	return 0;
}

/* Collects the scalar leaves of a type at base for an aggregate layout. */
static void
agg_collect(
	struct fe_ctx *ctx,
	const struct fe_type *type,
	uint64_t base,
	struct zc_vec *leaves)
{
	const struct fe_record *record;
	const struct fe_member *member;
	uint64_t element_size;
	uint64_t index;
	unsigned member_index;
	unsigned part_size;
	enum ir_type part_type;
	enum ir_type scalar_type;
	int status;

	/* Takes the parts of each kind of type. */
	switch (type->kind) {
	case FE_TY_VOID:
	case FE_TY_FUNCTION:
		return;

	case FE_TY_ARRAY:
		/* An array is its elements, one after another. */
		if (type->array_complete == 0)
			return;

		status = type_size_status(ctx, type->base, &element_size);
		if (status != SIZE_OK || element_size == 0)
			return;

		for (index = 0; index < type->array_length; index++)
			agg_collect(ctx, type->base, base + index * element_size, leaves);

		return;

	case FE_TY_STRUCT:
	case FE_TY_UNION:
		/* A struct or union is its members, which overlap in a union. */
		record = type->record;
		for (member_index = 0; member_index < record->member_count; member_index++) {
			member = &record->members[member_index];
			if (member->is_flexible != 0)
				continue;

			if (member->is_bitfield == 0) {
				agg_collect(ctx, member->type, base + member->offset, leaves);
				continue;
			}

			/* Each named bit-field is one leaf over the bytes of its bits; a zero-width one holds no data. */
			if (member->bit_width == 0)
				continue;

			/* An unnamed bit-field holds no data either, but the riscv64 floating-point flattening counts it as an integer member ([RVPSABI] "Hardware Floating-point Calling Convention", as GCC and clang do), so there it is a leaf too. */
			if (member->name == NULL && ctx->target->arch != ZC_ARCH_RISCV64)
				continue;

			bitfield_leaf_add(ctx, member, base, leaves);
		}

		return;

	case FE_TY_COMPLEX_FLOAT:
	case FE_TY_COMPLEX_DOUBLE:
	case FE_TY_COMPLEX_LDOUBLE:
		/* A complex value is two real parts side by side. */
		part_type = IR_F32;
		if (type->kind == FE_TY_COMPLEX_DOUBLE)
			part_type = IR_F64;

		if (type->kind == FE_TY_COMPLEX_LDOUBLE)
			part_type = long_double_ir_type(ctx);

		part_size = basic_size(ctx, type->kind) / 2;
		leaf_add(leaves, base, part_type);
		leaf_add(leaves, base + part_size, part_type);
		return;

	case FE_TY_INT128:
	case FE_TY_UINT128:
		/* A 128-bit integer is two 64-bit halves side by side: the back ends see no 128-bit leaf. */
		leaf_add(leaves, base, IR_I64);
		leaf_add(leaves, base + 8, IR_I64);
		return;

	default:
		break;
	}

	/* Every other type is one scalar. */
	scalar_type = fe_type_ir(ctx, type);
	leaf_add(leaves, base, scalar_type);
}

/* Stable insertion sort by offset. */
static void
agg_sort(
	struct zc_vec *leaves)
{
	struct ir_agg_leaf *items;
	struct ir_agg_leaf moving;
	size_t index;
	size_t position;

	/* Moves each leaf back past the leaves with a larger offset; equal offsets keep their order. */
	items = leaves->items;
	for (index = 1; index < leaves->count; index++) {
		moving = items[index];
		position = index;
		while (position > 0 && items[position - 1].offset > moving.offset) {
			items[position] = items[position - 1];
			position--;
		}

		items[position] = moving;
	}
}

/*
 * Writes a type in words, as fe_type_print does, with bool_name as the
 * name of the boolean type.
 *
 * Values referenced: [C23] 6.4.1 paragraph 3 (bool is the spelling of _Bool
 * in C23, so its diagnostics name the type bool).
 */
static void
print_type(
	const struct fe_type *type,
	struct zc_buf *out,
	const char *bool_name)
{
	const struct fe_func_info *info;
	const char *tag;
	unsigned index;

	/* Qualifiers come first: "const pointer to int", "const int". */
	print_qualifiers(type->quals, out);

	/* Describes the kind of type, from the outside in. */
	switch (type->kind) {
	case FE_TY_POINTER:
		zc_buf_puts(out, "pointer to ");
		print_type(type->base, out, bool_name);
		return;

	case FE_TY_ARRAY:
		if (type->is_vla != 0)
			zc_buf_puts(out, "array[*] of ");
		else if (type->array_complete != 0)
			zc_buf_printf(out, "array[%lu] of ", (unsigned long)type->array_length);
		else
			zc_buf_puts(out, "array[] of ");

		print_type(type->base, out, bool_name);
		return;

	case FE_TY_FUNCTION:
		/* The parameters: nothing for no parameter information, "void" for an empty list. */
		info = type->func;
		zc_buf_puts(out, "function(");
		if (info != NULL && info->prototyped != 0 && info->param_count == 0) {
			zc_buf_puts(out, "void");
		} else if (info != NULL && info->prototyped != 0) {
			for (index = 0; index < info->param_count; index++) {
				if (index != 0)
					zc_buf_puts(out, ", ");

				print_type(info->params[index].type, out, bool_name);
			}

			if (info->variadic != 0)
				zc_buf_puts(out, ", ...");
		}

		zc_buf_puts(out, ")");
		if (FE_FUNC_IS_MS(info))
			zc_buf_puts(out, " __attribute__((ms_abi))");

		if (FE_FUNC_REGPARM(info) != 0) {
			zc_buf_puts(out, " __attribute__((regparm(");
			zc_buf_putc(out, (char)('0' + (int)FE_FUNC_REGPARM(info)));
			zc_buf_puts(out, ")))");
		}

		zc_buf_puts(out, " returning ");
		print_type(type->base, out, bool_name);
		return;

	case FE_TY_STRUCT:
	case FE_TY_UNION:
	case FE_TY_ENUM:
		/* A tagged type is its keyword and its tag. */
		tag = type->record->tag;
		if (tag == NULL)
			tag = "<anonymous>";

		zc_buf_puts(out, basic_name(type->kind));
		zc_buf_putc(out, ' ');
		zc_buf_puts(out, tag);
		return;

	case FE_TY_BITINT:
		zc_buf_printf(out, "_BitInt(%u)", type->bit_width);
		return;

	case FE_TY_UBITINT:
		zc_buf_printf(out, "unsigned _BitInt(%u)", type->bit_width);
		return;

	default:
		break;
	}

	/* The basic types are named by their keywords. */
	if (type->kind == FE_TY_BOOL)
		zc_buf_puts(out, bool_name);
	else
		zc_buf_puts(out, basic_name(type->kind));
}

/* Places a flexible array member at the end of a struct. */
static void
layout_flexible_member(
	struct fe_ctx *ctx,
	struct fe_record *record,
	struct fe_member *member,
	uint64_t *bit_cursor)
{
	const struct fe_type *element;
	uint64_t offset;
	unsigned align;

	/* The member has the alignment of its element type and adds no size of its own. */
	element = member->type;
	if (element->kind == FE_TY_ARRAY)
		element = element->base;

	align = fe_type_align(ctx, element);
	if (member_packed(record, member) != 0)
		align = 1;

	if (member->forced_align > align)
		align = member->forced_align;

	if (record->pack_align != 0 && align > record->pack_align)
		align = record->pack_align;

	/* Starts at the first offset that has the alignment, and counts the padding before it in the size. */
	offset = round_up((*bit_cursor + 7) / 8, align);
	member->offset = offset;
	*bit_cursor = offset * 8;
	if (align > record->align)
		record->align = align;
}

/* Returns the entry of target->size and align that holds a basic type's size and alignment. */
static enum zc_ctype
basic_ctype(
	enum fe_type_kind kind)
{
	/* Each basic kind is stored as one of the target's C types. */
	switch (kind) {
	case FE_TY_BOOL:
	case FE_TY_CHAR:
	case FE_TY_SCHAR:
	case FE_TY_UCHAR:
		return ZC_CT_CHAR;

	case FE_TY_SHORT:
	case FE_TY_USHORT:
		return ZC_CT_SHORT;

	case FE_TY_INT:
	case FE_TY_UINT:
	case FE_TY_ENUM:
		return ZC_CT_INT;

	case FE_TY_LONG:
	case FE_TY_ULONG:
		return ZC_CT_LONG;

	case FE_TY_LLONG:
	case FE_TY_ULLONG:
		return ZC_CT_LONG_LONG;

	case FE_TY_FLOAT:
	case FE_TY_COMPLEX_FLOAT:
		return ZC_CT_FLOAT;

	case FE_TY_DOUBLE:
	case FE_TY_COMPLEX_DOUBLE:
		return ZC_CT_DOUBLE;

	case FE_TY_LDOUBLE:
	case FE_TY_COMPLEX_LDOUBLE:
		return ZC_CT_LONG_DOUBLE;

	case FE_TY_POINTER:
		return ZC_CT_POINTER;

	case FE_TY_NULLPTR:
		/*
		 * nullptr_t has the size and alignment of a pointer to a character
		 * type.
		 *
		 * Values referenced: [C23] 7.21.2p3 (nullptr_t has the same
		 * representation and alignment requirements as a pointer to
		 * character type).
		 */
		return ZC_CT_POINTER;

	default:
		break;
	}

	/* A kind with no entry of its own has no size from the table. */
	zc_internal_error(__FILE__, __LINE__, "this type kind has no size of its own");
	return ZC_CT_CHAR;
}

/* Finds the size of type without a diagnostic: SIZE_OK with *size set, or the reason it has none. */
static int
type_size_status(
	struct fe_ctx *ctx,
	const struct fe_type *type,
	uint64_t *size)
{
	uint64_t element_size;
	uint64_t largest;
	int status;

	/* A type with no size reports zero. */
	*size = 0;

	/* Takes the size by kind. */
	switch (type->kind) {
	case FE_TY_VOID:
		return SIZE_INCOMPLETE;

	case FE_TY_FUNCTION:
		return SIZE_FUNCTION;

	case FE_TY_ARRAY:
		/* An array is its element size times its length, when both are known. */
		if (type->array_complete == 0)
			return SIZE_INCOMPLETE;

		status = type_size_status(ctx, type->base, &element_size);
		if (status != SIZE_OK)
			return status;

		largest = (uint64_t)0 - 1;
		if (type->array_length != 0 && element_size > largest / type->array_length)
			return SIZE_TOO_LARGE;

		*size = element_size * type->array_length;
		return SIZE_OK;

	case FE_TY_STRUCT:
	case FE_TY_UNION:
		/* A struct or union has the size its record was given when it was completed. */
		if (type->record->complete == 0)
			return SIZE_INCOMPLETE;

		*size = type->record->size;
		return SIZE_OK;

	case FE_TY_ENUM:
		/* An enumeration has the size of the integer type it is compatible with once its list is known. */
		if (type->record->complete == 0)
			return SIZE_INCOMPLETE;

		*size = basic_size(ctx, enum_base_kind(type));
		return SIZE_OK;

	case FE_TY_BITINT:
	case FE_TY_UBITINT:
		/* A bit-precise type has the size of the integer type that is its container. */
		*size = ctx->target->size[bitint_container_ctype(type->bit_width)];
		return SIZE_OK;

	default:
		break;
	}

	/* Every other type has its size from the target. */
	*size = basic_size(ctx, type->kind);
	return SIZE_OK;
}

/* Returns the alignment of a member in a struct or union: its type's, 1 when the record or the member is packed, raised by its own request, capped by #pragma pack. */
static unsigned
member_alignment(
	struct fe_ctx *ctx,
	const struct fe_member *member,
	int packed,
	unsigned pack_align)
{
	unsigned align;

	/* The type's alignment, or no padding at all in a packed struct or for a packed member. */
	align = fe_type_align(ctx, member->type);
	if (packed != 0 || member->is_packed != 0)
		align = 1;

	/* An alignment requested on the member raises it, packed or not. */
	if (member->forced_align > align)
		align = member->forced_align;

	/* #pragma pack caps the alignment of a member, including _Alignas and aligned. */
	if (pack_align != 0 && align > pack_align)
		align = pack_align;

	/* Succeeded: the alignment. */
	return align;
}

/* Tells whether a member is placed as in a packed record: the record is packed, or the member was declared packed; 1 or 0. */
static int
member_packed(
	const struct fe_record *record,
	const struct fe_member *member)
{
	/* Packed on the tag packs every member. */
	if (record->packed != 0)
		return 1;

	/* Packed on the member packs that member alone. */
	if (member->is_packed != 0)
		return 1;

	/* The member is placed by its type. */
	return 0;
}

/* Tells whether two types are compatible, qualifiers included, while the tagged types in outer are being compared: 1 or 0. */
static int
types_compatible_in(
	const struct fe_type *left,
	const struct fe_type *right,
	const struct compat_pair *outer)
{
	int match;

	/* The same node is compatible with itself. */
	if (left == right)
		return 1;

	/* Qualifiers must agree. */
	if (left->quals != right->quals)
		return 0;

	/* Compares the types without their qualifiers. */
	match = types_match(left, right, outer);

	/* Succeeded: whether the structures agree. */
	return match;
}

/* Returns the kind of the integer type an enumeration is compatible with: its underlying type's, or int. */
static enum fe_type_kind
enum_base_kind(
	const struct fe_type *type)
{
	/* An enumeration without a recorded underlying type is compatible with int. */
	if (type->record->enum_underlying == NULL)
		return FE_TY_INT;

	/* Succeeded: the kind of the fixed or chosen underlying type. */
	return type->record->enum_underlying->kind;
}

/* Tells whether two types of the same qualifiers have the same structure (C90 6.1.2.6). */
static int
types_match(
	const struct fe_type *left,
	const struct fe_type *right,
	const struct compat_pair *outer)
{
	enum fe_type_kind base_kind;
	int match;

	/* An enumeration is compatible with the integer type that is its underlying type, and with no other kind. */
	if (left->kind != right->kind) {
		if (left->kind == FE_TY_ENUM) {
			base_kind = enum_base_kind(left);
			if (base_kind == right->kind)
				return 1;

			return 0;
		}

		if (right->kind == FE_TY_ENUM) {
			base_kind = enum_base_kind(right);
			if (base_kind == left->kind)
				return 1;

			return 0;
		}

		return 0;
	}

	/* Compares by kind. */
	switch (left->kind) {
	case FE_TY_POINTER:
		match = types_compatible_in(left->base, right->base, outer);
		return match;

	case FE_TY_ARRAY:
		/*
		 * The elements must agree, and the lengths when both are integer
		 * constant expressions.
		 *
		 * Procedure referenced: [C99] 6.7.5.2p6 (for two array types to be
		 * compatible both shall have compatible element types, and if both size
		 * specifiers are present and are integer constant expressions they
		 * have the same value).  A variable length array node whose own length
		 * is a constant (its element is the variable one) keeps that length in
		 * array_length, which is 0 for a length that is not constant.
		 */
		match = types_compatible_in(left->base, right->base, outer);
		if (match == 0)
			return 0;

		/* A length that is not constant matches any length. */
		if (left->is_vla != 0 && left->array_length == 0)
			return 1;

		if (right->is_vla != 0 && right->array_length == 0)
			return 1;

		if (left->array_complete != 0 && right->array_complete != 0) {
			if (left->array_length != right->array_length)
				return 0;
		}

		return 1;

	case FE_TY_FUNCTION:
		match = func_compatible(left, right, outer);
		return match;

	case FE_TY_STRUCT:
	case FE_TY_UNION:
	case FE_TY_ENUM:
		/* Two tagged types are the same when they name the same tag information. */
		if (left->record == right->record)
			return 1;

		/* C23 also makes two complete types of the same tag compatible when their content agrees. */
		match = tags_compatible(left->record, right->record, outer);
		return match;

	case FE_TY_BITINT:
	case FE_TY_UBITINT:
		/* Two bit-precise types are the same type only with the same width. */
		if (left->bit_width == right->bit_width)
			return 1;

		return 0;

	default:
		break;
	}

	/* The same basic kind is the same type. */
	return 1;
}

/*
 * Tells whether two different tag records declare compatible types: 1 or 0.
 *
 * Procedure referenced: [C23] 6.2.7p1 (two complete structure, union or
 * enumerated types declared with the same tag are compatible when their
 * content agrees; a type with no tag is compatible with no other type of
 * the same translation unit), 6.7.3.4p9.
 */
static int
tags_compatible(
	const struct fe_record *left,
	const struct fe_record *right,
	const struct compat_pair *outer)
{
	int same;
	int match;

	/* Only records made under the C23 rules take part. */
	if (left->c23_tags == 0 || right->c23_tags == 0)
		return 0;

	/* Both must be complete, and both must have a tag, the same one. */
	if (left->complete == 0 || right->complete == 0)
		return 0;

	if (left->tag == NULL || right->tag == NULL)
		return 0;

	if (left->kind != right->kind)
		return 0;

	same = strcmp(left->tag, right->tag);
	if (same != 0)
		return 0;

	/* The content decides. */
	match = record_content_matches(left, right, outer);

	/* Succeeded: whether the contents agree. */
	return match;
}

/*
 * Tells whether the content of two complete records of one kind satisfies the requirements of compatible types: 1 or 0.
 *
 * Procedure referenced: [C23] 6.2.7p1 (members correspond one to one, in the
 * same order, with the same names, compatible types, equivalent alignment
 * specifiers and the same bit-field widths; an unnamed structure or union
 * member is a regular member of the type that contains it).  A pair that is
 * already being compared further out is taken as agreeing, which ends the
 * comparison of a type that points to itself.
 */
static int
record_content_matches(
	const struct fe_record *left,
	const struct fe_record *right,
	const struct compat_pair *outer)
{
	struct compat_pair pair;
	const struct compat_pair *seen;
	const struct fe_member *left_member;
	const struct fe_member *right_member;
	unsigned index;
	int same;
	int match;

	/* The same record agrees with itself. */
	if (left == right)
		return 1;

	/* A pair that is being compared already is assumed to agree. */
	for (seen = outer; seen != NULL; seen = seen->outer) {
		if (seen->left == left && seen->right == right)
			return 1;

		if (seen->left == right && seen->right == left)
			return 1;
	}

	/* An enumeration has no member types to compare. */
	if (left->kind == FE_TY_ENUM) {
		match = enum_content_matches(left, right);
		return match;
	}

	/* The members correspond one to one. */
	if (left->member_count != right->member_count)
		return 0;

	/* A chain of records pointing at each other is not followed past the nesting limit: the pair is taken as not compatible. */
	pair.depth = 1;
	if (outer != NULL)
		pair.depth = outer->depth + 1;

	if (pair.depth > FE_NESTING_MAX)
		return 0;

	pair.left = left;
	pair.right = right;
	pair.outer = outer;

	/* Compares the members in order. */
	for (index = 0; index < left->member_count; index++) {
		left_member = &left->members[index];
		right_member = &right->members[index];

		/* A named member has the same name on both sides; an unnamed one has none on either. */
		if ((left_member->name == NULL) != (right_member->name == NULL))
			return 0;

		if (left_member->name != NULL) {
			same = strcmp(left_member->name, right_member->name);
			if (same != 0)
				return 0;
		}

		/* Bit-fields have the same widths, and an alignment specifier on one is on the other. */
		if (left_member->is_bitfield != right_member->is_bitfield)
			return 0;

		if (left_member->bit_width != right_member->bit_width)
			return 0;

		if (left_member->forced_align != right_member->forced_align)
			return 0;

		if (left_member->is_packed != right_member->is_packed)
			return 0;

		/* An unnamed structure or union member is compared by its content. */
		if (left_member->is_anonymous != right_member->is_anonymous)
			return 0;

		if (left_member->is_anonymous != 0) {
			if (left_member->type->kind != right_member->type->kind)
				return 0;

			/* Compatible members have identically qualified types (6.7.3p10). */
			if (left_member->type->quals != right_member->type->quals)
				return 0;

			match = record_content_matches(left_member->type->record, right_member->type->record, &pair);
			if (match == 0)
				return 0;

			continue;
		}

		/* The types of corresponding members are compatible. */
		match = types_compatible_in(left_member->type, right_member->type, &pair);
		if (match == 0)
			return 0;
	}

	/* Succeeded: the contents agree. */
	return 1;
}

/*
 * Tells whether two enumerations have the same enumerators and compatible fixed underlying types: 1 or 0.
 *
 * Procedure referenced: [C23] 6.2.7p1 (corresponding members have the same
 * values; one with a fixed underlying type needs a compatible one in the
 * other).  The enumerators of a record are kept as members: the name, and
 * the value in offset.
 */
static int
enum_content_matches(
	const struct fe_record *left,
	const struct fe_record *right)
{
	const struct fe_member *left_member;
	const struct fe_member *right_member;
	unsigned left_index;
	unsigned right_index;
	int same;
	int found;

	/* The enumerators correspond one to one. */
	if (left->member_count != right->member_count)
		return 0;

	/* A fixed underlying type needs a compatible fixed one on the other side. */
	if (left->enum_fixed != right->enum_fixed)
		return 0;

	if (left->enum_underlying != right->enum_underlying) {
		if (left->enum_underlying == NULL || right->enum_underlying == NULL)
			return 0;

		if (left->enum_underlying->kind != right->enum_underlying->kind)
			return 0;
	}

	/* Every enumerator of the left has one of the same name and value on the right. */
	for (left_index = 0; left_index < left->member_count; left_index++) {
		left_member = &left->members[left_index];
		found = 0;
		for (right_index = 0; right_index < right->member_count; right_index++) {
			right_member = &right->members[right_index];
			same = strcmp(left_member->name, right_member->name);
			if (same != 0)
				continue;

			if (left_member->offset != right_member->offset)
				return 0;

			found = 1;
			break;
		}

		if (found == 0)
			return 0;
	}

	/* Succeeded: the same enumerators. */
	return 1;
}

/* Returns the composite of two compatible function types: the return types combined and the parameters of a prototype. */
static const struct fe_type *
composite_function(
	struct fe_ctx *ctx,
	const struct fe_type *left,
	const struct fe_type *right)
{
	const struct fe_func_info *left_info;
	const struct fe_func_info *right_info;
	const struct fe_func_info *chosen;
	const struct fe_type *chosen_type;
	const struct fe_type *ret;
	const struct fe_type *plain;
	const struct fe_type *parameter;
	struct fe_func_info *info;
	struct fe_param *params;
	const struct fe_param *left_param;
	const struct fe_param *right_param;
	const struct fe_type *result;
	unsigned index;
	int left_prototyped;
	int right_prototyped;
	int changed;

	/* The return types combine first. */
	ret = fe_type_composite(ctx, left->base, right->base);

	left_info = left->func;
	right_info = right->func;
	left_prototyped = 0;
	right_prototyped = 0;
	if (left_info != NULL && left_info->prototyped != 0)
		left_prototyped = 1;

	if (right_info != NULL && right_info->prototyped != 0)
		right_prototyped = 1;

	/* Without a prototype on either side only the return type can differ. */
	if (left_prototyped == 0 && right_prototyped == 0) {
		if (ret == left->base)
			return left;

		result = fe_type_function(ctx, ret, left_info);

		/* Succeeded: the function type with the combined return type. */
		return result;
	}

	/* With a prototype on one side only, that prototype is the parameter part. */
	if (left_prototyped == 0 || right_prototyped == 0) {
		chosen = left_info;
		chosen_type = left;
		if (left_prototyped == 0) {
			chosen = right_info;
			chosen_type = right;
		}

		if (ret == chosen_type->base)
			return chosen_type;

		result = fe_type_function(ctx, ret, chosen);

		/* Succeeded: the prototype with the combined return type. */
		return result;
	}

	/* Two prototypes: combines the parameters one by one, on their plain types. */
	params = zc_arena_alloc(&ctx->arena, (size_t)left_info->param_count * sizeof(*params), 8);
	changed = 0;
	for (index = 0; index < left_info->param_count; index++) {
		left_param = &left_info->params[index];
		right_param = &right_info->params[index];
		plain = fe_type_composite(ctx, left_param->type->unqualified, right_param->type->unqualified);
		parameter = fe_type_qualified(ctx, plain, left_param->type->quals);
		if (parameter != left_param->type)
			changed = 1;

		params[index] = *left_param;
		params[index].type = parameter;
		if (params[index].name == NULL)
			params[index].name = right_param->name;
	}

	/* Nothing was combined: the left type already is the composite. */
	if (changed == 0 && ret == left->base)
		return left;

	/* Builds the combined parameter part. */
	info = zc_arena_alloc(&ctx->arena, sizeof(*info), 8);
	info->prototyped = 1;
	info->variadic = left_info->variadic;
	info->param_count = left_info->param_count;
	info->params = params;
	info->call_conv = left_info->call_conv;
	if (info->call_conv == FE_CC_NONE)
		info->call_conv = right_info->call_conv;

	result = fe_type_function(ctx, ret, info);

	/* Succeeded: the function type with the combined parts. */
	return result;
}

/* Tells whether a parameter of this type is passed unchanged by the default argument promotions. */
static int
param_survives(
	const struct fe_type *type)
{
	enum fe_type_kind kind;

	/* An enumeration is passed as the integer type it is compatible with. */
	kind = type->kind;
	if (kind == FE_TY_ENUM)
		kind = enum_base_kind(type);

	/* The narrow integral types and float are widened by the promotions. */
	switch (kind) {
	case FE_TY_BOOL:
	case FE_TY_CHAR:
	case FE_TY_SCHAR:
	case FE_TY_UCHAR:
	case FE_TY_SHORT:
	case FE_TY_USHORT:
	case FE_TY_FLOAT:
		return 0;

	default:
		break;
	}

	/* Every other type is passed as it is. */
	return 1;
}

/* Returns the IR integer type of a size in bytes. */
static enum ir_type
int_ir_type(
	unsigned size)
{
	/* Each integer size has its IR type. */
	switch (size) {
	case 1:
		return IR_I8;

	case 2:
		return IR_I16;

	case 4:
		return IR_I32;

	case 8:
		return IR_I64;

	case 16:
		return IR_I128;

	default:
		break;
	}

	/* No other size is an integer in the IR. */
	zc_internal_error(__FILE__, __LINE__, "no IR integer type of this size");
	return IR_I32;
}

/* Returns the IR floating type of the target's long double. */
static enum ir_type
long_double_ir_type(
	struct fe_ctx *ctx)
{
	/* The format of the target decides. */
	switch (ctx->target->long_double_format) {
	case ZC_FP_BINARY32:
		return IR_F32;

	case ZC_FP_BINARY64:
		return IR_F64;

	case ZC_FP_X87_80:
		return IR_F80;

	case ZC_FP_BINARY128:
		return IR_F128;
	}

	/* A format that is not one of the four is a bug. */
	zc_internal_error(__FILE__, __LINE__, "unknown long double format");
	return IR_F128;
}

/* Tells whether a type is, or holds, a union. */
static int
type_contains_union(
	const struct fe_type *type)
{
	const struct fe_record *record;
	unsigned index;
	int inside;

	/* A union is one. */
	if (type->kind == FE_TY_UNION)
		return 1;

	/* An array holds its element type's unions. */
	if (type->kind == FE_TY_ARRAY) {
		inside = type_contains_union(type->base);
		return inside;
	}

	/* A struct holds the unions of its members. */
	if (type->kind == FE_TY_STRUCT && type->record->complete != 0) {
		record = type->record;
		for (index = 0; index < record->member_count; index++) {
			inside = type_contains_union(record->members[index].type);
			if (inside != 0)
				return 1;
		}
	}

	/* No union inside. */
	return 0;
}

/* Appends the leaf of a scalar that is not a bit-field. */
static void
leaf_add(
	struct zc_vec *leaves,
	uint64_t offset,
	enum ir_type type)
{
	struct ir_agg_leaf *leaf;

	/* Records the leaf; the vector gives it zeroed, so bit_bytes is 0. */
	leaf = zc_vec_push(leaves);
	leaf->offset = offset;
	leaf->type = type;
}

/*
 * Appends the leaf of a bit-field of a record at base (a named one, or on
 * riscv64 an unnamed one of nonzero width): its declared integer type at the
 * first byte that holds one of its bits, and the bytes up to the last such
 * byte.
 *
 * The calling conventions classify a bit-field by the bytes its bits touch,
 * not by the unit that is read and written, which may begin in a byte of
 * another member: x86_64 puts INTEGER only in the eightbytes of those bytes,
 * and the riscv64 floating-point flattening counts each bit-field as one
 * integer member of its declared type at the byte of its first bit.
 *
 * Values referenced: [X64] 3.2.3 "Parameter Passing" (a bit-field is of
 * class INTEGER in the eightbytes it occupies); [RVPSABI] "Hardware
 * Floating-point Calling Convention" (a bit-field is an integer member of
 * its declared type; one wider than XLEN, 64 bits, counts as XLEN).
 */
static void
bitfield_leaf_add(
	struct fe_ctx *ctx,
	const struct fe_member *member,
	uint64_t base,
	struct zc_vec *leaves)
{
	struct ir_agg_leaf *leaf;
	uint64_t declared_size;
	unsigned first_bit;
	unsigned last_bit;
	enum ir_type type;
	int status;

	/* The bits in memory order from the start of the unit: a big endian target counts bit_offset from the unit's least significant end, which is its last byte. */
	first_bit = member->bit_offset;
	if (ctx->target->big_endian != 0)
		first_bit = member->bit_unit * 8 - member->bit_offset - member->bit_width;

	last_bit = first_bit + member->bit_width - 1;

	/* The declared type gives the integer type; one wider than 8 bytes (a long _BitInt) is taken as 8, which holds any unit. */
	type = IR_I64;
	status = type_size_status(ctx, member->type, &declared_size);
	if (status == SIZE_OK && (declared_size == 1 || declared_size == 2 || declared_size == 4 || declared_size == 8))
		type = int_ir_type((unsigned)declared_size);

	/* Records the leaf over the bytes of the bits. */
	leaf = zc_vec_push(leaves);
	leaf->offset = base + member->offset + first_bit / 8;
	leaf->type = type;
	leaf->bit_bytes = last_bit / 8 - first_bit / 8 + 1;
}

/* Writes the qualifier words of a type, each followed by a space. */
static void
print_qualifiers(
	unsigned quals,
	struct zc_buf *out)
{
	/* Each qualifier that is present, in a fixed order. */
	if ((quals & FE_QUAL_CONST) != 0)
		zc_buf_puts(out, "const ");

	if ((quals & FE_QUAL_VOLATILE) != 0)
		zc_buf_puts(out, "volatile ");

	if ((quals & FE_QUAL_RESTRICT) != 0)
		zc_buf_puts(out, "restrict ");

	if ((quals & FE_QUAL_ATOMIC) != 0)
		zc_buf_puts(out, "_Atomic ");
}

/* Returns the keyword text of a basic kind or of the keyword that starts a tagged type. */
static const char *
basic_name(
	enum fe_type_kind kind)
{
	/* The spelling of each kind. */
	switch (kind) {
	case FE_TY_VOID:
		return "void";

	case FE_TY_BOOL:
		return "_Bool";

	case FE_TY_CHAR:
		return "char";

	case FE_TY_SCHAR:
		return "signed char";

	case FE_TY_UCHAR:
		return "unsigned char";

	case FE_TY_SHORT:
		return "short";

	case FE_TY_USHORT:
		return "unsigned short";

	case FE_TY_INT:
		return "int";

	case FE_TY_UINT:
		return "unsigned int";

	case FE_TY_LONG:
		return "long";

	case FE_TY_ULONG:
		return "unsigned long";

	case FE_TY_LLONG:
		return "long long";

	case FE_TY_ULLONG:
		return "unsigned long long";

	case FE_TY_INT128:
		return "__int128";

	case FE_TY_UINT128:
		return "unsigned __int128";

	case FE_TY_FLOAT:
		return "float";

	case FE_TY_DOUBLE:
		return "double";

	case FE_TY_LDOUBLE:
		return "long double";

	case FE_TY_COMPLEX_FLOAT:
		return "float _Complex";

	case FE_TY_COMPLEX_DOUBLE:
		return "double _Complex";

	case FE_TY_COMPLEX_LDOUBLE:
		return "long double _Complex";

	case FE_TY_NULLPTR:
		return "nullptr_t";

	case FE_TY_ENUM:
		return "enum";

	case FE_TY_STRUCT:
		return "struct";

	case FE_TY_UNION:
		return "union";

	default:
		break;
	}

	/* The derived kinds are written by their own structure, not by a name. */
	return "<type>";
}

/* Tells whether any member has a name, or is an unnamed struct or union whose members have names. */
static int
has_named_member(
	const struct fe_member *members,
	unsigned count)
{
	unsigned index;

	/* One named member is enough. */
	for (index = 0; index < count; index++) {
		if (members[index].name != NULL)
			return 1;

		if (members[index].is_anonymous != 0)
			return 1;
	}

	/* Only unnamed bit-fields, or nothing at all. */
	return 0;
}

/* Returns the name of a member for a message, or a word for an unnamed one. */
static const char *
member_label(
	const struct fe_member *member)
{
	/* An unnamed member has no name to show. */
	if (member->name == NULL)
		return "<unnamed>";

	/* Succeeded: the member's name. */
	return member->name;
}

/* Tells whether the last of the members is a flexible array member. */
static int
member_is_flexible_last(
	const struct fe_member *members,
	unsigned count)
{
	/* A struct with no member has none. */
	if (count == 0)
		return 0;

	/* Only the last member can be flexible. */
	if (members[count - 1].is_flexible != 0)
		return 1;

	return 0;
}
