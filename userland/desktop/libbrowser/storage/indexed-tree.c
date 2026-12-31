/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The layers of changes over the leaves of an IndexedDB tree, the cache of the
 * leaves and the reads of indexed-tree.h.
 */

#include "storage/indexed-tree.h"

#include "storage/indexed-key.h"
#include "storage/indexed-name.h"
#include "storage/indexed-value.h"
#include "storage/records.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The bytes a V record holds besides its part of the value: the header and the head of the body. */
#define TREE_VALUE_OVERHEAD	64U

/*
 * One leaf record in a cache: the record's bytes and the leaf opened over
 * them.  It is the region of its entry of the cache's names, and lives until
 * the cache drops it.
 */
struct wb_idb_leaf_slot {
	struct wb_idb_entry *entry;
	struct wb_idb_leaf_slot *newer;
	struct wb_idb_leaf_slot *older;
	struct wb_buffer record;
	struct wb_idb_leaf leaf;
	uint64_t checksum;
	size_t bytes;
};

static void tree_slot_unlink(struct wb_idb_leaf_cache *cache, struct wb_idb_leaf_slot *slot);
static void tree_slot_push(struct wb_idb_leaf_cache *cache, struct wb_idb_leaf_slot *slot);
static void tree_slot_drop(struct wb_idb_leaf_cache *cache, struct wb_idb_leaf_slot *slot);
static int tree_slot_matches(const struct wb_idb_tree *tree, const struct wb_idb_manifest_leaf *listed, const struct wb_idb_leaf_slot *slot);
static enum wb_idb_result tree_leaf(const struct wb_idb_tree *tree, size_t index, const struct wb_idb_leaf **leaf);
static enum wb_idb_result tree_load(const struct wb_idb_tree *tree, const char *name, const struct wb_idb_manifest_leaf *listed, struct wb_idb_leaf_slot **slot);
static enum wb_idb_result tree_keep(struct wb_idb_leaf_cache *cache, const char *name, struct wb_buffer *record, struct wb_idb_leaf *leaf, uint64_t checksum, struct wb_idb_leaf_slot **slot);
static int tree_change_weight(const struct wb_idb_change *change);
static int tree_cleared(const struct wb_idb_tree *tree);
static size_t tree_leaf_of(const struct wb_idb_tree *tree, const unsigned char *key, size_t length);
static struct wb_idb_entry *tree_layers_until(struct wb_idb_layer *const *layers, size_t count, const unsigned char *key, size_t length, int before);
static enum wb_idb_result tree_leaf_step(const struct wb_idb_tree *tree, const unsigned char *key, size_t length, int backward, int including, struct wb_idb_seen *seen, int *present);
static enum wb_idb_result tree_leaf_give(const struct wb_idb_leaf *leaf, struct wb_idb_leaf_cursor *cursor, struct wb_idb_seen *seen, int *present);
static enum wb_idb_result tree_seen_fill(struct wb_idb_seen *seen, const struct wb_idb_leaf_item *item);
static enum wb_idb_result tree_seen_change(struct wb_idb_seen *seen, const struct wb_idb_entry *entry);
static int tree_range_empty(const struct wb_idb_range *range);
static int tree_below_upper(const struct wb_idb_range *range, const unsigned char *key, size_t length);
static enum wb_idb_result tree_count_leaf(const struct wb_idb_tree *tree, size_t index, const struct wb_idb_range *range, uint64_t *inside);
static enum wb_idb_result tree_value_parts(const struct wb_idb_tree *tree, const struct wb_idb_seen *seen, struct wb_buffer *record, struct wb_buffer *out);

/*
 * Makes an empty cache of leaves.
 */
int
wb_idb_leaf_cache_open(
	struct wb_idb_io *io,
	size_t limit,
	struct wb_idb_leaf_cache **cache)
{
	struct wb_idb_leaf_cache *made;

	/* Refuses missing arguments. */
	if (cache == NULL)
		return WB_IDB_FAILED;
	*cache = NULL;
	if (io == NULL)
		return WB_IDB_FAILED;

	/* Allocates it with nothing kept. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return WB_IDB_NO_MEMORY;
	made->io = io;
	made->limit = limit;
	wb_idb_table_init(&made->names, 0);

	/* Succeeded: the caller owns the cache. */
	*cache = made;
	return WB_IDB_OK;
}

/*
 * Frees a cache and the leaves it keeps.
 */
void
wb_idb_leaf_cache_close(
	struct wb_idb_leaf_cache *cache)
{
	/* A missing cache holds nothing. */
	if (cache == NULL)
		return;

	/* Drops every leaf, then the table and the cache. */
	while (cache->oldest != NULL)
		tree_slot_drop(cache, cache->oldest);
	wb_idb_table_release(&cache->names);
	free(cache);
}

/*
 * Makes a change for a key in a new entry of a layer's table.
 */
int
wb_idb_layer_new_change(
	struct wb_idb_layer *layer,
	const struct wb_idb_leaf_item *item,
	int put,
	int existed,
	struct wb_idb_entry **entry)
{
	struct wb_idb_entry *made;
	struct wb_idb_change *change;
	unsigned char *bytes;
	size_t original_length;
	size_t payload_length;
	size_t extra;
	int error;

	/* Refuses missing arguments and an empty key. */
	if (entry == NULL)
		return WB_IDB_FAILED;
	*entry = NULL;
	if (layer == NULL || item == NULL)
		return WB_IDB_FAILED;
	if (item->key == NULL || item->key_length == 0)
		return WB_IDB_FAILED;

