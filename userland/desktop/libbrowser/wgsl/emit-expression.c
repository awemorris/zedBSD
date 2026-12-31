/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The expressions of a translated shader.  Each one becomes the id of its
 * value: a constant where the check worked its value out, and otherwise the
 * instructions that compute it, the operands left to right.
 *
 * So far: names of values, reads of memory, parts of vectors, structures and
 * arrays, vectors and structures put together without conversion, the
 * arithmetic of numbers and the negation of a number.
 */

#include "wgsl/emit-internal.h"

#include "wgsl/names.h"

#include <errno.h>
#include <string.h>

/* The most components of a vector. */
#define EXPRESSION_COMPONENTS	4U

/* The letters of the two sets of a vector's components, four of each. */
#define EXPRESSION_LETTERS	"xyzwrgba"

static uint32_t expression_type(struct wgsl_emitter *emitter, uint32_t node);
static uint32_t expression_component(struct wgsl_emitter *emitter, uint32_t type);
static uint32_t expression_count(struct wgsl_emitter *emitter, uint32_t type);
static uint32_t expression_constant(struct wgsl_emitter *emitter, uint32_t number);
static uint32_t expression_name(struct wgsl_emitter *emitter, uint32_t node);
static uint32_t expression_access(struct wgsl_emitter *emitter, uint32_t node);
static uint32_t expression_member(struct wgsl_emitter *emitter, uint32_t node, uint32_t base_type, uint32_t base);
static uint32_t expression_swizzle(struct wgsl_emitter *emitter, uint32_t node, uint32_t base);
static uint32_t expression_index(struct wgsl_emitter *emitter, uint32_t node);
static uint32_t expression_element(struct wgsl_emitter *emitter, uint32_t node, uint32_t base_type, uint32_t count);
static uint32_t expression_kept(struct wgsl_emitter *emitter, uint32_t base_node, uint32_t base_type);
static uint32_t expression_load(struct wgsl_emitter *emitter, uint32_t node);
static uint32_t expression_call(struct wgsl_emitter *emitter, uint32_t node);
static uint32_t expression_vector(struct wgsl_emitter *emitter, uint32_t node, uint32_t type);
static uint32_t expression_structure(struct wgsl_emitter *emitter, uint32_t node, uint32_t type);
static uint32_t expression_unary(struct wgsl_emitter *emitter, uint32_t node);
static uint32_t expression_binary(struct wgsl_emitter *emitter, uint32_t node);
static uint32_t expression_opcode(struct wgsl_emitter *emitter, uint32_t token, uint32_t component);

/*
 * Gives the id of the value of an expression, of the type its parent takes it
 * as.  Every expression is written through here.
 */
uint32_t
wgsl_emit_value(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	const struct wgsl_node *expression;
	const struct wgsl_type *found;
	uint32_t number;
	uint32_t id;

	/* One step of work and one level of depth. */
	wgsl_emit_count(emitter);

	/* A value the check worked out is that constant, and nothing below it is looked at. */
	number = emitter->checked->node_constants[node];
	if (number != 0U) {
		id = expression_constant(emitter, number);
		wgsl_emit_leave(emitter);
		return id;
	}

	/* A reference that its parent takes as a value is read from memory. */
	found = wgsl_type_at(&emitter->checked->types, emitter->checked->node_types[node]);
	if (found->kind == WGSL_TYPE_REFERENCE) {
		if (emitter->checked->node_uses[node] == 0U)
			wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);
		id = expression_load(emitter, node);
		wgsl_emit_leave(emitter);
		return id;
	}

	/* Each kind of expression computes its value its own way. */
	expression = &emitter->tree->nodes[node];
	switch (expression->kind) {
	case WGSL_NODE_NAME:
		id = expression_name(emitter, node);
		break;
	case WGSL_NODE_ACCESS:
		id = expression_access(emitter, node);
		break;
	case WGSL_NODE_INDEX:
		id = expression_index(emitter, node);
		break;
	case WGSL_NODE_CALL:
		id = expression_call(emitter, node);
		break;
	case WGSL_NODE_UNARY:
		id = expression_unary(emitter, node);
		break;
	case WGSL_NODE_BINARY:
		id = expression_binary(emitter, node);
		break;
	default:
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);
	}
	wgsl_emit_leave(emitter);

	/* Succeeded: the value. */
	return id;
}

