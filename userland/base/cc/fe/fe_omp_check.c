/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The placement, nesting, branch and atomic form checks of OpenMP
 * constructs.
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

/*
 * The state of the walk over the structured block of one construct.
 */
struct check_walk {
	struct fe_ctx *ctx;
	const struct fe_omp *omp;
	unsigned loops;		/* loops entered inside the block */
	unsigned switches;	/* switches entered inside the block */
	int bound_loop;		/* the construct is a loop construct: its for is the loop at depth 1 */
	int in_parallel;	/* the construct or an enclosing construct is a parallel region */
	int in_concurrent;	/* the construct or an enclosing construct is a loop with order(concurrent) */
};

/*
 * What an expression statement is as an update, a write or a compare.
 */
enum update_match {
	UPDATE_NONE,
	UPDATE_FORM,
	UPDATE_WRITE,
	UPDATE_COMPARE
};

/*
 * The parts of the statement of an atomic construct.
 */
struct atomic_form {
	enum fe_omp_atomic_op op;
	int capture_new;
	int value_on_left;
	enum fe_punct binop;
	struct fe_expr *x;
	struct fe_expr *v;
	struct fe_expr *expr;
};

/*
 * One label of a function with the structured block it is in.
 */
struct label_entry {
	const struct fe_symbol *symbol;
	const struct fe_stmt *region;
};

/*
 * One goto of a function with the structured block it is in.
 */
struct goto_entry {
	const struct fe_stmt *stmt;
	const struct fe_stmt *region;
};

static const char *directive_name(const struct fe_omp *omp);
static enum fe_omp_kind leaf_kind(const struct fe_omp *omp);
static int kind_is_worksharing(enum fe_omp_kind kind);
static int kind_is_parallel(enum fe_omp_kind kind);
static int kind_is_stand_alone(enum fe_omp_kind kind);
static int has_order_clause(const struct fe_omp *omp);
static int chain_has_parallel(const struct fe_omp *omp);
static int chain_has_concurrent(const struct fe_omp *omp);
static const struct fe_omp *closest_region(const struct fe_omp *omp);
static int check_concurrent_region(struct fe_ctx *ctx, const struct fe_omp *omp);
static void check_nesting(struct fe_ctx *ctx, const struct fe_omp *omp);
static void check_critical_names(struct fe_ctx *ctx, const struct fe_omp *omp);
static void walk_stmt(struct check_walk *walk, const struct fe_stmt *stmt);
static void walk_expr(struct check_walk *walk, const struct fe_expr *expr);
static void walk_init(struct check_walk *walk, const struct fe_init *init);
static void walk_decl(struct check_walk *walk, const struct fe_stmt *stmt);
static void walk_loop(struct check_walk *walk, const struct fe_stmt *stmt);
static void walk_break(struct check_walk *walk, const struct fe_stmt *stmt);
static struct fe_expr *strip(struct fe_expr *expr);
static int is_binop(enum fe_punct punct);
static int same_lvalue(struct fe_expr *a, struct fe_expr *b);
static int expr_mentions(const struct fe_expr *expr, const struct fe_symbol *symbol);
static int init_mentions(const struct fe_init *init, const struct fe_symbol *symbol);
static void check_memory_order(struct fe_ctx *ctx, const struct fe_omp *omp, enum fe_omp_atomic_op op);
static enum fe_omp_atomic_op atomic_clause_op(const struct fe_omp *omp);
static void check_atomic(struct fe_ctx *ctx, struct fe_omp *omp);
static int read_atomic_form(struct fe_ctx *ctx, const struct fe_omp *omp, struct atomic_form *form);
static int read_capture_form(struct fe_ctx *ctx, const struct fe_omp *omp, struct atomic_form *form);
static struct fe_expr *statement_expr(const struct fe_stmt *stmt);
static enum update_match match_update(struct fe_expr *expr, struct atomic_form *form);
static int check_atomic_operands(struct fe_ctx *ctx, const struct fe_stmt *stmt, const struct atomic_form *form);
static int is_scalar_lvalue(const struct fe_expr *expr);
static int is_unsupported_x(const struct fe_expr *x);
static void report_form(struct fe_ctx *ctx, const struct zc_loc *loc, enum fe_omp_atomic_op op);
static void collect_branches(const struct fe_stmt *stmt, const struct fe_stmt *region, struct zc_vec *labels, struct zc_vec *gotos);

/*
 * Checks the placement and the structured block of a construct.
 *
 * The stand-alone directive position, the regions it may be encountered
 * in, the nesting, every branch that leaves the structured block, va_start
 * and the runtime routines in the block, and the statement of atomic are
 * checked.  Returns 0, or -1 after reporting an error.
 *
 * Procedure referenced: [OMP52] 3.1, 4.3, 4.3.1.3 (atomic structured
 * blocks), 10.3 (order), 15.8.4 (atomic restrictions), 17.1 (nesting).
 */
int
fe_omp_check(
	struct fe_ctx *ctx,
	struct fe_omp *omp)
{
	struct check_walk walk;
	unsigned long errors_before;
	int concurrent_error;

	errors_before = ctx->diag->error_count;

	/*
	 * Procedure referenced: [OMP52] 3.1 (a stand-alone directive is not a
	 * statement: it cannot be a substatement or follow a label).
	 */
	if (kind_is_stand_alone(omp->kind) != 0
	    && (omp->place == FE_OMP_AS_SUBSTATEMENT || omp->place == FE_OMP_AFTER_LABEL))
		zc_error(ctx->diag, &omp->loc, "a stand-alone directive cannot be used as a substatement or after a label");

	/* A construct met in an order(concurrent) region is an error of its own and needs no nesting check. */
	concurrent_error = check_concurrent_region(ctx, omp);
	if (concurrent_error == 0)
		check_nesting(ctx, omp);

