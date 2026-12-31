/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The types and the constants of a translated module: the SPIR-V type of a
 * WGSL type, the constants of the values the check worked out, the zero
 * values and a scalar spread over a vector.  A type in the memory of a buffer
 * carries its layout (offsets and strides), so it is another type than that
 * of a value.  In the workgroup's memory no layout is said, a bool is kept
 * as a u32 (the drivers have no bool there) and an atomic is its integer, as
 * it is in a storage buffer.
 *
 * Vulkan has no matrix in a uniform block whose columns are closer than 16
 * bytes, and a WGSL matrix of two rows has columns 8 bytes apart, so in a
 * uniform block each such matrix is opened up: a vec2 member for each column,
 * in the structure that holds it or, as an element of an array or as the
 * whole store, in a structure of its own.
 *
 * Each type and constant is declared once; the module builder finds it again
 * by its words, and the emitter keeps the ids by type and value number.
 */

#include "wgsl/emit-internal.h"

#include <errno.h>
#include <string.h>

/* The bits of an integer and a float type. */
#define TYPE_BITS		32U

/* The signedness operand of an integer type. */
#define TYPE_UNSIGNED		0U
#define TYPE_SIGNED		1U

/* The largest width a type is counted as; no value of a module reaches it. */
#define TYPE_WIDTH_MOST		((uint64_t)1U << 40)

static uint32_t type_scalar(struct wgsl_emitter *emitter, uint32_t kind);
static uint32_t type_structure(struct wgsl_emitter *emitter, uint32_t type, enum wgsl_form form);
static uint32_t type_array(struct wgsl_emitter *emitter, uint32_t type, enum wgsl_form form);
static uint32_t type_laid_structure(struct wgsl_emitter *emitter, uint32_t type, enum wgsl_form form);
static uint32_t type_columns(struct wgsl_emitter *emitter, uint32_t type);
static void type_member_layout(struct wgsl_emitter *emitter, uint32_t block, uint32_t index, uint32_t type, enum wgsl_form form, uint32_t offset);
static int type_all_zero(const struct wgsl_values *values, uint32_t number, uint32_t offset, uint64_t width);
static uint32_t type_part(struct wgsl_emitter *emitter, const struct wgsl_values *values, uint32_t number, uint32_t type, uint32_t offset);
static uint32_t type_vector_part(struct wgsl_emitter *emitter, const struct wgsl_values *values, uint32_t number, uint32_t component, uint32_t count, uint32_t offset);
static uint32_t type_composite_part(struct wgsl_emitter *emitter, const struct wgsl_values *values, uint32_t number, uint32_t type, uint32_t offset);
static uint32_t type_scalar_part(struct wgsl_emitter *emitter, const struct wgsl_values *values, uint32_t number, uint32_t kind, uint32_t offset);

/*
 * Gives the id of a WGSL type in a form: a value's, one laid out in a uniform
 * or a storage buffer, or one of the workgroup's memory.
 */
uint32_t
wgsl_emit_type(
	struct wgsl_emitter *emitter,
	uint32_t type,
	enum wgsl_form form)
{
	const struct wgsl_type *found;
	uint32_t operands[3];
	uint32_t column;
	uint32_t id;
	uint32_t count;
	uint32_t rows;
	uint32_t opened;
	uint32_t element;

	/* The type was declared already. */
	id = emitter->types[form][type];
	if (id != 0U)
		return id;

	/* A type is made of types nested at most to the check's depth. */
	wgsl_emit_count(emitter);
	found = wgsl_type_at(&emitter->checked->types, type);
	switch (found->kind) {
	case WGSL_TYPE_BOOL:
		/* A bool of the workgroup's memory is kept as a u32. */
		if (form == WGSL_FORM_WORKGROUP)
			id = type_scalar(emitter, WGSL_TYPE_U32);
		else
			id = type_scalar(emitter, found->kind);
		break;
	case WGSL_TYPE_I32:
	case WGSL_TYPE_U32:
	case WGSL_TYPE_F32:
		id = type_scalar(emitter, found->kind);
		break;
	case WGSL_TYPE_ATOMIC:
		/* An atomic of a buffer or of the workgroup is its integer. */
		if (form != WGSL_FORM_STORAGE && form != WGSL_FORM_WORKGROUP)
			wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);
		id = type_scalar(emitter, found->element);
		break;
	case WGSL_TYPE_VECTOR:
		count = found->count;
		element = found->element;
		if (form == WGSL_FORM_WORKGROUP && element == WGSL_TYPE_BOOL)
			element = WGSL_TYPE_U32;
		id = wgsl_emit_vector_type(emitter, element, count);
		break;
	case WGSL_TYPE_MATRIX:
		count = found->count;
		rows = found->detail;