/* The type an expression is taken as; a value of memory is not translated yet. */
static uint32_t
expression_type(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	const struct wgsl_type *found;
	uint32_t type;

	/* What the parent takes it as, or else its own type. */
	type = emitter->checked->node_uses[node];
	if (type == 0U)
		type = emitter->checked->node_types[node];

	/* A reference or a pointer is memory, and an abstract type has no value of a running shader. */
	found = wgsl_type_at(&emitter->checked->types, type);
	if (found->kind == WGSL_TYPE_REFERENCE || found->kind == WGSL_TYPE_POINTER)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);
	if ((found->flags & WGSL_TYPE_CONCRETE) == 0U)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);

	/* Succeeded: the type. */
	return type;
}

/* The type of the components of a vector, or the scalar itself. */
static uint32_t
expression_component(
	struct wgsl_emitter *emitter,
	uint32_t type)
{
	const struct wgsl_type *found;

	/* A vector's components, or the type itself. */
	found = wgsl_type_at(&emitter->checked->types, type);
	if (found->kind == WGSL_TYPE_VECTOR)
		return found->element;

	/* Succeeded: the scalar. */
	return type;
}

/* The count of the components of a vector, or 0 for what is not one. */
static uint32_t
expression_count(
	struct wgsl_emitter *emitter,
	uint32_t type)
{
	const struct wgsl_type *found;

	/* Only a vector has components. */
	found = wgsl_type_at(&emitter->checked->types, type);
	if (found->kind != WGSL_TYPE_VECTOR)
		return 0U;

	/* Succeeded: how many. */
	return found->count;
}

/* The constant of a value number, of the value's type. */
static uint32_t
expression_constant(
	struct wgsl_emitter *emitter,
	uint32_t number)
{
	const struct wgsl_value *value;
	uint32_t id;

	/* The value's type is the one it was converted to. */
	value = wgsl_value_at(&emitter->checked->values, number);
	id = wgsl_emit_constant(emitter, number, value->type);

	/* Succeeded: the constant. */
	return id;
}

/* A name of a let or a parameter is the value it was given. */
static uint32_t
expression_name(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	uint32_t target;
	uint32_t kind;
	uint32_t id;

	/* A predeclared name is no value here. */
	target = emitter->checked->names.targets[node];
	if ((target & WGSL_TARGET_PREDECLARED) != 0U)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);

	/* A variable and an override are not translated yet. */
	kind = emitter->tree->nodes[target].kind;
	if (kind != WGSL_NODE_LET && kind != WGSL_NODE_PARAMETER)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);
	id = emitter->values[target];
	if (id == 0U)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);

	/* Succeeded: the value. */
	return id;
}

/* A part named after '.': a member of a structure, or components of a vector. */
static uint32_t
expression_access(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	const struct wgsl_type *found;
	uint32_t operand;
	uint32_t base_type;
	uint32_t base;
	uint32_t id;

	/* The whole the part is taken from: several letters of a pointer read the vector it points at. */
	operand = emitter->tree->nodes[node].a;
	found = wgsl_type_at(&emitter->checked->types, emitter->checked->node_types[operand]);
	if (found->kind == WGSL_TYPE_POINTER) {
		base_type = found->element;
		base = expression_load(emitter, operand);
	} else {
		base_type = expression_type(emitter, operand);
		base = wgsl_emit_value(emitter, operand);
	}

	/* A structure's member, or a vector's components. */
	found = wgsl_type_at(&emitter->checked->types, base_type);
	if (found->kind == WGSL_TYPE_STRUCT)
		id = expression_member(emitter, node, base_type, base);
	else if (found->kind == WGSL_TYPE_VECTOR)
		id = expression_swizzle(emitter, node, base);
	else
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);

	/* Succeeded: the part. */
	return id;
}

