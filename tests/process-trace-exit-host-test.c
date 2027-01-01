/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the kernel's exit of a tracing process on the host.
 *
 * The kernel source src/kern/proc/process.c is included into this file, so the
 * exit path runs as it is built, over processes this file lays out by hand.
 * Everything the exit path calls outside the file is replaced here by a
 * function that records the call.  The spin locks are replaced by ones that
 * refuse a second take of a lock held (a function that asks for the tree
 * lock while its caller holds it would otherwise wait forever on a real
 * machine), and the end of the exiting thread returns to the test.
 *
 * It checks that a process traced by a tracer that exits is let go: it is no
 * longer traced, its threads are marked to take back the stepping and the
 * debug points (the tracer touches no task), and it is a child of the parent
 * it was taken from, running again when the tracer had stopped it.  Where
 * that parent is gone, init takes it, or the kernel process when there is no
 * init.  A zombie goes back to its parent, which is told of it with SIGCHLD.
 * The SIGSTOP an attach sent, when it is still pending, is dropped before the
 * resume.  For a parent that exits, the one that takes its children takes its
 * place as the parent a traced process goes back to.
 *
 * It checks what a marked thread then does: it takes its settings back before
 * it counts in the next stop, so those the next tracer sets stay; a SIGTRAP
 * of a step or a watched point still pending is dropped, one of a breakpoint
 * instruction is not; and a step or watched-point trap that reaches the trace
 * stop is discarded.
 *
 * It checks that the parent a process was traced away from waits for it while
 * the tracer has it, and gets it back, with its end and one SIGCHLD, after the
 * wait of the tracer or when the tracer lets go; that the tracer SIGCHLD
 * setting does not reap it; and that a sleeping wait of the parent is woken.
 *
 * It checks the sleep of a wait: it ends on a cancellation only when the
 * selection is asked to with PROCESS_WAIT_CANCELABLE, an interrupted sleep
 * reserves nothing, and a zombie or WNOHANG is answered without sleeping.
 *
 * It checks that a process group is orphaned, and its stopped members told with
 * SIGHUP and SIGCONT once, by the end of the parent a traced process was taken
 * from, and neither by a tracer that takes the process nor by one that lets it
 * go, also when the process cannot go back and init takes it.  A parent that
 * starts a session of its own orphans the group too, and one that only changes
 * its group does not.  A process that joins a group that is orphaned already
 * has nothing told there, and one that leaves a group it kept from being
 * orphaned has the members left there told.  A stop that has only begun counts
 * as a stopped member, also one of a process that starts a session of its own,
 * but not one of a traced process.
 *
 * It does not include the C library of the host: the kernel's own headers
 * are read (KERN_UAPI_NATIVE), and the host C library is only linked, for
 * printf and abort.
 *
 * Build and run from the top of the tree:
 *   clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
 *      -isystem $(clang -print-resource-dir)/include -DKERN_UAPI_NATIVE \
 *      -DKERN_PROCESS_TEST -DKERN_TEST_CHECKPOINTS -Iinclude \
 *      -Iinclude/libc -Isrc tests/process-trace-exit-host-test.c \
 *      -o build/tmp/process-trace-exit-host-test
 *   build/tmp/process-trace-exit-host-test
 *
 * -DPROCESS_TRACE_EXIT_TEST_SOURCE=\"path\" tests another copy of process.c
 * (the mutation check does).  The last line is
 * "process-trace-exit-host-test: PASS".
 */

#ifdef PROCESS_TRACE_EXIT_TEST_SOURCE
#include PROCESS_TRACE_EXIT_TEST_SOURCE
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

/* A lock this test can see held. */
#define LOCK_SLOTS 64
static struct spinlock *held_locks[LOCK_SLOTS];
static int locks_held(void);

/* What another CPU does just before a lock is taken with none held. */
static void (*lock_hook)(void);