		/* A uniform block's columns of two rows are not far enough apart, so they are opened up. */
		opened = wgsl_emit_opened_columns(emitter, type);
		if (form == WGSL_FORM_UNIFORM && opened != 0U) {
			id = type_columns(emitter, type);
			break;
		}
		column = wgsl_emit_vector_type(emitter, found->element, rows);
		operands[0] = 0U;
		operands[1] = column;
		operands[2] = count;
		id = glsl_module_declare(&emitter->module, SPV_OP_TYPE_MATRIX, operands, 3U, 0);
		break;
	case WGSL_TYPE_ARRAY:
		id = type_array(emitter, type, form);
		break;
	case WGSL_TYPE_STRUCT:
		if (form == WGSL_FORM_VALUE || form == WGSL_FORM_WORKGROUP)
			id = type_structure(emitter, type, form);
		else
			id = type_laid_structure(emitter, type, form);
		break;
	default:
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);
	}
	emitter->types[form][type] = id;
	wgsl_emit_leave(emitter);

	/* Succeeded: the type's id. */
	return id;
}

/*
 * Gives the id of a vector of a scalar type, which need not be a type of the
 * check's table (the column of a matrix may not be).
 */
uint32_t
wgsl_emit_vector_type(
	struct wgsl_emitter *emitter,
	uint32_t component,
	uint32_t count)
{
	uint32_t operands[3];
	uint32_t scalar;
	uint32_t id;

	/* The component's type, then the vector of it. */
	scalar = wgsl_emit_type(emitter, component, WGSL_FORM_VALUE);
	operands[0] = 0U;
	operands[1] = scalar;
	operands[2] = count;
	id = glsl_module_declare(&emitter->module, SPV_OP_TYPE_VECTOR, operands, 3U, 0);

	/* Succeeded: the vector's id. */
	return id;
}

/*
 * Gives the count of an array's elements: one known when the shader is made,
 * or the one the overrides give; a runtime-sized array has none here.
 */
uint32_t
wgsl_emit_array_length(
	struct wgsl_emitter *emitter,
	uint32_t type)
{
	const struct wgsl_type *found;
	union wgsl_slot slot;
	uint32_t number;

	/* A count known when the shader is made is in the type. */
	found = wgsl_type_at(&emitter->checked->types, type);
	if (found->kind == WGSL_TYPE_ARRAY && found->detail == WGSL_COUNT_FIXED)
		return found->count;

	/* An override's count was worked out from the node the type names. */
	number = 0U;
	if (found->kind == WGSL_TYPE_ARRAY && found->detail == WGSL_COUNT_OVERRIDE)
		number = emitter->overridden.numbers[found->count];
	if (number == 0U)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);
	slot = wgsl_value_slot(&emitter->overridden.values, number, 0U);

	/* Succeeded: the count. */
	return (uint32_t)slot.integer;
}

/*
 * Gives the id of the pointer to a type in a storage class.
 */
uint32_t
wgsl_emit_pointer_type(
	struct wgsl_emitter *emitter,
	uint32_t storage,
	uint32_t type_id)
{
	uint32_t operands[3];
	uint32_t id;

	/* The same pointer type is declared once. */
	operands[0] = 0U;
	operands[1] = storage;
	operands[2] = type_id;
	id = glsl_module_declare(&emitter->module, SPV_OP_TYPE_POINTER, operands, 3U, 0);

	/* Succeeded: the pointer type. */
	return id;
}

/*
 * Gives a new structure for the block of a buffer that holds a type: the
 * members of a structure type, or the one member of any other type, laid out
 * as the form says.  Each call makes a structure of its own, for the block's
 * decorations are the variable's.
 */
