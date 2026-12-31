/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The loops, the switches, the ways out of them and discard.
 *
 * Every turn of a loop first takes one from a count of the turns left, and the
 * loop is left when none is, so no shader runs for ever: a run of the shader
 * has 1,000,000 turns, shared by all its loops.  A loop that waits for the
 * workgroup, itself or in a function it calls, counts its own turns from
 * 1,000,000 each time it is entered, so that every invocation leaves it on the
 * same turn whatever the loops before it did.  A loop left this way goes on as
 * after a break.
 *
 * A return inside a loop writes the result, sets a flag of the function and
 * leaves that loop; after the loop the flag is looked at, and the return goes
 * on to the next loop out, or out of the function.  A switch is no loop, so a
 * return inside one leaves past it.
 *
 * discard sets a flag and the shader goes on, as a helper invocation does: the
 * writes of storage are skipped once it is set, and the end of main kills the
 * fragment.
 */

#include "wgsl/emit-internal.h"

#include "wgsl/names.h"

#include <errno.h>

/* The most turns the loops of one run take in all, or a loop that waits takes each time it is entered. */
#define FLOW_TURNS		1000000U

/* The control of a loop that asks for nothing. */
#define FLOW_CONTROL_NONE	0U

/* The words of an OpSwitch before its cases, and the words of each case: its value and its label. */
#define FLOW_SWITCH_BEFORE	2U
#define FLOW_SWITCH_CASE	2U

/* The parts of a loop, a for or a while, each of which may be missing but the body. */
struct flow_parts {
	uint32_t start;			/* the for's first statement, which runs once */
	uint32_t condition;		/* the value looked at before each turn */
	uint32_t body;			/* the BLOCK */
	uint32_t update;		/* the for's statement at the end of each turn */
	uint32_t continuing;		/* the continuing BLOCK */
};

static void flow_parts_of(const struct wgsl_emitter *emitter, uint32_t node, struct flow_parts *parts);
static uint32_t flow_counter(struct wgsl_emitter *emitter, uint32_t node);
static void flow_turn(struct wgsl_emitter *emitter, uint32_t counter, uint32_t leave, uint32_t go);
static void flow_latch(struct wgsl_emitter *emitter, const struct flow_parts *parts, uint32_t header, uint32_t leave);
static void flow_returned(struct wgsl_emitter *emitter, uint32_t node);
static const struct wgsl_target *flow_loop_of_function(const struct wgsl_emitter *emitter);
static int flow_returns_in_loop(const struct wgsl_emitter *emitter, uint32_t node);
static int flow_discards(struct wgsl_emitter *emitter);
static int flow_has_discard(const struct wgsl_emitter *emitter, const struct wgsl_declared *declared);

/*
 * Makes what the flags of the whole run need at the start of main: the flag of
 * discard, when a discard can be reached from the entry point.
 */
void
wgsl_emit_flow_start(
	struct wgsl_emitter *emitter)
{
	uint32_t type_id;
	uint32_t no;
	int discards;

	/* A shader that never discards has nothing to guard. */
	discards = flow_discards(emitter);
	if (discards == 0)
		return;

	/* The flag starts false. */
	type_id = wgsl_emit_type(emitter, WGSL_TYPE_BOOL, WGSL_FORM_VALUE);
	no = wgsl_emit_bool(emitter, 0);
	emitter->discarded = wgsl_emit_local(emitter, type_id, no);
}

/*
 * Kills a fragment that discarded, at the end of main before its outputs.
 */
void
wgsl_emit_kill(
	struct wgsl_emitter *emitter)
{
	uint32_t type_id;
	uint32_t discarded;
	uint32_t kill;
	uint32_t live;

	/* Without a discard nothing is killed. */
	if (emitter->discarded == 0U)
		return;

	/* Kills where the flag is set, and goes on where it is not. */
	type_id = wgsl_emit_type(emitter, WGSL_TYPE_BOOL, WGSL_FORM_VALUE);
	discarded = wgsl_emit_op(emitter, SPV_OP_LOAD, type_id, &emitter->discarded, 1U);
	kill = glsl_module_id(&emitter->module);
	live = glsl_module_id(&emitter->module);
	wgsl_emit_merge(emitter, live);
	wgsl_emit_fork(emitter, discarded, kill, live);
	wgsl_emit_block(emitter, kill);
	wgsl_emit_void(emitter, SPV_OP_KILL, NULL, 0U);
	emitter->block_open = 0U;
	wgsl_emit_block(emitter, live);
}

