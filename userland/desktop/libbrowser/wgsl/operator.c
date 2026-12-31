/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The unary and binary operators of WGSL and those of the compound
 * assignments: the shapes and scalar kinds each takes, the type of the result,
 * the type each side is taken as, and the value of the operator on constants.
 *
 * The sides take one scalar kind (expression.c chooses it), a matrix product
 * is computed column by column and each multiplication and addition of it is
 * rounded on its own.  When only one side is a constant, a divisor of zero and
 * a shift as wide as the type or wider are still refused.
 */

#include "wgsl/check-internal.h"

#include <errno.h>
#include <string.h>

/* The texts of the refusals. */
#define OPERATOR_NOT_OPERATOR	"these types cannot be used with this operator"
#define OPERATOR_ZERO_DIVIDE	"the value is divided by zero"
#define OPERATOR_SHIFT_WIDE	"the shift is as wide as the type or wider"

/* The most scalars a value of a scalar, vector or matrix has, and the bits of a shifted integer. */
#define OPERATOR_SLOTS		16U
#define OPERATOR_BITS		32U

/* The sets of scalar kinds the operators take, a bit for each. */
#define OPERATOR_BOOL		(1U << WGSL_TYPE_BOOL)
#define OPERATOR_INTEGERS	((1U << WGSL_TYPE_ABSTRACT_INT) | (1U << WGSL_TYPE_I32) | (1U << WGSL_TYPE_U32))
#define OPERATOR_FLOATS		((1U << WGSL_TYPE_ABSTRACT_FLOAT) | (1U << WGSL_TYPE_F32) | (1U << WGSL_TYPE_F16))
#define OPERATOR_NUMBERS	(OPERATOR_INTEGERS | OPERATOR_FLOATS)
#define OPERATOR_SIGNED		(OPERATOR_NUMBERS & ~(1U << WGSL_TYPE_U32))

/* What a type is made of, as the operators see it. */
enum operator_form {
	OPERATOR_OTHER,
	OPERATOR_SCALAR,
	OPERATOR_VECTOR,
	OPERATOR_MATRIX
};

/* A type as a form, a scalar kind, columns (1 for a vector) and rows. */
struct operator_shape {
	enum operator_form form;
	uint32_t kind;
	uint32_t columns;
	uint32_t rows;
};

/* What a binary operator does, once its sides are known to fit it. */
struct operator_plan {
	struct operator_shape left;	/* what each side is taken as */
	struct operator_shape right;
	struct operator_shape result;
};

static void operator_shape_of(const struct wgsl_types *types, uint32_t type, struct operator_shape *shape);
static int operator_type(struct wgsl_checker *checker, uint32_t node, const struct operator_shape *shape, uint32_t *type);
static int operator_refuse(struct wgsl_checker *checker, uint32_t node);
static uint32_t operator_kind(uint32_t allowed, uint32_t left, uint32_t right, int constant);
static int operator_plan(uint32_t operator, const struct operator_shape *left, const struct operator_shape *right, int constant, struct operator_plan *plan);
static uint32_t operator_of_assignment(uint32_t sign);
static int operator_plan_shift(const struct operator_shape *left, const struct operator_shape *right, int constant, struct operator_plan *plan);
static int operator_plan_arithmetic(uint32_t operator, const struct operator_shape *left, const struct operator_shape *right, int constant, struct operator_plan *plan);
static int operator_plan_product(const struct operator_shape *left, const struct operator_shape *right, int constant, struct operator_plan *plan);
static int operator_plan_same(uint32_t operator, const struct operator_shape *left, const struct operator_shape *right, int constant, struct operator_plan *plan);
static int operator_one_side(struct wgsl_checker *checker, uint32_t node, uint32_t operator, uint32_t right);
static uint32_t operator_width(const struct operator_shape *shape);
static int operator_compute(struct wgsl_checker *checker, uint32_t node, uint32_t type, uint32_t *number);
static int operator_product(const struct wgsl_values *values, const struct operator_shape *left_shape, const struct operator_shape *right_shape, uint32_t left, uint32_t right, union wgsl_slot *slots, const char **why);

