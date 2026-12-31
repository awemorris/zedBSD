/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * How the statements of a WGSL function can end (the behaviour analysis of the
 * language, 9.7), where break, continue and return may stand, and the list of
 * the entry points.
 *
 * One walk down the nesting of the statements does both: what a statement may
 * stand in comes down with it, and the set of ways it can end comes back up.
 * The statements recurse only through blocks, whose depth the parser bounds; a
 * chain of "else if" and the cases of a switch are lists, walked by loops.
 *
 * A statement that follows one that cannot go on is checked all the same.
 */

#include "wgsl/validate-internal.h"

#include <errno.h>
#include <string.h>

/* The texts of the refusals. */
#define FLOW_NO_VALUE		"a way through this function returns no value"
#define FLOW_NEVER_ENDS		"this loop never ends"
#define FLOW_BREAK_OUTSIDE	"a break must be in a loop or a switch"
#define FLOW_BREAK_LEAVES	"a break cannot leave a continuing block"
#define FLOW_CONTINUE_OUTSIDE	"a continue must be in a loop"
#define FLOW_CONTINUE_LEAVES	"a continue cannot leave a continuing block"
#define FLOW_RETURN_CONTINUING	"a return cannot be in a continuing block"
#define FLOW_PASSES		"a continue passes over a declaration the continuing block uses"
#define FLOW_DEFAULTS		"a switch must have one default"

/* The ways a statement can end, as the number of bits of a set. */
#define FLOW_WAYS		4U

/* Where a statement stands: what the statements around it allow. */
struct flow_place {
	uint32_t loop;			/* the loop a continue goes to, or 0 */
	uint32_t *first_continue;	/* where that loop notes its first continue, or NULL */
	uint8_t breakable;		/* whether a break has somewhere to go */
	uint8_t break_leaves;		/* whether that break would leave a continuing block */
	uint8_t continue_leaves;	/* whether that continue would leave one */
	uint8_t in_continuing;		/* whether this is inside any continuing block */
};

static int flow_function(struct wgsl_validator *validator, uint32_t node);
static int flow_entry(struct wgsl_validator *validator, uint32_t node);
static int flow_block(struct wgsl_validator *validator, uint32_t block, const struct flow_place *place);
static int flow_statement(struct wgsl_validator *validator, uint32_t node, const struct flow_place *place);
static int flow_if(struct wgsl_validator *validator, uint32_t node, const struct flow_place *place);
static void flow_count(uint32_t *counts, uint8_t set, int add);
static int flow_switch(struct wgsl_validator *validator, uint32_t node, const struct flow_place *place);
static int flow_defaults(struct wgsl_validator *validator, uint32_t node);
static int flow_loop(struct wgsl_validator *validator, uint32_t node, const struct flow_place *place);
static int flow_passed(struct wgsl_validator *validator, uint32_t first, uint32_t last, uint32_t continuing);
static int flow_for(struct wgsl_validator *validator, uint32_t node, const struct flow_place *place);
static int flow_while(struct wgsl_validator *validator, uint32_t node, const struct flow_place *place);
static int flow_loop_end(struct wgsl_validator *validator, uint32_t node, uint8_t body, uint8_t continuing);
static int flow_break(struct wgsl_validator *validator, uint32_t node, const struct flow_place *place);
static int flow_continue(struct wgsl_validator *validator, uint32_t node, const struct flow_place *place);
static int flow_return(struct wgsl_validator *validator, uint32_t node, const struct flow_place *place);

/*
 * Works out how the statements of every function can end, refusing those that
 * stand where they may not, and lists the entry points.
 */
int
wgsl_flow_validate(
	struct wgsl_validator *validator)
{
	const struct wgsl_node *nodes;
	uint32_t node;
	int status;

