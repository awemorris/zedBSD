/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Choosing the parts of a match without back references.
 *
 * Given where a match begins and the ends it may have, the resolver walks the
 * tree from the top and gives each part its end, among those from which the
 * rest of the expression still reaches an end it may have.  Which those are
 * comes from running the programs over the window, so nothing is tried and
 * taken back.
 */

#include "src/libc/regex/rx-resolve.h"

#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The number of positions one word of a set holds. */
#define SET_WORD_BITS ((size_t)(CHAR_BIT * sizeof(unsigned long)))

/* How far the first sweep for the ends of a node looks, and by how much each longer one grows. */
#define ENDS_LENGTH_FIRST 64U
#define ENDS_LENGTH_GROWTH 16U

/* How many group positions the stack of saved groups first has room for. */
#define SAVED_ROOM_FIRST 32U

/*
 * The answer of a step of the walk that goes on into one child, in place of
 * ending at this node.  No error value of regcomp is negative.
 */
#define RESOLVE_ON (-1)

/*
 * A set of positions of the window that the resolver keeps in stock, so that
 * no set the size of the window is made again for each time of a repetition.
 */
struct resolve_set {
	struct zed_rx_bits bits;

	/* The next set of the stock, or of the chain of a concatenation. */
	struct resolve_set *next;

	/* The set made before this one; the resolver frees every set through this. */
	struct resolve_set *made_before;
};

/* Where a part has to end: one position, or one of the positions of a set. */
struct resolve_target {
	/* The set, or NULL for the single position value. */
	const struct zed_rx_bits *set;

	/* The position, or a position no member of the set is above. */
	size_t value;

	/* The set of the stock that set lies in, to be given back; NULL when it is another's. */
	struct resolve_set *held;
};

/* The node the walk is at, where it begins and where it has to end. */
struct resolve_step {
	const struct zed_rx_node *node;
	size_t start;
	struct resolve_target target;
};

/* The ends one child may take. */
struct resolve_choice {
	/* 1 when the child has such an end, given by target. */
	int found;

	/* 1 when the child matches the empty string where it begins. */
	int empty;

	struct resolve_target target;
};

/* What one resolving works with besides the context. */
struct resolver {
	struct zed_rx_context *context;

	/* A set of the window's positions, empty between two sweeps, for a sweep from one position. */
	struct zed_rx_bits seed;

	/* The sets of the stock that are free, and every set ever made. */
	struct resolve_set *idle;
	struct resolve_set *made;

	/* The group positions kept while the branches of an alternation are compared. */
	size_t *saved;
	size_t saved_count;
	size_t saved_room;
};

static int resolver_open(struct resolver *resolver, struct zed_rx_context *context);
static void resolver_close(struct resolver *resolver);
static struct resolve_set *set_take(struct resolver *resolver);
static void set_give(struct resolver *resolver, struct resolve_set *set);
static void chain_give(struct resolver *resolver, struct resolve_set *chain);
static int ends_within(struct zed_rx_context *context, struct zed_rx_bits *seed, const struct zed_rx_node *node, size_t start, size_t high, struct zed_rx_bits *ends, size_t *reached, const struct resolve_target *allowed, size_t from);
static int holds_allowed_end(const struct zed_rx_bits *ends, const struct resolve_target *allowed, size_t from, size_t limit);
static int takes_shortest(const struct zed_rx_node *node);
static int starts_within(struct resolver *resolver, const struct zed_rx_node *node, const struct resolve_target *target, size_t low, struct zed_rx_bits *starts);
static void choose_ends(struct resolver *resolver, struct resolve_set *ends, size_t reached, const struct resolve_target *follow, size_t start, size_t from, int shortest, struct resolve_choice *choice);
static int child_choose(struct resolver *resolver, const struct zed_rx_node *child, size_t start, size_t from, const struct resolve_target *follow, struct resolve_choice *choice);
static int target_has(const struct resolve_target *target, size_t position);
static void target_point(struct resolver *resolver, struct resolve_target *target, size_t position);
static void target_replace(struct resolver *resolver, struct resolve_target *target, const struct resolve_target *next);
static int node_is_split(const struct zed_rx_node *node);
static int settle_target(struct resolver *resolver, struct resolve_step *step);
static int resolve_node(struct resolver *resolver, const struct zed_rx_node *node, size_t start, const struct zed_rx_bits *set, size_t value, size_t *end);
static int resolve_group(struct resolver *resolver, struct resolve_step *step);
static int resolve_cat(struct resolver *resolver, struct resolve_step *step);
static int cat_reaches(struct resolver *resolver, const struct resolve_step *step, struct resolve_set **chain);
static int branch_at_point(struct resolver *resolver, struct resolve_step *step);
static int branch_longest(struct resolver *resolver, struct resolve_step *step);
static int saved_reserve(struct resolver *resolver, size_t count, size_t *base);
static void groups_save(struct resolver *resolver, const struct zed_rx_node *node, size_t base);
static void groups_restore(struct resolver *resolver, const struct zed_rx_node *node, size_t base);
static int resolve_opt(struct resolver *resolver, struct resolve_step *step);
static int opt_choose(struct resolver *resolver, const struct resolve_step *step, const struct zed_rx_node *once, const struct zed_rx_node *rest, struct resolve_choice *choice);
static int resolve_star(struct resolver *resolver, struct resolve_step *step);

/*
 * Makes the context of one match with every group unset.
 */
