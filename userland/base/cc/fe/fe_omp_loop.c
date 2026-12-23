/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The canonical loops of OpenMP loop constructs: the form check, the
 * iteration count and the value of the loop variable.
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

/* The deepest expression tree the search for error nodes goes into. */
#define LOOP_TREE_DEPTH_MAX	512U

static struct fe_expr *strip_convert(struct fe_expr *expr);
static int is_error_node(const struct fe_ctx *ctx, const struct fe_expr *expr);
static int tree_has_error(const struct fe_ctx *ctx, const struct fe_expr *expr, unsigned depth);
static int for_has_error(const struct fe_ctx *ctx, const struct fe_stmt *body);
static int is_var_ident(const struct fe_expr *expr, const struct fe_symbol *var);
static const struct fe_type *unsigned_of(struct fe_ctx *ctx, const struct fe_type *type);
static int read_init(struct fe_ctx *ctx, struct fe_stmt *body, struct fe_omp_loop *loop);
static int read_var_type(struct fe_ctx *ctx, const struct zc_loc *loc, struct fe_omp_loop *loop);
static int read_test(struct fe_ctx *ctx, struct fe_stmt *body, struct fe_omp_loop *loop);
static int read_step_form(struct fe_stmt *body, struct fe_omp_loop *loop);
static int read_step(struct fe_ctx *ctx, struct fe_stmt *body, struct fe_omp_loop *loop, int *raw_negative);
static int classify(struct fe_ctx *ctx, struct fe_stmt *body, struct fe_omp_loop *loop, int raw_negative);
static void choose_types(struct fe_ctx *ctx, struct fe_omp_loop *loop);
static struct fe_expr *make_cast(struct fe_ctx *ctx, const struct zc_loc *loc, const struct fe_type *type, struct fe_expr *operand);
static struct fe_expr *make_binary(struct fe_ctx *ctx, const struct zc_loc *loc, enum fe_punct op, struct fe_expr *left, struct fe_expr *right);
static struct fe_expr *make_int(struct fe_ctx *ctx, const struct zc_loc *loc, uint64_t value, const struct fe_type *type);
static struct fe_expr *make_cond(struct fe_ctx *ctx, const struct zc_loc *loc, struct fe_expr *condition, struct fe_expr *first, struct fe_expr *second);
static struct fe_expr *uw_binary(struct fe_ctx *ctx, const struct fe_omp_loop *loop, enum fe_punct op, struct fe_expr *left, struct fe_expr *right);
static struct fe_expr *step_in_uw(struct fe_ctx *ctx, const struct fe_omp_loop *loop, struct fe_expr *stv);
static struct fe_expr *distance_in_uw(struct fe_ctx *ctx, const struct fe_omp_loop *loop, struct fe_expr *lbv, struct fe_expr *ubv);
static struct fe_expr *pointer_value(struct fe_ctx *ctx, const struct fe_omp_loop *loop, struct fe_expr *lbv, struct fe_expr *stv, struct fe_expr *index);

/*
 * Checks the canonical loop of a loop construct and fills its description.
 *
 * Returns 0 when the statement is a canonical loop (omp->loop is set) or
 * the construct is not a loop construct, and -1 after an error.  A loop
 * that holds the stand-in of an error reported earlier is -1 without a new
 * error.
 *
 * Procedure referenced: [OMP52] 4.4.1 (canonical loop nest form, printed
 * pages 87 to 90: the init, the test and the increment, the restriction on
 * the increment with !=).
 */
int
fe_omp_loop_check(
	struct fe_ctx *ctx,
	struct fe_omp *omp)
{
	struct fe_stmt *body;
	struct fe_omp_loop *loop;
	const char *name;
	int status;
	int has_error;
	int raw_negative;

	/* Only the loop constructs have a loop. */
	if (omp->kind != FE_OMP_FOR && omp->kind != FE_OMP_PARALLEL_FOR)
		return 0;

	/* The statement was not read after an error that is reported already. */
	body = omp->body;
	if (body == NULL)
		return 0;

	/* The statement must be a for statement. */
	if (body->kind != FE_S_FOR) {
		name = "for";
		if (omp->kind == FE_OMP_PARALLEL_FOR)
			name = "parallel for";

		zc_error(ctx->diag, &omp->loc, "the '%s' directive must be followed by a for loop", name);
		return -1;
	}

	/* A mistake that is reported already is not reported again. */
	has_error = for_has_error(ctx, body);
	if (has_error != 0)
		return -1;

	loop = zc_arena_alloc(&ctx->arena, sizeof(*loop), 8);
	loop->for_stmt = body;

	/* The init gives the variable and the initial value. */
	status = read_init(ctx, body, loop);
	if (status != 0)
		return -1;

	/* The variable has an integer or a pointer type. */
	status = read_var_type(ctx, &body->loc, loop);
	if (status != 0)
		return -1;

	/* The test gives the relation, the bound and the type of the comparison. */
	status = read_test(ctx, body, loop);
	if (status != 0)
		return -1;

