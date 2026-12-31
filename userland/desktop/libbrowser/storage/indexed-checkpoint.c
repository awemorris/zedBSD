/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checkpoint of an IndexedDB database and the builder of its leaves
 * (storage/indexed-checkpoint.h).
 *
 * The builder walks every tree of the new manifest: a leaf no change falls in
 * is kept as the old manifest lists it, and a run of touched leaves is merged
 * with the changes into new leaves of about 128 KiB.  It remembers only keys
 * between its calls, so that the leaf cache can drop what it read.
 *
 * The order on the disk: every new leaf, then M once all of them are done,
 * then the removals of what only the old M named (leaves, values and the log
 * records before the new M's first one).
 */

#include "storage/indexed-checkpoint.h"

#include "storage/indexed-disk.h"
#include "storage/indexed-key.h"
#include "storage/indexed-name.h"
#include "storage/indexed-tree.h"
#include "storage/indexed-upgrade.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* A log this large is checkpointed at once. */
#define CHECKPOINT_NOW_BYTES	(8UL * 1024UL * 1024UL)
#define CHECKPOINT_NOW_COUNT	512U

/* A log this large is checkpointed once quiet, or when its last connection closes. */
#define CHECKPOINT_QUIET_BYTES	(1UL * 1024UL * 1024UL)
#define CHECKPOINT_QUIET_COUNT	64U
#define CHECKPOINT_QUIET_MS	5000U

/* How long a checkpoint given up waits before the next, doubled each time. */
#define CHECKPOINT_DELAY_MS	30000U
#define CHECKPOINT_DELAY_MAX_MS	600000U

/* The leaves written in one call, and the items merged that count as one. */
#define CHECKPOINT_STEP_LEAVES	8U
#define BUILDER_ITEMS_A_LEAF	2048U

/* A new leaf ends once its record reaches this. */
#define BUILDER_LEAF_BYTES	(128UL * 1024UL)

/* Where a checkpoint is. */
enum checkpoint_state {
	CHECKPOINT_BUILDING,	/* leaves are written a few a call */
	CHECKPOINT_LEAVES,	/* the batch of leaves is closed, its done awaited */
	CHECKPOINT_MANIFEST,	/* M is on its way */
	CHECKPOINT_AGAIN	/* M may be on the disk and is written again later */
};

/* The checkpoint that runs. */
struct wb_idb_checkpoint {
	enum checkpoint_state state;
	struct wb_idb_builder *builder;
	struct wb_idb_batch *batch;		/* of the leaves, open while building */
	struct wb_idb_manifest next;
	struct wb_buffer record;		/* the bytes of the new M */
	uint64_t checksum;			/* of the new M */
	size_t bytes;				/* of the log the frozen changes cover */
	unsigned count;
	enum wb_idb_result result;		/* of the build */
	int frozen;				/* the live table was frozen */
	int placed;				/* the new M may be on the disk */
};

/* The builder of the leaves of a new manifest. */
struct wb_idb_builder {
	struct wb_idb_database *database;
	struct wb_idb_changes *changes[WB_IDB_BUILDER_SETS];
	size_t count;
	struct wb_idb_manifest *next;
	struct wb_idb_batch *batch;
	struct wb_vector numbers;		/* uint64_t, the leaves written or begun */

	/* Which tree of which store of next: 0 data, 1 back, then its indexes. */
	size_t store;
	size_t tree;
	int started;				/* the members below are of this tree */

	/* The old leaves (no layers), the layers over them and the leaves made. */
	struct wb_idb_tree old;
	struct wb_idb_layer *layers[WB_IDB_BUILDER_SETS];
	struct wb_idb_manifest_tree *out;
	size_t leaves;				/* old leaves that count: 0 when emptied */
	size_t leaf;				/* the next old leaf */

	/* The run of touched leaves that is merged: it ends before the old leaf end. */
	int running;
	size_t end;
	struct wb_buffer at;			/* the key the walk stands at */
	int past;				/* 0 at the start of the run */
	int old_done;				/* no old item of the run is left */
	int have_item;
	struct wb_idb_seen item;		/* the next old item */

	/* The new leaf being written. */
	struct wb_idb_leaf_writer writer;
	int writing;
	struct wb_buffer record;
	struct wb_buffer first;
	struct wb_buffer last;
	uint64_t number;
	uint64_t items;
	struct wb_buffer previous;		/* the last key of the run's leaf before */
	int has_previous;

	/* What this call did. */
	unsigned steps;
	unsigned written;
};

/* A value of V records and its length, as forget gathers them. */
struct checkpoint_value {
	uint64_t number;
	uint64_t length;
};

static enum wb_idb_result builder_tree_start(struct wb_idb_builder *builder);
static struct wb_idb_layer *builder_layer(struct wb_idb_changes *changes, uint32_t store, uint32_t tree, uint32_t index);
static const struct wb_idb_manifest_tree *builder_old_tree(const struct wb_idb_manifest *manifest, uint32_t store, uint32_t tree, uint32_t index);
static enum wb_idb_result builder_leaf(struct wb_idb_builder *builder);
static int builder_touched(const struct wb_idb_builder *builder, size_t leaf);
static enum wb_idb_result builder_copy(struct wb_idb_builder *builder, size_t leaf);
static enum wb_idb_result builder_run_start(struct wb_idb_builder *builder);
static enum wb_idb_result builder_step(struct wb_idb_builder *builder);
static enum wb_idb_result builder_take_change(struct wb_idb_builder *builder, const struct wb_idb_entry *entry);
static enum wb_idb_result builder_take_item(struct wb_idb_builder *builder);
static enum wb_idb_result builder_move(struct wb_idb_builder *builder, const unsigned char *key, size_t length);
static enum wb_idb_result builder_emit(struct wb_idb_builder *builder, const struct wb_idb_leaf_item *item);
static enum wb_idb_result builder_leaf_begin(struct wb_idb_builder *builder, const struct wb_idb_leaf_item *item);
static enum wb_idb_result builder_flush(struct wb_idb_builder *builder);
static enum wb_idb_result builder_set(struct wb_buffer *buffer, const unsigned char *bytes, size_t length);
static int forget_manifest(const struct wb_idb_manifest *manifest, struct wb_vector *leaves, struct wb_vector *values);
static int forget_tree(const struct wb_idb_manifest_tree *tree, struct wb_vector *leaves);
static int forget_marks(const struct wb_idb_changes *changes, struct wb_vector *values);
static void forget_leaves(struct wb_idb_database *database, const struct wb_vector *before, const struct wb_vector *after);
static void forget_values(struct wb_idb_database *database, const struct wb_vector *before, const struct wb_vector *after);
static int forget_compare(const void *left, const void *right);
static void checkpoint_freeze(struct wb_idb_database *database);
static enum wb_idb_result checkpoint_prepare(struct wb_idb_database *database);
static void checkpoint_leaves_done(void *context, enum wb_idb_result result);
static void checkpoint_write(struct wb_idb_database *database);
static void checkpoint_manifest_done(void *context, enum wb_idb_result result);
static void checkpoint_again(struct wb_idb_database *database);
static void checkpoint_succeed(struct wb_idb_database *database);
static void checkpoint_cancel(struct wb_idb_database *database, enum wb_idb_result result);
static void checkpoint_delay(struct wb_idb_database *database);
static void checkpoint_free(struct wb_idb_database *database);
static void checkpoint_empty(struct wb_idb_changes *changes);
static void checkpoint_remove(struct wb_idb_database *database, char kind, uint64_t number, uint64_t part);

/* The leaves of a tree the old manifest does not have. */
static const struct wb_idb_manifest_tree builder_no_leaves;

/*
 * Makes a builder.
 */
int
wb_idb_builder_open(
	struct wb_idb_database *database,
	struct wb_idb_changes *const *changes,
	size_t count,
	struct wb_idb_manifest *next,
	struct wb_idb_batch *batch,
	struct wb_idb_builder **builder)
{
	struct wb_idb_builder *made;
	size_t i;

	/* Refuses missing arguments and more sets than it holds. */
	if (builder == NULL)
		return WB_IDB_FAILED;
	*builder = NULL;
	if (database == NULL || changes == NULL || next == NULL || batch == NULL)
		return WB_IDB_FAILED;
	if (count > WB_IDB_BUILDER_SETS)
		return WB_IDB_FAILED;

	/* Allocates it at the first tree of the first store. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return WB_IDB_NO_MEMORY;
	made->database = database;
	for (i = 0; i < count; i++)
		made->changes[i] = changes[i];
	made->count = count;
	made->next = next;
	made->batch = batch;
	wb_vector_init(&made->numbers, sizeof(uint64_t));

	/* Succeeded: the caller owns the builder. */
	*builder = made;
	return WB_IDB_OK;
}

/*
 * Goes on building.
 */
enum wb_idb_result
wb_idb_builder_run(
	struct wb_idb_builder *builder,
	unsigned leaves,
	int *finished)
{
	enum wb_idb_result result;
	size_t waiting;
	unsigned used;

	/* One tree, one old leaf or one item at a time. */
	*finished = 0;
	builder->steps = 0;
	builder->written = 0;
	for (;;) {
		if (builder->store >= builder->next->stores.count) {
			*finished = 1;
			return WB_IDB_OK;
		}

		/* Stops after enough work, or while the queue is behind. */
		used = builder->written + builder->steps / BUILDER_ITEMS_A_LEAF;
		if (used >= leaves)
			return WB_IDB_OK;
		waiting = wb_idb_io_waiting(builder->database->io);
		if (waiting > WB_IDB_BUILDER_WAITING_MAX)
			return WB_IDB_OK;

		/* The next piece of work. */
		if (builder->started == 0)
			result = builder_tree_start(builder);
		else if (builder->running != 0)
			result = builder_step(builder);
		else
			result = builder_leaf(builder);
		if (result != WB_IDB_OK)
			return result;
	}
}

/*
 * Gives the numbers of the leaves written.
 */
void
wb_idb_builder_numbers(
	const struct wb_idb_builder *builder,
	struct wb_vector *leaves)
{
	const uint64_t *number;
	size_t i;
	int error;

	/* Each one; without memory the rest stay orphans until the next open. */
	for (i = 0; i < builder->numbers.count; i++) {
		number = wb_vector_at(&builder->numbers, i);
		error = wb_vector_push(leaves, number);
		if (error != 0)
			break;
	}
}

/*
 * Removes the leaves a builder wrote or began.
 */
void
wb_idb_builder_remove(
	const struct wb_idb_builder *builder)
{
	const uint64_t *number;
	size_t i;

	/* A missing builder wrote none. */
	if (builder == NULL)
		return;

	/* Each one of its database. */
	for (i = 0; i < builder->numbers.count; i++) {
		number = wb_vector_at(&builder->numbers, i);
		checkpoint_remove(builder->database, 'd', *number, 0);
	}
}

/*
 * Makes a store's list of values: those listed, unless emptied, with those the
 * changes added or dropped.
 */
enum wb_idb_result
wb_idb_checkpoint_values(
	struct wb_idb_manifest_store *store,
	const struct wb_idb_values *values)
{
	struct wb_vector made;
	const struct wb_idb_manifest_value *old;
	const struct wb_idb_value_mark *mark;
	const struct wb_idb_entry *entry;
	struct wb_idb_manifest_value value;
	uint64_t listed;
	uint64_t marked;
	size_t count;
	size_t i;
	int keep;
	int error;

	/* Both in the order of their numbers. */
	wb_vector_init(&made, sizeof(value));
	count = store->values.count;
	if (values->cleared != 0)
		count = 0;
	i = 0;
	error = 0;
	entry = wb_idb_table_first(&values->table);
	while (error == 0 && (i < count || entry != NULL)) {
		listed = UINT64_MAX;
		old = NULL;
		if (i < count) {
			old = wb_vector_at(&store->values, i);
			listed = old->number;
		}
		marked = UINT64_MAX;
		mark = NULL;
		if (entry != NULL) {
			mark = entry->extra;
			marked = wb_idb_values_number(entry);
		}

		/* The value with the smaller number, both when it is the same one. */
		keep = 0;
		if (listed < marked) {
			value = *old;
			keep = 1;
			i++;
		} else {
			value.number = marked;
			value.length = mark->length;
			if (listed == marked) {
				if (mark->added == 0)
					value.length = old->length;
				i++;
				keep = mark->dropped == 0;
			} else {
				keep = mark->added != 0 && mark->dropped == 0;
			}
			entry = wb_idb_table_next(entry);
		}
		if (keep != 0)
			error = wb_vector_push(&made, &value);
	}
	if (error != 0) {
		wb_vector_release(&made);
		return WB_IDB_NO_MEMORY;
	}

	/* The new list takes the old one's place. */
	wb_vector_release(&store->values);
	store->values = made;
	return WB_IDB_OK;
}

/*
 * Frees a builder.
 */
void
wb_idb_builder_free(
	struct wb_idb_builder *builder)
{
	/* A missing builder holds nothing. */
	if (builder == NULL)
		return;

	/* A leaf not finished, the keys and the numbers. */
	if (builder->writing != 0)
		wb_idb_leaf_writer_release(&builder->writer);
	wb_idb_seen_release(&builder->item);
	wb_buffer_release(&builder->at);
	wb_buffer_release(&builder->record);
	wb_buffer_release(&builder->first);
	wb_buffer_release(&builder->last);
	wb_buffer_release(&builder->previous);
	wb_vector_release(&builder->numbers);
	free(builder);
}

/* Sets the builder to the tree it is at, or moves on past the store's last. */
static enum wb_idb_result
builder_tree_start(
	struct wb_idb_builder *builder)
{
	struct wb_idb_manifest_store *store;
	struct wb_idb_manifest_index *listed;
	uint32_t tree;
	uint32_t index;
	size_t i;
	int cleared;

	/* Past the store's last tree, the next store. */
	store = wb_vector_at(&builder->next->stores, builder->store);
	if (builder->tree >= store->indexes.count + 2U) {
		builder->store++;
		builder->tree = 0;
		return WB_IDB_OK;
	}

	/* The kind of the tree, and where its new leaves go. */
	index = 0;
	if (builder->tree == 0) {
		tree = WB_IDB_TREE_DATA;
		builder->out = &store->data;
	} else if (builder->tree == 1U) {
		tree = WB_IDB_TREE_BACK;
		builder->out = &store->back;
	} else {
		tree = WB_IDB_TREE_INDEX;
		listed = wb_vector_at(&store->indexes, builder->tree - 2U);
		index = listed->id;
		builder->out = &listed->tree;
	}

	/* The old leaves alone, and the layers over them. */
	memset(&builder->old, 0, sizeof(builder->old));
	builder->old.cache = builder->database->cache;
	builder->old.prefix = builder->database->leaf_prefix;
	builder->old.id.store = store->id;
	builder->old.id.tree = tree;
	builder->old.id.index = index;
	builder->old.leaves = builder_old_tree(&builder->database->manifest, store->id, tree, index);
	cleared = 0;
	for (i = 0; i < builder->count; i++) {
		builder->layers[i] = builder_layer(builder->changes[i], store->id, tree, index);
		if (builder->layers[i] != NULL && builder->layers[i]->cleared != 0)
			cleared = 1;
	}

	/* An emptied tree reads none of its old leaves. */
	builder->leaves = builder->old.leaves->leaves.count;
	if (cleared != 0)
		builder->leaves = 0;
	builder->leaf = 0;
	builder->running = 0;
	builder->started = 1;

	/* Succeeded: the tree is set. */
	return WB_IDB_OK;
}

/* The layer of one tree in a set of changes, NULL when the set has none. */
static struct wb_idb_layer *
builder_layer(
	struct wb_idb_changes *changes,
	uint32_t store,
	uint32_t tree,
	uint32_t index)
{
	struct wb_idb_store_changes *found;
	struct wb_idb_index_changes *listed;
	size_t i;

	/* The store's changes. */
	found = wb_idb_changes_find(changes, store);
	if (found == NULL)
		return NULL;
	if (tree == WB_IDB_TREE_DATA)
		return &found->data;
	if (tree == WB_IDB_TREE_BACK)
		return &found->back;

	/* The index's. */
	for (i = 0; i < found->indexes.count; i++) {
		listed = wb_vector_at(&found->indexes, i);
		if (listed->id == index)
			return &listed->layer;
	}

	/* No index of that id. */
	return NULL;
}

/* The leaves a manifest lists for a tree; none for a store or index it does not have. */
static const struct wb_idb_manifest_tree *
builder_old_tree(
	const struct wb_idb_manifest *manifest,
	uint32_t store,
	uint32_t tree,
	uint32_t index)
{
	const struct wb_idb_manifest_store *listed;
	const struct wb_idb_manifest_index *found;
	size_t i;

	/* The store's own trees. */
	listed = wb_idb_manifest_find_store(manifest, store);
	if (listed == NULL)
		return &builder_no_leaves;
	if (tree == WB_IDB_TREE_DATA)
		return &listed->data;
	if (tree == WB_IDB_TREE_BACK)
		return &listed->back;

	/* The index's. */
	for (i = 0; i < listed->indexes.count; i++) {
		found = wb_vector_at(&listed->indexes, i);
		if (found->id == index)
			return &found->tree;
	}

	/* A new index has none. */
	return &builder_no_leaves;
}

/*
 * Takes the next old leaf: keeps it when no change falls in it, begins a run
 * when one does, or ends the tree.  A tree without old leaves is one run.
 */
static enum wb_idb_result
builder_leaf(
	struct wb_idb_builder *builder)
{
	enum wb_idb_result result;
	int touched;

	/* The tree is over. */
	if (builder->leaf >= builder->leaves && (builder->leaves != 0 || builder->leaf != 0)) {
		builder->tree++;
		builder->started = 0;
		return WB_IDB_OK;
	}

	/* An untouched leaf is kept as it is. */
	builder->end = 1;
	if (builder->leaves != 0) {
		touched = builder_touched(builder, builder->leaf);
		if (touched == 0) {
			result = builder_copy(builder, builder->leaf);
			if (result != WB_IDB_OK)
				return result;
			builder->leaf++;
			return WB_IDB_OK;
		}

		/* The run goes on over the touched leaves next to it. */
		builder->end = builder->leaf + 1U;
		while (builder->end < builder->leaves) {
			touched = builder_touched(builder, builder->end);
			if (touched == 0)
				break;
			builder->end++;
		}
	}

	/* Begins the run. */
	return builder_run_start(builder);
}

/* Whether a change of the layers falls in the keys of an old leaf. */
static int
builder_touched(
	const struct wb_idb_builder *builder,
	size_t leaf)
{
	const struct wb_idb_manifest_leaf *listed;
	struct wb_idb_entry *entry;
	const unsigned char *from;
	size_t length;
	int order;

	/* The first change from the leaf's separator on; the first leaf's is empty. */
	from = NULL;
	length = 0;
	if (leaf != 0) {
		listed = wb_vector_at(&builder->old.leaves->leaves, leaf);
		from = listed->from.data;
		length = listed->from.length;
	}
	entry = wb_idb_layers_from(builder->layers, builder->count, from, length, 0);
	if (entry == NULL)
		return 0;
	if (leaf + 1U >= builder->leaves)
		return 1;

	/* It must be before the next leaf's separator. */
	listed = wb_vector_at(&builder->old.leaves->leaves, leaf + 1U);
	order = wb_idb_key_compare(entry->key, entry->key_length, listed->from.data, listed->from.length);
	return order < 0;
}

/* Lists an old leaf among the new ones; the tree's first one has an empty separator. */
static enum wb_idb_result
builder_copy(
	struct wb_idb_builder *builder,
	size_t leaf)
{
	const struct wb_idb_manifest_leaf *listed;
	struct wb_idb_manifest_leaf copy;
	int error;

	/* The same leaf record. */
	listed = wb_vector_at(&builder->old.leaves->leaves, leaf);
	copy = *listed;
	wb_buffer_init(&copy.from);
	error = 0;
	if (builder->out->leaves.count != 0)
		error = wb_buffer_append(&copy.from, listed->from.data, listed->from.length);
	if (error == 0)
		error = wb_vector_push(&builder->out->leaves, &copy);
	if (error != 0) {
		wb_buffer_release(&copy.from);
		return WB_IDB_NO_MEMORY;
	}

	/* Succeeded: it is listed. */
	return WB_IDB_OK;
}

/* Stands at the first key of a run of old leaves. */
static enum wb_idb_result
builder_run_start(
	struct wb_idb_builder *builder)
{
	const struct wb_idb_manifest_leaf *listed;
	int error;

	/* Before every key for the first leaf, at its separator otherwise. */
	builder->at.length = 0;
	if (builder->leaf != 0) {
		listed = wb_vector_at(&builder->old.leaves->leaves, builder->leaf);
		error = wb_buffer_append(&builder->at, listed->from.data, listed->from.length);
		if (error != 0)
			return WB_IDB_NO_MEMORY;
	}
	builder->past = 0;
	builder->old_done = builder->leaves == 0;
	builder->have_item = 0;
	builder->has_previous = 0;
	builder->running = 1;

	/* Succeeded: the run begins. */
	return WB_IDB_OK;
}

/*
 * Merges the next key of the run: the old item or the change, whichever comes
 * first, the change when both have the key.  Ends the run when neither has
 * one before the old leaf the run ends at.
 */
static enum wb_idb_result
builder_step(
	struct wb_idb_builder *builder)
{
	const struct wb_idb_manifest_leaf *bound;
	struct wb_idb_entry *entry;
	const unsigned char *at;
	enum wb_idb_result result;
	int present;
	int order;

	/* The key the run stands at, and the separator it ends before. */
	at = NULL;
	if (builder->at.length != 0)
		at = builder->at.data;
	bound = NULL;
	if (builder->end < builder->leaves)
		bound = wb_vector_at(&builder->old.leaves->leaves, builder->end);

	/* The next old item of the run, read once. */
	if (builder->old_done == 0 && builder->have_item == 0) {
		present = 0;
		result = wb_idb_tree_step(&builder->old, at, builder->at.length, 0, builder->past == 0, &builder->item, &present);
		if (result != WB_IDB_OK)
			return result;
		order = -1;
		if (present != 0 && bound != NULL)
			order = wb_idb_key_compare(builder->item.key.data, builder->item.key.length, bound->from.data, bound->from.length);
		if (present != 0 && order < 0)
			builder->have_item = 1;
		else
			builder->old_done = 1;
	}

	/* The next change of the run. */
	entry = wb_idb_layers_from(builder->layers, builder->count, at, builder->at.length, builder->past);
	if (entry != NULL && bound != NULL) {
		order = wb_idb_key_compare(entry->key, entry->key_length, bound->from.data, bound->from.length);
		if (order >= 0)
			entry = NULL;
	}

	/* Neither has more: the run's last leaf ends. */
	if (entry == NULL && builder->have_item == 0) {
		result = builder_flush(builder);
		if (result != WB_IDB_OK)
			return result;
		builder->running = 0;
		builder->leaf = builder->end;
		return WB_IDB_OK;
	}

	/* The first of the two keys. */
	order = 1;
	if (entry != NULL) {
		order = -1;
		if (builder->have_item != 0)
			order = wb_idb_key_compare(entry->key, entry->key_length, builder->item.key.data, builder->item.key.length);
	}
	builder->steps++;
	if (order > 0)
		return builder_take_item(builder);

	/* A change of the old item's key takes its place. */
	if (order == 0)
		builder->have_item = 0;
	return builder_take_change(builder, entry);
}

/* Puts a change into the new leaves: a put is an item, a removal is nothing. */
static enum wb_idb_result
builder_take_change(
	struct wb_idb_builder *builder,
	const struct wb_idb_entry *entry)
{
	const struct wb_idb_change *change;
	struct wb_idb_leaf_item item;
	enum wb_idb_result result;

	/* The walk is past its key. */
	result = builder_move(builder, entry->key, entry->key_length);
	if (result != WB_IDB_OK)
		return result;
	change = entry->extra;
	if (change->put == 0)
		return WB_IDB_OK;

	/* The item it puts. */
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
	return builder_emit(builder, &item);
}

/* Puts the old item into the new leaves. */
static enum wb_idb_result
builder_take_item(
	struct wb_idb_builder *builder)
{
	const struct wb_idb_seen *seen;
	struct wb_idb_leaf_item item;
	enum wb_idb_result result;

	/* The walk is past its key. */
	seen = &builder->item;
	builder->have_item = 0;
	result = builder_move(builder, seen->key.data, seen->key.length);
	if (result != WB_IDB_OK)
		return result;

	/* The item as it was. */
	memset(&item, 0, sizeof(item));
	item.key = seen->key.data;
	item.key_length = seen->key.length;
	if (seen->has_original != 0) {
		item.original = seen->original.data;
		item.original_length = seen->original.length;
	}
	item.payload = seen->payload.data;
	item.payload_length = seen->payload.length;
	item.inject = seen->inject;
	item.outside = seen->outside;
	item.value_number = seen->value_number;
	item.value_length = seen->value_length;
	item.value_hash = seen->value_hash;
	return builder_emit(builder, &item);
}

/* Keeps the key the walk has passed. */
static enum wb_idb_result
builder_move(
	struct wb_idb_builder *builder,
	const unsigned char *key,
	size_t length)
{
	enum wb_idb_result result;

	/* Its copy, past which the next step looks. */
	result = builder_set(&builder->at, key, length);
	if (result != WB_IDB_OK)
		return result;
	builder->past = 1;

	/* Succeeded: the walk stands after it. */
	return WB_IDB_OK;
}

/* Adds an item to the leaf being written, and ends the leaf once it is large. */
static enum wb_idb_result
builder_emit(
	struct wb_idb_builder *builder,
	const struct wb_idb_leaf_item *item)
{
	enum wb_idb_result result;
	int error;

	/* A new leaf when none is being written. */
	if (builder->writing == 0) {
		result = builder_leaf_begin(builder, item);
		if (result != WB_IDB_OK)
			return result;
	}

	/* The item and its key, the leaf's last for now. */
	error = wb_idb_leaf_put(&builder->writer, item);
	if (error == ENOMEM)
		return WB_IDB_NO_MEMORY;
	if (error != 0)
		return WB_IDB_FAILED;
	result = builder_set(&builder->last, item->key, item->key_length);
	if (result != WB_IDB_OK)
		return result;
	builder->items++;

	/* Large enough. */
	if (builder->record.length >= BUILDER_LEAF_BYTES)
		return builder_flush(builder);

	/* Succeeded: the item is in the leaf. */
	return WB_IDB_OK;
}

/* Starts a new leaf record whose first key is the item's. */
static enum wb_idb_result
builder_leaf_begin(
	struct wb_idb_builder *builder,
	const struct wb_idb_leaf_item *item)
{
	struct wb_idb_leaf_id id;
	enum wb_idb_result result;
	int error;

	/* A number of its own, never given again, noted so that a give-up removes it. */
	builder->number = builder->database->next_leaf;
	error = wb_vector_push(&builder->numbers, &builder->number);
	if (error != 0)
		return WB_IDB_NO_MEMORY;
	builder->database->next_leaf++;

	/* The record of this tree. */
	result = builder_set(&builder->first, item->key, item->key_length);
	if (result != WB_IDB_OK)
		return result;
	id = builder->old.id;
	id.number = builder->number;
	builder->record.length = 0;
	error = wb_idb_leaf_begin(&builder->writer, &builder->record, &id);
	if (error != 0) {
		wb_idb_leaf_writer_release(&builder->writer);
		if (error == ENOMEM)
			return WB_IDB_NO_MEMORY;
		return WB_IDB_FAILED;
	}
	builder->writing = 1;
	builder->items = 0;

	/* Succeeded: the leaf takes items. */
	return WB_IDB_OK;
}

/*
 * Ends the leaf being written, if any: lists it with the key that separates it
 * from the leaf before and writes its record.
 */
static enum wb_idb_result
builder_flush(
	struct wb_idb_builder *builder)
{
	const struct wb_idb_manifest_leaf *listed;
	struct wb_idb_manifest_leaf made;
	struct wb_idb_name name;
	char text[WB_IDB_NAME_MAX];
	enum wb_idb_result result;
	int error;

	/* Nothing is being written. */
	if (builder->writing == 0)
		return WB_IDB_OK;

	/* The record is whole. */
	error = wb_idb_leaf_end(&builder->writer);
	wb_idb_leaf_writer_release(&builder->writer);
	builder->writing = 0;
	if (error == ENOMEM)
		return WB_IDB_NO_MEMORY;
	if (error != 0)
		return WB_IDB_FAILED;
	memset(&made, 0, sizeof(made));
	made.number = builder->number;
	made.length = builder->record.length;
	made.items = builder->items;
	error = wb_idb_record_checksum(builder->record.data, builder->record.length, &made.checksum);
	if (error != 0)
		return WB_IDB_FAILED;

	/*
	 * The separator: none for the tree's first leaf; between the run's leaf
	 * before and this one; else the separator the run began at, which every
	 * key before it is below.
	 */
	wb_buffer_init(&made.from);
	if (builder->out->leaves.count != 0 && builder->has_previous != 0) {
		error = wb_idb_key_separator(builder->previous.data, builder->previous.length, builder->first.data, builder->first.length, &made.from);
	} else if (builder->out->leaves.count != 0) {
		listed = wb_vector_at(&builder->old.leaves->leaves, builder->leaf);
		error = wb_buffer_append(&made.from, listed->from.data, listed->from.length);
	}
	if (error == 0)
		error = wb_vector_push(&builder->out->leaves, &made);
	if (error != 0) {
		wb_buffer_release(&made.from);
		return WB_IDB_NO_MEMORY;
	}

	/* The record goes to the batch of leaves. */
	name = builder->database->name;
	name.kind = 'd';
	name.number = builder->number;
	wb_idb_name_write(&name, text);
	result = wb_idb_batch_write(builder->batch, text, &builder->record);
	if (result != WB_IDB_OK)
		return result;
	result = builder_set(&builder->previous, builder->last.data, builder->last.length);
	if (result != WB_IDB_OK)
		return result;
	builder->has_previous = 1;
	builder->written++;

	/* Succeeded: the leaf is listed and on its way. */
	return WB_IDB_OK;
}

/* Makes a buffer hold the bytes alone. */
static enum wb_idb_result
builder_set(
	struct wb_buffer *buffer,
	const unsigned char *bytes,
	size_t length)
{
	int error;

	/* Its room is used again. */
	buffer->length = 0;
	error = wb_buffer_append(buffer, bytes, length);
	if (error != 0)
		return WB_IDB_NO_MEMORY;

	/* Succeeded: it holds them. */
	return WB_IDB_OK;
}

/*
 * Removes what before and the changes name and the manifest in use does not.
 */
void
wb_idb_database_forget(
	struct wb_idb_database *database,
	const struct wb_idb_manifest *before,
	struct wb_idb_changes *const *changes,
	size_t count)
{
	struct wb_vector before_leaves;
	struct wb_vector after_leaves;
	struct wb_vector before_values;
	struct wb_vector after_values;
	size_t i;
	int error;

	/* A database in memory has no records. */
	if (database->io == NULL)
		return;

	/* What was named before, and what is named now. */
	wb_vector_init(&before_leaves, sizeof(uint64_t));
	wb_vector_init(&after_leaves, sizeof(uint64_t));
	wb_vector_init(&before_values, sizeof(struct checkpoint_value));
	wb_vector_init(&after_values, sizeof(struct checkpoint_value));
	error = forget_manifest(before, &before_leaves, &before_values);
	for (i = 0; i < count && error == 0; i++)
		error = forget_marks(changes[i], &before_values);
	if (error == 0)
		error = forget_manifest(&database->manifest, &after_leaves, &after_values);

	/* Only the difference goes; without memory for the sets nothing does. */
	if (error == 0) {
		forget_leaves(database, &before_leaves, &after_leaves);
		forget_values(database, &before_values, &after_values);
	}
	wb_vector_release(&before_leaves);
	wb_vector_release(&after_leaves);
	wb_vector_release(&before_values);
	wb_vector_release(&after_values);
}

/* Gathers the leaves and values a manifest names. */
static int
forget_manifest(
	const struct wb_idb_manifest *manifest,
	struct wb_vector *leaves,
	struct wb_vector *values)
{
	const struct wb_idb_manifest_store *store;
	const struct wb_idb_manifest_index *index;
	const struct wb_idb_manifest_value *value;
	struct checkpoint_value listed;
	size_t i;
	size_t n;
	int error;

	/* Every store's trees and values. */
	for (i = 0; i < manifest->stores.count; i++) {
		store = wb_vector_at(&manifest->stores, i);
		error = forget_tree(&store->data, leaves);
		if (error == 0)
			error = forget_tree(&store->back, leaves);
		for (n = 0; n < store->indexes.count && error == 0; n++) {
			index = wb_vector_at(&store->indexes, n);
			error = forget_tree(&index->tree, leaves);
		}

		/* Its values. */
		for (n = 0; n < store->values.count && error == 0; n++) {
			value = wb_vector_at(&store->values, n);
			listed.number = value->number;
			listed.length = value->length;
			error = wb_vector_push(values, &listed);
		}
		if (error != 0)
			return error;
	}

	/* Succeeded: the sets hold them. */
	return 0;
}

/* Gathers the leaf numbers of one tree. */
static int
forget_tree(
	const struct wb_idb_manifest_tree *tree,
	struct wb_vector *leaves)
{
	const struct wb_idb_manifest_leaf *leaf;
	size_t i;
	int error;

	/* Each leaf's number. */
	for (i = 0; i < tree->leaves.count; i++) {
		leaf = wb_vector_at(&tree->leaves, i);
		error = wb_vector_push(leaves, &leaf->number);
		if (error != 0)
			return error;
	}

	/* Succeeded. */
	return 0;
}

/* Gathers the values a set of changes added. */
static int
forget_marks(
	const struct wb_idb_changes *changes,
	struct wb_vector *values)
{
	const struct wb_idb_store_changes *store;
	const struct wb_idb_value_mark *mark;
	const struct wb_idb_entry *entry;
	struct checkpoint_value listed;
	size_t i;
	int error;

	/* A dropped value the set did not add is one the manifest named. */
	for (i = 0; i < changes->stores.count; i++) {
		store = wb_vector_at(&changes->stores, i);
		for (entry = wb_idb_table_first(&store->values.table); entry != NULL; entry = wb_idb_table_next(entry)) {
			mark = entry->extra;
			if (mark->added == 0)
				continue;
			listed.number = wb_idb_values_number(entry);
			listed.length = mark->length;
			error = wb_vector_push(values, &listed);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded. */
	return 0;
}

/* Removes the leaves of before that are not in after. */
static void
forget_leaves(
	struct wb_idb_database *database,
	const struct wb_vector *before,
	const struct wb_vector *after)
{
	const uint64_t *number;
	const void *found;
	size_t i;

	/* The named ones stay, whatever else there is. */
	if (after->count != 0)
		qsort(after->items, after->count, sizeof(uint64_t), forget_compare);
	for (i = 0; i < before->count; i++) {
		number = wb_vector_at(before, i);
		found = NULL;
		if (after->count != 0)
			found = bsearch(number, after->items, after->count, sizeof(uint64_t), forget_compare);
		if (found == NULL)
			checkpoint_remove(database, 'd', *number, 0);
	}
}

/* Removes every part of the values of before that are not in after. */
static void
forget_values(
	struct wb_idb_database *database,
	const struct wb_vector *before,
	const struct wb_vector *after)
{
	const struct checkpoint_value *value;
	const void *found;
	uint64_t parts;
	uint64_t at;
	size_t i;

	/* The named ones stay, whatever else there is. */
	if (after->count != 0)
		qsort(after->items, after->count, sizeof(struct checkpoint_value), forget_compare);
	for (i = 0; i < before->count; i++) {
		value = wb_vector_at(before, i);
		found = NULL;
		if (after->count != 0)
			found = bsearch(value, after->items, after->count, sizeof(struct checkpoint_value), forget_compare);
		if (found != NULL)
			continue;
		parts = (value->length + WB_IDB_VALUE_PART - 1U) / WB_IDB_VALUE_PART;
		for (at = 0; at < parts; at++)
			checkpoint_remove(database, 'e', value->number, at);
	}
}

/* Orders by the number that begins an element. */
static int
forget_compare(
	const void *left,
	const void *right)
{
	uint64_t a;
	uint64_t b;

	/* Both begin with their number. */
	memcpy(&a, left, sizeof(a));
	memcpy(&b, right, sizeof(b));
	if (a < b)
		return -1;
	if (a > b)
		return 1;
	return 0;
}

/*
 * Tells whether a checkpoint should start.
 */
int
wb_idb_checkpoint_due(
	const struct wb_idb_database *database,
	uint64_t now,
	int closing)
{
	/* None for a database in memory, lost or deleted, one at a time, and not soon after a failure. */
	if (database->io == NULL || database->lost != 0 || database->checkpoint != NULL)
		return 0;
	if (database->removed != 0)
		return 0;

	/* None while the version changes: the change writes the whole database itself. */
	if (database->upgrade != NULL)
		return 0;
	if (database->checkpoint_delay != 0 && now < database->checkpoint_after)
		return 0;

	/* A site that wants room back, when there is a log record to take in. */
	if (database->pressed != 0 && database->log_count != 0)
		return 1;

	/* A commit that waits for room, or a large log. */
	if (database->held != 0)
		return 1;
	if (database->log_bytes >= CHECKPOINT_NOW_BYTES || database->log_count >= CHECKPOINT_NOW_COUNT)
		return 1;

	/* A somewhat large one once quiet or closing. */
	if (database->log_bytes < CHECKPOINT_QUIET_BYTES && database->log_count < CHECKPOINT_QUIET_COUNT)
		return 0;
	if (closing != 0)
		return 1;
	if (now >= database->written_ms + CHECKPOINT_QUIET_MS)
		return 1;

	/* Not yet. */
	return 0;
}

/*
 * Freezes the live changes and begins a checkpoint.
 */
void
wb_idb_checkpoint_start(
	struct wb_idb_database *database)
{
	struct wb_idb_checkpoint *run;
	struct wb_idb_changes *sets[1];
	enum wb_idb_result result;

	/* One at a time, and none while the version changes or after the database was deleted. */
	if (database->io == NULL || database->lost != 0 || database->checkpoint != NULL)
		return;
	if (database->upgrade != NULL || database->removed != 0)
		return;
	run = calloc(1, sizeof(*run));
	if (run == NULL) {
		checkpoint_delay(database);
		wb_idb_database_commit_next(database);
		return;
	}
	wb_idb_manifest_init(&run->next);
	database->checkpoint = run;

	/* The frozen changes, the manifest they make, the batch of leaves and its builder. */
	checkpoint_freeze(database);
	result = checkpoint_prepare(database);
	if (result == WB_IDB_OK)
		result = wb_idb_batch_open(database->io, checkpoint_leaves_done, database, &run->batch);
	if (result == WB_IDB_OK) {
		sets[0] = &database->frozen;
		result = wb_idb_builder_open(database, sets, 1, &run->next, run->batch, &run->builder);
	}

	/* Given up at once: through the batch's done when there is a batch. */
	if (result != WB_IDB_OK) {
		if (run->batch == NULL) {
			checkpoint_cancel(database, result);
			return;
		}
		run->result = result;
		run->state = CHECKPOINT_LEAVES;
		wb_idb_batch_cancel(run->batch);
		wb_idb_batch_close(run->batch);
		run->batch = NULL;
		return;
	}

	/* The first leaves. */
	wb_idb_database_run(database);
}

/*
 * Goes on with a build or a manifest to write again.
 */
void
wb_idb_database_run(
	struct wb_idb_database *database)
{
	struct wb_idb_checkpoint *run;
	enum wb_idb_result result;
	uint64_t now;
	int finished;

	/* Without a checkpoint only a change of version has something to do. */
	run = database->checkpoint;
	if (run == NULL) {
		if (database->upgrade != NULL)
			wb_idb_upgrade_run(database);
		return;
	}

	/* M is written again once its delay passed. */
	if (run->state == CHECKPOINT_AGAIN) {
		now = wb_idb_io_now_ms(database->io);
		if (now >= database->checkpoint_after)
			checkpoint_write(database);
		return;
	}
	if (run->state != CHECKPOINT_BUILDING)
		return;

	/* A few leaves more; the batch is closed when all are built or one failed. */
	finished = 0;
	result = wb_idb_builder_run(run->builder, CHECKPOINT_STEP_LEAVES, &finished);
	if (result == WB_IDB_OK && finished == 0)
		return;
	run->state = CHECKPOINT_LEAVES;
	if (result != WB_IDB_OK) {
		run->result = result;
		wb_idb_batch_cancel(run->batch);
	}
	wb_idb_batch_close(run->batch);
	run->batch = NULL;
}

/*
 * How long until the database has something to do by itself.
 */
uint32_t
wb_idb_database_wait_ms(
	const struct wb_idb_database *database)
{
	const struct wb_idb_checkpoint *run;
	uint64_t now;
	uint64_t quiet;
	size_t waiting;
	uint32_t delay;
	int pressed;

	/* A database in memory does nothing by itself. */
	if (database->io == NULL)
		return UINT32_MAX;
	now = wb_idb_io_now_ms(database->io);

	/* A build goes on as soon as the queue keeps up; M again after its delay. */
	run = database->checkpoint;
	if (run != NULL) {
		if (run->state == CHECKPOINT_BUILDING) {
			waiting = wb_idb_io_waiting(database->io);
			if (waiting > WB_IDB_BUILDER_WAITING_MAX)
				return UINT32_MAX;
			return 0;
		}
		if (run->state != CHECKPOINT_AGAIN)
			return UINT32_MAX;
		if (now >= database->checkpoint_after)
			return 0;
		return (uint32_t)(database->checkpoint_after - now);
	}

	/* A change of version builds, or writes the old M again. */
	if (database->upgrade != NULL) {
		delay = wb_idb_upgrade_wait_ms(database);
		return delay;
	}

	/* A checkpoint to start later: after the delay, or once quiet. */
	if (database->lost != 0 || database->removed != 0)
		return UINT32_MAX;
	pressed = database->pressed != 0 && database->log_count != 0;
	if (pressed == 0 && database->held == 0 && database->log_bytes < CHECKPOINT_QUIET_BYTES && database->log_count < CHECKPOINT_QUIET_COUNT)
		return UINT32_MAX;
	if (database->checkpoint_delay != 0 && now < database->checkpoint_after)
		return (uint32_t)(database->checkpoint_after - now);
	if (pressed != 0 || database->held != 0 || database->log_bytes >= CHECKPOINT_NOW_BYTES || database->log_count >= CHECKPOINT_NOW_COUNT)
		return 0;
	quiet = database->written_ms + CHECKPOINT_QUIET_MS;
	if (now >= quiet)
		return 0;
	return (uint32_t)(quiet - now);
}

/*
 * Whether a commit may wait for room.
 */
int
wb_idb_checkpoint_waitable(
	const struct wb_idb_database *database)
{
	/* One that runs makes room unless its M failed; a deleted database gets none. */
	if (database->lost != 0 || database->removed != 0)
		return 0;
	if (database->checkpoint != NULL)
		return database->checkpoint->placed == 0;

	/* One can start unless one was given up. */
	return database->checkpoint_delay == 0;
}

/*
 * Whether a checkpoint waits to write its M again.
 */
int
wb_idb_checkpoint_rewriting(
	const struct wb_idb_database *database)
{
	/* The one state that waits for a write of its own. */
	if (database->checkpoint == NULL)
		return 0;
	return database->checkpoint->state == CHECKPOINT_AGAIN;
}

/*
 * Writes the M of a checkpoint that waits, waiting for it.
 */
enum wb_idb_result
wb_idb_checkpoint_flush(
	struct wb_idb_database *database)
{
	struct wb_idb_checkpoint *run;
	struct wb_idb_name name;
	char text[WB_IDB_NAME_MAX];
	enum wb_idb_result result;
	int rewriting;

	/* Nothing waits. */
	rewriting = wb_idb_checkpoint_rewriting(database);
	if (rewriting == 0)
		return WB_IDB_OK;

	/* A deleted database takes no M any more. */
	if (database->removed != 0)
		return WB_IDB_FAILED;

	/* The same bytes again; a failure leaves it waiting as before. */
	run = database->checkpoint;
	name = database->name;
	name.kind = 'b';
	wb_idb_name_write(&name, text);
	result = wb_idb_io_write_now(database->io, text, run->record.data, run->record.length);
	if (result != WB_IDB_OK)
		return result;

	/* Succeeded: the new M is in use. */
	checkpoint_succeed(database);
	return WB_IDB_OK;
}

/*
 * Frees the checkpoint of a database that is freed.
 */
void
wb_idb_database_release_checkpoint(
	struct wb_idb_database *database)
{
	/*
	 * A batch on its way belongs to the layer below: a database that is busy
	 * is freed only when that layer is closed next, which runs no done.
	 */
	checkpoint_free(database);
}

/* Swaps the live table, which the frozen changes are taken from, for the empty one. */
static void
checkpoint_freeze(
	struct wb_idb_database *database)
{
	struct wb_idb_checkpoint *run;
	struct wb_idb_changes taken;

	/* The commits from here on go into the new live table. */
	run = database->checkpoint;
	taken = database->live;
	database->live = database->frozen;
	database->frozen = taken;
	database->is_frozen = 1;
	run->frozen = 1;

	/* The room wanted is being made. */
	database->pressed = 0;

	/* The log records the frozen changes come from. */
	run->bytes = database->log_bytes;
	run->count = database->log_count;
}

/* Makes the new manifest without its leaves: the log it starts after, the generators and the values. */
static enum wb_idb_result
checkpoint_prepare(
	struct wb_idb_database *database)
{
	struct wb_idb_checkpoint *run;
	struct wb_idb_manifest_store *store;
	struct wb_idb_store_changes *changes;
	enum wb_idb_result result;
	size_t i;
	int error;

	/* The shape stays as it is. */
	run = database->checkpoint;
	error = wb_idb_manifest_copy(&database->manifest, &run->next, 0);
	if (error == ENOMEM)
		return WB_IDB_NO_MEMORY;
	if (error != 0)
		return WB_IDB_FAILED;

	/* The log goes on after the last record applied, not one still being written. */
	run->next.log_start = database->log_number + 1U;
	run->next.log_before = database->log_checksum;

	/* Each store's generator and values. */
	for (i = 0; i < run->next.stores.count; i++) {
		store = wb_vector_at(&run->next.stores, i);
		changes = wb_idb_changes_find(&database->frozen, store->id);
		if (changes == NULL)
			continue;
		if (changes->next_key != 0)
			store->next_key = changes->next_key;
		result = wb_idb_checkpoint_values(store, &changes->values);
		if (result != WB_IDB_OK)
			return result;
	}

	/* Succeeded: only the leaves are missing. */
	return WB_IDB_OK;
}

/* Writes M once every leaf is on the disk. */
static void
checkpoint_leaves_done(
	void *context,
	enum wb_idb_result result)
{
	struct wb_idb_database *database;
	struct wb_idb_checkpoint *run;
	int error;

	/* A build that failed gives up, however the writes went. */
	database = context;
	run = database->checkpoint;
	if (run->result != WB_IDB_OK)
		result = run->result;
	if (result != WB_IDB_OK) {
		checkpoint_cancel(database, result);
		return;
	}

	/* The manifest of the new leaves. */
	run->next.next_leaf = database->next_leaf;
	run->next.next_value = database->next_value;
	run->next.generation = database->manifest.generation + 1U;
	error = wb_idb_manifest_write(&run->next, &run->record);
	if (error == EFBIG) {
		database->full = 1;
		checkpoint_cancel(database, WB_IDB_FULL);
		return;
	}
	if (error == 0)
		error = wb_idb_record_checksum(run->record.data, run->record.length, &run->checksum);
	if (error != 0) {
		result = WB_IDB_FAILED;
		if (error == ENOMEM)
			result = WB_IDB_NO_MEMORY;
		checkpoint_cancel(database, result);
		return;
	}

	/* The point where the checkpoint takes effect. */
	checkpoint_write(database);
}

/* Gives the bytes of the new M to the queue in a batch of its own. */
static void
checkpoint_write(
	struct wb_idb_database *database)
{
	struct wb_idb_checkpoint *run;
	struct wb_idb_batch *batch;
	struct wb_idb_name name;
	struct wb_buffer copy;
	char text[WB_IDB_NAME_MAX];
	enum wb_idb_result result;
	int error;

	/* A copy, since the same bytes may have to be written again. */
	run = database->checkpoint;

	/*
	 * A deleted database takes no M any more: the remove of its M was queued
	 * after every M already given, and none may follow it.
	 */
	if (database->removed != 0) {
		checkpoint_cancel(database, WB_IDB_FAILED);
		return;
	}
	run->state = CHECKPOINT_MANIFEST;
	wb_buffer_init(&copy);
	error = wb_buffer_append(&copy, run->record.data, run->record.length);
	result = WB_IDB_NO_MEMORY;
	if (error == 0)
		result = wb_idb_batch_open(database->io, checkpoint_manifest_done, database, &batch);

	/* Nothing was given: given up, or tried again when one may be on the disk. */
	if (result != WB_IDB_OK) {
		wb_buffer_release(&copy);
		if (run->placed != 0)
			checkpoint_again(database);
		else
			checkpoint_cancel(database, result);
		return;
	}

	/* The done says how it went. */
	name = database->name;
	name.kind = 'b';
	wb_idb_name_write(&name, text);
	result = wb_idb_batch_write(batch, text, &copy);
	if (result != WB_IDB_OK)
		wb_idb_batch_cancel(batch);
	wb_idb_batch_close(batch);
}

/* Takes the outcome of M. */
static void
checkpoint_manifest_done(
	void *context,
	enum wb_idb_result result)
{
	struct wb_idb_database *database;
	struct wb_idb_checkpoint *run;
	struct wb_idb_name name;
	char text[WB_IDB_NAME_MAX];
	int placed;

	/* The new M is in use. */
	database = context;
	run = database->checkpoint;
	if (result == WB_IDB_OK) {
		checkpoint_succeed(database);
		return;
	}

	/* The old M still there: nothing happened. */
	if (run->placed == 0) {
		name = database->name;
		name.kind = 'b';
		wb_idb_name_write(&name, text);
		placed = wb_idb_io_placed(database->io, text, 1, database->manifest_checksum);
		if (placed == 0) {
			checkpoint_cancel(database, result);
			return;
		}
		run->placed = 1;
	}

	/* The new one may be on the disk: it is written again, nothing is removed. */
	checkpoint_again(database);
}

/* Waits to write M again; the commits that wait for room have none coming. */
static void
checkpoint_again(
	struct wb_idb_database *database)
{
	checkpoint_delay(database);
	database->checkpoint->state = CHECKPOINT_AGAIN;
	wb_idb_database_commit_next(database);
}

/* Puts the new M in use and removes what only the old one named. */
static void
checkpoint_succeed(
	struct wb_idb_database *database)
{
	struct wb_idb_checkpoint *run;
	struct wb_idb_manifest old;
	struct wb_idb_changes *sets[1];
	uint64_t number;

	/* The manifest in memory changes with the one on the disk. */
	run = database->checkpoint;
	old = database->manifest;
	database->manifest = run->next;
	wb_idb_manifest_init(&run->next);
	database->manifest_checksum = run->checksum;

	/* The old leaves, the values no longer named and the log it covers. */
	sets[0] = &database->frozen;
	wb_idb_database_forget(database, &old, sets, 1);
	for (number = old.log_start; number < database->manifest.log_start; number++)
		checkpoint_remove(database, 'a', number, 0);
	wb_idb_manifest_release(&old);

	/* The frozen changes are in the leaves. */
	checkpoint_empty(&database->frozen);
	database->is_frozen = 0;
	database->log_bytes -= run->bytes;
	database->log_count -= run->count;
	database->full = 0;
	database->checkpoint_delay = 0;
	database->checkpoint_after = 0;
	checkpoint_free(database);

	/* The commits that waited may go now. */
	wb_idb_database_commit_next(database);
}

/* Gives a checkpoint up: the leaves it wrote go, and the frozen changes go back under the live ones. */
static void
checkpoint_cancel(
	struct wb_idb_database *database,
	enum wb_idb_result result)
{
	struct wb_idb_checkpoint *run;
	struct wb_idb_changes taken;

	/* The new leaves are named by nothing. */
	run = database->checkpoint;
	wb_idb_builder_remove(run->builder);

	/* The live changes onto the frozen ones, which become the live table again. */
	if (run->frozen != 0) {
		wb_idb_changes_merge(&database->frozen, &database->live);
		taken = database->live;
		database->live = database->frozen;
		database->frozen = taken;
		database->is_frozen = 0;
	}

	/* A damaged leaf loses the database. */
	if (result == WB_IDB_LOST)
		database->lost = 1;
	checkpoint_delay(database);
	checkpoint_free(database);

	/* The commits that waited for room are told. */
	wb_idb_database_commit_next(database);
}

/* Puts off the next checkpoint, twice as long as before. */
static void
checkpoint_delay(
	struct wb_idb_database *database)
{
	uint32_t delay;

	/* 30 seconds first, 10 minutes at most. */
	delay = CHECKPOINT_DELAY_MS;
	if (database->checkpoint_delay != 0)
		delay = database->checkpoint_delay * 2U;
	if (delay > CHECKPOINT_DELAY_MAX_MS)
		delay = CHECKPOINT_DELAY_MAX_MS;
	database->checkpoint_delay = delay;
	database->checkpoint_after = wb_idb_io_now_ms(database->io) + delay;
}

/* Frees the checkpoint. */
static void
checkpoint_free(
	struct wb_idb_database *database)
{
	struct wb_idb_checkpoint *run;

	/* None runs. */
	run = database->checkpoint;
	if (run == NULL)
		return;

	/* The builder, the manifest it made and the bytes of M. */
	wb_idb_builder_free(run->builder);
	wb_idb_manifest_release(&run->next);
	wb_buffer_release(&run->record);
	free(run);
	database->checkpoint = NULL;
}

/* Empties a set of changes without any allocation. */
static void
checkpoint_empty(
	struct wb_idb_changes *changes)
{
	struct wb_idb_store_changes *store;
	struct wb_idb_index_changes *index;
	size_t i;
	size_t n;

	/* Every tree and value of every store. */
	for (i = 0; i < changes->stores.count; i++) {
		store = wb_vector_at(&changes->stores, i);
		wb_idb_table_release(&store->data.table);
		wb_idb_table_release(&store->back.table);
		wb_idb_table_release(&store->values.table);
		store->data.cleared = 0;
		store->data.difference = 0;
		store->back.cleared = 0;
		store->back.difference = 0;
		store->values.cleared = 0;
		store->next_key = 0;
		for (n = 0; n < store->indexes.count; n++) {
			index = wb_vector_at(&store->indexes, n);
			wb_idb_table_release(&index->layer.table);
			index->layer.cleared = 0;
			index->layer.difference = 0;
		}
	}
}

/* Removes one record of the database. */
static void
checkpoint_remove(
	struct wb_idb_database *database,
	char kind,
	uint64_t number,
	uint64_t part)
{
	struct wb_idb_name name;
	char text[WB_IDB_NAME_MAX];

	/* The database's name with the kind. */
	name = database->name;
	name.kind = kind;
	name.number = number;
	name.part = part;
	wb_idb_name_write(&name, text);
	wb_idb_io_remove(database->io, text);
}