uint32_t
wgsl_emit_block_type(
	struct wgsl_emitter *emitter,
	uint32_t type,
	enum wgsl_form form)
{
	const struct wgsl_type *found;
	uint32_t operands[2];
	uint32_t opened;
	uint32_t id;

	/* A structure's members are the block's members. */
	found = wgsl_type_at(&emitter->checked->types, type);
	if (found->kind == WGSL_TYPE_STRUCT) {
		id = type_laid_structure(emitter, type, form);
		return id;
	}

	/* A uniform block's matrix of two rows is a block of its columns, without a wrapper. */
	opened = wgsl_emit_opened_columns(emitter, type);
	if (form == WGSL_FORM_UNIFORM && opened != 0U) {
		id = type_columns(emitter, type);
		return id;
	}

	/* Anything else is the one member of a wrapper, at offset 0. */
	operands[0] = 0U;
	operands[1] = wgsl_emit_type(emitter, type, form);
	id = glsl_module_declare(&emitter->module, SPV_OP_TYPE_STRUCT, operands, 2U, 1);
	type_member_layout(emitter, id, 0U, type, form, 0U);

	/* Succeeded: the wrapper. */
	return id;
}

/*
 * Gives the id of a u32 constant.
 */
uint32_t
wgsl_emit_uint(
	struct wgsl_emitter *emitter,
	uint32_t value)
{
	uint32_t type;
	uint32_t id;

	/* The type, then the constant of it. */
	type = wgsl_emit_type(emitter, WGSL_TYPE_U32, WGSL_FORM_VALUE);
	id = glsl_module_constant(&emitter->module, type, value);

	/* Succeeded: the constant. */
	return id;
}

/*
 * Gives the id of an i32 constant.
 */
uint32_t
wgsl_emit_int(
	struct wgsl_emitter *emitter,
	int32_t value)
{
	uint32_t type;
	uint32_t id;

	/* The type, then the constant of its bits. */
	type = wgsl_emit_type(emitter, WGSL_TYPE_I32, WGSL_FORM_VALUE);
	id = glsl_module_constant(&emitter->module, type, (uint32_t)value);

	/* Succeeded: the constant. */
	return id;
}

/*
 * Gives the id of an f32 constant with exactly the bits of a float.
 */
uint32_t
wgsl_emit_float(
	struct wgsl_emitter *emitter,
	float value)
{
	uint32_t type;
	uint32_t bits;
	uint32_t id;

	/* The bits of the float are the constant's word. */
	memcpy(&bits, &value, sizeof(bits));
	type = wgsl_emit_type(emitter, WGSL_TYPE_F32, WGSL_FORM_VALUE);
	id = glsl_module_constant(&emitter->module, type, bits);

	/* Succeeded: the constant. */
	return id;
}

/*
 * Gives the id of the constant true or false.
 */
uint32_t
wgsl_emit_bool(
	struct wgsl_emitter *emitter,
	int value)
{
	uint32_t type;
	uint32_t id;

	/* The type, then the constant of it. */
	type = wgsl_emit_type(emitter, WGSL_TYPE_BOOL, WGSL_FORM_VALUE);
	id = glsl_module_bool(&emitter->module, type, value);

	/* Succeeded: the constant. */
	return id;
}

/*
 * Gives the id of the constant of a value the check worked out, of the value's
 * type.
 */
uint32_t
wgsl_emit_constant(
	struct wgsl_emitter *emitter,
	uint32_t number,
	uint32_t type)
{
	const struct wgsl_value *value;
	uint32_t id;

	/* The same value is written once. */
	id = emitter->constants[number];
	if (id != 0U)
		return id;

	/* A value that is all zero has no scalars to walk. */
	value = wgsl_value_at(&emitter->checked->values, number);
	if (value->first == WGSL_VALUE_ZERO)
		id = wgsl_emit_zero(emitter, type);
	else
		id = type_part(emitter, &emitter->checked->values, number, type, 0U);
	emitter->constants[number] = id;

	/* Succeeded: the constant. */
	return id;
}

/*
 * Gives the id of the constant of a value the overrides made, of the value's
 * type; the module declares each constant once.
 */
