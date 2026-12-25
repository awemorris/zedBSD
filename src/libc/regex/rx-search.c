/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The search for matches with back references.
 *
 * What is left to match is a chain of goals (rx-memo.h).  A probe asks
 * whether a goal can be carried through to the end from a position, trying its
 * ways one after another and going back when one fails.  A walk takes the ways
 * in the order of preference, at each step the first one that a probe says can
 * be carried through, and so settles the ends and the groups as the resolver of
 * rx-resolve.h does.  A way is worked out from a small cursor, one at a time,
 * and the probe and the walk take their ways from the same function, so they
 * agree on what the ways are.
 *
 * The window may end before the subject does (window->at_end is 0).  A match
 * found inside it is one, but that there is none, or that one is the longest,
 * can be said only when the text after the window cannot change it.  A probe
 * drops a way that depends on that text and sets a flag, and the search then
 * answers that the window is too short (ZED_RX_SEARCH_MORE) rather than that
 * there is no match; a walk answers the same when a way it prefers depends on
 * that text.  A search of such a window that takes too many steps for its size
 * is given up (ZED_RX_SEARCH_LONG).  When the window ends with the subject,
 * none of this applies.
 *
 * Neither the probe nor the walk calls itself; what they have to come back to
 * is kept in arrays on the heap.
 */

#include "src/libc/regex/rx-search.h"

#include <stdlib.h>
#include <string.h>

/* The most groups a back reference can name. */
#define REFERENCED_MAX 9U

/* The words of a state: the goal and the position, then three for each group back references name. */
#define KEY_FIXED_WORDS 2U
#define KEY_GROUP_WORDS 3U
#define KEY_WORDS_MAX (KEY_FIXED_WORDS + KEY_GROUP_WORDS * REFERENCED_MAX)

/* A window has fewer characters than this, so that a position fits a word of a state. */
#define KEY_POSITIONS_MAX 0xfffffffeU

/* How many places the growing arrays of the search start with. */
#define ARRAY_ROOM_FIRST 32U

/* What a step of the probe answers when the state is one known to pass.  No error value of regcomp is negative. */
#define SEARCH_PASSES (-1)

/* How a goal is taken apart, which decides what its ways are. */
enum search_form {
	FORM_PASS,       /* CLOSE, BRANCH, STEP: go on with the next goal */
	FORM_REST,       /* the children of a concatenation from one on */
	FORM_REPEAT,     /* OPT, STAR, and a STAR that has gone round */
	FORM_LEAF,       /* a node whose ends are all that matters */
	FORM_BACKREF,    /* the string a group matched */
	FORM_END_FIRST,  /* a node whose end is chosen before its parts (walk only) */
	FORM_GROUP,
	FORM_CAT,
	FORM_ALT
};

/* The parts the ways of a repetition come in. */
enum search_part {
	PART_TIME,       /* one more time, not empty */
	PART_EMPTY,      /* the one empty time */
	PART_SKIP,       /* stop here */
	PART_NONE
};

/* One way of a goal: where it goes on, and with which goal. */
struct search_way {
	uint32_t goal;
	size_t position;
};

/* How far the ways of a goal have been given. */
struct search_cursor {
	/* Repetition: the number of the part being given; others: 1 once the only way is given. */
	unsigned part;

	/* The last end given, or ZED_RX_UNSET before the first. */
	size_t end;

	/* Alternation: the next branch to look at. */
	size_t child;
};

/* The values a group had before a write, so that the write can be taken back. */
struct search_undo {
	size_t group;
	size_t start;
	size_t end;
	size_t open;
};

/* A goal of the probe with ways left to try. */
struct search_choice {
	uint32_t goal;
	size_t position;
	struct search_cursor cursor;

	/* The lengths of the trail and of the path to go back to. */
	size_t trail;
	size_t path;
};

/* An alternation whose branches the walk is going through. */
struct search_trial {
	const struct zed_rx_node *node;

	/* The number of the BRANCH goal every branch ends in. */
	uint32_t branch;

	/* Where the alternation begins, and the longest end of a branch so far. */
	size_t start;
	size_t best;

	/* The next branch to look at. */
	size_t child;

	/* Where the group values of the best branch are kept. */
	size_t saved;
};

/* Everything one search works with; freed by search_close. */
struct search {
	struct zed_rx_context *context;
	const struct zed_rx_node *root;

	struct zed_rx_goals goals;
	struct zed_rx_visited visited;
	struct zed_rx_memo memo;

	/* 1 when the window ends before the subject does. */
	int cut;

	/* 1 while a probe looks for the highest end. */
	int longest;

	/*
	 * 1 once a probe has dropped a way that depends on the text after the
	 * window.  It belongs to the states in visited and stays set as long as
	 * they do; probe_alone puts both aside and back together.
	 */
	int edge;

	/* The steps the probes have taken in a cut window, and the most they and the sweeps may take. */
	size_t steps;
	size_t steps_max;
	size_t swept_max;

	/* Where each group that is being matched was opened (ZED_RX_UNSET when none); owned. */
	size_t *open;

	/* The groups back references name, in the order their values come in a state. */
	size_t referenced[REFERENCED_MAX];
	size_t referenced_count;

	/* The state being looked up. */
	uint32_t key[KEY_WORDS_MAX];

	/* The group values to put back; owned. */
	struct search_undo *trail;
	size_t trail_count;
	size_t trail_room;

	/* The goals of the probe with ways left; owned. */
	struct search_choice *choice;
	size_t choice_count;
	size_t choice_room;

	/* The states of the probe's own branch, visited.width words each; owned. */
	uint32_t *path;
	size_t path_count;
	size_t path_room;

	/* The alternations the walk is in; owned. */
	struct search_trial *trial;
	size_t trial_count;
	size_t trial_room;

	/* The group values the alternations keep, two for each group; owned. */
	size_t *saved;
	size_t saved_count;
	size_t saved_room;
};

static int search_open(struct search *search, struct zed_rx_context *context);
static size_t part_budget(size_t positions, size_t per_position);
static void search_close(struct search *search);
static int ends_of(struct search *search, const struct zed_rx_node *node, size_t position, const struct zed_rx_bits **ends, int *open);
static int edge_met(struct search *search, int probing);
static int search_starts(struct search *search, enum zed_rx_want want, size_t *start, size_t *end);
static int search_from(struct search *search, enum zed_rx_want want, size_t at, size_t *end);
static int probe(struct search *search, uint32_t number, size_t position, int far, size_t *reached);
static int probe_alone(struct search *search, const struct zed_rx_node *node, size_t position, size_t *reached);
static int probe_far_end(struct search *search, const struct zed_rx_node *node, size_t start, size_t position, size_t *found, size_t *bound);
static int probe_enter(struct search *search, struct search_way *way);
static int probe_back(struct search *search, struct search_way *way);
static int probe_passes(struct search *search);
static int walk(struct search *search, uint32_t number, size_t position, size_t *end);
static int walk_step(struct search *search, struct search_way *way);
static int walk_choose(struct search *search, struct search_way *way);
static int walk_lost(void);
static int trial_begin(struct search *search, struct search_way *way);
static int trial_branch(struct search *search, struct search_way *way);
static int trial_end(struct search *search, struct search_way *way);
static enum search_form form_of(const struct zed_rx_goal *goal, int probing);
static int form_is_single(enum search_form form, const struct zed_rx_goal *goal);
static int enter_goal(struct search *search, const struct zed_rx_goal *goal, size_t position, enum search_form form);
static int group_write(struct search *search, size_t group, size_t start, size_t end, size_t open);
static int groups_unset(struct search *search, const struct zed_rx_node *node);
static void undo_to(struct search *search, size_t count);
static int goal_make(struct search *search, enum zed_rx_goal_kind kind, const struct zed_rx_node *node, size_t index, size_t end, uint32_t next, uint32_t *number);
static int next_way(struct search *search, uint32_t number, size_t position, int probing, struct search_cursor *cursor, struct search_way *way);
static int next_pass(const struct zed_rx_goal *goal, size_t position, struct search_cursor *cursor, struct search_way *way);
static int next_group(struct search *search, const struct zed_rx_goal *goal, size_t position, struct search_cursor *cursor, struct search_way *way);
static int next_cat(struct search *search, const struct zed_rx_goal *goal, size_t position, struct search_cursor *cursor, struct search_way *way);
static int next_rest(struct search *search, const struct zed_rx_goal *goal, size_t position, int probing, struct search_cursor *cursor, struct search_way *way);
static int next_leaf(struct search *search, const struct zed_rx_goal *goal, size_t position, int probing, struct search_cursor *cursor, struct search_way *way);
static int next_backref(struct search *search, const struct zed_rx_goal *goal, size_t position, int probing, struct search_cursor *cursor, struct search_way *way);
static int next_end_first(struct search *search, const struct zed_rx_goal *goal, size_t position, struct search_cursor *cursor, struct search_way *way);
static int next_alt(struct search *search, const struct zed_rx_goal *goal, size_t position, struct search_cursor *cursor, struct search_way *way);
static int next_repeat(struct search *search, const struct zed_rx_goal *goal, size_t position, int probing, struct search_cursor *cursor, struct search_way *way);
static int next_time(struct search *search, const struct zed_rx_goal *goal, size_t position, int probing, struct search_cursor *cursor, struct search_way *way);
static int next_empty(struct search *search, const struct zed_rx_goal *goal, size_t position, struct search_way *way);
static enum search_part repeat_part(const struct zed_rx_goal *goal, unsigned number);
static const struct zed_rx_node *repeat_body(const struct zed_rx_node *node, const struct zed_rx_node **chain);
static int cursor_once(struct search_cursor *cursor);
static int pick_end(struct search_cursor *cursor, const struct zed_rx_bits *ends, const struct zed_rx_bits *other, size_t low, size_t end, int ascending, size_t *chosen);
static int end_allows(size_t end, size_t position);
static void *array_grow(void *array, size_t *room, size_t size);

