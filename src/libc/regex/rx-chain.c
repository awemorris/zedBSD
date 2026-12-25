/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The matcher of an expression with back references that is one straight line.
 *
 * The line is a list of atoms, runs (one atom repeated), assertions, group
 * ends and back references, matched from one start at a time.  The only
 * choices are the lengths of the runs: a run takes all it can, and gives back
 * one character at a time when something after it fails.  A back reference to
 * a group that has not ended fails.  Of the matches from a start the farthest
 * end is taken, and among those the one whose items end farther, compared item
 * by item with a group taken as a whole; a line that costs too much is left to
 * the search.
 */

#include "src/libc/regex/rx-chain.h"

#include "src/libc/regex/rx-nfa.h"
#include "src/libc/regex/rx-resolve.h"
#include "src/libc/regex/rx-search.h"

#include <stdlib.h>
#include <string.h>

/* What one start found. */
#define CHAIN_NONE  0
#define CHAIN_FOUND 1
#define CHAIN_LONG  (-1)

/* A run that can give characters back: its item, where it began and where it ends. */
struct chain_frame {
	size_t item;
	size_t begin;
	size_t position;
};

/* What a match of the line works with. */
struct chain_state {
	const struct zed_rx_chain *chain;
	const struct zed_rx_scan *scan;
	const struct zed_rx_pool *pool;
	const struct zed_rx_set *sets;
	const struct zed_rx_subject *subject;
	int icase;
	int want;

	/* The item that ends each group. */
	size_t close_item[ZED_RX_CHAIN_GROUPS_MAX + 1];

	/* The steps of this start, and the most it may take with those of the others. */
	size_t steps;
	size_t allowed;

	/* The way being tried. */
	struct chain_frame frame[ZED_RX_CHAIN_ITEMS_MAX];
	size_t frames;
	size_t after[ZED_RX_CHAIN_ITEMS_MAX];
	size_t group_start[ZED_RX_CHAIN_GROUPS_MAX + 1];
	size_t group_end[ZED_RX_CHAIN_GROUPS_MAX + 1];

	/* The best match of this start. */
	int found;
	size_t best_end;
	size_t best_key[ZED_RX_CHAIN_ITEMS_MAX];
	size_t best_start_of[ZED_RX_CHAIN_GROUPS_MAX + 1];
	size_t best_end_of[ZED_RX_CHAIN_GROUPS_MAX + 1];
};

static int add_node(struct zed_rx_chain *chain, const struct zed_rx_pool *pool, const struct zed_rx_node *node, int depth);
static int add_item(struct zed_rx_chain *chain, int kind, uint32_t value, uint32_t max);
static int has_group(const struct zed_rx_chain *chain, uint32_t group);
static int add_optional(struct zed_rx_chain *chain, const struct zed_rx_pool *pool, const struct zed_rx_node *node);
static int is_atom(const struct zed_rx_node *node);
static int match_at(struct chain_state *state, size_t at);
static int step_item(struct chain_state *state, size_t item, size_t *position);
static int step_run(struct chain_state *state, size_t item, size_t *position);
static int step_reference(struct chain_state *state, uint32_t group, size_t *position);
static int step_assertion(struct chain_state *state, uint32_t assertion, size_t position);
static int place_takes(const struct chain_state *state, uint32_t place, zed_rx_code code);
static int back_up(struct chain_state *state, size_t *item, size_t *position);
static void record_match(struct chain_state *state, size_t end);
static int spend(struct chain_state *state, size_t steps);

/*
 * Fills the line of the tree's root, or leaves count 0 when the expression has
 * no back reference, is not a line, or has no scan table.
 */
