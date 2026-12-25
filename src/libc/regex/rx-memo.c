/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the search for back references remembers: its goals, visited states and sets.
 *
 * Three hash tables live here.  The goals are kept by number, so that equal
 * goals have one number.  The visited states are kept with what is known of
 * each, all of them: they are what keeps the search from trying the same
 * state again, so the set grows as long as memory lasts.  The sets of
 * positions are kept in two halves, the older of which is dropped when the
 * newer one is past its share; forgetting a set costs one sweep to work it
 * out again.
 */

#include "src/libc/regex/rx-memo.h"

#include <stdlib.h>
#include <string.h>

/* The smallest room of the array of goals, and of its hash table. */
#define GOALS_ROOM_MIN 16U
#define GOALS_BUCKETS_MIN 32U

/* The smallest room of the set of states, in places. */
#define VISITED_ROOM_MIN 8U

/* The fewest and the most places of the hash table of one half of the sets. */
#define MEMO_BUCKETS_MIN 16U
#define MEMO_BUCKETS_MAX 4096U

/* The multiplier that spreads the words of a key: 2 to the 32nd divided by the golden ratio, made odd. */
#define HASH_MULTIPLIER 0x9e3779b1U

static uint32_t hash_word(uint32_t hash, uint32_t word);
static uint32_t hash_size(uint32_t hash, size_t value);
static uint32_t hash_goal(const struct zed_rx_goal *goal);
static uint32_t hash_state(const uint32_t *state, size_t width);
static int goals_equal(const struct zed_rx_goal *left, const struct zed_rx_goal *right);
static int goals_grow_array(struct zed_rx_goals *goals);
static int goals_grow_buckets(struct zed_rx_goals *goals);
static uint32_t *visited_find(const struct zed_rx_visited *visited, const uint32_t *state);
static uint32_t *visited_empty_place(uint32_t *key, size_t room, size_t width, const uint32_t *state);
static int visited_insert(struct zed_rx_visited *visited, const uint32_t *state, enum zed_rx_known known);
static int visited_make_room(struct zed_rx_visited *visited);
static size_t memo_bucket_count(size_t positions);
static size_t memo_entry_bytes(const struct zed_rx_memo *memo);
static size_t memo_place(const struct zed_rx_memo *memo, const struct zed_rx_node *node, size_t child, size_t position);
static struct zed_rx_memo_entry *memo_find(struct zed_rx_memo *memo, const struct zed_rx_node *node, size_t child, size_t position);
static struct zed_rx_memo_entry *memo_entry_new(const struct zed_rx_memo *memo, const struct zed_rx_node *node, size_t child, size_t position);
static void memo_entry_free(struct zed_rx_memo_entry *entry);
static void memo_link(struct zed_rx_memo *memo, struct zed_rx_memo_entry *entry);
static void memo_free_half(struct zed_rx_memo *memo, int half);
static void memo_rotate(struct zed_rx_memo *memo);
static int memo_make_starts(struct zed_rx_memo *memo, const struct zed_rx_node *node, size_t child, size_t end, struct zed_rx_memo_entry **made);
static int memo_add_starts(struct zed_rx_memo *memo, const struct zed_rx_node *node, size_t child, size_t end, const struct zed_rx_node *part, const struct zed_rx_bits *targets, size_t high, struct zed_rx_memo_entry **made);

/*
 * Makes an empty table of goals.
 */
void
__zed_rx_goals_init(
	struct zed_rx_goals *goals)
{
	/* An empty table has no memory; the first goal allocates it. */
	memset(goals, 0, sizeof *goals);
}

/*
 * Stores the number of a goal, making the goal if the table has none like it.
 *
 * Procedure referenced: Donald E. Knuth, The Art of Computer Programming,
 * Volume 3, 2nd ed., 1998, Section 6.4 (hashing with open addressing and
 * linear probing).
 */
