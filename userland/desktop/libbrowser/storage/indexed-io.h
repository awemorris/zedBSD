/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Between the IndexedDB engine and the storage queue: the writes in batches,
 * the removes that have to wait for a flush, and the reads that tell apart a
 * record that is absent, one that is damaged and one that cannot be known.
 *
 * The rules this layer keeps for the callers:
 *
 *  - A batch is a group of writes and removes.  When it was closed and all of
 *    it has been carried out, its done function is called once, from
 *    wb_idb_io_pump only (never from a call the caller made into this layer),
 *    with the first failure.  After a failure what was not yet given to the
 *    queue is dropped.  A caller that starts the next batch in done, when the
 *    result is WB_IDB_OK, therefore has all of the earlier one on the disk
 *    before the next one is written.
 *
 *  - Operations reach the queue in the order they were added.  No more than
 *    8 MiB of written bytes wait in the queue at once (a single larger record
 *    goes alone); a full queue is tried again after a completion or 50 ms.
 *
 *  - A table of the names on the disk is listed once and then kept from what
 *    is written and removed.  A name is either there for sure or maybe there:
 *    only a name that is there for sure and that the backend calls absent is
 *    a sign of a disk that cannot be read.
 *
 *  - A read error (EIO) or a sure name the backend calls absent is tried again
 *    2, 12 and 42 seconds after the first one; a name that stays so while other
 *    records can be read is given up on (WB_IDB_GIVEN_UP).
 *
 * Every function is called from the one thread of the engine.  Only the
 * completions come from the storage thread: they are kept in a list under a
 * lock and handled by the next call of wb_idb_io_pump (or of a write that
 * waits).
 *
 * The callers call wb_idb_io_ready before anything that reads the table of
 * names: while the list fails, the whole layer answers WB_IDB_STOPPED.
 */

#ifndef KEILAND_BROWSER_STORAGE_INDEXED_IO_H
#define KEILAND_BROWSER_STORAGE_INDEXED_IO_H

#include "base/base.h"
#include "storage/indexed-table.h"
#include "storage/queue.h"

#include <stddef.h>
#include <stdint.h>

/* The most bytes of written records that wait in the queue at once. */
#define WB_IDB_IO_WINDOW	(8UL * 1024UL * 1024UL)

/*
 * What the engine answers to a call that changes or prepares something.
 * NO_MEMORY, FAILED and STOPPED mean that nothing was changed; FULL that
 * there is no room (ENOSPC or a limit); UNREADABLE that one value cannot be
 * read; LOST that the database is damaged and has to be set aside; EXISTS
 * that the same key is there.
 */
enum wb_idb_result {
	WB_IDB_OK,
	WB_IDB_NO_MEMORY,
	WB_IDB_FULL,
	WB_IDB_FAILED,
	WB_IDB_STOPPED,
	WB_IDB_UNREADABLE,
	WB_IDB_LOST,
	WB_IDB_EXISTS
};

/*
 * What a read of a record found.  UNKNOWN is a failure that may pass (and a
 * record of a newer version): nothing may be removed on its account.
 * DAMAGED and GIVEN_UP are records that will not be read.
 */
enum wb_idb_read {
	WB_IDB_FOUND,
	WB_IDB_ABSENT,
	WB_IDB_DAMAGED,
	WB_IDB_UNKNOWN,
	WB_IDB_GIVEN_UP
};

/* What a program or a test gives for the things the engine cannot make itself.  NULL members take the real ones. */
struct wb_idb_io_calls {
	void *context;
	uint64_t (*hash)(void *context, const unsigned char *bytes, size_t length);
	int (*random)(void *context, void *bytes, size_t length);
	uint64_t (*now_ms)(void *context);		/* monotonic */
	uint64_t (*wall_ms)(void *context);		/* since 1970 */
	void (*wake)(void *context);			/* from the storage thread, holding no lock: call pump */
	void (*note)(void *context, int what, const struct wb_buffer *site, const struct wb_units *name);	/* one line for the console */
};

/* What a note of the console says (wb_idb_io_calls.note). */
#define WB_IDB_NOTE_SET_ASIDE	1	/* a database of a storage key was set aside */
#define WB_IDB_NOTE_EVICTED	2	/* a storage key's databases were removed to make room; name is NULL */

struct wb_idb_io;
struct wb_idb_batch;

/*
 * Makes the layer over a queue; the queue must outlive it.  calls may be
 * NULL (all real).  Returns WB_IDB_OK, WB_IDB_NO_MEMORY or WB_IDB_FAILED (a
 * missing argument).
 */
int wb_idb_io_open(struct wb_storage_queue *queue, const struct wb_idb_io_calls *calls, struct wb_idb_io **io);

/*
 * Destroys the layer: waits until everything given to the queue was carried
 * out, runs no done and drops the rest.  Not called from a done, and with no
 * lock held that wake takes.  NULL does nothing.
 */
void wb_idb_io_close(struct wb_idb_io *io);

/* Lists the names when that was not done; WB_IDB_OK, WB_IDB_NO_MEMORY or WB_IDB_STOPPED. */
int wb_idb_io_ready(struct wb_idb_io *io);

