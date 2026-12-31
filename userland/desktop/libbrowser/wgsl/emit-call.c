/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The functions and the variables of a translated shader.
 *
 * Every call of a function of the module is written in its place: the
 * arguments are evaluated from the left, then given to the parameters, and the
 * body is written into main.  A pointer argument gives the parameter the path
 * to the same piece of memory, and a texture or a sampler argument the
 * variable it is, so neither needs a value at run time.
 *
 * A function whose only return is its last statement is written straight.  One
 * that returns early is written inside a loop that runs once: a return stores
 * the result and leaves the loop, so no OpReturn stands inside it.  A return
 * inside the function's own loops leaves them one by one (emit-flow.c).
 *
 * A variable of a function, and a private one, is one variable of main for
 * each declaration, however often its function is written.  The statement that
 * declares it writes its first value each time, for no function calls itself.
 */

#include "wgsl/emit-internal.h"

#include "wgsl/names.h"

#include <errno.h>
#include <string.h>

/* The control of a loop that asks for nothing. */
#define CALL_CONTROL_NONE	0U

/* What one argument of a call gives its parameter: one of the three, by the parameter's type. */
struct wgsl_argument {
	uint32_t value;			/* a value's id */
	uint32_t handle;		/* the VAR node of a texture or a sampler */
	struct wgsl_path path;		/* where a pointer points */
};

static void call_argument(struct wgsl_emitter *emitter, uint32_t node, uint32_t parameter, struct wgsl_argument *argument);
static void call_parameter(struct wgsl_emitter *emitter, uint32_t parameter, const struct wgsl_argument *argument);
static uint32_t call_handle(struct wgsl_emitter *emitter, uint32_t node);
static uint32_t call_kind(const struct wgsl_emitter *emitter, uint32_t parameter);
static int call_returns_early(const struct wgsl_emitter *emitter, uint32_t function);

/*
 * Writes a call of a function of the module in its place and gives the id of
 * its result, or 0 for a function that gives none.
 */
uint32_t
wgsl_emit_call(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	const struct wgsl_node *nodes;
	const struct wgsl_node *expression;
	struct wgsl_argument *arguments;
	uint32_t function;
	uint32_t argument;
	uint32_t parameter;
	uint32_t count;
	uint32_t index;
	uint32_t id;

	/* The function the callee names. */
	nodes = emitter->tree->nodes;
	expression = &nodes[node];
	function = emitter->checked->names.targets[expression->a];
	if ((function & WGSL_TARGET_PREDECLARED) != 0U || nodes[function].kind != WGSL_NODE_FUNCTION)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);

	/* What the arguments of this call give, kept for the call node: no call is evaluated within itself. */
	arguments = emitter->arguments[node];
	if (arguments == NULL) {
		count = 0U;
		for (argument = expression->b; argument != 0U; argument = nodes[argument].next)
			count++;
		arguments = glsl_alloc(&emitter->arena, ((size_t)count + 1U) * sizeof(*arguments));
		emitter->arguments[node] = arguments;
	}

	/* Every argument from the left, before any parameter changes: a later one may call this function too. */
	parameter = nodes[function].a;
	index = 0U;
	for (argument = expression->b; argument != 0U; argument = nodes[argument].next) {
		call_argument(emitter, argument, parameter, &arguments[index]);
		parameter = nodes[parameter].next;
		index++;
	}

	/* Then the parameters, and the body in place. */
	index = 0U;
	for (parameter = nodes[function].a; parameter != 0U; parameter = nodes[parameter].next) {
		call_parameter(emitter, parameter, &arguments[index]);
		index++;
	}
	id = wgsl_emit_body(emitter, function);

	/* Succeeded: the result. */
	return id;
}

/*
 * Writes the body of a function in place, its parameters set already, and
 * gives the id of its result, or 0 for none.
 */
