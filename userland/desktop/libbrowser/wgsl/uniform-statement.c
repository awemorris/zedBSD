/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The statements of the uniformity analysis (15.2.5, 15.2.6): blocks and lists
 * of them, declarations, assignments, returns, and the statements that part the
 * flow.  A statement that changes a variable of the function gives it a new
 * node of what it holds; a partial assignment also depends on what was there.
 * Nothing after a statement that cannot go on is walked.
 *
 * An if, a switch or a loop walks each of its ways and joins them
 * (uniform-join.c).  After one that can only go on, the flow is the one it was
 * met in: the invocations come together again.
 *
 * The statements recurse only through blocks, whose depth the parser bounds; a
 * chain of "else if" and the cases of a switch are lists, walked by loops.
 */

#include "wgsl/uniform.h"

#include <errno.h>

/* The parts of a loop, a for or a while, as one loop. */
struct uniform_loop {
	uint32_t initializer;		/* a for's, or 0 */
	uint32_t condition;		/* a for's or a while's, or 0 */
	uint32_t body;			/* the BLOCK */
	uint32_t continuing;		/* a loop's continuing BLOCK, or 0 */
	uint32_t update;		/* a for's, or 0 */
	uint32_t start;			/* the first token of the part that repeats */
	uint8_t ways;			/* how its body can end, the condition's break among them */
};

static int uniform_if(struct wgsl_uniform_run *run, uint32_t node, uint32_t flow, uint32_t *after);
static int uniform_attach(struct wgsl_uniform_run *run, uint32_t *answer, uint32_t tail, uint32_t value);
static int uniform_switch(struct wgsl_uniform_run *run, uint32_t node, uint32_t flow, uint32_t *after);
static int uniform_loop(struct wgsl_uniform_run *run, uint32_t node, uint32_t flow, uint32_t *after);
static void uniform_loop_parts(const struct wgsl_uniform_run *run, uint32_t node, struct uniform_loop *parts);
static int uniform_iteration(struct wgsl_uniform_run *run, uint32_t node, const struct uniform_loop *parts, uint32_t iteration, struct wgsl_uniform_join *breaks, uint32_t *latch);
static int uniform_break_if(struct wgsl_uniform_run *run, uint32_t node, uint32_t flow, uint32_t *after);
static int uniform_statement(struct wgsl_uniform_run *run, uint32_t node, uint32_t flow, uint32_t *after);
static int uniform_let(struct wgsl_uniform_run *run, uint32_t node, uint32_t flow);
static int uniform_variable(struct wgsl_uniform_run *run, uint32_t node, uint32_t flow);
static int uniform_assign(struct wgsl_uniform_run *run, uint32_t node, uint32_t flow);
static int uniform_step(struct wgsl_uniform_run *run, uint32_t node, uint32_t flow);
static int uniform_return(struct wgsl_uniform_run *run, uint32_t node, uint32_t flow);
static int uniform_followed(const struct wgsl_uniform_run *run, uint32_t node);

/* Walks a block, under its own diagnostic attributes. */
int
wgsl_uniform_block(
	struct wgsl_uniform_run *run,
	uint32_t block,
	uint32_t flow,
	uint32_t *after)
{
	const struct wgsl_node *nodes;
	uint8_t saved;
	int status;

	/* The block's severity holds for its statements only. */
	nodes = run->validator->module->nodes;
	saved = run->severity;
	status = wgsl_uniform_attributes(run, block);
	if (status != 0)
		return status;
	status = wgsl_uniform_statements(run, nodes[block].a, flow, after);
	if (status != 0)
		return status;
	run->severity = saved;

	/* Succeeded: the flow after the block is known. */
	return 0;
}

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

/*
 * An if and the ifs its "else if" chain stands for.  Each condition is met in
 * the flow of the one before it, and each block in the flow of its condition.
 * The flow after an if that can only go on is the one it was met in, and after
 * another one a new node leading to the end of its block and to the flow after
 * the if nested in its else; the chain of those nodes is made going forward.
 */