/* The member of a structure's value that the name says. */
static uint32_t
expression_member(
	struct wgsl_emitter *emitter,
	uint32_t node,
	uint32_t base_type,
	uint32_t base)
{
	const struct wgsl_type *found;
	const struct wgsl_member *member;
	uint32_t operands[2];
	uint32_t name;
	uint32_t index;
	uint32_t type;
	uint32_t type_id;
	uint32_t id;

	/* A structure a built-in function gives names its members by words, which is not translated yet. */
	found = wgsl_type_at(&emitter->checked->types, base_type);
	if (found->count >= emitter->tree->node_count)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);

	/* Members are known by the numbers of their names. */
	name = emitter->checked->names.symbols[emitter->tree->nodes[node].token];
	for (index = 0U; index < found->member_count; index++) {
		member = wgsl_member_at(&emitter->checked->types, base_type, index);
		if (member->name == name)
			break;
	}
	if (index == found->member_count)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);

	/* The member is extracted from the value. */
	type = expression_type(emitter, node);
	type_id = wgsl_emit_type(emitter, type, WGSL_FORM_VALUE);
	operands[0] = base;
	operands[1] = index;
	id = wgsl_emit_op(emitter, SPV_OP_COMPOSITE_EXTRACT, type_id, operands, 2U);

	/* Succeeded: the member. */
	return id;
}

/* The components of a vector's value that the letters name. */
static uint32_t
expression_swizzle(
	struct wgsl_emitter *emitter,
	uint32_t node,
	uint32_t base)
{
	const char *text;
	const char *at;
	size_t length;
	uint32_t operands[2U + EXPRESSION_COMPONENTS];
	uint32_t type;
	uint32_t type_id;
	uint32_t index;
	uint32_t id;

	/* Each letter is a component, by its place in its set of four. */
	text = wgsl_module_text(emitter->tree, emitter->tree->nodes[node].token, &length);
	if (length == 0U || length > EXPRESSION_COMPONENTS)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);
	for (index = 0U; index < (uint32_t)length; index++) {
		at = strchr(EXPRESSION_LETTERS, text[index]);
		if (at == NULL)
			wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);
		operands[2U + index] = (uint32_t)(at - EXPRESSION_LETTERS) % EXPRESSION_COMPONENTS;
	}

	/* One component is extracted; more are shuffled out of the vector. */
	type = expression_type(emitter, node);
	type_id = wgsl_emit_type(emitter, type, WGSL_FORM_VALUE);
	operands[0] = base;
	if (length == 1U) {
		operands[1] = operands[2];
		id = wgsl_emit_op(emitter, SPV_OP_COMPOSITE_EXTRACT, type_id, operands, 2U);
		return id;
	}
	operands[1] = base;
	id = wgsl_emit_op(emitter, SPV_OP_VECTOR_SHUFFLE, type_id, operands, 2U + (uint32_t)length);

	/* Succeeded: the components. */
	return id;
}

/*
 * An element of a value: a component of a vector, a column of a matrix or an
 * element of an array.  A constant index takes it out; another one is held
 * below the count and reads a variable the value is put in.
 */
static uint32_t
expression_index(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	const struct wgsl_node *expression;
	const struct wgsl_type *found;
	union wgsl_slot slot;
	uint32_t operands[2];
	uint32_t base_type;
	uint32_t number;
	uint32_t count;
	uint32_t type;
	uint32_t type_id;
	uint32_t id;

	/* What is indexed, and how many parts it has. */
	expression = &emitter->tree->nodes[node];
	base_type = expression_type(emitter, expression->a);
	found = wgsl_type_at(&emitter->checked->types, base_type);
	count = found->count;
	if (found->kind == WGSL_TYPE_ARRAY && found->detail != WGSL_COUNT_FIXED)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);
	if (found->kind != WGSL_TYPE_ARRAY && found->kind != WGSL_TYPE_VECTOR && found->kind != WGSL_TYPE_MATRIX)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);

	/* An index that is no constant goes through a variable. */
	number = emitter->checked->node_constants[expression->b];
	if (number == 0U || emitter->checked->node_stages[expression->b] != WGSL_STAGE_CONST) {
		id = expression_element(emitter, node, base_type, count);
		return id;
	}

	/* The value, then the part out of it. */
	slot = wgsl_value_slot(&emitter->checked->values, number, 0U);
	operands[0] = wgsl_emit_value(emitter, expression->a);
	operands[1] = (uint32_t)slot.integer;
	type = expression_type(emitter, node);
	type_id = wgsl_emit_type(emitter, type, WGSL_FORM_VALUE);
	id = wgsl_emit_op(emitter, SPV_OP_COMPOSITE_EXTRACT, type_id, operands, 2U);

	/* Succeeded: the part. */
	return id;
}

