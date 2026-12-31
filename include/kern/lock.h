/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */
#ifndef KERN_KERN_LOCK_H
#define KERN_KERN_LOCK_H

#include <kern/atomic.h>
#include <kern/waitq.h>

enum lock_rank {
	LOCK_RANK_PROCESS_TREE = 10,
	LOCK_RANK_PROCESS_RESOURCE = 15,
	LOCK_RANK_PROCESS = 20,
	LOCK_RANK_FILEDESC = 30,
	LOCK_RANK_USERFS_MOUNT = 32,
	LOCK_RANK_USERFS_FILL = 33,
	LOCK_RANK_READAHEAD_CONTROL = 34,
	LOCK_RANK_WRITEBACK_CONTROL = 35,
	/* System V and POSIX message-queue tables; taken before files and the VM. */
	LOCK_RANK_SYSV_IPC = 38,
	LOCK_RANK_FILE = 40,
	LOCK_RANK_VFS_TRANSACTION = 45,
	LOCK_RANK_NAMESPACE = 50,
	LOCK_RANK_INODE_IO = 55,
	LOCK_RANK_USERFS_NODE = 57,
	LOCK_RANK_INODE = 60,
	LOCK_RANK_NAMECACHE = 70,
	LOCK_RANK_RECORD_LOCK = 75,
	LOCK_RANK_USER_ATOMIC = 78,
	LOCK_RANK_VMSPACE = 80,
	/*
	 * Per-inode publication gate for shared-object EOF transactions.
	 */
	LOCK_RANK_VM_RESIZE = 85,
	LOCK_RANK_VM_OBJECT = 90,
	LOCK_RANK_SWAP = 95,
	/* Leaf: the attach counts, taken under the VM locks. */
	LOCK_RANK_SYSV_SHM_COUNT = 99,
	LOCK_RANK_SOCKET_REGISTRY = 100,
	LOCK_RANK_UNIX_STREAM_SEND = 102,
	LOCK_RANK_UNIX_CONNECTION = 105,
	LOCK_RANK_SOCKET = 110,
	LOCK_RANK_USERFS_STATE = 112,
	LOCK_RANK_NETWORK = 120,
	LOCK_RANK_READAHEAD_REGISTRY = 121,
	LOCK_RANK_WRITEBACK_REGISTRY = 122,
	LOCK_RANK_BIO_REGISTRY = 123,
	LOCK_RANK_BIO_QUEUE = 124,
	LOCK_RANK_DEVICE = 125,
	LOCK_RANK_BUFCACHE = 126,
	LOCK_RANK_BUF = 127,
	LOCK_RANK_BACKING_CLAIM = 128,
	LOCK_RANK_DIRTY_INDEX = 129,
	/*
	 * Block I/O is an independent leaf domain; do not enter VFS/VM from it.
	 */
	LOCK_RANK_DISK = 130,
	LOCK_RANK_TTY = 135,
	/*
	 * Console and tty owners enter the retained-text backend at this rank.
	 * The backend releases its lock before the separate observer registry
	 * uses this rank to wake higher-ranked condition queues and the scheduler.
	 */
	LOCK_RANK_CONSOLE_TEXT = 137,
	LOCK_RANK_POLL = 140,
	/* The files that follow readiness: taken after a poll wake-up, takes no other lock. */
	LOCK_RANK_FILE_ASYNC = 141,
	LOCK_RANK_USYNC = 145,
	/* Leaf: the interrupt trampoline records, taken at registration only. */
	LOCK_RANK_IRQ_TABLE = 146,
	/* The random pool: taken from the timer tick, wakes the scheduler. */
	LOCK_RANK_RANDOM = 147,
	/*
	 * Leaf, one in each process: where wait sleeps for the child's address
	 * space to be destroyed.  The end of the space takes it with no other
	 * lock held, in whatever context destroys the space: the reaper, a
	 * parent's wait, or any thread that drops the last reference with
	 * vmspace_put().
	 */
	LOCK_RANK_PROCESS_VM_TEARDOWN = 148,
	/*
	 * Leaf: the kept pathname buffers.  A buffer is taken with any lock
	 * held, and nothing is called while this one is.
	 */
	LOCK_RANK_PATH_BUFFER = 149,
	LOCK_RANK_SCHEDULER = 200,
	LOCK_RANK_KLOG = 250
};

struct thread;

struct spinlock {
	atomic_uint_t held;
	enum lock_rank rank;
	const char *name;
	unsigned owner_cpu;
	unsigned owner_valid;
};

struct mutex {
	struct spinlock guard;
	struct thread *owner;
	struct wait_queue waiters;
	unsigned locked;

	/* Nonzero when a waiter that keeps losing is given the mutex; set once, before the mutex is used. */
	unsigned fair;

	/* Nonzero while releases hand the mutex over; written under the guard, read by the holder without it. */
	unsigned starved;

	/* The woken waiter a release gave the mutex to and that has not taken it yet; under the guard. */
	struct thread *heir;
};

struct rwlock {
	struct spinlock guard;
	struct thread *writer;
	struct wait_queue readers;
	struct wait_queue writers;
	volatile unsigned state;
	unsigned writer_waiters;
};

void
spin_init(
	struct spinlock *lock,
	enum lock_rank rank,
	const char *name);

void
spin_lock(
	struct spinlock *lock);

int
spin_trylock(
	struct spinlock *lock);

void
spin_unlock(
	struct spinlock *lock);

unsigned long
spin_lock_irqsave(
	struct spinlock *lock);

void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long enabled);

int
mutex_init(
	struct mutex *mutex,
	enum lock_rank rank,
	const char *name);

/*
 * Makes a mutex hand itself to the waiter at the head once a waiter has
 * been woken, found the mutex taken again, and waited for 10 ms or more.
 * Called after mutex_init() and before any thread uses the mutex.
 */
void
mutex_set_fair(
	struct mutex *mutex);

int
mutex_trylock(
	struct mutex *mutex);
int
mutex_owned(
	struct mutex *mutex);
int
mutex_lock_interruptible(
	struct mutex *mutex);
void
mutex_lock(
	struct mutex *mutex);
void
mutex_unlock(
	struct mutex *mutex);
int
mutex_wait(
	struct mutex *mutex,
	struct wait_queue *condition,
	uint64_t observed,
	uint64_t deadline,
	unsigned flags);

int
rwlock_init(
	struct rwlock *lock,
	enum lock_rank rank,
	const char *name);
void
rwlock_rlock(
	struct rwlock *lock);
void
rwlock_runlock(
	struct rwlock *lock);
void
rwlock_wlock(
	struct rwlock *lock);
void
rwlock_wunlock(
	struct rwlock *lock);
int
rwlock_wowned(
	struct rwlock *lock);

#ifndef KERN_HEADER_DRIVER_ONLY
/* The lock core's own call, which only the kernel uses. */
void
lock_cpus_start(void);
#endif

#endif