/*
 * Applies -, ~ or ! to its operand, component by component.
 */
int
wgsl_operator_unary(
	struct wgsl_checker *checker,
	uint32_t node)
{
	const struct wgsl_node *expression;
	struct operator_shape shape;
	const char *why;
	uint32_t operand;
	uint32_t type;
	uint32_t allowed;
	uint32_t number;
	uint32_t made;
	uint32_t stage;
	int quiet;
	int status;

	/* The operand is loaded. */
	expression = &checker->checked->module->nodes[node];
	operand = expression->a;
	status = wgsl_expression_value(checker, operand, &type);
	if (status != 0)
		return status;

	/* Negation is of the signed numbers, ~ of the integers, ! of bool; none of a matrix. */
	allowed = OPERATOR_SIGNED;
	if (expression->detail == WGSL_TOKEN_TILDE)
		allowed = OPERATOR_INTEGERS;
	if (expression->detail == WGSL_TOKEN_BANG)
		allowed = OPERATOR_BOOL;
	operator_shape_of(&checker->checked->types, type, &shape);
	if (shape.form != OPERATOR_SCALAR && shape.form != OPERATOR_VECTOR)
		return operator_refuse(checker, node);
	if ((allowed & (1U << shape.kind)) == 0U)
		return operator_refuse(checker, node);
	status = wgsl_expression_use(checker, operand, type);
	if (status != 0)
		return status;

	/* A constant operand that is evaluated gives a value. */
	stage = checker->checked->node_stages[operand];
	quiet = wgsl_expression_quiet(checker, node);
	number = checker->checked->node_constants[operand];
	made = 0;
	if (stage == WGSL_STAGE_CONST && quiet == 0 && number != 0U) {
		why = NULL;
		status = wgsl_operator_unary_value(&checker->checked->values, &checker->checked->types, expression->detail, number, type, &made, &why);
		if (status != 0)
			return wgsl_check_made(checker, node, status, why);
	}
	wgsl_expression_give(checker, node, type, (enum wgsl_stage)stage, made);

	/* Succeeded: the result of the operator. */
	return 0;
}

/*
 * Applies a binary operator to its two sides.
 */
int
wgsl_operator_binary(
	struct wgsl_checker *checker,
	uint32_t node)
{
	const struct wgsl_node *expression;
	struct operator_shape left_shape;
	struct operator_shape right_shape;
	struct operator_plan plan;
	uint32_t left;
	uint32_t right;
	uint32_t left_type;
	uint32_t right_type;
	uint32_t type;
	uint32_t made;
	uint32_t stage;
	uint32_t other;
	int constant;
	int fits;
	int quiet;
	int status;

	/* Both sides are loaded. */
	expression = &checker->checked->module->nodes[node];
	left = expression->a;
	right = expression->b;
	status = wgsl_expression_value(checker, left, &left_type);
	if (status != 0)
		return status;
	status = wgsl_expression_value(checker, right, &right_type);
	if (status != 0)
		return status;

	/* The stage is the later of the two, and an abstract kind stays only when both are constants. */
	stage = checker->checked->node_stages[left];
	other = checker->checked->node_stages[right];
	constant = 0;
	if (stage == WGSL_STAGE_CONST && other == WGSL_STAGE_CONST)
		constant = 1;
	if (other > stage)
		stage = other;

	/* Each group of operators takes its own shapes and kinds. */
	operator_shape_of(&checker->checked->types, left_type, &left_shape);
	operator_shape_of(&checker->checked->types, right_type, &right_shape);
	if (left_shape.form == OPERATOR_OTHER || right_shape.form == OPERATOR_OTHER)
		return operator_refuse(checker, node);
	fits = operator_plan(expression->detail, &left_shape, &right_shape, constant, &plan);
	if (fits == 0)
		return operator_refuse(checker, node);

	/* Each side is taken as the type the operator works on. */
	status = operator_type(checker, node, &plan.left, &left_type);
	if (status != 0)
		return status;
	status = wgsl_expression_use(checker, left, left_type);
	if (status != 0)
		return status;
	status = operator_type(checker, node, &plan.right, &right_type);
	if (status != 0)
		return status;
	status = wgsl_expression_use(checker, right, right_type);
	if (status != 0)
		return status;
	status = operator_type(checker, node, &plan.result, &type);
	if (status != 0)
		return status;

	/* Two constants are computed; one constant side can already be wrong. */
	quiet = wgsl_expression_quiet(checker, node);
	made = 0;
	if (quiet == 0) {
		if (constant != 0) {
			status = operator_compute(checker, node, type, &made);
			if (status != 0)
				return status;
		} else {
			status = operator_one_side(checker, node, expression->detail, right);
			if (status != 0)
				return status;
		}
	}
	wgsl_expression_give(checker, node, type, (enum wgsl_stage)stage, made);

	/* Succeeded: the result of the operator. */
	return 0;
}