static int
uniform_if(
	struct wgsl_uniform_run *run,
	uint32_t node,
	uint32_t flow,
	uint32_t *after)
{
	const struct wgsl_node *nodes;
	const uint8_t *flows;
	struct wgsl_uniform_join join;
	uint32_t branch;
	uint32_t current;
	uint32_t entered;
	uint32_t end;
	uint32_t answer;
	uint32_t tail;
	uint32_t made;
	size_t mark;
	uint8_t saved;
	int settled;
	int has_else;
	int status;

	/* The if's severity holds for its conditions and blocks. */
	nodes = run->validator->module->nodes;
	flows = run->validator->validated->flows;
	saved = run->severity;
	status = wgsl_uniform_attributes(run, node);
	if (status != 0)
		return status;

	/* Each branch in turn: its condition, its block, and what comes of it. */
	wgsl_uniform_join_open(run, &join);
	current = flow;
	answer = flow;
	tail = WGSL_UNIFORM_NOWHERE;
	settled = 0;
	has_else = 0;
	for (branch = nodes[node].a; branch != 0U; branch = nodes[branch].next) {
		entered = current;
		if (nodes[branch].a != 0U) {
			status = wgsl_uniform_expression(run, nodes[branch].a, current, &current);
			if (status != 0)
				return status;
		} else {
			has_else = 1;
		}

		/* What the block writes is taken back, for the next branch does not see it. */
		mark = run->changes.count;
		status = wgsl_uniform_block(run, nodes[branch].b, current, &end);
		if (status != 0)
			return status;
		if ((flows[nodes[branch].b] & WGSL_FLOW_NEXT) != 0U) {
			status = wgsl_uniform_arrive(run, &join);
			if (status != 0)
				return status;
		}
		wgsl_uniform_rewind(run, mark);

		/* Once an if nested in the chain only goes on, the flow after it is settled. */
		if (settled != 0)
			continue;
		if (nodes[branch].a == 0U) {
			status = uniform_attach(run, &answer, tail, end);
			settled = 1;
		} else if (flows[branch] == WGSL_FLOW_NEXT) {
			status = uniform_attach(run, &answer, tail, entered);
			settled = 1;
		} else {
			status = wgsl_uniform_node(run, &made);
			if (status != 0)
				return status;
			status = wgsl_uniform_edge(run, made, end);
			if (status != 0)
				return status;
			status = uniform_attach(run, &answer, tail, made);
			tail = made;
		}
		if (status != 0)
			return status;
	}

	/* Without an else, a way goes past every block. */
	if (has_else == 0) {
		status = wgsl_uniform_arrive(run, &join);
		if (status != 0)
			return status;
		if (settled == 0) {
			status = uniform_attach(run, &answer, tail, current);
			if (status != 0)
				return status;
		}
	}
	run->severity = saved;

	/* What the ways that go on leave comes together. */
	wgsl_uniform_rewind(run, join.base);
	status = wgsl_uniform_join_close(run, &join, 0);
	if (status != 0)
		return status;
	*after = answer;

	/* Succeeded: the if is in the graph. */
	return 0;
}

/* Puts a flow where the chain of an if's flows waits for one: the answer itself, or the last node's other edge. */
static int
uniform_attach(
	struct wgsl_uniform_run *run,
	uint32_t *answer,
	uint32_t tail,
	uint32_t value)
{
	int status;

	/* The first one is the flow after the whole if. */
	if (tail == WGSL_UNIFORM_NOWHERE) {
		*answer = value;
		return 0;
	}
	status = wgsl_uniform_edge(run, tail, value);
	if (status != 0)
		return status;

	/* Succeeded: the chain leads to it. */
	return 0;
}

/*
 * A switch: every case is met in the flow of the value switched on.  A break
 * and the end of a case go on after the switch; a continue still goes to the
 * loop around it.
 */
