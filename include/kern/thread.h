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

#include <kern/sched.h>
#include <kern/desktop-balancer-policy.h>
#include <kern/types.h>
#include <kern/waitq.h>
#include <kern/wait-summary.h>
#include <kern/atomic.h>
#include <kern/signal.h>
#include <uapi/signal.h>
#include <uapi/types.h>
#include <stdint.h>

struct poll_waiter;
struct process;
struct ucred;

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
	 * Where this thread sleeps, for the diagnostic of BUG-788 and the
	 * sleep state of BUG-789.  Only the thread itself writes them, around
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
	 * was interrupted by a transparent process stop.
	 */
	unsigned syscall_stop_redispatch;

	/*
	 * Absolute deadline retained only across a transparent STOP/CONT
	 * redispatch.  Ordinary signal-handler restarts begin a fresh syscall
	 * attempt and therefore initialize this state again.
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
	 * Nonzero from a user-origin syscall/fault entry until the architecture
	 * is ready to return to user mode.  A depth, rather than a boolean,
	 * keeps the accounting contract valid across nested kernel execution.
	 */
	unsigned accounting_kernel_depth;

	uint32_t fault_vector;
	uintptr_t fault_eip;
	uintptr_t fault_address;

#if CONFIG_KERN_DESKTOP_BALANCER
	/*
	 * What the desktop thread balancer remembers of the thread between its
	 * looks; only the balancer's thread touches it.
	 */
	struct desktop_balancer_history desktop_balancer;
#endif
};

extern struct thread thread0;

struct thread *
thread_current(void);

#define curthread	(thread_current())

int
thread_create(
	struct process *process,
	uintptr_t entry,
	uintptr_t user_sp,
	struct thread **result);

int
thread_abort_new(
	struct thread *thread);

int
kthread_create(
	void (*entry)(void *),
	void *arg,
	int priority,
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
thread_start(
	struct thread *thread);

void
thread_ref(
	struct thread *thread);

void
thread_release(
	struct thread *thread);

void
thread_sched_retired(
	struct thread *thread);

void
thread_exit(
	int status) __attribute__((noreturn));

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
