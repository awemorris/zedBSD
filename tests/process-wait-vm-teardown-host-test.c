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
 *     the hook on the address space before the process is a zombie that a
 *     parent can see (the point where the waiters are woken and the SIGCHLD
 *     is sent), and before the space is handed to the reaper;
 *   - a vfork child that never execed, which only borrows its parent's
 *     space, and a process whose space is lent to a vfork child, get no
 *     hook and no pending mark, and the borrower stops being counted before
 *     it drops its reference;
 *   - the hook clears the mark, wakes the waiters once and drops its
 *     reference once, without a lock held on return;
 *   - the wait for the teardown returns at once when nothing is pending,
 *     sleeps while it is pending with its lock held and a kill ends the
 *     sleep, says so once after ten seconds, and goes on sleeping after a
 *     wakeup that left it pending;
 *   - process_wait_commit() and process_wait() return only after the hook
 *     ran, after the child's own queued space was taken in their own
 *     context; a kill of the waiter ends the wait with the child reaped;
 *     a space destroyed by a synchronous put before the wait looks costs
 *     the wait nothing;
 *   - the reaping reports the CPU time of the child and of the children it
 *     waited for, and charges the same to the parent's children counters;
 *   - a wait that was asked not to block (WNOHANG) reaps the child without
 *     sleeping for the space and without destroying it in the caller;
 *   - the wait for the teardown asks for its own space again at each wakeup
 *     and each time its report interval runs out, so a space that came to
 *     the reaper's queue late is destroyed by the waiter.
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

/* The process whose space the cases tear down. */
static struct process *expected_owner;

/* The space's borrowers, as the vmspace stand-ins count them. */
static int space_lent;		/* the space has a borrower: is_borrowed says so */
static unsigned borrow_end_count;
static unsigned borrow_end_at;
static struct vmspace *borrow_end_vm;

int
vmspace_is_borrowed(struct vmspace *vm)
{
	(void)vm;
	return space_lent;
}

void
vmspace_borrow_end(struct vmspace *vm)
{
	borrow_end_count++;
	borrow_end_at = tick();
	borrow_end_vm = vm;
}

void vmspace_borrow_begin(struct vmspace *vm) { (void)vm; }

/* The reaper's work a parent does in its own context, and what it does. */
static unsigned reap_calls;
static unsigned reap_at;
static int reap_runs_hook;	/* the queue held the space, and it is destroyed here */
static unsigned reap_runs_hook_at;	/* the call, counted from one, that finds it queued; zero for none */

unsigned
vmspace_reap_owned(void (*hook)(void *), void *argument)
{
	reap_calls++;
	reap_at = tick();
	CHECK(!locks_held());
	CHECK(hook == process_vm_teardown_done);
	CHECK(argument == expected_owner);
	if ((reap_runs_hook || reap_calls == reap_runs_hook_at) &&
	    hook_function != NULL) {
		hook_calls++;
		hook_at = tick();
		hook_function(hook_argument);
		return 1;
	}
	return 0;
}

unsigned vmspace_reap_pending(void) { return 0; }

/* The state of the reaper's queue the report of a long wait shows. */
static unsigned report_calls;

void
vmspace_reap_report(struct vmspace_reap_report *report)
{
	report_calls++;
	CHECK(!locks_held());
	report->queued = 1;
	report->destroying = 2;
	report->stage = 3;
	report->region_start = 0x4000;
}

/* The log: counted, and never written with a lock held. */
static unsigned log_count;

void
kern_logf(const char *format, ...)
{
	(void)format;
	CHECK(!locks_held());
	log_count++;
}

/*
 * The wait queues: wakes counted, and a sleep that runs the scripted reaper.
 *
 * The first wake of the parent's children is the exit's publication of the
 * zombie to the waiters: what the child looked like at that moment is kept.
 */
static unsigned teardown_wakes;
static unsigned other_wakes;
static unsigned publish_wakes;
static int publish_zombie;
static unsigned publish_pending;
static unsigned publish_hook_count;
static unsigned publish_ref_count;
static struct process *publish_child;