	/* The increment gives the step. */
	raw_negative = 0;
	status = read_step(ctx, body, loop, &raw_negative);
	if (status != 0)
		return -1;

	/* The direction of the variable and the restrictions of the step. */
	status = classify(ctx, body, loop, raw_negative);
	if (status != 0)
		return -1;

	/* The types of the iteration count's rules. */
	choose_types(ctx, loop);
	omp->loop = loop;

	/* Succeeded: the loop is canonical. */
	return 0;
}

/*
 * Builds the expression of the iteration count.
 *
 * The result has the type unsigned long long: zero when the first test
 * fails in the type of the comparison, else the distance and the step
 * computed modulo 2 to the power of the width of the variable, and the
 * division by "step | (step == 0)".
 *
 * Procedure referenced: [OMP52] 4.4.2 (printed page 91, lines 1 to 16: the
 * iteration count of the loop, the type in which it is computed).
 */
struct fe_expr *
fe_omp_loop_count(
	struct fe_ctx *ctx,
	const struct fe_omp_loop *loop,
	struct fe_expr *lbv,
	struct fe_expr *ubv,
	struct fe_expr *stv)
{
	const struct zc_loc *loc;
	const struct fe_type *ull;
	struct fe_expr *first;
	struct fe_expr *start;
	struct fe_expr *step;
	struct fe_expr *distance;
	struct fe_expr *is_zero;
	struct fe_expr *divisor;
	struct fe_expr *quotient;
	struct fe_expr *count;
	struct fe_expr *zero;
	struct fe_expr *unit;
	struct fe_expr *one;
	struct fe_expr *result;

	loc = &loop->for_stmt->loc;
	ull = ctx->basic[FE_TY_ULLONG];

	/* The first test, as the sequential loop makes it (in the type of the comparison). */
	start = lbv;
	if (loop->is_pointer == 0)
		start = make_cast(ctx, loc, loop->cmp_type, lbv);

	if (loop->var_on_left != 0)
		first = make_binary(ctx, loc, loop->relop, start, ubv);
	else
		first = make_binary(ctx, loc, loop->relop, ubv, start);

	/* The step and the distance, in the unsigned type of the variable's width. */
	step = step_in_uw(ctx, loop, stv);
	distance = distance_in_uw(ctx, loop, lbv, ubv);

	/* A step of zero at run time divides by one, so that no target traps. */
	zero = make_int(ctx, loc, 0, loop->uw_type);
	is_zero = make_binary(ctx, loc, FE_P_EQ, step, zero);
	is_zero = make_cast(ctx, loc, loop->uw_type, is_zero);
	divisor = uw_binary(ctx, loop, FE_P_PIPE, step, is_zero);

	/* The count by the relation: the distance for !=, else the steps that fit, plus one. */
	one = make_int(ctx, loc, 1, ull);
	if (loop->relop == FE_P_NE) {
		count = make_cast(ctx, loc, ull, distance);
	} else if (loop->relop == FE_P_LT || loop->relop == FE_P_GT) {
		unit = make_int(ctx, loc, 1, loop->uw_type);
		quotient = uw_binary(ctx, loop, FE_P_MINUS, distance, unit);
		quotient = uw_binary(ctx, loop, FE_P_SLASH, quotient, divisor);
		quotient = make_cast(ctx, loc, ull, quotient);
		count = make_binary(ctx, loc, FE_P_PLUS, quotient, one);
	} else {
		quotient = uw_binary(ctx, loop, FE_P_SLASH, distance, divisor);
		quotient = make_cast(ctx, loc, ull, quotient);
		count = make_binary(ctx, loc, FE_P_PLUS, quotient, one);
	}

	/* No iteration when the first test fails. */
	zero = make_int(ctx, loc, 0, ull);
	result = make_cond(ctx, loc, first, count, zero);

	/* The count expression. */
	return result;
}

/*
 * Builds the expression of the loop variable at a logical iteration.
 *
 * An integer variable is computed in the unsigned type of its width (modulo
 * 2 to the power of the width) and converted to its type; a pointer
 * variable is moved by pointer arithmetic.
 *
 * Procedure referenced: [OMP52] 4.4.2 (the value of the loop variable at
 * a logical iteration is lb plus the iteration number times the step).
 */
struct fe_expr *
fe_omp_loop_value(
	struct fe_ctx *ctx,
	const struct fe_omp_loop *loop,
	struct fe_expr *lbv,
	struct fe_expr *stv,
	struct fe_expr *index)
{
	const struct zc_loc *loc;
	struct fe_expr *start;
	struct fe_expr *step;
	struct fe_expr *position;
	struct fe_expr *offset;
	struct fe_expr *sum;
	struct fe_expr *result;

	loc = &loop->for_stmt->loc;

	/* A pointer variable moves by pointer arithmetic. */
	if (loop->is_pointer != 0) {
		result = pointer_value(ctx, loop, lbv, stv, index);
		return result;
	}

