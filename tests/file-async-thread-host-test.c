/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the registry of files that follow readiness in
 * src/kern/vfs/file-async.c, with real threads.
 *
 * tests/file-async-host-test.c runs the worker inside the test's own thread,
 * so it cannot see a window between two callers.  Here the locks are
 * pthread mutexes, the wait queue is a condition variable and the worker is
 * a thread of its own, and two or three threads call the registry at once:
 *
 *   - while the worker is not running, a file cannot be turned on, however
 *     the starts fail meanwhile, and no entry is left behind;
 *   - once it runs, files turned on and off, owners named and changed, and
 *     changes notified, all at once, leave the registry empty, the
 *     credentials counted back to what they were, and the worker alive.
 *
 * cc -std=c99 -O1 -Wall -Wextra -Werror -Iinclude -Isrc -pthread \
 *    -fsanitize=thread tests/file-async-thread-host-test.c -o <out> && <out>
 *
 * -DFILE_ASYNC_TEST_SOURCE=\"path\" tests another copy of file-async.c
 * (mutations).
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <time.h>

#include <uapi/errno.h>
#include <uapi/fcntl.h>

/* Host stubs for the kernel primitives used by src/kern/vfs/file-async.c. */
#define KERN_KERN_ATOMIC_H
#define KERN_KERN_CRED_H
#define KERN_KERN_FILE_H
#define KERN_KERN_KCRT_H
#define KERN_KERN_KMEM_H
#define KERN_KERN_LOCK_H
#define KERN_KERN_PROCESS_H
#define KERN_KERN_SCHED_H
#define KERN_KERN_SIGNAL_H
#define KERN_KERN_THREAD_H
#define KERN_KERN_WAITQ_H
#define KERN_UAPI_SIGNAL_H

#define SCHED_PRIORITY_DEFAULT 8
#define LOCK_RANK_FILE_ASYNC 141

#ifndef O_ASYNC
#error "the host's fcntl.h has no O_ASYNC"
#endif

typedef struct {
	unsigned value;
} atomic_uint_t;

struct spinlock {
	pthread_mutex_t mutex;
};

struct mutex {
	pthread_mutex_t mutex;
};

/* A wait queue: the sequence of its wake-ups, and the lock the sleepers wait on. */
struct wait_queue {
	pthread_mutex_t mutex;
	pthread_cond_t cond;
	uint64_t sequence;
};

struct thread {
	void (*entry)(void *argument);
	pthread_t id;
};

struct process {
	int pid;
	uint64_t generation;
	unsigned uid;
};

struct ucred {
	int refs;
	unsigned uid;
};

struct file;

struct file_ops {
	const void *(*async_key)(struct file *file);
};

struct file {
	const struct file_ops *f_ops;
	unsigned f_flags;
	volatile int f_signal_owner;
	uint64_t f_signal_generation;
	struct ucred *f_signal_cred;
	struct mutex f_lock;
};

/* How many signals the stubs sent, and the processes the stubs know. */
static unsigned sent_total;

#define STUB_PIDS 64
static struct process stub_processes[STUB_PIDS];

/* Whether the stub of kthread_create fails, and the worker's thread. */
static int stub_thread_fail;
static unsigned stub_thread_creations;

static inline unsigned
atomic_load_acquire(const atomic_uint_t *value)
{
	return __atomic_load_n(&value->value, __ATOMIC_ACQUIRE);
}

static inline void
atomic_store_release(atomic_uint_t *value, unsigned next)
{
	__atomic_store_n(&value->value, next, __ATOMIC_RELEASE);
}

static inline unsigned
atomic_fetch_add_relaxed(atomic_uint_t *value, unsigned add)
{
	return __atomic_fetch_add(&value->value, add, __ATOMIC_RELAXED);
}

static inline int
atomic_int_load_acquire(const volatile int *value)
{
	return __atomic_load_n(value, __ATOMIC_ACQUIRE);
}

static inline void
atomic_int_store_release(volatile int *value, int next)
{
	__atomic_store_n(value, next, __ATOMIC_RELEASE);
}

static inline void
spin_init(struct spinlock *lock, int rank, const char *name)
{
	(void)rank;
	(void)name;
	pthread_mutex_init(&lock->mutex, NULL);
}

static inline unsigned long
spin_lock_irqsave(struct spinlock *lock)
{
	pthread_mutex_lock(&lock->mutex);
	return 0UL;
}

static inline void
spin_unlock_irqrestore(struct spinlock *lock, unsigned long irq)
{
	(void)irq;
	pthread_mutex_unlock(&lock->mutex);
}