	/* A remove holds nothing but its key, and a value outside no payload. */
	original_length = 0;
	if (item->original != NULL)
		original_length = item->original_length;
	payload_length = 0;
	if (put != 0 && item->outside == 0)
		payload_length = item->payload_length;

	/* The structure and the bytes lie in one block of the table. */
	if (original_length > (size_t)-1 / 4U || payload_length > (size_t)-1 / 4U)
		return WB_IDB_NO_MEMORY;
	extra = sizeof(*change) + original_length + payload_length;
	error = wb_idb_entry_new(&layer->table, item->key, item->key_length, extra, &made);
	if (error == ENOMEM)
		return WB_IDB_NO_MEMORY;
	if (error != 0)
		return WB_IDB_FAILED;

	/* Copies the original key after the structure. */
	change = made->extra;
	bytes = (unsigned char *)(change + 1);
	if (original_length != 0) {
		memcpy(bytes, item->original, original_length);
		change->original = bytes;
		change->original_length = original_length;
		bytes += original_length;
	}

	/* Then the value's bytes. */
	if (payload_length != 0) {
		memcpy(bytes, item->payload, payload_length);
		change->payload = bytes;
		change->payload_length = payload_length;
	}

	/* What the change does. */
	change->existed = existed != 0;
	change->put = put != 0;
	if (put != 0) {
		change->inject = item->inject;
		change->outside = item->outside;
		change->value_number = item->value_number;
		change->value_length = item->value_length;
		change->value_hash = item->value_hash;
	}

	/* Succeeded: the caller owns the entry. */
	*entry = made;
	return WB_IDB_OK;
}

/*
 * Puts a change into a layer in the place of one with the same key.
 */
void
wb_idb_layer_set(
	struct wb_idb_layer *layer,
	struct wb_idb_entry *entry)
{
	struct wb_idb_entry *old;
	struct wb_idb_change *change;
	const struct wb_idb_change *old_change;
	int error;

	/* Takes out the change the key had, whose view of what lies below stays. */
	change = entry->extra;
	old = wb_idb_table_find(&layer->table, entry->key, entry->key_length);
	if (old != NULL) {
		old_change = old->extra;
		change->existed = old_change->existed;
		layer->difference -= tree_change_weight(old_change);
		wb_idb_table_remove(&layer->table, old);
		wb_idb_entry_free(old);
	}

	/* A remove of what is not there below changes nothing. */
	if (change->put == 0 && change->existed == 0) {
		wb_idb_entry_free(entry);
		return;
	}

	/* The key is free, so this cannot fail. */
	error = wb_idb_table_insert(&layer->table, entry);
	(void)error;
	layer->difference += tree_change_weight(change);
}

/*
 * Empties a layer and marks that nothing below it is there.
 */
void
wb_idb_layer_clear(
	struct wb_idb_layer *layer)
{
	/* No change is left, and nothing below counts. */
	wb_idb_table_release(&layer->table);
	layer->cleared = 1;
	layer->difference = 0;
}

/*
 * Puts the changes of the upper layer onto the lower one.
 */
void
wb_idb_layer_merge(
	struct wb_idb_layer *lower,
	struct wb_idb_layer *upper)
{
	struct wb_idb_entry *entry;

	/* An emptied upper layer empties the lower one first. */
	if (upper->cleared != 0)
		wb_idb_layer_clear(lower);

	/* Moves each change over; the entries are reused, so nothing is allocated. */
	for (entry = wb_idb_table_first(&upper->table); entry != NULL; entry = wb_idb_table_first(&upper->table)) {
		wb_idb_table_remove(&upper->table, entry);
		wb_idb_layer_set(lower, entry);
	}

	/* The upper layer is empty now. */
	upper->cleared = 0;
	upper->difference = 0;
}

/*
 * Gives the change of the first key at or past a key over the layers.
 */
struct wb_idb_entry *
wb_idb_layers_from(
	struct wb_idb_layer *const *layers,
	size_t count,
	const unsigned char *key,
	size_t length,
	int past)
{
	struct wb_idb_entry *best;
	struct wb_idb_entry *entry;
	struct wb_idb_layer *layer;
	size_t i;
	int order;

	/* Takes the smallest key over the layers, the upper one winning a tie. */
	best = NULL;
	for (i = 0; i < count; i++) {
		layer = layers[i];
		if (layer == NULL)
			continue;
		if (key == NULL)
			entry = wb_idb_table_first(&layer->table);
		else
			entry = wb_idb_table_from(&layer->table, key, length, past);

		/* Only a strictly smaller key replaces what an upper layer gave. */
		if (entry != NULL) {
			order = -1;
			if (best != NULL)
				order = wb_idb_key_compare(entry->key, entry->key_length, best->key, best->key_length);
			if (order < 0)
				best = entry;
		}

		/* Nothing below an emptied layer is seen. */
		if (layer->cleared != 0)
			break;
	}

	/* Succeeded: the change, or NULL at the end. */
	return best;
}

/*
 * Copies the item of a key.
 */
