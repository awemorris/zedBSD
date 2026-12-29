/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the kernel's wait for memory on the host.
 *
 * src/kern/vm/pageout.c is included into this file, so the wait runs as it
 * is built.  The clock, the sleep, the signals, the free memory and the
 * report of a long stall are models: a sleep advances the clock to its
 * deadline unless a hook says it was woken or cut.  A tick is a
 * millisecond.
 *
 * It checks that a caller that must not sleep is told ENOMEM at once, that
 * a kill or a retirement ends the wait before and after a sleep, that only
 * an interruptible wait reports EINTR, that the wait gives up after the time
 * limit with one report, and that a wait made while free memory is already
 * at the worker's target sleeps its whole time on a queue nothing wakes.
 *
 * It checks what the limit counts: for a system call of a process, the time
 * the waits slept, added up over every operation of the call and not the
 * time between them, a wait woken at once counting a tick; for a kernel
 * thread and an interruptible wait, the time since the first try.  An
 * operation sleeps once before it is refused.
 *
 * It also checks the wait of a thread marked as ending: it sleeps past a
 * kill and a retirement, to a deadline its process shares, takes a new one
 * only a time limit after the last has passed, and reports a stall only when
 * it did sleep.
 *
 * VM_SHORTAGE_TEST_SOURCE names another copy of pageout.c (the mutation
 * check uses it).  Build and run through tests/vm-shortage-host-test.sh.
 * The last line is "vm-shortage-host-test: PASS".
 */

#ifdef VM_SHORTAGE_TEST_SOURCE
#include VM_SHORTAGE_TEST_SOURCE
#else
#include "../src/kern/vm/pageout.c"
#endif

#include <stdio.h>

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

/* The free pages the reserve is set to, so that the target is three of it. */
#define MINIMUM		100U

/* The thread that waits, and the worker's thread when a case says so. */
static struct thread waiter;
static struct thread worker;
static struct thread *current;
static struct process process;

/* The kernel's own process, whose threads make no system call. */
struct process process0;

/* The clock and what the models say. */
static uint64_t clock_now;
static uint64_t free_pages_now;
static int metadata_owned;
static int kill_pending;

/* What the sleep does, and what it saw. */
static int sleep_result;
static void (*sleep_hook)(void);
static unsigned sleeps;
static struct wait_queue *slept_queue;
static uint64_t slept_deadline;
static unsigned slept_flags;

/* The locks held, the wakes of the worker, and the reports of a stall. */
static unsigned locks_held;
static unsigned worker_wakes;
static unsigned stall_notes;
static enum vm_stall_site stall_site;
static uint64_t stall_ms;

unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	locks_held++;
	return 0;
}

void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long flags)
{
	(void)lock;
	(void)flags;
	CHECK(locks_held != 0);
	locks_held--;
}

uint64_t
waitq_sequence(
	const struct wait_queue *queue)
{
	return queue->sequence;
}

/* Sleeps: the lock of the page-out state is held, and the clock moves on. */
int
waitq_sleep(
	struct wait_queue *queue,
	struct spinlock *condition_lock,
	uint64_t observed,
	uint64_t deadline,
	unsigned flags)
{
	(void)condition_lock;
	(void)observed;
	CHECK(locks_held == 1);
	sleeps++;
	slept_queue = queue;
	slept_deadline = deadline - clock_now;
	slept_flags = flags;
	clock_now = deadline;
	if (sleep_hook != NULL)
		sleep_hook();
	return sleep_result;
}

void
waitq_wake_all(
	struct wait_queue *queue)
{
	if (queue == &pageout_waitq)
		worker_wakes++;
}

uint64_t
sched_ticks(void)
{
	return clock_now;
}

uint64_t
kern_ms_to_ticks(
	uint64_t milliseconds)
{
	return milliseconds;
}

uint64_t
kern_ticks_to_ms(
	uint64_t ticks)
{
	return ticks;
}

int
vm_metadata_owned(void)
{
	return metadata_owned;
}

struct thread *
thread_current(void)
{
	return current;
}

/* A signal is looked for with no lock of the page-out state held. */
int
signal_kill_pending(
	const struct thread *thread)
{
	CHECK(thread == current);
	CHECK(locks_held == 0);
	return kill_pending;
}

void
hal_get_memstat(
	struct hal_memstat *stat)
{
	CHECK(locks_held == 0);
	stat->physical_total = (size_t)262144U * 4096U;
	stat->physical_free = (size_t)free_pages_now * 4096U;
}