int
__zed_rx_goals_intern(
	struct zed_rx_goals *goals,
	const struct zed_rx_goal *goal,
	uint32_t *number)
{
	uint32_t hash;
	uint32_t found;
	size_t mask;
	size_t place;
	int equal;
	int status;

	/* Hashes what the goal asks for. */
	hash = hash_goal(goal);

	/* Looks for a goal like this one, from its place on to the first empty one. */
	if (goals->bucket_count != 0) {
		mask = goals->bucket_count - 1;
		place = hash & mask;
		while (goals->bucket[place] != ZED_RX_GOAL_DONE) {
			/* Compares the goal that has this place. */
			found = goals->bucket[place];
			equal = goals_equal(&goals->goal[found], goal);
			if (equal != 0) {
				*number = found;
				return REG_OK;
			}

			/* Goes on to the next place. */
			place = (place + 1) & mask;
		}
	}

	/* Refuses a number that would reach the number of no goal. */
	if (goals->count >= ZED_RX_GOAL_DONE)
		return REG_ESPACE;

	/* Makes room for one more goal in the array. */
	if (goals->count == goals->room) {
		status = goals_grow_array(goals);
		if (status != REG_OK)
			return status;
	}

	/* Keeps the hash table at most half full, the new goal included. */
	if (goals->count + 1 > goals->bucket_count / 2) {
		status = goals_grow_buckets(goals);
		if (status != REG_OK)
			return status;
	}

	/* Finds the first empty place for the new goal. */
	mask = goals->bucket_count - 1;
	place = hash & mask;
	while (goals->bucket[place] != ZED_RX_GOAL_DONE)
		place = (place + 1) & mask;

	/* Stores the goal under the next number. */
	goals->goal[goals->count] = *goal;
	goals->bucket[place] = (uint32_t)goals->count;
	*number = (uint32_t)goals->count;
	goals->count++;

	/* Succeeded: the goal is in the table. */
	return REG_OK;
}

/*
 * Frees a table of goals; the table is then empty.
 */
void
__zed_rx_goals_free(
	struct zed_rx_goals *goals)
{
	/* Gives back the goals and the hash table. */
	free(goals->goal);
	free(goals->bucket);

	/* Leaves the table empty, so that a second call finds nothing to free. */
	memset(goals, 0, sizeof *goals);
}

/*
 * Makes an empty set of states of width words.
 */
void
__zed_rx_visited_init(
	struct zed_rx_visited *visited,
	size_t width)
{
	/* An empty set has no memory; the first state allocates it. */
	memset(visited, 0, sizeof *visited);
	visited->width = width;
}

/*
 * Stores what is known of a state, adding the state as tried when it was not
 * in the set.
 *
 * Procedure referenced: Donald Michie, "'Memo' Functions and Machine
 * Learning", Nature 218, April 1968, pp. 19-22 (remembering what was already
 * worked out); Donald E. Knuth, The Art of Computer Programming, Volume 3,
 * 2nd ed., 1998, Section 6.4 (open addressing with linear probing).
 */
int
__zed_rx_visited_add(
	struct zed_rx_visited *visited,
	const uint32_t *state,
	enum zed_rx_known *known)
{
	uint32_t *found;
	int status;

	/* Answers from the set, without changing what it knows. */
	found = visited_find(visited, state);
	if (found != NULL) {
		*known = (enum zed_rx_known)found[visited->width];
		return REG_OK;
	}

	/* Adds the state as one that was tried. */
	status = visited_insert(visited, state, ZED_RX_KNOWN_TRIED);
	if (status != REG_OK)
		return status;

	/* Tells the caller that nothing was known of the state. */
	*known = ZED_RX_KNOWN_NEW;

	/* Succeeded: the state is now in the set. */
	return REG_OK;
}

/*
 * Makes a state one from which the expression can be matched to its end.
 */