int
__zed_rx_context_init(struct zed_rx_context *context,
		const struct zed_rx_compiled *compiled,
		const struct zed_rx_subject *subject, const struct zed_rx_window *window)
{
	size_t count;

	/* Starts from an empty context, so that freeing it is safe from here on. */
	memset(context, 0, sizeof *context);

	/* Sets up the sweep tables, which hold nothing yet. */
	__zed_rx_sweep_work_init(&context->work);

	context->compiled = compiled;
	context->subject = subject;
	context->window = window;

	/* Counts the groups, group 0 included. */
	count = compiled->tree.group_count + 1;
	if (count > SIZE_MAX / sizeof *context->group_start)
		return REG_ESPACE;

	/* Allocates the starts of the groups. */
	context->group_start = malloc(count * sizeof *context->group_start);
	if (context->group_start == NULL) {
		__zed_rx_context_free(context);
		return REG_ESPACE;
	}

	/* Allocates the ends of the groups. */
	context->group_end = malloc(count * sizeof *context->group_end);
	if (context->group_end == NULL) {
		__zed_rx_context_free(context);
		return REG_ESPACE;
	}

	/* Marks every group as not taking part. */
	__zed_rx_context_unset(context, 0, count);

	/* Succeeded: the context is ready. */
	return REG_OK;
}

/*
 * Frees what a context owns.
 */
void
__zed_rx_context_free(struct zed_rx_context *context)
{
	/* Gives back the positions of the groups and the sweep tables. */
	free(context->group_start);
	free(context->group_end);
	__zed_rx_sweep_work_free(&context->work);

	/* Leaves the context empty, so that a second call finds nothing to free. */
	context->group_start = NULL;
	context->group_end = NULL;
}

/*
 * Unsets the groups low .. high - 1.
 */
void
__zed_rx_context_unset(struct zed_rx_context *context, size_t low,
		size_t high)
{
	size_t group;

	/* Marks each group of the range as not taking part. */
	for (group = low;
	     group < high;
	     group++) {
		context->group_start[group] = ZED_RX_UNSET;
		context->group_end[group] = ZED_RX_UNSET;
	}
}

/*
 * Stores where a node can end when it begins at a position.
 */
int
__zed_rx_ends(struct zed_rx_context *context, const struct zed_rx_node *node,
		size_t start, size_t high, struct zed_rx_bits *ends,
		size_t *reached)
{
	struct zed_rx_bits seed;
	int status;

	/* Clears the answer, as a sweep sets only the positions it passes. */
	__zed_rx_bits_clear(ends);

	/* Makes the set the sweep starts from. */
	status = __zed_rx_bits_init(&seed, context->window->count + 1);
	if (status != REG_OK)
		return status;

	/* Runs the node's forward program from the one position. */
	status = ends_within(context, &seed, node, start, high, ends, reached, NULL, start);

	/* Frees the set the sweep started from. */
	__zed_rx_bits_free(&seed);

	/* Propagates a failed sweep. */
	if (status != REG_OK)
		return status;

	/* Succeeded: ends holds every end up to high. */
	return REG_OK;
}

/*
 * Stores where a node can begin when it ends at one of the targets.
 */
int
__zed_rx_starts(struct zed_rx_context *context,
		const struct zed_rx_node *node, const struct zed_rx_bits *targets,
		size_t low, size_t high, struct zed_rx_bits *starts)
{
	size_t reached;
	int status;

	/* Clears the answer, as a sweep sets only the positions it passes. */
	__zed_rx_bits_clear(starts);

	/* Runs the node's backward program from the targets down to low. */
	status = __zed_rx_sweep(&context->compiled->pool, ZED_RX_BACKWARD, node->backward_entry, node->backward_exit, context->compiled->tree.set, context->window, context->subject, targets, low, high, starts, &reached, &context->work);
	if (status != REG_OK)
		return status;

	/* Succeeded: starts holds every start down to low. */
	return REG_OK;
}

/*
 * Chooses the end of a match of a tree without back references and the
 * positions of every group of it.
 */
int
__zed_rx_resolve(struct zed_rx_context *context, size_t start,
		const struct zed_rx_bits *targets, size_t *end)
{
	const struct zed_rx_tree *tree;
	struct resolver resolver;
	size_t highest;
	int found;
	int status;

	tree = &context->compiled->tree;

	/* Finds the highest end the match may have; a match has one, or the caller made a mistake. */
	found = __zed_rx_bits_highest(targets, start, context->window->count, &highest);
	if (found == 0)
		return REG_ESPACE;

	/* Marks every group as not taking part until the walk reaches it. */
	__zed_rx_context_unset(context, 1, tree->group_count + 1);

	/* Makes what the walk works with. */
	status = resolver_open(&resolver, context);
	if (status != REG_OK)
		return status;

	/* Walks the tree from the root. */
	status = resolve_node(&resolver, tree->root, start, targets, highest, end);

	/* Frees what the walk worked with, whether it succeeded or not. */
	resolver_close(&resolver);

	/* Propagates a failed walk. */
	if (status != REG_OK)
		return status;

	/* Succeeded: end and the groups are set. */
	return REG_OK;
}

/* Makes a resolver with an empty stock. */
static int
resolver_open(struct resolver *resolver, struct zed_rx_context *context)
{
	int status;

	/* Starts with no set and no saved group. */
	memset(resolver, 0, sizeof *resolver);
	resolver->context = context;

	/* Makes the set of the sweeps from one position. */
	status = __zed_rx_bits_init(&resolver->seed, context->window->count + 1);
	if (status != REG_OK)
		return status;

	/* Succeeded: the resolver is ready. */
	return REG_OK;
}