	/* The declarations of the module are in the order of the source. */
	nodes = validator->module->nodes;
	for (node = nodes[validator->module->root].b; node != 0U; node = nodes[node].next) {
		if (nodes[node].kind != WGSL_NODE_FUNCTION)
			continue;

		/* Lists it when it is an entry point. */
		status = flow_entry(validator, node);
		if (status != 0)
			return status;

		/* Walks its body. */
		status = flow_function(validator, node);
		if (status != 0)
			return status;
	}

	/* Succeeded: every body ends as it may. */
	return 0;
}

/* Walks the body of one function and judges how it ends against its result. */
static int
flow_function(
	struct wgsl_validator *validator,
	uint32_t node)
{
	const struct wgsl_node *function;
	struct flow_place place;
	uint8_t *flows;
	int status;

	/* A body stands in no loop, switch or continuing block. */
	function = &validator->module->nodes[node];
	memset(&place, 0, sizeof(place));
	status = flow_block(validator, function->c, &place);
	if (status != 0)
		return status;

	/* The function is told to end as its body does. */
	flows = validator->validated->flows;
	flows[node] = flows[function->c];

	/* A function that returns a value returns on every way. */
	if (function->b != 0U && flows[node] != WGSL_FLOW_RETURN) {
		status = wgsl_validate_refuse_token(validator, function->token, FLOW_NO_VALUE);
		return status;
	}

	/* Succeeded: the body ends as the function needs. */
	return 0;
}

/* Adds a function with a stage attribute to the entry points, with the arguments of its workgroup_size. */
static int
flow_entry(
	struct wgsl_validator *validator,
	uint32_t node)
{
	const struct wgsl_node *nodes;
	struct wgsl_entry entry;
	uint32_t attribute;
	uint32_t argument;
	uint32_t index;
	uint32_t shader;
	int status;

	/* The first stage attribute names the stage; a second one is refused later. */
	nodes = validator->module->nodes;
	memset(&entry, 0, sizeof(entry));
	entry.function = node;
	shader = WGSL_SHADER_COUNT;
	for (attribute = nodes[node].attributes; attribute != 0U; attribute = nodes[attribute].next) {
		if (shader == WGSL_SHADER_COUNT) {
			if (nodes[attribute].detail == WGSL_ATTRIBUTE_VERTEX)
				shader = WGSL_SHADER_VERTEX;
			else if (nodes[attribute].detail == WGSL_ATTRIBUTE_FRAGMENT)
				shader = WGSL_SHADER_FRAGMENT;
			else if (nodes[attribute].detail == WGSL_ATTRIBUTE_COMPUTE)
				shader = WGSL_SHADER_COMPUTE;
		}

		/* Keeps the arguments of workgroup_size. */
		if (nodes[attribute].detail != WGSL_ATTRIBUTE_WORKGROUP_SIZE)
			continue;
		index = 0;
		for (argument = nodes[attribute].a; argument != 0U && index < 3U; argument = nodes[argument].next) {
			entry.size[index] = argument;
			index++;
		}
	}

	/* A function without a stage is no entry point. */
	if (shader == WGSL_SHADER_COUNT)
		return 0;

	/* Lists the entry point. */
	entry.shader = shader;
	status = wb_vector_push(&validator->validated->entries, &entry);
	if (status != 0)
		return status;

	/* Succeeded: the entry point is listed. */
	return 0;
}

/*
 * Walks the statements of a block in order.  A block can go on until one of
 * its statements cannot; what follows adds nothing to the set.
 */
static int
flow_block(
	struct wgsl_validator *validator,
	uint32_t block,
	const struct flow_place *place)
{
	const struct wgsl_node *nodes;
	uint8_t *flows;
	uint32_t statement;
	uint32_t set;
	int status;

	/* An empty block goes on. */
	nodes = validator->module->nodes;
	flows = validator->validated->flows;
	set = WGSL_FLOW_NEXT;
	for (statement = nodes[block].a; statement != 0U; statement = nodes[statement].next) {
		status = flow_statement(validator, statement, place);
		if (status != 0)
			return status;

		/* Only a statement that can be reached joins the set. */
		if ((set & WGSL_FLOW_NEXT) != 0U)
			set = (set & ~WGSL_FLOW_NEXT) | flows[statement];
	}
	flows[block] = (uint8_t)set;

	/* Succeeded: the block's ways are known. */
	return 0;
}