/*
 * Looks in the window of a context for the leftmost match of the root, with
 * the choices the resolver would make.
 *
 * Procedure referenced: POSIX.1-2024 XBD 9.1 (the leftmost of the matches,
 * then the longest, with subpatterns taking the longest from left to right)
 * and 9.3.6 (a back reference matches the string its subexpression matched).
 */
int
__zed_rx_search(
	struct zed_rx_context *context,
	enum zed_rx_want want,
	size_t *start,
	size_t *end)
{
	struct search search;
	int status;

	/* A state holds a position in a word; a longer window cannot be searched. */
	if (context->window->count >= KEY_POSITIONS_MAX)
		return REG_ESPACE;

	/* Starts with every group unset, group 0 too. */
	__zed_rx_context_unset(context, 0, context->compiled->tree.group_count + 1);

	/* Makes what the search works with. */
	status = search_open(&search, context);
	if (status != REG_OK) {
		search_close(&search);
		return status;
	}

	/* Tries the starts from the leftmost on. */
	status = search_starts(&search, want, start, end);

	/* Frees what the search worked with, whether it succeeded or not. */
	search_close(&search);

	/* Propagates no match, or a failure. */
	if (status != REG_OK)
		return status;

	/* Succeeded: start and end, and the groups asked for, are set. */
	return REG_OK;
}

/* Makes the tables of a search; what was made is freed by search_close even on failure. */
static int
search_open(
	struct search *search,
	struct zed_rx_context *context)
{
	const struct zed_rx_tree *tree;
	size_t count;
	size_t group;
	int status;

	/* Starts from a search that owns nothing. */
	memset(search, 0, sizeof *search);
	tree = &context->compiled->tree;
	search->context = context;
	search->root = tree->root;

	/* A window cut short leaves what follows it unknown, and is searched only so far. */
	if (context->window->at_end == 0)
		search->cut = 1;
	search->steps_max = part_budget(context->window->count + 1, ZED_RX_PART_STEPS);
	search->swept_max = part_budget(context->window->count + 1, ZED_RX_PART_SWEPT);

	/* Lists the groups back references name. */
	for (group = 1; group <= REFERENCED_MAX; group++) {
		if ((tree->referenced & (1U << group)) != 0 && group <= tree->group_count) {
			search->referenced[search->referenced_count] = group;
			search->referenced_count++;
		}
	}

	/* A state is as wide as the groups listed make it. */
	__zed_rx_goals_init(&search->goals);
	__zed_rx_visited_init(&search->visited, KEY_FIXED_WORDS + KEY_GROUP_WORDS * search->referenced_count);

	/* Makes the sets of positions to remember. */
	status = __zed_rx_memo_init(&search->memo, context);
	if (status != REG_OK)
		return status;

	/* Allocates the places where the groups were opened, none open yet. */
	count = tree->group_count + 1;
	if (count > SIZE_MAX / sizeof *search->open)
		return REG_ESPACE;
	search->open = malloc(count * sizeof *search->open);
	if (search->open == NULL)
		return REG_ESPACE;

	/* Marks every group as not open. */
	for (group = 0; group < count; group++)
		search->open[group] = ZED_RX_UNSET;

	/* Succeeded: the search is ready. */
	return REG_OK;
}

/* Gives positions times per_position, or the largest size when that does not fit. */
static size_t
part_budget(
	size_t positions,
	size_t per_position)
{
	/* A budget too large for a size is never reached anyway. */
	if (per_position != 0 && positions > SIZE_MAX / per_position)
		return SIZE_MAX;

	/* The budget of the whole window. */
	return positions * per_position;
}

/* Frees everything a search owns. */
static void
search_close(
	struct search *search)
{
	/* Frees the tables of goals, states and sets. */
	__zed_rx_goals_free(&search->goals);
	__zed_rx_visited_free(&search->visited);
	__zed_rx_memo_free(&search->memo);

	/* Frees the arrays. */
	free(search->open);
	free(search->trail);
	free(search->choice);
	free(search->path);
	free(search->trial);
	free(search->saved);
}

/*
 * Gives the ends of a node begun at position, and whether it may also end past
 * the window.  Once the end of a match is settled inside the window, cut is 0
 * and nothing past it matters.
 */
static int
ends_of(
	struct search *search,
	const struct zed_rx_node *node,
	size_t position,
	const struct zed_rx_bits **ends,
	int *open)
{
	int status;

	status = __zed_rx_memo_ends(&search->memo, node, position, ends, open);
	if (status != REG_OK)
		return status;
	if (search->cut == 0)
		*open = 0;

	/* Succeeded: ends and open say where the node can end. */
	return REG_OK;
}

/*
 * Meets a way that depends on the text after the window.  A walk must stop and
 * ask for more text; a probe drops that way only, remembering that it did.
 */
static int
edge_met(
	struct search *search,
	int probing)
{
	/* A walk cannot choose without the text. */
	if (probing == 0)
		return ZED_RX_SEARCH_MORE;

	/* The probe goes on through the other ways. */
	search->edge = 1;
	return REG_NOMATCH;
}

/*
 * Tries each position the root can begin at, from the lowest, until one gives a
 * match.  In a cut window every position is tried, and none left gives MORE.
 */
static int
search_starts(
	struct search *search,
	enum zed_rx_want want,
	size_t *start,
	size_t *end)
{
	const struct zed_rx_bits *starts;
	struct zed_rx_bits begins;
	size_t count;
	size_t at;
	int found;
	int status;

	count = search->context->window->count;

	/* In a cut window the root may begin where only the text after it lets it go on. */
	if (search->cut != 0) {
		/* Tries the starts one by one, the first first. */
		for (at = 0; at < count; at++) {
			status = search_from(search, want, at, end);
			if (status != REG_NOMATCH) {
				/* A match, or the first start that cannot be settled here. */
				*start = at;
				return status;
			}
		}

		/* No match begins in the window; one may begin after it. */
		*start = count;
		return ZED_RX_SEARCH_MORE;
	}

	/* Makes a set of its own, as the memo's sets change under later calls. */
	status = __zed_rx_bits_init(&begins, count + 1);
	if (status != REG_OK)
		return status;

	/* Finds where the root can begin, back references taken as any string. */
	status = __zed_rx_memo_starts(&search->memo, search->root, 0, ZED_RX_END_FREE, &starts);
	if (status != REG_OK) {
		__zed_rx_bits_free(&begins);
		return status;
	}
	__zed_rx_bits_copy(&begins, starts);

	/* Tries the starts in order; a state that failed for one start fails for the next. */
	status = REG_NOMATCH;
	for (at = 0; at <= count; at++) {
		found = __zed_rx_bits_lowest(&begins, at, count, &at);
		if (found == 0)
			break;

		status = search_from(search, want, at, end);
		if (status != REG_NOMATCH) {
			*start = at;
			break;
		}
	}

	/* Gives the set back. */
	__zed_rx_bits_free(&begins);

	/* Propagates no match, or a failure. */
	if (status != REG_OK)
		return status;

	/* Succeeded: the leftmost match is found. */
	return REG_OK;
}

/*
 * Looks for a match beginning at one position: finds its end, and with groups
 * walks to it.
 */
static int
search_from(
	struct search *search,
	enum zed_rx_want want,
	size_t at,
	size_t *end)
{
	uint32_t whole;
	size_t reached;
	int minimal;
	int far;
	int status;

	/* The whole expression, with any end. */
	status = goal_make(search, ZED_RX_GOAL_NODE, search->root, 0, ZED_RX_END_FREE, ZED_RX_GOAL_DONE, &whole);
	if (status != REG_OK)
		return status;

	/* A minimal repetition leaves the end to the parts, so the walk finds it. */
	minimal = 0;
	if ((search->root->flags & ZED_RX_NODE_HAS_MINIMAL) != 0)
		minimal = 1;

	/* Otherwise the longest end is looked for, unless any match will do. */
	far = 0;
	if (minimal == 0 && want != ZED_RX_WANT_ANY)
		far = 1;

	/* Asks whether there is a match here, and for the longest end. */
	search->longest = far;
	status = probe(search, whole, at, far, &reached);
	search->longest = 0;
	if (status != REG_OK)
		return status;

	/* Any match will do, or the longest end is the answer. */
	if (want == ZED_RX_WANT_ANY ||
	    (minimal == 0 && want != ZED_RX_WANT_GROUPS)) {
		*end = reached;
		return REG_OK;
	}

	/* The states of a longest end search say something else than a probe's, so they are forgotten. */
	if (minimal == 0) {
		/* The end is settled inside the window, so the walk depends on nothing after it. */
		search->cut = 0;

		__zed_rx_visited_clear(&search->visited);

		status = goal_make(search, ZED_RX_GOAL_NODE, search->root, 0, reached, ZED_RX_GOAL_DONE, &whole);
		if (status != REG_OK)
			return status;
	}

	/* Walks the choices to the end, which also sets the groups. */
	status = walk(search, whole, at, end);
	if (status != REG_OK)
		return status;

	/* Succeeded: the match and its groups are settled. */
	return REG_OK;
}

