/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Semantic checks of expressions (C90 6.2, 6.3): types, lvalues, the
 * implicit conversions as explicit nodes, the constraints of every
 * operator, calls with and without prototypes, and null pointer constants.
 *
 * Typing works bottom-up over one full expression at a time.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"

ZC_STUB_STATIC static struct fe_expr *sema_ident(struct fe_ctx *ctx, struct fe_expr *expr, int is_callee);
ZC_STUB_STATIC static struct fe_expr *sema_constant(struct fe_ctx *ctx, struct fe_expr *expr);
ZC_STUB_STATIC static struct fe_expr *sema_call(struct fe_ctx *ctx, struct fe_expr *expr);
ZC_STUB_STATIC static struct fe_expr *sema_index(struct fe_ctx *ctx, struct fe_expr *expr);
ZC_STUB_STATIC static struct fe_expr *sema_member(struct fe_ctx *ctx, struct fe_expr *expr);
ZC_STUB_STATIC static struct fe_expr *sema_incdec(struct fe_ctx *ctx, struct fe_expr *expr);
ZC_STUB_STATIC static struct fe_expr *sema_unary(struct fe_ctx *ctx, struct fe_expr *expr);
ZC_STUB_STATIC static struct fe_expr *sema_sizeof(struct fe_ctx *ctx, struct fe_expr *expr);
ZC_STUB_STATIC static struct fe_expr *sema_cast(struct fe_ctx *ctx, struct fe_expr *expr);
ZC_STUB_STATIC static struct fe_expr *sema_binary(struct fe_ctx *ctx, struct fe_expr *expr);
ZC_STUB_STATIC static struct fe_expr *sema_additive(struct fe_ctx *ctx, struct fe_expr *expr);
ZC_STUB_STATIC static struct fe_expr *sema_shift(struct fe_ctx *ctx, struct fe_expr *expr);
ZC_STUB_STATIC static struct fe_expr *sema_relational(struct fe_ctx *ctx, struct fe_expr *expr);
ZC_STUB_STATIC static struct fe_expr *sema_equality(struct fe_ctx *ctx, struct fe_expr *expr);
ZC_STUB_STATIC static struct fe_expr *sema_logical(struct fe_ctx *ctx, struct fe_expr *expr);
ZC_STUB_STATIC static struct fe_expr *sema_conditional(struct fe_ctx *ctx, struct fe_expr *expr);
ZC_STUB_STATIC static struct fe_expr *sema_assign(struct fe_ctx *ctx, struct fe_expr *expr);
ZC_STUB_STATIC static struct fe_expr *sema_compound_assign(struct fe_ctx *ctx, struct fe_expr *expr);
ZC_STUB_STATIC static struct fe_expr *sema_comma(struct fe_ctx *ctx, struct fe_expr *expr);
ZC_STUB_STATIC static struct fe_expr *sema_va(struct fe_ctx *ctx, struct fe_expr *expr);
ZC_STUB_STATIC static struct fe_expr *sema_offsetof(struct fe_ctx *ctx, struct fe_expr *expr);
ZC_STUB_STATIC static struct fe_expr *arith_convert(struct fe_ctx *ctx, struct fe_expr *expr, const struct fe_type *type);
ZC_STUB_STATIC static const struct fe_type *bitfield_promoted(struct fe_ctx *ctx, const struct fe_expr *expr);
ZC_STUB_STATIC static int pointers_compatible_ignoring_quals(const struct fe_type *left, const struct fe_type *right);
ZC_STUB_STATIC static int qualifiers_contain(unsigned outer, unsigned inner);
ZC_STUB_STATIC static void mark_address_taken(struct fe_expr *expr);
ZC_STUB_STATIC static const struct fe_type *implicit_function_type(struct fe_ctx *ctx);
ZC_STUB_STATIC static struct fe_expr *sema_compound_literal(struct fe_ctx *ctx, struct fe_expr *expr);
ZC_STUB_STATIC static struct fe_expr *sema_generic(struct fe_ctx *ctx, struct fe_expr *expr);
ZC_STUB_STATIC static struct fe_expr *sema_alignof(struct fe_ctx *ctx, struct fe_expr *expr);
ZC_STUB_STATIC static struct fe_expr *sema_func_name(struct fe_ctx *ctx, struct fe_expr *expr);
ZC_STUB_STATIC static struct fe_expr *sema_complex_arith(struct fe_ctx *ctx, struct fe_expr *expr);
ZC_STUB_STATIC static struct fe_expr *sema_atomic_operand(struct fe_ctx *ctx, struct fe_expr *expr);
ZC_STUB_STATIC static struct fe_expr *sema_sizeof_vla(struct fe_ctx *ctx, struct fe_expr *expr);

