/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The conversions of scalar kinds in a translated shader, the value
 * constructors of scalars, vectors and matrices, which convert their
 * arguments, and bitcast, which keeps the bits as another kind.
 *
 * SPIR-V leaves a float converted to an integer outside its range undefined,
 * so the float is held in the range first: WGSL gives the nearest number of
 * the integer type that an f32 can hold.
 */

#include "wgsl/emit-internal.h"

#include <errno.h>
#include <string.h>

/* GLSL.std.450's instruction for a float held between two bounds. */
#define CONVERT_FCLAMP		43U

/* The most components of a vector, and the most columns of a matrix. */
#define CONVERT_COMPONENTS	4U

/* The bounds of the integer types that an f32 holds exactly: the largest is the last f32 below each limit. */
#define CONVERT_I32_LEAST	(-2147483648.0f)
#define CONVERT_I32_MOST	2147483520.0f
#define CONVERT_U32_MOST	4294967040.0f

static uint32_t convert_scalar(struct wgsl_emitter *emitter, uint32_t node, uint32_t type);
static uint32_t convert_vector(struct wgsl_emitter *emitter, uint32_t node, uint32_t type);
static uint32_t convert_matrix(struct wgsl_emitter *emitter, uint32_t node, uint32_t type);
static uint32_t convert_boolean(struct wgsl_emitter *emitter, uint32_t value, uint32_t from, uint32_t count, uint32_t type_id);
static uint32_t convert_choice(struct wgsl_emitter *emitter, uint32_t value, uint32_t to, uint32_t count, uint32_t type_id);
static uint32_t convert_integer(struct wgsl_emitter *emitter, uint32_t value, uint32_t to, uint32_t count, uint32_t type_id);
static uint32_t convert_bits(float value);

/*
 * Gives the id of the constant of a number kind with the given 32 bits: a
 * scalar, or for a count a vector with every component it.
 */
uint32_t
wgsl_emit_filled(
	struct wgsl_emitter *emitter,
	uint32_t component,
	uint32_t count,
	uint32_t bits)
{
	uint32_t parts[CONVERT_COMPONENTS];
	uint32_t type_id;
	uint32_t index;
	uint32_t id;

	/* The scalar constant. */
	type_id = wgsl_emit_type(emitter, component, WGSL_FORM_VALUE);
	id = glsl_module_constant(&emitter->module, type_id, bits);
	if (count == 0U)
		return id;

	/* The vector of it. */
	for (index = 0U; index < count; index++)
		parts[index] = id;
	type_id = wgsl_emit_vector_type(emitter, component, count);
	id = glsl_module_composite(&emitter->module, type_id, parts, count);

	/* Succeeded: the vector. */
	return id;
}

/*
 * Converts a scalar or a vector of one kind to a type of the same shape, as a
 * value constructor does, and gives the converted value's id.
 */
uint32_t
wgsl_emit_convert(
	struct wgsl_emitter *emitter,
	uint32_t value,
	uint32_t from,
	uint32_t to)
{
	uint32_t source;
	uint32_t target;
	uint32_t count;
	uint32_t type_id;
	uint32_t opcode;
	uint32_t id;

	/* A value of the kind already is that value. */
	source = wgsl_emit_component_type(emitter, from);
	target = wgsl_emit_component_type(emitter, to);
	if (source == target)
		return value;
	count = wgsl_emit_component_count(emitter, to);
	if (count != 0U)
		type_id = wgsl_emit_vector_type(emitter, target, count);
	else
		type_id = wgsl_emit_type(emitter, target, WGSL_FORM_VALUE);

	/* A bool is a comparison with zero, and becomes 1 or 0. */
	if (target == WGSL_TYPE_BOOL) {
		id = convert_boolean(emitter, value, source, count, type_id);
		return id;
	}
	if (source == WGSL_TYPE_BOOL) {
		id = convert_choice(emitter, value, target, count, type_id);
		return id;
	}

	/* An integer from a float is held in range; between the integers the bits are kept. */
	if (target == WGSL_TYPE_I32 || target == WGSL_TYPE_U32) {
		if (source == WGSL_TYPE_F32) {
			id = convert_integer(emitter, value, target, count, type_id);
			return id;
		}
		if (source != WGSL_TYPE_I32 && source != WGSL_TYPE_U32)
			wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);
		id = wgsl_emit_op(emitter, SPV_OP_BITCAST, type_id, &value, 1U);
		return id;
	}

	/* A float from an integer. */
	if (target != WGSL_TYPE_F32 || (source != WGSL_TYPE_I32 && source != WGSL_TYPE_U32))
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);
	opcode = SPV_OP_CONVERT_U_TO_F;
	if (source == WGSL_TYPE_I32)
		opcode = SPV_OP_CONVERT_S_TO_F;
	id = wgsl_emit_op(emitter, opcode, type_id, &value, 1U);

	/* Succeeded: the float. */
	return id;
}

