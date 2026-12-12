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
 *
 * Evaluation is a recursive walk over a tree that the semantic checks have
 * typed: every operand already has the type the operation works in, so the
 * evaluator only reads the width and the signedness of each node's type.
 * An integral constant expression is evaluated here; a floating constant is
 * accepted in it only when cast directly to an integral type (C90 6.4).
 * The arithmetic and address constants of static initializers are reached
 * through eval_float and eval_address.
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
 * How many evaluations are running whose diagnostics are held back.
 *
 * The operand of ?:, && or || that the value does not depend on still has to
 * be a constant expression, but an error inside it, such as a division by
 * zero, is not reported.  While the counter is above zero the folding
 * functions stay silent and only return their failure.  It is zero outside
 * such an evaluation.
 */
static unsigned quiet_depth;

static int eval(struct fe_ctx *ctx, const struct fe_expr *expr, enum fe_const_context context, struct fe_const *value);
static int eval_quiet(struct fe_ctx *ctx, const struct fe_expr *expr, enum fe_const_context context, struct fe_const *value);
static int eval_operand(struct fe_ctx *ctx, const struct fe_expr *expr, enum fe_const_context context, struct fe_const *value);
static int eval_conditional(struct fe_ctx *ctx, const struct fe_expr *expr, enum fe_const_context context, struct fe_const *value);
static int eval_logical(struct fe_ctx *ctx, const struct fe_expr *expr, enum fe_const_context context, struct fe_const *value);
static int eval_compare(struct fe_ctx *ctx, const struct fe_expr *expr, enum fe_const_context context, struct fe_const *value);
static int is_error_value(const struct fe_ctx *ctx, const struct fe_expr *expr);
static int set_int(struct fe_const *value, const struct fe_type *type, uint64_t bits);
ZC_STUB_STATIC static int eval_float(struct fe_ctx *ctx, const struct fe_expr *expr, enum fe_const_context context, struct fe_const *value);
static int eval_cast(struct fe_ctx *ctx, const struct fe_expr *expr, enum fe_const_context context, struct fe_const *value);
static int eval_binary(struct fe_ctx *ctx, const struct fe_expr *expr, enum fe_const_context context, struct fe_const *value);
static int eval_unary(struct fe_ctx *ctx, const struct fe_expr *expr, enum fe_const_context context, struct fe_const *value);
ZC_STUB_STATIC static int eval_address(struct fe_ctx *ctx, const struct fe_expr *expr, struct fe_const *value);
static int int_operation(struct fe_ctx *ctx, enum zc_int_op op, const struct fe_type *type, uint64_t left, uint64_t right, uint64_t *result, const struct zc_loc *loc);
ZC_STUB_STATIC static int float_operation(struct fe_ctx *ctx, enum fe_punct op, const struct fe_type *type, const struct zc_fp *left, const struct zc_fp *right, struct zc_fp *result, const struct zc_loc *loc);
static enum zc_fp_format float_format(struct fe_ctx *ctx, const struct fe_type *type);
static unsigned type_width(struct fe_ctx *ctx, const struct fe_type *type);
ZC_STUB_STATIC static int eval_complex(struct fe_ctx *ctx, const struct fe_expr *expr, enum fe_const_context context, struct fe_const *value);

/*
 * Evaluates a typed expression as a constant of context (C90 6.4).
 *
 * Returns 1 with value filled, 0 when the expression is not a constant
 * expression of that context (nothing is reported, the caller decides), or
 * -1 after reporting an error found while folding, such as a division by
 * zero or an overflow.
 *
 * Procedure referenced: [C90] 6.4 (constant expressions).
 */
int
fe_const_eval(
	struct fe_ctx *ctx,
	const struct fe_expr *expr,
	enum fe_const_context context,
	struct fe_const *value)
{
	int status;

	/* Starts from "not a constant", which is what every failed evaluation leaves. */
	memset(value, 0, sizeof(*value));
	value->kind = FE_CONST_NONE;

	/* A tree that was never typed has no value to fold. */
	if (expr == NULL)
		return 0;

	if (expr->type == NULL)
		return 0;

	/* Folds the tree. */
	status = eval(ctx, expr, context, value);

	/* A failed evaluation leaves no half-filled constant behind. */
	if (status != 1) {
		memset(value, 0, sizeof(*value));
		value->kind = FE_CONST_NONE;
		return status;
	}

	/* Succeeded: value holds the constant. */
	return 1;
}