enum wb_idb_result
wb_idb_tree_find(
	const struct wb_idb_tree *tree,
	const unsigned char *key,
	size_t length,
	struct wb_idb_seen *seen,
	int *present)
{
	const struct wb_idb_leaf *leaf;
	const struct wb_idb_change *change;
	struct wb_idb_entry *entry;
	struct wb_idb_layer *layer;
	struct wb_idb_leaf_cursor cursor;
	enum wb_idb_result result;
	size_t index;
	size_t i;
	int found;
	int error;

	/* The top layer that holds the key answers. */
	*present = 0;
	for (i = 0; i < WB_IDB_TREE_LAYERS; i++) {
		layer = tree->layers[i];
		if (layer == NULL)
			continue;
		entry = wb_idb_table_find(&layer->table, key, length);
		if (entry != NULL) {
			change = entry->extra;
			if (change->put == 0)
				return WB_IDB_OK;
			result = tree_seen_change(seen, entry);
			if (result != WB_IDB_OK)
				return result;
			*present = 1;
			return WB_IDB_OK;
		}

		/* An emptied layer hides what lies below. */
		if (layer->cleared != 0)
			return WB_IDB_OK;
	}

	/* A tree without leaves has nothing more. */
	if (tree->leaves->leaves.count == 0)
		return WB_IDB_OK;

	/* Reads the one leaf that can hold the key. */
	index = tree_leaf_of(tree, key, length);
	result = tree_leaf(tree, index, &leaf);
	if (result != WB_IDB_OK)
		return result;
	memset(&cursor, 0, sizeof(cursor));
	error = wb_idb_leaf_seek(leaf, &cursor, key, length, &found);
	result = WB_IDB_OK;
	if (error == ENOMEM)
		result = WB_IDB_NO_MEMORY;
	else if (error != 0)
		result = WB_IDB_LOST;
	else if (found != 0)
		result = tree_leaf_give(leaf, &cursor, seen, present);
	wb_idb_leaf_cursor_release(&cursor);

	/* Succeeded or failed, as the leaf said. */
	return result;
}

/*
 * Copies the item after or before a key.
 */
enum wb_idb_result
wb_idb_tree_step(
	const struct wb_idb_tree *tree,
	const unsigned char *key,
	size_t length,
	int backward,
	int including,
	struct wb_idb_seen *seen,
	int *present)
{
	const struct wb_idb_change *change;
	struct wb_idb_entry *entry;
	struct wb_buffer from;
	const unsigned char *at;
	enum wb_idb_result result;
	size_t at_length;
	int cleared;
	int leaf_present;
	int order;
	int wins;
	int error;

	/* The key may lie in seen, which the walk writes over: keeps a copy. */
	*present = 0;
	wb_buffer_init(&from);
	at = NULL;
	at_length = 0;
	if (key != NULL) {
		error = wb_buffer_append(&from, key, length);
		if (error != 0)
			return WB_IDB_NO_MEMORY;
		at = from.data;
		at_length = from.length;
	}

	/* Steps over removed keys until a put or an item of the leaves is nearest. */
	cleared = tree_cleared(tree);
	result = WB_IDB_OK;
	for (;;) {
		if (backward != 0)
			entry = tree_layers_until(tree->layers, WB_IDB_TREE_LAYERS, at, at_length, including == 0);
		else
			entry = wb_idb_layers_from(tree->layers, WB_IDB_TREE_LAYERS, at, at_length, including == 0);

		/* The item of the leaves, unless a layer emptied them. */
		leaf_present = 0;
		if (cleared == 0) {
			result = tree_leaf_step(tree, at, at_length, backward, including, seen, &leaf_present);
			if (result != WB_IDB_OK)
				break;
		}

		/* The change wins when its key is as near as the leaf's. */
		wins = 0;
		if (entry != NULL) {
			wins = 1;
			if (leaf_present != 0) {
				order = wb_idb_key_compare(entry->key, entry->key_length, seen->key.data, seen->key.length);
				if (backward != 0)
					order = -order;
				if (order > 0)
					wins = 0;
			}
		}

		/* Neither has more, or the leaf's item is the nearest. */
		if (wins == 0) {
			*present = leaf_present;
			break;
		}

		/* A put is the answer; a remove is stepped past. */
		change = entry->extra;
		if (change->put != 0) {
			result = tree_seen_change(seen, entry);
			if (result == WB_IDB_OK)
				*present = 1;
			break;
		}

		/* Goes on past the removed key. */
		at = entry->key;
		at_length = entry->key_length;
		including = 0;
	}

	/* The copy of the caller's key is not needed any more. */
	wb_buffer_release(&from);
	return result;
}

/*
 * Gives the number of items of a tree.
 */
uint64_t
wb_idb_tree_count(
	const struct wb_idb_tree *tree)
{
	const struct wb_idb_manifest_leaf *listed;
	struct wb_idb_layer *layer;
	int64_t total;
	size_t i;

	/* The differences of the layers down to an emptied one. */
	total = 0;
	for (i = 0; i < WB_IDB_TREE_LAYERS; i++) {
		layer = tree->layers[i];
		if (layer == NULL)
			continue;
		total += layer->difference;
		if (layer->cleared != 0)
			return (uint64_t)total;
	}

	/* The items of the leaves. */
	for (i = 0; i < tree->leaves->leaves.count; i++) {
		listed = wb_vector_at(&tree->leaves->leaves, i);
		total += (int64_t)listed->items;
	}

	/* Succeeded: the number of items. */
	return (uint64_t)total;
}

/*
 * Counts the items in a range.
 */