static int
uniform_switch(
	struct wgsl_uniform_run *run,
	uint32_t node,
	uint32_t flow,
	uint32_t *after)
{
	const struct wgsl_node *nodes;
	const uint8_t *flows;
	struct wgsl_uniform_join join;
	struct wgsl_uniform_join *outer;
	uint32_t body;
	uint32_t item;
	uint32_t value;
	uint32_t end;
	uint32_t made;
	uint8_t saved;
	int status;

	/* The switch's severity holds for its value, the body's for the cases. */
	nodes = run->validator->module->nodes;
	flows = run->validator->validated->flows;
	saved = run->severity;
	status = wgsl_uniform_attributes(run, node);
	if (status != 0)
		return status;
	status = wgsl_uniform_expression(run, nodes[node].a, flow, &value);
	if (status != 0)
		return status;
	body = nodes[node].b;
	status = wgsl_uniform_attributes(run, body);
	if (status != 0)
		return status;

	/* After a switch that does more than go on, the flow leads to the ends of the cases. */
	made = flow;
	if (flows[node] != WGSL_FLOW_NEXT) {
		status = wgsl_uniform_node(run, &made);
		if (status != 0)
			return status;
	}

	/* Each case starts from what the value left; its breaks go to the switch's join. */
	outer = run->breaks;
	wgsl_uniform_join_open(run, &join);
	run->breaks = &join;
	for (item = nodes[body].a; item != 0U; item = nodes[item].next) {
		status = wgsl_uniform_block(run, nodes[item].b, value, &end);
		if (status != 0)
			return status;
		if ((flows[item] & WGSL_FLOW_NEXT) != 0U) {
			status = wgsl_uniform_arrive(run, &join);
			if (status != 0)
				return status;
		}
		wgsl_uniform_rewind(run, join.base);
		if (flows[node] != WGSL_FLOW_NEXT) {
			status = wgsl_uniform_edge(run, made, end);
			if (status != 0)
				return status;
		}
	}
	run->breaks = outer;
	run->severity = saved;

	/* What the ways out of the switch leave comes together. */
	status = wgsl_uniform_join_close(run, &join, 0);
	if (status != 0)
		return status;
	*after = made;

	/* Succeeded: the switch is in the graph. */
	return 0;
}

/*
 * A loop, a for or a while.  One whose body can reach its end or a continue
 * repeats: the flow at the start of each iteration is a node leading to the
 * flow before the loop and to the flow at the end of an iteration, and so is
 * what each variable the loop writes holds there.
 */