	/* The structured block is walked for the branches and the calls that must not be in it. */
	if (omp->body != NULL) {
		walk.ctx = ctx;
		walk.omp = omp;
		walk.loops = 0;
		walk.switches = 0;
		walk.bound_loop = 0;
		if (omp->kind == FE_OMP_FOR || omp->kind == FE_OMP_PARALLEL_FOR)
			walk.bound_loop = 1;

		walk.in_parallel = kind_is_parallel(omp->kind);
		if (walk.in_parallel == 0)
			walk.in_parallel = chain_has_parallel(omp);

		walk.in_concurrent = 0;
		if (has_order_clause(omp) != 0 && (omp->kind == FE_OMP_FOR || omp->kind == FE_OMP_PARALLEL_FOR))
			walk.in_concurrent = 1;

		if (walk.in_concurrent == 0)
			walk.in_concurrent = chain_has_concurrent(omp);

		walk_stmt(&walk, omp->body);
	}

	/* The form and the memory order of an atomic statement. */
	if (omp->kind == FE_OMP_ATOMIC)
		check_atomic(ctx, omp);

	/* Reports whether this construct had an error. */
	if (ctx->diag->error_count != errors_before)
		return -1;

	/* Succeeded: the construct is well placed. */
	return 0;
}

/*
 * Checks the branches of a function body against its constructs.
 *
 * Every label and every goto is recorded with the innermost structured
 * block it is in; a goto to a label of another block enters or leaves a
 * block.  A goto to a label that was never defined has been reported.
 *
 * Procedure referenced: [OMP52] 4.3 (a structured block is entered at its
 * top only and left at its bottom only: no branch into or out of it).
 */
void
fe_omp_check_function(
	struct fe_ctx *ctx,
	struct fe_function *function)
{
	struct zc_vec labels;
	struct zc_vec gotos;
	struct zc_hash table;
	struct label_entry *label;
	struct goto_entry *jump;
	size_t index;

	/* A body that was not read has nothing to check. */
	if (function->body == NULL)
		return;

	/* The labels and the gotos with the blocks they are in. */
	zc_vec_init(&labels, sizeof(struct label_entry));
	zc_vec_init(&gotos, sizeof(struct goto_entry));
	collect_branches(function->body, NULL, &labels, &gotos);

	/* The labels by name; the vector is not changed any more, so its entries stay where they are. */
	zc_hash_init(&table);
	for (index = 0; index < labels.count; index++) {
		label = zc_vec_at(&labels, index);
		zc_hash_put(&table, label->symbol->name, strlen(label->symbol->name), label);
	}

	/* A goto whose label is in another block is an error. */
	for (index = 0; index < gotos.count; index++) {
		jump = zc_vec_at(&gotos, index);
		if (jump->stmt->label == NULL)
			continue;

		label = zc_hash_get(&table, jump->stmt->label->name, strlen(jump->stmt->label->name));
		if (label == NULL)
			continue;

		if (label->region != jump->region)
			zc_error(ctx->diag, &jump->stmt->loc, "a goto statement cannot jump into or out of an OpenMP structured block");
	}

	zc_hash_free(&table);
	zc_vec_free(&gotos);
	zc_vec_free(&labels);
}

/*
 * Returns the spelling of the directive of a construct, for diagnostics.
 */
static const char *
directive_name(
	const struct fe_omp *omp)
{
	/* Each kind has the spelling the program uses. */
	switch (omp->kind) {
	case FE_OMP_PARALLEL:
		return "parallel";
	case FE_OMP_FOR:
		return "for";
	case FE_OMP_SECTIONS:
		return "sections";
	case FE_OMP_SECTION:
		return "section";
	case FE_OMP_SINGLE:
		return "single";
	case FE_OMP_MASTER:
		return "master";
	case FE_OMP_MASKED:
		if (omp->master_spelling != 0)
			return "master";

		return "masked";
	case FE_OMP_CRITICAL:
		return "critical";
	case FE_OMP_ATOMIC:
		return "atomic";
	case FE_OMP_BARRIER:
		return "barrier";
	case FE_OMP_FLUSH:
		return "flush";
	case FE_OMP_PARALLEL_FOR:
		return "parallel for";
	case FE_OMP_PARALLEL_SECTIONS:
		return "parallel sections";
	case FE_OMP_PARALLEL_MASKED:
		if (omp->master_spelling != 0)
			return "parallel master";

		return "parallel masked";
	default:
		break;
	}

	/* The other kinds never reach a check. */
	return "directive";
}

/*
 * Returns the kind a construct counts as when it is the region around
 * another one: a combined construct is its inner leaf, a section is the
 * sections construct it belongs to.
 */
static enum fe_omp_kind
leaf_kind(
	const struct fe_omp *omp)
{
	/* The inner leaf of a combined construct. */
	switch (omp->kind) {
	case FE_OMP_PARALLEL_FOR:
		return FE_OMP_FOR;
	case FE_OMP_PARALLEL_SECTIONS:
		return FE_OMP_SECTIONS;
	case FE_OMP_PARALLEL_MASKED:
		return FE_OMP_MASKED;
	case FE_OMP_MASTER:
		return FE_OMP_MASKED;
	case FE_OMP_SECTION:
		if (omp->parent != NULL)
			return leaf_kind(omp->parent);

		return FE_OMP_SECTIONS;
	default:
		break;
	}

	/* Any other construct is itself. */
	return omp->kind;
}

/*
 * Tells whether a kind is a worksharing construct: 1 or 0.
 */
static int
kind_is_worksharing(
	enum fe_omp_kind kind)
{
	/* for, sections and single share their work among the team. */
	if (kind == FE_OMP_FOR || kind == FE_OMP_SECTIONS || kind == FE_OMP_SINGLE)
		return 1;

	/* No other kind does. */
	return 0;
}

/*
 * Tells whether a kind starts a parallel region: 1 or 0.
 */