enum wb_idb_result
wb_idb_tree_count_range(
	const struct wb_idb_tree *tree,
	const struct wb_idb_range *range,
	uint64_t *count)
{
	const struct wb_idb_manifest_leaf *listed;
	const struct wb_idb_manifest_leaf *next;
	struct wb_idb_entry *entry;
	struct wb_idb_layer *layer;
	enum wb_idb_result result;
	uint64_t inside;
	size_t leaves;
	size_t i;
	int64_t total;
	int empty;
	int cleared;
	int within;
	int order;
	int full;

	/* A range with its lower bound past its upper one holds nothing. */
	*count = 0;
	empty = tree_range_empty(range);
	if (empty != 0)
		return WB_IDB_OK;

	/* The differences of the changes in the range, down to an emptied layer. */
	total = 0;
	cleared = 0;
	for (i = 0; i < WB_IDB_TREE_LAYERS && cleared == 0; i++) {
		layer = tree->layers[i];
		if (layer == NULL)
			continue;
		cleared = layer->cleared;

		/* The changes from the lower bound on. */
		if (range->lower == NULL)
			entry = wb_idb_table_first(&layer->table);
		else
			entry = wb_idb_table_from(&layer->table, range->lower, range->lower_length, range->lower_including == 0);

		/* Weighs each one until the upper bound. */
		for (; entry != NULL; entry = wb_idb_table_next(entry)) {
			within = tree_below_upper(range, entry->key, entry->key_length);
			if (within == 0)
				break;
			total += tree_change_weight(entry->extra);
		}
	}

	/* The leaves: whole ones by the manifest's count, the two at the ends by reading. */
	leaves = tree->leaves->leaves.count;
	if (cleared != 0)
		leaves = 0;
	for (i = 0; i < leaves; i++) {
		listed = wb_vector_at(&tree->leaves->leaves, i);
		next = NULL;
		if (i + 1U < leaves)
			next = wb_vector_at(&tree->leaves->leaves, i + 1U);

		/* A leaf wholly below the lower bound. */
		if (range->lower != NULL && next != NULL) {
			order = wb_idb_key_compare(next->from.data, next->from.length, range->lower, range->lower_length);
			if (order <= 0)
				continue;
		}

		/* A leaf wholly above the upper bound; the first one's separator is before every key. */
		if (i != 0) {
			within = tree_below_upper(range, listed->from.data, listed->from.length);
			if (within == 0)
				break;
		}

		/* Whether every key from its separator to the next one's lies inside. */
		full = 1;
		if (range->lower != NULL) {
			if (i == 0) {
				full = 0;
			} else {
				order = wb_idb_key_compare(listed->from.data, listed->from.length, range->lower, range->lower_length);
				if (order < 0 || (order == 0 && range->lower_including == 0))
					full = 0;
			}
		}

		/* Its keys are below the next one's separator. */
		if (range->upper != NULL) {
			if (next == NULL) {
				full = 0;
			} else {
				order = wb_idb_key_compare(next->from.data, next->from.length, range->upper, range->upper_length);
				if (order > 0)
					full = 0;
			}
		}

		/* Counts the leaf. */
		if (full != 0) {
			total += (int64_t)listed->items;
			continue;
		}

		/* A leaf at an end of the range is read. */
		result = tree_count_leaf(tree, i, range, &inside);
		if (result != WB_IDB_OK)
			return result;
		total += (int64_t)inside;
	}

	/* Succeeded: the number of items in the range. */
	*count = (uint64_t)total;
	return WB_IDB_OK;
}

/*
 * Appends the bytes of a value that lies in V records.
 */
enum wb_idb_result
wb_idb_tree_value(
	const struct wb_idb_tree *tree,
	const struct wb_idb_seen *seen,
	struct wb_buffer *out)
{
	struct wb_buffer record;
	enum wb_idb_result result;
	uint64_t hash;
	size_t start;
	size_t length;
	int error;

	/* Only a value outside has V records. */
	if (seen->outside == 0)
		return WB_IDB_FAILED;

	/* The length is bounded before any memory is taken for it. */
	if (seen->value_length == 0 || seen->value_length > WB_IDB_VALUE_BYTES_MAX)
		return WB_IDB_UNREADABLE;
	length = (size_t)seen->value_length;
	if (length > (size_t)-1 - out->length - 1U)
		return WB_IDB_UNREADABLE;
	start = out->length;
	error = wb_buffer_reserve(out, length);
	if (error != 0)
		return WB_IDB_NO_MEMORY;

	/* Reads every part, then checks the hash of the whole value. */
	wb_buffer_init(&record);
	result = tree_value_parts(tree, seen, &record, out);
	wb_buffer_release(&record);
	if (result == WB_IDB_OK) {
		hash = wb_storage_hash(out->data + start, out->length - start);
		if (hash != seen->value_hash)
			result = WB_IDB_LOST;
	}

	/* A value that is not right is taken back out. */
	if (result != WB_IDB_OK) {
		out->length = start;
		out->data[start] = 0;
		return result;
	}

	/* Succeeded: the value is at the end of out. */
	return WB_IDB_OK;
}

/*
 * Frees what a seen item holds.
 */
void
wb_idb_seen_release(
	struct wb_idb_seen *seen)
{
	/* The buffers, then the rest to zeros. */
	wb_buffer_release(&seen->key);
	wb_buffer_release(&seen->original);
	wb_buffer_release(&seen->payload);
	memset(seen, 0, sizeof(*seen));
}

/* Takes a slot out of the cache's order of use. */
static void
tree_slot_unlink(
	struct wb_idb_leaf_cache *cache,
	struct wb_idb_leaf_slot *slot)
{
	/* The newer side. */
	if (slot->newer != NULL)
		slot->newer->older = slot->older;
	else
		cache->newest = slot->older;

