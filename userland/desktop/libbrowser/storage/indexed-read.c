/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The reads of a transaction (storage/indexed-read.h): one walk, a step at a
 * time, from the nearest of the bound of the range, the place the cursor is
 * on and the target it is told to go to.
 */

#include "storage/indexed-read.h"

#include "storage/indexed-disk.h"
#include "storage/indexed-key.h"

#include <string.h>

/* The byte that no key starts with: a key followed by it is past every whole key of that index key. */
#define READ_PAST_BYTE	0xffU

/* Where a step starts: a key (NULL for the end the walk begins from) and whether that key itself counts. */
struct read_start {
	const unsigned char *key;
	size_t length;
	int including;
};

/*
 * One walk over one tree.  seen is the item the last step found, and its first
 * key_length bytes are the key a record is told of: the index key, or for a
 * store the whole key.
 */
struct read_walk {
	const struct wb_idb_request *request;
	struct wb_idb_tree tree;	/* the data tree of the store, or the tree of the index */
	struct wb_idb_tree data;	/* the data tree, for the values of an index */
	struct wb_idb_range range;	/* the bounds of whole keys; they point into lower and upper */
	struct wb_buffer lower;
	struct wb_buffer upper;
	struct wb_buffer position;	/* where the next step goes on; empty: none yet */
	struct wb_buffer target;	/* where a continue with a key goes; empty: none */
	struct wb_idb_seen seen;
	size_t key_length;
	int index;			/* the walk is over an index */
	int backward;
	int unique;			/* one record of each index key */
};

static enum wb_idb_result read_open(struct read_walk *walk, struct wb_idb_transaction *transaction, const struct wb_idb_request *request);
static void read_close(struct read_walk *walk);
static enum wb_idb_result read_bounds(struct read_walk *walk);
static enum wb_idb_result read_count(struct read_walk *walk, struct wb_idb_answer *answer);
static enum wb_idb_result read_records(struct read_walk *walk, struct wb_idb_answer *answer, uint32_t most);
static enum wb_idb_result read_cursor(struct read_walk *walk, struct wb_idb_answer *answer);
static enum wb_idb_result read_target(struct read_walk *walk);
static enum wb_idb_result read_after(struct read_walk *walk, const unsigned char *key, size_t length, const unsigned char *primary, size_t primary_length);
static void read_farther(const struct read_walk *walk, struct read_start *start, const unsigned char *key, size_t length, int including);
static enum wb_idb_result read_step(struct read_walk *walk, int first, int *present);
static int read_beyond(const struct read_walk *walk, const unsigned char *key, size_t length);
static enum wb_idb_result read_split(struct read_walk *walk);
static enum wb_idb_result read_record(struct read_walk *walk, struct wb_idb_answer *answer);
static enum wb_idb_result read_value(struct read_walk *walk, struct wb_idb_answer *answer, struct wb_idb_record *record);
static enum wb_idb_result read_room(const struct wb_idb_answer *answer, uint64_t bytes);
static enum wb_idb_result read_copy(struct wb_buffer *out, const unsigned char *bytes, size_t length, struct wb_idb_answer *answer);
static void read_discard(struct wb_idb_answer *answer, size_t bytes);

/*
 * Carries out a read request of a transaction.
 */
enum wb_idb_result
wb_idb_request_read(
	struct wb_idb_transaction *transaction,
	const struct wb_idb_request *request,
	struct wb_idb_answer *answer)
{
	struct read_walk walk;
	enum wb_idb_result result;
	size_t bytes;

	/* Refuses missing arguments. */
	if (transaction == NULL || request == NULL || answer == NULL)
		return WB_IDB_FAILED;

	/* Makes the walk of the request: its trees and the bounds of whole keys. */
	bytes = answer->bytes;
	result = read_open(&walk, transaction, request);
	if (result != WB_IDB_OK) {
		read_close(&walk);
		return result;
	}

