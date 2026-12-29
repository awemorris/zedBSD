/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Kernel thread objects backed by opaque HAL tasks
 */

#ifndef KERN_KERN_THREAD_H
#define KERN_KERN_THREAD_H

#include <kern/atomic.h>
#include <kern/sched-priority.h>
#include <kern/types.h>
#include <kern/vm-phys.h>
#include <kern/waitq.h>
#include <uapi/signal.h>
#include <uapi/types.h>
#include <stdint.h>

#ifndef KERN_HEADER_DRIVER_ONLY
#include <kern/sched.h>
#include <kern/desktop-balancer-policy.h>
#include <kern/wait-summary.h>
#include <kern/signal.h>
#endif

struct poll_waiter;
struct process;
struct spinlock;
struct ucred;
struct thread;
struct vm_io_token;

#ifndef KERN_HEADER_DRIVER_ONLY
/* The thread object, which only the kernel reads; drivers hold a pointer. */

#define THREAD_FLAG_IDLE	0x00000001U
/* How deep signal handlers nest on one thread. */
#define SIGNAL_NEST_MAX		8

/* The arguments of one system call a restart keeps. */
#define THREAD_SYSCALL_ARGS	6

/*
 * What a thread saves when it enters one signal handler.
 *
 * One level lives in a thread for as long as its handler runs, so a handler
 * that is interrupted by another signal can be unwound in order.
 */
struct thread_signal_level {
	uint32_t token;
	sigset_t saved_mask;
	uint32_t restart_number;
	uintptr_t restart_args[THREAD_SYSCALL_ARGS];
	unsigned restart_on_return;
	unsigned used_altstack;
	uintptr_t user_ucontext;
	struct uapi_ucontext saved_ucontext;
};

enum thread_state {
	THREAD_NEW = 0,
	THREAD_RUNNABLE,
	THREAD_RUNNING,
	THREAD_SLEEPING,
	THREAD_EXITING,
	THREAD_ZOMBIE,
	THREAD_REAPING,
	THREAD_DEAD,
};

struct buf_reserve_use;

/*
 * One thread of execution of a process, or of the kernel itself.
 *
 * It lives from creation until the last reference is dropped; the scheduler,
 * the owning process, and any waiter hold references while they use it.
 */
struct thread {
	refcount_t refs;
	tid_t tid;
	struct process *proc;
	kern_task_handle_t task;
	enum thread_state state;
	unsigned flags;
	unsigned notify_pending;
	unsigned state_generation;

	/*
	 * Monotonic wakeup latch for interruptible kernel waits.  A signal or
	 * kernel retirement request advances this before touching scheduler
	 * state, so a waiter can detect an interrupt delivered immediately
	 * before it publishes THREAD_SLEEPING.
	 */
	volatile uint64_t interrupt_generation;

	int exit_status;
	uintptr_t user_exit_value;
	unsigned detached;
	unsigned join_claimed;

	/*
	 * TID of the joining thread which owns join_claimed (zero means none).
	 * Protected by proc->lock; STOP redispatch may re-enter only for this
	 * owner.
	 */
	tid_t join_owner_tid;

	/*
	 * Sticky pthread-cancellation request.  Wait registration can use a
	 * lock other than proc->lock, so readers outside that lock use atomic
	 * access.
	 */
	volatile unsigned cancel_pending;

	unsigned terminate_requested;

	/*
	 * The address of the thread's struct kern_robust_head in its own
	 * address space, 0 for none; written only by the thread itself, and
	 * by fork before the child runs.
	 */
	uintptr_t robust_head;

	/*
	 * Published under proc->lock before scheduler retirement begins.
	 * Process exit ownership counts this flag rather than racing
	 * THREAD_EXITING state, which belongs to the scheduler lock domain.
	 */
	unsigned exit_committed;

	unsigned stop_generation;

	/*
	 * Set while the thread is on its way to stop for the SIGSTOP a
	 * tracer's attach sent, under proc->lock.  A tracer that lets go
	 * before the stop begins leaves nobody to end it, so none begins.
	 */
	unsigned trace_attach_taken;

	/*
	 * The signal the tracer chose for the stop this thread recorded for it:
	 * -1 while that record has no answer, and 0 when no record is out.
	 * Written under proc->lock; the thread takes it once the stop is over,
	 * by when the process's record may be another thread's.
	 */
	int trace_answer;