unsigned long
spin_lock_irqsave(struct spinlock *lock)
{
	unsigned index;

	if (lock_hook != NULL && !locks_held())
		lock_hook();
	for (index = 0; index < LOCK_SLOTS; index++)
		CHECK(held_locks[index] != lock);

	/*
	 * Every other lock taken here is a process's, and only the tree lock
	 * may be held then: two processes' locks are never held at once.
	 */
	for (index = 0; index < LOCK_SLOTS; index++) {
		if (lock != &process_tree_lock && held_locks[index] != NULL)
			CHECK(held_locks[index] == &process_tree_lock);
	}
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

/* The end of the exiting thread: back to the test. */
static void *exit_buffer[5];
static unsigned exit_reached;

void
sched_exit_current(void)
{
	exit_reached++;
	__builtin_longjmp(exit_buffer, 1);
}

#define STOP_SET ((sigset_t)1 << ((unsigned)SIGSTOP - 1U))

/* What the stubs saw. */
static unsigned woken_count;
static struct thread *woken_thread;
static struct thread *step_threads[8];
static int step_values[8];
static unsigned step_count;

/* What the tracee's stop had counted when a step was last taken back. */
static unsigned ack_at_take_back;
static int state_at_take_back;

/* Set while a thread the kernel wakes must already be marked. */
static int wake_expects_mark;

/* The signals sent to the members of a group that became orphaned, in order. */
static struct process *group_targets[8];
static int group_signals[8];
static unsigned group_count;

/* The reaper the kernel tells of work, and how often it was told. */
static struct thread fake_reaper;
static unsigned reaper_notices;

/* The SIGCHLDs sent to a parent, in order. */
static struct process *chld_parents[8];
static struct signal_info chld_infos[8];
static unsigned chld_count;

int
hal_task_set_single_step(hal_task_t task, int enable)
{
	CHECK(step_count < 8);
	if (!enable && current_thread != NULL) {
		ack_at_take_back = current_thread->proc->stop_ack_count;
		state_at_take_back = current_thread->proc->state;
	}
	step_threads[step_count] = task;
	step_values[step_count] = enable;
	step_count++;
	return 0;
}

/* The thread whose debug points were set, how often, and to how many. */
static struct thread *points_thread;
static unsigned points_calls;
static unsigned points_set;

int
hal_task_set_debug_points(hal_task_t task, const struct hal_debug_point *points,
    unsigned count)
{
	/* A take back is the thread's own. */
	if (points == NULL)
		CHECK(current_thread != NULL && task == current_thread->task);
	points_thread = task;
	points_calls++;
	points_set = count;
	return 0;
}

void
sched_wakeup(struct thread *thread)
{
	/* The process resumed must not find the attach's SIGSTOP pending. */
	CHECK((thread->proc->signal_unqueued_pending & STOP_SET) == 0 ||
	    thread->proc->signal_info[SIGSTOP].code != SI_KERNEL);

	/* A thread let go must find its mark when it runs. */
	if (wake_expects_mark != 0)
		CHECK(thread->trace_withdraw == 1U);
	woken_thread = thread;
	woken_count++;
}

/* The queue of the case whose wakes are counted, and how often it was woken. */
static struct wait_queue *watched_queue;
static unsigned watched_wakes;

void
waitq_wake_all(struct wait_queue *queue)
{
	if (queue == watched_queue)
		watched_wakes++;
}

/* What happens while a waiter sleeps; the sleeper must be woken by it. */
static void (*sleep_hook)(void);

/*
 * The sleep a case asks to end with EINTR, and what the last sleep was asked
 * for: how often the queue was slept on and with which flags.
 */
static int sleep_interrupts;
static unsigned sleep_flags;
static unsigned sleep_calls;

uint64_t waitq_sequence(const struct wait_queue *queue)
{ (void)queue; return 0; }

int
waitq_sleep(struct wait_queue *queue, struct spinlock *lock,
    uint64_t observed, uint64_t deadline, unsigned flags)
{
	struct thread *sleeper;
	void (*hook)(void);
	unsigned before;

	(void)observed;
	(void)deadline;
	sleep_flags = flags;
	sleep_calls++;

	/* An interrupted sleep returns with the lock held, as the real one does. */
	if (sleep_interrupts != 0)
		return EINTR;

	CHECK(sleep_hook != NULL);
	CHECK(queue == watched_queue);
	hook = sleep_hook;
	sleep_hook = NULL;
	before = watched_wakes;
	sleeper = current_thread;
	spin_unlock_irqrestore(lock, 0);
	hook();
	current_thread = sleeper;
	(void)spin_lock_irqsave(lock);

	/* A sleeper that nothing woke would sleep on. */
	CHECK(watched_wakes > before);
	return 0;
}

/* The calls the exit path makes that these tests do not look at. */
void tty_detach_process(struct process *process) { (void)process; }
void process_timer_cleanup(struct process *process) { (void)process; }
void sysv_ipc_process_exit(struct process *process) { (void)process; }
void filedesc_destroy(struct filedesc *files) { (void)files; }
void cwdinfo_release(struct cwdinfo *cwd) { (void)cwd; }
void cred_release(struct ucred *cred) { (void)cred; }
int cred_may_trace(const struct ucred *tracer, const struct ucred *target,
    unsigned set_id)
{ (void)tracer; (void)target; (void)set_id; return 1; }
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
void
sched_notify_task(hal_task_t task)
{
	if (task == fake_reaper.task)
		reaper_notices++;
}
void sched_interrupt(struct thread *thread) { (void)thread; }
void sandbox_free(struct sandbox *sandbox) { (void)sandbox; }
int
signal_send_process(struct process *process, int signo)
{
	CHECK(group_count < 8);
	group_targets[group_count] = process;
	group_signals[group_count] = signo;
	group_count++;
	return 0;
}

int signal_send_process_info(struct process *process, int signo,
    const struct signal_info *info)
{
	if (signo == SIGCHLD) {
		CHECK(chld_count < 8);
		chld_parents[chld_count] = process;
		chld_infos[chld_count] = *info;
		chld_count++;
	}
	return 0;
}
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
void hal_fatal(const char *file, int line, const char *message)
{
	printf("unexpected HAL fatal at %s:%d: %s\n", file, line, message);
	abort();
}
void kern_test_checkpoint(enum kern_test_checkpoint_id id, void *object)
{ (void)id; (void)object; }

/*
 * Symbols the rest of process.c names, which the paths run here never call.
 */
#define UNUSED_STUB(name)						\
	__asm__(".globl " #name "\n" #name ": ud2\n")
UNUSED_STUB(clock_ticks_ceil);
UNUSED_STUB(kern_init_ended);
UNUSED_STUB(robust_release_current);
UNUSED_STUB(cred_alloc_root);
UNUSED_STUB(cred_ref);
UNUSED_STUB(cwdinfo_clone);
UNUSED_STUB(filedesc_clone);
UNUSED_STUB(filedesc_create);
UNUSED_STUB(filedesc_set_limit);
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
UNUSED_STUB(sched_sleep_locked);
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

/* A process and its one thread, laid out by hand. */
struct fixture {
	struct process process;
	struct thread thread;
};

static void
fixture_init(
	struct fixture *fixture,
	pid_t pid,
	enum process_state state)
{
	kern_memset(fixture, 0, sizeof(*fixture));
	refcount_init(&fixture->process.refs, 2);
	fixture->process.pid = pid;
	fixture->process.state = state;
	fixture->process.trace_signal = -1;
	fixture->process.threads = &fixture->thread;
	fixture->process.thread_count = 1;
	fixture->thread.proc = &fixture->process;
	fixture->thread.tid = pid * 10;
	fixture->thread.task = &fixture->thread;
	fixture->thread.state = THREAD_RUNNING;
}

/* Links a process under a parent. */
static void
fixture_adopt(
	struct process *parent,
	struct process *child)
{
	child->parent = parent;
	child->sibling = parent->children;
	parent->children = child;
}

static int
has_child(
	const struct process *parent,
	const struct process *child)
{
	const struct process *member;

	for (member = parent->children; member != NULL;
	     member = member->sibling) {
		if (member == child)
			return 1;
	}
	return 0;
}

/* The processes of one case. */
static struct fixture init_fx;
static struct fixture shell_fx;
static struct fixture tracer_fx;
static struct fixture tracee_fx;
static struct fixture other_fx;

static void
world_init(void)
{
	kern_memset(&thread0, 0, sizeof(thread0));
	fixture_init(&init_fx, 1, PROCESS_RUNNING);
	fixture_init(&shell_fx, 10, PROCESS_RUNNING);
	fixture_init(&tracer_fx, 20, PROCESS_RUNNING);
	fixture_init(&tracee_fx, 30, PROCESS_RUNNING);
	fixture_init(&other_fx, 40, PROCESS_RUNNING);
	init_fx.process.all_next = &shell_fx.process;
	shell_fx.process.all_next = &tracer_fx.process;
	tracer_fx.process.all_next = &tracee_fx.process;
	tracee_fx.process.all_next = &other_fx.process;
	process_test_set_registry(&init_fx.process);
	fixture_adopt(&init_fx.process, &shell_fx.process);
	fixture_adopt(&shell_fx.process, &tracer_fx.process);
	fixture_adopt(&shell_fx.process, &tracee_fx.process);
	fixture_adopt(&shell_fx.process, &other_fx.process);
	lock_hook = NULL;
	step_count = 0;
	points_thread = NULL;
	points_calls = 0;
	points_set = 0;
	woken_count = 0;
	woken_thread = NULL;
	ack_at_take_back = 0;
	state_at_take_back = 0;
	wake_expects_mark = 0;
	chld_count = 0;
	watched_queue = NULL;
	watched_wakes = 0;
	sleep_hook = NULL;
	sleep_interrupts = 0;
	sleep_flags = 0;
	sleep_calls = 0;
	group_count = 0;
	kern_memset(&fake_reaper, 0, sizeof(fake_reaper));
	fake_reaper.task = &fake_reaper;
	reaper_thread = NULL;
	reaper_notices = 0;
}

/* Leaves a SIGSTOP of the kernel pending, as signal.c does. */
static void
send_stop(void)
{
	tracee_fx.process.signal_pending |= STOP_SET;
	tracee_fx.process.signal_unqueued_pending |= STOP_SET;
	tracee_fx.process.signal_info[SIGSTOP].code = SI_KERNEL;
}

/* The tracer takes the tracee and stops it, as a tracer's attach does. */
static void
attach_and_stop(void)
{
	CHECK(process_trace_attach(&tracee_fx.process,
	    &tracer_fx.process, NULL) == 0);
	CHECK(tracee_fx.process.traced);
	CHECK(tracee_fx.process.parent == &tracer_fx.process);
	CHECK(tracee_fx.process.trace_parent == &shell_fx.process);
	CHECK(has_child(&tracer_fx.process, &tracee_fx.process));
	CHECK(!has_child(&shell_fx.process, &tracee_fx.process));

	/* The tracee is stopped for the tracer with a step requested. */
	tracee_fx.process.state = PROCESS_STOPPED;
	tracee_fx.process.stop_requested = 1;
	tracee_fx.process.wait_stopped = 1;
	tracee_fx.process.trace_stopped = 1;
	tracee_fx.process.trace_signal = 11;
	tracee_fx.thread.state = THREAD_SLEEPING;
}

/* Runs the exit of a process to the end of its thread. */
static void
run_exit(
	struct fixture *fixture)
{
	fixture->process.state = PROCESS_EXITING;
	current_thread = &fixture->thread;
	exit_reached = 0;
	if (__builtin_setjmp(exit_buffer) == 0)
		process_exit_cleanup(0);
	CHECK(exit_reached == 1);
	current_thread = NULL;
	CHECK(!locks_held());
}

/* Checks that the tracee is let go and is running again. */
static void
check_let_go(void)
{
	CHECK(!tracee_fx.process.traced);
	CHECK(!tracee_fx.process.trace_stopped);
	CHECK(tracee_fx.process.trace_signal == -1);
	CHECK(tracee_fx.process.trace_parent == NULL);
	CHECK(!has_child(&tracer_fx.process, &tracee_fx.process));
	CHECK(tracee_fx.process.state == PROCESS_RUNNING);
	CHECK(!tracee_fx.process.stop_requested);

	/* The end of a tracer is no SIGCONT, and no parent hears of one. */
	CHECK(!tracee_fx.process.wait_continued);
	CHECK(!tracee_fx.process.wait_stopped);
	CHECK(woken_count == 1 && woken_thread == &tracee_fx.thread);

	/* The thread is marked, and its task was not touched. */
	CHECK(tracee_fx.thread.trace_withdraw == 1U);
	CHECK(step_count == 0 && points_calls == 0);
}

/* The tracer ends while its original parent lives: the tracee goes back. */
static void
test_tracer_exit_returns_tracee(void)
{
	world_init();
	attach_and_stop();
	wake_expects_mark = 1;
	run_exit(&tracer_fx);
	check_let_go();
	CHECK(tracee_fx.process.parent == &shell_fx.process);
	CHECK(has_child(&shell_fx.process, &tracee_fx.process));
	CHECK(!has_child(&init_fx.process, &tracee_fx.process));
}

/* A tracer of several processes lets go of every one, also past a child it does not trace. */
static void
test_tracer_exit_several_tracees(void)
{
	static struct fixture child_fx;

	world_init();
	fixture_init(&child_fx, 50, PROCESS_RUNNING);
	other_fx.process.all_next = &child_fx.process;
	attach_and_stop();
	fixture_adopt(&tracer_fx.process, &child_fx.process);
	CHECK(process_trace_attach(&other_fx.process,
	    &tracer_fx.process, NULL) == 0);
	other_fx.process.state = PROCESS_STOPPED;
	other_fx.process.stop_requested = 1;
	other_fx.thread.state = THREAD_SLEEPING;
	run_exit(&tracer_fx);
	CHECK(tracer_fx.process.children == NULL);
	CHECK(!tracee_fx.process.traced && !other_fx.process.traced);
	CHECK(tracee_fx.process.parent == &shell_fx.process);
	CHECK(other_fx.process.parent == &shell_fx.process);
	CHECK(tracee_fx.process.state == PROCESS_RUNNING);
	CHECK(other_fx.process.state == PROCESS_RUNNING);
	CHECK(woken_count == 2 && step_count == 0 && points_calls == 0);
	CHECK(tracee_fx.thread.trace_withdraw == 1U);
	CHECK(other_fx.thread.trace_withdraw == 1U);
	CHECK(child_fx.thread.trace_withdraw == 0U);

	/* The child it did not trace is init's, and is not touched. */
	CHECK(child_fx.process.parent == &init_fx.process);
}

/* The original parent is gone: init takes the tracee, running. */
static void
test_tracer_exit_parent_gone(void)
{
	world_init();
	attach_and_stop();
	shell_fx.process.state = PROCESS_ZOMBIE;
	run_exit(&tracer_fx);
	check_let_go();
	CHECK(tracee_fx.process.parent == &init_fx.process);
	CHECK(has_child(&init_fx.process, &tracee_fx.process));
}

/* A tracee that ended while traced goes back to its parent, which hears of it. */
static void
test_tracer_exit_zombie_tracee(void)
{
	world_init();
	CHECK(process_trace_attach(&tracee_fx.process,
	    &tracer_fx.process, NULL) == 0);
	tracee_fx.process.state = PROCESS_ZOMBIE;
	run_exit(&tracer_fx);
	CHECK(!tracee_fx.process.traced);
	CHECK(tracee_fx.process.trace_parent == NULL);
	CHECK(tracee_fx.process.state == PROCESS_ZOMBIE);
	CHECK(tracee_fx.process.parent == &shell_fx.process);
	CHECK(has_child(&shell_fx.process, &tracee_fx.process));
	CHECK(chld_count == 1 && chld_parents[0] == &shell_fx.process);
	CHECK(woken_count == 0);
}

/* A process that traces itself, whose parent exits, is let go too. */
static void
test_parent_exit_traceme(void)
{
	world_init();
	tracee_fx.process.parent = NULL;
	tracee_fx.process.sibling = NULL;
	shell_fx.process.children = &other_fx.process;
	other_fx.process.sibling = &tracer_fx.process;
	tracer_fx.process.sibling = NULL;
	fixture_adopt(&tracer_fx.process, &tracee_fx.process);
	CHECK(tracee_fx.process.parent == &tracer_fx.process);

	/* The tracee asked to be traced by its own parent, and is stopped. */
	current_thread = &tracee_fx.thread;
	CHECK(process_trace_self() == 0);
	current_thread = NULL;
	CHECK(tracee_fx.process.trace_parent == &tracer_fx.process);
	tracee_fx.process.state = PROCESS_STOPPED;
	tracee_fx.process.stop_requested = 1;
	tracee_fx.process.trace_stopped = 1;
	tracee_fx.thread.state = THREAD_SLEEPING;
	run_exit(&tracer_fx);
	CHECK(!tracee_fx.process.traced);
	CHECK(tracee_fx.process.trace_parent == NULL);
	CHECK(tracee_fx.process.parent == &init_fx.process);
	CHECK(tracee_fx.process.state == PROCESS_RUNNING);
	CHECK(woken_count == 1);
}

/* For a parent that exits, init takes its place as the parent a traced process goes back to. */
static void
test_original_parent_exit(void)
{
	world_init();
	attach_and_stop();
	CHECK(tracee_fx.process.trace_parent == &shell_fx.process);

	/* The tracer is alive and keeps the tracee. */
	run_exit(&shell_fx);
	CHECK(tracee_fx.process.traced);
	CHECK(tracee_fx.process.trace_parent == &init_fx.process);
	CHECK(tracee_fx.process.parent == &tracer_fx.process);
	CHECK(has_child(&tracer_fx.process, &tracee_fx.process));
	CHECK(woken_count == 0);

	/* A detach later gives it to init, as the shell's other children are. */
	CHECK(process_trace_detach(&tracee_fx.process,
	    &tracer_fx.process) == 0);
	CHECK(tracee_fx.process.parent == &init_fx.process);
}

/* Checks that a pending SIGSTOP of the attach is gone, with its record. */
static void
check_stop_dropped(sigset_t left)
{
	CHECK(tracee_fx.process.signal_pending == left);
	CHECK(tracee_fx.process.signal_unqueued_pending == 0);
	CHECK(tracee_fx.process.signal_info[SIGSTOP].code == 0);
}

/* The tracer ends while the attach's SIGSTOP is still pending: it is dropped before the resume. */
static void
test_tracer_exit_attach_stop_pending(void)
{
	world_init();
	attach_and_stop();
	send_stop();
	tracee_fx.process.trace_stop_kind = PTRACE_STOP_EXEC;
	run_exit(&tracer_fx);
	check_let_go();
	check_stop_dropped(0);
}

/* The attach's SIGSTOP was taken: one a process sent later is not dropped. */
static void
test_tracer_exit_attach_stop_taken(void)
{
	world_init();
	attach_and_stop();
	send_stop();
	tracee_fx.process.signal_info[SIGSTOP].code = SI_USER;
	run_exit(&tracer_fx);
	check_let_go();
	CHECK(tracee_fx.process.signal_pending == STOP_SET);
	CHECK(tracee_fx.process.signal_unqueued_pending == STOP_SET);
}

/* A detach drops the pending SIGSTOP too, but not one queued by another. */
static void
test_detach_attach_stop_pending(void)
{
	static const int queues[4][2] = {
		{ 0, 0 }, { SIGSTOP, 0 }, { SIGRTMIN, 0 }, { SIGRTMIN, SIGSTOP }
	};
	struct process *process;
	unsigned index;
	unsigned count;
	int kept;

	process = &tracee_fx.process;
	for (index = 0; index < 4; index++) {
		world_init();
		attach_and_stop();
		send_stop();

		/* Puts the signals of this case in the queue. */
		count = 0;
		kept = 0;
		while (count < 2 && queues[index][count] != 0) {
			process->signal_queue[count].signo = queues[index][count];
			if (queues[index][count] == SIGSTOP)
				kept = 1;
			count++;
		}
		process->signal_queue_count = count;
		CHECK(process_trace_detach(process, &tracer_fx.process) == 0);

		/* Only a SIGSTOP in the queue keeps the signal pending. */
		check_stop_dropped(kept ? STOP_SET : 0);
		CHECK(process->signal_queue_count == count);
	}
}

/* A process that traces itself was sent no SIGSTOP, so none is dropped. */
static void
test_traceme_no_attach_stop(void)
{
	world_init();
	tracee_fx.process.parent = NULL;
	tracee_fx.process.sibling = NULL;
	shell_fx.process.children = &other_fx.process;
	other_fx.process.sibling = &tracer_fx.process;
	tracer_fx.process.sibling = NULL;
	fixture_adopt(&tracer_fx.process, &tracee_fx.process);
	current_thread = &tracee_fx.thread;
	CHECK(process_trace_self() == 0);
	current_thread = NULL;
	send_stop();
	tracee_fx.process.signal_info[SIGSTOP].code = SI_USER;
	tracee_fx.process.state = PROCESS_STOPPED;
	tracee_fx.process.stop_requested = 1;
	tracee_fx.process.trace_stopped = 1;
	tracee_fx.thread.state = THREAD_SLEEPING;
	run_exit(&tracer_fx);
	CHECK(!tracee_fx.process.traced);
	CHECK(tracee_fx.process.signal_pending == STOP_SET);
}

/*
 * The tracer ends while a thread of the tracee is exiting, with the tracee
 * stopped or running: no task is touched, so another CPU may be reaping the
 * exiting thread's, and the thread that runs on is marked.
 */
static void
test_tracer_exit_exiting_thread(void)
{
	static struct thread exiting;
	int stopped;

	for (stopped = 0; stopped < 2; stopped++) {
		world_init();
		attach_and_stop();
		if (!stopped) {
			tracee_fx.process.state = PROCESS_RUNNING;
			tracee_fx.process.stop_requested = 0;
			tracee_fx.thread.state = THREAD_RUNNING;
		}
		kern_memset(&exiting, 0, sizeof(exiting));
		exiting.proc = &tracee_fx.process;
		exiting.tid = 310;
		exiting.task = &exiting;
		exiting.state = THREAD_REAPING;
		exiting.exit_committed = 1;
		exiting.proc_next = &tracee_fx.thread;
		tracee_fx.process.threads = &exiting;
		run_exit(&tracer_fx);
		CHECK(!tracee_fx.process.traced);
		CHECK(step_count == 0 && points_calls == 0);
		CHECK(tracee_fx.thread.trace_withdraw == 1U);
	}
}

int
signal_kill_pending_locked(const struct thread *thread)
{
	(void)thread;
	return 0;
}

/* Counts down to the end of the tracer, before the lock taken that often. */
static unsigned death_countdown;

static void
tracer_dies(void)
{
	if (death_countdown == 0 || --death_countdown != 0)
		return;
	process_trace_exit(&tracer_fx.process);
}

/* The tracee's thread sleeps in its stop until the tracer continues it. */
static unsigned stop_count;

/* The signal the tracer continues the tracee with, or -1 for none said. */
static int continue_signal = -1;

/* What the tracer does while the tracee is stopped for it. */
static void (*stop_hook)(void);

void
sched_sleep_locked_notify(uint64_t deadline, struct spinlock *lock,
    void (*notify)(void *), void *argument)
{
	(void)deadline;
	stop_count++;
	current_thread->state = THREAD_SLEEPING;
	spin_unlock_irqrestore(lock, 0);
	CHECK(!locks_held());
	notify(argument);

	/* A stop with no tracer is one that nobody ends. */
	CHECK(tracee_fx.process.traced || !tracee_fx.process.stop_requested);
	if (tracee_fx.process.traced) {
		if (stop_hook != NULL)
			stop_hook();
		if (continue_signal >= 0)
			tracee_fx.process.trace_signal = continue_signal;
		(void)process_continue(&tracee_fx.process, 0);
	}
	CHECK(!tracee_fx.process.stop_requested);
	current_thread->state = THREAD_RUNNING;
	(void)spin_lock_irqsave(lock);
}

/*
 * The tracer ends at every point of a stop its tracee makes for it: the tracee
 * does not stop, or its stop is ended.
 */
static void
test_tracer_exit_during_stop(void)
{
	unsigned unstopped;
	unsigned at;
	int delivered;

	unstopped = 0;
	for (at = 1;; at++) {
		world_init();
		CHECK(process_trace_attach(&tracee_fx.process,
		    &tracer_fx.process, NULL) == 0);
		current_thread = &tracee_fx.thread;
		stop_count = 0;
		death_countdown = at;
		lock_hook = tracer_dies;
		delivered = process_trace_stop(PTRACE_STOP_SIGNAL, SIGUSR1, NULL);
		lock_hook = NULL;
		current_thread = NULL;
		CHECK(!locks_held());
		CHECK(tracee_fx.process.state == PROCESS_RUNNING);
		CHECK(!tracee_fx.process.stop_requested);
		CHECK(!tracee_fx.process.trace_stopped);

		/* With no stop the signal is left to the tracee's own action. */
		CHECK(delivered == (stop_count == 0 ? -1 : 0));
		if (stop_count == 0)
			unstopped++;
		if (death_countdown != 0)
			break;
		CHECK(!tracee_fx.process.traced);
	}
	CHECK(unstopped == 1 && at > 3);
	death_countdown = 0;
}

/* The signal the tracer continues the tracee with is the one it takes, once. */
static void
test_continue_signal(void)
{
	static const int signals[] = { -1, 0, SIGUSR1, SIGSTOP };
	unsigned index;
	int delivered;
	int expected;

	for (index = 0; index < 4; index++) {
		world_init();
		CHECK(process_trace_attach(&tracee_fx.process,
		    &tracer_fx.process, NULL) == 0);
		current_thread = &tracee_fx.thread;
		stop_count = 0;
		continue_signal = signals[index];
		delivered = process_trace_stop(PTRACE_STOP_SIGNAL, SIGUSR2, NULL);
		continue_signal = -1;
		expected = signals[index];
		if (expected < 0)
			expected = 0;
		CHECK(stop_count == 1 && delivered == expected);
		CHECK(tracee_fx.process.trace_siginfo.si_signo == SIGUSR2);

		/* The next stop does not deliver it again. */
		CHECK(process_trace_stop(PTRACE_STOP_SIGNAL, SIGUSR2, NULL) == 0);
		CHECK(stop_count == 2);
		current_thread = NULL;
	}
}

/* Another tracer attaches as soon as the first is gone, and stops the tracee. */
static void
attach_other(void)
{
	if (tracee_fx.process.traced)
		return;
	lock_hook = NULL;
	CHECK(process_trace_attach(&tracee_fx.process,
	    &other_fx.process, NULL) == 0);
	CHECK(tracee_fx.process.state == PROCESS_RUNNING);
	tracee_fx.process.state = PROCESS_STOPPED;
	tracee_fx.process.stop_requested = 1;
}

/* A tracer that ends ends its own stop, and not the next tracer's. */
static void
test_tracer_exit_next_tracer(void)
{
	world_init();
	attach_and_stop();
	lock_hook = attach_other;
	run_exit(&tracer_fx);
	CHECK(lock_hook == NULL);
	CHECK(tracee_fx.process.parent == &other_fx.process);
	CHECK(tracee_fx.process.state == PROCESS_STOPPED);
	CHECK(tracee_fx.process.stop_requested);
}

/* Picks a stop or a continue of the tracee for a parent, as wait4() does. */
static void
pick_event(
	struct fixture *parent,
	enum process_wait_kind kind,
	struct process_wait_event *event)
{
	pid_t pid;

	tracee_fx.process.wait_stopped = kind == PROCESS_WAIT_STOPPED;
	tracee_fx.process.wait_continued = kind == PROCESS_WAIT_CONTINUED;
	current_thread = &parent->thread;
	pid = process_wait_select_mask(&parent->process, 30, WNOHANG,
	    PROCESS_WAIT_EVENT_STOPPED | PROCESS_WAIT_EVENT_CONTINUED, event);
	current_thread = NULL;
	CHECK(pid == 30 && event->kind == kind);
	CHECK(tracee_fx.process.wait_reserved == kind);
}

/*
 * The tracee changes its parent between the two halves of a wait, by an
 * attach, a detach or the end of the tracer: the event is there for the new
 * parent.  After an attach the old parent, which the process was taken from,
 * still reports what it picked; after a detach or the end of the tracer the
 * tracer's wait fails.
 */
static void
test_wait_across_move(void)
{
	static const enum process_wait_kind kinds[] = {
		PROCESS_WAIT_STOPPED, PROCESS_WAIT_CONTINUED
	};
	struct process_wait_event event;
	struct process_wait_event next;
	struct fixture *from;
	struct fixture *to;
	unsigned index;
	unsigned way;

	for (index = 0; index < 6; index++) {
		way = index / 2;
		world_init();
		from = &shell_fx;
		to = &tracer_fx;
		if (way != 0) {
			attach_and_stop();
			from = &tracer_fx;
			to = &shell_fx;
		}
		pick_event(from, kinds[index % 2], &event);
		if (way == 0) {
			CHECK(process_trace_attach(&tracee_fx.process,
			    &tracer_fx.process, NULL) == 0);
		} else if (way == 1) {
			CHECK(process_trace_detach(&tracee_fx.process,
			    &tracer_fx.process) == 0);
		} else {
			process_trace_exit(&tracer_fx.process);
		}
		CHECK(tracee_fx.process.parent == &to->process);
		CHECK(tracee_fx.process.wait_reserved == PROCESS_WAIT_NONE);

		/* The new parent's wait is not undone by the old one's end. */
		pick_event(to, kinds[index % 2], &next);
		CHECK(process_wait_commit(&event) == (way == 0 ? 0 : ECHILD));
		process_wait_abort(&event);
		CHECK(tracee_fx.process.wait_reserved == kinds[index % 2]);
		CHECK(process_wait_commit(&next) == 0);
		CHECK(tracee_fx.process.wait_reserved == PROCESS_WAIT_NONE);
		CHECK(!tracee_fx.process.wait_stopped);
		CHECK(!tracee_fx.process.wait_continued);
	}

	/* The exit that a reaper holds stays held. */
	world_init();
	tracee_fx.process.wait_reserved = PROCESS_WAIT_EXITED;
	CHECK(process_trace_attach(&tracee_fx.process,
	    &tracer_fx.process, NULL) == 0);
	CHECK(tracee_fx.process.wait_reserved == PROCESS_WAIT_EXITED);
}

/* The next tracer sets a step and one debug point on the stopped thread. */
static void
set_in_stop(void)
{
	static struct hal_debug_point point;

	/* The earlier settings were taken back on the way into the stop. */
	CHECK(step_count == 1 && step_values[0] == 0);
	CHECK(points_calls == 1 && points_set == 0);
	(void)hal_task_set_single_step(tracee_fx.thread.task, 1);
	(void)hal_task_set_debug_points(tracee_fx.thread.task, &point, 1);
}

/*
 * What the next tracer sets in a stop stays when the thread runs on: the thread
 * took the earlier tracer's settings back before it counted in that stop.
 */
static void
test_next_tracer_settings_stay(void)
{
	world_init();
	attach_and_stop();
	run_exit(&tracer_fx);
	CHECK(process_trace_attach(&tracee_fx.process,
	    &other_fx.process, NULL) == 0);
	tracee_fx.thread.state = THREAD_RUNNING;
	current_thread = &tracee_fx.thread;
	stop_count = 0;
	stop_hook = set_in_stop;
	process_stop_current(SIGSTOP);
	stop_hook = NULL;
	current_thread = NULL;
	CHECK(!locks_held());
	CHECK(stop_count == 1);

	/* Taken back before the stop counted the thread or was published. */
	CHECK(ack_at_take_back == 0 && state_at_take_back == PROCESS_RUNNING);

	/* Nothing was taken back after the new settings were made. */
	CHECK(step_count == 2 && step_values[1] == 1);
	CHECK(points_calls == 2 && points_set == 1);
	CHECK(tracee_fx.thread.trace_withdraw == 0U);
}

/*
 * A SIGTRAP still pending from a step or a watched point is dropped as the
 * thread takes its settings back; one of a breakpoint instruction stays.
 */
static void
test_pending_trap_dropped(void)
{
	static const int codes[] = { TRAP_TRACE, TRAP_HWBKPT, TRAP_BRKPT };
	struct thread *thread;
	sigset_t trap;
	sigset_t other;
	unsigned index;

	thread = &tracee_fx.thread;
	trap = (sigset_t)1 << ((unsigned)SIGTRAP - 1U);
	other = (sigset_t)1 << ((unsigned)SIGUSR1 - 1U);
	for (index = 0; index < 3; index++) {
		world_init();
		attach_and_stop();
		run_exit(&tracer_fx);
		thread->signal_pending = trap | other;
		thread->signal_info[SIGTRAP].code = codes[index];
		current_thread = thread;
		CHECK(process_trace_withdraw_current() == 1);
		CHECK(!locks_held());
		CHECK(thread->trace_withdraw == 0U);
		CHECK(step_count == 1 && step_threads[0] == thread &&
		    step_values[0] == 0);
		CHECK(points_calls == 1 && points_thread == thread &&
		    points_set == 0);
		if (codes[index] == TRAP_BRKPT) {
			CHECK(thread->signal_pending == (trap | other));
			CHECK(thread->signal_info[SIGTRAP].code == TRAP_BRKPT);
		} else {
			CHECK(thread->signal_pending == other);
			CHECK(thread->signal_info[SIGTRAP].code == 0);
		}

		/* The mark is spent: nothing is done twice. */
		CHECK(process_trace_withdraw_current() == 0);
		CHECK(step_count == 1 && points_calls == 1);
		current_thread = NULL;
	}
}

/*
 * A thread took a SIGTRAP and reaches the trace stop after its tracer let go: a
 * step or a watched-point trap is discarded, also with the next tracer there,
 * and a breakpoint goes on as usual.
 */
static void
test_trap_after_let_go(void)
{
	static const int kinds[] = {
		PTRACE_STOP_STEP, PTRACE_STOP_WATCHPOINT, PTRACE_STOP_BREAKPOINT
	};
	unsigned index;
	unsigned next;
	int delivered;
	int breakpoint;

	for (index = 0; index < 6; index++) {
		next = index / 3;
		breakpoint = 0;
		if (kinds[index % 3] == PTRACE_STOP_BREAKPOINT)
			breakpoint = 1;
		world_init();
		attach_and_stop();
		run_exit(&tracer_fx);
		if (next != 0) {
			CHECK(process_trace_attach(&tracee_fx.process,
			    &other_fx.process, NULL) == 0);
		}
		tracee_fx.thread.state = THREAD_RUNNING;
		current_thread = &tracee_fx.thread;
		stop_count = 0;
		delivered = process_trace_stop(kinds[index % 3], SIGTRAP, NULL);
		CHECK(!locks_held());
		CHECK(tracee_fx.thread.trace_withdraw == 0U);
		if (!breakpoint) {
			CHECK(delivered == 0 && stop_count == 0);
		} else if (next != 0) {
			CHECK(delivered == 0 && stop_count == 1);
		} else {
			CHECK(delivered == -1 && stop_count == 0);
		}

		/* With the mark spent, an untraced step is the program's own. */
		if (next == 0)
			CHECK(process_trace_stop(PTRACE_STOP_STEP, SIGTRAP, NULL) == -1);
		current_thread = NULL;
	}
}

/*
 * Waits without blocking as one of the parents, and commits what it picks, as
 * waitpid() with WUNTRACED and WCONTINUED does.  Reports what the call would
 * return.
 */
static pid_t
wait_now(
	struct fixture *waiter,
	pid_t selector,
	int *status)
{
	struct process_wait_event event;
	pid_t pid;

	current_thread = &waiter->thread;
	pid = process_wait_select_mask(&waiter->process, selector, WNOHANG,
	    PROCESS_WAIT_EVENT_EXITED | PROCESS_WAIT_EVENT_STOPPED |
	    PROCESS_WAIT_EVENT_CONTINUED, &event);
	if (pid > 0) {
		*status = event.status;
		CHECK(process_wait_commit(&event) == 0);
	}
	current_thread = NULL;
	CHECK(!locks_held());
	return pid;
}

/* Counts the SIGCHLDs sent to one parent. */
static unsigned
chld_to(
	const struct process *parent)
{
	unsigned index;
	unsigned count;

	count = 0;
	for (index = 0; index < chld_count; index++) {
		if (chld_parents[index] == parent)
			count++;
	}
	return count;
}

/* Counts the signals of one number sent to one member of an orphaned group. */
static unsigned
group_to(
	const struct process *member,
	int signo)
{
	unsigned index;
	unsigned count;

	count = 0;
	for (index = 0; index < group_count; index++) {
		if (group_targets[index] == member &&
		    group_signals[index] == signo)
			count++;
	}
	return count;
}

/* Retires the thread of an exiting tracee, which makes it a zombie. */
static void
retire_tracee(void)
{
	tracee_fx.thread.state = THREAD_ZOMBIE;
	process_thread_retired(&tracee_fx.thread);
	CHECK(!locks_held());
	CHECK(tracee_fx.process.state == PROCESS_ZOMBIE);

	/* The scheduler lets the thread go. */
	tracee_fx.process.threads = NULL;
	tracee_fx.process.thread_count = 0;
}

/* Ends the tracee with a wait status, through the exit and the retirement. */
static void
end_tracee(
	int status)
{
	/* A stopped process is continued before it can end, as a kill does. */
	(void)process_continue(&tracee_fx.process, 0);
	tracee_fx.process.exit_status = status;
	run_exit(&tracee_fx);
	retire_tracee();
}

/* The shell has the tracee as its only child; the others are init's. */
static void
leave_one_child(void)
{
	shell_fx.process.children = NULL;
	fixture_adopt(&shell_fx.process, &tracee_fx.process);
	fixture_adopt(&init_fx.process, &tracer_fx.process);
	fixture_adopt(&init_fx.process, &other_fx.process);
}

/* Makes a parent ignore SIGCHLD, or ask for no zombies. */
static void
ignore_chld(
	struct fixture *parent,
	int no_wait)
{
	if (no_wait)
		parent->process.signal_actions[SIGCHLD].flags = SA_NOCLDWAIT;
	else
		parent->process.signal_actions[SIGCHLD].handler = (uintptr_t)SIG_IGN;
}

/* While the tracer has the process, stopped or running, the parent has nothing to report. */
static void
test_parent_waits_for_traced(void)
{
	int status;

	world_init();
	attach_and_stop();
	CHECK(wait_now(&shell_fx, 30, &status) == 0);
	CHECK(tracee_fx.process.wait_stopped);
	CHECK(wait_now(&tracer_fx, 30, &status) == 30);

	CHECK(process_continue(&tracee_fx.process, 0) == 1);
	CHECK(wait_now(&shell_fx, 30, &status) == 0);
	CHECK(chld_to(&shell_fx.process) == 0);
}

/*
 * A tracee that ended is the tracer's to report first.  Then it is its
 * parent's again, which hears of it once, reaps it and is charged for it.
 */
static void
test_tracer_reports_first(void)
{
	struct process_wait_event event;
	uint64_t user;
	uint64_t system;
	int status;

	world_init();
	attach_and_stop();
	atomic_u64_store_release(&tracee_fx.process.user_ticks, 5);
	end_tracee(6 << 8);
	CHECK(chld_to(&tracer_fx.process) == 1);
	CHECK(chld_to(&shell_fx.process) == 0);
	CHECK(wait_now(&shell_fx, 30, &status) == 0);

	/* WNOWAIT, which gives the event back, hands nothing over. */
	current_thread = &tracer_fx.thread;
	CHECK(process_wait_select(&tracer_fx.process, 30, WNOHANG,
	    &event) == 30);
	process_wait_abort(&event);
	CHECK(tracee_fx.process.traced);
	CHECK(tracee_fx.process.parent == &tracer_fx.process);
	CHECK(chld_to(&shell_fx.process) == 0);

	/* Another waiter of the tracer is woken by the wait that hands it over. */
	watched_queue = &tracer_fx.process.child_waitq;
	CHECK(process_wait_select(&tracer_fx.process, 30, WNOHANG,
	    &event) == 30);
	CHECK(event.status == 6 << 8);
	CHECK(process_wait_commit_usage(&event, &user, &system) == 0);
	current_thread = NULL;
	CHECK(watched_wakes >= 1);
	CHECK(user == 5 && system == 0);
	CHECK(atomic_u64_load_acquire(&tracer_fx.process.child_user_ticks) == 0);
	CHECK(!tracee_fx.process.traced);
	CHECK(tracee_fx.process.trace_parent == NULL);
	CHECK(tracee_fx.process.parent == &shell_fx.process);
	CHECK(tracee_fx.process.wait_reserved == PROCESS_WAIT_NONE);
	CHECK(chld_to(&shell_fx.process) == 1);
	CHECK(chld_infos[chld_count - 1].status == 6);

	/* The tracer has no such child left, and the parent reaps it once. */
	CHECK(wait_now(&tracer_fx, 30, &status) == -ECHILD);
	CHECK(wait_now(&shell_fx, 30, &status) == 30);
	CHECK(status == 6 << 8);
	CHECK(atomic_u64_load_acquire(&shell_fx.process.child_user_ticks) == 5);
	CHECK(wait_now(&shell_fx, 30, &status) == -ECHILD);
	CHECK(chld_to(&shell_fx.process) == 1);
}

/* A tracer that ends without a wait gives a killed tracee back once, whether it is a zombie yet or not. */
static void
test_tracer_ends_after_kill(void)
{
	int retired_first;
	int status;

	for (retired_first = 0; retired_first < 2; retired_first++) {
		world_init();
		attach_and_stop();
		CHECK(process_continue(&tracee_fx.process, 0) == 1);
		tracee_fx.process.exit_status = SIGKILL;
		run_exit(&tracee_fx);
		if (retired_first)
			retire_tracee();
		run_exit(&tracer_fx);
		CHECK(!tracee_fx.process.traced);
		CHECK(tracee_fx.process.parent == &shell_fx.process);
		if (!retired_first) {
			CHECK(chld_to(&shell_fx.process) == 0);
			retire_tracee();
		}
		CHECK(chld_to(&shell_fx.process) == 1);
		CHECK(wait_now(&shell_fx, 30, &status) == 30);
		CHECK(status == SIGKILL);
		CHECK(wait_now(&shell_fx, 30, &status) == -ECHILD);
		CHECK(chld_to(&shell_fx.process) == 1);
	}
}

/* After a detach the process is an ordinary child again. */
static void
test_detached_child(void)
{
	int status;

	world_init();
	attach_and_stop();
	CHECK(process_trace_detach(&tracee_fx.process,
	    &tracer_fx.process) == 0);
	end_tracee(6 << 8);
	CHECK(chld_to(&shell_fx.process) == 1);
	CHECK(wait_now(&shell_fx, 30, &status) == 30);
	CHECK(status == 6 << 8);
}

/*
 * A tracer that ignores SIGCHLD, or asks for no zombies, does not have the
 * tracee reaped for it: the parent still reports it, after the tracer's wait
 * or the tracer's end.
 */
static void
test_tracer_ignores_chld(void)
{
	int no_wait;
	int by_wait;
	int status;

	for (no_wait = 0; no_wait < 2; no_wait++) {
		for (by_wait = 0; by_wait < 2; by_wait++) {
			world_init();
			ignore_chld(&tracer_fx, no_wait);
			attach_and_stop();
			end_tracee(6 << 8);
			CHECK((tracee_fx.process.flags & PROCESS_AUTOREAP) == 0);
			CHECK(wait_now(&shell_fx, 30, &status) == 0);
			CHECK(chld_to(&shell_fx.process) == 0);
			if (by_wait)
				CHECK(wait_now(&tracer_fx, 30, &status) == 30);
			else
				run_exit(&tracer_fx);
			CHECK(chld_to(&shell_fx.process) == 1);
			CHECK(wait_now(&shell_fx, 30, &status) == 30);
			CHECK(status == 6 << 8);
			CHECK(wait_now(&shell_fx, 30, &status) == -ECHILD);
		}
	}
}

/* A reaper holds the exit of one tracee: the tracer's end lets go of both, and moves it not. */
static void
test_tracer_ends_with_held_exit(void)
{
	world_init();
	CHECK(process_trace_attach(&other_fx.process,
	    &tracer_fx.process, NULL) == 0);
	attach_and_stop();
	tracee_fx.process.state = PROCESS_ZOMBIE;
	tracee_fx.process.flags |= PROCESS_AUTOREAP;
	tracee_fx.process.wait_reserved = PROCESS_WAIT_EXITED;
	run_exit(&tracer_fx);
	CHECK(!tracee_fx.process.traced && !other_fx.process.traced);
	CHECK(tracee_fx.process.wait_reserved == PROCESS_WAIT_EXITED);
	CHECK(tracee_fx.process.parent == &init_fx.process);
	CHECK(other_fx.process.parent == &shell_fx.process);
	CHECK(chld_to(&shell_fx.process) == 0);
}

/* A tracee with no parent to go back to stays with the tracer, and then init takes it. */
static void
test_tracer_ends_no_parent(void)
{
	world_init();
	attach_and_stop();
	tracee_fx.process.trace_parent = NULL;
	tracee_fx.process.state = PROCESS_ZOMBIE;
	run_exit(&tracer_fx);
	CHECK(!tracee_fx.process.traced);
	CHECK(tracee_fx.process.parent == &init_fx.process);
	CHECK(chld_to(&shell_fx.process) == 0);
}

/* Without an init, the kernel process takes the tracee and reaps it by itself. */
static void
test_tracer_ends_no_init(void)
{
	world_init();
	attach_and_stop();
	tracee_fx.process.trace_parent = NULL;
	init_fx.process.state = PROCESS_ZOMBIE;
	run_exit(&tracer_fx);
	check_let_go();
	CHECK(tracee_fx.process.parent == &process0);
	CHECK(has_child(&process0, &tracee_fx.process));
	CHECK((tracee_fx.process.flags & PROCESS_AUTOREAP) != 0);

	/* The other cases begin with a kernel process that has no child. */
	process0.children = NULL;
}

/* A parent asks for the tracee by any selector; a selector that matches nothing finds nothing. */
static void
test_wait_selectors(void)
{
	static const pid_t matching[] = { 30, 0, -55, -1 };
	static const pid_t other_selectors[] = { 31, -77 };
	unsigned index;
	int status;

	world_init();
	leave_one_child();
	tracee_fx.process.pgrp = 55;
	shell_fx.process.pgrp = 55;
	attach_and_stop();
	for (index = 0; index < 4; index++)
		CHECK(wait_now(&shell_fx, matching[index], &status) == 0);
	for (index = 0; index < 2; index++)
		CHECK(wait_now(&shell_fx, other_selectors[index], &status) ==
		    -ECHILD);

	/* A process on its way out of the tree is not waited for. */
	tracee_fx.process.state = PROCESS_DEAD;
	CHECK(wait_now(&shell_fx, 30, &status) == -ECHILD);
}

/* The hooks of the sleeping waiter of the shell. */
static void
sleep_tracer_waits(void)
{
	int status;

	CHECK(wait_now(&tracer_fx, 30, &status) == 30);
}

static void
sleep_tracer_ends(void)
{
	run_exit(&tracer_fx);
}

static void
sleep_tracee_ends(void)
{
	end_tracee(6 << 8);
}

static void
sleep_tracer_detaches(void)
{
	/* What the parent waits for after the detach is its end. */
	sleep_hook = sleep_tracee_ends;
	CHECK(process_trace_detach(&tracee_fx.process,
	    &tracer_fx.process) == 0);
}

/* The reaper sleeps until it is told of work: untold, it does nothing. */
static void
sleep_reaper_runs(void)
{
	if (reaper_notices != 0)
		CHECK(process_test_autoreap_once(&tracee_fx.process) == 1);
}

static void
sleep_tracer_waits_then_reaper(void)
{
	sleep_hook = sleep_reaper_runs;
	sleep_tracer_waits();
}

/* Waits for the tracee as the shell does, sleeping until it has something. */
static pid_t
shell_waits(
	int *status)
{
	struct process_wait_event event;
	pid_t pid;

	watched_queue = &shell_fx.process.child_waitq;
	current_thread = &shell_fx.thread;
	pid = process_wait_select(&shell_fx.process, 30, 0, &event);
	if (pid > 0) {
		*status = event.status;
		CHECK(process_wait_commit(&event) == 0);
	}
	current_thread = NULL;
	CHECK(!locks_held());
	CHECK(sleep_hook == NULL);
	return pid;
}

/*
 * A parent asleep in wait is woken by what brings its child back: the
 * tracer's wait, the tracer's end, a detach, and, when it ignores SIGCHLD, the
 * reap that follows.
 */
static void
test_sleeping_parent(void)
{
	int status;

	/* The tracer's wait. */
	world_init();
	attach_and_stop();
	end_tracee(6 << 8);
	sleep_hook = sleep_tracer_waits;
	CHECK(shell_waits(&status) == 30 && status == 6 << 8);

	/* The end of the tracer. */
	world_init();
	attach_and_stop();
	end_tracee(6 << 8);
	sleep_hook = sleep_tracer_ends;
	CHECK(shell_waits(&status) == 30 && status == 6 << 8);

	/* A detach of the running tracee, which ends later. */
	world_init();
	attach_and_stop();
	sleep_hook = sleep_tracer_detaches;
	CHECK(shell_waits(&status) == 30 && status == 6 << 8);

	/* A parent that ignores SIGCHLD is told there is no child left. */
	world_init();
	reaper_thread = &fake_reaper;
	ignore_chld(&shell_fx, 0);
	attach_and_stop();
	end_tracee(6 << 8);
	CHECK((tracee_fx.process.flags & PROCESS_AUTOREAP) == 0);
	CHECK(reaper_notices == 0);
	sleep_hook = sleep_tracer_waits_then_reaper;
	CHECK(shell_waits(&status) == -ECHILD);
}

/*
 * The parent is exiting, not yet having handed its children on, when the
 * tracee ends.  The tracer's SIGCHLD setting reaps nothing, and init gets it.
 */
static void
test_parent_exiting_when_tracee_ends(void)
{
	int status;

	world_init();
	ignore_chld(&tracer_fx, 0);
	attach_and_stop();
	shell_fx.process.state = PROCESS_EXITING;
	end_tracee(6 << 8);
	CHECK((tracee_fx.process.flags & PROCESS_AUTOREAP) == 0);
	run_exit(&shell_fx);
	CHECK(tracee_fx.process.trace_parent == &init_fx.process);
	CHECK(wait_now(&tracer_fx, 30, &status) == 30);
	CHECK(tracee_fx.process.parent == &init_fx.process);
	CHECK(chld_to(&init_fx.process) == 1);
	CHECK(wait_now(&init_fx, 30, &status) == 30);
	CHECK(status == 6 << 8);
}

/* The parent ends before the tracee: init takes its place, or nobody does without init. */
static void
test_parent_gone_first(void)
{
	int status;

	/* Init hears of the tracee once, after the tracer's wait. */
	world_init();
	attach_and_stop();
	run_exit(&shell_fx);
	end_tracee(6 << 8);
	CHECK(chld_to(&init_fx.process) == 0);
	CHECK(wait_now(&tracer_fx, 30, &status) == 30);
	CHECK(chld_to(&init_fx.process) == 1);
	CHECK(wait_now(&init_fx, 30, &status) == 30);
	CHECK(status == 6 << 8);

	/* Init that traced it hears of it once, as its tracer. */
	world_init();
	CHECK(process_trace_attach(&tracee_fx.process,
	    &init_fx.process, NULL) == 0);
	run_exit(&shell_fx);
	CHECK(tracee_fx.process.trace_parent == &init_fx.process);
	end_tracee(6 << 8);
	CHECK(wait_now(&init_fx, 30, &status) == 30);
	CHECK(status == 6 << 8);
	CHECK(chld_to(&init_fx.process) == 1);

	/* Without init the tracee is left to the tracer. */
	world_init();
	attach_and_stop();
	init_fx.process.state = PROCESS_ZOMBIE;
	run_exit(&shell_fx);
	CHECK(tracee_fx.process.trace_parent == NULL);
}

/* A stop picked by the parent before an attach is still reported, with what the child spent. */
static void
test_picked_stop_after_attach(void)
{
	struct process_wait_event event;
	uint64_t user;
	uint64_t system;

	world_init();
	pick_event(&shell_fx, PROCESS_WAIT_STOPPED, &event);
	atomic_u64_store_release(&tracee_fx.process.user_ticks, 7);
	CHECK(process_trace_attach(&tracee_fx.process,
	    &tracer_fx.process, NULL) == 0);
	CHECK(process_wait_commit_usage(&event, &user, &system) == 0);
	CHECK(user == 7 && system == 0);
	CHECK(tracee_fx.process.wait_stopped);
}

/* The two tracers of a job: another job of its session, and one of another session. */
static const pid_t job_tracer_sessions[2] = { 100, 200 };

/* Takes a look at the job's group as a change of its members does, and signals what that marks. */
static void
job_look(
	int notify)
{
	unsigned long irq;

	irq = spin_lock_irqsave(&process_tree_lock);
	process_group_recheck_locked(100, 30, notify);
	spin_unlock_irqrestore(&process_tree_lock, irq);
	process_group_deliver_notifications();
}

/*
 * Lays out a job: the tracee leads the group 30 of the session 100 and has a
 * stopped child in it.  The shell that started it is in another group, of the
 * same session unless the job is to be orphaned from the start.
 */
static void
job_init(
	pid_t tracer_session,
	pid_t shell_session)
{
	unsigned long irq;

	world_init();
	init_fx.process.session = 1;
	init_fx.process.pgrp = 1;
	shell_fx.process.session = shell_session;
	shell_fx.process.pgrp = 10;
	tracer_fx.process.session = tracer_session;
	tracer_fx.process.pgrp = 20;
	tracee_fx.process.session = 100;
	tracee_fx.process.pgrp = 30;
	other_fx.process.session = 100;
	other_fx.process.pgrp = 30;
	other_fx.process.state = PROCESS_STOPPED;
	irq = spin_lock_irqsave(&process_tree_lock);
	trace_reparent_locked(&other_fx.process, &tracee_fx.process);
	spin_unlock_irqrestore(&process_tree_lock, irq);
	job_look(0);
	CHECK(process_pgrp_is_orphaned(&tracee_fx.process) ==
	    (shell_session != 100));
}

/* Checks how often each member of the job was told that it is orphaned, and that no other was. */
static void
job_told(
	unsigned count)
{
	CHECK(group_to(&tracee_fx.process, SIGHUP) == count);
	CHECK(group_to(&tracee_fx.process, SIGCONT) == count);
	CHECK(group_to(&other_fx.process, SIGHUP) == count);
	CHECK(group_to(&other_fx.process, SIGCONT) == count);
	CHECK(group_count == count * 4U);
}

/* Tracing a job and letting it go orphans nothing: the shell counts as its parent all along. */
static void
test_job_traced(
	pid_t session)
{
	/* A detach. */
	job_init(session, 100);
	attach_and_stop();
	job_look(1);
	CHECK(!process_pgrp_is_orphaned(&tracee_fx.process));
	job_told(0);
	CHECK(process_trace_detach(&tracee_fx.process,
	    &tracer_fx.process) == 0);
	job_look(1);
	CHECK(!process_pgrp_is_orphaned(&tracee_fx.process));
	job_told(0);

	/* The end of the tracer. */
	job_init(session, 100);
	attach_and_stop();
	job_look(1);
	run_exit(&tracer_fx);
	CHECK(!process_pgrp_is_orphaned(&tracee_fx.process));
	job_told(0);
}

/* A traced job is orphaned when its shell ends, and is told so then, once. */
static void
test_job_shell_ends(
	pid_t session)
{
	int status;

	/* The tracer detaches later. */
	job_init(session, 100);
	attach_and_stop();
	job_look(1);
	run_exit(&shell_fx);
	CHECK(tracee_fx.process.trace_parent == &init_fx.process);
	CHECK(process_pgrp_is_orphaned(&tracee_fx.process));
	job_told(1);
	CHECK(process_trace_detach(&tracee_fx.process,
	    &tracer_fx.process) == 0);
	job_look(1);
	job_told(1);

	/* The tracer ends later. */
	job_init(session, 100);
	attach_and_stop();
	run_exit(&shell_fx);
	job_told(1);
	run_exit(&tracer_fx);
	CHECK(tracee_fx.process.parent == &init_fx.process);
	job_told(1);

	/* The tracee ends later, and init reaps it after the tracer's wait. */
	job_init(session, 100);
	attach_and_stop();
	run_exit(&shell_fx);
	job_told(1);
	end_tracee(6 << 8);
	CHECK(wait_now(&tracer_fx, 30, &status) == 30);
	job_told(1);
	CHECK(wait_now(&init_fx, 30, &status) == 30);
	job_told(1);

	/* Without init the traced process has no parent that counts. */
	job_init(session, 100);
	attach_and_stop();
	init_fx.process.state = PROCESS_ZOMBIE;
	run_exit(&shell_fx);
	CHECK(tracee_fx.process.trace_parent == NULL);
	CHECK(process_pgrp_is_orphaned(&tracee_fx.process));
	job_told(1);

	/* A job with no stopped member is orphaned without a signal. */
	job_init(session, 100);
	other_fx.process.state = PROCESS_RUNNING;
	CHECK(process_trace_attach(&tracee_fx.process,
	    &tracer_fx.process, NULL) == 0);
	run_exit(&shell_fx);
	CHECK(process_pgrp_is_orphaned(&tracee_fx.process));
	job_told(0);
}

/* A tracee stopped for its tracer is no stopped member: when the shell ends the job is not told, and the stop stays. */
static void
test_job_trace_stop_only(
	pid_t session)
{
	job_init(session, 100);
	other_fx.process.state = PROCESS_RUNNING;
	attach_and_stop();
	run_exit(&shell_fx);
	CHECK(process_pgrp_is_orphaned(&tracee_fx.process));
	job_told(0);
	CHECK(tracee_fx.process.traced);
	CHECK(tracee_fx.process.trace_stopped);
	CHECK(tracee_fx.process.state == PROCESS_STOPPED);
}

/* The tracer ends between the start of the shell's exit and its end: the job is told once. */
static void
test_job_both_end(
	pid_t session)
{
	job_init(session, 100);
	attach_and_stop();
	shell_fx.process.state = PROCESS_EXITING;
	run_exit(&tracer_fx);
	CHECK(tracee_fx.process.parent == &init_fx.process);
	CHECK(process_pgrp_is_orphaned(&tracee_fx.process));
	job_told(1);
	run_exit(&shell_fx);
	job_told(1);
}

/* A traced process that ends counts for its job until its own parent reaps it. */
static void
test_job_leader_ends(
	pid_t session)
{
	int status;

	job_init(session, 100);
	attach_and_stop();
	end_tracee(6 << 8);
	CHECK(wait_now(&tracer_fx, 30, &status) == 30);
	CHECK(!process_pgrp_is_orphaned(&other_fx.process));
	job_told(0);

	/* The member left is told; the one reaped is not. */
	CHECK(wait_now(&shell_fx, 30, &status) == 30);
	CHECK(process_pgrp_is_orphaned(&other_fx.process));
	CHECK(group_to(&other_fx.process, SIGHUP) == 1);
	CHECK(group_to(&other_fx.process, SIGCONT) == 1);
	CHECK(group_count == 2);
}

/* A job orphaned before it is traced stays so, and is not told again. */
static void
test_job_orphaned_before(
	pid_t session)
{
	/* A detach. */
	job_init(session, 1);
	attach_and_stop();
	job_look(1);
	CHECK(process_pgrp_is_orphaned(&tracee_fx.process));
	CHECK(process_trace_detach(&tracee_fx.process,
	    &tracer_fx.process) == 0);
	job_look(1);
	CHECK(process_pgrp_is_orphaned(&tracee_fx.process));
	job_told(0);

	/* The end of the tracer. */
	job_init(session, 1);
	attach_and_stop();
	job_look(1);
	run_exit(&tracer_fx);
	CHECK(process_pgrp_is_orphaned(&tracee_fx.process));
	job_told(0);
}

/*
 * A job orphaned before it is traced is not told again when its tracer ends
 * and what it traced cannot go back: init takes it at once, and the dying
 * tracer never counts as a parent of the job.
 */
static void
test_job_orphaned_no_return(
	pid_t session)
{
	/* The parent the tracee was taken from is ending too. */
	job_init(session, 1);
	attach_and_stop();
	shell_fx.process.state = PROCESS_EXITING;
	run_exit(&tracer_fx);
	CHECK(tracee_fx.process.parent == &init_fx.process);
	CHECK(!has_child(&tracer_fx.process, &tracee_fx.process));
	CHECK(process_pgrp_is_orphaned(&tracee_fx.process));
	job_told(0);
	run_exit(&shell_fx);
	job_told(0);

	/* The reaper holds the end of the tracee, and its own parent lives. */
	job_init(session, 1);
	attach_and_stop();
	end_tracee(6 << 8);
	tracee_fx.process.wait_reserved = PROCESS_WAIT_EXITED;
	run_exit(&tracer_fx);
	CHECK(tracee_fx.process.parent == &init_fx.process);
	CHECK(tracee_fx.process.wait_reserved == PROCESS_WAIT_EXITED);
	CHECK(process_pgrp_is_orphaned(&other_fx.process));
	job_told(0);
}

/* The shell traces its own job: letting it go changes nothing, and the end of the shell orphans it once. */
static void
test_job_traced_by_shell(void)
{
	/* A detach. */
	job_init(100, 100);
	CHECK(process_trace_attach(&tracee_fx.process,
	    &shell_fx.process, NULL) == 0);
	job_look(1);
	CHECK(process_trace_detach(&tracee_fx.process,
	    &shell_fx.process) == 0);
	job_look(1);
	CHECK(!process_pgrp_is_orphaned(&tracee_fx.process));
	job_told(0);

	/* The end of the shell. */
	job_init(100, 100);
	CHECK(process_trace_attach(&tracee_fx.process,
	    &shell_fx.process, NULL) == 0);
	run_exit(&shell_fx);
	CHECK(tracee_fx.process.parent == &init_fx.process);
	CHECK(process_pgrp_is_orphaned(&tracee_fx.process));
	job_told(1);
}

/* The shell of a job leaves the session: the job is orphaned and told once. */
static void
test_job_parent_setsid(void)
{
	unsigned long irq;

	/* The shell is a member of a group it does not lead, as setsid asks. */
	job_init(100, 100);
	shell_fx.process.pgrp = 50;
	CHECK(process_setsid(&shell_fx.process) == 10);
	CHECK(shell_fx.process.session == 10 && shell_fx.process.pgrp == 10);
	CHECK(process_pgrp_is_orphaned(&tracee_fx.process));
	CHECK(process_pgrp_is_orphaned(&other_fx.process));
	job_told(1);

	/* The parent a traced process was taken from counts, and the tracer does not. */
	job_init(100, 100);
	shell_fx.process.pgrp = 50;
	attach_and_stop();
	tracer_fx.process.pgrp = 50;
	CHECK(process_setsid(&tracer_fx.process) == 20);
	CHECK(!process_pgrp_is_orphaned(&tracee_fx.process));
	job_told(0);
	CHECK(process_setsid(&shell_fx.process) == 10);
	CHECK(process_pgrp_is_orphaned(&tracee_fx.process));
	job_told(1);

	/* A tracee stopped for its tracer is no stopped member: the job is orphaned and not told. */
	job_init(100, 100);
	shell_fx.process.pgrp = 50;
	other_fx.process.state = PROCESS_RUNNING;
	attach_and_stop();
	CHECK(process_setsid(&shell_fx.process) == 10);
	CHECK(process_pgrp_is_orphaned(&tracee_fx.process));
	job_told(0);
	CHECK(tracee_fx.process.state == PROCESS_STOPPED);

	/* A member whose parent stays in the session keeps the group. */
	job_init(100, 100);
	shell_fx.process.pgrp = 50;
	irq = spin_lock_irqsave(&process_tree_lock);
	trace_reparent_locked(&other_fx.process, &tracer_fx.process);
	spin_unlock_irqrestore(&process_tree_lock, irq);
	CHECK(process_setsid(&shell_fx.process) == 10);
	CHECK(!process_pgrp_is_orphaned(&tracee_fx.process));
	job_told(0);

	/* A change of the group alone leaves the parent in another group of the session. */
	job_init(100, 100);
	shell_fx.process.pgrp = 50;
	CHECK(process_setpgid(&shell_fx.process, 0, 0) == 0);
	CHECK(shell_fx.process.pgrp == 10);
	CHECK(!process_pgrp_is_orphaned(&tracee_fx.process));
	job_look(1);
	CHECK(!process_pgrp_is_orphaned(&tracee_fx.process));
	job_told(0);
}

/* Lays out a job with a stopped member and a process of the group 20 that is a child of one of its members. */
static void
join_init(
	pid_t shell_session,
	struct process *joiner_parent)
{
	unsigned long irq;

	job_init(100, shell_session);
	irq = spin_lock_irqsave(&process_tree_lock);
	trace_reparent_locked(&tracer_fx.process, joiner_parent);
	spin_unlock_irqrestore(&process_tree_lock, irq);
}

/* A process that changes its group tells the group it joins only what the move changed. */
static void
test_job_joined(void)
{
	unsigned long irq;

	/* It comes from a group that is not orphaned into one that is: nothing changes there. */
	join_init(1, &tracee_fx.process);
	CHECK(process_setpgid(&tracer_fx.process, 0, 30) == 0);
	CHECK(tracer_fx.process.pgrp == 30);
	CHECK(process_pgrp_is_orphaned(&tracee_fx.process));
	CHECK(process_pgrp_is_orphaned(&tracer_fx.process));
	job_told(0);

	/* Its parent moves it there, and it is the stopped one. */
	join_init(1, &tracee_fx.process);
	other_fx.process.state = PROCESS_RUNNING;
	tracer_fx.process.state = PROCESS_STOPPED;
	CHECK(process_setpgid(&tracee_fx.process, 20, 30) == 0);
	CHECK(process_pgrp_is_orphaned(&tracer_fx.process));
	job_told(0);

	/* It leaves for a group of its own, which is orphaned from the start: neither group is told. */
	join_init(100, &init_fx.process);
	tracer_fx.process.pgrp = 30;
	job_look(0);
	CHECK(process_setpgid(&tracer_fx.process, 0, 0) == 0);
	CHECK(tracer_fx.process.pgrp == 20);
	CHECK(process_pgrp_is_orphaned(&tracer_fx.process));
	CHECK(!process_pgrp_is_orphaned(&tracee_fx.process));
	job_told(0);

	/* It names the group it is in: nothing moves, and nothing is told. */
	CHECK(process_setpgid(&tracer_fx.process, 0, 20) == 0);
	CHECK(process_pgrp_is_orphaned(&tracer_fx.process));
	job_told(0);

	/* It was the parent that kept the job from being orphaned: every member is told, once. */
	join_init(1, &init_fx.process);
	irq = spin_lock_irqsave(&process_tree_lock);
	trace_reparent_locked(&other_fx.process, &tracer_fx.process);
	spin_unlock_irqrestore(&process_tree_lock, irq);
	job_look(0);
	CHECK(!process_pgrp_is_orphaned(&other_fx.process));
	CHECK(process_setpgid(&tracer_fx.process, 0, 30) == 0);
	CHECK(process_pgrp_is_orphaned(&other_fx.process));
	CHECK(group_to(&tracee_fx.process, SIGHUP) == 1);
	CHECK(group_to(&other_fx.process, SIGHUP) == 1);
	CHECK(group_to(&other_fx.process, SIGCONT) == 1);
	CHECK(group_to(&tracer_fx.process, SIGHUP) == 1);
	CHECK(group_count == 6);

	/*
	 * It leaves for a group of its own, and was the parent that kept the
	 * group it left from being orphaned: the members left there are told.
	 */
	job_init(100, 100);
	irq = spin_lock_irqsave(&process_tree_lock);
	trace_reparent_locked(&tracee_fx.process, &init_fx.process);
	trace_reparent_locked(&tracer_fx.process, &shell_fx.process);
	spin_unlock_irqrestore(&process_tree_lock, irq);
	tracer_fx.process.pgrp = 30;
	job_look(0);
	CHECK(!process_pgrp_is_orphaned(&tracee_fx.process));
	CHECK(process_setpgid(&tracer_fx.process, 0, 0) == 0);
	CHECK(process_pgrp_is_orphaned(&tracee_fx.process));
	CHECK(!process_pgrp_is_orphaned(&tracer_fx.process));
	CHECK(group_to(&tracee_fx.process, SIGHUP) == 1);
	CHECK(group_to(&tracee_fx.process, SIGCONT) == 1);
	CHECK(group_to(&other_fx.process, SIGHUP) == 1);
	CHECK(group_to(&other_fx.process, SIGCONT) == 1);
	CHECK(group_to(&tracer_fx.process, SIGHUP) == 0);
	CHECK(group_count == 4);
}

/*
 * A stop that has begun, with no thread counted yet, makes its process a
 * stopped member: the job that is orphaned then is told.  One under a tracer
 * is not.
 */
static void
test_job_stop_begun(void)
{
	/* The shell of the job leaves the session. */
	job_init(100, 100);
	other_fx.process.state = PROCESS_RUNNING;
	other_fx.process.stop_requested = 1;
	shell_fx.process.pgrp = 50;
	CHECK(process_setsid(&shell_fx.process) == 10);
	CHECK(process_pgrp_is_orphaned(&other_fx.process));
	job_told(1);

	/* The same for a stop of a traced process. */
	job_init(100, 100);
	other_fx.process.state = PROCESS_RUNNING;
	other_fx.process.stop_requested = 1;
	other_fx.process.traced = 1;
	other_fx.process.trace_parent = &tracee_fx.process;
	shell_fx.process.pgrp = 50;
	CHECK(process_setsid(&shell_fx.process) == 10);
	CHECK(process_pgrp_is_orphaned(&other_fx.process));
	job_told(0);

	/* The shell of the job ends. */
	job_init(100, 100);
	other_fx.process.state = PROCESS_RUNNING;
	other_fx.process.stop_requested = 1;
	shell_fx.process.pgrp = 50;
	run_exit(&shell_fx);
	CHECK(process_pgrp_is_orphaned(&other_fx.process));
	job_told(1);
}

/*
 * A process that starts a session of its own orphans itself: it is told when a
 * stop of its own has begun, and nothing when none has.
 */
static void
test_job_setsid_stop_begun(void)
{
	/* The stop has begun. */
	job_init(100, 100);
	other_fx.process.state = PROCESS_RUNNING;
	other_fx.process.stop_requested = 1;
	CHECK(process_setsid(&other_fx.process) == 40);
	CHECK(group_to(&other_fx.process, SIGHUP) == 1);
	CHECK(group_to(&other_fx.process, SIGCONT) == 1);
	CHECK(group_count == 2);

	/* Without one it is told nothing. */
	job_init(100, 100);
	other_fx.process.state = PROCESS_RUNNING;
	CHECK(process_setsid(&other_fx.process) == 40);
	CHECK(group_count == 0);
}

/* Checks that a wait left nothing reserved and no lock held. */
static void
check_nothing_reserved(void)
{
	CHECK(tracee_fx.process.wait_reserved == PROCESS_WAIT_NONE);
	CHECK(!locks_held());
}

/*
 * The sleep of a wait ends on a cancellation only when the caller of the
 * selection asks for it, and a child that can be reported is reported first.
 */
static void
test_wait_cancelable(void)
{
	struct process_wait_event event;

	/* Without the bit the sleep ends on a signal only. */
	world_init();
	current_thread = &shell_fx.thread;
	sleep_interrupts = 1;
	CHECK(process_wait_select(&shell_fx.process, 30, 0, &event) == -EINTR);
	CHECK(sleep_calls == 1);
	CHECK(sleep_flags == WAITQ_INTERRUPTIBLE);
	check_nothing_reserved();

	/* With the bit it ends on a cancellation too (the waitpid path). */
	world_init();
	current_thread = &shell_fx.thread;
	sleep_interrupts = 1;
	CHECK(process_wait_select(&shell_fx.process, 30,
	    PROCESS_WAIT_CANCELABLE, &event) == -EINTR);
	CHECK(sleep_calls == 1);
	CHECK(sleep_flags == (WAITQ_INTERRUPTIBLE | WAITQ_CANCELABLE));
	check_nothing_reserved();

	/* The waitid path, which selects with a mask of its own. */
	world_init();
	current_thread = &shell_fx.thread;
	sleep_interrupts = 1;
	CHECK(process_wait_select_mask(&shell_fx.process, 30,
	    PROCESS_WAIT_CANCELABLE, PROCESS_WAIT_EVENT_EXITED,
	    &event) == -EINTR);
	CHECK(sleep_calls == 1);
	CHECK(sleep_flags == (WAITQ_INTERRUPTIBLE | WAITQ_CANCELABLE));
	check_nothing_reserved();

	/* A zombie is found before anything sleeps. */
	world_init();
	current_thread = &shell_fx.thread;
	sleep_interrupts = 1;
	tracee_fx.process.state = PROCESS_ZOMBIE;
	CHECK(process_wait_select(&shell_fx.process, 30,
	    PROCESS_WAIT_CANCELABLE, &event) == 30);
	CHECK(sleep_calls == 0);
	process_wait_abort(&event);
	check_nothing_reserved();

	/* A wait that must not block reports nothing and does not sleep. */
	world_init();
	current_thread = &shell_fx.thread;
	sleep_interrupts = 1;
	CHECK(process_wait_select(&shell_fx.process, 30,
	    WNOHANG | PROCESS_WAIT_CANCELABLE, &event) == 0);
	CHECK(sleep_calls == 0);
	check_nothing_reserved();
	current_thread = NULL;
}

int
main(void)
{
	unsigned index;

	test_tracer_exit_returns_tracee();
	test_tracer_exit_several_tracees();
	test_tracer_exit_parent_gone();
	test_tracer_exit_zombie_tracee();
	test_parent_exit_traceme();
	test_original_parent_exit();
	test_tracer_exit_attach_stop_pending();
	test_tracer_exit_attach_stop_taken();
	test_detach_attach_stop_pending();
	test_traceme_no_attach_stop();
	test_tracer_exit_exiting_thread();
	test_tracer_exit_during_stop();
	test_continue_signal();
	test_tracer_exit_next_tracer();
	test_wait_across_move();
	test_next_tracer_settings_stay();
	test_pending_trap_dropped();
	test_trap_after_let_go();
	test_parent_waits_for_traced();
	test_tracer_reports_first();
	test_tracer_ends_after_kill();
	test_detached_child();
	test_tracer_ignores_chld();
	test_tracer_ends_with_held_exit();
	test_tracer_ends_no_parent();
	test_tracer_ends_no_init();
	test_wait_selectors();
	test_sleeping_parent();
	test_parent_exiting_when_tracee_ends();
	test_parent_gone_first();
	test_picked_stop_after_attach();
	for (index = 0; index < 2; index++) {
		test_job_traced(job_tracer_sessions[index]);
		test_job_shell_ends(job_tracer_sessions[index]);
		test_job_trace_stop_only(job_tracer_sessions[index]);
		test_job_both_end(job_tracer_sessions[index]);
		test_job_leader_ends(job_tracer_sessions[index]);
		test_job_orphaned_before(job_tracer_sessions[index]);
		test_job_orphaned_no_return(job_tracer_sessions[index]);
	}
	test_job_traced_by_shell();
	test_job_parent_setsid();
	test_job_joined();
	test_job_stop_begun();
	test_job_setsid_stop_begun();
	test_wait_cancelable();
	printf("process-trace-exit-host-test: PASS\n");
	return 0;
}