static inline void
mutex_lock(struct mutex *lock)
{
	pthread_mutex_lock(&lock->mutex);
}

static inline void
mutex_unlock(struct mutex *lock)
{
	pthread_mutex_unlock(&lock->mutex);
}

static inline void
waitq_init(struct wait_queue *queue, const char *name)
{
	(void)name;
	pthread_mutex_init(&queue->mutex, NULL);
	pthread_cond_init(&queue->cond, NULL);
	queue->sequence = 1;
}

/* The sequence is read with the caller's lock held, and moved with the queue's own. */
static inline uint64_t
waitq_sequence(struct wait_queue *queue)
{
	uint64_t sequence;

	pthread_mutex_lock(&queue->mutex);
	sequence = queue->sequence;
	pthread_mutex_unlock(&queue->mutex);
	return sequence;
}

static inline void
waitq_wake_all(struct wait_queue *queue)
{
	pthread_mutex_lock(&queue->mutex);
	queue->sequence++;
	pthread_cond_broadcast(&queue->cond);
	pthread_mutex_unlock(&queue->mutex);
}

/*
 * Sleeps unless the queue moved since the sequence the caller observed, with
 * the caller's lock given up while it sleeps and held again when it returns.
 */
static inline int
waitq_sleep(struct wait_queue *queue, struct spinlock *lock,
    uint64_t observed, uint64_t deadline, unsigned flags)
{
	(void)deadline;
	(void)flags;
	pthread_mutex_lock(&queue->mutex);
	pthread_mutex_unlock(&lock->mutex);
	while (queue->sequence == observed)
		pthread_cond_wait(&queue->cond, &queue->mutex);
	pthread_mutex_unlock(&queue->mutex);
	pthread_mutex_lock(&lock->mutex);
	return 0;
}

static inline void *
kern_malloc(size_t size)
{
	return malloc(size);
}

static inline void
kern_free(void *pointer)
{
	free(pointer);
}

static inline unsigned
file_status_flags_get(const struct file *file)
{
	return file->f_flags;
}

static inline void
file_status_flags_update(struct file *file, int mask, int value)
{
	file->f_flags = (file->f_flags & ~(unsigned)mask) |
	    ((unsigned)value & (unsigned)mask);
}

/* The worker is a thread of this process that starts when thread_start is called. */
static inline int
kthread_create(void (*entry)(void *), void *argument, int priority,
    struct thread **result)
{
	struct thread *thread;

	(void)argument;
	(void)priority;
	if (__atomic_load_n(&stub_thread_fail, __ATOMIC_ACQUIRE))
		return ENOMEM;
	thread = malloc(sizeof(*thread));
	if (thread == NULL)
		return ENOMEM;
	thread->entry = entry;
	__atomic_fetch_add(&stub_thread_creations, 1U, __ATOMIC_RELAXED);
	*result = thread;
	return 0;
}

static void *
stub_thread_main(void *argument)
{
	struct thread *thread;

	thread = argument;
	thread->entry(NULL);
	return NULL;
}

static inline void
thread_start(struct thread *thread)
{
	pthread_create(&thread->id, NULL, stub_thread_main, thread);
	pthread_detach(thread->id);
}

static inline struct process *
process_find_ref(pid_t pid)
{
	if (pid <= 0 || pid >= STUB_PIDS)
		return NULL;
	return &stub_processes[pid];
}

static inline void
process_release(struct process *process)
{
	(void)process;
}

static inline int
signal_send_process(struct process *process, int signo)
{
	(void)process;
	if (signo != SIGIO)
		return EINVAL;
	__atomic_fetch_add(&sent_total, 1U, __ATOMIC_RELAXED);
	return 0;
}

static inline int
signal_cred_may_send(const struct ucred *cred, struct process *process)
{
	if (cred == NULL || process == NULL)
		return 0;
	return cred->uid == 0 || cred->uid == process->uid;
}

static inline int
process_signal_pgrp_id(pid_t pgrp, int signo, const struct ucred *cred)
{
	(void)pgrp;
	(void)cred;
	if (signo != SIGIO)
		return EINVAL;
	__atomic_fetch_add(&sent_total, 1U, __ATOMIC_RELAXED);
	return 0;
}

static inline void
cred_ref(struct ucred *cred)
{
	if (cred != NULL)
		__atomic_fetch_add(&cred->refs, 1, __ATOMIC_RELAXED);
}

static inline void
cred_release(struct ucred *cred)
{
	if (cred != NULL)
		__atomic_fetch_sub(&cred->refs, 1, __ATOMIC_RELAXED);
}