/*
 * Sets the flag of discard; the invocation goes on as a helper.
 */
void
wgsl_emit_discard(
	struct wgsl_emitter *emitter)
{
	uint32_t operands[2];

	/* A discard reached from the entry point made the flag. */
	if (emitter->discarded == 0U)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);

	/* The flag says this invocation writes nothing more. */
	operands[0] = emitter->discarded;
	operands[1] = wgsl_emit_bool(emitter, 1);
	wgsl_emit_void(emitter, SPV_OP_STORE, operands, 2U);
}

/*
 * Begins the part that a discarded invocation skips, for a write others can
 * see; gives the block where the paths meet, or 0 when the shader never
 * discards and nothing is guarded.
 */
uint32_t
wgsl_emit_guard(
	struct wgsl_emitter *emitter)
{
	uint32_t type_id;
	uint32_t discarded;
	uint32_t live;
	uint32_t merge;

	/* Without a discard every invocation writes. */
	if (emitter->discarded == 0U)
		return 0U;

	/* The write is where the flag is not set. */
	type_id = wgsl_emit_type(emitter, WGSL_TYPE_BOOL, WGSL_FORM_VALUE);
	discarded = wgsl_emit_op(emitter, SPV_OP_LOAD, type_id, &emitter->discarded, 1U);
	live = glsl_module_id(&emitter->module);
	merge = glsl_module_id(&emitter->module);
	wgsl_emit_merge(emitter, merge);
	wgsl_emit_fork(emitter, discarded, merge, live);
	wgsl_emit_block(emitter, live);

	/* Succeeded: what wgsl_emit_guard_end takes. */
	return merge;
}

/*
 * Ends the part wgsl_emit_guard began; a merge of 0 guards nothing.
 */
void
wgsl_emit_guard_end(
	struct wgsl_emitter *emitter,
	uint32_t merge)
{
	/* Nothing was begun. */
	if (merge == 0U)
		return;

	/* The written path meets the skipped one. */
	wgsl_emit_branch(emitter, merge);
	wgsl_emit_block(emitter, merge);
}

/*
 * Makes the flag a frame needs to carry a return out of its loops, when the
 * function returns from inside one, and clears it for this call.
 */
void
wgsl_emit_frame_returned(
	struct wgsl_emitter *emitter,
	struct wgsl_frame *frame)
{
	const struct wgsl_node *nodes;
	uint32_t operands[2];
	uint32_t type_id;
	int inside;

	/* Only a return inside a loop needs the flag. */
	nodes = emitter->tree->nodes;
	inside = flow_returns_in_loop(emitter, nodes[frame->function].c);
	if (inside == 0)
		return;

	/* A function written again starts with it false. */
	type_id = wgsl_emit_type(emitter, WGSL_TYPE_BOOL, WGSL_FORM_VALUE);
	frame->returned = wgsl_emit_local(emitter, type_id, 0U);
	operands[0] = frame->returned;
	operands[1] = wgsl_emit_bool(emitter, 0);
	wgsl_emit_void(emitter, SPV_OP_STORE, operands, 2U);
}

/*
 * Leaves the function for an early return, whose result is stored already:
 * straight out, or out of the innermost loop with the flag set.
 */
void
wgsl_emit_return(
	struct wgsl_emitter *emitter)
{
	const struct wgsl_target *loop;
	struct wgsl_frame *frame;
	uint32_t operands[2];

	/* Outside every loop of the function the return leaves it at once. */
	frame = emitter->frame;
	loop = flow_loop_of_function(emitter);
	if (loop == NULL) {
		wgsl_emit_branch(emitter, frame->leave);
		return;
	}

	/* The frame made the flag for every return inside a loop. */
	if (frame->returned == 0U)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);

	/* The flag carries the return on after the loop. */
	operands[0] = frame->returned;
	operands[1] = wgsl_emit_bool(emitter, 1);
	wgsl_emit_void(emitter, SPV_OP_STORE, operands, 2U);
	wgsl_emit_branch(emitter, loop->leave);
}