uint32_t
wgsl_emit_body(
	struct wgsl_emitter *emitter,
	uint32_t function)
{
	const struct wgsl_node *nodes;
	struct wgsl_frame frame;
	uint32_t operands[3];
	uint32_t block;
	uint32_t type;
	uint32_t type_id;
	uint32_t header;
	uint32_t inside;
	uint32_t again;
	uint32_t zero;
	int early;

	/* The frame of this call: a return leaves it, past the loops and switches open inside it alone. */
	nodes = emitter->tree->nodes;
	memset(&frame, 0, sizeof(frame));
	frame.outer = emitter->frame;
	frame.function = function;
	frame.target = emitter->target;

	/* A function that returns early is a loop that runs once, its result a variable that starts at zero. */
	early = call_returns_early(emitter, function);
	type = emitter->checked->node_types[function];
	header = 0U;
	again = 0U;
	if (early != 0) {
		if (type != 0U) {
			type_id = wgsl_emit_type(emitter, type, WGSL_FORM_VALUE);
			frame.result = wgsl_emit_local(emitter, type_id, 0U);
			zero = wgsl_emit_zero(emitter, type);
			operands[0] = frame.result;
			operands[1] = zero;
			wgsl_emit_void(emitter, SPV_OP_STORE, operands, 2U);
		}
		wgsl_emit_frame_returned(emitter, &frame);
		header = glsl_module_id(&emitter->module);
		inside = glsl_module_id(&emitter->module);
		again = glsl_module_id(&emitter->module);
		frame.leave = glsl_module_id(&emitter->module);
		wgsl_emit_branch(emitter, header);
		wgsl_emit_block(emitter, header);
		operands[0] = frame.leave;
		operands[1] = again;
		operands[2] = CALL_CONTROL_NONE;
		wgsl_emit_void(emitter, SPV_OP_LOOP_MERGE, operands, 3U);
		wgsl_emit_branch(emitter, inside);
		wgsl_emit_block(emitter, inside);
	}

	/* The statements. */
	block = nodes[function].c;
	emitter->frame = &frame;
	wgsl_emit_statements(emitter, nodes[block].a);
	emitter->frame = frame.outer;

	/* A straight function gives the value its last statement returned. */
	if (early == 0)
		return frame.value;

	/* The loop ends where the body does; the way back is never taken. */
	if (emitter->block_open != 0U)
		wgsl_emit_branch(emitter, frame.leave);
	wgsl_emit_block(emitter, again);
	wgsl_emit_branch(emitter, header);
	wgsl_emit_block(emitter, frame.leave);
	if (frame.result == 0U)
		return 0U;
	type_id = wgsl_emit_type(emitter, type, WGSL_FORM_VALUE);
	frame.value = wgsl_emit_op(emitter, SPV_OP_LOAD, type_id, &frame.result, 1U);

	/* Succeeded: the result. */
	return frame.value;
}

/*
 * Writes the first value of a variable of a function or a private one: the
 * value of its initializer, or zero.  The variable is made at the first time.
 */
void
wgsl_emit_variable(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	const struct wgsl_node *declaration;
	const struct wgsl_type *found;
	uint32_t operands[2];
	uint32_t type;
	uint32_t type_id;
	uint32_t variable;
	uint32_t value;

	/* The type the variable's reference holds. */
	declaration = &emitter->tree->nodes[node];
	found = wgsl_type_at(&emitter->checked->types, emitter->checked->node_types[node]);
	type = found->element;

	/* One variable for the declaration. */
	variable = emitter->variables[node];
	if (variable == 0U) {
		type_id = wgsl_emit_type(emitter, type, WGSL_FORM_VALUE);
		variable = wgsl_emit_local(emitter, type_id, 0U);
		emitter->variables[node] = variable;
	}

	/* The first value, written where the declaration stands. */
	if (declaration->c != 0U)
		value = wgsl_emit_value(emitter, declaration->c);
	else
		value = wgsl_emit_zero(emitter, type);
	operands[0] = variable;
	operands[1] = value;
	wgsl_emit_void(emitter, SPV_OP_STORE, operands, 2U);
}

/*
 * Makes the private variables the entry point uses and writes their first
 * values, at the start of main.
 */
void
wgsl_emit_privates(
	struct wgsl_emitter *emitter)
{
	struct wb_vector declarations;
	const struct wgsl_type *found;
	const uint32_t *items;
	uint32_t *nodes;
	uint32_t node;
	size_t count;
	size_t index;
	int status;

	/* The variables and overrides the shader reaches. */
	wb_vector_init(&declarations, sizeof(uint32_t));
	status = wgsl_entry_interface(emitter->validated, emitter->request->entry, &declarations);
	if (status != 0) {
		wb_vector_release(&declarations);
		glsl_give_up(&emitter->arena, NULL);
	}