	/*
	 * Set when a tracer has let the process go and what it set on this
	 * thread is still to be taken back.  Written under proc->lock; only
	 * the thread itself takes it back, and only it may look at it without
	 * the lock.
	 */
	volatile unsigned trace_withdraw;

	struct wait_queue join_waitq;
	struct sched sched;
	struct thread *proc_next;

	/*
	 * The credential this thread's system calls use, a reference taken
	 * from the process at each system call entry.  Only the thread itself
	 * changes it, and the last thread_release() drops it.
	 */
	struct ucred *cred;

	/*
	 * Protected by the thread ID registry lock.
	 */
	struct thread *tid_next;

	/*
	 * Intrusive link used only while sleeping on a process child event.
	 */
	struct thread *wait_next;

	struct wait_token wait_token;

	/*
	 * Where this thread sleeps, for the sleep diagnostic and the sleep
	 * state of a process.  Only the thread itself writes them, around
	 * each sleep: wait_pc is the address the sleep was entered from (zero
	 * while the thread is not asleep), wait_name the name of the queue it
	 * waits on (empty when none), wait_interruptible whether a signal can
	 * end the sleep.  Other CPUs read them without a lock
	 * (<kern/wait-summary.h>).
	 */
	uintptr_t wait_pc;
	char wait_name[WAIT_NAME_MAX];
	unsigned wait_interruptible;

	void (
		*kernel_entry)(
		void *);
	void *kernel_arg;
	sigset_t signal_mask;
	sigset_t signal_pending;
	struct signal_info signal_info[NSIG];
	sigset_t signal_suspend_mask;
	uint32_t signal_token;
	uint32_t signal_token_counter;
	unsigned signal_depth;
	struct thread_signal_level signal_levels[SIGNAL_NEST_MAX];
	unsigned signal_suspended;

	/*
	 * A signal a tracer put in place of a job-control stop taken inside
	 * a system call (zero for none), and the description of the signal
	 * it replaced.  The next return to user mode delivers it without a
	 * second report to the tracer.
	 */
	int signal_trace_signo;
	struct signal_info signal_trace_info;
	uintptr_t signal_altstack_base;
	size_t signal_altstack_size;
	unsigned signal_altstack_flags;
	unsigned signal_on_altstack_depth;
	sigset_t signal_wait_set;
	unsigned signal_waiting;
	uint32_t syscall_restart_number;
	uintptr_t syscall_restart_args[THREAD_SYSCALL_ARGS];
	unsigned syscall_restart_valid;

	/*
	 * A successful sigreturn can request an in-kernel redispatch of the
	 * interrupted syscall.  The HAL only restores the generic user context;
	 * syscall policy remains entirely in the kernel dispatcher.
	 */
	unsigned syscall_redispatch_valid;

	/*
	 * True only while syscall_dispatch_body() is re-entering a syscall that
	 * was interrupted by a transparent process stop, or by a signal that
	 * another thread took.
	 */
	unsigned syscall_stop_redispatch;

	/*
	 * Absolute deadline retained only across such a redispatch.  Ordinary
	 * signal-handler restarts begin a fresh syscall attempt and therefore
	 * initialize this state again.
	 */
	uint64_t syscall_wait_deadline;

	unsigned syscall_wait_deadline_valid;

	/*
	 * The poll this thread is scanning for, while it scans: the objects
	 * whose changes are to wake it (poll_wait_object).  Only the thread
	 * itself reads and writes it.
	 */
	struct poll_waiter *poll_waiter;

	/*
	 * Set when an interruptible kernel wait unwinds solely to acknowledge a
	 * process stop generation.  syscall_dispatch() consumes it and retries
	 * without exposing EINTR after SIGCONT.
	 */
	unsigned stop_interrupted;

	/*
	 * Set when this thread is told, during a system call, of a signal that
	 * is deliverable to it.  If the call ends with EINTR and no signal is
	 * left for this thread, another thread took it, and the dispatcher runs
	 * the call again.  Only the thread itself reads and writes it.
	 */
	unsigned signal_interrupted;

	/*
	 * Nonzero from a user-origin syscall/fault entry until the architecture
	 * is ready to return to user mode.  A depth, rather than a boolean,
	 * keeps the accounting contract valid across nested kernel execution.
	 */
	unsigned accounting_kernel_depth;