/*
 * Evaluates an integral constant expression, typing it first if needed.
 *
 * Returns 1 with the value sign- or zero-extended from its type's width, or
 * 0 after an error has been reported: either the one the typing or the
 * folding gave, or "<what> is not an integer constant expression".
 *
 * Procedure referenced: [C90] 6.4 (constant expressions).
 */
int
fe_const_int(
	struct fe_ctx *ctx,
	struct fe_expr *expr,
	const char *what,
	uint64_t *value)
{
	struct fe_expr *typed;
	struct fe_const constant;
	unsigned long errors_before;
	int is_integer;
	int is_error;
	int status;

	errors_before = ctx->diag->error_count;

	/* Types the expression, unless the caller already did. */
	typed = expr;
	if (expr->type == NULL)
		typed = fe_sema_full_expr(ctx, expr);

	/* An expression that was already reported has nothing more to say. */
	is_error = is_error_value(ctx, typed);
	if (is_error != 0) {
		*value = 0;
		return 0;
	}

	/* Folds the tree as an integral constant expression. */
	status = fe_const_eval(ctx, typed, FE_CONST_INTEGRAL, &constant);

	/* An error found while folding has been reported already. */
	if (status < 0) {
		*value = 0;
		return 0;
	}

	/* A tree that is not constant is reported here, unless the typing already complained about it. */
	if (status == 0) {
		if (ctx->diag->error_count == errors_before)
			zc_error(ctx->diag, &typed->loc, "%s is not an integer constant expression", what);

		*value = 0;
		return 0;
	}

	/* Only an integral value is an integral constant. */
	is_integer = fe_type_is_integer(constant.type);
	if (constant.kind != FE_CONST_INT || is_integer == 0) {
		zc_error(ctx->diag, &typed->loc, "%s is not an integer constant expression", what);
		*value = 0;
		return 0;
	}

	/* Succeeded: the value, already wrapped to the width of its type. */
	*value = constant.bits;
	return 1;
}

/* Evaluates an integer constant expression node. */
static int
eval(
	struct fe_ctx *ctx,
	const struct fe_expr *expr,
	enum fe_const_context context,
	struct fe_const *value)
{
	const struct fe_type *type;
	uint64_t bits;
	unsigned width;
	int is_signed;
	int is_integer;
	int is_arithmetic;
	int is_floating;
	int is_complex;
	int is_address;
	int status;

	type = expr->type;
	if (type == NULL)
		return 0;

	is_integer = fe_type_is_integer(type);
	is_arithmetic = fe_type_is_arithmetic(type);
	is_complex = fe_type_is_complex(type);

	/* A complex value is a constant only for the later standards. */
	if (is_complex != 0) {
		status = eval_complex(ctx, expr, context, value);
		return status;
	}

	/* A floating value is a constant only where the context accepts one. */
	is_floating = 0;
	if (is_arithmetic != 0 && is_integer == 0)
		is_floating = 1;

	if (is_floating != 0) {
		if (context == FE_CONST_INTEGRAL)
			return 0;

		status = eval_float(ctx, expr, context, value);
		return status;
	}

	/* A pointer, an array or a function designator is an address, which only an initializer may use. */
	is_address = 0;
	if (type->kind == FE_TY_POINTER || type->kind == FE_TY_ARRAY || type->kind == FE_TY_FUNCTION)
		is_address = 1;

	if (expr->kind == FE_E_ADDR || expr->kind == FE_E_STRING)
		is_address = 1;

	if (is_address != 0) {
		if (context != FE_CONST_INITIALIZER)
			return 0;

		status = eval_address(ctx, expr, value);
		return status;
	}

	/* Anything else of integral type is folded by the kind of the node. */
	status = 0;
	switch (expr->kind) {
	case FE_E_INT:
		/* An integer constant holds the bits of its type. */
		width = type_width(ctx, type);
		is_signed = fe_type_is_signed(ctx, type);
		bits = zc_int_wrap(expr->int_value, width, is_signed);
		status = set_int(value, type, bits);
		break;

	case FE_E_CAST:
	case FE_E_CONVERT:
		status = eval_cast(ctx, expr, context, value);
		break;

	case FE_E_POS:
	case FE_E_NEG:
	case FE_E_BITNOT:
	case FE_E_NOT:
		status = eval_unary(ctx, expr, context, value);
		break;

	case FE_E_BINARY:
		status = eval_binary(ctx, expr, context, value);
		break;

	case FE_E_ANDAND:
	case FE_E_OROR:
		status = eval_logical(ctx, expr, context, value);
		break;

	case FE_E_COND:
		status = eval_conditional(ctx, expr, context, value);
		break;

	default:
		/* A name, a call, an assignment, a comma and the rest are not constants. */
		status = 0;
		break;
	}