static int
kind_is_parallel(
	enum fe_omp_kind kind)
{
	/* parallel and the combined constructs that start with it. */
	if (kind == FE_OMP_PARALLEL || kind == FE_OMP_PARALLEL_FOR
	    || kind == FE_OMP_PARALLEL_SECTIONS || kind == FE_OMP_PARALLEL_MASKED)
		return 1;

	/* No other kind does. */
	return 0;
}

/*
 * Tells whether a kind is a stand-alone directive that has a place: 1 or 0.
 */
static int
kind_is_stand_alone(
	enum fe_omp_kind kind)
{
	/* barrier and flush have no associated statement. */
	if (kind == FE_OMP_BARRIER || kind == FE_OMP_FLUSH)
		return 1;

	/* No other kind is one. */
	return 0;
}

/*
 * Tells whether a construct has an order clause (concurrent is the only
 * argument): 1 or 0.
 */
static int
has_order_clause(
	const struct fe_omp *omp)
{
	unsigned index;

	/* Looks at the clauses as written. */
	for (index = 0; index < omp->clause_count; index++) {
		if (omp->clauses[index].kind == FE_OMP_C_ORDER)
			return 1;
	}

	/* No order clause. */
	return 0;
}

/*
 * Tells whether a construct around omp starts a parallel region: 1 or 0.
 */
static int
chain_has_parallel(
	const struct fe_omp *omp)
{
	const struct fe_omp *parent;

	/* Walks the enclosing constructs, innermost first. */
	for (parent = omp->parent; parent != NULL; parent = parent->parent) {
		if (kind_is_parallel(parent->kind) != 0)
			return 1;
	}

	/* None does. */
	return 0;
}

/*
 * Tells whether a construct around omp is a loop with order(concurrent):
 * 1 or 0.
 */
static int
chain_has_concurrent(
	const struct fe_omp *omp)
{
	const struct fe_omp *parent;

	/* Walks the enclosing constructs, innermost first. */
	for (parent = omp->parent; parent != NULL; parent = parent->parent) {
		if ((parent->kind == FE_OMP_FOR || parent->kind == FE_OMP_PARALLEL_FOR)
		    && has_order_clause(parent) != 0)
			return 1;
	}

	/* None is. */
	return 0;
}

/*
 * Returns the construct whose region omp is closely nested in (a section
 * stands for its sections construct), or NULL at the outermost.
 */
static const struct fe_omp *
closest_region(
	const struct fe_omp *omp)
{
	const struct fe_omp *region;

	region = omp->parent;
	if (region != NULL && region->kind == FE_OMP_SECTION && region->parent != NULL)
		region = region->parent;

	/* The enclosing region, if any. */
	return region;
}

/*
 * Reports a construct met inside a region with order(concurrent): 1 after
 * an error, else 0.
 *
 * Only a parallel region and the constructs that start with parallel may be
 * encountered there; the loop construct is not read by this front end
 * inside one either.
 *
 * Procedure referenced: [OMP52] 10.3 (printed page 233, lines 13 to 24:
 * the constructs a region with order(concurrent) may encounter).
 */
static int
check_concurrent_region(
	struct fe_ctx *ctx,
	const struct fe_omp *omp)
{
	/* Only a construct inside such a loop is of concern. */
	if (chain_has_concurrent(omp) == 0)
		return 0;

	/* A parallel region may be encountered. */
	if (kind_is_parallel(omp->kind) != 0)
		return 0;

	/* Anything else may not. */
	zc_error(ctx->diag, &omp->loc, "a '%s' construct cannot be encountered inside a region with order(concurrent)", directive_name(omp));
	return 1;
}

/*
 * Checks the closely nested regions and the critical names of a construct.
 *
 * Procedure referenced: [OMP52] 17.1 (a worksharing, barrier or masked
 * region may not be closely nested in a worksharing, critical, masked or
 * atomic region, and a masked region not in a worksharing or atomic
 * region; critical regions of the same name may not be nested).
 */
static void
check_nesting(
	struct fe_ctx *ctx,
	const struct fe_omp *omp)
{
	const struct fe_omp *region;
	enum fe_omp_kind around;
	int is_masked;

	/* A combined construct and parallel start a new team: no rule applies to them. */
	if (kind_is_parallel(omp->kind) != 0)
		return;

	/* The critical names are compared along the whole chain. */
	if (omp->kind == FE_OMP_CRITICAL)
		check_critical_names(ctx, omp);

	/* The closest enclosing region. */
	region = closest_region(omp);
	if (region == NULL)
		return;

	around = leaf_kind(region);
	is_masked = 0;
	if (omp->kind == FE_OMP_MASKED || omp->kind == FE_OMP_MASTER)
		is_masked = 1;

	/* A worksharing construct or a barrier in a worksharing, critical, masked or atomic region. */
	if (kind_is_worksharing(omp->kind) != 0 || omp->kind == FE_OMP_BARRIER) {
		if (kind_is_worksharing(around) != 0 || around == FE_OMP_CRITICAL
		    || around == FE_OMP_MASKED || around == FE_OMP_ATOMIC)
			zc_error(ctx->diag, &omp->loc, "a '%s' region cannot be closely nested inside a '%s' region", directive_name(omp), directive_name(region));

		return;
	}

	/* A masked construct in a worksharing or atomic region. */
	if (is_masked != 0) {
		if (kind_is_worksharing(around) != 0 || around == FE_OMP_ATOMIC)
			zc_error(ctx->diag, &omp->loc, "a '%s' region cannot be closely nested inside a '%s' region", directive_name(omp), directive_name(region));
	}
}

/*
 * Reports a critical construct inside a critical construct of the same
 * name (two unnamed ones have the same name).
 */
