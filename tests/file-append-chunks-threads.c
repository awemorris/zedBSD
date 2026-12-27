/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 * SPDX-License-Identifier: Zlib
 */

/*
 * Threads that run one at a time, for tests/file-append-chunks-host-test.c.
 * It is a file of its own because it needs the host's headers and the test
 * the kernel's.
 */

#include "file-append-chunks-threads.h"

#include <pthread.h>
#include <stdlib.h>

#define TURN_THREADS	4U

static pthread_mutex_t turn_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t turn_changed = PTHREAD_COND_INITIALIZER;

/* The thread that runs; the first one is the program's own. */
static unsigned turn_running;

static void (*turn_entries[TURN_THREADS])(void);
static unsigned turn_numbers[TURN_THREADS];

static void *turn_main(void *argument);
static void turn_wait_locked(unsigned number);

/* Makes the thread of a number, which runs its entry once it is given the turn. */
void
turn_thread(
	unsigned number,
	void (*entry)(void))
{
	pthread_t thread;
	int error;

	if (number == 0 || number >= TURN_THREADS)
		abort();
	turn_entries[number] = entry;
	turn_numbers[number] = number;
	error = pthread_create(&thread, NULL, turn_main, &turn_numbers[number]);
	if (error != 0)
		abort();
	(void)pthread_detach(thread);
}

/* Gives the turn to a thread, and returns when the caller has it back. */
void
turn_give(
	unsigned number)
{
	unsigned self;

	pthread_mutex_lock(&turn_lock);
	self = turn_running;
	turn_running = number;
	pthread_cond_broadcast(&turn_changed);
	turn_wait_locked(self);
	pthread_mutex_unlock(&turn_lock);
}

/* Gives the turn to a thread for good; the caller's entry returns after it. */
void
turn_leave(
	unsigned number)
{
	pthread_mutex_lock(&turn_lock);
	turn_running = number;
	pthread_cond_broadcast(&turn_changed);
	pthread_mutex_unlock(&turn_lock);
}

/* Reports the number of the running thread, which only it asks for. */
unsigned
turn_number(void)
{
	return turn_running;
}

/* Runs one thread's entry once it has the turn. */
static void *
turn_main(
	void *argument)
{
	unsigned number;

	number = *(unsigned *)argument;
	pthread_mutex_lock(&turn_lock);
	turn_wait_locked(number);
	pthread_mutex_unlock(&turn_lock);

	turn_entries[number]();
	return NULL;
}

/* Sleeps until a thread has the turn. */
static void
turn_wait_locked(
	unsigned number)
{
	while (turn_running != number)
		pthread_cond_wait(&turn_changed, &turn_lock);
}

/*
 * What the kernel sources call only for the pages of a cached object.  The
 * test's files have no object, so none of these runs; they are here for the
 * link.
 */
#define UNREACHED(name)							\
	void								\
	name(void)							\
	{								\
		abort();						\
	}

UNREACHED(hal_pmem_to_kernel)
UNREACHED(vm_object_cache_read_missing)
UNREACHED(vm_object_clear_page_dirty_locked)
UNREACHED(vm_object_destroy)
UNREACHED(vm_object_fault)
UNREACHED(vm_object_find_page)
UNREACHED(vm_object_free_page)
UNREACHED(vm_object_next_generation)
UNREACHED(vm_object_operation_end)
UNREACHED(vm_object_operation_end_finish)
UNREACHED(vm_object_operation_end_locked)
UNREACHED(vm_object_page_at_or_after)
UNREACHED(vm_object_page_dirty_link)
UNREACHED(vm_object_page_dirty_mark)
UNREACHED(vm_object_page_index_insert)
UNREACHED(vm_object_page_isync_drop)
UNREACHED(vm_object_page_overlaps)
UNREACHED(vm_object_page_store_mark)
UNREACHED(vm_object_prefetch_consume)
UNREACHED(vm_object_prefetch_retire)
UNREACHED(vm_object_record_writeback_error_locked)
UNREACHED(vm_object_sync_range_internal)
UNREACHED(vm_object_wait_registry_transition)
UNREACHED(vm_object_write_page_data)