/* Frees every set and the saved groups of a resolver. */
static void
resolver_close(struct resolver *resolver)
{
	struct resolve_set *set;
	struct resolve_set *made_before;

	/* Frees every set the stock ever made, in use or not. */
	for (set = resolver->made;
	     set != NULL;
	     set = made_before) {
		made_before = set->made_before;
		__zed_rx_bits_free(&set->bits);
		free(set);
	}

	/* Frees the seed set and the saved groups. */
	__zed_rx_bits_free(&resolver->seed);
	free(resolver->saved);
}

/* Takes a set from the stock, making one when none is free; NULL when memory runs out.  What it holds is not defined. */
static struct resolve_set *
set_take(struct resolver *resolver)
{
	struct resolve_set *set;
	int status;

	/* A set given back is used again. */
	set = resolver->idle;
	if (set != NULL) {
		resolver->idle = set->next;
		return set;
	}

	/* Makes a new set. */
	set = malloc(sizeof *set);
	if (set == NULL)
		return NULL;

	/* Gives it room for every position of the window. */
	status = __zed_rx_bits_init(&set->bits, resolver->context->window->count + 1);
	if (status != REG_OK) {
		free(set);
		return NULL;
	}

	/* Records it, so that the resolver frees it. */
	set->made_before = resolver->made;
	resolver->made = set;

	/* Succeeded: the set is the caller's until it is given back. */
	return set;
}

/* Gives a set back to the stock; NULL is allowed. */
static void
set_give(struct resolver *resolver, struct resolve_set *set)
{
	/* A target that holds no set has none to give. */
	if (set == NULL)
		return;

	set->next = resolver->idle;
	resolver->idle = set;
}

/* Gives back every set of a chain. */
static void
chain_give(struct resolver *resolver, struct resolve_set *chain)
{
	struct resolve_set *next;

	/* Gives the sets back one after another. */
	while (chain != NULL) {
		next = chain->next;
		set_give(resolver, chain);
		chain = next;
	}
}

/*
 * Stores in ends the positions start .. high where the node can end when it
 * begins at start; ends is defined only over start .. *reached.  With allowed
 * NULL the node cannot end above *reached; otherwise the run may stop once
 * ends holds an end at from or above that allowed has, which is then the
 * lowest such end.
 *
 * The sweep is first given a short range, and a much longer one when it came to
 * the end of the range, so that the work follows how far the node can reach and
 * not how long the window is, and the shorter sweeps add little to a long one.
 * seed is an empty set and is left empty.
 */
static int
ends_within(struct zed_rx_context *context, struct zed_rx_bits *seed,
		const struct zed_rx_node *node, size_t start, size_t high,
		struct zed_rx_bits *ends, size_t *reached,
		const struct resolve_target *allowed, size_t from)
{
	size_t length;
	size_t limit;
	int found;
	int status;

	/* The sweep starts its one thread at start. */
	__zed_rx_bits_set(seed, start);

	/* Sweeps over longer and longer ranges until the threads die inside one or it reaches high. */
	length = ENDS_LENGTH_FIRST;
	for (;;) {
		/* The range is the next length positions, or all that is left. */
		limit = high;
		if (high - start > length)
			limit = start + length;

		/* Runs the node's forward program over start .. limit. */
		status = __zed_rx_sweep(&context->compiled->pool, ZED_RX_FORWARD, node->forward_entry, node->forward_exit, context->compiled->tree.set, context->window, context->subject, seed, start, limit, ends, reached, &context->work);
		if (status != REG_OK)
			break;

		/* The threads died inside the range, or the range is all there is. */
		if (*reached < limit || limit == high)
			break;

		/* The ends inside the range are all of them there, so an allowed one found is the lowest. */
		if (allowed != NULL) {
			found = holds_allowed_end(ends, allowed, from, limit);
			if (found != 0)
				break;
		}

		/* The next range is longer, and never longer than all that is left. */
		if (length > (high - start) / ENDS_LENGTH_GROWTH) {
			length = high - start;
		} else {
			length = length * ENDS_LENGTH_GROWTH;
		}
	}

	/* Leaves the seed set empty again. */
	__zed_rx_bits_clear_range(seed, start, start);

	/* Propagates a failed sweep. */
	if (status != REG_OK)
		return status;

	/* Succeeded: the ends are set up to *reached. */
	return REG_OK;
}

/* Tells whether ends holds, among the positions from .. limit, one that allowed has. */
static int
holds_allowed_end(const struct zed_rx_bits *ends,
		const struct resolve_target *allowed, size_t from, size_t limit)
{
	size_t high;
	size_t position;
	int found;

	/* A single allowed position is in the range or not. */
	if (allowed->set == NULL) {
		if (allowed->value < from || allowed->value > limit)
			return 0;
		found = __zed_rx_bits_test(ends, allowed->value);
		return found;
	}

	/* No member of the allowed set is above value. */
	high = limit;
	if (allowed->value < high)
		high = allowed->value;
	if (from > high)
		return 0;

	/* Looks for a position both sets have. */
	found = __zed_rx_bits_lowest_both(ends, allowed->set, from, high, &position);

	/* Succeeded: says whether there is one. */
	return found;
}