	/* Each kind of request walks its own way. */
	switch (request->kind) {
	case WB_IDB_REQUEST_COUNT:
		result = read_count(&walk, answer);
		break;
	case WB_IDB_REQUEST_GET:
		/* The first record of the range, whatever the direction says. */
		walk.backward = 0;
		walk.unique = 0;
		result = read_records(&walk, answer, 1);
		break;
	case WB_IDB_REQUEST_GET_ALL:
		result = read_records(&walk, answer, request->count);
		break;
	case WB_IDB_REQUEST_CURSOR:
		result = read_cursor(&walk, answer);
		break;
	default:
		result = WB_IDB_FAILED;
		break;
	}
	read_close(&walk);

	/* A request that failed tells nothing of what it had found. */
	if (result != WB_IDB_OK) {
		read_discard(answer, bytes);
		return result;
	}

	/* Succeeded: the answer holds what was asked. */
	return WB_IDB_OK;
}

/* Fills a walk with the trees and bounds of a request. */
static enum wb_idb_result
read_open(
	struct read_walk *walk,
	struct wb_idb_transaction *transaction,
	const struct wb_idb_request *request)
{
	enum wb_idb_result result;

	/* Starts empty, so that it can be closed at any point. */
	memset(walk, 0, sizeof(*walk));
	wb_buffer_init(&walk->lower);
	wb_buffer_init(&walk->upper);
	wb_buffer_init(&walk->position);
	wb_buffer_init(&walk->target);
	walk->request = request;

	/* Refuses a direction that is not one. */
	if (request->direction < WB_IDB_NEXT || request->direction > WB_IDB_PREV_UNIQUE)
		return WB_IDB_FAILED;

	/* The two directions that walk towards the lower end. */
	if (request->direction == WB_IDB_PREV || request->direction == WB_IDB_PREV_UNIQUE)
		walk->backward = 1;

	/* The two directions that give one record of each key. */
	if (request->direction == WB_IDB_NEXT_UNIQUE || request->direction == WB_IDB_PREV_UNIQUE)
		walk->unique = 1;

	/* Takes the trees as the transaction sees them: the data, or the index and the data for its values. */
	wb_idb_transaction_tree(transaction, request->store, WB_IDB_TREE_DATA, 0, &walk->data);
	if (request->index != 0) {
		walk->index = 1;
		wb_idb_transaction_tree(transaction, request->store, WB_IDB_TREE_INDEX, request->index, &walk->tree);
	} else {
		walk->tree = walk->data;
	}

	/* The bounds of the request as bounds of whole keys. */
	result = read_bounds(walk);
	if (result != WB_IDB_OK)
		return result;

	/* Succeeded: the walk can start. */
	return WB_IDB_OK;
}

/* Frees what a walk holds. */
static void
read_close(
	struct read_walk *walk)
{
	/* The buffers and the last item. */
	wb_buffer_release(&walk->lower);
	wb_buffer_release(&walk->upper);
	wb_buffer_release(&walk->position);
	wb_buffer_release(&walk->target);
	wb_idb_seen_release(&walk->seen);
}

/*
 * Makes the range of whole keys.  For a store it is the request's range.  For
 * an index, "K or more" is K, "after K" is K with the past byte, "K or less"
 * is K with the past byte and "before K" is K.
 */
static enum wb_idb_result
read_bounds(
	struct read_walk *walk)
{
	const struct wb_idb_request *request;
	int error;

	/* The lower bound, with the past byte when an index key is left out. */
	request = walk->request;
	if (request->lower.length != 0) {
		error = wb_buffer_append(&walk->lower, request->lower.data, request->lower.length);
		if (error != 0)
			return WB_IDB_NO_MEMORY;
		walk->range.lower_including = request->lower_including;

		/* An index key that is left out: starts past all its records. */
		if (walk->index != 0 && request->lower_including == 0) {
			error = wb_buffer_append_byte(&walk->lower, READ_PAST_BYTE);
			if (error != 0)
				return WB_IDB_NO_MEMORY;
			walk->range.lower_including = 1;
		}
		walk->range.lower = walk->lower.data;
		walk->range.lower_length = walk->lower.length;
	}

	/* The upper bound, with the past byte when an index key counts. */
	if (request->upper.length != 0) {
		error = wb_buffer_append(&walk->upper, request->upper.data, request->upper.length);
		if (error != 0)
			return WB_IDB_NO_MEMORY;
		walk->range.upper_including = request->upper_including;

		/* An index key that counts: ends past all its records. */
		if (walk->index != 0 && request->upper_including != 0) {
			error = wb_buffer_append_byte(&walk->upper, READ_PAST_BYTE);
			if (error != 0)
				return WB_IDB_NO_MEMORY;
		}
		walk->range.upper = walk->upper.data;
		walk->range.upper_length = walk->upper.length;
	}

