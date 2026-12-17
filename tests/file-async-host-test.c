/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit test for the registry of files that follow readiness in
 * src/kern/vfs/file-async.c.
 *
 * The kernel primitives are stubs.  The worker thread is run in the test's own
 * thread: when it would sleep, the stub of waitq_sleep jumps back, so that one
 * run of the worker is "send everything that is pending, then stop".  The
 * signals it sends are recorded.
 *
 * cc -std=c99 -O1 -Wall -Wextra -Werror -Iinclude -Isrc \
 *    -fsanitize=address,undefined -fno-sanitize-recover=all \
 *    tests/file-async-host-test.c -o <out> && <out>
 *
 * -DFILE_ASYNC_TEST_SOURCE=\"path\" tests another copy of file-async.c
 * (mutations).
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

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
	int held;
};

struct mutex {
	int held;
};

struct wait_queue {
	uint64_t sequence;
};

struct thread {
	int unused;
};

/* A process of the test: its number, which of that number it is, and whose it is. */
struct process {
	int pid;
	uint64_t generation;
	unsigned uid;
};

/* A credential of the test: the user it names, and how many hold it. */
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

/* What the stubs saw. */
static unsigned stub_spin_held;
static unsigned stub_thread_creations;
static int stub_thread_fail;
static void (*stub_thread_entry)(void *argument);
static jmp_buf stub_worker_exit;
static unsigned stub_sleeps;

#define SENT_MAX 128

static int sent_process[SENT_MAX];
static int sent_group[SENT_MAX];
static unsigned sent_processes;
static unsigned sent_groups;
static struct process stub_process;

/* The credential the calling thread holds when it names an owner. */
static struct ucred *stub_current_cred;

/* The processes the stubs know: pid 1..999 exist, each of one user and one generation. */
#define STUB_PIDS 1000
static unsigned stub_uid[STUB_PIDS];
static unsigned stub_epoch;

/* The group the stubs know: its number and its members' pids. */
#define STUB_GROUP_MEMBERS 8
static int stub_group_id;
static int stub_group_pid[STUB_GROUP_MEMBERS];
static unsigned stub_group_count;

/* Which members of the group the stubs signaled. */
static int sent_member[SENT_MAX];
static unsigned sent_members;

static inline unsigned
atomic_load_acquire(const atomic_uint_t *value)
{
	return value->value;
}

static inline void
atomic_store_release(atomic_uint_t *value, unsigned next)
{
	value->value = next;
}

static inline unsigned
atomic_fetch_add_relaxed(atomic_uint_t *value, unsigned add)
{
	unsigned old;

	old = value->value;
	value->value += add;
	return old;
}

static inline int
atomic_int_load_acquire(const volatile int *value)
{
	return *value;
}

static inline void
atomic_int_store_release(volatile int *value, int next)
{
	*value = next;
}

static inline void
spin_init(struct spinlock *lock, int rank, const char *name)
{
	(void)rank;
	(void)name;
	lock->held = 0;
}

static inline unsigned long
spin_lock_irqsave(struct spinlock *lock)
{
	lock->held++;
	stub_spin_held++;
	return 0UL;
}

static inline void
spin_unlock_irqrestore(struct spinlock *lock, unsigned long irq)
{
	(void)irq;
	lock->held--;
}

static inline void
mutex_lock(struct mutex *lock)
{
	lock->held++;
}

static inline void
mutex_unlock(struct mutex *lock)
{
	lock->held--;
}

static inline void
waitq_init(struct wait_queue *queue, const char *name)
{
	(void)name;
	queue->sequence = 1;
}

static inline uint64_t
waitq_sequence(const struct wait_queue *queue)
{
	return queue->sequence;
}

static inline void
waitq_wake_all(struct wait_queue *queue)
{
	queue->sequence++;
}