/*
 * Asks whether a goal can be carried through from a position, leaving the
 * groups as they were.  With far, goes on through every way and reports the
 * highest position the end was reached at; otherwise stops at the first and
 * reports that position (nothing when it stops at a state known to pass).  In a
 * cut window a failure, or an end not known to be the highest, gives MORE when
 * a way was dropped for the text after the window, and a probe that takes too
 * long gives LONG.
 */
static int
probe(
	struct search *search,
	uint32_t number,
	size_t position,
	int far,
	size_t *reached)
{
	struct search_way way;
	size_t base;
	size_t found;
	size_t bound;
	int status;

	*reached = ZED_RX_UNSET;
	base = search->trail_count;
	search->choice_count = 0;
	search->path_count = 0;
	found = ZED_RX_UNSET;
	bound = ZED_RX_UNSET;
	way.goal = number;
	way.position = position;

	/* Goes on way by way, and back when a way ends. */
	for (;;) {
		if (search->cut != 0) {
			/* A search of a part is given up when it costs more than it is worth. */
			search->steps++;
			if (search->steps > search->steps_max || search->memo.swept > search->swept_max) {
				status = ZED_RX_SEARCH_LONG;
				break;
			}

			/* A longer end than any found may depend on the text after the window. */
			if (far != 0 && search->edge != 0) {
				status = ZED_RX_SEARCH_MORE;
				break;
			}
		}

		/* Everything has matched, or a goal is to be taken. */
		if (way.goal == ZED_RX_GOAL_DONE) {
			/* The first end is enough without far. */
			if (far == 0) {
				*reached = way.position;
				status = REG_OK;
				break;
			}

			/* Records the end and goes on looking for a longer one. */
			status = probe_far_end(search, search->goals.goal[number].node, position, way.position, &found, &bound);
			if (status != REG_NOMATCH)
				break;
		} else {
			status = probe_enter(search, &way);
			if (status == REG_OK)
				continue;

			/* A state known to pass ends a probe that stops at the first end. */
			if (status == SEARCH_PASSES && far == 0) {
				status = REG_OK;
				break;
			}

			/* A failure ends the probe; no way on sends it back. */
			if (status != REG_NOMATCH && status != SEARCH_PASSES)
				break;
		}

		/* Takes the next way of the latest goal that has one. */
		status = probe_back(search, &way);
		if (status != REG_OK)
			break;
	}

	/* A way dropped for the text after the window may lead to a match, or to a longer one. */
	if (status == REG_NOMATCH && search->edge != 0)
		status = ZED_RX_SEARCH_MORE;

	/* A longest end search that went through every way succeeded when it reached an end at all. */
	if (far != 0) {
		if (status == REG_NOMATCH && found != ZED_RX_UNSET)
			status = REG_OK;
		*reached = found;
	}

	/* The states of the branch that succeeded are known to pass from now on. */
	if (far == 0 && status == REG_OK)
		status = probe_passes(search);

	/* Takes back every write of the groups. */
	undo_to(search, base);

	/* Propagates no match, or a failure. */
	if (status != REG_OK)
		return status;

	/* Succeeded: the goal can be carried through. */
	return REG_OK;
}

/*
 * Finds the highest end a node has from a position whatever follows it, with
 * its back references compared and the groups as they are.  Its states say
 * something else than those of the walk's probes, and edge tells about the
 * states of one set only, so it works on a set and an edge of its own.
 */
static int
probe_alone(
	struct search *search,
	const struct zed_rx_node *node,
	size_t position,
	size_t *reached)
{
	struct zed_rx_visited kept;
	uint32_t number;
	int edge;
	int status;

	/* The node with any end, and nothing after it. */
	status = goal_make(search, ZED_RX_GOAL_NODE, node, 0, ZED_RX_END_FREE, ZED_RX_GOAL_DONE, &number);
	if (status != REG_OK)
		return status;

	/* Looks for the highest end with the states and the edge of the walk put aside. */
	kept = search->visited;
	edge = search->edge;
	__zed_rx_visited_init(&search->visited, kept.width);
	search->edge = 0;
	search->longest = 1;
	status = probe(search, number, position, 1, reached);
	search->longest = 0;
	__zed_rx_visited_free(&search->visited);
	search->visited = kept;
	search->edge = edge;

	/* The end, or why there is none. */
	return status;
}

/*
 * Records an end a longest end search reached.  Stops it (REG_OK) once the
 * highest end the programs allow is reached, and lets it go on (REG_NOMATCH)
 * otherwise.  The programs are asked only after a first end, so that a start
 * that matches nothing costs no sweep to the end of the window.  A cut window
 * does not show the highest end they allow, so there every way is taken.
 */
static int
probe_far_end(
	struct search *search,
	const struct zed_rx_node *node,
	size_t start,
	size_t position,
	size_t *found,
	size_t *bound)
{
	const struct zed_rx_bits *ends;
	int any;
	int status;
	int open;

	/* Keeps the highest end. */
	if (*found == ZED_RX_UNSET || position > *found)
		*found = position;

	/* The programs know nothing past a cut window. */
	if (search->cut != 0)
		return REG_NOMATCH;

	/* Finds the highest end the node looked at can have from this start. */
	if (*bound == ZED_RX_UNSET) {
		status = __zed_rx_memo_ends(&search->memo, node, start, &ends, &open);
		if (status != REG_OK)
			return status;

		any = __zed_rx_bits_highest(ends, start, search->context->window->count, bound);
		if (any == 0)
			*bound = position;
	}

	/* No longer end can come. */
	if (*found >= *bound)
		return REG_OK;

	/* Goes on looking for a longer one. */
	return REG_NOMATCH;
}

/*
 * Takes one goal of the probe: looks up its state, writes its groups and goes
 * on with its first way.  Answers REG_OK with the way, REG_NOMATCH to go back,
 * SEARCH_PASSES for a state known to pass, or an error.
 *
 * Procedure referenced: Donald Michie, "'Memo' Functions and Machine
 * Learning", Nature 218, April 1968, pp. 19-22 (a state that was tried is not
 * tried again).
 */
static int
probe_enter(
	struct search *search,
	struct search_way *way)
{
	struct zed_rx_goal goal;
	struct search_cursor cursor;
	struct search_choice *choice;
	struct search_choice *larger;
	uint32_t *larger_path;
	enum search_form form;
	enum zed_rx_known known;
	uint32_t number;
	size_t position;
	size_t width;
	size_t group;
	size_t i;
	int keyed;
	int single;
	int status;

	/* Copies the goal, as making goals may move the table. */
	number = way->goal;
	position = way->position;
	goal = search->goals.goal[number];
	width = search->visited.width;

	/* Remembers the goals that can be reached over and over: rests, further times, and nodes back references depend on. */
	keyed = 0;
	if (goal.kind == ZED_RX_GOAL_REST || goal.kind == ZED_RX_GOAL_LOOP) {
		keyed = 1;
	} else if (goal.kind == ZED_RX_GOAL_NODE && (goal.node->flags & ZED_RX_NODE_LIVE) != 0) {
		keyed = 1;
	}

	/* Looks the state up before anything is written. */
	if (keyed != 0) {
		/* The state is the goal, the position and the groups back references name. */
		search->key[0] = number;
		search->key[1] = (uint32_t)position;
		for (i = 0; i < search->referenced_count; i++) {
			group = search->referenced[i];
			search->key[KEY_FIXED_WORDS + KEY_GROUP_WORDS * i] = (uint32_t)search->context->group_start[group];
			search->key[KEY_FIXED_WORDS + KEY_GROUP_WORDS * i + 1] = (uint32_t)search->context->group_end[group];
			search->key[KEY_FIXED_WORDS + KEY_GROUP_WORDS * i + 2] = (uint32_t)search->open[group];
		}

		/* A state seen before has been tried, or is known to pass. */
		status = __zed_rx_visited_add(&search->visited, search->key, &known);
		if (status != REG_OK)
			return status;
		if (known == ZED_RX_KNOWN_PASSES)
			return SEARCH_PASSES;
		if (known == ZED_RX_KNOWN_TRIED)
			return REG_NOMATCH;

		/* Makes room on the path. */
		if (search->path_count == search->path_room) {
			larger_path = array_grow(search->path, &search->path_room, width * sizeof *larger_path);
			if (larger_path == NULL)
				return REG_ESPACE;
			search->path = larger_path;
		}

		/* Puts the state on the path. */
		memcpy(search->path + search->path_count * width, search->key, width * sizeof *search->path);
		search->path_count++;
	}

	/* Writes what the goal writes before its ways are taken. */
	form = form_of(&goal, 1);
	status = enter_goal(search, &goal, position, form);
	if (status != REG_OK)
		return status;

