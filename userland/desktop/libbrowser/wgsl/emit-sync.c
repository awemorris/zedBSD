/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The atomics, the barriers and arrayLength of a translated shader, and the
 * zeroing of its workgroup memory.
 *
 * The atomics of WGSL are relaxed, so their memory semantics are none; those of
 * a storage buffer have the scope of the device and those of the workgroup's
 * memory that of the workgroup.  A fragment invocation that discarded does not
 * perform them and takes a zero as their result.  A barrier waits until all the
 * invocations of the workgroup reach it and orders the memory it names, a
 * storageBarrier as well.
 *
 * The workgroup's memory starts at zero: the invocations write it before the
 * shader's statements and wait for each other at a barrier.  The variables that
 * are no arrays are written by the first invocation, the arrays by all of them,
 * each writing the elements whose numbers are its own index, its index plus the
 * workgroup's size, and so on.
 */

#include "wgsl/emit-internal.h"

#include "wgsl/names.h"

#include <errno.h>
#include <string.h>

/* GLSL.std.450's instruction for the smaller of two unsigned integers. */
#define SYNC_UMIN		38U

/* An atomic's memory semantics: relaxed, which is none. */
#define SYNC_RELAXED		0U

/* The control of a loop that asks for nothing. */
#define SYNC_CONTROL_NONE	0U

/* The most values an atomic takes after its pointer: a compare and exchange's two. */
#define SYNC_VALUES		2U

static void sync_barrier(struct wgsl_emitter *emitter, uint32_t memory);
static uint32_t sync_array_length(struct wgsl_emitter *emitter, uint32_t node);
static uint32_t sync_uniform_load(struct wgsl_emitter *emitter, uint32_t node);
static uint32_t sync_atomic(struct wgsl_emitter *emitter, uint32_t node, uint32_t name);
static uint32_t sync_opcode(uint32_t name, uint32_t element);
static uint32_t sync_count(struct wgsl_emitter *emitter, uint32_t node);
static void sync_clear_whole(struct wgsl_emitter *emitter, uint32_t local);
static void sync_clear_arrays(struct wgsl_emitter *emitter, uint32_t local);
static void sync_clear_loop(struct wgsl_emitter *emitter, uint32_t local, uint32_t length);
static void sync_variable(struct wgsl_emitter *emitter, uint32_t node, struct wgsl_path *path);
static void sync_zero(struct wgsl_emitter *emitter, const struct wgsl_path *path);
static void sync_zero_piece(struct wgsl_emitter *emitter, const struct wgsl_path *path, uint32_t type_id, uint32_t zero);

/*
 * Writes a call of an atomic, a barrier, workgroupUniformLoad or arrayLength
 * and gives its value, or 0 for one that gives none.
 */
uint32_t
wgsl_emit_synchronize(
	struct wgsl_emitter *emitter,
	uint32_t node,
	uint32_t name)
{
	uint32_t id;

	/* A barrier has no value; the others are of a piece of memory. */
	switch (name) {
	case WGSL_NAME_WORKGROUP_BARRIER:
		sync_barrier(emitter, SPV_SEMANTICS_WORKGROUP_MEMORY);
		id = 0U;
		break;
	case WGSL_NAME_STORAGE_BARRIER:
		sync_barrier(emitter, SPV_SEMANTICS_UNIFORM_MEMORY);
		id = 0U;
		break;
	case WGSL_NAME_TEXTURE_BARRIER:
		sync_barrier(emitter, SPV_SEMANTICS_IMAGE_MEMORY);
		id = 0U;
		break;
	case WGSL_NAME_ARRAY_LENGTH:
		id = sync_array_length(emitter, node);
		break;
	case WGSL_NAME_WORKGROUP_UNIFORM_LOAD:
		id = sync_uniform_load(emitter, node);
		break;
	default:
		id = sync_atomic(emitter, node, name);
		break;
	}

	/* Succeeded: the value. */
	return id;
}

/*
 * Makes the workgroup's memory zero before the shader begins.
 */
void
wgsl_emit_clear(
	struct wgsl_emitter *emitter)
{
	uint32_t local;