/*
 * Checks the operator of a compound assignment, whose left side is what the
 * place holds: the result must be of that type, and the right side is taken as
 * the operator takes it.
 */
int
wgsl_operator_compound(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t store)
{
	const struct wgsl_node *statement;
	struct operator_shape left_shape;
	struct operator_shape right_shape;
	struct operator_plan plan;
	uint32_t operator;
	uint32_t right;
	uint32_t right_type;
	uint32_t type;
	int fits;
	int quiet;
	int status;

	/* The right side is loaded. */
	statement = &checker->checked->module->nodes[node];
	right = statement->b;
	status = wgsl_expression_value(checker, right, &right_type);
	if (status != 0)
		return status;

	/* The sides fit as those of the operator alone would, the left one being no constant. */
	operator = operator_of_assignment(statement->detail);
	operator_shape_of(&checker->checked->types, store, &left_shape);
	operator_shape_of(&checker->checked->types, right_type, &right_shape);
	if (left_shape.form == OPERATOR_OTHER || right_shape.form == OPERATOR_OTHER)
		return operator_refuse(checker, node);
	fits = operator_plan(operator, &left_shape, &right_shape, 0, &plan);
	if (fits == 0)
		return operator_refuse(checker, node);

	/* What comes out is what goes back into the place. */
	status = operator_type(checker, node, &plan.result, &type);
	if (status != 0)
		return status;
	if (type != store)
		return operator_refuse(checker, node);

	/* The right side is taken as the operator takes it, and a constant one can already be wrong. */
	status = operator_type(checker, node, &plan.right, &right_type);
	if (status != 0)
		return status;
	status = wgsl_expression_use(checker, right, right_type);
	if (status != 0)
		return status;
	quiet = wgsl_expression_quiet(checker, node);
	if (quiet == 0) {
		status = operator_one_side(checker, node, operator, right);
		if (status != 0)
			return status;
	}

	/* Succeeded: the operator fits the place. */
	return 0;
}

/*
 * Makes the value of -, ~ or ! applied to each component of a value, as a value
 * of a type.
 */
int
wgsl_operator_unary_value(
	struct wgsl_values *values,
	const struct wgsl_types *types,
	uint32_t operator,
	uint32_t operand,
	uint32_t type,
	uint32_t *number,
	const char **why)
{
	const struct wgsl_value *value;
	struct operator_shape shape;
	union wgsl_slot slots[OPERATOR_SLOTS];
	union wgsl_slot slot;
	uint32_t index;
	uint32_t width;
	int status;

	/* The operand's shape. */
	value = wgsl_value_at(values, operand);
	operator_shape_of(types, value->type, &shape);
	width = operator_width(&shape);

	/* Each component. */
	for (index = 0; index < width; index++) {
		slot = wgsl_value_slot(values, operand, index);
		status = wgsl_scalar_unary((enum wgsl_token_kind)operator, shape.kind, slot, &slots[index], why);
		if (status != 0)
			return status;
	}
	status = wgsl_value_make(values, types, type, slots, number, why);
	if (status != 0)
		return status;

	/* Succeeded: the value of the operator. */
	return 0;
}