/*
 * Tells whether the rules take, for a node, the lowest of the ends that are
 * allowed: a minimal repetition does, and so does a node whose only choices
 * are minimal repetitions of one character.
 */
static int
takes_shortest(const struct zed_rx_node *node)
{
	/* The two marks mean the same to the choice of an end. */
	if ((node->flags & (ZED_RX_NODE_MINIMAL | ZED_RX_NODE_LINEAR)) != 0)
		return 1;

	/* Any other node takes the longest, or leaves the choice to its parts. */
	return 0;
}

/*
 * Stores in starts the positions low .. target->value where the node can begin
 * when it ends at the target; starts is defined over that whole range.
 */
static int
starts_within(struct resolver *resolver, const struct zed_rx_node *node,
		const struct resolve_target *target, size_t low,
		struct zed_rx_bits *starts)
{
	struct zed_rx_context *context;
	const struct zed_rx_bits *seeds;
	size_t reached;
	int status;

	context = resolver->context;

	/* A target of one position is put into the seed set. */
	seeds = target->set;
	if (seeds == NULL) {
		__zed_rx_bits_set(&resolver->seed, target->value);
		seeds = &resolver->seed;
	}

	/* Runs the node's backward program from the targets down to low. */
	status = __zed_rx_sweep(&context->compiled->pool, ZED_RX_BACKWARD, node->backward_entry, node->backward_exit, context->compiled->tree.set, context->window, context->subject, seeds, low, target->value, starts, &reached, &context->work);

	/* Leaves the seed set empty again. */
	if (target->set == NULL)
		__zed_rx_bits_clear_range(&resolver->seed, target->value, target->value);

	/* Propagates a failed sweep. */
	if (status != REG_OK)
		return status;

	/* A run that stopped early left the positions below it as they were; none of them is a start. */
	if (reached > low)
		__zed_rx_bits_clear_range(starts, low, reached - 1);

	/* Succeeded: the starts are set from low to the target. */
	return REG_OK;
}

/*
 * Keeps of the ends of a child, defined over start .. reached, those from
 * position from on that follow allows, or with shortest only the lowest of
 * them.  Takes the set over: choice->target holds it, or it is given back.
 */
static void
choose_ends(struct resolver *resolver, struct resolve_set *ends, size_t reached,
		const struct resolve_target *follow, size_t start, size_t from,
		int shortest, struct resolve_choice *choice)
{
	size_t high;
	size_t top;
	size_t bottom;
	size_t word;
	int found;

	/* Looks no further than both the child and follow reach. */
	high = reached;
	if (follow->value < high)
		high = follow->value;

	/* Finds the highest and the lowest end that follow allows; with shortest the lowest is the only one. */
	found = 0;
	top = 0;
	bottom = 0;
	if (follow->set == NULL) {
		if (follow->value >= from && follow->value <= reached)
			found = __zed_rx_bits_test(&ends->bits, follow->value);
		top = follow->value;
		bottom = follow->value;
	} else if (from <= high && shortest != 0) {
		found = __zed_rx_bits_lowest_both(&ends->bits, follow->set, from, high, &bottom);
		top = bottom;
	} else if (from <= high) {
		found = __zed_rx_bits_highest_both(&ends->bits, follow->set, from, high, &top);
		if (found != 0)
			found = __zed_rx_bits_lowest_both(&ends->bits, follow->set, from, top, &bottom);
	}

	/* A child with no such end cannot take part. */
	choice->found = found;
	if (found == 0) {
		set_give(resolver, ends);
		return;
	}

	/* One end is a single position, which needs no set. */
	if (top == bottom) {
		set_give(resolver, ends);
		choice->target.set = NULL;
		choice->target.value = top;
		choice->target.held = NULL;
		return;
	}

	/* Keeps only the ends that follow allows too; whole words will do, as positions outside the range are not read. */
	for (word = bottom / SET_WORD_BITS;
	     word <= top / SET_WORD_BITS;
	     word++)
		ends->bits.word[word] &= follow->set->word[word];

	/* Removes the ends below the lowest one, among them the position the child begins at. */
	if (bottom > start)
		__zed_rx_bits_clear_range(&ends->bits, start, bottom - 1);

	choice->target.set = &ends->bits;
	choice->target.value = top;
	choice->target.held = ends;
}

/* Finds the ends of a child beginning at start that follow allows, from position from on. */
static int
child_choose(struct resolver *resolver, const struct zed_rx_node *child,
		size_t start, size_t from, const struct resolve_target *follow,
		struct resolve_choice *choice)
{
	struct resolve_set *ends;
	const struct resolve_target *allowed;
	size_t reached;
	int shortest;
	int status;

	/* A child that takes its lowest end need not be run past the first one follow allows. */
	shortest = takes_shortest(child);
	allowed = NULL;
	if (shortest != 0)
		allowed = follow;

	/* Takes a set for the ends of the child. */
	ends = set_take(resolver);
	if (ends == NULL)
		return REG_ESPACE;

	/* Runs the child forward from start as far as follow reaches. */
	status = ends_within(resolver->context, &resolver->seed, child, start, follow->value, &ends->bits, &reached, allowed, from);
	if (status != REG_OK) {
		set_give(resolver, ends);
		return status;
	}

	/* Records whether the child can match nothing here, before the set is narrowed. */
	choice->empty = __zed_rx_bits_test(&ends->bits, start);

	/* Keeps the ends follow allows. */
	choose_ends(resolver, ends, reached, follow, start, from, shortest, choice);