static void
check_critical_names(
	struct fe_ctx *ctx,
	const struct fe_omp *omp)
{
	const struct fe_omp *parent;
	int same;

	/* Looks at every enclosing critical construct. */
	for (parent = omp->parent; parent != NULL; parent = parent->parent) {
		if (parent->kind != FE_OMP_CRITICAL)
			continue;

		same = 0;
		if (parent->critical_name == NULL && omp->critical_name == NULL)
			same = 1;
		else if (parent->critical_name != NULL && omp->critical_name != NULL
			 && strcmp(parent->critical_name, omp->critical_name) == 0)
			same = 1;

		if (same != 0) {
			zc_error(ctx->diag, &omp->loc, "a critical construct cannot be nested inside a critical construct with the same name");
			return;
		}
	}
}

/*
 * Walks a statement of the structured block of walk->omp.
 *
 * A construct inside it is not entered (it checked itself), except a
 * section, whose statements belong to the sections construct.
 */
static void
walk_stmt(
	struct check_walk *walk,
	const struct fe_stmt *stmt)
{
	unsigned index;

	/* A statement that is not there has nothing in it. */
	if (stmt == NULL)
		return;

	switch (stmt->kind) {
	case FE_S_NULL:
	case FE_S_GOTO:
		break;
	case FE_S_EXPR:
		walk_expr(walk, stmt->expr);
		break;
	case FE_S_DECL:
		walk_decl(walk, stmt);
		break;
	case FE_S_COMPOUND:
		for (index = 0; index < stmt->item_count; index++)
			walk_stmt(walk, stmt->items[index]);

		break;
	case FE_S_IF:
		walk_expr(walk, stmt->expr);
		walk_stmt(walk, stmt->body);
		walk_stmt(walk, stmt->else_body);
		break;
	case FE_S_SWITCH:
		walk_expr(walk, stmt->expr);
		walk->switches++;
		walk_stmt(walk, stmt->body);
		walk->switches--;
		break;
	case FE_S_WHILE:
	case FE_S_DO:
		walk_expr(walk, stmt->expr);
		walk->loops++;
		walk_stmt(walk, stmt->body);
		walk->loops--;
		break;
	case FE_S_FOR:
		walk_loop(walk, stmt);
		break;
	case FE_S_CONTINUE:
		/* Procedure referenced: [OMP52] 4.3 (no branch out of the structured block). */
		if (walk->loops == 0)
			zc_error(walk->ctx->diag, &stmt->loc, "a continue statement cannot leave an OpenMP structured block");

		break;
	case FE_S_BREAK:
		walk_break(walk, stmt);
		break;
	case FE_S_RETURN:
		zc_error(walk->ctx->diag, &stmt->loc, "a return statement cannot leave an OpenMP structured block");
		walk_expr(walk, stmt->expr);
		break;
	case FE_S_LABEL:
		walk_stmt(walk, stmt->body);
		break;
	case FE_S_CASE:
	case FE_S_DEFAULT:
		/* A label of a switch outside the block would be entered from outside. */
		if (walk->switches == 0)
			zc_error(walk->ctx->diag, &stmt->loc, "a case or default label of an enclosing switch cannot be inside an OpenMP structured block");

		walk_stmt(walk, stmt->body);
		break;
	case FE_S_OMP:
		/* The statements of a section are the sections construct's own; every other construct checked itself. */
		if (stmt->omp != NULL && stmt->omp->kind == FE_OMP_SECTION)
			walk_stmt(walk, stmt->body);

		break;
	}
}

/*
 * Walks a for statement: its parts, then its body one loop deeper.
 */
static void
walk_loop(
	struct check_walk *walk,
	const struct fe_stmt *stmt)
{
	/* The init, the test and the step run in the block too. */
	walk_stmt(walk, stmt->init_decl);
	walk_expr(walk, stmt->expr);
	walk_expr(walk, stmt->cond);
	walk_expr(walk, stmt->step);

	/* The body is one loop deeper. */
	walk->loops++;
	walk_stmt(walk, stmt->body);
	walk->loops--;
}

/*
 * Checks a break statement of the block.
 *
 * Procedure referenced: [OMP52] 4.3 (no branch out of the structured
 * block) and 4.4.1 (the final loop body of a canonical loop does not
 * contain a break that terminates the loop, printed page 90).
 */
static void
walk_break(
	struct check_walk *walk,
	const struct fe_stmt *stmt)
{
	/* A break outside every loop and switch of the block leaves it. */
	if (walk->loops == 0 && walk->switches == 0) {
		zc_error(walk->ctx->diag, &stmt->loc, "a break statement cannot leave an OpenMP structured block");
		return;
	}

	/* A break of the construct's own loop would end the iteration space early. */
	if (walk->bound_loop != 0 && walk->loops == 1 && walk->switches == 0)
		zc_error(walk->ctx->diag, &stmt->loc, "a break statement cannot terminate the loop of a '%s' construct", directive_name(walk->omp));
}

/*
 * Walks the initializers of a declaration.
 */
static void
walk_decl(
	struct check_walk *walk,
	const struct fe_stmt *stmt)
{
	unsigned index;

	/* Each declared object may have an initializer and a typeof operand. */
	for (index = 0; index < stmt->decl_count; index++) {
		walk_expr(walk, stmt->decls[index].typeof_expr);
		walk_init(walk, stmt->decls[index].init);
	}
}

/*
 * Walks the values an initializer stores.
 */
static void
walk_init(
	struct check_walk *walk,
	const struct fe_init *init)
{
	unsigned index;

	/* No initializer. */
	if (init == NULL)
		return;

	/* The scalar stores. */
	for (index = 0; index < init->item_count; index++)
		walk_expr(walk, init->items[index].value);
}

/*
 * Walks an expression for va_start in a parallel region and for the calls
 * of OpenMP runtime routines in an order(concurrent) region.
 *
 * Procedure referenced: [OMP52] 10.3 (a region with order(concurrent) does
 * not call the OpenMP runtime routines).  va_start is not allowed in the
 * structured block of a parallel region because the block is moved to a
 * function of its own, which has no variable argument list.
 */