	cursor.part = 0;
	cursor.end = ZED_RX_UNSET;
	cursor.child = 0;

	/* A goal with one way needs nothing to come back to. */
	single = form_is_single(form, &goal);
	if (single != 0) {
		status = next_way(search, number, position, 1, &cursor, way);
		if (status != REG_OK)
			return status;
		return REG_OK;
	}

	/* Makes room for one more choice. */
	if (search->choice_count == search->choice_room) {
		larger = array_grow(search->choice, &search->choice_room, sizeof *larger);
		if (larger == NULL)
			return REG_ESPACE;
		search->choice = larger;
	}

	/* Records the goal to come back to. */
	choice = &search->choice[search->choice_count];
	choice->goal = number;
	choice->position = position;
	choice->cursor = cursor;
	choice->trail = search->trail_count;
	choice->path = search->path_count;
	search->choice_count++;

	/* Takes its first way, or goes further back when it has none. */
	status = probe_back(search, way);
	if (status != REG_OK)
		return status;

	/* Succeeded: way says how to go on. */
	return REG_OK;
}

/* Takes the next way of the latest goal that has one; REG_NOMATCH when none is left. */
static int
probe_back(
	struct search *search,
	struct search_way *way)
{
	struct search_choice *choice;
	int status;

	/* Drops the goals that have no way left. */
	while (search->choice_count != 0) {
		/* Puts the groups and the path back as they were at the goal. */
		choice = &search->choice[search->choice_count - 1];
		undo_to(search, choice->trail);
		search->path_count = choice->path;

		/* Takes its next way, if it has one. */
		status = next_way(search, choice->goal, choice->position, 1, &choice->cursor, way);
		if (status != REG_NOMATCH)
			return status;

		search->choice_count--;
	}

	/* Every way has been tried. */
	return REG_NOMATCH;
}

/* Makes every state on the path one known to pass. */
static int
probe_passes(
	struct search *search)
{
	size_t width;
	size_t i;
	int status;

	/* Marks them from the first to the last. */
	width = search->visited.width;
	for (i = 0; i < search->path_count; i++) {
		status = __zed_rx_visited_pass(&search->visited, search->path + i * width);
		if (status != REG_OK)
			return status;
	}

	/* Succeeded: the branch is remembered. */
	return REG_OK;
}

/*
 * Follows the choices from a goal to the end, taking at each step the first way
 * that can be carried through, and sets the groups.  Stores the end.  The goal
 * can be carried through.
 */
static int
walk(
	struct search *search,
	uint32_t number,
	size_t position,
	size_t *end)
{
	struct search_way way;
	int status;

	search->trial_count = 0;
	search->saved_count = 0;
	way.goal = number;
	way.position = position;

	/* Takes one goal after another; a walk never goes back, so the trail is emptied. */
	while (way.goal != ZED_RX_GOAL_DONE) {
		search->trail_count = 0;

		status = walk_step(search, &way);
		if (status != REG_OK)
			return status;
	}

	*end = way.position;

	/* Succeeded: the groups are set and the end stored. */
	return REG_OK;
}

/* Takes one goal of the walk and moves way past it. */
static int
walk_step(
	struct search *search,
	struct search_way *way)
{
	struct zed_rx_goal goal;
	enum search_form form;
	int status;

	/* Copies the goal, as making goals may move the table. */
	goal = search->goals.goal[way->goal];

	/* The end of a branch the walk is trying. */
	if (goal.kind == ZED_RX_GOAL_BRANCH &&
	    search->trial_count != 0 &&
	    search->trial[search->trial_count - 1].branch == way->goal) {
		status = trial_end(search, way);
		if (status != REG_OK)
			return status;
		return REG_OK;
	}

	/* Writes what the goal writes before its ways are taken. */
	form = form_of(&goal, 0);
	status = enter_goal(search, &goal, way->position, form);
	if (status != REG_OK)
		return status;

	/* An alternation that leaves its end open is settled by trying every branch. */
	if (form == FORM_ALT && goal.end == ZED_RX_END_FREE) {
		status = trial_begin(search, way);
		if (status != REG_OK)
			return status;
		return REG_OK;
	}

	/* Every other goal takes the first way that can be carried through. */
	status = walk_choose(search, way);
	if (status != REG_OK)
		return status;

	/* Succeeded: way is past the goal. */
	return REG_OK;
}

/*
 * Moves way on to the first way of its goal that can be carried through.  The
 * last way is taken without asking, as the goal can be carried through.  When
 * the ways after the one held depend on the text after the window, the one held
 * is taken if it can be carried through, and MORE is answered if not.
 */
static int
walk_choose(
	struct search *search,
	struct search_way *way)
{
	struct search_cursor cursor;
	struct search_way held;
	struct search_way other;
	uint32_t number;
	size_t position;
	size_t reached;
	int status;

	number = way->goal;
	position = way->position;
	cursor.part = 0;
	cursor.end = ZED_RX_UNSET;
	cursor.child = 0;

	/* The goal can be carried through, so it has a way. */
	status = next_way(search, number, position, 0, &cursor, &held);
	if (status == REG_NOMATCH) {
		status = walk_lost();
		return status;
	}
	if (status != REG_OK)
		return status;

	/* Asks about the way held only when there is another one after it. */
	for (;;) {
		status = next_way(search, number, position, 0, &cursor, &other);
		if (status == REG_NOMATCH)
			break;
		if (status == ZED_RX_SEARCH_MORE) {
			/* The way held is preferred to the ones past the window, if it goes through. */
			status = probe(search, held.goal, held.position, 0, &reached);
			if (status == REG_NOMATCH)
				return ZED_RX_SEARCH_MORE;
			if (status != REG_OK)
				return status;
			break;
		}
		if (status != REG_OK)
			return status;

		status = probe(search, held.goal, held.position, 0, &reached);
		if (status == REG_OK)
			break;
		if (status != REG_NOMATCH)
			return status;

		held = other;
	}

	*way = held;

	/* Succeeded: way is the preferred way that can be carried through. */
	return REG_OK;
}

/*
 * Reports that the walk found no way where a probe said there was one, which
 * is an error of this matcher.  A debug build stops here.
 */
static int
walk_lost(void)
{
#ifdef ZED_RX_DEBUG
	abort();
#endif

	/* The match cannot be completed. */
	return REG_ESPACE;
}

/*
 * Starts to try the branches of the alternation of way's goal, which leaves its
 * end open: takes the first branch that can be carried through.
 */
static int
trial_begin(
	struct search *search,
	struct search_way *way)
{
	struct zed_rx_goal goal;
	struct search_trial *trial;
	struct search_trial *larger;
	size_t *larger_saved;
	uint32_t branch;
	size_t count;
	int status;

	/* Every branch ends in one BRANCH goal before the goal after the alternation. */
	goal = search->goals.goal[way->goal];
	status = goal_make(search, ZED_RX_GOAL_BRANCH, goal.node, 0, ZED_RX_END_FREE, goal.next, &branch);
	if (status != REG_OK)
		return status;

	/* Makes room for the group values of the best branch. */
	count = 2 * (goal.node->group_high - goal.node->group_low);
	while (search->saved_room - search->saved_count < count) {
		larger_saved = array_grow(search->saved, &search->saved_room, sizeof *larger_saved);
		if (larger_saved == NULL)
			return REG_ESPACE;
		search->saved = larger_saved;
	}

	/* Makes room for one more trial. */
	if (search->trial_count == search->trial_room) {
		larger = array_grow(search->trial, &search->trial_room, sizeof *larger);
		if (larger == NULL)
			return REG_ESPACE;
		search->trial = larger;
	}

	/* Records the alternation, no branch looked at yet. */
	trial = &search->trial[search->trial_count];
	trial->node = goal.node;
	trial->branch = branch;
	trial->start = way->position;
	trial->best = ZED_RX_UNSET;
	trial->child = 0;
	trial->saved = search->saved_count;
	search->saved_count += count;
	search->trial_count++;

	/* Goes into the first branch that can be carried through. */
	status = trial_branch(search, way);
	if (status == REG_NOMATCH) {
		status = walk_lost();
		return status;
	}
	if (status != REG_OK)
		return status;

	/* Succeeded: way is in the first branch. */
	return REG_OK;
}

/* Moves way into the next branch of the latest trial that can be carried through; REG_NOMATCH when none is left. */
static int
trial_branch(
	struct search *search,
	struct search_way *way)
{
	struct search_trial *trial;
	const struct zed_rx_bits *ends;
	const struct zed_rx_node *child;
	uint32_t number;
	size_t high;
	size_t reached;
	int any;
	int status;
	int open;

	trial = &search->trial[search->trial_count - 1];

