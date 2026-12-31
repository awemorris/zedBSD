/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The manifest records of IndexedDB (their bytes and their rules are described
 * in indexed-manifest.h).  A manifest is checked by the same rules before it
 * is written and after it is read, so that nothing is written that cannot be
 * read back.
 */

#include "storage/indexed-manifest.h"
#include "storage/indexed-bytes.h"
#include "storage/indexed-disk.h"
#include "storage/indexed-key.h"
#include "storage/records.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The fixed head of a manifest body. */
#define MANIFEST_HEAD		88U

/* The marks of a store and of an index. */
#define MANIFEST_AUTO		0x01U
#define MANIFEST_UNIQUE		0x01U
#define MANIFEST_MULTI		0x02U

/* The fewest bytes of each entry, for a count to be compared with the bytes that remain. */
#define MANIFEST_STORE_MIN	9U
#define MANIFEST_VALUE_MIN	2U
#define MANIFEST_INDEX_MIN	6U
#define MANIFEST_LEAF_MIN	12U

/* The shortest D record, the header and a byte of body. */
#define MANIFEST_LEAF_LENGTH_MIN	(WB_IDB_RECORD_HEADER + 1U)

/* The longest separating key, two keys of an index tree. */
#define MANIFEST_FROM_MAX	(2U * (size_t)WB_IDB_KEY_MAX)

/* The largest next generated key: 2^53 + 1. */
#define MANIFEST_NEXT_KEY_MAX	((UINT64_C(1) << 53) + 1U)

/*
 * The numbers gathered from a manifest to be compared: those of the leaves, of
 * the values and of the indexes, each of which no two may share.
 */
struct manifest_numbers {
	struct wb_vector leaves;
	struct wb_vector values;
	struct wb_vector indexes;
};

static void manifest_store_init(struct wb_idb_manifest_store *store);
static void manifest_index_init(struct wb_idb_manifest_index *index);
static void manifest_path_init(struct wb_idb_manifest_path *path);
static void manifest_tree_init(struct wb_idb_manifest_tree *tree);
static void manifest_store_release(struct wb_idb_manifest_store *store);
static void manifest_index_release(struct wb_idb_manifest_index *index);
static void manifest_path_release(struct wb_idb_manifest_path *path);
static void manifest_tree_release(struct wb_idb_manifest_tree *tree);
static int manifest_check(const struct wb_idb_manifest *manifest);
static int manifest_stores_check(const struct wb_idb_manifest *manifest, struct manifest_numbers *numbers);
static int manifest_store_check(const struct wb_idb_manifest *manifest, const struct wb_idb_manifest_store *store, struct manifest_numbers *numbers);
static int manifest_index_check(const struct wb_idb_manifest *manifest, const struct wb_idb_manifest_index *index, struct manifest_numbers *numbers);
static int manifest_path_check(const struct wb_idb_manifest_path *path);
static int manifest_tree_check(const struct wb_idb_manifest *manifest, const struct wb_idb_manifest_tree *tree, struct manifest_numbers *numbers);
static int manifest_names_check(const struct wb_units **names, size_t count);
static int manifest_store_names_check(const struct wb_idb_manifest *manifest);
static int manifest_index_names_check(const struct wb_idb_manifest_store *store);
static int manifest_name_compare(const void *left, const void *right);
static int manifest_numbers_unique(struct wb_vector *numbers);
static int manifest_number_compare(const void *left, const void *right);
static int manifest_encode(const struct wb_idb_manifest *manifest, struct wb_buffer *out);
static int manifest_store_encode(const struct wb_idb_manifest_store *store, struct wb_buffer *out);
static int manifest_values_encode(const struct wb_idb_manifest_store *store, struct wb_buffer *out);
static int manifest_index_encode(const struct wb_idb_manifest_index *index, struct wb_buffer *out);
static int manifest_path_encode(const struct wb_idb_manifest_path *path, struct wb_buffer *out);
static int manifest_tree_encode(const struct wb_idb_manifest_tree *tree, struct wb_buffer *out);
static int manifest_parse(const unsigned char *body, size_t length, struct wb_idb_manifest *manifest);
static int manifest_store_parse(const unsigned char *body, size_t length, size_t *at, struct wb_idb_manifest *manifest, struct wb_idb_manifest_store *store);
static int manifest_values_parse(const unsigned char *body, size_t length, size_t *at, uint64_t next_value, struct wb_idb_manifest_store *store);
static int manifest_index_parse(const unsigned char *body, size_t length, size_t *at, struct wb_idb_manifest_index *index);
static int manifest_path_parse(const unsigned char *body, size_t length, size_t *at, struct wb_idb_manifest_path *path);
static int manifest_tree_parse(const unsigned char *body, size_t length, size_t *at, struct wb_idb_manifest_tree *tree);
static int manifest_number32_read(const unsigned char *body, size_t length, size_t *at, uint32_t *value);
static int manifest_byte_read(const unsigned char *body, size_t length, size_t *at, unsigned *value);
static int manifest_copy_into(const struct wb_idb_manifest *from, struct wb_idb_manifest *to, int with_leaves);
static int manifest_store_copy(const struct wb_idb_manifest_store *from, struct wb_idb_manifest_store *to, int with_leaves);
static int manifest_index_copy(const struct wb_idb_manifest_index *from, struct wb_idb_manifest_index *to, int with_leaves);
static int manifest_path_copy(const struct wb_idb_manifest_path *from, struct wb_idb_manifest_path *to);
static int manifest_tree_copy(const struct wb_idb_manifest_tree *from, struct wb_idb_manifest_tree *to);

/*
 * Makes an empty manifest.
 */
void
wb_idb_manifest_init(
	struct wb_idb_manifest *manifest)
{
	/* A missing manifest is nothing to make. */
	if (manifest == NULL)
		return;

	/* Nothing is held, and the array knows the size of a store. */
	memset(manifest, 0, sizeof(*manifest));
	wb_buffer_init(&manifest->site);
	wb_units_init(&manifest->name);
	wb_vector_init(&manifest->stores, sizeof(struct wb_idb_manifest_store));
}

/*
 * Frees what a manifest holds and leaves it empty.
 */
void
wb_idb_manifest_release(
	struct wb_idb_manifest *manifest)
{
	size_t index;

	/* A missing manifest holds nothing. */
	if (manifest == NULL)
		return;

	/* Frees what each store holds. */
	for (index = 0;
	     index < manifest->stores.count;
	     index++)
		manifest_store_release(wb_vector_at(&manifest->stores, index));

	/* Frees the array, the name and the storage key, then starts over. */
	wb_vector_release(&manifest->stores);
	wb_units_release(&manifest->name);
	wb_buffer_release(&manifest->site);
	wb_idb_manifest_init(manifest);
}