/*
 * Handles what the storage thread finished, reads again what failed before,
 * sends what waits and calls the done of the batches that are complete.
 */
void wb_idb_io_pump(struct wb_idb_io *io);

/* How long until wb_idb_io_pump has something to do by the clock, in ms; 0 for now, UINT32_MAX for never. */
uint32_t wb_idb_io_wait_ms(struct wb_idb_io *io);

/*
 * Asks the backend how many bytes the records may still grow by, after
 * everything given to the queue, and waits for the answer.  Returns 0,
 * ENOTSUP (it cannot say) or the backend's error.
 */
int wb_idb_io_space(struct wb_idb_io *io, uint64_t *free_bytes);

/* The bytes not yet given to the queue. */
size_t wb_idb_io_waiting(const struct wb_idb_io *io);

/*
 * Opens a batch.  done is not NULL.  Returns WB_IDB_OK, WB_IDB_NO_MEMORY or
 * WB_IDB_STOPPED, and on failure no batch and no done.
 */
int wb_idb_batch_open(struct wb_idb_io *io, void (*done)(void *context, enum wb_idb_result result), void *context, struct wb_idb_batch **batch);

/*
 * Adds a write of the record name to an open batch.  The bytes of the buffer
 * are taken (it is left empty), also when the call fails.  Returns WB_IDB_OK,
 * WB_IDB_NO_MEMORY or the first failure of the batch; a failed batch adds
 * nothing, and its done still comes.
 */
int wb_idb_batch_write(struct wb_idb_batch *batch, const char *name, struct wb_buffer *bytes);

/* Adds a remove to an open batch; returns as wb_idb_batch_write. */
int wb_idb_batch_remove(struct wb_idb_batch *batch, const char *name);

/* The first failure of the batch so far. */
enum wb_idb_result wb_idb_batch_result(const struct wb_idb_batch *batch);

/* Drops what was not yet sent; done still comes (after close), with WB_IDB_FAILED. */
void wb_idb_batch_cancel(struct wb_idb_batch *batch);

/*
 * Says that nothing more is added; done comes from a later pump.  The batch
 * is freed after done returns and must not be used after that.
 */
void wb_idb_batch_close(struct wb_idb_batch *batch);

/*
 * Writes (or removes) a record after everything added before it, and waits
 * until it is done.  The done of other batches is not called while waiting.
 * Returns WB_IDB_OK, WB_IDB_FULL, WB_IDB_FAILED, WB_IDB_NO_MEMORY or
 * WB_IDB_STOPPED.
 */
enum wb_idb_result wb_idb_io_write_now(struct wb_idb_io *io, const char *name, const void *bytes, size_t length);
enum wb_idb_result wb_idb_io_remove_now(struct wb_idb_io *io, const char *name);

/* Removes a record when it can; nobody is told how it went. */
void wb_idb_io_remove(struct wb_idb_io *io, const char *name);

/*
 * Removes a record once a write given to the queue after this call has
 * succeeded (which flushed the directory).  A later write of the same name
 * takes the wish back; what still waits at close is dropped.
 */
void wb_idb_io_remove_later(struct wb_idb_io *io, const char *name);

/*
 * Reads the record name of the kind (WB_IDB_RECORD_*) and checks its header.
 * On WB_IDB_FOUND the whole record is appended to out; otherwise out is as it
 * was.  A write not yet given to the queue answers with its bytes, a remove
 * not yet given to it with WB_IDB_ABSENT.
 */
enum wb_idb_read wb_idb_io_read(struct wb_idb_io *io, const char *name, uint32_t kind, struct wb_buffer *out);

/*
 * After a write of name failed, reads it once: 0 when the write was not
 * placed (there was none before and there is none, or the record still has
 * checksum), 1 for everything else, also when it cannot be read.  had tells
 * whether a record was there before.
 */
int wb_idb_io_placed(struct wb_idb_io *io, const char *name, int had, uint64_t checksum);

/* The monotonic clock of the layer's source, in ms. */
uint64_t wb_idb_io_now_ms(const struct wb_idb_io *io);

/* The wall clock of the layer's source, in ms since 1970. */
uint64_t wb_idb_io_wall_ms(const struct wb_idb_io *io);

/* The hash of the layer's source of a run of bytes. */
uint64_t wb_idb_io_hash(const struct wb_idb_io *io, const void *bytes, size_t length);

/* Gives the layer's source one line to tell of a database of a storage key. */
void wb_idb_io_note(const struct wb_idb_io *io, int what, const struct wb_buffer *site, const struct wb_units *name);

/* Fills bytes with random numbers of the layer's source.  Returns 0 or errno. */
int wb_idb_io_random(struct wb_idb_io *io, void *bytes, size_t length);

/*
 * The first name that starts with prefix, NULL when there is none (or the
 * names are not listed); go on with wb_idb_table_next while the names start
 * so.  The entries hold until the next call that changes the layer.
 */
struct wb_idb_entry *wb_idb_io_names(struct wb_idb_io *io, const char *prefix);

#endif
