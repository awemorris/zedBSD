/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The mutual exclusion of the runtime: critical constructs, the reduction
 * lock of a team, the lock of atomics that are not lock-free, and the
 * objects behind the OpenMP lock routines.
 *
 * A critical construct's lock is found by its name in one process-wide
 * table (so the same name is one lock across shared objects); each
 * translation unit keeps the lock it found in a cache word, so the table is
 * read once per name and unit.  The unnamed critical is a lock of its own.
 */

#ifndef ZOMP_ZOMP_SYNC_H
#define ZOMP_ZOMP_SYNC_H

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>

/*
 * The object behind an omp_nest_lock_t: a mutex plus the owner and the
 * nesting count.
 *
 * Allocated by omp_init_nest_lock (its address kept in the lock's first
 * word, the other three words reserved and left 0), freed by
 * omp_destroy_nest_lock.
 *   mutex: held while count is above 0.
 *   owner: the owning thread's descriptor (struct zomp_thread *), NULL when
 *     unlocked; read without the mutex, so atomic (relaxed: the owner
 *     itself is the only thread that can see its own descriptor there, and
 *     it always sees its own last write).
 *   count: the nesting count, read and written by the owner only.
 */
struct zomp_nest_lock {
	pthread_mutex_t mutex;
	void *_Atomic owner;
	uintptr_t count;
};

/*
 * Finds the lock of a critical name, making it on first use.
 *
 * name: the NUL-terminated name, or NULL for the unnamed critical (a
 * static mutex apart from the table; "unnamed" is an ordinary name).
 * Under the table's mutex looks the name up; when absent, allocates a
 * pthread_mutex_t and a copy of the name, initializes the mutex and adds
 * both to the table.  Returns the lock, never NULL; running out of memory
 * stops the program (zomp_fatal).  Entries are never removed or freed.
 * The caller holds no runtime lock and has read its thread descriptor
 * already (zomp_self_get), so no thread-local storage is first touched
 * under the table's mutex.
 */
pthread_mutex_t *zomp_crit_lookup(const char *name);

/*
 * Takes the process-wide locks of this module before fork(), in the order
 * the runtime's prepare handler requires: the critical table's mutex, then
 * the atomic lock.  Called only by the prepare handler of zomp_thr.c, after
 * it took the pool's list mutex.
 *
 * The two locks are the static mutexes crit_table_mutex (guards the table
 * of critical names) and atomic_mutex (__zomp_atomic_enter) of
 * zomp_sync.c, initialized with PTHREAD_MUTEX_INITIALIZER, so they are
 * usable before any setup and the three fork functions work whether or
 * not a critical construct has run.  The unnamed critical's mutex is not
 * taken (a critical held across fork() is not supported in the child).
 */
void zomp_sync_fork_prepare(void);

/*
 * Releases the locks zomp_sync_fork_prepare took, in the reverse order, in
 * the parent after fork().
 */
void zomp_sync_fork_parent(void);

/*
 * Makes the locks zomp_sync_fork_prepare took usable in the child after
 * fork(): initializes them again (pthread_mutex_init on the held mutex only
 * writes its fields).  Reads no thread-local storage.  The table's entries
 * stay as they are (a critical held by another thread of the parent is
 * not supported in the child, as <omp.h> says).
 */
void zomp_sync_fork_child(void);

#endif