	/* Reports what the node folded to. */
	return status;
}

/* Evaluates an operand that the value does not depend on, holding its diagnostics back. */
static int
eval_quiet(
	struct fe_ctx *ctx,
	const struct fe_expr *expr,
	enum fe_const_context context,
	struct fe_const *value)
{
	int status;

	/* Folds the operand with the error reports switched off. */
	quiet_depth++;
	status = eval(ctx, expr, context, value);
	quiet_depth--;

	/* Reports whether the operand is a constant (1), is not (0), or failed (-1). */
	return status;
}

/* Evaluates an operand that has to be an integer constant: 1, 0 when it is not constant, or -1 after an error. */
static int
eval_operand(
	struct fe_ctx *ctx,
	const struct fe_expr *expr,
	enum fe_const_context context,
	struct fe_const *value)
{
	int status;

	/* Folds the operand. */
	status = eval(ctx, expr, context, value);
	if (status != 1)
		return status;

	/* Only an integer value takes part in integer arithmetic. */
	if (value->kind != FE_CONST_INT)
		return 0;

	/* Succeeded: the operand is an integer constant. */
	return 1;
}

/*
 * Evaluates ?: (C90 6.4).
 *
 * The condition picks the operand that gives the value.  The other operand
 * still has to be a constant expression, but an error inside it, such as a
 * division by zero, is not reported because the value does not use it.
 */
static int
eval_conditional(
	struct fe_ctx *ctx,
	const struct fe_expr *expr,
	enum fe_const_context context,
	struct fe_const *value)
{
	struct fe_const condition;
	struct fe_const other;
	const struct fe_expr *chosen;
	const struct fe_expr *skipped;
	int status;

	/* Folds the condition. */
	status = eval_operand(ctx, expr->left, context, &condition);
	if (status != 1)
		return status;

	/* Picks the operand the condition selects. */
	chosen = expr->right;
	skipped = expr->third;
	if (condition.bits == 0) {
		chosen = expr->third;
		skipped = expr->right;
	}

	/* Folds the operand that gives the value. */
	status = eval_operand(ctx, chosen, context, value);
	if (status != 1)
		return status;

	/* The other operand must be constant too, but its errors do not count. */
	status = eval_quiet(ctx, skipped, context, &other);
	if (status == 0)
		return 0;

	/* Succeeded: the value of the chosen operand. */
	return 1;
}

/*
 * Evaluates && and || (C90 6.3.13, 6.3.14).
 *
 * The result is 0 or 1 of type int.  The operand that a decided result does
 * not need is folded with its errors held back, as in eval_conditional.
 */
static int
eval_logical(
	struct fe_ctx *ctx,
	const struct fe_expr *expr,
	enum fe_const_context context,
	struct fe_const *value)
{
	struct fe_const left;
	struct fe_const right;
	uint64_t bits;
	int is_and;
	int is_decided;
	int status;

	/* Folds the left operand. */
	status = eval_operand(ctx, expr->left, context, &left);
	if (status != 1)
		return status;

	/* A false left operand decides &&, a true one decides ||. */
	is_and = 0;
	if (expr->kind == FE_E_ANDAND)
		is_and = 1;

	is_decided = 0;
	bits = 0;
	if (is_and != 0 && left.bits == 0) {
		is_decided = 1;
		bits = 0;
	} else if (is_and == 0 && left.bits != 0) {
		is_decided = 1;
		bits = 1;
	}

	/* A decided result still needs a constant right operand, whose errors are held back. */
	if (is_decided != 0) {
		status = eval_quiet(ctx, expr->right, context, &right);
		if (status == 0)
			return 0;

		status = set_int(value, expr->type, bits);
		return status;
	}

	/* Otherwise the right operand gives the result. */
	status = eval_operand(ctx, expr->right, context, &right);
	if (status != 1)
		return status;

	bits = 0;
	if (right.bits != 0)
		bits = 1;

	/* Succeeded: the truth value of the right operand. */
	status = set_int(value, expr->type, bits);
	return status;
}

/*
 * Evaluates < > <= >= == != on integer operands (C90 6.3.8, 6.3.9).
 *
 * The operands were converted to one type, whose signedness decides the
 * order.  The result is 0 or 1 of type int.
 */