void
__zed_rx_chain_make(
	struct zed_rx_chain *chain,
	const struct zed_rx_tree *tree,
	const struct zed_rx_pool *pool,
	const struct zed_rx_scan *scan)
{
	int linear;

	/* Starts with no line. */
	chain->count = 0;

	/* Only back references need the line; a minimal repetition needs the search. */
	if (tree->has_backref == 0 || tree->has_minimal != 0)
		return;
	if (tree->group_count > ZED_RX_CHAIN_GROUPS_MAX || scan->place == NULL)
		return;

	/* Lays the tree out; a tree that is not a line leaves none. */
	linear = add_node(chain, pool, tree->root, 1);
	if (linear == 0)
		chain->count = 0;
}

/*
 * Tries the starts from *from on.
 *
 * Procedure referenced: XBD 9.1 (the leftmost match, the longest of those) and
 * XBD 9.3.6 (a back reference matches the same string the subexpression
 * matched).
 */
int
__zed_rx_chain_run(
	const struct zed_rx_chain *chain,
	const struct zed_rx_scan *scan,
	const struct zed_rx_pool *pool,
	const struct zed_rx_set *sets,
	int icase,
	const struct zed_rx_subject *subject,
	size_t *from,
	int want,
	size_t *start,
	size_t *end,
	size_t *group_start,
	size_t *group_end)
{
	struct chain_state state;
	zed_rx_code code;
	size_t first;
	size_t at;
	size_t total;
	size_t passed;
	size_t i;
	unsigned char byte;
	int result;

	/* Keeps what every start uses. */
	memset(&state, 0, sizeof state);
	state.chain = chain;
	state.scan = scan;
	state.pool = pool;
	state.sets = sets;
	state.subject = subject;
	state.icase = icase;
	state.want = want;

	/* Finds where each group ends in the line. */
	for (i = 0; i < chain->count; i++) {
		if (chain->item[i].kind == ZED_RX_CHAIN_CLOSE)
			state.close_item[chain->item[i].value] = i;
	}

	/* Tries each start in turn, the end of the subject among them. */
	first = *from;
	total = 0;
	at = first;
	for (;;) {
		/* A start no match begins with is passed over. */
		if (scan->always == 0 && at != subject->start && at < subject->end) {
			byte = (unsigned char)subject->bytes[at];
			if (byte < 0x80U && ((scan->first[byte >> 5] >> (byte & 31U)) & 1U) == 0) {
				at++;
				continue;
			}
		}

		/* The starts together may take steps in proportion to the text passed. */
		passed = at - first;
		state.allowed = (size_t)-1;
		if (passed < ((size_t)-1 - ZED_RX_CHAIN_TOTAL) / ZED_RX_CHAIN_RATE)
			state.allowed = ZED_RX_CHAIN_TOTAL + passed * ZED_RX_CHAIN_RATE;
		if (state.allowed > total)
			state.allowed -= total;
		else
			state.allowed = 0;

		/* One that costs too much is left, with the rest, to the search. */
		result = match_at(&state, at);
		if (result == CHAIN_LONG) {
			*from = at;
			return ZED_RX_SEARCH_LONG;
		}
		if (result == CHAIN_FOUND)
			break;
		total += state.steps;

		/* The next character. */
		if (at >= subject->end)
			return REG_NOMATCH;
		at += __zed_rx_decode(subject->bytes + at, subject->end - at, &code);
	}

	/* Stores the match, and its groups when they were asked for. */
	*start = at;
	*end = state.best_end;
	if (want == ZED_RX_WANT_GROUPS) {
		for (i = 1; i <= ZED_RX_CHAIN_GROUPS_MAX; i++) {
			group_start[i] = state.best_start_of[i];
			group_end[i] = state.best_end_of[i];
		}
	}

	/* Succeeded: a match begins here. */
	return REG_OK;
}