/*
 * Appends the record of a manifest.
 */
int
wb_idb_manifest_write(
	const struct wb_idb_manifest *manifest,
	struct wb_buffer *out)
{
	size_t before;
	int error;

	/* Refuses missing arguments. */
	if (manifest == NULL || out == NULL)
		return EINVAL;

	/* Refuses, before anything is written, what the reader would refuse. */
	error = manifest_check(manifest);
	if (error != 0)
		return error;

	/* Writes the record, taking it back out when it cannot be whole or is too large. */
	before = out->length;
	error = manifest_encode(manifest, out);
	if (error == 0 && out->length - before > WB_IDB_MANIFEST_FULL)
		error = EFBIG;
	if (error != 0) {
		out->length = before;
		if (out->data != NULL)
			out->data[before] = '\0';
		return error;
	}

	/* Succeeded: the record is at the end. */
	return 0;
}

/*
 * Reads the record of a manifest.
 */
int
wb_idb_manifest_read(
	const unsigned char *bytes,
	size_t length,
	struct wb_idb_manifest *manifest)
{
	const unsigned char *body;
	size_t body_length;
	int error;

	/* Refuses a missing manifest, and empties the one given. */
	if (manifest == NULL)
		return EINVAL;
	wb_idb_manifest_release(manifest);

	/* Checks the header and finds the body. */
	error = wb_idb_record_check(bytes, length, WB_IDB_RECORD_MANIFEST, &body, &body_length);
	if (error != 0)
		return error;

	/* Reads the stores, then checks them by the rules. */
	error = manifest_parse(body, body_length, manifest);
	if (error == 0)
		error = manifest_check(manifest);
	if (error != 0) {
		wb_idb_manifest_release(manifest);
		return error;
	}

	/* Succeeded: the manifest holds what the record says. */
	return 0;
}

/*
 * Copies a manifest, with or without the leaves of its trees.
 */
int
wb_idb_manifest_copy(
	const struct wb_idb_manifest *from,
	struct wb_idb_manifest *to,
	int with_leaves)
{
	int error;

	/* Refuses missing arguments, and copying onto itself. */
	if (from == NULL || to == NULL || from == to)
		return EINVAL;

	/* Empties the copy, then fills it. */
	wb_idb_manifest_release(to);
	error = manifest_copy_into(from, to, with_leaves);
	if (error != 0) {
		wb_idb_manifest_release(to);
		return error;
	}

	/* Succeeded: the copy holds its own of everything. */
	return 0;
}

/*
 * Gives the store of an id.
 */
struct wb_idb_manifest_store *
wb_idb_manifest_find_store(
	const struct wb_idb_manifest *manifest,
	uint32_t id)
{
	struct wb_idb_manifest_store *store;
	size_t low;
	size_t high;
	size_t middle;

	/* A missing manifest has no store. */
	if (manifest == NULL)
		return NULL;

	/* Searches by halves, the stores ascending by id. */
	low = 0;
	high = manifest->stores.count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		store = wb_vector_at(&manifest->stores, middle);
		if (store->id == id)
			return store;
		if (store->id < id)
			low = middle + 1U;
		else
			high = middle;
	}

	/* Succeeded: there is none. */
	return NULL;
}

/*
 * Gives the index of an id.
 */
struct wb_idb_manifest_index *
wb_idb_manifest_find_index(
	const struct wb_idb_manifest_store *store,
	uint32_t id)
{
	struct wb_idb_manifest_index *index;
	size_t i;

	/* A missing store has no index. */
	if (store == NULL)
		return NULL;

	/* Looks through them, which are few. */
	for (i = 0; i < store->indexes.count; i++) {
		index = wb_vector_at(&store->indexes, i);
		if (index->id == id)
			return index;
	}

	/* Succeeded: there is none. */
	return NULL;
}

/*
 * Appends a new store to a manifest.
 */
int
wb_idb_manifest_add_store(
	struct wb_idb_manifest *manifest,
	uint32_t id,
	const struct wb_units *name,
	int auto_increment,
	const struct wb_idb_manifest_path *path)
{
	struct wb_idb_manifest_store made;
	int error;

	/* Refuses missing arguments and a path M would not take. */
	if (manifest == NULL || name == NULL || path == NULL)
		return EINVAL;
	error = manifest_path_check(path);
	if (error != 0)
		return error;

	/* Makes the whole store apart. */
	manifest_store_init(&made);
	made.id = id;
	made.next_key = 1;
	if (auto_increment != 0)
		made.auto_increment = 1;
	error = wb_units_append(&made.name, name->data, name->length);
	if (error == 0)
		error = manifest_path_copy(path, &made.path);
	if (error == 0)
		error = wb_vector_push(&manifest->stores, &made);
	if (error != 0) {
		manifest_store_release(&made);
		return ENOMEM;
	}

	/* Succeeded: the manifest owns it. */
	return 0;
}

/*
 * Takes a store out of a manifest and frees it.
 */
void
wb_idb_manifest_remove_store(
	struct wb_idb_manifest *manifest,
	uint32_t id)
{
	struct wb_idb_manifest_store *store;
	size_t at;

	/* Only a store that is there. */
	store = wb_idb_manifest_find_store(manifest, id);
	if (store == NULL)
		return;

	/* Frees it, then closes the gap it leaves in the array. */
	at = (size_t)(store - (struct wb_idb_manifest_store *)manifest->stores.items);
	manifest_store_release(store);
	memmove(store, store + 1, (manifest->stores.count - at - 1U) * sizeof(*store));
	manifest->stores.count--;
}

/*
 * Appends a new index to a store.
 */
int
wb_idb_manifest_add_index(
	struct wb_idb_manifest_store *store,
	uint32_t id,
	const struct wb_units *name,
	int unique,
	int multi_entry,
	const struct wb_idb_manifest_path *path)
{
	struct wb_idb_manifest_index made;
	int error;

	/* Refuses missing arguments and a path M would not take: none, or a list for several keys of one. */
	if (store == NULL || name == NULL || path == NULL)
		return EINVAL;
	error = manifest_path_check(path);
	if (error != 0)
		return error;
	if (path->kind == WB_IDB_PATH_NONE)
		return EINVAL;
	if (multi_entry != 0 && path->kind == WB_IDB_PATH_SEQUENCE)
		return EINVAL;

	/* Makes the whole index apart. */
	manifest_index_init(&made);
	made.id = id;
	if (unique != 0)
		made.unique = 1;
	if (multi_entry != 0)
		made.multi_entry = 1;
	error = wb_units_append(&made.name, name->data, name->length);
	if (error == 0)
		error = manifest_path_copy(path, &made.path);
	if (error == 0)
		error = wb_vector_push(&store->indexes, &made);
	if (error != 0) {
		manifest_index_release(&made);
		return ENOMEM;
	}

	/* Succeeded: the store owns it. */
	return 0;
}

