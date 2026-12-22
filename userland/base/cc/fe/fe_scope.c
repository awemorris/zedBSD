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
 *
 * Procedure referenced: [C90] 6.1.2.1 (scopes of identifiers: file, function,
 * function prototype and block; an inner declaration hides an outer one),
 * 6.1.2.2 (linkages of identifiers: every declaration of an identifier with
 * linkage in a translation unit denotes the same entity), 6.1.2.3 (name
 * spaces of identifiers: labels, tags, members, and ordinary identifiers).
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"
#include "fe/fe_omp.h"

static struct fe_scope *scope_new(struct fe_ctx *ctx, enum fe_scope_kind kind);
static void scope_release(struct fe_scope *scope);
static struct fe_symbol *symbol_new(struct fe_ctx *ctx, const char *name, enum fe_symbol_kind kind, const struct zc_loc *loc);
static struct fe_symbol *lookup_ordinary_from(const struct fe_scope *scope, const char *name);
static struct fe_symbol *lookup_ordinary_scope_from(struct fe_scope *scope, const char *name, struct fe_scope **found);
static struct fe_symbol *lookup_tag_from(const struct fe_scope *scope, const char *tag);

/*
 * Opens a new innermost scope.
 *
 * The first scope opened is the file scope; every later one is inside the
 * innermost scope at the time.
 */
void
fe_scope_push(
	struct fe_ctx *ctx,
	enum fe_scope_kind kind)
{
	struct fe_scope *scope;

	/* The file scope is outermost and there is only one. */
	if (kind == FE_SCOPE_FILE && ctx->scope != NULL)
		zc_internal_error(__FILE__, __LINE__, "the file scope is opened twice");

	if (kind != FE_SCOPE_FILE && ctx->scope == NULL)
		zc_internal_error(__FILE__, __LINE__, "a scope is opened before the file scope");

	/* Makes the scope and links it inside the innermost one. */
	scope = scope_new(ctx, kind);
	scope->parent = ctx->scope;
	scope->depth = 0;
	if (ctx->scope != NULL)
		scope->depth = ctx->scope->depth + 1;

	ctx->scope = scope;
	if (kind == FE_SCOPE_FILE)
		ctx->file_scope = scope;
}

/*
 * Closes the innermost scope; its symbols stay in the arena.
 */
void
fe_scope_pop(
	struct fe_ctx *ctx)
{
	struct fe_scope *scope;

	/* The file scope lasts until the translation unit ends. */
	scope = ctx->scope;
	if (scope == NULL || scope == ctx->file_scope)
		zc_internal_error(__FILE__, __LINE__, "the file scope cannot be closed");

	/* Moves out to the enclosing scope and frees the tables of the closed one. */
	ctx->scope = scope->parent;
	scope_release(scope);
}

/*
 * Ordinary name space, innermost first.
 */
struct fe_symbol *
fe_scope_lookup(
	struct fe_ctx *ctx,
	const char *name)
{
	struct fe_symbol *symbol;

	/* Looks from the innermost scope outward. */
	symbol = lookup_ordinary_from(ctx->scope, name);

	/* Succeeded: the nearest declaration, or NULL. */
	return symbol;
}

/*
 * Only the innermost scope.
 */
struct fe_symbol *
fe_scope_lookup_current(
	struct fe_ctx *ctx,
	const char *name)
{
	struct fe_symbol *symbol;

	/* Looks in the innermost scope's table only. */
	symbol = zc_hash_get(&ctx->scope->ordinary, name, strlen(name));

	/* Succeeded: the declaration there, or NULL. */
	return symbol;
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
	struct fe_symbol *symbol;

	/* Looks in the innermost scope's tags only. */
	if (current_only != 0) {
		symbol = zc_hash_get(&ctx->scope->tags, tag, strlen(tag));
		return symbol;
	}

	/* Looks from the innermost scope outward. */
	symbol = lookup_tag_from(ctx->scope, tag);

	/* Succeeded: the nearest declaration of the tag, or NULL. */
	return symbol;
}

/*
 * New symbol in the innermost scope; does not check redeclaration.
 *
 * The new symbol hides, and is linked to, the symbol of the same name in the
 * enclosing scopes.  A declaration of the same name in the same scope is
 * replaced.
 */