	/* The offset is the iteration number times the step, modulo 2 to the power of the width. */
	step = step_in_uw(ctx, loop, stv);
	position = make_cast(ctx, loc, loop->uw_type, index);
	offset = uw_binary(ctx, loop, FE_P_STAR, position, step);

	/* The value is the initial value moved by the offset in the direction of the loop. */
	start = make_cast(ctx, loc, loop->uw_type, lbv);
	if (loop->increasing != 0)
		sum = uw_binary(ctx, loop, FE_P_PLUS, start, offset);
	else
		sum = uw_binary(ctx, loop, FE_P_MINUS, start, offset);

	result = make_cast(ctx, loc, loop->var_type, sum);

	/* The value expression. */
	return result;
}

/*
 * Returns expr without its implicit conversions.
 */
static struct fe_expr *
strip_convert(
	struct fe_expr *expr)
{
	/* Takes the operand of every conversion the front end inserted. */
	while (expr->kind == FE_E_CONVERT && expr->left != NULL)
		expr = expr->left;

	/* The expression without implicit conversions. */
	return expr;
}

/*
 * Tells whether expr is the stand-in node a reported mistake leaves behind:
 * 1 or 0.  The mark is the same one fe_sema_error makes.
 */
static int
is_error_node(
	const struct fe_ctx *ctx,
	const struct fe_expr *expr)
{
	/* Only an integer node carries the mark. */
	if (expr->kind != FE_E_INT)
		return 0;

	/* The mark is the context itself in the symbol field. */
	if ((const void *)expr->symbol != (const void *)ctx)
		return 0;

	/* The node is the stand-in of a mistake. */
	return 1;
}

/*
 * Tells whether the tree of expr holds a stand-in node of a mistake: 1 or
 * 0.  A tree deeper than the limit is not searched further.
 */
static int
tree_has_error(
	const struct fe_ctx *ctx,
	const struct fe_expr *expr,
	unsigned depth)
{
	unsigned index;
	int found;

	/* An absent operand holds nothing. */
	if (expr == NULL)
		return 0;

	/* The search stops at the limit; the checks after it decide for the rest. */
	if (depth >= LOOP_TREE_DEPTH_MAX)
		return 0;

	/* The node itself. */
	found = is_error_node(ctx, expr);
	if (found != 0)
		return 1;

	/* The operands. */
	found = tree_has_error(ctx, expr->left, depth + 1);
	if (found != 0)
		return 1;

	found = tree_has_error(ctx, expr->right, depth + 1);
	if (found != 0)
		return 1;

	found = tree_has_error(ctx, expr->third, depth + 1);
	if (found != 0)
		return 1;

	/* The arguments of a call. */
	for (index = 0; index < expr->arg_count; index++) {
		found = tree_has_error(ctx, expr->args[index], depth + 1);
		if (found != 0)
			return 1;
	}

	/* No stand-in node. */
	return 0;
}

/*
 * Tells whether the init, the test or the increment of a for statement
 * holds the stand-in node of a mistake: 1 or 0.
 */
static int
for_has_error(
	const struct fe_ctx *ctx,
	const struct fe_stmt *body)
{
	unsigned index;
	unsigned item;
	int found;

	/* The init expression. */
	found = tree_has_error(ctx, body->expr, 0);
	if (found != 0)
		return 1;

	/* The initializers of the declaration in the init. */
	if (body->init_decl != NULL) {
		for (index = 0; index < body->init_decl->decl_count; index++) {
			if (body->init_decl->decls[index].init == NULL)
				continue;

			for (item = 0; item < body->init_decl->decls[index].init->item_count; item++) {
				found = tree_has_error(ctx, body->init_decl->decls[index].init->items[item].value, 0);
				if (found != 0)
					return 1;
			}
		}
	}

	/* The test and the increment. */
	found = tree_has_error(ctx, body->cond, 0);
	if (found != 0)
		return 1;

	found = tree_has_error(ctx, body->step, 0);
	if (found != 0)
		return 1;

	/* No stand-in node. */
	return 0;
}

/*
 * Tells whether expr is the identifier of the loop variable: 1 or 0.
 */
static int
is_var_ident(
	const struct fe_expr *expr,
	const struct fe_symbol *var)
{
	/* The variable is named by an identifier node. */
	if (expr->kind != FE_E_IDENT)
		return 0;

	/* It is the loop variable when it binds to the same symbol. */
	if (expr->symbol != var)
		return 0;

	/* The loop variable. */
	return 1;
}

/*
 * Returns the unsigned integer type of the width of type (an integer type
 * that is not _Bool), or type itself when it is unsigned already.  A plain
 * char stays plain char when the target's char is unsigned.
 */