int
__zed_rx_visited_pass(
	struct zed_rx_visited *visited,
	const uint32_t *state)
{
	uint32_t *found;
	int status;

	/* Changes what is known of a state that is in the set. */
	found = visited_find(visited, state);
	if (found != NULL) {
		found[visited->width] = ZED_RX_KNOWN_PASSES;
		return REG_OK;
	}

	/* Adds a state that is not in the set. */
	status = visited_insert(visited, state, ZED_RX_KNOWN_PASSES);
	if (status != REG_OK)
		return status;

	/* Succeeded: the set knows that the state passes. */
	return REG_OK;
}

/*
 * Removes every state of a set, keeping its memory.
 */
void
__zed_rx_visited_clear(
	struct zed_rx_visited *visited)
{
	/* A set that never had a state has no places to empty. */
	if (visited->key == NULL)
		return;

	/* Makes every word the number of no goal, which marks each place empty. */
	memset(visited->key, 0xff, visited->room * (visited->width + 1) * sizeof *visited->key);
	visited->count = 0;
}

/*
 * Frees a set of states; the set is then empty.
 */
void
__zed_rx_visited_free(
	struct zed_rx_visited *visited)
{
	/* Gives back the places. */
	free(visited->key);

	/* Leaves the set empty, keeping the width of its states. */
	visited->key = NULL;
	visited->count = 0;
	visited->room = 0;
}

/*
 * Makes an empty memo for the window of a context.
 */
int
__zed_rx_memo_init(
	struct zed_rx_memo *memo,
	struct zed_rx_context *context)
{
	size_t buckets;

	/* Starts from an empty memo, so that freeing it is safe from here on. */
	memset(memo, 0, sizeof *memo);
	memo->context = context;

	/* Sizes the tables by the window, as the sets are asked for at its positions. */
	buckets = memo_bucket_count(context->window->count);

	/* Allocates the table of the new half. */
	memo->half[0] = calloc(buckets, sizeof *memo->half[0]);
	if (memo->half[0] == NULL) {
		__zed_rx_memo_free(memo);
		return REG_ESPACE;
	}

	/* Allocates the table of the old half. */
	memo->half[1] = calloc(buckets, sizeof *memo->half[1]);
	if (memo->half[1] == NULL) {
		__zed_rx_memo_free(memo);
		return REG_ESPACE;
	}

	/* Records the size, which both tables share. */
	memo->bucket_count = buckets;

	/* Succeeded: the memo is ready and holds no set. */
	return REG_OK;
}

/*
 * Gives the positions where a node, begun at a position, can end.
 *
 * Procedure referenced: Donald Michie, "'Memo' Functions and Machine
 * Learning", Nature 218, April 1968, pp. 19-22 (remembering what was already
 * worked out).
 */
int
__zed_rx_memo_ends(
	struct zed_rx_memo *memo,
	const struct zed_rx_node *node,
	size_t start,
	const struct zed_rx_bits **ends,
	int *open)
{
	struct zed_rx_memo_entry *entry;
	size_t reached;
	int status;

	/* Drops the older half before this call looks for or makes any set. */
	memo_rotate(memo);

	/* Sweeps the node only when the set is not remembered. */
	entry = memo_find(memo, node, ZED_RX_UNSET, start);
	if (entry == NULL) {
		/* Allocates the set to fill. */
		entry = memo_entry_new(memo, node, ZED_RX_UNSET, start);
		if (entry == NULL)
			return REG_ESPACE;

		/* Sweeps the node forward from the start to the end of the window. */
		status = __zed_rx_ends(memo->context, node, start, memo->context->window->count, &entry->bits, &reached);
		if (status != REG_OK) {
			memo_entry_free(entry);
			return status;
		}

		/* A sweep that reached the end of a window cut short may go on past it. */
		entry->open = 0;
		if (reached == memo->context->window->count && memo->context->window->at_end == 0)
			entry->open = 1;
		memo->swept += reached - start;

		/* Keeps the finished set. */
		memo_link(memo, entry);
	}

	/* Lends the caller the positions of the set. */
	*ends = &entry->bits;
	*open = entry->open;

	/* Succeeded: the set is in the new half. */
	return REG_OK;
}

