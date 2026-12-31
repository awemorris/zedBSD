/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The ways into the memory of a translated shader.
 *
 * A reference or a pointer is not a value of the module being written: it is a
 * path, the variable it begins at and the steps into it, with every index
 * already worked out.  A load or a store (emit-memory.c) makes access chains
 * of paths, and what turns the steps of WGSL into the steps of SPIR-V is here.
 *
 * Every index that the check could not judge is clamped where its step is
 * made, so no read and no write, of this or a later kind, can leave the
 * variable it begins at.
 */

#include "wgsl/emit-internal.h"

#include "wgsl/builtin.h"
#include "wgsl/names.h"

#include <errno.h>
#include <string.h>

/* GLSL.std.450's instructions for the smaller and the larger of two unsigned integers. */
#define PATH_UMIN	38U
#define PATH_UMAX	41U

/* The letters of the two sets of a vector's components, four of each. */
#define PATH_LETTERS	"xyzwrgba"

/* The components of a set of letters. */
#define PATH_SET	4U

static void path_name(struct wgsl_emitter *emitter, uint32_t node, struct wgsl_path *path);
static void path_index(struct wgsl_emitter *emitter, uint32_t node, struct wgsl_path *path);
static void path_access(struct wgsl_emitter *emitter, uint32_t node, struct wgsl_path *path);
static uint32_t path_piece(struct wgsl_emitter *emitter, uint32_t node);
static uint32_t path_member(struct wgsl_emitter *emitter, uint32_t node, uint32_t type);
static uint32_t path_chain(struct wgsl_emitter *emitter, const struct wgsl_path *path, uint32_t type, enum wgsl_form form, uint32_t *operands, uint32_t count);

/*
 * Makes the path of a reference or a pointer expression, evaluating the
 * indexes in it from the left.  The caller gives the path's storage.
 */
void
wgsl_emit_path(
	struct wgsl_emitter *emitter,
	uint32_t node,
	struct wgsl_path *path)
{
	const struct wgsl_node *expression;

	/* One step of work and one level of depth. */
	wgsl_emit_count(emitter);

	/* Each kind of expression of memory adds its part to the path of what it is of. */
	expression = &emitter->tree->nodes[node];
	switch (expression->kind) {
	case WGSL_NODE_NAME:
		path_name(emitter, node, path);
		break;
	case WGSL_NODE_UNARY:
		/* "&" and "*" go between a reference and a pointer to the same piece. */
		if (expression->detail != WGSL_TOKEN_STAR && expression->detail != WGSL_TOKEN_AND)
			wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);
		wgsl_emit_path(emitter, expression->a, path);
		break;
	case WGSL_NODE_INDEX:
		path_index(emitter, node, path);
		break;
	case WGSL_NODE_ACCESS:
		path_access(emitter, node, path);
		break;
	default:
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);
	}
	wgsl_emit_leave(emitter);
}

/*
 * Makes the pointer to the piece of memory a path ends at, an access chain
 * from its variable, the piece being of the path's type.
 */
uint32_t
wgsl_emit_pointer(
	struct wgsl_emitter *emitter,
	const struct wgsl_path *path)
{
	enum wgsl_form form;
	uint32_t storage;
	uint32_t type_id;
	uint32_t id;

	/* The pointer's type is that of the piece in the variable's layout. */
	form = wgsl_emit_form(emitter, path->variable, &storage);
	type_id = wgsl_emit_type(emitter, path->type, form);
	id = wgsl_emit_pointer_to(emitter, path, type_id);

	/* Succeeded: the pointer. */
	return id;
}

/*
 * Makes the pointer to the piece of memory a path ends at, the SPIR-V type of
 * the piece given (a column of a matrix may have no type in the check's
 * table).  This is the one place that turns the steps of WGSL into the steps
 * of SPIR-V.
 */