static void
walk_expr(
	struct check_walk *walk,
	const struct fe_expr *expr)
{
	const struct fe_expr *callee;
	unsigned index;

	/* An expression that is not there has nothing in it. */
	if (expr == NULL)
		return;

	/* va_start in a parallel region. */
	if (expr->kind == FE_E_VA_START && walk->in_parallel != 0)
		zc_error(walk->ctx->diag, &expr->loc, "va_start cannot be used inside a parallel region");

	/* A call of a routine of the OpenMP runtime in an order(concurrent) region. */
	if (expr->kind == FE_E_CALL && walk->in_concurrent != 0) {
		callee = strip(expr->left);
		if (callee != NULL && callee->kind == FE_E_IDENT && callee->name != NULL
		    && strncmp(callee->name, "omp_", 4) == 0)
			zc_error(walk->ctx->diag, &expr->loc, "OpenMP runtime routines cannot be called in a region with order(concurrent)");
	}

	/* The operands. */
	walk_expr(walk, expr->left);
	walk_expr(walk, expr->right);
	walk_expr(walk, expr->third);
	for (index = 0; index < expr->arg_count; index++)
		walk_expr(walk, expr->args[index]);

	/* A compound literal's values and the arms of a generic selection. */
	if (expr->kind == FE_E_COMPOUND_LITERAL)
		walk_init(walk, expr->init);

	if (expr->kind == FE_E_GENERIC) {
		for (index = 0; index < expr->assoc_count; index++)
			walk_expr(walk, expr->assocs[index].expr);
	}
}

/*
 * Returns an expression without the implicit conversions around it (NULL
 * stays NULL).
 */
static struct fe_expr *
strip(
	struct fe_expr *expr)
{
	/* The conversions sema inserted are not part of what the program wrote. */
	while (expr != NULL && expr->kind == FE_E_CONVERT)
		expr = expr->left;

	return expr;
}

/*
 * Tells whether punct is one of the binary operators an atomic update may
 * use: 1 or 0.
 *
 * Procedure referenced: [OMP52] 4.3.1.3 (binop is one of +, *, -, /, &, ^,
 * |, <<, >>).
 */
static int
is_binop(
	enum fe_punct punct)
{
	/* The nine operators. */
	switch (punct) {
	case FE_P_PLUS:
	case FE_P_STAR:
	case FE_P_MINUS:
	case FE_P_SLASH:
	case FE_P_AMP:
	case FE_P_CARET:
	case FE_P_PIPE:
	case FE_P_SHL:
	case FE_P_SHR:
		return 1;
	default:
		break;
	}

	/* Any other operator is not. */
	return 0;
}

/*
 * Tells whether two lvalue expressions are the same side-effect-free
 * expression: 1 or 0.  Anything that may have a side effect is not the
 * same as anything.
 */
static int
same_lvalue(
	struct fe_expr *a,
	struct fe_expr *b)
{
	/* The implicit conversions are not compared. */
	a = strip(a);
	b = strip(b);
	if (a == NULL || b == NULL)
		return 0;

	if (a->kind != b->kind)
		return 0;

	/* Each kind that has no side effect is compared by what it names. */
	switch (a->kind) {
	case FE_E_IDENT:
		if (a->symbol == NULL)
			return 0;

		return a->symbol == b->symbol;
	case FE_E_INT:
		return a->int_value == b->int_value;
	case FE_E_DEREF:
	case FE_E_ADDR:
		return same_lvalue(a->left, b->left);
	case FE_E_BINARY:
		if (a->op != b->op)
			return 0;

		if (same_lvalue(a->left, b->left) == 0)
			return 0;

		return same_lvalue(a->right, b->right);
	case FE_E_MEMBER:
	case FE_E_ARROW:
		if (a->member == NULL || a->member != b->member)
			return 0;

		return same_lvalue(a->left, b->left);
	default:
		break;
	}

	/* Anything else is taken to be different. */
	return 0;
}

/*
 * Tells whether an expression names symbol anywhere: 1 or 0.
 */
static int
expr_mentions(
	const struct fe_expr *expr,
	const struct fe_symbol *symbol)
{
	unsigned index;

	/* Nothing in an expression that is not there. */
	if (expr == NULL)
		return 0;

	/* An identifier of the symbol. */
	if (expr->kind == FE_E_IDENT && expr->symbol == symbol)
		return 1;

	/* The operands. */
	if (expr_mentions(expr->left, symbol) != 0 || expr_mentions(expr->right, symbol) != 0
	    || expr_mentions(expr->third, symbol) != 0)
		return 1;

	for (index = 0; index < expr->arg_count; index++) {
		if (expr_mentions(expr->args[index], symbol) != 0)
			return 1;
	}

	/* A compound literal's values and the arms of a generic selection. */
	if (expr->kind == FE_E_COMPOUND_LITERAL && init_mentions(expr->init, symbol) != 0)
		return 1;

	if (expr->kind == FE_E_GENERIC) {
		for (index = 0; index < expr->assoc_count; index++) {
			if (expr_mentions(expr->assocs[index].expr, symbol) != 0)
				return 1;
		}
	}

	/* Not named. */
	return 0;
}

/*
 * Tells whether the values of an initializer name symbol: 1 or 0.
 */
static int
init_mentions(
	const struct fe_init *init,
	const struct fe_symbol *symbol)
{
	unsigned index;

	/* No initializer. */
	if (init == NULL)
		return 0;

	/* The scalar stores. */
	for (index = 0; index < init->item_count; index++) {
		if (expr_mentions(init->items[index].value, symbol) != 0)
			return 1;
	}

	/* Not named. */
	return 0;
}

/*
 * Returns the operation of the atomic clause of a construct (update when
 * none was written).
 */