/* Gives up the worker's run: the worker found nothing left to send. */
static inline int
waitq_sleep(struct wait_queue *queue, struct spinlock *lock,
    uint64_t observed, uint64_t deadline, unsigned flags)
{
	(void)deadline;
	(void)flags;
	if (queue->sequence != observed)
		return EAGAIN;
	stub_sleeps++;
	lock->held--;
	longjmp(stub_worker_exit, 1);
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

static inline int
kthread_create(void (*entry)(void *), void *argument, int priority,
    struct thread **result)
{
	static struct thread thread;

	(void)argument;
	(void)priority;
	if (stub_thread_fail)
		return ENOMEM;
	stub_thread_creations++;
	stub_thread_entry = entry;
	*result = &thread;
	return 0;
}

static inline void
thread_start(struct thread *thread)
{
	(void)thread;
}

/* Which process the number names now: the epoch moves when the numbers are given to others. */
static uint64_t
stub_generation_of(int pid)
{
	return (uint64_t)pid + 1000U + (uint64_t)stub_epoch * 100000U;
}

static inline struct process *
process_find_ref(pid_t pid)
{
	if (pid >= STUB_PIDS || pid <= 0)
		return NULL;
	stub_process.pid = (int)pid;
	stub_process.generation = stub_generation_of((int)pid);
	stub_process.uid = stub_uid[pid];
	return &stub_process;
}

static inline void
process_release(struct process *process)
{
	(void)process;
}

static inline int
signal_send_process(struct process *process, int signo)
{
	if (signo != SIGIO)
		return EINVAL;
	if (sent_processes < SENT_MAX)
		sent_process[sent_processes++] = process->pid;
	return 0;
}

/* The credential's user may signal the process of its own user, and the superuser any. */
static inline int
signal_cred_may_send(const struct ucred *cred, struct process *process)
{
	if (cred == NULL || process == NULL)
		return 0;
	if (cred->uid == 0)
		return 1;
	return cred->uid == process->uid;
}

static inline int
process_signal_pgrp_id(pid_t pgrp, int signo, const struct ucred *cred)
{
	struct process member;
	unsigned index;

	if (signo != SIGIO)
		return EINVAL;
	if (sent_groups < SENT_MAX)
		sent_group[sent_groups++] = (int)pgrp;
	if ((int)pgrp != stub_group_id)
		return 0;

	/* Each member the credential may signal is signaled. */
	for (index = 0; index < stub_group_count; index++) {
		member.pid = stub_group_pid[index];
		member.generation = stub_generation_of(member.pid);
		member.uid = stub_uid[member.pid];
		if (!signal_cred_may_send(cred, &member))
			continue;
		if (sent_members < SENT_MAX)
			sent_member[sent_members++] = member.pid;
	}
	return 0;
}

static inline void
cred_ref(struct ucred *cred)
{
	if (cred != NULL)
		cred->refs++;
}

static inline void
cred_release(struct ucred *cred)
{
	if (cred != NULL)
		cred->refs--;
}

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

/* The objects the test's files follow. */
static int object_a;
static int object_b;

/* Whether a key was asked for while the file's lock was held, which it must not be. */
static unsigned key_under_lock;

static const void *
key_of_a(struct file *file)
{
	if (file->f_lock.held != 0)
		key_under_lock++;
	return &object_a;
}

static const void *
key_of_b(struct file *file)
{
	if (file->f_lock.held != 0)
		key_under_lock++;
	return &object_b;
}

static const void *
key_none(struct file *file)
{
	(void)file;
	return NULL;
}

static const struct file_ops ops_a = { .async_key = key_of_a };
static const struct file_ops ops_b = { .async_key = key_of_b };
static const struct file_ops ops_none = { .async_key = key_none };
static const struct file_ops ops_plain = { .async_key = NULL };

/* The credentials of the test: the superuser, and two users. */
static struct ucred cred_root = { 1, 0 };
static struct ucred cred_user = { 1, 500 };
static struct ucred cred_other = { 1, 600 };

/* Makes a file of the given operations, that names an owner as the superuser. */
static void
make_file(struct file *file, const struct file_ops *ops, int owner)
{
	memset(file, 0, sizeof(*file));
	file->f_ops = ops;
	stub_current_cred = &cred_root;
	CHECK(file_async_set_owner(file, owner,
	    owner > 0 ? stub_generation_of(owner) : 0) == 0);
}

/* Makes a file whose owner was named under a credential, as of a generation. */
static void
make_file_as(struct file *file, const struct file_ops *ops, int owner,
    uint64_t generation, struct ucred *cred)
{
	memset(file, 0, sizeof(*file));
	file->f_ops = ops;
	stub_current_cred = cred;
	CHECK(file_async_set_owner(file, owner, generation) == 0);
}

/* Runs the worker until it finds nothing left and would sleep. */
static void
run_worker(void)
{
	sent_processes = 0;
	sent_groups = 0;
	sent_members = 0;
	if (setjmp(stub_worker_exit) == 0)
		stub_thread_entry(NULL);
}

/* Starts a case with an empty registry, as the kernel starts, before the worker is. */
static void
case_begin_unstarted(void)
{
	unsigned index;

	file_async_init();
	stub_thread_creations = 0;
	stub_thread_fail = 0;
	stub_thread_entry = NULL;
	stub_spin_held = 0;
	sent_processes = 0;
	sent_groups = 0;
	sent_members = 0;
	key_under_lock = 0;
	stub_epoch = 0;
	stub_group_id = 0;
	stub_group_count = 0;
	stub_current_cred = &cred_root;
	for (index = 0; index < STUB_PIDS; index++)
		stub_uid[index] = 500;
	cred_root.refs = 1;
	cred_user.refs = 1;
	cred_other.refs = 1;
}

/* Starts a case with an empty registry and the worker started, as the kernel runs. */
static void
case_begin(void)
{
	case_begin_unstarted();
	CHECK(file_async_start() == 0);
}

/*
 * Ends a case: the registry holds nothing, no lock is held, and every
 * credential is back to the reference the test itself holds.
 */
static void
case_end(void)
{
	CHECK(file_async_entries == NULL);
	CHECK(atomic_load_acquire(&file_async_count) == 0U);
	CHECK(file_async_lock.held == 0);
	CHECK(key_under_lock == 0);
	CHECK(cred_root.refs == 1);
	CHECK(cred_user.refs == 1);
	CHECK(cred_other.refs == 1);
}

/* (a) A file that names no object answers ENOTTY and keeps the flag clear. */
static void
test_unfollowable_file(void)
{
	struct file file;

	case_begin();
	make_file(&file, &ops_plain, 5);
	CHECK(file_async_set(&file, 1) == ENOTTY);
	CHECK((file.f_flags & O_ASYNC) == 0);
	CHECK(file_async_count.value == 0U);
	CHECK(stub_thread_creations == 1);

	/* A file with no operations at all is the same. */
	file_async_forget(&file);
	make_file(&file, NULL, 5);
	CHECK(file_async_set(&file, 1) == ENOTTY);
	file_async_forget(&file);

	/* A file that has the operation but no object right now is the same. */
	make_file(&file, &ops_none, 5);
	CHECK(file_async_set(&file, 1) == ENOTTY);
	CHECK((file.f_flags & O_ASYNC) == 0);
	file_async_forget(&file);
	case_end();
}

/* (b) Setting turns the flag on once, whatever the number of calls. */
static void
test_set_is_idempotent(void)
{
	struct file file;

	case_begin();
	make_file(&file, &ops_a, 5);
	CHECK(file_async_set(&file, 1) == 0);
	CHECK((file.f_flags & O_ASYNC) != 0);
	CHECK(file_async_count.value == 1U);
	CHECK(file_async_set(&file, 1) == 0);
	CHECK(file_async_count.value == 1U);

	/* The worker was started once. */
	CHECK(stub_thread_creations == 1);

	/* Clearing twice removes one entry, once. */
	CHECK(file_async_set(&file, 0) == 0);
	CHECK((file.f_flags & O_ASYNC) == 0);
	CHECK(file_async_count.value == 0U);
	CHECK(file_async_set(&file, 0) == 0);
	CHECK(file_async_count.value == 0U);
	CHECK(file.f_lock.held == 0);
	file_async_forget(&file);
	case_end();
}

/* (c) A change of the file's object tells its owner, once, and not for another object. */
static void
test_notify_reaches_owner(void)
{
	struct file file;
	uint64_t sequence;

	case_begin();
	make_file(&file, &ops_a, 7);
	CHECK(file_async_set(&file, 1) == 0);

	/* Another object's change tells nobody, and does not wake the worker. */
	sequence = file_async_waitq.sequence;
	file_async_notify(&object_b);
	CHECK(file_async_waitq.sequence == sequence);
	run_worker();
	CHECK(sent_processes == 0);
	CHECK(sent_groups == 0);

	/* The file's object wakes the worker, which tells the owner. */
	file_async_notify(&object_a);
	CHECK(file_async_waitq.sequence != sequence);
	run_worker();
	CHECK(sent_processes == 1);
	CHECK(sent_process[0] == 7);
	CHECK(sent_groups == 0);

	/* Once told, the owner is not told again without a change. */
	run_worker();
	CHECK(sent_processes == 0);

	/* Another change tells it again. */
	file_async_notify(&object_a);
	run_worker();
	CHECK(sent_processes == 1);

	CHECK(file_async_set(&file, 0) == 0);
	file_async_forget(&file);
	case_end();
}

/* (d) A negative owner is a group, and no owner tells nobody. */
static void
test_owner_kinds(void)
{
	struct file group;
	struct file none;

	case_begin();
	make_file(&group, &ops_a, -12);
	make_file(&none, &ops_a, 0);
	CHECK(file_async_set(&group, 1) == 0);
	CHECK(file_async_set(&none, 1) == 0);
	file_async_notify(&object_a);
	run_worker();
	CHECK(sent_groups == 1);
	CHECK(sent_group[0] == 12);
	CHECK(sent_processes == 0);

	/* An owner that is gone is not an error of the worker. */
	CHECK(file_async_set(&group, 0) == 0);
	file_async_forget(&group);
	make_file(&group, &ops_a, 5000);
	CHECK(file_async_set(&group, 1) == 0);
	file_async_notify(&object_a);
	run_worker();
	CHECK(sent_processes == 0);

	CHECK(file_async_set(&group, 0) == 0);
	CHECK(file_async_set(&none, 0) == 0);
	file_async_forget(&group);
	file_async_forget(&none);
	case_end();
}

/* (e) Files that name one owner tell it once; files that name two tell both. */
static void
test_owners_are_deduplicated(void)
{
	struct file first;
	struct file second;
	struct file third;

	case_begin();
	make_file(&first, &ops_a, 7);
	make_file(&second, &ops_a, 7);
	make_file(&third, &ops_b, 8);
	CHECK(file_async_set(&first, 1) == 0);
	CHECK(file_async_set(&second, 1) == 0);
	CHECK(file_async_set(&third, 1) == 0);

	/* One worker serves every file. */
	CHECK(stub_thread_creations == 1);

	file_async_notify(&object_a);
	file_async_notify(&object_b);
	run_worker();
	CHECK(sent_processes == 2);

	file_async_forget(&first);
	file_async_forget(&second);
	file_async_forget(&third);
	case_end();
}

/* (f) A file turned off, or forgotten, tells nobody. */
static void
test_cleared_and_forgotten_files(void)
{
	struct file cleared;
	struct file forgotten;
	struct file kept;

	case_begin();
	make_file(&cleared, &ops_a, 1);
	make_file(&forgotten, &ops_a, 2);
	make_file(&kept, &ops_a, 3);
	CHECK(file_async_set(&cleared, 1) == 0);
	CHECK(file_async_set(&forgotten, 1) == 0);
	CHECK(file_async_set(&kept, 1) == 0);
	CHECK(file_async_count.value == 3U);

	/* A change that is pending when the file goes is not sent for it. */
	file_async_notify(&object_a);
	CHECK(file_async_set(&cleared, 0) == 0);
	file_async_forget(&forgotten);
	CHECK(file_async_count.value == 1U);
	run_worker();
	CHECK(sent_processes == 1);
	CHECK(sent_process[0] == 3);

	/* Forgetting is repeatable and harmless for a file that has no entry. */
	file_async_forget(&forgotten);
	file_async_forget(&cleared);
	CHECK(file_async_count.value == 1U);

	file_async_forget(&kept);
	case_end();
}

/* (g) With no file following anything, a change takes no lock. */
static void
test_notify_without_followers(void)
{
	case_begin();
	file_async_notify(&object_a);
	CHECK(stub_spin_held == 0);
	case_end();
}

/* (h) More owners than one pass carries are all told, over passes. */
static void
test_batches(void)
{
	static struct file files[FILE_ASYNC_BATCH + 8];
	unsigned total;
	unsigned index;

	case_begin();
	for (index = 0; index < FILE_ASYNC_BATCH + 8; index++) {
		make_file(&files[index], &ops_a, (int)index + 1);
		CHECK(file_async_set(&files[index], 1) == 0);
	}
	file_async_notify(&object_a);

	/* One run of the worker goes on until nothing is pending. */
	run_worker();
	total = sent_processes;
	CHECK(total == FILE_ASYNC_BATCH + 8);

	for (index = 0; index < FILE_ASYNC_BATCH + 8; index++) {
		CHECK(file_async_set(&files[index], 0) == 0);
		file_async_forget(&files[index]);
	}
	case_end();
}

/*
 * (i) Until the worker starts, a file cannot be turned on and leaves nothing
 * behind; a worker that fails to start leaves it so; the next try starts it,
 * and once started it is not started again.
 */
static void
test_worker_start(void)
{
	struct file file;

	case_begin_unstarted();
	make_file(&file, &ops_a, 4);

	/* No worker yet: turning on is refused, and nothing stays. */
	CHECK(file_async_set(&file, 1) == EAGAIN);
	CHECK((file.f_flags & O_ASYNC) == 0);
	CHECK(file_async_count.value == 0U);
	CHECK(file_async_entries == NULL);

	/* Turning off what is off needs no worker. */
	CHECK(file_async_set(&file, 0) == 0);

	/* A worker that cannot be created fails the start, and the file stays off. */
	stub_thread_fail = 1;
	CHECK(file_async_start() == ENOMEM);
	CHECK(file_async_set(&file, 1) == EAGAIN);
	CHECK(file_async_entries == NULL);
	CHECK(stub_thread_creations == 0);

	/* The next start creates it, and the file can be turned on. */
	stub_thread_fail = 0;
	CHECK(file_async_start() == 0);
	CHECK(stub_thread_creations == 1);
	CHECK(file_async_set(&file, 1) == 0);
	CHECK(file_async_count.value == 1U);

	/* Starting again does nothing. */
	CHECK(file_async_start() == 0);
	CHECK(stub_thread_creations == 1);

	CHECK(file_async_set(&file, 0) == 0);
	file_async_forget(&file);
	case_end();
}

/* (j) The credential that named the owner decides who is told, and the file's lock is not held for the key. */
static void
test_credential_decides(void)
{
	struct file own;
	struct file foreign;

	case_begin();

	/* A user's file names a process of its own user and one of another. */
	stub_uid[30] = 500;
	stub_uid[31] = 600;
	make_file_as(&own, &ops_a, 30, stub_generation_of(30), &cred_user);
	make_file_as(&foreign, &ops_b, 31, stub_generation_of(31), &cred_user);
	CHECK(file_async_set(&own, 1) == 0);
	CHECK(file_async_set(&foreign, 1) == 0);
	file_async_notify(&object_a);
	file_async_notify(&object_b);
	run_worker();
	CHECK(sent_processes == 1);
	CHECK(sent_process[0] == 30);

	/* The superuser's file reaches a process of any user. */
	file_async_forget(&foreign);
	make_file_as(&foreign, &ops_b, 31, stub_generation_of(31), &cred_root);
	CHECK(file_async_set(&foreign, 1) == 0);
	file_async_notify(&object_b);
	run_worker();
	CHECK(sent_processes == 1);
	CHECK(sent_process[0] == 31);

	file_async_forget(&own);
	file_async_forget(&foreign);
	case_end();
}

/* (k) A process that took over the owner's number is not told. */
static void
test_generation_decides(void)
{
	struct file file;

	case_begin();
	make_file(&file, &ops_a, 40);
	CHECK(file_async_set(&file, 1) == 0);

	/* The process named is still the one with the number: it is told. */
	file_async_notify(&object_a);
	run_worker();
	CHECK(sent_processes == 1);
	CHECK(sent_process[0] == 40);

	/* The number now belongs to another process: nobody is told. */
	stub_epoch++;
	file_async_notify(&object_a);
	run_worker();
	CHECK(sent_processes == 0);

	/* Naming the owner again takes the new process, which is told. */
	stub_current_cred = &cred_root;
	CHECK(file_async_set_owner(&file, 40, stub_generation_of(40)) == 0);
	file_async_notify(&object_a);
	run_worker();
	CHECK(sent_processes == 1);

	file_async_forget(&file);
	case_end();
}

/* (l) Each member of a group is asked of the credential on its own. */
static void
test_group_members_are_asked(void)
{
	struct file file;

	case_begin();
	stub_group_id = 12;
	stub_group_pid[0] = 21;
	stub_group_pid[1] = 22;
	stub_group_pid[2] = 23;
	stub_group_count = 3;
	stub_uid[21] = 500;
	stub_uid[22] = 0;
	stub_uid[23] = 500;

	/* A user reaches the members of its own user, and not the one of the superuser. */
	make_file_as(&file, &ops_a, -12, 0, &cred_user);
	CHECK(file_async_set(&file, 1) == 0);
	file_async_notify(&object_a);
	run_worker();
	CHECK(sent_groups == 1);
	CHECK(sent_members == 2);
	CHECK(sent_member[0] == 21);
	CHECK(sent_member[1] == 23);

	/* Another user reaches none of them. */
	file_async_forget(&file);
	make_file_as(&file, &ops_a, -12, 0, &cred_other);
	CHECK(file_async_set(&file, 1) == 0);
	file_async_notify(&object_a);
	run_worker();
	CHECK(sent_groups == 1);
	CHECK(sent_members == 0);

	/* The superuser reaches all. */
	file_async_forget(&file);
	make_file_as(&file, &ops_a, -12, 0, &cred_root);
	CHECK(file_async_set(&file, 1) == 0);
	file_async_notify(&object_a);
	run_worker();
	CHECK(sent_members == 3);

	file_async_forget(&file);
	case_end();
}

/* (m) The credential is held while the owner is named, and given back with it. */
static void
test_credential_references(void)
{
	struct file file;

	case_begin();
	make_file_as(&file, &ops_a, 7, stub_generation_of(7), &cred_user);
	CHECK(cred_user.refs == 2);
	CHECK(file.f_signal_cred == &cred_user);
	CHECK(file_async_set(&file, 1) == 0);

	/* A send keeps it only while it sends. */
	file_async_notify(&object_a);
	run_worker();
	CHECK(sent_processes == 1);
	CHECK(cred_user.refs == 2);

	/* Naming the owner again drops the credential kept before, and keeps the new one. */
	stub_current_cred = &cred_other;
	CHECK(file_async_set_owner(&file, 7, stub_generation_of(7)) == 0);
	CHECK(cred_user.refs == 1);
	CHECK(cred_other.refs == 2);
	CHECK(file.f_signal_cred == &cred_other);

	/* No owner drops it, and keeps neither owner nor generation. */
	CHECK(file_async_set_owner(&file, 0, 99) == 0);
	CHECK(cred_other.refs == 1);
	CHECK(file.f_signal_cred == NULL);
	CHECK(file.f_signal_owner == 0);
	CHECK(file.f_signal_generation == 0);

	/* The last close gives back what an owner kept, though the file never asked to be told. */
	stub_current_cred = &cred_user;
	CHECK(file_async_set_owner(&file, 7, stub_generation_of(7)) == 0);
	CHECK(cred_user.refs == 2);
	CHECK(file_async_set(&file, 0) == 0);
	file_async_forget(&file);
	CHECK(cred_user.refs == 1);
	CHECK(file.f_signal_cred == NULL);

	/* A caller with no credential names no owner. */
	stub_current_cred = NULL;
	CHECK(file_async_set_owner(&file, 7, stub_generation_of(7)) == EPERM);
	CHECK(file.f_signal_cred == NULL);
	case_end();
}

/* (n) The owner is told once for the same process and credential, and once for each other. */
static void
test_dedup_by_process_and_credential(void)
{
	struct file first;
	struct file second;
	struct file third;
	struct file fourth;

	case_begin();
	stub_uid[7] = 500;
	make_file_as(&first, &ops_a, 7, stub_generation_of(7), &cred_user);
	make_file_as(&second, &ops_a, 7, stub_generation_of(7), &cred_user);
	CHECK(file_async_set(&first, 1) == 0);
	CHECK(file_async_set(&second, 1) == 0);
	file_async_notify(&object_a);
	run_worker();
	CHECK(sent_processes == 1);

	/* Another credential is a sender of its own. */
	make_file_as(&third, &ops_a, 7, stub_generation_of(7), &cred_root);
	CHECK(file_async_set(&third, 1) == 0);
	file_async_notify(&object_a);
	run_worker();
	CHECK(sent_processes == 2);

	/* So is another generation of the number. */
	make_file_as(&fourth, &ops_a, 7, stub_generation_of(7) + 1, &cred_user);
	CHECK(file_async_set(&fourth, 1) == 0);
	file_async_notify(&object_a);
	run_worker();
	CHECK(sent_processes == 2);

	file_async_forget(&first);
	file_async_forget(&second);
	file_async_forget(&third);
	file_async_forget(&fourth);

	/* Two groups of one credential are two owners. */
	make_file_as(&first, &ops_a, -12, 0, &cred_user);
	make_file_as(&second, &ops_a, -13, 0, &cred_user);
	CHECK(file_async_set(&first, 1) == 0);
	CHECK(file_async_set(&second, 1) == 0);
	file_async_notify(&object_a);
	run_worker();
	CHECK(sent_groups == 2);

	file_async_forget(&first);
	file_async_forget(&second);
	case_end();
}

/* (o) An owner without a credential is told nothing. */
static void
test_owner_without_credential(void)
{
	struct file file;

	case_begin();
	memset(&file, 0, sizeof(file));
	file.f_ops = &ops_a;
	file.f_signal_owner = 7;
	CHECK(file_async_set(&file, 1) == 0);
	file_async_notify(&object_a);
	run_worker();
	CHECK(sent_processes == 0);
	CHECK(sent_groups == 0);
	CHECK(file_async_set(&file, 0) == 0);
	file_async_forget(&file);

	/* The same for a group, whose members would have been asked of no one. */
	memset(&file, 0, sizeof(file));
	file.f_ops = &ops_a;
	file.f_signal_owner = -12;
	CHECK(file_async_set(&file, 1) == 0);
	file_async_notify(&object_a);
	run_worker();
	CHECK(sent_groups == 0);
	CHECK(sent_members == 0);
	CHECK(file_async_set(&file, 0) == 0);
	file_async_forget(&file);
	case_end();
}

int
main(void)
{
	test_unfollowable_file();
	test_set_is_idempotent();
	test_notify_reaches_owner();
	test_owner_kinds();
	test_owners_are_deduplicated();
	test_cleared_and_forgotten_files();
	test_notify_without_followers();
	test_batches();
	test_worker_start();
	test_credential_decides();
	test_generation_decides();
	test_group_members_are_asked();
	test_credential_references();
	test_dedup_by_process_and_credential();
	test_owner_without_credential();

	if (failures != 0) {
		printf("file-async-host-test: %u failure(s)\n", failures);
		return 1;
	}
	printf("file-async-host-test: ok\n");
	return 0;
}
