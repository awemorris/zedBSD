/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The skip list of storage/indexed-table.h.
 */

#include "storage/indexed-table.h"

#include "storage/indexed-key.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The state a table starts from when it is given zero, which the generator cannot leave. */
#define TABLE_SEED_WHEN_ZERO	UINT64_C(0x9e3779b97f4a7c15)

/* The multiplier of the xorshift* generator. */
#define TABLE_MULTIPLIER	UINT64_C(2685821657736338717)

/* The alignment of the parts of an entry's block. */
#define TABLE_ALIGNMENT		((size_t)8)

/* The largest key or region, so that the block's size cannot overflow. */
#define TABLE_SIZE_LIMIT	((size_t)-1 / 4U)

static struct wb_idb_entry *table_below(const struct wb_idb_table *table, const unsigned char *key, size_t key_length, int include);
static void table_path(struct wb_idb_table *table, const unsigned char *key, size_t key_length, struct wb_idb_entry **slots[WB_IDB_TABLE_LEVELS]);
static unsigned table_draw_levels(struct wb_idb_table *table);
static size_t table_align(size_t at);

/*
 * Starts an empty table.
 */
void
wb_idb_table_init(
	struct wb_idb_table *table,
	uint64_t seed)
{
	/* No entry, and the generator's state. */
	memset(table, 0, sizeof(*table));
	table->random = seed;
	if (seed == 0)
		table->random = TABLE_SEED_WHEN_ZERO;
}

/*
 * Frees every entry of a table and leaves it empty.
 */
void
wb_idb_table_release(
	struct wb_idb_table *table)
{
	struct wb_idb_entry *entry;
	struct wb_idb_entry *next;

	/* Frees the entries in the order of the lowest level. */
	entry = table->heads[0];
	while (entry != NULL) {
		next = entry->next[0];
		wb_idb_entry_free(entry);
		entry = next;
	}

	/* Forgets the entries, keeping the generator's state. */
	memset(table->heads, 0, sizeof(table->heads));
	table->count = 0;
	table->bytes = 0;
}

/*
 * Makes an entry that is in no table.
 */
int
wb_idb_entry_new(
	struct wb_idb_table *table,
	const unsigned char *key,
	size_t key_length,
	size_t extra,
	struct wb_idb_entry **entry)
{
	struct wb_idb_entry *made;
	unsigned char *block;
	unsigned char *key_copy;
	size_t next_at;
	size_t key_at;
	size_t extra_at;
	size_t size;
	unsigned levels;

	/* Refuses a missing table or output, and a key with a length but no bytes. */
	if (table == NULL || entry == NULL)
		return EINVAL;
	*entry = NULL;
	if (key == NULL && key_length != 0)
		return EINVAL;

	/* A size that could overflow cannot be allocated. */
	if (key_length > TABLE_SIZE_LIMIT || extra > TABLE_SIZE_LIMIT)
		return ENOMEM;

	/* Places the pointers, the key and the region after the entry. */
	levels = table_draw_levels(table);
	next_at = table_align(sizeof(*made));
	key_at = table_align(next_at + levels * sizeof(made->next[0]));
	extra_at = table_align(key_at + key_length);
	size = extra_at + extra;

	/* Allocates the block, zeroed so that the pointers and the region start empty. */
	block = calloc(1, size);
	if (block == NULL)
		return ENOMEM;

	/* Copies the key into its place. */
	key_copy = block + key_at;
	if (key_length != 0)
		memcpy(key_copy, key, key_length);

	/* Fills the entry with the places inside the block. */
	made = (struct wb_idb_entry *)(void *)block;
	made->next = (struct wb_idb_entry **)(void *)(block + next_at);
	made->levels = levels;
	made->key = key_copy;
	made->key_length = key_length;
	made->extra = block + extra_at;
	made->size = size;

	/* Succeeded: the caller owns the entry. */
	*entry = made;
	return 0;
}

/*
 * Frees an entry that is in no table.
 */
void
wb_idb_entry_free(
	struct wb_idb_entry *entry)
{
	/* The entry is the start of its block. */
	free(entry);
}

/*
 * Puts an entry into a table.
 */
int
wb_idb_table_insert(
	struct wb_idb_table *table,
	struct wb_idb_entry *entry)
{
	struct wb_idb_entry **slots[WB_IDB_TABLE_LEVELS];
	struct wb_idb_entry *after;
	unsigned level;
	int order;

	/* Finds where the key goes on every level. */
	table_path(table, entry->key, entry->key_length, slots);

	/* Refuses a key that is there already. */
	after = *slots[0];
	if (after != NULL) {
		order = wb_idb_key_compare(after->key, after->key_length, entry->key, entry->key_length);
		if (order == 0)
			return EEXIST;
	}

	/* Links the entry on each of its levels. */
	for (level = 0; level < entry->levels; level++) {
		entry->next[level] = *slots[level];
		*slots[level] = entry;
	}

	/* Counts the entry and its block. */
	table->count++;
	table->bytes += entry->size;

	/* Succeeded: the table holds the entry. */
	return 0;
}

/*
 * Takes an entry out of a table without freeing it.
 */
void
wb_idb_table_remove(
	struct wb_idb_table *table,
	struct wb_idb_entry *entry)
{
	struct wb_idb_entry **slots[WB_IDB_TABLE_LEVELS];
	unsigned level;

	/* Finds the places that point at the key on every level. */
	table_path(table, entry->key, entry->key_length, slots);

	/* An entry the table does not hold is left alone. */
	if (*slots[0] != entry)
		return;

	/* Unlinks the entry on each of its levels. */
	for (level = 0; level < entry->levels; level++) {
		if (*slots[level] == entry)
			*slots[level] = entry->next[level];
	}

