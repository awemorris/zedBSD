/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The loads and the stores of a translated shader.
 *
 * A value in the function's own memory is one value of its type, read or
 * written by one instruction.  A buffer and the workgroup's memory are read and
 * written a scalar or a vector at a time: a matrix column by column, an array
 * element by element and a structure member by member, and the value is put
 * together from what was read, or taken apart to be written, so the padding
 * between members is never touched.  The workgroup's memory keeps a bool as a
 * u32, so a bool there is compared with 0 when read and chosen as 1 or 0 when
 * written.  A whole value is read before any part of it is written elsewhere,
 * so a copy from a buffer into itself reads what was there before.  Once an
 * invocation discarded, a store into a storage buffer is skipped as a whole,
 * however many parts it has.
 *
 * A uniform block's matrix of two rows is opened up into a vec2 member for
 * each column (emit-type.c), which an index that is no constant cannot pick,
 * so such a column is read as every column, and the one of the index chosen.
 */

#include "wgsl/emit-internal.h"

#include <errno.h>
#include <string.h>

static void memory_check_size(struct wgsl_emitter *emitter, uint32_t type);
static uint32_t memory_leaf_load(struct wgsl_emitter *emitter, const struct wgsl_path *path, uint32_t type_id);
static void memory_leaf_store(struct wgsl_emitter *emitter, const struct wgsl_path *path, uint32_t type_id, uint32_t value);
static uint32_t memory_read(struct wgsl_emitter *emitter, const struct wgsl_path *path);
static void memory_write(struct wgsl_emitter *emitter, const struct wgsl_path *path, uint32_t value);
static int memory_kept_bool(struct wgsl_emitter *emitter, const struct wgsl_path *path);
static uint32_t memory_bool_load(struct wgsl_emitter *emitter, const struct wgsl_path *path);
static void memory_bool_store(struct wgsl_emitter *emitter, const struct wgsl_path *path, uint32_t value);
static uint32_t memory_dynamic_column(struct wgsl_emitter *emitter, const struct wgsl_path *path, uint32_t *columns);
static uint32_t memory_select(struct wgsl_emitter *emitter, const struct wgsl_path *path, uint32_t at, uint32_t columns);
static uint32_t memory_part(struct wgsl_emitter *emitter, uint32_t type_id, uint32_t value, uint32_t index);

/*
 * Loads the value a path ends at, of the path's type.
 */
uint32_t
wgsl_emit_load(
	struct wgsl_emitter *emitter,
	const struct wgsl_path *path)
{
	enum wgsl_form form;
	uint32_t storage;
	uint32_t type_id;
	uint32_t columns;
	uint32_t at;
	uint32_t id;

	/* A value in the function's own memory is one value of its type, however it is made. */
	form = wgsl_emit_form(emitter, path->variable, &storage);
	if (form == WGSL_FORM_VALUE) {
		type_id = wgsl_emit_type(emitter, path->type, WGSL_FORM_VALUE);
		id = memory_leaf_load(emitter, path, type_id);
		return id;
	}

	/* A value of the shared memory is bounded before it is taken apart. */
	memory_check_size(emitter, path->type);

	/* A column of an opened matrix picked at run time is read as each of the columns. */
	if (form == WGSL_FORM_UNIFORM) {
		at = memory_dynamic_column(emitter, path, &columns);
		if (at < path->count) {
			id = memory_select(emitter, path, at, columns);
			return id;
		}
	}

	/* Each scalar or vector of it, put together. */
	id = memory_read(emitter, path);

	/* Succeeded: the value. */
	return id;
}

/*
 * Stores a value of the path's type where a path ends.
 */
void
wgsl_emit_store(
	struct wgsl_emitter *emitter,
	const struct wgsl_path *path,
	uint32_t value)
{
	enum wgsl_form form;
	uint32_t storage;
	uint32_t type_id;
	uint32_t guard;

	/* A value in the function's own memory is one value of its type. */
	form = wgsl_emit_form(emitter, path->variable, &storage);
	if (form == WGSL_FORM_VALUE) {
		type_id = wgsl_emit_type(emitter, path->type, WGSL_FORM_VALUE);
		memory_leaf_store(emitter, path, type_id, value);
		return;
	}

	/* A value of the shared memory is bounded before it is taken apart; a zero value too. */
	memory_check_size(emitter, path->type);

	/* A discarded invocation writes no storage buffer: all of the value's parts are skipped together. */
	guard = 0U;
	if (form == WGSL_FORM_STORAGE)
		guard = wgsl_emit_guard(emitter);

	/* Each scalar or vector of it, taken out and written. */
	memory_write(emitter, path, value);
	wgsl_emit_guard_end(emitter, guard);
}