	/* Succeeded: choice says what the child may take. */
	return REG_OK;
}

/* Tells whether a position is one the target allows. */
static int
target_has(const struct resolve_target *target, size_t position)
{
	int found;

	/* A single position allows only itself. */
	if (target->set == NULL) {
		if (target->value == position)
			return 1;
		return 0;
	}

	/* No member of the set is above value. */
	if (position > target->value)
		return 0;

	/* Looks the position up in the set. */
	found = __zed_rx_bits_test(target->set, position);

	/* Succeeded: says whether the set has it. */
	return found;
}

/* Makes a target a single position, giving back a set it held. */
static void
target_point(struct resolver *resolver, struct resolve_target *target,
		size_t position)
{
	/* The position replaces whatever the target was. */
	set_give(resolver, target->held);
	target->set = NULL;
	target->value = position;
	target->held = NULL;
}

/* Puts one target in place of another, giving back the set the old one held. */
static void
target_replace(struct resolver *resolver, struct resolve_target *target,
		const struct resolve_target *next)
{
	/* The set the old target held is not needed any more. */
	set_give(resolver, target->held);
	*target = *next;
}

/* Tells whether the walk goes into a node's children to choose their ends. */
static int
node_is_split(const struct zed_rx_node *node)
{
	/* A node with no group and no minimal repetition under it ends where it ends. */
	if ((node->flags & ZED_RX_NODE_RESOLVE) == 0)
		return 0;

	/* Only the kinds with children have parts to choose. */
	switch (node->kind) {
	case ZED_RX_GROUP:
	case ZED_RX_CAT:
	case ZED_RX_ALT:
	case ZED_RX_OPT:
	case ZED_RX_STAR:
		return 1;
	default:
		break;
	}

	/* A node of one character or none is whole. */
	return 0;
}

/*
 * Chooses the end of the whole node first where the rules call for it: the
 * shortest end for a minimal repetition, the longest for a part with no
 * minimal repetition in it.  A part with a minimal repetition inside keeps the
 * set, and its parts choose, unless its only choices are minimal repetitions
 * of one character.  Such a node takes characters one item after another, and
 * the path that leaves each repetition as soon as it may is never behind any
 * other at the same place, so it ends at the lowest allowed end.
 *
 * Procedure referenced: POSIX.1-2024 XBD 9.1 (the longest of the leftmost
 * matches) and 9.4.6 (a repetition modified by '?' takes the shortest).
 */
static int
settle_target(struct resolver *resolver, struct resolve_step *step)
{
	const struct zed_rx_node *node;
	struct resolve_set *ends;
	const struct resolve_target *allowed;
	size_t reached;
	size_t high;
	size_t chosen;
	int shortest;
	int found;
	int status;

	node = step->node;

	/* One position leaves nothing to choose. */
	if (step->target.set == NULL)
		return REG_OK;

	/* A part with a minimal repetition inside, but not one itself, leaves the choice to its parts. */
	shortest = takes_shortest(node);
	if (shortest == 0 && (node->flags & ZED_RX_NODE_HAS_MINIMAL) != 0)
		return REG_OK;

	/* The lowest end allowed ends the run for a node that takes it. */
	allowed = NULL;
	if (shortest != 0)
		allowed = &step->target;

	/* Takes a set for the ends of the node. */
	ends = set_take(resolver);
	if (ends == NULL)
		return REG_ESPACE;

	/* Runs the node forward from its start as far as the target reaches. */
	status = ends_within(resolver->context, &resolver->seed, node, step->start, step->target.value, &ends->bits, &reached, allowed, step->start);
	if (status != REG_OK) {
		set_give(resolver, ends);
		return status;
	}

	/* Looks for the shortest or the longest end the target allows. */
	high = reached;
	if (step->target.value < high)
		high = step->target.value;
	if (shortest != 0) {
		found = __zed_rx_bits_lowest_both(&ends->bits, step->target.set, step->start, high, &chosen);
	} else {
		found = __zed_rx_bits_highest_both(&ends->bits, step->target.set, step->start, high, &chosen);
	}

	/* Gives the set back. */
	set_give(resolver, ends);

	/* The node reaches an end of the target, or the caller made a mistake. */
	if (found == 0)
		return REG_ESPACE;

	/* The chosen end replaces the set. */
	target_point(resolver, &step->target, chosen);

	/* Succeeded: the node has one end. */
	return REG_OK;
}

/*
 * Chooses the end of a node that begins at start and must end at the target,
 * given by set and value as struct resolve_target tells, and sets the groups in
 * it.  The node does reach the target.
 *
 * The walk goes into a child in this loop where it can, and calls itself only
 * where something is left to do after the child, so that the stack follows the
 * depth of the nesting and not the length of a concatenation or of a chain of
 * optional copies.
 *
 * Procedure referenced: POSIX.1-2024 XBD 9.1 (subpatterns take the longest
 * from left to right, a null string is longer than no match) and 9.3.6 and
 * 9.4.6 (repetition, and a null expression only when it is the only match of
 * the repetition or is needed for its minimum).
 */
