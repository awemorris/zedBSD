/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checkpoint of an IndexedDB database: the changes of its log are written
 * into new leaves D, the manifest M is replaced, and what only the old M named
 * is removed.  It is the one place that removes data that was in use.
 *
 * A checkpoint freezes the live table (the commits after it go into a new
 * one), writes the leaves the frozen changes touch, a few a call, then M in a
 * batch of its own once every leaf is on the disk.  Until M is on the disk
 * the old M and the log say all the database holds; after it, the new M and
 * the log records from the one it names on do.
 *
 * A leaf that cannot be read, a lack of memory or a failed leaf write gives
 * the checkpoint up: the leaves written are removed and the frozen table is
 * put back under the live one.  A damaged leaf loses the database.  When M
 * failed and the disk may hold the new one, nothing is removed or put back;
 * the same bytes are written again until they are on the disk, and no other
 * checkpoint starts before.  A checkpoint given up is not tried again for 30
 * seconds, then twice as long each time, up to 10 minutes.
 *
 * The builder makes the leaves alone; it serves the change of version too,
 * which gives its own layers and manifest.
 *
 * Every function is called from the one thread of the engine; there is no
 * lock here.
 */

#ifndef KEILAND_BROWSER_STORAGE_INDEXED_CHECKPOINT_H
#define KEILAND_BROWSER_STORAGE_INDEXED_CHECKPOINT_H

#include "base/base.h"
#include "storage/indexed-database.h"
#include "storage/indexed-io.h"
#include "storage/indexed-manifest.h"

#include <stddef.h>
#include <stdint.h>

/* The bytes of the tables of the live and frozen changes past which commits wait. */
#define WB_IDB_TABLE_BYTES_MAX	(64UL * 1024UL * 1024UL)

/* The most sets of changes a builder puts over the leaves. */
#define WB_IDB_BUILDER_SETS	2U

/* The bytes waiting for the queue past which a build waits for it. */
#define WB_IDB_BUILDER_WAITING_MAX	(8UL * 1024UL * 1024UL)

struct wb_idb_builder;

/*
 * Makes a builder of the trees of next: for each, the leaves the database's
 * manifest lists under the changes of the sets, the top one first, written
 * into batch.  next is a copy of the manifest without leaves (with the stores
 * and indexes of the version being made); it gets the leaves.  Everything is
 * borrowed and must not change while the builder runs.  Returns WB_IDB_OK,
 * WB_IDB_NO_MEMORY or WB_IDB_FAILED (a missing argument or too many sets).
 */
int wb_idb_builder_open(struct wb_idb_database *database, struct wb_idb_changes *const *changes, size_t count, struct wb_idb_manifest *next, struct wb_idb_batch *batch, struct wb_idb_builder **builder);

/*
 * Goes on building until about leaves leaves were written or the bytes that
 * wait for the queue pass 8 MiB; *finished is 1 when next is whole.  Returns
 * WB_IDB_OK, WB_IDB_NO_MEMORY, WB_IDB_UNREADABLE (a leaf cannot be read
 * now), WB_IDB_LOST (a leaf is damaged), WB_IDB_FULL or WB_IDB_FAILED.  After
 * a failure it is only freed.
 */
enum wb_idb_result wb_idb_builder_run(struct wb_idb_builder *builder, unsigned leaves, int *finished);

/* Appends to leaves (uint64_t) the numbers of the leaves the builder wrote or began. */
void wb_idb_builder_numbers(const struct wb_idb_builder *builder, struct wb_vector *leaves);

/* Removes the leaves the builder wrote or began; for one whose M is not to name them. */
void wb_idb_builder_remove(const struct wb_idb_builder *builder);

/*
 * Makes a store's list of values from the one it has and the marks of a set
 * of changes over it: emptied when the set emptied the store, with the values
 * added and without those dropped.  Returns WB_IDB_OK or WB_IDB_NO_MEMORY.
 */
enum wb_idb_result wb_idb_checkpoint_values(struct wb_idb_manifest_store *store, const struct wb_idb_values *values);

/* Whether a checkpoint waits to write its M again. */
int wb_idb_checkpoint_rewriting(const struct wb_idb_database *database);

/*
 * Writes the M of a checkpoint that waits to be written again, now, waiting
 * for it, and finishes the checkpoint when it is written.  Returns WB_IDB_OK
 * (also when none waits) or what the write said.
 */
enum wb_idb_result wb_idb_checkpoint_flush(struct wb_idb_database *database);

/* Frees a builder; its batch is the caller's.  NULL does nothing. */
void wb_idb_builder_free(struct wb_idb_builder *builder);

/*
 * Removes the leaves and values that before or the changes of the sets name
 * and the manifest now in use does not.  Without memory they stay, and the
 * next open removes them.
 */
void wb_idb_database_forget(struct wb_idb_database *database, const struct wb_idb_manifest *before, struct wb_idb_changes *const *changes, size_t count);

/*
 * Tells whether a checkpoint should start at now: the log is large, or
 * somewhat large and either quiet for 5 seconds or its last connection is
 * closing, or a commit waits for room, or the database's site wants room
 * back (pressed) and there is a log record; and not while one runs, after a
 * failure until its delay passed, or for a lost database or one in memory
 * only.
 */
int wb_idb_checkpoint_due(const struct wb_idb_database *database, uint64_t now, int closing);

/* Freezes the live changes and begins to write them; a failure delays the next. */
void wb_idb_checkpoint_start(struct wb_idb_database *database);

/* Goes on with what waits: a build, or a manifest to write again. */
void wb_idb_database_run(struct wb_idb_database *database);

/* How long until the database has something to do by itself, in ms; 0 for now, UINT32_MAX for never. */
uint32_t wb_idb_database_wait_ms(const struct wb_idb_database *database);

/*
 * Whether a commit that does not fit under WB_IDB_TABLE_BYTES_MAX may wait: 1
 * while a checkpoint runs or can start, 0 while one is delayed after a
 * failure or its M is being written again.
 */
int wb_idb_checkpoint_waitable(const struct wb_idb_database *database);

/* Frees the checkpoint of a database that is freed; nothing is removed and no done runs. */
void wb_idb_database_release_checkpoint(struct wb_idb_database *database);

#endif