	/* Succeeded: the range is made. */
	return WB_IDB_OK;
}

/* Counts the records of the range. */
static enum wb_idb_result
read_count(
	struct read_walk *walk,
	struct wb_idb_answer *answer)
{
	enum wb_idb_result result;

	/* With no bound the tree knows its number without reading. */
	if (walk->range.lower == NULL && walk->range.upper == NULL) {
		answer->count = wb_idb_tree_count(&walk->tree);
		return WB_IDB_OK;
	}

	/* Counts inside the bounds. */
	result = wb_idb_tree_count_range(&walk->tree, &walk->range, &answer->count);
	if (result != WB_IDB_OK)
		return result;

	/* Succeeded: the count is in the answer. */
	return WB_IDB_OK;
}

/* Adds the records of the range in the order of the walk, up to most of them (0 for all). */
static enum wb_idb_result
read_records(
	struct read_walk *walk,
	struct wb_idb_answer *answer,
	uint32_t most)
{
	enum wb_idb_result result;
	uint32_t taken;
	int present;

	/* One step a record, each going on after the one before. */
	for (taken = 0; most == 0 || taken < most; taken++) {
		present = 0;
		result = read_step(walk, 0, &present);
		if (result != WB_IDB_OK)
			return result;
		if (present == 0)
			break;
		result = read_record(walk, answer);
		if (result != WB_IDB_OK)
			return result;
		result = read_after(walk, walk->seen.key.data, walk->key_length, walk->seen.key.data + walk->key_length, walk->seen.key.length - walk->key_length);
		if (result != WB_IDB_OK)
			return result;
	}

	/* Succeeded: the records are in the answer. */
	return WB_IDB_OK;
}

/*
 * Moves a cursor by the number of steps the request asks, from the record it
 * is on, and tells of the record it comes to.  When a step finds none, the
 * answer has no record.
 */
static enum wb_idb_result
read_cursor(
	struct read_walk *walk,
	struct wb_idb_answer *answer)
{
	const struct wb_idb_request *request;
	enum wb_idb_result result;
	uint32_t step;
	int present;

	/* A cursor moves at least once. */
	request = walk->request;
	if (request->count == 0)
		return WB_IDB_FAILED;

	/* The place the cursor is on, when it is on a record. */
	if (request->at.length != 0) {
		result = read_after(walk, request->at.data, request->at.length, request->at_primary.data, request->at_primary.length);
		if (result != WB_IDB_OK)
			return result;
	}

	/* The key it is told to go to, when there is one. */
	if (request->target.length != 0) {
		result = read_target(walk);
		if (result != WB_IDB_OK)
			return result;
	}

	/* Moves step by step; only the first one is told where to go. */
	for (step = 0; step < request->count; step++) {
		present = 0;
		result = read_step(walk, step == 0, &present);
		if (result != WB_IDB_OK)
			return result;
		if (present == 0)
			return WB_IDB_OK;
		result = read_after(walk, walk->seen.key.data, walk->key_length, walk->seen.key.data + walk->key_length, walk->seen.key.length - walk->key_length);
		if (result != WB_IDB_OK)
			return result;
	}

	/* The record of the last step. */
	result = read_record(walk, answer);
	if (result != WB_IDB_OK)
		return result;

	/* Succeeded: the answer tells where the cursor is. */
	return WB_IDB_OK;
}

/*
 * Makes the key a continue goes to: with a primary key (an index walked over
 * every record only) the whole key, else the target itself forward and, over
 * an index backward, the target with the past byte.
 */
static enum wb_idb_result
read_target(
	struct read_walk *walk)
{
	const struct wb_idb_request *request;
	int whole;
	int error;

	/* The index key. */
	request = walk->request;
	error = wb_buffer_append(&walk->target, request->target.data, request->target.length);
	if (error != 0)
		return WB_IDB_NO_MEMORY;

	/* A primary key counts only over an index walked record by record. */
	whole = 0;
	if (walk->index != 0 && walk->unique == 0 && request->target_primary.length != 0)
		whole = 1;

