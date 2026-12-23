/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the thread_detach system call on the host against a thread that ends
 * at the same time.
 *
 * The kernel source src/kern/syscall.c is included into this file, so the test
 * calls its handler, and src/kern/proc/thread.c is linked beside it, so the
 * thread is reaped by the kernel's thread_wait().  Stand-ins replace what the
 * two call.  The release of the process lock runs a hook, which does what the
 * end of the thread does on another CPU: it reaps the detached thread.
 *
 * It checks that a detach of a running thread only marks it; that one of a
 * thread that has ended reaps it, once; that one whose thread the end of the
 * thread reaps first succeeds too; and that a thread that is detached, is
 * being joined or belongs to another process is refused and left alone.
 *
 * Build and run from the top of the tree (the unused parts of the two sources
 * are left out by the linker):
 *   clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
 *      -isystem $(clang -print-resource-dir)/include -DKERN_UAPI_NATIVE \
 *      -Iinclude -Iinclude/libc -Isrc -ffunction-sections -fdata-sections \
 *      -Wl,--gc-sections tests/thread-detach-race-host-test.c \
 *      src/kern/proc/thread.c -o build/tmp/thread-detach-race-host-test
 *   build/tmp/thread-detach-race-host-test
 *
 * The last line is "thread-detach-race-host-test: PASS".
 */

#include "../src/kern/syscall.c"

int printf(const char *, ...);
void abort(void);

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

/* The thread identifier of the target of every case. */
#define TARGET_TID 7

/* The references of the target before a call: its creator's and the test's. */
#define TARGET_REFS 2U

/* The caller, the target and their processes, laid out by hand. */
static struct process caller_process;
static struct process other_process;
static struct thread caller_thread;
static struct thread target_thread;

/* What runs once, on the release of the process lock, as on another CPU. */
static void (*unlock_hook)(void);

/* How often the task of the target was destroyed: once for each reaping. */
static unsigned destroyed_count;

static void world_init(enum thread_state state);
static intptr_t detach_target(void);
static void retirement_reaps(void);
static void check_reaped(void);
static void test_running(void);
static void test_ended(void);
static void test_ended_reaped_first(void);
static void test_refused(void);

/*
 * Runs every case; a check that does not hold ends the run.
 */
int
main(void)
{
	test_running();
	test_ended();
	test_ended_reaped_first();
	test_refused();

	/* Succeeded: every check held. */
	printf("thread-detach-race-host-test: PASS\n");
	return 0;
}

/*
 * Takes a lock; nothing else runs beside the test.
 */
unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	return 0;
}

/*
 * Releases a lock, letting the other CPU of the case run.
 */
void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long irq)
{
	void (*hook)(void);

	(void)irq;

	/* Only the process lock lets the end of the target go on. */
	if (lock != &caller_process.lock || unlock_hook == NULL)
		return;

	/* The hook runs once, and takes the lock itself. */
	hook = unlock_hook;
	unlock_hook = NULL;
	hook();
}

/*
 * Finds the target by its identifier and takes a reference to it.
 */
struct thread *
thread_find_ref(
	tid_t tid)
{
	/* No other thread is ever asked for. */
	CHECK(tid == TARGET_TID);
	thread_ref(&target_thread);
	return &target_thread;
}

/*
 * Reports a task of the calling thread; its private value is the thread.
 */
hal_task_t
hal_task_get_current(
	void)
{
	return &caller_thread;
}

/*
 * Reports the thread of a task.
 */
void *
hal_task_get_private(
	hal_task_t task)
{
	return task;
}

/*
 * Lets go of the thread of a task.
 */
void
hal_task_set_private(
	hal_task_t task,
	void *value)
{
	CHECK(task == &target_thread);
	CHECK(value == NULL);
}

/*
 * Counts the end of a task.
 */
void
hal_task_destroy(
	hal_task_t task)
{
	CHECK(task == &target_thread);
	destroyed_count++;
}

/*
 * Wakes nobody: no case has a joiner that sleeps.
 */
void
waitq_wake_all(
	struct wait_queue *queue)
{
	(void)queue;
}

/*
 * Releases no credential: the threads have none.
 */
void
cred_release(
	struct ucred *cred)
{
	(void)cred;
}

/*
 * Frees nothing: the test holds a reference to every thread.
 */