static int
uniform_loop(
	struct wgsl_uniform_run *run,
	uint32_t node,
	uint32_t flow,
	uint32_t *after)
{
	struct uniform_loop parts;
	struct wgsl_uniform_join breaks;
	struct wgsl_uniform_join *outer_breaks;
	struct wgsl_uniform_join *outer_continues;
	uint32_t iteration;
	uint32_t latch;
	uint32_t ignored;
	size_t carried;
	uint8_t saved;
	int repeats;
	int status;

	/* What the loop is made of, and whether it can go round. */
	uniform_loop_parts(run, node, &parts);
	repeats = 0;
	if ((parts.ways & (WGSL_FLOW_NEXT | WGSL_FLOW_CONTINUE)) != 0U)
		repeats = 1;

	/* The statement's severity holds for the whole of it; a for begins before the loop. */
	saved = run->severity;
	status = wgsl_uniform_attributes(run, node);
	if (status != 0)
		return status;
	if (parts.initializer != 0U) {
		status = uniform_statement(run, parts.initializer, flow, &ignored);
		if (status != 0)
			return status;
	}

	/* The breaks leave from what the variables hold before the first iteration. */
	outer_breaks = run->breaks;
	outer_continues = run->continues;
	wgsl_uniform_join_open(run, &breaks);
	carried = run->carried.count;
	iteration = flow;
	if (repeats != 0) {
		status = wgsl_uniform_node(run, &iteration);
		if (status != 0)
			return status;
		status = wgsl_uniform_carry(run, node, parts.start);
		if (status != 0)
			return status;
	}

	/* One iteration. */
	run->breaks = &breaks;
	status = uniform_iteration(run, node, &parts, iteration, &breaks, &latch);
	if (status != 0)
		return status;

	/* The next iteration depends on the flow before the loop and on the end of this one. */
	if (repeats != 0) {
		status = wgsl_uniform_carry_end(run, carried);
		if (status != 0)
			return status;
		status = wgsl_uniform_edge(run, iteration, flow);
		if (status != 0)
			return status;
		status = wgsl_uniform_edge(run, iteration, latch);
		if (status != 0)
			return status;
	}
	run->breaks = outer_breaks;
	run->continues = outer_continues;
	run->carried.count = carried;
	run->severity = saved;

	/* What the breaks leave comes together after the loop. */
	wgsl_uniform_rewind(run, breaks.base);
	status = wgsl_uniform_join_close(run, &breaks, 0);
	if (status != 0)
		return status;

	/* A loop that returns lets the invocations go separate ways. */
	*after = flow;
	if ((parts.ways & WGSL_FLOW_RETURN) != 0U) {
		if (repeats != 0)
			*after = iteration;
		else
			*after = latch;
	}

	/* Succeeded: the loop is in the graph. */
	return 0;
}

/* Takes a loop, a for or a while apart; the ways its body can end are those of one loop. */
static void
uniform_loop_parts(
	const struct wgsl_uniform_run *run,
	uint32_t node,
	struct uniform_loop *parts)
{
	const struct wgsl_node *nodes;
	const uint8_t *flows;

	/* Each kind keeps its parts in its own places. */
	nodes = run->validator->module->nodes;
	flows = run->validator->validated->flows;
	parts->initializer = 0;
	parts->condition = 0;
	parts->continuing = 0;
	parts->update = 0;
	parts->start = nodes[node].first;
	if (nodes[node].kind == WGSL_NODE_LOOP) {
		parts->body = nodes[node].a;
		parts->continuing = nodes[node].b;
	} else if (nodes[node].kind == WGSL_NODE_WHILE) {
		parts->condition = nodes[node].a;
		parts->body = nodes[node].b;
	} else {
		parts->initializer = nodes[node].a;
		parts->condition = nodes[node].b;
		parts->update = nodes[node].c;
		parts->body = nodes[node].d;

		/* A for's header begins before what repeats. */
		if (parts->condition != 0U)
			parts->start = nodes[parts->condition].first;
		else if (parts->update != 0U)
			parts->start = nodes[parts->update].first;
		else
			parts->start = nodes[parts->body].first;
	}

	/* A condition is a break at the top of the body. */
	parts->ways = flows[parts->body];
	if (parts->condition != 0U)
		parts->ways |= (uint8_t)WGSL_FLOW_BREAK;
}

/*
 * Walks one iteration of a loop from the flow at its start: the condition, the
 * body, then, when the loop repeats, the continuing block or the update, from
 * the end of the body and what the continues and that end leave.  *latch is the
 * flow at the end of the iteration.  The breaks join takes the ways out: the
 * condition, each break and, when there is one of those, the end of the
 * continuing block or the update (15.2.5).
 */
