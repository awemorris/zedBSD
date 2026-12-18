/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The variables outside an OpenMP construct that it refers to.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"
#include "fe/fe_omp.h"

/* A tree deeper than this is not walked further. */
#define REFS_TREE_DEPTH_MAX	2048U

/*
 * What one leaf's walk needs: the symbols declared inside the leaf (never
 * references) and the set that collects the references.
 */
struct refs_walk {
	struct fe_ctx *ctx;
	struct fe_omp_symbols inside;
	struct fe_omp_symbols *refs;
};

static void refs_leaf(struct fe_ctx *ctx, struct fe_omp *leaf, const struct fe_omp *also_own);
static void collect_inside_stmt(struct refs_walk *walk, const struct fe_stmt *stmt, unsigned depth);
static void collect_inside_decl(struct refs_walk *walk, const struct fe_stmt *decl);
static void add_own(struct refs_walk *walk, const struct fe_omp *omp);
static void add_candidate(struct refs_walk *walk, struct fe_symbol *symbol);
static void walk_clause_items(struct refs_walk *walk, const struct fe_omp_clause *clause);
static void walk_stmt(struct refs_walk *walk, const struct fe_stmt *stmt, unsigned depth);
static void walk_decl(struct refs_walk *walk, const struct fe_stmt *decl, unsigned depth);
static void walk_type(struct refs_walk *walk, const struct fe_type *type, const struct fe_symbol *owner, unsigned depth);
static void walk_nested(struct refs_walk *walk, const struct fe_stmt *stmt, unsigned depth);
static void walk_expr(struct refs_walk *walk, const struct fe_expr *expr, unsigned depth);

/*
 * Fills the references of a construct: for a combined construct, those of
 * each of its two leaves; for a construct that has references, its own;
 * nothing for the others.  Returns 0.
 *
 * Procedure referenced: [OMP52] 5.1.1 (a construct refers to the variables
 * its block names and, for the constructs inside it, the variables of their
 * data-sharing clauses and the variables of their clause expressions).
 */
int
fe_omp_refs(
	struct fe_ctx *ctx,
	struct fe_omp *omp)
{
	/* A combined construct is two leaves; the construct as written keeps no references. */
	if (omp->split_outer != NULL && omp->split_inner != NULL) {
		refs_leaf(ctx, omp->split_outer, omp->split_inner);
		refs_leaf(ctx, omp->split_inner, NULL);
		return 0;
	}

	refs_leaf(ctx, omp, NULL);

	/* Succeeded. */
	return 0;
}

/*
 * Fills the references of one leaf.  also_own is the leaf whose own shadows
 * stand in the same scope (the inner leaf of an outer leaf), or NULL.
 */
static void
refs_leaf(
	struct fe_ctx *ctx,
	struct fe_omp *leaf,
	const struct fe_omp *also_own)
{
	struct refs_walk walk;
	const struct fe_omp_clause *clause;
	unsigned clause_index;

	/* Only these constructs take their variables out of the function; the others have no region of their own. */
	if (leaf->kind != FE_OMP_PARALLEL && leaf->kind != FE_OMP_FOR && leaf->kind != FE_OMP_SECTIONS
	    && leaf->kind != FE_OMP_SINGLE && leaf->kind != FE_OMP_MASKED && leaf->kind != FE_OMP_CRITICAL)
		return;

	walk.ctx = ctx;
	memset(&walk.inside, 0, sizeof(walk.inside));
	walk.refs = &leaf->refs;

	/* First the symbols declared inside: the shadows of the leaf, then those of the block and of the constructs in it. */
	add_own(&walk, leaf);
	if (also_own != NULL)
		add_own(&walk, also_own);

	collect_inside_stmt(&walk, leaf->body, 0);

	/* The originals of the leaf's own copy clauses: the leaf reads or writes them. */
	for (clause_index = 0; clause_index < leaf->clause_count; clause_index++) {
		clause = &leaf->clauses[clause_index];
		if (clause->kind != FE_OMP_C_FIRSTPRIVATE && clause->kind != FE_OMP_C_LASTPRIVATE && clause->kind != FE_OMP_C_REDUCTION)
			continue;

		walk_clause_items(&walk, clause);
	}

	/* The names in the block, in source order. */
	walk_stmt(&walk, leaf->body, 0);
}

/*
 * Adds the shadows a construct declared to the symbols inside.
 */
static void
add_own(
	struct refs_walk *walk,
	const struct fe_omp *omp)
{
	unsigned index;

	for (index = 0; index < omp->own.count; index++)
		fe_omp_symbols_add(walk->ctx, &walk->inside, omp->own.symbols[index]);
}

/*
 * Adds the symbols a statement and the statements inside it declare:
 * declarations, the declaration of a for statement and the shadows of the
 * constructs.
 */