/* The part of a value at an index that is no constant, read through the variable the value is kept in. */
static uint32_t
expression_element(
	struct wgsl_emitter *emitter,
	uint32_t node,
	uint32_t base_type,
	uint32_t count)
{
	const struct wgsl_node *expression;
	struct wgsl_step step;
	uint32_t operands[2];
	uint32_t variable;
	uint32_t type;
	uint32_t type_id;
	uint32_t pointer;
	uint32_t id;

	/* The value in a variable, then the index, held below the count. */
	expression = &emitter->tree->nodes[node];
	variable = expression_kept(emitter, expression->a, base_type);
	step = wgsl_emit_index(emitter, expression->b, 0U, count);
	if (step.id == 0U)
		step.id = wgsl_emit_uint(emitter, step.constant);

	/* The access chain to the part, then its load. */
	type = expression_type(emitter, node);
	type_id = wgsl_emit_type(emitter, type, WGSL_FORM_VALUE);
	pointer = wgsl_emit_pointer_type(emitter, SPV_STORAGE_FUNCTION, type_id);
	operands[0] = variable;
	operands[1] = step.id;
	pointer = wgsl_emit_op(emitter, SPV_OP_ACCESS_CHAIN, pointer, operands, 2U);
	id = wgsl_emit_op(emitter, SPV_OP_LOAD, type_id, &pointer, 1U);

	/* Succeeded: the part. */
	return id;
}

/*
 * The variable a value that is indexed is in: one for each constant value,
 * which starts with it and is never written, and else a new one that the value
 * is written into here.
 */
static uint32_t
expression_kept(
	struct wgsl_emitter *emitter,
	uint32_t base_node,
	uint32_t base_type)
{
	uint32_t operands[2];
	uint32_t number;
	uint32_t type_id;
	uint32_t variable;
	uint32_t constant;
	uint32_t value;
	size_t values;

	/* A constant value's variable is made once. */
	number = emitter->checked->node_constants[base_node];
	type_id = wgsl_emit_type(emitter, base_type, WGSL_FORM_VALUE);
	if (number != 0U) {
		if (emitter->constant_locals == NULL) {
			values = emitter->checked->values.values.count + 1U;
			emitter->constant_locals = glsl_alloc(&emitter->arena, values * sizeof(*emitter->constant_locals));
		}
		variable = emitter->constant_locals[number];
		if (variable == 0U) {
			constant = expression_constant(emitter, number);
			variable = wgsl_emit_local(emitter, type_id, constant);
			emitter->constant_locals[number] = variable;
		}
		return variable;
	}

	/* A value computed here is written into a variable of its own. */
	value = wgsl_emit_value(emitter, base_node);
	variable = wgsl_emit_local(emitter, type_id, 0U);
	operands[0] = variable;
	operands[1] = value;
	wgsl_emit_void(emitter, SPV_OP_STORE, operands, 2U);

	/* Succeeded: the variable. */
	return variable;
}

/* The value of a reference, or of what a pointer points at, read from memory. */
static uint32_t
expression_load(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	struct wgsl_path *path;
	uint32_t id;

	/* The way into the memory, then the load at its end. */
	path = glsl_alloc(&emitter->arena, sizeof(*path));
	wgsl_emit_path(emitter, node, path);
	id = wgsl_emit_load(emitter, path);

	/* Succeeded: the value. */
	return id;
}

