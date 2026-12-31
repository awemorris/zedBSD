/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The changes of a database and the opening of it (storage/indexed-database.h).
 *
 * The open reads everything before it asks for any removal: M, then the log
 * records in the order of their numbers, then the names of the records on the
 * disk.  Only when all of it was read and the memory for the list of names was
 * taken are the removals asked for, so that an answer of STOPPED, LOST or
 * NO_MEMORY leaves the disk as it was.
 *
 * The database_replay group is the only part that knows that a commit lies in
 * log records, one record a name.
 */

#include "storage/indexed-database.h"
#include "storage/indexed-checkpoint.h"
#include "storage/indexed-disk.h"
#include "storage/indexed-log.h"
#include "storage/indexed-repair.h"
#include "storage/indexed-room.h"
#include "storage/indexed-upgrade.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* What applying one change to a set of changes came to. */
enum database_apply {
	DATABASE_APPLIED,
	DATABASE_ENDS,			/* a change of a store or index there is not */
	DATABASE_NO_MEMORY
};

/* One record to remove, at once or after a write. */
struct database_removal {
	char name[WB_IDB_NAME_MAX];
	int later;
};

/* What the open gathers to remove, after everything is read. */
struct database_sweep {
	struct wb_vector removals;	/* struct database_removal */
	struct wb_vector leaves;	/* uint64_t, the leaves the manifest lists, ascending */
	struct wb_vector values;	/* uint64_t, the values that stay, ascending */
};

static enum wb_idb_result database_store_init(struct wb_idb_store_changes *changes, const struct wb_idb_manifest_store *store, uint64_t seed);
static void database_store_release(struct wb_idb_store_changes *changes);
static void database_store_merge(struct wb_idb_store_changes *lower, struct wb_idb_store_changes *upper);
static void database_values_merge(struct wb_idb_values *lower, struct wb_idb_values *upper);
static struct wb_idb_layer *database_index_layer(struct wb_idb_store_changes *changes, uint32_t index);
static void database_number_key(uint64_t number, unsigned char *key);
static enum wb_idb_result database_read_manifest(struct wb_idb_database *database, const struct wb_buffer *site, const struct wb_units *title, int *present);
static int database_manifest_is(const struct wb_idb_database *database, const struct wb_buffer *site, const struct wb_units *title);
static enum wb_idb_result database_check_leaves(struct wb_idb_database *database);
static int database_name_listed(struct wb_idb_io *io, const char *name);
static void database_leaf_name(const struct wb_idb_database *database, uint64_t number, char *out);
static enum wb_idb_result database_replay(struct wb_idb_database *database);
static enum wb_idb_result database_replay_record(const struct wb_idb_log *log, struct wb_idb_changes *pending, enum database_apply *applied);
static enum database_apply database_apply_change(struct wb_idb_changes *pending, const struct wb_idb_log_change *change);
static enum database_apply database_apply_put(struct wb_idb_store_changes *store, const struct wb_idb_log_change *change, int put);
static enum database_apply database_apply_clear(struct wb_idb_store_changes *store);
static enum wb_idb_result database_counts(struct wb_idb_database *database);
static int database_tree_count(const struct wb_idb_layer *layer, const struct wb_idb_manifest_tree *leaves);
static enum wb_idb_result database_sweep_gather(struct wb_idb_database *database, struct database_sweep *sweep);
static enum wb_idb_result database_sweep_sets(struct wb_idb_database *database, struct database_sweep *sweep);
static enum wb_idb_result database_sweep_leaf_set(struct database_sweep *sweep, const struct wb_idb_manifest_tree *leaves);
static enum wb_idb_result database_sweep_logs(struct wb_idb_database *database, struct database_sweep *sweep);
static enum wb_idb_result database_sweep_records(struct wb_idb_database *database, struct database_sweep *sweep, char kind);
static enum wb_idb_result database_sweep_add(struct database_sweep *sweep, const char *name, int later);
static int database_listed_name(const struct wb_idb_entry *entry, const char *prefix, char *out);
static int database_compare_numbers(const void *left, const void *right);
static int database_has_number(const struct wb_vector *numbers, uint64_t number);
static void database_sweep_send(struct wb_idb_database *database, const struct database_sweep *sweep);
static void database_sweep_release(struct database_sweep *sweep);
static void database_tree_of_store(const struct wb_idb_manifest_store *store, uint32_t tree, uint32_t index, struct wb_idb_tree *out);
static uint64_t database_added_bytes(const struct wb_idb_changes *changes);

/*
 * Makes the empty changes of every store and index of a manifest.
 */
int
wb_idb_changes_init(
	struct wb_idb_changes *changes,
	const struct wb_idb_manifest *manifest,
	uint64_t seed)
{
	const struct wb_idb_manifest_store *store;
	struct wb_idb_store_changes *made;
	enum wb_idb_result result;
	size_t i;
	int error;

	/* Refuses missing arguments. */
	if (changes == NULL || manifest == NULL)
		return WB_IDB_FAILED;

	/* Takes the room of every store at once. */
	wb_vector_init(&changes->stores, sizeof(*made));
	error = wb_vector_reserve(&changes->stores, manifest->stores.count);
	if (error != 0)
		return WB_IDB_NO_MEMORY;

	/* Makes the changes of each store, in the order of the manifest. */
	for (i = 0; i < manifest->stores.count; i++) {
		store = wb_vector_at(&manifest->stores, i);
		made = (struct wb_idb_store_changes *)changes->stores.items + changes->stores.count;
		result = database_store_init(made, store, seed + i * 1000U);
		if (result != WB_IDB_OK) {
			wb_idb_changes_release(changes);
			return result;
		}
		changes->stores.count++;
	}

	/* Succeeded: an empty change for every tree. */
	return WB_IDB_OK;
}

/*
 * Frees what a set of changes holds.
 */
void
wb_idb_changes_release(
	struct wb_idb_changes *changes)
{
	struct wb_idb_store_changes *store;
	size_t i;

	/* A missing set holds nothing. */
	if (changes == NULL)
		return;

	/* Frees each store's tables, then the list. */
	for (i = 0; i < changes->stores.count; i++) {
		store = wb_vector_at(&changes->stores, i);
		database_store_release(store);
	}
	wb_vector_release(&changes->stores);
}

/*
 * Puts the changes of the upper set onto the lower one.
 */
void
wb_idb_changes_merge(
	struct wb_idb_changes *lower,
	struct wb_idb_changes *upper)
{
	struct wb_idb_store_changes *from;
	struct wb_idb_store_changes *to;
	size_t i;

