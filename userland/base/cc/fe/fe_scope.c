/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Scopes and name spaces (C90 6.1.2.1 to 6.1.2.3): ordinary identifiers and
 * tags per scope, function-wide labels, and the translation unit's table of
 * identifiers with linkage.
 *
 * A scope's tables are freed when it closes; the symbols stay in the arena,
 * because the syntax tree keeps pointing at them.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"

ZC_STUB_STATIC static struct fe_scope *scope_new(struct fe_ctx *ctx, enum fe_scope_kind kind);
ZC_STUB_STATIC static void scope_release(struct fe_scope *scope);
ZC_STUB_STATIC static struct fe_symbol *symbol_new(struct fe_ctx *ctx, const char *name, enum fe_symbol_kind kind, const struct zc_loc *loc);

/*
 * Opens a new innermost scope.
 */
void
fe_scope_push(
	struct fe_ctx *ctx,
	enum fe_scope_kind kind)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(kind);

	ZC_STUB();
}

/*
 * Closes the innermost scope; its symbols stay in the arena.
 */
void
fe_scope_pop(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
}

/*
 * Ordinary name space, innermost first.
 */
struct fe_symbol *
fe_scope_lookup(
	struct fe_ctx *ctx,
	const char *name)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(name);

	ZC_STUB();
	return NULL;
}

/*
 * Only the innermost scope.
 */
struct fe_symbol *
fe_scope_lookup_current(
	struct fe_ctx *ctx,
	const char *name)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(name);

	ZC_STUB();
	return NULL;
}

/*
 * Looks a tag up, innermost first, or in the innermost scope only: the tag symbol or NULL.
 */
struct fe_symbol *
fe_scope_lookup_tag(
	struct fe_ctx *ctx,
	const char *tag,
	int current_only)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(tag);
	ZC_UNUSED_PARAMETER(current_only);

	ZC_STUB();
	return NULL;
}

/*
 * New symbol in the innermost scope; does not check redeclaration.
 */
struct fe_symbol *
fe_scope_declare(
	struct fe_ctx *ctx,
	const char *name,
	enum fe_symbol_kind kind,
	const struct zc_loc *loc)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(kind);
	ZC_UNUSED_PARAMETER(loc);

	ZC_STUB();
	return NULL;
}

/*
 * Declares the tag of record in the innermost scope.
 */
struct fe_symbol *
fe_scope_declare_tag(
	struct fe_ctx *ctx,
	struct fe_record *record,
	const struct zc_loc *loc)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(record);
	ZC_UNUSED_PARAMETER(loc);

	ZC_STUB();
	return NULL;
}

/*
 * TU-wide entity with linkage, or NULL.
 */
struct fe_symbol *
fe_scope_entity(
	struct fe_ctx *ctx,
	const char *name)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(name);

	ZC_STUB();
	return NULL;
}

/*
 * Records entity as the translation unit's entity of its name (C90 6.1.2.2).
 */
void
fe_scope_set_entity(
	struct fe_ctx *ctx,
	struct fe_symbol *entity)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(entity);

	ZC_STUB();
}

/*
 * Function-wide label, created on first mention.
 */
struct fe_symbol *
fe_label_lookup(
	struct fe_ctx *ctx,
	const char *name,
	const struct zc_loc *loc)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(loc);

	ZC_STUB();
	return NULL;
}

/*
 * The typedef-name rule of 6.5.6.
 */
int
fe_is_typedef_name(
	struct fe_ctx *ctx,
	const char *name)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(name);

	ZC_STUB();
	return 0;
}

/* Returns a new scope with empty tables. */
ZC_STUB_STATIC static struct fe_scope *
scope_new(
	struct fe_ctx *ctx,
	enum fe_scope_kind kind)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(kind);

	ZC_STUB();
	return NULL;
}

/* Frees the hash tables; symbols stay in the arena. */
ZC_STUB_STATIC static void
scope_release(
	struct fe_scope *scope)
{
	ZC_UNUSED_PARAMETER(scope);

	ZC_STUB();
}

/* Returns a new zero-filled symbol (arena) */
ZC_STUB_STATIC static struct fe_symbol *
symbol_new(
	struct fe_ctx *ctx,
	const char *name,
	enum fe_symbol_kind kind,
	const struct zc_loc *loc)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(kind);
	ZC_UNUSED_PARAMETER(loc);

	ZC_STUB();
	return NULL;
}