uint32_t
wgsl_emit_override_constant(
	struct wgsl_emitter *emitter,
	uint32_t number)
{
	const struct wgsl_value *value;
	uint32_t id;

	/* A value that is all zero has no scalars to walk. */
	value = wgsl_value_at(&emitter->overridden.values, number);
	if (value->first == WGSL_VALUE_ZERO)
		id = wgsl_emit_zero(emitter, value->type);
	else
		id = type_part(emitter, &emitter->overridden.values, number, value->type, 0U);

	/* Succeeded: the constant. */
	return id;
}

/*
 * Gives the id of the zero value of a type: a scalar's zero, or the null of a
 * composite.
 */
uint32_t
wgsl_emit_zero(
	struct wgsl_emitter *emitter,
	uint32_t type)
{
	const struct wgsl_type *found;
	uint32_t operands[2];
	uint32_t id;

	/* Each scalar has its own zero constant. */
	found = wgsl_type_at(&emitter->checked->types, type);
	switch (found->kind) {
	case WGSL_TYPE_BOOL:
		id = wgsl_emit_bool(emitter, 0);
		return id;
	case WGSL_TYPE_I32:
		id = wgsl_emit_int(emitter, 0);
		return id;
	case WGSL_TYPE_U32:
		id = wgsl_emit_uint(emitter, 0U);
		return id;
	case WGSL_TYPE_F32:
		id = wgsl_emit_float(emitter, 0.0f);
		return id;
	default:
		break;
	}

	/* A composite is OpConstantNull, declared once. */
	operands[0] = wgsl_emit_type(emitter, type, WGSL_FORM_VALUE);
	operands[1] = 0U;
	id = glsl_module_declare(&emitter->module, SPV_OP_CONSTANT_NULL, operands, 2U, 0);

	/* Succeeded: the zero value. */
	return id;
}

/*
 * Gives the id of a vector whose components are all one scalar.
 */
uint32_t
wgsl_emit_splat(
	struct wgsl_emitter *emitter,
	uint32_t id,
	uint32_t type)
{
	const struct wgsl_type *found;
	uint32_t operands[4];
	uint32_t type_id;
	uint32_t count;
	uint32_t index;
	uint32_t made;

	/* One operand for each component. */
	found = wgsl_type_at(&emitter->checked->types, type);
	count = found->count;
	for (index = 0U; index < count; index++)
		operands[index] = id;
	type_id = wgsl_emit_type(emitter, type, WGSL_FORM_VALUE);
	made = wgsl_emit_op(emitter, SPV_OP_COMPOSITE_CONSTRUCT, type_id, operands, count);

	/* Succeeded: the vector. */
	return made;
}

/* Declares a scalar type. */
static uint32_t
type_scalar(
	struct wgsl_emitter *emitter,
	uint32_t kind)
{
	uint32_t operands[3];
	uint32_t opcode;
	uint32_t id;
	unsigned count;

	/* Each scalar has its own instruction. */
	operands[0] = 0U;
	operands[1] = TYPE_BITS;
	operands[2] = TYPE_UNSIGNED;
	opcode = SPV_OP_TYPE_BOOL;
	count = 1U;
	if (kind == WGSL_TYPE_F32) {
		opcode = SPV_OP_TYPE_FLOAT;
		count = 2U;
	} else if (kind == WGSL_TYPE_I32) {
		opcode = SPV_OP_TYPE_INT;
		operands[2] = TYPE_SIGNED;
		count = 3U;
	} else if (kind == WGSL_TYPE_U32) {
		opcode = SPV_OP_TYPE_INT;
		count = 3U;
	}
	id = glsl_module_declare(&emitter->module, opcode, operands, count, 0);

	/* Succeeded: the type. */
	return id;
}

/* Declares the type of a structure from its members' types in a form of no layout. */
static uint32_t
type_structure(
	struct wgsl_emitter *emitter,
	uint32_t type,
	enum wgsl_form form)
{
	const struct wgsl_type *found;
	const struct wgsl_member *member;
	uint32_t *operands;
	uint32_t count;
	uint32_t index;
	uint32_t id;

	/* The result id's place, then each member's type. */
	found = wgsl_type_at(&emitter->checked->types, type);
	count = found->member_count;
	operands = glsl_alloc(&emitter->arena, ((size_t)count + 1U) * sizeof(*operands));
	for (index = 0U; index < count; index++) {
		member = wgsl_member_at(&emitter->checked->types, type, index);
		operands[index + 1U] = wgsl_emit_type(emitter, member->type, form);
	}
	id = glsl_module_declare(&emitter->module, SPV_OP_TYPE_STRUCT, operands, count + 1U, 0);