	/* Merges the stores by their ids; sets of one manifest have the same ones. */
	for (i = 0; i < upper->stores.count; i++) {
		from = wb_vector_at(&upper->stores, i);
		to = wb_idb_changes_find(lower, from->id);
		if (to != NULL)
			database_store_merge(to, from);
	}
}

/*
 * Gives the bytes the tables of a set of changes take.
 */
size_t
wb_idb_changes_bytes(
	const struct wb_idb_changes *changes)
{
	const struct wb_idb_store_changes *store;
	const struct wb_idb_index_changes *index;
	size_t bytes;
	size_t i;
	size_t j;

	/* Adds up the tables of every store. */
	bytes = 0;

	/* Every store's trees and values. */
	for (i = 0; i < changes->stores.count; i++) {
		store = wb_vector_at(&changes->stores, i);
		bytes += store->data.table.bytes;
		bytes += store->back.table.bytes;
		bytes += store->values.table.bytes;

		/* And each of its indexes. */
		for (j = 0; j < store->indexes.count; j++) {
			index = wb_vector_at(&store->indexes, j);
			bytes += index->layer.table.bytes;
		}
	}

	/* Succeeded: the bytes of the changes. */
	return bytes;
}

/*
 * Gives the changes of a store.
 */
struct wb_idb_store_changes *
wb_idb_changes_find(
	struct wb_idb_changes *changes,
	uint32_t store)
{
	struct wb_idb_store_changes *found;
	size_t i;

	/* Looks through the stores for the id. */
	for (i = 0; i < changes->stores.count; i++) {
		found = wb_vector_at(&changes->stores, i);
		if (found->id == store)
			return found;
	}

	/* No store of that id. */
	return NULL;
}

/*
 * Adds the empty changes of a new store.
 */
int
wb_idb_changes_add_store(
	struct wb_idb_changes *changes,
	const struct wb_idb_manifest_store *store,
	uint64_t seed)
{
	struct wb_idb_store_changes *made;
	enum wb_idb_result result;
	int error;

	/* Takes the room first, so that nothing is moved after the tables are made. */
	error = wb_vector_reserve(&changes->stores, 1);
	if (error != 0)
		return WB_IDB_NO_MEMORY;

	/* Makes them in the room at the end. */
	made = (struct wb_idb_store_changes *)changes->stores.items + changes->stores.count;
	result = database_store_init(made, store, seed);
	if (result != WB_IDB_OK) {
		database_store_release(made);
		return result;
	}
	changes->stores.count++;

	/* Succeeded: the store has no change. */
	return WB_IDB_OK;
}

/*
 * Moves the changes of a store to another set, keeping its values alone.
 */
void
wb_idb_changes_take_store(
	struct wb_idb_changes *changes,
	uint32_t store,
	struct wb_idb_changes *into)
{
	struct wb_idb_store_changes *found;
	struct wb_idb_store_changes *moved;
	struct wb_idb_index_changes *index;
	size_t at;
	size_t i;

	/* Only a store it has. */
	found = wb_idb_changes_find(changes, store);
	if (found == NULL)
		return;

	/* What its trees hold is not read again. */
	wb_idb_table_release(&found->data.table);
	wb_idb_table_release(&found->back.table);
	for (i = 0; i < found->indexes.count; i++) {
		index = wb_vector_at(&found->indexes, i);
		wb_idb_table_release(&index->layer.table);
	}

	/* The rest moves as it is, into the room the caller took. */
	moved = (struct wb_idb_store_changes *)into->stores.items + into->stores.count;
	*moved = *found;
	into->stores.count++;

	/* Closes the gap it left. */
	at = (size_t)(found - (struct wb_idb_store_changes *)changes->stores.items);
	memmove(found, found + 1, (changes->stores.count - at - 1U) * sizeof(*found));
	changes->stores.count--;
}

/*
 * Adds the empty layer of a new index.
 */
int
wb_idb_changes_add_index(
	struct wb_idb_store_changes *changes,
	uint32_t index,
	uint64_t seed)
{
	struct wb_idb_index_changes made;
	int error;

	/* An empty layer under the index's id. */
	memset(&made, 0, sizeof(made));
	made.id = index;
	wb_idb_table_init(&made.layer.table, seed);
	error = wb_vector_push(&changes->indexes, &made);
	if (error != 0)
		return WB_IDB_NO_MEMORY;

	/* Succeeded: the index has no change. */
	return WB_IDB_OK;
}

/*
 * Takes out the layer of an index.
 */
void
wb_idb_changes_remove_index(
	struct wb_idb_store_changes *changes,
	uint32_t index)
{
	struct wb_idb_index_changes *found;
	size_t i;

	/* Looks for it. */
	for (i = 0; i < changes->indexes.count; i++) {
		found = wb_vector_at(&changes->indexes, i);
		if (found->id != index)
			continue;

		/* Frees its table and closes the gap. */
		wb_idb_table_release(&found->layer.table);
		memmove(found, found + 1, (changes->indexes.count - i - 1U) * sizeof(*found));
		changes->indexes.count--;
		return;
	}
}

/*
 * Gives the mark of a value.
 */
struct wb_idb_value_mark *
wb_idb_values_mark(
	struct wb_idb_values *values,
	uint64_t number)
{
	struct wb_idb_entry *entry;
	unsigned char key[8];
	int error;

	/* A value already marked keeps its mark. */
	database_number_key(number, key);
	entry = wb_idb_table_find(&values->table, key, sizeof(key));
	if (entry != NULL)
		return entry->extra;

	/* Makes a new mark in its place in the table. */
	error = wb_idb_entry_new(&values->table, key, sizeof(key), sizeof(struct wb_idb_value_mark), &entry);
	if (error != 0)
		return NULL;
	error = wb_idb_table_insert(&values->table, entry);
	(void)error;

	/* Succeeded: an empty mark. */
	return entry->extra;
}

/*
 * Gives the number of a value of an entry of a table of values.
 */
uint64_t
wb_idb_values_number(
	const struct wb_idb_entry *entry)
{
	uint64_t number;
	unsigned byte;

	/* The eight bytes of the key, the highest first. */
	number = 0;
	for (byte = 0; byte < 8U; byte++)
		number = number << 8U | entry->key[byte];

	/* Succeeded: the number. */
	return number;
}

/*
 * Opens a database: reads M, applies the log, then removes what nothing can
 * use.
 */