/* Works out the ways one statement can end. */
static int
flow_statement(
	struct wgsl_validator *validator,
	uint32_t node,
	const struct flow_place *place)
{
	uint8_t *flows;
	int status;

	/* Each kind of statement ends its own way; the simple ones only go on. */
	flows = validator->validated->flows;
	status = 0;
	switch (validator->module->nodes[node].kind) {
	case WGSL_NODE_BLOCK:
		status = flow_block(validator, node, place);
		break;
	case WGSL_NODE_IF:
		status = flow_if(validator, node, place);
		break;
	case WGSL_NODE_SWITCH:
		status = flow_switch(validator, node, place);
		break;
	case WGSL_NODE_LOOP:
		status = flow_loop(validator, node, place);
		break;
	case WGSL_NODE_FOR:
		status = flow_for(validator, node, place);
		break;
	case WGSL_NODE_WHILE:
		status = flow_while(validator, node, place);
		break;
	case WGSL_NODE_BREAK:
		status = flow_break(validator, node, place);
		break;
	case WGSL_NODE_CONTINUE:
		status = flow_continue(validator, node, place);
		break;
	case WGSL_NODE_RETURN:
		status = flow_return(validator, node, place);
		break;
	case WGSL_NODE_BREAK_IF:
		/* The parser lets one stand only at the end of a continuing block. */
		flows[node] = (uint8_t)(WGSL_FLOW_BREAK | WGSL_FLOW_NEXT);
		break;
	default:
		flows[node] = (uint8_t)WGSL_FLOW_NEXT;
		break;
	}
	if (status != 0)
		return status;

	/* Succeeded: the statement's ways are known. */
	return 0;
}

/*
 * An if ends as any of its branches does, and goes on when it has no else.
 * Each BRANCH is told the ways of itself and all the branches after it, which
 * is how the nested if it stands for would end.
 */
static int
flow_if(
	struct wgsl_validator *validator,
	uint32_t node,
	const struct flow_place *place)
{
	const struct wgsl_node *nodes;
	uint8_t *flows;
	uint32_t counts[FLOW_WAYS];
	uint32_t branch;
	uint32_t block;
	uint32_t set;
	uint32_t way;
	int has_else;
	int status;

	/* Walks every block, counting the branches that end each way. */
	nodes = validator->module->nodes;
	flows = validator->validated->flows;
	memset(counts, 0, sizeof(counts));
	has_else = 0;
	for (branch = nodes[node].a; branch != 0U; branch = nodes[branch].next) {
		block = nodes[branch].b;
		status = flow_block(validator, block, place);
		if (status != 0)
			return status;
		flow_count(counts, flows[block], 1);
		if (nodes[branch].a == 0U)
			has_else = 1;
	}

	/* Going forward, each branch takes the ways still counted, then gives up its own. */
	for (branch = nodes[node].a; branch != 0U; branch = nodes[branch].next) {
		/* The ways of the branches from here on. */
		set = 0;
		for (way = 0; way < FLOW_WAYS; way++) {
			if (counts[way] != 0U)
				set |= 1U << way;
		}
		if (has_else == 0)
			set |= WGSL_FLOW_NEXT;
		flows[branch] = (uint8_t)set;
		flow_count(counts, flows[nodes[branch].b], -1);
	}
	flows[node] = flows[nodes[node].a];

	/* Succeeded: the if's ways are known. */
	return 0;
}

/* Adds or takes away one set of ways from the number of blocks that end each way. */
static void
flow_count(
	uint32_t *counts,
	uint8_t set,
	int add)
{
	uint32_t way;

	/* Each way in the set counts one block more, or one fewer. */
	for (way = 0; way < FLOW_WAYS; way++) {
		if ((set & (1U << way)) == 0U)
			continue;
		if (add > 0)
			counts[way]++;
		else
			counts[way]--;
	}
}

