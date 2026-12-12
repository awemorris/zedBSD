/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The builtins and attributes of the extension set: __attribute__ lists,
 * the function-like builtins (byte swaps, infinities and NaNs, alloca,
 * expect, the atomic builtins), and their typing and IR.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"

ZC_STUB_STATIC static const char *attribute_base_name(struct fe_ctx *ctx, const char *spelling, size_t length);
ZC_STUB_STATIC static int parse_one_attribute(struct fe_ctx *ctx, struct fe_attrs *attrs);
ZC_STUB_STATIC static int attribute_int_argument(struct fe_ctx *ctx, const char *name, uint64_t *value);
ZC_STUB_STATIC static int attribute_string_argument(struct fe_ctx *ctx, const char *name, const char **value);
ZC_STUB_STATIC static void skip_attribute_arguments(struct fe_ctx *ctx);
ZC_STUB_STATIC static struct fe_expr *float_special(struct fe_ctx *ctx, struct fe_expr *call, enum fe_float_const_type type, int is_nan);
ZC_STUB_STATIC static int irgen_bswap(struct fe_irgen *gen, const struct fe_expr *call, unsigned bytes, struct fe_value *value);

/*
 * Zero or more __attribute__((...)); 0 / -1.
 */
int
fe_builtin_parse_attributes(
	struct fe_ctx *ctx,
	struct fe_attrs *attrs)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(attrs);

	ZC_STUB();
	return -1;
}

/*
 * Applies packed and aligned attributes to a tag.
 */
void
fe_builtin_apply_record_attrs(
	struct fe_ctx *ctx,
	struct fe_record *record,
	const struct fe_attrs *attrs)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(record);
	ZC_UNUSED_PARAMETER(attrs);

	ZC_STUB();
}

/*
 * Applies weak, visibility, section, used, aligned and noreturn attributes to a symbol.
 */
void
fe_builtin_apply_symbol_attrs(
	struct fe_ctx *ctx,
	struct fe_symbol *symbol,
	const struct fe_attrs *attrs)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(symbol);
	ZC_UNUSED_PARAMETER(attrs);

	ZC_STUB();
}

/*
 * FE_BUILTIN_NONE for an ordinary name.
 */
enum fe_builtin
fe_builtin_lookup(
	struct fe_ctx *ctx,
	const char *name)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(name);

	ZC_STUB();
	return FE_BUILTIN_NONE;
}

/*
 * Types a FE_E_BUILTIN_CALL.
 */
struct fe_expr *
fe_builtin_sema(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(call);

	ZC_STUB();
	return NULL;
}

/*
 * IR for a typed FE_E_BUILTIN_CALL.
 */
int
fe_builtin_irgen(
	struct fe_irgen *gen,
	const struct fe_expr *call,
	struct fe_value *value)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(call);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Strips one leading and trailing "__". */
ZC_STUB_STATIC static const char *
attribute_base_name(
	struct fe_ctx *ctx,
	const char *spelling,
	size_t length)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(spelling);
	ZC_UNUSED_PARAMETER(length);

	ZC_STUB();
	return NULL;
}

/* Parses one attribute of an __attribute__ list. */
ZC_STUB_STATIC static int
parse_one_attribute(
	struct fe_ctx *ctx,
	struct fe_attrs *attrs)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(attrs);

	ZC_STUB();
	return 0;
}

/* Reads the integer argument of an attribute. */
ZC_STUB_STATIC static int
attribute_int_argument(
	struct fe_ctx *ctx,
	const char *name,
	uint64_t *value)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Reads the string argument of an attribute. */
ZC_STUB_STATIC static int
attribute_string_argument(
	struct fe_ctx *ctx,
	const char *name,
	const char **value)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Balanced parentheses. */
ZC_STUB_STATIC static void
skip_attribute_arguments(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
}

/* Folds an infinity or NaN builtin to a constant. */
ZC_STUB_STATIC static struct fe_expr *
float_special(
	struct fe_ctx *ctx,
	struct fe_expr *call,
	enum fe_float_const_type type,
	int is_nan)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(call);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(is_nan);

	ZC_STUB();
	return NULL;
}

/* Generates a byte swap of bytes bytes. */
ZC_STUB_STATIC static int
irgen_bswap(
	struct fe_irgen *gen,
	const struct fe_expr *call,
	unsigned bytes,
	struct fe_value *value)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(call);
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}
