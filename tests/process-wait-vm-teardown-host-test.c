/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the kernel's wait of an exited child on the host and checks that it
 * does not report the child before the child's address space is destroyed
 * and its commit and pages are given back.
 *
 * The kernel source src/kern/proc/process.c is included into this file, so
 * the exit and wait paths run as they are built, over processes this file
 * lays out by hand.  Everything they call outside the file is replaced by a
 * function that records the call.  The spin locks are replaced by ones that
 * refuse a second take of a lock held.  The sleep of the wait queue runs a
 * scripted action in place of the reaper that destroys the address space.
 *
 * It checks that:
 *   - the end of the last thread of an ordinary process marks the teardown
 *     as pending, holds a reference of the process for the hook, and hangs
 *     the hook on the address space before the space is handed to the
 *     reaper;
 *   - a vfork child that never execed, which only borrows its parent's
 *     space, gets no hook and no pending mark;
 *   - the hook clears the mark, wakes the waiters once and drops its
 *     reference once, without a lock held on return;
 *   - the wait for the teardown returns at once when nothing is pending,
 *     sleeps while it is pending with its lock held, and goes on sleeping
 *     after a wakeup that left it pending;
 *   - process_wait_commit() and process_wait() return only after the hook
 *     ran, and after the queued address spaces were taken in their own
 *     context.
 *
 * It does not include the C library of the host: the kernel's own headers
 * are read (KERN_UAPI_NATIVE), and the host C library is only linked, for
 * printf and abort.
 *
 * Build and run from the top of the tree:
 *   clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
 *      -isystem $(clang -print-resource-dir)/include -DKERN_UAPI_NATIVE \
 *      -DKERN_PROCESS_TEST -DKERN_TEST_CHECKPOINTS -Iinclude \
 *      -Iinclude/libc -Isrc tests/process-wait-vm-teardown-host-test.c \
 *      -o build/tmp/process-wait-vm-teardown-host-test
 *   build/tmp/process-wait-vm-teardown-host-test
 *
 * The last line is "process-wait-vm-teardown-host-test: PASS".  The
 * mutations are checked by process-wait-vm-teardown-host-test-mutations.sh.
 */

#ifndef PROCESS_WAIT_VM_TEARDOWN_TEST_SOURCE
#define PROCESS_WAIT_VM_TEARDOWN_TEST_SOURCE "../src/kern/proc/process.c"
#endif
#include PROCESS_WAIT_VM_TEARDOWN_TEST_SOURCE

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

	CHECK(!lock_is_held(lock));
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

/* The order of the calls the cases look at. */
static unsigned order_counter;

static unsigned
tick(void)
{
	return ++order_counter;
}

/* The address space the exiting process hands over, and what was done to it. */
static struct vmspace fake_vmspace;
static unsigned hook_set_count;
static unsigned hook_set_at;
static struct vmspace *hook_set_vm;
static void (*hook_function)(void *);
static void *hook_argument;
static unsigned put_deferred_count;
static unsigned put_deferred_at;
static struct vmspace *put_deferred_vm;
static unsigned hook_calls;
static unsigned hook_at;

void
vmspace_set_teardown_hook(struct vmspace *vm, void (*hook)(void *),
    void *argument)
{
	hook_set_count++;
	hook_set_at = tick();
	hook_set_vm = vm;
	hook_function = hook;
	hook_argument = argument;
}

void
vmspace_put_deferred(struct vmspace *vm)
{
	put_deferred_count++;
	put_deferred_at = tick();
	put_deferred_vm = vm;
}

/* The reaper's work a parent does in its own context, and what it does. */
static unsigned reap_calls;
static unsigned reap_at;
static int reap_runs_hook;	/* the queue held the space, and it is destroyed here */

unsigned
vmspace_reap_pending(void)
{
	reap_calls++;
	reap_at = tick();
	if (reap_runs_hook && hook_function != NULL) {
		hook_calls++;
		hook_at = tick();
		CHECK(!locks_held());
		hook_function(hook_argument);
		return 1;
	}
	return 0;
}

/* The wait queue: wakes counted, and a sleep that runs the scripted reaper. */
static unsigned teardown_wakes;
static unsigned other_wakes;

void
waitq_wake_all(struct wait_queue *queue)
{
	if (queue == &process_vm_teardown_waitq) {
		CHECK(lock_is_held(&process_vm_teardown_lock));
		teardown_wakes++;
		queue->sequence++;
	} else {
		other_wakes++;
	}
}

uint64_t
waitq_sequence(const struct wait_queue *queue)
{
	return queue->sequence;
}