/*
 * Types a whole tree; calls options->test_hook.
 */
struct fe_expr *
fe_sema_full_expr(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return NULL;
}

/*
 * Types one node after its operands.
 */
struct fe_expr *
fe_sema_expr(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return NULL;
}

/*
 * Lvalue conversion, array/function decay (6.2.2.1).
 */
struct fe_expr *
fe_sema_rvalue(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return NULL;
}

/*
 * CONVERT node when the unqualified types differ.
 */
struct fe_expr *
fe_sema_convert(
	struct fe_ctx *ctx,
	struct fe_expr *expr,
	const struct fe_type *type)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return NULL;
}

/*
 * 6.3.16.1 constraints.
 */
struct fe_expr *
fe_sema_assign_convert(
	struct fe_ctx *ctx,
	struct fe_expr *expr,
	const struct fe_type *type,
	const char *context)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(context);

	ZC_STUB();
	return NULL;
}

/*
 * Scalar controlling expression (6.6.4.1, 6.6.5).
 */
struct fe_expr *
fe_sema_condition(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return NULL;
}

/*
 * 6.2.2.3.
 */
int
fe_is_null_pointer_constant(
	struct fe_ctx *ctx,
	const struct fe_expr *expr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return 0;
}

/*
 * 6.2.2.1.
 */
int
fe_is_modifiable_lvalue(
	const struct fe_expr *expr)
{
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return 0;
}

/*
 * An int 0 node to continue after an error.
 */
struct fe_expr *
fe_sema_error(
	struct fe_ctx *ctx,
	const struct zc_loc *loc)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(loc);

	ZC_STUB();
	return NULL;
}

/* Types an identifier, declaring a function implicitly when called. */
ZC_STUB_STATIC static struct fe_expr *
sema_ident(
	struct fe_ctx *ctx,
	struct fe_expr *expr,
	int is_callee)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(is_callee);

	ZC_STUB();
	return NULL;
}

/* Types a constant. */
ZC_STUB_STATIC static struct fe_expr *
sema_constant(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return NULL;
}

/* Types a call: arguments converted as by prototype or default promotions (C90 6.3.2.2) */
ZC_STUB_STATIC static struct fe_expr *
sema_call(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return NULL;
}

/* Types a subscript as the dereference of a sum. */
ZC_STUB_STATIC static struct fe_expr *
sema_index(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return NULL;
}

/* Types a member access with . or ->. */
ZC_STUB_STATIC static struct fe_expr *
sema_member(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return NULL;
}

/* Types prefix and postfix increment and decrement. */
ZC_STUB_STATIC static struct fe_expr *
sema_incdec(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return NULL;
}

/* Types the unary operators & * + - ~ ! */
ZC_STUB_STATIC static struct fe_expr *
sema_unary(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return NULL;
}

/* Types sizeof and folds it to a constant. */
ZC_STUB_STATIC static struct fe_expr *
sema_sizeof(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return NULL;
}

/* Types a cast and checks it (C90 6.3.4) */
ZC_STUB_STATIC static struct fe_expr *
sema_cast(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return NULL;
}

/* Types a multiplicative or bitwise binary operator. */
ZC_STUB_STATIC static struct fe_expr *
sema_binary(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return NULL;
}