/*
 * Gives the value of a constructor of a scalar, a vector or a matrix: of its
 * arguments, converted where the constructor converts.
 */
uint32_t
wgsl_emit_construct(
	struct wgsl_emitter *emitter,
	uint32_t node,
	uint32_t type)
{
	const struct wgsl_type *found;
	uint32_t count;
	uint32_t id;

	/* A scalar is one value; a vector and a matrix are put together from parts. */
	found = wgsl_type_at(&emitter->checked->types, type);
	count = wgsl_emit_component_count(emitter, type);
	if (found->kind == WGSL_TYPE_MATRIX)
		id = convert_matrix(emitter, node, type);
	else if (count == 0U)
		id = convert_scalar(emitter, node, type);
	else
		id = convert_vector(emitter, node, type);

	/* Succeeded: the value. */
	return id;
}

/*
 * Gives the value of bitcast<T>(e): the bits of its argument as T, a number of
 * the same size; the same type is the value itself.
 */
uint32_t
wgsl_emit_bitcast(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	uint32_t argument;
	uint32_t from;
	uint32_t to;
	uint32_t value;
	uint32_t type_id;
	uint32_t id;

	/* The one argument, taken as a number of the shape of the result. */
	argument = emitter->tree->nodes[node].b;
	if (argument == 0U)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);
	from = wgsl_emit_type_of(emitter, argument);
	to = wgsl_emit_type_of(emitter, node);
	value = wgsl_emit_value(emitter, argument);
	if (from == to)
		return value;

	/* The bits, unchanged, as the other type. */
	type_id = wgsl_emit_type(emitter, to, WGSL_FORM_VALUE);
	id = wgsl_emit_op(emitter, SPV_OP_BITCAST, type_id, &value, 1U);

	/* Succeeded: the value. */
	return id;
}

/* T(e) of a scalar type: the argument converted, or zero without one. */
static uint32_t
convert_scalar(
	struct wgsl_emitter *emitter,
	uint32_t node,
	uint32_t type)
{
	uint32_t argument;
	uint32_t taken;
	uint32_t value;
	uint32_t id;

	/* Without an argument it is zero. */
	argument = emitter->tree->nodes[node].b;
	if (argument == 0U) {
		id = wgsl_emit_zero(emitter, type);
		return id;
	}
	if (emitter->tree->nodes[argument].next != 0U)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);

	/* The argument, then its conversion. */
	taken = wgsl_emit_type_of(emitter, argument);
	value = wgsl_emit_value(emitter, argument);
	id = wgsl_emit_convert(emitter, value, taken, type);

	/* Succeeded: the scalar. */
	return id;
}

/*
 * A vector: one scalar spread over it, one vector of its size converted, or
 * scalars and vectors of its component type whose components fill it.
 */