static int
eval_compare(
	struct fe_ctx *ctx,
	const struct fe_expr *expr,
	enum fe_const_context context,
	struct fe_const *value)
{
	struct fe_const left;
	struct fe_const right;
	uint64_t bits;
	int is_signed;
	int order;
	int status;

	/* Folds both operands. */
	status = eval_operand(ctx, expr->left, context, &left);
	if (status != 1)
		return status;

	status = eval_operand(ctx, expr->right, context, &right);
	if (status != 1)
		return status;

	/* Orders them as the type of the operands does. */
	is_signed = fe_type_is_signed(ctx, expr->left->type);
	order = zc_int_compare(left.bits, right.bits, is_signed);

	/* Turns the order into the truth of the operator. */
	bits = 0;
	switch (expr->op) {
	case FE_P_LT:
		if (order < 0)
			bits = 1;
		break;

	case FE_P_GT:
		if (order > 0)
			bits = 1;
		break;

	case FE_P_LE:
		if (order <= 0)
			bits = 1;
		break;

	case FE_P_GE:
		if (order >= 0)
			bits = 1;
		break;

	case FE_P_EQ:
		if (order == 0)
			bits = 1;
		break;

	default:
		if (order != 0)
			bits = 1;
		break;
	}

	/* Succeeded: 1 when the comparison holds. */
	status = set_int(value, expr->type, bits);
	return status;
}

/* Tells whether expr is the stand-in node the semantic checks leave after an error. */
static int
is_error_value(
	const struct fe_ctx *ctx,
	const struct fe_expr *expr)
{
	/* Only an integer node carries the mark. */
	if (expr->kind != FE_E_INT)
		return 0;

	/* The mark is the context itself in the symbol field. */
	if ((const void *)expr->symbol != (const void *)ctx)
		return 0;

	/* Succeeded: an error node. */
	return 1;
}