	/* Then the primary key, or backward the past byte to start past every record of the index key. */
	if (whole != 0) {
		error = wb_buffer_append(&walk->target, request->target_primary.data, request->target_primary.length);
		if (error != 0)
			return WB_IDB_NO_MEMORY;
	} else if (walk->index != 0 && walk->backward != 0) {
		error = wb_buffer_append_byte(&walk->target, READ_PAST_BYTE);
		if (error != 0)
			return WB_IDB_NO_MEMORY;
	}

	/* Succeeded: the target is a whole key to start from. */
	return WB_IDB_OK;
}

/*
 * Makes the place the next step goes on after, from the key and primary key of
 * a record: the record itself, or over unique index keys past every record of
 * the index key forward and before every one of them backward.  key may lie in
 * the walk's last item, not in its position.
 */
static enum wb_idb_result
read_after(
	struct read_walk *walk,
	const unsigned char *key,
	size_t length,
	const unsigned char *primary,
	size_t primary_length)
{
	int error;

	/* The index key, or the store's whole key. */
	wb_buffer_clear(&walk->position);
	error = wb_buffer_append(&walk->position, key, length);
	if (error != 0)
		return WB_IDB_NO_MEMORY;

	/* A store's key is whole by itself. */
	if (walk->index == 0)
		return WB_IDB_OK;

	/* Backward over unique keys, the index key alone is before all its records. */
	if (walk->unique != 0 && walk->backward != 0)
		return WB_IDB_OK;

	/* Forward over unique keys, past all of them; else the one record. */
	if (walk->unique != 0) {
		error = wb_buffer_append_byte(&walk->position, READ_PAST_BYTE);
		if (error != 0)
			return WB_IDB_NO_MEMORY;
	} else if (primary_length != 0) {
		error = wb_buffer_append(&walk->position, primary, primary_length);
		if (error != 0)
			return WB_IDB_NO_MEMORY;
	}

	/* Succeeded: the next step goes on from there. */
	return WB_IDB_OK;
}

/* Moves the start of a step on to a key when that is farther along the walk. */
static void
read_farther(
	const struct read_walk *walk,
	struct read_start *start,
	const unsigned char *key,
	size_t length,
	int including)
{
	int order;

	/* No key yet: this one is the start. */
	if (start->key == NULL) {
		start->key = key;
		start->length = length;
		start->including = including;
		return;
	}

	/* Orders the two along the walk. */
	order = wb_idb_key_compare(key, length, start->key, start->length);
	if (walk->backward != 0)
		order = -order;

	/* The farther of the two; of equal ones the one that leaves the key out. */
	if (order > 0) {
		start->key = key;
		start->length = length;
		start->including = including;
	} else if (order == 0 && including == 0) {
		start->including = 0;
	}
}

/*
 * Takes one step of the walk; first tells to heed the target.  *present is 0
 * when no record is left.  Backward over unique index keys the record given is
 * the first one of the index key the step comes to.
 */
static enum wb_idb_result
read_step(
	struct read_walk *walk,
	int first,
	int *present)
{
	struct read_start start;
	enum wb_idb_result result;
	int beyond;
	int found;

	/* With nothing given the walk starts at its end of the tree. */
	*present = 0;
	memset(&start, 0, sizeof(start));
	start.including = 1;

	/* The bound of the range the walk begins at: the lower one forward, the upper one backward. */
	if (walk->backward == 0 && walk->range.lower != NULL)
		read_farther(walk, &start, walk->range.lower, walk->range.lower_length, walk->range.lower_including);
	else if (walk->backward != 0 && walk->range.upper != NULL)
		read_farther(walk, &start, walk->range.upper, walk->range.upper_length, walk->range.upper_including);

	/* Past the place of the last record. */
	if (walk->position.length != 0)
		read_farther(walk, &start, walk->position.data, walk->position.length, 0);

	/* At the target or past it. */
	if (first != 0 && walk->target.length != 0)
		read_farther(walk, &start, walk->target.data, walk->target.length, 1);

	/* The next item of the tree from there. */
	found = 0;
	result = wb_idb_tree_step(&walk->tree, start.key, start.length, walk->backward, start.including, &walk->seen, &found);
	if (result != WB_IDB_OK)
		return result;
	if (found == 0)
		return WB_IDB_OK;

	/* Past the other bound of the range nothing is left. */
	beyond = read_beyond(walk, walk->seen.key.data, walk->seen.key.length);
	if (beyond != 0)
		return WB_IDB_OK;
	result = read_split(walk);
	if (result != WB_IDB_OK)
		return result;

	/* Backward over unique keys, goes to the first record of the index key, which the range holds too. */
	if (walk->index != 0 && walk->unique != 0 && walk->backward != 0) {
		found = 0;
		result = wb_idb_tree_step(&walk->tree, walk->seen.key.data, walk->key_length, 0, 1, &walk->seen, &found);
		if (result != WB_IDB_OK)
			return result;
		if (found == 0)
			return WB_IDB_LOST;
		result = read_split(walk);
		if (result != WB_IDB_OK)
			return result;
	}

	/* Succeeded: the walk is on a record. */
	*present = 1;
	return WB_IDB_OK;
}

