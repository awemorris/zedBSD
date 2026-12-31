/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The unary and binary operators of a translated shader.
 *
 * SPIR-V leaves a division by zero and a shift as wide as the type undefined,
 * so the values WGSL gives for them are made here: an integer divided by zero,
 * or the smallest i32 by -1, is divided by 1 instead, and a shift amount
 * keeps its low five bits.  A right side that is a constant needing no guard
 * gets none.
 *
 * The right side of && and || is evaluated whatever the left one is, unless
 * it does more than give a value (emit-effect.c): then a selection evaluates
 * it only when it decides the answer.  One that a constant left side leaves
 * unevaluated has no values, and is not emitted at all.
 */

#include "wgsl/emit-internal.h"

#include <errno.h>
#include <stddef.h>

/* GLSL.std.450's instructions for a number rounded toward zero and the larger of two unsigned integers. */
#define OPERATOR_TRUNC		3U
#define OPERATOR_UMAX		41U

/* The bits of a shift amount that count, and the largest amount of a 32-bit shift. */
#define OPERATOR_SHIFT_MASK	31U

/* The bits of the integers a signed division is guarded against. */
#define OPERATOR_LEAST		0x80000000U
#define OPERATOR_MINUS_ONE	0xffffffffU

/* The most columns a matrix has. */
#define OPERATOR_COLUMNS	4U

/* The instruction of one binary operator on each kind of component; 0 where it has none. */
struct operator_row {
	uint16_t token;
	uint16_t i32;
	uint16_t u32;
	uint16_t f32;
	uint16_t boolean;
};

/*
 * The binary operators by their tokens.  The division and remainder of
 * integers and the remainder of f32 are written apart, and so is the shift
 * amount's mask.  The table is constant, so any thread may read it.
 */
static const struct operator_row operator_rows[] = {
	{ WGSL_TOKEN_PLUS, SPV_OP_I_ADD, SPV_OP_I_ADD, SPV_OP_F_ADD, 0 },
	{ WGSL_TOKEN_MINUS, SPV_OP_I_SUB, SPV_OP_I_SUB, SPV_OP_F_SUB, 0 },
	{ WGSL_TOKEN_STAR, SPV_OP_I_MUL, SPV_OP_I_MUL, SPV_OP_F_MUL, 0 },
	{ WGSL_TOKEN_SLASH, SPV_OP_S_DIV, SPV_OP_U_DIV, SPV_OP_F_DIV, 0 },
	{ WGSL_TOKEN_PERCENT, 0, SPV_OP_U_MOD, 0, 0 },
	{ WGSL_TOKEN_SHIFT_LEFT, SPV_OP_SHIFT_LEFT_LOGICAL, SPV_OP_SHIFT_LEFT_LOGICAL, 0, 0 },
	{ WGSL_TOKEN_SHIFT_RIGHT, SPV_OP_SHIFT_RIGHT_ARITHMETIC, SPV_OP_SHIFT_RIGHT_LOGICAL, 0, 0 },
	{ WGSL_TOKEN_AND, SPV_OP_BITWISE_AND, SPV_OP_BITWISE_AND, 0, SPV_OP_LOGICAL_AND },
	{ WGSL_TOKEN_OR, SPV_OP_BITWISE_OR, SPV_OP_BITWISE_OR, 0, SPV_OP_LOGICAL_OR },
	{ WGSL_TOKEN_CARET, SPV_OP_BITWISE_XOR, SPV_OP_BITWISE_XOR, 0, 0 },
	{ WGSL_TOKEN_AND_AND, 0, 0, 0, SPV_OP_LOGICAL_AND },
	{ WGSL_TOKEN_OR_OR, 0, 0, 0, SPV_OP_LOGICAL_OR },
	{ WGSL_TOKEN_EQUAL, SPV_OP_I_EQUAL, SPV_OP_I_EQUAL, SPV_OP_F_ORD_EQUAL, SPV_OP_LOGICAL_EQUAL },
	{ WGSL_TOKEN_NOT_EQUAL, SPV_OP_I_NOT_EQUAL, SPV_OP_I_NOT_EQUAL, SPV_OP_F_UNORD_NOT_EQUAL, SPV_OP_LOGICAL_NOT_EQUAL },
	{ WGSL_TOKEN_LESS, SPV_OP_S_LESS_THAN, SPV_OP_U_LESS_THAN, SPV_OP_F_ORD_LESS_THAN, 0 },
	{ WGSL_TOKEN_LESS_EQUAL, SPV_OP_S_LESS_THAN_EQUAL, SPV_OP_U_LESS_THAN_EQUAL, SPV_OP_F_ORD_LESS_THAN_EQUAL, 0 },
	{ WGSL_TOKEN_GREATER, SPV_OP_S_GREATER_THAN, SPV_OP_U_GREATER_THAN, SPV_OP_F_ORD_GREATER_THAN, 0 },
	{ WGSL_TOKEN_GREATER_EQUAL, SPV_OP_S_GREATER_THAN_EQUAL, SPV_OP_U_GREATER_THAN_EQUAL, SPV_OP_F_ORD_GREATER_THAN_EQUAL, 0 }
};

