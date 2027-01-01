/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the kernel's stop of a process on the host and checks how a pending
 * kill and a newer stop generation act on it.
 *
 * The kernel source src/kern/proc/process.c is included into this file, so
 * process_stop_current() and process_continue() run as they are built, over
 * processes this file lays out by hand.  Everything they call outside the
 * file is replaced here by a function that records the call.  The spin locks
 * are replaced by ones that refuse a second take of a lock held.  A sleep is
 * a function that gives the lock up, runs the hook of the case (the other
 * side of the race), and takes the lock again.
 *
 * The cases check that:
 *   - a thread with a kill pending neither starts nor joins a stop, and ends
 *     the stop under way and wakes its sleepers (H1, H2a);
 *   - a thread that sees a kill after a wake ends the stop (H2b, H3);
 *   - a stop that is not interrupted by a kill still completes and is
 *     reported once (H4);
 *   - a thread that slept through a generation counts itself in a newer one
 *     (H5);
 *   - a cancel between the completed stop and its notification suppresses
 *     the notification (H6);
 *   - a kill for a sibling thread does not end the stop (H7);
 *   - a thread that exec retires leaves the stop without ending it, whether
 *     it left a sleep (H9), arrived before the stop or while it was under
 *     way (H10, H10b), or has a kill pending as well (H11); the stop stays
 *     for the threads that remain and completes without the retired one
 *     (H12), also when two threads leave one after the other and the
 *     third completes it (H13);
 *   - a stop of a traced process that no thread took through
 *     process_trace_stop() leaves the tracer's record (the thread that
 *     completed it, the signal kind, the stop signal), and a stop a trace
 *     stop joined keeps the record of the trace stop (H14, H14b, H15, H16);
 *   - no lock is held when a call returns, and the kill is read under the
 *     process lock (H8, checked in every case).
 *
 * It does not include the C library of the host: the kernel's own headers
 * are read (KERN_UAPI_NATIVE), and the host C library is only linked, for
 * printf and abort.
 *
 * Build and run from the top of the tree:
 *   clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
 *      -isystem $(clang -print-resource-dir)/include -DKERN_UAPI_NATIVE \
 *      -DKERN_PROCESS_TEST -DKERN_TEST_CHECKPOINTS -Iinclude \
 *      -Iinclude/libc -Isrc tests/process-stop-kill-host-test.c \
 *      -o build/tmp/process-stop-kill-host-test
 *   build/tmp/process-stop-kill-host-test
 *
 * -DPROCESS_STOP_KILL_TEST_SOURCE=\"path\" tests another copy of process.c
 * (the mutation check does).  The last line is
 * "process-stop-kill-host-test: PASS".
 */

#ifdef PROCESS_STOP_KILL_TEST_SOURCE
#include PROCESS_STOP_KILL_TEST_SOURCE
#else
#include "../src/kern/proc/process.c"
#endif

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

#define KILL_BIT	((sigset_t)1ULL << ((unsigned)SIGKILL - 1U))

/* A lock this test can see held. */
#define LOCK_SLOTS 64
static struct spinlock *held_locks[LOCK_SLOTS];

unsigned long
spin_lock_irqsave(struct spinlock *lock)
{
	unsigned index;

	for (index = 0; index < LOCK_SLOTS; index++)
		CHECK(held_locks[index] != lock);
	for (index = 0; index < LOCK_SLOTS; index++) {
		if (held_locks[index] == NULL) {
			held_locks[index] = lock;
			return 0;
		}
	}
	CHECK(0);
	return 0;
}

void
spin_unlock_irqrestore(struct spinlock *lock, unsigned long irq)
{
	unsigned index;

	(void)irq;
	for (index = 0; index < LOCK_SLOTS; index++) {
		if (held_locks[index] == lock) {
			held_locks[index] = NULL;
			return;
		}
	}
	CHECK(0);
}

/* Reports whether a lock is held. */
static int
lock_held(const struct spinlock *lock)
{
	unsigned index;

	for (index = 0; index < LOCK_SLOTS; index++) {
		if (held_locks[index] == lock)
			return 1;
	}
	return 0;
}

/* Reports whether any lock is held. */
static int
locks_held(void)
{
	unsigned index;

	for (index = 0; index < LOCK_SLOTS; index++) {
		if (held_locks[index] != NULL)
			return 1;
	}
	return 0;
}

static struct thread *current_thread;

struct thread *
thread_current(void)
{
	return current_thread;
}