/* Adds the items of a node; returns 0 when it does not fit a line. */
static int
add_node(
	struct zed_rx_chain *chain,
	const struct zed_rx_pool *pool,
	const struct zed_rx_node *node,
	int depth)
{
	size_t i;
	int fits;
	int atom;
	int repeated;

	/* A deep tree is not a line. */
	if (depth > ZED_RX_CHAIN_DEPTH_MAX)
		return 0;

	/* Each kind adds its items. */
	switch (node->kind) {
	case ZED_RX_EMPTY:
		return 1;
	case ZED_RX_CHAR:
	case ZED_RX_ANY:
	case ZED_RX_SET:
		fits = add_item(chain, ZED_RX_CHAIN_ATOM, pool->inst[node->forward_entry].other, 0);
		return fits;
	case ZED_RX_ASSERT:
		fits = add_item(chain, ZED_RX_CHAIN_ASSERT, (uint32_t)node->value, 0);
		return fits;
	case ZED_RX_BACKREF:
		fits = add_item(chain, ZED_RX_CHAIN_REF, (uint32_t)node->value, 0);
		return fits;
	case ZED_RX_GROUP:
		/*
		 * A repetition count copies the groups it holds, and the copies
		 * write the same numbers again: not a line, as a way back would
		 * have to undo what a later copy wrote.
		 */
		repeated = has_group(chain, (uint32_t)node->value);
		if (repeated != 0)
			return 0;
		fits = add_item(chain, ZED_RX_CHAIN_OPEN, (uint32_t)node->value, 0);
		if (fits != 0)
			fits = add_node(chain, pool, node->child[0], depth + 1);
		if (fits != 0)
			fits = add_item(chain, ZED_RX_CHAIN_CLOSE, (uint32_t)node->value, 0);
		return fits;
	case ZED_RX_CAT:
		/*
		 * The children one after another.  The groups of a concatenation
		 * inside another are items like any other, and copies of a group
		 * are refused above, so its items may stand flat.
		 */
		for (i = 0; i < node->child_count; i++) {
			fits = add_node(chain, pool, node->child[i], depth + 1);
			if (fits == 0)
				return 0;
		}
		return 1;
	case ZED_RX_STAR:
		atom = is_atom(node->child[0]);
		if (atom == 0)
			return 0;
		fits = add_item(chain, ZED_RX_CHAIN_RUN, pool->inst[node->child[0]->forward_entry].other, ZED_RX_CHAIN_UNLIMITED);
		return fits;
	case ZED_RX_OPT:
		fits = add_optional(chain, pool, node);
		return fits;
	default:
		return 0;
	}
}

/* Adds one item; returns 0 when the line is full. */
static int
add_item(
	struct zed_rx_chain *chain,
	int kind,
	uint32_t value,
	uint32_t max)
{
	struct zed_rx_chain_item *item;

	/* The line has a most items. */
	if (chain->count >= ZED_RX_CHAIN_ITEMS_MAX)
		return 0;

	/* Writes it after the others. */
	item = &chain->item[chain->count++];
	item->kind = kind;
	item->value = value;
	item->max = max;

	/* Succeeded: the item is in the line. */
	return 1;
}

/* Tells whether the line already opens a group. */
static int
has_group(
	const struct zed_rx_chain *chain,
	uint32_t group)
{
	size_t i;

	/* Each opening item names its group. */
	for (i = 0; i < chain->count; i++) {
		if (chain->item[i].kind == ZED_RX_CHAIN_OPEN && chain->item[i].value == group)
			return 1;
	}

	/* The group is not in the line. */
	return 0;
}

/*
 * Adds a run for the nested optional copies of one atom (e? and {m,n}); returns
 * 0 when the copies are not the same atom.
 */