static const struct fe_type *
unsigned_of(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	int is_signed;

	/* Chooses by kind. */
	switch (type->kind) {
	case FE_TY_CHAR:
		is_signed = fe_type_is_signed(ctx, type);
		if (is_signed != 0)
			return ctx->basic[FE_TY_UCHAR];

		return type;

	case FE_TY_SCHAR:
		return ctx->basic[FE_TY_UCHAR];

	case FE_TY_SHORT:
		return ctx->basic[FE_TY_USHORT];

	case FE_TY_INT:
		return ctx->basic[FE_TY_UINT];

	case FE_TY_LONG:
		return ctx->basic[FE_TY_ULONG];

	case FE_TY_LLONG:
		return ctx->basic[FE_TY_ULLONG];

	default:
		break;
	}

	/* Unsigned already. */
	return type;
}

/*
 * Reads the init of the for statement into the variable and the initial
 * value: 0, or -1 after an error.
 *
 * Procedure referenced: [OMP52] 4.4.1 (init-expr: var = lb, or a
 * declaration of the variable with its initial value).
 */
static int
read_init(
	struct fe_ctx *ctx,
	struct fe_stmt *body,
	struct fe_omp_loop *loop)
{
	struct fe_stmt *declaration;
	struct fe_expr *init;
	struct fe_init *initializer;

	/* A declaration with one declarator and an initializer. */
	if (body->init_decl != NULL) {
		declaration = body->init_decl;
		if (declaration->decl_count != 1) {
			zc_error(ctx->diag, &body->loc, "the init of a canonical loop must have the form 'var = lb'");
			return -1;
		}

		initializer = declaration->decls[0].init;
		if (initializer == NULL || initializer->item_count == 0) {
			zc_error(ctx->diag, &body->loc, "the init of a canonical loop must have the form 'var = lb'");
			return -1;
		}

		loop->var = declaration->decls[0].symbol;
		loop->lb = initializer->items[0].value;

		/* Succeeded: the declared variable and its initializer. */
		return 0;
	}

	/* An assignment to the variable. */
	init = body->expr;
	if (init == NULL || init->kind != FE_E_ASSIGN || init->left == NULL || init->left->kind != FE_E_IDENT || init->right == NULL) {
		zc_error(ctx->diag, &body->loc, "the init of a canonical loop must have the form 'var = lb'");
		return -1;
	}

	loop->var = init->left->symbol;
	loop->lb = init->right;

	/* Succeeded: the assigned variable and its value. */
	return 0;
}

/*
 * Reads the type of the loop variable: 0, or -1 after an error.
 *
 * Procedure referenced: [OMP52] 4.4.1 (the variable has an integer type, or
 * a pointer type for C; this part does not support _Bool, enumerated and
 * bit-precise types).
 */
static int
read_var_type(
	struct fe_ctx *ctx,
	const struct zc_loc *loc,
	struct fe_omp_loop *loop)
{
	const struct fe_type *type;
	const struct fe_type *base;
	int is_complete;

	type = loop->var->type->unqualified;
	loop->var_type = type;

	/* Chooses by the kind of the type. */
	switch (type->kind) {
	case FE_TY_CHAR:
	case FE_TY_SCHAR:
	case FE_TY_UCHAR:
	case FE_TY_SHORT:
	case FE_TY_USHORT:
	case FE_TY_INT:
	case FE_TY_UINT:
	case FE_TY_LONG:
	case FE_TY_ULONG:
	case FE_TY_LLONG:
	case FE_TY_ULLONG:
		/* Succeeded: an integer variable. */
		return 0;

	case FE_TY_POINTER:
		break;

	case FE_TY_BOOL:
	case FE_TY_ENUM:
	case FE_TY_BITINT:
	case FE_TY_UBITINT:
		zc_error(ctx->diag, loc, "an OpenMP loop variable of a _Bool, enumerated or bit-precise type is not supported");
		return -1;

	case FE_TY_INT128:
	case FE_TY_UINT128:
		zc_error(ctx->diag, loc, "an OpenMP loop variable of a 128-bit integer type is not supported");
		return -1;

	default:
		zc_error(ctx->diag, loc, "the loop variable of a canonical loop must have an integer or pointer type");
		return -1;
	}

	/* A pointer variable points to a complete object type of a size known when it is compiled. */
	base = type->base;
	is_complete = fe_type_is_complete(base);
	if (is_complete == 0 || (base->kind == FE_TY_ARRAY && base->is_vla != 0)) {
		zc_error(ctx->diag, loc, "the loop variable of a canonical loop must point to a complete object type");
		return -1;
	}

	loop->is_pointer = 1;
	loop->element_size = fe_type_size(ctx, base, loc);

	/* Succeeded: a pointer variable. */
	return 0;
}

/*
 * Reads the test of the for statement into the relation, the side of the
 * variable, the bound and the type of the comparison: 0, or -1 after an
 * error.
 *
 * Procedure referenced: [OMP52] 4.4.1 (test-expr: var relational-op b, or
 * b relational-op var, with <, <=, >, >= or !=).
 */
static int
read_test(
	struct fe_ctx *ctx,
	struct fe_stmt *body,
	struct fe_omp_loop *loop)
{
	struct fe_expr *test;
	struct fe_expr *left;
	struct fe_expr *right;
	struct fe_expr *bound;
	const struct fe_type *bound_type;
	int left_is_var;
	int right_is_var;
	int same;