/*
 * Makes the value of a binary operator other than && and || applied to two
 * values, as a value of a type: a scalar goes with each component of the other
 * side, and a product with a matrix in it is computed column by column.
 */
int
wgsl_operator_binary_value(
	struct wgsl_values *values,
	const struct wgsl_types *types,
	uint32_t operator,
	uint32_t left,
	uint32_t right,
	uint32_t type,
	uint32_t *number,
	const char **why)
{
	const struct wgsl_value *value;
	struct operator_shape left_shape;
	struct operator_shape right_shape;
	union wgsl_slot slots[OPERATOR_SLOTS];
	union wgsl_slot first;
	union wgsl_slot second;
	uint32_t index;
	uint32_t width;
	uint32_t other;
	int product;
	int status;

	/* The two shapes; each value is of the type its side is taken as. */
	value = wgsl_value_at(values, left);
	operator_shape_of(types, value->type, &left_shape);
	value = wgsl_value_at(values, right);
	operator_shape_of(types, value->type, &right_shape);

	/* A matrix times a matrix or a vector is a product. */
	product = 0;
	if (operator == WGSL_TOKEN_STAR) {
		if (left_shape.form == OPERATOR_MATRIX && right_shape.form != OPERATOR_SCALAR)
			product = 1;
		if (left_shape.form == OPERATOR_VECTOR && right_shape.form == OPERATOR_MATRIX)
			product = 1;
	}

	/* A product, or the operator on each pair of components. */
	if (product != 0) {
		status = operator_product(values, &left_shape, &right_shape, left, right, slots, why);
		if (status != 0)
			return status;
	} else {
		width = operator_width(&left_shape);
		other = operator_width(&right_shape);
		if (other > width)
			width = other;
		for (index = 0; index < width; index++) {
			first = wgsl_value_slot(values, left, left_shape.form == OPERATOR_SCALAR ? 0U : index);
			second = wgsl_value_slot(values, right, right_shape.form == OPERATOR_SCALAR ? 0U : index);
			status = wgsl_scalar_binary((enum wgsl_token_kind)operator, left_shape.kind, first, second, &slots[index], why);
			if (status != 0)
				return status;
		}
	}
	status = wgsl_value_make(values, types, type, slots, number, why);
	if (status != 0)
		return status;

	/* Succeeded: the value of the operator. */
	return 0;
}

/*
 * Refuses a right side that no left side can go with: a zero divisor of
 * integers, or a shift as wide as the type or wider.
 */
int
wgsl_operator_right_value(
	const struct wgsl_values *values,
	const struct wgsl_types *types,
	uint32_t operator,
	uint32_t right,
	const char **why)
{
	const struct wgsl_value *value;
	struct operator_shape shape;
	union wgsl_slot slot;
	uint32_t index;
	uint32_t width;
	int divides;
	int shifts;

	/* Only division of integers and shifts have such right sides. */
	value = wgsl_value_at(values, right);
	operator_shape_of(types, value->type, &shape);
	divides = 0;
	if (operator == WGSL_TOKEN_SLASH || operator == WGSL_TOKEN_PERCENT)
		divides = 1;
	if ((OPERATOR_INTEGERS & (1U << shape.kind)) == 0U)
		divides = 0;
	shifts = 0;
	if (operator == WGSL_TOKEN_SHIFT_LEFT || operator == WGSL_TOKEN_SHIFT_RIGHT)
		shifts = 1;

	/* Each component. */
	width = operator_width(&shape);
	for (index = 0; index < width; index++) {
		slot = wgsl_value_slot(values, right, index);
		if (divides != 0 && slot.integer == 0) {
			*why = OPERATOR_ZERO_DIVIDE;
			return EINVAL;
		}
		if (shifts != 0 && slot.integer >= (int64_t)OPERATOR_BITS) {
			*why = OPERATOR_SHIFT_WIDE;
			return EINVAL;
		}
	}

	/* Succeeded: the right side is allowed. */
	return 0;
}

