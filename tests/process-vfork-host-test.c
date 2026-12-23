/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the wait of a vfork parent of the kernel on the host and checks how
 * it ends: normally when the child execs or ends, and early, without a
 * return to user mode, when the parent is killed or retired.
 *
 * The kernel source src/kern/proc/process.c is included into this file, so
 * the wait, the child's release and the exit path run as they are built,
 * over processes this file lays out by hand.  Everything they call outside
 * the file is replaced here by a function that records the call or returns
 * what the case says: the wait queue sleep and the inspection of fatal
 * requests answer from lists, a checkpoint can run a callback, and the end
 * of the exiting thread returns to the test.  The spin locks are replaced by
 * ones that refuse a second take of a lock held.
 *
 * The cases:
 *   V1  the tie of a child to the wait holds a reference
 *   V2  the child released first: the parent does not sleep
 *   V3  the parent sleeps, wakes without the release, and goes on
 *   V4  a kill while the child still holds the wait: the parent leaves the
 *       child, drops its reference, and exits killed; the child's later
 *       release touches nothing
 *   V5  the parent leaves while the child sits between the two sections of
 *       its release: the parent does not unhook, sleeps once unkillably with
 *       the wait's lock held until released is set, and only then goes on
 *   V6  a sibling's kill that is not yet on this thread: the wait goes on
 *   V7  a retirement: EINTR, the child left, no exit
 *   V8  no lock is held where the parent leaves, drops the reference or exits
 *   V9  the parent's drop of the last reference to the child (the free) runs
 *       with no lock held and with interrupts on, on every way out
 *
 * Interrupts are modelled by one flag: a take of a lock clears it and the
 * release restores what the take returned, so a release that restores the
 * wrong state is seen where the case asks for interrupts on.
 *
 * The parent of the cases is a running process with this one thread only,
 * so a kill ends the process through the thread's own exit.
 *
 * Build and run from the top of the tree:
 *   clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
 *      -isystem $(clang -print-resource-dir)/include -DKERN_UAPI_NATIVE \
 *      -DKERN_PROCESS_TEST -DKERN_TEST_CHECKPOINTS -Iinclude \
 *      -Iinclude/libc -Isrc tests/process-vfork-host-test.c \
 *      -o build/tmp/process-vfork-host-test
 *   build/tmp/process-vfork-host-test
 *
 * -DPROCESS_VFORK_TEST_SOURCE=\"path\" tests another copy of process.c (the
 * mutation check does).  The last line is "process-vfork-host-test: PASS".
 */

#ifdef PROCESS_VFORK_TEST_SOURCE
#include PROCESS_VFORK_TEST_SOURCE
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
static int expect_free;
static int locks_held(void);
static int irq_enabled = 1;	/* the modelled state of interrupts */

/* Whether one lock is held. */
static int
lock_is_held(struct spinlock *lock)
{
	unsigned index;

	for (index = 0; index < LOCK_SLOTS; index++) {
		if (held_locks[index] == lock)
			return 1;
	}
	return 0;
}

unsigned long
spin_lock_irqsave(struct spinlock *lock)
{
	unsigned index;

	/* The first take after the leave began finds nothing held. */
	if (expect_free) {
		CHECK(!locks_held());
		expect_free = 0;
	}
	for (index = 0; index < LOCK_SLOTS; index++)
		CHECK(held_locks[index] != lock);
	for (index = 0; index < LOCK_SLOTS; index++) {
		if (held_locks[index] == NULL) {
			unsigned long saved = irq_enabled;

			held_locks[index] = lock;
			irq_enabled = 0;
			return saved;
		}
	}
	CHECK(0);
	return 0;
}