enum wb_idb_result
wb_idb_database_open(
	struct wb_idb_io *io,
	struct wb_idb_leaf_cache *cache,
	const struct wb_idb_name *name,
	const struct wb_buffer *site,
	const struct wb_units *title,
	struct wb_idb_database **database,
	int *present)
{
	struct wb_idb_database *made;
	struct wb_idb_name prefix;
	struct database_sweep sweep;
	enum wb_idb_result result;
	int ready;
	int found;

	/* Refuses missing arguments. */
	if (database != NULL)
		*database = NULL;
	if (present != NULL)
		*present = 0;
	if (io == NULL || cache == NULL || name == NULL || site == NULL || title == NULL)
		return WB_IDB_FAILED;
	if (database == NULL || present == NULL)
		return WB_IDB_FAILED;

	/* Without the names of the records nothing is known. */
	ready = wb_idb_io_ready(io);
	if (ready != WB_IDB_OK)
		return ready;

	/* Allocates the database with empty members. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return WB_IDB_NO_MEMORY;
	made->io = io;
	made->cache = cache;
	made->name = *name;
	made->name.kind = 'b';
	made->name.number = 0;
	made->name.part = 0;
	wb_idb_manifest_init(&made->manifest);

	/* The names of its leaves all begin the same way. */
	prefix = made->name;
	prefix.kind = 'd';
	wb_idb_name_prefix(&prefix, 3, made->leaf_prefix);

	/* Reads M; a database that is not there ends here. */
	wb_vector_init(&sweep.removals, sizeof(struct database_removal));
	wb_vector_init(&sweep.leaves, sizeof(uint64_t));
	wb_vector_init(&sweep.values, sizeof(uint64_t));
	found = 0;
	result = database_read_manifest(made, site, title, &found);
	if (result != WB_IDB_OK || found == 0)
		goto out;

	/* The changes are taken before anything is read, so that freezing needs no memory. */
	result = wb_idb_changes_init(&made->live, &made->manifest, made->name.k ^ made->name.database);
	if (result != WB_IDB_OK)
		goto out;
	result = wb_idb_changes_init(&made->frozen, &made->manifest, made->name.k ^ ~made->name.database);
	if (result != WB_IDB_OK)
		goto out;

	/* Applies the log, then finds what nothing can use. */
	result = database_check_leaves(made);
	if (result != WB_IDB_OK)
		goto out;
	result = database_replay(made);
	if (result != WB_IDB_OK)
		goto out;
	result = database_sweep_gather(made, &sweep);
	if (result != WB_IDB_OK)
		goto out;

	/* Everything was read: the removals are asked for. */
	database_sweep_send(made, &sweep);
	*database = made;
	*present = 1;
	made = NULL;

out:
	database_sweep_release(&sweep);
	wb_idb_database_free(made);

	/* Succeeded or failed, as the reads said. */
	return result;
}

/*
 * Frees a database.
 */
void
wb_idb_database_free(
	struct wb_idb_database *database)
{
	/* A missing database holds nothing. */
	if (database == NULL)
		return;

	/* The transactions still committing go first: they are of these changes. */
	wb_idb_database_release_upgrade(database);
	wb_idb_database_release_commits(database);
	wb_idb_database_release_checkpoint(database);

	/* Frees the changes, the manifest and the database. */
	wb_idb_changes_release(&database->live);
	wb_idb_changes_release(&database->frozen);
	wb_idb_manifest_release(&database->manifest);
	free(database);
}

/*
 * Gives the bytes a database takes.
 */
uint64_t
wb_idb_database_used(
	const struct wb_idb_database *database)
{
	uint64_t used;
	size_t bytes;

	/* In memory only the tables are all there is. */
	if (database->io == NULL) {
		bytes = wb_idb_changes_bytes(&database->live);
		return bytes;
	}

	/* The leaves and values of M, and the log records applied since. */
	used = wb_idb_repair_manifest_used(&database->manifest);
	used = wb_idb_room_add(used, database->log_bytes);

	/* The values the tables hold that no checkpoint has put into M yet. */
	used = wb_idb_room_add(used, database_added_bytes(&database->live));
	used = wb_idb_room_add(used, database_added_bytes(&database->frozen));

	/* Succeeded: the bytes it takes. */
	return used;
}

/*
 * Counts a database again into its room.
 */
void
wb_idb_database_recount(
	struct wb_idb_database *database)
{
	struct wb_idb_room *room;
	uint64_t settled;
	uint64_t used;

	/* Without a room nothing counts it. */
	room = database->room;
	if (room == NULL)
		return;

	/* The old count goes out of the settled bytes and the new one comes in. */
	used = wb_idb_database_used(database);
	settled = wb_idb_room_less(room->settled, database->counted);
	settled = wb_idb_room_add(settled, used);
	wb_idb_room_settle(room, settled);
	database->counted = used;
}

/*
 * Fills out with what a reader of one tree sees.
 */
void
wb_idb_database_tree(
	struct wb_idb_database *database,
	struct wb_idb_changes *own,
	uint32_t store,
	uint32_t tree,
	uint32_t index,
	struct wb_idb_tree *out)
{
	static const struct wb_idb_manifest_tree no_leaves;
	struct wb_idb_changes *sets[WB_IDB_TREE_LAYERS];
	struct wb_idb_store_changes *changes;
	const struct wb_idb_manifest_store *listed;
	size_t i;
	size_t used;

	/* Starts with an empty tree of these numbers. */
	memset(out, 0, sizeof(*out));
	out->cache = database->cache;
	out->prefix = database->leaf_prefix;
	out->id.store = store;
	out->id.tree = tree;
	out->id.index = index;
	out->leaves = &no_leaves;

	/* The leaves the manifest lists for it. */
	listed = wb_idb_manifest_find_store(&database->manifest, store);
	if (listed != NULL)
		database_tree_of_store(listed, tree, index, out);

	/* The sets of changes over them, the top one first. */
	used = 0;
	sets[0] = own;
	sets[1] = &database->live;
	sets[2] = NULL;
	if (database->is_frozen != 0)
		sets[2] = &database->frozen;

	/* Each set that has a change of this tree. */
	for (i = 0; i < WB_IDB_TREE_LAYERS; i++) {
		if (sets[i] == NULL)
			continue;
		changes = wb_idb_changes_find(sets[i], store);
		if (changes == NULL)
			continue;
		if (tree == WB_IDB_TREE_DATA)
			out->layers[used] = &changes->data;
		else if (tree == WB_IDB_TREE_BACK)
			out->layers[used] = &changes->back;
		else
			out->layers[used] = database_index_layer(changes, index);
		if (out->layers[used] != NULL)
			used++;
	}
}