	/* The table no longer counts the entry or its block. */
	table->count--;
	table->bytes -= entry->size;
}

/*
 * Gives the entry of a key.
 */
struct wb_idb_entry *
wb_idb_table_find(
	const struct wb_idb_table *table,
	const unsigned char *key,
	size_t key_length)
{
	struct wb_idb_entry *entry;
	int order;

	/* The first entry at the key or past it is the one, when its key is the same. */
	entry = wb_idb_table_from(table, key, key_length, 0);
	if (entry == NULL)
		return NULL;

	/* Compares its key with the one asked for. */
	order = wb_idb_key_compare(entry->key, entry->key_length, key, key_length);
	if (order != 0)
		return NULL;

	/* Succeeded: the entry of the key. */
	return entry;
}

/*
 * Gives the first entry at a key or past it.
 */
struct wb_idb_entry *
wb_idb_table_from(
	const struct wb_idb_table *table,
	const unsigned char *key,
	size_t key_length,
	int past)
{
	struct wb_idb_entry *below;

	/* The entry wanted follows the last one before it. */
	below = table_below(table, key, key_length, past);
	if (below == NULL)
		return table->heads[0];

	/* Succeeded: the entry after, or NULL at the end. */
	return below->next[0];
}

/*
 * Gives the last entry at a key or before it.
 */
struct wb_idb_entry *
wb_idb_table_until(
	const struct wb_idb_table *table,
	const unsigned char *key,
	size_t key_length,
	int before)
{
	struct wb_idb_entry *below;
	int include;

	/* The key itself counts unless the entry has to be before it. */
	include = 0;
	if (before == 0)
		include = 1;
	below = table_below(table, key, key_length, include);

	/* Succeeded: the entry found, or NULL when every key is past. */
	return below;
}

/*
 * Gives the entry of the smallest key.
 */
struct wb_idb_entry *
wb_idb_table_first(
	const struct wb_idb_table *table)
{
	/* The first entry of the lowest level. */
	return table->heads[0];
}

/*
 * Gives the entry of the largest key.
 */
struct wb_idb_entry *
wb_idb_table_last(
	const struct wb_idb_table *table)
{
	struct wb_idb_entry *const *links;
	struct wb_idb_entry *last;
	unsigned level;

	/* Runs to the end of each level, going down from the highest. */
	links = table->heads;
	last = NULL;
	for (level = WB_IDB_TABLE_LEVELS; level > 0; level--) {
		while (links[level - 1U] != NULL) {
			last = links[level - 1U];
			links = last->next;
		}
	}

	/* Succeeded: the last entry, or NULL in an empty table. */
	return last;
}

/*
 * Gives the entry after one.
 */
struct wb_idb_entry *
wb_idb_table_next(
	const struct wb_idb_entry *entry)
{
	/* The next entry of the lowest level. */
	return entry->next[0];
}

/* Gives the last entry whose key is below key (or at it when include is not 0), NULL when there is none. */
static struct wb_idb_entry *
table_below(
	const struct wb_idb_table *table,
	const unsigned char *key,
	size_t key_length,
	int include)
{
	struct wb_idb_entry *const *links;
	struct wb_idb_entry *below;
	struct wb_idb_entry *next;
	unsigned level;
	int limit;
	int order;

	/* A key equal to the one asked for is passed only when it counts. */
	limit = -1;
	if (include != 0)
		limit = 0;

	/* Goes as far as the order allows on each level, from the highest. */
	links = table->heads;
	below = NULL;
	for (level = WB_IDB_TABLE_LEVELS; level > 0; level--) {
		for (;;) {
			next = links[level - 1U];
			if (next == NULL)
				break;
			order = wb_idb_key_compare(next->key, next->key_length, key, key_length);
			if (order > limit)
				break;
			below = next;
			links = next->next;
		}
	}

	/* Succeeded: the entry the walk stopped at. */
	return below;
}

/* Gives for each level the pointer that leads to the first entry at key or past it. */
static void
table_path(
	struct wb_idb_table *table,
	const unsigned char *key,
	size_t key_length,
	struct wb_idb_entry **slots[WB_IDB_TABLE_LEVELS])
{
	struct wb_idb_entry **links;
	struct wb_idb_entry *next;
	unsigned level;
	int order;

	/* Goes forward on each level while the keys are below, then records the place. */
	links = table->heads;
	for (level = WB_IDB_TABLE_LEVELS; level > 0; level--) {
		for (;;) {
			next = links[level - 1U];
			if (next == NULL)
				break;
			order = wb_idb_key_compare(next->key, next->key_length, key, key_length);
			if (order >= 0)
				break;
			links = next->next;
		}

		slots[level - 1U] = &links[level - 1U];
	}
}

/* Draws the number of levels of a new entry, each further one with a chance of 1/4. */
static unsigned
table_draw_levels(
	struct wb_idb_table *table)
{
	uint64_t state;
	uint64_t drawn;
	unsigned levels;
	unsigned shift;

	/* Steps the xorshift* generator; its high bits are the good ones. */
	state = table->random;
	state ^= state >> 12;
	state ^= state << 25;
	state ^= state >> 27;
	table->random = state;
	drawn = state * TABLE_MULTIPLIER;

	/* Takes two bits for each further level, climbing while both are zero. */
	levels = 1;
	shift = 62;
	while (levels < WB_IDB_TABLE_LEVELS) {
		if (((drawn >> shift) & 3U) != 0)
			break;
		levels++;
		shift -= 2U;
	}

	/* Succeeded: from 1 to the most levels. */
	return levels;
}

/* Rounds a place in a block up to the alignment of its parts. */
static size_t
table_align(
	size_t at)
{
	/* The next multiple of the alignment. */
	return (at + TABLE_ALIGNMENT - 1U) & ~(TABLE_ALIGNMENT - 1U);
}