static enum fe_omp_atomic_op
atomic_clause_op(
	const struct fe_omp *omp)
{
	unsigned index;

	/* The atomic clause carries the operation. */
	for (index = 0; index < omp->clause_count; index++) {
		if (omp->clauses[index].kind == FE_OMP_C_ATOMIC_OP)
			return (enum fe_omp_atomic_op)omp->clauses[index].value;
	}

	/* No clause means update. */
	return FE_OMP_AT_UPDATE;
}

/*
 * Checks the memory-order clause a program wrote against the operation.
 *
 * A clause implied by requires (modifiers 1) is never one of these pairs.
 *
 * Procedure referenced: [OMP52] 15.8.4 (Restrictions, printed page 313:
 * atomic read does not have release, atomic write does not have acquire).
 */
static void
check_memory_order(
	struct fe_ctx *ctx,
	const struct fe_omp *omp,
	enum fe_omp_atomic_op op)
{
	const struct fe_omp_clause *clause;
	unsigned index;

	/* Looks at the clauses the program wrote. */
	for (index = 0; index < omp->clause_count; index++) {
		clause = &omp->clauses[index];
		if (clause->kind != FE_OMP_C_MEM_ORDER || clause->modifiers != 0)
			continue;

		if (op == FE_OMP_AT_READ && clause->value == FE_OMP_MO_RELEASE)
			zc_error(ctx->diag, &clause->loc, "an atomic read cannot have the release memory-order clause");

		if (op == FE_OMP_AT_WRITE && clause->value == FE_OMP_MO_ACQUIRE)
			zc_error(ctx->diag, &clause->loc, "an atomic write cannot have the acquire memory-order clause");
	}
}

/*
 * Checks the memory order and the statement of an atomic construct and
 * fills omp->atomic when the statement has an accepted form.
 *
 * Procedure referenced: [OMP52] 4.3.1.3 (the atomic structured blocks),
 * 15.8.4 (atomic restrictions).
 */
static void
check_atomic(
	struct fe_ctx *ctx,
	struct fe_omp *omp)
{
	struct atomic_form form;
	struct fe_omp_atomic *atomic;
	enum fe_omp_atomic_op op;
	int status;

	op = atomic_clause_op(omp);
	check_memory_order(ctx, omp, op);

	/* A statement that was not read has been reported. */
	if (omp->body == NULL)
		return;

	memset(&form, 0, sizeof(form));
	form.op = op;

	/* The form of the statement by the operation. */
	if (op == FE_OMP_AT_CAPTURE)
		status = read_capture_form(ctx, omp, &form);
	else
		status = read_atomic_form(ctx, omp, &form);

	if (status != 0)
		return;

	/* The operands: types, unsupported forms and x in the expression. */
	status = check_atomic_operands(ctx, omp->body, &form);
	if (status != 0)
		return;

	/* The translation reads the form from here. */
	atomic = zc_arena_alloc(&ctx->arena, sizeof(*atomic), 8);
	atomic->op = form.op;
	atomic->capture_new = 0;
	if (form.op == FE_OMP_AT_CAPTURE)
		atomic->capture_new = form.capture_new;

	atomic->value_on_left = form.value_on_left;
	atomic->binop = form.binop;
	atomic->x = form.x;
	atomic->v = form.v;
	atomic->expr = form.expr;
	omp->atomic = atomic;
}

/*
 * Returns the expression of an expression statement without its implicit
 * conversions, or NULL for another statement.
 */
static struct fe_expr *
statement_expr(
	const struct fe_stmt *stmt)
{
	/* Only an expression statement has one. */
	if (stmt == NULL || stmt->kind != FE_S_EXPR)
		return NULL;

	return strip(stmt->expr);
}

/*
 * Reports that the statement of an atomic construct has no accepted form.
 */
static void
report_form(
	struct fe_ctx *ctx,
	const struct zc_loc *loc,
	enum fe_omp_atomic_op op)
{
	const char *word;
	const char *shape;

	/* The operation and the first form of its table row. */
	switch (op) {
	case FE_OMP_AT_READ:
		word = "read";
		shape = "v = x;";
		break;
	case FE_OMP_AT_WRITE:
		word = "write";
		shape = "x = expr;";
		break;
	case FE_OMP_AT_CAPTURE:
		word = "capture";
		shape = "v = x++;";
		break;
	default:
		word = "update";
		shape = "x++;";
		break;
	}

	zc_error(ctx->diag, loc, "the statement of an atomic %s construct must have the form %s", word, shape);
}

/*
 * Matches an expression against the update forms of [OMP52] 4.3.1.3:
 * x++, x--, ++x, --x, x binop= expr, x = x binop expr, x = expr binop x.
 *
 * Returns UPDATE_FORM and fills x, binop, expr and value_on_left; UPDATE_WRITE
 * for an assignment that is none of them (x and expr are filled);
 * UPDATE_COMPARE for an assignment of a conditional expression; else
 * UPDATE_NONE.  capture_new is set for the forms that give the new value.
 */
static enum update_match
match_update(
	struct fe_expr *expr,
	struct atomic_form *form)
{
	struct fe_expr *x;
	struct fe_expr *right;
	struct fe_expr *operand_left;
	struct fe_expr *operand_right;

	/* No expression. */
	if (expr == NULL)
		return UPDATE_NONE;

	switch (expr->kind) {
	case FE_E_POST_INC:
	case FE_E_POST_DEC:
	case FE_E_PRE_INC:
	case FE_E_PRE_DEC:
		/* x++ and its three relatives add or subtract one. */
		form->x = strip(expr->left);
		form->expr = NULL;
		form->value_on_left = 0;
		form->binop = FE_P_PLUS;
		if (expr->kind == FE_E_POST_DEC || expr->kind == FE_E_PRE_DEC)
			form->binop = FE_P_MINUS;

		form->capture_new = 0;
		if (expr->kind == FE_E_PRE_INC || expr->kind == FE_E_PRE_DEC)
			form->capture_new = 1;

		return UPDATE_FORM;
	case FE_E_COMPOUND:
		/* x binop= expr. */
		if (is_binop(expr->op) == 0)
			return UPDATE_NONE;

		form->x = strip(expr->left);
		form->expr = strip(expr->right);
		form->value_on_left = 0;
		form->binop = expr->op;
		form->capture_new = 1;
		return UPDATE_FORM;
	case FE_E_ASSIGN:
		break;
	default:
		return UPDATE_NONE;
	}

