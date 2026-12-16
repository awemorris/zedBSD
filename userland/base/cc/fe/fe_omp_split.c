/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The split of combined OpenMP constructs into their leaf constructs.
 */

#include <stddef.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"
#include "fe/fe_omp.h"

/* The leaf a clause goes to: the outer leaf or the inner leaf. */
#define SPLIT_OUTER	1U
#define SPLIT_INNER	2U

static int kind_is_combined(enum fe_omp_kind kind);
static const char *combined_name(const struct fe_omp *omp);
static unsigned clause_leaf(enum fe_omp_clause_kind kind, int is_masked);
static int clause_spreads_shared(enum fe_omp_clause_kind kind);
static struct fe_symbol *loop_var_symbol(const struct fe_stmt *body);
static int clauses_share_original(const struct fe_omp_clause *clauses, unsigned count, const struct fe_symbol *original);
static int items_list_original(const struct fe_omp_item *items, unsigned count, const struct fe_symbol *original);
static unsigned count_spread_items(const struct fe_omp *omp);
static unsigned make_added_shared(struct fe_ctx *ctx, const struct fe_omp *omp, struct fe_omp_clause *clauses, unsigned used);
static void distribute_own(struct fe_ctx *ctx, const struct fe_omp *omp, struct fe_omp *outer, struct fe_omp *inner);
static unsigned own_leaf(const struct fe_omp *omp, const struct fe_symbol *shadow);
static void copy_symbols(struct fe_ctx *ctx, const struct fe_omp_symbols *from, struct fe_omp_symbols *to);

/*
 * Splits a combined construct into its leaves.
 *
 * Only parallel for, parallel sections and parallel masked (and master)
 * are split; every other construct is left alone.  The clauses of the
 * written directive go to the leaves, the variables the inner leaf
 * privatizes are shared on the outer leaf, and the symbols the directive
 * declared are shared out.  Returns 0, or -1 after reporting an error.
 *
 * Procedure referenced: [OMP52] 17.2 (the clauses of a combined construct
 * go to the leaf constructs that accept them, and a variable of a
 * firstprivate, lastprivate or reduction clause stays shared on the
 * parallel construct) and 17.4 (nowait cannot appear on a combined
 * parallel construct).
 */
int
fe_omp_split(
	struct fe_ctx *ctx,
	struct fe_omp *omp)
{
	struct fe_omp *outer;
	struct fe_omp *inner;
	struct fe_stmt *inner_stmt;
	struct fe_omp_clause *outer_clauses;
	struct fe_omp_clause *inner_clauses;
	unsigned outer_count;
	unsigned inner_count;
	unsigned room;
	unsigned index;
	int is_masked;

	/* Only a combined construct is split. */
	if (kind_is_combined(omp->kind) == 0)
		return 0;

	/* nowait cannot be given on a combined parallel construct. */
	for (index = 0; index < omp->clause_count; index++) {
		if (omp->clauses[index].kind == FE_OMP_C_NOWAIT) {
			zc_error(ctx->diag, &omp->clauses[index].loc, "'nowait' cannot appear on '%s'", combined_name(omp));
			return -1;
		}
	}

	is_masked = 0;
	if (omp->kind == FE_OMP_PARALLEL_MASKED)
		is_masked = 1;

	/* Decides the leaf of each clause of the directive and counts them. */
	outer_count = 0;
	inner_count = 0;
	for (index = 0; index < omp->clause_count; index++) {
		omp->clauses[index].leaf = clause_leaf(omp->clauses[index].kind, is_masked);
		if (omp->clauses[index].leaf == SPLIT_OUTER)
			outer_count++;
		else
			inner_count++;
	}

	/* The outer leaf has room for one more clause: the shared one of the variables the inner leaf privatizes (masked has none). */
	room = outer_count;
	if (is_masked == 0 && count_spread_items(omp) != 0)
		room++;

	outer_clauses = NULL;
	if (room != 0)
		outer_clauses = zc_arena_alloc(&ctx->arena, (size_t)room * sizeof(*outer_clauses), 8);

	inner_clauses = NULL;
	if (inner_count != 0)
		inner_clauses = zc_arena_alloc(&ctx->arena, (size_t)inner_count * sizeof(*inner_clauses), 8);