static int
add_optional(
	struct zed_rx_chain *chain,
	const struct zed_rx_pool *pool,
	const struct zed_rx_node *node)
{
	const struct zed_rx_node *first;
	const struct zed_rx_node *body;
	const struct zed_rx_node *copy;
	const struct zed_rx_node *next;
	unsigned mask;
	uint32_t count;
	int atom;
	int fits;

	/* Walks down the nest, one copy at each level. */
	first = NULL;
	count = 0;
	mask = ZED_RX_NODE_ICASE | ZED_RX_NODE_NO_NEWLINE;
	for (next = node; next != NULL; count++) {
		body = next->child[0];
		next = NULL;
		copy = body;
		if (body->kind == ZED_RX_CAT) {
			if (body->child_count != 2 || body->child[1]->kind != ZED_RX_OPT)
				return 0;
			copy = body->child[0];
			next = body->child[1];
		}

		/* Every copy must be the atom of the first. */
		atom = is_atom(copy);
		if (atom == 0)
			return 0;
		if (first == NULL)
			first = copy;
		if (copy->kind != first->kind || copy->code != first->code || copy->value != first->value)
			return 0;
		if ((copy->flags & mask) != (first->flags & mask))
			return 0;
	}

	/* One run of at most that many characters. */
	fits = add_item(chain, ZED_RX_CHAIN_RUN, pool->inst[first->forward_entry].other, count);
	return fits;
}

/* Tells whether a node takes exactly one character. */
static int
is_atom(
	const struct zed_rx_node *node)
{
	/* A character, any character, or a set. */
	return node->kind == ZED_RX_CHAR || node->kind == ZED_RX_ANY || node->kind == ZED_RX_SET;
}

/* Matches the line from one start. */
static int
match_at(
	struct chain_state *state,
	size_t at)
{
	size_t item;
	size_t position;
	size_t i;
	int result;

	/* Every group and every way begin anew. */
	for (i = 0; i <= ZED_RX_CHAIN_GROUPS_MAX; i++) {
		state->group_start[i] = ZED_RX_UNSET;
		state->group_end[i] = ZED_RX_UNSET;
	}
	state->frames = 0;
	state->steps = 0;
	state->found = 0;

	/* Goes forward, and back to the last run that can give up a character. */
	item = 0;
	position = at;
	for (;;) {
		if (item < state->chain->count) {
			result = step_item(state, item, &position);
			if (result == CHAIN_LONG)
				return CHAIN_LONG;
			if (result == CHAIN_FOUND) {
				state->after[item] = position;
				item++;
				continue;
			}
		} else {
			/* The whole line matched. */
			record_match(state, position);
			if (state->want == ZED_RX_WANT_ANY)
				break;
			if (state->want == ZED_RX_WANT_RANGE && position == state->subject->end)
				break;
		}

		/* Tries the next way. */
		result = back_up(state, &item, &position);
		if (result == CHAIN_LONG)
			return CHAIN_LONG;
		if (result == CHAIN_NONE)
			break;
	}

	/* Succeeded: tells whether a way matched. */
	if (state->found == 0)
		return CHAIN_NONE;
	return CHAIN_FOUND;
}

/* Matches one item at *position and moves past it: FOUND, NONE or LONG. */
static int
step_item(
	struct chain_state *state,
	size_t item,
	size_t *position)
{
	const struct zed_rx_chain_item *current;
	zed_rx_code code;
	size_t width;
	int result;
	int takes;

	/* Each item costs a step. */
	result = spend(state, 1);
	if (result == CHAIN_LONG)
		return CHAIN_LONG;

	/* Does what the item asks. */
	current = &state->chain->item[item];
	switch (current->kind) {
	case ZED_RX_CHAIN_ATOM:
		if (*position >= state->subject->end)
			return CHAIN_NONE;
		width = __zed_rx_decode(state->subject->bytes + *position, state->subject->end - *position, &code);
		takes = place_takes(state, current->value, code);
		if (takes == 0)
			return CHAIN_NONE;
		*position += width;
		break;
	case ZED_RX_CHAIN_RUN:
		result = step_run(state, item, position);
		return result;
	case ZED_RX_CHAIN_REF:
		result = step_reference(state, current->value, position);
		return result;
	case ZED_RX_CHAIN_ASSERT:
		result = step_assertion(state, current->value, *position);
		return result;
	case ZED_RX_CHAIN_OPEN:
		state->group_start[current->value] = *position;
		state->group_end[current->value] = ZED_RX_UNSET;
		break;
	default:
		state->group_end[current->value] = *position;
		break;
	}

	/* Succeeded: the item matched. */
	return CHAIN_FOUND;
}