/* Fills value with an integer constant of type; returns 1. */
static int
set_int(
	struct fe_const *value,
	const struct fe_type *type,
	uint64_t bits)
{
	/* The constant is its bits, wrapped to the width of its type. */
	memset(value, 0, sizeof(*value));
	value->kind = FE_CONST_INT;
	value->type = type;
	value->bits = bits;

	/* Succeeded: the constant is filled. */
	return 1;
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

/*
 * Evaluates a cast, or a conversion the checks inserted, in a constant
 * expression (C90 6.3.4, 6.4).
 *
 * An integer constant converts to an integral type by wrapping its bits to
 * the width of the new type (an implementation-defined value for a signed
 * result, G.3.5), and to _Bool by comparing it with zero.  A floating
 * constant is allowed only as the direct operand of a cast to an integral
 * type: it is truncated toward zero, and a value that does not fit the type
 * is an error.
 */
static int
eval_cast(
	struct fe_ctx *ctx,
	const struct fe_expr *expr,
	enum fe_const_context context,
	struct fe_const *value)
{
	const struct fe_expr *operand;
	const struct fe_type *target;
	const struct fe_type *source;
	struct fe_const inner;
	struct zc_fp fp;
	enum zc_fp_format format;
	uint64_t bits;
	unsigned fp_status;
	unsigned width;
	int target_integer;
	int source_integer;
	int source_arithmetic;
	int is_signed;
	int status;

	operand = expr->left;
	target = expr->type;
	source = operand->type;
	if (source == NULL)
		return 0;

	/* Only a conversion to an integral type gives an integral constant here. */
	target_integer = fe_type_is_integer(target);
	if (target_integer == 0)
		return 0;

	width = type_width(ctx, target);
	is_signed = fe_type_is_signed(ctx, target);

	/* An integer operand keeps its value, wrapped to the new width. */
	source_integer = fe_type_is_integer(source);
	if (source_integer != 0) {
		status = eval_operand(ctx, operand, context, &inner);
		if (status != 1)
			return status;

		/* A conversion to _Bool tells whether the value is zero. */
		if (target->kind == FE_TY_BOOL) {
			bits = 0;
			if (inner.bits != 0)
				bits = 1;
		} else {
			bits = zc_int_wrap(inner.bits, width, is_signed);
		}

		status = set_int(value, target, bits);
		return status;
	}

	/* The other operands that are constant are floating, and only a floating constant cast directly is accepted. */
	source_arithmetic = fe_type_is_arithmetic(source);
	if (source_arithmetic == 0)
		return 0;

	if (context == FE_CONST_INTEGRAL) {
		if (expr->kind != FE_E_CAST)
			return 0;

		if (operand->kind != FE_E_FLOAT)
			return 0;
	}

	/* Takes the value of the floating constant, or folds the operand when the context allows an expression. */
	if (operand->kind == FE_E_FLOAT) {
		fp = operand->float_value;
	} else {
		status = eval(ctx, operand, context, &inner);
		if (status != 1)
			return status;

		if (inner.kind != FE_CONST_FLOAT)
			return 0;

		fp = inner.fp;
	}

	/* The value is exactly the one its type holds before it is truncated. */
	format = float_format(ctx, source);
	zc_fp_round(&fp, format);

	/* A conversion to _Bool tells whether the value is zero. */
	if (target->kind == FE_TY_BOOL) {
		bits = 1;
		if (fp.kind == ZC_FP_ZERO)
			bits = 0;

		status = set_int(value, target, bits);
		return status;
	}

	/* Truncates toward zero; a value outside the type is undefined in C90 and is refused. */
	fp_status = zc_fp_to_int(&fp, width, is_signed, &bits);
	if ((fp_status & ZC_FP_INVALID) != 0) {
		if (quiet_depth == 0)
			zc_error(ctx->diag, &expr->loc, "floating constant is out of range of the integer type in a constant expression");

		return -1;
	}

	/* Succeeded: the truncated value. */
	status = set_int(value, target, bits);
	return status;
}

/*
 * Evaluates a binary operator on integer operands (C90 6.3.5 to 6.3.12).
 *
 * The operands have the type of the result, except for a shift, whose right
 * operand keeps its own type: a negative count or one that is not below the
 * width is passed on as the width, so the folding reports it as a bad shift.
 */
static int
eval_binary(
	struct fe_ctx *ctx,
	const struct fe_expr *expr,
	enum fe_const_context context,
	struct fe_const *value)
{
	struct fe_const left;
	struct fe_const right;
	const struct fe_type *type;
	enum zc_int_op operation;
	uint64_t left_bits;
	uint64_t right_bits;
	uint64_t bits;
	unsigned width;
	int is_signed;
	int right_signed;
	int is_shift;
	int status;

	/* The comparisons give an int from operands of another type. */
	switch (expr->op) {
	case FE_P_LT:
	case FE_P_GT:
	case FE_P_LE:
	case FE_P_GE:
	case FE_P_EQ:
	case FE_P_NE:
		status = eval_compare(ctx, expr, context, value);
		return status;

	default:
		break;
	}

	/* Chooses the folding operation of the operator. */
	is_shift = 0;
	switch (expr->op) {
	case FE_P_STAR:
		operation = ZC_INT_MUL;
		break;

	case FE_P_SLASH:
		operation = ZC_INT_DIV;
		break;

	case FE_P_PERCENT:
		operation = ZC_INT_REM;
		break;

	case FE_P_PLUS:
		operation = ZC_INT_ADD;
		break;

	case FE_P_MINUS:
		operation = ZC_INT_SUB;
		break;

	case FE_P_SHL:
		operation = ZC_INT_SHL;
		is_shift = 1;
		break;

	case FE_P_SHR:
		operation = ZC_INT_SHR;
		is_shift = 1;
		break;

	case FE_P_AMP:
		operation = ZC_INT_AND;
		break;

	case FE_P_CARET:
		operation = ZC_INT_XOR;
		break;

	case FE_P_PIPE:
		operation = ZC_INT_OR;
		break;

	default:
		/* An operator that is not arithmetic gives no constant. */
		return 0;
	}

	/* Folds both operands. */
	status = eval_operand(ctx, expr->left, context, &left);
	if (status != 1)
		return status;

	status = eval_operand(ctx, expr->right, context, &right);
	if (status != 1)
		return status;

	/* The operation is done at the width and signedness of the result. */
	type = expr->type;
	width = type_width(ctx, type);
	is_signed = fe_type_is_signed(ctx, type);
	left_bits = zc_int_wrap(left.bits, width, is_signed);
	right_bits = zc_int_wrap(right.bits, width, is_signed);

	/* A shift count has a type of its own; one that cannot be a count becomes the width, which no count can be. */
	if (is_shift != 0) {
		right_bits = right.bits;
		right_signed = fe_type_is_signed(ctx, expr->right->type);
		if (right_signed != 0 && (int64_t)right_bits < 0)
			right_bits = width;

		if (right_bits >= (uint64_t)width)
			right_bits = width;
	}

	/* Folds the operation and reports an overflow, a division by zero or a bad shift. */
	status = int_operation(ctx, operation, type, left_bits, right_bits, &bits, &expr->loc);
	if (status != 1)
		return status;

	/* Succeeded: the folded value. */
	status = set_int(value, type, bits);
	return status;
}

/*
 * Evaluates a unary operator on an integer operand (C90 6.3.3).
 *
 * + - ~ work in the promoted type, which is the type of the result; ! gives
 * 0 or 1 of type int.
 */
static int
eval_unary(
	struct fe_ctx *ctx,
	const struct fe_expr *expr,
	enum fe_const_context context,
	struct fe_const *value)
{
	struct fe_const operand;
	const struct fe_type *type;
	uint64_t operand_bits;
	uint64_t bits;
	unsigned width;
	int is_signed;
	int status;

	/* Folds the operand. */
	status = eval_operand(ctx, expr->left, context, &operand);
	if (status != 1)
		return status;

	/* The operation is done at the width and signedness of the result. */
	type = expr->type;
	width = type_width(ctx, type);
	is_signed = fe_type_is_signed(ctx, type);
	operand_bits = zc_int_wrap(operand.bits, width, is_signed);

	/* Folds the operator. */
	bits = 0;
	switch (expr->kind) {
	case FE_E_POS:
		bits = operand_bits;
		break;

	case FE_E_NEG:
		/* Negation is a subtraction from zero, so the most negative value overflows. */
		status = int_operation(ctx, ZC_INT_SUB, type, 0, operand_bits, &bits, &expr->loc);
		if (status != 1)
			return status;

		break;

	case FE_E_BITNOT:
		bits = zc_int_wrap(~operand_bits, width, is_signed);
		break;

	default:
		/* The logical negation is 1 for a zero operand. */
		if (operand.bits == 0)
			bits = 1;

		break;
	}

	/* Succeeded: the folded value. */
	status = set_int(value, type, bits);
	return status;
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

/*
 * Folds one integer operation at the type's width, diagnosing overflow and division by zero.
 *
 * Returns 1 with the wrapped result, or -1 after reporting why the
 * operation is undefined (C90 6.3: a result outside the range, a division
 * by zero, a shift count that is negative or not below the width).
 */
static int
int_operation(
	struct fe_ctx *ctx,
	enum zc_int_op op,
	const struct fe_type *type,
	uint64_t left,
	uint64_t right,
	uint64_t *result,
	const struct zc_loc *loc)
{
	enum zc_int_status folded;
	unsigned width;
	int is_signed;

	/* Folds at the width and signedness of the type. */
	width = type_width(ctx, type);
	is_signed = fe_type_is_signed(ctx, type);
	folded = zc_int_binary(op, left, right, width, is_signed, result);
	if (folded == ZC_INT_OK)
		return 1;

	/* An operand that the value does not depend on fails without a report. */
	if (quiet_depth != 0)
		return -1;

	/* Says why the operation is undefined. */
	if (folded == ZC_INT_OVERFLOW)
		zc_error(ctx->diag, loc, "overflow in constant expression");
	else if (folded == ZC_INT_DIVIDE_BY_ZERO)
		zc_error(ctx->diag, loc, "division by zero in constant expression");
	else
		zc_error(ctx->diag, loc, "shift count out of range in constant expression");

	/* Reports that the error has been given. */
	return -1;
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
static enum zc_fp_format
float_format(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	/* float and double have one format on every target; long double is the target's. */
	switch (type->kind) {
	case FE_TY_FLOAT:
		return ZC_FP_BINARY32;

	case FE_TY_DOUBLE:
		return ZC_FP_BINARY64;

	case FE_TY_LDOUBLE:
		return ctx->target->long_double_format;

	default:
		break;
	}

	/* Only a floating type has a format. */
	zc_internal_error(__FILE__, __LINE__, "the floating format of a type that is not floating");
	return ZC_FP_BINARY32;
}

/* Returns the width of an integral or pointer type in bits. */
static unsigned
type_width(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	struct zc_loc loc;
	uint64_t size;

	/* The size comes from the target; these types always have one, so nothing is reported. */
	memset(&loc, 0, sizeof(loc));
	size = fe_type_size(ctx, type, &loc);

	/* Succeeded: eight bits to the byte. */
	return (unsigned)(size * 8);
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
