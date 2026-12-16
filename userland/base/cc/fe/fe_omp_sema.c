/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The data-sharing attributes of OpenMP constructs and the restrictions
 * of their clauses.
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

static struct fe_symbol *loop_var_symbol(const struct fe_stmt *body);
static int clause_is_data_sharing(enum fe_omp_clause_kind kind);
static int clause_privatizes(enum fe_omp_clause_kind kind);
static const char *clause_name(enum fe_omp_clause_kind kind);
static const char *reduction_name(int op);
static unsigned check_duplicates(struct fe_ctx *ctx, const struct fe_omp *omp);
static unsigned check_leaf(struct fe_ctx *ctx, struct fe_omp *leaf);
static int check_item(struct fe_ctx *ctx, const struct fe_omp *leaf, const struct fe_omp_clause *clause, const struct fe_omp_item *item);
static int type_is_const(const struct fe_type *type);
static int reduction_accepts_type(int op, const struct fe_type *type);
static const struct fe_omp *enclosing_parallel(const struct fe_omp *leaf);
static int is_automatic(const struct fe_symbol *symbol, unsigned depth);
static void add_binding(struct fe_omp *leaf, const struct fe_omp_clause *clause, const struct fe_omp_item *item);
static void add_implicit_bindings(struct fe_omp *leaf);
static int leaf_lists_shadow(const struct fe_omp *leaf, const struct fe_symbol *shadow);

/*
 * Decides the data-sharing attributes and checks the clauses.
 *
 * The written directive is checked for a variable in two data-sharing
 * clauses; each leaf construct (the two leaves of a combined construct, or
 * the construct itself) then has its items checked and its bindings made.
 * Returns 0, or -1 after reporting an error.
 *
 * Procedure referenced: [OMP52] 5.4 (a list item can be in only one of the
 * data-sharing clauses of a directive, except firstprivate with
 * lastprivate), 5.3 (the restrictions of the privatizing clauses), 5.5.5
 * (the reduction types) and 5.5.8 (the reduction clause).
 */
int
fe_omp_sema(
	struct fe_ctx *ctx,
	struct fe_omp *omp)
{
	unsigned errors;

	/* The directive as written: a variable is in one clause only. */
	errors = check_duplicates(ctx, omp);

	/* A combined construct is checked leaf by leaf. */
	if (omp->split_outer != NULL) {
		errors += check_leaf(ctx, omp->split_outer);
		errors += check_leaf(ctx, omp->split_inner);
	} else {
		errors += check_leaf(ctx, omp);
	}

	/* The passes after this one run only when nothing was reported. */
	if (errors != 0)
		return -1;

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
 * Tells whether a clause kind lists variables with a data-sharing meaning
 * (private, firstprivate, lastprivate, reduction or shared): 1 or 0.
 */
static int
clause_is_data_sharing(
	enum fe_omp_clause_kind kind)
{
	/* shared names variables without making a copy. */
	if (kind == FE_OMP_C_SHARED)
		return 1;

	return clause_privatizes(kind);
}

/*
 * Tells whether a clause kind gives each thread a copy of its variables
 * (private, firstprivate, lastprivate or reduction): 1 or 0.
 */
static int
clause_privatizes(
	enum fe_omp_clause_kind kind)
{
	/* The four clauses that make a copy. */
	if (kind == FE_OMP_C_PRIVATE || kind == FE_OMP_C_FIRSTPRIVATE || kind == FE_OMP_C_LASTPRIVATE || kind == FE_OMP_C_REDUCTION)
		return 1;

	return 0;
}

/*
 * Returns the spelling of a data-sharing clause for a diagnostic.
 */
static const char *
clause_name(
	enum fe_omp_clause_kind kind)
{
	/* private, firstprivate, lastprivate and reduction; shared is the rest. */
	if (kind == FE_OMP_C_PRIVATE)
		return "private";

	if (kind == FE_OMP_C_FIRSTPRIVATE)
		return "firstprivate";

	if (kind == FE_OMP_C_LASTPRIVATE)
		return "lastprivate";

	if (kind == FE_OMP_C_REDUCTION)
		return "reduction";