static int
resolve_node(struct resolver *resolver, const struct zed_rx_node *node,
		size_t start, const struct zed_rx_bits *set, size_t value,
		size_t *end)
{
	struct resolve_step step;
	int split;
	int status;

	step.node = node;
	step.start = start;
	step.target.set = set;
	step.target.value = value;
	step.target.held = NULL;

	/* Takes one node after another, going down into a child in place of calling where possible. */
	for (;;) {
		/* One time of a repetition begins with its groups unset. */
		if ((step.node->flags & ZED_RX_NODE_ITERATION) != 0)
			__zed_rx_context_unset(resolver->context, step.node->group_low, step.node->group_high);

		/* Chooses the end of the whole node first where the rules call for it. */
		status = settle_target(resolver, &step);
		if (status != REG_OK)
			break;

		/* A node with no parts to choose ends at the one position left. */
		split = node_is_split(step.node);
		if (split == 0) {
			step.start = step.target.value;
			break;
		}

		/* Chooses the parts of the node, which either ends it or names the child to go on with. */
		switch (step.node->kind) {
		case ZED_RX_GROUP:
			status = resolve_group(resolver, &step);
			break;
		case ZED_RX_CAT:
			status = resolve_cat(resolver, &step);
			break;
		case ZED_RX_ALT:
			if (step.target.set == NULL) {
				status = branch_at_point(resolver, &step);
			} else {
				status = branch_longest(resolver, &step);
			}
			break;
		case ZED_RX_OPT:
			status = resolve_opt(resolver, &step);
			break;
		default:
			status = resolve_star(resolver, &step);
			break;
		}

		/* The node is finished, or failed, unless the walk goes on into a child. */
		if (status != RESOLVE_ON)
			break;
	}

	/* Gives back the set of the last target. */
	set_give(resolver, step.target.held);

	/* Propagates a failure. */
	if (status != REG_OK)
		return status;

	/* Succeeded: the node ends here. */
	*end = step.start;
	return REG_OK;
}

/* Chooses the child's end and records the group around it. */
static int
resolve_group(struct resolver *resolver, struct resolve_step *step)
{
	size_t group;
	size_t begin;
	int status;

	begin = step->start;
	group = step->node->value;

	/* The child takes the group's end. */
	status = resolve_node(resolver, step->node->child[0], begin, step->target.set, step->target.value, &step->start);
	if (status != REG_OK)
		return status;

	/* Records the group around what its child matched. */
	resolver->context->group_start[group] = begin;
	resolver->context->group_end[group] = step->start;

	/* Succeeded: the group is where its child matched. */
	return REG_OK;
}

/*
 * Chooses the ends of the children of a concatenation from left to right, and
 * goes on into the last one.
 */
static int
resolve_cat(struct resolver *resolver, struct resolve_step *step)
{
	const struct zed_rx_node *node;
	struct resolve_set *chain;
	struct resolve_set *first;
	size_t last;
	size_t i;
	int status;

	node = step->node;
	last = node->child_count - 1;

	/* Finds, for each child but the first, where it may begin so that the rest still arrives. */
	status = cat_reaches(resolver, step, &chain);
	if (status != REG_OK)
		return status;

	/* Each child but the last takes an end from which the children after it arrive. */
	for (i = 0;
	     i < last;
	     i++) {
		status = resolve_node(resolver, node->child[i], step->start, &chain->bits, step->target.value, &step->start);

		/* The set of this child has served. */
		first = chain;
		chain = chain->next;
		set_give(resolver, first);

		/* A failed child ends the walk. */
		if (status != REG_OK)
			break;
	}

	/* Gives back the sets not used when a child failed. */
	chain_give(resolver, chain);

	/* Propagates a failed child. */
	if (status != REG_OK)
		return status;

	/* The last child ends where the concatenation has to. */
	step->node = node->child[last];
	return RESOLVE_ON;
}

/*
 * Makes the chain of the sets of positions from which the children 1 .. last of
 * a concatenation, with those after them, arrive at the target: the first set of
 * the chain is that of child 1.
 *
 * Procedure referenced: Alain Frisch, Luca Cardelli, "Greedy Regular Expression
 * Matching", ICALP 2004, Lecture Notes in Computer Science, pp. 618-629 (the
 * positions reached backward are found first, and the choice is then made from
 * the front).
 */
static int
cat_reaches(struct resolver *resolver, const struct resolve_step *step,
		struct resolve_set **chain)
{
	const struct zed_rx_node *node;
	struct resolve_target follow;
	struct resolve_set *head;
	struct resolve_set *reach;
	size_t i;
	int status;

	node = step->node;
	head = NULL;
	follow = step->target;

	/* Runs each child backward from the set of the child after it, from the last child down. */
	for (i = node->child_count - 1;
	     i > 0;
	     i--) {
		/* Takes a set for the starts of this child. */
		reach = set_take(resolver);
		if (reach == NULL) {
			chain_give(resolver, head);
			return REG_ESPACE;
		}

		/* Finds where the child may begin, no earlier than the concatenation does. */
		status = starts_within(resolver, node->child[i], &follow, step->start, &reach->bits);
		if (status != REG_OK) {
			set_give(resolver, reach);
			chain_give(resolver, head);
			return status;
		}

		reach->next = head;
		head = reach;
		follow.set = &reach->bits;
	}

	/* Succeeded: the caller owns the chain. */
	*chain = head;
	return REG_OK;
}

/*
 * Goes on into the first branch of an alternation that reaches the one
 * position the alternation has to end at.
 */