/* Takes as many characters as a run can, keeping a way back when it took any. */
static int
step_run(
	struct chain_state *state,
	size_t item,
	size_t *position)
{
	const struct zed_rx_chain_item *current;
	struct chain_frame *frame;
	zed_rx_code code;
	size_t begin;
	size_t width;
	uint32_t taken;
	int result;
	int takes;

	/* Takes characters while the place takes them. */
	current = &state->chain->item[item];
	begin = *position;
	for (taken = 0; taken < current->max && *position < state->subject->end; taken++) {
		width = __zed_rx_decode(state->subject->bytes + *position, state->subject->end - *position, &code);
		takes = place_takes(state, current->value, code);
		if (takes == 0)
			break;
		result = spend(state, 1);
		if (result == CHAIN_LONG)
			return CHAIN_LONG;
		*position += width;
	}

	/* A run that took characters can give them back. */
	if (*position > begin) {
		frame = &state->frame[state->frames++];
		frame->item = item;
		frame->begin = begin;
		frame->position = *position;
	}

	/* Succeeded: a run always matches. */
	return CHAIN_FOUND;
}

/* Matches the text of a group that has ended. */
static int
step_reference(
	struct chain_state *state,
	uint32_t group,
	size_t *position)
{
	const struct zed_rx_subject *subject;
	zed_rx_code left;
	zed_rx_code right;
	size_t from;
	size_t to;
	size_t length;
	size_t at;
	int result;
	int same;
	int differ;

	/* A group that has not ended matches nothing. */
	if (state->group_end[group] == ZED_RX_UNSET)
		return CHAIN_NONE;
	subject = state->subject;
	from = state->group_start[group];
	to = state->group_end[group];
	at = *position;

	/* Ignoring case, the characters are compared one by one. */
	if (state->icase != 0) {
		/* One character of the group against one of the subject. */
		while (from < to) {
			result = spend(state, 1);
			if (result == CHAIN_LONG)
				return CHAIN_LONG;
			if (at >= subject->end)
				return CHAIN_NONE;
			from += __zed_rx_decode(subject->bytes + from, to - from, &left);
			at += __zed_rx_decode(subject->bytes + at, subject->end - at, &right);
			same = __zed_rx_same(left, right, 1);
			if (same == 0)
				return CHAIN_NONE;
		}
		*position = at;
		return CHAIN_FOUND;
	}

	/*
	 * Otherwise the bytes are compared.  A group holds whole characters only,
	 * as no atom takes a byte that begins none, so the same bytes read the same.
	 */
	length = to - from;
	result = spend(state, length / 16);
	if (result == CHAIN_LONG)
		return CHAIN_LONG;
	if (length > subject->end - at)
		return CHAIN_NONE;
	if (length != 0) {
		differ = memcmp(subject->bytes + from, subject->bytes + at, length);
		if (differ != 0)
			return CHAIN_NONE;
	}

	*position = at + length;

	/* Succeeded: the text is there again. */
	return CHAIN_FOUND;
}

/* Tells whether an assertion holds at a position. */
static int
step_assertion(
	struct chain_state *state,
	uint32_t assertion,
	size_t position)
{
	const struct zed_rx_subject *subject;
	zed_rx_code previous;
	zed_rx_code next;
	int holds;

	/* The characters on the two sides. */
	subject = state->subject;
	previous = subject->before_start;
	if (position != subject->start)
		(void)__zed_rx_decode_before(subject->bytes, subject->start, position, &previous);
	next = ZED_RX_CODE_NONE;
	if (position < subject->end)
		(void)__zed_rx_decode(subject->bytes + position, subject->end - position, &next);

	/* Asks the assertion. */
	holds = __zed_rx_assert_holds((int)assertion, previous, next, position == subject->start, position == subject->end, subject);
	if (holds == 0)
		return CHAIN_NONE;

	/* Succeeded: it holds. */
	return CHAIN_FOUND;
}

