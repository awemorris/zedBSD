/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Initializers (C90 6.5.7): brace elision, string literals for character
 * arrays, unions, bit-fields, the zero rest of an aggregate, and the static
 * data image with pointer relocations.
 *
 * An initializer is flattened into scalar stores in offset order, which
 * serves both the static image and the stores of an automatic object.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"

ZC_STUB_STATIC static int init_object(struct fe_ctx *ctx, struct fe_init *init, const struct fe_type *type, uint64_t offset, int braced, int is_static, int depth);
ZC_STUB_STATIC static int init_aggregate_list(struct fe_ctx *ctx, struct fe_init *init, const struct fe_type *type, uint64_t offset, int is_static, int depth, int elided);
ZC_STUB_STATIC static int init_scalar(struct fe_ctx *ctx, struct fe_init *init, const struct fe_type *type, uint64_t offset, const struct fe_member *bitfield, int is_static);
ZC_STUB_STATIC static int init_char_array(struct fe_ctx *ctx, struct fe_init *init, const struct fe_type *type, uint64_t offset, struct fe_expr *string);
ZC_STUB_STATIC static int is_char_array(struct fe_ctx *ctx, const struct fe_type *type);
ZC_STUB_STATIC static void add_item(struct fe_ctx *ctx, struct fe_init *init, uint64_t offset, const struct fe_type *type, struct fe_expr *value, const struct fe_member *bitfield);
ZC_STUB_STATIC static void sort_items(struct fe_init *init);
ZC_STUB_STATIC static int write_item(struct fe_ctx *ctx, const struct fe_init_item *item, struct ir_data *data);
ZC_STUB_STATIC static int write_address(struct fe_ctx *ctx, const struct fe_const *value, uint64_t offset, struct ir_data *data);
ZC_STUB_STATIC static int parse_designation(struct fe_ctx *ctx, struct fe_init_designator *steps, unsigned capacity, unsigned *count);
ZC_STUB_STATIC static int init_flexible(struct fe_ctx *ctx, struct fe_init *init, const struct fe_member *member, uint64_t offset, int is_static);

/*
 * Parses an initializer for an object of type and flattens it into scalar stores (C90 6.5.7).
 */
struct fe_init *
fe_init_parse(
	struct fe_ctx *ctx,
	const struct fe_type *type,
	int is_static,
	const struct zc_loc *loc)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(is_static);
	ZC_UNUSED_PARAMETER(loc);

	ZC_STUB();
	return NULL;
}

/*
 * Writes a static object's initial image and pointer relocations into data: 0, or -1 after a diagnostic.
 */
int
fe_init_static(
	struct fe_ctx *ctx,
	const struct fe_init *init,
	struct ir_data *data)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(init);
	ZC_UNUSED_PARAMETER(data);

	ZC_STUB();
	return -1;
}

/* Initializes one object or sub-object, braced or not. */
ZC_STUB_STATIC static int
init_object(
	struct fe_ctx *ctx,
	struct fe_init *init,
	const struct fe_type *type,
	uint64_t offset,
	int braced,
	int is_static,
	int depth)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(init);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(offset);
	ZC_UNUSED_PARAMETER(braced);
	ZC_UNUSED_PARAMETER(is_static);
	ZC_UNUSED_PARAMETER(depth);

	ZC_STUB();
	return 0;
}

/* Initializes an aggregate from an initializer list, with brace elision. */
ZC_STUB_STATIC static int
init_aggregate_list(
	struct fe_ctx *ctx,
	struct fe_init *init,
	const struct fe_type *type,
	uint64_t offset,
	int is_static,
	int depth,
	int elided)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(init);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(offset);
	ZC_UNUSED_PARAMETER(is_static);
	ZC_UNUSED_PARAMETER(depth);
	ZC_UNUSED_PARAMETER(elided);

	ZC_STUB();
	return 0;
}

/* Initializes a scalar from one expression. */
ZC_STUB_STATIC static int
init_scalar(
	struct fe_ctx *ctx,
	struct fe_init *init,
	const struct fe_type *type,
	uint64_t offset,
	const struct fe_member *bitfield,
	int is_static)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(init);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(offset);
	ZC_UNUSED_PARAMETER(bitfield);
	ZC_UNUSED_PARAMETER(is_static);

	ZC_STUB();
	return 0;
}

/* Initializes a character array from a string literal. */
ZC_STUB_STATIC static int
init_char_array(
	struct fe_ctx *ctx,
	struct fe_init *init,
	const struct fe_type *type,
	uint64_t offset,
	struct fe_expr *string)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(init);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(offset);
	ZC_UNUSED_PARAMETER(string);

	ZC_STUB();
	return 0;
}

/* Array of char kinds, or of wchar_t. */
ZC_STUB_STATIC static int
is_char_array(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return 0;
}

/* Appends one scalar store to an initializer. */
ZC_STUB_STATIC static void
add_item(
	struct fe_ctx *ctx,
	struct fe_init *init,
	uint64_t offset,
	const struct fe_type *type,
	struct fe_expr *value,
	const struct fe_member *bitfield)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(init);
	ZC_UNUSED_PARAMETER(offset);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(value);
	ZC_UNUSED_PARAMETER(bitfield);

	ZC_STUB();
}

/* Sorts an initializer's stores by offset, stably. */
ZC_STUB_STATIC static void
sort_items(
	struct fe_init *init)
{
	ZC_UNUSED_PARAMETER(init);

	ZC_STUB();
}

/* Writes one scalar store into a static image. */
ZC_STUB_STATIC static int
write_item(
	struct fe_ctx *ctx,
	const struct fe_init_item *item,
	struct ir_data *data)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(item);
	ZC_UNUSED_PARAMETER(data);

	ZC_STUB();
	return 0;
}

/* Writes an address constant as a pointer relocation. */
ZC_STUB_STATIC static int
write_address(
	struct fe_ctx *ctx,
	const struct fe_const *value,
	uint64_t offset,
	struct ir_data *data)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(value);
	ZC_UNUSED_PARAMETER(offset);
	ZC_UNUSED_PARAMETER(data);

	ZC_STUB();
	return 0;
}

/* Parses a designation of a C99 initializer (6.7.8) */
ZC_STUB_STATIC static int
parse_designation(
	struct fe_ctx *ctx,
	struct fe_init_designator *steps,
	unsigned capacity,
	unsigned *count)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(steps);
	ZC_UNUSED_PARAMETER(capacity);
	ZC_UNUSED_PARAMETER(count);

	ZC_STUB();
	return 0;
}

/* Initializes a flexible array member in the GNU form. */
ZC_STUB_STATIC static int
init_flexible(
	struct fe_ctx *ctx,
	struct fe_init *init,
	const struct fe_member *member,
	uint64_t offset,
	int is_static)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(init);
	ZC_UNUSED_PARAMETER(member);
	ZC_UNUSED_PARAMETER(offset);
	ZC_UNUSED_PARAMETER(is_static);

	ZC_STUB();
	return 0;
}