	/* Takes the branches in order. */
	while (trial->child < trial->node->child_count) {
		child = trial->node->child[trial->child];
		trial->child++;

		/* Passes over a branch the programs cannot run from here, past the window included. */
		status = ends_of(search, child, trial->start, &ends, &open);
		if (status != REG_OK)
			return status;
		any = __zed_rx_bits_highest(ends, trial->start, search->context->window->count, &high);
		if (any == 0 && open == 0)
			continue;

		/* The branch begins with the groups of the alternation unset. */
		status = groups_unset(search, trial->node);
		if (status != REG_OK)
			return status;

		/* The branch, then the BRANCH goal of the trial. */
		status = goal_make(search, ZED_RX_GOAL_NODE, child, 0, ZED_RX_END_FREE, trial->branch, &number);
		if (status != REG_OK)
			return status;

		/* Asks whether this branch lets the rest be matched. */
		status = probe(search, number, trial->start, 0, &reached);
		if (status == REG_OK) {
			way->goal = number;
			way->position = trial->start;
			return REG_OK;
		}
		if (status != REG_NOMATCH)
			return status;
	}

	/* No branch is left. */
	return REG_NOMATCH;
}

/*
 * Takes the end of a branch of the latest trial: keeps it when it is the
 * longest, and goes on to the next branch, or with the best one past the
 * alternation.
 *
 * Procedure referenced: POSIX.1-2024 XBD 9.1 and 9.4.7 (the longest of the
 * alternatives, the earlier of two equal ones).
 */
static int
trial_end(
	struct search *search,
	struct search_way *way)
{
	struct search_trial *trial;
	const struct zed_rx_node *node;
	size_t group;
	size_t place;
	int status;

	trial = &search->trial[search->trial_count - 1];
	node = trial->node;

	/* Keeps the groups of a branch that ends later than any before. */
	if (trial->best == ZED_RX_UNSET || way->position > trial->best) {
		trial->best = way->position;
		place = trial->saved;
		for (group = node->group_low; group < node->group_high; group++) {
			search->saved[place] = search->context->group_start[group];
			search->saved[place + 1] = search->context->group_end[group];
			place += 2;
		}
	}

	/* Goes into the next branch when there is one. */
	status = trial_branch(search, way);
	if (status != REG_NOMATCH)
		return status;

	/* Puts back the groups of the best branch. */
	place = trial->saved;
	for (group = node->group_low; group < node->group_high; group++) {
		search->context->group_start[group] = search->saved[place];
		search->context->group_end[group] = search->saved[place + 1];
		place += 2;
	}

	/* Goes on past the alternation from where the best branch ends. */
	way->goal = search->goals.goal[trial->branch].next;
	way->position = trial->best;
	search->saved_count = trial->saved;
	search->trial_count--;

	/* Succeeded: the alternation is settled. */
	return REG_OK;
}

/*
 * Says how a goal is taken apart.  A probe takes a node no back reference
 * depends on as a leaf; only the walk chooses an end before taking a node
 * apart.
 */
static enum search_form
form_of(
	const struct zed_rx_goal *goal,
	int probing)
{
	const struct zed_rx_node *node;

	/* The goals that are not a node say what they are. */
	switch (goal->kind) {
	case ZED_RX_GOAL_CLOSE:
	case ZED_RX_GOAL_STEP:
	case ZED_RX_GOAL_BRANCH:
		return FORM_PASS;
	case ZED_RX_GOAL_REST:
		return FORM_REST;
	case ZED_RX_GOAL_LOOP:
		return FORM_REPEAT;
	default:
		break;
	}

	node = goal->node;

	/* A node with nothing to choose inside, and in a probe one without back references, only has ends. */
	if ((node->flags & ZED_RX_NODE_RESOLVE) == 0)
		return FORM_LEAF;
	if (probing != 0 && (node->flags & ZED_RX_NODE_LIVE) == 0)
		return FORM_LEAF;

	/* The kinds without children. */
	switch (node->kind) {
	case ZED_RX_EMPTY:
	case ZED_RX_CHAR:
	case ZED_RX_ANY:
	case ZED_RX_SET:
	case ZED_RX_ASSERT:
		return FORM_LEAF;
	case ZED_RX_BACKREF:
		return FORM_BACKREF;
	default:
		break;
	}

	/* A walk with an open end chooses it first: always for a minimal node, and where nothing minimal is inside. */
	if (probing == 0 && goal->end == ZED_RX_END_FREE) {
		if ((node->flags & ZED_RX_NODE_MINIMAL) != 0 || (node->flags & ZED_RX_NODE_HAS_MINIMAL) == 0)
			return FORM_END_FIRST;
	}

	/* The kinds with children. */
	switch (node->kind) {
	case ZED_RX_GROUP:
		return FORM_GROUP;
	case ZED_RX_CAT:
		return FORM_CAT;
	case ZED_RX_ALT:
		return FORM_ALT;
	default:
		break;
	}

	/* What is left is OPT and STAR. */
	return FORM_REPEAT;
}

/* Tells whether a goal can have no more than one way. */
static int
form_is_single(
	enum search_form form,
	const struct zed_rx_goal *goal)
{
	/* The forms that always go one way. */
	switch (form) {
	case FORM_PASS:
	case FORM_GROUP:
	case FORM_CAT:
	case FORM_BACKREF:
		return 1;
	default:
		break;
	}

	/* A leaf that must end at one position has that way or none. */
	if (form == FORM_LEAF && goal->end != ZED_RX_END_FREE)
		return 1;

	/* The goal may have several ways. */
	return 0;
}

/*
 * Writes the groups as taking a goal does, before any of its ways: a time of a
 * repetition and an alternation start with their groups unset, a group records
 * where it opens and, at its CLOSE, what it matched.
 */
static int
enter_goal(
	struct search *search,
	const struct zed_rx_goal *goal,
	size_t position,
	enum search_form form)
{
	const struct zed_rx_node *node;
	size_t group;
	int status;

	node = goal->node;

	/* One time of a repetition begins with its groups unset. */
	if (goal->kind == ZED_RX_GOAL_NODE && (node->flags & ZED_RX_NODE_ITERATION) != 0) {
		status = groups_unset(search, node);
		if (status != REG_OK)
			return status;
	}

	/* The group ends here; it is not open any more. */
	if (goal->kind == ZED_RX_GOAL_CLOSE) {
		group = node->value;
		status = group_write(search, group, search->open[group], position, ZED_RX_UNSET);
		if (status != REG_OK)
			return status;
	}

	/* The group opens here. */
	if (form == FORM_GROUP) {
		group = node->value;
		status = group_write(search, group, search->context->group_start[group], search->context->group_end[group], position);
		if (status != REG_OK)
			return status;
	}

	/* The branches not taken leave their groups unset. */
	if (form == FORM_ALT) {
		status = groups_unset(search, node);
		if (status != REG_OK)
			return status;
	}

	/* Succeeded: the groups are written. */
	return REG_OK;
}

/* Writes the values of one group, keeping the old ones on the trail. */
static int
group_write(
	struct search *search,
	size_t group,
	size_t start,
	size_t end,
	size_t open)
{
	struct zed_rx_context *context;
	struct search_undo *undo;
	struct search_undo *larger;

	context = search->context;

	/* A write that changes nothing needs nothing to take it back. */
	if (context->group_start[group] == start &&
	    context->group_end[group] == end &&
	    search->open[group] == open)
		return REG_OK;

	/* Makes room on the trail. */
	if (search->trail_count == search->trail_room) {
		larger = array_grow(search->trail, &search->trail_room, sizeof *larger);
		if (larger == NULL)
			return REG_ESPACE;
		search->trail = larger;
	}

	/* Keeps the old values. */
	undo = &search->trail[search->trail_count];
	undo->group = group;
	undo->start = context->group_start[group];
	undo->end = context->group_end[group];
	undo->open = search->open[group];
	search->trail_count++;

	/* Writes the new ones. */
	context->group_start[group] = start;
	context->group_end[group] = end;
	search->open[group] = open;

	/* Succeeded: the group is written. */
	return REG_OK;
}

/* Unsets every group in a node. */
static int
groups_unset(
	struct search *search,
	const struct zed_rx_node *node)
{
	size_t group;
	int status;

	/* Writes each group of the node as not taking part. */
	for (group = node->group_low; group < node->group_high; group++) {
		status = group_write(search, group, ZED_RX_UNSET, ZED_RX_UNSET, ZED_RX_UNSET);
		if (status != REG_OK)
			return status;
	}

	/* Succeeded: the groups are unset. */
	return REG_OK;
}

/* Takes back the writes made after the trail was count long. */
static void
undo_to(
	struct search *search,
	size_t count)
{
	const struct search_undo *undo;

	/* Puts the values back from the latest write on. */
	while (search->trail_count > count) {
		search->trail_count--;
		undo = &search->trail[search->trail_count];
		search->context->group_start[undo->group] = undo->start;
		search->context->group_end[undo->group] = undo->end;
		search->open[undo->group] = undo->open;
	}
}

/* Gives the number of a goal, making it if need be. */
static int
goal_make(
	struct search *search,
	enum zed_rx_goal_kind kind,
	const struct zed_rx_node *node,
	size_t index,
	size_t end,
	uint32_t next,
	uint32_t *number)
{
	struct zed_rx_goal goal;
	int status;

	goal.kind = kind;
	goal.node = node;
	goal.index = index;
	goal.end = end;
	goal.next = next;

	/* Equal goals share one number. */
	status = __zed_rx_goals_intern(&search->goals, &goal, number);
	if (status != REG_OK)
		return status;

	/* Succeeded: number is that of the goal. */
	return REG_OK;
}