	/* The clauses are copied to their leaf in source order. */
	outer_count = 0;
	inner_count = 0;
	for (index = 0; index < omp->clause_count; index++) {
		if (omp->clauses[index].leaf == SPLIT_OUTER) {
			outer_clauses[outer_count] = omp->clauses[index];
			outer_count++;
		} else {
			inner_clauses[inner_count] = omp->clauses[index];
			inner_count++;
		}
	}

	/* The shared clause follows the clauses the user wrote for the outer leaf. */
	if (room > outer_count)
		outer_count += make_added_shared(ctx, omp, outer_clauses, outer_count);

	/* The outer leaf is the parallel construct of the directive. */
	outer = zc_arena_alloc(&ctx->arena, sizeof(*outer), 8);
	outer->kind = FE_OMP_PARALLEL;
	outer->loc = omp->loc;
	outer->place = omp->place;
	outer->clauses = outer_clauses;
	outer->clause_count = outer_count;
	outer->stmt = omp->stmt;
	outer->parent = omp->parent;
	outer->scope = NULL;
	outer->scope_depth = omp->scope_depth;

	/* The inner leaf is the construct for, sections or masked, associated with the body of the directive. */
	inner = zc_arena_alloc(&ctx->arena, sizeof(*inner), 8);
	if (omp->kind == FE_OMP_PARALLEL_FOR)
		inner->kind = FE_OMP_FOR;
	else if (omp->kind == FE_OMP_PARALLEL_SECTIONS)
		inner->kind = FE_OMP_SECTIONS;
	else
		inner->kind = FE_OMP_MASKED;

	inner->master_spelling = omp->master_spelling;
	inner->loc = omp->loc;
	inner->place = FE_OMP_AS_BODY;
	inner->clauses = inner_clauses;
	inner->clause_count = inner_count;
	inner->parent = outer;
	inner->scope = NULL;
	inner->scope_depth = omp->scope_depth;
	inner->body = omp->body;
	inner->loop = omp->loop;
	inner->collapse = omp->collapse;

	/* The inner leaf is a statement of its own, the body of the outer leaf. */
	inner_stmt = fe_stmt_new(ctx, FE_S_OMP, &omp->loc);
	inner_stmt->omp = inner;
	inner_stmt->body = inner->body;
	inner->stmt = inner_stmt;
	outer->body = inner_stmt;

	/* The symbols the directive declared belong to the leaf that privatizes them. */
	distribute_own(ctx, omp, outer, inner);

	/* The combined construct keeps its own tree; the leaves hang off it. */
	omp->split_outer = outer;
	omp->split_inner = inner;

	/* Succeeded: the construct is split. */
	return 0;
}

/*
 * Tells whether a construct kind is one of the combined constructs the
 * front end splits: 1 or 0.
 */
static int
kind_is_combined(
	enum fe_omp_kind kind)
{
	/* The three combined parallel constructs. */
	if (kind == FE_OMP_PARALLEL_FOR || kind == FE_OMP_PARALLEL_SECTIONS || kind == FE_OMP_PARALLEL_MASKED)
		return 1;

	/* Every other construct is a leaf already. */
	return 0;
}

/*
 * Returns the directive name of a combined construct as written.
 */
static const char *
combined_name(
	const struct fe_omp *omp)
{
	/* The for and sections names. */
	if (omp->kind == FE_OMP_PARALLEL_FOR)
		return "parallel for";

	if (omp->kind == FE_OMP_PARALLEL_SECTIONS)
		return "parallel sections";

	/* masked has the deprecated spelling master. */
	if (omp->master_spelling != 0)
		return "parallel master";

	return "parallel masked";
}

/*
 * Returns the leaf a clause of a combined construct goes to.
 *
 * Procedure referenced: [OMP52] 17.2 (the clauses of the combined
 * constructs go to the leaf constructs that accept them; masked does not
 * accept private, firstprivate or reduction, so the parallel construct
 * takes them).
 */