#define SLEEP_SLOTS 8
static unsigned sleep_count;
static unsigned sleep_at[SLEEP_SLOTS];
static unsigned sleep_flags[SLEEP_SLOTS];
static int sleep_lock_held[SLEEP_SLOTS];
static int sleep_queue_ok[SLEEP_SLOTS];
static unsigned sleep_runs_hook_at = 1;	/* the sleep, counted from one, that destroys the space */

int
waitq_sleep(struct wait_queue *queue, struct spinlock *lock,
    uint64_t observed, uint64_t deadline, unsigned flags)
{
	(void)deadline;
	CHECK(sleep_count < SLEEP_SLOTS);
	sleep_at[sleep_count] = tick();
	sleep_flags[sleep_count] = flags;
	sleep_lock_held[sleep_count] = lock_is_held(lock);
	sleep_queue_ok[sleep_count] = queue == &process_vm_teardown_waitq;
	sleep_count++;

	/* A wakeup that came since the sequence was read ends the sleep. */
	if (observed != queue->sequence)
		return EAGAIN;

	/* The lock is let go while asleep, and the reaper finishes meanwhile. */
	spin_unlock_irqrestore(lock, 0);
	if (sleep_count == sleep_runs_hook_at && hook_function != NULL) {
		hook_calls++;
		hook_at = tick();
		CHECK(!locks_held());
		hook_function(hook_argument);
	}
	(void)spin_lock_irqsave(lock);
	return 0;
}

/* The calls the exit and wait paths make that these tests do not look at. */
void tty_detach_process(struct process *process) { (void)process; }
void process_timer_cleanup(struct process *process) { (void)process; }
void sysv_ipc_process_exit(struct process *process) { (void)process; }
void filedesc_destroy(struct filedesc *files) { (void)files; }
void cwdinfo_release(struct cwdinfo *cwd) { (void)cwd; }
void cred_release(struct ucred *cred) { (void)cred; }
void vmspace_put(struct vmspace *vmspace) { (void)vmspace; }
void sched_notify_task(hal_task_t task) { (void)task; }
void sched_wakeup(struct thread *thread) { (void)thread; }
void sched_interrupt(struct thread *thread) { (void)thread; }
void sandbox_free(struct sandbox *sandbox) { (void)sandbox; }
int signal_send_process(struct process *process, int signo)
{ (void)process; (void)signo; return 0; }
void
signal_discard_process(struct process *process, sigset_t set)
{ (void)process; (void)set; }
int signal_send_process_info(struct process *process, int signo,
    const struct signal_info *info)
{ (void)process; (void)signo; (void)info; return 0; }
void signal_kill_thread_locked(struct thread *thread) { (void)thread; }
void thread_ref(struct thread *thread) { (void)thread; }
void thread_release(struct thread *thread) { (void)thread; }
uint64_t kern_ms_to_ticks(uint64_t ms) { return ms; }
uint64_t sched_ticks(void) { return 0; }
void sched_sleep(uint64_t deadline) { (void)deadline; CHECK(0); }
int vm_phys_take(size_t pages, enum vm_phys_floor floor)
{ (void)pages; (void)floor; return 0; }
void vm_phys_settle(size_t pages) { (void)pages; }
void hal_fatal(const char *file, int line, const char *message)
{
	printf("unexpected HAL fatal at %s:%d: %s\n", file, line, message);
	abort();
}
void kern_test_checkpoint(enum kern_test_checkpoint_id id, void *object)
{ (void)id; (void)object; }

/* Joining the last thread: the stand-in unlinks it, as the real join does. */
static unsigned join_calls;

int
thread_wait(struct thread *thread, int *status)
{
	struct process *process;

	(void)status;
	join_calls++;
	process = thread->proc;
	process->threads = NULL;
	process->thread_count = 0;
	return 0;
}

/* The frees: a freed process is a failure of the case that did not expect it. */
static unsigned free_count;

void
kern_free(void *pointer)
{
	(void)pointer;
	free_count++;
}

/*
 * Symbols the rest of process.c names, which the paths run here never call.
 */