/*
 * A call that puts a value together: a vector or a structure of arguments that
 * need no conversion.  Calls of functions, built-in functions, conversions,
 * matrices and arrays are not translated yet.
 */
static uint32_t
expression_call(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	const struct wgsl_predeclared_name *row;
	const struct wgsl_type *found;
	uint32_t callee;
	uint32_t target;
	uint32_t kind;
	uint32_t type;
	uint32_t id;

	/* The callee is a predeclared type or a declaration that names a type. */
	callee = emitter->tree->nodes[node].a;
	target = emitter->checked->names.targets[callee];
	if ((target & WGSL_TARGET_PREDECLARED) != 0U) {
		row = wgsl_predeclared_at(target & ~WGSL_TARGET_PREDECLARED);
		if (row->kind == WGSL_PREDECLARED_FUNCTION)
			wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);
	} else {
		kind = emitter->tree->nodes[target].kind;
		if (kind != WGSL_NODE_STRUCT && kind != WGSL_NODE_ALIAS)
			wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);
	}

	/* Vectors and structures are put together from their arguments. */
	type = expression_type(emitter, node);
	found = wgsl_type_at(&emitter->checked->types, type);
	if (found->kind == WGSL_TYPE_VECTOR)
		id = expression_vector(emitter, node, type);
	else if (found->kind == WGSL_TYPE_STRUCT)
		id = expression_structure(emitter, node, type);
	else
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);

	/* Succeeded: the value. */
	return id;
}

/* A vector of scalars and vectors of its component type, or of one scalar spread over it. */
static uint32_t
expression_vector(
	struct wgsl_emitter *emitter,
	uint32_t node,
	uint32_t type)
{
	uint32_t parts[EXPRESSION_COMPONENTS];
	uint32_t component;
	uint32_t argument;
	uint32_t taken;
	uint32_t width;
	uint32_t filled;
	uint32_t type_id;
	uint32_t count;
	uint32_t id;
	uint32_t first;

	/* Each argument keeps the component type: a conversion is not translated yet. */
	component = expression_component(emitter, type);
	count = expression_count(emitter, type);
	first = emitter->tree->nodes[node].b;
	filled = 0U;
	width = 0U;
	for (argument = first; argument != 0U; argument = emitter->tree->nodes[argument].next) {
		taken = expression_type(emitter, argument);
		if (expression_component(emitter, taken) != component)
			wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);
		width += expression_count(emitter, taken);
		if (expression_count(emitter, taken) == 0U)
			width++;
		if (filled >= count)
			wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);
		parts[filled] = wgsl_emit_value(emitter, argument);
		filled++;
	}

	/* One scalar is spread over the vector. */
	if (filled == 1U && width == 1U) {
		id = wgsl_emit_splat(emitter, parts[0], type);
		return id;
	}

	/* One vector of the same type is that value. */
	if (filled == 1U && width == count)
		return parts[0];

	/* The components of the arguments make up the vector. */
	if (width != count)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);
	type_id = wgsl_emit_type(emitter, type, WGSL_FORM_VALUE);
	id = wgsl_emit_op(emitter, SPV_OP_COMPOSITE_CONSTRUCT, type_id, parts, filled);

	/* Succeeded: the vector. */
	return id;
}

/* A structure of its members in order. */
static uint32_t
expression_structure(
	struct wgsl_emitter *emitter,
	uint32_t node,
	uint32_t type)
{
	const struct wgsl_type *found;
	uint32_t *parts;
	uint32_t argument;
	uint32_t count;
	uint32_t type_id;
	uint32_t id;

	/* One argument for each member. */
	found = wgsl_type_at(&emitter->checked->types, type);
	parts = glsl_alloc(&emitter->arena, ((size_t)found->member_count + 1U) * sizeof(*parts));
	count = 0U;
	for (argument = emitter->tree->nodes[node].b; argument != 0U; argument = emitter->tree->nodes[argument].next) {
		if (count >= found->member_count)
			wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);
		parts[count] = wgsl_emit_value(emitter, argument);
		count++;
	}

	/* The structure of them. */
	type_id = wgsl_emit_type(emitter, type, WGSL_FORM_VALUE);
	id = wgsl_emit_op(emitter, SPV_OP_COMPOSITE_CONSTRUCT, type_id, parts, count);

	/* Succeeded: the structure. */
	return id;
}