size_t
vm_free_min_pages(void)
{
	return MINIMUM;
}

void
vm_commit_stall_note(
	enum vm_stall_site site,
	uint64_t waited_ms)
{
	stall_notes++;
	stall_site = site;
	stall_ms = waited_ms;
}

/* The worker is made once and never run here. */
int
kthread_create(
	void (*entry)(void *),
	void *arg,
	int priority,
	struct thread **result)
{
	(void)entry;
	(void)arg;
	(void)priority;
	*result = &worker;
	return 0;
}

void
thread_start(
	struct thread *thread)
{
	CHECK(thread == &worker);
}

/* The worker is never run, so it reclaims and pauses nowhere. */
int
vm_reclaim_one(
	void)
{
	CHECK(0);
	return 0;
}

/* The walks reclaim is taken to have made. */
void
vm_reclaim_copy_scan_stats(
	struct vm_shortage_stats *output)
{
	output->scans = 3;
	output->scanned = 300;
	output->scan_us = 30;
	output->scan_us_max = 20;
}

void
kern_usleep_range(
	uint32_t minimum,
	uint32_t maximum)
{
	(void)minimum;
	(void)maximum;
	CHECK(0);
}

/* Starts a case: a thread that may sleep, with little memory free. */
static void
begin(void)
{
	static const struct thread clean;

	static const struct process quiet;

	waiter = clean;
	process = quiet;
	waiter.proc = &process;
	current = &waiter;
	pageout_thread = NULL;
	clock_now = 1000;
	free_pages_now = MINIMUM;
	metadata_owned = 0;
	kill_pending = 0;
	sleep_result = EAGAIN;
	sleep_hook = NULL;
	sleeps = 0;
	slept_queue = NULL;
	slept_deadline = 0;
	slept_flags = 0;
	locks_held = 0;
	worker_wakes = 0;
	stall_notes = 0;
}

/* Waits once and reports the answer; the first try starts at zero. */
static int
wait_once(
	uint64_t *started,
	unsigned flags)
{
	int result;

	result = vm_reclaim_wait_retry(started, VM_STALL_ANON_FRAME, flags);
	CHECK(locks_held == 0);
	return result;
}

static void
hook_kill(void)
{
	kill_pending = 1;
}

/* The sleep is woken at once: the clock does not move. */
static void
hook_woken(void)
{
	clock_now -= VM_FREE_WAIT_MS;
}

static void
hook_retire(void)
{
	waiter.terminate_requested = 1;
}

/* A shortage of frames sleeps on the queue the worker wakes, and asks it. */
static void
run_sleeps_when_low(void)
{
	uint64_t started;

	begin();
	started = 0;
	CHECK(wait_once(&started, 0) == 0);
	CHECK(started == 1000);
	CHECK(sleeps == 1);
	CHECK(slept_queue == &free_waitq);
	CHECK(slept_deadline == VM_FREE_WAIT_MS);
	CHECK(worker_wakes >= 1);
}

/* With free memory at the target the whole sleep is taken, every time. */
static void
run_sleeps_when_enough(void)
{
	uint64_t started;
	unsigned tries;
	int result;

	begin();
	free_pages_now = 3U * MINIMUM;
	started = 0;
	result = 0;
	for (tries = 0; tries < 2000 && result == 0; tries++) {
		result = wait_once(&started, 0);
		if (result == 0) {
			CHECK(slept_queue == &retry_waitq);
			CHECK(slept_deadline == VM_FREE_WAIT_MS);
		}
	}
	CHECK(result == ENOMEM);
	CHECK(sleeps == 1000);
	CHECK(worker_wakes == 0);
}

/* The time limit gives ENOMEM with one report, and is counted. */
static void
run_gives_up(void)
{
	struct vm_shortage_stats before;
	struct vm_shortage_stats after;
	uint64_t started;
	unsigned tries;
	int result;

	begin();
	vm_reclaim_get_shortage_stats(&before);
	started = 0;
	result = 0;
	for (tries = 0; tries < 2000 && result == 0; tries++)
		result = wait_once(&started, 0);
	CHECK(result == ENOMEM);
	CHECK(clock_now - 1000 >= VM_STALL_REPORT_MS);
	CHECK(sleeps == VM_STALL_REPORT_MS / VM_FREE_WAIT_MS);

	/* The counts of the walks come with those of the waits. */
	vm_reclaim_get_shortage_stats(&after);
	CHECK(after.scans == 3 && after.scanned == 300);
	CHECK(after.scan_us == 30 && after.scan_us_max == 20);
	CHECK(stall_notes == 1);
	CHECK(stall_site == VM_STALL_ANON_FRAME);
	CHECK(stall_ms >= VM_STALL_REPORT_MS);
	vm_reclaim_get_shortage_stats(&after);
	CHECK(after.timeouts - before.timeouts == 1);
	CHECK(after.waits - before.waits == sleeps);
}