	/* A shader of no shared memory has nothing to do. */
	if (emitter->workgroup_count == 0U)
		return;

	/* The variables that are no arrays, then the arrays, which the invocations divide among them. */
	local = wgsl_emit_local_index(emitter);
	sync_clear_whole(emitter, local);
	sync_clear_arrays(emitter, local);

	/* No invocation goes on before all the zeros are written. */
	sync_barrier(emitter, SPV_SEMANTICS_WORKGROUP_MEMORY);
}

/* Writes a barrier of the workgroup that orders the memory given. */
static void
sync_barrier(
	struct wgsl_emitter *emitter,
	uint32_t memory)
{
	uint32_t operands[3];

	/* The scope of the execution and of the memory, and what is ordered. */
	operands[0] = wgsl_emit_uint(emitter, SPV_SCOPE_WORKGROUP);
	operands[1] = wgsl_emit_uint(emitter, SPV_SCOPE_WORKGROUP);
	operands[2] = wgsl_emit_uint(emitter, SPV_SEMANTICS_ACQUIRE_RELEASE | memory);
	wgsl_emit_void(emitter, SPV_OP_CONTROL_BARRIER, operands, 3U);
}

/* The count of the elements of the run-time array a pointer points to. */
static uint32_t
sync_array_length(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	struct wgsl_path path;
	uint32_t id;

	/* The pointer's path, whose end is the array. */
	wgsl_emit_path(emitter, emitter->tree->nodes[node].b, &path);
	id = wgsl_emit_path_length(emitter, &path);

	/* Succeeded: the count. */
	return id;
}

/* The value of a piece of the workgroup's memory, read by all between two barriers. */
static uint32_t
sync_uniform_load(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	const struct wgsl_type *found;
	struct wgsl_path path;
	uint32_t operands[3];
	uint32_t type_id;
	uint32_t id;

	/* The pointer's path, then the first barrier. */
	wgsl_emit_path(emitter, emitter->tree->nodes[node].b, &path);
	sync_barrier(emitter, SPV_SEMANTICS_WORKGROUP_MEMORY);

	/* An atomic is read by an atomic load; any other piece is loaded as usual. */
	found = wgsl_type_at(&emitter->checked->types, path.type);
	if (found->kind == WGSL_TYPE_ATOMIC) {
		type_id = wgsl_emit_type(emitter, found->element, WGSL_FORM_VALUE);
		operands[0] = wgsl_emit_pointer(emitter, &path);
		operands[1] = wgsl_emit_uint(emitter, SPV_SCOPE_WORKGROUP);
		operands[2] = wgsl_emit_uint(emitter, SYNC_RELAXED);
		id = wgsl_emit_op(emitter, SPV_OP_ATOMIC_LOAD, type_id, operands, 3U);
	} else {
		id = wgsl_emit_load(emitter, &path);
	}
	sync_barrier(emitter, SPV_SEMANTICS_WORKGROUP_MEMORY);

	/* Succeeded: the value. */
	return id;
}

/*
 * Writes a call of an atomic function: the pointer's indexes are evaluated,
 * then the values from the left, then the instruction.
 */