/*
 * Sets the leaves of the tree the store's manifest lists.
 */
static void
database_tree_of_store(
	const struct wb_idb_manifest_store *store,
	uint32_t tree,
	uint32_t index,
	struct wb_idb_tree *out)
{
	const struct wb_idb_manifest_index *listed;
	size_t i;

	/* The data and back trees are the store's own. */
	if (tree == WB_IDB_TREE_DATA) {
		out->leaves = &store->data;
		return;
	}
	if (tree == WB_IDB_TREE_BACK) {
		out->leaves = &store->back;
		return;
	}

	/* An index tree belongs to the index of that id. */
	for (i = 0; i < store->indexes.count; i++) {
		listed = wb_vector_at(&store->indexes, i);
		if (listed->id == index) {
			out->leaves = &listed->tree;
			return;
		}
	}
}

/*
 * Makes the changes of one store, with an entry for each of its indexes.
 */
static enum wb_idb_result
database_store_init(
	struct wb_idb_store_changes *changes,
	const struct wb_idb_manifest_store *store,
	uint64_t seed)
{
	const struct wb_idb_manifest_index *listed;
	struct wb_idb_index_changes index;
	size_t i;
	int error;

	/* Starts the tables of the store empty. */
	memset(changes, 0, sizeof(*changes));
	changes->id = store->id;
	wb_idb_table_init(&changes->data.table, seed + 1U);
	wb_idb_table_init(&changes->back.table, seed + 2U);
	wb_idb_table_init(&changes->values.table, seed + 3U);

	/* Takes the room of every index, then starts its table. */
	wb_vector_init(&changes->indexes, sizeof(index));
	error = wb_vector_reserve(&changes->indexes, store->indexes.count);
	if (error != 0)
		return WB_IDB_NO_MEMORY;

	/* The index's own tree, when the manifest has it. */
	for (i = 0; i < store->indexes.count; i++) {
		listed = wb_vector_at(&store->indexes, i);
		memset(&index, 0, sizeof(index));
		index.id = listed->id;
		wb_idb_table_init(&index.layer.table, seed + 4U + i);
		error = wb_vector_push(&changes->indexes, &index);
		if (error != 0)
			return WB_IDB_NO_MEMORY;
	}

	/* Succeeded: the store has no change. */
	return WB_IDB_OK;
}

/*
 * Frees the tables of one store's changes.
 */
static void
database_store_release(
	struct wb_idb_store_changes *changes)
{
	struct wb_idb_index_changes *index;
	size_t i;

	/* Frees each index's table, then the store's own. */
	for (i = 0; i < changes->indexes.count; i++) {
		index = wb_vector_at(&changes->indexes, i);
		wb_idb_table_release(&index->layer.table);
	}
	wb_vector_release(&changes->indexes);
	wb_idb_table_release(&changes->data.table);
	wb_idb_table_release(&changes->back.table);
	wb_idb_table_release(&changes->values.table);
}

/*
 * Puts the changes of one store onto those of the same store below.
 */
static void
database_store_merge(
	struct wb_idb_store_changes *lower,
	struct wb_idb_store_changes *upper)
{
	struct wb_idb_index_changes *index;
	struct wb_idb_layer *below;
	size_t i;

	/* The layers of the trees. */
	wb_idb_layer_merge(&lower->data, &upper->data);
	wb_idb_layer_merge(&lower->back, &upper->back);

	/* The index trees of both. */
	for (i = 0; i < upper->indexes.count; i++) {
		index = wb_vector_at(&upper->indexes, i);
		below = database_index_layer(lower, index->id);
		if (below != NULL)
			wb_idb_layer_merge(below, &index->layer);
	}

	/* The next generated key, when the upper set changed it. */
	if (upper->next_key != 0)
		lower->next_key = upper->next_key;
	upper->next_key = 0;

	/* Then the values. */
	database_values_merge(&lower->values, &upper->values);
}

/*
 * Puts the value marks of the upper set onto the lower one.
 */
static void
database_values_merge(
	struct wb_idb_values *lower,
	struct wb_idb_values *upper)
{
	struct wb_idb_value_mark *mark;
	struct wb_idb_value_mark *old_mark;
	struct wb_idb_entry *entry;
	struct wb_idb_entry *old;
	int error;

	/* A store emptied above drops every value below. */
	if (upper->cleared != 0) {
		/* Every value below is dropped. */
		for (entry = wb_idb_table_first(&lower->table); entry != NULL; entry = wb_idb_table_next(entry)) {
			mark = entry->extra;
			mark->dropped = 1;
		}
		lower->cleared = 1;
	}

	/* Moves each mark over, joining it with one of the same value. */
	for (entry = wb_idb_table_first(&upper->table); entry != NULL; entry = wb_idb_table_first(&upper->table)) {
		wb_idb_table_remove(&upper->table, entry);
		old = wb_idb_table_find(&lower->table, entry->key, entry->key_length);
		if (old == NULL) {
			error = wb_idb_table_insert(&lower->table, entry);
			(void)error;
			continue;
		}
		mark = entry->extra;
		old_mark = old->extra;
		if (mark->added != 0)
			old_mark->length = mark->length;
		old_mark->added |= mark->added;
		old_mark->dropped |= mark->dropped;
		wb_idb_entry_free(entry);
	}

	/* The upper set is empty now. */
	upper->cleared = 0;
}

/*
 * Gives the layer of an index of a store, NULL when it has none of that id.
 */
static struct wb_idb_layer *
database_index_layer(
	struct wb_idb_store_changes *changes,
	uint32_t index)
{
	struct wb_idb_index_changes *found;
	size_t i;

	/* Looks through the indexes for the id. */
	for (i = 0; i < changes->indexes.count; i++) {
		found = wb_vector_at(&changes->indexes, i);
		if (found->id == index)
			return &found->layer;
	}

	/* No index of that id. */
	return NULL;
}

/*
 * Writes a number as the eight bytes of its key, the highest first.
 */
static void
database_number_key(
	uint64_t number,
	unsigned char *key)
{
	unsigned i;

	/* The highest byte comes first, so that the keys sort as the numbers. */
	for (i = 0; i < 8U; i++)
		key[i] = (unsigned char)(number >> (56U - 8U * i));
}

/*
 * Reads M and checks that it is the database asked for.  *present is 1 when
 * it is there.
 */