/* Refuses a load or a store of a buffer of more scalars than the bound. */
static void
memory_check_size(
	struct wgsl_emitter *emitter,
	uint32_t type)
{
	uint64_t width;

	/* The bound keeps the words one statement writes within a module. */
	width = wgsl_emit_width(emitter, type);
	if (width > WGSL_EMIT_SCALARS)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LARGE);
}

/* Loads one value of the type given, the path's own piece. */
static uint32_t
memory_leaf_load(
	struct wgsl_emitter *emitter,
	const struct wgsl_path *path,
	uint32_t type_id)
{
	uint32_t pointer;
	uint32_t id;

	/* The pointer, then the load. */
	pointer = wgsl_emit_pointer_to(emitter, path, type_id);
	id = wgsl_emit_op(emitter, SPV_OP_LOAD, type_id, &pointer, 1U);

	/* Succeeded: the value. */
	return id;
}

/* Stores one value of the type given where the path ends. */
static void
memory_leaf_store(
	struct wgsl_emitter *emitter,
	const struct wgsl_path *path,
	uint32_t type_id,
	uint32_t value)
{
	uint32_t operands[2];

	/* The pointer, then the store. */
	operands[0] = wgsl_emit_pointer_to(emitter, path, type_id);
	operands[1] = value;
	wgsl_emit_void(emitter, SPV_OP_STORE, operands, 2U);
}

/* Reads a buffer's value a scalar or a vector at a time and puts it together. */
static uint32_t
memory_read(
	struct wgsl_emitter *emitter,
	const struct wgsl_path *path)
{
	const struct wgsl_type *found;
	const struct wgsl_member *member;
	struct wgsl_path inner;
	struct wgsl_step step;
	uint32_t *parts;
	uint32_t type_id;
	uint32_t column_id;
	uint32_t count;
	uint32_t index;
	uint32_t piece;
	uint32_t id;
	int kept;

	/* One step for each part, since a value may have very many. */
	wgsl_emit_count(emitter);
	found = wgsl_type_at(&emitter->checked->types, path->type);
	memset(&step, 0, sizeof(step));
	switch (found->kind) {
	case WGSL_TYPE_BOOL:
	case WGSL_TYPE_I32:
	case WGSL_TYPE_U32:
	case WGSL_TYPE_F32:
	case WGSL_TYPE_VECTOR:
		kept = memory_kept_bool(emitter, path);
		if (kept != 0) {
			id = memory_bool_load(emitter, path);
		} else {
			type_id = wgsl_emit_type(emitter, path->type, WGSL_FORM_VALUE);
			id = memory_leaf_load(emitter, path, type_id);
		}
		wgsl_emit_leave(emitter);
		return id;
	case WGSL_TYPE_MATRIX:
		count = found->count;
		break;
	case WGSL_TYPE_ARRAY:
		/* The check refuses a whole run-time array and an atomic. */
		if (found->detail != WGSL_COUNT_FIXED)
			wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);
		count = found->count;
		break;
	case WGSL_TYPE_STRUCT:
		count = found->member_count;
		break;
	default:
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);
	}

	/* The columns of a matrix, the elements of an array or the members of a structure, in order. */
	parts = glsl_alloc(&emitter->arena, ((size_t)count + 1U) * sizeof(*parts));
	for (index = 0U; index < count; index++) {
		inner = *path;
		step.constant = index;
		if (found->kind == WGSL_TYPE_MATRIX) {
			column_id = wgsl_emit_vector_type(emitter, found->element, found->detail);
			wgsl_path_step(emitter, &inner, step, path->type);
			parts[index] = memory_leaf_load(emitter, &inner, column_id);
			continue;
		}
		piece = found->element;
		if (found->kind == WGSL_TYPE_STRUCT) {
			member = wgsl_member_at(&emitter->checked->types, path->type, index);
			piece = member->type;
		}
		wgsl_path_step(emitter, &inner, step, piece);
		parts[index] = memory_read(emitter, &inner);
	}

	/* The whole of them. */
	type_id = wgsl_emit_type(emitter, path->type, WGSL_FORM_VALUE);
	id = wgsl_emit_op(emitter, SPV_OP_COMPOSITE_CONSTRUCT, type_id, parts, count);
	wgsl_emit_leave(emitter);

	/* Succeeded: the value. */
	return id;
}