/*
 * Takes an index out of a store and frees it.
 */
void
wb_idb_manifest_remove_index(
	struct wb_idb_manifest_store *store,
	uint32_t id)
{
	struct wb_idb_manifest_index *index;
	size_t at;

	/* Only an index that is there. */
	index = wb_idb_manifest_find_index(store, id);
	if (index == NULL)
		return;

	/* Frees it, then closes the gap it leaves in the array. */
	at = (size_t)(index - (struct wb_idb_manifest_index *)store->indexes.items);
	manifest_index_release(index);
	memmove(index, index + 1, (store->indexes.count - at - 1U) * sizeof(*index));
	store->indexes.count--;
}

/* Makes an empty store. */
static void
manifest_store_init(
	struct wb_idb_manifest_store *store)
{
	/* Nothing is held, and each array knows the size of its entries. */
	memset(store, 0, sizeof(*store));
	wb_units_init(&store->name);
	manifest_path_init(&store->path);
	wb_vector_init(&store->values, sizeof(struct wb_idb_manifest_value));
	wb_vector_init(&store->indexes, sizeof(struct wb_idb_manifest_index));
	manifest_tree_init(&store->data);
	manifest_tree_init(&store->back);
}

/* Makes an empty index. */
static void
manifest_index_init(
	struct wb_idb_manifest_index *index)
{
	/* Nothing is held. */
	memset(index, 0, sizeof(*index));
	wb_units_init(&index->name);
	manifest_path_init(&index->path);
	manifest_tree_init(&index->tree);
}

/* Makes an empty key path. */
static void
manifest_path_init(
	struct wb_idb_manifest_path *path)
{
	/* No path, and an array of strings. */
	path->kind = WB_IDB_PATH_NONE;
	wb_vector_init(&path->strings, sizeof(struct wb_units));
}

/* Makes an empty tree. */
static void
manifest_tree_init(
	struct wb_idb_manifest_tree *tree)
{
	/* No leaves. */
	wb_vector_init(&tree->leaves, sizeof(struct wb_idb_manifest_leaf));
}

/* Frees what a store holds. */
static void
manifest_store_release(
	struct wb_idb_manifest_store *store)
{
	size_t index;

	/* Frees each index, then the store's own parts. */
	for (index = 0;
	     index < store->indexes.count;
	     index++)
		manifest_index_release(wb_vector_at(&store->indexes, index));
	wb_vector_release(&store->indexes);
	wb_vector_release(&store->values);
	wb_units_release(&store->name);
	manifest_path_release(&store->path);
	manifest_tree_release(&store->data);
	manifest_tree_release(&store->back);
}

/* Frees what an index holds. */
static void
manifest_index_release(
	struct wb_idb_manifest_index *index)
{
	/* The name, the path and the leaves. */
	wb_units_release(&index->name);
	manifest_path_release(&index->path);
	manifest_tree_release(&index->tree);
}

/* Frees the strings of a key path. */
static void
manifest_path_release(
	struct wb_idb_manifest_path *path)
{
	size_t index;

	/* Frees each string, then the array. */
	for (index = 0;
	     index < path->strings.count;
	     index++)
		wb_units_release(wb_vector_at(&path->strings, index));
	wb_vector_release(&path->strings);
}

/* Frees the leaves of a tree. */
static void
manifest_tree_release(
	struct wb_idb_manifest_tree *tree)
{
	struct wb_idb_manifest_leaf *leaf;
	size_t index;

	/* Frees each separating key, then the array. */
	for (index = 0;
	     index < tree->leaves.count;
	     index++) {
		leaf = wb_vector_at(&tree->leaves, index);
		wb_buffer_release(&leaf->from);
	}
	wb_vector_release(&tree->leaves);
}

/* Checks a manifest against the rules of the record. */
static int
manifest_check(
	const struct wb_idb_manifest *manifest)
{
	struct manifest_numbers numbers;
	int error;

	/* A storage key has some bytes; the numbers that are never 0. */
	if (manifest->site.length == 0)
		return EINVAL;
	if (manifest->number == 0 || manifest->version == 0 || manifest->log_start == 0)
		return EINVAL;
	if (manifest->next_leaf == 0 || manifest->next_value == 0)
		return EINVAL;
	if (manifest->next_store == 0 || manifest->next_index == 0)
		return EINVAL;

	/* Checks the stores, gathering the numbers no two may share. */
	wb_vector_init(&numbers.leaves, sizeof(uint64_t));
	wb_vector_init(&numbers.values, sizeof(uint64_t));
	wb_vector_init(&numbers.indexes, sizeof(uint64_t));
	error = manifest_stores_check(manifest, &numbers);
	if (error == 0)
		error = manifest_numbers_unique(&numbers.leaves);
	if (error == 0)
		error = manifest_numbers_unique(&numbers.values);
	if (error == 0)
		error = manifest_numbers_unique(&numbers.indexes);
	if (error == 0)
		error = manifest_store_names_check(manifest);
	wb_vector_release(&numbers.leaves);
	wb_vector_release(&numbers.values);
	wb_vector_release(&numbers.indexes);
	if (error != 0)
		return error;

	/* Succeeded: the manifest follows the rules. */
	return 0;
}

/* Checks the stores in order: ascending ids, then each one. */
static int
manifest_stores_check(
	const struct wb_idb_manifest *manifest,
	struct manifest_numbers *numbers)
{
	const struct wb_idb_manifest_store *store;
	uint32_t last;
	size_t index;
	int error;

	/* Ids ascend from 1 and stay below the next one. */
	last = 0;
	for (index = 0;
	     index < manifest->stores.count;
	     index++) {
		store = wb_vector_at(&manifest->stores, index);
		if (store->id <= last || store->id >= manifest->next_store)
			return EINVAL;
		last = store->id;
		error = manifest_store_check(manifest, store, numbers);
		if (error != 0)
			return error;
	}

	/* Succeeded: the stores follow the rules. */
	return 0;
}

/* Checks one store: its generator, path, values, trees and indexes. */
static int
manifest_store_check(
	const struct wb_idb_manifest *manifest,
	const struct wb_idb_manifest_store *store,
	struct manifest_numbers *numbers)
{
	const struct wb_idb_manifest_value *value;
	const struct wb_idb_manifest_index *entry;
	uint64_t last_value;
	uint32_t last_index;
	size_t index;
	int error;