static enum wb_idb_result
database_read_manifest(
	struct wb_idb_database *database,
	const struct wb_buffer *site,
	const struct wb_units *title,
	int *present)
{
	struct wb_idb_manifest *manifest;
	struct wb_buffer record;
	char name[WB_IDB_NAME_MAX];
	enum wb_idb_read read;
	enum wb_idb_result result;
	int same;
	int error;

	/* Reads the record. */
	manifest = &database->manifest;
	wb_idb_name_write(&database->name, name);
	wb_buffer_init(&record);
	read = wb_idb_io_read(database->io, name, WB_IDB_RECORD_MANIFEST, &record);
	result = WB_IDB_OK;
	if (read == WB_IDB_ABSENT)
		goto out;
	if (read == WB_IDB_UNKNOWN)
		result = WB_IDB_STOPPED;
	if (read == WB_IDB_DAMAGED || read == WB_IDB_GIVEN_UP)
		result = WB_IDB_LOST;
	if (result != WB_IDB_OK)
		goto out;

	/* Decodes it; a body that is wrong is damage too. */
	error = wb_idb_manifest_read(record.data, record.length, manifest);
	if (error == ENOMEM)
		result = WB_IDB_NO_MEMORY;
	else if (error == ENOTSUP)
		result = WB_IDB_STOPPED;
	else if (error != 0)
		result = WB_IDB_LOST;
	if (result != WB_IDB_OK)
		goto out;

	/* It must be the manifest of this database of this storage key. */
	same = database_manifest_is(database, site, title);
	if (same == 0) {
		result = WB_IDB_LOST;
		goto out;
	}

	/* The checksum of the record tells it apart from another of the same database. */
	error = wb_idb_record_checksum(record.data, record.length, &database->manifest_checksum);
	if (error != 0) {
		result = WB_IDB_LOST;
		goto out;
	}
	*present = 1;

out:
	wb_buffer_release(&record);

	/* Succeeded or failed, as the read said. */
	return result;
}

/*
 * Says whether the manifest read is the one of this database: its K and
 * number, the storage key and the database's name.
 */
static int
database_manifest_is(
	const struct wb_idb_database *database,
	const struct wb_buffer *site,
	const struct wb_units *title)
{
	const struct wb_idb_manifest *manifest;
	int compared;

	/* The catalogue's mark and the database number of its name. */
	manifest = &database->manifest;
	if (manifest->k != database->name.k || manifest->number != database->name.database)
		return 0;

	/* The storage key's bytes. */
	if (manifest->site.length != site->length)
		return 0;
	if (site->length != 0) {
		compared = memcmp(manifest->site.data, site->data, site->length);
		if (compared != 0)
			return 0;
	}

	/* The database's name. */
	if (manifest->name.length != title->length)
		return 0;
	if (title->length != 0) {
		compared = memcmp(manifest->name.data, title->data, title->length * sizeof(uint16_t));
		if (compared != 0)
			return 0;
	}

	/* It is this one. */
	return 1;
}

/*
 * Checks that every leaf the manifest lists has a name on the disk.
 */
static enum wb_idb_result
database_check_leaves(
	struct wb_idb_database *database)
{
	const struct wb_idb_manifest_store *store;
	const struct wb_idb_manifest_index *index;
	const struct wb_idb_manifest_tree *tree;
	const struct wb_idb_manifest_leaf *leaf;
	char name[WB_IDB_NAME_MAX];
	size_t i;
	size_t t;
	size_t n;
	int listed;

	/* Walks every tree of every store: data, back, then the indexes. */
	for (i = 0; i < database->manifest.stores.count; i++) {
		store = wb_vector_at(&database->manifest.stores, i);

		/* Trees 0 and 1 are the store's, the rest its indexes'. */
		for (t = 0; t < store->indexes.count + 2U; t++) {
			if (t == 0) {
				tree = &store->data;
			} else if (t == 1) {
				tree = &store->back;
			} else {
				index = wb_vector_at(&store->indexes, t - 2U);
				tree = &index->tree;
			}

			/* Every leaf of the tree. */
			for (n = 0; n < tree->leaves.count; n++) {
				leaf = wb_vector_at(&tree->leaves, n);
				database_leaf_name(database, leaf->number, name);
				listed = database_name_listed(database->io, name);
				if (listed == 0)
					return WB_IDB_LOST;
			}
		}
	}

	/* Succeeded: every leaf is there. */
	return WB_IDB_OK;
}

/*
 * Says whether exactly this name is in the table of names.
 */
static int
database_name_listed(
	struct wb_idb_io *io,
	const char *name)
{
	struct wb_idb_entry *entry;
	size_t length;

	/* The name itself sorts first of those that begin with it. */
	entry = wb_idb_io_names(io, name);
	if (entry == NULL)
		return 0;
	length = strlen(name);
	if (entry->key_length != length)
		return 0;

	/* It is there. */
	return 1;
}

/*
 * Writes the name of a leaf of the database.
 */
static void
database_leaf_name(
	const struct wb_idb_database *database,
	uint64_t number,
	char *out)
{
	struct wb_idb_name name;

	/* The database's name with the kind of a leaf. */
	name = database->name;
	name.kind = 'd';
	name.number = number;
	wb_idb_name_write(&name, out);
}

/*
 * Applies the log, one commit at a time, onto the live table.
 */
static enum wb_idb_result
database_replay(
	struct wb_idb_database *database)
{
	struct wb_idb_changes pending;
	struct wb_idb_name name;
	struct wb_idb_log log;
	struct wb_buffer record;
	char text[WB_IDB_NAME_MAX];
	enum wb_idb_read read;
	enum wb_idb_result result;
	enum database_apply applied;
	uint64_t number;
	uint64_t before;
	size_t bytes;
	unsigned count;
	int error;

	/* Nothing was applied yet: the last record is the one before the first. */
	number = database->manifest.log_start;
	before = database->manifest.log_before;
	database->log_number = number - 1U;
	database->log_checksum = before;

	/* The changes of the commit that is being read are gathered apart. */
	result = wb_idb_changes_init(&pending, &database->manifest, database->name.k + database->name.database);
	if (result != WB_IDB_OK)
		return result;
	wb_buffer_init(&record);
	name = database->name;
	name.kind = 'a';

	/* Reads the records in the order of their numbers until the chain ends. */
	bytes = 0;
	count = 0;

