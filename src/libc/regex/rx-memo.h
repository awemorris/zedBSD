/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the search for back references remembers: what is left to match, the
 * states it has been in, and the sets of positions it has worked out.
 */

#ifndef SRC_LIBC_REGEX_RX_MEMO_H
#define SRC_LIBC_REGEX_RX_MEMO_H

#include "src/libc/regex/rx-resolve.h"

/* What a goal asks for. */
enum zed_rx_goal_kind {
	ZED_RX_GOAL_NODE,    /* node matches from here to end */
	ZED_RX_GOAL_REST,    /* the children index .. of the CAT node match from here to end */
	ZED_RX_GOAL_LOOP,    /* the STAR node has gone round: again, or stop at end */
	ZED_RX_GOAL_CLOSE,   /* the GROUP node ends here */
	ZED_RX_GOAL_STEP,    /* one time of the OPT or STAR node ends here, and is not empty: not at index */
	ZED_RX_GOAL_BRANCH   /* a branch of the ALT node ends here */
};

/* The number of no goal: everything has matched. */
#define ZED_RX_GOAL_DONE 0xffffffffU

/* The end of a goal is not decided yet. */
#define ZED_RX_END_FREE ((size_t)-1)

/* One thing left to match, and the number of the goal after it. */
struct zed_rx_goal {
	enum zed_rx_goal_kind kind;
	const struct zed_rx_node *node;

	/* REST: the first child left; STEP: the position where the time began; 0 in the others. */
	size_t index;

	/* NODE, REST, LOOP: the position where the goal ends, or ZED_RX_END_FREE; ZED_RX_END_FREE in the others. */
	size_t end;

	/* The next goal, or ZED_RX_GOAL_DONE. */
	uint32_t next;
};

/* Every goal made; equal goals have one number. */
struct zed_rx_goals {
	/* The goals by number; owned. */
	struct zed_rx_goal *goal;
	size_t count;
	size_t room;

	/* Open addressing: goal numbers, or ZED_RX_GOAL_DONE for an empty place; bucket_count is 0 or a power of two; owned. */
	uint32_t *bucket;
	size_t bucket_count;
};

/* Makes an empty table. */
void __zed_rx_goals_init(struct zed_rx_goals *goals);

/* Stores the number of a goal, making it if there is none like it.  Returns REG_OK or REG_ESPACE. */
int __zed_rx_goals_intern(struct zed_rx_goals *goals, const struct zed_rx_goal *goal, uint32_t *number);

/* Frees the table; it is then empty. */
void __zed_rx_goals_free(struct zed_rx_goals *goals);

/* What is known of a state. */
enum zed_rx_known {
	ZED_RX_KNOWN_NEW,       /* it was not in the set */
	ZED_RX_KNOWN_TRIED,     /* it was added, and nothing more is known */
	ZED_RX_KNOWN_PASSES     /* the expression can be matched to its end from it */
};

/* A set of states, each width words, with what is known of each; the first word is never ZED_RX_GOAL_DONE. */
struct zed_rx_visited {
	/* room places of width + 1 words (the state, then its zed_rx_known), open addressing; a first word ZED_RX_GOAL_DONE is an empty place; owned. */
	uint32_t *key;
	size_t width;
	size_t count;

	/* 0 or a power of two. */
	size_t room;
};

/* Makes an empty set for states of width words (at least 1). */
void __zed_rx_visited_init(struct zed_rx_visited *visited, size_t width);

/*
 * Stores in known what is known of a state, and adds the state as TRIED when
 * that is NEW.  The set forgets no state: it grows as long as memory lasts.
 * Returns REG_OK or REG_ESPACE.
 */
int __zed_rx_visited_add(struct zed_rx_visited *visited, const uint32_t *state, enum zed_rx_known *known);

/* Makes a state PASSES; a state that is not in the set is added as __zed_rx_visited_add does.  Returns REG_OK or REG_ESPACE. */
int __zed_rx_visited_pass(struct zed_rx_visited *visited, const uint32_t *state);

/* Removes every state. */
void __zed_rx_visited_clear(struct zed_rx_visited *visited);

/* Frees the set; it is then empty. */
void __zed_rx_visited_free(struct zed_rx_visited *visited);

/* One set of positions that was worked out. */
struct zed_rx_memo_entry {
	const struct zed_rx_node *node;

	/* ZED_RX_UNSET for ends; for starts the first child (0 for the whole node). */
	size_t child;

	/* For ends the start; for starts the end, or ZED_RX_END_FREE for any end. */
	size_t position;

	struct zed_rx_bits bits;

	/* For ends 1 when the node may also end past the window (see __zed_rx_memo_ends); for starts 0. */
	int open;

	/* The next entry of the same place of the table. */
	struct zed_rx_memo_entry *next;
};

/*
 * The sets asked for lately, in two halves: when the new half is full the old
 * one is freed and the new one becomes the old.  That happens at most once in
 * one call of __zed_rx_memo_ends or __zed_rx_memo_starts, and only before the
 * call looks for or makes any set; a call that needs many sets lets the new
 * half grow past its share.
 */
struct zed_rx_memo {
	struct zed_rx_context *context;

	/* half[0] is the new one; each has bucket_count places; owned. */
	struct zed_rx_memo_entry **half[2];
	size_t bucket_count;

	/* The bytes of the entries of each half. */
	size_t bytes[2];

	/* How many characters the sweeps that made the sets have gone over, at most. */
	size_t swept;
};

/* Makes an empty memo for the window of the context.  Returns REG_OK or REG_ESPACE (the memo is then empty). */
int __zed_rx_memo_init(struct zed_rx_memo *memo, struct zed_rx_context *context);

/*
 * Gives the positions where node, begun at start, can end (the back
 * references in it taken as any string).  The set stays valid until the
 * second call after this one of __zed_rx_memo_ends or __zed_rx_memo_starts.
 * *open is 1 when the window ends before the subject does and the node was
 * still going on at the end of the window, so that it may have ends past it;
 * otherwise 0, and the set holds every end.  Returns REG_OK or REG_ESPACE.
 */
int __zed_rx_memo_ends(struct zed_rx_memo *memo, const struct zed_rx_node *node, size_t start, const struct zed_rx_bits **ends, int *open);

/*
 * Gives the positions from which node can match up to end, or up to any
 * position when end is ZED_RX_END_FREE; for a CAT only its children child ..
 * one after another (child 0 for any other node).  Valid as long as the
 * result of __zed_rx_memo_ends.  Returns REG_OK or REG_ESPACE.
 */
int __zed_rx_memo_starts(struct zed_rx_memo *memo, const struct zed_rx_node *node, size_t child, size_t end, const struct zed_rx_bits **starts);

/* Frees every set; the memo is then empty. */
void __zed_rx_memo_free(struct zed_rx_memo *memo);

#endif