#define UNUSED_STUB(name)						\
	__asm__(".globl " #name "\n" #name ": ud2\n")
UNUSED_STUB(clock_ticks_ceil);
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
UNUSED_STUB(hal_task_set_single_step);
UNUSED_STUB(kern_calloc);
UNUSED_STUB(kern_clock_timer_armed);
UNUSED_STUB(kernel_wait_task);
UNUSED_STUB(kthread_create);
UNUSED_STUB(resource_limits_default);
UNUSED_STUB(sched_sleep_locked);
UNUSED_STUB(sched_sleep_locked_notify);
UNUSED_STUB(sched_yield);
UNUSED_STUB(signal_kill_pending_locked);
UNUSED_STUB(signal_fatal_pending);
UNUSED_STUB(signal_fork);
UNUSED_STUB(thread_fork);
UNUSED_STUB(thread_start);
UNUSED_STUB(vmspace_fork);
UNUSED_STUB(vmspace_ref);
UNUSED_STUB(vmspace_set_reaper_notify);
UNUSED_STUB(vm_object_retire_pending);
UNUSED_STUB(vm_object_set_retire_notify);
UNUSED_STUB(sched_exit_current);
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

/* The processes of one case: init, the parent that waits, and its child. */
static struct fixture init_fx;
static struct fixture parent_fx;
static struct fixture child_fx;

static unsigned
refs_of(
	struct process *process)
{
	return refcount_load(&process->refs);
}

static void
world_init(void)
{
	kern_memset(&thread0, 0, sizeof(thread0));
	kern_memset(&fake_vmspace, 0, sizeof(fake_vmspace));
	fixture_init(&init_fx, 1, PROCESS_RUNNING);
	fixture_init(&parent_fx, 10, PROCESS_RUNNING);
	fixture_init(&child_fx, 30, PROCESS_EXITING);
	init_fx.process.all_next = &parent_fx.process;
	parent_fx.process.all_next = &child_fx.process;
	process_test_set_registry(&init_fx.process);
	fixture_adopt(&init_fx.process, &parent_fx.process);
	fixture_adopt(&parent_fx.process, &child_fx.process);
	child_fx.process.vmspace = &fake_vmspace;
	child_fx.thread.state = THREAD_ZOMBIE;
	process_vm_teardown_waitq.sequence = 1;
	atomic_store_release(&child_fx.process.vm_teardown_pending, 0U);

	order_counter = 0;
	hook_set_count = 0;
	hook_set_at = 0;
	hook_set_vm = NULL;
	hook_function = NULL;
	hook_argument = NULL;
	put_deferred_count = 0;
	put_deferred_at = 0;
	put_deferred_vm = NULL;
	hook_calls = 0;
	hook_at = 0;
	reap_calls = 0;
	reap_at = 0;
	reap_runs_hook = 0;
	teardown_wakes = 0;
	other_wakes = 0;
	sleep_count = 0;
	sleep_runs_hook_at = 1;
	join_calls = 0;
	free_count = 0;
	current_thread = NULL;
}

/* Ends the last thread of the child, as the scheduler's retirement does. */
static void
retire_child(void)
{
	process_thread_retired(&child_fx.thread);
	CHECK(!locks_held());
	CHECK(child_fx.process.state == PROCESS_ZOMBIE);
	CHECK(child_fx.process.vmspace == NULL);
}

/* An ordinary process: the hook is hung on its space before the reaper has it. */
static void
test_retire_sets_hook(void)
{
	unsigned refs_before;

	world_init();
	refs_before = refs_of(&child_fx.process);
	retire_child();
	CHECK(atomic_load_acquire(&child_fx.process.vm_teardown_pending) == 1U);
	CHECK(refs_of(&child_fx.process) == refs_before + 1U);
	CHECK(hook_set_count == 1);
	CHECK(hook_set_vm == &fake_vmspace);
	CHECK(hook_function == process_vm_teardown_done);
	CHECK(hook_argument == &child_fx.process);
	CHECK(put_deferred_count == 1);
	CHECK(put_deferred_vm == &fake_vmspace);
	CHECK(hook_set_at < put_deferred_at);
}

/* A vfork child that never execed borrows its parent's space: no hook. */
static void
test_retire_vfork_child_no_hook(void)
{
	unsigned refs_before;

	world_init();
	child_fx.process.vfork_borrowing = 1;
	refs_before = refs_of(&child_fx.process);
	retire_child();
	CHECK(atomic_load_acquire(&child_fx.process.vm_teardown_pending) == 0U);
	CHECK(refs_of(&child_fx.process) == refs_before);
	CHECK(hook_set_count == 0);
	CHECK(put_deferred_count == 1);
}

/* The hook clears the mark, wakes once and drops its reference once. */
static void
test_hook_effect(void)
{
	unsigned refs_before;

	world_init();
	retire_child();
	refs_before = refs_of(&child_fx.process);
	hook_function(hook_argument);
	CHECK(!locks_held());
	CHECK(atomic_load_acquire(&child_fx.process.vm_teardown_pending) == 0U);
	CHECK(teardown_wakes == 1);
	CHECK(refs_of(&child_fx.process) == refs_before - 1U);
	CHECK(free_count == 0);
}

/* Nothing pending: the wait for the teardown does not sleep. */
static void
test_wait_nothing_pending(void)
{
	world_init();
	process_wait_vm_teardown(&child_fx.process);
	CHECK(sleep_count == 0);
	CHECK(!locks_held());
}

/* Pending: it sleeps with its lock held, and returns once the hook ran. */
static void
test_wait_sleeps_until_hook(void)
{
	world_init();
	retire_child();
	process_wait_vm_teardown(&child_fx.process);
	CHECK(!locks_held());
	CHECK(sleep_count == 1);
	CHECK(sleep_lock_held[0]);
	CHECK(sleep_queue_ok[0]);
	CHECK(sleep_flags[0] == 0);
	CHECK(hook_calls == 1);
	CHECK(atomic_load_acquire(&child_fx.process.vm_teardown_pending) == 0U);
}

/* A wakeup that leaves it pending ends the sleep, and the wait sleeps again. */
static void
test_wait_sleeps_again(void)
{
	world_init();
	retire_child();
	sleep_runs_hook_at = 3;
	process_vm_teardown_waitq.sequence = 1;
	process_wait_vm_teardown(&child_fx.process);
	CHECK(sleep_count == 3);
	CHECK(hook_calls == 1);
	CHECK(hook_at > sleep_at[1]);
	CHECK(atomic_load_acquire(&child_fx.process.vm_teardown_pending) == 0U);
}

/* A wait that reaps a child waits for the space, after taking the queue. */
static void
test_commit_waits_for_teardown(void)
{
	struct process_wait_event event;
	unsigned committed_at;
	pid_t pid;

	world_init();
	retire_child();
	current_thread = &parent_fx.thread;
	pid = process_wait_select(&parent_fx.process, 30, 0, &event);
	CHECK(pid == 30);
	CHECK(event.kind == PROCESS_WAIT_EXITED);

	/* The reaper has not taken the space yet: the wait does. */
	CHECK(process_wait_commit(&event) == 0);
	committed_at = tick();
	CHECK(!locks_held());
	CHECK(reap_calls == 1);
	CHECK(hook_calls == 1);
	CHECK(atomic_load_acquire(&child_fx.process.vm_teardown_pending) == 0U);
	CHECK(hook_at > reap_at);
	CHECK(hook_at < committed_at);
	CHECK(sleep_count == 1);
	CHECK(!has_child(&parent_fx.process, &child_fx.process));
	CHECK(child_fx.process.state == PROCESS_DEAD);
	CHECK(free_count == 0);
	current_thread = NULL;
}

/* The queue was taken here and the space is destroyed here: no sleep. */
static void
test_commit_no_sleep_when_done_here(void)
{
	struct process_wait_event event;

	world_init();
	retire_child();
	reap_runs_hook = 1;
	current_thread = &parent_fx.thread;
	CHECK(process_wait_select(&parent_fx.process, 30, 0, &event) == 30);
	CHECK(process_wait_commit(&event) == 0);
	CHECK(reap_calls == 1);
	CHECK(hook_calls == 1);
	CHECK(sleep_count == 0);
	CHECK(!has_child(&parent_fx.process, &child_fx.process));
	current_thread = NULL;
}

/* A vfork child's wait does not wait for a teardown nobody will do. */
static void
test_commit_vfork_child_no_wait(void)
{
	struct process_wait_event event;

	world_init();
	child_fx.process.vfork_borrowing = 1;
	retire_child();
	current_thread = &parent_fx.thread;
	CHECK(process_wait_select(&parent_fx.process, 30, 0, &event) == 30);
	CHECK(process_wait_commit(&event) == 0);
	CHECK(sleep_count == 0);
	CHECK(hook_calls == 0);
	current_thread = NULL;
}

/* process_wait() gives the same guarantee. */
static void
test_process_wait_waits_for_teardown(void)
{
	int status;

	world_init();
	retire_child();
	child_fx.process.exit_status = 0;
	current_thread = &parent_fx.thread;
	CHECK(process_wait(&child_fx.process, &status) == 0);
	CHECK(!locks_held());
	CHECK(join_calls == 1);
	CHECK(reap_calls == 1);
	CHECK(hook_calls == 1);
	CHECK(hook_at > reap_at);
	CHECK(sleep_count == 1);
	CHECK(atomic_load_acquire(&child_fx.process.vm_teardown_pending) == 0U);
	CHECK(!has_child(&parent_fx.process, &child_fx.process));
	current_thread = NULL;
}

int
main(void)
{
	test_retire_sets_hook();
	test_retire_vfork_child_no_hook();
	test_hook_effect();
	test_wait_nothing_pending();
	test_wait_sleeps_until_hook();
	test_wait_sleeps_again();
	test_commit_waits_for_teardown();
	test_commit_no_sleep_when_done_here();
	test_commit_vfork_child_no_wait();
	test_process_wait_waits_for_teardown();
	printf("process-wait-vm-teardown-host-test: PASS\n");
	return 0;
}