uint32_t
wgsl_emit_pointer_to(
	struct wgsl_emitter *emitter,
	const struct wgsl_path *path,
	uint32_t type_id)
{
	uint32_t operands[2U + WGSL_PATH_STEPS];
	const struct wgsl_type *found;
	const struct wgsl_type *store;
	enum wgsl_form form;
	uint32_t storage;
	uint32_t variable;
	uint32_t pointer;
	uint32_t opened;
	uint32_t count;
	uint32_t id;
	int wrapped;

	/* A buffer whose store is no structure is wrapped in a structure of one member, but for an opened matrix. */
	form = wgsl_emit_form(emitter, path->variable, &storage);
	variable = emitter->variables[path->variable];
	found = wgsl_type_at(&emitter->checked->types, emitter->checked->node_types[path->variable]);
	store = wgsl_type_at(&emitter->checked->types, found->element);
	opened = wgsl_emit_opened_columns(emitter, found->element);
	wrapped = 0;
	if (storage == SPV_STORAGE_UNIFORM && store->kind != WGSL_TYPE_STRUCT)
		wrapped = 1;
	if (form == WGSL_FORM_UNIFORM && opened != 0U)
		wrapped = 0;

	/* The whole of a variable that is not wrapped is the variable. */
	if (path->count == 0U && wrapped == 0)
		return variable;

	/* The variable, the wrapper's member, then each step's index. */
	operands[0] = variable;
	count = 1U;
	if (wrapped != 0) {
		operands[count] = wgsl_emit_uint(emitter, 0U);
		count++;
	}
	count = path_chain(emitter, path, found->element, form, operands, count);

	/* The access chain. */
	pointer = wgsl_emit_pointer_type(emitter, storage, type_id);
	id = wgsl_emit_op(emitter, SPV_OP_ACCESS_CHAIN, pointer, operands, count);

	/* Succeeded: the pointer. */
	return id;
}

/*
 * Gives the form and the SPIR-V storage class of the memory of a variable.
 */
enum wgsl_form
wgsl_emit_form(
	const struct wgsl_emitter *emitter,
	uint32_t variable,
	uint32_t *storage)
{
	const struct wgsl_type *found;

	/* The address space of the variable's reference says where it is. */
	found = wgsl_type_at(&emitter->checked->types, emitter->checked->node_types[variable]);
	switch (found->count) {
	case WGSL_SPACE_UNIFORM:
		*storage = SPV_STORAGE_UNIFORM;
		return WGSL_FORM_UNIFORM;
	case WGSL_SPACE_STORAGE:
		*storage = SPV_STORAGE_UNIFORM;
		return WGSL_FORM_STORAGE;
	case WGSL_SPACE_WORKGROUP:
		*storage = SPV_STORAGE_WORKGROUP;
		return WGSL_FORM_WORKGROUP;
	default:
		break;
	}

	/* The function's and the private variables live in the function. */
	*storage = SPV_STORAGE_FUNCTION;
	return WGSL_FORM_VALUE;
}

/*
 * Adds a step into a value of a type to a path.
 */
void
wgsl_path_step(
	struct wgsl_emitter *emitter,
	struct wgsl_path *path,
	struct wgsl_step step,
	uint32_t type)
{
	/* The check bounds the nesting of types, so a path never fills. */
	if (path->count >= WGSL_PATH_STEPS)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LARGE);

	/* The step, and what the path now ends at. */
	path->steps[path->count] = step;
	path->count++;
	path->type = type;
}

/*
 * Gives the count of the run-time array a path ends at, read from the buffer:
 * the array is the whole store of the variable or the last member of its
 * structure.
 */
uint32_t
wgsl_emit_path_length(
	struct wgsl_emitter *emitter,
	const struct wgsl_path *path)
{
	uint32_t operands[2];
	uint32_t u32_id;
	uint32_t id;

	/* Deeper than a member of the block there is no run-time array. */
	if (path->count > 1U || (path->count == 1U && path->steps[0].id != 0U))
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);

	/* The block's member: the structure's, or the wrapper's only one. */
	operands[0] = emitter->variables[path->variable];
	operands[1] = 0U;
	if (path->count == 1U)
		operands[1] = path->steps[0].constant;
	u32_id = wgsl_emit_type(emitter, WGSL_TYPE_U32, WGSL_FORM_VALUE);
	id = wgsl_emit_op(emitter, SPV_OP_ARRAY_LENGTH, u32_id, operands, 2U);

	/* Succeeded: the length. */
	return id;
}

/*
 * Makes the step of an index expression: a constant within a fixed length is
 * that constant, and any other index is taken as unsigned and held below the
 * length.  The length is the id of a run-time length, or else the count
 * given (length_id 0).
 */