	/* Kept in the arena, so that a refusal below cannot lose the list. */
	count = declarations.count;
	nodes = glsl_alloc(&emitter->arena, (count + 1U) * sizeof(*nodes));
	items = declarations.items;
	if (count != 0U)
		memcpy(nodes, items, count * sizeof(*nodes));
	wb_vector_release(&declarations);

	/* The private variables among them, in the order of the source. */
	for (index = 0U; index < count; index++) {
		node = nodes[index];
		if (emitter->tree->nodes[node].kind != WGSL_NODE_VAR)
			continue;
		found = wgsl_type_at(&emitter->checked->types, emitter->checked->node_types[node]);
		if (found->count != (uint32_t)WGSL_SPACE_PRIVATE)
			continue;
		wgsl_emit_count(emitter);
		wgsl_emit_variable(emitter, node);
		wgsl_emit_leave(emitter);
	}
}

/* Works out what one argument gives its parameter. */
static void
call_argument(
	struct wgsl_emitter *emitter,
	uint32_t node,
	uint32_t parameter,
	struct wgsl_argument *argument)
{
	uint32_t kind;

	/* A pointer is the path it points along, a texture or a sampler the variable it is, and else a value. */
	kind = call_kind(emitter, parameter);
	if (kind == WGSL_TYPE_POINTER)
		wgsl_emit_path(emitter, node, &argument->path);
	else if (kind >= WGSL_TYPE_SAMPLER)
		argument->handle = call_handle(emitter, node);
	else
		argument->value = wgsl_emit_value(emitter, node);
}

/* Gives a parameter what its argument worked out. */
static void
call_parameter(
	struct wgsl_emitter *emitter,
	uint32_t parameter,
	const struct wgsl_argument *argument)
{
	struct wgsl_path *path;
	uint32_t kind;

	/* A value or a handle is a number. */
	kind = call_kind(emitter, parameter);
	if (kind >= WGSL_TYPE_SAMPLER) {
		emitter->handles[parameter] = argument->handle;
		return;
	}
	if (kind != WGSL_TYPE_POINTER) {
		emitter->values[parameter] = argument->value;
		return;
	}

	/* A pointer's path is copied into the one kept for the parameter. */
	path = emitter->paths[parameter];
	if (path == NULL) {
		path = glsl_alloc(&emitter->arena, sizeof(*path));
		emitter->paths[parameter] = path;
	}
	*path = argument->path;
}

/* The module variable a texture or a sampler argument is: the variable named, or the parameter's. */
static uint32_t
call_handle(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	uint32_t target;
	uint32_t kind;

	/* A handle is only ever a name. */
	if (emitter->tree->nodes[node].kind != WGSL_NODE_NAME)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);
	target = emitter->checked->names.targets[node];
	if ((target & WGSL_TARGET_PREDECLARED) != 0U)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);

	/* A module variable is itself; a parameter is what its own caller gave. */
	kind = emitter->tree->nodes[target].kind;
	if (kind == WGSL_NODE_VAR)
		return target;
	if (kind != WGSL_NODE_PARAMETER || emitter->handles[target] == 0U)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);

	/* Succeeded: the variable the caller's caller gave. */
	return emitter->handles[target];
}

/* The kind of a parameter's type. */
static uint32_t
call_kind(
	const struct wgsl_emitter *emitter,
	uint32_t parameter)
{
	const struct wgsl_type *found;

	/* The declared type of the parameter. */
	found = wgsl_type_at(&emitter->checked->types, emitter->checked->node_types[parameter]);

	/* Succeeded: its kind. */
	return found->kind;
}

/*
 * Whether a function returns before its last statement: a statement before the
 * last one may return, or the last one returns without being a return.
 */
static int
call_returns_early(
	const struct wgsl_emitter *emitter,
	uint32_t function)
{
	const struct wgsl_node *nodes;
	uint32_t block;
	uint32_t node;

	/* Each statement of the body. */
	nodes = emitter->tree->nodes;
	block = nodes[function].c;
	for (node = nodes[block].a; node != 0U; node = nodes[node].next) {
		if ((emitter->validated->flows[node] & WGSL_FLOW_RETURN) == 0U)
			continue;
		if (nodes[node].next != 0U || nodes[node].kind != WGSL_NODE_RETURN)
			return 1;
	}

	/* Only the end returns. */
	return 0;
}
