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
static int integral_constant(struct fe_ctx *ctx, struct fe_expr *expr, const char *what, struct fe_const *constant, struct fe_expr **typed_expr);
static int set_int(struct fe_ctx *ctx, struct fe_const *value, const struct fe_type *type, uint64_t bits);
static int set_int128(struct fe_const *value, const struct fe_type *type, struct zc_int128 number);
static struct zc_int128 const_int128(const struct fe_const *value);
static uint64_t extension_high(struct fe_ctx *ctx, const struct fe_type *type, uint64_t bits);
static int set_float(struct fe_const *value, const struct fe_type *type, const struct zc_fp *fp);
static int set_address(struct fe_const *value, const struct fe_type *type, struct fe_symbol *symbol, struct fe_string *string, int64_t offset);
static int eval_truth(struct fe_ctx *ctx, const struct fe_expr *expr, enum fe_const_context context, int *truth);
static int eval_float_operand(struct fe_ctx *ctx, const struct fe_expr *expr, enum fe_const_context context, struct fe_const *value);
static int eval_compare_float(struct fe_ctx *ctx, const struct fe_expr *expr, enum fe_const_context context, struct fe_const *value);
static int eval_float_conversion(struct fe_ctx *ctx, const struct fe_expr *expr, enum fe_const_context context, struct fe_const *value);
static int eval_float_conditional(struct fe_ctx *ctx, const struct fe_expr *expr, enum fe_const_context context, struct fe_const *value);
static int eval_lvalue(struct fe_ctx *ctx, const struct fe_expr *expr, struct fe_const *value);
static int eval_pointee(struct fe_ctx *ctx, const struct fe_expr *pointer, struct fe_const *value);
static int eval_pointer_conversion(struct fe_ctx *ctx, const struct fe_expr *expr, struct fe_const *value);
static int eval_nullptr(struct fe_ctx *ctx, const struct fe_expr *expr, struct fe_const *value);
static int eval_pointer_arithmetic(struct fe_ctx *ctx, const struct fe_expr *expr, struct fe_const *value);
static int eval_pointer_conditional(struct fe_ctx *ctx, const struct fe_expr *expr, struct fe_const *value);
static int eval_address_cast(struct fe_ctx *ctx, const struct fe_expr *expr, struct fe_const *value);
static int has_static_storage(const struct fe_symbol *symbol);
static int eval_float(struct fe_ctx *ctx, const struct fe_expr *expr, enum fe_const_context context, struct fe_const *value);
static int eval_cast(struct fe_ctx *ctx, const struct fe_expr *expr, enum fe_const_context context, struct fe_const *value);
static int eval_binary(struct fe_ctx *ctx, const struct fe_expr *expr, enum fe_const_context context, struct fe_const *value);
static int eval_unary(struct fe_ctx *ctx, const struct fe_expr *expr, enum fe_const_context context, struct fe_const *value);
static int eval_address(struct fe_ctx *ctx, const struct fe_expr *expr, struct fe_const *value);
static int int_operation(struct fe_ctx *ctx, enum zc_int_op op, const struct fe_type *type, struct zc_int128 left, struct zc_int128 right, struct zc_int128 *result, const struct zc_loc *loc);
static int float_operation(struct fe_ctx *ctx, enum fe_punct op, const struct fe_type *type, const struct zc_fp *left, const struct zc_fp *right, struct zc_fp *result, const struct zc_loc *loc);
static enum zc_fp_format float_format(struct fe_ctx *ctx, const struct fe_type *type);
static unsigned type_width(struct fe_ctx *ctx, const struct fe_type *type);
static const struct fe_type *enum_base_type(const struct fe_type *type);
static int eval_complex(struct fe_ctx *ctx, const struct fe_expr *expr, enum fe_const_context context, struct fe_const *value);
static int eval_complex_operand(struct fe_ctx *ctx, const struct fe_expr *expr, enum fe_const_context context, enum zc_fp_format format, struct zc_fp *real, struct zc_fp *imag, int *is_complex);
static int eval_complex_binary(struct fe_ctx *ctx, const struct fe_expr *expr, enum fe_const_context context, struct fe_const *value);
static void complex_fold(struct fe_ctx *ctx, enum fe_punct op, const struct fe_type *part, int left_complex, int right_complex, const struct zc_fp *a, const struct zc_fp *b, const struct zc_fp *c, const struct zc_fp *d, struct zc_fp *real, struct zc_fp *imag, const struct zc_loc *loc);
static void negate_fp(struct zc_fp *fp);
static int set_complex(struct fe_const *value, const struct fe_type *type, const struct zc_fp *real, const struct zc_fp *imag);
static int eval_named_constant(struct fe_ctx *ctx, const struct fe_expr *expr, struct fe_const *value);
static int locate_named_part(struct fe_ctx *ctx, const struct fe_expr *expr, const struct fe_init **init, uint64_t *offset);
static const struct fe_init_item *find_part_item(const struct fe_init *init, uint64_t offset, const struct fe_member *bitfield);
static int union_member_is_set(struct fe_ctx *ctx, const struct fe_init *init, uint64_t union_offset, const struct fe_type *union_type, const struct fe_member *member);
static int is_named_constant_node(const struct fe_expr *expr);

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
 * folding gave, "<what> is not an integer constant expression", or
 * "<what> is too large" for a 128-bit value that 64 bits do not hold.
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
	int status;

	/* Folds the expression; an error has been reported already. */
	status = integral_constant(ctx, expr, what, &constant, &typed);
	if (status == 0) {
		*value = 0;
		return 0;
	}

	/* A 128-bit value that 64 bits do not hold has no use as a constant here. */
	if (constant.bits_high != extension_high(ctx, constant.type, constant.bits)) {
		zc_error(ctx->diag, &typed->loc, "%s is too large", what);
		*value = 0;
		return 0;
	}

	/* Succeeded: the value, already wrapped to the width of its type. */
	*value = constant.bits;
	return 1;
}

/*
 * Evaluates an integral constant expression and keeps the whole value.
 */
int
fe_const_integer(
	struct fe_ctx *ctx,
	struct fe_expr *expr,
	const char *what,
	struct fe_const *constant)
{
	struct fe_expr *typed;
	int status;

	/* Folds the expression; an error has been reported already. */
	status = integral_constant(ctx, expr, what, constant, &typed);
	if (status == 0)
		return 0;

	/* Succeeded: the constant, at its full width. */
	return 1;
}

/*
 * Evaluates the condition of an integral constant expression and tells whether it is not zero, at any width.
 *
 * Returns 1 with *is_true 0 or 1, or 0 after an error has been reported.  Unlike fe_const_int it accepts a 128-bit value that 64
 * bits do not hold, since only its being zero matters.
 */
int
fe_const_truth(
	struct fe_ctx *ctx,
	struct fe_expr *expr,
	const char *what,
	int *is_true)
{
	struct fe_expr *typed;
	struct fe_const constant;
	int is_zero;
	int status;

	*is_true = 0;

	/* Folds the expression; an error has been reported already. */
	status = integral_constant(ctx, expr, what, &constant, &typed);
	if (status == 0)
		return 0;

	/* Both halves count. */
	is_zero = fe_const_is_zero(&constant);
	if (is_zero == 0)
		*is_true = 1;

	/* Succeeded: the truth of the condition. */
	return 1;
}

/*
 * Tells whether an integer constant is zero, in both halves: 1 or 0.
 */
int
fe_const_is_zero(
	const struct fe_const *value)
{
	/* Either half that is not zero makes the value not zero. */
	if (value->bits != 0 || value->bits_high != 0)
		return 0;

	/* Succeeded: the value is zero. */
	return 1;
}

/*
 * Tells whether a typed expression folds to a constant for
 * __builtin_constant_p: 1 or 0, with nothing reported.
 *
 * The answer follows GCC and Clang without optimization: an integer, a
 * floating or a complex value, a null pointer, an integer cast to a pointer
 * and the address of a string literal are constants; the address of an
 * object or a function is not, nor is anything with a side effect.
 */