/* Reads what a type is made of. */
static void
operator_shape_of(
	const struct wgsl_types *types,
	uint32_t type,
	struct operator_shape *shape)
{
	const struct wgsl_type *found;

	memset(shape, 0, sizeof(*shape));
	found = wgsl_type_at(types, type);
	switch (found->kind) {
	case WGSL_TYPE_BOOL:
	case WGSL_TYPE_I32:
	case WGSL_TYPE_U32:
	case WGSL_TYPE_F32:
	case WGSL_TYPE_F16:
	case WGSL_TYPE_ABSTRACT_INT:
	case WGSL_TYPE_ABSTRACT_FLOAT:
		shape->form = OPERATOR_SCALAR;
		shape->kind = found->kind;
		shape->columns = 1;
		shape->rows = 1;
		break;
	case WGSL_TYPE_VECTOR:
		shape->form = OPERATOR_VECTOR;
		shape->kind = found->element;
		shape->columns = 1;
		shape->rows = found->count;
		break;
	case WGSL_TYPE_MATRIX:
		shape->form = OPERATOR_MATRIX;
		shape->kind = found->element;
		shape->columns = found->count;
		shape->rows = found->detail;
		break;
	default:
		shape->form = OPERATOR_OTHER;
		break;
	}
}

/* Gives the type of a shape, making it when the module has not yet. */
static int
operator_type(
	struct wgsl_checker *checker,
	uint32_t node,
	const struct operator_shape *shape,
	uint32_t *type)
{
	const char *why;
	int status;

	/* A scalar's type number is its kind. */
	*type = shape->kind;
	why = NULL;
	status = 0;
	if (shape->form == OPERATOR_VECTOR)
		status = wgsl_type_vector(&checker->checked->types, shape->kind, shape->rows, type, &why);
	else if (shape->form == OPERATOR_MATRIX)
		status = wgsl_type_matrix(&checker->checked->types, shape->kind, shape->columns, shape->rows, type, &why);
	if (status != 0)
		return wgsl_check_made(checker, node, status, why);

	/* Succeeded: the type. */
	return 0;
}

/* Refuses an operator at the whole of its expression. */
static int
operator_refuse(
	struct wgsl_checker *checker,
	uint32_t node)
{
	int status;

	status = wgsl_check_refuse(checker, node, OPERATOR_NOT_OPERATOR);
	return status;
}

/* Chooses the one kind two sides take, or 0. */
static uint32_t
operator_kind(
	uint32_t allowed,
	uint32_t left,
	uint32_t right,
	int constant)
{
	struct wgsl_share share;
	uint32_t kind;

	wgsl_share_begin(&share, allowed);
	wgsl_share_add(&share, left);
	wgsl_share_add(&share, right);
	kind = wgsl_share_choose(&share, constant);
	return kind;
}

/* Finds what a binary operator does with two sides; 0 when they do not fit it. */
static int
operator_plan(
	uint32_t operator,
	const struct operator_shape *left,
	const struct operator_shape *right,
	int constant,
	struct operator_plan *plan)
{
	int fits;

	/* Each group of operators takes its own shapes and kinds. */
	memset(plan, 0, sizeof(*plan));
	switch (operator) {
	case WGSL_TOKEN_SHIFT_LEFT:
	case WGSL_TOKEN_SHIFT_RIGHT:
		fits = operator_plan_shift(left, right, constant, plan);
		break;
	case WGSL_TOKEN_PLUS:
	case WGSL_TOKEN_MINUS:
	case WGSL_TOKEN_STAR:
	case WGSL_TOKEN_SLASH:
	case WGSL_TOKEN_PERCENT:
		fits = operator_plan_arithmetic(operator, left, right, constant, plan);
		break;
	default:
		fits = operator_plan_same(operator, left, right, constant, plan);
		break;
	}

	/* Succeeded: whether the sides fit. */
	return fits;
}

