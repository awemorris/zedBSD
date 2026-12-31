/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One tree of an IndexedDB database as a reader sees it: the leaves D on the
 * disk under layers of changes held in memory, read as one ordered tree.
 *
 * A layer is a table of changes and a mark that the tree below was emptied.
 * A change puts a key or takes it away, and says whether the key was there
 * below the layer (below an emptied layer nothing is).  From that the number
 * of items of the tree is known without reading a leaf:
 *
 *	the items of the leaves (none when a layer emptied them)
 *	plus the differences of that layer and of the layers above it
 *
 * The difference of a layer is its puts of keys that were not there below,
 * less its removes.  A remove of a key that is not there below is never
 * held, so the numbers stay right.
 *
 * Of two layers that hold a key the upper one answers.  wb_idb_layer_merge
 * puts an upper layer onto a lower one without any allocation.
 *
 * The leaves are read through a cache that keeps the leaf records and the
 * opened leaves, the ones used last, up to a limit of bytes.  A leaf record
 * is never written again, so a number is one content for good.  A leaf
 * that is not what the manifest says about it means the database is lost.
 *
 * Every function is called from the one thread of the engine; there is no
 * lock here.  A function that gives WB_IDB_NO_MEMORY has changed nothing.
 */

#ifndef KEILAND_BROWSER_STORAGE_INDEXED_TREE_H
#define KEILAND_BROWSER_STORAGE_INDEXED_TREE_H

#include "base/base.h"
#include "storage/indexed-disk.h"
#include "storage/indexed-io.h"
#include "storage/indexed-manifest.h"
#include "storage/indexed-table.h"

#include <stddef.h>
#include <stdint.h>

/* The bytes of leaf records and opened leaves a cache keeps in the engine. */
#define WB_IDB_LEAF_CACHE_BYTES	(32UL * 1024UL * 1024UL)

/* The most layers over the leaves: a transaction's, the table and the frozen table. */
#define WB_IDB_TREE_LAYERS	3U

/*
 * One change of a layer: the region of an entry of its table, whose key is
 * the key of the tree.  The original key and the payload lie in the same
 * block, after this structure.  put is 0 for a remove.  existed tells that
 * the key was there below the layer.  outside, inject, value_number,
 * value_length and value_hash are those of a leaf item.
 */
struct wb_idb_change {
	int put;
	int existed;
	int inject;
	int outside;
	const unsigned char *original;
	size_t original_length;
	const unsigned char *payload;
	size_t payload_length;
	uint64_t value_number;
	uint64_t value_length;
	uint64_t value_hash;
};

/*
 * One layer of changes.  An empty layer is all zeros with its table started
 * by wb_idb_table_init; wb_idb_table_release frees its changes.
 */
struct wb_idb_layer {
	struct wb_idb_table table;	/* entries whose region is a struct wb_idb_change */
	int cleared;			/* what lies below is emptied */
	int64_t difference;		/* the puts of new keys less the removes */
};

/* One leaf record in a cache (indexed-tree.c). */
struct wb_idb_leaf_slot;

/*
 * The leaf records and opened leaves the reads of one engine share, the ones
 * used last kept up to limit bytes.  bytes counts the records, the tables of
 * the opened leaves and the entries.  The caller only reads the members.
 */
struct wb_idb_leaf_cache {
	struct wb_idb_io *io;
	size_t limit;
	size_t bytes;
	struct wb_idb_table names;	/* by the name of the record; the region is a struct wb_idb_leaf_slot */
	struct wb_idb_leaf_slot *newest;
	struct wb_idb_leaf_slot *oldest;
};

/*
 * What one reader of one tree sees: the leaves the manifest lists and the
 * layers over them, the top one first and NULL for none.  Everything is
 * borrowed and must outlive the reads.
 */
struct wb_idb_tree {
	struct wb_idb_leaf_cache *cache;
	const char *prefix;		/* "d-H-K-db-", the names of the database's leaves */
	struct wb_idb_leaf_id id;	/* the store, the tree and the index of the leaves; number is not used */
	const struct wb_idb_manifest_tree *leaves;
	struct wb_idb_layer *layers[WB_IDB_TREE_LAYERS];
};

/*
 * One item of a tree, copied for the caller.  It starts as all zeros, and
 * wb_idb_seen_release frees it.  has_original tells that original holds a key
 * that keeps a -0.  The rest is that of a leaf item.
 */
struct wb_idb_seen {
	struct wb_buffer key;
	struct wb_buffer original;
	struct wb_buffer payload;
	int has_original;
	int inject;
	int outside;
	uint64_t value_number;
	uint64_t value_length;
	uint64_t value_hash;
};

/*
 * A range of keys of a tree.  A NULL bound is no bound; a bound's own key is
 * in the range when its including is not 0.  Keys are compared as
 * wb_idb_key_compare does, so the bounds of an index tree are bounds of the
 * whole keys (the index key and the primary key).
 */
