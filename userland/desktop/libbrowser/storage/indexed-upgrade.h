/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The change of version of an IndexedDB database: the transaction that makes,
 * removes and renames object stores and indexes, and the making of a new
 * database.
 *
 * Unlike every other commit, which is a log record L, this one takes effect
 * by replacing the manifest M once: the new leaves D hold what the database
 * held and what the transaction changed, and M names them, the new shape and
 * the new version.  The log chain of the new M starts from a random value, so
 * that a log record made before never follows it.
 *
 * The change of version runs while no other transaction of the database does.
 * The shape it works on is a copy of the manifest (the draft); its requests
 * are those of storage/indexed-transaction.h, which look at the draft.  A
 * checkpoint that runs when it commits is waited for, and none starts while it
 * is there.  A checkpoint may end while it is open, so no pointer into the
 * manifest or the tables is kept from one call to the next.
 *
 * When M fails and the disk may hold the new one, the database keeps the old
 * version: the bytes of the old M, made before anything was written, are
 * written again every 2 seconds until they are on the disk.  Until then no
 * commit and no checkpoint is taken, and the leaves and values the change
 * wrote stay.
 *
 * The version goes up: the caller asks only for a version larger than the one
 * the database has.  A new database starts at version 0 in memory only; when
 * its M fails nothing it wrote is removed, since the database is to be taken
 * away whole (M first).
 *
 * Every function is called from the one thread of the engine; there is no
 * lock here.
 */

#ifndef KEILAND_BROWSER_STORAGE_INDEXED_UPGRADE_H
#define KEILAND_BROWSER_STORAGE_INDEXED_UPGRADE_H

#include "base/base.h"
#include "storage/indexed-database.h"
#include "storage/indexed-manifest.h"
#include "storage/indexed-transaction.h"

#include <stddef.h>
#include <stdint.h>

/* How long after a failed rewrite of the old M the next one is tried, in ms. */
#define WB_IDB_UPGRADE_AGAIN_MS		2000U

/* The most records of a store one step of an index build reads, and its time, in ms. */
#define WB_IDB_UPGRADE_STEP_RECORDS	1000U
#define WB_IDB_UPGRADE_STEP_MS		8U

/* The shape a new object store takes; borrowed for the call. */
struct wb_idb_store_shape {
	struct wb_units name;
	struct wb_idb_manifest_path path;
	int auto_increment;
};

/* The shape a new index takes; borrowed for the call. */
struct wb_idb_index_shape {
	struct wb_units name;
	struct wb_idb_manifest_path path;
	int unique;
	int multi_entry;
};

/*
 * Makes a database that is not there yet, at version 0, with no store: name
 * says h, k and the database number, made when K was made.  With io NULL it
 * lives in memory only and cache may be NULL.  Its first change of version
 * writes it.  Returns WB_IDB_OK, WB_IDB_NO_MEMORY or WB_IDB_FAILED (a
 * missing argument).
 */
enum wb_idb_result wb_idb_database_new(struct wb_idb_io *io, struct wb_idb_leaf_cache *cache, const struct wb_idb_name *name, uint64_t made, const struct wb_buffer *site, const struct wb_units *title, struct wb_idb_database **database);

/*
 * Opens the transaction that changes the version of a database to version.
 * A manifest a checkpoint or an earlier change of version still has to write
 * again is written once first, waiting for it.  Returns WB_IDB_OK,
 * WB_IDB_NO_MEMORY, WB_IDB_STOPPED, WB_IDB_LOST or WB_IDB_FAILED (that write
 * failed or is still on its way, another change of version is there, or
 * version is not larger); on failure the database holds what it held and
 * *transaction is NULL.  Commit and abort it with the functions of
 * storage/indexed-transaction.h.
 */
enum wb_idb_result wb_idb_upgrade_open(struct wb_idb_database *database, uint64_t version, struct wb_idb_transaction **transaction);

/*
 * Makes an object store and gives its id.  Returns WB_IDB_OK, WB_IDB_EXISTS
 * (a store of that name is there), WB_IDB_NO_MEMORY or WB_IDB_FAILED (a
 * missing argument, a key path that is not well formed, or no id left).  On
 * failure the shape is as before, as for every function below.
 */