struct fe_symbol *
fe_scope_declare(
	struct fe_ctx *ctx,
	const char *name,
	enum fe_symbol_kind kind,
	const struct zc_loc *loc)
{
	struct fe_symbol *symbol;

	/* Labels belong to the function, and tags are declared with their record. */
	if (kind == FE_SYM_LABEL)
		zc_internal_error(__FILE__, __LINE__, "a label is declared with fe_label_lookup");

	if (kind == FE_SYM_TAG)
		zc_internal_error(__FILE__, __LINE__, "a tag is declared with fe_scope_declare_tag");

	/* Makes the symbol and remembers what it hides. */
	symbol = symbol_new(ctx, name, kind, loc);
	symbol->shadowed = NULL;
	if (ctx->scope->parent != NULL)
		symbol->shadowed = lookup_ordinary_from(ctx->scope->parent, name);

	/* Enters it in the innermost scope's table. */
	zc_hash_put(&ctx->scope->ordinary, name, strlen(name), symbol);

	/* Succeeded: the new symbol. */
	return symbol;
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
	struct fe_symbol *symbol;

	/* A record with no tag has nothing to declare. */
	if (record->tag == NULL)
		zc_internal_error(__FILE__, __LINE__, "an anonymous record has no tag to declare");

	/* Makes the symbol, which names the record and its type, and remembers the tag it hides. */
	symbol = symbol_new(ctx, record->tag, FE_SYM_TAG, loc);
	symbol->record = record;
	symbol->type = record->type;
	symbol->shadowed = NULL;
	if (ctx->scope->parent != NULL)
		symbol->shadowed = lookup_tag_from(ctx->scope->parent, record->tag);

	/* Enters it in the innermost scope's tags. */
	zc_hash_put(&ctx->scope->tags, record->tag, strlen(record->tag), symbol);

	/* Succeeded: the tag symbol. */
	return symbol;
}

/*
 * TU-wide entity with linkage, or NULL.
 */
struct fe_symbol *
fe_scope_entity(
	struct fe_ctx *ctx,
	const char *name)
{
	struct fe_symbol *entity;

	/* Looks the name up among the identifiers that have linkage. */
	entity = zc_hash_get(&ctx->entities, name, strlen(name));

	/* Succeeded: the entity, or NULL when the name has none yet. */
	return entity;
}

/*
 * Records entity as the translation unit's entity of its name (C90 6.1.2.2).
 *
 * An entity that has no entity of its own yet becomes its own entity.
 */
void
fe_scope_set_entity(
	struct fe_ctx *ctx,
	struct fe_symbol *entity)
{
	/* The entity is its own entity until a later declaration says otherwise. */
	if (entity->entity == NULL)
		entity->entity = entity;

	/* Makes it the one every declaration of the name finds. */
	zc_hash_put(&ctx->entities, entity->name, strlen(entity->name), entity);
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
	struct fe_symbol *label;
	struct fe_symbol **local;
	size_t count;

	/* A label exists only inside a function body. */
	if (ctx->function == NULL)
		zc_internal_error(__FILE__, __LINE__, "a label is looked up outside a function");

	/* A local label of a block still open hides the function-wide label of its name; the innermost is found first. */
	for (count = ctx->function->local_labels.count; count > 0; count--) {
		local = zc_vec_at(&ctx->function->local_labels, count - 1);
		if (strcmp((*local)->name, name) == 0)
			return *local;
	}

	/* A label that was mentioned before is the same label. */
	label = zc_hash_get(&ctx->function->labels, name, strlen(name));
	if (label != NULL)
		return label;

	/* The first mention makes the label, which is not defined until its statement is seen. */
	label = symbol_new(ctx, name, FE_SYM_LABEL, loc);
	zc_hash_put(&ctx->function->labels, name, strlen(name), label);

	/* Succeeded: the new label. */
	return label;
}

/*
 * Local label of a block (__label__), declared with its own symbol that the
 * function-wide table does not know.  The caller drops it from the stack of
 * the function's local labels at the end of the block.
 */
struct fe_symbol *
fe_label_declare_local(
	struct fe_ctx *ctx,
	const char *name,
	const struct zc_loc *loc)
{
	struct fe_symbol *label;

	/* A label exists only inside a function body. */
	if (ctx->function == NULL)
		zc_internal_error(__FILE__, __LINE__, "a local label is declared outside a function");

	/* The symbol is found by fe_label_lookup while the block is open. */
	label = symbol_new(ctx, name, FE_SYM_LABEL, loc);
	*(struct fe_symbol **)zc_vec_push(&ctx->function->local_labels) = label;

	/* Succeeded: the new label. */
	return label;
}