/* The operator a compound assignment's sign applies. */
static uint32_t
operator_of_assignment(
	uint32_t sign)
{
	/* Each sign applies the operator it is named after. */
	switch (sign) {
	case WGSL_TOKEN_PLUS_ASSIGN:
		return WGSL_TOKEN_PLUS;
	case WGSL_TOKEN_MINUS_ASSIGN:
		return WGSL_TOKEN_MINUS;
	case WGSL_TOKEN_STAR_ASSIGN:
		return WGSL_TOKEN_STAR;
	case WGSL_TOKEN_SLASH_ASSIGN:
		return WGSL_TOKEN_SLASH;
	case WGSL_TOKEN_PERCENT_ASSIGN:
		return WGSL_TOKEN_PERCENT;
	case WGSL_TOKEN_AND_ASSIGN:
		return WGSL_TOKEN_AND;
	case WGSL_TOKEN_OR_ASSIGN:
		return WGSL_TOKEN_OR;
	case WGSL_TOKEN_CARET_ASSIGN:
		return WGSL_TOKEN_CARET;
	case WGSL_TOKEN_SHIFT_LEFT_ASSIGN:
		return WGSL_TOKEN_SHIFT_LEFT;
	default:
		return WGSL_TOKEN_SHIFT_RIGHT;
	}
}

/*
 * A shift takes an integer scalar or vector and, of the same shape, a number of
 * bits that converts to u32; the result has the left side's type, which is i32
 * for an abstract left side and a right side that is no constant.
 */
static int
operator_plan_shift(
	const struct operator_shape *left,
	const struct operator_shape *right,
	int constant,
	struct operator_plan *plan)
{
	struct wgsl_share share;
	uint32_t kind;

	if (left->form == OPERATOR_MATRIX || left->form != right->form || left->rows != right->rows)
		return 0;
	if ((OPERATOR_INTEGERS & (1U << left->kind)) == 0U)
		return 0;
	if (right->kind != WGSL_TYPE_ABSTRACT_INT && right->kind != WGSL_TYPE_U32)
		return 0;

	/* The left side alone chooses its kind. */
	wgsl_share_begin(&share, OPERATOR_INTEGERS);
	wgsl_share_add(&share, left->kind);
	kind = wgsl_share_choose(&share, constant);
	if (kind == 0U)
		return 0;

	plan->left = *left;
	plan->left.kind = kind;
	plan->right = *right;
	plan->right.kind = WGSL_TYPE_U32;
	plan->result = plan->left;
	return 1;
}

/*
 * The arithmetic operators take scalars and vectors of numbers, a vector with a
 * vector of its size or a scalar; + and - also two matrices of one shape, and
 * * the matrix products.
 */
static int
operator_plan_arithmetic(
	uint32_t operator,
	const struct operator_shape *left,
	const struct operator_shape *right,
	int constant,
	struct operator_plan *plan)
{
	uint32_t kind;
	int matrices;

	matrices = 0;
	if (left->form == OPERATOR_MATRIX || right->form == OPERATOR_MATRIX)
		matrices = 1;
	if (operator == WGSL_TOKEN_STAR && matrices != 0)
		return operator_plan_product(left, right, constant, plan);

	/* Matrices add and subtract one with another of the same shape, in floating point. */
	if (matrices != 0) {
		if (operator != WGSL_TOKEN_PLUS && operator != WGSL_TOKEN_MINUS)
			return 0;
		if (left->form != right->form || left->columns != right->columns || left->rows != right->rows)
			return 0;
		kind = operator_kind(OPERATOR_FLOATS, left->kind, right->kind, constant);
		if (kind == 0U)
			return 0;
		plan->left = *left;
		plan->left.kind = kind;
		plan->right = plan->left;
		plan->result = plan->left;
		return 1;
	}