	return "shared";
}

/*
 * Returns the spelling of a reduction identifier for a diagnostic.
 *
 * Procedure referenced: [OMP52] 5.5.3 (Table 5.1, the reduction
 * identifiers of C).
 */
static const char *
reduction_name(
	int op)
{
	/* The operators. */
	if (op == FE_OMP_RED_ADD)
		return "+";

	if (op == FE_OMP_RED_SUB)
		return "-";

	if (op == FE_OMP_RED_MUL)
		return "*";

	if (op == FE_OMP_RED_AND)
		return "&";

	if (op == FE_OMP_RED_OR)
		return "|";

	if (op == FE_OMP_RED_XOR)
		return "^";

	if (op == FE_OMP_RED_LAND)
		return "&&";

	if (op == FE_OMP_RED_LOR)
		return "||";

	/* The names. */
	if (op == FE_OMP_RED_MAX)
		return "max";

	return "min";
}

/*
 * Reports each variable that two data-sharing clauses of the written
 * directive name (once per variable), except firstprivate with
 * lastprivate, and returns the number of errors.
 *
 * Procedure referenced: [OMP52] 5.4 (a list item may appear in at most one
 * of the clauses private, firstprivate, lastprivate, reduction and shared
 * of a directive, and in both firstprivate and lastprivate).
 */
static unsigned
check_duplicates(
	struct fe_ctx *ctx,
	const struct fe_omp *omp)
{
	const struct fe_omp_clause *clause;
	const struct fe_omp_clause *earlier;
	const struct fe_omp_item *item;
	struct fe_omp_symbols reported;
	unsigned clause_index;
	unsigned item_index;
	unsigned earlier_clause;
	unsigned earlier_item;
	unsigned errors;
	int is_pair;
	int is_duplicate;

	memset(&reported, 0, sizeof(reported));
	errors = 0;

	/* Each item is compared with the items before it, in the clauses' order. */
	for (clause_index = 0; clause_index < omp->clause_count; clause_index++) {
		clause = &omp->clauses[clause_index];
		if (clause_is_data_sharing(clause->kind) == 0)
			continue;

		for (item_index = 0; item_index < clause->item_count; item_index++) {
			item = &clause->items[item_index];
			if (item->original == NULL)
				continue;

			/* One error per variable. */
			if (fe_omp_symbols_has(&reported, item->original) != 0)
				continue;

			is_duplicate = 0;
			for (earlier_clause = 0; earlier_clause <= clause_index && is_duplicate == 0; earlier_clause++) {
				earlier = &omp->clauses[earlier_clause];
				if (clause_is_data_sharing(earlier->kind) == 0)
					continue;

				for (earlier_item = 0; earlier_item < earlier->item_count; earlier_item++) {
					/* Only the items before this one. */
					if (earlier_clause == clause_index && earlier_item >= item_index)
						break;

					if (earlier->items[earlier_item].original != item->original)
						continue;

					/* firstprivate with lastprivate is the one pair that is allowed. */
					is_pair = 0;
					if (earlier->kind == FE_OMP_C_FIRSTPRIVATE && clause->kind == FE_OMP_C_LASTPRIVATE)
						is_pair = 1;

					if (earlier->kind == FE_OMP_C_LASTPRIVATE && clause->kind == FE_OMP_C_FIRSTPRIVATE)
						is_pair = 1;

					if (is_pair == 0) {
						is_duplicate = 1;
						break;
					}
				}
			}

			if (is_duplicate != 0) {
				zc_error(ctx->diag, &item->loc, "'%s' appears in more than one data-sharing clause", item->name);
				fe_omp_symbols_add(ctx, &reported, item->original);
				errors++;
			}
		}
	}

	return errors;
}

/*
 * Checks the items of a leaf construct and makes its bindings; returns the
 * number of errors.
 *
 * Only parallel, for, sections and single decide data-sharing here; the
 * other constructs have no binding.
 *
 * Procedure referenced: [OMP52] 5.1.1 (the data-sharing attributes) and
 * 5.3 to 5.5.8 (the restrictions of the clauses).
 */
static unsigned
check_leaf(
	struct fe_ctx *ctx,
	struct fe_omp *leaf)
{
	const struct fe_omp_clause *clause;
	unsigned total;
	unsigned clause_index;
	unsigned item_index;
	unsigned errors;
	int status;

	/* The other constructs have nothing to decide. */
	if (leaf->kind != FE_OMP_PARALLEL && leaf->kind != FE_OMP_FOR && leaf->kind != FE_OMP_SECTIONS && leaf->kind != FE_OMP_SINGLE)
		return 0;