/* The caller's credential: a thread-local choice of the test. */
static __thread struct ucred *stub_current_cred;

static inline struct ucred *
cred_current_ref(void)
{
	cred_ref(stub_current_cred);
	return stub_current_cred;
}

#ifndef FILE_ASYNC_TEST_SOURCE
#define FILE_ASYNC_TEST_SOURCE "../src/kern/vfs/file-async.c"
#endif
#include FILE_ASYNC_TEST_SOURCE

static unsigned failures;

#define CHECK(condition) \
	do { \
		if (!(condition)) { \
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
			failures++; \
		} \
	} while (0)

/* The object the test's files follow, and a second one. */
static int object_a;
static int object_b;

static const void *
key_of_a(struct file *file)
{
	(void)file;
	return &object_a;
}

static const void *
key_of_b(struct file *file)
{
	(void)file;
	return &object_b;
}

static const struct file_ops ops_a = { .async_key = key_of_a };
static const struct file_ops ops_b = { .async_key = key_of_b };

/* The credentials the threads name owners under. */
static struct ucred cred_one = { 1, 500 };
static struct ucred cred_two = { 1, 600 };

#define ROUNDS 3000
#define FILES_PER_THREAD 4

/* One thread's work: its own files, and the loop it runs on them. */
struct worker_job {
	struct file files[FILES_PER_THREAD];
	const struct file_ops *ops;
	struct ucred *cred;
	unsigned wrong;
	int expect_on;
};

/* Turns the thread's own files on and off, many times, and counts every answer that is not expected. */
static void *
toggle_main(void *argument)
{
	struct worker_job *job;
	unsigned round;
	unsigned index;
	int error;

	job = argument;
	stub_current_cred = job->cred;
	for (index = 0; index < FILES_PER_THREAD; index++) {
		memset(&job->files[index], 0, sizeof(job->files[index]));
		pthread_mutex_init(&job->files[index].f_lock.mutex, NULL);
		job->files[index].f_ops = job->ops;
	}

	for (round = 0; round < ROUNDS; round++) {
		index = round % FILES_PER_THREAD;

		/* Names the owner (a process of the thread's user, or a group) and turns on. */
		if ((round & 1U) == 0U) {
			if (file_async_set_owner(&job->files[index],
			    (int)(1U + index), (uint64_t)(1U + index)) != 0)
				job->wrong++;
		} else {
			if (file_async_set_owner(&job->files[index],
			    -(int)(1U + index), 0) != 0)
				job->wrong++;
		}
		error = file_async_set(&job->files[index], 1);
		if (job->expect_on != 0 && error != 0)
			job->wrong++;
		if (job->expect_on == 0 && error != EAGAIN)
			job->wrong++;

		/* The owner changes while the file is on, as a program may do. */
		if (job->expect_on != 0) {
			if (file_async_set_owner(&job->files[index],
			    (int)(5U + index), (uint64_t)(5U + index)) != 0)
				job->wrong++;
		}

		/* A change meanwhile, then off again. */
		if (job->expect_on != 0)
			file_async_notify(job->ops == &ops_a ? (const void *)&object_a : (const void *)&object_b);
		if (file_async_set(&job->files[index], 0) != 0)
			job->wrong++;
	}

	/* The last close of each file. */
	for (index = 0; index < FILES_PER_THREAD; index++)
		file_async_forget(&job->files[index]);
	return NULL;
}

/* Changes of both objects, for as long as the flag says. */
static int notifier_stop;

static void *
notifier_main(void *argument)
{
	(void)argument;
	while (!__atomic_load_n(&notifier_stop, __ATOMIC_ACQUIRE)) {
		file_async_notify(&object_a);
		file_async_notify(&object_b);
	}
	return NULL;
}

/* Calls a start that fails, over and over, from a thread of its own. */
static int starter_stop;
static unsigned starter_succeeded;

static void *
failing_start_main(void *argument)
{
	(void)argument;
	while (!__atomic_load_n(&starter_stop, __ATOMIC_ACQUIRE)) {
		if (file_async_start() == 0)
			__atomic_fetch_add(&starter_succeeded, 1U, __ATOMIC_RELAXED);
	}
	return NULL;
}