int
fe_const_probe(
	struct fe_ctx *ctx,
	const struct fe_expr *expr)
{
	struct fe_const constant;
	int status;

	/* A tree that was never typed has no value to fold. */
	if (expr == NULL || expr->type == NULL)
		return 0;

	/* Folds the tree as widely as a static initializer allows, with the error reports switched off. */
	memset(&constant, 0, sizeof(constant));
	status = eval_quiet(ctx, expr, FE_CONST_INITIALIZER, &constant);
	if (status != 1)
		return 0;

	/* An address is a constant only when it is not that of an object or a function. */
	if (constant.kind == FE_CONST_ADDRESS && constant.symbol != NULL)
		return 0;

	/* Succeeded: an integer, a floating value, or an address without a symbol. */
	if (constant.kind == FE_CONST_NONE)
		return 0;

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

	/*
	 * A constexpr object, a compound literal constant, or a member of either
	 * is a constant of its type and value, whatever the type is.  The kind of
	 * value decides where the context takes it: a floating value is not an
	 * operand of an integer constant expression, and a pointer is an
	 * address constant only in an initializer.
	 *
	 * Procedure referenced: [C23] 6.6p6 to p10 (named constants and compound
	 * literal constants as operands of constant expressions).
	 */
	if (expr->kind == FE_E_IDENT || expr->kind == FE_E_MEMBER) {
		status = eval_named_constant(ctx, expr, value);
		if (status == 1) {
			if (value->kind == FE_CONST_FLOAT && context == FE_CONST_INTEGRAL)
				return 0;

			if (value->kind != FE_CONST_FLOAT && value->kind != FE_CONST_INT)
				return 0;

			if ((type->kind == FE_TY_POINTER || type->kind == FE_TY_NULLPTR) && context != FE_CONST_INITIALIZER)
				return 0;

			/* Succeeded: the value of the named constant. */
			return 1;
		}

		if (status < 0)
			return status;
	}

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

	/*
	 * The null pointer of type nullptr_t is a constant of an initializer.
	 *
	 * Values referenced: [C23] 6.6p11 (an address constant is a null
	 * pointer, and nullptr is one), 6.4.4.6p4.
	 */
	if (type->kind == FE_TY_NULLPTR) {
		if (context != FE_CONST_INITIALIZER)
			return 0;

		status = eval_nullptr(ctx, expr, value);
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
		/* An integer constant holds the bits of its type; no literal and no node of the checks has a 128-bit type. */
		width = type_width(ctx, type);
		if (width > 64)
			zc_internal_error(__FILE__, __LINE__, "a 128-bit integer constant node");

		is_signed = fe_type_is_signed(ctx, type);
		bits = zc_int_wrap(expr->int_value, width, is_signed);
		status = set_int(ctx, value, type, bits);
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
	struct fe_const other;
	const struct fe_expr *chosen;
	const struct fe_expr *skipped;
	int truth;
	int status;

	/* Folds the condition, which may be of any scalar type. */
	status = eval_truth(ctx, expr->left, context, &truth);
	if (status != 1)
		return status;

	/* Picks the operand the condition selects. */
	chosen = expr->right;
	skipped = expr->third;
	if (truth == 0) {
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
	struct fe_const right;
	uint64_t bits;
	int left_truth;
	int right_truth;
	int is_and;
	int is_decided;
	int status;

	/* Folds the left operand, which may be of any scalar type. */
	status = eval_truth(ctx, expr->left, context, &left_truth);
	if (status != 1)
		return status;

	/* A false left operand decides &&, a true one decides ||. */
	is_and = 0;
	if (expr->kind == FE_E_ANDAND)
		is_and = 1;

	is_decided = 0;
	bits = 0;
	if (is_and != 0 && left_truth == 0) {
		is_decided = 1;
		bits = 0;
	} else if (is_and == 0 && left_truth != 0) {
		is_decided = 1;
		bits = 1;
	}

	/* A decided result still needs a constant right operand, whose errors are held back. */
	if (is_decided != 0) {
		status = eval_quiet(ctx, expr->right, context, &right);
		if (status == 0)
			return 0;

		status = set_int(ctx, value, expr->type, bits);
		return status;
	}

	/* Otherwise the right operand gives the result. */
	status = eval_truth(ctx, expr->right, context, &right_truth);
	if (status != 1)
		return status;

	bits = 0;
	if (right_truth != 0)
		bits = 1;

	/* Succeeded: the truth value of the right operand. */
	status = set_int(ctx, value, expr->type, bits);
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
	int is_integer;
	int is_arithmetic;
	int is_complex;
	int order;
	int status;

	/* A comparison of complex operands is not folded. */
	is_complex = fe_type_is_complex(expr->left->type);
	if (is_complex == 0)
		is_complex = fe_type_is_complex(expr->right->type);

	if (is_complex != 0)
		return 0;

	/* Floating operands are ordered by value, not by bits. */
	is_integer = fe_type_is_integer(expr->left->type);
	is_arithmetic = fe_type_is_arithmetic(expr->left->type);
	if (is_arithmetic != 0 && is_integer == 0) {
		status = eval_compare_float(ctx, expr, context, value);
		return status;
	}

	/* Folds both operands. */
	status = eval_operand(ctx, expr->left, context, &left);
	if (status != 1)
		return status;

	status = eval_operand(ctx, expr->right, context, &right);
	if (status != 1)
		return status;

	/* Orders them as the type of the operands does. */
	is_signed = fe_type_is_signed(ctx, expr->left->type);
	order = zc_int128_compare(const_int128(&left), const_int128(&right), is_signed);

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
	status = set_int(ctx, value, expr->type, bits);
	return status;
}

/*
 * Types and folds an integral constant expression: 1 with the integer constant and the typed tree, or 0 after an error has been
 * reported.
 */
static int
integral_constant(
	struct fe_ctx *ctx,
	struct fe_expr *expr,
	const char *what,
	struct fe_const *constant,
	struct fe_expr **typed_expr)
{
	struct fe_expr *typed;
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
		memset(constant, 0, sizeof(*constant));
		constant->kind = FE_CONST_NONE;
		*typed_expr = typed;
		return 0;
	}

	/* Folds the tree as an integral constant expression. */
	status = fe_const_eval(ctx, typed, FE_CONST_INTEGRAL, constant);

	/* An error found while folding has been reported already. */
	if (status < 0)
		return 0;

	/* A tree that is not constant is reported here, unless the typing already complained about it. */
	if (status == 0) {
		if (ctx->diag->error_count == errors_before)
			zc_error(ctx->diag, &typed->loc, "%s is not an integer constant expression", what);

		return 0;
	}

	/* Only an integral value is an integral constant. */
	is_integer = fe_type_is_integer(constant->type);
	if (constant->kind != FE_CONST_INT || is_integer == 0) {
		zc_error(ctx->diag, &typed->loc, "%s is not an integer constant expression", what);
		return 0;
	}

	/* Succeeded: the constant is an integer. */
	*typed_expr = typed;
	return 1;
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

/*
 * Fills value with an integer constant of type, whose value is bits wrapped to
 * the width of the type, or for a 128-bit type bits extended by the type's
 * signedness; returns 1.
 */
static int
set_int(
	struct fe_ctx *ctx,
	struct fe_const *value,
	const struct fe_type *type,
	uint64_t bits)
{
	/* The constant is its bits, wrapped to the width of its type. */
	memset(value, 0, sizeof(*value));
	value->kind = FE_CONST_INT;
	value->type = type;
	value->bits = bits;
	value->bits_high = extension_high(ctx, type, bits);

	/* Succeeded: the constant is filled. */
	return 1;
}

/* Fills value with an integer constant of type from both halves, already wrapped to the type; returns 1. */
static int
set_int128(
	struct fe_const *value,
	const struct fe_type *type,
	struct zc_int128 number)
{
	/* The constant is both halves. */
	memset(value, 0, sizeof(*value));
	value->kind = FE_CONST_INT;
	value->type = type;
	value->bits = number.low;
	value->bits_high = number.high;

	/* Succeeded: the constant is filled. */
	return 1;
}

/* Returns the two halves of an integer constant. */
static struct zc_int128
const_int128(
	const struct fe_const *value)
{
	struct zc_int128 number;

	number.low = value->bits;
	number.high = value->bits_high;

	/* Succeeded: the halves. */
	return number;
}

/* Returns the high half that extends 64 bits of a value of type: all ones for a negative value of a signed type, else 0. */
static uint64_t
extension_high(
	struct fe_ctx *ctx,
	const struct fe_type *type,
	uint64_t bits)
{
	int is_signed;

	is_signed = fe_type_is_signed(ctx, type);
	if (is_signed != 0 && (int64_t)bits < 0)
		return ~(uint64_t)0;

	/* Succeeded: zero extension. */
	return 0;
}

/* Fills value with a floating constant of type; returns 1. */
static int
set_float(
	struct fe_const *value,
	const struct fe_type *type,
	const struct zc_fp *fp)
{
	/* The constant is the value rounded to the format of its type. */
	memset(value, 0, sizeof(*value));
	value->kind = FE_CONST_FLOAT;
	value->type = type;
	value->fp = *fp;

	/* Succeeded: the constant is filled. */
	return 1;
}

/* Fills value with the address of a symbol or a string literal plus offset; returns 1. */
static int
set_address(
	struct fe_const *value,
	const struct fe_type *type,
	struct fe_symbol *symbol,
	struct fe_string *string,
	int64_t offset)
{
	/* The constant names its object and how far into it the address lies; neither names a null base. */
	memset(value, 0, sizeof(*value));
	value->kind = FE_CONST_ADDRESS;
	value->type = type;
	value->symbol = symbol;
	value->string = string;
	value->offset = offset;

	/* Succeeded: the constant is filled. */
	return 1;
}

/*
 * Evaluates an operand that is only asked whether it is zero: 1 with truth
 * set, 0 when it is not a constant, or -1 after an error.
 *
 * A number is true unless it is zero (a NaN is true).  An address is not
 * folded, since a weak symbol may turn out to be null.
 */
static int
eval_truth(
	struct fe_ctx *ctx,
	const struct fe_expr *expr,
	enum fe_const_context context,
	int *truth)
{
	struct fe_const operand;
	int is_complex;
	int is_zero;
	int status;

	/* Folds the operand. */
	status = eval(ctx, expr, context, &operand);
	if (status != 1)
		return status;

	/* An integer is true when its bits are not zero. */
	if (operand.kind == FE_CONST_INT) {
		*truth = 1;
		is_zero = fe_const_is_zero(&operand);
		if (is_zero != 0)
			*truth = 0;

		return 1;
	}

	/* A floating value is true unless it is a zero of either sign; a complex one unless both its parts are. */
	if (operand.kind == FE_CONST_FLOAT) {
		*truth = 1;
		if (operand.fp.kind == ZC_FP_ZERO)
			*truth = 0;

		is_complex = fe_type_is_complex(expr->type);
		if (is_complex != 0 && operand.imag.kind != ZC_FP_ZERO)
			*truth = 1;

		return 1;
	}

	/* An address has no value to ask about. */
	return 0;
}

/* Evaluates an operand that has to be a floating constant: 1, 0 when it is not constant, or -1 after an error. */
static int
eval_float_operand(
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

	/* Only a floating value takes part in floating arithmetic. */
	if (value->kind != FE_CONST_FLOAT)
		return 0;

	/* Succeeded: the operand is a floating constant. */
	return 1;
}

/*
 * Evaluates < > <= >= == != on floating operands (C90 6.3.8, 6.3.9).
 *
 * The operands were converted to one floating type.  Plus and minus zero are
 * equal, and a NaN is unordered: it is unequal to everything and below,
 * above and equal to nothing.  The result is 0 or 1 of type int.
 */
static int
eval_compare_float(
	struct fe_ctx *ctx,
	const struct fe_expr *expr,
	enum fe_const_context context,
	struct fe_const *value)
{
	struct fe_const left;
	struct fe_const right;
	uint64_t bits;
	int order;
	int status;

	/* Folds both operands. */
	status = eval_float_operand(ctx, expr->left, context, &left);
	if (status != 1)
		return status;

	status = eval_float_operand(ctx, expr->right, context, &right);
	if (status != 1)
		return status;

	/* Orders them: -1, 0, 1, or 2 when one of them is a NaN. */
	order = zc_fp_compare(&left.fp, &right.fp);

	/* Turns the order into the truth of the operator. */
	bits = 0;
	switch (expr->op) {
	case FE_P_LT:
		if (order == -1)
			bits = 1;
		break;

	case FE_P_GT:
		if (order == 1)
			bits = 1;
		break;

	case FE_P_LE:
		if (order == -1 || order == 0)
			bits = 1;
		break;

	case FE_P_GE:
		if (order == 1 || order == 0)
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
	status = set_int(ctx, value, expr->type, bits);
	return status;
}

/*
 * Evaluates an operand of floating type in an arithmetic constant
 * expression (C90 6.4).
 *
 * A floating constant, a conversion of an arithmetic constant, + - * / and
 * unary + - of constants, and ?: are folded in the format of the type, so the
 * result has the rounding the program would get at run time.
 */
static int
eval_float(
	struct fe_ctx *ctx,
	const struct fe_expr *expr,
	enum fe_const_context context,
	struct fe_const *value)
{
	struct fe_const left;
	struct fe_const right;
	struct zc_fp fp;
	struct zc_fp imag;
	enum zc_fp_format format;
	int is_complex;
	int status;

	format = float_format(ctx, expr->type);

	/* Folds the node by its kind. */
	status = 0;
	switch (expr->kind) {
	case FE_E_FLOAT:
		/* A floating constant is rounded to its type, as the token already did. */
		fp = expr->float_value;
		zc_fp_round(&fp, format);
		status = set_float(value, expr->type, &fp);
		break;

	case FE_E_CAST:
	case FE_E_CONVERT:
		status = eval_float_conversion(ctx, expr, context, value);
		break;

	case FE_E_POS:
		status = eval_float_operand(ctx, expr->left, context, &left);
		if (status != 1)
			break;

		status = set_float(value, expr->type, &left.fp);
		break;

	case FE_E_NEG:
		/* Negation flips the sign, so a zero becomes a negative zero. */
		status = eval_float_operand(ctx, expr->left, context, &left);
		if (status != 1)
			break;

		fp = left.fp;
		if (fp.negative == 0)
			fp.negative = 1;
		else
			fp.negative = 0;

		status = set_float(value, expr->type, &fp);
		break;

	case FE_E_BINARY:
		status = eval_float_operand(ctx, expr->left, context, &left);
		if (status != 1)
			break;

		status = eval_float_operand(ctx, expr->right, context, &right);
		if (status != 1)
			break;

		/* Only the four arithmetic operators give a floating result. */
		if (expr->op != FE_P_PLUS &&
		    expr->op != FE_P_MINUS &&
		    expr->op != FE_P_STAR &&
		    expr->op != FE_P_SLASH) {
			status = 0;
			break;
		}

		status = float_operation(ctx, expr->op, expr->type, &left.fp, &right.fp, &fp, &expr->loc);
		if (status != 1)
			break;

		status = set_float(value, expr->type, &fp);
		break;

	case FE_E_COND:
		status = eval_float_conditional(ctx, expr, context, value);
		break;

	case FE_E_REAL:
	case FE_E_IMAG:
		/* A part of a complex constant keeps the format of its operand's parts. */
		status = eval_complex_operand(ctx, expr->left, context, format, &fp, &imag, &is_complex);
		if (status != 1)
			break;

		if (expr->kind == FE_E_IMAG)
			fp = imag;

		status = set_float(value, expr->type, &fp);
		break;

	default:
		/* A name, a call, an assignment and the rest are not constants. */
		status = 0;
		break;
	}

	/* Reports what the node folded to. */
	return status;
}

/*
 * Evaluates a conversion to a floating type (C90 6.2.1.3, 6.3.4).
 *
 * An integer constant becomes the nearest value of the type; a floating
 * constant is rounded to the format of the new type, which is exact when the
 * type is wider.
 */
static int
eval_float_conversion(
	struct fe_ctx *ctx,
	const struct fe_expr *expr,
	enum fe_const_context context,
	struct fe_const *value)
{
	const struct fe_expr *operand;
	const struct fe_type *source;
	struct fe_const inner;
	struct zc_fp fp;
	enum zc_fp_format format;
	int is_signed;
	int is_integer;
	int is_arithmetic;
	int status;

	operand = expr->left;
	source = operand->type;
	if (source == NULL)
		return 0;

	format = float_format(ctx, expr->type);

	/* An integer constant is converted by its value and its signedness. */
	is_integer = fe_type_is_integer(source);
	if (is_integer != 0) {
		status = eval_operand(ctx, operand, context, &inner);
		if (status != 1)
			return status;

		is_signed = fe_type_is_signed(ctx, source);
		zc_fp_from_int128(const_int128(&inner), is_signed, format, &fp);
		status = set_float(value, expr->type, &fp);
		return status;
	}

	/* A floating constant is rounded to the new format. */
	is_arithmetic = fe_type_is_arithmetic(source);
	if (is_arithmetic != 0) {
		status = eval_float_operand(ctx, operand, context, &inner);
		if (status != 1)
			return status;

		fp = inner.fp;
		zc_fp_convert(&fp, float_format(ctx, source), format);
		status = set_float(value, expr->type, &fp);
		return status;
	}

	/* A pointer is not converted to a floating type. */
	return 0;
}

/*
 * Evaluates ?: of floating type.
 *
 * The condition picks the operand, which has to be a constant; the other
 * operand has to be one too, but its errors are not reported.
 */
static int
eval_float_conditional(
	struct fe_ctx *ctx,
	const struct fe_expr *expr,
	enum fe_const_context context,
	struct fe_const *value)
{
	struct fe_const other;
	const struct fe_expr *chosen;
	const struct fe_expr *skipped;
	int truth;
	int status;

	/* Folds the condition, which may be of any scalar type. */
	status = eval_truth(ctx, expr->left, context, &truth);
	if (status != 1)
		return status;

	/* Picks the operand the condition selects. */
	chosen = expr->right;
	skipped = expr->third;
	if (truth == 0) {
		chosen = expr->third;
		skipped = expr->right;
	}

	/* Folds the operand that gives the value. */
	status = eval_float_operand(ctx, chosen, context, value);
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
	const struct fe_type *target_base;
	const struct fe_type *source;
	struct fe_const inner;
	struct zc_fp fp;
	struct zc_int128 number;
	enum zc_fp_format format;
	uint64_t bits;
	unsigned fp_status;
	unsigned width;
	int target_integer;
	int source_integer;
	int source_arithmetic;
	int is_named;
	int is_zero;
	enum fe_const_context operand_context;
	int is_signed;
	int status;

	operand = expr->left;
	target = expr->type;
	target_base = enum_base_type(target);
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

		/* A conversion to _Bool, or to an enumeration whose underlying type is _Bool, tells whether the value is zero. */
		if (target_base->kind == FE_TY_BOOL) {
			bits = 1;
			is_zero = fe_const_is_zero(&inner);
			if (is_zero != 0)
				bits = 0;

			status = set_int(ctx, value, target, bits);
			return status;
		}

		/* The source's value, which is extended to 128 bits already, wraps to the new width. */
		number = const_int128(&inner);
		zc_int128_wrap(&number, width, is_signed);
		status = set_int128(value, target, number);
		return status;
	}

	/* A pointer cast to an integral type folds only in an initializer, where an address may be one. */
	if (source->kind == FE_TY_POINTER) {
		if (context != FE_CONST_INITIALIZER)
			return 0;

		status = eval_address_cast(ctx, expr, value);
		return status;
	}

	/* The other operands that are constant are floating, and only a floating constant cast directly is accepted. */
	source_arithmetic = fe_type_is_arithmetic(source);
	if (source_arithmetic == 0)
		return 0;

	/*
	 * A floating named constant or compound literal constant is as good as a
	 * floating constant here.
	 *
	 * Procedure referenced: [C23] 6.6p8 (floating, named, or compound
	 * literal constants of arithmetic type that are the immediate operands
	 * of casts).
	 */
	is_named = is_named_constant_node(operand);
	operand_context = context;
	if (context == FE_CONST_INTEGRAL) {
		if (expr->kind != FE_E_CAST)
			return 0;

		if (operand->kind != FE_E_FLOAT && is_named == 0)
			return 0;

		operand_context = FE_CONST_ARITHMETIC;
	}

	/* Takes the value of the floating constant, or folds the operand when the context allows an expression. */
	if (operand->kind == FE_E_FLOAT) {
		fp = operand->float_value;
	} else {
		status = eval(ctx, operand, operand_context, &inner);
		if (status != 1)
			return status;

		if (inner.kind != FE_CONST_FLOAT)
			return 0;

		fp = inner.fp;
	}

	/* The value is exactly the one its type holds before it is truncated. */
	format = float_format(ctx, source);
	zc_fp_round(&fp, format);

	/* A conversion to _Bool, or to an enumeration whose underlying type is _Bool, tells whether the value is zero. */
	if (target_base->kind == FE_TY_BOOL) {
		bits = 1;
		if (fp.kind == ZC_FP_ZERO)
			bits = 0;

		status = set_int(ctx, value, target, bits);
		return status;
	}

	/* Truncates toward zero; a value outside the type is undefined in C90 and is refused. */
	fp_status = zc_fp_to_int128(&fp, width, is_signed, &number);
	if ((fp_status & ZC_FP_INVALID) != 0) {
		if (quiet_depth == 0)
			zc_error(ctx->diag, &expr->loc, "floating constant is out of range of the integer type in a constant expression");

		return -1;
	}

	/* Succeeded: the truncated value. */
	status = set_int128(value, target, number);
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
	struct zc_int128 left_number;
	struct zc_int128 right_number;
	struct zc_int128 result;
	unsigned width;
	int is_signed;
	int right_signed;
	int is_negative;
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
	left_number = const_int128(&left);
	right_number = const_int128(&right);
	zc_int128_wrap(&left_number, width, is_signed);
	zc_int128_wrap(&right_number, width, is_signed);

	/* A shift count has a type of its own; one that cannot be a count becomes the width, which no count can be. */
	if (is_shift != 0) {
		right_number = const_int128(&right);
		right_signed = fe_type_is_signed(ctx, expr->right->type);
		is_negative = 0;
		if (right_signed != 0 && (int64_t)right_number.high < 0)
			is_negative = 1;

		if (is_negative != 0 || right_number.high != 0 || right_number.low >= (uint64_t)width) {
			right_number.low = width;
			right_number.high = 0;
		}
	}

	/* Folds the operation and reports an overflow, a division by zero or a bad shift. */
	status = int_operation(ctx, operation, type, left_number, right_number, &result, &expr->loc);
	if (status != 1)
		return status;

	/* Succeeded: the folded value. */
	status = set_int128(value, type, result);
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
	struct zc_int128 number;
	struct zc_int128 zero;
	struct zc_int128 result;
	uint64_t bits;
	unsigned width;
	int is_signed;
	int truth;
	int status;

	/* The logical negation asks only whether the operand is zero, whatever its type. */
	if (expr->kind == FE_E_NOT) {
		status = eval_truth(ctx, expr->left, context, &truth);
		if (status != 1)
			return status;

		bits = 0;
		if (truth == 0)
			bits = 1;

		status = set_int(ctx, value, expr->type, bits);
		return status;
	}

	/* Folds the operand. */
	status = eval_operand(ctx, expr->left, context, &operand);
	if (status != 1)
		return status;

	/* The operation is done at the width and signedness of the result. */
	type = expr->type;
	width = type_width(ctx, type);
	is_signed = fe_type_is_signed(ctx, type);
	number = const_int128(&operand);
	zc_int128_wrap(&number, width, is_signed);

	/* Folds the operator. */
	zero.low = 0;
	zero.high = 0;
	result = zero;
	switch (expr->kind) {
	case FE_E_POS:
		result = number;
		break;

	case FE_E_NEG:
		/* Negation is a subtraction from zero, so the most negative value overflows. */
		status = int_operation(ctx, ZC_INT_SUB, type, zero, number, &result, &expr->loc);
		if (status != 1)
			return status;

		break;

	case FE_E_BITNOT:
		result.low = ~number.low;
		result.high = ~number.high;
		zc_int128_wrap(&result, width, is_signed);
		break;

	default:
		/* Nothing else reaches here; the logical negation was folded above. */
		break;
	}

	/* Succeeded: the folded value. */
	status = set_int128(value, type, result);
	return status;
}

/*
 * Evaluates an address constant (C90 6.4).
 *
 * The value is the address of an object with static storage, of a function
 * or of a string literal, plus a byte offset; or an integer constant of
 * pointer type, which is a null pointer or a fixed address.  The forms that
 * make one are &object, an array or a function designator, a member or an
 * element of such an object, those plus or minus an integer constant, casts
 * between pointer types, and ?: choosing between them.  Reading the value of
 * an object is not constant.
 */
static int
eval_address(
	struct fe_ctx *ctx,
	const struct fe_expr *expr,
	struct fe_const *value)
{
	const struct fe_type *type;
	unsigned width;
	uint64_t bits;
	int status;

	type = expr->type;

	/* An array or a function designator stands for its own address. */
	if (type->kind == FE_TY_ARRAY || type->kind == FE_TY_FUNCTION) {
		status = eval_lvalue(ctx, expr, value);
		return status;
	}

	/* Beyond that only a pointer value is folded here. */
	if (type->kind != FE_TY_POINTER)
		return 0;

	/* Folds the pointer by the kind of the node. */
	status = 0;
	switch (expr->kind) {
	case FE_E_INT:
		/* An integer constant of pointer type is a fixed address, as wide as a pointer. */
		width = type_width(ctx, type);
		bits = zc_int_wrap(expr->int_value, width, 0);
		status = set_int(ctx, value, type, bits);
		break;

	case FE_E_ADDR:
		/* The address of an object with static storage. */
		status = eval_lvalue(ctx, expr->left, value);
		if (status == 1)
			value->type = type;

		break;

	case FE_E_IDENT:
	case FE_E_MEMBER:
		/* A named constant of pointer type is a null pointer, which is a null address constant. */
		status = eval_named_constant(ctx, expr, value);
		if (status == 1 && value->kind != FE_CONST_INT)
			status = 0;

		break;

	case FE_E_LABEL_ADDR:
		/* The address of a label is the address of its function plus the label's number. */
		if (expr->symbol == NULL || expr->symbol->label_function == NULL)
			break;

		status = set_address(value, expr->type, expr->symbol->label_function, NULL, (int64_t)expr->symbol->label_ordinal);
		break;

	case FE_E_CAST:
	case FE_E_CONVERT:
		status = eval_pointer_conversion(ctx, expr, value);
		break;

	case FE_E_BINARY:
		status = eval_pointer_arithmetic(ctx, expr, value);
		break;

	case FE_E_COND:
		status = eval_pointer_conditional(ctx, expr, value);
		break;

	default:
		/* A pointer that is read from an object, returned by a call and the rest are not constants. */
		status = 0;
		break;
	}

	/* Reports what the node folded to. */
	return status;
}

/*
 * Evaluates the address of an lvalue that has static storage.
 *
 * An object or a function named by its identifier, a string literal, what a
 * pointer constant points to, and a member of such an lvalue.  An element of
 * an array is a dereference of a sum, so it comes here as a dereference.
 */
static int
eval_lvalue(
	struct fe_ctx *ctx,
	const struct fe_expr *expr,
	struct fe_const *value)
{
	struct fe_symbol *symbol;
	int is_static;
	int status;

	/* Folds the lvalue by the kind of the node. */
	status = 0;
	switch (expr->kind) {
	case FE_E_IDENT:
		/* Only an object or function that exists for the whole run has a constant address. */
		symbol = expr->symbol;
		if (symbol == NULL)
			break;

		is_static = has_static_storage(symbol);
		if (is_static == 0)
			break;

		status = set_address(value, expr->type, symbol, NULL, 0);
		break;

	case FE_E_STRING:
		/* A string literal is an array of static storage. */
		status = set_address(value, expr->type, NULL, expr->string, 0);
		break;

	case FE_E_DEREF:
		/* The object a constant pointer points to. */
		status = eval_pointee(ctx, expr->left, value);
		if (status == 1)
			value->type = expr->type;

		break;

	case FE_E_MEMBER:
		/* A member lies at its offset from the start of the structure; a bit-field has no address. */
		if (expr->is_bitfield != 0)
			break;

		status = eval_lvalue(ctx, expr->left, value);
		if (status == 1) {
			value->offset += (int64_t)expr->member_offset;
			value->type = expr->type;
		}

		break;

	case FE_E_ARROW:
		/* The same through a pointer, which is how the old offsetof idiom reaches a null base. */
		if (expr->is_bitfield != 0)
			break;

		status = eval_pointee(ctx, expr->left, value);
		if (status == 1) {
			value->offset += (int64_t)expr->member_offset;
			value->type = expr->type;
		}

		break;

	default:
		/* Anything else has no address that is known before the program runs. */
		status = 0;
		break;
	}

	/* Reports what the lvalue folded to. */
	return status;
}

/*
 * Evaluates what a constant pointer points to as an address.
 *
 * A pointer constant that is an address points to that address.  One that is
 * an integer constant points to the object at that integer: it has no
 * symbol, and its offset is the integer.
 */
static int
eval_pointee(
	struct fe_ctx *ctx,
	const struct fe_expr *pointer,
	struct fe_const *value)
{
	int64_t offset;
	int status;

	/* Folds the pointer. */
	status = eval(ctx, pointer, FE_CONST_INITIALIZER, value);
	if (status != 1)
		return status;

	/* A fixed address becomes an address with no symbol. */
	if (value->kind == FE_CONST_INT) {
		offset = (int64_t)value->bits;
		status = set_address(value, pointer->type, NULL, NULL, offset);
		return status;
	}

	/* Only an address or an integer is a pointer constant. */
	if (value->kind != FE_CONST_ADDRESS)
		return 0;

	/* Succeeded: the address the pointer holds. */
	return 1;
}

/*
 * Evaluates a cast or conversion whose result is a pointer.
 *
 * An array or a function becomes the address of itself, a pointer keeps its
 * address, and an integer constant becomes a fixed address (a 64-bit integer
 * that came from an address keeps the address).
 */
static int
eval_pointer_conversion(
	struct fe_ctx *ctx,
	const struct fe_expr *expr,
	struct fe_const *value)
{
	const struct fe_expr *operand;
	const struct fe_type *source;
	struct fe_const inner;
	int is_integer;
	int status;

	operand = expr->left;
	source = operand->type;
	if (source == NULL)
		return 0;

	/* Folds the operand by its type. */
	is_integer = fe_type_is_integer(source);
	status = 0;
	if (source->kind == FE_TY_ARRAY || source->kind == FE_TY_FUNCTION) {
		status = eval_lvalue(ctx, operand, value);
	} else if (source->kind == FE_TY_POINTER) {
		status = eval_address(ctx, operand, value);
	} else if (source->kind == FE_TY_NULLPTR) {
		status = eval_nullptr(ctx, operand, value);
	} else if (is_integer != 0) {
		status = eval(ctx, operand, FE_CONST_INITIALIZER, &inner);
		if (status == 1 && inner.kind != FE_CONST_INT && inner.kind != FE_CONST_ADDRESS)
			status = 0;

		if (status == 1)
			*value = inner;
	}

	/* The result has the pointer type of the node; an integer that became a pointer keeps only its low bits. */
	if (status == 1) {
		value->type = expr->type;
		value->bits_high = 0;
	}

	/* Reports what the conversion folded to. */
	return status;
}

/*
 * Evaluates an expression of type nullptr_t that is constant: the null
 * pointer, an integer constant of value 0 (or a null pointer) converted to
 * nullptr_t, or nullptr itself.
 *
 * Values referenced: [C23] 6.6p11 (a null pointer value is an address
 * constant), 6.3.2.4p2 (a null pointer constant converts to nullptr_t).
 */
static int
eval_nullptr(
	struct fe_ctx *ctx,
	const struct fe_expr *expr,
	struct fe_const *value)
{
	struct fe_const inner;
	int is_zero;
	int status;

	/* The keyword is the null pointer. */
	if (expr->kind == FE_E_NULLPTR) {
		status = set_int(ctx, value, expr->type, 0);
		return status;
	}

	/* A named constant of type nullptr_t is the null pointer. */
	if (expr->kind == FE_E_IDENT || expr->kind == FE_E_MEMBER) {
		status = eval_named_constant(ctx, expr, value);
		if (status == 1 && value->kind != FE_CONST_INT)
			status = 0;

		return status;
	}

	/* A conversion or a cast to nullptr_t takes a null pointer constant, or a value that has the type. */
	if (expr->kind != FE_E_CAST && expr->kind != FE_E_CONVERT)
		return 0;

	status = eval(ctx, expr->left, FE_CONST_INITIALIZER, &inner);
	if (status != 1)
		return status;

	/* Only a null value is a null pointer constant. */
	if (inner.kind != FE_CONST_INT)
		return 0;

	is_zero = fe_const_is_zero(&inner);
	if (is_zero == 0)
		return 0;

	/* Succeeded: the null pointer. */
	status = set_int(ctx, value, expr->type, 0);
	return status;
}

/*
 * Evaluates a pointer plus or minus an integer constant (C90 6.3.6).
 *
 * The integer counts elements, so it is multiplied by the size of what the
 * pointer points to.
 */
static int
eval_pointer_arithmetic(
	struct fe_ctx *ctx,
	const struct fe_expr *expr,
	struct fe_const *value)
{
	const struct fe_expr *pointer;
	const struct fe_expr *count;
	struct fe_const index;
	struct zc_loc loc;
	uint64_t size;
	uint64_t delta;
	int status;

	/* Only a sum or a difference moves a pointer. */
	if (expr->op != FE_P_PLUS && expr->op != FE_P_MINUS)
		return 0;

	/* The pointer is one operand; a sum may have it on either side. */
	pointer = expr->left;
	count = expr->right;
	if (pointer->type->kind != FE_TY_POINTER) {
		pointer = expr->right;
		count = expr->left;
	}

	if (pointer->type->kind != FE_TY_POINTER)
		return 0;

	if (expr->op == FE_P_MINUS && pointer != expr->left)
		return 0;

	/*
	 * A pointer to an array of variable length steps by a size known only at run time.
	 *
	 * Procedure referenced: [C99] 6.6p6 and 6.7.5.2p4 (an address constant
	 * is computed from sizes that are constant; the size of a variable
	 * length array is not).
	 */
	if (pointer->type->base->kind == FE_TY_ARRAY && pointer->type->base->is_vla != 0)
		return 0;

	/* Folds both operands. */
	status = eval_address(ctx, pointer, value);
	if (status != 1)
		return status;

	status = eval_operand(ctx, count, FE_CONST_INITIALIZER, &index);
	if (status != 1)
		return status;

	/* Scales the count by the size of the element. */
	memset(&loc, 0, sizeof(loc));
	size = fe_type_size(ctx, pointer->type->base, &loc);
	delta = index.bits * size;
	if (expr->op == FE_P_MINUS)
		delta = 0 - delta;

	/* Moves the address, or the integer that stands for one. */
	if (value->kind == FE_CONST_INT)
		value->bits += delta;
	else
		value->offset += (int64_t)delta;

	/* The result has the pointer type of the node. */
	value->type = expr->type;

	/* Succeeded: the moved address. */
	return 1;
}

/*
 * Evaluates ?: of pointer type.
 *
 * The condition picks the operand, which has to be an address constant; the
 * other operand has to be one too, but its errors are not reported.
 */
static int
eval_pointer_conditional(
	struct fe_ctx *ctx,
	const struct fe_expr *expr,
	struct fe_const *value)
{
	struct fe_const other;
	const struct fe_expr *chosen;
	const struct fe_expr *skipped;
	int truth;
	int status;

	/* Folds the condition, which is an integral constant expression for this purpose. */
	status = eval_truth(ctx, expr->left, FE_CONST_INITIALIZER, &truth);
	if (status != 1)
		return status;

	/* Picks the operand the condition selects. */
	chosen = expr->right;
	skipped = expr->third;
	if (truth == 0) {
		chosen = expr->third;
		skipped = expr->right;
	}

	/* Folds the operand that gives the value. */
	status = eval(ctx, chosen, FE_CONST_INITIALIZER, value);
	if (status != 1)
		return status;

	/* The other operand must be constant too, but its errors do not count. */
	status = eval_quiet(ctx, skipped, FE_CONST_INITIALIZER, &other);
	if (status == 0)
		return 0;

	/* The result has the pointer type of the node. */
	value->type = expr->type;

	/* Succeeded: the value of the chosen operand. */
	return 1;
}

/*
 * Evaluates a pointer cast to an integral type in an initializer.
 *
 * A fixed address converts like any integer, and so does an offset from a
 * null base, which is how &((struct S *)0)->m gives the offset of m.  The
 * address of an object is a constant only when the integer is as wide as a
 * pointer, and then it stays an address, which the linker fills in; a
 * narrower integer cannot hold it.
 */
static int
eval_address_cast(
	struct fe_ctx *ctx,
	const struct fe_expr *expr,
	struct fe_const *value)
{
	const struct fe_type *target;
	const struct fe_type *target_base;
	struct fe_const inner;
	struct zc_int128 number;
	uint64_t bits;
	unsigned width;
	int is_signed;
	int status;

	target = expr->type;
	target_base = enum_base_type(target);
	width = type_width(ctx, target);
	is_signed = fe_type_is_signed(ctx, target);

	/* Folds the pointer. */
	status = eval_address(ctx, expr->left, &inner);
	if (status != 1)
		return status;

	/* An address that is an offset from a null base is the integer that offset (the old offsetof idiom). */
	if (inner.kind == FE_CONST_ADDRESS && inner.symbol == NULL && inner.string == NULL) {
		inner.kind = FE_CONST_INT;
		inner.bits = (uint64_t)inner.offset;
	}

	/* A fixed address is an integer, cut to the width of the target; a wider one takes it zero-extended. */
	if (inner.kind == FE_CONST_INT) {
		if (target_base->kind == FE_TY_BOOL) {
			bits = 0;
			if (inner.bits != 0)
				bits = 1;

			status = set_int(ctx, value, target, bits);
			return status;
		}

		number.low = inner.bits;
		number.high = 0;
		zc_int128_wrap(&number, width, is_signed);
		status = set_int128(value, target, number);
		return status;
	}

	/* The address of an object is not known until it is linked, so it needs a target that is as wide as a pointer. */
	if (target_base->kind == FE_TY_BOOL)
		return 0;

	if (width != ctx->target->size[ZC_CT_POINTER] * 8)
		return 0;

	/* Succeeded: the address, now of an integral type. */
	*value = inner;
	value->type = target;
	return 1;
}

/* Tells whether a symbol is an object or function that exists for the whole run, so its address is constant. */
static int
has_static_storage(
	const struct fe_symbol *symbol)
{
	/* A function always has an address. */
	if (symbol->kind == FE_SYM_FUNCTION)
		return 1;

	if (symbol->kind != FE_SYM_OBJECT)
		return 0;

	/* A thread-local object has a different address in every thread. */
	if (symbol->is_thread_local != 0)
		return 0;

	/* A parameter lives in the frame of its call. */
	if (symbol->is_param != 0)
		return 0;

	/* An object with linkage is defined for the whole program. */
	if (symbol->linkage != FE_LINK_NONE)
		return 1;

	/* A static object of a block is too. */
	if (symbol->storage == FE_SC_STATIC)
		return 1;

	/* Anything else is automatic. */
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
	struct zc_int128 left,
	struct zc_int128 right,
	struct zc_int128 *result,
	const struct zc_loc *loc)
{
	enum zc_int_status folded;
	unsigned width;
	int is_signed;

	/* Folds at the width and signedness of the type. */
	width = type_width(ctx, type);
	is_signed = fe_type_is_signed(ctx, type);
	folded = zc_int128_binary(op, left, right, width, is_signed, result);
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

/*
 * Folds one floating operation in the type's format.
 *
 * The exact result is rounded to nearest, ties to even, as an IEEE 754
 * machine would at run time.  An overflow or an invalid operation (a
 * division of zero by zero, say) is undefined in C90 (6.3), and the IEEE
 * result, an infinity or a NaN, is what the constant becomes.  Returns 1.
 */
static int
float_operation(
	struct fe_ctx *ctx,
	enum fe_punct op,
	const struct fe_type *type,
	const struct zc_fp *left,
	const struct zc_fp *right,
	struct zc_fp *result,
	const struct zc_loc *loc)
{
	enum zc_fp_format format;

	ZC_UNUSED_PARAMETER(loc);

	format = float_format(ctx, type);

	/* Folds the operator. */
	switch (op) {
	case FE_P_PLUS:
		zc_fp_add(left, right, format, result);
		break;

	case FE_P_MINUS:
		zc_fp_sub(left, right, format, result);
		break;

	case FE_P_STAR:
		zc_fp_mul(left, right, format, result);
		break;

	case FE_P_SLASH:
		zc_fp_div(left, right, format, result);
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "a floating operation that is not + - * /");
		break;
	}

	/* Succeeded: the rounded result. */
	return 1;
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

/* Returns the width of an integral or pointer type in bits (N for a bit-precise type of N bits). */
static unsigned
type_width(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	struct zc_loc loc;
	uint64_t size;

	/*
	 * A bit-precise type wraps at its own width, not at that of its container.
	 *
	 * Values referenced: [C23] 6.2.5p5 (N is the width of _BitInt(N)),
	 * 6.2.6.2 (an unsigned type of width N wraps modulo 2^N).
	 */
	if (type->kind == FE_TY_BITINT || type->kind == FE_TY_UBITINT)
		return type->bit_width;

	/* The size comes from the target; these types always have one, so nothing is reported. */
	memset(&loc, 0, sizeof(loc));
	size = fe_type_size(ctx, type, &loc);

	/* Succeeded: eight bits to the byte. */
	return (unsigned)(size * 8);
}

/*
 * Returns the integer type an enumeration type is compatible with, or the type itself.
 *
 * A conversion to an enumeration whose underlying type is _Bool is a
 * conversion to _Bool ([C23] 6.7.3.3p16).
 */
static const struct fe_type *
enum_base_type(
	const struct fe_type *type)
{
	/* Only an enumeration that records an underlying type has another type behind it. */
	if (type->kind != FE_TY_ENUM)
		return type;

	if (type->record->enum_underlying == NULL)
		return type;

	/* Succeeded: the underlying type. */
	return type->record->enum_underlying;
}

/* Flips the sign of a part of a complex number, a zero or a NaN included. */
static void
negate_fp(
	struct zc_fp *fp)
{
	/* The sign bit is flipped, which turns +0 into -0 and the other way. */
	if (fp->negative == 0)
		fp->negative = 1;
	else
		fp->negative = 0;
}

/* Fills value with a complex constant: its two parts in the format of the part type; returns 1. */
static int
set_complex(
	struct fe_const *value,
	const struct fe_type *type,
	const struct zc_fp *real,
	const struct zc_fp *imag)
{
	/* The real part is in fp and the imaginary part in imag. */
	memset(value, 0, sizeof(*value));
	value->kind = FE_CONST_FLOAT;
	value->type = type;
	value->fp = *real;
	value->imag = *imag;

	/* Succeeded: the constant is filled. */
	return 1;
}

/*
 * Evaluates an operand of a complex expression into its two parts.
 *
 * A complex operand gives both parts; a real operand gives its value as the
 * real part, rounded to format, and +0 as the imaginary part, and
 * *is_complex tells which it was.
 */
static int
eval_complex_operand(
	struct fe_ctx *ctx,
	const struct fe_expr *expr,
	enum fe_const_context context,
	enum zc_fp_format format,
	struct zc_fp *real,
	struct zc_fp *imag,
	int *is_complex)
{
	struct fe_const constant;
	const struct fe_type *part;
	enum zc_fp_format source_format;
	int is_integer;
	int is_signed;
	int status;

	*is_complex = fe_type_is_complex(expr->type);
	memset(imag, 0, sizeof(*imag));
	imag->kind = ZC_FP_ZERO;

	/* A complex operand is folded as a complex expression. */
	if (*is_complex != 0) {
		status = eval(ctx, expr, context, &constant);
		if (status != 1)
			return status;

		/* Each part is converted to the part format asked for. */
		part = fe_type_complex_part(ctx, expr->type);
		source_format = float_format(ctx, part);
		*real = constant.fp;
		*imag = constant.imag;
		zc_fp_convert(real, source_format, format);
		zc_fp_convert(imag, source_format, format);
		return 1;
	}

	/* An integer operand becomes the nearest value of the part format. */
	is_integer = fe_type_is_integer(expr->type);
	if (is_integer != 0) {
		status = eval_operand(ctx, expr, context, &constant);
		if (status != 1)
			return status;

		is_signed = fe_type_is_signed(ctx, expr->type);
		zc_fp_from_int128(const_int128(&constant), is_signed, format, real);
		return 1;
	}

	/* A floating operand is converted to the part format. */
	status = eval_float_operand(ctx, expr, context, &constant);
	if (status != 1)
		return status;

	source_format = float_format(ctx, expr->type);
	*real = constant.fp;
	zc_fp_convert(real, source_format, format);

	/* Succeeded: the parts of the operand. */
	return 1;
}

/*
 * Folds z op w for + - * / with the same formulas as the code generator, each
 * step rounded to the format of the part type.
 *
 * Procedure referenced: [C99] 6.5.5 and 6.5.6 (the usual mathematical
 * formulas; Annex G's treatment of infinities is not supported).
 */
static void
complex_fold(
	struct fe_ctx *ctx,
	enum fe_punct op,
	const struct fe_type *part,
	int left_complex,
	int right_complex,
	const struct zc_fp *a,
	const struct zc_fp *b,
	const struct zc_fp *c,
	const struct zc_fp *d,
	struct zc_fp *real,
	struct zc_fp *imag,
	const struct zc_loc *loc)
{
	struct zc_fp first;
	struct zc_fp second;
	struct zc_fp denominator;
	struct zc_fp numerator;

	/* z + w and z - w. */
	if (op == FE_P_PLUS || op == FE_P_MINUS) {
		float_operation(ctx, op, part, a, c, real, loc);
		if (left_complex != 0 && right_complex != 0) {
			/* Both parts are combined one by one. */
			float_operation(ctx, op, part, b, d, imag, loc);
		} else if (left_complex != 0) {
			/* A real right operand leaves the imaginary part alone. */
			*imag = *b;
		} else if (op == FE_P_PLUS) {
			/* A real left operand leaves the imaginary part of the right one alone. */
			*imag = *d;
		} else {
			/* r - (c + di) has the imaginary part -d. */
			*imag = *d;
			negate_fp(imag);
		}

		return;
	}

	/* z * w. */
	if (op == FE_P_STAR) {
		if (left_complex != 0 && right_complex != 0) {
			/* (ac - bd) + (ad + bc)i. */
			float_operation(ctx, FE_P_STAR, part, a, c, &first, loc);
			float_operation(ctx, FE_P_STAR, part, b, d, &second, loc);
			float_operation(ctx, FE_P_MINUS, part, &first, &second, real, loc);
			float_operation(ctx, FE_P_STAR, part, a, d, &first, loc);
			float_operation(ctx, FE_P_STAR, part, b, c, &second, loc);
			float_operation(ctx, FE_P_PLUS, part, &first, &second, imag, loc);
		} else if (left_complex != 0) {
			/* (a + bi) r scales both parts by r. */
			float_operation(ctx, FE_P_STAR, part, a, c, real, loc);
			float_operation(ctx, FE_P_STAR, part, b, c, imag, loc);
		} else {
			/* r (c + di) scales both parts by r. */
			float_operation(ctx, FE_P_STAR, part, a, c, real, loc);
			float_operation(ctx, FE_P_STAR, part, a, d, imag, loc);
		}

		return;
	}

	/* z / r divides both parts by r. */
	if (right_complex == 0) {
		float_operation(ctx, FE_P_SLASH, part, a, c, real, loc);
		float_operation(ctx, FE_P_SLASH, part, b, c, imag, loc);
		return;
	}

	/* The denominator of a division by c + di is cc + dd. */
	float_operation(ctx, FE_P_STAR, part, c, c, &first, loc);
	float_operation(ctx, FE_P_STAR, part, d, d, &second, loc);
	float_operation(ctx, FE_P_PLUS, part, &first, &second, &denominator, loc);

	if (left_complex != 0) {
		/* ((ac + bd) / (cc + dd)) + ((bc - ad) / (cc + dd))i. */
		float_operation(ctx, FE_P_STAR, part, a, c, &first, loc);
		float_operation(ctx, FE_P_STAR, part, b, d, &second, loc);
		float_operation(ctx, FE_P_PLUS, part, &first, &second, &numerator, loc);
		float_operation(ctx, FE_P_SLASH, part, &numerator, &denominator, real, loc);
		float_operation(ctx, FE_P_STAR, part, b, c, &first, loc);
		float_operation(ctx, FE_P_STAR, part, a, d, &second, loc);
		float_operation(ctx, FE_P_MINUS, part, &first, &second, &numerator, loc);
		float_operation(ctx, FE_P_SLASH, part, &numerator, &denominator, imag, loc);
	} else {
		/* ((rc) / (cc + dd)) + ((-rd) / (cc + dd))i. */
		float_operation(ctx, FE_P_STAR, part, a, c, &numerator, loc);
		float_operation(ctx, FE_P_SLASH, part, &numerator, &denominator, real, loc);
		float_operation(ctx, FE_P_STAR, part, a, d, &numerator, loc);
		negate_fp(&numerator);
		float_operation(ctx, FE_P_SLASH, part, &numerator, &denominator, imag, loc);
	}
}

/* Evaluates + - * / of complex operands, either of which may be real. */
static int
eval_complex_binary(
	struct fe_ctx *ctx,
	const struct fe_expr *expr,
	enum fe_const_context context,
	struct fe_const *value)
{
	struct zc_fp a;
	struct zc_fp b;
	struct zc_fp c;
	struct zc_fp d;
	struct zc_fp real;
	struct zc_fp imag;
	const struct fe_type *part;
	enum zc_fp_format format;
	int left_complex;
	int right_complex;
	int status;

	/* Only the four arithmetic operators give a complex result. */
	if (expr->op != FE_P_PLUS &&
	    expr->op != FE_P_MINUS &&
	    expr->op != FE_P_STAR &&
	    expr->op != FE_P_SLASH)
		return 0;

	part = fe_type_complex_part(ctx, expr->type);
	format = float_format(ctx, part);

	/* Folds both operands into their parts. */
	status = eval_complex_operand(ctx, expr->left, context, format, &a, &b, &left_complex);
	if (status != 1)
		return status;

	status = eval_complex_operand(ctx, expr->right, context, format, &c, &d, &right_complex);
	if (status != 1)
		return status;

	/* Applies the formulas of the operator. */
	complex_fold(ctx, expr->op, part, left_complex, right_complex, &a, &b, &c, &d, &real, &imag, &expr->loc);
	status = set_complex(value, expr->type, &real, &imag);

	/* Succeeded: the folded complex number. */
	return status;
}

/*
 * Evaluates a complex constant expression (C99 6.6 paragraph 8).
 *
 * A complex constant is a conversion of a real or a complex constant, a call
 * of the builtin that makes a complex number from its two parts, a unary sign,
 * a conjugate (~), or a sum, difference, product or quotient of constants.  The real part is
 * left in fp and the imaginary part in imag, each rounded to the format of
 * the part type.
 *
 * Values referenced: [C99] 6.3.1.6, 6.3.1.7 paragraph 1, 6.6 paragraph 8.
 */
static int
eval_complex(
	struct fe_ctx *ctx,
	const struct fe_expr *expr,
	enum fe_const_context context,
	struct fe_const *value)
{
	struct fe_const real_constant;
	struct fe_const imag_constant;
	struct zc_fp real;
	struct zc_fp imag;
	const struct fe_type *part;
	enum zc_fp_format format;
	int is_complex;
	int status;

	/* A complex value is never an integral constant. */
	if (context == FE_CONST_INTEGRAL)
		return 0;

	part = fe_type_complex_part(ctx, expr->type);
	format = float_format(ctx, part);

	/* Folds the node by its kind. */
	status = 0;
	switch (expr->kind) {
	case FE_E_BUILTIN_CALL:
		/* The call that builds a number from its two parts has two constant parts. */
		if (expr->builtin != FE_BUILTIN_COMPLEX)
			return 0;

		status = eval_float_operand(ctx, expr->args[0], context, &real_constant);
		if (status != 1)
			return status;

		status = eval_float_operand(ctx, expr->args[1], context, &imag_constant);
		if (status != 1)
			return status;

		real = real_constant.fp;
		imag = imag_constant.fp;
		zc_fp_round(&real, format);
		zc_fp_round(&imag, format);
		status = set_complex(value, expr->type, &real, &imag);
		break;

	case FE_E_CAST:
	case FE_E_CONVERT:
		/* A complex part keeps its value in the new format; a real value gets the imaginary part +0. */
		status = eval_complex_operand(ctx, expr->left, context, format, &real, &imag, &is_complex);
		if (status != 1)
			return status;

		zc_fp_round(&real, format);
		zc_fp_round(&imag, format);
		status = set_complex(value, expr->type, &real, &imag);
		break;

	case FE_E_POS:
	case FE_E_NEG:
	case FE_E_BITNOT:
		/* The sign operators act on both parts, the conjugate on the imaginary part alone. */
		status = eval_complex_operand(ctx, expr->left, context, format, &real, &imag, &is_complex);
		if (status != 1)
			return status;

		if (expr->kind == FE_E_NEG)
			negate_fp(&real);
		if (expr->kind != FE_E_POS)
			negate_fp(&imag);

		status = set_complex(value, expr->type, &real, &imag);
		break;

	case FE_E_BINARY:
		status = eval_complex_binary(ctx, expr, context, value);
		break;

	default:
		/* A name, a call, an assignment and the rest are not constants. */
		status = 0;
		break;
	}

	/* Reports what the node folded to. */
	return status;
}

/*
 * Evaluates a named constant (a constexpr object or a member of one): 1 with value, 0 when it is none, -1 after a diagnostic.
 *
 * The value is read from the initializer the object was checked with: the
 * store at the offset of the part that is named, or zero where the
 * initializer stores nothing.  A structure or union constant is not a value
 * but the base of a member access, so it is none here.
 *
 * Procedure referenced: [C23] 6.6p7 (a constexpr object, and a member
 * access to a structure or union constant, even recursively, is a named
 * constant with the type and value of the declared object), 6.6p6 (the same
 * for a compound literal with constexpr), 6.6p16 (a member of a union
 * constant is accessed only when it is the one the initializer set).
 */
static int
eval_named_constant(
	struct fe_ctx *ctx,
	const struct fe_expr *expr,
	struct fe_const *value)
{
	const struct fe_init *init;
	const struct fe_init_item *item;
	const struct fe_member *bitfield;
	const struct fe_type *type;
	struct zc_fp zero;
	uint64_t offset;
	uint64_t bits;
	unsigned width;
	int is_signed;
	int is_complex;
	int status;

	/* Finds the object and the offset the expression names, if it is a named constant at all. */
	status = locate_named_part(ctx, expr, &init, &offset);
	if (status != 1)
		return status;

	/* A structure, a union and an array are not values. */
	type = expr->type->unqualified;
	if (type->kind == FE_TY_STRUCT || type->kind == FE_TY_UNION || type->kind == FE_TY_ARRAY)
		return 0;

	/* A bit-field is told apart from the other members that share its storage unit. */
	bitfield = NULL;
	if (expr->kind == FE_E_MEMBER && expr->is_bitfield != 0)
		bitfield = expr->member;

	/* A part the initializer does not store is zero. */
	item = find_part_item(init, offset, bitfield);
	if (item == NULL) {
		memset(&zero, 0, sizeof(zero));
		if (type->kind == FE_TY_FLOAT || type->kind == FE_TY_DOUBLE || type->kind == FE_TY_LDOUBLE) {
			status = set_float(value, type, &zero);
			return status;
		}

		is_complex = fe_type_is_complex(type);
		if (is_complex != 0) {
			status = set_complex(value, type, &zero, &zero);
			return status;
		}

		status = set_int(ctx, value, type, 0);
		return status;
	}

	/* The stored value is a constant that the checks of the declaration have folded already. */
	status = fe_const_eval(ctx, item->value, FE_CONST_INITIALIZER, value);
	if (status != 1)
		return status;

	/* A bit-field is the bits of its field, extended by the signedness of its type. */
	if (bitfield != NULL && value->kind == FE_CONST_INT) {
		width = bitfield->bit_width;
		is_signed = fe_type_bitfield_signed(ctx, type);
		bits = zc_int_wrap(value->bits, width, is_signed);
		bits = zc_int_wrap(bits, type_width(ctx, type), is_signed);
		value->bits = bits;
		value->bits_high = extension_high(ctx, type, bits);
	}

	/* The constant has the type of the expression that named it. */
	value->type = type;

	/* Succeeded: the value of the named constant. */
	return 1;
}

/*
 * Finds the initializer and the offset of the part a named constant stands for: 1 when expr is one, 0 when it is none, -1 after a diagnostic.
 *
 * Procedure referenced: [C23] 6.6p7 and p15 (the member-access . operator
 * may be applied to a named constant of structure or union type, even
 * recursively), p16 (the member of a union constant that is accessed is
 * the one the initializer sets).
 */
static int
locate_named_part(
	struct fe_ctx *ctx,
	const struct fe_expr *expr,
	const struct fe_init **init,
	uint64_t *offset)
{
	const struct fe_symbol *object;
	const struct fe_type *left_type;
	uint64_t base;
	int is_set;
	int status;

	/* The name of a constexpr object stands for the whole object. */
	if (expr->kind == FE_E_IDENT) {
		object = expr->symbol;
		if (object == NULL || object->is_constexpr == 0 || object->constexpr_init == NULL)
			return 0;

		*init = object->constexpr_init;
		*offset = 0;
		return 1;
	}

	/* Nothing but a member access can name a part of a constant. */
	if (expr->kind != FE_E_MEMBER || expr->member == NULL || expr->left->type == NULL)
		return 0;

	/* The structure or union has to be a constant itself. */
	status = locate_named_part(ctx, expr->left, init, &base);
	if (status != 1)
		return status;

	/* Only the member that the initializer of a union set can be accessed. */
	left_type = expr->left->type->unqualified;
	if (left_type->kind == FE_TY_UNION) {
		is_set = union_member_is_set(ctx, *init, base, left_type, expr->member);
		if (is_set == 0) {
			if (quiet_depth == 0)
				zc_error(ctx->diag, &expr->loc, "member '%s' of a union constant is not the one its initializer sets", expr->member_name);

			return -1;
		}
	}

	/* The offset of a member is from the start of its record, through the anonymous members it sits in. */
	*offset = base + expr->member_offset;

	/* Succeeded: the part of the constant. */
	return 1;
}

/*
 * Finds the store of an initializer at offset, for the bit-field when one is given: the item, or NULL when the initializer stores nothing there.
 */
static const struct fe_init_item *
find_part_item(
	const struct fe_init *init,
	uint64_t offset,
	const struct fe_member *bitfield)
{
	const struct fe_init_item *item;
	unsigned index;

	/* Looks at every store; the stores are in offset order and no two overlap. */
	for (index = 0; index < init->item_count; index++) {
		item = &init->items[index];
		if (item->offset != offset)
			continue;

		/* A bit-field is the store with its bits; any other member is a whole store. */
		if (bitfield != NULL) {
			if (item->bit_width == bitfield->bit_width && item->bit_offset == bitfield->bit_offset)
				return item;

			continue;
		}

		if (item->bit_width == 0)
			return item;
	}

	/* Nothing is stored there. */
	return NULL;
}

/*
 * Tells whether the initializer of a union constant set the member: 1 or 0.
 *
 * The union is at union_offset in the object.  A union that was given no
 * value has its first member set to zero; otherwise the member is the one
 * whose type the first store of the union has, or, for a structure or union
 * member, the one that holds every store.
 *
 * Procedure referenced: [C23] 6.6p16 (the accessed member shall be the same
 * as the member that is initialized by the union constant's initializer),
 * 6.7.11 (a union is initialized through its first named member by default).
 */
static int
union_member_is_set(
	struct fe_ctx *ctx,
	const struct fe_init *init,
	uint64_t union_offset,
	const struct fe_type *union_type,
	const struct fe_member *member)
{
	const struct fe_init_item *item;
	const struct fe_member *bitfield;
	struct zc_loc loc;
	uint64_t union_size;
	uint64_t member_size;
	uint64_t member_offset;
	unsigned index;
	unsigned count;
	int same;

	memset(&loc, 0, sizeof(loc));
	union_size = fe_type_size(ctx, union_type, &loc);
	member_size = fe_type_size(ctx, member->type, &loc);
	member_offset = union_offset + member->offset;

	/* Counts the stores that fall in the union. */
	count = 0;
	for (index = 0; index < init->item_count; index++) {
		item = &init->items[index];
		if (item->offset >= union_offset && item->offset < union_offset + union_size)
			count++;
	}

	/* A union with no store holds zero in its first member. */
	if (count == 0) {
		if (member == &union_type->record->members[0])
			return 1;

		return 0;
	}

	/* A scalar member is the one set when its type is the type of the store at its offset. */
	if (member->type->kind != FE_TY_STRUCT && member->type->kind != FE_TY_UNION && member->type->kind != FE_TY_ARRAY) {
		bitfield = NULL;
		if (member->is_bitfield != 0)
			bitfield = member;

		item = find_part_item(init, member_offset, bitfield);
		if (item == NULL)
			return 0;

		same = fe_type_compatible_unqualified(item->type, member->type);
		return same;
	}

	/* An aggregate member is the one set when it holds every store the union has. */
	for (index = 0; index < init->item_count; index++) {
		item = &init->items[index];
		if (item->offset < union_offset || item->offset >= union_offset + union_size)
			continue;

		if (item->offset < member_offset || item->offset >= member_offset + member_size)
			return 0;
	}

	/* Every store is inside the member. */
	return 1;
}

/*
 * Tells whether expr names a constexpr object, is a compound literal constant, or is a member access to one: 1 or 0.
 *
 * Nothing is evaluated and nothing is reported.
 *
 * Procedure referenced: [C23] 6.6p6 and p7 (compound literal constants and
 * named constants, with the member access . applied to either).
 */
static int
is_named_constant_node(
	const struct fe_expr *expr)
{
	const struct fe_symbol *object;
	int is_named;

	/* An identifier of a constexpr object. */
	if (expr->kind == FE_E_IDENT) {
		object = expr->symbol;
		if (object != NULL && object->is_constexpr != 0 && object->constexpr_init != NULL)
			return 1;

		return 0;
	}

	/* A member access is named when the structure or union it reads is. */
	if (expr->kind == FE_E_MEMBER) {
		is_named = is_named_constant_node(expr->left);
		return is_named;
	}

	/* Nothing else is. */
	return 0;
}