	/* The older side. */
	if (slot->older != NULL)
		slot->older->newer = slot->newer;
	else
		cache->oldest = slot->newer;
	slot->newer = NULL;
	slot->older = NULL;
}

/* Makes a slot the one used last. */
static void
tree_slot_push(
	struct wb_idb_leaf_cache *cache,
	struct wb_idb_leaf_slot *slot)
{
	/* In front of the one used last before. */
	slot->older = cache->newest;
	slot->newer = NULL;
	if (cache->newest != NULL)
		cache->newest->newer = slot;
	cache->newest = slot;
	if (cache->oldest == NULL)
		cache->oldest = slot;
}

/* Drops a leaf from the cache. */
static void
tree_slot_drop(
	struct wb_idb_leaf_cache *cache,
	struct wb_idb_leaf_slot *slot)
{
	struct wb_idb_entry *entry;

	/* Out of the order and the table. */
	entry = slot->entry;
	tree_slot_unlink(cache, slot);
	wb_idb_table_remove(&cache->names, entry);
	cache->bytes -= slot->bytes;

	/* Frees the leaf, the record and the entry that holds the slot. */
	wb_idb_leaf_close(&slot->leaf);
	wb_buffer_release(&slot->record);
	wb_idb_entry_free(entry);
}

/* Tells whether a kept leaf is what the manifest lists for the tree. */
static int
tree_slot_matches(
	const struct wb_idb_tree *tree,
	const struct wb_idb_manifest_leaf *listed,
	const struct wb_idb_leaf_slot *slot)
{
	const struct wb_idb_leaf_id *id;

	/* The record the manifest names. */
	if (slot->record.length != listed->length || slot->checksum != listed->checksum)
		return 0;
	if (slot->leaf.count != listed->items)
		return 0;

	/* And the leaf of this tree. */
	id = &slot->leaf.id;
	if (id->store != tree->id.store || id->tree != tree->id.tree)
		return 0;
	if (id->index != tree->id.index || id->number != listed->number)
		return 0;

	/* Succeeded: it is the listed leaf. */
	return 1;
}

/*
 * Gives the leaf at index of the tree, from the cache or the disk.  It holds
 * only until the next leaf is asked for.
 */
static enum wb_idb_result
tree_leaf(
	const struct wb_idb_tree *tree,
	size_t index,
	const struct wb_idb_leaf **leaf)
{
	const struct wb_idb_manifest_leaf *listed;
	struct wb_idb_leaf_cache *cache;
	struct wb_idb_leaf_slot *slot;
	struct wb_idb_entry *entry;
	enum wb_idb_result result;
	char name[WB_IDB_NAME_MAX];
	int length;
	int matches;

	/* The name of the leaf's record. */
	listed = wb_vector_at(&tree->leaves->leaves, index);
	length = snprintf(name, sizeof(name), "%s%llx", tree->prefix, (unsigned long long)listed->number);
	if (length < 0 || (size_t)length >= sizeof(name))
		return WB_IDB_UNREADABLE;

	/* A kept one is used again, after a check that it is the one listed. */
	cache = tree->cache;
	entry = wb_idb_table_find(&cache->names, (const unsigned char *)name, (size_t)length);
	if (entry != NULL) {
		slot = entry->extra;
		matches = tree_slot_matches(tree, listed, slot);
		if (matches == 0)
			return WB_IDB_LOST;
		tree_slot_unlink(cache, slot);
		tree_slot_push(cache, slot);
		*leaf = &slot->leaf;
		return WB_IDB_OK;
	}

	/* Reads it from the disk. */
	result = tree_load(tree, name, listed, &slot);
	if (result != WB_IDB_OK)
		return result;

	/* Succeeded: the leaf. */
	*leaf = &slot->leaf;
	return WB_IDB_OK;
}

/* Reads, checks and opens a leaf record, and keeps it in the cache. */
static enum wb_idb_result
tree_load(
	const struct wb_idb_tree *tree,
	const char *name,
	const struct wb_idb_manifest_leaf *listed,
	struct wb_idb_leaf_slot **slot)
{
	struct wb_buffer record;
	struct wb_idb_leaf leaf;
	struct wb_idb_leaf_slot checked;
	enum wb_idb_result result;
	enum wb_idb_read read;
	uint64_t checksum;
	int matches;
	int error;

	/* Room for the whole record is taken first, so that a lack of memory is told as one. */
	if (listed->length > (size_t)-1 / 4U)
		return WB_IDB_LOST;
	wb_buffer_init(&record);
	error = wb_buffer_reserve(&record, (size_t)listed->length);
	if (error != 0)
		return WB_IDB_NO_MEMORY;

	/* A record that may come back makes the request fail; one that will not loses the database. */
	read = wb_idb_io_read(tree->cache->io, name, WB_IDB_RECORD_LEAF, &record);
	if (read != WB_IDB_FOUND) {
		wb_buffer_release(&record);
		if (read == WB_IDB_UNKNOWN)
			return WB_IDB_UNREADABLE;
		return WB_IDB_LOST;
	}

	/* Opens and checks every item. */
	error = wb_idb_leaf_open(record.data, record.length, &leaf);
	if (error != 0) {
		wb_buffer_release(&record);
		if (error == ENOMEM)
			return WB_IDB_NO_MEMORY;
		if (error == ENOTSUP)
			return WB_IDB_UNREADABLE;
		return WB_IDB_LOST;
	}