/* A caller that must not sleep is told ENOMEM without sleeping. */
static void
run_no_sleep(void)
{
	uint64_t started;

	begin();
	metadata_owned = 1;
	started = 0;
	CHECK(wait_once(&started, 0) == ENOMEM);
	CHECK(sleeps == 0);

	begin();
	current = NULL;
	CHECK(wait_once(&started, 0) == ENOMEM);
	CHECK(sleeps == 0);

	begin();
	pageout_thread = &waiter;
	CHECK(wait_once(&started, 0) == ENOMEM);
	CHECK(sleeps == 0);

	begin();
	waiter.vm_fault_active = 1;
	CHECK(wait_once(&started, 0) == ENOMEM);
	CHECK(sleeps == 0);
	CHECK(stall_notes == 0);
}

/* A kill or a retirement ends the wait, before the sleep or after it. */
static void
run_leaves(void)
{
	uint64_t started;

	begin();
	kill_pending = 1;
	started = 0;
	CHECK(wait_once(&started, 0) == ENOMEM);
	CHECK(sleeps == 0);

	begin();
	waiter.terminate_requested = 1;
	CHECK(wait_once(&started, 0) == ENOMEM);
	CHECK(sleeps == 0);

	begin();
	sleep_hook = hook_kill;
	started = 0;
	CHECK(wait_once(&started, 0) == ENOMEM);
	CHECK(sleeps == 1);

	begin();
	sleep_hook = hook_retire;
	started = 0;
	CHECK(wait_once(&started, 0) == ENOMEM);
	CHECK(sleeps == 1);
}

/* Only an interruptible wait reports a signal that cut its sleep. */
static void
run_interruptible(void)
{
	uint64_t started;

	begin();
	sleep_result = EINTR;
	started = 0;
	CHECK(wait_once(&started, WAITQ_INTERRUPTIBLE) == EINTR);
	CHECK(slept_flags == WAITQ_INTERRUPTIBLE);

	begin();
	sleep_result = EINTR;
	started = 0;
	CHECK(wait_once(&started, 0) == 0);
	CHECK(slept_flags == 0);

	begin();
	sleep_result = 0;
	started = 0;
	CHECK(wait_once(&started, WAITQ_INTERRUPTIBLE) == 0);
}

/* Marks the waiter as ending, before it has waited. */
static void
begin_ending(void)
{
	begin();
	waiter.vm_exit_deadline = UINT64_MAX;
}

/* An ending thread waits past a kill and a retirement, and then gives up. */
static void
run_ending_ignores_kill(void)
{
	uint64_t started;
	unsigned tries;
	int result;

	begin_ending();
	kill_pending = 1;
	waiter.terminate_requested = 1;
	started = 0;
	result = 0;
	for (tries = 0; tries < 2000 && result == 0; tries++) {
		result = wait_once(&started, 0);
		if (result == 0)
			CHECK(slept_flags == 0);
	}
	CHECK(result == ENOMEM);
	CHECK(sleeps == VM_STALL_REPORT_MS / VM_FREE_WAIT_MS);
	CHECK(process.robust_deadline == 1000 + VM_STALL_REPORT_MS);
	CHECK(waiter.vm_exit_deadline == process.robust_deadline);
	CHECK(stall_notes == 1);
	CHECK(stall_ms >= VM_STALL_REPORT_MS);
}

/*
 * The threads of a process share one deadline: a second thread waits to the
 * first's, one that comes after it gives up without sleeping or reporting,
 * and one that comes a limit later takes a new one.
 */