/* What the stubs saw. */
#define RECORD_SLOTS 16
static struct thread *woken[RECORD_SLOTS];
static unsigned woken_count;
static struct thread *interrupted[RECORD_SLOTS];
static unsigned interrupted_count;
static unsigned kill_queries;
static unsigned stopped_reports;
static unsigned stopped_generation;
static unsigned continued_reports;
static unsigned plain_sleeps;
static unsigned notify_sleeps;

/* The other side of the race, run while a thread sleeps. */
static void (*sleep_hook)(unsigned sleeps);
static void (*checkpoint_hook)(void);

void
sched_wakeup(struct thread *thread)
{
	CHECK(woken_count < RECORD_SLOTS);
	woken[woken_count++] = thread;
}

void
sched_interrupt(struct thread *thread)
{
	CHECK(interrupted_count < RECORD_SLOTS);
	interrupted[interrupted_count++] = thread;
}

/* Reports whether the thread was recorded in the list. */
static int
listed(struct thread *const *list, unsigned count, const struct thread *thread)
{
	unsigned index;

	for (index = 0; index < count; index++) {
		if (list[index] == thread)
			return 1;
	}
	return 0;
}

/*
 * Answers like the real one: the kill of the thread or of its process,
 * read under the lock of the process.
 */
int
signal_kill_pending_locked(const struct thread *thread)
{
	kill_queries++;
	CHECK(thread->proc != NULL);
	CHECK(lock_held(&thread->proc->lock));
	if (((thread->signal_pending | thread->proc->signal_pending) &
	    KILL_BIT) != 0)
		return 1;
	return 0;
}

/* A sleep that gives the lock up; a loop that sleeps again and again fails. */
#define SLEEP_LIMIT 4

void
sched_sleep_locked(uint64_t deadline, struct spinlock *lock)
{
	(void)deadline;
	CHECK(lock_held(lock));
	plain_sleeps++;
	CHECK(plain_sleeps + notify_sleeps <= SLEEP_LIMIT);
	spin_unlock_irqrestore(lock, 0);
	if (sleep_hook != NULL)
		sleep_hook(plain_sleeps + notify_sleeps);
	(void)spin_lock_irqsave(lock);
}

/* The real one calls the notification after the lock is given up. */
void
sched_sleep_locked_notify(uint64_t deadline, struct spinlock *lock,
    void (*notify)(void *), void *argument)
{
	(void)deadline;
	CHECK(lock_held(lock));
	notify_sleeps++;
	CHECK(plain_sleeps + notify_sleeps <= SLEEP_LIMIT);
	spin_unlock_irqrestore(lock, 0);
	notify(argument);
	if (sleep_hook != NULL)
		sleep_hook(plain_sleeps + notify_sleeps);
	(void)spin_lock_irqsave(lock);
}

/* The job control reports to the parent, counted by their code. */
static struct process *report_process;

int
signal_send_process_info(struct process *process, int signo,
    const struct signal_info *info)
{
	CHECK(signo == SIGCHLD);
	if (info->code == CLD_STOPPED) {
		stopped_reports++;
		stopped_generation = report_process->stop_generation;
	} else if (info->code == CLD_CONTINUED) {
		continued_reports++;
	} else {
		CHECK(0);
	}
	(void)process;
	return 0;
}

void
kern_test_checkpoint(enum kern_test_checkpoint_id id, void *object)
{
	(void)object;
	if (id == KERN_TEST_PROCESS_STOP_CALLBACK_BEFORE_NOTIFY &&
	    checkpoint_hook != NULL)
		checkpoint_hook();
}

void
waitq_wake_all(struct wait_queue *queue)
{
	(void)queue;
}

uint64_t waitq_sequence(const struct wait_queue *queue)
{ (void)queue; return 0; }
int waitq_sleep(struct wait_queue *queue, struct spinlock *lock,
    uint64_t observed, uint64_t deadline, unsigned flags)
{ (void)queue; (void)lock; (void)observed; (void)deadline; (void)flags;
  CHECK(0); return 0; }