/* Tells whether the atom of a place takes a character. */
static int
place_takes(
	const struct chain_state *state,
	uint32_t place,
	zed_rx_code code)
{
	const struct zed_rx_scan_place *atom;
	int takes;

	/* The characters below 128 are in the table; the others are asked of the instruction. */
	atom = &state->scan->place[place];
	if (code < 128U)
		return (int)((atom->ascii[code >> 5] >> (code & 31U)) & 1U);
	takes = __zed_rx_inst_takes(&state->pool->inst[atom->inst], state->sets, code);
	return takes;
}

/*
 * Makes the last run that can give up a character give one up, and goes on
 * after it: FOUND, NONE when no run can, or LONG.
 */
static int
back_up(
	struct chain_state *state,
	size_t *item,
	size_t *position)
{
	struct chain_frame *frame;
	zed_rx_code code;
	int result;

	/* Drops the runs that have given everything back. */
	while (state->frames > 0) {
		frame = &state->frame[state->frames - 1];
		if (frame->position > frame->begin)
			break;
		state->frames--;
	}
	if (state->frames == 0)
		return CHAIN_NONE;

	/* One character back, never past where the run began. */
	frame->position -= __zed_rx_decode_before(state->subject->bytes, frame->begin, frame->position, &code);
	result = spend(state, 1);
	if (result == CHAIN_LONG)
		return CHAIN_LONG;
	*position = frame->position;
	*item = frame->item + 1;
	state->after[frame->item] = frame->position;

	/*
	 * The groups need no undoing: each stands only once in the line (add_node
	 * sees to that) and a back reference comes after its group has ended, so
	 * every group it reads is either older than the run or is ended again
	 * before it is read.
	 */

	/* Succeeded: the line goes on from there. */
	return CHAIN_FOUND;
}

/*
 * Keeps the match just made when it is better than the one kept: a farther
 * end, or an equal one whose items, compared from the first, end farther, a
 * group standing for its whole.
 */
static void
record_match(
	struct chain_state *state,
	size_t end)
{
	size_t key[ZED_RX_CHAIN_ITEMS_MAX];
	size_t i;
	int better;

	/* Where each item ends; an opening item stands for its group. */
	for (i = 0; i < state->chain->count; i++) {
		key[i] = state->after[i];
		if (state->chain->item[i].kind == ZED_RX_CHAIN_OPEN)
			key[i] = state->after[state->close_item[state->chain->item[i].value]];
	}

	/* The end first, then the items in order. */
	better = 1;
	if (state->found != 0) {
		better = end > state->best_end;
		if (end == state->best_end) {
			/* The first item that ends elsewhere decides. */
			for (i = 0; i < state->chain->count; i++) {
				if (key[i] == state->best_key[i])
					continue;
				better = key[i] > state->best_key[i];
				break;
			}
		}
	}
	if (better == 0)
		return;

	/* Keeps it. */
	state->found = 1;
	state->best_end = end;
	memcpy(state->best_key, key, state->chain->count * sizeof key[0]);
	memcpy(state->best_start_of, state->group_start, sizeof state->group_start);
	memcpy(state->best_end_of, state->group_end, sizeof state->group_end);
}

/* Counts steps: returns CHAIN_LONG when this start, or all of them, have taken too many, else 0. */
static int
spend(
	struct chain_state *state,
	size_t steps)
{
	/* Both limits are on the steps so far. */
	state->steps += steps;
	if (state->steps > ZED_RX_CHAIN_STEPS || state->steps > state->allowed)
		return CHAIN_LONG;

	/* Succeeded: there is room for more. */
	return 0;
}