	/* An assignment: x = expr binop x, x = x binop expr, a conditional update or a plain write. */
	x = strip(expr->left);
	right = strip(expr->right);
	form->x = x;
	form->capture_new = 1;
	if (right == NULL)
		return UPDATE_NONE;

	if (right->kind == FE_E_COND)
		return UPDATE_COMPARE;

	if (right->kind == FE_E_BINARY && is_binop(right->op) != 0) {
		operand_left = strip(right->left);
		operand_right = strip(right->right);
		if (same_lvalue(x, operand_left) != 0) {
			form->expr = operand_right;
			form->value_on_left = 0;
			form->binop = right->op;
			return UPDATE_FORM;
		}

		if (same_lvalue(x, operand_right) != 0) {
			form->expr = operand_left;
			form->value_on_left = 1;
			form->binop = right->op;
			return UPDATE_FORM;
		}
	}

	/* Neither side is x: an ordinary write of the right side. */
	form->expr = right;
	return UPDATE_WRITE;
}

/*
 * Reads the statement of an atomic read, write or update construct.
 *
 * Returns 0 with the form filled, or -1 after reporting an error.
 */
static int
read_atomic_form(
	struct fe_ctx *ctx,
	const struct fe_omp *omp,
	struct atomic_form *form)
{
	const struct fe_stmt *stmt;
	struct fe_expr *expr;
	enum update_match match;

	stmt = omp->body;

	/* A conditional update is not supported. */
	if (stmt->kind == FE_S_IF) {
		zc_error(ctx->diag, &stmt->loc, "OpenMP atomic compare forms are not supported");
		return -1;
	}

	expr = statement_expr(stmt);

	/* v = x. */
	if (form->op == FE_OMP_AT_READ) {
		if (expr == NULL || expr->kind != FE_E_ASSIGN) {
			report_form(ctx, &stmt->loc, form->op);
			return -1;
		}

		form->v = strip(expr->left);
		form->x = strip(expr->right);
		return 0;
	}

	/* x = expr. */
	if (form->op == FE_OMP_AT_WRITE) {
		if (expr == NULL || expr->kind != FE_E_ASSIGN) {
			report_form(ctx, &stmt->loc, form->op);
			return -1;
		}

		form->x = strip(expr->left);
		form->expr = strip(expr->right);
		return 0;
	}

	/* The update forms. */
	match = match_update(expr, form);
	if (match == UPDATE_COMPARE) {
		zc_error(ctx->diag, &stmt->loc, "OpenMP atomic compare forms are not supported");
		return -1;
	}

	if (match != UPDATE_FORM) {
		report_form(ctx, &stmt->loc, form->op);
		return -1;
	}

	/* Succeeded: an update. */
	return 0;
}

/*
 * Reads the statement of an atomic capture construct: v = update-expression,
 * { v = x; update } or { update v = x; }.
 *
 * A capture whose update is a plain write of x (v = x = expr; { v = x; x =
 * expr; } and { x = expr; v = x; }) is one of the forms of the specification
 * that this front end does not make yet: an error of its own.
 *
 * Returns 0 with the form filled, or -1 after reporting an error.
 */
static int
read_capture_form(
	struct fe_ctx *ctx,
	const struct fe_omp *omp,
	struct atomic_form *form)
{
	const struct fe_stmt *stmt;
	struct fe_expr *expr;
	struct fe_expr *first;
	struct fe_expr *second;
	struct fe_expr *read_x;
	struct atomic_form update;
	enum update_match match;

	stmt = omp->body;

	/* A conditional update is not supported. */
	if (stmt->kind == FE_S_IF) {
		zc_error(ctx->diag, &stmt->loc, "OpenMP atomic compare forms are not supported");
		return -1;
	}

	/* v = update-expression. */
	if (stmt->kind == FE_S_EXPR) {
		expr = statement_expr(stmt);
		if (expr == NULL || expr->kind != FE_E_ASSIGN) {
			report_form(ctx, &stmt->loc, form->op);
			return -1;
		}

		memset(&update, 0, sizeof(update));
		match = match_update(strip(expr->right), &update);
		if (match == UPDATE_COMPARE) {
			zc_error(ctx->diag, &stmt->loc, "OpenMP atomic compare forms are not supported");
			return -1;
		}

		if (match == UPDATE_WRITE) {
			zc_error(ctx->diag, &stmt->loc, "OpenMP atomic capture with a write is not supported");
			return -1;
		}

		if (match != UPDATE_FORM) {
			report_form(ctx, &stmt->loc, form->op);
			return -1;
		}

		*form = update;
		form->op = FE_OMP_AT_CAPTURE;
		form->v = strip(expr->left);
		return 0;
	}

	/* { v = x; update } or { update v = x; }: two expression statements. */
	if (stmt->kind != FE_S_COMPOUND || stmt->item_count != 2) {
		report_form(ctx, &stmt->loc, form->op);
		return -1;
	}

	if (stmt->items[0]->kind == FE_S_IF || stmt->items[1]->kind == FE_S_IF) {
		zc_error(ctx->diag, &stmt->loc, "OpenMP atomic compare forms are not supported");
		return -1;
	}

	first = statement_expr(stmt->items[0]);
	second = statement_expr(stmt->items[1]);
	if (first == NULL || second == NULL) {
		report_form(ctx, &stmt->loc, form->op);
		return -1;
	}