/*
 * Stores the next way of a goal at a position, in the order of preference.
 * Answers REG_NOMATCH when there is no more.  The ways are the same for a probe
 * and for the walk but for the three places form_of and next_rest tell apart.
 *
 * Procedure referenced: POSIX.1-2024 XBD 9.1 (subpatterns take the longest
 * from left to right), 9.3.6 and 9.4.6 (repetitions, and a null expression
 * only when it is the only match of the repetition or is needed).
 */
static int
next_way(
	struct search *search,
	uint32_t number,
	size_t position,
	int probing,
	struct search_cursor *cursor,
	struct search_way *way)
{
	struct zed_rx_goal goal;
	enum search_form form;
	int status;

	/* Copies the goal, as making goals may move the table. */
	goal = search->goals.goal[number];
	form = form_of(&goal, probing);

	/* Each form gives its own ways. */
	switch (form) {
	case FORM_PASS:
		status = next_pass(&goal, position, cursor, way);
		break;
	case FORM_REST:
		status = next_rest(search, &goal, position, probing, cursor, way);
		break;
	case FORM_REPEAT:
		status = next_repeat(search, &goal, position, probing, cursor, way);
		break;
	case FORM_LEAF:
		status = next_leaf(search, &goal, position, probing, cursor, way);
		break;
	case FORM_BACKREF:
		status = next_backref(search, &goal, position, probing, cursor, way);
		break;
	case FORM_END_FIRST:
		status = next_end_first(search, &goal, position, cursor, way);
		break;
	case FORM_GROUP:
		status = next_group(search, &goal, position, cursor, way);
		break;
	case FORM_CAT:
		status = next_cat(search, &goal, position, cursor, way);
		break;
	default:
		status = next_alt(search, &goal, position, cursor, way);
		break;
	}

	/* Reports the way, no more ways, or the failure. */
	return status;
}

/* The one way past a CLOSE, a BRANCH, or a STEP whose time was not empty. */
static int
next_pass(
	const struct zed_rx_goal *goal,
	size_t position,
	struct search_cursor *cursor,
	struct search_way *way)
{
	int first;

	/* A time of a repetition that ends where it began does not count. */
	if (goal->kind == ZED_RX_GOAL_STEP && position == goal->index)
		return REG_NOMATCH;

	/* There is only the one way. */
	first = cursor_once(cursor);
	if (first == 0)
		return REG_NOMATCH;

	way->goal = goal->next;
	way->position = position;

	/* Succeeded: the next goal from the same position. */
	return REG_OK;
}

/* The one way of a group: its child, then the CLOSE of the group. */
static int
next_group(
	struct search *search,
	const struct zed_rx_goal *goal,
	size_t position,
	struct search_cursor *cursor,
	struct search_way *way)
{
	uint32_t close;
	int first;
	int status;

	/* There is only the one way. */
	first = cursor_once(cursor);
	if (first == 0)
		return REG_NOMATCH;

	/* The CLOSE records the group where the child ends. */
	status = goal_make(search, ZED_RX_GOAL_CLOSE, goal->node, 0, ZED_RX_END_FREE, goal->next, &close);
	if (status != REG_OK)
		return status;

	/* The child takes the group's end. */
	status = goal_make(search, ZED_RX_GOAL_NODE, goal->node->child[0], 0, goal->end, close, &way->goal);
	if (status != REG_OK)
		return status;

	way->position = position;

	/* Succeeded: into the child. */
	return REG_OK;
}

/* The one way of a concatenation: its children from the first. */
static int
next_cat(
	struct search *search,
	const struct zed_rx_goal *goal,
	size_t position,
	struct search_cursor *cursor,
	struct search_way *way)
{
	int first;
	int status;

	/* There is only the one way. */
	first = cursor_once(cursor);
	if (first == 0)
		return REG_NOMATCH;

	/* The children from the first one. */
	status = goal_make(search, ZED_RX_GOAL_REST, goal->node, 0, goal->end, goal->next, &way->goal);
	if (status != REG_OK)
		return status;

	way->position = position;

	/* Succeeded: into the children. */
	return REG_OK;
}

/*
 * The ways of the children of a concatenation from one on: the first of them,
 * then the rest.  The walk chooses the child's end, the longest first, where the
 * child has no minimal repetition or back reference of its own.  Where the end
 * of the concatenation is open in a cut window, the programs cannot say from
 * where the rest reaches it, and a longer end of the child past the window is
 * preferred to every one inside it.
 */
static int
next_rest(
	struct search *search,
	const struct zed_rx_goal *goal,
	size_t position,
	int probing,
	struct search_cursor *cursor,
	struct search_way *way)
{
	const struct zed_rx_node *node;
	const struct zed_rx_node *child;
	const struct zed_rx_bits *starts;
	const struct zed_rx_bits *ends;
	uint32_t rest;
	size_t end;
	size_t chosen;
	int reaches;
	int unknown;
	int first;
	int found;
	int status;
	int open;

	node = goal->node;
	child = node->child[goal->index];

	/* Looks whether the children from here on can reach the end at all, unless the window cannot say. */
	unknown = 0;
	if (search->cut != 0 && goal->end == ZED_RX_END_FREE)
		unknown = 1;
	if (unknown == 0) {
		status = __zed_rx_memo_starts(&search->memo, node, goal->index, goal->end, &starts);
		if (status != REG_OK)
			return status;
		reaches = __zed_rx_bits_test(starts, position);
		if (reaches == 0)
			return REG_NOMATCH;
	}

	/* The last child ends where the concatenation does; the others are followed by the rest. */
	rest = goal->next;
	end = goal->end;
	if (goal->index + 1 != node->child_count) {
		status = goal_make(search, ZED_RX_GOAL_REST, node, goal->index + 1, goal->end, goal->next, &rest);
		if (status != REG_OK)
			return status;

		/* The child settles its end itself, as the rest after it is asked anyway. */
		end = ZED_RX_END_FREE;
	}

	/* One way, when the child is last or settles its end itself. */
	if (goal->index + 1 == node->child_count ||
	    probing != 0 ||
	    (child->flags & (ZED_RX_NODE_HAS_MINIMAL | ZED_RX_NODE_HAS_BACKREF)) != 0) {
		first = cursor_once(cursor);
		if (first == 0)
			return REG_NOMATCH;

		status = goal_make(search, ZED_RX_GOAL_NODE, child, 0, end, rest, &way->goal);
		if (status != REG_OK)
			return status;

		way->position = position;
		return REG_OK;
	}

	/* The ends of the child from which the rest reaches the end, the longest first. */
	status = ends_of(search, child, position, &ends, &open);
	if (status != REG_OK)
		return status;
	if (unknown != 0) {
		/* A longer end past the window would come first; inside it the probe drops the ends the rest cannot follow. */
		if (open != 0) {
			status = edge_met(search, probing);
			return status;
		}
		found = pick_end(cursor, ends, NULL, position, ZED_RX_END_FREE, 0, &chosen);
	} else {
		status = __zed_rx_memo_starts(&search->memo, node, goal->index + 1, goal->end, &starts);
		if (status != REG_OK)
			return status;
		found = pick_end(cursor, ends, starts, position, ZED_RX_END_FREE, 0, &chosen);
	}
	if (found == 0)
		return REG_NOMATCH;

	/* The child up to the chosen end, then the rest. */
	status = goal_make(search, ZED_RX_GOAL_NODE, child, 0, chosen, rest, &way->goal);
	if (status != REG_OK)
		return status;

	way->position = position;

	/* Succeeded: the child up to the chosen end. */
	return REG_OK;
}

/*
 * The ways of a leaf: each end it can have, the longest first, or the shortest
 * for a minimal one.  An open end past a cut window comes before the ones inside
 * it for the longest first, and after them for the shortest first.
 */
static int
next_leaf(
	struct search *search,
	const struct zed_rx_goal *goal,
	size_t position,
	int probing,
	struct search_cursor *cursor,
	struct search_way *way)
{
	const struct zed_rx_bits *ends;
	size_t chosen;
	int ascending;
	int found;
	int status;
	int open;

	/* A minimal node prefers the shortest end.  A probe for any way takes it first too, away from the edge of a cut window. */
	ascending = 0;
	if ((goal->node->flags & ZED_RX_NODE_MINIMAL) != 0 ||
	    (search->cut != 0 && probing != 0 && search->longest == 0))
		ascending = 1;

	/* The ends of a leaf are exact inside the window, as it holds no back reference. */
	status = ends_of(search, goal->node, position, &ends, &open);
	if (status != REG_OK)
		return status;
	if (goal->end != ZED_RX_END_FREE)
		open = 0;

	/* A walk, and a probe for the longest end, need the ends past the window first. */
	if (open != 0 && ascending == 0 && (probing == 0 || search->longest != 0)) {
		status = edge_met(search, probing);
		return status;
	}

	found = pick_end(cursor, ends, NULL, position, goal->end, ascending, &chosen);
	if (found == 0) {
		/* The ends inside the window are spent; one past it may still go through. */
		if (open != 0) {
			status = edge_met(search, probing);
			return status;
		}
		return REG_NOMATCH;
	}

	way->goal = goal->next;
	way->position = chosen;

	/* Succeeded: past the leaf. */
	return REG_OK;
}