static uint32_t operator_unary_node(struct wgsl_emitter *emitter, uint32_t node);
static uint32_t operator_components(struct wgsl_emitter *emitter, uint32_t node);
static uint32_t operator_logical(struct wgsl_emitter *emitter, uint32_t node);
static uint32_t operator_matrix(struct wgsl_emitter *emitter, uint32_t node);
static uint32_t operator_matrix_values(struct wgsl_emitter *emitter, uint32_t operator, uint32_t type, uint32_t left_type, uint32_t right_type, uint32_t left, uint32_t right);
static uint32_t operator_of_compound(uint32_t sign);
static uint32_t operator_columns(struct wgsl_emitter *emitter, uint32_t opcode, uint32_t type, uint32_t left, uint32_t right);
static int operator_safe(struct wgsl_emitter *emitter, uint32_t operator, uint32_t node);
static uint32_t operator_opcode(struct wgsl_emitter *emitter, uint32_t operator, uint32_t component);
static int operator_compares(uint32_t operator);
static uint32_t operator_type_id(struct wgsl_emitter *emitter, uint32_t component, uint32_t count);
static uint32_t operator_divide(struct wgsl_emitter *emitter, uint32_t operator, uint32_t component, uint32_t count, uint32_t left, uint32_t right, int safe);
static uint32_t operator_divisor(struct wgsl_emitter *emitter, uint32_t component, uint32_t count, uint32_t left, uint32_t right);
static uint32_t operator_float_remainder(struct wgsl_emitter *emitter, uint32_t count, uint32_t left, uint32_t right);
static uint32_t operator_amount(struct wgsl_emitter *emitter, uint32_t count, uint32_t right);
static uint32_t operator_pair(struct wgsl_emitter *emitter, uint32_t opcode, uint32_t type_id, uint32_t left, uint32_t right);

/*
 * Gives the id of the value of a unary or binary expression, its operands
 * evaluated left to right.
 */
uint32_t
wgsl_emit_operator(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	const struct wgsl_node *expression;
	const struct wgsl_type *left;
	const struct wgsl_type *right;
	uint32_t left_type;
	uint32_t right_type;
	uint32_t id;

	/* A unary operator has one side. */
	expression = &emitter->tree->nodes[node];
	if (expression->kind == WGSL_NODE_UNARY) {
		id = operator_unary_node(emitter, node);
		return id;
	}

	/* && and || may not evaluate their right side. */
	if (expression->detail == WGSL_TOKEN_AND_AND || expression->detail == WGSL_TOKEN_OR_OR) {
		id = operator_logical(emitter, node);
		return id;
	}

	/* A matrix has operators of its own; the others work component by component. */
	left_type = wgsl_emit_type_of(emitter, expression->a);
	right_type = wgsl_emit_type_of(emitter, expression->b);
	left = wgsl_type_at(&emitter->checked->types, left_type);
	right = wgsl_type_at(&emitter->checked->types, right_type);
	if (left->kind == WGSL_TYPE_MATRIX || right->kind == WGSL_TYPE_MATRIX)
		id = operator_matrix(emitter, node);
	else
		id = operator_components(emitter, node);

	/* Succeeded: the result. */
	return id;
}

/*
 * Applies -, ~ or ! to a scalar or a vector of a type and gives the result's
 * id.
 */