/*
 * Gives the positions from which a node, or the last children of a
 * concatenation, can match up to a given end.
 */
int
__zed_rx_memo_starts(
	struct zed_rx_memo *memo,
	const struct zed_rx_node *node,
	size_t child,
	size_t end,
	const struct zed_rx_bits **starts)
{
	struct zed_rx_memo_entry *entry;
	int status;

	/* Drops the older half before this call looks for or makes any set. */
	memo_rotate(memo);

	/* Sweeps only when the set is not remembered. */
	entry = memo_find(memo, node, child, end);
	if (entry == NULL) {
		status = memo_make_starts(memo, node, child, end, &entry);
		if (status != REG_OK)
			return status;

		/* Counts what the backward sweep went over: at most the window up to end. */
		if (end == ZED_RX_END_FREE) {
			memo->swept += memo->context->window->count;
		} else {
			memo->swept += end;
		}
	}

	/* Lends the caller the positions of the set. */
	*starts = &entry->bits;

	/* Succeeded: the set is in the new half. */
	return REG_OK;
}

/*
 * Frees every set of a memo; the memo is then empty.
 */
void
__zed_rx_memo_free(
	struct zed_rx_memo *memo)
{
	/* Gives back the sets of both halves. */
	memo_free_half(memo, 0);
	memo_free_half(memo, 1);

	/* Gives back the two tables. */
	free(memo->half[0]);
	free(memo->half[1]);

	/* Leaves the memo empty, so that a second call finds nothing to free. */
	memset(memo, 0, sizeof *memo);
}

/* Mixes one word of a key into its hash. */
static uint32_t
hash_word(
	uint32_t hash,
	uint32_t word)
{
	/* Takes the word in, spreads it upward, and folds the high bits back down. */
	hash ^= word;
	hash *= HASH_MULTIPLIER;
	hash ^= hash >> 15;

	/* The hash with the word in it. */
	return hash;
}

/* Mixes a size into a hash, as two words. */
static uint32_t
hash_size(
	uint32_t hash,
	size_t value)
{
	/* The low half, then the high half; shifting twice is defined where size_t has 32 bits. */
	hash = hash_word(hash, (uint32_t)value);
	hash = hash_word(hash, (uint32_t)(value >> 16 >> 16));

	/* The hash with the size in it. */
	return hash;
}

/* Gives the hash of everything that makes a goal. */
static uint32_t
hash_goal(
	const struct zed_rx_goal *goal)
{
	uint32_t hash;

	/* Takes in the fields one after another; the node is known by its address. */
	hash = hash_word(0, (uint32_t)goal->kind);
	hash = hash_size(hash, (size_t)(uintptr_t)goal->node);
	hash = hash_size(hash, goal->index);
	hash = hash_size(hash, goal->end);
	hash = hash_word(hash, goal->next);

	/* The hash of the goal. */
	return hash;
}

/* Gives the hash of a state. */
static uint32_t
hash_state(
	const uint32_t *state,
	size_t width)
{
	uint32_t hash;
	size_t i;

	/* Takes in the words one after another. */
	hash = 0;
	for (i = 0; i < width; i++)
		hash = hash_word(hash, state[i]);

	/* The hash of the state. */
	return hash;
}

/* Tells whether two goals ask for the same thing. */
static int
goals_equal(
	const struct zed_rx_goal *left,
	const struct zed_rx_goal *right)
{
	/* Goals that ask for different kinds of work are not the same. */
	if (left->kind != right->kind)
		return 0;

	/* Nor are goals of different nodes. */
	if (left->node != right->node)
		return 0;

	/* Nor goals that begin at different children or times. */
	if (left->index != right->index)
		return 0;

	/* Nor goals that end at different positions. */
	if (left->end != right->end)
		return 0;

	/* Nor goals that go on differently. */
	if (left->next != right->next)
		return 0;

	/* Every field is equal. */
	return 1;
}

