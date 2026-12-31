/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test bench of the IndexedDB engine's thread (storage/indexed-engine.h):
 * the crash store (tests/browser-storage-crash.h) behind the real storage
 * queue and the real engine, a clock the test moves by hand (or the real one),
 * a gate that holds the engine's thread, and false windows that count the
 * rings and take the answers.
 *
 * Every wait is for something that happens (a ring, the gate), with a limit
 * of 10 seconds; nothing is waited for by sleeping.
 */

#ifndef BROWSER_INDEXED_ENGINE_RIG_H
#define BROWSER_INDEXED_ENGINE_RIG_H

#include "storage/indexed-engine.h"
#include "storage/queue.h"
#include "tests/browser-storage-crash.h"

#include <pthread.h>
#include <stdint.h>

/* The longest a wait of the bench takes, in seconds. */
#define ENGINE_RIG_WAIT_SECONDS	10

/* A number no connection of a test takes. */
#define ENGINE_WINDOW_NO_CONNECTION	UINT64_C(0xffffffff00000001)

/* The most rings of which a window remembers the time. */
#define ENGINE_WINDOW_TIMES	8

/*
 * One bench.  It owns the store, the queue and the engine between
 * engine_rig_open and engine_rig_close.  The lock guards the clock, the gate
 * and the counts.
 */
struct engine_rig {
	struct wb_crash_store *store;
	struct wb_storage_queue *queue;		/* NULL: the engine keeps everything in memory */
	struct wb_idb_engine *engine;
	pthread_mutex_t lock;
	pthread_cond_t changed;
	pthread_t owner;			/* the thread that opened the bench: never held */
	uint64_t now_ms;
	uint64_t random;
	int real_clock;				/* as opened */
	int gated;				/* other threads stop at their next read of the clock */
	int held;				/* one is stopped there */
	unsigned long clock_reads;		/* reads by other threads */
	unsigned long told;			/* notes the program was told */
	char told_site[64];			/* the storage key of the last one, cut off when longer */
	size_t told_name;			/* the units of its database name */
};

/*
 * One false window: a client and what its ring saw.  The lock guards all but
 * client and the notes, which only the thread that takes the answers touches.
 */
struct engine_window {
	struct wb_idb_client *client;		/* NULL once it left */
	pthread_mutex_t lock;
	pthread_cond_t rung;
	unsigned long rings;			/* calls of the ring */
	unsigned fail;				/* rings still to fail with ENOMEM */
	int left;				/* leave returned */
	unsigned long late;			/* rings after that */
	uint64_t ring_ns[ENGINE_WINDOW_TIMES];	/* when the first ones came */
	unsigned long notes;			/* NOTE answers passed over */
	int note;				/* of the last one (WB_IDB_NOTE_*) */
	char note_site[64];			/* its storage key, cut off when longer */
	size_t note_name;			/* the units of its database name */
};

/*
 * Makes the store, the queue (not with memory_only) and the engine; with
 * real_clock the engine reads the system's clock and the gate does nothing.
 * Returns 0 or an errno value.
 */
int engine_rig_open(struct engine_rig *rig, int memory_only, int real_clock);

/*
 * Closes the engine and the queue, clears the store's faults and opens a queue
 * and an engine over what the store holds.  Windows of the old engine are to
 * have left.  Returns 0 or an errno value.
 */
int engine_rig_reboot(struct engine_rig *rig);

/* Closes the engine, then the queue, and destroys the store. */
void engine_rig_close(struct engine_rig *rig);

/* Moves the bench's clock on by ms; the engine sees it at its next round. */
void engine_rig_advance(struct engine_rig *rig, uint64_t ms);

/* Tells whether the calling thread read a bench's clock, that is, is an engine's thread. */
int engine_rig_on_engine_thread(void);

/* Holds (1) or releases (0) the threads other than the owner at the clock. */
void engine_rig_gate(struct engine_rig *rig, int gated);

/* Waits until a thread is held at the gate; returns 1, or 0 when none came in time. */
int engine_rig_wait_held(struct engine_rig *rig);

/*
 * Gives how often the engine told the program a note; the last one is in
 * told_site and told_name, read while the engine does nothing.
 */
unsigned long engine_rig_told(struct engine_rig *rig);

/* Gives how often threads other than the owner read the clock. */
unsigned long engine_rig_clock_reads(struct engine_rig *rig);

/* Makes a window with a client of a storage key; returns 0 or an errno value. */
int engine_window_open(struct engine_rig *rig, struct engine_window *window, const char *key, int memory);

/* Leaves; a ring after this is counted as late. */
void engine_window_leave(struct engine_window *window);

/* Destroys what a window holds; after the engine is closed or the window left. */
void engine_window_destroy(struct engine_window *window);

/* Sends a request of a kind with a number (connection 1, transaction 1); returns what send returned. */
int engine_window_send(struct engine_window *window, int kind, uint64_t number);

/*
 * Takes the next answer that is not a NOTE, waiting for a ring when there is
 * none; NULL when none came in time.  The NOTEs passed over are counted in the
 * window.
 */
struct wb_idb_answer *engine_window_next(struct engine_window *window);

/* Takes the next answer and tells whether it is this one (1) or not (0). */
int engine_window_expect(struct engine_window *window, int kind, uint64_t number, int failure);

/* Sends a BEGIN of no connection and waits for its end: what was sent before is handled.  Returns 1 on success. */
int engine_window_barrier(struct engine_window *window, uint64_t number);

/* Waits until the ring was called count times; returns 1, or 0 when it was not in time. */
int engine_window_wait_rings(struct engine_window *window, unsigned long count);

/* Gives the number of rings. */
unsigned long engine_window_rings(struct engine_window *window);

#endif