/*
 * Writes a loop, a for or a while: the start once, then a structured loop whose
 * header counts the turn and looks at the condition, the body, and the
 * continuing statements, which the continue goes to.
 */
void
wgsl_emit_loop(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	struct flow_parts parts;
	struct wgsl_target target;
	const struct wgsl_node *nodes;
	union wgsl_slot slot;
	uint32_t operands[3];
	uint32_t number;
	uint32_t counter;
	uint32_t header;
	uint32_t check;
	uint32_t go;
	uint32_t body;
	uint32_t again;
	uint32_t leave;
	uint32_t value;

	/* The for's start runs once, before the loop. */
	nodes = emitter->tree->nodes;
	flow_parts_of(emitter, node, &parts);
	if (parts.start != 0U)
		wgsl_emit_statements(emitter, parts.start);

	/* A condition the check worked out either never lets the loop run or need not be looked at. */
	if (parts.condition != 0U) {
		number = emitter->checked->node_constants[parts.condition];
		if (number != 0U) {
			slot = wgsl_value_slot(&emitter->checked->values, number, 0U);
			if (slot.integer == 0)
				return;
			parts.condition = 0U;
		}
	}

	/* The count of turns this loop takes from. */
	counter = flow_counter(emitter, node);

	/* The header, which says where the loop ends and where a continue goes. */
	header = glsl_module_id(&emitter->module);
	check = glsl_module_id(&emitter->module);
	go = glsl_module_id(&emitter->module);
	again = glsl_module_id(&emitter->module);
	leave = glsl_module_id(&emitter->module);
	wgsl_emit_branch(emitter, header);
	wgsl_emit_block(emitter, header);
	operands[0] = leave;
	operands[1] = again;
	operands[2] = FLOW_CONTROL_NONE;
	wgsl_emit_void(emitter, SPV_OP_LOOP_MERGE, operands, 3U);
	wgsl_emit_branch(emitter, check);

	/* A turn is taken from the count, or the loop is left. */
	wgsl_emit_block(emitter, check);
	flow_turn(emitter, counter, leave, go);

	/* The condition, when the loop has one. */
	if (parts.condition != 0U) {
		value = wgsl_emit_value(emitter, parts.condition);
		body = glsl_module_id(&emitter->module);
		wgsl_emit_fork(emitter, value, body, leave);
		wgsl_emit_block(emitter, body);
	}

	/* The body, its break and continue being this loop's. */
	target.outer = emitter->target;
	target.leave = leave;
	target.again = again;
	emitter->target = &target;
	wgsl_emit_statements(emitter, nodes[parts.body].a);
	if (emitter->block_open != 0U)
		wgsl_emit_branch(emitter, again);

	/* The end of each turn, then back to the header. */
	wgsl_emit_block(emitter, again);
	flow_latch(emitter, &parts, header, leave);
	emitter->target = target.outer;

	/* After the loop, a return that left it goes on out. */
	wgsl_emit_block(emitter, leave);
	flow_returned(emitter, node);
}

/*
 * Writes a switch: an OpSwitch with one block for each case, the case that is
 * the default also taking every value no case names.  A case does not fall
 * into the next; break leaves the switch.
 */