	/* The test compares two operands with one of the five relations. */
	test = body->cond;
	if (test == NULL || test->kind != FE_E_BINARY || test->left == NULL || test->right == NULL ||
	    (test->op != FE_P_LT && test->op != FE_P_LE && test->op != FE_P_GT && test->op != FE_P_GE && test->op != FE_P_NE)) {
		zc_error(ctx->diag, &body->loc, "the test of a canonical loop must compare the loop variable with '<', '<=', '>', '>=' or '!='");
		return -1;
	}

	/* The variable is one operand, the conversions the front end inserted aside; an explicit cast hides it. */
	left = strip_convert(test->left);
	right = strip_convert(test->right);
	left_is_var = is_var_ident(left, loop->var);
	right_is_var = is_var_ident(right, loop->var);
	if (left_is_var == right_is_var) {
		zc_error(ctx->diag, &test->loc, "the test of a canonical loop must compare the loop variable with '<', '<=', '>', '>=' or '!='");
		return -1;
	}

	/* The other operand is the bound, kept with its conversion to the type of the comparison. */
	loop->relop = test->op;
	loop->var_on_left = left_is_var;
	if (left_is_var != 0)
		loop->ub = test->right;
	else
		loop->ub = test->left;

	if (loop->ub->type == NULL) {
		zc_error(ctx->diag, &test->loc, "the test of a canonical loop must compare the loop variable with '<', '<=', '>', '>=' or '!='");
		return -1;
	}

	loop->cmp_type = loop->ub->type->unqualified;

	/* A pointer variable has a bound that points to the same type; the front end's own conversion to a common pointer type would hide a different one. */
	if (loop->is_pointer != 0) {
		bound = strip_convert(loop->ub);
		bound_type = bound->type;
		if (bound_type == NULL) {
			zc_error(ctx->diag, &test->loc, "the bound of a canonical loop must point to the same type as the loop variable");
			return -1;
		}

		bound_type = bound_type->unqualified;
		if (bound_type->kind != FE_TY_POINTER && bound_type->kind != FE_TY_ARRAY) {
			zc_error(ctx->diag, &test->loc, "the bound of a canonical loop must point to the same type as the loop variable");
			return -1;
		}

		same = fe_type_compatible_unqualified(bound_type->base, loop->var_type->base);
		if (same == 0) {
			zc_error(ctx->diag, &test->loc, "the bound of a canonical loop must point to the same type as the loop variable");
			return -1;
		}

		/* Succeeded: the bound of a pointer variable. */
		return 0;
	}

	/* An integer variable has an integer bound. */
	same = fe_type_is_integer(loop->cmp_type);
	if (same == 0) {
		zc_error(ctx->diag, &test->loc, "the test of a canonical loop must compare the loop variable with '<', '<=', '>', '>=' or '!='");
		return -1;
	}

	/* Succeeded: the bound of an integer variable. */
	return 0;
}

/*
 * Reads the form of the increment into the step and its sign: 0, or -1
 * when the increment has none of the forms.
 *
 * Procedure referenced: [OMP52] 4.4.1 (incr-expr: ++var, var++, --var,
 * var--, var += incr, var -= incr, var = var + incr, var = incr + var,
 * var = var - incr).
 */
static int
read_step_form(
	struct fe_stmt *body,
	struct fe_omp_loop *loop)
{
	struct fe_expr *incr;
	struct fe_expr *sum;
	struct fe_expr *left;
	struct fe_expr *right;
	int left_is_var;
	int right_is_var;

	incr = body->step;
	if (incr == NULL)
		return -1;

	incr = strip_convert(incr);

	/* Increment and decrement of the variable by one. */
	if (incr->kind == FE_E_PRE_INC || incr->kind == FE_E_POST_INC || incr->kind == FE_E_PRE_DEC || incr->kind == FE_E_POST_DEC) {
		if (incr->left == NULL || is_var_ident(incr->left, loop->var) == 0)
			return -1;

		loop->step = NULL;
		loop->step_negated = 0;
		if (incr->kind == FE_E_PRE_DEC || incr->kind == FE_E_POST_DEC)
			loop->step_negated = 1;

		return 0;
	}

	/* var += incr and var -= incr. */
	if (incr->kind == FE_E_COMPOUND) {
		if (incr->op != FE_P_PLUS && incr->op != FE_P_MINUS)
			return -1;

		if (incr->left == NULL || incr->right == NULL || is_var_ident(incr->left, loop->var) == 0)
			return -1;

		loop->step = incr->right;
		loop->step_negated = 0;
		if (incr->op == FE_P_MINUS)
			loop->step_negated = 1;

		return 0;
	}

	/* var = var + incr, var = incr + var and var = var - incr. */
	if (incr->kind != FE_E_ASSIGN || incr->left == NULL || incr->right == NULL || is_var_ident(incr->left, loop->var) == 0)
		return -1;