/*
 * The typedef-name rule of 6.5.6.
 *
 * A name is a typedef name when the nearest declaration of it is a typedef; an
 * object declared in an inner scope hides the typedef.
 */
int
fe_is_typedef_name(
	struct fe_ctx *ctx,
	const char *name)
{
	const struct fe_symbol *symbol;

	/* Finds the nearest declaration. */
	symbol = fe_scope_lookup(ctx, name);
	if (symbol == NULL)
		return 0;

	/* Only a typedef declaration makes the name a type. */
	if (symbol->kind == FE_SYM_TYPEDEF)
		return 1;

	/* Any other declaration makes it an ordinary name. */
	return 0;
}

/* Returns a new scope with empty tables. */
static struct fe_scope *
scope_new(
	struct fe_ctx *ctx,
	enum fe_scope_kind kind)
{
	struct fe_scope *scope;

	/* The scope itself comes from the arena, zero filled. */
	scope = zc_arena_alloc(&ctx->arena, sizeof(*scope), 8);
	scope->kind = kind;

	/* The tables of ordinary identifiers and of tags start empty. */
	zc_hash_init(&scope->ordinary);
	zc_hash_init(&scope->tags);

	/* Succeeded: the new scope. */
	return scope;
}

/* Frees the hash tables; symbols stay in the arena. */
static void
scope_release(
	struct fe_scope *scope)
{
	/* The tables are malloc'd; the symbols they point to are in the arena. */
	zc_hash_free(&scope->ordinary);
	zc_hash_free(&scope->tags);
}

/* Returns a new zero-filled symbol (arena) */
static struct fe_symbol *
symbol_new(
	struct fe_ctx *ctx,
	const char *name,
	enum fe_symbol_kind kind,
	const struct zc_loc *loc)
{
	struct fe_symbol *symbol;

	/* The symbol comes from the arena, zero filled, so a flag that is not set reads as 0. */
	symbol = zc_arena_alloc(&ctx->arena, sizeof(*symbol), 8);
	symbol->name = name;
	symbol->kind = kind;
	if (loc != NULL)
		symbol->loc = *loc;

	/* Succeeded: the new symbol. */
	return symbol;
}

/* Finds an ordinary identifier from scope outward. */
static struct fe_symbol *
lookup_ordinary_from(
	const struct fe_scope *scope,
	const char *name)
{
	struct fe_symbol *symbol;
	size_t length;

	/* Looks at each scope's table from the inside out. */
	length = strlen(name);
	while (scope != NULL) {
		symbol = zc_hash_get(&scope->ordinary, name, length);
		if (symbol != NULL)
			return symbol;

		scope = scope->parent;
	}

	/* Nothing of that name is visible. */
	return NULL;
}

/* Finds a tag from scope outward. */
static struct fe_symbol *
lookup_tag_from(
	const struct fe_scope *scope,
	const char *tag)
{
	struct fe_symbol *symbol;
	size_t length;

	/* Looks at each scope's tags from the inside out. */
	length = strlen(tag);
	while (scope != NULL) {
		symbol = zc_hash_get(&scope->tags, tag, length);
		if (symbol != NULL)
			return symbol;

		scope = scope->parent;
	}

	/* No such tag is visible. */
	return NULL;
}

/* Finds an ordinary identifier from scope outward and gives the scope that declares it through *found. */
static struct fe_symbol *
lookup_ordinary_scope_from(
	struct fe_scope *scope,
	const char *name,
	struct fe_scope **found)
{
	struct fe_symbol *symbol;
	size_t length;

	/* Looks at each scope's table from the inside out. */
	length = strlen(name);
	while (scope != NULL) {
		symbol = zc_hash_get(&scope->ordinary, name, length);
		if (symbol != NULL) {
			*found = scope;
			return symbol;
		}

		scope = scope->parent;
	}

	/* Nothing of that name is visible. */
	*found = NULL;
	return NULL;
}

/*
 * Looks name up in the ordinary name space, innermost scope first, and
 * gives the scope that declared it through *scope: the symbol or NULL.
 */
struct fe_symbol *
fe_scope_lookup_scope(
	struct fe_ctx *ctx,
	const char *name,
	struct fe_scope **scope)
{
	struct fe_symbol *symbol;

	/* Looks from the innermost scope outward, keeping the scope of the find. */
	symbol = lookup_ordinary_scope_from(ctx->scope, name, scope);

	/* Succeeded: the nearest declaration and its scope, or NULL and NULL. */
	return symbol;
}
