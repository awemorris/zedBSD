/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Constant expressions (C90 6.4): integral, arithmetic and address constants
 * for array sizes, case labels, enumerators, bit-field widths and static
 * initializers.
 *
 * Integer arithmetic goes through lib/zc_num.c and floating arithmetic
 * through lib/zc_float.c at the target's widths and formats, so constants
 * fold the same on every host.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"

ZC_STUB_STATIC static int eval(struct fe_ctx *ctx, const struct fe_expr *expr, enum fe_const_context context, struct fe_const *value);
ZC_STUB_STATIC static int eval_float(struct fe_ctx *ctx, const struct fe_expr *expr, enum fe_const_context context, struct fe_const *value);
ZC_STUB_STATIC static int eval_cast(struct fe_ctx *ctx, const struct fe_expr *expr, enum fe_const_context context, struct fe_const *value);
ZC_STUB_STATIC static int eval_binary(struct fe_ctx *ctx, const struct fe_expr *expr, enum fe_const_context context, struct fe_const *value);
ZC_STUB_STATIC static int eval_unary(struct fe_ctx *ctx, const struct fe_expr *expr, enum fe_const_context context, struct fe_const *value);
ZC_STUB_STATIC static int eval_address(struct fe_ctx *ctx, const struct fe_expr *expr, struct fe_const *value);
ZC_STUB_STATIC static int int_operation(struct fe_ctx *ctx, enum zc_int_op op, const struct fe_type *type, uint64_t left, uint64_t right, uint64_t *result, const struct zc_loc *loc);
ZC_STUB_STATIC static int float_operation(struct fe_ctx *ctx, enum fe_punct op, const struct fe_type *type, const struct zc_fp *left, const struct zc_fp *right, struct zc_fp *result, const struct zc_loc *loc);
ZC_STUB_STATIC static enum zc_fp_format float_format(struct fe_ctx *ctx, const struct fe_type *type);
ZC_STUB_STATIC static unsigned type_width(struct fe_ctx *ctx, const struct fe_type *type);
ZC_STUB_STATIC static int eval_complex(struct fe_ctx *ctx, const struct fe_expr *expr, enum fe_const_context context, struct fe_const *value);

/*
 * Evaluates a typed expression as a constant of context (C90 6.4).
 */
int
fe_const_eval(
	struct fe_ctx *ctx,
	const struct fe_expr *expr,
	enum fe_const_context context,
	struct fe_const *value)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(context);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return -1;
}

/*
 * Evaluates an integral constant expression, typing it first if needed.
 */
int
fe_const_int(
	struct fe_ctx *ctx,
	struct fe_expr *expr,
	const char *what,
	uint64_t *value)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(what);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Evaluates an integer constant expression node. */
ZC_STUB_STATIC static int
eval(
	struct fe_ctx *ctx,
	const struct fe_expr *expr,
	enum fe_const_context context,
	struct fe_const *value)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(context);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Operands and results of floating type. */
ZC_STUB_STATIC static int
eval_float(
	struct fe_ctx *ctx,
	const struct fe_expr *expr,
	enum fe_const_context context,
	struct fe_const *value)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(context);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Evaluates a cast in a constant expression. */
ZC_STUB_STATIC static int
eval_cast(
	struct fe_ctx *ctx,
	const struct fe_expr *expr,
	enum fe_const_context context,
	struct fe_const *value)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(context);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Evaluates a binary operator in a constant expression. */
ZC_STUB_STATIC static int
eval_binary(
	struct fe_ctx *ctx,
	const struct fe_expr *expr,
	enum fe_const_context context,
	struct fe_const *value)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(context);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Evaluates a unary operator in a constant expression. */
ZC_STUB_STATIC static int
eval_unary(
	struct fe_ctx *ctx,
	const struct fe_expr *expr,
	enum fe_const_context context,
	struct fe_const *value)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(context);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* & operand, array decay, member/index on address constants. */
ZC_STUB_STATIC static int
eval_address(
	struct fe_ctx *ctx,
	const struct fe_expr *expr,
	struct fe_const *value)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Folds one integer operation at the type's width, diagnosing overflow and division by zero. */
ZC_STUB_STATIC static int
int_operation(
	struct fe_ctx *ctx,
	enum zc_int_op op,
	const struct fe_type *type,
	uint64_t left,
	uint64_t right,
	uint64_t *result,
	const struct zc_loc *loc)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(op);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(left);
	ZC_UNUSED_PARAMETER(right);
	ZC_UNUSED_PARAMETER(result);
	ZC_UNUSED_PARAMETER(loc);

	ZC_STUB();
	return 0;
}

/* Folds one floating operation in the type's format. */
ZC_STUB_STATIC static int
float_operation(
	struct fe_ctx *ctx,
	enum fe_punct op,
	const struct fe_type *type,
	const struct zc_fp *left,
	const struct zc_fp *right,
	struct zc_fp *result,
	const struct zc_loc *loc)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(op);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(left);
	ZC_UNUSED_PARAMETER(right);
	ZC_UNUSED_PARAMETER(result);
	ZC_UNUSED_PARAMETER(loc);

	ZC_STUB();
	return 0;
}

/* Returns the floating format of a floating type. */
ZC_STUB_STATIC static enum zc_fp_format
float_format(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return ZC_FP_BINARY32;
}

/* Bits. */
ZC_STUB_STATIC static unsigned
type_width(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return 0;
}

/* Evaluates a complex constant expression. */
ZC_STUB_STATIC static int
eval_complex(
	struct fe_ctx *ctx,
	const struct fe_expr *expr,
	enum fe_const_context context,
	struct fe_const *value)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(context);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}
