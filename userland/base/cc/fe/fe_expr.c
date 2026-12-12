/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Expression syntax (C90 6.3): precedence climbing over the binary
 * operators, casts, unary and postfix expressions, the va_* and offsetof
 * builtins, and an S-expression dump for tests.  Typing is left to the
 * semantic checks.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"

ZC_STUB_STATIC static struct fe_expr *parse_binary(struct fe_ctx *ctx, unsigned min_level);
ZC_STUB_STATIC static unsigned binary_level(enum fe_punct punct);
ZC_STUB_STATIC static struct fe_expr *parse_cast(struct fe_ctx *ctx);
ZC_STUB_STATIC static struct fe_expr *parse_unary(struct fe_ctx *ctx);
ZC_STUB_STATIC static struct fe_expr *parse_postfix(struct fe_ctx *ctx);
ZC_STUB_STATIC static struct fe_expr *parse_primary(struct fe_ctx *ctx);
ZC_STUB_STATIC static struct fe_expr *parse_arguments(struct fe_ctx *ctx, struct fe_expr *callee);
ZC_STUB_STATIC static struct fe_expr *parse_va_builtin(struct fe_ctx *ctx, enum fe_keyword keyword);
ZC_STUB_STATIC static struct fe_expr *parse_offsetof(struct fe_ctx *ctx);
ZC_STUB_STATIC static enum fe_punct compound_operator(enum fe_punct punct);
ZC_STUB_STATIC static void dump_expr(const struct fe_expr *expr, struct zc_buf *out);
ZC_STUB_STATIC static struct fe_expr *parse_compound_literal(struct fe_ctx *ctx, const struct fe_type *type, const struct zc_loc *loc);
ZC_STUB_STATIC static struct fe_expr *parse_generic(struct fe_ctx *ctx);
ZC_STUB_STATIC static struct fe_expr *parse_alignof(struct fe_ctx *ctx);

/*
 * 6.3.17 expression (comma).
 */
struct fe_expr *
fe_parse_expression(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return NULL;
}

/*
 * 6.3.16 assignment-expression.
 */
struct fe_expr *
fe_parse_assignment(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return NULL;
}

/*
 * 6.4 constant-expression syntax.
 */
struct fe_expr *
fe_parse_conditional(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return NULL;
}

/*
 * Returns a new zero-filled expression node (arena).
 */
struct fe_expr *
fe_expr_new(
	struct fe_ctx *ctx,
	enum fe_expr_kind kind,
	const struct zc_loc *loc)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(kind);
	ZC_UNUSED_PARAMETER(loc);

	ZC_STUB();
	return NULL;
}

/*
 * S-expression for tests and -dump.
 */
void
fe_expr_dump(
	const struct fe_expr *expr,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Precedence climbing over levels 1..10. */
ZC_STUB_STATIC static struct fe_expr *
parse_binary(
	struct fe_ctx *ctx,
	unsigned min_level)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(min_level);

	ZC_STUB();
	return NULL;
}

/* 0 when not a binary operator. */
ZC_STUB_STATIC static unsigned
binary_level(
	enum fe_punct punct)
{
	ZC_UNUSED_PARAMETER(punct);

	ZC_STUB();
	return 0;
}

/* 6.3.4. */
ZC_STUB_STATIC static struct fe_expr *
parse_cast(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return NULL;
}

/* 6.3.3. */
ZC_STUB_STATIC static struct fe_expr *
parse_unary(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return NULL;
}

/* 6.3.2. */
ZC_STUB_STATIC static struct fe_expr *
parse_postfix(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return NULL;
}

/* 6.3.1. */
ZC_STUB_STATIC static struct fe_expr *
parse_primary(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return NULL;
}

/* Parses the argument list of a call. */
ZC_STUB_STATIC static struct fe_expr *
parse_arguments(
	struct fe_ctx *ctx,
	struct fe_expr *callee)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(callee);

	ZC_STUB();
	return NULL;
}

/* Parses __builtin_va_start, va_arg, va_end or va_copy. */
ZC_STUB_STATIC static struct fe_expr *
parse_va_builtin(
	struct fe_ctx *ctx,
	enum fe_keyword keyword)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(keyword);

	ZC_STUB();
	return NULL;
}

/* Parses __builtin_offsetof(type, designator) */
ZC_STUB_STATIC static struct fe_expr *
parse_offsetof(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return NULL;
}

/* FE_P_ADD_ASSIGN -> FE_P_PLUS, ... */
ZC_STUB_STATIC static enum fe_punct
compound_operator(
	enum fe_punct punct)
{
	ZC_UNUSED_PARAMETER(punct);

	ZC_STUB();
	return FE_P_NONE;
}

/* Writes one expression as an S-expression. */
ZC_STUB_STATIC static void
dump_expr(
	const struct fe_expr *expr,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Parses a compound literal's initializer (C99 6.5.2.5) */
ZC_STUB_STATIC static struct fe_expr *
parse_compound_literal(
	struct fe_ctx *ctx,
	const struct fe_type *type,
	const struct zc_loc *loc)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(loc);

	ZC_STUB();
	return NULL;
}

/* Parses a _Generic selection (C11 6.5.1.1) */
ZC_STUB_STATIC static struct fe_expr *
parse_generic(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return NULL;
}

/* Parses _Alignof(type) (C11 6.5.3.4) */
ZC_STUB_STATIC static struct fe_expr *
parse_alignof(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return NULL;
}