	/* A store that makes its keys holds one in the range; another holds 1. */
	if (store->auto_increment) {
		if (store->next_key == 0 || store->next_key > MANIFEST_NEXT_KEY_MAX)
			return EINVAL;
	} else {
		if (store->next_key != 1)
			return EINVAL;
	}

	/* The key path. */
	error = manifest_path_check(&store->path);
	if (error != 0)
		return error;

	/* The values ascend by number below the next one and are not empty. */
	last_value = 0;
	for (index = 0;
	     index < store->values.count;
	     index++) {
		value = wb_vector_at(&store->values, index);
		if (value->number <= last_value || value->number >= manifest->next_value)
			return EINVAL;
		if (value->length == 0)
			return EINVAL;
		last_value = value->number;
		error = wb_vector_push(&numbers->values, &value->number);
		if (error != 0)
			return error;
	}

	/* The two trees of the records. */
	error = manifest_tree_check(manifest, &store->data, numbers);
	if (error != 0)
		return error;
	error = manifest_tree_check(manifest, &store->back, numbers);
	if (error != 0)
		return error;

	/* The indexes ascend by id. */
	last_index = 0;
	for (index = 0;
	     index < store->indexes.count;
	     index++) {
		entry = wb_vector_at(&store->indexes, index);
		if (entry->id <= last_index)
			return EINVAL;
		last_index = entry->id;
		error = manifest_index_check(manifest, entry, numbers);
		if (error != 0)
			return error;
	}

	/* No two indexes of the store share a name. */
	error = manifest_index_names_check(store);
	if (error != 0)
		return error;

	/* Succeeded: the store follows the rules. */
	return 0;
}

/* Checks one index: its id, path and tree. */
static int
manifest_index_check(
	const struct wb_idb_manifest *manifest,
	const struct wb_idb_manifest_index *index,
	struct manifest_numbers *numbers)
{
	uint64_t id;
	int error;

	/* The id is below the next one, and no other index of the database has it. */
	if (index->id >= manifest->next_index)
		return EINVAL;
	id = index->id;
	error = wb_vector_push(&numbers->indexes, &id);
	if (error != 0)
		return error;

	/* An index always has a path, and a list of paths cannot make several keys of one. */
	error = manifest_path_check(&index->path);
	if (error != 0)
		return error;
	if (index->path.kind == WB_IDB_PATH_NONE)
		return EINVAL;
	if (index->multi_entry && index->path.kind == WB_IDB_PATH_SEQUENCE)
		return EINVAL;

	/* Its tree. */
	error = manifest_tree_check(manifest, &index->tree, numbers);
	if (error != 0)
		return error;

	/* Succeeded: the index follows the rules. */
	return 0;
}

/* Checks that a key path holds the strings its kind says. */
static int
manifest_path_check(
	const struct wb_idb_manifest_path *path)
{
	/* Each kind has its number of strings. */
	switch (path->kind) {
	case WB_IDB_PATH_NONE:
		if (path->strings.count != 0)
			return EINVAL;
		break;
	case WB_IDB_PATH_ONE:
		if (path->strings.count != 1)
			return EINVAL;
		break;
	case WB_IDB_PATH_SEQUENCE:
		if (path->strings.count == 0)
			return EINVAL;
		break;
	default:
		return EINVAL;
	}

	/* Succeeded: the path is well formed. */
	return 0;
}

/* Checks the leaves of a tree: numbers, lengths, items and separating keys. */
static int
manifest_tree_check(
	const struct wb_idb_manifest *manifest,
	const struct wb_idb_manifest_tree *tree,
	struct manifest_numbers *numbers)
{
	const struct wb_idb_manifest_leaf *leaf;
	const struct wb_idb_manifest_leaf *previous;
	size_t index;
	int order;
	int error;

	/* Walks the leaves in order. */
	previous = NULL;
	for (index = 0;
	     index < tree->leaves.count;
	     index++) {
		leaf = wb_vector_at(&tree->leaves, index);
		if (leaf->number == 0 || leaf->number >= manifest->next_leaf)
			return EINVAL;
		if (leaf->length < MANIFEST_LEAF_LENGTH_MIN || leaf->length > WB_STORAGE_RECORD_MAX)
			return EINVAL;
		if (leaf->items == 0)
			return EINVAL;

		/* The first has no key before it; each later one ascends from the one before. */
		if (previous == NULL) {
			if (leaf->from.length != 0)
				return EINVAL;
		} else {
			if (leaf->from.length == 0 || leaf->from.length > MANIFEST_FROM_MAX)
				return EINVAL;
			order = wb_idb_key_compare(leaf->from.data, leaf->from.length, previous->from.data, previous->from.length);
			if (order <= 0)
				return EINVAL;
		}
		previous = leaf;

		/* Keeps the number to be compared with all others. */
		error = wb_vector_push(&numbers->leaves, &leaf->number);
		if (error != 0)
			return error;
	}

	/* Succeeded: the leaves follow the rules. */
	return 0;
}

/* Refuses two equal names among those pointed at, which it sorts. */
static int
manifest_names_check(
	const struct wb_units **names,
	size_t count)
{
	size_t index;
	int order;

	/* A list of one name has no pair. */
	if (count < 2)
		return 0;

	/* Sorts them, so that equal names are next to each other. */
	qsort(names, count, sizeof(*names), manifest_name_compare);

	/* Refuses two equal neighbours. */
	for (index = 1;
	     index < count;
	     index++) {
		order = manifest_name_compare(&names[index - 1U], &names[index]);
		if (order == 0)
			return EINVAL;
	}

	/* Succeeded: every name is its own. */
	return 0;
}

/* Checks that no two stores share a name. */
static int
manifest_store_names_check(
	const struct wb_idb_manifest *manifest)
{
	const struct wb_idb_manifest_store *store;
	const struct wb_units **names;
	size_t index;
	int error;

	/* Nothing to compare with fewer than two. */
	if (manifest->stores.count < 2)
		return 0;

	/* Gathers where the names lie. */
	names = malloc(manifest->stores.count * sizeof(*names));
	if (names == NULL)
		return ENOMEM;
	for (index = 0;
	     index < manifest->stores.count;
	     index++) {
		store = wb_vector_at(&manifest->stores, index);
		names[index] = &store->name;
	}

	/* Compares them. */
	error = manifest_names_check(names, manifest->stores.count);
	free(names);
	if (error != 0)
		return error;

	/* Succeeded: every store has its own name. */
	return 0;
}

