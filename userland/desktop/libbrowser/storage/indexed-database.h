/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One open IndexedDB database in memory: its manifest, the changes of its log
 * records and of the commits since (the live table, and the frozen one while a
 * checkpoint writes it), and the numbers the next records take.
 *
 * Opening reads the manifest M, then applies the log records L from the first
 * one the manifest names, a commit at a time: the records of one commit are
 * gathered apart and put onto the live table when the one that ends it has
 * been read.  The chain ends at a record that is absent, damaged, of another
 * database or does not follow the one before it, or at a change of an object
 * store or index the manifest does not have; what comes after it can never be
 * applied and is removed at once.  A record that cannot be read now stops the
 * open before anything is written or removed, and so does a lack of memory;
 * a record that was given up makes the database lost, and nothing is removed
 * on its account.
 *
 * Records no state of the database can use are removed once something was
 * written: log records before the first one of the manifest, leaves the
 * manifest does not list, and values neither the manifest nor the log applied
 * names.  A value the log says is dropped stays until a checkpoint removes it.
 *
 * Every function is called from the one thread of the engine; there is no
 * lock here.
 */

#ifndef KEILAND_BROWSER_STORAGE_INDEXED_DATABASE_H
#define KEILAND_BROWSER_STORAGE_INDEXED_DATABASE_H

#include "base/base.h"
#include "storage/indexed-io.h"
#include "storage/indexed-manifest.h"
#include "storage/indexed-name.h"
#include "storage/indexed-table.h"
#include "storage/indexed-tree.h"

#include <stddef.h>
#include <stdint.h>

/*
 * The values V a set of changes made or dropped, by number (eight bytes, big
 * endian, so that the table is in the order of the numbers).  cleared tells
 * that every value of the store below these changes is dropped.
 */
struct wb_idb_values {
	struct wb_idb_table table;	/* entries whose region is a struct wb_idb_value_mark */
	int cleared;
};

/*
 * What the changes say of one value: added (with its length) by them, or
 * dropped by them.  A value both added and dropped stays listed, since its
 * records are on the disk and are removed later.
 */
struct wb_idb_value_mark {
	uint64_t length;
	int added;
	int dropped;
};

/* The changes of one index of an object store. */
struct wb_idb_index_changes {
	uint32_t id;
	struct wb_idb_layer layer;
};

/*
 * The changes of one object store: its data and back trees, its indexes, the
 * next generated key (0 when not changed) and its values.
 */
struct wb_idb_store_changes {
	uint32_t id;
	struct wb_idb_layer data;
	struct wb_idb_layer back;
	struct wb_vector indexes;	/* struct wb_idb_index_changes, as the manifest lists them */
	uint64_t next_key;
	struct wb_idb_values values;
};

/* One set of changes: the live table, the frozen one or a transaction's. */
struct wb_idb_changes {
	struct wb_vector stores;	/* struct wb_idb_store_changes, as the manifest lists them */
};

struct wb_idb_checkpoint;
struct wb_idb_room;
struct wb_idb_transaction;
struct wb_idb_upgrade;

/* Where the writer of the log records of a commit is in the changes of its group. */
struct wb_idb_commit_cursor {
	struct wb_idb_transaction *transaction;	/* NULL: past the end */
	size_t store;				/* of its changes */
	unsigned part;				/* of the store's changes (storage/indexed-commit.c) */
	size_t index;				/* of the store's indexes */
	struct wb_idb_entry *entry;		/* the next of a table */
};

/*
 * The commits of one database (storage/indexed-commit.c).  One log record of
 * a database is written at a time, and the transactions that wait then are
 * written together as the next group.  Every list runs through the next
 * member of its transactions.
 */
struct wb_idb_commits {
	struct wb_idb_transaction *waiting;	/* committed, in the order of the commits */
	struct wb_idb_transaction *writing;	/* the group whose records are written */
	struct wb_idb_transaction *discarded;	/* aborted, waiting for their V records' batch */
	struct wb_idb_transaction *orphans;	/* failed: their V stay until a later record */
	int failed_log;				/* a log record that failed may be on the disk */
	struct wb_idb_commit_cursor cursor;
	uint64_t number;			/* of the record being written */
	uint64_t checksum;			/* of the record being written */
	size_t length;				/* of the record being written */
	size_t bytes;				/* of the records of the group written */
	unsigned records;			/* of the group written */
	enum wb_idb_result result;		/* of giving the record to the queue */
};

/* One open database. */
struct wb_idb_database {
	struct wb_idb_io *io;			/* NULL: memory only */
	struct wb_idb_leaf_cache *cache;
	struct wb_idb_name name;		/* h, k, database */
	char leaf_prefix[WB_IDB_NAME_MAX];	/* the beginning of the names of its leaves */
	struct wb_idb_manifest manifest;
	uint64_t manifest_checksum;
	struct wb_idb_changes live;
	struct wb_idb_changes frozen;
	int is_frozen;
	uint64_t log_number;			/* the last log record applied */
	uint64_t log_checksum;
	uint64_t next_leaf;
	uint64_t next_value;
	size_t log_bytes;			/* of the log records applied since the manifest */
	unsigned log_count;
	unsigned logs_dropped;			/* log records the open removed, for the console */
	int lost;
	int removed;				/* deleted (storage/indexed-site.c): no M of it is written again */
	struct wb_idb_commits commits;
	struct wb_idb_checkpoint *checkpoint;	/* NULL while none runs (storage/indexed-checkpoint.c) */
	uint64_t checkpoint_after;		/* no checkpoint before, after one failed */
	uint32_t checkpoint_delay;		/* 0 after a checkpoint that succeeded */
	uint64_t written_ms;			/* of the last commit */
	int full;				/* the manifest would be too large for new items */
	int held;				/* a commit waits for room in the tables */
	struct wb_idb_upgrade *upgrade;		/* NULL while the version does not change (storage/indexed-upgrade.c) */
	struct wb_idb_room *room;		/* of its site, NULL: no limit */
	uint64_t counted;			/* of the database's bytes in the room's settled ones */
	int pressed;				/* room is wanted: the next checkpoint does not wait */
};