/* Doubles the room of the array of goals; the array is unchanged when it cannot. */
static int
goals_grow_array(
	struct zed_rx_goals *goals)
{
	struct zed_rx_goal *array;
	size_t room;

	/* Refuses a size in bytes that would not fit. */
	if (goals->room > SIZE_MAX / 2 / sizeof *goals->goal)
		return REG_ESPACE;

	/* Doubles the room, or gives the first one. */
	room = goals->room * 2;
	if (room == 0)
		room = GOALS_ROOM_MIN;

	/* Moves the goals to the larger array. */
	array = realloc(goals->goal, room * sizeof *goals->goal);
	if (array == NULL)
		return REG_ESPACE;

	/* Takes the larger array into use. */
	goals->goal = array;
	goals->room = room;

	/* Succeeded: the array has room for one more goal. */
	return REG_OK;
}

/* Doubles the hash table of the goals and puts every goal in its new place. */
static int
goals_grow_buckets(
	struct zed_rx_goals *goals)
{
	uint32_t *bucket;
	uint32_t hash;
	size_t count;
	size_t mask;
	size_t place;
	size_t i;

	/* Refuses a size in bytes that would not fit. */
	if (goals->bucket_count > SIZE_MAX / 2 / sizeof *goals->bucket)
		return REG_ESPACE;

	/* Doubles the number of places, or gives the first one. */
	count = goals->bucket_count * 2;
	if (count == 0)
		count = GOALS_BUCKETS_MIN;

	/* Allocates the new table, leaving the old one as it is on failure. */
	bucket = malloc(count * sizeof *bucket);
	if (bucket == NULL)
		return REG_ESPACE;

	/* Marks every place empty: every byte set gives the number of no goal. */
	memset(bucket, 0xff, count * sizeof *bucket);

	/* Puts each goal in the first empty place from its hash on. */
	mask = count - 1;
	for (i = 0; i < goals->count; i++) {
		/* Probes for the place of this goal. */
		hash = hash_goal(&goals->goal[i]);
		place = hash & mask;
		while (bucket[place] != ZED_RX_GOAL_DONE)
			place = (place + 1) & mask;

		/* Gives the place to the goal's number. */
		bucket[place] = (uint32_t)i;
	}

	/* Replaces the old table. */
	free(goals->bucket);
	goals->bucket = bucket;
	goals->bucket_count = count;

	/* Succeeded: the table has twice the places. */
	return REG_OK;
}

/* Finds the place of a state, or NULL when the set does not have it. */
static uint32_t *
visited_find(
	const struct zed_rx_visited *visited,
	const uint32_t *state)
{
	uint32_t *found;
	uint32_t hash;
	size_t mask;
	size_t place;
	int differs;

	/* A set without memory holds nothing. */
	if (visited->room == 0)
		return NULL;

	/* Looks from the place of the state on to the first empty one. */
	hash = hash_state(state, visited->width);
	mask = visited->room - 1;
	place = hash & mask;
	for (;;) {
		/* Ends at an empty place, as the state would have been put there. */
		found = visited->key + place * (visited->width + 1);
		if (found[0] == ZED_RX_GOAL_DONE)
			return NULL;

		/* Compares the state that has this place. */
		differs = memcmp(found, state, visited->width * sizeof *state);
		if (differs == 0)
			return found;

		/* Goes on to the next place. */
		place = (place + 1) & mask;
	}
}

/* Gives the first empty place for a state in a table of room places that has one. */
static uint32_t *
visited_empty_place(
	uint32_t *key,
	size_t room,
	size_t width,
	const uint32_t *state)
{
	uint32_t *found;
	uint32_t hash;
	size_t mask;
	size_t place;

	/* Steps over the places that hold a state. */
	hash = hash_state(state, width);
	mask = room - 1;
	place = hash & mask;
	found = key + place * (width + 1);
	while (found[0] != ZED_RX_GOAL_DONE) {
		place = (place + 1) & mask;
		found = key + place * (width + 1);
	}

	/* The empty place. */
	return found;
}