/* Checks that no two indexes of a store share a name. */
static int
manifest_index_names_check(
	const struct wb_idb_manifest_store *store)
{
	const struct wb_idb_manifest_index *entry;
	const struct wb_units **names;
	size_t index;
	int error;

	/* Nothing to compare with fewer than two. */
	if (store->indexes.count < 2)
		return 0;

	/* Gathers where the names lie. */
	names = malloc(store->indexes.count * sizeof(*names));
	if (names == NULL)
		return ENOMEM;
	for (index = 0;
	     index < store->indexes.count;
	     index++) {
		entry = wb_vector_at(&store->indexes, index);
		names[index] = &entry->name;
	}

	/* Compares them. */
	error = manifest_names_check(names, store->indexes.count);
	free(names);
	if (error != 0)
		return error;

	/* Succeeded: every index has its own name. */
	return 0;
}

/* Orders two names by their lengths, then their units; only equality matters to the caller. */
static int
manifest_name_compare(
	const void *left,
	const void *right)
{
	const struct wb_units *first;
	const struct wb_units *second;
	int compared;

	first = *(const struct wb_units *const *)left;
	second = *(const struct wb_units *const *)right;

	/* A shorter name comes first. */
	if (first->length < second->length)
		return -1;
	if (first->length > second->length)
		return 1;
	if (first->length == 0)
		return 0;

	/* The same length: the bytes of the units decide. */
	compared = memcmp(first->data, second->data, first->length * sizeof(*first->data));

	/* Succeeded: the order of the two. */
	return compared;
}

/* Refuses a number that comes twice, sorting the numbers to find it. */
static int
manifest_numbers_unique(
	struct wb_vector *numbers)
{
	const uint64_t *values;
	size_t index;

	/* A list of one number has no pair. */
	if (numbers->count < 2)
		return 0;

	/* Sorts them, so that equal numbers are next to each other. */
	qsort(numbers->items, numbers->count, sizeof(uint64_t), manifest_number_compare);

	/* Refuses two equal neighbours. */
	values = numbers->items;
	for (index = 1;
	     index < numbers->count;
	     index++) {
		if (values[index] == values[index - 1U])
			return EINVAL;
	}

	/* Succeeded: every number is its own. */
	return 0;
}

/* Orders two numbers. */
static int
manifest_number_compare(
	const void *left,
	const void *right)
{
	uint64_t first;
	uint64_t second;

	first = *(const uint64_t *)left;
	second = *(const uint64_t *)right;

	/* The smaller comes first. */
	if (first < second)
		return -1;
	if (first > second)
		return 1;

	/* Succeeded: they are equal. */
	return 0;
}

/* Writes the record of a checked manifest. */
static int
manifest_encode(
	const struct wb_idb_manifest *manifest,
	struct wb_buffer *out)
{
	unsigned char head[MANIFEST_HEAD];
	size_t start;
	size_t index;
	int error;

	/* Refuses a list whose count the head cannot hold. */
	if (manifest->stores.count > UINT32_MAX)
		return EFBIG;

	/* Starts the record and its fixed head. */
	error = wb_idb_record_begin(out, WB_IDB_RECORD_MANIFEST, &start);
	if (error != 0)
		return error;
	memset(head, 0, sizeof(head));
	wb_idb_put_u64(head, manifest->k);
	wb_idb_put_u64(head + 8, manifest->made);
	wb_idb_put_u64(head + 16, manifest->number);
	wb_idb_put_u64(head + 24, manifest->generation);
	wb_idb_put_u64(head + 32, manifest->version);
	wb_idb_put_u64(head + 40, manifest->log_start);
	wb_idb_put_u64(head + 48, manifest->log_before);
	wb_idb_put_u64(head + 56, manifest->next_leaf);
	wb_idb_put_u64(head + 64, manifest->next_value);
	wb_idb_put_u32(head + 72, manifest->next_store);
	wb_idb_put_u32(head + 76, manifest->next_index);
	wb_idb_put_u32(head + 80, (uint32_t)manifest->stores.count);
	error = wb_buffer_append(out, head, sizeof(head));
	if (error != 0)
		return error;

	/* Writes the storage key and the name. */
	error = wb_idb_run_append(out, manifest->site.data, manifest->site.length);
	if (error != 0)
		return error;
	error = wb_idb_text_append(out, &manifest->name);
	if (error != 0)
		return error;

	/* Writes each store, giving up early once the record is too large. */
	for (index = 0;
	     index < manifest->stores.count;
	     index++) {
		error = manifest_store_encode(wb_vector_at(&manifest->stores, index), out);
		if (error != 0)
			return error;
		if (out->length - start > WB_IDB_MANIFEST_FULL)
			return EFBIG;
	}

	/* Closes the record. */
	error = wb_idb_record_end(out, start);
	if (error != 0)
		return error;

	/* Succeeded: the record is whole. */
	return 0;
}

/* Writes one store. */
static int
manifest_store_encode(
	const struct wb_idb_manifest_store *store,
	struct wb_buffer *out)
{
	unsigned mark;
	size_t index;
	int error;

	/* The id, the mark, the generator, the name and the path. */
	error = wb_idb_varint_append(out, store->id);
	if (error != 0)
		return error;
	mark = 0;
	if (store->auto_increment)
		mark |= MANIFEST_AUTO;
	error = wb_buffer_append_byte(out, (unsigned char)mark);
	if (error != 0)
		return error;
	error = wb_idb_varint_append(out, store->next_key);
	if (error != 0)
		return error;
	error = wb_idb_text_append(out, &store->name);
	if (error != 0)
		return error;
	error = manifest_path_encode(&store->path, out);
	if (error != 0)
		return error;

	/* The values alive, the number of indexes and the two trees. */
	error = manifest_values_encode(store, out);
	if (error != 0)
		return error;
	error = wb_idb_varint_append(out, store->indexes.count);
	if (error != 0)
		return error;
	error = manifest_tree_encode(&store->data, out);
	if (error != 0)
		return error;
	error = manifest_tree_encode(&store->back, out);
	if (error != 0)
		return error;

	/* Each index. */
	for (index = 0;
	     index < store->indexes.count;
	     index++) {
		error = manifest_index_encode(wb_vector_at(&store->indexes, index), out);
		if (error != 0)
			return error;
	}

	/* Succeeded: the store is written. */
	return 0;
}

/* Writes the values alive, each number as its difference from the one before. */
static int
manifest_values_encode(
	const struct wb_idb_manifest_store *store,
	struct wb_buffer *out)
{
	const struct wb_idb_manifest_value *value;
	uint64_t previous;
	size_t index;
	int error;

	/* How many, then each. */
	error = wb_idb_varint_append(out, store->values.count);
	if (error != 0)
		return error;
	previous = 0;
	for (index = 0;
	     index < store->values.count;
	     index++) {
		value = wb_vector_at(&store->values, index);
		error = wb_idb_varint_append(out, value->number - previous);
		if (error != 0)
			return error;
		error = wb_idb_varint_append(out, value->length);
		if (error != 0)
			return error;
		previous = value->number;
	}