void
waitq_wake_all(struct wait_queue *queue)
{
	if (queue == &expected_owner->vm_teardown_waitq) {
		CHECK(lock_is_held(&expected_owner->vm_teardown_lock));
		teardown_wakes++;
		queue->sequence++;
	} else if (publish_child != NULL &&
	    queue == &publish_child->parent->child_waitq) {
		if (publish_wakes == 0) {
			publish_zombie = publish_child->state == PROCESS_ZOMBIE;
			publish_pending = atomic_load_acquire(
			    &publish_child->vm_teardown_pending);
			publish_hook_count = hook_set_count;
			publish_ref_count = refcount_load(&publish_child->refs);
		}
		publish_wakes++;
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
static uint64_t sleep_deadline[SLEEP_SLOTS];
static int sleep_lock_held[SLEEP_SLOTS];
static int sleep_queue_ok[SLEEP_SLOTS];
static unsigned sleep_runs_hook_at = 1;	/* the sleep, counted from one, that destroys the space */
static unsigned sleep_killed_at;	/* the sleep that a kill ends, or zero */
static unsigned sleep_timeout_at;	/* the sleep that its deadline ends, or zero */
static unsigned sleep_timeouts;	/* how many sleeps, from the first, its deadline ends */

int
waitq_sleep(struct wait_queue *queue, struct spinlock *lock,
    uint64_t observed, uint64_t deadline, unsigned flags)
{
	CHECK(sleep_count < SLEEP_SLOTS);
	sleep_at[sleep_count] = tick();
	sleep_flags[sleep_count] = flags;
	sleep_deadline[sleep_count] = deadline;
	sleep_lock_held[sleep_count] = lock_is_held(lock);
	sleep_queue_ok[sleep_count] = queue == &expected_owner->vm_teardown_waitq &&
	    lock == &expected_owner->vm_teardown_lock;
	sleep_count++;

	/* A wakeup that came since the sequence was read ends the sleep. */
	if (observed != queue->sequence)
		return EAGAIN;

	/* A kill of the sleeping thread ends the sleep with no wakeup. */
	if (sleep_count == sleep_killed_at)
		return EINTR;

	/* The deadline passes with no wakeup. */
	if (sleep_count == sleep_timeout_at || sleep_count <= sleep_timeouts) {
		CHECK(deadline != 0);
		return ETIMEDOUT;
	}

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
static unsigned sigchld_count;
static int sigchld_zombie;
static unsigned sigchld_pending;
static unsigned sigchld_hook_count;

int
signal_send_process_info(struct process *process, int signo,
    const struct signal_info *info)
{
	(void)info;
	if (signo == SIGCHLD && publish_child != NULL &&
	    process == publish_child->parent) {
		sigchld_count++;
		sigchld_zombie = publish_child->state == PROCESS_ZOMBIE;
		sigchld_pending = atomic_load_acquire(
		    &publish_child->vm_teardown_pending);
		sigchld_hook_count = hook_set_count;
	}
	return 0;
}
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
/* When the vfork child let its parent go, and the wait it let go. */
static unsigned vfork_release_at;
static struct process_vfork_wait vfork_wait_fx;

void kern_test_checkpoint(enum kern_test_checkpoint_id id, void *object)
{
	(void)object;
	if (id == KERN_TEST_VFORK_RELEASE_TAKEN)
		vfork_release_at = tick();
}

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
UNUSED_STUB(sched_wait_task);
UNUSED_STUB(signal_cred_may_send);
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
	child_fx.process.vm_teardown_waitq.sequence = 1;
	atomic_store_release(&child_fx.process.vm_teardown_pending, 0U);
	expected_owner = &child_fx.process;
	publish_child = &child_fx.process;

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
	reap_runs_hook_at = 0;
	report_calls = 0;
	teardown_wakes = 0;
	other_wakes = 0;
	publish_wakes = 0;
	publish_zombie = 0;
	publish_pending = 0;
	publish_hook_count = 0;
	publish_ref_count = 0;
	sigchld_count = 0;
	sigchld_zombie = 0;
	sigchld_pending = 0;
	sigchld_hook_count = 0;
	space_lent = 0;
	borrow_end_count = 0;
	borrow_end_at = 0;
	borrow_end_vm = NULL;
	vfork_release_at = 0;
	kern_memset(&vfork_wait_fx, 0, sizeof(vfork_wait_fx));
	log_count = 0;
	sleep_count = 0;
	sleep_runs_hook_at = 1;
	sleep_killed_at = 0;
	sleep_timeout_at = 0;
	sleep_timeouts = 0;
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
	CHECK(borrow_end_count == 0);
}

/*
 * The parent finds the zombie, and is told of it, only once the mark, the
 * reference and the hook are in place: a parent that wakes on the zombie and
 * reaps it at once finds the teardown pending.
 */
static void
test_pending_when_zombie_published(void)
{
	world_init();
	retire_child();
	CHECK(sigchld_count == 1);
	CHECK(sigchld_zombie);
	CHECK(sigchld_pending == 1U);
	CHECK(sigchld_hook_count == 1);
	CHECK(publish_wakes >= 1);
	CHECK(publish_zombie);
	CHECK(publish_pending == 1U);
	CHECK(publish_hook_count == 1);
	CHECK(publish_ref_count == 3U);
}

/* A vfork child that never execed borrows its parent's space: no hook. */
static void
test_retire_vfork_child_no_hook(void)
{
	unsigned refs_before;

	world_init();
	child_fx.process.vfork_borrowing = 1;
	child_fx.process.vfork_wait = &vfork_wait_fx;
	refs_before = refs_of(&child_fx.process);
	retire_child();
	CHECK(atomic_load_acquire(&child_fx.process.vm_teardown_pending) == 0U);
	CHECK(refs_of(&child_fx.process) == refs_before);
	CHECK(hook_set_count == 0);
	CHECK(publish_pending == 0U);
	CHECK(put_deferred_count == 1);

	/* The borrower is not counted any more by the time it lets go. */
	CHECK(borrow_end_count == 1);
	CHECK(borrow_end_vm == &fake_vmspace);
	CHECK(borrow_end_at < put_deferred_at);

	/* And before the lender is let go, so its own end sees no borrower. */
	CHECK(vfork_release_at != 0);
	CHECK(vfork_wait_fx.released == 1);
	CHECK(borrow_end_at < vfork_release_at);
}

/* A space lent to a vfork child that is still running: no hook, no mark. */
static void
test_retire_lent_space_no_hook(void)
{
	unsigned refs_before;

	world_init();
	space_lent = 1;
	refs_before = refs_of(&child_fx.process);
	retire_child();
	CHECK(atomic_load_acquire(&child_fx.process.vm_teardown_pending) == 0U);
	CHECK(refs_of(&child_fx.process) == refs_before);
	CHECK(hook_set_count == 0);
	CHECK(publish_pending == 0U);
	CHECK(put_deferred_count == 1);
	CHECK(borrow_end_count == 0);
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
	CHECK(hook_calls == 1);
	CHECK(reap_calls == 0);
	CHECK(atomic_load_acquire(&child_fx.process.vm_teardown_pending) == 0U);
	CHECK(log_count == 0);
}

/* The sleep ends on a kill and on nothing else a signal brings. */
static void
test_wait_sleep_is_killable(void)
{
	world_init();
	retire_child();
	process_wait_vm_teardown(&child_fx.process);
	CHECK(sleep_count == 1);
	CHECK(sleep_flags[0] == WAITQ_KILLABLE);
}

/* A wakeup that leaves it pending ends the sleep, and the wait sleeps again. */
static void
test_wait_sleeps_again(void)
{
	world_init();
	retire_child();
	sleep_runs_hook_at = 3;
	child_fx.process.vm_teardown_waitq.sequence = 1;
	process_wait_vm_teardown(&child_fx.process);
	CHECK(sleep_count == 3);
	CHECK(hook_calls == 1);
	CHECK(hook_at > sleep_at[1]);
	CHECK(atomic_load_acquire(&child_fx.process.vm_teardown_pending) == 0U);
}

/*
 * A wait that a kill ends returns, with the mark still set and nothing
 * logged: the sleep is not retried.
 */
static void
test_wait_ended_by_kill(void)
{
	world_init();
	retire_child();
	sleep_killed_at = 1;
	process_wait_vm_teardown(&child_fx.process);
	CHECK(!locks_held());
	CHECK(sleep_count == 1);
	CHECK(hook_calls == 0);
	CHECK(atomic_load_acquire(&child_fx.process.vm_teardown_pending) == 1U);
	CHECK(log_count == 0);
}

/*
 * The wait says so once after ten seconds, with no lock held, asks for its
 * space once more, and then sleeps with a new deadline until the hook runs.
 */
static void
test_wait_reports_long_wait(void)
{
	world_init();
	retire_child();
	sleep_timeout_at = 1;
	sleep_runs_hook_at = 2;
	process_wait_vm_teardown(&child_fx.process);
	CHECK(!locks_held());
	CHECK(sleep_count == 2);
	CHECK(sleep_deadline[0] == 10000);
	CHECK(sleep_deadline[1] == 10000);
	CHECK(sleep_lock_held[1]);
	CHECK(log_count == 1);
	CHECK(report_calls == 1);
	CHECK(reap_calls == 1);
	CHECK(hook_calls == 1);
	CHECK(atomic_load_acquire(&child_fx.process.vm_teardown_pending) == 0U);
}

/* A wait that reaps a child waits for the space, after taking its own. */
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

	/* The reaper has not taken the space yet: the wait asks for it. */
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

/* The space is queued and destroyed here: no sleep. */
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

/*
 * The reaping reports what the child and the children it waited for spent,
 * and charges the same to the parent's children counters.
 */
static void
test_commit_reports_descendant_usage(void)
{
	struct process_wait_event event;
	uint64_t user_ticks;
	uint64_t system_ticks;

	world_init();
	retire_child();
	reap_runs_hook = 1;
	child_fx.process.user_ticks = 5;
	child_fx.process.system_ticks = 7;
	child_fx.process.child_user_ticks = 110;
	child_fx.process.child_system_ticks = 130;
	parent_fx.process.child_user_ticks = 1000;
	parent_fx.process.child_system_ticks = 2000;
	user_ticks = 0;
	system_ticks = 0;
	current_thread = &parent_fx.thread;
	CHECK(process_wait_select(&parent_fx.process, 30, 0, &event) == 30);
	CHECK(process_wait_commit_usage(&event, &user_ticks,
	    &system_ticks) == 0);
	CHECK(user_ticks == 115);
	CHECK(system_ticks == 137);
	CHECK(parent_fx.process.child_user_ticks == 1115);
	CHECK(parent_fx.process.child_system_ticks == 2137);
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
	CHECK(reap_calls == 0);
	CHECK(hook_calls == 0);
	current_thread = NULL;
}

/* The same for a process whose space is lent to a running vfork child. */
static void
test_commit_lent_space_no_wait(void)
{
	struct process_wait_event event;

	world_init();
	space_lent = 1;
	retire_child();
	current_thread = &parent_fx.thread;
	CHECK(process_wait_select(&parent_fx.process, 30, 0, &event) == 30);
	CHECK(process_wait_commit(&event) == 0);
	CHECK(sleep_count == 0);
	CHECK(reap_calls == 0);
	current_thread = NULL;
}

/*
 * A wait that a kill ends still reports the child: the child is reaped and
 * its status is not lost.
 */
static void
test_commit_ended_by_kill_reaps(void)
{
	struct process_wait_event event;

	world_init();
	retire_child();
	sleep_killed_at = 1;
	current_thread = &parent_fx.thread;
	CHECK(process_wait_select(&parent_fx.process, 30, 0, &event) == 30);
	CHECK(process_wait_commit(&event) == 0);
	CHECK(!locks_held());
	CHECK(sleep_count == 1);
	CHECK(hook_calls == 0);
	CHECK(!has_child(&parent_fx.process, &child_fx.process));
	CHECK(child_fx.process.state == PROCESS_DEAD);
	current_thread = NULL;
}

/*
 * The last reference was dropped by a synchronous put (exec, ptrace, ps) and
 * the hook ran before the wait looked: the wait costs nothing.
 */
static void
test_commit_space_destroyed_by_sync_put(void)
{
	struct process_wait_event event;

	world_init();
	retire_child();
	CHECK(!locks_held());
	hook_function(hook_argument);
	CHECK(atomic_load_acquire(&child_fx.process.vm_teardown_pending) == 0U);
	current_thread = &parent_fx.thread;
	CHECK(process_wait_select(&parent_fx.process, 30, 0, &event) == 30);
	CHECK(process_wait_commit(&event) == 0);
	CHECK(sleep_count == 0);
	CHECK(reap_calls == 0);
	CHECK(!has_child(&parent_fx.process, &child_fx.process));
	CHECK(child_fx.process.state == PROCESS_DEAD);
	current_thread = NULL;
}

/*
 * Two waits out of time and a late-queued space: the wait is not given up,
 * says so once, sets a new deadline each time, asks for its space after each
 * and, when it finds the space queued, destroys it here.
 */
static void
test_wait_retries_reap_at_timeout(void)
{
	static struct thread reaper_fx;

	world_init();
	retire_child();
	kern_memset(&reaper_fx, 0, sizeof(reaper_fx));
	reaper_fx.wait_pc = 0x1234;
	reaper_thread = &reaper_fx;
	sleep_timeouts = 2;
	sleep_runs_hook_at = 99;
	reap_runs_hook_at = 2;
	process_wait_vm_teardown(&child_fx.process);
	reaper_thread = NULL;
	CHECK(!locks_held());
	CHECK(sleep_count == 2);
	CHECK(sleep_deadline[0] == 10000);
	CHECK(sleep_deadline[1] == 10000);
	CHECK(log_count == 1);
	CHECK(report_calls == 1);
	CHECK(reap_calls == 2);
	CHECK(hook_calls == 1);
	CHECK(atomic_load_acquire(&child_fx.process.vm_teardown_pending) == 0U);
}

/*
 * A wakeup that leaves the space pending, with the space queued by then: the
 * wait takes it in its own context and returns, though the reaper never ran.
 */
static void
test_wait_takes_late_queued_space(void)
{
	world_init();
	retire_child();
	sleep_runs_hook_at = 99;
	reap_runs_hook_at = 1;
	process_wait_vm_teardown(&child_fx.process);
	CHECK(!locks_held());
	CHECK(sleep_count == 1);
	CHECK(reap_calls == 1);
	CHECK(hook_calls == 1);
	CHECK(log_count == 0);
	CHECK(atomic_load_acquire(&child_fx.process.vm_teardown_pending) == 0U);
}

/*
 * A wait that was not to block (WNOHANG) reaps the child and reports it at
 * once: it neither sleeps for the address space nor destroys it in the
 * caller's context.  The reaper has the space still.
 */
static void
test_commit_nohang_does_not_wait(void)
{
	struct process_wait_event event;

	world_init();
	retire_child();
	reap_runs_hook = 1;
	current_thread = &parent_fx.thread;
	CHECK(process_wait_select(&parent_fx.process, 30, WNOHANG, &event) == 30);
	CHECK(event.no_hang);
	CHECK(process_wait_commit(&event) == 0);
	CHECK(!locks_held());
	CHECK(sleep_count == 0);
	CHECK(reap_calls == 0);
	CHECK(hook_calls == 0);
	CHECK(log_count == 0);
	CHECK(atomic_load_acquire(&child_fx.process.vm_teardown_pending) == 1U);
	CHECK(!has_child(&parent_fx.process, &child_fx.process));
	CHECK(child_fx.process.state == PROCESS_DEAD);

	/* The hook, when the reaper runs it, still lets the child's memory go. */
	hook_function(hook_argument);
	CHECK(atomic_load_acquire(&child_fx.process.vm_teardown_pending) == 0U);
	current_thread = NULL;
}

/* A wait that blocks keeps the guarantee, over the same child. */
static void
test_commit_blocking_flag_clear(void)
{
	struct process_wait_event event;

	world_init();
	retire_child();
	current_thread = &parent_fx.thread;
	CHECK(process_wait_select(&parent_fx.process, 30, 0, &event) == 30);
	CHECK(!event.no_hang);
	process_wait_abort(&event);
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
	test_pending_when_zombie_published();
	test_retire_vfork_child_no_hook();
	test_retire_lent_space_no_hook();
	test_hook_effect();
	test_wait_nothing_pending();
	test_wait_sleeps_until_hook();
	test_wait_sleep_is_killable();
	test_wait_sleeps_again();
	test_wait_ended_by_kill();
	test_wait_reports_long_wait();
	test_wait_retries_reap_at_timeout();
	test_wait_takes_late_queued_space();
	test_commit_waits_for_teardown();
	test_commit_no_sleep_when_done_here();
	test_commit_reports_descendant_usage();
	test_commit_vfork_child_no_wait();
	test_commit_lent_space_no_wait();
	test_commit_ended_by_kill_reaps();
	test_commit_space_destroyed_by_sync_put();
	test_commit_nohang_does_not_wait();
	test_commit_blocking_flag_clear();
	test_process_wait_waits_for_teardown();
	printf("process-wait-vm-teardown-host-test: PASS\n");
	return 0;
}
