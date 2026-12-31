/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test bench of the IndexedDB engine tests (tests/browser-indexed-rig.h).
 */

#include "tests/browser-indexed-rig.h"

#include <browser/storage.h>

#include <errno.h>
#include <stddef.h>
#include <string.h>

/*
 * The longest a settle waits by the clock: the back-off of a full queue.  The
 * reads that are tried again (seconds later) are left to the test's clock.
 */
#define RIG_SHORT_WAIT	50U

/* The most rounds a settle takes before it gives up. */
#define RIG_ROUNDS	100000U

static int rig_start(struct rig *rig);
static void rig_stop(struct rig *rig);
static uint64_t rig_now(void *context);
static uint64_t rig_wall(void *context);
static int rig_random(void *context, void *bytes, size_t length);
static void rig_wake(void *context);

/*
 * Makes the store, the queue and the layer.
 */
int
rig_open(
	struct rig *rig)
{
	int error;

	/* Starts from an empty bench whose numbers are always the same. */
	memset(rig, 0, sizeof(*rig));
	rig->now_ms = 1000000;
	rig->random = UINT64_C(0x9e3779b97f4a7c15);

	/* The records. */
	error = wb_crash_store_create(&rig->store);
	if (error != 0)
		return error;

	/* The queue and the layer over them. */
	error = rig_start(rig);
	if (error != 0) {
		wb_crash_store_destroy(rig->store);
		rig->store = NULL;
		return error;
	}

	/* Succeeded: the bench is ready. */
	return 0;
}

/*
 * Destroys the bench.
 */
void
rig_close(
	struct rig *rig)
{
	/* The layer and the queue first, then the records. */
	rig_stop(rig);
	wb_crash_store_destroy(rig->store);
	rig->store = NULL;
}

/*
 * Lets everything that happens by itself happen.
 */
void
rig_settle(
	struct rig *rig)
{
	uint32_t wait;
	unsigned round;

	/* Pumps after the queue did what it was given, until only the far future is left. */
	for (round = 0; round < RIG_ROUNDS; round++) {
		wb_storage_queue_flush(rig->queue);
		wait = wb_idb_io_wait_ms(rig->io);
		if (wait > RIG_SHORT_WAIT)
			return;
		rig->now_ms += wait;
		wb_idb_io_pump(rig->io);
	}
}

/*
 * Moves the clock and settles.
 */
void
rig_advance(
	struct rig *rig,
	uint64_t ms)
{
	/* The clock first, then what became due. */
	rig->now_ms += ms;
	wb_idb_io_pump(rig->io);
	rig_settle(rig);
}

/*
 * Restarts the engine over the same records.
 */
int
rig_restart(
	struct rig *rig,
	int cut)
{
	int error;

	/* The power goes while the engine is running. */
	if (cut != 0)
		wb_crash_store_cut_now(rig->store);

	/* The engine stops, and the disk is whole again. */
	rig_stop(rig);
	wb_crash_store_reset_controls(rig->store);

	/* A new engine over the same records. */
	error = rig_start(rig);
	if (error != 0)
		return error;

	/* Succeeded: the bench is ready again. */
	return 0;
}

/* Starts the queue and the layer over the store. */
static int
rig_start(
	struct rig *rig)
{
	struct wb_idb_io_calls calls;
	int error;

	/* The queue. */
	error = wb_storage_queue_open(wb_crash_store_calls(), rig->store, &rig->queue);
	if (error != 0)
		return error;

	/* The layer, with the bench's clock and numbers. */
	memset(&calls, 0, sizeof(calls));
	calls.context = rig;
	calls.now_ms = rig_now;
	calls.wall_ms = rig_wall;
	calls.random = rig_random;
	calls.wake = rig_wake;
	error = wb_idb_io_open(rig->queue, &calls, &rig->io);
	if (error != WB_IDB_OK) {
		wb_storage_queue_close(rig->queue);
		rig->queue = NULL;
		return ENOMEM;
	}

	/* Succeeded: both run. */
	return 0;
}

/* Stops the layer and the queue. */
static void
rig_stop(
	struct rig *rig)
{
	/* The layer waits for its writes, then the queue drains. */
	wb_idb_io_close(rig->io);
	rig->io = NULL;
	wb_storage_queue_close(rig->queue);
	rig->queue = NULL;
}

/* The bench's clock. */
static uint64_t
rig_now(
	void *context)
{
	struct rig *rig;

	/* The time the test set. */
	rig = context;
	return rig->now_ms;
}

/* The time since 1970, a fixed day ahead of the bench's clock. */
static uint64_t
rig_wall(
	void *context)
{
	struct rig *rig;

	/* A day of 2026 plus the bench's clock. */
	rig = context;
	return UINT64_C(1790000000000) + rig->now_ms;
}

/* The bench's numbers, an xorshift of its seed. */
static int
rig_random(
	void *context,
	void *bytes,
	size_t length)
{
	struct rig *rig;
	unsigned char *out;
	size_t i;

	/* Each byte from the next step. */
	rig = context;
	out = bytes;
	for (i = 0; i < length; i++) {
		rig->random ^= rig->random >> 12;
		rig->random ^= rig->random << 25;
		rig->random ^= rig->random >> 27;
		out[i] = (unsigned char)((rig->random * UINT64_C(2685821657736338717)) >> 56);
	}

	/* Succeeded: the numbers are there. */
	return 0;
}

/* Counts the wakes of the storage thread. */
static void
rig_wake(
	void *context)
{
	struct rig *rig;

	/* Only the storage thread writes it, and the tests read it after a flush. */
	rig = context;
	rig->wakes++;
}