/* A switch ends as its cases do, except that a break of them goes on after it. */
static int
flow_switch(
	struct wgsl_validator *validator,
	uint32_t node,
	const struct flow_place *place)
{
	const struct wgsl_node *nodes;
	struct flow_place inside;
	uint8_t *flows;
	uint32_t body;
	uint32_t item;
	uint32_t block;
	uint32_t set;
	int status;

	/* Exactly one clause is the default. */
	status = flow_defaults(validator, node);
	if (status != 0)
		return status;

	/* A break inside leaves the switch; a continue still goes to the loop around it. */
	inside = *place;
	inside.breakable = 1;
	inside.break_leaves = 0;

	/* Walks every case. */
	nodes = validator->module->nodes;
	flows = validator->validated->flows;
	body = nodes[node].b;
	set = 0;
	for (item = nodes[body].a; item != 0U; item = nodes[item].next) {
		block = nodes[item].b;
		status = flow_block(validator, block, &inside);
		if (status != 0)
			return status;
		flows[item] = flows[block];
		set |= flows[item];
	}
	flows[body] = (uint8_t)set;

	/* The switch takes the breaks. */
	if ((set & WGSL_FLOW_BREAK) != 0U)
		set = (set & ~WGSL_FLOW_BREAK) | WGSL_FLOW_NEXT;
	flows[node] = (uint8_t)set;

	/* Succeeded: the switch's ways are known. */
	return 0;
}

/* Refuses a switch with no default, at the switch, or with two, at the second. */
static int
flow_defaults(
	struct wgsl_validator *validator,
	uint32_t node)
{
	const struct wgsl_node *nodes;
	uint32_t item;
	uint32_t selector;
	uint32_t body;
	int found;
	int status;

	/* Looks at every value of every clause. */
	nodes = validator->module->nodes;
	body = nodes[node].b;
	found = 0;
	for (item = nodes[body].a; item != 0U; item = nodes[item].next) {
		for (selector = nodes[item].a; selector != 0U; selector = nodes[selector].next) {
			if (nodes[selector].kind != WGSL_NODE_DEFAULT)
				continue;
			if (found != 0) {
				status = wgsl_validate_refuse(validator, selector, FLOW_DEFAULTS);
				return status;
			}
			found = 1;
		}
	}

	/* No clause was the default. */
	if (found == 0) {
		status = wgsl_validate_refuse(validator, node, FLOW_DEFAULTS);
		return status;
	}

	/* Succeeded: there is one default. */
	return 0;
}

/*
 * A loop with its continuing block: the body, whose continue goes to the
 * continuing block, then that block, from which neither a continue nor a
 * return may leave.
 */
static int
flow_loop(
	struct wgsl_validator *validator,
	uint32_t node,
	const struct flow_place *place)
{
	const struct wgsl_node *nodes;
	struct flow_place inside;
	struct flow_place after;
	uint8_t *flows;
	uint32_t body;
	uint32_t continuing;
	uint32_t statement;
	uint32_t last;
	uint32_t first;
	uint8_t ways;
	int status;

	/* The body is where break and continue of this loop stand. */
	first = 0;
	inside = *place;
	inside.loop = node;
	inside.first_continue = &first;
	inside.breakable = 1;
	inside.break_leaves = 0;
	inside.continue_leaves = 0;
	nodes = validator->module->nodes;
	body = nodes[node].a;
	status = flow_block(validator, body, &inside);
	if (status != 0)
		return status;

	/* A loop without a continuing block is one with an empty one. */
	flows = validator->validated->flows;
	ways = (uint8_t)WGSL_FLOW_NEXT;
	continuing = nodes[node].b;
	if (continuing != 0U) {
		after = inside;
		after.break_leaves = 1;
		after.continue_leaves = 1;
		after.in_continuing = 1;
		status = flow_block(validator, continuing, &after);
		if (status != 0)
			return status;
		ways = flows[continuing];
	}

	/* A continue may not jump past a declaration the continuing block uses. */
	if (first != 0U && continuing != 0U) {
		last = 0;
		for (statement = nodes[body].a; statement != 0U; statement = nodes[statement].next)
			last = statement;
		status = flow_passed(validator, first, last, continuing);
		if (status != 0)
			return status;
	}

	/* The ways of the loop come from both blocks. */
	status = flow_loop_end(validator, node, flows[body], ways);
	if (status != 0)
		return status;

	/* Succeeded: the loop's ways are known. */
	return 0;
}