	/* One record a number. */
	for (;;) {
		name.number = number;
		wb_idb_name_write(&name, text);
		record.length = 0;
		read = wb_idb_io_read(database->io, text, WB_IDB_RECORD_LOG, &record);
		if (read == WB_IDB_UNKNOWN)
			result = WB_IDB_STOPPED;
		if (read == WB_IDB_GIVEN_UP)
			result = WB_IDB_LOST;
		if (read != WB_IDB_FOUND)
			break;

		/* A body that cannot be decoded ends the chain as damage does. */
		error = wb_idb_log_open(record.data, record.length, &log);
		if (error == ENOMEM)
			result = WB_IDB_NO_MEMORY;
		if (error == ENOTSUP)
			result = WB_IDB_STOPPED;
		if (error != 0)
			break;

		/* The record must be this database's, of this number and hang on the one before. */
		if (log.id.k != database->name.k || log.id.database != database->name.database)
			break;
		if (log.id.number != number || log.id.before != before)
			break;

		/* Gathers its changes. */
		result = database_replay_record(&log, &pending, &applied);
		if (result != WB_IDB_OK || applied == DATABASE_ENDS)
			break;
		before = log.checksum;
		bytes += record.length;
		count++;

		/* The record that ends the commit puts it onto the live table. */
		if (log.id.last != 0) {
			wb_idb_changes_merge(&database->live, &pending);
			database->log_number = number;
			database->log_checksum = before;
			database->log_bytes += bytes;
			database->log_count += count;
			bytes = 0;
			count = 0;
			result = database_counts(database);
			if (result != WB_IDB_OK)
				break;
		}
		number++;
	}

	/* A commit that did not end is dropped with the pending changes. */
	wb_buffer_release(&record);
	wb_idb_changes_release(&pending);

	/* Succeeded or failed, as the log said. */
	return result;
}

/*
 * Gathers the changes of one log record; *applied tells whether one of them
 * ends the chain.
 */
static enum wb_idb_result
database_replay_record(
	const struct wb_idb_log *log,
	struct wb_idb_changes *pending,
	enum database_apply *applied)
{
	struct wb_idb_log_change change;
	size_t at;
	int present;
	int error;

	/* Applies each change in the order it was made. */
	*applied = DATABASE_APPLIED;
	at = 0;

	/* Each change of the record in turn. */
	for (;;) {
		error = wb_idb_log_next(log, &at, &change, &present);
		if (error != 0) {
			*applied = DATABASE_ENDS;
			return WB_IDB_OK;
		}
		if (present == 0)
			break;
		*applied = database_apply_change(pending, &change);
		if (*applied == DATABASE_NO_MEMORY)
			return WB_IDB_NO_MEMORY;
		if (*applied == DATABASE_ENDS)
			return WB_IDB_OK;
	}

	/* Succeeded: every change was gathered. */
	return WB_IDB_OK;
}

/*
 * Applies one change to a set of changes.
 */
static enum database_apply
database_apply_change(
	struct wb_idb_changes *pending,
	const struct wb_idb_log_change *change)
{
	struct wb_idb_store_changes *store;
	struct wb_idb_value_mark *mark;
	enum database_apply applied;

	/* Every change belongs to a store the manifest has. */
	store = wb_idb_changes_find(pending, change->store);
	if (store == NULL)
		return DATABASE_ENDS;

	/* Puts, removes, empties, moves the generator or drops a value. */
	applied = DATABASE_APPLIED;

	/* What the change does. */
	switch (change->kind) {
	case WB_IDB_CHANGE_PUT:
		applied = database_apply_put(store, change, 1);
		break;
	case WB_IDB_CHANGE_DELETE:
		applied = database_apply_put(store, change, 0);
		break;
	case WB_IDB_CHANGE_CLEAR:
		applied = database_apply_clear(store);
		break;
	case WB_IDB_CHANGE_GENERATOR:
		store->next_key = change->number;
		break;
	case WB_IDB_CHANGE_DROP:
		mark = wb_idb_values_mark(&store->values, change->number);
		if (mark == NULL)
			return DATABASE_NO_MEMORY;
		mark->dropped = 1;
		break;
	default:
		applied = DATABASE_ENDS;
		break;
	}

	/* Succeeded or not, as the change said. */
	return applied;
}

/*
 * Applies a put (put 1) or a removal of one key.
 */
static enum database_apply
database_apply_put(
	struct wb_idb_store_changes *store,
	const struct wb_idb_log_change *change,
	int put)
{
	struct wb_idb_layer *layer;
	struct wb_idb_entry *entry;
	struct wb_idb_value_mark *mark;
	enum wb_idb_result result;
	int existed;

	/* Picks the tree of the change. */
	if (change->tree == WB_IDB_TREE_DATA)
		layer = &store->data;
	else if (change->tree == WB_IDB_TREE_BACK)
		layer = &store->back;
	else
		layer = database_index_layer(store, change->index);
	if (layer == NULL)
		return DATABASE_ENDS;

	/* A value that lies in V records is one more the changes added. */
	if (put != 0 && change->item.outside != 0) {
		mark = wb_idb_values_mark(&store->values, change->item.value_number);
		if (mark == NULL)
			return DATABASE_NO_MEMORY;
		mark->length = change->item.value_length;
		mark->added = 1;
	}

	/* A removal is of a key that was there. */
	existed = 1;
	if (put != 0)
		existed = change->existed;
	result = wb_idb_layer_new_change(layer, &change->item, put, existed, &entry);
	if (result != WB_IDB_OK)
		return DATABASE_NO_MEMORY;
	wb_idb_layer_set(layer, entry);

	/* Succeeded: the layer holds the change. */
	return DATABASE_APPLIED;
}

/*
 * Empties every tree of a store and drops every value it has.
 */
static enum database_apply
database_apply_clear(
	struct wb_idb_store_changes *store)
{
	struct wb_idb_index_changes *index;
	struct wb_idb_value_mark *mark;
	struct wb_idb_entry *entry;
	size_t i;

	/* The trees. */
	wb_idb_layer_clear(&store->data);
	wb_idb_layer_clear(&store->back);

	/* Each index tree too. */
	for (i = 0; i < store->indexes.count; i++) {
		index = wb_vector_at(&store->indexes, i);
		wb_idb_layer_clear(&index->layer);
	}

	/* The values these changes made; those below are dropped by the mark. */
	for (entry = wb_idb_table_first(&store->values.table); entry != NULL; entry = wb_idb_table_next(entry)) {
		mark = entry->extra;
		mark->dropped = 1;
	}
	store->values.cleared = 1;

	/* Succeeded: nothing of the store is left. */
	return DATABASE_APPLIED;
}