/*
 * The one way of a back reference: past a string equal to what its group
 * matched.
 *
 * Procedure referenced: POSIX.1-2024 XBD 9.3.6 (a back reference matches the
 * same string of characters as its subexpression did, and nothing when the
 * subexpression did not take part).  A string that runs past a cut window, and
 * agrees with the text up to its end, depends on the text after it.
 */
static int
next_backref(
	struct search *search,
	const struct zed_rx_goal *goal,
	size_t position,
	int probing,
	struct search_cursor *cursor,
	struct search_way *way)
{
	const struct zed_rx_window *window;
	size_t group;
	size_t from;
	size_t length;
	size_t compared;
	size_t i;
	int allowed;
	int first;
	int icase;
	int same;
	int status;

	/* There is only the one way. */
	first = cursor_once(cursor);
	if (first == 0)
		return REG_NOMATCH;

	window = search->context->window;
	group = goal->node->value;

	/* A group that did not take part matches nothing. */
	from = search->context->group_start[group];
	if (from == ZED_RX_UNSET || search->context->group_end[group] == ZED_RX_UNSET)
		return REG_NOMATCH;

	/* The string has to fit in the window, unless the window is cut and the end open. */
	length = search->context->group_end[group] - from;
	compared = length;
	if (length > window->count - position) {
		if (search->cut == 0 || goal->end != ZED_RX_END_FREE)
			return REG_NOMATCH;
		compared = window->count - position;
	} else {
		/* The goal has to be able to end after it. */
		allowed = end_allows(goal->end, position + length);
		if (allowed == 0)
			return REG_NOMATCH;
	}

	/* Compares the characters, ignoring case when regcomp was asked to. */
	icase = 0;
	if ((search->context->compiled->tree.cflags & REG_ICASE) != 0)
		icase = 1;
	for (i = 0; i < compared; i++) {
		same = __zed_rx_same(window->code[from + i], window->code[position + i], icase);
		if (same == 0)
			return REG_NOMATCH;
	}

	/* The rest of the string is past the window. */
	if (compared < length) {
		status = edge_met(search, probing);
		return status;
	}

	way->goal = goal->next;
	way->position = position + length;

	/* Succeeded: past the string. */
	return REG_OK;
}

/* The ways of a node whose end the walk chooses first: the node up to each end it can have. */
static int
next_end_first(
	struct search *search,
	const struct zed_rx_goal *goal,
	size_t position,
	struct search_cursor *cursor,
	struct search_way *way)
{
	const struct zed_rx_bits *ends;
	size_t chosen;
	int ascending;
	int found;
	int status;
	int open;

	/* A minimal node prefers the shortest end. */
	ascending = 0;
	if ((goal->node->flags & ZED_RX_NODE_MINIMAL) != 0)
		ascending = 1;

	/* The programs let a back reference be any string: the highest true end is asked for, and the ways begin there. */
	if (ascending == 0 && cursor->end == ZED_RX_UNSET && (goal->node->flags & ZED_RX_NODE_HAS_BACKREF) != 0) {
		status = probe_alone(search, goal->node, position, &chosen);
		if (status != REG_OK)
			return status;
		cursor->end = chosen + 1;
	}

	/* The ends from the programs may be too many; the probe of each way refuses those. */
	status = ends_of(search, goal->node, position, &ends, &open);
	if (status != REG_OK)
		return status;

	/* A longer end past a cut window would come before every one inside it, unless the highest end is known. */
	if (open != 0 && ascending == 0 && cursor->end == ZED_RX_UNSET) {
		status = edge_met(search, 0);
		return status;
	}

	found = pick_end(cursor, ends, NULL, position, ZED_RX_END_FREE, ascending, &chosen);
	if (found == 0) {
		/* The shortest first, the ends past the window come after those inside it. */
		if (open != 0 && ascending != 0) {
			status = edge_met(search, 0);
			return status;
		}
		return REG_NOMATCH;
	}

	/* The node again, with the chosen end. */
	status = goal_make(search, ZED_RX_GOAL_NODE, goal->node, 0, chosen, goal->next, &way->goal);
	if (status != REG_OK)
		return status;

	way->position = position;

	/* Succeeded: the node with its end decided. */
	return REG_OK;
}

/*
 * The ways of an alternation: its branches in order.  With an open end they end
 * in a BRANCH goal, which the walk needs to try each branch.
 */
static int
next_alt(
	struct search *search,
	const struct zed_rx_goal *goal,
	size_t position,
	struct search_cursor *cursor,
	struct search_way *way)
{
	const struct zed_rx_node *node;
	const struct zed_rx_node *child;
	const struct zed_rx_bits *ends;
	uint32_t after;
	size_t high;
	int reaches;
	int any;
	int status;
	int open;

	node = goal->node;

	/* Gives the next branch that the programs let reach an end. */
	while (cursor->child < node->child_count) {
		child = node->child[cursor->child];
		cursor->child++;

		/* Finds where the branch can end from here. */
		status = ends_of(search, child, position, &ends, &open);
		if (status != REG_OK)
			return status;

		/* The branch has to end at the goal's end, or anywhere when it is open. */
		if (goal->end != ZED_RX_END_FREE) {
			reaches = __zed_rx_bits_test(ends, goal->end);
			if (reaches == 0)
				continue;
			after = goal->next;
		} else {
			any = __zed_rx_bits_highest(ends, position, search->context->window->count, &high);
			if (any == 0 && open == 0)
				continue;

			status = goal_make(search, ZED_RX_GOAL_BRANCH, node, 0, ZED_RX_END_FREE, goal->next, &after);
			if (status != REG_OK)
				return status;
		}

		/* The branch, then what comes after it. */
		status = goal_make(search, ZED_RX_GOAL_NODE, child, 0, goal->end, after, &way->goal);
		if (status != REG_OK)
			return status;

		way->position = position;
		return REG_OK;
	}

	/* No branch is left. */
	return REG_NOMATCH;
}

/*
 * The ways of a repetition: one more time, the one empty time, or stopping,
 * in the order of preference.
 */
static int
next_repeat(
	struct search *search,
	const struct zed_rx_goal *goal,
	size_t position,
	int probing,
	struct search_cursor *cursor,
	struct search_way *way)
{
	enum search_part part;
	int first;
	int allowed;
	int status;

	/* A minimal repetition that stands where it has to end only stops. */
	if ((goal->node->flags & ZED_RX_NODE_MINIMAL) != 0 && goal->end == position) {
		first = cursor_once(cursor);
		if (first == 0)
			return REG_NOMATCH;

		way->goal = goal->next;
		way->position = position;
		return REG_OK;
	}

	/* Goes through the parts in order, giving every way of each. */
	for (;;) {
		part = repeat_part(goal, cursor->part);
		if (part == PART_NONE)
			break;

		/* One more time has its ways; the part is left when they are gone. */
		if (part == PART_TIME) {
			status = next_time(search, goal, position, probing, cursor, way);
			if (status != REG_NOMATCH)
				return status;
			cursor->part++;
			continue;
		}

		/* The other parts have one way at most. */
		cursor->part++;
		if (part == PART_EMPTY) {
			status = next_empty(search, goal, position, way);
			if (status != REG_NOMATCH)
				return status;
			continue;
		}

		/* Stopping needs the goal to be able to end here. */
		allowed = end_allows(goal->end, position);
		if (allowed != 0) {
			way->goal = goal->next;
			way->position = position;
			return REG_OK;
		}
	}

	/* Every part has been given. */
	return REG_NOMATCH;
}

/*
 * The ways of one more time of a repetition, not empty, from where the
 * repetition can go on.  The walk, for a body without a minimal repetition,
 * takes the ends one by one, the longest first.  Else there is one way that
 * leaves the end to the body: a minimal repetition decides it itself, and the
 * probe asks only whether there is a way, so the order of the ends does not
 * matter to it.  A goal for each end would multiply the states by the length
 * of the text for each level of nested repetitions.  Where the end of the
 * repetition is open in a cut window, the programs cannot say from where it can
 * go on, and a body that may end past the window can give one more time.  A body
 * with a back reference may have far fewer ends than the programs say, so the
 * walk begins at its highest true end.
 */
static int
next_time(
	struct search *search,
	const struct zed_rx_goal *goal,
	size_t position,
	int probing,
	struct search_cursor *cursor,
	struct search_way *way)
{
	const struct zed_rx_node *node;
	const struct zed_rx_node *body;
	const struct zed_rx_node *chain;
	const struct zed_rx_node *reach_node;
	const struct zed_rx_bits *ends;
	const struct zed_rx_bits *reach;
	uint32_t after;
	size_t reach_child;
	size_t limit;
	size_t end;
	size_t chosen;
	int body_end;
	int empty;
	int found;
	int status;
	int open;

	node = goal->node;
	body = repeat_body(node, &chain);

	/* The end is left to the body in a probe, and for a body with a minimal repetition. */
	body_end = probing;
	if ((body->flags & ZED_RX_NODE_HAS_MINIMAL) != 0)
		body_end = 1;

	/* Then there is one way only, given already. */
	if (body_end != 0 && cursor->end != ZED_RX_UNSET)
		return REG_NOMATCH;