/* Takes a buffer's value apart and writes it a scalar or a vector at a time. */
static void
memory_write(
	struct wgsl_emitter *emitter,
	const struct wgsl_path *path,
	uint32_t value)
{
	const struct wgsl_type *found;
	const struct wgsl_member *member;
	struct wgsl_path inner;
	struct wgsl_step step;
	uint32_t type_id;
	uint32_t column_id;
	uint32_t count;
	uint32_t index;
	uint32_t piece;
	uint32_t part;
	int kept;

	/* One step for each part, since a value may have very many. */
	wgsl_emit_count(emitter);
	found = wgsl_type_at(&emitter->checked->types, path->type);
	memset(&step, 0, sizeof(step));
	switch (found->kind) {
	case WGSL_TYPE_BOOL:
	case WGSL_TYPE_I32:
	case WGSL_TYPE_U32:
	case WGSL_TYPE_F32:
	case WGSL_TYPE_VECTOR:
		kept = memory_kept_bool(emitter, path);
		if (kept != 0) {
			memory_bool_store(emitter, path, value);
		} else {
			type_id = wgsl_emit_type(emitter, path->type, WGSL_FORM_VALUE);
			memory_leaf_store(emitter, path, type_id, value);
		}
		wgsl_emit_leave(emitter);
		return;
	case WGSL_TYPE_MATRIX:
		count = found->count;
		break;
	case WGSL_TYPE_ARRAY:
		/* The check refuses a whole run-time array and an atomic. */
		if (found->detail != WGSL_COUNT_FIXED)
			wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);
		count = found->count;
		break;
	case WGSL_TYPE_STRUCT:
		count = found->member_count;
		break;
	default:
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);
	}

	/* The columns of a matrix, the elements of an array or the members of a structure, in order. */
	for (index = 0U; index < count; index++) {
		inner = *path;
		step.constant = index;
		if (found->kind == WGSL_TYPE_MATRIX) {
			column_id = wgsl_emit_vector_type(emitter, found->element, found->detail);
			part = memory_part(emitter, column_id, value, index);
			wgsl_path_step(emitter, &inner, step, path->type);
			memory_leaf_store(emitter, &inner, column_id, part);
			continue;
		}
		piece = found->element;
		if (found->kind == WGSL_TYPE_STRUCT) {
			member = wgsl_member_at(&emitter->checked->types, path->type, index);
			piece = member->type;
		}
		type_id = wgsl_emit_type(emitter, piece, WGSL_FORM_VALUE);
		part = memory_part(emitter, type_id, value, index);
		wgsl_path_step(emitter, &inner, step, piece);
		memory_write(emitter, &inner, part);
	}
	wgsl_emit_leave(emitter);
}

/* Whether the scalar or vector a path ends at is a bool that the memory keeps as a u32. */
static int
memory_kept_bool(
	struct wgsl_emitter *emitter,
	const struct wgsl_path *path)
{
	enum wgsl_form form;
	uint32_t storage;
	uint32_t component;

	/* Only the workgroup's memory holds a bool, a buffer never does. */
	form = wgsl_emit_form(emitter, path->variable, &storage);
	if (form != WGSL_FORM_WORKGROUP)
		return 0;
	component = wgsl_emit_component_type(emitter, path->type);
	if (component != WGSL_TYPE_BOOL)
		return 0;

	/* Succeeded: it is kept as a u32. */
	return 1;
}

/* Reads a bool or a vector of them that the memory keeps as u32s: true where the word is not 0. */
static uint32_t
memory_bool_load(
	struct wgsl_emitter *emitter,
	const struct wgsl_path *path)
{
	uint32_t operands[2];
	uint32_t stored_id;
	uint32_t type_id;
	uint32_t count;
	uint32_t word;
	uint32_t id;

	/* The words as the memory holds them. */
	stored_id = wgsl_emit_type(emitter, path->type, WGSL_FORM_WORKGROUP);
	word = memory_leaf_load(emitter, path, stored_id);

	/* Compared with 0, a vector component by component. */
	count = wgsl_emit_component_count(emitter, path->type);
	operands[0] = word;
	operands[1] = wgsl_emit_filled(emitter, WGSL_TYPE_U32, count, 0U);
	type_id = wgsl_emit_type(emitter, path->type, WGSL_FORM_VALUE);
	id = wgsl_emit_op(emitter, SPV_OP_I_NOT_EQUAL, type_id, operands, 2U);

	/* Succeeded: the bool. */
	return id;
}