/* The negation of an i32 or f32 scalar or vector. */
static uint32_t
expression_unary(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	const struct wgsl_node *expression;
	uint32_t type;
	uint32_t component;
	uint32_t operand;
	uint32_t opcode;
	uint32_t type_id;
	uint32_t id;

	/* Only '-' so far; '!', '~', '&' and '*' come later. */
	expression = &emitter->tree->nodes[node];
	if (expression->detail != WGSL_TOKEN_MINUS)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);
	type = expression_type(emitter, node);
	component = expression_component(emitter, type);
	opcode = SPV_OP_F_NEGATE;
	if (component == WGSL_TYPE_I32)
		opcode = SPV_OP_S_NEGATE;
	else if (component != WGSL_TYPE_F32)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);

	/* The operand, then its negation. */
	operand = wgsl_emit_value(emitter, expression->a);
	type_id = wgsl_emit_type(emitter, type, WGSL_FORM_VALUE);
	id = wgsl_emit_op(emitter, opcode, type_id, &operand, 1U);

	/* Succeeded: the negation. */
	return id;
}

/* The sum, difference, product or f32 quotient of numbers, a scalar spread over the vector with it. */
static uint32_t
expression_binary(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	const struct wgsl_node *expression;
	uint32_t operands[2];
	uint32_t left_type;
	uint32_t right_type;
	uint32_t type;
	uint32_t component;
	uint32_t count;
	uint32_t opcode;
	uint32_t type_id;
	uint32_t id;

	/* The numbers the operator takes and gives; matrices and the other operators come later. */
	expression = &emitter->tree->nodes[node];
	type = expression_type(emitter, node);
	left_type = expression_type(emitter, expression->a);
	right_type = expression_type(emitter, expression->b);
	component = expression_component(emitter, type);
	opcode = expression_opcode(emitter, expression->detail, component);
	if (expression_component(emitter, left_type) != component || expression_component(emitter, right_type) != component)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);

	/* The operands, left then right, and a scalar spread when the other is a vector. */
	operands[0] = wgsl_emit_value(emitter, expression->a);
	operands[1] = wgsl_emit_value(emitter, expression->b);
	count = expression_count(emitter, type);
	if (count != 0U && expression_count(emitter, left_type) == 0U)
		operands[0] = wgsl_emit_splat(emitter, operands[0], type);
	if (count != 0U && expression_count(emitter, right_type) == 0U)
		operands[1] = wgsl_emit_splat(emitter, operands[1], type);
	type_id = wgsl_emit_type(emitter, type, WGSL_FORM_VALUE);
	id = wgsl_emit_op(emitter, opcode, type_id, operands, 2U);

	/* Succeeded: the result. */
	return id;
}

/* The instruction of an operator on a component type. */
static uint32_t
expression_opcode(
	struct wgsl_emitter *emitter,
	uint32_t token,
	uint32_t component)
{
	/* A float's instructions. */
	if (component == WGSL_TYPE_F32) {
		if (token == WGSL_TOKEN_PLUS)
			return SPV_OP_F_ADD;
		if (token == WGSL_TOKEN_MINUS)
			return SPV_OP_F_SUB;
		if (token == WGSL_TOKEN_STAR)
			return SPV_OP_F_MUL;
		if (token == WGSL_TOKEN_SLASH)
			return SPV_OP_F_DIV;
	}

	/* An integer's; division and remainder need their guards, which come later. */
	if (component == WGSL_TYPE_I32 || component == WGSL_TYPE_U32) {
		if (token == WGSL_TOKEN_PLUS)
			return SPV_OP_I_ADD;
		if (token == WGSL_TOKEN_MINUS)
			return SPV_OP_I_SUB;
		if (token == WGSL_TOKEN_STAR)
			return SPV_OP_I_MUL;
	}

	/* The others are not translated yet. */
	wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);
}