uint32_t
wgsl_emit_unary(
	struct wgsl_emitter *emitter,
	uint32_t operator,
	uint32_t type,
	uint32_t value)
{
	uint32_t component;
	uint32_t count;
	uint32_t opcode;
	uint32_t type_id;
	uint32_t id;

	/* The instruction of the operator on this kind of component. */
	component = wgsl_emit_component_type(emitter, type);
	opcode = 0U;
	if (operator == WGSL_TOKEN_MINUS && component == WGSL_TYPE_F32)
		opcode = SPV_OP_F_NEGATE;
	else if (operator == WGSL_TOKEN_MINUS && component == WGSL_TYPE_I32)
		opcode = SPV_OP_S_NEGATE;
	else if (operator == WGSL_TOKEN_TILDE && (component == WGSL_TYPE_I32 || component == WGSL_TYPE_U32))
		opcode = SPV_OP_NOT;
	else if (operator == WGSL_TOKEN_BANG && component == WGSL_TYPE_BOOL)
		opcode = SPV_OP_LOGICAL_NOT;
	if (opcode == 0U)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);

	/* The result is of the operand's type. */
	count = wgsl_emit_component_count(emitter, type);
	type_id = operator_type_id(emitter, component, count);
	id = wgsl_emit_op(emitter, opcode, type_id, &value, 1U);

	/* Succeeded: the result. */
	return id;
}

/*
 * Applies a binary operator to two values of a scalar or vector type and gives
 * the result's id: of that type, or bool of its shape for a comparison.  The
 * right side of a shift is a u32 of the shape of the type.  safe says that the
 * right side is known to need no guard.
 */
uint32_t
wgsl_emit_binary(
	struct wgsl_emitter *emitter,
	uint32_t operator,
	uint32_t type,
	uint32_t left,
	uint32_t right,
	int safe)
{
	uint32_t component;
	uint32_t count;
	uint32_t result;
	uint32_t opcode;
	uint32_t type_id;
	uint32_t id;
	int compares;

	/* The kind and shape the operator works on. */
	component = wgsl_emit_component_type(emitter, type);
	count = wgsl_emit_component_count(emitter, type);

	/* Integer division and remainder are guarded, and SPIR-V has no remainder of f32 that takes the left side's sign. */
	if (operator == WGSL_TOKEN_SLASH || operator == WGSL_TOKEN_PERCENT) {
		if (component == WGSL_TYPE_I32 || component == WGSL_TYPE_U32) {
			id = operator_divide(emitter, operator, component, count, left, right, safe);
			return id;
		}
	}
	if (operator == WGSL_TOKEN_PERCENT && component == WGSL_TYPE_F32) {
		id = operator_float_remainder(emitter, count, left, right);
		return id;
	}

	/* A shift amount keeps its low five bits. */
	if ((operator == WGSL_TOKEN_SHIFT_LEFT || operator == WGSL_TOKEN_SHIFT_RIGHT) && safe == 0)
		right = operator_amount(emitter, count, right);

	/* A comparison gives bool; every other operator gives the operands' type. */
	opcode = operator_opcode(emitter, operator, component);
	result = component;
	compares = operator_compares(operator);
	if (compares != 0)
		result = WGSL_TYPE_BOOL;
	type_id = operator_type_id(emitter, result, count);
	id = operator_pair(emitter, opcode, type_id, left, right);

	/* Succeeded: the result. */
	return id;
}

/*
 * Gives the value a compound assignment stores: the operator it is named after
 * on the value left, read from the place of this type, and on its right side,
 * which is evaluated here.
 */
