/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The manifest record M of IndexedDB: the whole frame of one database, namely
 * its object stores and indexes, the leaves of every tree and the large values
 * alive.  Replacing M is the point where a checkpoint or a change of version
 * takes effect: what M does not list is removed later, so a manifest read
 * wrongly loses data.
 *
 * An M record is the header of storage/indexed-disk.h (kind 'M', version 1)
 * and this body, all integers little-endian; a varint, a run and a text are
 * those of storage/indexed-bytes.h:
 *
 *	0	K, the mark of the catalogue the database belongs to, 8 bytes
 *	8	when K was made, 8 bytes
 *	16	database number, 8 bytes, 1 or more
 *	24	generation, 8 bytes
 *	32	version of the database, 8 bytes, 1 or more
 *	40	number of the first log record, 8 bytes, 1 or more
 *	48	the value before that the first log record holds, 8 bytes
 *	56	number of the next leaf D, 8 bytes, 1 or more
 *	64	number of the next value V, 8 bytes, 1 or more
 *	72	id of the next object store, 4 bytes, 1 or more
 *	76	id of the next index, 4 bytes, 1 or more
 *	80	number of object stores, 4 bytes
 *	84	zero, 4 bytes
 *	88	the storage key (run, not empty), then the database's name (text)
 *
 * then the object stores in ascending order of their ids.  One store:
 *
 *	id (varint, 1 or more, below the next one), mark (1 byte: bit 0 it makes
 *	its own keys; no other bit), the next generated key (varint, 1 to
 *	2^53+1; 1 when it makes none), name (text), key path,
 *	number of values V (varint), for each the difference from the value before
 *	(varint, 1 or more; the first from 0) and its length (varint, 1 or more),
 *	number of indexes (varint), the data tree, the back tree, then the indexes
 *	in ascending order of their ids, each an id (varint, 1 or more, below the
 *	next one), a mark (1 byte: bit 0 unique, bit 1 multiEntry; no other bit),
 *	name (text), key path and tree.
 *
 * A key path is one byte: 0 none (not for an index), 1 one path followed by a
 * text, 2 a list followed by their number (varint, 1 or more) and that many
 * texts.  A list and multiEntry never go together.
 *
 * A tree is the number of its leaves (varint), then for each leaf its number
 * (varint, 1 or more, below the next one), the length of its whole D record
 * with the header (varint, 33 to 64 MiB), the checksum of that record (8), how
 * many items it holds (varint, 1 or more) and the key that separates it from
 * the leaf before (run: empty for the first leaf, after it not empty and in
 * ascending order, at most 2 MiB).
 *
 * No two leaves, values or indexes of a database share a number, whatever
 * store or tree they belong to; no two stores share a name, and no two indexes
 * of a store.  Nothing follows the last store.
 *
 * The version of M goes up with any change to what it holds or how it is read:
 * a mark, a kind of key path, a rule, a range, a field.  A forgotten version
 * would make an older engine read the record as damaged, and not as written by
 * a newer one.  A writer writes the smallest version that holds what it uses,
 * so that a site which uses nothing new still opens with an older engine.
 * Version 1 stays readable.
 *
 * A writer refuses a manifest whose record would pass WB_IDB_MANIFEST_FULL
 * (48 MiB), which keeps room below the 64 MiB a reader takes.
 *
 * Everything here is pure C over base/ and libc: no threads, no clocks, no
 * global state.  Readers trust nothing: every length and count is checked
 * against the bytes that remain before memory is taken.
 */

#ifndef KEILAND_BROWSER_STORAGE_INDEXED_MANIFEST_H
#define KEILAND_BROWSER_STORAGE_INDEXED_MANIFEST_H

#include "base/base.h"

#include <stddef.h>
#include <stdint.h>

/* The largest M record a writer makes; a database past it is full. */
#define WB_IDB_MANIFEST_FULL	(48UL * 1024UL * 1024UL)

/* The kinds of key path, the values of their byte. */
enum wb_idb_manifest_path_kind {
	WB_IDB_PATH_NONE,
	WB_IDB_PATH_ONE,
	WB_IDB_PATH_SEQUENCE
};

/* One leaf D a tree has, as the manifest lists it. */
struct wb_idb_manifest_leaf {
	uint64_t number;
	uint64_t length;
	uint64_t checksum;
	uint64_t items;
	struct wb_buffer from;		/* the key separating it from the leaf before */
};