	/*
	 * The interrupt depth this thread took off its CPU when it switched
	 * away from inside an interrupt: a handler
	 * that slept.  Only the thread itself writes it, around its own
	 * switch; it gives the depth to the CPU it runs on again.
	 */
	unsigned irq_depth_saved;

	uint32_t fault_vector;
	uintptr_t fault_eip;
	uintptr_t fault_address;

	/*
	 * Nonzero while the thread holds something a user program may need to
	 * answer it, such as the lease of an image: a filesystem made by a
	 * program then refuses at once instead of waiting.  Only the thread
	 * itself uses it.
	 */
	unsigned external_wait_refused;

	/*
	 * What the memory books keep for the thread.
	 *
	 * vm_io_commit_depth counts the journal commits the thread is inside
	 * of; buf_reserve_use names the reserved buffer lines the thread may
	 * take, NULL for none (kern/buf.h); vm_fault_depth counts the page
	 * faults the thread is handling;
	 * vm_io_token_stack and vm_io_token_depth hold the I/O tokens it
	 * holds (at most two, the outer one first);
	 * vm_inflight_frames counts the frames it has taken and not yet handed
	 * over; vm_pin_spare is what is left of its pin reserve; and
	 * vm_last_shortage is the last claim of physical memory that was
	 * refused to the thread.  They are zero until used.
	 */
	unsigned vm_io_commit_depth;
	struct buf_reserve_use *buf_reserve_use;
	unsigned vm_fault_depth;
	struct vm_io_token *vm_io_token_stack[2];
	unsigned vm_io_token_depth;
	unsigned vm_inflight_frames;
	unsigned vm_pin_spare;
	struct vm_phys_shortage vm_last_shortage;

	/*
	 * Nonzero while the thread runs one attempt of a page fault: it may
	 * hold a BUSY mapping and a region then, so a wait for memory inside it
	 * (a file read of the fault, say) reports ENOMEM instead of sleeping.
	 * A nested attempt puts back the value it found.  Only the thread
	 * itself reads and writes it.
	 */
	unsigned vm_fault_active;

	/*
	 * Nonzero while the thread is marked as ending, walking what it holds:
	 * UINT64_MAX before it has waited for memory, after that the tick its
	 * waits end at.  Only the thread itself reads and writes it.
	 */
	uint64_t vm_exit_deadline;

	/*
	 * The ticks the waits for memory of the thread's system call have
	 * slept, all of them together.  A system call starts at 0, and so do
	 * the copy of a signal frame to or from user memory, each try of it
	 * again, and a call made again after a handler ran.  Only the thread
	 * itself reads and writes it.
	 */
	uint64_t vm_shortage_slept;

#if CONFIG_KERN_DESKTOP_BALANCER
	/*
	 * What the desktop thread balancer remembers of the thread between its
	 * looks; only the balancer's thread touches it.
	 */
	struct desktop_balancer_history desktop_balancer;
#endif
};

extern struct thread thread0;
#endif

struct thread *
thread_current(void);

#define curthread	(thread_current())

int
thread_abort_new(
	struct thread *thread);

int
kthread_create(
	void (*entry)(void *),
	void *arg,
	int priority,
	struct thread **result);

void
thread_start(
	struct thread *thread);

void
thread_ref(
	struct thread *thread);

void
thread_release(
	struct thread *thread);

int
thread_wait(
	struct thread *thread,
	int *status);

/*
 * Block the running thread until it is woken.
 *
 * A wake delivered just before this call is retained, so the pair is
 * free of lost-wakeup races and needs no condition lock held across
 * the handoff.
 */
void kern_thread_block(void);

/*
 * Wake one blocked thread.
 *
 * Safe from interrupt context; it never sleeps.
 */
void kern_thread_wakeup(struct thread *thread);

/*
 * Gives up the CPU to another thread of the same priority.
 *
 * The caller stays runnable and does not wait for anything: it is queued
 * behind the others and runs again in its turn.  Used between polls of a
 * condition that has no wait queue of its own.
 *
 * Input: none.
 * Output: none.
 * Precondition: thread context, not in an interrupt handler.
 * Errors: none.
 * Untrusted input: none.
 */
void
kern_thread_yield(void);