static int
uniform_iteration(
	struct wgsl_uniform_run *run,
	uint32_t node,
	const struct uniform_loop *parts,
	uint32_t iteration,
	struct wgsl_uniform_join *breaks,
	uint32_t *latch)
{
	const struct wgsl_node *nodes;
	const uint8_t *flows;
	struct wgsl_uniform_join continues;
	uint32_t body_flow;
	uint32_t end;
	uint8_t saved;
	int repeats;
	int status;

	/* A condition that does not hold leaves the loop. */
	nodes = run->validator->module->nodes;
	flows = run->validator->validated->flows;
	body_flow = iteration;
	if (parts->condition != 0U) {
		status = wgsl_uniform_expression(run, parts->condition, body_flow, &body_flow);
		if (status != 0)
			return status;
		status = wgsl_uniform_arrive(run, breaks);
		if (status != 0)
			return status;
	}

	/* The body, whose continues go to the continuing block; a loop's attributes of the body cover that block too. */
	wgsl_uniform_join_open(run, &continues);
	run->continues = &continues;
	saved = run->severity;
	status = wgsl_uniform_attributes(run, parts->body);
	if (status != 0)
		return status;
	status = wgsl_uniform_statements(run, nodes[parts->body].a, body_flow, &end);
	if (status != 0)
		return status;
	if (nodes[node].kind != WGSL_NODE_LOOP)
		run->severity = saved;
	*latch = end;

	/* A loop whose body cannot go round reaches no continuing block. */
	repeats = 0;
	if ((parts->ways & (WGSL_FLOW_NEXT | WGSL_FLOW_CONTINUE)) != 0U)
		repeats = 1;
	if (repeats == 0) {
		run->severity = saved;
		return 0;
	}

	/* The continues and the end of the body come together there, with what the body declared. */
	if ((flows[parts->body] & WGSL_FLOW_NEXT) != 0U) {
		status = wgsl_uniform_arrive(run, &continues);
		if (status != 0)
			return status;
	}
	wgsl_uniform_rewind(run, continues.base);
	status = wgsl_uniform_join_close(run, &continues, 1);
	if (status != 0)
		return status;

	/* The continuing block or the update closes the iteration. */
	if (parts->continuing != 0U) {
		status = wgsl_uniform_block(run, parts->continuing, end, latch);
		if (status != 0)
			return status;
	}
	run->severity = saved;
	if (parts->update != 0U) {
		status = uniform_statement(run, parts->update, end, latch);
		if (status != 0)
			return status;
	}

	/* A body with a break also leaves, after the loop, what the continuing block or the update leaves. */
	if ((parts->ways & WGSL_FLOW_BREAK) != 0U) {
		status = wgsl_uniform_arrive(run, breaks);
		if (status != 0)
			return status;
	}

	/* Succeeded: the iteration is in the graph. */
	return 0;
}

/* "break if": the flow goes on as the condition says, and the condition leaves the loop. */
static int
uniform_break_if(
	struct wgsl_uniform_run *run,
	uint32_t node,
	uint32_t flow,
	uint32_t *after)
{
	const struct wgsl_node *nodes;
	int status;

	/* The condition, then the way out it opens. */
	nodes = run->validator->module->nodes;
	status = wgsl_uniform_expression(run, nodes[node].a, flow, after);
	if (status != 0)
		return status;
	status = wgsl_uniform_arrive(run, run->breaks);
	if (status != 0)
		return status;

	/* Succeeded: the break if is in the graph. */
	return 0;
}

/* Walks one statement; the flow after it is the one before it, but for a block, a break if and a parting statement. */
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
		status = wgsl_uniform_block(run, node, flow, after);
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
		status = uniform_if(run, node, flow, after);
		break;
	case WGSL_NODE_SWITCH:
		status = uniform_switch(run, node, flow, after);
		break;
	case WGSL_NODE_LOOP:
	case WGSL_NODE_FOR:
	case WGSL_NODE_WHILE:
		status = uniform_loop(run, node, flow, after);
		break;
	case WGSL_NODE_BREAK:
		status = wgsl_uniform_arrive(run, run->breaks);
		break;
	case WGSL_NODE_CONTINUE:
		status = wgsl_uniform_arrive(run, run->continues);
		break;
	case WGSL_NODE_BREAK_IF:
		status = uniform_break_if(run, node, flow, after);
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