/*
 * Refuses, at the first continue, a name in the continuing block that denotes
 * a declaration of the body after that continue.  The nodes of the continuing
 * block are those after the body's last statement, up to the block itself.
 */
static int
flow_passed(
	struct wgsl_validator *validator,
	uint32_t first,
	uint32_t last,
	uint32_t continuing)
{
	const struct wgsl_node *nodes;
	uint32_t node;
	uint32_t target;
	int status;

	/* Loops inside loops look at the same nodes again, so the work is counted. */
	status = wgsl_validate_steps(validator, continuing - last);
	if (status != 0)
		return status;

	/* A declaration the continue jumps over is numbered after it and up to the body's last statement. */
	nodes = validator->module->nodes;
	for (node = last + 1U; node <= continuing; node++) {
		if (nodes[node].kind != WGSL_NODE_NAME)
			continue;
		target = validator->checked->names.targets[node];
		if (target > first && target <= last) {
			status = wgsl_validate_refuse(validator, first, FLOW_PASSES);
			return status;
		}
	}

	/* Succeeded: no declaration is passed over. */
	return 0;
}

/*
 * A for is a loop whose condition, when it has one, is a break at the top of
 * its body, and whose update is its continuing block.
 */
static int
flow_for(
	struct wgsl_validator *validator,
	uint32_t node,
	const struct flow_place *place)
{
	const struct wgsl_node *statement;
	struct flow_place inside;
	uint8_t *flows;
	uint32_t first;
	uint8_t body;
	int status;

	/* The start and the update are simple statements, which only go on. */
	statement = &validator->module->nodes[node];
	if (statement->a != 0U) {
		status = flow_statement(validator, statement->a, place);
		if (status != 0)
			return status;
	}
	if (statement->c != 0U) {
		status = flow_statement(validator, statement->c, place);
		if (status != 0)
			return status;
	}

	/* The block is the body of the loop. */
	first = 0;
	inside = *place;
	inside.loop = node;
	inside.first_continue = &first;
	inside.breakable = 1;
	inside.break_leaves = 0;
	inside.continue_leaves = 0;
	status = flow_block(validator, statement->d, &inside);
	if (status != 0)
		return status;

	/* A condition adds the break it stands for. */
	flows = validator->validated->flows;
	body = flows[statement->d];
	if (statement->b != 0U)
		body |= (uint8_t)WGSL_FLOW_BREAK;
	status = flow_loop_end(validator, node, body, (uint8_t)WGSL_FLOW_NEXT);
	if (status != 0)
		return status;

	/* Succeeded: the for's ways are known. */
	return 0;
}

/* A while is a loop that breaks when its condition is false. */
static int
flow_while(
	struct wgsl_validator *validator,
	uint32_t node,
	const struct flow_place *place)
{
	const struct wgsl_node *statement;
	struct flow_place inside;
	uint8_t *flows;
	uint32_t first;
	uint8_t body;
	int status;

	/* The block is the body of the loop. */
	statement = &validator->module->nodes[node];
	first = 0;
	inside = *place;
	inside.loop = node;
	inside.first_continue = &first;
	inside.breakable = 1;
	inside.break_leaves = 0;
	inside.continue_leaves = 0;
	status = flow_block(validator, statement->b, &inside);
	if (status != 0)
		return status;

	/* The condition adds the break it stands for. */
	flows = validator->validated->flows;
	body = (uint8_t)(flows[statement->b] | WGSL_FLOW_BREAK);
	status = flow_loop_end(validator, node, body, (uint8_t)WGSL_FLOW_NEXT);
	if (status != 0)
		return status;

	/* Succeeded: the while's ways are known. */
	return 0;
}

