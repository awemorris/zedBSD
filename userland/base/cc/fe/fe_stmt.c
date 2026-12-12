/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Statement syntax (C90 6.6) and function bodies: compound statements with
 * their declarations, selection, iteration and jumps, labels and the case
 * list of each switch, with the constraint checks that need the context
 * (break outside a loop, duplicate case values, undefined labels).
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"

ZC_STUB_STATIC static struct fe_stmt *parse_if(struct fe_ctx *ctx);
ZC_STUB_STATIC static struct fe_stmt *parse_switch(struct fe_ctx *ctx);
ZC_STUB_STATIC static struct fe_stmt *parse_while(struct fe_ctx *ctx);
ZC_STUB_STATIC static struct fe_stmt *parse_do(struct fe_ctx *ctx);
ZC_STUB_STATIC static struct fe_stmt *parse_for(struct fe_ctx *ctx);
ZC_STUB_STATIC static struct fe_stmt *parse_jump(struct fe_ctx *ctx);
ZC_STUB_STATIC static struct fe_stmt *parse_labeled(struct fe_ctx *ctx);
ZC_STUB_STATIC static struct fe_stmt *parse_expression_statement(struct fe_ctx *ctx);
ZC_STUB_STATIC static struct fe_expr *full_expression(struct fe_ctx *ctx, struct fe_expr *expr);
ZC_STUB_STATIC static int check_case_duplicates(struct fe_ctx *ctx, struct fe_switch_info *info);
ZC_STUB_STATIC static void skip_statement(struct fe_ctx *ctx);
ZC_STUB_STATIC static void dump_stmt(const struct fe_stmt *stmt, unsigned depth, struct zc_buf *out);
ZC_STUB_STATIC static int parse_block_item_c99(struct fe_ctx *ctx, struct zc_vec *items, struct zc_vec *locals);
ZC_STUB_STATIC static struct fe_stmt *parse_for_declaration(struct fe_ctx *ctx, struct fe_stmt *stmt);

/*
 * 6.6.
 */
struct fe_stmt *
fe_parse_statement(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return NULL;
}

/*
 * 6.6.2; open_scope 0 for a function body (the prototype scope is used).
 */
struct fe_stmt *
fe_parse_compound(
	struct fe_ctx *ctx,
	int open_scope)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(open_scope);

	ZC_STUB();
	return NULL;
}

/*
 * Body, labels check; 0 / -1.
 */
int
fe_parse_function_body(
	struct fe_ctx *ctx,
	struct fe_function *function)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(function);

	ZC_STUB();
	return -1;
}

/*
 * Returns a new zero-filled statement node (arena).
 */
struct fe_stmt *
fe_stmt_new(
	struct fe_ctx *ctx,
	enum fe_stmt_kind kind,
	const struct zc_loc *loc)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(kind);
	ZC_UNUSED_PARAMETER(loc);

	ZC_STUB();
	return NULL;
}

/*
 * S-expression for tests.
 */
void
fe_stmt_dump(
	const struct fe_stmt *stmt,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(stmt);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Parses an if statement. */
ZC_STUB_STATIC static struct fe_stmt *
parse_if(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return NULL;
}

/* Reads a switch with its case table. */
ZC_STUB_STATIC static struct fe_stmt *
parse_switch(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return NULL;
}

/* Parses a while statement. */
ZC_STUB_STATIC static struct fe_stmt *
parse_while(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return NULL;
}

/* Parses a do statement. */
ZC_STUB_STATIC static struct fe_stmt *
parse_do(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return NULL;
}

/* Parses a for statement. */
ZC_STUB_STATIC static struct fe_stmt *
parse_for(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return NULL;
}

/* Goto, continue, break, return. */
ZC_STUB_STATIC static struct fe_stmt *
parse_jump(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return NULL;
}

/* Identifier ':', case, default. */
ZC_STUB_STATIC static struct fe_stmt *
parse_labeled(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return NULL;
}

/* Parses an expression statement or a null statement. */
ZC_STUB_STATIC static struct fe_stmt *
parse_expression_statement(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return NULL;
}

/* Calls fe_sema_full_expr unless syntax_only. */
ZC_STUB_STATIC static struct fe_expr *
full_expression(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return NULL;
}

/* Reports case values that repeat in one switch (C90 6.6.4.2) */
ZC_STUB_STATIC static int
check_case_duplicates(
	struct fe_ctx *ctx,
	struct fe_switch_info *info)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(info);

	ZC_STUB();
	return 0;
}

/* Error recovery to ';' or '}'. */
ZC_STUB_STATIC static void
skip_statement(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
}

/* Writes one statement as an S-expression. */
ZC_STUB_STATIC static void
dump_stmt(
	const struct fe_stmt *stmt,
	unsigned depth,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(stmt);
	ZC_UNUSED_PARAMETER(depth);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Parses a block item that may be a declaration after statements (C99 6.8.2) */
ZC_STUB_STATIC static int
parse_block_item_c99(
	struct fe_ctx *ctx,
	struct zc_vec *items,
	struct zc_vec *locals)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(items);
	ZC_UNUSED_PARAMETER(locals);

	ZC_STUB();
	return 0;
}

/* Parses the declaration clause of a for statement (C99 6.8.5) */
ZC_STUB_STATIC static struct fe_stmt *
parse_for_declaration(
	struct fe_ctx *ctx,
	struct fe_stmt *stmt)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(stmt);

	ZC_STUB();
	return NULL;
}
