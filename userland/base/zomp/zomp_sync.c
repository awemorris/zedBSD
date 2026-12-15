/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Critical constructs (the process-wide table of names), the reduction
 * lock of a team, and the lock of atomics that are not lock-free.
 */

#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "zomp.h"
#include "zomp_icv.h"
#include "zomp_sync.h"
#include "zomp_thr.h"

/*
 * The mutex that guards the process-wide table of critical names.
 *
 * Statically initialized, so it is usable before any setup and a fork()
 * handler can take it whether or not a critical construct has ever run.
 * The fork() prepare handler takes it right after the pool's list mutex;
 * the child initializes it again.
 */
static pthread_mutex_t crit_table_mutex = PTHREAD_MUTEX_INITIALIZER;

/*
 * The mutex that makes an atomic construct atomic when the target has no
 * lock-free instruction for its type.
 *
 * Statically initialized for the same reason as the table's mutex.  The
 * fork() prepare handler takes it last; the child initializes it again.
 */
static pthread_mutex_t atomic_mutex = PTHREAD_MUTEX_INITIALIZER;

/*
 * One named critical construct's lock in the process-wide table.
 *
 *   name: a private copy of the name (the compiler's string lives as long
 *     as its shared object, which the table must outlive).
 *   lock: the critical's mutex, made when the entry is.
 *   next: the next entry of the table.
 * An entry is made on the first use of its name and never removed or
 * freed, so a pointer to its lock stays valid for the life of the process.
 */
struct crit_entry {
	char *name;
	pthread_mutex_t *lock;
	struct crit_entry *next;
};

/*
 * The table of named critical locks, newest entry first.
 *
 * Guarded by crit_table_mutex; empty (NULL) until the first named critical
 * construct runs.
 */
static struct crit_entry *crit_table;

/*
 * The lock of the unnamed critical construct.
 *
 * Statically initialized and apart from the table: the unnamed critical is
 * not the critical named "unnamed".  The fork() handlers do not take it
 * (a critical held across fork() is not supported in the child).
 */
static pthread_mutex_t crit_unnamed = PTHREAD_MUTEX_INITIALIZER;

/* Forward declarations of the static functions. */
static void mutex_lock_checked(pthread_mutex_t *mutex);
static void mutex_unlock_checked(pthread_mutex_t *mutex);

/*
 * Finds or makes the lock of a critical name.
 *
 * Procedure referenced: [OMP52] 15.2 (critical construct).
 */
pthread_mutex_t *
zomp_crit_lookup(
	const char *name)
{
	struct crit_entry *entry;
	pthread_mutex_t *lock;
	size_t length;
	int error;

	/* Answers the unnamed critical with its own lock, which is not in the table. */
	if (name == NULL)
		return &crit_unnamed;

	/* Takes the table's mutex, so the table is read and changed by one thread at a time. */
	mutex_lock_checked(&crit_table_mutex);

	/* Looks for an entry of this name. */
	entry = crit_table;
	while (entry != NULL) {
		if (strcmp(entry->name, name) == 0)
			break;
		entry = entry->next;
	}

	/* Answers the lock of an entry that exists. */
	if (entry != NULL) {
		lock = entry->lock;

		mutex_unlock_checked(&crit_table_mutex);

		return lock;
	}

	/* Allocates the entry, a private copy of the name, and the lock. */
	length = strlen(name) + 1;
	entry = malloc(sizeof(*entry));
	if (entry == NULL)
		zomp_fatal("cannot allocate the critical %s: out of memory", name);
	entry->name = malloc(length);
	if (entry->name == NULL)
		zomp_fatal("cannot allocate the critical %s: out of memory", name);
	entry->lock = malloc(sizeof(*entry->lock));
	if (entry->lock == NULL)
		zomp_fatal("cannot allocate the critical %s: out of memory", name);

	/* Fills the entry. */
	memcpy(entry->name, name, length);
	error = pthread_mutex_init(entry->lock, NULL);
	if (error != 0)
		zomp_fatal("pthread_mutex_init of the critical %s failed: %d", name, error);

	/* Adds the entry to the table. */
	entry->next = crit_table;
	crit_table = entry;
	lock = entry->lock;

	mutex_unlock_checked(&crit_table_mutex);

	return lock;
}

/*
 * Takes this module's process-wide locks before fork().
 */
void
zomp_sync_fork_prepare(void)
{
	int error;

	/* Takes the table's mutex first, so no thread is changing the table while the process is copied. */
	error = pthread_mutex_lock(&crit_table_mutex);
	if (error != 0)
		zomp_fatal("pthread_mutex_lock of the critical table failed: %d", error);

	/* Takes the atomic lock second, so no thread is inside a lock-based atomic while the process is copied. */
	error = pthread_mutex_lock(&atomic_mutex);
	if (error != 0)
		zomp_fatal("pthread_mutex_lock of the atomic lock failed: %d", error);
}

/*
 * Releases this module's process-wide locks in the parent after fork().
 */