	/* Succeeded: the structure. */
	return id;
}

/*
 * Declares the type of an array.  In a buffer it carries its stride, and there
 * each form's array is its own type, for the stride is on the type; elsewhere
 * an array of the same elements and length is one type.
 */
static uint32_t
type_array(
	struct wgsl_emitter *emitter,
	uint32_t type,
	enum wgsl_form form)
{
	const struct wgsl_type *found;
	uint32_t operands[3];
	uint32_t element;
	uint32_t length;
	uint32_t id;
	uint32_t stride;
	int unique;
	int runtime;
	int laid;

	/* The element in the same form. */
	found = wgsl_type_at(&emitter->checked->types, type);
	element = wgsl_emit_type(emitter, found->element, form);
	laid = 0;
	if (form == WGSL_FORM_UNIFORM || form == WGSL_FORM_STORAGE)
		laid = 1;
	unique = laid;
	runtime = 0;
	if (form == WGSL_FORM_STORAGE && found->detail == WGSL_COUNT_RUNTIME)
		runtime = 1;

	/* A run-time array has no count; a buffer alone holds one. */
	if (runtime != 0) {
		operands[0] = 0U;
		operands[1] = element;
		id = glsl_module_declare(&emitter->module, SPV_OP_TYPE_RUNTIME_ARRAY, operands, 2U, unique);
	} else {
		length = wgsl_emit_array_length(emitter, type);
		length = wgsl_emit_uint(emitter, length);
		operands[0] = 0U;
		operands[1] = element;
		operands[2] = length;
		id = glsl_module_declare(&emitter->module, SPV_OP_TYPE_ARRAY, operands, 3U, unique);
	}

	/* The stride of a buffer's array is the layout's. */
	if (laid != 0) {
		stride = found->stride;
		glsl_module_decorate(&emitter->module, id, SPV_DECORATION_ARRAY_STRIDE, &stride, 1U);
	}

	/* Succeeded: the array. */
	return id;
}

/* Declares a structure of a buffer, its members at the offsets of the layout. */
static uint32_t
type_laid_structure(
	struct wgsl_emitter *emitter,
	uint32_t type,
	enum wgsl_form form)
{
	const struct wgsl_type *found;
	const struct wgsl_member *member;
	const struct wgsl_type *matrix;
	uint32_t *operands;
	uint32_t count;
	uint32_t index;
	uint32_t first;
	uint32_t columns;
	uint32_t column;
	uint32_t vector;
	uint32_t total;
	uint32_t id;

	/* In a uniform block a matrix of two rows takes a member for each column, so the numbers after it move up. */
	found = wgsl_type_at(&emitter->checked->types, type);
	count = found->member_count;
	total = count;
	if (form == WGSL_FORM_UNIFORM && count != 0U) {
		first = wgsl_uniform_member(emitter, type, count - 1U, &columns);
		total = first + columns;
	}

	/* Each member's type in the same form, or the vec2 of each column of an opened matrix. */
	operands = glsl_alloc(&emitter->arena, ((size_t)total + 1U) * sizeof(*operands));
	for (index = 0U; index < count; index++) {
		member = wgsl_member_at(&emitter->checked->types, type, index);
		first = index;
		columns = 1U;
		if (form == WGSL_FORM_UNIFORM)
			first = wgsl_uniform_member(emitter, type, index, &columns);
		if (columns == 1U) {
			operands[first + 1U] = wgsl_emit_type(emitter, member->type, form);
			continue;
		}
		matrix = wgsl_type_at(&emitter->checked->types, member->type);
		vector = wgsl_emit_vector_type(emitter, matrix->element, matrix->detail);
		for (column = 0U; column < columns; column++)
			operands[first + column + 1U] = vector;
	}
	id = glsl_module_declare(&emitter->module, SPV_OP_TYPE_STRUCT, operands, total + 1U, 1);