uint32_t
wgsl_emit_compound(
	struct wgsl_emitter *emitter,
	uint32_t node,
	uint32_t type,
	uint32_t left)
{
	const struct wgsl_node *statement;
	const struct wgsl_type *left_found;
	const struct wgsl_type *right_found;
	uint32_t operator;
	uint32_t right_node;
	uint32_t right_type;
	uint32_t right;
	uint32_t left_count;
	uint32_t right_count;
	uint32_t id;
	int safe;

	/* The operator, and whether a constant right side makes its guard needless. */
	statement = &emitter->tree->nodes[node];
	operator = operator_of_compound(statement->detail);
	right_node = statement->b;
	right_type = wgsl_emit_type_of(emitter, right_node);
	safe = operator_safe(emitter, operator, right_node);
	right = wgsl_emit_value(emitter, right_node);

	/* A matrix on either side has operators of its own. */
	left_found = wgsl_type_at(&emitter->checked->types, type);
	right_found = wgsl_type_at(&emitter->checked->types, right_type);
	if (left_found->kind == WGSL_TYPE_MATRIX || right_found->kind == WGSL_TYPE_MATRIX) {
		id = operator_matrix_values(emitter, operator, type, type, right_type, left, right);
		return id;
	}

	/* A scalar beside a vector is spread over it. */
	left_count = wgsl_emit_component_count(emitter, type);
	right_count = wgsl_emit_component_count(emitter, right_type);
	if (left_count != 0U && right_count == 0U)
		right = wgsl_emit_splat(emitter, right, type);
	id = wgsl_emit_binary(emitter, operator, type, left, right, safe);

	/* Succeeded: the value to store. */
	return id;
}

/* The value of a unary expression. */
static uint32_t
operator_unary_node(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	const struct wgsl_node *expression;
	uint32_t type;
	uint32_t operand;
	uint32_t id;

	/* '*' and '&' are memory, which the reference's load handles before. */
	expression = &emitter->tree->nodes[node];
	if (expression->detail != WGSL_TOKEN_MINUS && expression->detail != WGSL_TOKEN_TILDE && expression->detail != WGSL_TOKEN_BANG)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);

	/* The operand, then the operator on it. */
	type = wgsl_emit_type_of(emitter, node);
	operand = wgsl_emit_value(emitter, expression->a);
	id = wgsl_emit_unary(emitter, expression->detail, type, operand);

	/* Succeeded: the result. */
	return id;
}

/* The value of an operator on scalars and vectors, a scalar spread over the vector with it. */
static uint32_t
operator_components(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	const struct wgsl_node *expression;
	uint32_t left_type;
	uint32_t right_type;
	uint32_t type;
	uint32_t left_count;
	uint32_t right_count;
	uint32_t left;
	uint32_t right;
	uint32_t id;
	int safe;

	/* The operands' type: the vector's where one side is a scalar. */
	expression = &emitter->tree->nodes[node];
	left_type = wgsl_emit_type_of(emitter, expression->a);
	right_type = wgsl_emit_type_of(emitter, expression->b);
	left_count = wgsl_emit_component_count(emitter, left_type);
	right_count = wgsl_emit_component_count(emitter, right_type);
	type = left_type;
	if (left_count == 0U && right_count != 0U)
		type = right_type;

	/* Whether a constant right side makes the guard needless. */
	safe = operator_safe(emitter, expression->detail, expression->b);

	/* The operands, left then right, and a scalar spread when the other is a vector. */
	left = wgsl_emit_value(emitter, expression->a);
	right = wgsl_emit_value(emitter, expression->b);
	if (left_count == 0U && right_count != 0U)
		left = wgsl_emit_splat(emitter, left, type);
	if (left_count != 0U && right_count == 0U)
		right = wgsl_emit_splat(emitter, right, type);
	id = wgsl_emit_binary(emitter, expression->detail, type, left, right, safe);

	/* Succeeded: the result. */
	return id;
}

/*
 * The value of && or ||.  A right side that only gives a value is evaluated
 * with the left one; any other is evaluated in a selection, only where it
 * decides the answer, which a variable holds.
 */
