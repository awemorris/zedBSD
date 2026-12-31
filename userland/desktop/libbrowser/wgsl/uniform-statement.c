/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The statements of the uniformity analysis (15.2.5, 15.2.6): a list of them,
 * declarations, assignments and returns.  A statement that changes a variable
 * of the function gives it a new node of what it holds; a partial assignment
 * also depends on what was there.  Nothing after a statement that cannot go on
 * is walked.
 *
 * The statements recurse only through blocks, whose depth the parser bounds.
 * Those that part the flow are not walked: the flow goes on as it came.
 */

#include "wgsl/uniform.h"

#include <errno.h>

static int uniform_statement(struct wgsl_uniform_run *run, uint32_t node, uint32_t flow, uint32_t *after);
static int uniform_let(struct wgsl_uniform_run *run, uint32_t node, uint32_t flow);
static int uniform_variable(struct wgsl_uniform_run *run, uint32_t node, uint32_t flow);
static int uniform_assign(struct wgsl_uniform_run *run, uint32_t node, uint32_t flow);
static int uniform_step(struct wgsl_uniform_run *run, uint32_t node, uint32_t flow);
static int uniform_return(struct wgsl_uniform_run *run, uint32_t node, uint32_t flow);
static int uniform_followed(const struct wgsl_uniform_run *run, uint32_t node);

/* Walks a list of statements from the flow of a node, and gives the flow after them. */
int
wgsl_uniform_statements(
	struct wgsl_uniform_run *run,
	uint32_t first,
	uint32_t flow,
	uint32_t *after)
{
	const struct wgsl_node *nodes;
	const uint8_t *flows;
	uint32_t statement;
	uint32_t current;
	int status;

	/* Each statement in order, until one cannot go on. */
	nodes = run->validator->module->nodes;
	flows = run->validator->validated->flows;
	current = flow;
	for (statement = first; statement != 0U; statement = nodes[statement].next) {
		status = uniform_statement(run, statement, current, &current);
		if (status != 0)
			return status;
		if ((flows[statement] & WGSL_FLOW_NEXT) == 0U)
			break;
	}
	*after = current;

	/* Succeeded: the flow after the list is known. */
	return 0;
}

/* The statements that part the flow are not looked at; the flow goes on as it came. */
int
wgsl_uniform_branch(
	struct wgsl_uniform_run *run,
	uint32_t node,
	uint32_t flow,
	uint32_t *after)
{
	UNUSED_PARAMETER(run);
	UNUSED_PARAMETER(node);

	*after = flow;

	/* Succeeded: nothing of the statement is in the graph. */
	return 0;
}

/* Walks one statement; the flow after it is the one before it, but for a block and a parting statement. */
static int
uniform_statement(
	struct wgsl_uniform_run *run,
	uint32_t node,
	uint32_t flow,
	uint32_t *after)
{
	const struct wgsl_node *nodes;
	uint32_t value;
	uint32_t kind;
	int status;

	/* Each kind of statement its own way. */
	nodes = run->validator->module->nodes;
	kind = nodes[node].kind;
	*after = flow;
	status = 0;
	switch (kind) {
	case WGSL_NODE_BLOCK:
		status = wgsl_uniform_statements(run, nodes[node].a, flow, after);
		break;
	case WGSL_NODE_LET:
		status = uniform_let(run, node, flow);
		break;
	case WGSL_NODE_VAR:
		status = uniform_variable(run, node, flow);
		break;
	case WGSL_NODE_ASSIGN:
		status = uniform_assign(run, node, flow);
		break;
	case WGSL_NODE_STEP:
		status = uniform_step(run, node, flow);
		break;
	case WGSL_NODE_CALL_STATEMENT:
		status = wgsl_uniform_expression(run, nodes[node].a, flow, &value);
		break;
	case WGSL_NODE_RETURN:
		status = uniform_return(run, node, flow);
		break;
	case WGSL_NODE_IF:
	case WGSL_NODE_SWITCH:
	case WGSL_NODE_LOOP:
	case WGSL_NODE_FOR:
	case WGSL_NODE_WHILE:
	case WGSL_NODE_BREAK:
	case WGSL_NODE_CONTINUE:
	case WGSL_NODE_BREAK_IF:
		status = wgsl_uniform_branch(run, node, flow, after);
		break;
	default:
		/* A constant, a const_assert and discard put nothing in the graph. */
		break;
	}
	if (status != 0)
		return status;

	/* Succeeded: the statement is walked. */
	return 0;
}

/* A let is its value, computed once where it stands; a pointer's is where it points. */
static int
uniform_let(
	struct wgsl_uniform_run *run,
	uint32_t node,
	uint32_t flow)
{
	const struct wgsl_checked *checked;
	const struct wgsl_node *nodes;
	const struct wgsl_type *found;
	uint32_t value;
	uint32_t held;
	int status;

	/* The value. */
	checked = run->validator->checked;
	nodes = run->validator->module->nodes;
	status = wgsl_uniform_expression(run, nodes[node].c, flow, &value);
	if (status != 0)
		return status;
	status = wgsl_uniform_either(run, flow, value, &held);
	if (status != 0)
		return status;

	/* A pointer keeps its place for the later names, which do not walk the expression again. */
	found = wgsl_type_at(&checked->types, checked->node_types[node]);
	if (found->kind == WGSL_TYPE_POINTER)
		run->paths[node] = held;
	else
		run->values[node] = held;

	/* Succeeded: the let's node is set. */
	return 0;
}