/*
 * The ways a loop can end, from those of its body and of its continuing block,
 * refusing a loop that can end in no way.
 */
static int
flow_loop_end(
	struct wgsl_validator *validator,
	uint32_t node,
	uint8_t body,
	uint8_t continuing)
{
	uint32_t both;
	uint32_t set;
	int status;

	/*
	 * A body that only returns makes the loop return.  Without a break the
	 * loop cannot go on; with one it does, and the loop takes the breaks.
	 */
	both = (uint32_t)body | continuing;
	if (body == WGSL_FLOW_RETURN)
		set = WGSL_FLOW_RETURN;
	else if ((both & WGSL_FLOW_BREAK) == 0U)
		set = both & ~(WGSL_FLOW_CONTINUE | WGSL_FLOW_NEXT);
	else
		set = (both | WGSL_FLOW_NEXT) & ~(WGSL_FLOW_BREAK | WGSL_FLOW_CONTINUE);

	/* Refuses a loop that never ends. */
	if (set == 0U) {
		status = wgsl_validate_refuse(validator, node, FLOW_NEVER_ENDS);
		return status;
	}
	validator->validated->flows[node] = (uint8_t)set;

	/* Succeeded: the loop ends some way. */
	return 0;
}

/* A break leaves the loop or switch it is in, but never a continuing block. */
static int
flow_break(
	struct wgsl_validator *validator,
	uint32_t node,
	const struct flow_place *place)
{
	int status;

	/* Refuses one with nowhere to go. */
	if (place->breakable == 0) {
		status = wgsl_validate_refuse(validator, node, FLOW_BREAK_OUTSIDE);
		return status;
	}

	/* Refuses one that would leave a continuing block. */
	if (place->break_leaves != 0) {
		status = wgsl_validate_refuse(validator, node, FLOW_BREAK_LEAVES);
		return status;
	}
	validator->validated->flows[node] = (uint8_t)WGSL_FLOW_BREAK;

	/* Succeeded: the break leaves. */
	return 0;
}

/* A continue goes to the loop around it, but never out of a continuing block. */
static int
flow_continue(
	struct wgsl_validator *validator,
	uint32_t node,
	const struct flow_place *place)
{
	int status;

	/* Refuses one outside every loop. */
	if (place->loop == 0U) {
		status = wgsl_validate_refuse(validator, node, FLOW_CONTINUE_OUTSIDE);
		return status;
	}

	/* Refuses one that would leave a continuing block. */
	if (place->continue_leaves != 0) {
		status = wgsl_validate_refuse(validator, node, FLOW_CONTINUE_LEAVES);
		return status;
	}

	/* The loop remembers its first one. */
	if (*place->first_continue == 0U)
		*place->first_continue = node;
	validator->validated->flows[node] = (uint8_t)WGSL_FLOW_CONTINUE;

	/* Succeeded: the continue goes on with the loop. */
	return 0;
}

/* A return leaves the function, but not from a continuing block at any depth. */
static int
flow_return(
	struct wgsl_validator *validator,
	uint32_t node,
	const struct flow_place *place)
{
	int status;

	/* Refuses one in a continuing block. */
	if (place->in_continuing != 0) {
		status = wgsl_validate_refuse(validator, node, FLOW_RETURN_CONTINUING);
		return status;
	}
	validator->validated->flows[node] = (uint8_t)WGSL_FLOW_RETURN;

	/* Succeeded: the return leaves the function. */
	return 0;
}
