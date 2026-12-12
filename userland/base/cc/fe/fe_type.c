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
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"

ZC_STUB_STATIC static struct fe_type *type_new(struct fe_ctx *ctx, enum fe_type_kind kind);
ZC_STUB_STATIC static uint64_t round_up(uint64_t value, uint64_t align);
ZC_STUB_STATIC static unsigned basic_size(struct fe_ctx *ctx, enum fe_type_kind kind);
ZC_STUB_STATIC static unsigned basic_align(struct fe_ctx *ctx, enum fe_type_kind kind);
ZC_STUB_STATIC static int func_compatible(const struct fe_type *left, const struct fe_type *right);
ZC_STUB_STATIC static int params_survive_promotion(const struct fe_func_info *info);
ZC_STUB_STATIC static int old_style_matches(const struct fe_func_info *prototype, const struct fe_func_info *old_style);
ZC_STUB_STATIC static void layout_struct(struct fe_ctx *ctx, struct fe_record *record, struct fe_member *members, unsigned count);
ZC_STUB_STATIC static void layout_union(struct fe_ctx *ctx, struct fe_record *record, struct fe_member *members, unsigned count);
ZC_STUB_STATIC static int place_bitfield(struct fe_ctx *ctx, struct fe_member *member, uint64_t *bit_cursor, unsigned *record_align, int packed);
ZC_STUB_STATIC static int member_has_const(const struct fe_type *type);
ZC_STUB_STATIC static void agg_collect(struct fe_ctx *ctx, const struct fe_type *type, uint64_t base, struct zc_vec *leaves);
ZC_STUB_STATIC static void agg_sort(struct zc_vec *leaves);
ZC_STUB_STATIC static void print_type(const struct fe_type *type, struct zc_buf *out);
ZC_STUB_STATIC static void layout_flexible_member(struct fe_ctx *ctx, struct fe_record *record, struct fe_member *member, uint64_t *bit_cursor);

/*
 * Returns the shared unqualified basic type of kind.
 */
const struct fe_type *
fe_type_basic(
	struct fe_ctx *ctx,
	enum fe_type_kind kind)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(kind);

	ZC_STUB();
	return NULL;
}

/*
 * Returns type with the qualifiers quals added.
 */
const struct fe_type *
fe_type_qualified(
	struct fe_ctx *ctx,
	const struct fe_type *type,
	unsigned quals)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(quals);

	ZC_STUB();
	return NULL;
}

/*
 * Returns the type pointer to pointee.
 */
const struct fe_type *
fe_type_pointer(
	struct fe_ctx *ctx,
	const struct fe_type *pointee)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(pointee);

	ZC_STUB();
	return NULL;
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
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(element);
	ZC_UNUSED_PARAMETER(length);
	ZC_UNUSED_PARAMETER(complete);

	ZC_STUB();
	return NULL;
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
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(ret);
	ZC_UNUSED_PARAMETER(info);

	ZC_STUB();
	return NULL;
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
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(kind);
	ZC_UNUSED_PARAMETER(tag);
	ZC_UNUSED_PARAMETER(loc);

	ZC_STUB();
	return NULL;
}

/*
 * Completes a struct or union with its members and lays it out by the target's psABI rules: 0, or -1 after a diagnostic.
 */
int
fe_record_complete(
	struct fe_ctx *ctx,
	struct fe_record *record,
	const struct fe_member *members,
	unsigned member_count)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(record);
	ZC_UNUSED_PARAMETER(members);
	ZC_UNUSED_PARAMETER(member_count);

	ZC_STUB();
	return -1;
}

/*
 * Char..ullong, bool, enum (C90 6.1.2.5 "integral types").
 */
int
fe_type_is_integer(
	const struct fe_type *type)
{
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return 0;
}

/*
 * Tells whether type is an integral or floating type: 1 or 0.
 */
int
fe_type_is_arithmetic(
	const struct fe_type *type)
{
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return 0;
}

/*
 * Tells whether type is arithmetic or a pointer: 1 or 0.
 */
int
fe_type_is_scalar(
	const struct fe_type *type)
{
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return 0;
}

/*
 * Plain char by target.
 */
int
fe_type_is_signed(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return 0;
}

/*
 * Tells whether the size of type is known: 1 or 0.
 */