	sum = strip_convert(incr->right);
	if (sum->kind != FE_E_BINARY || sum->left == NULL || sum->right == NULL)
		return -1;

	if (sum->op != FE_P_PLUS && sum->op != FE_P_MINUS)
		return -1;

	left = strip_convert(sum->left);
	right = strip_convert(sum->right);
	left_is_var = is_var_ident(left, loop->var);
	right_is_var = is_var_ident(right, loop->var);

	/* The variable comes first in a sum and in a difference. */
	if (left_is_var != 0) {
		loop->step = sum->right;
		loop->step_negated = 0;
		if (sum->op == FE_P_MINUS)
			loop->step_negated = 1;

		return 0;
	}

	/* The variable comes second only in a sum. */
	if (right_is_var != 0 && sum->op == FE_P_PLUS) {
		loop->step = sum->left;
		loop->step_negated = 0;
		return 0;
	}

	/* None of the forms. */
	return -1;
}

/*
 * Reads the increment of the for statement into the step, its sign and
 * its constant value when it has one: 0, or -1 after an error.
 * *raw_negative tells whether the constant is negative in its own type.
 *
 * Procedure referenced: [OMP52] 4.4.1 (incr-expr and its type: an integer
 * for an integer variable and for a pointer variable).
 */
static int
read_step(
	struct fe_ctx *ctx,
	struct fe_stmt *body,
	struct fe_omp_loop *loop,
	int *raw_negative)
{
	struct fe_const constant;
	const struct fe_type *type;
	uint64_t size;
	int status;
	int is_signed;
	int is_integer;
	int is_int128;

	/* The increment has one of the forms. */
	status = read_step_form(body, loop);
	if (status != 0) {
		zc_error(ctx->diag, &body->loc, "the increment of a canonical loop must have the form ++, --, +=, -= or 'var = var + incr'");
		return -1;
	}

	/* An increment by one has a constant step of one. */
	if (loop->step == NULL) {
		loop->step_is_constant = 1;
		loop->step_constant = 1;
		return 0;
	}

	/* The step is an integer, for a pointer variable too. */
	if (loop->step->type == NULL) {
		zc_error(ctx->diag, &body->step->loc, "the increment of a canonical loop must have the form ++, --, +=, -= or 'var = var + incr'");
		return -1;
	}

	is_integer = fe_type_is_integer(loop->step->type);
	if (is_integer == 0) {
		zc_error(ctx->diag, &body->step->loc, "the increment of a canonical loop must have the form ++, --, +=, -= or 'var = var + incr'");
		return -1;
	}

	is_int128 = fe_type_is_int128(loop->step->type);
	if (is_int128 != 0) {
		zc_error(ctx->diag, &body->step->loc, "an OpenMP loop step of a 128-bit integer type is not supported");
		return -1;
	}

	/* A constant step is read in its own type, wide enough to keep its sign. */
	status = fe_const_eval(ctx, loop->step, FE_CONST_INTEGRAL, &constant);
	if (status < 0)
		return -1;

	if (status == 0 || constant.kind != FE_CONST_INT)
		return 0;

	type = constant.type;
	if (type == NULL)
		type = loop->step->type;

	is_signed = fe_type_is_signed(ctx, type);
	size = fe_type_size(ctx, type, &body->step->loc);
	loop->step_is_constant = 1;
	loop->step_constant = (int64_t)zc_int_wrap(constant.bits, (unsigned)(size * 8), is_signed);
	if (is_signed != 0 && loop->step_constant < 0)
		*raw_negative = 1;

	/* Succeeded: a constant step. */
	return 0;
}

/*
 * Decides the direction of the variable and checks the restrictions of the
 * step against it: 0, or -1 after an error.
 *
 * Procedure referenced: [OMP52] 4.4.1 (the increment of a test with != is
 * 1 or -1; the increment moves the variable toward the bound).
 */
static int
classify(
	struct fe_ctx *ctx,
	struct fe_stmt *body,
	struct fe_omp_loop *loop,
	int raw_negative)
{
	int is_unit;
	int effective_negative;

	/* The sign of the step as the loop applies it. */
	effective_negative = raw_negative;
	if (loop->step_negated != 0)
		effective_negative = 1 - raw_negative;

	/* A test with != moves by one, so the sign of the step is the direction. */
	if (loop->relop == FE_P_NE) {
		is_unit = 0;
		if (loop->step_is_constant != 0) {
			if (loop->step_constant == 1)
				is_unit = 1;
			else if (raw_negative != 0 && loop->step_constant == -1)
				is_unit = 1;
		}

		if (is_unit == 0) {
			zc_error(ctx->diag, &body->loc, "with '!=' in the test, the increment of a canonical loop must be 1 or -1");
			return -1;
		}

		loop->increasing = 1 - effective_negative;
		return 0;
	}

	/* The other relations: the variable increases for < and <= with the variable first, or > and >= with it second. */
	loop->increasing = 0;
	if (loop->var_on_left != 0 && (loop->relop == FE_P_LT || loop->relop == FE_P_LE))
		loop->increasing = 1;
	else if (loop->var_on_left == 0 && (loop->relop == FE_P_GT || loop->relop == FE_P_GE))
		loop->increasing = 1;

	/* A constant step is not zero and is toward the bound. */
	if (loop->step_is_constant != 0) {
		if (loop->step_constant == 0) {
			zc_error(ctx->diag, &body->loc, "the increment of a canonical loop must move the loop variable toward the bound");
			return -1;
		}

		if (loop->increasing != 0 && effective_negative != 0) {
			zc_error(ctx->diag, &body->loc, "the increment of a canonical loop must move the loop variable toward the bound");
			return -1;
		}

		if (loop->increasing == 0 && effective_negative == 0) {
			zc_error(ctx->diag, &body->loc, "the increment of a canonical loop must move the loop variable toward the bound");
			return -1;
		}
	}

	/* Succeeded: the direction and the step agree. */
	return 0;
}