/* Adds a state that the set does not have. */
static int
visited_insert(
	struct zed_rx_visited *visited,
	const uint32_t *state,
	enum zed_rx_known known)
{
	uint32_t *place;
	int status;

	/* Keeps the table at most half full, the new state included. */
	if (visited->count + 1 > visited->room / 2) {
		status = visited_make_room(visited);
		if (status != REG_OK)
			return status;
	}

	/* Writes the state and what is known of it in an empty place. */
	place = visited_empty_place(visited->key, visited->room, visited->width, state);
	memcpy(place, state, visited->width * sizeof *state);
	place[visited->width] = (uint32_t)known;
	visited->count++;

	/* Succeeded: the set holds the state. */
	return REG_OK;
}

/*
 * Gives the set twice the places.  No state is ever dropped to make room, as
 * the search would then try it again, and again at every step behind it; the
 * set grows until memory runs out.
 */
static int
visited_make_room(
	struct zed_rx_visited *visited)
{
	uint32_t *key;
	uint32_t *old;
	uint32_t *place;
	size_t words;
	size_t room;
	size_t i;

	/* Refuses a width whose smallest table would not fit in a size. */
	if (visited->width >= SIZE_MAX / sizeof *key / VISITED_ROOM_MIN)
		return REG_ESPACE;

	words = visited->width + 1;

	/* Refuses a doubled table whose size in bytes would not fit. */
	if (visited->room > SIZE_MAX / 2 / sizeof *key / words)
		return REG_ESPACE;

	/* Doubles the places, or gives the first ones. */
	room = visited->room * 2;
	if (room == 0)
		room = VISITED_ROOM_MIN;

	/* Allocates the new table, leaving the old one as it is on failure. */
	key = malloc(room * words * sizeof *key);
	if (key == NULL)
		return REG_ESPACE;

	/* Marks every place empty: every byte set gives the number of no goal. */
	memset(key, 0xff, room * words * sizeof *key);

	/* Moves each state, with what is known of it, to its new place. */
	for (i = 0; i < visited->room; i++) {
		old = visited->key + i * words;
		if (old[0] != ZED_RX_GOAL_DONE) {
			place = visited_empty_place(key, room, visited->width, old);
			memcpy(place, old, words * sizeof *key);
		}
	}

	/* Replaces the old table. */
	free(visited->key);
	visited->key = key;
	visited->room = room;

	/* Succeeded: the set has room for more states. */
	return REG_OK;
}

/* Chooses the number of places of a half, a power of two near the number of positions. */
static size_t
memo_bucket_count(
	size_t positions)
{
	size_t count;

	/* Doubles until the positions are covered or the most places are reached. */
	count = MEMO_BUCKETS_MIN;
	while (count < positions && count < MEMO_BUCKETS_MAX)
		count *= 2;

	/* The number of places. */
	return count;
}

/* Gives the bytes one set takes, which are the same for every set of a memo. */
static size_t
memo_entry_bytes(
	const struct zed_rx_memo *memo)
{
	size_t positions;
	size_t per_word;
	size_t words;

	/* Counts the words of a set over the positions 0 .. window count. */
	positions = memo->context->window->count + 1;
	per_word = sizeof(unsigned long) * 8;
	words = positions / per_word;
	if (positions % per_word != 0)
		words++;

	/* The entry and its words. */
	return sizeof(struct zed_rx_memo_entry) + words * sizeof(unsigned long);
}

/* Gives the place of a set in the table of a half. */
static size_t
memo_place(
	const struct zed_rx_memo *memo,
	const struct zed_rx_node *node,
	size_t child,
	size_t position)
{
	uint32_t hash;

	/* Takes in the three parts of the key. */
	hash = hash_size(0, (size_t)(uintptr_t)node);
	hash = hash_size(hash, child);
	hash = hash_size(hash, position);

	/* The place, as the number of places is a power of two. */
	return hash & (memo->bucket_count - 1);
}