int
fe_type_is_complete(
	const struct fe_type *type)
{
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return 0;
}

/*
 * Not function.
 */
int
fe_type_is_object(
	const struct fe_type *type)
{
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return 0;
}

/*
 * Diagnoses incomplete/function; returns 1 then.
 */
uint64_t
fe_type_size(
	struct fe_ctx *ctx,
	const struct fe_type *type,
	const struct zc_loc *loc)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(loc);

	ZC_STUB();
	return 0;
}

/*
 * Returns the alignment of type in bytes.
 */
unsigned
fe_type_align(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return 0;
}

/*
 * Integer conversion order: bool 0, char 1, short 2, int 3, long 4, llong 5.
 */
unsigned
fe_type_rank(
	const struct fe_type *type)
{
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return 0;
}

/*
 * C90 6.1.2.6, qualifiers included.
 */
int
fe_type_compatible(
	const struct fe_type *left,
	const struct fe_type *right)
{
	ZC_UNUSED_PARAMETER(left);
	ZC_UNUSED_PARAMETER(right);

	ZC_STUB();
	return 0;
}

/*
 * Tells whether the unqualified versions of two types are compatible: 1 or 0.
 */
int
fe_type_compatible_unqualified(
	const struct fe_type *left,
	const struct fe_type *right)
{
	ZC_UNUSED_PARAMETER(left);
	ZC_UNUSED_PARAMETER(right);

	ZC_STUB();
	return 0;
}

/*
 * Precondition: compatible.
 */
const struct fe_type *
fe_type_composite(
	struct fe_ctx *ctx,
	const struct fe_type *left,
	const struct fe_type *right)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(left);
	ZC_UNUSED_PARAMETER(right);

	ZC_STUB();
	return NULL;
}

/*
 * Integral promotion, 6.2.1.1.
 */
const struct fe_type *
fe_type_promote(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return NULL;
}

/*
 * Promotions + float->double, 6.3.2.2.
 */
const struct fe_type *
fe_type_default_arg(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return NULL;
}

/*
 * 6.2.1.5.
 */
const struct fe_type *
fe_type_usual_arith(
	struct fe_ctx *ctx,
	const struct fe_type *left,
	const struct fe_type *right)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(left);
	ZC_UNUSED_PARAMETER(right);

	ZC_STUB();
	return NULL;
}

/*
 * Array -> pointer, function -> pointer, 6.2.2.1.
 */
const struct fe_type *
fe_type_decay(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return NULL;
}

/*
 * Scalar IR type, or IR_BLK, or IR_VOID.
 */
enum ir_type
fe_type_ir(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return IR_VOID;
}

/*
 * Struct/union/array layout leaves.
 */
const struct ir_agg *
fe_type_agg(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return NULL;
}

/*
 * Direct members, then through unnamed struct/union members (depth first, declaration order); *offset gets the total byte offset.
 */
const struct fe_member *
fe_record_find_member(
	const struct fe_record *record,
	const char *name,
	uint64_t *offset)
{
	ZC_UNUSED_PARAMETER(record);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(offset);

	ZC_STUB();
	return NULL;
}

/*
 * "pointer to const int" for diagnostics and tests.
 */
int
fe_type_print(
	const struct fe_type *type,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
	return 0;
}

/*
 * Any VLA in the derivation chain (C99 6.7.5), found by walking base and is_vla.
 */
int
fe_type_is_variably_modified(
	const struct fe_type *type)
{
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return 0;
}

/*
 * FE_TY_COMPLEX_*.
 */
int
fe_type_is_complex(
	const struct fe_type *type)
{
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return 0;
}

/*
 * C99; ZC_STUB until then.
 */
const struct fe_type *
fe_type_vla(
	struct fe_ctx *ctx,
	const struct fe_type *element,
	struct fe_expr *length)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(element);
	ZC_UNUSED_PARAMETER(length);

	ZC_STUB();
	return NULL;
}

/*
 * C99: float for float _Complex; ZC_STUB until then.
 */
const struct fe_type *
fe_type_complex_part(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return NULL;
}

/*
 * C11 _Atomic(T); ZC_STUB until then.
 */
const struct fe_type *
fe_type_atomic(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return NULL;
}

/* Returns a new zero-filled type node (arena) */
ZC_STUB_STATIC static struct fe_type *
type_new(
	struct fe_ctx *ctx,
	enum fe_type_kind kind)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(kind);

	ZC_STUB();
	return NULL;
}