	/* The record must be the one the manifest lists. */
	error = wb_idb_record_checksum(record.data, record.length, &checksum);
	memset(&checked, 0, sizeof(checked));
	checked.record = record;
	checked.leaf = leaf;
	checked.checksum = checksum;
	matches = tree_slot_matches(tree, listed, &checked);
	if (error != 0 || matches == 0) {
		wb_idb_leaf_close(&leaf);
		wb_buffer_release(&record);
		return WB_IDB_LOST;
	}

	/* Keeps it; the cache takes the record and the leaf. */
	result = tree_keep(tree->cache, name, &record, &leaf, checksum, slot);
	if (result != WB_IDB_OK) {
		wb_idb_leaf_close(&leaf);
		wb_buffer_release(&record);
		return result;
	}

	/* Succeeded: the slot holds the leaf. */
	return WB_IDB_OK;
}

/* Puts a leaf into the cache as the one used last, and drops the oldest past the limit. */
static enum wb_idb_result
tree_keep(
	struct wb_idb_leaf_cache *cache,
	const char *name,
	struct wb_buffer *record,
	struct wb_idb_leaf *leaf,
	uint64_t checksum,
	struct wb_idb_leaf_slot **slot)
{
	struct wb_idb_entry *entry;
	struct wb_idb_leaf_slot *made;
	size_t length;
	int error;

	/* The entry of the name holds the slot. */
	length = strlen(name);
	error = wb_idb_entry_new(&cache->names, (const unsigned char *)name, length, sizeof(*made), &entry);
	if (error != 0)
		return WB_IDB_NO_MEMORY;
	made = entry->extra;
	made->entry = entry;
	made->record = *record;
	made->leaf = *leaf;
	made->checksum = checksum;
	made->bytes = record->capacity + leaf->restart_count * sizeof(leaf->restarts[0]) + entry->size;

	/* The name was not there, so this cannot fail. */
	error = wb_idb_table_insert(&cache->names, entry);
	(void)error;
	tree_slot_push(cache, made);
	cache->bytes += made->bytes;

	/* The one just read stays, whatever its size. */
	while (cache->bytes > cache->limit && cache->oldest != made)
		tree_slot_drop(cache, cache->oldest);

	/* Succeeded: the cache keeps the leaf. */
	*slot = made;
	return WB_IDB_OK;
}

/* Gives what a change adds to the number of items. */
static int
tree_change_weight(
	const struct wb_idb_change *change)
{
	/* A remove takes one away; a put of a new key adds one. */
	if (change->put == 0)
		return -1;
	if (change->existed == 0)
		return 1;

	/* Succeeded: a put over a key changes no number. */
	return 0;
}

/* Tells whether any layer of a tree emptied what lies below. */
static int
tree_cleared(
	const struct wb_idb_tree *tree)
{
	size_t i;

	/* One emptied layer hides the leaves. */
	for (i = 0; i < WB_IDB_TREE_LAYERS; i++) {
		if (tree->layers[i] != NULL && tree->layers[i]->cleared != 0)
			return 1;
	}

	/* Succeeded: the leaves are seen. */
	return 0;
}

/* Gives the last leaf whose separator is at the key or before it; the tree has leaves. */
static size_t
tree_leaf_of(
	const struct wb_idb_tree *tree,
	const unsigned char *key,
	size_t length)
{
	const struct wb_idb_manifest_leaf *listed;
	size_t low;
	size_t high;
	size_t middle;
	int order;

	/* The first leaf's separator is empty and before every key. */
	low = 0;
	high = tree->leaves->leaves.count;
	while (high - low > 1U) {
		middle = low + (high - low) / 2U;
		listed = wb_vector_at(&tree->leaves->leaves, middle);
		order = wb_idb_key_compare(listed->from.data, listed->from.length, key, length);
		if (order <= 0)
			low = middle;
		else
			high = middle;
	}

	/* Succeeded: the leaf that can hold the key. */
	return low;
}

/* Gives the change of the last key at a key (before 0) or before it over the layers. */
static struct wb_idb_entry *
tree_layers_until(
	struct wb_idb_layer *const *layers,
	size_t count,
	const unsigned char *key,
	size_t length,
	int before)
{
	struct wb_idb_entry *best;
	struct wb_idb_entry *entry;
	struct wb_idb_layer *layer;
	size_t i;
	int order;

	/* Takes the largest key over the layers, the upper one winning a tie. */
	best = NULL;
	for (i = 0; i < count; i++) {
		layer = layers[i];
		if (layer == NULL)
			continue;
		if (key == NULL)
			entry = wb_idb_table_last(&layer->table);
		else
			entry = wb_idb_table_until(&layer->table, key, length, before);

		/* Only a strictly larger key replaces what an upper layer gave. */
		if (entry != NULL) {
			order = 1;
			if (best != NULL)
				order = wb_idb_key_compare(entry->key, entry->key_length, best->key, best->key_length);
			if (order > 0)
				best = entry;
		}

		/* Nothing below an emptied layer is seen. */
		if (layer->cleared != 0)
			break;
	}

	/* Succeeded: the change, or NULL at the start. */
	return best;
}

/*
 * Copies into seen the item of the leaves next after or before key (or at it
 * when including).  *present stays 0 when there is none.
 */