	/* Where each member is. */
	for (index = 0U; index < count; index++) {
		member = wgsl_member_at(&emitter->checked->types, type, index);
		first = index;
		columns = 1U;
		if (form == WGSL_FORM_UNIFORM)
			first = wgsl_uniform_member(emitter, type, index, &columns);
		if (columns == 1U) {
			type_member_layout(emitter, id, first, member->type, form, member->offset);
			continue;
		}
		matrix = wgsl_type_at(&emitter->checked->types, member->type);
		for (column = 0U; column < columns; column++)
			glsl_module_member_decorate(&emitter->module, id, first + column, SPV_DECORATION_OFFSET, member->offset + column * matrix->stride);
	}

	/* Succeeded: the structure. */
	return id;
}

/*
 * Declares a structure of the columns of a matrix of two rows, each a vec2
 * member one stride after the one before: the form of such a matrix in a
 * uniform block when no structure holds it as a member.
 */
static uint32_t
type_columns(
	struct wgsl_emitter *emitter,
	uint32_t type)
{
	const struct wgsl_type *found;
	uint32_t operands[5];
	uint32_t vector;
	uint32_t column;
	uint32_t id;

	/* A vec2 for each column. */
	found = wgsl_type_at(&emitter->checked->types, type);
	vector = wgsl_emit_vector_type(emitter, found->element, found->detail);
	operands[0] = 0U;
	for (column = 0U; column < found->count; column++)
		operands[column + 1U] = vector;
	id = glsl_module_declare(&emitter->module, SPV_OP_TYPE_STRUCT, operands, found->count + 1U, 1);

	/* Where each column is. */
	for (column = 0U; column < found->count; column++)
		glsl_module_member_decorate(&emitter->module, id, column, SPV_DECORATION_OFFSET, column * found->stride);

	/* Succeeded: the structure. */
	return id;
}

/* Says where a member of a block is, and how a matrix in it is laid out. */
static void
type_member_layout(
	struct wgsl_emitter *emitter,
	uint32_t block,
	uint32_t index,
	uint32_t type,
	enum wgsl_form form,
	uint32_t offset)
{
	const struct wgsl_type *found;

	/* The offset. */
	glsl_module_member_decorate(&emitter->module, block, index, SPV_DECORATION_OFFSET, offset);

	/* A matrix, or an array of them, says that its columns are one stride apart. */
	found = wgsl_type_at(&emitter->checked->types, type);
	while (found->kind == WGSL_TYPE_ARRAY)
		found = wgsl_type_at(&emitter->checked->types, found->element);
	if (found->kind != WGSL_TYPE_MATRIX)
		return;

	/* An opened matrix is a structure that says where its own columns are. */
	if (form == WGSL_FORM_UNIFORM && found->detail == 2U)
		return;
	glsl_module_member_decorate(&emitter->module, block, index, SPV_DECORATION_COL_MAJOR, 0xffffffffU);
	glsl_module_member_decorate(&emitter->module, block, index, SPV_DECORATION_MATRIX_STRIDE, found->stride);
}

/*
 * Gives the columns of a matrix type that a uniform block opens up, one whose
 * columns have two rows, or 0 for any other type.
 */
uint32_t
wgsl_emit_opened_columns(
	struct wgsl_emitter *emitter,
	uint32_t type)
{
	const struct wgsl_type *found;

	/* Only a matrix of two rows has columns closer than a uniform block takes. */
	found = wgsl_type_at(&emitter->checked->types, type);
	if (found->kind != WGSL_TYPE_MATRIX || found->detail != 2U)
		return 0U;

	/* Succeeded: its columns. */
	return found->count;
}

/*
 * Gives the number of the member of a structure in its uniform form that the
 * member at this place begins at, and in *count how many members it takes
 * there.  The numbers of a structure are worked out once.
 */