static void
run_ending_shares_deadline(void)
{
	struct vm_shortage_stats before;
	struct vm_shortage_stats after;
	uint64_t started;

	begin_ending();
	started = 0;
	CHECK(wait_once(&started, 0) == 0);
	CHECK(process.robust_deadline == 1000 + VM_STALL_REPORT_MS);

	clock_now = 5000;
	waiter.vm_exit_deadline = UINT64_MAX;
	started = 0;
	CHECK(wait_once(&started, 0) == 0);
	CHECK(waiter.vm_exit_deadline == 1000 + VM_STALL_REPORT_MS);

	vm_reclaim_get_shortage_stats(&before);
	clock_now = 1000 + VM_STALL_REPORT_MS + 5000;
	waiter.vm_exit_deadline = UINT64_MAX;
	sleeps = 0;
	stall_notes = 0;
	started = 0;
	CHECK(wait_once(&started, 0) == ENOMEM);
	CHECK(sleeps == 0);
	CHECK(stall_notes == 0);
	vm_reclaim_get_shortage_stats(&after);
	CHECK(after.timeouts - before.timeouts == 1);

	clock_now = 1000 + 2 * VM_STALL_REPORT_MS;
	waiter.vm_exit_deadline = UINT64_MAX;
	started = 0;
	CHECK(wait_once(&started, 0) == 0);
	CHECK(process.robust_deadline == 1000 + 3 * VM_STALL_REPORT_MS);
	CHECK(sleeps == 1);
}

/*
 * The waits of a system call add up what they slept over its operations, and
 * nothing of the time between them; an operation after the limit sleeps once
 * and is then refused.
 */
static void
run_call_adds_sleeps(void)
{
	uint64_t started;
	unsigned operation;

	begin();
	free_pages_now = 3U * MINIMUM;
	for (operation = 0; operation < VM_STALL_REPORT_MS / VM_FREE_WAIT_MS; operation++) {
		started = 0;
		CHECK(wait_once(&started, 0) == 0);
		clock_now += 100000;
	}
	CHECK(waiter.vm_shortage_slept == VM_STALL_REPORT_MS);
	CHECK(stall_notes == 0);

	started = 0;
	sleeps = 0;
	CHECK(wait_once(&started, 0) == 0);
	CHECK(sleeps == 1);
	CHECK(wait_once(&started, 0) == ENOMEM);
	CHECK(sleeps == 1);
	CHECK(stall_notes == 1);
	CHECK(stall_ms == VM_STALL_REPORT_MS + VM_FREE_WAIT_MS);
}

/* The time between two tries of one operation is not counted. */
static void
run_call_ignores_work(void)
{
	uint64_t started;

	begin();
	started = 0;
	CHECK(wait_once(&started, 0) == 0);
	clock_now += 10U * VM_STALL_REPORT_MS;
	CHECK(wait_once(&started, 0) == 0);
	CHECK(waiter.vm_shortage_slept == 2U * VM_FREE_WAIT_MS);
}

/* A wait woken at once counts a tick, so that the limit comes. */
static void
run_woken_at_once(void)
{
	uint64_t started;
	unsigned tries;
	int result;

	begin();
	sleep_hook = hook_woken;
	started = 0;
	result = 0;
	for (tries = 0; tries < 2U * VM_STALL_REPORT_MS && result == 0; tries++)
		result = wait_once(&started, 0);
	CHECK(result == ENOMEM);
	CHECK(sleeps == VM_STALL_REPORT_MS);
}

/* A kernel thread and an interruptible wait count from their first try. */
static void
run_counts_from_first_try(void)
{
	uint64_t started;

	begin();
	waiter.proc = &process0;
	started = 0;
	CHECK(wait_once(&started, 0) == 0);
	clock_now += VM_STALL_REPORT_MS;
	CHECK(wait_once(&started, 0) == ENOMEM);
	CHECK(waiter.vm_shortage_slept == 0);

	begin();
	started = 0;
	CHECK(wait_once(&started, WAITQ_INTERRUPTIBLE) == 0);
	clock_now += VM_STALL_REPORT_MS;
	CHECK(wait_once(&started, WAITQ_INTERRUPTIBLE) == ENOMEM);
	CHECK(waiter.vm_shortage_slept == 0);

	/* What a system call slept does not cut the fault of an instruction short. */
	begin();
	waiter.vm_shortage_slept = VM_STALL_REPORT_MS;
	started = 0;
	CHECK(wait_once(&started, WAITQ_INTERRUPTIBLE) == 0);
	CHECK(wait_once(&started, WAITQ_INTERRUPTIBLE) == 0);
}

int
main(void)
{
	run_sleeps_when_low();
	run_sleeps_when_enough();
	run_gives_up();
	run_no_sleep();
	run_leaves();
	run_interruptible();
	run_ending_ignores_kill();
	run_ending_shares_deadline();
	run_call_adds_sleeps();
	run_call_ignores_work();
	run_woken_at_once();
	run_counts_from_first_try();

	printf("vm-shortage-host-test: PASS\n");
	return 0;
}
