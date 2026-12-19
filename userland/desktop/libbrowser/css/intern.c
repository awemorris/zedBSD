/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The table of the shared values of a style engine's computed styles (see
 * css/intern.h): a hash table of the values, found by the bytes of their
 * tracks, with a mark-and-sweep that frees the values no style holds.
 */

#include "css/intern.h"
#include "base/stats.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* How many slots a table has when it is made (a power of two). */
#define INTERN_FIRST_CAPACITY	64U

/* The fewest values added since a sweep that makes the next one due. */
#define INTERN_SWEEP_MINIMUM	1024U

/* The basis and the prime of the 64-bit FNV-1a hash of a value's bytes. */
#define INTERN_HASH_BASIS	0xcbf29ce484222325ULL
#define INTERN_HASH_PRIME	0x100000001b3ULL

/*
 * One shared run of tracks: what a style's pointer points into.
 *
 * It is found by the hash and the bytes of its tracks, kept until a sweep
 * finds that no style marked it, and freed as one allocation.  The mark is
 * only set between css_intern_mark_begin and css_intern_sweep.
 */
struct intern_value {
	uint64_t hash;
	int count;
	int marked;
	struct css_track items[];
};

/*
 * The values of one engine.
 *
 * The slots are an open-addressing hash table whose capacity is a power of
 * two and which is never more than half used, so a probe always ends at an
 * empty slot.  A removal happens only in a sweep, which builds the slots
 * again, so no slot is ever a tombstone.
 */
struct css_intern {
	struct intern_value **slots;
	size_t capacity;
	size_t used;
	size_t added_since_sweep;
	size_t live_after_sweep;
};

/*
 * The initial value of grid-auto-columns and grid-auto-rows: one auto track.
 * It is constant, lives for the whole process, and is in no table, so no sweep
 * frees it and no style needs to mark it.
 */
const struct css_track css_intern_auto_track = { CSS_TRACK_AUTO, { 0.0f, 0, 0.0f }, 0.0f, { 0.0f, 0, 0.0f }, 0, 0, { 0.0f, 0, 0.0f } };

static uint64_t intern_hash(const struct css_track *tracks, int count);
static size_t intern_value_bytes(int count);
static void intern_insert(struct css_intern *table, struct intern_value *value);
static int intern_grow(struct css_intern *table);
static struct intern_value *intern_find(const struct css_intern *table, uint64_t hash, const struct css_track *tracks, int count);
static void intern_mark_tracks(struct css_intern *table, const struct css_track *items, int count);
static void intern_release_value(struct intern_value *value);

/*
 * Makes an empty table.
 */
int
css_intern_create(
	struct css_intern **table)
{
	struct css_intern *created;

	/* Allocates the table and its first slots. */
	created = calloc(1, sizeof(*created));
	if (created == NULL)
		return ENOMEM;
	created->slots = calloc(INTERN_FIRST_CAPACITY, sizeof(*created->slots));
	if (created->slots == NULL) {
		free(created);
		return ENOMEM;
	}
	created->capacity = INTERN_FIRST_CAPACITY;

	/* Succeeded: the table is empty. */
	*table = created;
	return 0;
}

/*
 * Frees a table and every value in it.
 */
void
css_intern_destroy(
	struct css_intern *table)
{
	size_t index;

	/* A NULL table is nothing to free. */
	if (table == NULL)
		return;

	/* Frees each value, taking its bytes and its count out of the counters. */
	for (index = 0; index < table->capacity; index++) {
		if (table->slots[index] != NULL)
			intern_release_value(table->slots[index]);
	}

	/* Frees the slots and the table. */
	free(table->slots);
	free(table);
}

/*
 * Finds or adds the value of count tracks and gives its first track.
 */