/* Types addition and subtraction, with pointer arithmetic. */
ZC_STUB_STATIC static struct fe_expr *
sema_additive(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return NULL;
}

/* Types a shift (C90 6.3.7) */
ZC_STUB_STATIC static struct fe_expr *
sema_shift(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return NULL;
}

/* Types a relational operator. */
ZC_STUB_STATIC static struct fe_expr *
sema_relational(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return NULL;
}

/* Types an equality operator. */
ZC_STUB_STATIC static struct fe_expr *
sema_equality(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return NULL;
}

/* Types && and ||. */
ZC_STUB_STATIC static struct fe_expr *
sema_logical(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return NULL;
}

/* Types a conditional expression (C90 6.3.15) */
ZC_STUB_STATIC static struct fe_expr *
sema_conditional(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return NULL;
}

/* Types a simple assignment (C90 6.3.16.1) */
ZC_STUB_STATIC static struct fe_expr *
sema_assign(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return NULL;
}

/* Types a compound assignment. */
ZC_STUB_STATIC static struct fe_expr *
sema_compound_assign(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return NULL;
}

/* Types a comma expression. */
ZC_STUB_STATIC static struct fe_expr *
sema_comma(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return NULL;
}

/* Types the va_* builtins. */
ZC_STUB_STATIC static struct fe_expr *
sema_va(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return NULL;
}

/* Types and folds __builtin_offsetof. */
ZC_STUB_STATIC static struct fe_expr *
sema_offsetof(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return NULL;
}

/* Promoted/usual operand conversion. */
ZC_STUB_STATIC static struct fe_expr *
arith_convert(
	struct fe_ctx *ctx,
	struct fe_expr *expr,
	const struct fe_type *type)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return NULL;
}

/* Returns the promoted type of a bit-field operand. */
ZC_STUB_STATIC static const struct fe_type *
bitfield_promoted(
	struct fe_ctx *ctx,
	const struct fe_expr *expr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return NULL;
}

/* Tells whether two pointer types point to compatible types, qualifiers aside. */
ZC_STUB_STATIC static int
pointers_compatible_ignoring_quals(
	const struct fe_type *left,
	const struct fe_type *right)
{
	ZC_UNUSED_PARAMETER(left);
	ZC_UNUSED_PARAMETER(right);

	ZC_STUB();
	return 0;
}

/* Tells whether outer has every qualifier of inner. */
ZC_STUB_STATIC static int
qualifiers_contain(
	unsigned outer,
	unsigned inner)
{
	ZC_UNUSED_PARAMETER(outer);
	ZC_UNUSED_PARAMETER(inner);

	ZC_STUB();
	return 0;
}

/* Marks the object an expression designates as having its address taken. */
ZC_STUB_STATIC static void
mark_address_taken(
	struct fe_expr *expr)
{
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
}

/* Function() returning int. */
ZC_STUB_STATIC static const struct fe_type *
implicit_function_type(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return NULL;
}

/* Types a compound literal (C99 6.5.2.5) */
ZC_STUB_STATIC static struct fe_expr *
sema_compound_literal(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return NULL;
}

/* Selects a _Generic association (C11 6.5.1.1) */
ZC_STUB_STATIC static struct fe_expr *
sema_generic(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return NULL;
}

/* Types and folds _Alignof. */
ZC_STUB_STATIC static struct fe_expr *
sema_alignof(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return NULL;
}

/* Types __func__ (C99 6.4.2.2) */
ZC_STUB_STATIC static struct fe_expr *
sema_func_name(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return NULL;
}

/* Types arithmetic on complex operands (C99 6.3.1.8) */
ZC_STUB_STATIC static struct fe_expr *
sema_complex_arith(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return NULL;
}

/* Types an operand of atomic type (C11 6.5.16.2) */
ZC_STUB_STATIC static struct fe_expr *
sema_atomic_operand(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return NULL;
}

/* Types sizeof of a variable length array, evaluated at run time. */
ZC_STUB_STATIC static struct fe_expr *
sema_sizeof_vla(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return NULL;
}