	/* The read first: v = x, then an update (or a write) of the same x. */
	memset(&update, 0, sizeof(update));
	if (first->kind == FE_E_ASSIGN) {
		read_x = strip(first->right);
		match = match_update(second, &update);
		if ((match == UPDATE_FORM || match == UPDATE_WRITE) && same_lvalue(read_x, update.x) != 0) {
			if (match == UPDATE_WRITE) {
				zc_error(ctx->diag, &stmt->loc, "OpenMP atomic capture with a write is not supported");
				return -1;
			}

			*form = update;
			form->op = FE_OMP_AT_CAPTURE;
			form->capture_new = 0;
			form->v = strip(first->left);
			return 0;
		}
	}

	/* The update (or a write) first, then v = x of the same x. */
	memset(&update, 0, sizeof(update));
	if (second->kind == FE_E_ASSIGN) {
		read_x = strip(second->right);
		match = match_update(first, &update);
		if ((match == UPDATE_FORM || match == UPDATE_WRITE) && same_lvalue(read_x, update.x) != 0) {
			if (match == UPDATE_WRITE) {
				zc_error(ctx->diag, &stmt->loc, "OpenMP atomic capture with a write is not supported");
				return -1;
			}

			*form = update;
			form->op = FE_OMP_AT_CAPTURE;
			form->capture_new = 1;
			form->v = strip(second->left);
			return 0;
		}
	}

	/* The two statements do not make a capture of one x. */
	report_form(ctx, &stmt->loc, form->op);
	return -1;
}

/*
 * Tells whether an expression is an lvalue of a scalar type (an arithmetic
 * type, a pointer or a complex type): 1 or 0.
 */
static int
is_scalar_lvalue(
	const struct fe_expr *expr)
{
	/* It has to be an lvalue with a type. */
	if (expr == NULL || expr->is_lvalue == 0 || expr->type == NULL)
		return 0;

	/* Scalar or complex. */
	if (fe_type_is_scalar(expr->type) != 0 || fe_type_is_complex(expr->type) != 0)
		return 1;

	/* Not a scalar. */
	return 0;
}

/*
 * Tells whether x is a bit-field or has a bit-precise integer type: 1 or 0.
 */
static int
is_unsupported_x(
	const struct fe_expr *x)
{
	/* A member that is a bit-field. */
	if ((x->kind == FE_E_MEMBER || x->kind == FE_E_ARROW) && x->is_bitfield != 0)
		return 1;

	/* A _BitInt. */
	if (x->type != NULL && fe_type_is_bitint(x->type) != 0)
		return 1;

	/* Neither. */
	return 0;
}

/*
 * Checks the operands of an atomic statement once its form is known:
 * x and v are lvalues of scalar type, x is not a bit-field or a bit-precise
 * integer, and neither the expression nor v names x.  Reports at most one
 * error: 0, or -1.
 *
 * Procedure referenced: [OMP52] 4.3.1.3 (x and v are lvalue expressions of
 * scalar type; the evaluation of expr, and of v, does not access x).
 */
static int
check_atomic_operands(
	struct fe_ctx *ctx,
	const struct fe_stmt *stmt,
	const struct atomic_form *form)
{
	/* x is an lvalue of scalar type. */
	if (is_scalar_lvalue(form->x) == 0) {
		zc_error(ctx->diag, &stmt->loc, "the x of an atomic construct must be an lvalue of scalar type");
		return -1;
	}

	/* So is v. */
	if (form->v != NULL && is_scalar_lvalue(form->v) == 0) {
		zc_error(ctx->diag, &stmt->loc, "the x of an atomic construct must be an lvalue of scalar type");
		return -1;
	}

	/* A bit-field or a bit-precise integer cannot be updated atomically in place. */
	if (is_unsupported_x(form->x) != 0) {
		zc_error(ctx->diag, &stmt->loc, "OpenMP atomic on a bit-field or a bit-precise integer is not supported");
		return -1;
	}

	/* The expression and v do not name a variable x. */
	if (form->x->kind == FE_E_IDENT && form->x->symbol != NULL) {
		if (expr_mentions(form->expr, form->x->symbol) != 0 || expr_mentions(form->v, form->x->symbol) != 0) {
			zc_error(ctx->diag, &stmt->loc, "the expression of an atomic construct must not access x");
			return -1;
		}
	}

	/* Succeeded: the operands are accepted. */
	return 0;
}

/*
 * Records the labels and the gotos of a statement with the structured
 * block each is in (region: the FE_S_OMP statement of the innermost
 * construct that has an associated statement, NULL outside).
 */
static void
collect_branches(
	const struct fe_stmt *stmt,
	const struct fe_stmt *region,
	struct zc_vec *labels,
	struct zc_vec *gotos)
{
	struct label_entry *label;
	struct goto_entry *jump;
	unsigned index;

	/* A statement that is not there has nothing in it. */
	if (stmt == NULL)
		return;

	/* A label belongs to the block it is in. */
	if (stmt->kind == FE_S_LABEL && stmt->label != NULL) {
		label = zc_vec_push(labels);
		label->symbol = stmt->label;
		label->region = region;
	}

	/* So does a goto. */
	if (stmt->kind == FE_S_GOTO) {
		jump = zc_vec_push(gotos);
		jump->stmt = stmt;
		jump->region = region;
	}

	/* A construct with an associated statement is a block of its own, a section included. */
	if (stmt->kind == FE_S_OMP) {
		if (stmt->body != NULL)
			collect_branches(stmt->body, stmt, labels, gotos);

		return;
	}

	/* The statements inside it. */
	for (index = 0; index < stmt->item_count; index++)
		collect_branches(stmt->items[index], region, labels, gotos);

	collect_branches(stmt->init_decl, region, labels, gotos);
	collect_branches(stmt->body, region, labels, gotos);
	collect_branches(stmt->else_body, region, labels, gotos);
}