static uint32_t
sync_atomic(
	struct wgsl_emitter *emitter,
	uint32_t node,
	uint32_t name)
{
	const struct wgsl_type *found;
	struct wgsl_path path;
	uint32_t values[SYNC_VALUES];
	uint32_t operands[6];
	uint32_t pair[2];
	uint32_t element;
	uint32_t result_type;
	uint32_t type_id;
	uint32_t bool_id;
	uint32_t storage;
	uint32_t scope;
	uint32_t argument;
	uint32_t held;
	uint32_t guard;
	uint32_t opcode;
	uint32_t count;
	uint32_t old;
	uint32_t id;

	/* The pointer's path, which ends at an atomic. */
	argument = emitter->tree->nodes[node].b;
	wgsl_emit_path(emitter, argument, &path);
	found = wgsl_type_at(&emitter->checked->types, path.type);
	if (found->kind != WGSL_TYPE_ATOMIC)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);
	element = found->element;
	type_id = wgsl_emit_type(emitter, element, WGSL_FORM_VALUE);

	/* The values, from the left. */
	count = 0U;
	for (argument = emitter->tree->nodes[argument].next; argument != 0U; argument = emitter->tree->nodes[argument].next) {
		if (count >= SYNC_VALUES)
			wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);
		values[count] = wgsl_emit_value(emitter, argument);
		count++;
	}

	/* The scope is that of the memory the atomic is in. */
	(void)wgsl_emit_form(emitter, path.variable, &storage);
	scope = SPV_SCOPE_DEVICE;
	if (storage == SPV_STORAGE_WORKGROUP)
		scope = SPV_SCOPE_WORKGROUP;

	/* The type of what the call gives; a store gives nothing. */
	result_type = 0U;
	if (name != WGSL_NAME_ATOMIC_STORE)
		result_type = wgsl_emit_type_of(emitter, node);

	/* Where the invocation may have discarded, the result is kept, and is zero when the atomic is skipped. */
	held = 0U;
	id = 0U;
	if (emitter->discarded != 0U && result_type != 0U) {
		held = wgsl_emit_local(emitter, wgsl_emit_type(emitter, result_type, WGSL_FORM_VALUE), 0U);
		operands[0] = held;
		operands[1] = wgsl_emit_zero(emitter, result_type);
		wgsl_emit_void(emitter, SPV_OP_STORE, operands, 2U);
	}

	/* The pointer, the scope and the semantics that every atomic instruction starts with. */
	operands[0] = wgsl_emit_pointer(emitter, &path);
	operands[1] = wgsl_emit_uint(emitter, scope);
	operands[2] = wgsl_emit_uint(emitter, SYNC_RELAXED);
	guard = wgsl_emit_guard(emitter);

	/* The instruction of the function. */
	if (name == WGSL_NAME_ATOMIC_STORE) {
		operands[3] = values[0];
		wgsl_emit_void(emitter, SPV_OP_ATOMIC_STORE, operands, 4U);
	} else if (name == WGSL_NAME_ATOMIC_LOAD) {
		id = wgsl_emit_op(emitter, SPV_OP_ATOMIC_LOAD, type_id, operands, 3U);
	} else if (name == WGSL_NAME_ATOMIC_COMPARE_EXCHANGE_WEAK) {
		/* The new value is stored where the old one equals the value compared with; both semantics are relaxed. */
		operands[3] = wgsl_emit_uint(emitter, SYNC_RELAXED);
		operands[4] = values[1];
		operands[5] = values[0];
		old = wgsl_emit_op(emitter, SPV_OP_ATOMIC_COMPARE_EXCHANGE, type_id, operands, 6U);

		/* The result says the old value and whether it was the one compared with. */
		bool_id = wgsl_emit_type(emitter, WGSL_TYPE_BOOL, WGSL_FORM_VALUE);
		pair[0] = old;
		pair[1] = values[0];
		pair[1] = wgsl_emit_op(emitter, SPV_OP_I_EQUAL, bool_id, pair, 2U);
		id = wgsl_emit_op(emitter, SPV_OP_COMPOSITE_CONSTRUCT, wgsl_emit_type(emitter, result_type, WGSL_FORM_VALUE), pair, 2U);
	} else {
		operands[3] = values[0];
		opcode = sync_opcode(name, element);
		id = wgsl_emit_op(emitter, opcode, type_id, operands, 4U);
	}

	/* The kept result is read where the skipped and the performed paths meet. */
	if (held != 0U) {
		operands[0] = held;
		operands[1] = id;
		wgsl_emit_void(emitter, SPV_OP_STORE, operands, 2U);
	}
	wgsl_emit_guard_end(emitter, guard);
	if (held != 0U)
		id = wgsl_emit_op(emitter, SPV_OP_LOAD, wgsl_emit_type(emitter, result_type, WGSL_FORM_VALUE), &held, 1U);

	/* Succeeded: the value. */
	return id;
}