struct wgsl_step
wgsl_emit_index(
	struct wgsl_emitter *emitter,
	uint32_t node,
	uint32_t length_id,
	uint32_t length)
{
	struct wgsl_step step;
	union wgsl_slot slot;
	uint32_t operands[2];
	uint32_t type;
	uint32_t u32_id;
	uint32_t id;
	uint32_t last;
	uint32_t one;
	uint32_t least;
	uint32_t number;

	/* The check refused a constant index out of a fixed length, so one within it needs no guard. */
	memset(&step, 0, sizeof(step));
	number = emitter->checked->node_constants[node];
	if (length_id == 0U && number != 0U && emitter->checked->node_stages[node] == WGSL_STAGE_CONST) {
		slot = wgsl_value_slot(&emitter->checked->values, number, 0U);
		if (slot.integer >= 0 && slot.integer < (int64_t)length) {
			step.constant = (uint32_t)slot.integer;
			return step;
		}
	}

	/* The index's value and its type, an i32 or a u32. */
	id = wgsl_emit_value(emitter, node);
	type = emitter->checked->node_uses[node];
	if (type == 0U)
		type = emitter->checked->node_types[node];

	/* A negative i32 taken as unsigned is above every length, so it is held at the last element. */
	u32_id = wgsl_emit_type(emitter, WGSL_TYPE_U32, WGSL_FORM_VALUE);
	if (type == WGSL_TYPE_I32)
		id = wgsl_emit_op(emitter, SPV_OP_BITCAST, u32_id, &id, 1U);

	/* The last index; a run-time array of no element still holds the index at 0 (a binding has at least one). */
	if (length_id == 0U) {
		last = wgsl_emit_uint(emitter, length - 1U);
	} else {
		one = wgsl_emit_uint(emitter, 1U);
		operands[0] = length_id;
		operands[1] = one;
		least = wgsl_emit_ext(emitter, PATH_UMAX, u32_id, operands, 2U);
		operands[0] = least;
		operands[1] = one;
		last = wgsl_emit_op(emitter, SPV_OP_I_SUB, u32_id, operands, 2U);
	}

	/* The smaller of the two is the index the step takes. */
	operands[0] = id;
	operands[1] = last;
	step.id = wgsl_emit_ext(emitter, PATH_UMIN, u32_id, operands, 2U);

	/* Succeeded: the step. */
	return step;
}

/* The path a name of a variable or of a pointer begins at. */
static void
path_name(
	struct wgsl_emitter *emitter,
	uint32_t node,
	struct wgsl_path *path)
{
	uint32_t target;
	uint32_t kind;

	/* A predeclared name is no memory. */
	target = emitter->checked->names.targets[node];
	if ((target & WGSL_TARGET_PREDECLARED) != 0U)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);

	/* A variable is the start of a path; a name of a pointer is the path it was given. */
	kind = emitter->tree->nodes[target].kind;
	if (kind == WGSL_NODE_VAR) {
		if (emitter->variables[target] == 0U)
			wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);
		path->variable = target;
		path->type = path_piece(emitter, node);
		path->count = 0U;
		return;
	}
	if (kind != WGSL_NODE_LET && kind != WGSL_NODE_PARAMETER)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);
	if (emitter->paths[target] == NULL)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);
	*path = *emitter->paths[target];
}

/* A step into an element of an array, a column of a matrix or a component of a vector. */
static void
path_index(
	struct wgsl_emitter *emitter,
	uint32_t node,
	struct wgsl_path *path)
{
	const struct wgsl_node *expression;
	const struct wgsl_type *found;
	struct wgsl_step step;
	uint32_t length_id;
	uint32_t length;
	uint32_t piece;

	/* What is indexed, with the indexes in it evaluated first. */
	expression = &emitter->tree->nodes[node];
	wgsl_emit_path(emitter, expression->a, path);

	/* Its count: known with the shader, or read from the buffer for a run-time array. */
	found = wgsl_type_at(&emitter->checked->types, path->type);
	length_id = 0U;
	length = found->count;
	if (found->kind == WGSL_TYPE_ARRAY && found->detail == WGSL_COUNT_RUNTIME)
		length_id = wgsl_emit_path_length(emitter, path);
	else if (found->kind == WGSL_TYPE_ARRAY)
		length = wgsl_emit_array_length(emitter, path->type);
	else if (found->kind != WGSL_TYPE_ARRAY && found->kind != WGSL_TYPE_VECTOR && found->kind != WGSL_TYPE_MATRIX)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);

	/* The index, guarded, and the step into the element. */
	step = wgsl_emit_index(emitter, expression->b, length_id, length);
	piece = path_piece(emitter, node);
	wgsl_path_step(emitter, path, step, piece);
}

/* A step into a member of a structure or one component of a vector. */
static void
path_access(
	struct wgsl_emitter *emitter,
	uint32_t node,
	struct wgsl_path *path)
{
	const struct wgsl_node *expression;
	const struct wgsl_type *found;
	const char *text;
	const char *at;
	struct wgsl_step step;
	size_t length;
	uint32_t piece;

	/* What the part is of. */
	expression = &emitter->tree->nodes[node];
	wgsl_emit_path(emitter, expression->a, path);

