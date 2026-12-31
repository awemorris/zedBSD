/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test bench the IndexedDB engine tests run on: the crash store
 * (tests/browser-storage-crash.h) behind the real storage queue and the real
 * layer of writes and reads (storage/indexed-io.h), with a clock the test
 * moves by hand and random numbers that are the same every run.
 */

#ifndef BROWSER_INDEXED_RIG_H
#define BROWSER_INDEXED_RIG_H

#include "storage/indexed-io.h"
#include "storage/queue.h"
#include "tests/browser-storage-crash.h"

#include <stdint.h>

/*
 * One bench.  It owns the store, the queue and the layer between rig_open and
 * rig_close; now_ms is the clock the layer reads and only the test moves it.
 */
struct rig {
	struct wb_crash_store *store;
	struct wb_storage_queue *queue;
	struct wb_idb_io *io;
	uint64_t now_ms;
	uint64_t random;
	unsigned wakes;
};

/* Makes the store, the queue and the layer; returns 0 or an errno value. */
int rig_open(struct rig *rig);

/* Destroys what rig_open made; a bench of zeros does nothing. */
void rig_close(struct rig *rig);

/* Flushes, pumps and moves the clock until nothing is left that happens by itself. */
void rig_settle(struct rig *rig);

/* Moves the clock by ms, pumps, and settles. */
void rig_advance(struct rig *rig, uint64_t ms);

/*
 * Stops the engine and starts it again over the same records, with a new queue
 * and a new layer; with cut the power is cut first.  Returns 0 or an errno
 * value.
 */
int rig_restart(struct rig *rig, int cut);

#endif