/* Tells whether a key lies past the bound the walk goes towards. */
static int
read_beyond(
	const struct read_walk *walk,
	const unsigned char *key,
	size_t length)
{
	const unsigned char *bound;
	size_t bound_length;
	int including;
	int order;

	/* The upper bound forward, the lower one backward. */
	bound = walk->range.upper;
	bound_length = walk->range.upper_length;
	including = walk->range.upper_including;
	if (walk->backward != 0) {
		bound = walk->range.lower;
		bound_length = walk->range.lower_length;
		including = walk->range.lower_including;
	}

	/* No bound is never passed. */
	if (bound == NULL)
		return 0;

	/* Past it, or on it when it is left out. */
	order = wb_idb_key_compare(key, length, bound, bound_length);
	if (walk->backward != 0)
		order = -order;
	if (order > 0)
		return 1;
	if (order == 0 && including == 0)
		return 1;

	/* Within the range. */
	return 0;
}

/* Finds the length of the key a record is told of in the last item. */
static enum wb_idb_result
read_split(
	struct read_walk *walk)
{
	size_t used;
	int error;

	/* A store's key is the whole of it. */
	walk->key_length = walk->seen.key.length;
	if (walk->index == 0)
		return WB_IDB_OK;

	/* An item of an index is the index key followed by a primary key. */
	used = 0;
	error = wb_idb_key_measure(walk->seen.key.data, walk->seen.key.length, 0, &used);
	if (error != 0 || used >= walk->seen.key.length)
		return WB_IDB_LOST;
	walk->key_length = used;

	/* Succeeded: the index key is the first part. */
	return WB_IDB_OK;
}

/* Adds the record the walk is on to the answer. */
static enum wb_idb_result
read_record(
	struct read_walk *walk,
	struct wb_idb_answer *answer)
{
	struct wb_idb_record *record;
	const unsigned char *key;
	const unsigned char *original;
	size_t primary_length;
	size_t original_length;
	uint64_t bytes;
	enum wb_idb_result result;

	/* The room the keys take, before any of it is copied. */
	key = walk->seen.key.data;
	primary_length = walk->seen.key.length - walk->key_length;
	original_length = 0;
	if (walk->seen.has_original != 0)
		original_length = walk->seen.original.length;
	bytes = (uint64_t)walk->seen.key.length + original_length;
	result = read_room(answer, bytes);
	if (result != WB_IDB_OK)
		return result;

	/* A new record at the end. */
	record = wb_idb_answer_record(answer);
	if (record == NULL)
		return WB_IDB_NO_MEMORY;

	/* The key, and for an index the primary key. */
	result = read_copy(&record->key, key, walk->key_length, answer);
	if (result != WB_IDB_OK)
		return result;
	result = read_copy(&record->primary, key + walk->key_length, primary_length, answer);
	if (result != WB_IDB_OK)
		return result;

	/* The keys with -0 kept are cut at the same places. */
	if (walk->seen.has_original != 0) {
		if (walk->seen.original.length != walk->seen.key.length)
			return WB_IDB_LOST;
		original = walk->seen.original.data;
		result = read_copy(&record->shown_key, original, walk->key_length, answer);
		if (result != WB_IDB_OK)
			return result;
		result = read_copy(&record->shown_primary, original + walk->key_length, primary_length, answer);
		if (result != WB_IDB_OK)
			return result;
	}