void
kern_free(
	void *pointer)
{
	(void)pointer;
	CHECK(0);
}

/*
 * Ends the run at a state the kernel does not go on from.
 */
void
hal_fatal(
	const char *file,
	int line,
	const char *message)
{
	printf("unexpected HAL fatal at %s:%d: %s\n", file, line, message);
	abort();
}

/* Lays out the caller and a target in the given state. */
static void
world_init(
	enum thread_state state)
{
	kern_memset(&caller_process, 0, sizeof(caller_process));
	kern_memset(&other_process, 0, sizeof(other_process));
	kern_memset(&caller_thread, 0, sizeof(caller_thread));
	kern_memset(&target_thread, 0, sizeof(target_thread));

	/* The caller and the target are the two threads of one process. */
	caller_thread.proc = &caller_process;
	caller_thread.tid = TARGET_TID + 1;
	caller_thread.state = THREAD_RUNNING;
	target_thread.proc = &caller_process;
	target_thread.tid = TARGET_TID;
	target_thread.task = &target_thread;
	target_thread.state = state;
	refcount_init(&target_thread.refs, TARGET_REFS);
	caller_process.threads = &target_thread;
	target_thread.proc_next = &caller_thread;
	caller_process.thread_count = 2;

	unlock_hook = NULL;
	destroyed_count = 0;
}

/* Calls thread_detach for the target. */
static intptr_t
detach_target(
	void)
{
	uintptr_t args[6];

	kern_memset(args, 0, sizeof(args));
	args[0] = TARGET_TID;
	return sys_thread_detach_call(args);
}

/* Reaps the detached target, as the end of the thread does. */
static void
retirement_reaps(
	void)
{
	int error;

	/* The mark is what the end of the thread looks at. */
	CHECK(target_thread.detached);
	error = thread_wait(&target_thread, NULL);
	CHECK(error == 0);
}

/* Checks that the target was reaped, once, with one reference gone. */
static void
check_reaped(
	void)
{
	CHECK(target_thread.detached);
	CHECK(target_thread.state == THREAD_DEAD);
	CHECK(destroyed_count == 1);
	CHECK(target_thread.refs.value == TARGET_REFS - 1U);
	CHECK(caller_process.threads == &caller_thread);
	CHECK(caller_process.thread_count == 1);
}

/* A running thread is marked, and reaps itself when it ends. */
static void
test_running(
	void)
{
	world_init(THREAD_RUNNING);
	CHECK(detach_target() == 0);
	CHECK(target_thread.detached);
	CHECK(target_thread.state == THREAD_RUNNING);
	CHECK(destroyed_count == 0);
	CHECK(target_thread.refs.value == TARGET_REFS);
}

/* A thread that ended before is reaped by the call. */
static void
test_ended(
	void)
{
	world_init(THREAD_ZOMBIE);
	CHECK(detach_target() == 0);
	check_reaped();
}

/* The end of the thread sees the mark and reaps the thread before the call does. */
static void
test_ended_reaped_first(
	void)
{
	world_init(THREAD_ZOMBIE);
	unlock_hook = retirement_reaps;
	CHECK(detach_target() == 0);
	CHECK(unlock_hook == NULL);
	check_reaped();
}

/* A thread that is not the caller's to detach stays as it was. */
static void
test_refused(
	void)
{
	/* A thread is detached once. */
	world_init(THREAD_ZOMBIE);
	target_thread.detached = 1;
	CHECK(detach_target() == -EINVAL);
	CHECK(target_thread.state == THREAD_ZOMBIE);
	CHECK(target_thread.refs.value == TARGET_REFS);

	/* A joiner that has it keeps it. */
	world_init(THREAD_ZOMBIE);
	target_thread.join_claimed = 1;
	CHECK(detach_target() == -EINVAL);
	CHECK(!target_thread.detached);
	CHECK(target_thread.state == THREAD_ZOMBIE);
	CHECK(target_thread.refs.value == TARGET_REFS);

	/* Another process has no such thread. */
	world_init(THREAD_ZOMBIE);
	target_thread.proc = &other_process;
	CHECK(detach_target() == -ESRCH);
	CHECK(!target_thread.detached);
	CHECK(target_thread.refs.value == TARGET_REFS);
}