/*
 * Finds a remembered set, moving one of the old half to the new half so that
 * it outlives the next rotation; NULL when there is none.
 */
static struct zed_rx_memo_entry *
memo_find(
	struct zed_rx_memo *memo,
	const struct zed_rx_node *node,
	size_t child,
	size_t position)
{
	struct zed_rx_memo_entry *entry;
	struct zed_rx_memo_entry **link;
	size_t place;

	/* Finds the chain the key belongs to. */
	place = memo_place(memo, node, child, position);

	/* Looks in the new half. */
	for (entry = memo->half[0][place];
	     entry != NULL;
	     entry = entry->next) {
		if (entry->node == node &&
		    entry->child == child &&
		    entry->position == position)
			return entry;
	}

	/* Looks in the old half, and takes a set found there into the new one. */
	link = &memo->half[1][place];
	while (*link != NULL) {
		/* Moves the set of this key over. */
		entry = *link;
		if (entry->node == node &&
		    entry->child == child &&
		    entry->position == position) {
			*link = entry->next;
			memo->bytes[1] -= memo_entry_bytes(memo);
			memo_link(memo, entry);
			return entry;
		}

		/* Goes on along the chain. */
		link = &entry->next;
	}

	/* The set is not remembered. */
	return NULL;
}

/* Makes a set that no half holds yet, with every position out; NULL when memory runs out. */
static struct zed_rx_memo_entry *
memo_entry_new(
	const struct zed_rx_memo *memo,
	const struct zed_rx_node *node,
	size_t child,
	size_t position)
{
	struct zed_rx_memo_entry *entry;
	int status;

	/* Allocates the entry. */
	entry = malloc(sizeof *entry);
	if (entry == NULL)
		return NULL;

	entry->node = node;
	entry->child = child;
	entry->position = position;
	entry->open = 0;
	entry->next = NULL;

	/* Allocates its positions. */
	status = __zed_rx_bits_init(&entry->bits, memo->context->window->count + 1);
	if (status != REG_OK) {
		free(entry);
		return NULL;
	}

	/* The new set. */
	return entry;
}

/* Frees a set that no half holds. */
static void
memo_entry_free(
	struct zed_rx_memo_entry *entry)
{
	/* Gives back the positions, then the entry. */
	__zed_rx_bits_free(&entry->bits);
	free(entry);
}

/* Puts a set in the new half. */
static void
memo_link(
	struct zed_rx_memo *memo,
	struct zed_rx_memo_entry *entry)
{
	size_t place;

	/* Links the entry at the head of its chain. */
	place = memo_place(memo, entry->node, entry->child, entry->position);
	entry->next = memo->half[0][place];
	memo->half[0][place] = entry;

	/* Counts it against the share of the new half. */
	memo->bytes[0] += memo_entry_bytes(memo);
}

/* Frees every set of one half, leaving its table empty. */
static void
memo_free_half(
	struct zed_rx_memo *memo,
	int half)
{
	struct zed_rx_memo_entry *entry;
	struct zed_rx_memo_entry *next;
	size_t i;

	/* A memo that was not made has no table to walk. */
	if (memo->half[half] == NULL)
		return;

	/* Walks the chain of every place. */
	for (i = 0; i < memo->bucket_count; i++) {
		/* Frees the chain from its head. */
		entry = memo->half[half][i];
		while (entry != NULL) {
			next = entry->next;
			memo_entry_free(entry);
			entry = next;
		}

		/* Leaves the place empty. */
		memo->half[half][i] = NULL;
	}

	/* The half now takes no bytes. */
	memo->bytes[half] = 0;
}

/*
 * When the new half is past its share, frees the old half and makes the new
 * one the old one.  Only the start of a public call may do this: every set
 * found or made during a call, and the set given by the call before, then
 * stay alive.
 */