static enum wb_idb_result
tree_leaf_step(
	const struct wb_idb_tree *tree,
	const unsigned char *key,
	size_t length,
	int backward,
	int including,
	struct wb_idb_seen *seen,
	int *present)
{
	const struct wb_idb_leaf *leaf;
	struct wb_idb_leaf_cursor cursor;
	enum wb_idb_result result;
	uint64_t place;
	size_t count;
	size_t index;
	int found;
	int error;

	/* A tree without leaves has nothing. */
	*present = 0;
	count = tree->leaves->leaves.count;
	if (count == 0)
		return WB_IDB_OK;

	/* The leaf the walk starts in. */
	index = 0;
	if (key != NULL)
		index = tree_leaf_of(tree, key, length);
	else if (backward != 0)
		index = count - 1U;
	result = tree_leaf(tree, index, &leaf);
	if (result != WB_IDB_OK)
		return result;

	/*
	 * The place in it: forward gives the item at place, backward the one
	 * before it.
	 */
	memset(&cursor, 0, sizeof(cursor));
	place = 0;
	if (key == NULL) {
		if (backward != 0)
			place = leaf->count;
	} else {
		error = wb_idb_leaf_seek(leaf, &cursor, key, length, &found);
		if (error != 0) {
			wb_idb_leaf_cursor_release(&cursor);
			if (error == ENOMEM)
				return WB_IDB_NO_MEMORY;
			return WB_IDB_LOST;
		}

		/* A found key is passed forward, and counted backward, as including asks. */
		place = cursor.item;
		if (found != 0 && (backward != 0) == (including != 0))
			place++;
	}

	/* Goes over to the neighbour leaf past an end of this one. */
	if (backward == 0 && place >= leaf->count) {
		if (index + 1U == count) {
			wb_idb_leaf_cursor_release(&cursor);
			return WB_IDB_OK;
		}

		/* The first item of the next leaf. */
		result = tree_leaf(tree, index + 1U, &leaf);
		place = 0;
	} else if (backward != 0 && place == 0) {
		if (index == 0) {
			wb_idb_leaf_cursor_release(&cursor);
			return WB_IDB_OK;
		}

		/* The last item of the leaf before. */
		result = tree_leaf(tree, index - 1U, &leaf);
		if (result == WB_IDB_OK)
			place = leaf->count;
	}

	/* Gives the item. */
	if (result == WB_IDB_OK) {
		if (backward != 0)
			place--;
		error = wb_idb_leaf_at(leaf, &cursor, place);
		if (error == ENOMEM)
			result = WB_IDB_NO_MEMORY;
		else if (error != 0)
			result = WB_IDB_LOST;
		else
			result = tree_leaf_give(leaf, &cursor, seen, present);
	}

	/* The cursor's key was copied out. */
	wb_idb_leaf_cursor_release(&cursor);
	return result;
}

/* Copies the item at a cursor into seen. */
static enum wb_idb_result
tree_leaf_give(
	const struct wb_idb_leaf *leaf,
	struct wb_idb_leaf_cursor *cursor,
	struct wb_idb_seen *seen,
	int *present)
{
	struct wb_idb_leaf_item item;
	enum wb_idb_result result;
	int here;
	int error;

	/* Reads the item. */
	error = wb_idb_leaf_next(leaf, cursor, &item, &here);
	if (error == ENOMEM)
		return WB_IDB_NO_MEMORY;
	if (error != 0)
		return WB_IDB_LOST;
	if (here == 0)
		return WB_IDB_OK;

	/* Copies it out. */
	result = tree_seen_fill(seen, &item);
	if (result != WB_IDB_OK)
		return result;

	/* Succeeded: seen holds the item. */
	*present = 1;
	return WB_IDB_OK;
}

/* Copies a leaf item into seen. */
static enum wb_idb_result
tree_seen_fill(
	struct wb_idb_seen *seen,
	const struct wb_idb_leaf_item *item)
{
	int error;

	/* The key. */
	wb_buffer_clear(&seen->key);
	error = wb_buffer_append(&seen->key, item->key, item->key_length);
	if (error != 0)
		return WB_IDB_NO_MEMORY;

	/* The original key, when there is one. */
	wb_buffer_clear(&seen->original);
	seen->has_original = 0;
	if (item->original != NULL && item->original_length != 0) {
		error = wb_buffer_append(&seen->original, item->original, item->original_length);
		if (error != 0)
			return WB_IDB_NO_MEMORY;
		seen->has_original = 1;
	}

	/* The value inside. */
	wb_buffer_clear(&seen->payload);
	if (item->payload_length != 0) {
		error = wb_buffer_append(&seen->payload, item->payload, item->payload_length);
		if (error != 0)
			return WB_IDB_NO_MEMORY;
	}

	/* What describes the value. */
	seen->inject = item->inject;
	seen->outside = item->outside;
	seen->value_number = item->value_number;
	seen->value_length = item->value_length;
	seen->value_hash = item->value_hash;

	/* Succeeded: seen holds a copy of the item. */
	return WB_IDB_OK;
}

/* Copies the item a put holds into seen. */
static enum wb_idb_result
tree_seen_change(
	struct wb_idb_seen *seen,
	const struct wb_idb_entry *entry)
{
	const struct wb_idb_change *change;
	struct wb_idb_leaf_item item;
	enum wb_idb_result result;

	/* The same parts a leaf item has. */
	change = entry->extra;
	memset(&item, 0, sizeof(item));
	item.key = entry->key;
	item.key_length = entry->key_length;
	item.original = change->original;
	item.original_length = change->original_length;
	item.payload = change->payload;
	item.payload_length = change->payload_length;
	item.inject = change->inject;
	item.outside = change->outside;
	item.value_number = change->value_number;
	item.value_length = change->value_length;
	item.value_hash = change->value_hash;
	result = tree_seen_fill(seen, &item);

	/* Succeeded or failed as the copy did. */
	return result;
}