/* Writes a bool or a vector of them into memory that keeps them as u32s: 1 for true and 0 for false. */
static void
memory_bool_store(
	struct wgsl_emitter *emitter,
	const struct wgsl_path *path,
	uint32_t value)
{
	uint32_t operands[3];
	uint32_t stored_id;
	uint32_t count;
	uint32_t word;

	/* The word of each component, chosen by the bool. */
	stored_id = wgsl_emit_type(emitter, path->type, WGSL_FORM_WORKGROUP);
	count = wgsl_emit_component_count(emitter, path->type);
	operands[0] = value;
	operands[1] = wgsl_emit_filled(emitter, WGSL_TYPE_U32, count, 1U);
	operands[2] = wgsl_emit_filled(emitter, WGSL_TYPE_U32, count, 0U);
	word = wgsl_emit_op(emitter, SPV_OP_SELECT, stored_id, operands, 3U);
	memory_leaf_store(emitter, path, stored_id, word);
}

/*
 * The step of a path that picks a column of an opened matrix by an index that
 * is no constant, and in *columns how many columns it has; or the path's count
 * when there is none.
 */
static uint32_t
memory_dynamic_column(
	struct wgsl_emitter *emitter,
	const struct wgsl_path *path,
	uint32_t *columns)
{
	const struct wgsl_type *found;
	const struct wgsl_member *member;
	uint32_t type;
	uint32_t index;
	uint32_t opened;

	/* The types from the variable's store, down to a matrix: only a component can follow its column. */
	found = wgsl_type_at(&emitter->checked->types, emitter->checked->node_types[path->variable]);
	type = found->element;
	for (index = 0U; index < path->count; index++) {
		found = wgsl_type_at(&emitter->checked->types, type);
		switch (found->kind) {
		case WGSL_TYPE_STRUCT:
			member = wgsl_member_at(&emitter->checked->types, type, path->steps[index].constant);
			type = member->type;
			break;
		case WGSL_TYPE_ARRAY:
			type = found->element;
			break;
		case WGSL_TYPE_MATRIX:
			opened = wgsl_emit_opened_columns(emitter, type);
			if (opened == 0U || path->steps[index].id == 0U)
				return path->count;
			*columns = opened;
			return index;
		default:
			return path->count;
		}
	}

	/* None of the steps picks such a column. */
	return path->count;
}

/*
 * The column, or the component of the column, that a path picks by an index
 * that is no constant: the piece of each column, and the one of the index
 * chosen.  The index is held below the count already.
 */
static uint32_t
memory_select(
	struct wgsl_emitter *emitter,
	const struct wgsl_path *path,
	uint32_t at,
	uint32_t columns)
{
	struct wgsl_path inner;
	uint32_t operands[3];
	uint32_t choices[4];
	uint32_t type_id;
	uint32_t bool_id;
	uint32_t vector_id;
	uint32_t components;
	uint32_t chosen;
	uint32_t column;
	uint32_t index;
	uint32_t value;
	uint32_t result;

	/* The piece of each column is a vec2 or one of its components. */
	type_id = wgsl_emit_type(emitter, path->type, WGSL_FORM_VALUE);
	bool_id = wgsl_emit_type(emitter, WGSL_TYPE_BOOL, WGSL_FORM_VALUE);
	components = wgsl_emit_component_count(emitter, path->type);
	result = 0U;

	/* Each column's piece, kept where the index is that column. */
	for (column = 0U; column < columns; column++) {
		inner = *path;
		inner.steps[at].id = 0U;
		inner.steps[at].constant = column;
		value = memory_leaf_load(emitter, &inner, type_id);
		if (column == 0U) {
			result = value;
			continue;
		}

		/* Whether the index is this column; a vector is chosen by a vector of the same bool. */
		operands[0] = path->steps[at].id;
		operands[1] = wgsl_emit_uint(emitter, column);
		chosen = wgsl_emit_op(emitter, SPV_OP_I_EQUAL, bool_id, operands, 2U);
		if (components != 0U) {
			for (index = 0U; index < components; index++)
				choices[index] = chosen;
			vector_id = wgsl_emit_vector_type(emitter, WGSL_TYPE_BOOL, components);
			chosen = wgsl_emit_op(emitter, SPV_OP_COMPOSITE_CONSTRUCT, vector_id, choices, components);
		}
		operands[0] = chosen;
		operands[1] = value;
		operands[2] = result;
		result = wgsl_emit_op(emitter, SPV_OP_SELECT, type_id, operands, 3U);
	}

	/* Succeeded: the piece of the column the index says. */
	return result;
}

/* A part of a composite value, of the type given. */
static uint32_t
memory_part(
	struct wgsl_emitter *emitter,
	uint32_t type_id,
	uint32_t value,
	uint32_t index)
{
	uint32_t operands[2];
	uint32_t id;

	/* The column, element or member at this place. */
	operands[0] = value;
	operands[1] = index;
	id = wgsl_emit_op(emitter, SPV_OP_COMPOSITE_EXTRACT, type_id, operands, 2U);

	/* Succeeded: the part. */
	return id;
}