static uint32_t
convert_vector(
	struct wgsl_emitter *emitter,
	uint32_t node,
	uint32_t type)
{
	uint32_t parts[CONVERT_COMPONENTS];
	uint32_t component;
	uint32_t argument;
	uint32_t taken;
	uint32_t width;
	uint32_t filled;
	uint32_t type_id;
	uint32_t count;
	uint32_t first;
	uint32_t part;
	uint32_t id;

	/* Each argument's value, and how many components they have together. */
	component = wgsl_emit_component_type(emitter, type);
	count = wgsl_emit_component_count(emitter, type);
	first = emitter->tree->nodes[node].b;
	filled = 0U;
	width = 0U;
	taken = 0U;
	for (argument = first; argument != 0U; argument = emitter->tree->nodes[argument].next) {
		taken = wgsl_emit_type_of(emitter, argument);
		part = wgsl_emit_component_count(emitter, taken);
		width += part;
		if (part == 0U)
			width++;
		if (filled >= count)
			wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);
		parts[filled] = wgsl_emit_value(emitter, argument);
		filled++;
	}

	/* Without an argument it is zero. */
	if (filled == 0U) {
		id = wgsl_emit_zero(emitter, type);
		return id;
	}

	/* One vector of the size is converted, component by component. */
	part = wgsl_emit_component_count(emitter, taken);
	if (filled == 1U && part == count) {
		id = wgsl_emit_convert(emitter, parts[0], taken, type);
		return id;
	}

	/* Otherwise every argument is of the component type already. */
	for (argument = first; argument != 0U; argument = emitter->tree->nodes[argument].next) {
		taken = wgsl_emit_type_of(emitter, argument);
		part = wgsl_emit_component_type(emitter, taken);
		if (part != component)
			wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);
	}

	/* One scalar is spread over the vector. */
	if (filled == 1U && width == 1U) {
		id = wgsl_emit_splat(emitter, parts[0], type);
		return id;
	}

	/* The components of the arguments make up the vector. */
	if (width != count)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);
	type_id = wgsl_emit_type(emitter, type, WGSL_FORM_VALUE);
	id = wgsl_emit_op(emitter, SPV_OP_COMPOSITE_CONSTRUCT, type_id, parts, filled);

	/* Succeeded: the vector. */
	return id;
}

/*
 * A matrix: one matrix of the shape converted, its columns as vectors, or its
 * components one by one, column after column.
 */
static uint32_t
convert_matrix(
	struct wgsl_emitter *emitter,
	uint32_t node,
	uint32_t type)
{
	const struct wgsl_type *found;
	const struct wgsl_type *taken_type;
	uint32_t parts[CONVERT_COMPONENTS * CONVERT_COMPONENTS];
	uint32_t columns[CONVERT_COMPONENTS];
	uint32_t argument;
	uint32_t taken;
	uint32_t count;
	uint32_t rows;
	uint32_t type_id;
	uint32_t column_id;
	uint32_t column;
	uint32_t id;

	/* Each argument's value, in order. */
	found = wgsl_type_at(&emitter->checked->types, type);
	rows = found->detail;
	count = 0U;
	taken = 0U;
	for (argument = emitter->tree->nodes[node].b; argument != 0U; argument = emitter->tree->nodes[argument].next) {
		if (count >= CONVERT_COMPONENTS * CONVERT_COMPONENTS)
			wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);
		taken = wgsl_emit_type_of(emitter, argument);
		parts[count] = wgsl_emit_value(emitter, argument);
		count++;
	}

	/* Without an argument it is zero. */
	if (count == 0U) {
		id = wgsl_emit_zero(emitter, type);
		return id;
	}

	/* One matrix of the shape is converted; only f32 matrices are translated, so it is the value itself. */
	if (count == 1U) {
		taken_type = wgsl_type_at(&emitter->checked->types, taken);
		if (taken_type->kind != WGSL_TYPE_MATRIX || taken != type)
			wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);
		return parts[0];
	}

	/* Components one by one make the columns first. */
	column_id = wgsl_emit_vector_type(emitter, found->element, rows);
	if (count == found->count * rows) {
		for (column = 0U; column < found->count; column++)
			columns[column] = wgsl_emit_op(emitter, SPV_OP_COMPOSITE_CONSTRUCT, column_id, &parts[column * rows], rows);
	} else if (count == found->count) {
		for (column = 0U; column < found->count; column++)
			columns[column] = parts[column];
	} else {
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);
	}

	/* The matrix of its columns. */
	type_id = wgsl_emit_type(emitter, type, WGSL_FORM_VALUE);
	id = wgsl_emit_op(emitter, SPV_OP_COMPOSITE_CONSTRUCT, type_id, columns, found->count);

	/* Succeeded: the matrix. */
	return id;
}