	/* Succeeded: the values are written. */
	return 0;
}

/* Writes one index. */
static int
manifest_index_encode(
	const struct wb_idb_manifest_index *index,
	struct wb_buffer *out)
{
	unsigned mark;
	int error;

	/* The id and the mark. */
	error = wb_idb_varint_append(out, index->id);
	if (error != 0)
		return error;
	mark = 0;
	if (index->unique)
		mark |= MANIFEST_UNIQUE;
	if (index->multi_entry)
		mark |= MANIFEST_MULTI;
	error = wb_buffer_append_byte(out, (unsigned char)mark);
	if (error != 0)
		return error;

	/* The name, the path and the tree. */
	error = wb_idb_text_append(out, &index->name);
	if (error != 0)
		return error;
	error = manifest_path_encode(&index->path, out);
	if (error != 0)
		return error;
	error = manifest_tree_encode(&index->tree, out);
	if (error != 0)
		return error;

	/* Succeeded: the index is written. */
	return 0;
}

/* Writes a key path. */
static int
manifest_path_encode(
	const struct wb_idb_manifest_path *path,
	struct wb_buffer *out)
{
	size_t index;
	int error;

	/* The kind; a list says how many strings follow. */
	error = wb_buffer_append_byte(out, (unsigned char)path->kind);
	if (error != 0)
		return error;
	if (path->kind == WB_IDB_PATH_SEQUENCE) {
		error = wb_idb_varint_append(out, path->strings.count);
		if (error != 0)
			return error;
	}

	/* The strings. */
	for (index = 0;
	     index < path->strings.count;
	     index++) {
		error = wb_idb_text_append(out, wb_vector_at(&path->strings, index));
		if (error != 0)
			return error;
	}

	/* Succeeded: the path is written. */
	return 0;
}

/* Writes the leaves of a tree. */
static int
manifest_tree_encode(
	const struct wb_idb_manifest_tree *tree,
	struct wb_buffer *out)
{
	const struct wb_idb_manifest_leaf *leaf;
	unsigned char checksum[8];
	size_t index;
	int error;

	/* How many, then each. */
	error = wb_idb_varint_append(out, tree->leaves.count);
	if (error != 0)
		return error;
	for (index = 0;
	     index < tree->leaves.count;
	     index++) {
		leaf = wb_vector_at(&tree->leaves, index);
		error = wb_idb_varint_append(out, leaf->number);
		if (error != 0)
			return error;
		error = wb_idb_varint_append(out, leaf->length);
		if (error != 0)
			return error;
		wb_idb_put_u64(checksum, leaf->checksum);
		error = wb_buffer_append(out, checksum, sizeof(checksum));
		if (error != 0)
			return error;
		error = wb_idb_varint_append(out, leaf->items);
		if (error != 0)
			return error;
		error = wb_idb_run_append(out, leaf->from.data, leaf->from.length);
		if (error != 0)
			return error;
	}

	/* Succeeded: the tree is written. */
	return 0;
}

/* Reads a manifest body into an empty manifest; the rules are checked afterwards. */
static int
manifest_parse(
	const unsigned char *body,
	size_t length,
	struct wb_idb_manifest *manifest)
{
	struct wb_idb_manifest_store empty;
	const unsigned char *site;
	size_t site_length;
	size_t at;
	uint32_t stores;
	uint32_t zero;
	uint32_t index;
	int error;

	/* The fixed head, whose zero must be zero. */
	if (length < MANIFEST_HEAD)
		return EINVAL;
	manifest->k = wb_idb_get_u64(body);
	manifest->made = wb_idb_get_u64(body + 8);
	manifest->number = wb_idb_get_u64(body + 16);
	manifest->generation = wb_idb_get_u64(body + 24);
	manifest->version = wb_idb_get_u64(body + 32);
	manifest->log_start = wb_idb_get_u64(body + 40);
	manifest->log_before = wb_idb_get_u64(body + 48);
	manifest->next_leaf = wb_idb_get_u64(body + 56);
	manifest->next_value = wb_idb_get_u64(body + 64);
	manifest->next_store = wb_idb_get_u32(body + 72);
	manifest->next_index = wb_idb_get_u32(body + 76);
	stores = wb_idb_get_u32(body + 80);
	zero = wb_idb_get_u32(body + 84);
	if (zero != 0)
		return EINVAL;

	/* The next value bounds the differences of the values, so it is checked here. */
	if (manifest->next_value == 0)
		return EINVAL;

	/* The storage key and the name. */
	at = MANIFEST_HEAD;
	error = wb_idb_run_read(body, length, &at, &site, &site_length);
	if (error != 0)
		return error;
	error = wb_buffer_append(&manifest->site, site, site_length);
	if (error != 0)
		return error;
	error = wb_idb_text_read(body, length, &at, &manifest->name);
	if (error != 0)
		return error;

	/* The stores, each read into one the manifest already holds, which release frees. */
	if (stores > (length - at) / MANIFEST_STORE_MIN)
		return EINVAL;
	for (index = 0;
	     index < stores;
	     index++) {
		manifest_store_init(&empty);
		error = wb_vector_push(&manifest->stores, &empty);
		if (error != 0)
			return error;
		error = manifest_store_parse(body, length, &at, manifest, wb_vector_at(&manifest->stores, manifest->stores.count - 1U));
		if (error != 0)
			return error;
	}

	/* Nothing lies after the last store. */
	if (at != length)
		return EINVAL;

	/* Succeeded: the body is read. */
	return 0;
}

/* Reads one store. */
static int
manifest_store_parse(
	const unsigned char *body,
	size_t length,
	size_t *at,
	struct wb_idb_manifest *manifest,
	struct wb_idb_manifest_store *store)
{
	struct wb_idb_manifest_index empty;
	uint64_t indexes;
	uint64_t index;
	unsigned mark;
	int error;

	/* The id, the mark, the generator, the name and the path. */
	error = manifest_number32_read(body, length, at, &store->id);
	if (error != 0)
		return error;
	error = manifest_byte_read(body, length, at, &mark);
	if (error != 0)
		return error;
	if ((mark & ~MANIFEST_AUTO) != 0)
		return EINVAL;
	if ((mark & MANIFEST_AUTO) != 0)
		store->auto_increment = 1;
	error = wb_idb_varint_read(body, length, at, &store->next_key);
	if (error != 0)
		return error;
	error = wb_idb_text_read(body, length, at, &store->name);
	if (error != 0)
		return error;
	error = manifest_path_parse(body, length, at, &store->path);
	if (error != 0)
		return error;