/*
 * Sleeps the current thread until a deadline or until it is woken.
 *
 * The sleep ends when the tick count reaches deadline, or earlier when
 * kern_thread_wakeup() wakes the thread; a wakeup ends it before the
 * deadline and the call does not sleep again.  A wakeup that arrived before
 * the call and was kept for kern_thread_block() is not seen and not used
 * up.  A deadline that has passed, zero included, ends the sleep at the
 * next tick.  The caller re-checks its own condition and the time after the
 * call returns.
 *
 * Input: deadline, a tick count on the scale of clock_ticks() (an absolute
 * time, not a duration); zero is a deadline that has passed, never "no
 * deadline".
 * Output: none.
 * Precondition: thread context of a thread that is not an idle thread (an
 * idle thread has nothing to switch to, and the kernel stops on the call);
 * no spinlock is held.
 * Errors: none are reported.
 * Untrusted input: any deadline is valid; the sleep always ends.
 */
void
kern_thread_sleep_until(
	uint64_t deadline);

/*
 * Sleeps like kern_thread_sleep_until() while letting a condition lock go.
 *
 * The caller holds lock, the spinlock that guards the condition it waits
 * for, taken with spin_lock_irqsave().  The thread is made ready to be
 * woken before lock is released, so a wakeup that comes the moment the lock
 * is free is not lost.  lock is held again when the call returns.  The
 * caller's interrupt state is the caller's own: the context switch keeps the
 * processor's flags, so the call restores the interrupt state the thread
 * had before it disabled interrupts to sleep.
 *
 * Input: deadline as for kern_thread_sleep_until(); lock, a spinlock the
 * caller holds, not NULL.
 * Output: none.  lock is held on return.
 * Precondition: as for kern_thread_sleep_until(), and lock is the only
 * spinlock held.
 * Errors: none are reported.
 * Untrusted input: a NULL lock stops the kernel.
 */
void
kern_thread_sleep_until_locked(
	uint64_t deadline,
	struct spinlock *lock);

/*
 * Sleeps with a condition lock let go, for a wait that a signal can end.
 *
 * Like kern_thread_sleep_until_locked(), except that the sleep is recorded
 * as open to a signal and a deadline of zero stays "no deadline".  The
 * caller loops on its own condition and checks for signals after each
 * return, as the system calls that wait for one do.
 *
 * Input: deadline as for sched_sleep_locked() (zero: until woken); lock, a
 * spinlock the caller holds, not NULL; name, the label of the wait shown by
 * the diagnostics, or NULL.
 * Output: none.  lock is held on return.
 * Precondition: as for kern_thread_sleep_until_locked().
 * Errors: none are reported.
 * Untrusted input: a NULL lock stops the kernel.
 */
void
kern_thread_sleep_signal_locked(
	uint64_t deadline,
	struct spinlock *lock,
	const char *name);

/*
 * Waits until a thread has ended.
 *
 * A thread has ended when it has become a zombie or later; the call does not
 * reap it, so the caller goes on to thread_wait() to collect it.  The call
 * waits without a deadline.  In an idle thread, which cannot sleep, it gives
 * up the CPU in a loop until the thread has ended.
 *
 * Input: thread, a thread the caller made or holds a reference to
 * (thread_ref()), so it cannot be freed during the wait; NULL and the
 * calling thread return at once.
 * Output: none.
 * Precondition: thread context with a current thread (do not call it while
 * curthread is NULL); no spinlock held.
 * Errors: none are reported.
 * Untrusted input: none; a thread that never ends is waited for forever.
 */
void
kern_thread_wait_exit(
	struct thread *thread);

/*
 * Waits until a thread has ended or a deadline passes.
 *
 * As kern_thread_wait_exit(), with a deadline.  A thread that has ended is
 * reported even when the deadline has passed.  The thread is not touched
 * when the call times out, so the caller decides what to do with it.
 *
 * Input: thread as for kern_thread_wait_exit(); deadline, a tick count on
 * the scale of clock_ticks() (an absolute time).  Zero is a deadline that
 * has passed: the thread is looked at once.
 * Output: none.
 * Precondition: as for kern_thread_wait_exit().
 * Errors: ETIMEDOUT when the thread has not ended by the deadline.
 * Untrusted input: any deadline is valid; the wait always ends by then.
 *
 * Returns 0 when the thread has ended (or is NULL or the caller itself).
 */