/* Align is a power of two. */
ZC_STUB_STATIC static uint64_t
round_up(
	uint64_t value,
	uint64_t align)
{
	ZC_UNUSED_PARAMETER(value);
	ZC_UNUSED_PARAMETER(align);

	ZC_STUB();
	return 0;
}

/* From target->size. */
ZC_STUB_STATIC static unsigned
basic_size(
	struct fe_ctx *ctx,
	enum fe_type_kind kind)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(kind);

	ZC_STUB();
	return 0;
}

/* Returns the alignment of a basic type from the target. */
ZC_STUB_STATIC static unsigned
basic_align(
	struct fe_ctx *ctx,
	enum fe_type_kind kind)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(kind);

	ZC_STUB();
	return 0;
}

/* 6.5.4.3 rules. */
ZC_STUB_STATIC static int
func_compatible(
	const struct fe_type *left,
	const struct fe_type *right)
{
	ZC_UNUSED_PARAMETER(left);
	ZC_UNUSED_PARAMETER(right);

	ZC_STUB();
	return 0;
}

/* Every type equals its default promotion, no ellipsis. */
ZC_STUB_STATIC static int
params_survive_promotion(
	const struct fe_func_info *info)
{
	ZC_UNUSED_PARAMETER(info);

	ZC_STUB();
	return 0;
}

/* Tells whether an old-style definition agrees with a prototype (C90 6.5.4.3) */
ZC_STUB_STATIC static int
old_style_matches(
	const struct fe_func_info *prototype,
	const struct fe_func_info *old_style)
{
	ZC_UNUSED_PARAMETER(prototype);
	ZC_UNUSED_PARAMETER(old_style);

	ZC_STUB();
	return 0;
}

/* Lays out a struct's members with padding and bit-fields. */
ZC_STUB_STATIC static void
layout_struct(
	struct fe_ctx *ctx,
	struct fe_record *record,
	struct fe_member *members,
	unsigned count)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(record);
	ZC_UNUSED_PARAMETER(members);
	ZC_UNUSED_PARAMETER(count);

	ZC_STUB();
}

/* Lays out a union's members at offset 0. */
ZC_STUB_STATIC static void
layout_union(
	struct fe_ctx *ctx,
	struct fe_record *record,
	struct fe_member *members,
	unsigned count)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(record);
	ZC_UNUSED_PARAMETER(members);
	ZC_UNUSED_PARAMETER(count);

	ZC_STUB();
}

/* Places one bit-field in a storage unit by the psABI rules. */
ZC_STUB_STATIC static int
place_bitfield(
	struct fe_ctx *ctx,
	struct fe_member *member,
	uint64_t *bit_cursor,
	unsigned *record_align,
	int packed)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(member);
	ZC_UNUSED_PARAMETER(bit_cursor);
	ZC_UNUSED_PARAMETER(record_align);
	ZC_UNUSED_PARAMETER(packed);

	ZC_STUB();
	return 0;
}

/* Const anywhere in a member (recursively) */
ZC_STUB_STATIC static int
member_has_const(
	const struct fe_type *type)
{
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return 0;
}

/* Collects the scalar leaves of a type at base for an aggregate layout. */
ZC_STUB_STATIC static void
agg_collect(
	struct fe_ctx *ctx,
	const struct fe_type *type,
	uint64_t base,
	struct zc_vec *leaves)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(base);
	ZC_UNUSED_PARAMETER(leaves);

	ZC_STUB();
}

/* Stable insertion sort by offset. */
ZC_STUB_STATIC static void
agg_sort(
	struct zc_vec *leaves)
{
	ZC_UNUSED_PARAMETER(leaves);

	ZC_STUB();
}

/* Writes a type in words, as fe_type_print does. */
ZC_STUB_STATIC static void
print_type(
	const struct fe_type *type,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Places a flexible array member at the end of a struct. */
ZC_STUB_STATIC static void
layout_flexible_member(
	struct fe_ctx *ctx,
	struct fe_record *record,
	struct fe_member *member,
	uint64_t *bit_cursor)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(record);
	ZC_UNUSED_PARAMETER(member);
	ZC_UNUSED_PARAMETER(bit_cursor);

	ZC_STUB();
}