static uint32_t
operator_logical(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	const struct wgsl_node *expression;
	uint32_t operands[2];
	uint32_t type_id;
	uint32_t variable;
	uint32_t left;
	uint32_t right;
	uint32_t then_label;
	uint32_t merge_label;
	uint32_t number;
	uint32_t id;
	const struct wgsl_values *values;
	union wgsl_slot slot;
	int settled;

	/* A constant or override left side that settles the answer is the answer; the right side then has no values. */
	expression = &emitter->tree->nodes[node];
	number = emitter->checked->node_constants[expression->a];
	values = &emitter->checked->values;
	if (number == 0U) {
		number = emitter->overridden.numbers[expression->a];
		values = &emitter->overridden.values;
	}
	settled = 0;
	if (number != 0U) {
		slot = wgsl_value_slot(values, number, 0U);
		if (expression->detail == WGSL_TOKEN_AND_AND && slot.integer == 0)
			settled = 1;
		if (expression->detail == WGSL_TOKEN_OR_OR && slot.integer != 0)
			settled = 1;
	}
	if (settled != 0) {
		id = wgsl_emit_value(emitter, expression->a);
		return id;
	}

	/* Both sides, one instruction on them. */
	if (emitter->effects[expression->b] == 0U) {
		left = wgsl_emit_value(emitter, expression->a);
		right = wgsl_emit_value(emitter, expression->b);
		id = wgsl_emit_binary(emitter, expression->detail, WGSL_TYPE_BOOL, left, right, 0);
		return id;
	}

	/* The answer starts as the left side. */
	type_id = wgsl_emit_type(emitter, WGSL_TYPE_BOOL, WGSL_FORM_VALUE);
	variable = wgsl_emit_local(emitter, type_id, 0U);
	left = wgsl_emit_value(emitter, expression->a);
	operands[0] = variable;
	operands[1] = left;
	wgsl_emit_void(emitter, SPV_OP_STORE, operands, 2U);

	/* The right side is evaluated where the left one does not settle the answer. */
	then_label = glsl_module_id(&emitter->module);
	merge_label = glsl_module_id(&emitter->module);
	wgsl_emit_merge(emitter, merge_label);
	if (expression->detail == WGSL_TOKEN_AND_AND)
		wgsl_emit_fork(emitter, left, then_label, merge_label);
	else
		wgsl_emit_fork(emitter, left, merge_label, then_label);
	wgsl_emit_block(emitter, then_label);
	right = wgsl_emit_value(emitter, expression->b);
	operands[0] = variable;
	operands[1] = right;
	wgsl_emit_void(emitter, SPV_OP_STORE, operands, 2U);
	wgsl_emit_branch(emitter, merge_label);

	/* Where the two ways meet, the variable holds the answer. */
	wgsl_emit_block(emitter, merge_label);
	id = wgsl_emit_op(emitter, SPV_OP_LOAD, type_id, &variable, 1U);

	/* Succeeded: the answer. */
	return id;
}

/*
 * The value of an operator with a matrix: the sum and difference column by
 * column, and the products SPIR-V has, each its own instruction.
 */
static uint32_t
operator_matrix(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	const struct wgsl_node *expression;
	uint32_t left_type;
	uint32_t right_type;
	uint32_t type;
	uint32_t left;
	uint32_t right;
	uint32_t id;

	/* The shapes of the sides and of the result. */
	expression = &emitter->tree->nodes[node];
	type = wgsl_emit_type_of(emitter, node);
	left_type = wgsl_emit_type_of(emitter, expression->a);
	right_type = wgsl_emit_type_of(emitter, expression->b);

	/* The operands, left then right. */
	left = wgsl_emit_value(emitter, expression->a);
	right = wgsl_emit_value(emitter, expression->b);
	id = operator_matrix_values(emitter, expression->detail, type, left_type, right_type, left, right);

	/* Succeeded: the result. */
	return id;
}

/* An operator with a matrix on two values: the result's type and the types of the sides say which. */
static uint32_t
operator_matrix_values(
	struct wgsl_emitter *emitter,
	uint32_t operator,
	uint32_t type,
	uint32_t left_type,
	uint32_t right_type,
	uint32_t left,
	uint32_t right)
{
	const struct wgsl_type *left_found;
	const struct wgsl_type *right_found;
	uint32_t left_kind;
	uint32_t right_kind;
	uint32_t type_id;
	uint32_t opcode;
	uint32_t id;

	/* The shapes of the sides. */
	left_found = wgsl_type_at(&emitter->checked->types, left_type);
	right_found = wgsl_type_at(&emitter->checked->types, right_type);
	left_kind = left_found->kind;
	right_kind = right_found->kind;

	/* + and - work on each column. */
	if (operator == WGSL_TOKEN_PLUS) {
		id = operator_columns(emitter, SPV_OP_F_ADD, type, left, right);
		return id;
	}
	if (operator == WGSL_TOKEN_MINUS) {
		id = operator_columns(emitter, SPV_OP_F_SUB, type, left, right);
		return id;
	}
	if (operator != WGSL_TOKEN_STAR)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);

	/* The product of each pair of shapes; a scalar is always the second operand of its instruction. */
	type_id = wgsl_emit_type(emitter, type, WGSL_FORM_VALUE);
	opcode = SPV_OP_MATRIX_TIMES_MATRIX;
	if (left_kind == WGSL_TYPE_F32) {
		id = operator_pair(emitter, SPV_OP_MATRIX_TIMES_SCALAR, type_id, right, left);
		return id;
	}
	if (right_kind == WGSL_TYPE_F32)
		opcode = SPV_OP_MATRIX_TIMES_SCALAR;
	else if (left_kind == WGSL_TYPE_VECTOR)
		opcode = SPV_OP_VECTOR_TIMES_MATRIX;
	else if (right_kind == WGSL_TYPE_VECTOR)
		opcode = SPV_OP_MATRIX_TIMES_VECTOR;
	id = operator_pair(emitter, opcode, type_id, left, right);

	/* Succeeded: the product. */
	return id;
}