/*
 * Chooses the type W of the iteration count's rules and the unsigned type
 * UW of the variable's width.
 *
 * Procedure referenced: [OMP52] 4.4.2 (printed page 91, lines 1 to 7: the
 * type of the iteration count; ptrdiff_t for a pointer variable).
 */
static void
choose_types(
	struct fe_ctx *ctx,
	struct fe_omp_loop *loop)
{
	int variable_signed;
	int compare_signed;

	/* A pointer variable counts in ptrdiff_t. */
	if (loop->is_pointer != 0) {
		loop->count_type = ctx->ptrdiff_type;
		loop->uw_type = unsigned_of(ctx, ctx->ptrdiff_type);
		return;
	}

	/* The unsigned type of the variable's width. */
	loop->uw_type = unsigned_of(ctx, loop->var_type);

	/* A signed variable compared in an unsigned type counts in the unsigned type of its own width. */
	loop->count_type = loop->var_type;
	variable_signed = fe_type_is_signed(ctx, loop->var_type);
	compare_signed = fe_type_is_signed(ctx, loop->cmp_type);
	if (variable_signed != 0 && compare_signed == 0)
		loop->count_type = loop->uw_type;
}

/*
 * Makes the typed node (type)operand.
 */
static struct fe_expr *
make_cast(
	struct fe_ctx *ctx,
	const struct zc_loc *loc,
	const struct fe_type *type,
	struct fe_expr *operand)
{
	struct fe_expr *node;

	/* The cast node, typed by the front end's own rules. */
	node = fe_expr_new(ctx, FE_E_CAST, loc);
	node->type_operand = type;
	node->left = operand;
	node = fe_sema_expr(ctx, node);

	/* The typed cast. */
	return node;
}

/*
 * Makes the typed node left op right.
 */
static struct fe_expr *
make_binary(
	struct fe_ctx *ctx,
	const struct zc_loc *loc,
	enum fe_punct op,
	struct fe_expr *left,
	struct fe_expr *right)
{
	struct fe_expr *node;

	/* The binary node, typed by the usual arithmetic conversions. */
	node = fe_expr_new(ctx, FE_E_BINARY, loc);
	node->op = op;
	node->left = left;
	node->right = right;
	node = fe_sema_expr(ctx, node);

	/* The typed operation. */
	return node;
}

/*
 * Makes the integer constant value in type.
 */
static struct fe_expr *
make_int(
	struct fe_ctx *ctx,
	const struct zc_loc *loc,
	uint64_t value,
	const struct fe_type *type)
{
	struct fe_expr *node;

	/* An int constant first, as the lexer makes one. */
	node = fe_expr_new(ctx, FE_E_INT, loc);
	node->int_value = value;
	node->int_type = FE_ICT_INT;
	node = fe_sema_expr(ctx, node);

	/* Then converted to the type asked for. */
	node = make_cast(ctx, loc, type, node);

	/* The typed constant. */
	return node;
}

/*
 * Makes the typed node condition ? first : second.
 */
static struct fe_expr *
make_cond(
	struct fe_ctx *ctx,
	const struct zc_loc *loc,
	struct fe_expr *condition,
	struct fe_expr *first,
	struct fe_expr *second)
{
	struct fe_expr *node;

	/* The conditional node, typed with the common type of its results. */
	node = fe_expr_new(ctx, FE_E_COND, loc);
	node->left = condition;
	node->right = first;
	node->third = second;
	node = fe_sema_expr(ctx, node);

	/* The typed conditional. */
	return node;
}

/*
 * Makes the operation left op right on values of the unsigned type UW and
 * converts the result back to UW, so that it is the value modulo 2 to the
 * power of UW's width whatever the integer promotions do.  When UW is
 * narrower than int the operands are widened to unsigned int first, so that
 * the operation cannot overflow a signed int.
 */
static struct fe_expr *
uw_binary(
	struct fe_ctx *ctx,
	const struct fe_omp_loop *loop,
	enum fe_punct op,
	struct fe_expr *left,
	struct fe_expr *right)
{
	const struct zc_loc *loc;
	const struct fe_type *work;
	unsigned width_rank;
	unsigned int_rank;
	struct fe_expr *node;