	/* What comes after the time, and where the time may end so that it can go on. */
	reach_node = NULL;
	reach_child = 0;
	after = goal->next;
	status = REG_OK;
	if (node->kind == ZED_RX_STAR) {
		reach_node = node;
		status = goal_make(search, ZED_RX_GOAL_LOOP, node, 0, goal->end, goal->next, &after);
	} else if (chain != NULL) {
		reach_node = chain;
		reach_child = 1;
		status = goal_make(search, ZED_RX_GOAL_REST, chain, 1, goal->end, goal->next, &after);
	}
	if (status != REG_OK)
		return status;

	/* The highest true end of the body, where the walk has several ends to choose from; none higher can be taken. */
	if (body_end == 0 &&
	    reach_node != NULL &&
	    cursor->end == ZED_RX_UNSET &&
	    (body->flags & ZED_RX_NODE_HAS_BACKREF) != 0) {
		status = probe_alone(search, body, position, &chosen);
		if (status == REG_OK) {
			cursor->end = chosen + 1;
		} else if (status != ZED_RX_SEARCH_MORE) {
			/* No end at all, or a failure; an end hidden by a cut window leaves the ends of the programs. */
			return status;
		}
	}

	/* The ends of the body from here, and whether it can be empty here. */
	status = ends_of(search, body, position, &ends, &open);
	if (status != REG_OK)
		return status;
	if (goal->end != ZED_RX_END_FREE)
		open = 0;
	empty = __zed_rx_bits_test(ends, position);

	/* A walk choosing the longest end first needs the ends past the window before the ones inside it. */
	if (open != 0 && body_end == 0) {
		status = edge_met(search, 0);
		return status;
	}

	/* Keeps to the ends the rest can follow, or to the goal's end when nothing follows. */
	reach = NULL;
	limit = goal->end;
	if (reach_node != NULL) {
		if (search->cut == 0 || goal->end != ZED_RX_END_FREE) {
			status = __zed_rx_memo_starts(&search->memo, reach_node, reach_child, goal->end, &reach);
			if (status != REG_OK)
				return status;
		}
		limit = ZED_RX_END_FREE;
	}

	/* The next end past where the time begins; a body that may end past the window can take one with none here. */
	chosen = position;
	found = pick_end(cursor, ends, reach, position + 1, limit, 0, &chosen);
	if (found == 0) {
		if (open == 0)
			return REG_NOMATCH;
		cursor->end = position;
	}

	/* The end chosen, or left to the body; the last copy of a chain ends where the chain does. */
	end = chosen;
	if (body_end != 0) {
		if (node->kind == ZED_RX_OPT && chain == NULL && goal->end != ZED_RX_END_FREE) {
			end = goal->end;
		} else {
			end = ZED_RX_END_FREE;

			/* A body that can be empty must not be: the STEP refuses it. */
			if (empty != 0) {
				status = goal_make(search, ZED_RX_GOAL_STEP, node, position, ZED_RX_END_FREE, after, &after);
				if (status != REG_OK)
					return status;
			}
		}
	}

	/* The body, then what comes after the time. */
	status = goal_make(search, ZED_RX_GOAL_NODE, body, 0, end, after, &way->goal);
	if (status != REG_OK)
		return status;

	way->position = position;

	/* Succeeded: one more time of the repetition. */
	return REG_OK;
}

/*
 * The one empty time of a repetition that has taken none: it is not minimal,
 * the body can be empty here and the repetition may end here.  It ends the
 * repetition.
 */
static int
next_empty(
	struct search *search,
	const struct zed_rx_goal *goal,
	size_t position,
	struct search_way *way)
{
	const struct zed_rx_node *body;
	const struct zed_rx_node *chain;
	const struct zed_rx_bits *ends;
	int allowed;
	int empty;
	int status;
	int open;

	/* A repetition that has been through a time adds no empty one. */
	if ((goal->node->flags & ZED_RX_NODE_TAIL) != 0)
		return REG_NOMATCH;
	allowed = end_allows(goal->end, position);
	if (allowed == 0)
		return REG_NOMATCH;

	/* The body has to match nothing here. */
	body = repeat_body(goal->node, &chain);
	status = __zed_rx_memo_ends(&search->memo, body, position, &ends, &open);
	if (status != REG_OK)
		return status;
	empty = __zed_rx_bits_test(ends, position);
	if (empty == 0)
		return REG_NOMATCH;

	/* The body matching nothing, then what comes after the repetition. */
	status = goal_make(search, ZED_RX_GOAL_NODE, body, 0, position, goal->next, &way->goal);
	if (status != REG_OK)
		return status;

	way->position = position;

	/* Succeeded: the empty time. */
	return REG_OK;
}

/*
 * Gives the part of the ways of a repetition that comes in place number: a
 * minimal one prefers to stop, the others to go on, and only a repetition that
 * has not gone round yet may take the one empty time.
 */
static enum search_part
repeat_part(
	const struct zed_rx_goal *goal,
	unsigned number)
{
	/* A minimal repetition stops first, and takes no empty time. */
	if ((goal->node->flags & ZED_RX_NODE_MINIMAL) != 0) {
		if (number == 0)
			return PART_SKIP;
		if (number == 1)
			return PART_TIME;
		return PART_NONE;
	}

	/* A repetition that has gone round goes on or stops. */
	if (goal->kind == ZED_RX_GOAL_LOOP) {
		if (number == 0)
			return PART_TIME;
		if (number == 1)
			return PART_SKIP;
		return PART_NONE;
	}

	/* The others go on, take the empty time, or stop. */
	if (number == 0)
		return PART_TIME;
	if (number == 1)
		return PART_EMPTY;
	if (number == 2)
		return PART_SKIP;

	/* Every part is given. */
	return PART_NONE;
}

/*
 * Gives the body of one time of an OPT or STAR.  An OPT that is not the last
 * link of a chain holds a concatenation of the body and the next OPT, which is
 * stored in chain; otherwise chain is NULL.
 */
static const struct zed_rx_node *
repeat_body(
	const struct zed_rx_node *node,
	const struct zed_rx_node **chain)
{
	const struct zed_rx_node *body;

	body = node->child[0];
	*chain = NULL;

	/* A copy of the body is marked ITERATION; a link of a chain is not. */
	if (node->kind == ZED_RX_OPT && (body->flags & ZED_RX_NODE_ITERATION) == 0) {
		*chain = body;
		return body->child[0];
	}

	/* The child is the body. */
	return body;
}

/* Tells whether the only way of a goal is still to be given, and marks it given. */
static int
cursor_once(
	struct search_cursor *cursor)
{
	/* The way was given already. */
	if (cursor->part != 0)
		return 0;

	cursor->part = 1;

	/* It is given now. */
	return 1;
}

/*
 * Chooses the next end after the cursor's last one among the positions of ends
 * (and of other, when not NULL) from low on, only end itself unless it is open:
 * the highest first, or the lowest first with ascending.
 */
static int
pick_end(
	struct search_cursor *cursor,
	const struct zed_rx_bits *ends,
	const struct zed_rx_bits *other,
	size_t low,
	size_t end,
	int ascending,
	size_t *chosen)
{
	size_t high;
	int found;

	/* A given end leaves one position to look at. */
	high = ends->count - 1;
	if (end != ZED_RX_END_FREE) {
		if (end < low || end > high)
			return 0;
		low = end;
		high = end;
	}

	/* The ends given before are behind the cursor. */
	if (cursor->end != ZED_RX_UNSET) {
		if (ascending != 0) {
			if (cursor->end >= low)
				low = cursor->end + 1;
		} else {
			if (cursor->end == 0)
				return 0;
			if (cursor->end - 1 < high)
				high = cursor->end - 1;
		}
	}
	if (low > high)
		return 0;

	/* Looks in one set or in both. */
	if (ascending != 0) {
		if (other == NULL) {
			found = __zed_rx_bits_lowest(ends, low, high, chosen);
		} else {
			found = __zed_rx_bits_lowest_both(ends, other, low, high, chosen);
		}
	} else {
		if (other == NULL) {
			found = __zed_rx_bits_highest(ends, low, high, chosen);
		} else {
			found = __zed_rx_bits_highest_both(ends, other, low, high, chosen);
		}
	}
	if (found == 0)
		return 0;

	cursor->end = *chosen;

	/* An end was chosen. */
	return 1;
}

/* Tells whether a goal that must end at end, or anywhere, may end at position. */
static int
end_allows(
	size_t end,
	size_t position)
{
	/* An open end allows any position. */
	if (end == ZED_RX_END_FREE)
		return 1;
	if (end == position)
		return 1;

	/* The goal ends elsewhere. */
	return 0;
}

/*
 * Makes an array of places of size bytes twice as long, or gives it its first
 * places.  Returns the array, or NULL with the old one left as it was.
 */
static void *
array_grow(
	void *array,
	size_t *room,
	size_t size)
{
	void *larger;
	size_t count;

	/* Refuses a size in bytes that would not fit. */
	if (*room > SIZE_MAX / 2 / size)
		return NULL;

	/* Doubles the places, or gives the first ones. */
	count = *room * 2;
	if (count == 0)
		count = ARRAY_ROOM_FIRST;

	/* Moves the array to the larger one. */
	larger = realloc(array, count * size);
	if (larger == NULL)
		return NULL;

	*room = count;

	/* The longer array. */
	return larger;
}