static void
memo_rotate(
	struct zed_rx_memo *memo)
{
	struct zed_rx_memo_entry **emptied;

	/* Keeps both halves while the new one has room. */
	if (memo->bytes[0] <= ZED_RX_MEMO_BYTES_MAX / 2)
		return;

	/* Forgets the sets that were not asked for since the last rotation. */
	memo_free_half(memo, 1);

	/* Swaps the tables; the emptied one becomes the new half. */
	emptied = memo->half[1];
	memo->half[1] = memo->half[0];
	memo->half[0] = emptied;
	memo->bytes[1] = memo->bytes[0];
	memo->bytes[0] = 0;
}

/*
 * Works out the starts of a node up to end.  A concatenation is taken from its
 * last child back to child, each step giving the targets of the one before it,
 * and each step is remembered, as the search soon asks for its neighbours.
 */
static int
memo_make_starts(
	struct zed_rx_memo *memo,
	const struct zed_rx_node *node,
	size_t child,
	size_t end,
	struct zed_rx_memo_entry **made)
{
	struct zed_rx_bits seeds;
	const struct zed_rx_bits *targets;
	struct zed_rx_memo_entry *step;
	size_t positions;
	size_t high;
	size_t left;
	size_t i;
	int status;

	/* Makes the set of the ends the caller allows. */
	positions = memo->context->window->count + 1;
	status = __zed_rx_bits_init(&seeds, positions);
	if (status != REG_OK)
		return status;

	/* Allows every position for a free end, and only end otherwise; no target is above high. */
	if (end == ZED_RX_END_FREE) {
		for (i = 0; i < positions; i++)
			__zed_rx_bits_set(&seeds, i);
		high = positions - 1;
	} else {
		__zed_rx_bits_set(&seeds, end);
		high = end;
	}

	/* Any node but a concatenation is one sweep from the ends. */
	if (node->kind != ZED_RX_CAT) {
		status = memo_add_starts(memo, node, child, end, node, &seeds, high, made);
		__zed_rx_bits_free(&seeds);
		if (status != REG_OK)
			return status;

		/* Succeeded: made holds the starts of the node. */
		return REG_OK;
	}

	/* Chains the children from the last one back to child, which is below the number of children. */
	targets = &seeds;
	for (left = node->child_count; left > child; left--) {
		/* Takes a step that is remembered, or sweeps it. */
		step = memo_find(memo, node, left - 1, end);
		if (step == NULL) {
			status = memo_add_starts(memo, node, left - 1, end, node->child[left - 1], targets, high, &step);
			if (status != REG_OK) {
				/* The steps made before this one are true and stay. */
				__zed_rx_bits_free(&seeds);
				return status;
			}
		}

		/* The starts of this step are the ends of the step before it. */
		targets = &step->bits;
		*made = step;
	}

	/* The seeds were needed only for the first step. */
	__zed_rx_bits_free(&seeds);

	/* Succeeded: made holds the starts of the children from child on. */
	return REG_OK;
}

/* Remembers, under node, child and end, the starts of part up to the targets. */
static int
memo_add_starts(
	struct zed_rx_memo *memo,
	const struct zed_rx_node *node,
	size_t child,
	size_t end,
	const struct zed_rx_node *part,
	const struct zed_rx_bits *targets,
	size_t high,
	struct zed_rx_memo_entry **made)
{
	struct zed_rx_memo_entry *entry;
	int status;

	/* Allocates the set to fill. */
	entry = memo_entry_new(memo, node, child, end);
	if (entry == NULL)
		return REG_ESPACE;

	/* Sweeps the part backward from the targets to the start of the window. */
	status = __zed_rx_starts(memo->context, part, targets, 0, high, &entry->bits);
	if (status != REG_OK) {
		memo_entry_free(entry);
		return status;
	}

	/* Keeps the finished set. */
	memo_link(memo, entry);
	*made = entry;

	/* Succeeded: the set is remembered. */
	return REG_OK;
}