void
wgsl_emit_switch(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	const struct wgsl_node *nodes;
	struct wgsl_target target;
	union wgsl_slot slot;
	uint32_t *operands;
	uint32_t *labels;
	uint32_t selector;
	uint32_t body;
	uint32_t clause;
	uint32_t value;
	uint32_t number;
	uint32_t merge;
	uint32_t label;
	uint32_t clauses;
	uint32_t values;
	uint32_t count;
	uint32_t index;

	/* The value switched on. */
	nodes = emitter->tree->nodes;
	selector = wgsl_emit_value(emitter, nodes[node].a);

	/* How many cases there are, and how many values they name. */
	body = nodes[node].b;
	clauses = 0U;
	values = 0U;
	for (clause = nodes[body].a; clause != 0U; clause = nodes[clause].next) {
		clauses++;
		for (value = nodes[clause].a; value != 0U; value = nodes[value].next) {
			if (nodes[value].kind != WGSL_NODE_DEFAULT)
				values++;
		}
	}

	/* One label for each case, and the words of the OpSwitch: the value, the default, then each value and its label. */
	labels = glsl_alloc(&emitter->arena, ((size_t)clauses + 1U) * sizeof(*labels));
	operands = glsl_alloc(&emitter->arena, (FLOW_SWITCH_BEFORE + (size_t)values * FLOW_SWITCH_CASE) * sizeof(*operands));
	merge = glsl_module_id(&emitter->module);
	operands[0] = selector;
	operands[1] = merge;
	count = FLOW_SWITCH_BEFORE;
	index = 0U;
	for (clause = nodes[body].a; clause != 0U; clause = nodes[clause].next) {
		label = glsl_module_id(&emitter->module);
		labels[index] = label;
		index++;
		for (value = nodes[clause].a; value != 0U; value = nodes[value].next) {
			if (nodes[value].kind == WGSL_NODE_DEFAULT) {
				operands[1] = label;
				continue;
			}

			/* A value is written by its bits, those of an i32 or a u32. */
			number = emitter->checked->node_constants[value];
			if (number == 0U)
				wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);
			slot = wgsl_value_slot(&emitter->checked->values, number, 0U);
			operands[count] = (uint32_t)slot.integer;
			operands[count + 1U] = label;
			count += FLOW_SWITCH_CASE;
		}
	}

	/* The paths meet after the switch. */
	wgsl_emit_merge(emitter, merge);
	wgsl_emit_void(emitter, SPV_OP_SWITCH, operands, count);
	emitter->block_open = 0U;

	/* Each case, a break inside it leaving the switch. */
	target.outer = emitter->target;
	target.leave = merge;
	target.again = 0U;
	emitter->target = &target;
	index = 0U;
	for (clause = nodes[body].a; clause != 0U; clause = nodes[clause].next) {
		wgsl_emit_block(emitter, labels[index]);
		index++;
		wgsl_emit_statements(emitter, nodes[nodes[clause].b].a);
		if (emitter->block_open != 0U)
			wgsl_emit_branch(emitter, merge);
	}
	emitter->target = target.outer;

	/* What follows the switch. */
	wgsl_emit_block(emitter, merge);
}

/*
 * Leaves the innermost loop or switch.
 */
void
wgsl_emit_break(
	struct wgsl_emitter *emitter)
{
	/* The check lets a break stand only where there is one. */
	if (emitter->target == NULL)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);
	wgsl_emit_branch(emitter, emitter->target->leave);
}

/*
 * Goes to the end of the turn of the innermost loop, past any switch.
 */
void
wgsl_emit_continue(
	struct wgsl_emitter *emitter)
{
	const struct wgsl_target *target;

	/* The innermost loop or switch that is a loop. */
	target = emitter->target;
	while (target != NULL && target->again == 0U)
		target = target->outer;

	/* The check lets a continue stand only inside a loop. */
	if (target == NULL)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);
	wgsl_emit_branch(emitter, target->again);
}

/* The parts of a loop, a for or a while. */
static void
flow_parts_of(
	const struct wgsl_emitter *emitter,
	uint32_t node,
	struct flow_parts *parts)
{
	const struct wgsl_node *loop;

	/* Each kind keeps them in its own places. */
	loop = &emitter->tree->nodes[node];
	parts->start = 0U;
	parts->condition = 0U;
	parts->update = 0U;
	parts->continuing = 0U;
	switch (loop->kind) {
	case WGSL_NODE_FOR:
		parts->start = loop->a;
		parts->condition = loop->b;
		parts->update = loop->c;
		parts->body = loop->d;
		break;
	case WGSL_NODE_WHILE:
		parts->condition = loop->a;
		parts->body = loop->b;
		break;
	default:
		parts->body = loop->a;
		parts->continuing = loop->b;
		break;
	}
}

/*
 * The variable of the turns a loop takes from: the one of the whole run, or
 * for a loop that waits one of its own, set each time it is entered.
 */