/*
 * Makes the empty changes of every object store and index of a manifest; seed
 * is the state the levels of their tables come from.  Returns WB_IDB_OK,
 * WB_IDB_NO_MEMORY or WB_IDB_FAILED (a missing argument); on failure changes
 * holds nothing.
 */
int wb_idb_changes_init(struct wb_idb_changes *changes, const struct wb_idb_manifest *manifest, uint64_t seed);

/* Frees what a set of changes holds and leaves it empty. */
void wb_idb_changes_release(struct wb_idb_changes *changes);

/*
 * The change of the shape of a set of changes, for a change of version.  A
 * store added at the end gets empty changes of its trees, an index added to a
 * store's changes an empty layer.  wb_idb_changes_take_store moves the
 * changes of a store to the end of into, keeping only its values (the trees
 * are emptied); into must have room for it (wb_vector_reserve of its stores).
 * Adding returns WB_IDB_OK or WB_IDB_NO_MEMORY and on failure changes nothing.
 */
int wb_idb_changes_add_store(struct wb_idb_changes *changes, const struct wb_idb_manifest_store *store, uint64_t seed);
void wb_idb_changes_take_store(struct wb_idb_changes *changes, uint32_t store, struct wb_idb_changes *into);
int wb_idb_changes_add_index(struct wb_idb_store_changes *changes, uint32_t index, uint64_t seed);
void wb_idb_changes_remove_index(struct wb_idb_store_changes *changes, uint32_t index);

/*
 * Puts the changes of upper onto lower, the set under it, made from the same
 * manifest, and leaves upper empty.  Never allocates.
 */
void wb_idb_changes_merge(struct wb_idb_changes *lower, struct wb_idb_changes *upper);

/* Gives the bytes the tables of a set of changes take. */
size_t wb_idb_changes_bytes(const struct wb_idb_changes *changes);

/* Gives the changes of a store, NULL when the set has none of that id. */
struct wb_idb_store_changes *wb_idb_changes_find(struct wb_idb_changes *changes, uint32_t store);

/* Gives the mark of a value, making an empty one when there is none; NULL without memory. */
struct wb_idb_value_mark *wb_idb_values_mark(struct wb_idb_values *values, uint64_t number);

/* Gives the number of a value of an entry of a table of values. */
uint64_t wb_idb_values_number(const struct wb_idb_entry *entry);

/*
 * Tells whether a database must stay in memory: a commit or an abort of it is
 * not finished, or a log record that failed may be on the disk, or values of
 * a failed commit still wait to be removed, or a checkpoint runs, or its
 * version changes (the old manifest may still have to be written again).
 */
int wb_idb_database_busy(const struct wb_idb_database *database);

/*
 * Starts the next group of commits when one is ready and there is room, and
 * goes on with a change of version that waits for the checkpoint; the
 * checkpoint calls it when it ends or waits.
 */
void wb_idb_database_commit_next(struct wb_idb_database *database);

/* Frees the transactions of the database that are still committing or aborting; no done runs. */
void wb_idb_database_release_commits(struct wb_idb_database *database);

/*
 * Opens the database the name (h, k and database) tells of the storage key
 * site, whose name is title.  *present is 1 and *database is the database when
 * it is there; *present is 0 and *database is NULL when there is none, or on
 * failure.  cache must outlive the database.  Returns WB_IDB_OK,
 * WB_IDB_NO_MEMORY or WB_IDB_STOPPED (nothing was written or removed),
 * WB_IDB_LOST (it is damaged and has to be set aside) or WB_IDB_FAILED (a
 * missing argument).
 */
enum wb_idb_result wb_idb_database_open(struct wb_idb_io *io, struct wb_idb_leaf_cache *cache, const struct wb_idb_name *name, const struct wb_buffer *site, const struct wb_units *title, struct wb_idb_database **database, int *present);

/* Frees a database; NULL does nothing. */
void wb_idb_database_free(struct wb_idb_database *database);

/*
 * Gives the bytes a database takes: on disk the leaves and values its
 * manifest names, the log records applied since and the values the live and
 * frozen tables added and did not drop; in memory only its live table.  The
 * values of commits not finished yet are not in it.
 */
uint64_t wb_idb_database_used(const struct wb_idb_database *database);

/*
 * Counts the database's bytes again and takes the difference into its room's
 * settled ones; a database with no room is left alone.
 */
void wb_idb_database_recount(struct wb_idb_database *database);

/*
 * Fills out with what a reader of one tree sees: the changes of own (NULL for
 * none) over the live table, over the frozen one when there is one, over the
 * leaves of the manifest.  A store or index the manifest does not have gives an
 * empty tree.  out borrows the database and own.
 */
void wb_idb_database_tree(struct wb_idb_database *database, struct wb_idb_changes *own, uint32_t store, uint32_t tree, uint32_t index, struct wb_idb_tree *out);

#endif