int
kern_thread_wait_exit_until(
	struct thread *thread,
	uint64_t deadline);

/*
 * Starts a thread that nobody waits for.
 *
 * The thread frees itself when it ends: nobody calls thread_wait() for it.
 *
 * Input: thread, a thread made by kthread_create() that has not been
 * started; NULL and a thread that already ran do nothing.
 * Output: none.  The thread is runnable.  It is freed by itself once it
 * ends, so the caller must not use the thread after the call.
 * Precondition: thread context.
 * Errors: none are reported.
 * Untrusted input: none.
 */
void
kern_thread_start_detached(
	struct thread *thread);

/*
 * Tells whether the caller runs as an idle thread.
 *
 * An idle thread, and the code that runs before there are threads at all,
 * must not sleep.  The call decides only that; whether the caller may sleep
 * for other reasons (a held spinlock, an interrupt handler) is the caller's
 * own matter.
 *
 * Input: none.
 * Output: 1 when the caller is an idle thread or no thread exists yet, 0
 * otherwise.
 * Precondition: any context.
 * Errors: none.
 * Untrusted input: none.
 */
int
kern_thread_in_idle(void);

/*
 * Reports a thread's identifier.
 *
 * Input: thread, not NULL.
 * Output: the thread's id.
 * Precondition: the caller holds a reference to thread or made it.
 * Errors: none.
 * Untrusted input: none; thread must not be NULL.
 */
tid_t
kern_thread_tid(
	const struct thread *thread);

/*
 * Reports the identifier of the process a thread belongs to.
 *
 * Input: thread, not NULL.
 * Output: the process id, or 0 for a thread without a process.
 * Precondition: the caller holds a reference to thread or made it.
 * Errors: none.
 * Untrusted input: none; thread must not be NULL.
 */
pid_t
kern_thread_pid(
	const struct thread *thread);

/*
 * Moves a thread that is not running to a CPU and keeps it there.
 *
 * The thread runs only on that CPU from now on, for work that has to happen
 * on one CPU.
 *
 * Input: thread, a thread that is not running; cpu, a CPU number from 0 to
 * kern_cpu_count() - 1.
 * Output: 0 on success.  On failure the thread's CPU and its binding are as
 * they were.
 * Precondition: thread context; the thread is not the caller.
 * Errors: EINVAL for a running, ended or offline target; EBUSY while the
 * thread is moving; EIO when the move failed.
 * Untrusted input: an out-of-range CPU is refused with EINVAL.
 */
int
kern_thread_bind_cpu(
	struct thread *thread,
	kern_cpu_id_t cpu);

#ifndef KERN_HEADER_DRIVER_ONLY
/* The thread core's own calls, which only the kernel uses. */

int
thread_create(
	struct process *process,
	uintptr_t entry,
	uintptr_t user_sp,
	struct thread **result);

int
thread_prepare_secondaries(
	unsigned cpu_count);

void
thread_attach_secondaries(void);

/*
 * Makes the current machine-layer task of a secondary CPU its idle thread.
 * Called once on that CPU as it comes up.
 */
void
thread_init_secondary(
	kern_cpu_id_t cpu);

void
thread_sched_retired(
	struct thread *thread);

void
thread_exit(
	int status) __attribute__((noreturn));

/*
 * Records where the current thread is about to sleep.
 *
 * Returns nonzero when this call made the record, which its caller undoes
 * with thread_wait_end() once awake.  A sleep inside another sleep (the
 * wait queue's sleep calls the scheduler's) keeps the outer record, which
 * names the better place, and returns zero.
 */
static __inline int
thread_wait_begin(
	struct thread *thread,
	uintptr_t pc,
	const char *name,
	unsigned interruptible)
{
	/* The sleep that called this one has already said where it is. */
	if (thread->wait_pc != 0U)
		return 0;

	/* Names the queue and the kind of the sleep before the address. */
	wait_name_copy(thread->wait_name, name);
	thread->wait_interruptible = interruptible;
	thread->wait_pc = pc;

	/* The record is this call's to undo. */
	return 1;
}

/* Forgets the record a thread_wait_begin() made, once the thread is awake. */
static __inline void
thread_wait_end(
	struct thread *thread,
	int recorded)
{
	/* Only the call that made the record clears it. */
	if (recorded != 0)
		thread->wait_pc = 0U;
}
#endif

#endif