static uint32_t
flow_counter(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	uint32_t operands[2];
	uint32_t type_id;
	uint32_t full;
	uint32_t counter;

	/* A count starts full. */
	type_id = wgsl_emit_type(emitter, WGSL_TYPE_U32, WGSL_FORM_VALUE);
	full = wgsl_emit_uint(emitter, FLOW_TURNS);

	/* A loop that waits for the workgroup must give every invocation the same turns. */
	if ((emitter->effects[node] & WGSL_EFFECT_BARRIER) != 0U) {
		counter = wgsl_emit_local(emitter, type_id, 0U);
		operands[0] = counter;
		operands[1] = full;
		wgsl_emit_void(emitter, SPV_OP_STORE, operands, 2U);
		return counter;
	}

	/* The run's count, made with its value the first time. */
	if (emitter->budget == 0U)
		emitter->budget = wgsl_emit_local(emitter, type_id, full);

	/* Succeeded: the run's count. */
	return emitter->budget;
}

/* Takes one turn from a count and goes on, or leaves the loop when none is left. */
static void
flow_turn(
	struct wgsl_emitter *emitter,
	uint32_t counter,
	uint32_t leave,
	uint32_t go)
{
	uint32_t operands[2];
	uint32_t type_id;
	uint32_t bool_id;
	uint32_t left;
	uint32_t spent;
	uint32_t less;

	/* Leaves when no turn is left. */
	type_id = wgsl_emit_type(emitter, WGSL_TYPE_U32, WGSL_FORM_VALUE);
	bool_id = wgsl_emit_type(emitter, WGSL_TYPE_BOOL, WGSL_FORM_VALUE);
	left = wgsl_emit_op(emitter, SPV_OP_LOAD, type_id, &counter, 1U);
	operands[0] = left;
	operands[1] = wgsl_emit_uint(emitter, 0U);
	spent = wgsl_emit_op(emitter, SPV_OP_I_EQUAL, bool_id, operands, 2U);
	wgsl_emit_fork(emitter, spent, leave, go);

	/* Otherwise this turn is one fewer left. */
	wgsl_emit_block(emitter, go);
	operands[0] = left;
	operands[1] = wgsl_emit_uint(emitter, 1U);
	less = wgsl_emit_op(emitter, SPV_OP_I_SUB, type_id, operands, 2U);
	operands[0] = counter;
	operands[1] = less;
	wgsl_emit_void(emitter, SPV_OP_STORE, operands, 2U);
}

/*
 * Writes the statements at the end of each turn, the for's update or the
 * continuing block, and the way back to the header, or out on a break if.
 */
static void
flow_latch(
	struct wgsl_emitter *emitter,
	const struct flow_parts *parts,
	uint32_t header,
	uint32_t leave)
{
	const struct wgsl_node *nodes;
	uint32_t statement;
	uint32_t condition;
	uint32_t value;

	/* The for's update. */
	nodes = emitter->tree->nodes;
	if (parts->update != 0U)
		wgsl_emit_statements(emitter, parts->update);

	/* The continuing block, and the break if that may end it. */
	condition = 0U;
	if (parts->continuing != 0U) {
		wgsl_emit_statements(emitter, nodes[parts->continuing].a);
		for (statement = nodes[parts->continuing].a; statement != 0U; statement = nodes[statement].next) {
			if (nodes[statement].kind == WGSL_NODE_BREAK_IF)
				condition = nodes[statement].a;
		}
	}

	/* Back to the header, or out when the break if says so. */
	if (condition == 0U) {
		wgsl_emit_branch(emitter, header);
		return;
	}
	value = wgsl_emit_value(emitter, condition);
	wgsl_emit_fork(emitter, value, leave, header);
}

/*
 * After a loop that a return may have left: goes on to the next loop out, or
 * out of the function, when the flag says it did.
 */
static void
flow_returned(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	const struct wgsl_target *loop;
	struct wgsl_frame *frame;
	uint32_t type_id;
	uint32_t returned;
	uint32_t out;
	uint32_t on;
	uint32_t where;

	/* A loop with no return inside goes straight on. */
	frame = emitter->frame;
	if ((emitter->validated->flows[node] & WGSL_FLOW_RETURN) == 0U)
		return;
	if (frame->returned == 0U)
		return;

	/* Where the return goes from here. */
	loop = flow_loop_of_function(emitter);
	where = frame->leave;
	if (loop != NULL)
		where = loop->leave;

	/* Looks at the flag. */
	type_id = wgsl_emit_type(emitter, WGSL_TYPE_BOOL, WGSL_FORM_VALUE);
	returned = wgsl_emit_op(emitter, SPV_OP_LOAD, type_id, &frame->returned, 1U);
	out = glsl_module_id(&emitter->module);
	on = glsl_module_id(&emitter->module);
	wgsl_emit_merge(emitter, on);
	wgsl_emit_fork(emitter, returned, out, on);
	wgsl_emit_block(emitter, out);
	wgsl_emit_branch(emitter, where);
	wgsl_emit_block(emitter, on);
}