	/* A vector is as long as the vector with it. */
	if (left->form == OPERATOR_VECTOR && right->form == OPERATOR_VECTOR && left->rows != right->rows)
		return 0;
	kind = operator_kind(OPERATOR_NUMBERS, left->kind, right->kind, constant);
	if (kind == 0U)
		return 0;
	plan->left = *left;
	plan->left.kind = kind;
	plan->right = *right;
	plan->right.kind = kind;
	plan->result = plan->left;
	if (left->form == OPERATOR_SCALAR)
		plan->result = plan->right;
	return 1;
}

/*
 * A matrix times a scalar keeps its shape; a matrix times a vector, a vector
 * times a matrix and a matrix times a matrix multiply by columns, the inner
 * sizes being equal.
 */
static int
operator_plan_product(
	const struct operator_shape *left,
	const struct operator_shape *right,
	int constant,
	struct operator_plan *plan)
{
	uint32_t kind;

	kind = operator_kind(OPERATOR_FLOATS, left->kind, right->kind, constant);
	if (kind == 0U)
		return 0;
	plan->left = *left;
	plan->left.kind = kind;
	plan->right = *right;
	plan->right.kind = kind;

	/* By a scalar, each component is multiplied. */
	if (left->form == OPERATOR_SCALAR) {
		plan->result = plan->right;
		return 1;
	}
	if (right->form == OPERATOR_SCALAR) {
		plan->result = plan->left;
		return 1;
	}

	/* A vector on the left is a row of the matrix's rows, one on the right a column of its columns. */
	plan->result.kind = kind;
	if (left->form == OPERATOR_VECTOR) {
		if (left->rows != right->rows)
			return 0;
		plan->result.form = OPERATOR_VECTOR;
		plan->result.columns = 1;
		plan->result.rows = right->columns;
		return 1;
	}
	if (right->form == OPERATOR_VECTOR) {
		if (right->rows != left->columns)
			return 0;
		plan->result.form = OPERATOR_VECTOR;
		plan->result.columns = 1;
		plan->result.rows = left->rows;
		return 1;
	}
	if (left->columns != right->rows)
		return 0;
	plan->result.form = OPERATOR_MATRIX;
	plan->result.columns = right->columns;
	plan->result.rows = left->rows;
	return 1;
}

/*
 * The comparisons, the bit operators and the logical ones take two sides of one
 * shape; a comparison gives bool of that shape.
 */
static int
operator_plan_same(
	uint32_t operator,
	const struct operator_shape *left,
	const struct operator_shape *right,
	int constant,
	struct operator_plan *plan)
{
	uint32_t allowed;
	uint32_t kind;
	int compares;

	if (left->form == OPERATOR_MATRIX || left->form != right->form || left->rows != right->rows)
		return 0;

	compares = 0;
	switch (operator) {
	case WGSL_TOKEN_EQUAL:
	case WGSL_TOKEN_NOT_EQUAL:
		allowed = OPERATOR_NUMBERS | OPERATOR_BOOL;
		compares = 1;
		break;
	case WGSL_TOKEN_LESS:
	case WGSL_TOKEN_LESS_EQUAL:
	case WGSL_TOKEN_GREATER:
	case WGSL_TOKEN_GREATER_EQUAL:
		allowed = OPERATOR_NUMBERS;
		compares = 1;
		break;
	case WGSL_TOKEN_AND:
	case WGSL_TOKEN_OR:
		allowed = OPERATOR_INTEGERS | OPERATOR_BOOL;
		break;
	case WGSL_TOKEN_CARET:
		allowed = OPERATOR_INTEGERS;
		break;
	default:
		/* && and || are of single bools. */
		if (left->form != OPERATOR_SCALAR)
			return 0;
		allowed = OPERATOR_BOOL;
		break;
	}

	kind = operator_kind(allowed, left->kind, right->kind, constant);
	if (kind == 0U)
		return 0;
	plan->left = *left;
	plan->left.kind = kind;
	plan->right = plan->left;
	plan->result = plan->left;
	if (compares != 0)
		plan->result.kind = WGSL_TYPE_BOOL;
	return 1;
}

/*
 * Refuses, when only the right side is a constant, an integer division or
 * remainder by zero and a shift as wide as the type or wider.
 */