/* The instruction of an atomic function that combines a value with the memory, on an element of a kind. */
static uint32_t
sync_opcode(
	uint32_t name,
	uint32_t element)
{
	/* The larger and the smaller of signed and of unsigned integers differ. */
	switch (name) {
	case WGSL_NAME_ATOMIC_ADD:
		return SPV_OP_ATOMIC_I_ADD;
	case WGSL_NAME_ATOMIC_SUB:
		return SPV_OP_ATOMIC_I_SUB;
	case WGSL_NAME_ATOMIC_MAX:
		if (element == WGSL_TYPE_I32)
			return SPV_OP_ATOMIC_S_MAX;
		return SPV_OP_ATOMIC_U_MAX;
	case WGSL_NAME_ATOMIC_MIN:
		if (element == WGSL_TYPE_I32)
			return SPV_OP_ATOMIC_S_MIN;
		return SPV_OP_ATOMIC_U_MIN;
	case WGSL_NAME_ATOMIC_AND:
		return SPV_OP_ATOMIC_AND;
	case WGSL_NAME_ATOMIC_OR:
		return SPV_OP_ATOMIC_OR;
	case WGSL_NAME_ATOMIC_XOR:
		return SPV_OP_ATOMIC_XOR;
	default:
		break;
	}

	/* Succeeded: what is left is the exchange. */
	return SPV_OP_ATOMIC_EXCHANGE;
}

/* The count of the elements of a workgroup variable that is an array, or 0 for one that is none. */
static uint32_t
sync_count(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	const struct wgsl_type *found;
	uint32_t store;
	uint32_t length;

	/* The variable's store type; its count is fixed or given by the overrides. */
	found = wgsl_type_at(&emitter->checked->types, emitter->checked->node_types[node]);
	store = found->element;
	found = wgsl_type_at(&emitter->checked->types, store);
	if (found->kind != WGSL_TYPE_ARRAY)
		return 0U;
	length = wgsl_emit_array_length(emitter, store);

	/* Succeeded: the count. */
	return length;
}

/* Writes the zeros of the variables that are no arrays, by the first invocation. */
static void
sync_clear_whole(
	struct wgsl_emitter *emitter,
	uint32_t local)
{
	struct wgsl_path path;
	uint32_t operands[2];
	uint32_t bool_id;
	uint32_t first;
	uint32_t write;
	uint32_t merge;
	uint32_t index;
	uint32_t wanted;

	/* Without such a variable there is nothing to choose. */
	wanted = 0U;
	for (index = 0U; index < emitter->workgroup_count; index++) {
		if (sync_count(emitter, emitter->workgroup[index]) == 0U)
			wanted = 1U;
	}
	if (wanted == 0U)
		return;

	/* The first invocation is the one of index 0. */
	bool_id = wgsl_emit_type(emitter, WGSL_TYPE_BOOL, WGSL_FORM_VALUE);
	operands[0] = local;
	operands[1] = wgsl_emit_uint(emitter, 0U);
	first = wgsl_emit_op(emitter, SPV_OP_I_EQUAL, bool_id, operands, 2U);
	write = glsl_module_id(&emitter->module);
	merge = glsl_module_id(&emitter->module);
	wgsl_emit_merge(emitter, merge);
	wgsl_emit_fork(emitter, first, write, merge);
	wgsl_emit_block(emitter, write);

	/* Each variable whole. */
	for (index = 0U; index < emitter->workgroup_count; index++) {
		if (sync_count(emitter, emitter->workgroup[index]) != 0U)
			continue;
		sync_variable(emitter, emitter->workgroup[index], &path);
		sync_zero(emitter, &path);
	}
	wgsl_emit_branch(emitter, merge);
	wgsl_emit_block(emitter, merge);
}

/* Writes the zeros of the arrays, one loop for all those of one count. */
static void
sync_clear_arrays(
	struct wgsl_emitter *emitter,
	uint32_t local)
{
	uint32_t length;
	uint32_t index;
	uint32_t earlier;
	int done;

	/* Each count of elements the variables have, once. */
	for (index = 0U; index < emitter->workgroup_count; index++) {
		length = sync_count(emitter, emitter->workgroup[index]);
		if (length == 0U)
			continue;
		done = 0;
		for (earlier = 0U; earlier < index; earlier++) {
			if (sync_count(emitter, emitter->workgroup[earlier]) == length)
				done = 1;
		}
		if (done == 0)
			sync_clear_loop(emitter, local, length);
	}
}

