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
 *
 * It does not include the C library of the host: the kernel's own headers
 * are read (KERN_UAPI_NATIVE), and the host C library is only linked, for
 * printf and abort.
 *
 * Build and run from the top of the tree:
 *   clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
 *      -isystem $(clang -print-resource-dir)/include -DKERN_UAPI_NATIVE \
 *      -DKERN_PROCESS_TEST -DKERN_TEST_CHECKPOINTS -Iinclude \
 *      -Iinclude/libc -Isrc tests/process-exit-robust-host-test.c \
 *      -o build/tmp/process-exit-robust-host-test
 *   build/tmp/process-exit-robust-host-test
 *
 * The last line is "process-exit-robust-host-test: PASS".
 */

#include "../src/kern/proc/process.c"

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
static unsigned woken_count;
static struct thread *woken_thread;
static unsigned child_wake_count;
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
	/* The resume is made outside the tree lock. */
	woken_thread = thread;
	woken_count++;
}

void
waitq_wake_all(struct wait_queue *queue)
{
	(void)queue;
	child_wake_count++;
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
void sched_notify_task(hal_task_t task) { (void)task; }
void sched_interrupt(struct thread *thread) { (void)thread; }
void sandbox_free(struct sandbox *sandbox) { (void)sandbox; }
int signal_send_process(struct process *process, int signo)
{ (void)process; (void)signo; return 0; }

#define STOP_SET ((sigset_t)1 << ((unsigned)SIGSTOP - 1U))

/* The discard of the attach's SIGSTOP, with the resumes made before it. */
static unsigned discard_count;
static struct process *discard_process;
static sigset_t discard_set;
static unsigned discard_woken;

void
signal_discard_process(struct process *process, sigset_t set)
{
	discard_count++;
	discard_process = process;
	discard_set = set;
	discard_woken = woken_count;
}
int signal_send_process_info(struct process *process, int signo,
    const struct signal_info *info)
{ (void)process; (void)signo; (void)info; return 0; }
void signal_kill_thread_locked(struct thread *thread) { (void)thread; }
void thread_ref(struct thread *thread) { (void)thread; }
void thread_release(struct thread *thread) { (void)thread; }
uint64_t kern_ms_to_ticks(uint64_t ms) { return ms; }
uint64_t sched_ticks(void) { return 0; }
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
UNUSED_STUB(sched_sleep_locked_notify);
UNUSED_STUB(sched_yield);
UNUSED_STUB(signal_fork);
UNUSED_STUB(thread_fork);
UNUSED_STUB(thread_start);
UNUSED_STUB(thread_wait);
UNUSED_STUB(vmspace_fork);
UNUSED_STUB(vmspace_reap_pending);
UNUSED_STUB(vmspace_ref);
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

int
main(void)
{
	test_owner_exit(0);
	test_owner_exit(1);
	test_killed_sibling();
	printf("process-exit-robust-host-test: PASS\n");
	return 0;
}