static void
collect_inside_stmt(
	struct refs_walk *walk,
	const struct fe_stmt *stmt,
	unsigned depth)
{
	unsigned index;

	/* An absent statement declares nothing; the walk stops at the limit. */
	if (stmt == NULL || depth >= REFS_TREE_DEPTH_MAX)
		return;

	/* The declarations of a statement. */
	if (stmt->kind == FE_S_DECL)
		collect_inside_decl(walk, stmt);

	if (stmt->init_decl != NULL)
		collect_inside_decl(walk, stmt->init_decl);

	/* A construct inside declared its shadows (a combined one as written, which holds both leaves'). */
	if (stmt->kind == FE_S_OMP && stmt->omp != NULL)
		add_own(walk, stmt->omp);

	/* The statements below. */
	collect_inside_stmt(walk, stmt->body, depth + 1);
	collect_inside_stmt(walk, stmt->else_body, depth + 1);
	for (index = 0; index < stmt->item_count; index++)
		collect_inside_stmt(walk, stmt->items[index], depth + 1);
}

/*
 * Adds the symbols of one declaration statement.
 */
static void
collect_inside_decl(
	struct refs_walk *walk,
	const struct fe_stmt *decl)
{
	unsigned index;

	for (index = 0; index < decl->decl_count; index++) {
		if (decl->decls[index].symbol != NULL)
			fe_omp_symbols_add(walk->ctx, &walk->inside, decl->decls[index].symbol);
	}
}

/*
 * Adds a symbol to the references when it is an automatic object that is
 * not declared inside.  An object with static storage or with linkage, a
 * thread-local one, a function and a constant are reached by name, so they
 * are never references.
 */
static void
add_candidate(
	struct refs_walk *walk,
	struct fe_symbol *symbol)
{
	if (symbol == NULL)
		return;

	if (symbol->kind != FE_SYM_OBJECT || symbol->is_thread_local != 0 || symbol->linkage != FE_LINK_NONE)
		return;

	if (symbol->storage == FE_SC_STATIC || symbol->storage == FE_SC_EXTERN)
		return;

	/* A symbol declared inside the leaf is its own, not a reference. */
	if (fe_omp_symbols_has(&walk->inside, symbol) != 0)
		return;

	fe_omp_symbols_add(walk->ctx, walk->refs, symbol);
}

/*
 * Adds the original of each item of a clause.
 */
static void
walk_clause_items(
	struct refs_walk *walk,
	const struct fe_omp_clause *clause)
{
	unsigned index;

	for (index = 0; index < clause->item_count; index++)
		add_candidate(walk, clause->items[index].original);
}

/*
 * Walks a statement in source order and adds the symbols its expressions
 * name, and those a construct inside it refers to.
 */
static void
walk_stmt(
	struct refs_walk *walk,
	const struct fe_stmt *stmt,
	unsigned depth)
{
	unsigned index;

	/* An absent statement names nothing; the walk stops at the limit. */
	if (stmt == NULL || depth >= REFS_TREE_DEPTH_MAX)
		return;

	/* A construct: its clauses, then its block. */
	if (stmt->kind == FE_S_OMP) {
		walk_nested(walk, stmt, depth);
		return;
	}

	/* A do statement runs its body before its condition. */
	if (stmt->kind == FE_S_DO) {
		walk_stmt(walk, stmt->body, depth + 1);
		walk_expr(walk, stmt->expr, depth + 1);
		return;
	}

	/* The declarations, then the expressions in the order the statement reads them. */
	if (stmt->kind == FE_S_DECL)
		walk_decl(walk, stmt, depth);

	if (stmt->init_decl != NULL)
		walk_decl(walk, stmt->init_decl, depth);

	walk_expr(walk, stmt->expr, depth + 1);
	walk_expr(walk, stmt->cond, depth + 1);
	walk_expr(walk, stmt->step, depth + 1);

	/* The statements below. */
	walk_stmt(walk, stmt->body, depth + 1);
	walk_stmt(walk, stmt->else_body, depth + 1);
	for (index = 0; index < stmt->item_count; index++)
		walk_stmt(walk, stmt->items[index], depth + 1);
}

/*
 * Walks a declaration statement, declarator by declarator: the operand of a
 * typeof of a variably modified type, then the length expressions of the
 * declared type, then the initializer.  Each is evaluated when the
 * declaration is reached.
 *
 * Procedure referenced: [C17] 6.7.6.2p5 (the size expression of a variable
 * length array is evaluated each time the declaration is reached), [C23]
 * 6.7.3.6p4 (the operand of typeof is evaluated when its type is variably
 * modified).
 */