/* The calls that these tests do not look at. */
void tty_detach_process(struct process *process) { (void)process; }
void process_timer_cleanup(struct process *process) { (void)process; }
void sched_exit_current(void) { abort(); __builtin_unreachable(); }
int
hal_task_set_single_step(hal_task_t task, int enable)
{ (void)task; (void)enable; return 0; }
void sysv_ipc_process_exit(struct process *process) { (void)process; }
void filedesc_destroy(struct filedesc *files) { (void)files; }
void cwdinfo_release(struct cwdinfo *cwd) { (void)cwd; }
void cred_release(struct ucred *cred) { (void)cred; }
void vmspace_put(struct vmspace *vmspace) { (void)vmspace; }
void vmspace_put_deferred(struct vmspace *vmspace) { (void)vmspace; }
void vmspace_set_teardown_hook(struct vmspace *vmspace, void (*hook)(void *),
    void *argument)
{ (void)vmspace; (void)hook; (void)argument; }
void vmspace_borrow_begin(struct vmspace *vmspace) { (void)vmspace; }
void vmspace_borrow_end(struct vmspace *vmspace) { (void)vmspace; }
int vmspace_is_borrowed(struct vmspace *vmspace) { (void)vmspace; return 0; }
unsigned vmspace_reap_owned(void (*hook)(void *), void *argument)
{ (void)hook; (void)argument; return 0; }
int vm_phys_take(size_t pages, enum vm_phys_floor floor)
{ (void)pages; (void)floor; return 0; }
void vm_phys_settle(size_t pages) { (void)pages; }
void sched_notify_task(hal_task_t task) { (void)task; }
void sandbox_free(struct sandbox *sandbox) { (void)sandbox; }
int signal_send_process(struct process *process, int signo)
{ (void)process; (void)signo; return 0; }
void signal_kill_thread_locked(struct thread *thread) { (void)thread; }
int signal_cred_may_send(const struct ucred *sender_cred,
    struct process *target)
{ (void)sender_cred; (void)target; return 1; }
void sched_wait_task(void) { CHECK(0); }
void thread_ref(struct thread *thread) { (void)thread; }
void thread_release(struct thread *thread) { (void)thread; }
uint64_t kern_ms_to_ticks(uint64_t ms) { return ms; }
uint64_t sched_ticks(void) { return 0; }
uint64_t sched_perf_counter(void) { return 0; }
void sched_sleep(uint64_t deadline) { (void)deadline; CHECK(0); }
void kern_free(void *pointer) { (void)pointer; }
void robust_release_current(void) { }
void hal_fatal(const char *file, int line, const char *message)
{
	printf("unexpected HAL fatal at %s:%d: %s\n", file, line, message);
	abort();
}

/*
 * Symbols the rest of process.c names, which the paths run here never call.
 */