/* The leaves of one tree, in the order of their keys. */
struct wb_idb_manifest_tree {
	struct wb_vector leaves;	/* struct wb_idb_manifest_leaf */
};

/* A key path: none, one string or a list of strings. */
struct wb_idb_manifest_path {
	int kind;
	struct wb_vector strings;	/* struct wb_units */
};

/* One index of an object store and the leaves of its tree. */
struct wb_idb_manifest_index {
	uint32_t id;
	int unique;
	int multi_entry;
	struct wb_units name;
	struct wb_idb_manifest_path path;
	struct wb_idb_manifest_tree tree;
};

/* One value of V records that is alive. */
struct wb_idb_manifest_value {
	uint64_t number;
	uint64_t length;
};

/* One object store: its shape, the values alive, its indexes and its two trees. */
struct wb_idb_manifest_store {
	uint32_t id;
	int auto_increment;
	uint64_t next_key;
	struct wb_units name;
	struct wb_idb_manifest_path path;
	struct wb_vector values;	/* struct wb_idb_manifest_value, by number */
	struct wb_vector indexes;	/* struct wb_idb_manifest_index, by id */
	struct wb_idb_manifest_tree data;
	struct wb_idb_manifest_tree back;
};

/* The frame of one database, as held in memory; it owns all it holds. */
struct wb_idb_manifest {
	struct wb_buffer site;
	struct wb_units name;
	uint64_t k;
	uint64_t made;
	uint64_t number;
	uint64_t generation;
	uint64_t version;
	uint64_t log_start;
	uint64_t log_before;
	uint64_t next_leaf;
	uint64_t next_value;
	uint32_t next_store;
	uint32_t next_index;
	struct wb_vector stores;	/* struct wb_idb_manifest_store, by id */
};

/* Makes an empty manifest; release frees what it holds and leaves it empty. */
void wb_idb_manifest_init(struct wb_idb_manifest *manifest);
void wb_idb_manifest_release(struct wb_idb_manifest *manifest);

/*
 * Appends the M record of a manifest.  Returns 0, EINVAL (a manifest the
 * reader would refuse), EFBIG (the record would pass WB_IDB_MANIFEST_FULL) or
 * ENOMEM; on failure out's length is unchanged.
 */
int wb_idb_manifest_write(const struct wb_idb_manifest *manifest, struct wb_buffer *out);

/*
 * Reads an M record into an initialized manifest, whose contents it frees
 * first.  Returns 0, EINVAL (damaged), ENOTSUP (a version not known here) or
 * ENOMEM; on failure the manifest is left empty.
 */
int wb_idb_manifest_read(const unsigned char *bytes, size_t length, struct wb_idb_manifest *manifest);

/*
 * Copies a manifest into another initialized one, whose contents it frees
 * first; without leaves, every tree of the copy is empty.  Returns 0, EINVAL
 * or ENOMEM; on failure the copy is left empty.
 */
int wb_idb_manifest_copy(const struct wb_idb_manifest *from, struct wb_idb_manifest *to, int with_leaves);

/* Gives the object store of an id, or NULL; the pointer holds until a store is added or removed. */
struct wb_idb_manifest_store *wb_idb_manifest_find_store(const struct wb_idb_manifest *manifest, uint32_t id);

/* Gives the index of an id in a store, or NULL; the pointer holds until an index is added or removed. */
struct wb_idb_manifest_index *wb_idb_manifest_find_index(const struct wb_idb_manifest_store *store, uint32_t id);

/*
 * The change of a shape, for a change of version.  A new store has no index
 * and no leaf, a new index no leaf; the name and the key path are copied, and
 * the id is larger than every one there.  The add functions return 0, EINVAL
 * (a missing argument, or a key path the manifest would refuse) or ENOMEM,
 * and on failure change nothing; removing an id that is not there does
 * nothing.
 */
int wb_idb_manifest_add_store(struct wb_idb_manifest *manifest, uint32_t id, const struct wb_units *name, int auto_increment, const struct wb_idb_manifest_path *path);
void wb_idb_manifest_remove_store(struct wb_idb_manifest *manifest, uint32_t id);
int wb_idb_manifest_add_index(struct wb_idb_manifest_store *store, uint32_t id, const struct wb_units *name, int unique, int multi_entry, const struct wb_idb_manifest_path *path);
void wb_idb_manifest_remove_index(struct wb_idb_manifest_store *store, uint32_t id);

#endif