void
zomp_sync_fork_parent(void)
{
	int error;

	/* Releases the atomic lock first, the reverse of the order they were taken in. */
	error = pthread_mutex_unlock(&atomic_mutex);
	if (error != 0)
		zomp_fatal("pthread_mutex_unlock of the atomic lock failed: %d", error);

	/* Releases the table's mutex last. */
	error = pthread_mutex_unlock(&crit_table_mutex);
	if (error != 0)
		zomp_fatal("pthread_mutex_unlock of the critical table failed: %d", error);
}

/*
 * Makes this module's process-wide locks usable in the child after fork().
 */
void
zomp_sync_fork_child(void)
{
	int error;

	/*
	 * Makes the table's mutex usable again.  The copy of the process
	 * holds it locked by the parent's forking thread; initializing it
	 * only writes its fields and reads no thread-local storage, which
	 * the child must not touch here.
	 */
	error = pthread_mutex_init(&crit_table_mutex, NULL);
	if (error != 0)
		zomp_fatal("pthread_mutex_init of the critical table failed: %d", error);

	/* Makes the atomic lock usable again, the same way. */
	error = pthread_mutex_init(&atomic_mutex, NULL);
	if (error != 0)
		zomp_fatal("pthread_mutex_init of the atomic lock failed: %d", error);
}

/*
 * Enters a critical construct.
 *
 * Procedure referenced: [OMP52] 15.2 (critical construct).
 */
void
__zomp_critical_enter(
	void **cache,
	const char *name)
{
	pthread_mutex_t *lock;
	void *_Atomic *cache_word;

	cache_word = (void *_Atomic *)cache;

	/* Reads this thread's descriptor before any runtime lock, so thread-local storage is first touched outside one. */
	zomp_self_get();

	/* Reads the lock this translation unit found before for the name. */
	lock = atomic_load_explicit(cache_word, memory_order_acquire);

	/* Finds the lock in the table the first time, and keeps it in the cache for the next. */
	if (lock == NULL) {
		lock = zomp_crit_lookup(name);
		atomic_store_explicit(cache_word, lock, memory_order_release);
	}

	/* Waits for the lock and holds it; the lock acquire implies the flush. */
	mutex_lock_checked(lock);
}

/*
 * Leaves a critical construct.
 *
 * Procedure referenced: [OMP52] 15.2 (critical construct).
 */
void
__zomp_critical_exit(
	void **cache)
{
	pthread_mutex_t *lock;
	void *_Atomic *cache_word;

	cache_word = (void *_Atomic *)cache;

	/* Reads the lock the enter of this thread stored; it is there because enter ran first. */
	lock = atomic_load_explicit(cache_word, memory_order_relaxed);

	/* Releases the lock, which flushes this thread's writes to the next holder. */
	mutex_unlock_checked(lock);
}

/*
 * Takes the current team's reduction lock.
 *
 * Procedure referenced: [OMP52] 5.5.8 (reduction clauses).
 */
void
__zomp_reduce_enter(void)
{
	struct zomp_thread *self;

	/* Reads this thread's descriptor before any runtime lock. */
	self = zomp_self_get();

	/* A team of one has no other thread to exclude, and its lock was never made. */
	if (self->cur.team->size < 2)
		return;

	/* Takes the team's reduction lock. */
	mutex_lock_checked(&self->cur.team->reduce_mutex);
}

/*
 * Releases the current team's reduction lock.
 *
 * Procedure referenced: [OMP52] 5.5.8 (reduction clauses).
 */
void
__zomp_reduce_exit(void)
{
	struct zomp_thread *self;

	/* Reads this thread's descriptor, which exists because enter made it. */
	self = zomp_self_get();

	/* A team of one took no lock. */
	if (self->cur.team->size < 2)
		return;

	/* Releases the team's reduction lock. */
	mutex_unlock_checked(&self->cur.team->reduce_mutex);
}

/*
 * Takes the process-wide lock of atomics that are not lock-free.
 *
 * Procedure referenced: [OMP52] 15.8.4 (atomic construct).
 */
void
__zomp_atomic_enter(void)
{
	/* Reads this thread's descriptor before the lock, so thread-local storage is first touched outside it. */
	zomp_self_get();

	/* Takes the lock all such atomics share. */
	mutex_lock_checked(&atomic_mutex);
}

/*
 * Releases the process-wide lock of atomics that are not lock-free.
 *
 * Procedure referenced: [OMP52] 15.8.4 (atomic construct).
 */
void
__zomp_atomic_exit(void)
{
	/* Releases the lock. */
	mutex_unlock_checked(&atomic_mutex);
}

/*
 * Locks a mutex, stopping the program when that fails.
 */
static void
mutex_lock_checked(
	pthread_mutex_t *mutex)
{
	int error;

	/* Takes the mutex. */
	error = pthread_mutex_lock(mutex);
	if (error != 0)
		zomp_fatal("pthread_mutex_lock failed: %d", error);
}

/*
 * Unlocks a mutex, stopping the program when that fails.
 */
static void
mutex_unlock_checked(
	pthread_mutex_t *mutex)
{
	int error;

	/* Releases the mutex. */
	error = pthread_mutex_unlock(mutex);
	if (error != 0)
		zomp_fatal("pthread_mutex_unlock failed: %d", error);
}