	/* A structure's member by its place, a vector's component by its letter. */
	memset(&step, 0, sizeof(step));
	found = wgsl_type_at(&emitter->checked->types, path->type);
	if (found->kind == WGSL_TYPE_STRUCT) {
		step.constant = path_member(emitter, node, path->type);
	} else if (found->kind == WGSL_TYPE_VECTOR) {
		text = wgsl_module_text(emitter->tree, expression->token, &length);
		if (length != 1U)
			wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);
		at = strchr(PATH_LETTERS, text[0]);
		if (at == NULL)
			wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);
		step.constant = (uint32_t)(at - PATH_LETTERS) % PATH_SET;
	} else {
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);
	}
	piece = path_piece(emitter, node);
	wgsl_path_step(emitter, path, step, piece);
}

/* The type of what an expression of memory is a reference or a pointer to. */
static uint32_t
path_piece(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	const struct wgsl_type *found;

	/* Only a reference or a pointer is memory. */
	found = wgsl_type_at(&emitter->checked->types, emitter->checked->node_types[node]);
	if (found->kind != WGSL_TYPE_REFERENCE && found->kind != WGSL_TYPE_POINTER)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);

	/* Succeeded: the piece. */
	return found->element;
}

/* The place of the structure member the name after '.' says. */
static uint32_t
path_member(
	struct wgsl_emitter *emitter,
	uint32_t node,
	uint32_t type)
{
	const struct wgsl_type *found;
	const struct wgsl_member *member;
	const char *text;
	size_t length;
	uint32_t name;
	uint32_t index;
	int known;

	/* A structure that a built-in function gives names its members by words. */
	found = wgsl_type_at(&emitter->checked->types, type);
	if (found->count >= WGSL_BUILTIN_RESULT_NAME) {
		text = wgsl_module_text(emitter->tree, emitter->tree->nodes[node].token, &length);
		known = wgsl_builtin_member(found->count, text, length, &index);
		if (known == 0)
			wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);
		return index;
	}

	/* A declared structure's members are known by the numbers of their names. */
	name = emitter->checked->names.symbols[emitter->tree->nodes[node].token];
	for (index = 0U; index < found->member_count; index++) {
		member = wgsl_member_at(&emitter->checked->types, type, index);
		if (member->name == name)
			return index;
	}

	/* The check found the member, so this cannot be. */
	wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);
}

/*
 * Adds the index of each step of a path to the operands of its access chain,
 * walking the types from the variable's store: in a uniform block a member's
 * number moves past the columns of the opened matrices before it, and the
 * column of such a matrix that is a member is one of its structure's members.
 */
static uint32_t
path_chain(
	struct wgsl_emitter *emitter,
	const struct wgsl_path *path,
	uint32_t type,
	enum wgsl_form form,
	uint32_t *operands,
	uint32_t count)
{
	const struct wgsl_type *found;
	const struct wgsl_member *member;
	const struct wgsl_step *step;
	uint32_t structure;
	uint32_t columns;
	uint32_t number;
	uint32_t index;
	uint32_t id;

	/* The type is 0 once a column of a matrix was taken: only a component can follow. */
	for (index = 0U; index < path->count; index++) {
		step = &path->steps[index];
		id = step->id;
		if (id == 0U)
			number = step->constant;
		else
			number = 0U;
		if (type != 0U) {
			found = wgsl_type_at(&emitter->checked->types, type);
			switch (found->kind) {
			case WGSL_TYPE_STRUCT:
				structure = type;
				member = wgsl_member_at(&emitter->checked->types, structure, step->constant);
				type = member->type;
				if (form != WGSL_FORM_UNIFORM)
					break;
				number = wgsl_uniform_member(emitter, structure, step->constant, &columns);
				if (columns == 1U || index + 1U >= path->count)
					break;

				/* The column of an opened matrix is the member after the matrix's first. */
				index++;
				if (path->steps[index].id != 0U)
					wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);
				number += path->steps[index].constant;
				type = 0U;
				break;
			case WGSL_TYPE_ARRAY:
				type = found->element;
				break;
			default:
				/* A column of a matrix of an opened element is a member, and only a known one can be. */
				if (form == WGSL_FORM_UNIFORM && found->kind == WGSL_TYPE_MATRIX && found->detail == 2U && id != 0U)
					wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);
				type = 0U;
				break;
			}
		}
		if (id == 0U)
			id = wgsl_emit_uint(emitter, number);
		operands[count] = id;
		count++;
	}

	/* Succeeded: how many operands there are. */
	return count;
}