	/* The values alive. */
	error = manifest_values_parse(body, length, at, manifest->next_value, store);
	if (error != 0)
		return error;

	/* The number of indexes, then the two trees of the records. */
	error = wb_idb_varint_read(body, length, at, &indexes);
	if (error != 0)
		return error;
	if (indexes > (uint64_t)((length - *at) / MANIFEST_INDEX_MIN))
		return EINVAL;
	error = manifest_tree_parse(body, length, at, &store->data);
	if (error != 0)
		return error;
	error = manifest_tree_parse(body, length, at, &store->back);
	if (error != 0)
		return error;

	/* Each index, read into one the store already holds. */
	for (index = 0;
	     index < indexes;
	     index++) {
		manifest_index_init(&empty);
		error = wb_vector_push(&store->indexes, &empty);
		if (error != 0)
			return error;
		error = manifest_index_parse(body, length, at, wb_vector_at(&store->indexes, store->indexes.count - 1U));
		if (error != 0)
			return error;
	}

	/* Succeeded: the store is read. */
	return 0;
}

/* Reads the values alive of a store. */
static int
manifest_values_parse(
	const unsigned char *body,
	size_t length,
	size_t *at,
	uint64_t next_value,
	struct wb_idb_manifest_store *store)
{
	struct wb_idb_manifest_value value;
	uint64_t count;
	uint64_t index;
	uint64_t previous;
	uint64_t difference;
	int error;

	/* How many, which must fit in the bytes that remain. */
	error = wb_idb_varint_read(body, length, at, &count);
	if (error != 0)
		return error;
	if (count > (uint64_t)((length - *at) / MANIFEST_VALUE_MIN))
		return EINVAL;

	/* Each difference and length. */
	previous = 0;
	for (index = 0;
	     index < count;
	     index++) {
		error = wb_idb_varint_read(body, length, at, &difference);
		if (error != 0)
			return error;

		/*
		 * The difference is compared with what lies below the next number
		 * before it is added, which could otherwise wrap around.
		 */
		if (difference == 0 || difference > next_value - 1U - previous)
			return EINVAL;
		value.number = previous + difference;
		error = wb_idb_varint_read(body, length, at, &value.length);
		if (error != 0)
			return error;
		error = wb_vector_push(&store->values, &value);
		if (error != 0)
			return error;
		previous = value.number;
	}

	/* Succeeded: the values are read. */
	return 0;
}

/* Reads one index. */
static int
manifest_index_parse(
	const unsigned char *body,
	size_t length,
	size_t *at,
	struct wb_idb_manifest_index *index)
{
	unsigned mark;
	int error;

	/* The id and the mark. */
	error = manifest_number32_read(body, length, at, &index->id);
	if (error != 0)
		return error;
	error = manifest_byte_read(body, length, at, &mark);
	if (error != 0)
		return error;
	if ((mark & ~(MANIFEST_UNIQUE | MANIFEST_MULTI)) != 0)
		return EINVAL;
	if ((mark & MANIFEST_UNIQUE) != 0)
		index->unique = 1;
	if ((mark & MANIFEST_MULTI) != 0)
		index->multi_entry = 1;

	/* The name, the path and the tree. */
	error = wb_idb_text_read(body, length, at, &index->name);
	if (error != 0)
		return error;
	error = manifest_path_parse(body, length, at, &index->path);
	if (error != 0)
		return error;
	error = manifest_tree_parse(body, length, at, &index->tree);
	if (error != 0)
		return error;

	/* Succeeded: the index is read. */
	return 0;
}

/* Reads a key path. */
static int
manifest_path_parse(
	const unsigned char *body,
	size_t length,
	size_t *at,
	struct wb_idb_manifest_path *path)
{
	struct wb_units empty;
	uint64_t count;
	uint64_t index;
	unsigned kind;
	int error;

	/* The kind says how many strings follow. */
	error = manifest_byte_read(body, length, at, &kind);
	if (error != 0)
		return error;
	if (kind > WB_IDB_PATH_SEQUENCE)
		return EINVAL;
	path->kind = (int)kind;
	count = 0;
	if (kind == WB_IDB_PATH_ONE)
		count = 1;
	if (kind == WB_IDB_PATH_SEQUENCE) {
		error = wb_idb_varint_read(body, length, at, &count);
		if (error != 0)
			return error;
		if (count > (uint64_t)(length - *at))
			return EINVAL;
	}

	/* Each string, read into one the path already holds. */
	for (index = 0;
	     index < count;
	     index++) {
		wb_units_init(&empty);
		error = wb_vector_push(&path->strings, &empty);
		if (error != 0)
			return error;
		error = wb_idb_text_read(body, length, at, wb_vector_at(&path->strings, path->strings.count - 1U));
		if (error != 0)
			return error;
	}

	/* Succeeded: the path is read. */
	return 0;
}

/* Reads the leaves of a tree. */
static int
manifest_tree_parse(
	const unsigned char *body,
	size_t length,
	size_t *at,
	struct wb_idb_manifest_tree *tree)
{
	struct wb_idb_manifest_leaf empty;
	struct wb_idb_manifest_leaf *leaf;
	const unsigned char *from;
	size_t from_length;
	uint64_t count;
	uint64_t index;
	int error;

	/* How many, which must fit in the bytes that remain. */
	error = wb_idb_varint_read(body, length, at, &count);
	if (error != 0)
		return error;
	if (count > (uint64_t)((length - *at) / MANIFEST_LEAF_MIN))
		return EINVAL;

	/* Each leaf, read into one the tree already holds. */
	for (index = 0;
	     index < count;
	     index++) {
		memset(&empty, 0, sizeof(empty));
		wb_buffer_init(&empty.from);
		error = wb_vector_push(&tree->leaves, &empty);
		if (error != 0)
			return error;
		leaf = wb_vector_at(&tree->leaves, tree->leaves.count - 1U);

		/* Its number, its record's length and checksum, its items. */
		error = wb_idb_varint_read(body, length, at, &leaf->number);
		if (error != 0)
			return error;
		error = wb_idb_varint_read(body, length, at, &leaf->length);
		if (error != 0)
			return error;
		if (length - *at < 8U)
			return EINVAL;
		leaf->checksum = wb_idb_get_u64(body + *at);
		*at += 8U;
		error = wb_idb_varint_read(body, length, at, &leaf->items);
		if (error != 0)
			return error;

		/* The key that separates it from the one before. */
		error = wb_idb_run_read(body, length, at, &from, &from_length);
		if (error != 0)
			return error;
		error = wb_buffer_append(&leaf->from, from, from_length);
		if (error != 0)
			return error;
	}

