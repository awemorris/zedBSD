/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the kernel's exit of a process on the host and checks that every thread
 * of it hands its robust mutexes on (BUG-806).
 *
 * The kernel source src/kern/proc/process.c is included into this file, so the
 * exit path runs as it is built, over processes this file lays out by hand.
 * Everything the exit path calls outside the file is replaced here by a
 * function that records the call.  The spin locks are replaced by ones that
 * refuse a second take of a lock held, and the end of the exiting thread
 * returns to the test.
 *
 * A thread that ends by _exit, by exit or by a fatal signal does not pass
 * thread_exit(), so the walk of its list of robust mutexes has to be made on
 * the path it does pass, process_exit_final().  The test checks, for the
 * thread that owns the exit and for a thread that the owner killed:
 *   - robust_release_current() is called once, by that thread;
 *   - no lock is held at the call (the walk may fault and sleep);
 *   - for the owner, the call comes before the SysV shared memory of the
 *     process is detached, and before the process is marked as exiting.
 * It also runs the exit of a thread that exec retires, with a stop under way,
 * through thread_exit() and thread_sched_retired() of thread.c, which is
 * included too: the thread leaves the stop generation once and does not own
 * the exit of the process.
 *
 * init (process 1) is the exception: its end is the end of the system, so
 * neither path walks its lists, which would read memory that may sit on a
 * dead disk.  The test checks that for exit(2), a fatal signal and the last
 * thread_exit() of init, and for a thread of init that ends while init is
 * exiting; and that a thread of init that ends while init goes on, and every
 * thread of any other process, still hands its mutexes on.
 *
 * It does not include the C library of the host: the kernel's own headers
 * are read (KERN_UAPI_NATIVE), and the host C library is only linked, for
 * printf and exit.
 *
 * Build and run from the top of the tree:
 *   sh tests/process-exit-robust-host-test.sh
 *
 * ROBUST_TEST_PROCESS_C and ROBUST_TEST_THREAD_C name other copies of the two
 * sources (the mutation check uses them).
 *
 * The last line is "process-exit-robust-host-test: PASS".
 */

#ifndef ROBUST_TEST_PROCESS_C
#define ROBUST_TEST_PROCESS_C "../src/kern/proc/process.c"
#endif
#ifndef ROBUST_TEST_THREAD_C
#define ROBUST_TEST_THREAD_C "../src/kern/proc/thread.c"
#endif

#include ROBUST_TEST_PROCESS_C
#include ROBUST_TEST_THREAD_C

int printf(const char *, ...);
void exit(int) __attribute__((noreturn));

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			exit(1);					\
		}							\
	} while (0)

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

/* thread_current() of thread.c finds the thread through the task. */
hal_task_t
hal_task_get_current(void)
{
	return current_thread;
}