/*
 * Writes the loop in which each invocation writes zeros to the elements of the
 * arrays of one count, starting at its index and stepping by the size of the
 * workgroup.
 */
static void
sync_clear_loop(
	struct wgsl_emitter *emitter,
	uint32_t local,
	uint32_t length)
{
	const struct wgsl_type *found;
	const struct wgsl_type *store;
	struct wgsl_path path;
	struct wgsl_step step;
	uint64_t invocations;
	uint32_t operands[3];
	uint32_t u32_id;
	uint32_t bool_id;
	uint32_t counter;
	uint32_t header;
	uint32_t look;
	uint32_t body;
	uint32_t again;
	uint32_t leave;
	uint32_t number;
	uint32_t inside;
	uint32_t held;
	uint32_t stride;
	uint32_t index;

	/* The invocations of the workgroup are apart by its size, which no step past the end needs. */
	invocations = (uint64_t)emitter->size[0] * emitter->size[1] * emitter->size[2];
	stride = length;
	if (invocations < length)
		stride = (uint32_t)invocations;

	/* The number of the element, which starts at the invocation's index. */
	u32_id = wgsl_emit_type(emitter, WGSL_TYPE_U32, WGSL_FORM_VALUE);
	bool_id = wgsl_emit_type(emitter, WGSL_TYPE_BOOL, WGSL_FORM_VALUE);
	counter = wgsl_emit_local(emitter, u32_id, 0U);
	operands[0] = counter;
	operands[1] = local;
	wgsl_emit_void(emitter, SPV_OP_STORE, operands, 2U);
	header = glsl_module_id(&emitter->module);
	look = glsl_module_id(&emitter->module);
	body = glsl_module_id(&emitter->module);
	again = glsl_module_id(&emitter->module);
	leave = glsl_module_id(&emitter->module);
	wgsl_emit_branch(emitter, header);

	/* The loop's header, and the look at whether an element is left. */
	wgsl_emit_block(emitter, header);
	operands[0] = leave;
	operands[1] = again;
	operands[2] = SYNC_CONTROL_NONE;
	wgsl_emit_void(emitter, SPV_OP_LOOP_MERGE, operands, 3U);
	wgsl_emit_branch(emitter, look);
	wgsl_emit_block(emitter, look);
	number = wgsl_emit_op(emitter, SPV_OP_LOAD, u32_id, &counter, 1U);
	operands[0] = number;
	operands[1] = wgsl_emit_uint(emitter, length);
	inside = wgsl_emit_op(emitter, SPV_OP_U_LESS_THAN, bool_id, operands, 2U);
	wgsl_emit_fork(emitter, inside, body, leave);

	/* The element of each array of the count, its index held below the count as every index is. */
	wgsl_emit_block(emitter, body);
	operands[0] = number;
	operands[1] = wgsl_emit_uint(emitter, length - 1U);
	held = wgsl_emit_ext(emitter, SYNC_UMIN, u32_id, operands, 2U);
	for (index = 0U; index < emitter->workgroup_count; index++) {
		if (sync_count(emitter, emitter->workgroup[index]) != length)
			continue;
		sync_variable(emitter, emitter->workgroup[index], &path);
		found = wgsl_type_at(&emitter->checked->types, emitter->checked->node_types[emitter->workgroup[index]]);
		store = wgsl_type_at(&emitter->checked->types, found->element);
		memset(&step, 0, sizeof(step));
		step.id = held;
		wgsl_path_step(emitter, &path, step, store->element);
		sync_zero(emitter, &path);
	}
	wgsl_emit_branch(emitter, again);

	/* The next element of the invocation. */
	wgsl_emit_block(emitter, again);
	number = wgsl_emit_op(emitter, SPV_OP_LOAD, u32_id, &counter, 1U);
	operands[0] = number;
	operands[1] = wgsl_emit_uint(emitter, stride);
	number = wgsl_emit_op(emitter, SPV_OP_I_ADD, u32_id, operands, 2U);
	operands[0] = counter;
	operands[1] = number;
	wgsl_emit_void(emitter, SPV_OP_STORE, operands, 2U);
	wgsl_emit_branch(emitter, header);
	wgsl_emit_block(emitter, leave);
}