/* Whether each component of a number is not zero; a NaN is not. */
static uint32_t
convert_boolean(
	struct wgsl_emitter *emitter,
	uint32_t value,
	uint32_t from,
	uint32_t count,
	uint32_t type_id)
{
	uint32_t operands[2];
	uint32_t opcode;
	uint32_t id;

	/* A float compares unordered, so a NaN is true. */
	opcode = SPV_OP_I_NOT_EQUAL;
	if (from == WGSL_TYPE_F32)
		opcode = SPV_OP_F_UNORD_NOT_EQUAL;

	/* The comparison with zero, whose bits are all zero in each kind. */
	operands[0] = value;
	operands[1] = wgsl_emit_filled(emitter, from, count, 0U);
	id = wgsl_emit_op(emitter, opcode, type_id, operands, 2U);

	/* Succeeded: the bool. */
	return id;
}

/* 1 where a bool is true and 0 where it is false, of a number kind. */
static uint32_t
convert_choice(
	struct wgsl_emitter *emitter,
	uint32_t value,
	uint32_t to,
	uint32_t count,
	uint32_t type_id)
{
	uint32_t operands[3];
	uint32_t one;
	uint32_t id;

	/* The bits of 1 are its own in a float. */
	one = 1U;
	if (to == WGSL_TYPE_F32)
		one = convert_bits(1.0f);
	else if (to != WGSL_TYPE_I32 && to != WGSL_TYPE_U32)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);

	/* The choice between 1 and 0. */
	operands[0] = value;
	operands[1] = wgsl_emit_filled(emitter, to, count, one);
	operands[2] = wgsl_emit_filled(emitter, to, count, 0U);
	id = wgsl_emit_op(emitter, SPV_OP_SELECT, type_id, operands, 3U);

	/* Succeeded: the number. */
	return id;
}

/* The integer of a float, held between the bounds of the integer type and rounded toward zero. */
static uint32_t
convert_integer(
	struct wgsl_emitter *emitter,
	uint32_t value,
	uint32_t to,
	uint32_t count,
	uint32_t type_id)
{
	uint32_t operands[3];
	uint32_t float_id;
	uint32_t least;
	uint32_t most;
	uint32_t opcode;
	uint32_t held;
	uint32_t id;

	/* The bounds of the signed or the unsigned type. */
	least = convert_bits(0.0f);
	most = convert_bits(CONVERT_U32_MOST);
	opcode = SPV_OP_CONVERT_F_TO_U;
	if (to == WGSL_TYPE_I32) {
		least = convert_bits(CONVERT_I32_LEAST);
		most = convert_bits(CONVERT_I32_MOST);
		opcode = SPV_OP_CONVERT_F_TO_S;
	}

	/* The float held in them. */
	if (count != 0U)
		float_id = wgsl_emit_vector_type(emitter, WGSL_TYPE_F32, count);
	else
		float_id = wgsl_emit_type(emitter, WGSL_TYPE_F32, WGSL_FORM_VALUE);
	operands[0] = value;
	operands[1] = wgsl_emit_filled(emitter, WGSL_TYPE_F32, count, least);
	operands[2] = wgsl_emit_filled(emitter, WGSL_TYPE_F32, count, most);
	held = wgsl_emit_ext(emitter, CONVERT_FCLAMP, float_id, operands, 3U);

	/* Then converted. */
	id = wgsl_emit_op(emitter, opcode, type_id, &held, 1U);

	/* Succeeded: the integer. */
	return id;
}

/* The bits of a float. */
static uint32_t
convert_bits(
	float value)
{
	uint32_t bits;

	/* The float's representation. */
	memcpy(&bits, &value, sizeof(bits));
	return bits;
}