#define UNUSED_STUB(name)						\
	__asm__(".globl " #name "\n" #name ": ud2\n")
UNUSED_STUB(clock_ticks_ceil);
UNUSED_STUB(kern_init_ended);
UNUSED_STUB(cred_alloc_root);
UNUSED_STUB(cred_may_trace);
UNUSED_STUB(cred_ref);
UNUSED_STUB(cwdinfo_clone);
UNUSED_STUB(filedesc_clone);
UNUSED_STUB(filedesc_create);
UNUSED_STUB(filedesc_set_limit);
UNUSED_STUB(hal_task_set_debug_points);
UNUSED_STUB(hal_irq_disable);
UNUSED_STUB(hal_irq_enable);
UNUSED_STUB(hal_task_destroy);
UNUSED_STUB(hal_task_fork_current);
UNUSED_STUB(hal_task_get_current);
UNUSED_STUB(hal_task_set_private);
UNUSED_STUB(kern_calloc);
UNUSED_STUB(kern_clock_timer_armed);
UNUSED_STUB(kernel_wait_task);
UNUSED_STUB(kthread_create);
UNUSED_STUB(resource_limits_default);
UNUSED_STUB(sched_yield);
UNUSED_STUB(signal_fatal_pending);
UNUSED_STUB(signal_fork);
UNUSED_STUB(thread_fork);
UNUSED_STUB(thread_start);
UNUSED_STUB(thread_wait);
UNUSED_STUB(vmspace_fork);
UNUSED_STUB(vmspace_reap_pending);
UNUSED_STUB(vmspace_reap_report);
UNUSED_STUB(vmspace_ref);
UNUSED_STUB(kern_logf);
UNUSED_STUB(vmspace_set_reaper_notify);
UNUSED_STUB(vm_object_retire_pending);
UNUSED_STUB(vm_object_set_retire_notify);
UNUSED_STUB(spin_init);
UNUSED_STUB(mutex_init);
UNUSED_STUB(waitq_init);
struct vmspace kernel_vmspace;
struct thread thread0;

/* A process with two threads and a parent, laid out by hand. */
static struct process parent;
static struct process proc;
static struct thread thread_a;
static struct thread thread_b;
static struct thread thread_c;

/* Starts a case; the process has one thread, or two when asked. */
static void
world_init(
	int two_threads)
{
	unsigned index;

	for (index = 0; index < LOCK_SLOTS; index++)
		held_locks[index] = NULL;
	kern_memset(&thread0, 0, sizeof(thread0));
	kern_memset(&parent, 0, sizeof(parent));
	kern_memset(&proc, 0, sizeof(proc));
	kern_memset(&thread_a, 0, sizeof(thread_a));
	kern_memset(&thread_b, 0, sizeof(thread_b));
	kern_memset(&thread_c, 0, sizeof(thread_c));

	parent.pid = 1;
	parent.state = PROCESS_RUNNING;
	proc.pid = 30;
	proc.state = PROCESS_RUNNING;
	proc.trace_signal = -1;
	proc.parent = &parent;
	proc.threads = &thread_a;
	proc.thread_count = 1;
	thread_a.proc = &proc;
	thread_a.tid = 300;
	thread_a.task = &thread_a;
	thread_a.state = THREAD_RUNNING;
	thread_b.proc = &proc;
	thread_b.tid = 301;
	thread_b.task = &thread_b;
	thread_b.state = THREAD_RUNNING;
	thread_c.proc = &proc;
	thread_c.tid = 302;
	thread_c.task = &thread_c;
	thread_c.state = THREAD_RUNNING;
	if (two_threads) {
		thread_a.proc_next = &thread_b;
		proc.thread_count = 2;
	}

	woken_count = 0;
	interrupted_count = 0;
	kill_queries = 0;
	stopped_reports = 0;
	stopped_generation = 0;
	continued_reports = 0;
	plain_sleeps = 0;
	notify_sleeps = 0;
	sleep_hook = NULL;
	checkpoint_hook = NULL;
	report_process = &proc;
	current_thread = &thread_a;
}

/* Checks the state of a process whose stop has ended. */
static void
check_not_stopped(void)
{
	CHECK(!locks_held());
	CHECK(proc.stop_requested == 0);
	CHECK(proc.state == PROCESS_RUNNING);
	CHECK(proc.wait_stopped == 0);
	CHECK(proc.stop_target_count == 0);
	CHECK(proc.stop_ack_count == 0);
}

/* H1: a thread with a kill pending does not start a stop. */
static void
test_kill_before_stop(
	int to_process)
{
	world_init(0);
	if (to_process)
		proc.signal_pending = KILL_BIT;
	else
		thread_a.signal_pending = KILL_BIT;

	process_stop_current(SIGSTOP);

	check_not_stopped();
	CHECK(proc.stop_generation == 0);
	CHECK(plain_sleeps == 0);
	CHECK(notify_sleeps == 0);
	CHECK(interrupted_count == 0);
	CHECK(kill_queries >= 1);
	CHECK(stopped_reports == 0);
}

/* H2a: a thread with a kill pending ends the stop of a generation under way. */
static void
test_kill_ends_open_stop(void)
{
	world_init(1);
	proc.stop_requested = 1;
	proc.stop_generation = 5;
	proc.stop_target_count = 2;
	proc.stop_ack_count = 1;
	thread_a.stop_generation = 4;
	thread_b.stop_generation = 5;
	thread_b.state = THREAD_SLEEPING;
	proc.signal_pending = KILL_BIT;

	process_stop_current(0);

	check_not_stopped();
	CHECK(listed(woken, woken_count, &thread_b));
	CHECK(!listed(woken, woken_count, &thread_a));
	CHECK(thread_a.stop_generation == 4);
	CHECK(plain_sleeps == 0);
	CHECK(notify_sleeps == 0);
}

/* H2b: a thread of a stopped process that sees a kill after a wake. */
static void
hook_kill_process(
	unsigned sleeps)
{
	CHECK(sleeps == 1);
	proc.signal_pending |= KILL_BIT;
}

static void
test_kill_in_stopped_loop(void)
{
	world_init(1);
	proc.stop_requested = 1;
	proc.stop_generation = 5;
	proc.stop_target_count = 2;
	proc.stop_ack_count = 2;
	proc.state = PROCESS_STOPPED;
	proc.wait_stopped = 1;
	thread_a.stop_generation = 5;
	thread_b.stop_generation = 5;
	thread_b.state = THREAD_SLEEPING;
	sleep_hook = hook_kill_process;

	process_stop_current(0);

	check_not_stopped();
	CHECK(plain_sleeps == 1);
	CHECK(notify_sleeps == 0);
	CHECK(listed(woken, woken_count, &thread_b));
}

/* H3: a kill comes while the thread sleeps with the stop reported. */
static void
hook_kill_thread(
	unsigned sleeps)
{
	CHECK(sleeps == 1);
	thread_a.signal_pending |= KILL_BIT;
}

static void
test_kill_after_report(void)
{
	world_init(0);
	sleep_hook = hook_kill_thread;

	process_stop_current(SIGSTOP);

	check_not_stopped();
	CHECK(stopped_reports == 1);
	CHECK(plain_sleeps + notify_sleeps == 1);
	CHECK(notify_sleeps == 1);
}

/* H4: a stop with no kill completes, is reported once, and is continued. */
static void
hook_continue(
	unsigned sleeps)
{
	CHECK(sleeps == 1);
	CHECK(!locks_held());

	/* The sender of a SIGCONT counts it before it ends the stop. */
	proc.continue_sequence++;
	CHECK(process_continue(&proc, 1) == 1);
}

static void
test_stop_and_continue(void)
{
	world_init(0);
	sleep_hook = hook_continue;

	process_stop_current(SIGSTOP);

	CHECK(!locks_held());
	CHECK(proc.stop_requested == 0);
	CHECK(proc.state == PROCESS_RUNNING);
	CHECK(proc.stop_generation == 1);
	CHECK(stopped_reports == 1);
	CHECK(continued_reports == 1);
	CHECK(proc.wait_continued == 1);
	CHECK(proc.wait_status == ((SIGSTOP << 8) | 0x7f));
	CHECK(plain_sleeps == 0);
	CHECK(notify_sleeps == 1);
}

/*
 * H5: a thread that slept through a generation counts itself in the next.
 *
 * The other thread starting the next generation is written into the fields
 * its first arrival sets, while the sleeper has the lock given up.
 */
static void
hook_next_generation(
	unsigned sleeps)
{
	if (sleeps == 1) {
		unsigned generation;

		CHECK(process_continue(&proc, 0) == 0);
		generation = proc.stop_generation + 1;
		proc.stop_generation = generation;
		proc.stop_requested = 1;
		proc.stop_signo = SIGSTOP;
		proc.stop_target_count = 2;
		proc.stop_ack_count = 1;
		thread_b.stop_generation = generation;
		thread_b.state = THREAD_SLEEPING;
		return;
	}
	CHECK(process_continue(&proc, 0) == 1);
}

static void
test_next_generation(void)
{
	world_init(1);
	sleep_hook = hook_next_generation;

	process_stop_current(SIGSTOP);

	CHECK(!locks_held());
	CHECK(proc.stop_requested == 0);
	CHECK(proc.state == PROCESS_RUNNING);
	CHECK(proc.stop_generation == 2);
	CHECK(thread_a.stop_generation == 2);
	CHECK(stopped_reports == 1);
	CHECK(stopped_generation == 2);
	CHECK(plain_sleeps == 1);
	CHECK(notify_sleeps == 1);
}

/* H6: a cancel between the completed stop and the report suppresses it. */
static void
checkpoint_kill_and_continue(void)
{
	CHECK(!locks_held());
	proc.signal_pending |= KILL_BIT;
	CHECK(process_continue(&proc, 0) == 1);
}

static void
test_cancel_before_report(void)
{
	world_init(0);
	checkpoint_hook = checkpoint_kill_and_continue;

	process_stop_current(SIGSTOP);

	check_not_stopped();
	CHECK(stopped_reports == 0);
	CHECK(plain_sleeps + notify_sleeps == 1);
}

/* H7: a kill for a sibling thread does not end the stop. */
static void
hook_sibling_kill(
	unsigned sleeps)
{
	CHECK(sleeps == 1);
	CHECK(proc.stop_requested == 1);
	CHECK(process_continue(&proc, 0) == 0);
}

static void
test_sibling_kill(void)
{
	world_init(1);
	thread_b.signal_pending = KILL_BIT;
	sleep_hook = hook_sibling_kill;

	process_stop_current(SIGSTOP);

	check_not_stopped();
	CHECK(proc.stop_generation == 1);
	CHECK(listed(interrupted, interrupted_count, &thread_b));
	CHECK(plain_sleeps == 1);
	CHECK(notify_sleeps == 0);
}

/*
 * Starts a stop under way that a thread about to retire (thread A) has
 * acknowledged and sleeps in, with the thread that execs (thread B) not yet
 * at its safe point.
 */
static void
world_retire(void)
{
	world_init(1);
	proc.stop_requested = 1;
	proc.stop_generation = 5;
	proc.stop_signo = SIGSTOP;
	proc.stop_target_count = 2;
	proc.stop_ack_count = 1;
	thread_a.stop_generation = 5;
	thread_b.stop_generation = 4;
}

/* H9: a thread retired while it sleeps in a stop leaves without ending it. */
static void
hook_retire(
	unsigned sleeps)
{
	CHECK(sleeps == 1);
	CHECK(!locks_held());
	thread_a.terminate_requested = 1;
}

static void
test_retire_in_stop(void)
{
	world_retire();
	sleep_hook = hook_retire;

	process_stop_current(0);

	CHECK(!locks_held());
	CHECK(proc.stop_requested == 1);
	CHECK(proc.state == PROCESS_RUNNING);
	CHECK(proc.stop_generation == 5);
	CHECK(proc.stop_target_count == 2);
	CHECK(proc.stop_ack_count == 1);
	CHECK(plain_sleeps == 1);
	CHECK(notify_sleeps == 0);
	CHECK(woken_count == 0);
	CHECK(continued_reports == 0);
	CHECK(stopped_reports == 0);
}

/* H10: a thread already retired starts a stop but does not acknowledge it. */
static void
test_retire_starts_stop(void)
{
	world_init(1);
	thread_a.terminate_requested = 1;

	process_stop_current(SIGSTOP);

	CHECK(!locks_held());
	CHECK(proc.stop_requested == 1);
	CHECK(proc.stop_generation == 1);
	CHECK(proc.stop_signo == SIGSTOP);
	CHECK(proc.stop_target_count == 2);
	CHECK(proc.stop_ack_count == 0);
	CHECK(proc.state == PROCESS_RUNNING);
	CHECK(listed(interrupted, interrupted_count, &thread_b));
	CHECK(!listed(interrupted, interrupted_count, &thread_a));
	CHECK(plain_sleeps == 0);
	CHECK(notify_sleeps == 0);
	CHECK(stopped_reports == 0);
}

/* H10b: a thread already retired does not join a stop under way. */
static void
test_retire_joins_stop(void)
{
	world_retire();
	thread_a.stop_generation = 4;
	thread_a.terminate_requested = 1;

	process_stop_current(0);

	CHECK(!locks_held());
	CHECK(proc.stop_requested == 1);
	CHECK(proc.stop_target_count == 2);
	CHECK(proc.stop_ack_count == 1);
	CHECK(thread_a.stop_generation == 4);
	CHECK(proc.state == PROCESS_RUNNING);
	CHECK(plain_sleeps == 0);
	CHECK(notify_sleeps == 0);
	CHECK(stopped_reports == 0);
}

/* H11: a kill on a retired thread still ends the stop. */
static void
hook_retire_and_kill(
	unsigned sleeps)
{
	CHECK(sleeps == 1);
	thread_a.terminate_requested = 1;
	proc.signal_pending |= KILL_BIT;
}

static void
test_retire_and_kill(void)
{
	/* Both are seen at the entry. */
	world_retire();
	thread_a.terminate_requested = 1;
	thread_b.state = THREAD_SLEEPING;
	proc.signal_pending = KILL_BIT;

	process_stop_current(0);

	check_not_stopped();
	CHECK(listed(woken, woken_count, &thread_b));
	CHECK(plain_sleeps == 0);
	CHECK(notify_sleeps == 0);

	/* Both come while the thread sleeps in the stop. */
	world_retire();
	thread_b.state = THREAD_SLEEPING;
	sleep_hook = hook_retire_and_kill;

	process_stop_current(0);

	check_not_stopped();
	CHECK(listed(woken, woken_count, &thread_b));
	CHECK(plain_sleeps == 1);
	CHECK(notify_sleeps == 0);
}

/*
 * H12: the thread that execs completes the stop once the retired one has
 * left.  The retired thread's exit takes it out of the generation.
 */
static void
hook_complete_stop(
	unsigned sleeps)
{
	CHECK(sleeps == 1);
	CHECK(!locks_held());
	CHECK(proc.state == PROCESS_STOPPED);
	CHECK(proc.stop_target_count == 1);
	CHECK(proc.stop_ack_count == 1);
	CHECK(proc.wait_stopped == 1);
	CHECK(proc.wait_status == ((SIGSTOP << 8) | 0x7f));
	CHECK(stopped_reports == 1);
	CHECK(stopped_generation == 5);

	/* The sender of a SIGCONT counts it before it ends the stop. */
	proc.continue_sequence++;
	CHECK(process_continue(&proc, 1) == 1);
}

static void
test_retire_then_exec_stops(void)
{
	unsigned long irq;

	world_retire();
	sleep_hook = hook_retire;
	process_stop_current(0);
	CHECK(proc.stop_requested == 1);
	CHECK(plain_sleeps == 1);

	/* The retired thread exits; the stop is not ended. */
	irq = spin_lock_irqsave(&proc.lock);
	process_thread_exit_publish_locked(&proc, &thread_a);
	spin_unlock_irqrestore(&proc.lock, irq);
	CHECK(proc.stop_requested == 1);
	CHECK(proc.stop_target_count == 1);
	CHECK(proc.stop_ack_count == 0);

	/* The thread that execs takes the stop on its way back. */
	plain_sleeps = 0;
	sleep_hook = hook_complete_stop;
	current_thread = &thread_b;
	process_stop_current(0);

	CHECK(!locks_held());
	CHECK(proc.stop_requested == 0);
	CHECK(proc.state == PROCESS_RUNNING);
	CHECK(stopped_reports == 1);
	CHECK(continued_reports == 1);
	CHECK(notify_sleeps == 1);
}

/*
 * H13: three threads.  A and B have acknowledged and sleep; X, the thread
 * that execs, has not.  A is retired and leaves: its exit wakes B, which
 * sleeps again because the stop is not complete.  B is retired in its turn
 * and leaves.  The acknowledgement of X then completes the stop, which is
 * reported once.
 */
static void
hook_retire_current(
	unsigned sleeps)
{
	CHECK(sleeps == 1);
	CHECK(!locks_held());
	current_thread->terminate_requested = 1;
}

static void
test_retire_three_threads(void)
{
	unsigned long irq;

	world_init(1);
	thread_b.proc_next = &thread_c;
	proc.thread_count = 3;
	proc.stop_requested = 1;
	proc.stop_generation = 5;
	proc.stop_signo = SIGSTOP;
	proc.stop_target_count = 3;
	proc.stop_ack_count = 2;
	thread_a.stop_generation = 5;
	thread_b.stop_generation = 5;
	thread_b.state = THREAD_SLEEPING;
	thread_c.stop_generation = 4;

	/* A is retired while it sleeps in the stop, and leaves. */
	sleep_hook = hook_retire_current;
	process_stop_current(0);
	CHECK(!locks_held());
	CHECK(plain_sleeps == 1);
	CHECK(proc.stop_requested == 1);
	CHECK(proc.stop_ack_count == 2);
	CHECK(woken_count == 0);

	/* A's exit takes it out of the generation and wakes B, not X. */
	irq = spin_lock_irqsave(&proc.lock);
	process_thread_exit_publish_locked(&proc, &thread_a);
	spin_unlock_irqrestore(&proc.lock, irq);
	CHECK(proc.stop_target_count == 2);
	CHECK(proc.stop_ack_count == 1);
	CHECK(listed(woken, woken_count, &thread_b));
	CHECK(!listed(woken, woken_count, &thread_c));

	/* B wakes, finds the stop incomplete, and sleeps again. */
	thread_b.state = THREAD_RUNNING;
	current_thread = &thread_b;
	plain_sleeps = 0;
	process_stop_current(0);
	CHECK(!locks_held());
	CHECK(plain_sleeps == 1);
	CHECK(proc.state == PROCESS_RUNNING);
	CHECK(proc.stop_requested == 1);
	CHECK(proc.stop_ack_count == 1);
	CHECK(stopped_reports == 0);

	/* B is retired in its turn and leaves; the stop is still not done. */
	CHECK(thread_b.terminate_requested == 1);
	irq = spin_lock_irqsave(&proc.lock);
	process_thread_exit_publish_locked(&proc, &thread_b);
	spin_unlock_irqrestore(&proc.lock, irq);
	CHECK(proc.stop_target_count == 1);
	CHECK(proc.stop_ack_count == 0);
	CHECK(proc.state == PROCESS_RUNNING);
	CHECK(stopped_reports == 0);

	/* X takes the stop on its way back and completes it, once. */
	plain_sleeps = 0;
	sleep_hook = hook_complete_stop;
	current_thread = &thread_c;
	process_stop_current(0);

	CHECK(!locks_held());
	CHECK(proc.stop_requested == 0);
	CHECK(proc.state == PROCESS_RUNNING);
	CHECK(stopped_reports == 1);
	CHECK(stopped_generation == 5);
	CHECK(continued_reports == 1);
	CHECK(notify_sleeps == 1);
}

/*
 * H14: a stop of a traced process that no thread took through
 * process_trace_stop() leaves the record the tracer reads: the thread that
 * completed it, the signal kind, and the stop signal.  Its record before the
 * stop is a leftover of another stop, and none of it survives.
 */
static void
set_trace_leftover(void)
{
	proc.traced = 1;
	proc.trace_thread = 0;
	proc.trace_stop_kind = PTRACE_STOP_EXEC;
	proc.trace_signal = 7;
	proc.trace_siginfo.si_signo = SIGTRAP;
	proc.trace_siginfo.si_code = 5;
	proc.trace_siginfo.si_pid = 99;
}

static void
test_traced_plain_stop_records(void)
{
	world_init(1);
	set_trace_leftover();
	current_thread = &thread_b;
	thread_a.stop_generation = 1;
	proc.stop_requested = 1;
	proc.stop_generation = 1;
	proc.stop_signo = SIGSTOP;
	proc.stop_target_count = 2;
	proc.stop_ack_count = 1;
	sleep_hook = hook_continue;

	process_stop_current(0);

	CHECK(!locks_held());
	CHECK(stopped_reports == 1);
	CHECK(proc.trace_thread == 301);
	CHECK(proc.trace_stop_kind == PTRACE_STOP_SIGNAL);
	CHECK(proc.trace_signal == -1);
	CHECK(proc.trace_siginfo.si_signo == SIGSTOP);
	CHECK(proc.trace_siginfo.si_code == 0);
	CHECK(proc.trace_siginfo.si_pid == 0);
	CHECK(proc.trace_stopped == 0);
}

/* H14b: the same for a stop the thread itself began. */
static void
test_traced_own_stop_records(void)
{
	world_init(0);
	set_trace_leftover();
	sleep_hook = hook_continue;

	process_stop_current(SIGTSTP);

	CHECK(!locks_held());
	CHECK(stopped_reports == 1);
	CHECK(proc.trace_thread == 300);
	CHECK(proc.trace_stop_kind == PTRACE_STOP_SIGNAL);
	CHECK(proc.trace_signal == -1);
	CHECK(proc.trace_siginfo.si_signo == SIGTSTP);
	CHECK(proc.trace_siginfo.si_code == 0);
}

/*
 * H15: a stop that a trace stop joined keeps the record the trace stop wrote:
 * the thread, the kind, the signal and the description are the ones of the
 * trace stop, and the stop that completes it does not replace them.  The end of
 * the stop frees the record for the next one.
 */
static void
test_traced_joined_stop_keeps_record(void)
{
	world_init(1);
	set_trace_leftover();
	proc.trace_stopped = 1;
	proc.trace_thread = 301;
	proc.trace_stop_kind = PTRACE_STOP_EXEC;
	proc.trace_signal = -1;
	proc.trace_siginfo.si_code = 5;
	proc.trace_siginfo.si_pid = 99;
	current_thread = &thread_b;
	thread_a.stop_generation = 1;
	proc.stop_requested = 1;
	proc.stop_generation = 1;
	proc.stop_signo = SIGSTOP;
	proc.stop_target_count = 2;
	proc.stop_ack_count = 1;
	sleep_hook = hook_continue;

	process_stop_current(SIGTRAP);

	CHECK(!locks_held());
	CHECK(stopped_reports == 1);
	CHECK(proc.trace_thread == 301);
	CHECK(proc.trace_stop_kind == PTRACE_STOP_EXEC);
	CHECK(proc.trace_signal == -1);
	CHECK(proc.trace_siginfo.si_signo == SIGTRAP);
	CHECK(proc.trace_siginfo.si_code == 5);
	CHECK(proc.trace_siginfo.si_pid == 99);
	CHECK(proc.trace_stopped == 0);
}

/* H16: a process nobody traces keeps its (unused) record as it was. */
static void
test_untraced_stop_leaves_record(void)
{
	world_init(0);
	set_trace_leftover();
	proc.traced = 0;
	proc.trace_thread = 77;
	sleep_hook = hook_continue;

	process_stop_current(SIGSTOP);

	CHECK(!locks_held());
	CHECK(stopped_reports == 1);
	CHECK(proc.trace_thread == 77);
	CHECK(proc.trace_stop_kind == PTRACE_STOP_EXEC);
	CHECK(proc.trace_signal == 7);
	CHECK(proc.trace_siginfo.si_signo == SIGTRAP);
	CHECK(proc.trace_siginfo.si_code == 5);
}

int
main(void)
{
	test_kill_before_stop(0);
	test_kill_before_stop(1);
	test_kill_ends_open_stop();
	test_kill_in_stopped_loop();
	test_kill_after_report();
	test_stop_and_continue();
	test_next_generation();
	test_cancel_before_report();
	test_sibling_kill();
	test_retire_in_stop();
	test_retire_starts_stop();
	test_retire_joins_stop();
	test_retire_and_kill();
	test_retire_then_exec_stops();
	test_retire_three_threads();
	test_traced_plain_stop_records();
	test_traced_own_stop_records();
	test_traced_joined_stop_keeps_record();
	test_untraced_stop_leaves_record();
	printf("process-stop-kill-host-test: PASS\n");
	return 0;
}