/* Tells whether a range holds no key at all. */
static int
tree_range_empty(
	const struct wb_idb_range *range)
{
	int order;

	/* A range open on one side holds keys. */
	if (range->lower == NULL || range->upper == NULL)
		return 0;

	/* Crossed bounds, or one key left out. */
	order = wb_idb_key_compare(range->lower, range->lower_length, range->upper, range->upper_length);
	if (order > 0)
		return 1;
	if (order == 0 && (range->lower_including == 0 || range->upper_including == 0))
		return 1;

	/* Succeeded: it holds keys. */
	return 0;
}

/* Tells whether a key is not past the upper bound of a range. */
static int
tree_below_upper(
	const struct wb_idb_range *range,
	const unsigned char *key,
	size_t length)
{
	int order;

	/* No upper bound holds every key. */
	if (range->upper == NULL)
		return 1;

	/* Before the bound, or on it when it counts. */
	order = wb_idb_key_compare(key, length, range->upper, range->upper_length);
	if (order < 0)
		return 1;
	if (order == 0 && range->upper_including != 0)
		return 1;

	/* Succeeded: the key is past. */
	return 0;
}

/* Counts the items of one leaf that lie in a range. */
static enum wb_idb_result
tree_count_leaf(
	const struct wb_idb_tree *tree,
	size_t index,
	const struct wb_idb_range *range,
	uint64_t *inside)
{
	const struct wb_idb_leaf *leaf;
	struct wb_idb_leaf_cursor cursor;
	enum wb_idb_result result;
	uint64_t start;
	uint64_t end;
	int found;
	int error;

	/* Reads the leaf. */
	*inside = 0;
	result = tree_leaf(tree, index, &leaf);
	if (result != WB_IDB_OK)
		return result;

	/* The first item at the lower bound, or past it when the bound is left out. */
	memset(&cursor, 0, sizeof(cursor));
	start = 0;
	end = leaf->count;
	error = 0;
	if (range->lower != NULL) {
		error = wb_idb_leaf_seek(leaf, &cursor, range->lower, range->lower_length, &found);
		if (error == 0) {
			start = cursor.item;
			if (found != 0 && range->lower_including == 0)
				start++;
		}
	}

	/* The first item past the upper bound. */
	if (error == 0 && range->upper != NULL) {
		error = wb_idb_leaf_seek(leaf, &cursor, range->upper, range->upper_length, &found);
		if (error == 0) {
			end = cursor.item;
			if (found != 0 && range->upper_including != 0)
				end++;
		}
	}

	/* The cursor is done with. */
	wb_idb_leaf_cursor_release(&cursor);
	if (error == ENOMEM)
		return WB_IDB_NO_MEMORY;
	if (error != 0)
		return WB_IDB_LOST;
	if (end > start)
		*inside = end - start;

	/* Succeeded: the number inside. */
	return WB_IDB_OK;
}

/* Reads the V records of a value in order and appends their bytes to out. */
static enum wb_idb_result
tree_value_parts(
	const struct wb_idb_tree *tree,
	const struct wb_idb_seen *seen,
	struct wb_buffer *record,
	struct wb_buffer *out)
{
	char name[WB_IDB_NAME_MAX];
	const unsigned char *data;
	enum wb_idb_read read;
	size_t data_length;
	size_t part;
	uint64_t left;
	uint32_t at;
	int length;
	int error;

	/* One record for each 16 MiB and one for what is left. */
	left = seen->value_length;
	for (at = 0; left != 0; at++) {
		/* The name of the value's part: the leaves' prefix with the kind of V. */
		length = snprintf(name, sizeof(name), "e%s%llx-%x", tree->prefix + 1, (unsigned long long)seen->value_number, (unsigned)at);
		if (length < 0 || (size_t)length >= sizeof(name))
			return WB_IDB_UNREADABLE;

		/* Room for the record first, so that a lack of memory is told as one. */
		part = WB_IDB_VALUE_PART;
		if (left < part)
			part = (size_t)left;
		wb_buffer_clear(record);
		error = wb_buffer_reserve(record, part + TREE_VALUE_OVERHEAD);
		if (error != 0)
			return WB_IDB_NO_MEMORY;

		/* A part that may still come back is unreadable; one that is gone or damaged is lost. */
		read = wb_idb_io_read(tree->cache->io, name, WB_IDB_RECORD_VALUE, record);
		if (read == WB_IDB_UNKNOWN)
			return WB_IDB_UNREADABLE;
		if (read != WB_IDB_FOUND)
			return WB_IDB_LOST;

		/* A whole record must be this part of this value; a newer version is not damage. */
		error = wb_idb_value_part_read(record->data, record->length, seen->value_number, at, seen->value_length, &data, &data_length);
		if (error == ENOTSUP)
			return WB_IDB_UNREADABLE;
		if (error != 0)
			return WB_IDB_LOST;

		/* The room for the whole value was taken before. */
		error = wb_buffer_append(out, data, data_length);
		if (error != 0)
			return WB_IDB_NO_MEMORY;
		left -= data_length;
	}

	/* Succeeded: every part is in out. */
	return WB_IDB_OK;
}