uint32_t
wgsl_uniform_member(
	struct wgsl_emitter *emitter,
	uint32_t structure,
	uint32_t member,
	uint32_t *count)
{
	const struct wgsl_type *found;
	const struct wgsl_member *part;
	uint32_t *numbers;
	uint32_t columns;
	uint32_t index;
	uint32_t next;
	size_t types;

	/* The table of the structures, made at the first. */
	if (emitter->uniform_members == NULL) {
		types = (size_t)WGSL_FIRST_MADE_TYPE + emitter->checked->types.types.count;
		emitter->uniform_members = glsl_alloc(&emitter->arena, types * sizeof(*emitter->uniform_members));
	}

	/* The numbers of this structure's members, each after the one before, an opened matrix taking one for each column. */
	numbers = emitter->uniform_members[structure];
	if (numbers == NULL) {
		found = wgsl_type_at(&emitter->checked->types, structure);
		numbers = glsl_alloc(&emitter->arena, ((size_t)found->member_count + 1U) * sizeof(*numbers));
		next = 0U;
		for (index = 0U; index < found->member_count; index++) {
			part = wgsl_member_at(&emitter->checked->types, structure, index);
			columns = wgsl_emit_opened_columns(emitter, part->type);
			numbers[index] = next;
			if (columns == 0U)
				next++;
			else
				next += columns;
		}
		numbers[found->member_count] = next;
		emitter->uniform_members[structure] = numbers;
	}

	/* Succeeded: the first, and how many up to the next member. */
	*count = numbers[member + 1U] - numbers[member];
	return numbers[member];
}

/*
 * Gives how many scalars a value of a type holds, held at a bound no module
 * reaches.
 */
uint64_t
wgsl_emit_width(
	struct wgsl_emitter *emitter,
	uint32_t type)
{
	const struct wgsl_type *found;
	const struct wgsl_member *member;
	uint64_t width;
	uint64_t element;
	uint32_t index;

	/* It was counted before. */
	width = emitter->widths[type];
	if (width != 0U)
		return width;

	/* A composite holds those of its parts. */
	found = wgsl_type_at(&emitter->checked->types, type);
	width = 1U;
	switch (found->kind) {
	case WGSL_TYPE_VECTOR:
		width = found->count;
		break;
	case WGSL_TYPE_MATRIX:
		width = (uint64_t)found->count * found->detail;
		break;
	case WGSL_TYPE_ARRAY:
		element = wgsl_emit_width(emitter, found->element);
		width = TYPE_WIDTH_MOST;
		if (element <= TYPE_WIDTH_MOST / ((uint64_t)found->count + 1U))
			width = element * found->count;
		break;
	case WGSL_TYPE_STRUCT:
		width = 0U;
		for (index = 0U; index < found->member_count; index++) {
			member = wgsl_member_at(&emitter->checked->types, type, index);
			element = wgsl_emit_width(emitter, member->type);
			width += element;
			if (width > TYPE_WIDTH_MOST)
				width = TYPE_WIDTH_MOST;
		}
		break;
	default:
		break;
	}
	emitter->widths[type] = width;

	/* Succeeded: the width. */
	return width;
}

/* Whether every scalar of a part of a value has all its bits zero. */
static int
type_all_zero(
	const struct wgsl_values *values,
	uint32_t number,
	uint32_t offset,
	uint64_t width)
{
	union wgsl_slot slot;
	uint64_t index;

	/* -0.0 has a bit set, so it is not zero. */
	for (index = 0U; index < width; index++) {
		slot = wgsl_value_slot(values, number, offset + (uint32_t)index);
		if (slot.integer != 0)
			return 0;
	}

	/* Every one is zero. */
	return 1;
}

/* The constant of the part of a value of a type, which begins at a scalar of it. */
static uint32_t
type_part(
	struct wgsl_emitter *emitter,
	const struct wgsl_values *values,
	uint32_t number,
	uint32_t type,
	uint32_t offset)
{
	const struct wgsl_type *found;
	uint32_t id;

	/* One step for each part, since a value may have very many. */
	wgsl_emit_count(emitter);
	found = wgsl_type_at(&emitter->checked->types, type);
	switch (found->kind) {
	case WGSL_TYPE_BOOL:
	case WGSL_TYPE_I32:
	case WGSL_TYPE_U32:
	case WGSL_TYPE_F32:
		id = type_scalar_part(emitter, values, number, found->kind, offset);
		break;
	case WGSL_TYPE_VECTOR:
		id = type_vector_part(emitter, values, number, found->element, found->count, offset);
		break;
	default:
		id = type_composite_part(emitter, values, number, type, offset);
		break;
	}
	wgsl_emit_leave(emitter);

	/* Succeeded: the constant. */
	return id;
}