/* A variable begins with its value, or with zero, which the flow alone decides. */
static int
uniform_variable(
	struct wgsl_uniform_run *run,
	uint32_t node,
	uint32_t flow)
{
	const struct wgsl_node *nodes;
	uint32_t value;
	int status;

	/* The initializer, when there is one. */
	nodes = run->validator->module->nodes;
	value = flow;
	if (nodes[node].c != 0U) {
		status = wgsl_uniform_expression(run, nodes[node].c, flow, &value);
		if (status != 0)
			return status;
		status = wgsl_uniform_either(run, flow, value, &value);
		if (status != 0)
			return status;
	}

	/* What the variable holds now. */
	status = wgsl_uniform_write(run, node, value);
	if (status != 0)
		return status;

	/* Succeeded: the variable has its first contents. */
	return 0;
}

/*
 * "_ = e" walks e.  "r = e" gives the variable r is in a new node: the flow,
 * the value and the place, and, when r is not the whole of the variable, what
 * was there; "r op= e" keeps what was there too.
 */
static int
uniform_assign(
	struct wgsl_uniform_run *run,
	uint32_t node,
	uint32_t flow)
{
	const struct wgsl_node *nodes;
	uint32_t left;
	uint32_t path;
	uint32_t value;
	uint32_t before;
	uint32_t made;
	uint32_t root;
	int followed;
	int status;

	/* A discarded value is only walked. */
	nodes = run->validator->module->nodes;
	left = nodes[node].a;
	if (left == 0U) {
		status = wgsl_uniform_expression(run, nodes[node].b, flow, &value);
		if (status != 0)
			return status;
		return 0;
	}

	/* The place on the left, then, for a compound one, what is there before the right side runs. */
	root = run->validator->validated->roots[left];
	followed = uniform_followed(run, left);
	status = wgsl_uniform_expression(run, left, flow, &path);
	if (status != 0)
		return status;
	before = WGSL_UNIFORM_NOWHERE;
	if (followed != 0 && nodes[node].detail != WGSL_TOKEN_ASSIGN)
		before = run->values[root];
	status = wgsl_uniform_expression(run, nodes[node].b, flow, &value);
	if (status != 0)
		return status;
	if (followed == 0)
		return 0;

	/* The new contents. */
	status = wgsl_uniform_either(run, flow, value, &made);
	if (status != 0)
		return status;
	status = wgsl_uniform_either(run, made, path, &made);
	if (status != 0)
		return status;
	status = wgsl_uniform_either(run, made, before, &made);
	if (status != 0)
		return status;
	if (run->validator->validated->wholes[left] == 0U) {
		status = wgsl_uniform_either(run, made, run->values[root], &made);
		if (status != 0)
			return status;
	}
	status = wgsl_uniform_write(run, root, made);
	if (status != 0)
		return status;

	/* Succeeded: the variable holds the new contents. */
	return 0;
}

/* "r++" and "r--" keep what was there. */
static int
uniform_step(
	struct wgsl_uniform_run *run,
	uint32_t node,
	uint32_t flow)
{
	const struct wgsl_node *nodes;
	uint32_t left;
	uint32_t path;
	uint32_t made;
	uint32_t root;
	int followed;
	int status;

	/* The place. */
	nodes = run->validator->module->nodes;
	left = nodes[node].a;
	status = wgsl_uniform_expression(run, left, flow, &path);
	if (status != 0)
		return status;
	followed = uniform_followed(run, left);
	if (followed == 0)
		return 0;

	/* The new contents depend on the old, the place and the flow. */
	root = run->validator->validated->roots[left];
	status = wgsl_uniform_either(run, flow, path, &made);
	if (status != 0)
		return status;
	status = wgsl_uniform_either(run, made, run->values[root], &made);
	if (status != 0)
		return status;
	status = wgsl_uniform_write(run, root, made);
	if (status != 0)
		return status;

	/* Succeeded: the variable holds the new contents. */
	return 0;
}

/* A return ties the result to its value and what the written pointers hold to the exits. */
static int
uniform_return(
	struct wgsl_uniform_run *run,
	uint32_t node,
	uint32_t flow)
{
	const struct wgsl_node *nodes;
	uint32_t value;
	int status;

	/* The value returned. */
	nodes = run->validator->module->nodes;
	if (nodes[node].a != 0U) {
		status = wgsl_uniform_expression(run, nodes[node].a, flow, &value);
		if (status != 0)
			return status;
		status = wgsl_uniform_edge(run, run->result, value);
		if (status != 0)
			return status;
	}

	/* The pointers as they are here. */
	status = wgsl_uniform_exits(run);
	if (status != 0)
		return status;

	/* Succeeded: the return is in the graph. */
	return 0;
}

/* Whether an expression of memory is of the function's memory, whose contents are followed. */
static int
uniform_followed(
	const struct wgsl_uniform_run *run,
	uint32_t node)
{
	const struct wgsl_checked *checked;
	const struct wgsl_type *found;

	/* A reference of the function space. */
	checked = run->validator->checked;
	found = wgsl_type_at(&checked->types, checked->node_types[node]);
	if (found->count != (uint32_t)WGSL_SPACE_FUNCTION)
		return 0;

	/* Succeeded: it is followed. */
	return 1;
}
