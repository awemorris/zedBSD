/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The statements of a translated shader, written in order into the current
 * block.
 *
 * Here: blocks, let (a value or a pointer), var, const and const_assert, the
 * assignments (plain, compound, discarding, ++ and --), if, the calls of
 * functions and return.  The loops, the switches, break, continue and discard
 * are in emit-flow.c.
 *
 * A list stops at the first statement that cannot go on, which the check's
 * flows say, or once the block has ended: what follows is never run.
 */

#include "wgsl/emit-internal.h"

#include "wgsl/names.h"

#include <errno.h>

static void statement_one(struct wgsl_emitter *emitter, uint32_t node);
static void statement_let(struct wgsl_emitter *emitter, uint32_t node);
static void statement_pointer(struct wgsl_emitter *emitter, uint32_t node);
static int statement_is_pointer(const struct wgsl_emitter *emitter, uint32_t type);
static int statement_is_handle(const struct wgsl_emitter *emitter, uint32_t type);
static void statement_assign(struct wgsl_emitter *emitter, uint32_t node);
static void statement_compound(struct wgsl_emitter *emitter, uint32_t node);
static void statement_step(struct wgsl_emitter *emitter, uint32_t node);
static void statement_call(struct wgsl_emitter *emitter, uint32_t node);
static void statement_if(struct wgsl_emitter *emitter, uint32_t branch);
static void statement_block(struct wgsl_emitter *emitter, uint32_t node);
static void statement_return(struct wgsl_emitter *emitter, uint32_t node);

/*
 * Writes a list of statements, from its first node, until one cannot go on.
 */
void
wgsl_emit_statements(
	struct wgsl_emitter *emitter,
	uint32_t first)
{
	uint32_t node;

	/* Each statement, while the block takes instructions and the statement before it goes on. */
	for (node = first; node != 0U && emitter->block_open != 0U; node = emitter->tree->nodes[node].next) {
		wgsl_emit_count(emitter);
		statement_one(emitter, node);
		wgsl_emit_leave(emitter);
		if ((emitter->validated->flows[node] & WGSL_FLOW_NEXT) == 0U)
			break;
	}
}

/*
 * Runs one list of statements where a condition holds and another where it
 * does not: then is a BLOCK, other a BLOCK, the BRANCH an if continues with,
 * or 0.  The paths meet again in a block that takes instructions.
 */
void
wgsl_emit_choice(
	struct wgsl_emitter *emitter,
	uint32_t condition,
	uint32_t then,
	uint32_t other)
{
	uint32_t then_label;
	uint32_t other_label;
	uint32_t merge_label;

	/* The labels; without another list the condition falls to where the paths meet. */
	then_label = glsl_module_id(&emitter->module);
	merge_label = glsl_module_id(&emitter->module);
	other_label = merge_label;
	if (other != 0U)
		other_label = glsl_module_id(&emitter->module);
	wgsl_emit_merge(emitter, merge_label);
	wgsl_emit_fork(emitter, condition, then_label, other_label);

	/* The list where the condition holds. */
	wgsl_emit_block(emitter, then_label);
	statement_block(emitter, then);
	if (emitter->block_open != 0U)
		wgsl_emit_branch(emitter, merge_label);

	/* The list where it does not. */
	if (other != 0U) {
		wgsl_emit_block(emitter, other_label);
		if (emitter->tree->nodes[other].kind == WGSL_NODE_BRANCH)
			statement_if(emitter, other);
		else
			statement_block(emitter, other);
		if (emitter->block_open != 0U)
			wgsl_emit_branch(emitter, merge_label);
	}

	/* Where the two ways meet; when neither leads here, the flows say the if cannot go on. */
	wgsl_emit_block(emitter, merge_label);
}

/* Writes one statement. */
static void
statement_one(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	const struct wgsl_node *statement;

	/* Each kind of statement is written its own way. */
	statement = &emitter->tree->nodes[node];
	switch (statement->kind) {
	case WGSL_NODE_BLOCK:
		wgsl_emit_statements(emitter, statement->a);
		break;
	case WGSL_NODE_LET:
		statement_let(emitter, node);
		break;
	case WGSL_NODE_CONST:
	case WGSL_NODE_CONST_ASSERT:
		break;
	case WGSL_NODE_VAR:
		wgsl_emit_variable(emitter, node);
		break;
	case WGSL_NODE_ASSIGN:
		statement_assign(emitter, node);
		break;
	case WGSL_NODE_STEP:
		statement_step(emitter, node);
		break;
	case WGSL_NODE_CALL_STATEMENT:
		statement_call(emitter, node);
		break;
	case WGSL_NODE_IF:
		statement_if(emitter, statement->a);
		break;
	case WGSL_NODE_RETURN:
		statement_return(emitter, node);
		break;
	case WGSL_NODE_LOOP:
	case WGSL_NODE_FOR:
	case WGSL_NODE_WHILE:
		wgsl_emit_loop(emitter, node);
		break;
	case WGSL_NODE_SWITCH:
		wgsl_emit_switch(emitter, node);
		break;
	case WGSL_NODE_BREAK:
		wgsl_emit_break(emitter);
		break;
	case WGSL_NODE_BREAK_IF:
		/* The loop writes it as its way back to the header. */
		break;
	case WGSL_NODE_CONTINUE:
		wgsl_emit_continue(emitter);
		break;
	case WGSL_NODE_DISCARD:
		wgsl_emit_discard(emitter);
		break;
	default:
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);
	}
}