/*
 * Checks that no tree of the live table takes away more items than it has: a
 * log that does is not one of this manifest.
 */
static enum wb_idb_result
database_counts(
	struct wb_idb_database *database)
{
	const struct wb_idb_manifest_store *store;
	const struct wb_idb_manifest_index *index;
	struct wb_idb_store_changes *changes;
	size_t i;
	size_t n;
	int counted;

	/* Checks the trees of every store. */
	for (i = 0; i < database->manifest.stores.count; i++) {
		store = wb_vector_at(&database->manifest.stores, i);
		changes = wb_idb_changes_find(&database->live, store->id);
		if (changes == NULL)
			continue;
		counted = database_tree_count(&changes->data, &store->data);
		counted &= database_tree_count(&changes->back, &store->back);

		/* Each index tree. */
		for (n = 0; n < store->indexes.count; n++) {
			index = wb_vector_at(&store->indexes, n);
			counted &= database_tree_count(database_index_layer(changes, index->id), &index->tree);
		}
		if (counted == 0)
			return WB_IDB_LOST;
	}

	/* Succeeded: every count is one a tree can have. */
	return WB_IDB_OK;
}

/*
 * Gives 0 when the items of the leaves and the difference of a layer come to
 * less than none.
 */
static int
database_tree_count(
	const struct wb_idb_layer *layer,
	const struct wb_idb_manifest_tree *leaves)
{
	const struct wb_idb_manifest_leaf *leaf;
	int64_t total;
	size_t i;

	/* The items of the leaves count unless the layer emptied them. */
	total = layer->difference;
	if (layer->cleared == 0) {
		/* Each leaf the tree had. */
		for (i = 0; i < leaves->leaves.count; i++) {
			leaf = wb_vector_at(&leaves->leaves, i);
			total += (int64_t)leaf->items;
		}
	}

	/* A count below none is wrong. */
	return total >= 0;
}

/*
 * Gathers the names of the records nothing can use, and the next numbers.
 */
static enum wb_idb_result
database_sweep_gather(
	struct wb_idb_database *database,
	struct database_sweep *sweep)
{
	enum wb_idb_result result;

	/* What the manifest and the log say is kept. */
	database->next_leaf = database->manifest.next_leaf;
	database->next_value = database->manifest.next_value;
	result = database_sweep_sets(database, sweep);
	if (result != WB_IDB_OK)
		return result;

	/* The log records, the leaves and the values on the disk. */
	result = database_sweep_logs(database, sweep);
	if (result != WB_IDB_OK)
		return result;
	result = database_sweep_records(database, sweep, 'd');
	if (result != WB_IDB_OK)
		return result;
	result = database_sweep_records(database, sweep, 'e');

	/* Succeeded or failed, as the last list said. */
	return result;
}

/*
 * Makes the sorted sets of the leaves the manifest lists and of the values it
 * or the log applied names.
 */
static enum wb_idb_result
database_sweep_sets(
	struct wb_idb_database *database,
	struct database_sweep *sweep)
{
	const struct wb_idb_manifest_store *store;
	const struct wb_idb_manifest_index *index;
	const struct wb_idb_manifest_value *value;
	const struct wb_idb_store_changes *changes;
	const struct wb_idb_entry *entry;
	enum wb_idb_result result;
	uint64_t number;
	size_t i;
	size_t n;
	int error;

	/* The leaves and values of the manifest. */
	for (i = 0; i < database->manifest.stores.count; i++) {
		store = wb_vector_at(&database->manifest.stores, i);
		result = database_sweep_leaf_set(sweep, &store->data);
		if (result != WB_IDB_OK)
			return result;
		result = database_sweep_leaf_set(sweep, &store->back);
		if (result != WB_IDB_OK)
			return result;

		/* Each index's leaves. */
		for (n = 0; n < store->indexes.count; n++) {
			index = wb_vector_at(&store->indexes, n);
			result = database_sweep_leaf_set(sweep, &index->tree);
			if (result != WB_IDB_OK)
				return result;
		}

		/* Each value the store lists. */
		for (n = 0; n < store->values.count; n++) {
			value = wb_vector_at(&store->values, n);
			error = wb_vector_push(&sweep->values, &value->number);
			if (error != 0)
				return WB_IDB_NO_MEMORY;
		}
	}

	/* The values the applied log added or dropped. */
	for (i = 0; i < database->live.stores.count; i++) {
		changes = wb_vector_at(&database->live.stores, i);

		/* Each value mark of the store. */
		for (entry = wb_idb_table_first(&changes->values.table); entry != NULL; entry = wb_idb_table_next(entry)) {
			number = wb_idb_values_number(entry);
			error = wb_vector_push(&sweep->values, &number);
			if (error != 0)
				return WB_IDB_NO_MEMORY;

			/* A number the log gave is never given again. */
			if (number >= database->next_value)
				database->next_value = number + 1U;
		}
	}

	/* Sorts them for the lookups. */
	if (sweep->leaves.count != 0)
		qsort(sweep->leaves.items, sweep->leaves.count, sizeof(uint64_t), database_compare_numbers);
	if (sweep->values.count != 0)
		qsort(sweep->values.items, sweep->values.count, sizeof(uint64_t), database_compare_numbers);

	/* Succeeded: the sets are ready. */
	return WB_IDB_OK;
}

/*
 * Adds the numbers of a tree's leaves to the set.
 */
static enum wb_idb_result
database_sweep_leaf_set(
	struct database_sweep *sweep,
	const struct wb_idb_manifest_tree *leaves)
{
	const struct wb_idb_manifest_leaf *leaf;
	size_t i;
	int error;

	/* Puts each leaf's number into the set. */
	for (i = 0; i < leaves->leaves.count; i++) {
		leaf = wb_vector_at(&leaves->leaves, i);
		error = wb_vector_push(&sweep->leaves, &leaf->number);
		if (error != 0)
			return WB_IDB_NO_MEMORY;
	}

	/* Succeeded: the set holds them. */
	return WB_IDB_OK;
}

/*
 * Lists the log records that are after the last one applied (removed at once,
 * and counted) and those before the manifest's first one (removed later).
 */
static enum wb_idb_result
database_sweep_logs(
	struct wb_idb_database *database,
	struct database_sweep *sweep)
{
	struct wb_idb_entry *entry;
	struct wb_idb_name name;
	char prefix[WB_IDB_NAME_MAX];
	char text[WB_IDB_NAME_MAX];
	enum wb_idb_result result;
	int listed;
	int error;