static int
branch_at_point(struct resolver *resolver, struct resolve_step *step)
{
	const struct zed_rx_node *node;
	struct resolve_choice choice;
	size_t i;
	int status;

	node = step->node;

	/* The groups of the branches not taken stay unset. */
	__zed_rx_context_unset(resolver->context, node->group_low, node->group_high);

	/* Takes the branches in order. */
	for (i = 0;
	     i < node->child_count;
	     i++) {
		/* Looks whether the branch reaches the position. */
		status = child_choose(resolver, node->child[i], step->start, step->start, &step->target, &choice);
		if (status != REG_OK)
			return status;

		if (choice.found != 0) {
			step->node = node->child[i];
			return RESOLVE_ON;
		}
	}

	/* No branch reaches it, though the alternation does; the caller made a mistake. */
	return REG_ESPACE;
}

/*
 * Chooses the branch of an alternation whose own choice of end is the longest,
 * the earlier of two equal ones, resolving each branch once.
 *
 * Procedure referenced: POSIX.1-2024 XBD 9.1 and 9.4.7 (ERE alternation).
 */
static int
branch_longest(struct resolver *resolver, struct resolve_step *step)
{
	const struct zed_rx_node *node;
	struct resolve_choice choice;
	size_t base;
	size_t best;
	size_t end;
	size_t i;
	int status;

	node = step->node;

	/* Makes room to keep the groups of the best branch. */
	status = saved_reserve(resolver, 2 * (node->group_high - node->group_low), &base);
	if (status != REG_OK)
		return status;

	/* Resolves each branch that can reach the target. */
	best = ZED_RX_UNSET;
	for (i = 0;
	     i < node->child_count;
	     i++) {
		/* Looks at the ends of the branch that the target allows. */
		status = child_choose(resolver, node->child[i], step->start, step->start, &step->target, &choice);
		if (status != REG_OK)
			break;
		if (choice.found == 0)
			continue;

		/* The branch starts with the groups of the alternation unset. */
		__zed_rx_context_unset(resolver->context, node->group_low, node->group_high);

		/* Lets the branch choose its end. */
		status = resolve_node(resolver, node->child[i], step->start, choice.target.set, choice.target.value, &end);

		/* Gives back the set the branch was given. */
		set_give(resolver, choice.target.held);

		/* A failed child ends the walk. */
		if (status != REG_OK)
			break;

		/* Only a longer end replaces the best so far. */
		if (best == ZED_RX_UNSET || end > best) {
			best = end;
			groups_save(resolver, node, base);
		}
	}

	/* Some branch reaches the target, as the alternation does, or the caller made a mistake. */
	if (status == REG_OK && best == ZED_RX_UNSET)
		status = REG_ESPACE;

	/* Puts back the groups of the branch chosen. */
	if (status == REG_OK)
		groups_restore(resolver, node, base);

	/* Gives the room of the saved groups back. */
	resolver->saved_count = base;

	/* Propagates a failure. */
	if (status != REG_OK)
		return status;

	/* Succeeded: the alternation ends where the chosen branch does. */
	step->start = best;
	return REG_OK;
}

/* Reserves count places on the stack of saved groups and stores where they begin. */
static int
saved_reserve(struct resolver *resolver, size_t count, size_t *base)
{
	size_t *list;
	size_t room;

	/* Grows the size of the stack until the places fit. */
	room = resolver->saved_room;
	while (room - resolver->saved_count < count) {
		if (room == 0) {
			room = SAVED_ROOM_FIRST;
		} else if (room > SIZE_MAX / sizeof *list / 2) {
			return REG_ESPACE;
		} else {
			room = room * 2;
		}
	}

	/* Grows the stack when it is not large enough already; the old one stays when this fails. */
	if (room != resolver->saved_room) {
		list = realloc(resolver->saved, room * sizeof *list);
		if (list == NULL)
			return REG_ESPACE;

		resolver->saved = list;
		resolver->saved_room = room;
	}

	*base = resolver->saved_count;
	resolver->saved_count += count;

	/* Succeeded: the places are the caller's. */
	return REG_OK;
}

/* Keeps the positions of the groups of a node in the places from base on. */
static void
groups_save(struct resolver *resolver, const struct zed_rx_node *node,
		size_t base)
{
	size_t group;
	size_t place;

	/* Copies the start and the end of each group of the node. */
	place = base;
	for (group = node->group_low;
	     group < node->group_high;
	     group++) {
		resolver->saved[place] = resolver->context->group_start[group];
		resolver->saved[place + 1] = resolver->context->group_end[group];
		place += 2;
	}
}

/* Puts back the positions of the groups of a node kept from base on. */
static void
groups_restore(struct resolver *resolver, const struct zed_rx_node *node,
		size_t base)
{
	size_t group;
	size_t place;

	/* Copies the start and the end of each group of the node back. */
	place = base;
	for (group = node->group_low;
	     group < node->group_high;
	     group++) {
		resolver->context->group_start[group] = resolver->saved[place];
		resolver->context->group_end[group] = resolver->saved[place + 1];
		place += 2;
	}
}

/*
 * Chooses the times of a chain of optional copies, one link after another.
 *
 * Procedure referenced: POSIX.1-2024 XBD 9.3.6 and 9.4.6 (a repetition takes
 * the longest it can, and a null expression only when it is needed).
 */