	/* Succeeded: the tree is read. */
	return 0;
}

/* Reads a number that must fit in 32 bits, such as an id. */
static int
manifest_number32_read(
	const unsigned char *body,
	size_t length,
	size_t *at,
	uint32_t *value)
{
	uint64_t read;
	int error;

	/* Reads the varint and refuses what 32 bits cannot hold rather than cut it. */
	error = wb_idb_varint_read(body, length, at, &read);
	if (error != 0)
		return error;
	if (read > UINT32_MAX)
		return EINVAL;

	/* Succeeded: the number. */
	*value = (uint32_t)read;
	return 0;
}

/* Reads one byte. */
static int
manifest_byte_read(
	const unsigned char *body,
	size_t length,
	size_t *at,
	unsigned *value)
{
	/* A byte past the end is damage. */
	if (*at >= length)
		return EINVAL;

	/* Succeeded: the byte, and the place after it. */
	*value = body[*at];
	(*at)++;
	return 0;
}

/* Copies every part of a manifest into an empty one. */
static int
manifest_copy_into(
	const struct wb_idb_manifest *from,
	struct wb_idb_manifest *to,
	int with_leaves)
{
	struct wb_idb_manifest_store empty;
	size_t index;
	int error;

	/* The plain fields. */
	to->k = from->k;
	to->made = from->made;
	to->number = from->number;
	to->generation = from->generation;
	to->version = from->version;
	to->log_start = from->log_start;
	to->log_before = from->log_before;
	to->next_leaf = from->next_leaf;
	to->next_value = from->next_value;
	to->next_store = from->next_store;
	to->next_index = from->next_index;

	/* The storage key and the name. */
	error = wb_buffer_append(&to->site, from->site.data, from->site.length);
	if (error != 0)
		return error;
	error = wb_units_append(&to->name, from->name.data, from->name.length);
	if (error != 0)
		return error;

	/* Each store, copied into one the manifest already holds. */
	for (index = 0;
	     index < from->stores.count;
	     index++) {
		manifest_store_init(&empty);
		error = wb_vector_push(&to->stores, &empty);
		if (error != 0)
			return error;
		error = manifest_store_copy(wb_vector_at(&from->stores, index), wb_vector_at(&to->stores, index), with_leaves);
		if (error != 0)
			return error;
	}

	/* Succeeded: the manifest is copied. */
	return 0;
}

/* Copies a store into an empty one. */
static int
manifest_store_copy(
	const struct wb_idb_manifest_store *from,
	struct wb_idb_manifest_store *to,
	int with_leaves)
{
	struct wb_idb_manifest_index empty;
	size_t index;
	int error;

	/* The plain fields, the name, the path and the values. */
	to->id = from->id;
	to->auto_increment = from->auto_increment;
	to->next_key = from->next_key;
	error = wb_units_append(&to->name, from->name.data, from->name.length);
	if (error != 0)
		return error;
	error = manifest_path_copy(&from->path, &to->path);
	if (error != 0)
		return error;
	for (index = 0;
	     index < from->values.count;
	     index++) {
		error = wb_vector_push(&to->values, wb_vector_at(&from->values, index));
		if (error != 0)
			return error;
	}

	/* The indexes. */
	for (index = 0;
	     index < from->indexes.count;
	     index++) {
		manifest_index_init(&empty);
		error = wb_vector_push(&to->indexes, &empty);
		if (error != 0)
			return error;
		error = manifest_index_copy(wb_vector_at(&from->indexes, index), wb_vector_at(&to->indexes, index), with_leaves);
		if (error != 0)
			return error;
	}

	/* The trees of the records, unless the copy is to be without leaves. */
	if (!with_leaves)
		return 0;
	error = manifest_tree_copy(&from->data, &to->data);
	if (error != 0)
		return error;
	error = manifest_tree_copy(&from->back, &to->back);
	if (error != 0)
		return error;

	/* Succeeded: the store is copied. */
	return 0;
}

/* Copies an index into an empty one. */
static int
manifest_index_copy(
	const struct wb_idb_manifest_index *from,
	struct wb_idb_manifest_index *to,
	int with_leaves)
{
	int error;

	/* The plain fields, the name and the path. */
	to->id = from->id;
	to->unique = from->unique;
	to->multi_entry = from->multi_entry;
	error = wb_units_append(&to->name, from->name.data, from->name.length);
	if (error != 0)
		return error;
	error = manifest_path_copy(&from->path, &to->path);
	if (error != 0)
		return error;

	/* The leaves, unless the copy is to be without them. */
	if (!with_leaves)
		return 0;
	error = manifest_tree_copy(&from->tree, &to->tree);
	if (error != 0)
		return error;

	/* Succeeded: the index is copied. */
	return 0;
}

/* Copies a key path into an empty one. */
static int
manifest_path_copy(
	const struct wb_idb_manifest_path *from,
	struct wb_idb_manifest_path *to)
{
	const struct wb_units *string;
	struct wb_units empty;
	size_t index;
	int error;

	/* The kind, then each string. */
	to->kind = from->kind;
	for (index = 0;
	     index < from->strings.count;
	     index++) {
		string = wb_vector_at(&from->strings, index);
		wb_units_init(&empty);
		error = wb_vector_push(&to->strings, &empty);
		if (error != 0)
			return error;
		error = wb_units_append(wb_vector_at(&to->strings, index), string->data, string->length);
		if (error != 0)
			return error;
	}

	/* Succeeded: the path is copied. */
	return 0;
}

/* Copies the leaves of a tree into an empty one. */
static int
manifest_tree_copy(
	const struct wb_idb_manifest_tree *from,
	struct wb_idb_manifest_tree *to)
{
	const struct wb_idb_manifest_leaf *leaf;
	struct wb_idb_manifest_leaf copy;
	struct wb_idb_manifest_leaf *held;
	size_t index;
	int error;

	/* Each leaf, its separating key copied into one the tree already holds. */
	for (index = 0;
	     index < from->leaves.count;
	     index++) {
		leaf = wb_vector_at(&from->leaves, index);
		memset(&copy, 0, sizeof(copy));
		copy.number = leaf->number;
		copy.length = leaf->length;
		copy.checksum = leaf->checksum;
		copy.items = leaf->items;
		wb_buffer_init(&copy.from);
		error = wb_vector_push(&to->leaves, &copy);
		if (error != 0)
			return error;
		held = wb_vector_at(&to->leaves, index);
		error = wb_buffer_append(&held->from, leaf->from.data, leaf->from.length);
		if (error != 0)
			return error;
	}

	/* Succeeded: the tree is copied. */
	return 0;
}