struct wb_idb_range {
	const unsigned char *lower;
	size_t lower_length;
	int lower_including;
	const unsigned char *upper;
	size_t upper_length;
	int upper_including;
};

/*
 * Makes a cache of the leaves read through io, keeping up to limit bytes.
 * The leaf used last is kept even when it is larger than limit, so a limit
 * of 0 keeps that one only.  Returns WB_IDB_OK, WB_IDB_NO_MEMORY or
 * WB_IDB_FAILED (a missing argument).
 */
int wb_idb_leaf_cache_open(struct wb_idb_io *io, size_t limit, struct wb_idb_leaf_cache **cache);

/* Frees a cache and what it holds; NULL does nothing. */
void wb_idb_leaf_cache_close(struct wb_idb_leaf_cache *cache);

/*
 * Makes a change for the item's key in a new entry of layer, holding copies of
 * the key, the original key and the payload (a put only).  It is not put into
 * the layer: wb_idb_layer_set does that.  Returns WB_IDB_OK,
 * WB_IDB_NO_MEMORY or WB_IDB_FAILED (a missing argument).
 */
int wb_idb_layer_new_change(struct wb_idb_layer *layer, const struct wb_idb_leaf_item *item, int put, int existed, struct wb_idb_entry **entry);

/*
 * Puts a change into a layer in the place of one of the same key, keeping
 * whether that one's key was there below.  A remove of a key that was not
 * there below leaves no change.  The entry belongs to the layer afterwards
 * (it may be freed).  Never allocates.
 */
void wb_idb_layer_set(struct wb_idb_layer *layer, struct wb_idb_entry *entry);

/* Empties a layer and marks that nothing below it is there. */
void wb_idb_layer_clear(struct wb_idb_layer *layer);

/*
 * Puts the changes of upper onto lower, the layer under it, and leaves upper
 * empty and unmarked.  Never allocates.
 */
void wb_idb_layer_merge(struct wb_idb_layer *lower, struct wb_idb_layer *upper);

/*
 * Gives the change of the first key at key (past 0) or past it over the
 * layers, the top one first and NULL ones skipped; a NULL key is before every
 * key.  Removes are given too.  Of a key in several layers the upper one's
 * change is given, and nothing from below a layer that is marked emptied.
 * Returns NULL when there is none.
 */
struct wb_idb_entry *wb_idb_layers_from(struct wb_idb_layer *const *layers, size_t count, const unsigned char *key, size_t length, int past);

/*
 * Copies the item of key into seen.  *present is 0 when there is none, and
 * then seen is not to be read.  Returns WB_IDB_OK, WB_IDB_NO_MEMORY,
 * WB_IDB_UNREADABLE (a leaf cannot be read now) or WB_IDB_LOST.
 */
enum wb_idb_result wb_idb_tree_find(const struct wb_idb_tree *tree, const unsigned char *key, size_t length, struct wb_idb_seen *seen, int *present);

/*
 * Copies into seen the item next after key (backward 0) or before it, or the
 * item of key itself when including and there is one.  A NULL key starts at
 * the end the walk begins from: the first item forward, the last backward.
 * key may lie in seen.  *present and the answers are those of
 * wb_idb_tree_find.
 */
enum wb_idb_result wb_idb_tree_step(const struct wb_idb_tree *tree, const unsigned char *key, size_t length, int backward, int including, struct wb_idb_seen *seen, int *present);

/* Gives the number of items of a tree; it reads nothing. */
uint64_t wb_idb_tree_count(const struct wb_idb_tree *tree);

/* Counts the items in a range, reading at most the leaves at its two ends; answers as wb_idb_tree_find. */
enum wb_idb_result wb_idb_tree_count_range(const struct wb_idb_tree *tree, const struct wb_idb_range *range, uint64_t *count);

/*
 * Appends to out the bytes of a value that lies in V records (seen->outside),
 * checked part by part and by the hash of them all.  Returns WB_IDB_OK,
 * WB_IDB_NO_MEMORY, WB_IDB_UNREADABLE (a part cannot be read now or is of a
 * newer version, or the length is out of bounds), WB_IDB_LOST (only when a
 * part is certainly gone, damaged or given up, or the hash is not the
 * value's) or WB_IDB_FAILED (the value does not lie outside); out is as it
 * was on failure.  The reader of a value of the data tree takes LOST as
 * unreadable; the reader of one of the back tree takes it as it is.
 */
enum wb_idb_result wb_idb_tree_value(const struct wb_idb_tree *tree, const struct wb_idb_seen *seen, struct wb_buffer *out);

/* Frees what a seen item holds and leaves it all zeros. */
void wb_idb_seen_release(struct wb_idb_seen *seen);

#endif