/* An operator on each column of two matrices of one shape. */
static uint32_t
operator_columns(
	struct wgsl_emitter *emitter,
	uint32_t opcode,
	uint32_t type,
	uint32_t left,
	uint32_t right)
{
	const struct wgsl_type *found;
	uint32_t parts[OPERATOR_COLUMNS];
	uint32_t operands[2];
	uint32_t columns;
	uint32_t column_type;
	uint32_t type_id;
	uint32_t index;
	uint32_t first;
	uint32_t second;
	uint32_t id;

	/* A column is a vector of the matrix's rows. */
	found = wgsl_type_at(&emitter->checked->types, type);
	columns = found->count;
	column_type = wgsl_emit_vector_type(emitter, found->element, found->detail);

	/* Each column taken out of both sides, then the operator on the two. */
	for (index = 0U; index < columns; index++) {
		operands[0] = left;
		operands[1] = index;
		first = wgsl_emit_op(emitter, SPV_OP_COMPOSITE_EXTRACT, column_type, operands, 2U);
		operands[0] = right;
		operands[1] = index;
		second = wgsl_emit_op(emitter, SPV_OP_COMPOSITE_EXTRACT, column_type, operands, 2U);
		parts[index] = operator_pair(emitter, opcode, column_type, first, second);
	}

	/* The matrix of the columns. */
	type_id = wgsl_emit_type(emitter, type, WGSL_FORM_VALUE);
	id = wgsl_emit_op(emitter, SPV_OP_COMPOSITE_CONSTRUCT, type_id, parts, columns);

	/* Succeeded: the matrix. */
	return id;
}

/* The operator a compound assignment's sign is named after. */
static uint32_t
operator_of_compound(
	uint32_t sign)
{
	/* Each sign applies its operator. */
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
		break;
	}

	/* The last sign, >>=. */
	return WGSL_TOKEN_SHIFT_RIGHT;
}

/*
 * Whether a right side of /, % or a shift is a constant that needs no guard:
 * no component 0, nor -1 where it is i32, nor past 31 for a shift.
 */
static int
operator_safe(
	struct wgsl_emitter *emitter,
	uint32_t operator,
	uint32_t node)
{
	union wgsl_slot slot;
	uint32_t number;
	uint32_t type;
	uint32_t component;
	uint32_t width;
	uint32_t index;
	int shifts;

	/* Only these operators are guarded. */
	shifts = 0;
	if (operator == WGSL_TOKEN_SHIFT_LEFT || operator == WGSL_TOKEN_SHIFT_RIGHT)
		shifts = 1;
	if (shifts == 0 && operator != WGSL_TOKEN_SLASH && operator != WGSL_TOKEN_PERCENT)
		return 0;

	/* Only a value the check worked out is known. */
	number = emitter->checked->node_constants[node];
	if (number == 0U || emitter->checked->node_stages[node] != WGSL_STAGE_CONST)
		return 0;

	/* A scalar has one value, a vector one for each component. */
	type = wgsl_emit_type_of(emitter, node);
	component = wgsl_emit_component_type(emitter, type);
	width = wgsl_emit_component_count(emitter, type);
	if (width == 0U)
		width = 1U;

	/* Each component must be one the instruction takes. */
	for (index = 0U; index < width; index++) {
		slot = wgsl_value_slot(&emitter->checked->values, number, index);
		if (shifts != 0) {
			if (slot.integer > (int64_t)OPERATOR_SHIFT_MASK)
				return 0;
			continue;
		}
		if (slot.integer == 0)
			return 0;
		if (component == WGSL_TYPE_I32 && slot.integer == -1)
			return 0;
	}

	/* Succeeded: no guard is needed. */
	return 1;
}