	/* The names of its log records all begin the same way. */
	name = database->name;
	name.kind = 'a';
	wb_idb_name_prefix(&name, 3, prefix);

	/* Goes through them in the order of the table. */
	for (entry = wb_idb_io_names(database->io, prefix); entry != NULL; entry = wb_idb_table_next(entry)) {
		listed = database_listed_name(entry, prefix, text);
		if (listed == 0)
			break;
		error = wb_idb_name_read(text, &name);
		if (error != 0)
			continue;
		result = WB_IDB_OK;
		if (name.number > database->log_number) {
			result = database_sweep_add(sweep, text, 0);
			database->logs_dropped++;
		} else if (name.number < database->manifest.log_start) {
			result = database_sweep_add(sweep, text, 1);
		}
		if (result != WB_IDB_OK)
			return result;
	}

	/* Succeeded: the records nothing hangs on are listed. */
	return WB_IDB_OK;
}

/*
 * Lists the leaves (kind 'd') or the values (kind 'e') the sets do not keep,
 * to be removed later, and takes the next number past the largest there is.
 */
static enum wb_idb_result
database_sweep_records(
	struct wb_idb_database *database,
	struct database_sweep *sweep,
	char kind)
{
	struct wb_idb_entry *entry;
	struct wb_idb_name name;
	const struct wb_vector *kept;
	uint64_t *next;
	char prefix[WB_IDB_NAME_MAX];
	char text[WB_IDB_NAME_MAX];
	enum wb_idb_result result;
	int listed;
	int wanted;
	int error;

	/* Picks the set and the counter of the kind. */
	kept = &sweep->leaves;
	next = &database->next_leaf;
	if (kind == 'e') {
		kept = &sweep->values;
		next = &database->next_value;
	}
	name = database->name;
	name.kind = kind;
	wb_idb_name_prefix(&name, 3, prefix);

	/* Goes through the names of the kind in the order of the table. */
	for (entry = wb_idb_io_names(database->io, prefix); entry != NULL; entry = wb_idb_table_next(entry)) {
		listed = database_listed_name(entry, prefix, text);
		if (listed == 0)
			break;
		error = wb_idb_name_read(text, &name);
		if (error != 0)
			continue;

		/* A number on the disk is never given again, orphan or not. */
		if (name.number >= *next)
			*next = name.number + 1U;
		wanted = database_has_number(kept, name.number);
		if (wanted != 0)
			continue;
		result = database_sweep_add(sweep, text, 1);
		if (result != WB_IDB_OK)
			return result;
	}

	/* Succeeded: the orphans are listed. */
	return WB_IDB_OK;
}

/*
 * Adds one record to remove.
 */
static enum wb_idb_result
database_sweep_add(
	struct database_sweep *sweep,
	const char *name,
	int later)
{
	struct database_removal removal;
	size_t length;
	int error;

	/* Copies the name, which the table holds only until it changes. */
	memset(&removal, 0, sizeof(removal));
	length = strlen(name);
	memcpy(removal.name, name, length);
	removal.later = later;
	error = wb_vector_push(&sweep->removals, &removal);
	if (error != 0)
		return WB_IDB_NO_MEMORY;

	/* Succeeded: it is listed. */
	return WB_IDB_OK;
}

/*
 * Copies the name of an entry of the table of names into out when it begins
 * with prefix; 0 when it does not.  A name too long for a record is skipped as
 * an empty one.
 */
static int
database_listed_name(
	const struct wb_idb_entry *entry,
	const char *prefix,
	char *out)
{
	size_t length;
	int compared;

	/* The names that begin so are next to each other. */
	length = strlen(prefix);
	if (entry->key_length < length)
		return 0;
	compared = memcmp(entry->key, prefix, length);
	if (compared != 0)
		return 0;

	/* Ends the copy, leaving a name of no record empty. */
	out[0] = '\0';
	if (entry->key_length < WB_IDB_NAME_MAX) {
		memcpy(out, entry->key, entry->key_length);
		out[entry->key_length] = '\0';
	}

	/* It begins with the prefix. */
	return 1;
}

/*
 * Orders two numbers.
 */
static int
database_compare_numbers(
	const void *left,
	const void *right)
{
	uint64_t a;
	uint64_t b;

	/* Compares without a subtraction that could wrap. */
	a = *(const uint64_t *)left;
	b = *(const uint64_t *)right;
	if (a < b)
		return -1;
	if (a > b)
		return 1;

	/* The same number. */
	return 0;
}

/*
 * Says whether a sorted set holds a number.
 */
static int
database_has_number(
	const struct wb_vector *numbers,
	uint64_t number)
{
	const void *found;

	/* An empty set holds nothing. */
	if (numbers->count == 0)
		return 0;
	found = bsearch(&number, numbers->items, numbers->count, sizeof(number), database_compare_numbers);

	/* It is there when the search found it. */
	return found != NULL;
}

/*
 * Asks for the removals the open listed.
 */
static void
database_sweep_send(
	struct wb_idb_database *database,
	const struct database_sweep *sweep)
{
	const struct database_removal *removal;
	size_t i;

	/* What the chain dropped goes at once; orphans wait for a write. */
	for (i = 0; i < sweep->removals.count; i++) {
		removal = wb_vector_at(&sweep->removals, i);
		if (removal->later != 0)
			wb_idb_io_remove_later(database->io, removal->name);
		else
			wb_idb_io_remove(database->io, removal->name);
	}
}

/*
 * Frees the lists of the open.
 */
static void
database_sweep_release(
	struct database_sweep *sweep)
{
	/* The three lists own nothing else. */
	wb_vector_release(&sweep->removals);
	wb_vector_release(&sweep->leaves);
	wb_vector_release(&sweep->values);
}

/* Gives the bytes of the values a set of changes added and did not drop. */
static uint64_t
database_added_bytes(
	const struct wb_idb_changes *changes)
{
	const struct wb_idb_store_changes *store;
	const struct wb_idb_value_mark *mark;
	const struct wb_idb_entry *entry;
	uint64_t bytes;
	size_t i;

	/* The marks of each store's values. */
	bytes = 0;
	for (i = 0; i < changes->stores.count; i++) {
		store = wb_vector_at(&changes->stores, i);
		for (entry = wb_idb_table_first(&store->values.table); entry != NULL; entry = wb_idb_table_next(entry)) {
			mark = entry->extra;
			if (mark->added == 0 || mark->dropped != 0)
				continue;
			bytes = wb_idb_room_add(bytes, mark->length);
		}
	}

	/* Succeeded: their sum. */
	return bytes;
}