	/* The value, unless only the keys are asked. */
	if (walk->request->keys_only != 0)
		return WB_IDB_OK;
	result = read_value(walk, answer, record);
	if (result != WB_IDB_OK)
		return result;

	/* Succeeded: the record is in the answer. */
	return WB_IDB_OK;
}

/*
 * Puts the value of the record the walk is on into the record.  The value of an
 * index's record is the data of its primary key, which must be there.  A value
 * whose V records are damaged is only that value's trouble: it is unreadable.
 */
static enum wb_idb_result
read_value(
	struct read_walk *walk,
	struct wb_idb_answer *answer,
	struct wb_idb_record *record)
{
	struct wb_idb_seen data;
	const struct wb_idb_seen *item;
	uint64_t length;
	enum wb_idb_result result;
	int present;

	/* The data item: the walk's own, or the one of the primary key. */
	memset(&data, 0, sizeof(data));
	item = &walk->seen;
	if (walk->index != 0) {
		present = 0;
		result = wb_idb_tree_find(&walk->data, walk->seen.key.data + walk->key_length, walk->seen.key.length - walk->key_length, &data, &present);
		if (result != WB_IDB_OK)
			goto out;

		/* The index and the data change together: an item without data is damage. */
		if (present == 0) {
			result = WB_IDB_LOST;
			goto out;
		}
		item = &data;
	}

	/* Refuses the value that would take the answer past its limit, before it is read. */
	if (item->outside != 0)
		length = item->value_length;
	else
		length = item->payload.length;
	result = read_room(answer, length);
	if (result != WB_IDB_OK)
		goto out;

	/* The bytes, from V records when they lie outside. */
	if (item->outside != 0) {
		result = wb_idb_tree_value(&walk->data, item, &record->value);
		if (result == WB_IDB_LOST)
			result = WB_IDB_UNREADABLE;
		if (result == WB_IDB_OK)
			answer->bytes += record->value.length;
	} else {
		result = read_copy(&record->value, item->payload.data, item->payload.length, answer);
	}
	if (result == WB_IDB_OK)
		record->inject = item->inject;

out:
	wb_idb_seen_release(&data);

	/* Succeeded or failed, as the value said. */
	return result;
}

/* Refuses bytes that would take an answer past its limit. */
static enum wb_idb_result
read_room(
	const struct wb_idb_answer *answer,
	uint64_t bytes)
{
	/* Counted against what the answer holds already. */
	if (answer->bytes > WB_IDB_READ_BYTES_MAX)
		return WB_IDB_FAILED;
	if (bytes > WB_IDB_READ_BYTES_MAX - answer->bytes)
		return WB_IDB_FAILED;

	/* Succeeded: there is room. */
	return WB_IDB_OK;
}

/* Copies bytes into a buffer of a record and counts them in the answer. */
static enum wb_idb_result
read_copy(
	struct wb_buffer *out,
	const unsigned char *bytes,
	size_t length,
	struct wb_idb_answer *answer)
{
	int error;

	/* Nothing to copy leaves the buffer empty. */
	if (length == 0)
		return WB_IDB_OK;

	/* The bytes and their count. */
	error = wb_buffer_append(out, bytes, length);
	if (error != 0)
		return WB_IDB_NO_MEMORY;
	answer->bytes += length;

	/* Succeeded: the record holds them. */
	return WB_IDB_OK;
}

/* Takes the records out of an answer and gives back the count of its bytes. */
static void
read_discard(
	struct wb_idb_answer *answer,
	size_t bytes)
{
	struct wb_idb_record *record;
	size_t i;

	/* Frees each record, then empties the list. */
	for (i = 0; i < answer->records.count; i++) {
		record = wb_vector_at(&answer->records, i);
		wb_buffer_release(&record->key);
		wb_buffer_release(&record->primary);
		wb_buffer_release(&record->shown_key);
		wb_buffer_release(&record->shown_primary);
		wb_buffer_release(&record->value);
	}
	wb_vector_clear(&answer->records);
	answer->count = 0;
	answer->bytes = bytes;
}