/* The instruction of an operator on a kind of component, from the table. */
static uint32_t
operator_opcode(
	struct wgsl_emitter *emitter,
	uint32_t operator,
	uint32_t component)
{
	const struct operator_row *row;
	uint32_t opcode;
	size_t index;

	/* The row of the operator's token. */
	row = NULL;
	for (index = 0U; index < sizeof(operator_rows) / sizeof(operator_rows[0]); index++) {
		if (operator_rows[index].token == operator) {
			row = &operator_rows[index];
			break;
		}
	}
	if (row == NULL)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);

	/* The column of the component's kind. */
	opcode = 0U;
	if (component == WGSL_TYPE_I32)
		opcode = row->i32;
	else if (component == WGSL_TYPE_U32)
		opcode = row->u32;
	else if (component == WGSL_TYPE_F32)
		opcode = row->f32;
	else if (component == WGSL_TYPE_BOOL)
		opcode = row->boolean;
	if (opcode == 0U)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);

	/* Succeeded: the instruction. */
	return opcode;
}

/* Whether an operator compares its sides, giving bool. */
static int
operator_compares(
	uint32_t operator)
{
	/* Each comparison. */
	switch (operator) {
	case WGSL_TOKEN_EQUAL:
	case WGSL_TOKEN_NOT_EQUAL:
	case WGSL_TOKEN_LESS:
	case WGSL_TOKEN_LESS_EQUAL:
	case WGSL_TOKEN_GREATER:
	case WGSL_TOKEN_GREATER_EQUAL:
		return 1;
	default:
		break;
	}

	/* The others give a value of the operands' kind. */
	return 0;
}

/* The type of a scalar (count 0) or a vector of a kind, which the check's table need not have. */
static uint32_t
operator_type_id(
	struct wgsl_emitter *emitter,
	uint32_t component,
	uint32_t count)
{
	uint32_t id;

	/* A vector's type is declared from its component and count. */
	if (count != 0U)
		id = wgsl_emit_vector_type(emitter, component, count);
	else
		id = wgsl_emit_type(emitter, component, WGSL_FORM_VALUE);

	/* Succeeded: the type. */
	return id;
}

/*
 * An integer quotient or remainder.  The remainder is the left side less the
 * product of the quotient and the divisor, for OpSRem's sign is not fixed for
 * negative numbers.
 */
static uint32_t
operator_divide(
	struct wgsl_emitter *emitter,
	uint32_t operator,
	uint32_t component,
	uint32_t count,
	uint32_t left,
	uint32_t right,
	int safe)
{
	uint32_t type_id;
	uint32_t opcode;
	uint32_t quotient;
	uint32_t product;
	uint32_t id;

	/* A divisor that could be undefined is replaced by 1. */
	if (safe == 0)
		right = operator_divisor(emitter, component, count, left, right);
	type_id = operator_type_id(emitter, component, count);

	/* An unsigned quotient or remainder is one instruction. */
	if (component == WGSL_TYPE_U32) {
		opcode = operator_opcode(emitter, operator, component);
		id = operator_pair(emitter, opcode, type_id, left, right);
		return id;
	}

	/* A signed quotient rounds toward zero, and the remainder follows from it. */
	quotient = operator_pair(emitter, SPV_OP_S_DIV, type_id, left, right);
	if (operator == WGSL_TOKEN_SLASH)
		return quotient;
	product = operator_pair(emitter, SPV_OP_I_MUL, type_id, quotient, right);
	id = operator_pair(emitter, SPV_OP_I_SUB, type_id, left, product);

	/* Succeeded: the remainder. */
	return id;
}

/*
 * The divisor that stands for the right side: 1 where it is 0, or where an i32
 * would divide the smallest number by -1, and the right side otherwise.  Then
 * the quotient is the left side and the remainder 0, as WGSL says.
 */