int
css_intern_tracks(
	struct css_intern *table,
	const struct css_track *tracks,
	int count,
	const struct css_track **items)
{
	struct intern_value *found;
	struct intern_value *added;
	uint64_t hash;
	int error;

	/* No track is the empty value. */
	*items = NULL;
	if (count <= 0)
		return 0;

	/* The one auto track is the static initial value, which no table holds. */
	if (count == 1 && memcmp(tracks, &css_intern_auto_track, sizeof(*tracks)) == 0) {
		*items = &css_intern_auto_track;
		return 0;
	}

	/* A value with the same bytes added before is the one to share. */
	hash = intern_hash(tracks, count);
	found = intern_find(table, hash, tracks, count);
	if (found != NULL) {
		*items = found->items;
		return 0;
	}

	/* Makes room for one more value before adding it. */
	if ((table->used + 1U) * 2U > table->capacity) {
		error = intern_grow(table);
		if (error != 0)
			return error;
	}

	/* Copies the tracks into a value of their own. */
	added = malloc(intern_value_bytes(count));
	if (added == NULL)
		return ENOMEM;
	added->hash = hash;
	added->count = count;
	added->marked = 0;
	memcpy(added->items, tracks, (size_t)count * sizeof(*tracks));

	/* Puts it in the table and counts it. */
	intern_insert(table, added);
	table->added_since_sweep++;
	wb_stats_memory_add(WB_MEMORY_STYLE, (int64_t)intern_value_bytes(count));
	wb_stats_add(WB_STAT_INTERN_ENTRIES_COUNT, 1);

	/* Succeeded: the value is in the table. */
	*items = added->items;
	return 0;
}

/*
 * Starts a sweep: every value is unmarked until an owner marks it.
 */
void
css_intern_mark_begin(
	struct css_intern *table)
{
	size_t index;

	/* Clears the mark of every value. */
	for (index = 0; index < table->capacity; index++) {
		if (table->slots[index] != NULL)
			table->slots[index]->marked = 0;
	}
}

/*
 * Marks the values a style points at as held.
 */
void
css_intern_mark_style(
	struct css_intern *table,
	const struct css_style *style)
{
	/* The templates' tracks, then the implicit tracks. */
	intern_mark_tracks(table, style->columns, style->column_count);
	intern_mark_tracks(table, style->rows, style->row_count);
	intern_mark_tracks(table, style->auto_columns, style->auto_column_count);
	intern_mark_tracks(table, style->auto_rows, style->auto_row_count);
}

/*
 * Frees the values no owner marked and builds the table again from the others.
 */
size_t
css_intern_sweep(
	struct css_intern *table)
{
	struct intern_value **slots;
	struct intern_value *value;
	size_t capacity;
	size_t freed;
	size_t live;
	size_t index;
	size_t at;

	/* Counts the values that stay. */
	live = 0;
	for (index = 0; index < table->capacity; index++) {
		if (table->slots[index] != NULL && table->slots[index]->marked != 0)
			live++;
	}

	/* The new slots: the smallest table the live values fill no more than half of. */
	capacity = INTERN_FIRST_CAPACITY;
	while (live * 2U > capacity)
		capacity *= 2U;
	slots = calloc(capacity, sizeof(*slots));
	if (slots == NULL) {
		/* Nothing is freed this time: the marks are cleared and the sweep is still due. */
		css_intern_mark_begin(table);
		return 0;
	}

	/* Frees the unmarked values and moves the marked into the new slots. */
	freed = 0;
	for (index = 0; index < table->capacity; index++) {
		value = table->slots[index];
		if (value == NULL)
			continue;
		if (value->marked == 0) {
			intern_release_value(value);
			freed++;
			continue;
		}

		/* Keeps the value: moves it to the slot its hash probes to in the new slots. */
		value->marked = 0;
		at = (size_t)value->hash & (capacity - 1U);
		while (slots[at] != NULL)
			at = (at + 1U) & (capacity - 1U);
		slots[at] = value;
	}

	/* The new slots replace the old ones, and the next sweep counts from here. */
	free(table->slots);
	table->slots = slots;
	table->capacity = capacity;
	table->used = live;
	table->live_after_sweep = live;
	table->added_since_sweep = 0;

	/* Succeeded: reports how many values were freed. */
	return freed;
}

/*
 * Tells whether enough values were added since the last sweep to sweep again.
 */
int
css_intern_sweep_due(
	const struct css_intern *table)
{
	size_t threshold;

	/* The table must have grown by the minimum, or by half of what the last sweep left. */
	threshold = table->live_after_sweep / 2U;
	if (threshold < INTERN_SWEEP_MINIMUM)
		threshold = INTERN_SWEEP_MINIMUM;
	if (table->added_since_sweep >= threshold)
		return 1;

	/* Not enough has been added. */
	return 0;
}

/*
 * Reports how many values the table holds.
 */
size_t
css_intern_count(
	const struct css_intern *table)
{
	/* The slots in use are the values. */
	return table->used;
}