static unsigned
clause_leaf(
	enum fe_omp_clause_kind kind,
	int is_masked)
{
	/* The data-sharing clauses that privatize go to the worksharing leaf; with masked, to the parallel leaf. */
	if (kind == FE_OMP_C_PRIVATE || kind == FE_OMP_C_FIRSTPRIVATE || kind == FE_OMP_C_LASTPRIVATE || kind == FE_OMP_C_REDUCTION) {
		if (is_masked != 0)
			return SPLIT_OUTER;

		return SPLIT_INNER;
	}

	/* The loop's own clauses and masked's filter go to the inner leaf. */
	if (kind == FE_OMP_C_SCHEDULE || kind == FE_OMP_C_ORDER || kind == FE_OMP_C_FILTER)
		return SPLIT_INNER;

	/* Everything else (shared, default, if, num_threads, proc_bind) belongs to the parallel leaf. */
	return SPLIT_OUTER;
}

/*
 * Tells whether the variables of a clause of this kind, taken by the inner
 * leaf, stay shared on the outer leaf: 1 or 0.
 *
 * Procedure referenced: [OMP52] 17.2 (firstprivate, lastprivate and
 * reduction of a variable make it shared on the parallel construct).
 */
static int
clause_spreads_shared(
	enum fe_omp_clause_kind kind)
{
	/* firstprivate, lastprivate and reduction do; private does not. */
	if (kind == FE_OMP_C_FIRSTPRIVATE || kind == FE_OMP_C_LASTPRIVATE || kind == FE_OMP_C_REDUCTION)
		return 1;

	return 0;
}

/*
 * Returns the symbol of the iteration variable of a loop statement, or NULL
 * when the statement is not a for loop whose init is "var = ...".
 */
static struct fe_symbol *
loop_var_symbol(
	const struct fe_stmt *body)
{
	const struct fe_expr *init;

	/* Only a for statement has an iteration variable. */
	if (body == NULL || body->kind != FE_S_FOR)
		return NULL;

	/* The init must be an assignment to a name. */
	init = body->expr;
	if (init == NULL || init->kind != FE_E_ASSIGN)
		return NULL;

	if (init->left == NULL || init->left->kind != FE_E_IDENT)
		return NULL;

	/* Succeeded: what the name was bound to. */
	return init->left->symbol;
}

/*
 * Tells whether a shared clause among clauses lists a variable: 1 or 0.
 */
static int
clauses_share_original(
	const struct fe_omp_clause *clauses,
	unsigned count,
	const struct fe_symbol *original)
{
	unsigned clause_index;
	unsigned item_index;

	/* Only the shared clauses count. */
	for (clause_index = 0; clause_index < count; clause_index++) {
		if (clauses[clause_index].kind != FE_OMP_C_SHARED)
			continue;

		for (item_index = 0; item_index < clauses[clause_index].item_count; item_index++) {
			if (clauses[clause_index].items[item_index].original == original)
				return 1;
		}
	}

	/* The variable is not shared by any of them. */
	return 0;
}

/*
 * Tells whether the first count items list a variable: 1 or 0.
 */
static int
items_list_original(
	const struct fe_omp_item *items,
	unsigned count,
	const struct fe_symbol *original)
{
	unsigned index;

	/* The items are compared by the variable they name. */
	for (index = 0; index < count; index++) {
		if (items[index].original == original)
			return 1;
	}

	return 0;
}

/*
 * Returns the number of items of the clauses whose variables stay shared on
 * the outer leaf.
 */
static unsigned
count_spread_items(
	const struct fe_omp *omp)
{
	unsigned total;
	unsigned index;

	/* The items of firstprivate, lastprivate and reduction. */
	total = 0;
	for (index = 0; index < omp->clause_count; index++) {
		if (clause_spreads_shared(omp->clauses[index].kind) != 0)
			total += omp->clauses[index].item_count;
	}

	return total;
}

/*
 * Makes the shared clause of the variables the inner leaf privatizes in
 * clauses[used] and returns 1, or returns 0 when there is no such variable.
 * A variable is listed once however many clauses name it, and not at all
 * when the user shared it.
 *
 * Procedure referenced: [OMP52] 17.2 (a variable of firstprivate,
 * lastprivate or reduction on a combined construct is shared on the
 * parallel construct).
 */