static uint32_t
operator_divisor(
	struct wgsl_emitter *emitter,
	uint32_t component,
	uint32_t count,
	uint32_t left,
	uint32_t right)
{
	uint32_t operands[3];
	uint32_t type_id;
	uint32_t bool_id;
	uint32_t one;
	uint32_t zero;
	uint32_t least;
	uint32_t minus;
	uint32_t is_zero;
	uint32_t is_least;
	uint32_t is_minus;
	uint32_t overflows;
	uint32_t bad;
	uint32_t id;

	/* An unsigned divisor is the larger of it and 1. */
	type_id = operator_type_id(emitter, component, count);
	one = wgsl_emit_filled(emitter, component, count, 1U);
	if (component == WGSL_TYPE_U32) {
		operands[0] = right;
		operands[1] = one;
		id = wgsl_emit_ext(emitter, OPERATOR_UMAX, type_id, operands, 2U);
		return id;
	}

	/* A signed divisor of 0, or of -1 under the smallest number. */
	bool_id = operator_type_id(emitter, WGSL_TYPE_BOOL, count);
	zero = wgsl_emit_filled(emitter, component, count, 0U);
	least = wgsl_emit_filled(emitter, component, count, OPERATOR_LEAST);
	minus = wgsl_emit_filled(emitter, component, count, OPERATOR_MINUS_ONE);
	is_zero = operator_pair(emitter, SPV_OP_I_EQUAL, bool_id, right, zero);
	is_least = operator_pair(emitter, SPV_OP_I_EQUAL, bool_id, left, least);
	is_minus = operator_pair(emitter, SPV_OP_I_EQUAL, bool_id, right, minus);
	overflows = operator_pair(emitter, SPV_OP_LOGICAL_AND, bool_id, is_least, is_minus);
	bad = operator_pair(emitter, SPV_OP_LOGICAL_OR, bool_id, is_zero, overflows);

	/* 1 there, the right side elsewhere. */
	operands[0] = bad;
	operands[1] = one;
	operands[2] = right;
	id = wgsl_emit_op(emitter, SPV_OP_SELECT, type_id, operands, 3U);

	/* Succeeded: the divisor. */
	return id;
}

/* The remainder of f32: the left side less the right one times the quotient rounded toward zero. */
static uint32_t
operator_float_remainder(
	struct wgsl_emitter *emitter,
	uint32_t count,
	uint32_t left,
	uint32_t right)
{
	uint32_t type_id;
	uint32_t quotient;
	uint32_t whole;
	uint32_t product;
	uint32_t id;

	/* a - b * trunc(a / b), which takes the sign of a. */
	type_id = operator_type_id(emitter, WGSL_TYPE_F32, count);
	quotient = operator_pair(emitter, SPV_OP_F_DIV, type_id, left, right);
	whole = wgsl_emit_ext(emitter, OPERATOR_TRUNC, type_id, &quotient, 1U);
	product = operator_pair(emitter, SPV_OP_F_MUL, type_id, right, whole);
	id = operator_pair(emitter, SPV_OP_F_SUB, type_id, left, product);

	/* Succeeded: the remainder. */
	return id;
}

/* A shift amount's low five bits, of a u32 or a vector of them. */
static uint32_t
operator_amount(
	struct wgsl_emitter *emitter,
	uint32_t count,
	uint32_t right)
{
	uint32_t type_id;
	uint32_t mask;
	uint32_t id;

	/* The bits past the fifth are dropped. */
	type_id = operator_type_id(emitter, WGSL_TYPE_U32, count);
	mask = wgsl_emit_filled(emitter, WGSL_TYPE_U32, count, OPERATOR_SHIFT_MASK);
	id = operator_pair(emitter, SPV_OP_BITWISE_AND, type_id, right, mask);

	/* Succeeded: the amount. */
	return id;
}

/* One instruction of two operands. */
static uint32_t
operator_pair(
	struct wgsl_emitter *emitter,
	uint32_t opcode,
	uint32_t type_id,
	uint32_t left,
	uint32_t right)
{
	uint32_t operands[2];
	uint32_t id;

	/* The two operands in order. */
	operands[0] = left;
	operands[1] = right;
	id = wgsl_emit_op(emitter, opcode, type_id, operands, 2U);

	/* Succeeded: the result's id. */
	return id;
}
