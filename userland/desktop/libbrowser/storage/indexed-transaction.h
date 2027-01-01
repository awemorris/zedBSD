/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A transaction of one IndexedDB database: the puts, deletes and clears it
 * made, held apart in memory until it commits.
 *
 * A request (one put, delete or clear) happens whole or not at all: every
 * change of it is made first and only then put into the layers of the
 * transaction, which cannot fail.  A value or a list of index keys longer
 * than WB_IDB_PAYLOAD_INSIDE_MAX goes to V records at once, in a batch of the
 * transaction; a transaction of a database in memory only keeps them in the
 * layers.
 *
 * A commit writes the changes to the log (storage/indexed-commit.c) and only
 * then puts them onto the live table, so that what was told complete survives
 * a power cut and what was told aborted is never seen again by this run of
 * the program.  The done of a commit comes from wb_idb_io_pump, or from the
 * commit itself when there is nothing to write.
 *
 * The order of the transactions is the caller's to keep: while one that writes
 * an object store is not yet told, no other whose scope has that store is
 * opened.  Nothing here checks it, and a second writer of a store would not
 * see what the first is committing.
 *
 * Every function is called from the one thread of the engine; there is no
 * lock here.
 */

#ifndef KEILAND_BROWSER_STORAGE_INDEXED_TRANSACTION_H
#define KEILAND_BROWSER_STORAGE_INDEXED_TRANSACTION_H

#include "base/base.h"
#include "storage/indexed-database.h"

#include <stddef.h>
#include <stdint.h>

/* The most bytes the changes of one transaction take; more is a full storage. */
#define WB_IDB_TRANSACTION_BYTES_MAX	(256UL * 1024UL * 1024UL)

/*
 * One put: the key (and the key with its -0 kept, NULL when it has none), the
 * serialized value, whether the key is to be put into the value at the store's
 * key path (a generated key) and whether this is an add, which refuses a key
 * that is there.
 */
struct wb_idb_put {
	uint32_t store;
	const unsigned char *key;
	size_t key_length;
	const unsigned char *original;
	size_t original_length;
	const unsigned char *value;
	size_t length;
	int inject;
	int add;
};

/*
 * One transaction.  It is open until it is committed or aborted; after that it
 * belongs to the commit (storage/indexed-commit.c), which frees it.  The
 * caller only reads database and write.
 */
struct wb_idb_transaction {
	struct wb_idb_database *database;
	struct wb_idb_changes changes;		/* empty and never used when not write */
	int write;
	struct wb_idb_upgrade *upgrade;		/* NULL unless it changes the version (storage/indexed-upgrade.c) */
	struct wb_idb_batch *batch;		/* its V records; NULL when not write or in memory only */
	enum wb_idb_result values_result;	/* of those V records */
	int values_done;			/* the V records were written or failed */
	int discard;				/* aborted or nothing to write: freed when the batch ends */
	void (*done)(void *context, enum wb_idb_result result);
	void *context;
	struct wb_idb_transaction *next;	/* in one of the lists of the database */
	uint64_t taken;				/* the bytes open in the room for it (storage/indexed-room.h) */
	int shrinks;				/* a delete or a clear happened in it */
};

/*
 * Opens a transaction of an open database, for writing when write is not 0.
 * What the failure of its commit will need is taken now.  Returns WB_IDB_OK,
 * WB_IDB_NO_MEMORY, WB_IDB_STOPPED or WB_IDB_FAILED (a missing argument); on
 * failure *transaction is NULL.
 */
enum wb_idb_result wb_idb_transaction_open(struct wb_idb_database *database, int write, struct wb_idb_transaction **transaction);

/*
 * Puts one record into its store and its indexes.  Returns WB_IDB_OK,
 * WB_IDB_EXISTS (the key of an add is there, or a key of a unique index is
 * another record's), WB_IDB_FULL (also when the database's room has no space
 * for it), WB_IDB_UNREADABLE (what the record replaces
 * cannot be read now), WB_IDB_LOST (it is certainly damaged),
 * WB_IDB_NO_MEMORY or WB_IDB_FAILED.  On failure the transaction holds what
 * it held before.
 */
enum wb_idb_result wb_idb_transaction_put(struct wb_idb_transaction *transaction, const struct wb_idb_put *put);

/*
 * Deletes the records of a store whose keys are in range, and their index
 * items; a NULL range or one with no bound clears the store.  Answers as
 * wb_idb_transaction_put.
 */
enum wb_idb_result wb_idb_transaction_delete(struct wb_idb_transaction *transaction, uint32_t store, const struct wb_idb_range *range);

/* Deletes every record of a store and empties its indexes; the generator stays.  Returns WB_IDB_OK or WB_IDB_FAILED. */
enum wb_idb_result wb_idb_transaction_clear(struct wb_idb_transaction *transaction, uint32_t store);

/* Gives the next generated key of a store as the transaction sees it, 0 when there is no such store. */
uint64_t wb_idb_transaction_next_key(struct wb_idb_transaction *transaction, uint32_t store);

/* Sets the next generated key of a store; an abort takes it back. */
void wb_idb_transaction_set_next_key(struct wb_idb_transaction *transaction, uint32_t store, uint64_t next);

/*
 * Puts into a new index of a change of version the records of its store after
 * the key in after (all when empty), a step of them, and moves after on;
 * *finished is 1 when none is left.  It answers as wb_idb_upgrade_index_step
 * of storage/indexed-upgrade.h, which is its caller.
 */
enum wb_idb_result wb_idb_transaction_index_build(struct wb_idb_transaction *transaction, uint32_t store, uint32_t index, struct wb_buffer *after, int *finished);

/*
 * Fills out with what the transaction reads of one tree.  out borrows the
 * transaction and the database and holds until the next request or pump.
 */
void wb_idb_transaction_tree(struct wb_idb_transaction *transaction, uint32_t store, uint32_t tree, uint32_t index, struct wb_idb_tree *out);

/* Gives what its V records have come to so far: WB_IDB_OK, or the first failure of their writes. */
enum wb_idb_result wb_idb_transaction_values_result(const struct wb_idb_transaction *transaction);

/* Takes the changes back and frees the transaction. */
void wb_idb_transaction_abort(struct wb_idb_transaction *transaction);

/*
 * Commits and frees the transaction (storage/indexed-commit.c).  done comes
 * once, from a later wb_idb_io_pump, or from this call when there is nothing
 * to write.
 */
void wb_idb_transaction_commit(struct wb_idb_transaction *transaction, void (*done)(void *context, enum wb_idb_result result), void *context);

/* The done of the batch of a transaction's V records; context is the transaction. */
void wb_idb_commit_values_done(void *context, enum wb_idb_result result);

/* Removes the V records the transaction made; only when no log record names them. */
void wb_idb_transaction_remove_values(struct wb_idb_transaction *transaction);

/* Removes the V records a set of changes marks as added; only when nothing names them. */
void wb_idb_database_remove_values(struct wb_idb_database *database, const struct wb_idb_changes *changes);

/* Frees a transaction that is in no list and has no batch running; NULL does nothing. */
void wb_idb_transaction_free(struct wb_idb_transaction *transaction);

#endif