void *
hal_task_get_private(hal_task_t task)
{
	return task;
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

/* What the stubs saw. */
static struct thread *step_threads[8];
static int step_values[8];
static unsigned step_count;

int
hal_task_set_single_step(hal_task_t task, int enable)
{
	CHECK(step_count < 8);
	step_threads[step_count] = task;
	step_values[step_count] = enable;
	step_count++;
	return 0;
}

void
sched_wakeup(struct thread *thread)
{
	(void)thread;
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

/* The calls the exit path makes that these tests do not look at. */
void tty_detach_process(struct process *process) { (void)process; }
void process_timer_cleanup(struct process *process) { (void)process; }

/* The order the recorded calls were made in. */
static unsigned sequence;
static unsigned sysv_at;

void
sysv_ipc_process_exit(struct process *process)
{
	(void)process;
	sysv_at = ++sequence;
}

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
void sched_interrupt(struct thread *thread) { (void)thread; }
void sandbox_free(struct sandbox *sandbox) { (void)sandbox; }
int signal_send_process(struct process *process, int signo)
{ (void)process; (void)signo; return 0; }

int signal_send_process_info(struct process *process, int signo,
    const struct signal_info *info)
{ (void)process; (void)signo; (void)info; return 0; }
void signal_kill_thread_locked(struct thread *thread) { (void)thread; }
int signal_cred_may_send(const struct ucred *sender_cred,
    struct process *target)
{ (void)sender_cred; (void)target; return 1; }
uint64_t kern_ms_to_ticks(uint64_t ms) { return ms; }
uint64_t sched_ticks(void) { return 0; }
uint64_t sched_perf_counter(void) { return 0; }

/*
 * The thread a case leaves running after it committed its exit.  The exit of
 * the process sleeps until it has ended; the sleep is when the scheduler
 * retires it.  A sleep for anything else fails.
 */
static struct thread *retiring;

void
sched_sleep(uint64_t deadline)
{
	(void)deadline;
	CHECK(!locks_held());
	CHECK(retiring != NULL);
	retiring->state = THREAD_ZOMBIE;
	retiring = NULL;
}

void kern_free(void *pointer) { (void)pointer; }
void hal_fatal(const char *file, int line, const char *message)
{
	printf("unexpected HAL fatal at %s:%d: %s\n", file, line, message);
	exit(1);
}
void kern_test_checkpoint(enum kern_test_checkpoint_id id, void *object)
{ (void)id; (void)object; }

/*
 * Symbols the rest of process.c names, which the paths run here never call.
 */
#define UNUSED_STUB(name)						\
	__asm__(".globl " #name "\n" #name ": ud2\n")
UNUSED_STUB(clock_ticks);
UNUSED_STUB(clock_ticks_ceil);
UNUSED_STUB(hal_task_set_debug_points);
UNUSED_STUB(hal_task_create);
UNUSED_STUB(hal_task_get_space);
UNUSED_STUB(sched_add);
UNUSED_STUB(sched_complete_switch);
UNUSED_STUB(sched_nice_priority);
UNUSED_STUB(sched_prepare_thread);
UNUSED_STUB(sched_set_cpu);
UNUSED_STUB(sched_wait_task);
UNUSED_STUB(vmspace_user_range_valid);
UNUSED_STUB(cred_alloc_root);
UNUSED_STUB(cred_may_trace);
UNUSED_STUB(cred_ref);
UNUSED_STUB(cwdinfo_clone);
UNUSED_STUB(filedesc_clone);
UNUSED_STUB(filedesc_create);
UNUSED_STUB(filedesc_set_limit);
UNUSED_STUB(hal_irq_disable);
UNUSED_STUB(hal_irq_enable);
UNUSED_STUB(hal_task_destroy);
UNUSED_STUB(hal_task_fork_current);
UNUSED_STUB(hal_task_set_private);
UNUSED_STUB(kern_calloc);
UNUSED_STUB(kern_clock_timer_armed);
UNUSED_STUB(kernel_wait_task);
UNUSED_STUB(resource_limits_default);
UNUSED_STUB(sched_sleep_locked);
UNUSED_STUB(sched_sleep_locked_notify);
UNUSED_STUB(sched_yield);
UNUSED_STUB(signal_kill_pending_locked);
UNUSED_STUB(signal_fatal_pending);
UNUSED_STUB(signal_fork);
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
	refcount_init(&fixture->thread.refs, 2);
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


/* What the stand-in of the robust walk saw. */
static unsigned robust_count;
static struct thread *robust_thread;
static int robust_locks_held;
static unsigned robust_at;
static enum process_state robust_state;

void
robust_release_current(void)
{
	robust_count++;
	robust_thread = current_thread;
	robust_locks_held = locks_held();
	robust_at = ++sequence;
	robust_state = current_thread->proc->state;
}

/* The processes of one case: init, its child, and a second thread. */
static struct fixture init_fx;
static struct fixture child_fx;
static struct thread second;

static void
world_init(void)
{
	kern_memset(&thread0, 0, sizeof(thread0));
	fixture_init(&init_fx, 1, PROCESS_RUNNING);
	fixture_init(&child_fx, 30, PROCESS_RUNNING);
	init_fx.process.all_next = &child_fx.process;
	process_test_set_registry(&init_fx.process);
	fixture_adopt(&init_fx.process, &child_fx.process);
	robust_count = 0;
	robust_thread = NULL;
	robust_locks_held = -1;
	robust_at = 0;
	robust_state = PROCESS_RUNNING;
	sequence = 0;
	sysv_at = 0;
	exit_reached = 0;
	retiring = NULL;
}

/* The only thread of a process ends by exit(2) or by a fatal signal. */
static void
test_owner_exit(
	int by_signal)
{
	world_init();
	current_thread = &child_fx.thread;
	if (__builtin_setjmp(exit_buffer) == 0) {
		if (by_signal)
			exit1_signal(SIGKILL);
		else
			exit1(0);
	}

	/* The thread ends, with the walk made once and before the exit proper. */
	CHECK(exit_reached == 1);
	CHECK(!locks_held());
	CHECK(robust_count == 1);
	CHECK(robust_thread == &child_fx.thread);
	CHECK(robust_locks_held == 0);
	CHECK(robust_at != 0);
	CHECK(robust_at < sysv_at);
	CHECK(robust_state == PROCESS_RUNNING);
	current_thread = NULL;
}

/* A thread killed by the owner of the exit walks its own list, too. */
static void
test_killed_sibling(void)
{
	world_init();
	kern_memset(&second, 0, sizeof(second));
	second.proc = &child_fx.process;
	second.tid = 301;
	second.task = &second;
	second.state = THREAD_RUNNING;
	refcount_init(&second.refs, 2);
	child_fx.thread.proc_next = &second;
	child_fx.process.thread_count = 2;

	/* The owner has ended and left the process exiting. */
	child_fx.thread.exit_committed = 1;
	child_fx.thread.state = THREAD_ZOMBIE;
	child_fx.process.state = PROCESS_EXITING;
	current_thread = &second;
	if (__builtin_setjmp(exit_buffer) == 0)
		exit1_signal(SIGKILL);

	/* It is not the owner, so it does not detach the shared memory. */
	CHECK(exit_reached == 1);
	CHECK(!locks_held());
	CHECK(robust_count == 1);
	CHECK(robust_thread == &second);
	CHECK(robust_locks_held == 0);
	CHECK(sysv_at == 0);
	current_thread = NULL;
}

/*
 * A thread that exec retires leaves through the exit path of a thread while
 * a stop is under way, and then through the retirement of the scheduler.
 * It is not the last thread, so it does not own the exit of the process; it
 * leaves the stop generation once, at the exit, and not again when it is
 * retired.  The thread that execs stays a target.
 */
static void
test_retired_thread_leaves_stop(
	int acknowledged)
{
	world_init();
	kern_memset(&second, 0, sizeof(second));
	second.proc = &child_fx.process;
	second.tid = 301;
	second.task = &second;
	second.state = THREAD_RUNNING;
	refcount_init(&second.refs, 2);
	child_fx.thread.proc_next = &second;
	child_fx.process.thread_count = 2;

	/* A stop is under way; the thread that execs is the first thread. */
	child_fx.process.stop_requested = 1;
	child_fx.process.stop_generation = 5;
	child_fx.process.stop_signo = SIGSTOP;
	child_fx.process.stop_target_count = 2;
	child_fx.thread.stop_generation = 4;
	if (acknowledged) {
		second.stop_generation = 5;
		child_fx.process.stop_ack_count = 1;
	} else {
		second.stop_generation = 4;
		child_fx.process.stop_ack_count = 0;
	}
	second.terminate_requested = 1;

	/* The retired thread ends through the exit path of a thread. */
	current_thread = &second;
	if (__builtin_setjmp(exit_buffer) == 0)
		thread_exit(0);
	CHECK(exit_reached == 1);
	CHECK(!locks_held());
	CHECK(robust_count == 1);
	CHECK(robust_thread == &second);
	CHECK(second.exit_committed == 1);

	/* It does not own the exit: the process and its stop go on. */
	CHECK(child_fx.process.state == PROCESS_RUNNING);
	CHECK(sysv_at == 0);
	CHECK(child_fx.process.stop_requested == 1);
	CHECK(child_fx.process.stop_target_count == 1);
	CHECK(child_fx.process.stop_ack_count == 0);

	/* The scheduler retires it; the generation is not reduced twice. */
	second.state = THREAD_EXITING;
	current_thread = NULL;
	thread_sched_retired(&second);
	CHECK(!locks_held());
	CHECK(second.state == THREAD_ZOMBIE);
	CHECK(child_fx.process.state == PROCESS_RUNNING);
	CHECK(child_fx.process.stop_requested == 1);
	CHECK(child_fx.process.stop_target_count == 1);
	CHECK(child_fx.process.stop_ack_count == 0);
	CHECK(child_fx.thread.exit_committed == 0);
	CHECK(refcount_load(&second.refs) == 2);
}

/* Gives a process a second thread, which runs. */
static void
add_second_thread(
	struct fixture *fixture)
{
	kern_memset(&second, 0, sizeof(second));
	second.proc = &fixture->process;
	second.tid = fixture->thread.tid + 1;
	second.task = &second;
	second.state = THREAD_RUNNING;
	refcount_init(&second.refs, 2);
	fixture->thread.proc_next = &second;
	fixture->process.thread_count = 2;
}

/*
 * The only thread of init ends by exit(2), by a fatal signal or by
 * thread_exit(): init's memory is not read.
 */
static void
test_init_owner_exit(
	int how)
{
	world_init();
	current_thread = &init_fx.thread;
	if (__builtin_setjmp(exit_buffer) == 0) {
		if (how == 0)
			exit1(0);
		else if (how == 1)
			exit1_signal(SIGKILL);
		else
			thread_exit(0);
	}
	CHECK(exit_reached == 1);
	CHECK(!locks_held());
	CHECK(init_fx.thread.exit_committed == 1);
	CHECK(robust_count == 0);

	/* It was the last thread, so the process is taken down. */
	CHECK(init_fx.process.state == PROCESS_EXITING);
	CHECK(sysv_at != 0);
	current_thread = NULL;
}

/*
 * A thread of init ends while init goes on: it hands its mutexes to the
 * others, which live.
 */
static void
test_init_other_thread_goes_on(void)
{
	world_init();
	add_second_thread(&init_fx);
	current_thread = &second;
	if (__builtin_setjmp(exit_buffer) == 0)
		thread_exit(0);
	CHECK(exit_reached == 1);
	CHECK(!locks_held());
	CHECK(second.exit_committed == 1);
	CHECK(init_fx.process.state == PROCESS_RUNNING);
	CHECK(robust_count == 1);
	CHECK(robust_thread == &second);
	CHECK(robust_locks_held == 0);
	current_thread = NULL;
}

/*
 * The first thread of init, which stays on the list, ends while the second
 * one lives: the second is not overlooked, so the first hands its mutexes on.
 */
static void
test_init_first_thread_goes_on(void)
{
	world_init();
	add_second_thread(&init_fx);
	current_thread = &init_fx.thread;
	if (__builtin_setjmp(exit_buffer) == 0)
		thread_exit(0);
	CHECK(exit_reached == 1);
	CHECK(!locks_held());
	CHECK(init_fx.thread.exit_committed == 1);
	CHECK(init_fx.process.state == PROCESS_RUNNING);
	CHECK(robust_count == 1);
	CHECK(robust_thread == &init_fx.thread);
	current_thread = NULL;
}

/*
 * The last thread of init that is left ends.  The other one has committed
 * its exit and not yet stopped running (0), or is a zombie that carries no
 * mark of a commit (1); neither keeps init alive.
 */
static void
test_init_last_of_two(
	int how)
{
	world_init();
	add_second_thread(&init_fx);
	if (how == 0) {
		init_fx.thread.exit_committed = 1;
		retiring = &init_fx.thread;
	} else {
		init_fx.thread.state = THREAD_ZOMBIE;
	}
	current_thread = &second;
	if (__builtin_setjmp(exit_buffer) == 0)
		thread_exit(0);
	CHECK(exit_reached == 1);
	CHECK(!locks_held());
	CHECK(second.exit_committed == 1);
	CHECK(robust_count == 0);
	CHECK(init_fx.process.state == PROCESS_EXITING);
	CHECK(sysv_at != 0);
	current_thread = NULL;
}

/*
 * init is exiting, and another of its threads, still to commit beside it,
 * ends: by thread_exit() (0) or by the kill the owner of the exit sent (1).
 */
static void
test_init_thread_while_exiting(
	int how)
{
	world_init();
	add_second_thread(&init_fx);
	init_fx.process.state = PROCESS_EXITING;
	current_thread = &second;
	if (__builtin_setjmp(exit_buffer) == 0) {
		if (how == 0)
			thread_exit(0);
		else
			exit1_signal(SIGKILL);
	}
	CHECK(exit_reached == 1);
	CHECK(!locks_held());
	CHECK(second.exit_committed == 1);
	CHECK(robust_count == 0);
	current_thread = NULL;
}

/* The last thread of any other process walks its list on thread_exit(), too. */
static void
test_owner_thread_exit(void)
{
	world_init();
	current_thread = &child_fx.thread;
	if (__builtin_setjmp(exit_buffer) == 0)
		thread_exit(0);
	CHECK(exit_reached == 1);
	CHECK(!locks_held());
	CHECK(robust_count == 1);
	CHECK(robust_thread == &child_fx.thread);
	CHECK(child_fx.process.state == PROCESS_EXITING);
	CHECK(sysv_at != 0);
	current_thread = NULL;
}

int
main(void)
{
	test_owner_exit(0);
	test_owner_exit(1);
	test_killed_sibling();
	test_retired_thread_leaves_stop(1);
	test_retired_thread_leaves_stop(0);
	test_init_owner_exit(0);
	test_init_owner_exit(1);
	test_init_owner_exit(2);
	test_init_other_thread_goes_on();
	test_init_first_thread_goes_on();
	test_init_last_of_two(0);
	test_init_last_of_two(1);
	test_init_thread_while_exiting(0);
	test_init_thread_while_exiting(1);
	test_owner_thread_exit();
	printf("process-exit-robust-host-test: PASS\n");
	return 0;
}