/* The innermost loop of the function being written, past its switches, or NULL. */
static const struct wgsl_target *
flow_loop_of_function(
	const struct wgsl_emitter *emitter)
{
	const struct wgsl_target *target;

	/* What was open at the call belongs to the caller. */
	for (target = emitter->target; target != emitter->frame->target; target = target->outer) {
		if (target->again != 0U)
			return target;
	}

	/* None. */
	return NULL;
}

/* Whether a statement holds a loop that a return leaves. */
static int
flow_returns_in_loop(
	const struct wgsl_emitter *emitter,
	uint32_t node)
{
	const struct wgsl_node *nodes;
	const struct wgsl_node *statement;
	uint32_t part;
	int inside;

	/* A loop says so by the ways it can end; the statements around one are looked into. */
	nodes = emitter->tree->nodes;
	statement = &nodes[node];
	switch (statement->kind) {
	case WGSL_NODE_LOOP:
	case WGSL_NODE_FOR:
	case WGSL_NODE_WHILE:
		if ((emitter->validated->flows[node] & WGSL_FLOW_RETURN) != 0U)
			return 1;
		break;
	case WGSL_NODE_BLOCK:
		for (part = statement->a; part != 0U; part = nodes[part].next) {
			inside = flow_returns_in_loop(emitter, part);
			if (inside != 0)
				return 1;
		}
		break;
	case WGSL_NODE_IF:
		for (part = statement->a; part != 0U; part = nodes[part].next) {
			inside = flow_returns_in_loop(emitter, nodes[part].b);
			if (inside != 0)
				return 1;
		}
		break;
	case WGSL_NODE_SWITCH:
		for (part = nodes[statement->b].a; part != 0U; part = nodes[part].next) {
			inside = flow_returns_in_loop(emitter, nodes[part].b);
			if (inside != 0)
				return 1;
		}
		break;
	default:
		break;
	}

	/* None. */
	return 0;
}

/*
 * Whether a discard can be reached from the entry point.  A function is listed
 * before the functions that call it (names.order), so one walk down from the
 * entry point's place meets every function it reaches.
 */
static int
flow_discards(
	struct wgsl_emitter *emitter)
{
	const struct wgsl_names *names;
	const struct wgsl_run *run;
	const uint32_t *named;
	uint8_t *reached;
	uint32_t place;
	uint32_t index;
	int discards;

	/* Only a fragment shader discards. */
	if (emitter->request->entry->shader != WGSL_SHADER_FRAGMENT)
		return 0;

	/* The entry point is reached. */
	names = &emitter->checked->names;
	reached = glsl_alloc(&emitter->arena, (size_t)names->order_count + 1U);
	place = emitter->validated->positions[emitter->request->entry->function] - 1U;
	reached[place] = 1U;

	/* Each declaration reached, from the entry point down, marks what it names. */
	for (;;) {
		if (reached[place] != 0U) {
			discards = flow_has_discard(emitter, &names->order[place]);
			if (discards != 0)
				return 1;
			run = &emitter->validated->use_runs[place];
			for (index = 0U; index < run->count; index++) {
				named = wb_vector_at(&emitter->validated->uses, (size_t)run->first + index);
				reached[emitter->validated->positions[*named] - 1U] = 1U;
			}
		}
		if (place == 0U)
			break;
		place--;
	}

	/* None. */
	return 0;
}

/* Whether a declaration is a function with a discard in it. */
static int
flow_has_discard(
	const struct wgsl_emitter *emitter,
	const struct wgsl_declared *declared)
{
	uint32_t node;

	/* Only a function has statements. */
	if (emitter->tree->nodes[declared->node].kind != WGSL_NODE_FUNCTION)
		return 0;

	/* Every node of its declaration. */
	for (node = declared->start; node <= declared->node; node++) {
		if (emitter->tree->nodes[node].kind == WGSL_NODE_DISCARD)
			return 1;
	}

	/* None. */
	return 0;
}