/* The constant of a vector of scalars of a value: null when they are all zero. */
static uint32_t
type_vector_part(
	struct wgsl_emitter *emitter,
	const struct wgsl_values *values,
	uint32_t number,
	uint32_t component,
	uint32_t count,
	uint32_t offset)
{
	uint32_t parts[4];
	uint32_t operands[2];
	uint32_t type_id;
	uint32_t index;
	uint32_t id;
	int zero;

	/* The vector's type is the same whether the check made it or not. */
	type_id = wgsl_emit_vector_type(emitter, component, count);

	/* All zero is the null of the vector. */
	zero = type_all_zero(values, number, offset, count);
	if (zero != 0) {
		operands[0] = type_id;
		operands[1] = 0U;
		id = glsl_module_declare(&emitter->module, SPV_OP_CONSTANT_NULL, operands, 2U, 0);
		return id;
	}

	/* Each component, then the composite of them. */
	for (index = 0U; index < count; index++)
		parts[index] = type_scalar_part(emitter, values, number, component, offset + index);
	id = glsl_module_composite(&emitter->module, type_id, parts, count);

	/* Succeeded: the vector. */
	return id;
}

/* The constant of a matrix, an array or a structure of a value: null when all zero. */
static uint32_t
type_composite_part(
	struct wgsl_emitter *emitter,
	const struct wgsl_values *values,
	uint32_t number,
	uint32_t type,
	uint32_t offset)
{
	const struct wgsl_type *found;
	const struct wgsl_member *member;
	uint32_t *parts;
	uint64_t width;
	uint64_t element_width;
	uint32_t type_id;
	uint32_t count;
	uint32_t index;
	uint32_t at;
	uint32_t id;
	int zero;

	/* All zero is the null of the type. */
	width = wgsl_emit_width(emitter, type);
	zero = type_all_zero(values, number, offset, width);
	if (zero != 0) {
		id = wgsl_emit_zero(emitter, type);
		return id;
	}

	/* A module has no composite of more parts than an instruction can list. */
	found = wgsl_type_at(&emitter->checked->types, type);
	count = found->count;
	if (found->kind == WGSL_TYPE_STRUCT)
		count = found->member_count;
	if (found->kind == WGSL_TYPE_ARRAY)
		count = wgsl_emit_array_length(emitter, type);
	if (count >= 0xffffU)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LARGE);
	type_id = wgsl_emit_type(emitter, type, WGSL_FORM_VALUE);
	parts = glsl_alloc(&emitter->arena, ((size_t)count + 1U) * sizeof(*parts));

	/* The columns of a matrix, the elements of an array or the members of a structure, in order. */
	at = offset;
	for (index = 0U; index < count; index++) {
		if (found->kind == WGSL_TYPE_MATRIX) {
			parts[index] = type_vector_part(emitter, values, number, found->element, found->detail, at);
			at += found->detail;
		} else if (found->kind == WGSL_TYPE_ARRAY) {
			parts[index] = type_part(emitter, values, number, found->element, at);
			element_width = wgsl_emit_width(emitter, found->element);
			at += (uint32_t)element_width;
		} else {
			member = wgsl_member_at(&emitter->checked->types, type, index);
			parts[index] = type_part(emitter, values, number, member->type, at);
			element_width = wgsl_emit_width(emitter, member->type);
			at += (uint32_t)element_width;
		}
	}
	id = glsl_module_composite(&emitter->module, type_id, parts, count);

	/* Succeeded: the composite. */
	return id;
}

/* The constant of one scalar of a value. */
static uint32_t
type_scalar_part(
	struct wgsl_emitter *emitter,
	const struct wgsl_values *values,
	uint32_t number,
	uint32_t kind,
	uint32_t offset)
{
	union wgsl_slot slot;
	uint32_t type_id;
	uint32_t bits;
	uint32_t id;
	int truth;

	/* The scalar's bits, as the type holds them. */
	slot = wgsl_value_slot(values, number, offset);
	if (kind == WGSL_TYPE_BOOL) {
		truth = 0;
		if (slot.integer != 0)
			truth = 1;
		id = wgsl_emit_bool(emitter, truth);
		return id;
	}
	bits = wgsl_scalar_bits(kind, slot);
	type_id = wgsl_emit_type(emitter, kind, WGSL_FORM_VALUE);
	id = glsl_module_constant(&emitter->module, type_id, bits);

	/* Succeeded: the constant. */
	return id;
}