/* A let is the value of its expression, or for a pointer the way it points. */
static void
statement_let(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	uint32_t type;
	int pointer;

	/* A pointer let names a piece of memory. */
	type = emitter->checked->node_types[node];
	pointer = statement_is_pointer(emitter, type);
	if (pointer != 0) {
		statement_pointer(emitter, node);
		return;
	}

	/* The value's id stands for the name. */
	emitter->values[node] = wgsl_emit_value(emitter, emitter->tree->nodes[node].c);
}

/* The path of a pointer let is worked out where the let stands, its indexes evaluated once. */
static void
statement_pointer(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	struct wgsl_path *path;

	/* One path for each let, written again when the let is met again. */
	path = emitter->paths[node];
	if (path == NULL) {
		path = glsl_alloc(&emitter->arena, sizeof(*path));
		emitter->paths[node] = path;
	}
	wgsl_emit_path(emitter, emitter->tree->nodes[node].c, path);
}

/* Whether a type is a pointer's. */
static int
statement_is_pointer(
	const struct wgsl_emitter *emitter,
	uint32_t type)
{
	const struct wgsl_type *found;

	/* Only its kind says. */
	found = wgsl_type_at(&emitter->checked->types, type);
	if (found->kind == WGSL_TYPE_POINTER)
		return 1;

	/* Succeeded: it is a value's. */
	return 0;
}

/* Whether a type is a texture or a sampler, or the memory of one. */
static int
statement_is_handle(
	const struct wgsl_emitter *emitter,
	uint32_t type)
{
	const struct wgsl_type *found;

	/* A variable's name is a reference in the handle space. */
	found = wgsl_type_at(&emitter->checked->types, type);
	if (found->kind == WGSL_TYPE_REFERENCE)
		found = wgsl_type_at(&emitter->checked->types, found->element);
	if (found->kind < WGSL_TYPE_SAMPLER)
		return 0;

	/* Succeeded: it is a handle. */
	return 1;
}

/*
 * "_ = e" works out e and keeps nothing.  "a = e" makes the way into the left
 * side, then works out the right side, then writes it.
 */
static void
statement_assign(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	const struct wgsl_node *statement;
	struct wgsl_path *path;
	uint32_t type;
	uint32_t value;
	int pointer;
	int handle;

	/* A discarded pointer has its indexes evaluated, and nothing to keep. */
	statement = &emitter->tree->nodes[node];
	if (statement->a == 0U) {
		type = emitter->checked->node_types[statement->b];
		pointer = statement_is_pointer(emitter, type);
		if (pointer != 0) {
			path = glsl_alloc(&emitter->arena, sizeof(*path));
			wgsl_emit_path(emitter, statement->b, path);
			return;
		}

		/* A texture or a sampler is only its name, with nothing to compute. */
		handle = statement_is_handle(emitter, type);
		if (handle != 0)
			return;

		/* A value the check worked out has nothing to compute. */
		if (emitter->checked->node_constants[statement->b] != 0U)
			return;
		(void)wgsl_emit_value(emitter, statement->b);
		return;
	}

	/* A compound assignment reads the place before its right side. */
	if (statement->detail != WGSL_TOKEN_ASSIGN) {
		statement_compound(emitter, node);
		return;
	}

	/* The left side's path, the right side's value, the write. */
	path = glsl_alloc(&emitter->arena, sizeof(*path));
	wgsl_emit_path(emitter, statement->a, path);
	value = wgsl_emit_value(emitter, statement->b);
	wgsl_emit_store(emitter, path, value);
}