/* (a) Without a worker, two threads cannot turn a file on, however the starts fail meanwhile. */
static void
test_no_worker_no_entry(void)
{
	static struct worker_job first;
	static struct worker_job second;
	pthread_t one;
	pthread_t two;
	pthread_t starter;

	file_async_init();
	__atomic_store_n(&stub_thread_fail, 1, __ATOMIC_RELEASE);
	stub_thread_creations = 0;
	first.ops = &ops_a;
	first.cred = &cred_one;
	first.expect_on = 0;
	second.ops = &ops_b;
	second.cred = &cred_two;
	second.expect_on = 0;
	__atomic_store_n(&starter_stop, 0, __ATOMIC_RELEASE);
	starter_succeeded = 0;

	pthread_create(&starter, NULL, failing_start_main, NULL);
	pthread_create(&one, NULL, toggle_main, &first);
	pthread_create(&two, NULL, toggle_main, &second);
	pthread_join(one, NULL);
	pthread_join(two, NULL);
	__atomic_store_n(&starter_stop, 1, __ATOMIC_RELEASE);
	pthread_join(starter, NULL);

	CHECK(first.wrong == 0);
	CHECK(second.wrong == 0);
	CHECK(starter_succeeded == 0);
	CHECK(stub_thread_creations == 0);
	CHECK(file_async_entries == NULL);
	CHECK(atomic_load_acquire(&file_async_count) == 0U);
	CHECK(cred_one.refs == 1);
	CHECK(cred_two.refs == 1);
}

/* Waits until the signals the stubs sent exceed a number, for a while at most. */
static int
wait_for_signals(unsigned above)
{
	struct timespec pause;
	unsigned wait;

	pause.tv_sec = 0;
	pause.tv_nsec = 1000000L;
	for (wait = 0; wait < 5000U; wait++) {
		if (__atomic_load_n(&sent_total, __ATOMIC_RELAXED) > above)
			return 1;
		nanosleep(&pause, NULL);
	}
	return 0;
}

/* (b) With the worker, files turned on and off, owners named and changes notified all at once leave nothing behind. */
static void
test_concurrent_set_and_clear(void)
{
	static struct worker_job first;
	static struct worker_job second;
	static struct file last;
	pthread_t one;
	pthread_t two;
	pthread_t notifier;
	unsigned before;

	CHECK(file_async_start() == 0);
	__atomic_store_n(&stub_thread_fail, 1, __ATOMIC_RELEASE);

	/* A second start while it runs does nothing, and no other worker is made. */
	CHECK(file_async_start() == 0);
	CHECK(stub_thread_creations == 1);

	first.ops = &ops_a;
	first.cred = &cred_one;
	first.expect_on = 1;
	second.ops = &ops_b;
	second.cred = &cred_two;
	second.expect_on = 1;
	__atomic_store_n(&notifier_stop, 0, __ATOMIC_RELEASE);

	pthread_create(&notifier, NULL, notifier_main, NULL);
	pthread_create(&one, NULL, toggle_main, &first);
	pthread_create(&two, NULL, toggle_main, &second);
	pthread_join(one, NULL);
	pthread_join(two, NULL);
	__atomic_store_n(&notifier_stop, 1, __ATOMIC_RELEASE);
	pthread_join(notifier, NULL);

	CHECK(first.wrong == 0);
	CHECK(second.wrong == 0);
	CHECK(file_async_entries == NULL);
	CHECK(atomic_load_acquire(&file_async_count) == 0U);
	CHECK(cred_one.refs == 1);
	CHECK(cred_two.refs == 1);

	/* The worker still serves: a file turned on now is told of a change. */
	memset(&last, 0, sizeof(last));
	pthread_mutex_init(&last.f_lock.mutex, NULL);
	last.f_ops = &ops_a;
	stub_current_cred = &cred_one;
	stub_processes[9].pid = 9;
	stub_processes[9].generation = 77;
	stub_processes[9].uid = 500;
	CHECK(file_async_set_owner(&last, 9, 77) == 0);
	CHECK(file_async_set(&last, 1) == 0);
	before = __atomic_load_n(&sent_total, __ATOMIC_RELAXED);
	file_async_notify(&object_a);
	CHECK(wait_for_signals(before) != 0);
	CHECK(file_async_set(&last, 0) == 0);
	file_async_forget(&last);
	CHECK(cred_one.refs == 1);
}

int
main(void)
{
	unsigned pid;

	for (pid = 0; pid < STUB_PIDS; pid++) {
		stub_processes[pid].pid = (int)pid;
		stub_processes[pid].generation = (uint64_t)pid;
		stub_processes[pid].uid = 500;
	}

	test_no_worker_no_entry();

	/* The start that failed before may succeed now. */
	__atomic_store_n(&stub_thread_fail, 0, __ATOMIC_RELEASE);
	test_concurrent_set_and_clear();

	if (failures != 0) {
		printf("file-async-thread-host-test: %u failure(s)\n", failures);
		return 1;
	}
	printf("file-async-thread-host-test: ok\n");
	return 0;
}