/* Hashes the bytes of count tracks (FNV-1a, 64 bits). */
static uint64_t
intern_hash(
	const struct css_track *tracks,
	int count)
{
	const unsigned char *bytes;
	uint64_t hash;
	size_t length;
	size_t index;

	/* Mixes every byte of the tracks in. */
	bytes = (const unsigned char *)tracks;
	length = (size_t)count * sizeof(*tracks);
	hash = INTERN_HASH_BASIS;
	for (index = 0; index < length; index++) {
		hash ^= bytes[index];
		hash *= INTERN_HASH_PRIME;
	}

	/* Succeeded: the hash of the bytes. */
	return hash;
}

/* The size of the allocation of a value of count tracks. */
static size_t
intern_value_bytes(
	int count)
{
	/* The header, then the tracks. */
	return offsetof(struct intern_value, items) + (size_t)count * sizeof(struct css_track);
}

/* Puts a value in its place in the slots (the table has room: no more than half is used). */
static void
intern_insert(
	struct css_intern *table,
	struct intern_value *value)
{
	size_t at;

	/* Probes linearly from the hash to an empty slot. */
	at = (size_t)value->hash & (table->capacity - 1U);
	while (table->slots[at] != NULL)
		at = (at + 1U) & (table->capacity - 1U);
	table->slots[at] = value;
	table->used++;
}

/* Doubles the slots and moves every value to the slot its hash probes to. */
static int
intern_grow(
	struct css_intern *table)
{
	struct intern_value **old;
	size_t old_capacity;
	size_t index;
	size_t at;

	/* The larger, empty slots. */
	old = table->slots;
	old_capacity = table->capacity;
	table->slots = calloc(old_capacity * 2U, sizeof(*table->slots));
	if (table->slots == NULL) {
		table->slots = old;
		return ENOMEM;
	}
	table->capacity = old_capacity * 2U;

	/* Moves each value to its place in the larger slots. */
	for (index = 0; index < old_capacity; index++) {
		if (old[index] == NULL)
			continue;
		at = (size_t)old[index]->hash & (table->capacity - 1U);
		while (table->slots[at] != NULL)
			at = (at + 1U) & (table->capacity - 1U);
		table->slots[at] = old[index];
	}

	/* The old slots are no longer needed. */
	free(old);

	/* Succeeded: the slots have room. */
	return 0;
}

/* Finds the value with the same hash, count and bytes (NULL when there is none). */
static struct intern_value *
intern_find(
	const struct css_intern *table,
	uint64_t hash,
	const struct css_track *tracks,
	int count)
{
	struct intern_value *value;
	size_t at;

	/* Probes from the hash to the empty slot that ends the run. */
	at = (size_t)hash & (table->capacity - 1U);
	for (;;) {
		value = table->slots[at];
		if (value == NULL)
			return NULL;
		if (value->hash == hash && value->count == count &&
		    memcmp(value->items, tracks, (size_t)count * sizeof(*tracks)) == 0)
			return value;
		at = (at + 1U) & (table->capacity - 1U);
	}
}

/* Marks the value a run of tracks is the first of, when the table has it (a pointer to anything else is skipped). */
static void
intern_mark_tracks(
	struct css_intern *table,
	const struct css_track *items,
	int count)
{
	struct intern_value *value;
	uint64_t hash;
	size_t at;

	/* No tracks, and the static initial value, are in no table. */
	if (items == NULL || count <= 0)
		return;
	if (items == &css_intern_auto_track)
		return;

	/* Probes from the hash of the bytes for the value that starts at this very address. */
	hash = intern_hash(items, count);
	at = (size_t)hash & (table->capacity - 1U);
	for (;;) {
		value = table->slots[at];
		if (value == NULL)
			return;
		if (value->items == items) {
			value->marked = 1;
			return;
		}
		at = (at + 1U) & (table->capacity - 1U);
	}
}

/* Frees a value and takes its bytes and its count out of the counters. */
static void
intern_release_value(
	struct intern_value *value)
{
	/* The counters hold what intern_value_bytes gave when it was added. */
	wb_stats_memory_add(WB_MEMORY_STYLE, -(int64_t)intern_value_bytes(value->count));
	wb_stats_add(WB_STAT_INTERN_ENTRIES_COUNT, -1);
	free(value);
}