static int
resolve_opt(struct resolver *resolver, struct resolve_step *step)
{
	const struct zed_rx_node *node;
	const struct zed_rx_node *once;
	const struct zed_rx_node *rest;
	struct resolve_choice choice;
	int stops;
	int status;

	/* Takes one copy at each link of the chain. */
	for (;;) {
		node = step->node;

		/* A minimal repetition stops as soon as the target allows. */
		if ((node->flags & ZED_RX_NODE_MINIMAL) != 0) {
			stops = target_has(&step->target, step->start);
			if (stops != 0)
				return REG_OK;
		}

		/* A link holds the last copy, or a copy and then the next link. */
		once = node->child[0];
		rest = NULL;
		if ((once->flags & ZED_RX_NODE_ITERATION) == 0) {
			rest = once->child[1];
			once = once->child[0];
		}

		/* Finds the ends of the copy from which the rest of the chain arrives. */
		status = opt_choose(resolver, step, once, rest, &choice);
		if (status != REG_OK)
			return status;

		/* Without one the copy is skipped, though the only time may be an empty one. */
		if (choice.found == 0) {
			if ((node->flags & (ZED_RX_NODE_MINIMAL | ZED_RX_NODE_TAIL)) == 0 && choice.empty != 0) {
				target_point(resolver, &step->target, step->start);
				step->node = once;
				return RESOLVE_ON;
			}

			/* The chain ends where it is. */
			return REG_OK;
		}

		/* The last copy of the chain has nothing to be done after it. */
		if (rest == NULL) {
			target_replace(resolver, &step->target, &choice.target);
			step->node = once;
			return RESOLVE_ON;
		}

		/* Lets the copy choose its end. */
		status = resolve_node(resolver, once, step->start, choice.target.set, choice.target.value, &step->start);

		/* Gives back the set the copy was given. */
		set_give(resolver, choice.target.held);

		/* A failed child ends the walk. */
		if (status != REG_OK)
			return status;

		step->node = rest;
	}
}

/* Finds the ends of one copy from which the next link of a chain, if any, arrives at the target. */
static int
opt_choose(struct resolver *resolver, const struct resolve_step *step,
		const struct zed_rx_node *once, const struct zed_rx_node *rest,
		struct resolve_choice *choice)
{
	struct resolve_target follow;
	struct resolve_set *reach;
	int status;

	/* The last copy has to arrive at the target itself. */
	follow = step->target;
	reach = NULL;

	/* Another copy has to arrive where the next link can go on from. */
	if (rest != NULL) {
		reach = set_take(resolver);
		if (reach == NULL)
			return REG_ESPACE;

		/* Finds where the next link may begin. */
		status = starts_within(resolver, rest, &step->target, step->start, &reach->bits);
		if (status != REG_OK) {
			set_give(resolver, reach);
			return status;
		}

		follow.set = &reach->bits;
	}

	/* An end has to be past the start, or the copy would be an empty time. */
	status = child_choose(resolver, once, step->start, step->start + 1, &follow, choice);

	/* The starts of the next link have served. */
	set_give(resolver, reach);

	/* Propagates a failure. */
	if (status != REG_OK)
		return status;

	/* Succeeded: choice says what the copy may take. */
	return REG_OK;
}

/*
 * Chooses the times of a repetition with no limit, one after another, each
 * ending where a further time or the target can still be reached.
 *
 * Procedure referenced: POSIX.1-2024 XBD 9.3.6 and 9.4.6 (the same rules as
 * for a chain of optional copies).
 */
static int
resolve_star(struct resolver *resolver, struct resolve_step *step)
{
	const struct zed_rx_node *node;
	const struct zed_rx_node *child;
	struct resolve_target through;
	struct resolve_choice choice;
	size_t begin;
	int stops;
	int empty_time;
	int status;

	node = step->node;
	child = node->child[0];
	begin = step->start;
	empty_time = 0;

	/* Takes a set for the positions from which the repetition can go on to the target. */
	through.held = set_take(resolver);
	if (through.held == NULL)
		return REG_ESPACE;

	/* Finds them by running the repetition backward from the target. */
	status = starts_within(resolver, node, &step->target, begin, &through.held->bits);
	if (status != REG_OK) {
		set_give(resolver, through.held);
		return status;
	}
	through.set = &through.held->bits;
	through.value = step->target.value;

	/* Takes one time after another while one can be taken. */
	for (;;) {
		/* A minimal repetition stops as soon as the target allows. */
		if ((node->flags & ZED_RX_NODE_MINIMAL) != 0) {
			stops = target_has(&step->target, step->start);
			if (stops != 0)
				break;
		}

		/* Finds the ends of one more time, none of them where it begins. */
		status = child_choose(resolver, child, step->start, step->start + 1, &through, &choice);
		if (status != REG_OK)
			break;

		/* Without one the repetition ends, though the only time may be an empty one. */
		if (choice.found == 0) {
			if ((node->flags & (ZED_RX_NODE_MINIMAL | ZED_RX_NODE_TAIL)) == 0 && step->start == begin && choice.empty != 0)
				empty_time = 1;
			break;
		}

		/* Lets the time choose its end. */
		status = resolve_node(resolver, child, step->start, choice.target.set, choice.target.value, &step->start);

		/* Gives back the set the time was given. */
		set_give(resolver, choice.target.held);

		/* A failed child ends the walk. */
		if (status != REG_OK)
			break;
	}

	/* The positions have served. */
	set_give(resolver, through.held);

	/* Propagates a failure. */
	if (status != REG_OK)
		return status;

	/* The one empty time is the child at the one position. */
	if (empty_time != 0) {
		target_point(resolver, &step->target, step->start);
		step->node = child;
		return RESOLVE_ON;
	}

	/* Succeeded: the repetition ends where the last time did. */
	return REG_OK;
}