static int
operator_one_side(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t operator,
	uint32_t right)
{
	const char *why;
	uint32_t number;
	int status;

	/* A right side that is no constant cannot be judged. */
	number = checker->checked->node_constants[right];
	if (number == 0U)
		return 0;
	why = NULL;
	status = wgsl_operator_right_value(&checker->checked->values, &checker->checked->types, operator, number, &why);
	if (status != 0) {
		status = wgsl_check_refuse(checker, node, why);
		return status;
	}

	/* Succeeded: the constant side is allowed. */
	return 0;
}

/* The scalars a value of a shape has. */
static uint32_t
operator_width(
	const struct operator_shape *shape)
{
	return shape->columns * shape->rows;
}

/*
 * Computes the value of an operator on two constants.  A side that is a scalar
 * is used with each component of the other.
 */
static int
operator_compute(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t type,
	uint32_t *number)
{
	const struct wgsl_node *expression;
	enum wgsl_token_kind operator;
	union wgsl_slot first;
	const char *why;
	uint32_t left;
	uint32_t right;
	int status;

	expression = &checker->checked->module->nodes[node];
	operator = (enum wgsl_token_kind)expression->detail;
	left = checker->checked->node_constants[expression->a];
	right = checker->checked->node_constants[expression->b];
	why = NULL;

	/*
	 * A left side of && or || that settles the answer is the value, the right
	 * side having none.
	 */
	if (operator == WGSL_TOKEN_AND_AND || operator == WGSL_TOKEN_OR_OR) {
		if (left == 0U)
			return 0;
		first = wgsl_value_slot(&checker->checked->values, left, 0U);
		if ((first.integer != 0) == (operator == WGSL_TOKEN_OR_OR)) {
			*number = left;
			return 0;
		}
		*number = right;
		return 0;
	}
	if (left == 0U || right == 0U)
		return 0;

	status = wgsl_operator_binary_value(&checker->checked->values, &checker->checked->types, operator, left, right, type, number, &why);
	if (status != 0)
		return wgsl_check_made(checker, node, status, why);

	/* Succeeded: the value of the operator. */
	return 0;
}

/*
 * The matrix products: with the left side of K columns and R rows and the right
 * one of C columns and K rows, the component in column c and row r is the sum
 * over k of left[k][r] * right[c][k].  A vector on the left has one row, one on
 * the right one column.
 */
static int
operator_product(
	const struct wgsl_values *values,
	const struct operator_shape *left_shape,
	const struct operator_shape *right_shape,
	uint32_t left,
	uint32_t right,
	union wgsl_slot *slots,
	const char **why)
{
	union wgsl_slot first;
	union wgsl_slot second;
	union wgsl_slot term;
	union wgsl_slot sum;
	uint32_t inner;
	uint32_t left_rows;
	uint32_t columns;
	uint32_t column;
	uint32_t row;
	uint32_t k;
	int status;

	inner = left_shape->form == OPERATOR_VECTOR ? left_shape->rows : left_shape->columns;
	left_rows = left_shape->form == OPERATOR_VECTOR ? 1U : left_shape->rows;
	columns = right_shape->form == OPERATOR_VECTOR ? 1U : right_shape->columns;
	for (column = 0; column < columns; column++) {
		for (row = 0; row < left_rows; row++) {
			memset(&sum, 0, sizeof(sum));
			for (k = 0; k < inner; k++) {
				first = wgsl_value_slot(values, left, k * left_rows + row);
				second = wgsl_value_slot(values, right, column * inner + k);
				status = wgsl_scalar_binary(WGSL_TOKEN_STAR, left_shape->kind, first, second, &term, why);
				if (status != 0)
					return status;
				if (k == 0U) {
					sum = term;
					continue;
				}
				status = wgsl_scalar_binary(WGSL_TOKEN_PLUS, left_shape->kind, sum, term, &sum, why);
				if (status != 0)
					return status;
			}
			slots[column * left_rows + row] = sum;
		}
	}

	/* Succeeded: the product's components, column by column. */
	return 0;
}