static unsigned
make_added_shared(
	struct fe_ctx *ctx,
	const struct fe_omp *omp,
	struct fe_omp_clause *clauses,
	unsigned used)
{
	struct fe_omp_clause *clause;
	struct fe_omp_item *items;
	const struct fe_omp_item *source;
	unsigned count;
	unsigned clause_index;
	unsigned item_index;
	int is_listed;

	/* One array holds the added items, as many as the privatized ones at most. */
	items = zc_arena_alloc(&ctx->arena, (size_t)count_spread_items(omp) * sizeof(*items), 8);
	count = 0;
	for (clause_index = 0; clause_index < omp->clause_count; clause_index++) {
		if (clause_spreads_shared(omp->clauses[clause_index].kind) == 0)
			continue;

		for (item_index = 0; item_index < omp->clauses[clause_index].item_count; item_index++) {
			source = &omp->clauses[clause_index].items[item_index];

			/* A variable the user shared, or that an earlier clause added, is not added again. */
			is_listed = clauses_share_original(clauses, used, source->original);
			if (is_listed == 0)
				is_listed = items_list_original(items, count, source->original);

			if (is_listed != 0)
				continue;

			/* The shared item has no copy of its own. */
			items[count].name = source->name;
			items[count].loc = source->loc;
			items[count].original = source->original;
			items[count].shadow = NULL;
			items[count].original_depth = source->original_depth;
			count++;
		}
	}

	/* Every variable was shared already. */
	if (count == 0)
		return 0;

	/* The shared clause stands at the directive and belongs to the outer leaf. */
	clause = &clauses[used];
	clause->kind = FE_OMP_C_SHARED;
	clause->loc = omp->loc;
	clause->items = items;
	clause->item_count = count;
	clause->leaf = SPLIT_OUTER;

	/* Succeeded: one clause was made. */
	return 1;
}

/*
 * Shares the symbols the combined construct declared out to its leaves.
 *
 * Procedure referenced: [OMP52] 5.1.1 (the iteration variable is private
 * to the loop construct) and 17.2 (the variables of a clause are private to
 * the leaf that takes the clause).
 */
static void
distribute_own(
	struct fe_ctx *ctx,
	const struct fe_omp *omp,
	struct fe_omp *outer,
	struct fe_omp *inner)
{
	unsigned index;
	unsigned leaf;

	/* A shadow of a clause goes where the clause went; the iteration variable to the loop; a deferred shadow to the parallel leaf. */
	for (index = 0; index < omp->own.count; index++) {
		leaf = own_leaf(omp, omp->own.symbols[index]);
		if (leaf == SPLIT_INNER)
			fe_omp_symbols_add(ctx, &inner->own, omp->own.symbols[index]);
		else
			fe_omp_symbols_add(ctx, &outer->own, omp->own.symbols[index]);
	}

	/* The deferred shadows come from the default clause, which is the parallel leaf's. */
	copy_symbols(ctx, &omp->implicit_firstprivate, &outer->implicit_firstprivate);
	copy_symbols(ctx, &omp->none_reported, &outer->none_reported);
}

/*
 * Returns the leaf a shadow of the combined construct belongs to.
 */
static unsigned
own_leaf(
	const struct fe_omp *omp,
	const struct fe_symbol *shadow)
{
	const struct fe_omp_clause *clause;
	unsigned clause_index;
	unsigned item_index;

	/* The shadow of a clause's item goes with the clause. */
	for (clause_index = 0; clause_index < omp->clause_count; clause_index++) {
		clause = &omp->clauses[clause_index];
		for (item_index = 0; item_index < clause->item_count; item_index++) {
			if (clause->items[item_index].shadow == shadow)
				return clause->leaf;
		}
	}

	/* The iteration variable belongs to the loop. */
	if (loop_var_symbol(omp->body) == shadow)
		return SPLIT_INNER;

	/* The rest are deferred shadows of the parallel leaf. */
	return SPLIT_OUTER;
}

/*
 * Copies a symbol set into another, symbol by symbol.
 */
static void
copy_symbols(
	struct fe_ctx *ctx,
	const struct fe_omp_symbols *from,
	struct fe_omp_symbols *to)
{
	unsigned index;

	/* The symbols keep their order. */
	for (index = 0; index < from->count; index++)
		fe_omp_symbols_add(ctx, to, from->symbols[index]);
}