/* The path of the whole of a workgroup variable. */
static void
sync_variable(
	struct wgsl_emitter *emitter,
	uint32_t node,
	struct wgsl_path *path)
{
	const struct wgsl_type *found;

	/* The variable, no step, and its store type. */
	found = wgsl_type_at(&emitter->checked->types, emitter->checked->node_types[node]);
	memset(path, 0, sizeof(*path));
	path->variable = node;
	path->type = found->element;
}

/*
 * Writes zeros to every scalar of the piece a path ends at, a scalar or a
 * vector at a time.
 */
static void
sync_zero(
	struct wgsl_emitter *emitter,
	const struct wgsl_path *path)
{
	const struct wgsl_type *found;
	const struct wgsl_member *member;
	struct wgsl_path inner;
	struct wgsl_step step;
	uint32_t operands[2];
	uint32_t type_id;
	uint32_t zero;
	uint32_t count;
	uint32_t index;

	/* One step for each part, since a piece may have very many. */
	wgsl_emit_count(emitter);
	found = wgsl_type_at(&emitter->checked->types, path->type);
	memset(&step, 0, sizeof(step));
	switch (found->kind) {
	case WGSL_TYPE_BOOL:
	case WGSL_TYPE_I32:
	case WGSL_TYPE_U32:
	case WGSL_TYPE_F32:
	case WGSL_TYPE_ATOMIC:
		/* A bool is kept as a u32 and an atomic as its integer: all bits are zero. */
		type_id = wgsl_emit_type(emitter, path->type, WGSL_FORM_WORKGROUP);
		zero = glsl_module_constant(&emitter->module, type_id, 0U);
		sync_zero_piece(emitter, path, type_id, zero);
		break;
	case WGSL_TYPE_VECTOR:
		type_id = wgsl_emit_type(emitter, path->type, WGSL_FORM_WORKGROUP);
		operands[0] = type_id;
		operands[1] = 0U;
		zero = glsl_module_declare(&emitter->module, SPV_OP_CONSTANT_NULL, operands, 2U, 0);
		sync_zero_piece(emitter, path, type_id, zero);
		break;
	case WGSL_TYPE_MATRIX:
		/* A column at a time, a column having no type of its own in the check's table. */
		type_id = wgsl_emit_vector_type(emitter, found->element, found->detail);
		operands[0] = type_id;
		operands[1] = 0U;
		zero = glsl_module_declare(&emitter->module, SPV_OP_CONSTANT_NULL, operands, 2U, 0);
		for (index = 0U; index < found->count; index++) {
			inner = *path;
			step.constant = index;
			wgsl_path_step(emitter, &inner, step, path->type);
			sync_zero_piece(emitter, &inner, type_id, zero);
		}
		break;
	case WGSL_TYPE_ARRAY:
		count = wgsl_emit_array_length(emitter, path->type);
		for (index = 0U; index < count; index++) {
			inner = *path;
			step.constant = index;
			wgsl_path_step(emitter, &inner, step, found->element);
			sync_zero(emitter, &inner);
		}
		break;
	case WGSL_TYPE_STRUCT:
		for (index = 0U; index < found->member_count; index++) {
			member = wgsl_member_at(&emitter->checked->types, path->type, index);
			inner = *path;
			step.constant = index;
			wgsl_path_step(emitter, &inner, step, member->type);
			sync_zero(emitter, &inner);
		}
		break;
	default:
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);
	}
	wgsl_emit_leave(emitter);
}

/* Writes a zero of a type to the piece a path ends at. */
static void
sync_zero_piece(
	struct wgsl_emitter *emitter,
	const struct wgsl_path *path,
	uint32_t type_id,
	uint32_t zero)
{
	uint32_t operands[2];

	/* The pointer, then the store. */
	operands[0] = wgsl_emit_pointer_to(emitter, path, type_id);
	operands[1] = zero;
	wgsl_emit_void(emitter, SPV_OP_STORE, operands, 2U);
}