	loc = &loop->for_stmt->loc;

	/* The operands of a narrow type are widened to unsigned int. */
	width_rank = fe_type_rank(loop->uw_type);
	int_rank = fe_type_rank(ctx->basic[FE_TY_INT]);
	if (width_rank < int_rank) {
		work = ctx->basic[FE_TY_UINT];
		left = make_cast(ctx, loc, work, left);
		right = make_cast(ctx, loc, work, right);
	}

	node = make_binary(ctx, loc, op, left, right);
	node = make_cast(ctx, loc, loop->uw_type, node);

	/* The result in UW. */
	return node;
}

/*
 * Builds the step in UW: the step (one without stv) as the loop moves the
 * variable, negated modulo 2 to the power of the width for a variable that
 * moves down by a positive step or up by a negated one.
 */
static struct fe_expr *
step_in_uw(
	struct fe_ctx *ctx,
	const struct fe_omp_loop *loop,
	struct fe_expr *stv)
{
	const struct zc_loc *loc;
	struct fe_expr *step;
	struct fe_expr *zero;
	int decreasing;
	int negated;

	loc = &loop->for_stmt->loc;

	/* The step as written, one for ++ and --. */
	if (stv == NULL)
		step = make_int(ctx, loc, 1, loop->uw_type);
	else
		step = make_cast(ctx, loc, loop->uw_type, stv);

	/* The step is negated when the direction and the written sign differ. */
	decreasing = 1 - loop->increasing;
	negated = loop->step_negated;
	if (decreasing != negated) {
		zero = make_int(ctx, loc, 0, loop->uw_type);
		step = uw_binary(ctx, loop, FE_P_MINUS, zero, step);
	}

	/* The step in UW. */
	return step;
}

/*
 * Builds the distance from the initial value to the bound in UW (in
 * elements for a pointer variable), counted in the direction of the loop.
 */
static struct fe_expr *
distance_in_uw(
	struct fe_ctx *ctx,
	const struct fe_omp_loop *loop,
	struct fe_expr *lbv,
	struct fe_expr *ubv)
{
	const struct zc_loc *loc;
	struct fe_expr *first;
	struct fe_expr *second;
	struct fe_expr *distance;

	loc = &loop->for_stmt->loc;

	/* A pointer variable subtracts the pointers, which gives a number of elements. */
	if (loop->is_pointer != 0) {
		if (loop->increasing != 0)
			distance = make_binary(ctx, loc, FE_P_MINUS, ubv, lbv);
		else
			distance = make_binary(ctx, loc, FE_P_MINUS, lbv, ubv);

		distance = make_cast(ctx, loc, loop->uw_type, distance);
		return distance;
	}

	/* An integer variable subtracts the values in UW, modulo 2 to the power of its width. */
	if (loop->increasing != 0) {
		first = make_cast(ctx, loc, loop->uw_type, ubv);
		second = make_cast(ctx, loc, loop->uw_type, lbv);
	} else {
		first = make_cast(ctx, loc, loop->uw_type, lbv);
		second = make_cast(ctx, loc, loop->uw_type, ubv);
	}

	distance = uw_binary(ctx, loop, FE_P_MINUS, first, second);

	/* The distance in UW. */
	return distance;
}

/*
 * Builds the value of a pointer variable at iteration index: the initial
 * pointer moved by index times the step elements, in ptrdiff_t.
 */
static struct fe_expr *
pointer_value(
	struct fe_ctx *ctx,
	const struct fe_omp_loop *loop,
	struct fe_expr *lbv,
	struct fe_expr *stv,
	struct fe_expr *index)
{
	const struct zc_loc *loc;
	struct fe_expr *step;
	struct fe_expr *zero;
	struct fe_expr *position;
	struct fe_expr *offset;
	struct fe_expr *result;
	int decreasing;
	int negated;

	loc = &loop->for_stmt->loc;

	/* The step in ptrdiff_t, one without stv. */
	if (stv == NULL)
		step = make_int(ctx, loc, 1, loop->count_type);
	else
		step = make_cast(ctx, loc, loop->count_type, stv);

	/* The step is negated when the direction and the written sign differ. */
	decreasing = 1 - loop->increasing;
	negated = loop->step_negated;
	if (decreasing != negated) {
		zero = make_int(ctx, loc, 0, loop->count_type);
		step = make_binary(ctx, loc, FE_P_MINUS, zero, step);
	}

	/* The offset in elements. */
	position = make_cast(ctx, loc, loop->count_type, index);
	offset = make_binary(ctx, loc, FE_P_STAR, position, step);

	/* The pointer moves up or down by the offset; the front end scales it by the element size. */
	if (loop->increasing != 0)
		result = make_binary(ctx, loc, FE_P_PLUS, lbv, offset);
	else
		result = make_binary(ctx, loc, FE_P_MINUS, lbv, offset);

	/* The value expression. */
	return result;
}