enum wb_idb_result wb_idb_upgrade_store_new(struct wb_idb_transaction *transaction, const struct wb_idb_store_shape *shape, uint32_t *id);

/* Removes an object store with its indexes and records.  Returns WB_IDB_OK, WB_IDB_NO_MEMORY or WB_IDB_FAILED (no such store). */
enum wb_idb_result wb_idb_upgrade_store_remove(struct wb_idb_transaction *transaction, uint32_t store);

/* Renames an object store.  Returns WB_IDB_OK, WB_IDB_EXISTS, WB_IDB_NO_MEMORY or WB_IDB_FAILED (no such store). */
enum wb_idb_result wb_idb_upgrade_store_rename(struct wb_idb_transaction *transaction, uint32_t store, const struct wb_units *name);

/*
 * Makes an index of a store and gives its id.  It holds nothing yet:
 * wb_idb_upgrade_index_step puts the records the store has into it, and is
 * called until finished before the next request of the transaction, so that
 * the request sees an index of every record.  Answers as
 * wb_idb_upgrade_store_new.
 */
enum wb_idb_result wb_idb_upgrade_index_new(struct wb_idb_transaction *transaction, uint32_t store, const struct wb_idb_index_shape *shape, uint32_t *id);

/*
 * Puts the next records of a store into an index: after holds the key of the
 * last record taken (empty before the first) and is moved on; *finished is 1
 * when none is left.  A step takes at most WB_IDB_UPGRADE_STEP_RECORDS records
 * and, on disk, about WB_IDB_UPGRADE_STEP_MS.  Returns WB_IDB_OK,
 * WB_IDB_EXISTS (a key of a unique index is in two records),
 * WB_IDB_UNREADABLE (a value cannot be read), WB_IDB_FULL, WB_IDB_LOST,
 * WB_IDB_NO_MEMORY or WB_IDB_FAILED.  After a failure the transaction is to be
 * aborted.
 */
enum wb_idb_result wb_idb_upgrade_index_step(struct wb_idb_transaction *transaction, uint32_t store, uint32_t index, struct wb_buffer *after, int *finished);

/* Removes an index.  Returns WB_IDB_OK or WB_IDB_FAILED (no such index). */
enum wb_idb_result wb_idb_upgrade_index_remove(struct wb_idb_transaction *transaction, uint32_t store, uint32_t index);

/* Renames an index within its store.  Answers as wb_idb_upgrade_store_rename. */
enum wb_idb_result wb_idb_upgrade_index_rename(struct wb_idb_transaction *transaction, uint32_t store, uint32_t index, const struct wb_units *name);

/*
 * Gives the shape a transaction works on: the draft of a change of version,
 * the manifest otherwise.  The pointer holds until the next request or pump.
 */
const struct wb_idb_manifest *wb_idb_transaction_shape(const struct wb_idb_transaction *transaction);

/*
 * The functions below are the engine's own: the transaction, the commits and
 * the checkpoint call them for a database that changes its version.
 */

/* Commits a change of version; done comes once, as for wb_idb_transaction_commit. */
void wb_idb_upgrade_commit(struct wb_idb_transaction *transaction, void (*done)(void *context, enum wb_idb_result result), void *context);

/* Takes back a change of version that was not committed. */
void wb_idb_upgrade_abort(struct wb_idb_transaction *transaction);

/* Takes the outcome of the V records of a change of version. */
void wb_idb_upgrade_values_done(struct wb_idb_transaction *transaction, enum wb_idb_result result);

/* Goes on with a commit that waited for a checkpoint; the checkpoint calls it when it ends or waits. */
void wb_idb_upgrade_go_on(struct wb_idb_database *database);

/* Goes on with the build of the leaves, or writes the old M again when it is due. */
void wb_idb_upgrade_run(struct wb_idb_database *database);

/* How long until wb_idb_upgrade_run has something to do, in ms; 0 for now, UINT32_MAX for never. */
uint32_t wb_idb_upgrade_wait_ms(const struct wb_idb_database *database);

/* Frees the change of version of a database that is freed; nothing is removed and no done runs. */
void wb_idb_database_release_upgrade(struct wb_idb_database *database);

#endif