void
spin_unlock_irqrestore(struct spinlock *lock, unsigned long irq)
{
	unsigned index;

	for (index = 0; index < LOCK_SLOTS; index++) {
		if (held_locks[index] == lock) {
			held_locks[index] = NULL;
			irq_enabled = (int)irq;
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

/* The wake and the sleep of the wait queue: what they saw and answer. */
static unsigned wake_calls;
static struct wait_queue *wake_queue;

void
waitq_wake_all(struct wait_queue *queue)
{
	wake_calls++;
	wake_queue = queue;
}

uint64_t
waitq_sequence(const struct wait_queue *queue)
{
	(void)queue;
	return 0;
}

#define SLEEP_SLOTS 8
static int sleep_answers[SLEEP_SLOTS];
static unsigned sleep_count;
static unsigned sleep_flags[SLEEP_SLOTS];
static int sleep_lock_held[SLEEP_SLOTS];
static int sleep_released_before[SLEEP_SLOTS];
static int sleep_release_now;	/* sets released in the first sleep */
static unsigned sleep_answer_count;
static struct process_vfork_wait *sleep_wait;
static int sleep_release_after;	/* sets released after this many sleeps */

int
waitq_sleep(struct wait_queue *queue, struct spinlock *lock,
    uint64_t observed, uint64_t deadline, unsigned flags)
{
	int answer;

	(void)queue;
	(void)observed;
	(void)deadline;
	CHECK(sleep_count < sleep_answer_count);
	sleep_flags[sleep_count] = flags;
	sleep_lock_held[sleep_count] = lock_is_held(lock);
	sleep_released_before[sleep_count] = sleep_wait->released;
	if (sleep_release_now && sleep_count == 0)
		sleep_wait->released = 1;
	answer = sleep_answers[sleep_count];
	sleep_count++;
	if (sleep_release_after != 0 && sleep_count == (unsigned)sleep_release_after)
		sleep_wait->released = 1;
	return answer;
}

/* The inspection of fatal requests: answers from a list. */
static enum signal_fatal fatal_answers[SLEEP_SLOTS];
static unsigned fatal_answer_count;
static unsigned fatal_count;
static int fatal_locks_held;

enum signal_fatal
signal_fatal_pending(const struct thread *thread)
{
	enum signal_fatal answer;

	(void)thread;
	CHECK(fatal_count < fatal_answer_count);
	answer = fatal_answers[fatal_count++];
	fatal_locks_held = locks_held();
	CHECK(fatal_locks_held == 0);

	/* From a fatal answer on, the next take finds no lock held. */
	if (answer != SIGNAL_FATAL_NONE)
		expect_free = 1;
	return answer;
}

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

void
signal_discard_process(struct process *process, sigset_t set)
{
	(void)process;
	(void)set;
}
int signal_send_process_info(struct process *process, int signo,
    const struct signal_info *info)
{ (void)process; (void)signo; (void)info; return 0; }
void signal_kill_thread_locked(struct thread *thread) { (void)thread; }
int signal_cred_may_send(const struct ucred *sender_cred,
    struct process *target)
{ (void)sender_cred; (void)target; return 1; }
void sched_wait_task(void) { CHECK(0); }
void thread_ref(struct thread *thread) { (void)thread; }
void thread_release(struct thread *thread) { (void)thread; }
uint64_t kern_ms_to_ticks(uint64_t ms) { return ms; }
uint64_t sched_ticks(void) { return 0; }
void sched_sleep(uint64_t deadline) { (void)deadline; CHECK(0); }

/* The frees of a process: what the stub saw when it was called. */
static void *free_pointer;
static unsigned free_count;
static int free_locks_held;
static int free_irq_enabled;

void
kern_free(void *pointer)
{
	free_pointer = pointer;
	free_count++;
	free_locks_held = locks_held();
	free_irq_enabled = irq_enabled;
}
void hal_fatal(const char *file, int line, const char *message)
{
	printf("unexpected HAL fatal at %s:%d: %s\n", file, line, message);
	abort();
}

/* A callback the case can set for the release's checkpoint. */
static void (*release_taken_hook)(struct process *process);

void
kern_test_checkpoint(enum kern_test_checkpoint_id id, void *object)
{
	if (id == KERN_TEST_VFORK_RELEASE_TAKEN && release_taken_hook != NULL)
		release_taken_hook(object);
}

/*
 * Symbols the rest of process.c names, which the paths run here never call.
 */
#define UNUSED_STUB(name)						\
	__asm__(".globl " #name "\n" #name ": ud2\n")
UNUSED_STUB(clock_ticks_ceil);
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
UNUSED_STUB(sched_sleep_locked);
UNUSED_STUB(sched_sleep_locked_notify);
UNUSED_STUB(sched_yield);
UNUSED_STUB(signal_kill_pending_locked);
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


/* What the stand-in of the robust walk saw. */
static unsigned robust_count;
static struct thread *robust_thread;
static int robust_locks_held;
static int robust_irq_enabled;
static unsigned robust_at;
static enum process_state robust_state;

void
robust_release_current(void)
{
	robust_count++;
	robust_thread = current_thread;
	robust_locks_held = locks_held();
	robust_irq_enabled = irq_enabled;
	robust_at = ++sequence;
	robust_state = current_thread->proc->state;
}

/* The processes of one case: init and its child. */
static struct fixture init_fx;
static struct fixture child_fx;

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
	robust_irq_enabled = -1;
	robust_at = 0;
	robust_state = PROCESS_RUNNING;
	sequence = 0;
	sysv_at = 0;
	exit_reached = 0;
	irq_enabled = 1;
	free_pointer = NULL;
	free_count = 0;
	free_locks_held = -1;
	free_irq_enabled = -1;
}

/* The child that borrows the parent's address space, and its wait. */
static struct fixture vchild_fx;
static struct process_vfork_wait wait;

static void
vfork_world_init(void)
{
	world_init();
	fixture_init(&vchild_fx, 31, PROCESS_RUNNING);
	refcount_init(&vchild_fx.process.refs, 1);
	kern_memset(&wait, 0, sizeof(wait));
	current_thread = &child_fx.thread;
	release_taken_hook = NULL;
	expect_free = 0;
	wake_calls = 0;
	wake_queue = NULL;
	sleep_count = 0;
	sleep_answer_count = 0;
	sleep_release_after = 0;
	sleep_release_now = 0;
	sleep_wait = &wait;
	fatal_count = 0;
	fatal_answer_count = 0;
	fatal_locks_held = -1;
}

static void
set_sleeps(unsigned count, const int *answers)
{
	unsigned index;

	CHECK(count <= SLEEP_SLOTS);
	for (index = 0; index < count; index++)
		sleep_answers[index] = answers[index];
	sleep_answer_count = count;
}

static void
set_fatals(unsigned count, const enum signal_fatal *answers)
{
	unsigned index;

	CHECK(count <= SLEEP_SLOTS);
	for (index = 0; index < count; index++)
		fatal_answers[index] = answers[index];
	fatal_answer_count = count;
}

/* V1 */
static void
test_bind(void)
{
	vfork_world_init();
	vfork_wait_bind(&wait, &vchild_fx.process);
	CHECK(refcount_load(&vchild_fx.process.refs) == 2);
	CHECK(vchild_fx.process.vfork_wait == &wait);
	CHECK(wait.child == vchild_fx.process.pid);
	CHECK(wait.child_process == &vchild_fx.process);
}

/* V2 */
static void
test_release_first(void)
{
	pid_t result;

	vfork_world_init();
	vfork_wait_bind(&wait, &vchild_fx.process);
	process_vfork_release(&vchild_fx.process);
	CHECK(wait.released == 1);
	CHECK(wake_calls == 1);
	CHECK(wake_queue == &wait.waitq);
	CHECK(vchild_fx.process.vfork_wait == NULL);
	CHECK(vfork_wait_child(&wait, &result) == 0);
	CHECK(sleep_count == 0);
	CHECK(result == vchild_fx.process.pid);
	CHECK(refcount_load(&vchild_fx.process.refs) == 1);
	CHECK(!locks_held());
}

/* V3 */
static void
test_sleep_then_release(void)
{
	static const int answers[] = { 0, EAGAIN, 0 };
	unsigned index;
	pid_t result;

	vfork_world_init();
	vfork_wait_bind(&wait, &vchild_fx.process);
	set_sleeps(3, answers);
	sleep_release_after = 3;
	CHECK(vfork_wait_child(&wait, &result) == 0);
	CHECK(sleep_count == 3);
	for (index = 0; index < 3; index++) {
		CHECK(sleep_flags[index] == WAITQ_KILLABLE);
		CHECK(sleep_lock_held[index] == 1);
	}
	CHECK(fatal_count == 0);
	CHECK(result == vchild_fx.process.pid);
	CHECK(refcount_load(&vchild_fx.process.refs) == 1);
	CHECK(!locks_held());
}

/* Runs the parent's wait to its end by the exit of the thread. */
static void
run_to_exit(void)
{
	pid_t result;

	result = 0;
	if (__builtin_setjmp(exit_buffer) == 0)
		(void)vfork_wait_child(&wait, &result);
}

/* Sets the child's poison state: its wait is gone, as after the parent's death. */
static void
check_after_leave(void)
{
	/* The child's reference is dropped and it no longer sees the wait. */
	CHECK(vchild_fx.process.vfork_wait == NULL);
	CHECK(refcount_load(&vchild_fx.process.refs) == 1);
	CHECK(!locks_held());
}

/* V4 and V8 for a kill */
static void
test_kill_child_holds(void)
{
	static const int sleeps[] = { EINTR };
	static const enum signal_fatal fatals[] = { SIGNAL_FATAL_KILL };

	vfork_world_init();
	vfork_wait_bind(&wait, &vchild_fx.process);
	set_sleeps(1, sleeps);
	set_fatals(1, fatals);
	run_to_exit();

	/* The parent ended, killed, having left the child. */
	CHECK(exit_reached == 1);
	CHECK(fatal_count == 1);
	check_after_leave();
	CHECK(child_fx.process.state == PROCESS_EXITING);
	CHECK(child_fx.process.exit_status == (SIGKILL & 0x7f));
	CHECK(robust_count == 1);
	CHECK(robust_locks_held == 0);
	CHECK(robust_irq_enabled == 1);
	CHECK(irq_enabled == 1);

	/* The child's release now finds the wait gone and touches nothing. */
	kern_memset(&wait, 0xa5, sizeof(wait));
	wake_calls = 0;
	process_vfork_release(&vchild_fx.process);
	CHECK(wake_calls == 0);
	CHECK(((unsigned char *)&wait)[0] == 0xa5);
	CHECK(wait.released == (int)0xa5a5a5a5);
	current_thread = NULL;
}

/* V5 */
static unsigned between_calls;

static void
between_sections(struct process *process)
{
	static const int answers[] = { 0 };

	/* The parent leaves now: the child has the wait but has not released. */
	CHECK(process == &vchild_fx.process);
	CHECK(process->vfork_wait == NULL);
	CHECK(wait.released == 0);
	between_calls++;
	set_sleeps(1, answers);
	sleep_release_now = 1;
	vfork_wait_detach(&wait);

	/* One sleep, not killable, with the wait's lock, ended by the release. */
	CHECK(sleep_count == 1);
	CHECK(sleep_flags[0] == 0);
	CHECK(sleep_lock_held[0] == 1);
	CHECK(sleep_released_before[0] == 0);
	CHECK(wait.released == 1);
	CHECK(!locks_held());
	CHECK(irq_enabled == 1);
}

static void
test_unhook_between_sections(void)
{
	vfork_world_init();
	vfork_wait_bind(&wait, &vchild_fx.process);
	between_calls = 0;
	release_taken_hook = between_sections;
	process_vfork_release(&vchild_fx.process);
	release_taken_hook = NULL;
	CHECK(between_calls == 1);

	/* The child's second section then ran as the parent had waited. */
	CHECK(wait.released == 1);
	CHECK(wake_calls == 1);
	CHECK(sleep_count == 1);
	CHECK(!locks_held());
	CHECK(irq_enabled == 1);

	/* A parent that comes after the release has nothing to wait for. */
	vfork_wait_detach(&wait);
	CHECK(vfork_wait_unhook(&wait) == 0);
	CHECK(!locks_held());
}

/* V6 */
static void
test_kill_comes_late(void)
{
	static const int sleeps[] = { EINTR, EINTR };
	static const enum signal_fatal fatals[] = {
		SIGNAL_FATAL_NONE, SIGNAL_FATAL_KILL
	};

	vfork_world_init();
	vfork_wait_bind(&wait, &vchild_fx.process);
	set_sleeps(2, sleeps);
	set_fatals(2, fatals);
	run_to_exit();

	/* The first look found nothing fatal and the wait went on. */
	CHECK(sleep_count == 2);
	CHECK(sleep_lock_held[0] == 1);
	CHECK(sleep_lock_held[1] == 1);
	CHECK(fatal_count == 2);
	CHECK(exit_reached == 1);
	check_after_leave();
	CHECK(child_fx.process.state == PROCESS_EXITING);
	CHECK(child_fx.process.exit_status == (SIGKILL & 0x7f));
	current_thread = NULL;
}

/* V7 */
static void
test_retire(void)
{
	static const int sleeps[] = { EINTR };
	static const enum signal_fatal fatals[] = { SIGNAL_FATAL_RETIRE };
	pid_t result;

	vfork_world_init();
	vfork_wait_bind(&wait, &vchild_fx.process);
	set_sleeps(1, sleeps);
	set_fatals(1, fatals);
	result = 0;
	CHECK(vfork_wait_child(&wait, &result) == EINTR);
	CHECK(exit_reached == 0);
	CHECK(robust_count == 0);
	check_after_leave();
	CHECK(child_fx.process.state == PROCESS_RUNNING);
	current_thread = NULL;
}

/*
 * V9: the child's other reference is gone, so the parent's drop is the last
 * one and frees the child.  The free runs with no lock held and interrupts
 * on, whichever way the parent leaves the wait.
 */
static void
last_reference_world(void)
{
	vfork_world_init();
	vchild_fx.process.state = PROCESS_DEAD;
	vfork_wait_bind(&wait, &vchild_fx.process);
	CHECK(refcount_load(&vchild_fx.process.refs) == 2);
	(void)refcount_put(&vchild_fx.process.refs);
}

static void
check_freed(void)
{
	CHECK(free_count == 1);
	CHECK(free_pointer == &vchild_fx.process);
	CHECK(free_locks_held == 0);
	CHECK(free_irq_enabled == 1);
}

static void
test_last_reference(void)
{
	static const int sleeps[] = { EINTR };
	static const enum signal_fatal kill_fatals[] = { SIGNAL_FATAL_KILL };
	static const enum signal_fatal retire_fatals[] = { SIGNAL_FATAL_RETIRE };
	pid_t result;

	/* The child released first. */
	last_reference_world();
	process_vfork_release(&vchild_fx.process);
	CHECK(vfork_wait_child(&wait, &result) == 0);
	check_freed();

	/* The child released while the parent slept. */
	last_reference_world();
	set_sleeps(1, (const int[]){ 0 });
	sleep_release_after = 1;
	CHECK(vfork_wait_child(&wait, &result) == 0);
	check_freed();

	/* A kill. */
	last_reference_world();
	set_sleeps(1, sleeps);
	set_fatals(1, kill_fatals);
	run_to_exit();
	CHECK(exit_reached == 1);
	check_freed();
	CHECK(robust_irq_enabled == 1);
	current_thread = NULL;

	/* A retirement. */
	last_reference_world();
	set_sleeps(1, sleeps);
	set_fatals(1, retire_fatals);
	CHECK(vfork_wait_child(&wait, &result) == EINTR);
	check_freed();
	current_thread = NULL;
}

int
main(void)
{
	test_bind();
	test_release_first();
	test_sleep_then_release();
	test_kill_child_holds();
	test_unhook_between_sections();
	test_kill_comes_late();
	test_retire();
	test_last_reference();
	printf("process-vfork-host-test: PASS\n");
	return 0;
}