	/* The table has a binding for each item and each symbol the leaf declared, at most. */
	total = leaf->own.count;
	for (clause_index = 0; clause_index < leaf->clause_count; clause_index++)
		total += leaf->clauses[clause_index].item_count;

	if (total != 0)
		leaf->bindings = zc_arena_alloc(&ctx->arena, (size_t)total * sizeof(*leaf->bindings), 8);

	leaf->binding_count = 0;

	/* The items in the clauses' order; an item with an error makes no binding. */
	errors = 0;
	for (clause_index = 0; clause_index < leaf->clause_count; clause_index++) {
		clause = &leaf->clauses[clause_index];
		if (clause_is_data_sharing(clause->kind) == 0)
			continue;

		for (item_index = 0; item_index < clause->item_count; item_index++) {
			if (clause->items[item_index].original == NULL)
				continue;

			status = check_item(ctx, leaf, clause, &clause->items[item_index]);
			if (status != 0) {
				errors++;
				continue;
			}

			add_binding(leaf, clause, &clause->items[item_index]);
		}
	}

	/* What the leaf declared without a clause naming it: the loop variable and the default clause's copies. */
	add_implicit_bindings(leaf);

	return errors;
}

/*
 * Checks one item of a clause of a leaf: 0, or -1 after reporting an error
 * (one at most per item).
 *
 * Procedure referenced: [OMP52] 5.1.1 (a threadprivate variable and the
 * iteration variable of the loop), 5.3 (a list item of a privatizing
 * clause: not const except in firstprivate, a complete type), 5.4.4 and
 * 5.4.5 (worksharing firstprivate and lastprivate of a variable private in
 * the parallel region), 5.5.5 (reduction types) and 5.5.8 (reduction of a
 * variable shared in the parallel region).
 */
static int
check_item(
	struct fe_ctx *ctx,
	const struct fe_omp *leaf,
	const struct fe_omp_clause *clause,
	const struct fe_omp_item *item)
{
	const struct fe_omp *region;
	const struct fe_symbol *original;
	const struct fe_symbol *loop_var;
	const struct fe_type *type;
	const char *name;
	int is_const;

	original = item->original;
	name = clause_name(clause->kind);

	/* A threadprivate variable cannot be named in a data-sharing clause. */
	if (original->is_thread_local != 0) {
		zc_error(ctx->diag, &item->loc, "'%s' is threadprivate and cannot appear in a '%s' clause", item->name, name);
		return -1;
	}

	/* The iteration variable of the loop is private and lastprivate only. */
	if (leaf->kind == FE_OMP_FOR && clause->kind != FE_OMP_C_PRIVATE && clause->kind != FE_OMP_C_LASTPRIVATE) {
		loop_var = loop_var_symbol(leaf->body);
		if (loop_var != NULL) {
			if ((clause->kind == FE_OMP_C_SHARED && loop_var->shadowed == original) || (clause->kind != FE_OMP_C_SHARED && loop_var == item->shadow)) {
				zc_error(ctx->diag, &item->loc, "the loop iteration variable '%s' cannot appear in a '%s' clause", item->name, name);
				return -1;
			}
		}
	}

	/* shared makes no copy, so the rest is for the clauses that do. */
	if (clause->kind == FE_OMP_C_SHARED)
		return 0;

	/* A copy of a const variable could not be written (firstprivate only reads the original into it). */
	type = original->type;
	is_const = type_is_const(type);
	if (is_const != 0 && clause->kind != FE_OMP_C_FIRSTPRIVATE) {
		zc_error(ctx->diag, &item->loc, "'%s' has a const-qualified type and cannot appear in a '%s' clause", item->name, name);
		return -1;
	}

	/* A copy needs the size of the type. */
	if (fe_type_is_complete(type) == 0) {
		zc_error(ctx->diag, &item->loc, "'%s' has an incomplete type and cannot appear in a '%s' clause", item->name, name);
		return -1;
	}

	if (fe_type_is_variably_modified(type) != 0) {
		zc_error(ctx->diag, &item->loc, "OpenMP clause '%s' with a variably modified type is not supported", name);
		return -1;
	}

	/* The reduction identifier must fit the type. */
	if (clause->kind == FE_OMP_C_REDUCTION) {
		if (type->kind == FE_TY_ARRAY) {
			zc_error(ctx->diag, &item->loc, "OpenMP clause 'reduction' with an array is not supported");
			return -1;
		}

		if (reduction_accepts_type(clause->value, type) == 0) {
			zc_error(ctx->diag, &item->loc, "reduction identifier '%s' cannot be used with the type of '%s'", reduction_name(clause->value), item->name);
			return -1;
		}
	}

	/* A worksharing construct's copy starts from, or combines into, the variable of the parallel region it binds to. */
	if (leaf->kind != FE_OMP_FOR && leaf->kind != FE_OMP_SECTIONS && leaf->kind != FE_OMP_SINGLE)
		return 0;

	if (clause->kind == FE_OMP_C_PRIVATE)
		return 0;

	region = enclosing_parallel(leaf);
	if (region == NULL)
		return 0;

	if (item->original_depth < region->scope_depth)
		return 0;

	if (is_automatic(original, item->original_depth) == 0)
		return 0;

	/* The variable is private in the parallel region. */
	if (clause->kind == FE_OMP_C_REDUCTION) {
		zc_error(ctx->diag, &item->loc, "'%s' must be shared in the enclosing parallel region", item->name);
		return -1;
	}

	zc_error(ctx->diag, &item->loc, "'%s' is private in the enclosing parallel region and cannot appear in a '%s' clause", item->name, name);
	return -1;
}

/*
 * Tells whether a type, or the element type of an array, is const: 1 or 0.
 *
 * Procedure referenced: [OMP52] 5.3 (a list item of a copy clause cannot
 * have a const-qualified type; an array has the qualifiers of its
 * elements).
 */
static int
type_is_const(
	const struct fe_type *type)
{
	/* The array's elements carry the qualifier. */
	while (type != NULL) {
		if ((type->quals & FE_QUAL_CONST) != 0)
			return 1;

		if (type->kind != FE_TY_ARRAY)
			break;

		type = type->base;
	}

	return 0;
}

/*
 * Tells whether a reduction identifier can combine a type: 1 or 0.
 *
 * Procedure referenced: [OMP52] 5.5.5 (the reduction identifiers of C:
 * & | ^ for integer types, max and min for real types, the others for
 * arithmetic types).
 */
static int
reduction_accepts_type(
	int op,
	const struct fe_type *type)
{
	/* The bitwise operators need an integer. */
	if (op == FE_OMP_RED_AND || op == FE_OMP_RED_OR || op == FE_OMP_RED_XOR) {
		if (fe_type_is_integer(type) != 0)
			return 1;

		return 0;
	}

	/* max and min need an ordered arithmetic type: not a complex one. */
	if (op == FE_OMP_RED_MAX || op == FE_OMP_RED_MIN) {
		if (fe_type_is_arithmetic(type) != 0 && fe_type_is_complex(type) == 0)
			return 1;

		return 0;
	}

	/* The others take any arithmetic type; a complex type is arithmetic. */
	if (fe_type_is_arithmetic(type) != 0 || fe_type_is_complex(type) != 0)
		return 1;

	return 0;
}

/*
 * Returns the parallel region a worksharing leaf binds to (the innermost
 * enclosing parallel construct or combined parallel construct), or NULL
 * for an orphaned one.
 *
 * Procedure referenced: [OMP52] 11.1 (a worksharing region binds to the
 * innermost enclosing parallel region).
 */
static const struct fe_omp *
enclosing_parallel(
	const struct fe_omp *leaf)
{
	const struct fe_omp *scan;

	/* A combined construct stands for its parallel leaf (they have the same scope depth). */
	for (scan = leaf->parent; scan != NULL; scan = scan->parent) {
		if (scan->kind == FE_OMP_PARALLEL || scan->kind == FE_OMP_PARALLEL_FOR || scan->kind == FE_OMP_PARALLEL_SECTIONS || scan->kind == FE_OMP_PARALLEL_MASKED)
			return scan;
	}

	return NULL;
}

/*
 * Tells whether a variable of a block or a function is of automatic storage
 * duration: 1 or 0.
 *
 * Procedure referenced: [C17] 6.2.4p4 (an object of no linkage declared
 * without static has automatic storage duration).
 */
static int
is_automatic(
	const struct fe_symbol *symbol,
	unsigned depth)
{
	/* The file scope has none; a variable with linkage, a static one or a thread-local one is not automatic. */
	if (depth == 0)
		return 0;

	if (symbol->is_thread_local != 0 || symbol->linkage != FE_LINK_NONE)
		return 0;

	if (symbol->storage == FE_SC_STATIC || symbol->storage == FE_SC_EXTERN)
		return 0;

	return 1;
}

/*
 * Adds the binding of one item to the table of a leaf, once per variable;
 * a variable in firstprivate and lastprivate has one FIRSTLASTPRIVATE
 * binding.
 */
static void
add_binding(
	struct fe_omp *leaf,
	const struct fe_omp_clause *clause,
	const struct fe_omp_item *item)
{
	struct fe_omp_binding *binding;
	enum fe_omp_ds ds;
	unsigned index;

	/* The attribute the clause gives. */
	ds = FE_OMP_DS_SHARED;
	if (clause->kind == FE_OMP_C_PRIVATE)
		ds = FE_OMP_DS_PRIVATE;
	else if (clause->kind == FE_OMP_C_FIRSTPRIVATE)
		ds = FE_OMP_DS_FIRSTPRIVATE;
	else if (clause->kind == FE_OMP_C_LASTPRIVATE)
		ds = FE_OMP_DS_LASTPRIVATE;
	else if (clause->kind == FE_OMP_C_REDUCTION)
		ds = FE_OMP_DS_REDUCTION;

	/* A variable already decided is merged or left alone. */
	for (index = 0; index < leaf->binding_count; index++) {
		binding = &leaf->bindings[index];
		if (binding->original != item->original)
			continue;

		if ((binding->ds == FE_OMP_DS_FIRSTPRIVATE && ds == FE_OMP_DS_LASTPRIVATE) || (binding->ds == FE_OMP_DS_LASTPRIVATE && ds == FE_OMP_DS_FIRSTPRIVATE))
			binding->ds = FE_OMP_DS_FIRSTLASTPRIVATE;

		return;
	}

	/* A new binding. */
	binding = &leaf->bindings[leaf->binding_count];
	binding->original = item->original;
	binding->shadow = item->shadow;
	if (ds == FE_OMP_DS_SHARED)
		binding->shadow = NULL;

	binding->ds = ds;
	binding->red_op = 0;
	if (ds == FE_OMP_DS_REDUCTION)
		binding->red_op = clause->value;

	binding->implicit = 0;
	leaf->binding_count++;
}

/*
 * Tells whether a clause item of a leaf has a shadow: 1 or 0.
 */
static int
leaf_lists_shadow(
	const struct fe_omp *leaf,
	const struct fe_symbol *shadow)
{
	const struct fe_omp_clause *clause;
	unsigned clause_index;
	unsigned item_index;

	/* A shadow a clause named is that clause's binding. */
	for (clause_index = 0; clause_index < leaf->clause_count; clause_index++) {
		clause = &leaf->clauses[clause_index];
		if (clause_is_data_sharing(clause->kind) == 0)
			continue;

		for (item_index = 0; item_index < clause->item_count; item_index++) {
			if (clause->items[item_index].shadow == shadow)
				return 1;
		}
	}

	return 0;
}

/*
 * Adds the bindings of the symbols a leaf declared that no clause named:
 * the iteration variable and the copies the default clause made.
 *
 * Procedure referenced: [OMP52] 5.1.1 (the iteration variable is private;
 * a variable named in a construct with default(private) or
 * default(firstprivate) gets that attribute).
 */
static void
add_implicit_bindings(
	struct fe_omp *leaf)
{
	struct fe_omp_binding *binding;
	const struct fe_symbol *loop_var;
	struct fe_symbol *shadow;
	unsigned index;

	/* A for construct's iteration variable. */
	loop_var = NULL;
	if (leaf->kind == FE_OMP_FOR)
		loop_var = loop_var_symbol(leaf->body);

	for (index = 0; index < leaf->own.count; index++) {
		shadow = leaf->own.symbols[index];
		if (leaf_lists_shadow(leaf, shadow) != 0)
			continue;

		binding = &leaf->bindings[leaf->binding_count];
		binding->original = shadow->shadowed;
		binding->shadow = shadow;
		binding->ds = FE_OMP_DS_PRIVATE;
		binding->red_op = 0;
		binding->implicit = 1;

		/* A copy of default(firstprivate) starts from the original. */
		if (shadow != loop_var && fe_omp_symbols_has(&leaf->implicit_firstprivate, shadow) != 0)
			binding->ds = FE_OMP_DS_FIRSTPRIVATE;

		leaf->binding_count++;
	}
}