/* "a op= e" makes the way into a once, reads it, then works out e and writes what the operator gives. */
static void
statement_compound(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	const struct wgsl_node *statement;
	struct wgsl_path path;
	uint32_t left;
	uint32_t value;

	/* The place, its indexes evaluated once, and the value it holds. */
	statement = &emitter->tree->nodes[node];
	wgsl_emit_path(emitter, statement->a, &path);
	left = wgsl_emit_load(emitter, &path);

	/* The right side, the operator and the write. */
	value = wgsl_emit_compound(emitter, node, path.type, left);
	wgsl_emit_store(emitter, &path, value);
}

/* "a++" and "a--" add or take away one, of the place's integer type. */
static void
statement_step(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	const struct wgsl_node *statement;
	struct wgsl_path path;
	uint32_t operator;
	uint32_t old;
	uint32_t one;
	uint32_t value;

	/* The place and the value it holds. */
	statement = &emitter->tree->nodes[node];
	wgsl_emit_path(emitter, statement->a, &path);
	old = wgsl_emit_load(emitter, &path);

	/* One of the same type, added or taken away. */
	if (path.type == WGSL_TYPE_I32)
		one = wgsl_emit_int(emitter, 1);
	else
		one = wgsl_emit_uint(emitter, 1U);
	operator = WGSL_TOKEN_PLUS;
	if (statement->detail == WGSL_TOKEN_MINUS_MINUS)
		operator = WGSL_TOKEN_MINUS;
	value = wgsl_emit_binary(emitter, operator, path.type, old, one, 0);
	wgsl_emit_store(emitter, &path, value);
}

/* A call that stands alone, of a function of the module or a built-in one. */
static void
statement_call(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	uint32_t call;
	uint32_t callee;
	uint32_t target;

	/* What the call calls. */
	call = emitter->tree->nodes[node].a;
	callee = emitter->tree->nodes[call].a;
	target = emitter->checked->names.targets[callee];

	/* A built-in function by its name, else a function of the module; the result is dropped. */
	if ((target & WGSL_TARGET_PREDECLARED) != 0U)
		(void)wgsl_emit_builtin(emitter, call, target & ~WGSL_TARGET_PREDECLARED);
	else
		(void)wgsl_emit_call(emitter, call);
}

/*
 * An if from one of its branches on.  A condition the check worked out writes
 * only the branch it picks; any other forks, the branches after it being the
 * other way.
 */
static void
statement_if(
	struct wgsl_emitter *emitter,
	uint32_t branch)
{
	const struct wgsl_node *nodes;
	union wgsl_slot slot;
	uint32_t number;
	uint32_t condition;
	uint32_t value;

	/* Each branch of the chain is nested in the one before it, so it counts as depth. */
	wgsl_emit_count(emitter);

	/* The branches a known condition passes over, and the one it picks. */
	nodes = emitter->tree->nodes;
	while (branch != 0U) {
		condition = nodes[branch].a;
		if (condition == 0U) {
			statement_block(emitter, nodes[branch].b);
			break;
		}
		number = emitter->checked->node_constants[condition];
		if (number == 0U)
			break;
		slot = wgsl_value_slot(&emitter->checked->values, number, 0U);
		if (slot.integer != 0) {
			statement_block(emitter, nodes[branch].b);
			break;
		}
		branch = nodes[branch].next;
	}

	/* A condition evaluated at run time forks. */
	if (branch != 0U && nodes[branch].a != 0U && emitter->checked->node_constants[nodes[branch].a] == 0U) {
		value = wgsl_emit_value(emitter, nodes[branch].a);
		wgsl_emit_choice(emitter, value, nodes[branch].b, nodes[branch].next);
	}
	wgsl_emit_leave(emitter);
}

/* Writes the statements of a block, if there is one. */
static void
statement_block(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	/* The block's statements in order. */
	if (node != 0U)
		wgsl_emit_statements(emitter, emitter->tree->nodes[node].a);
}

/*
 * A return: the value the function gives, or for a function that returns early
 * the write of its result and the way out of its frame and its loops.
 */
static void
statement_return(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	struct wgsl_frame *frame;
	uint32_t operands[2];
	uint32_t expression;
	uint32_t value;

	/* The value, where the function gives one. */
	frame = emitter->frame;
	value = 0U;
	expression = emitter->tree->nodes[node].a;
	if (expression != 0U)
		value = wgsl_emit_value(emitter, expression);

	/* The last statement of a straight function gives the value. */
	if (frame->leave == 0U) {
		frame->value = value;
		return;
	}

	/* An early return stores the result and leaves the function. */
	if (value != 0U) {
		operands[0] = frame->result;
		operands[1] = value;
		wgsl_emit_void(emitter, SPV_OP_STORE, operands, 2U);
	}
	wgsl_emit_return(emitter);
}