static void
walk_decl(
	struct refs_walk *walk,
	const struct fe_stmt *decl,
	unsigned depth)
{
	const struct fe_init *init;
	unsigned decl_index;
	unsigned item_index;

	for (decl_index = 0; decl_index < decl->decl_count; decl_index++) {
		/* The typeof operand is only kept for a variably modified type; it is read before the declaration. */
		if (decl->decls[decl_index].symbol != NULL && fe_type_is_variably_modified(decl->decls[decl_index].symbol->type) != 0)
			walk_expr(walk, decl->decls[decl_index].typeof_expr, depth + 1);

		/* The lengths of a variable length array, and of the arrays it is made of or points to; a typeof of an expression shares the type of that expression, whose lengths were evaluated where it was declared. */
		if (decl->decls[decl_index].symbol != NULL && decl->decls[decl_index].typeof_expr == NULL)
			walk_type(walk, decl->decls[decl_index].symbol->type, decl->decls[decl_index].symbol, depth + 1);

		init = decl->decls[decl_index].init;
		if (init == NULL)
			continue;

		for (item_index = 0; item_index < init->item_count; item_index++)
			walk_expr(walk, init->items[item_index].value, depth + 1);
	}
}

/*
 * Walks the length expressions of the variable length arrays a type is made
 * of: through arrays and pointers.  A length that belongs to a typedef is
 * read there, so it is walked only for the declaration of that typedef
 * (owner).
 *
 * Procedure referenced: [C17] 6.7.6.2p5, 6.7.8p3 (the size expression of a
 * variable length array type is evaluated where the type is written; a
 * typedef evaluates it once, at the typedef).
 */
static void
walk_type(
	struct refs_walk *walk,
	const struct fe_type *type,
	const struct fe_symbol *owner,
	unsigned depth)
{
	/* The chain of derived types is short; the walk stops at the limit. */
	while (type != NULL && depth < REFS_TREE_DEPTH_MAX) {
		if (type->kind == FE_TY_ARRAY) {
			if (type->is_vla != 0 && type->vla_length != NULL && (type->vla_owner == NULL || type->vla_owner == owner))
				walk_expr(walk, type->vla_length, depth + 1);

			type = type->base;
		} else if (type->kind == FE_TY_POINTER) {
			type = type->base;
		} else {
			return;
		}

		depth++;
	}
}

/*
 * Walks a construct inside the leaf.  The construct as written is walked
 * when it is combined (its clauses are the written ones and its block is
 * the same as its leaves').
 *
 * Procedure referenced: [OMP52] 5.1.1 (the variables of the data-sharing
 * clauses but private, and of the clause expressions, are referred to by
 * every construct around), 15.8.5 (the flush list).
 */
static void
walk_nested(
	struct refs_walk *walk,
	const struct fe_stmt *stmt,
	unsigned depth)
{
	const struct fe_omp *nested;
	const struct fe_omp_clause *clause;
	unsigned clause_index;

	nested = stmt->omp;
	if (nested == NULL)
		return;

	/* The clauses in their order: the variables, then the expressions. */
	for (clause_index = 0; clause_index < nested->clause_count; clause_index++) {
		clause = &nested->clauses[clause_index];
		switch (clause->kind) {
		case FE_OMP_C_FIRSTPRIVATE:
		case FE_OMP_C_LASTPRIVATE:
		case FE_OMP_C_REDUCTION:
		case FE_OMP_C_SHARED:
		case FE_OMP_C_FLUSH_LIST:
			walk_clause_items(walk, clause);
			break;
		default:
			break;
		}

		walk_expr(walk, clause->expr, depth + 1);
	}

	/* Then its block (a sections block holds the section statements). */
	walk_stmt(walk, stmt->body, depth + 1);
}

/*
 * Walks an expression, left operand first, and adds the symbol of each
 * identifier.  The typing folded a sizeof whose operand is not evaluated
 * to a constant and replaced a _Generic selection by its chosen
 * association, so what is left is what the program evaluates.
 */
static void
walk_expr(
	struct refs_walk *walk,
	const struct fe_expr *expr,
	unsigned depth)
{
	unsigned index;

	/* An absent operand names nothing; the walk stops at the limit. */
	if (expr == NULL || depth >= REFS_TREE_DEPTH_MAX)
		return;

	if (expr->kind == FE_E_IDENT)
		add_candidate(walk, expr->symbol);

	walk_expr(walk, expr->left, depth + 1);
	walk_expr(walk, expr->right, depth + 1);
	walk_expr(walk, expr->third, depth + 1);
	for (index = 0; index < expr->arg_count; index++)
		walk_expr(walk, expr->args[index], depth + 1);

	/* The operand of a typeof in a type name is evaluated with the type name. */
	walk_expr(walk, expr->typeof_operand, depth + 1);

	/* A type written in the expression (cast, sizeof of a type, va_arg) evaluates its array lengths. */
	walk_type(walk, expr->type_operand, NULL, depth + 1);

	/* The initializer of a compound literal is evaluated each time the literal is reached. */
	if (expr->kind == FE_E_COMPOUND_LITERAL && expr->init != NULL) {
		for (index = 0; index < expr->init->item_count; index++)
			walk_expr(walk, expr->init->items[index].value, depth + 1);
	}
}
