/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Signal generation, disposition, and delivery.
 *
 * Signals are recorded per process or per thread as pending bits with
 * one information record each, plus a queue for real-time and timer
 * notifications.  Delivery happens on the return to user mode: the
 * selected signal either stops or kills the process, or gets a frame
 * pushed on the user stack for its handler.  Timer notifications report
 * their completion back to the process timers.
 */

#include "kern/freeze.h"
#include "kern/signal.h"
#include "kern/klog.h"
#include "kern/cred.h"
#include "kern/process.h"
#include <uapi/ptrace.h>
#include "kern/process-timer.h"
#include "kern/sched.h"
#include "kern/thread.h"
#include "kern/uaccess.h"
#include <kern/kcrt.h>

#include <uapi/errno.h>
#include <hal/hal.h>
#include <stddef.h>

#define SIGNAL_BIT(n)		((sigset_t)1ULL << ((unsigned)(n) - 1U))
#define SIGNAL_VALID_MASK	((sigset_t)(UINT64_MAX >> 1U))
#define SIGNAL_TIMER_COMPLETION_MAX (SIGNAL_QUEUE_MAX + NSIG)

/*
 * How many words at the stack pointer of a thread killed by a fault are
 * written with its line: the return addresses saved there tell where the
 * fault was reached from.
 */
#define SIGNAL_FAULT_STACK_WORDS	16U

/*
 * The bytes below the interrupted stack pointer that the user ABI lets a
 * function keep data in without moving the pointer: the System V amd64
 * red zone, and the 64-bit PowerPC ELFv2 one.  A signal frame pushed on
 * the interrupted stack goes below them, or it overwrites live locals of
 * the interrupted function (a leaf function built without -mno-red-zone,
 * such as OpenSSL's, found them zeroed after its handler returned).  The
 * other user ABIs have none.
 *
 * Value referenced: 64-bit ELF V2 ABI Specification, Power Architecture,
 * Revision 1.5 (the 288-byte protected zone below the stack pointer).
 */
#if defined(HAL_ARCH_X86_64)
#define SIGNAL_USER_RED_ZONE 128U
#elif defined(HAL_ARCH_PPC64)
#define SIGNAL_USER_RED_ZONE 288U
#else
#define SIGNAL_USER_RED_ZONE 0U
#endif

struct signal_timer_completion {
	unsigned slot;
	uint32_t generation;
};

struct signal_frame {
	struct hal_task_signal_frame_head head;
	siginfo_t info;
	struct uapi_ucontext context;
};

static int signal_valid(int signo);
static void signal_log_fault_context(const struct process *process, const struct thread *thread);
static int signal_stop(int s);
static void signal_fill_user_info(siginfo_t *user_info, int signo, const struct signal_info *info);
static int signal_ignored_default(int s);
static int signal_ignored_disposition_locked(const struct process *process, int signo);
static int signal_init_spared(const struct process *process, int signo, const struct signal_info *info, int sending);
static int signal_interrupting_locked(const struct thread *thread);
static int signal_interrupt_claim_locked(struct thread *thread, struct signal_info *completed);
static void signal_timer_completion_add(struct signal_timer_completion *completions, unsigned *count, const struct signal_info *info);
static void signal_timer_completions_run(struct process *process, const struct signal_timer_completion *completions, unsigned count);
static void signal_timer_complete_one(struct process *process, const struct signal_info *info);
static sigset_t signal_wait_claims_locked(const struct process *);
static void signal_take_process_locked(struct process *process, int signo, struct signal_info *info);
static void signal_discard_locked(struct process *process, sigset_t set, struct signal_timer_completion *completions, unsigned *completion_count);
static int signal_permitted(const struct process *sender, const struct process *target, int signo);
static int signal_cred_matches(const struct ucred *sender_cred, const struct ucred *target_cred);
static int signal_kill_all_selects(const struct process *sender, const struct process *target);
static int signal_handler_left(const struct thread *thread, const struct thread_signal_level *level, uintptr_t user_stack_pointer);
static int signal_on_altstack(const struct thread *thread, uintptr_t stack_pointer);

/*
 * Tests whether a thread has a deliverable signal; the caller holds the
 * process lock.
 *
 * Signals claimed by a sigtimedwait() of another thread and ignored
 * dispositions do not count; SIGKILL and SIGSTOP always do.
 */
int
signal_pending_unblocked_locked(
	const struct thread *thread)
{
	const struct process *process;
	const struct signal_action *action;
	sigset_t pending;
	int signo;

	/* A thread without a process has no signals. */
	if (thread == NULL)
		return 0;
	process = thread->proc;
	if (process == NULL)
		return 0;

	/* Gathers the unblocked pending signals, always including the unmaskable. */
	pending = (thread->signal_pending |
	    (process->signal_pending & ~signal_wait_claims_locked(process))) &
	    ~thread->signal_mask;
	pending |= (thread->signal_pending | process->signal_pending) &
	    (SIGNAL_BIT(SIGKILL) | SIGNAL_BIT(SIGSTOP));

	/* The first pending signal that is not ignored is deliverable. */
	for (signo = 1; signo < NSIG; signo++) {
		if ((pending & SIGNAL_BIT(signo)) == 0)
			continue;
		action = &process->signal_actions[signo];
		if (action->handler == (uintptr_t)SIG_IGN ||
		    (action->handler == (uintptr_t)SIG_DFL &&
		     signal_ignored_default(signo)))
			continue;
		return 1;
	}

	/* Reports nothing deliverable. */
	return 0;
}

/*
 * Tests whether a thread has a deliverable signal.
 *
 * A thread that asks about itself and is told of one is noted as told
 * (signal_interrupted).
 */
int
signal_pending_unblocked(
	const struct thread *thread)
{
	struct process *process;
	unsigned long irq;
	int pending;

	/* A thread without a process has no signals. */
	if (thread == NULL)
		return 0;
	process = thread->proc;
	if (process == NULL)
		return 0;

	/* Checks under the process lock. */
	irq = spin_lock_irqsave(&process->lock);

	pending = signal_pending_unblocked_locked(thread);

	spin_unlock_irqrestore(&process->lock, irq);

	/*
	 * A system call of this thread that ends with EINTR was then told of a
	 * signal, and runs again if no signal is left for this thread.
	 */
	if (pending != 0 && thread == curthread)
		curthread->signal_interrupted = 1;

	/* Reports the check result. */
	return pending;
}

/*
 * Consumes a pending default-action stop signal before a syscall returns, and
 * takes for the thread the signal that interrupts the call.
 *
 * The process stops here.  The result tells the syscall layer whether a signal
 * is this thread's to take, which forces an EINTR return, or whether the
 * syscall may be redispatched transparently.  A caught signal sent to the
 * process moves to the thread, so that no other thread takes it; a default
 * action stays with the process.  A stop signal that is dropped, for an
 * orphaned process group or for a SIGCONT that came after it was taken, is
 * consumed without stopping, and the result is the same as after a stop.
 */
enum signal_stop_return_result
signal_stop_before_return(
	struct thread *thread)
{
	struct process *process;
	struct signal_info ignored_info;
	struct signal_info claimed_info;
	sigset_t pending;
	unsigned long irq;
	unsigned continue_sequence;
	enum signal_job_stop_result job_stop;
	int interrupt_pending;
	int claimed;
	int signo;

	/* Nothing has interrupted the caller yet. */
	interrupt_pending = 0;

	/* Kernel threads and threads without a process never stop here. */
	if (thread == NULL)
		return 0;
	process = thread->proc;
	if (process == NULL || process == &process0)
		return 0;
	kern_memset(&ignored_info, 0, sizeof(ignored_info));
	kern_memset(&claimed_info, 0, sizeof(claimed_info));

	/* Gathers the unblocked pending signals, always including the unmaskable. */
	irq = spin_lock_irqsave(&process->lock);

	pending = (thread->signal_pending |
	    (process->signal_pending & ~signal_wait_claims_locked(process))) &
	    ~thread->signal_mask;
	pending |= (thread->signal_pending | process->signal_pending) &
	    (SIGNAL_BIT(SIGKILL) | SIGNAL_BIT(SIGSTOP));

	/* A pending kill ends the call without consuming any stop. */
	if (signal_kill_pending_locked(thread)) {
		spin_unlock_irqrestore(&process->lock, irq);
		return SIGNAL_STOP_RETURN_INTERRUPT;
	}

	/*
	 * A signal the tracer put in place of an earlier stop is waiting to
	 * reach user mode.  The call ends now, before another stop is
	 * taken, so that the signal is not overwritten.
	 */
	if (thread->signal_trace_signo != 0) {
		spin_unlock_irqrestore(&process->lock, irq);
		return SIGNAL_STOP_RETURN_INTERRUPT;
	}

	/*
	 * Records an independently effective signal before consuming the
	 * stop.  A caught signal already made the syscall return EINTR;
	 * after SIGCONT it must reach user mode before a newly-ready I/O
	 * condition can win a transparent redispatch.  Fatal defaults follow
	 * the same ordering.  The signal is not taken yet: while the process
	 * is stopped, it stays where any thread may take it.
	 */
	if (signal_interrupting_locked(thread) != 0)
		interrupt_pending = 1;

	/* Takes the first default-action stop signal from the thread or process. */
	for (signo = 1; signo < NSIG; signo++) {
		if ((pending & SIGNAL_BIT(signo)) == 0 ||
		    !signal_stop(signo) ||
		    (signo != SIGSTOP &&
		    process->signal_actions[signo].handler != (uintptr_t)SIG_DFL))
			continue;
		if ((thread->signal_pending & SIGNAL_BIT(signo)) != 0) {
			thread->signal_pending &= ~SIGNAL_BIT(signo);
			ignored_info = thread->signal_info[signo];
			kern_memset(&thread->signal_info[signo], 0,
			    sizeof(thread->signal_info[signo]));
		} else {
			signal_take_process_locked(process, signo, &ignored_info);
		}

		break;
	}

	/*
	 * Without a stop signal the call's answer is decided now, under the
	 * same hold of the lock that saw the signals.
	 */
	if (signo == NSIG) {
		claimed = signal_interrupt_claim_locked(thread, &claimed_info);

		spin_unlock_irqrestore(&process->lock, irq);

		signal_timer_complete_one(process, &claimed_info);

		/* A signal that is this thread's ends the call. */
		if (claimed != 0)
			return SIGNAL_STOP_RETURN_INTERRUPT;

		/* The call returns as it is. */
		return SIGNAL_STOP_RETURN_NONE;
	}

	/* Notes the SIGCONTs sent so far: a later one ends the stop. */
	continue_sequence = process->continue_sequence;

	spin_unlock_irqrestore(&process->lock, irq);

	/* Completes a timer notification. */
	signal_timer_complete_one(process, &ignored_info);

	/*
	 * Stops for the signal, offering it to a tracer first when the
	 * process is traced.
	 */
	job_stop = signal_job_stop_current(thread, signo, &ignored_info,
	    continue_sequence);

	/*
	 * A tracer that replaced the signal, or a kill during the stop, ends
	 * the call without claiming another signal from the process.
	 */
	if (job_stop == SIGNAL_JOB_STOP_INTERRUPT)
		return SIGNAL_STOP_RETURN_INTERRUPT;

	/* A kill or a retirement that came during the stop ends the call. */
	if (signal_fatal_pending(thread) != SIGNAL_FATAL_NONE)
		return SIGNAL_STOP_RETURN_INTERRUPT;

	/*
	 * A signal that came only during the stop is left to the redispatched
	 * call, which finds it as it would any other.
	 */
	if (interrupt_pending == 0)
		return SIGNAL_STOP_RETURN_REDISPATCH;

	/*
	 * Looks again for the signal: another thread may have taken it, or a
	 * SIGCONT discarded it, while the process was stopped.
	 */
	irq = spin_lock_irqsave(&process->lock);

	claimed = signal_interrupt_claim_locked(thread, &claimed_info);

	spin_unlock_irqrestore(&process->lock, irq);

	signal_timer_complete_one(process, &claimed_info);

	/* A signal that is this thread's ends the call. */
	if (claimed != 0)
		return SIGNAL_STOP_RETURN_INTERRUPT;

	/* Succeeded: the stop was all that interrupted the call. */
	return SIGNAL_STOP_RETURN_REDISPATCH;
}

/*
 * Stops the process for a default-action stop signal taken inside a system
 * call.
 *
 * An untraced process stops through process_stop_for_signal().  A traced
 * process offers the signal to its tracer, in a stop of its own, and acts
 * on what the tracer chooses to deliver the way the return to user mode does:
 * zero drops it, a default stop signal stops the process with the saved
 * SIGCONT count, a blocked signal stays pending on the thread, and any other
 * signal is left on the thread for the return to user mode.
 */
enum signal_job_stop_result
signal_job_stop_current(
	struct thread *thread,
	int signo,
	const struct signal_info *info,
	unsigned continue_sequence)
{
	struct process *process;
	struct signal_action action;
	struct signal_info empty_info;
	siginfo_t traced_info;
	unsigned long irq;
	enum signal_fatal fatal;
	int delivered;
	int ignored;
	int is_stop;
	int blocked;

	/* Kernel threads and threads without a process never stop here. */
	if (thread == NULL)
		return SIGNAL_JOB_STOP_DONE;
	process = thread->proc;
	if (process == NULL || process == &process0)
		return SIGNAL_JOB_STOP_DONE;

	/* Uses an empty description when the caller provided none. */
	if (info == NULL) {
		kern_memset(&empty_info, 0, sizeof(empty_info));
		info = &empty_info;
	}

	/* A process nobody traces stops without a report. */
	if (!process->traced) {
		process_stop_for_signal(signo, continue_sequence);
		return SIGNAL_JOB_STOP_DONE;
	}

	/* Reports the signal to the tracer, which says what to deliver. */
	signal_fill_user_info(&traced_info, signo, info);
	delivered = process_trace_stop(PTRACE_STOP_SIGNAL, signo, &traced_info);

	/* A tracer that went away before the report leaves an ordinary stop. */
	if (delivered < 0) {
		process_stop_for_signal(signo, continue_sequence);
		return SIGNAL_JOB_STOP_DONE;
	}

	/* The tracer chose to deliver nothing, and the call goes on. */
	if (delivered == 0)
		return SIGNAL_JOB_STOP_DONE;

	/* A kill or a retirement that came during the stop ends the call. */
	fatal = signal_fatal_pending(thread);
	if (fatal != SIGNAL_FATAL_NONE)
		return SIGNAL_JOB_STOP_INTERRUPT;

	/* Reads how the process takes the signal the tracer chose. */
	irq = spin_lock_irqsave(&process->lock);

	action = process->signal_actions[delivered];
	ignored = signal_ignored_disposition_locked(process, delivered);
	blocked = 0;
	if (delivered != SIGKILL && delivered != SIGSTOP &&
	    (thread->signal_mask & SIGNAL_BIT(delivered)) != 0)
		blocked = 1;

	spin_unlock_irqrestore(&process->lock, irq);

	/* An ignored signal is dropped, and the call goes on. */
	if (ignored != 0)
		return SIGNAL_JOB_STOP_DONE;

	/* A default stop signal stops the process again, unless superseded. */
	is_stop = signal_stop(delivered);
	if (is_stop != 0 &&
	    (delivered == SIGSTOP || action.handler == (uintptr_t)SIG_DFL)) {
		process_stop_for_signal(delivered, continue_sequence);
		return SIGNAL_JOB_STOP_DONE;
	}

	/* A blocked signal waits in the thread until it is unblocked. */
	if (blocked != 0) {
		irq = spin_lock_irqsave(&process->lock);

		if ((thread->signal_pending & SIGNAL_BIT(delivered)) == 0) {
			thread->signal_info[delivered] = *info;
			thread->signal_info[delivered].timer_generation = 0;
		}
		thread->signal_pending |= SIGNAL_BIT(delivered);

		spin_unlock_irqrestore(&process->lock, irq);

		/* The call goes on; the signal is taken when it is unblocked. */
		return SIGNAL_JOB_STOP_DONE;
	}

	/* Leaves the signal for the return to user mode, which delivers it. */
	irq = spin_lock_irqsave(&process->lock);

	thread->signal_trace_signo = delivered;
	thread->signal_trace_info = *info;

	spin_unlock_irqrestore(&process->lock, irq);

	/* Ends the call so that the signal reaches user mode. */
	return SIGNAL_JOB_STOP_INTERRUPT;
}

/*
 * Decides how a terminal delivers a job control stop signal to a thread.
 *
 * EIO reports a blocked or ignored signal, EINTR a caught one, and zero
 * the default stop.
 */
int
signal_job_control_decision(
	const struct thread *thread,
	int signo)
{
	struct process *process;
	struct signal_action action;
	unsigned long irq;
	int blocked;

	/* Rejects a thread without a process or a signal that does not stop. */
	if (thread == NULL)
		return EINVAL;
	process = thread->proc;
	if (process == NULL || !signal_stop(signo))
		return EINVAL;

	/* Samples the disposition and the mask under the process lock. */
	irq = spin_lock_irqsave(&process->lock);

	action = process->signal_actions[signo];
	blocked = (thread->signal_mask & SIGNAL_BIT(signo)) != 0;

	spin_unlock_irqrestore(&process->lock, irq);

	/* Reports the decision. */
	if (blocked || action.handler == (uintptr_t)SIG_IGN)
		return EIO;
	if (action.handler == (uintptr_t)SIG_DFL)
		return 0;
	return EINTR;
}

/*
 * Sets or reads the action of a signal.
 *
 * A signal whose new disposition ignores it is discarded from the
 * pending sets, completing any timer notifications it carried.
 */
int
signal_action_set(
	struct process *process,
	int signo,
	const struct signal_action *requested,
	struct signal_action *previous)
{
	struct signal_action replacement;
	struct signal_timer_completion completions[SIGNAL_TIMER_COMPLETION_MAX];
	unsigned long irq;
	unsigned completion_count;

	/* No timer has completed yet. */
	completion_count = 0;

	/* Rejects a bad signal, or a change to SIGKILL or SIGSTOP. */
	if (process == NULL ||
	    !signal_valid(signo) ||
	    (requested != NULL && (signo == SIGKILL || signo == SIGSTOP)))
		return EINVAL;

	/* The unmaskable signals cannot be added to a handler's mask. */
	if (requested != NULL) {
		replacement = *requested;
		replacement.mask &= SIGNAL_VALID_MASK &
		    ~(SIGNAL_BIT(SIGKILL) | SIGNAL_BIT(SIGSTOP));
	}

	/* Reads the old action and installs the new one under the lock. */
	irq = spin_lock_irqsave(&process->lock);

	if (previous != NULL)
		*previous = process->signal_actions[signo];
	if (requested != NULL) {
		process->signal_actions[signo] = replacement;
		if (signal_ignored_disposition_locked(process, signo))
			signal_discard_locked(process, SIGNAL_BIT(signo), completions,
			    &completion_count);
	}

	spin_unlock_irqrestore(&process->lock, irq);

	signal_timer_completions_run(process, completions, completion_count);

	/* Reports the changed action. */
	return 0;
}

/*
 * Initializes the signal subsystem, which needs no state yet.
 */
void
signal_init(
	void)
{
}

/*
 * Reports whether a SIGKILL is pending for the thread or its process; the
 * caller holds the process lock.
 */
int
signal_kill_pending_locked(
	const struct thread *thread)
{
	const struct process *process;

	/* The unmaskable kill, for the thread or for its whole process. */
	process = thread->proc;
	if (((thread->signal_pending | process->signal_pending) &
	    SIGNAL_BIT(SIGKILL)) != 0)
		return 1;

	/* No kill is pending. */
	return 0;
}

/*
 * Reports whether a SIGKILL is pending for the thread or its process.
 */
int
signal_kill_pending(
	const struct thread *thread)
{
	struct process *process;
	unsigned long irq;
	int killed;

	/* No thread has no signals. */
	if (thread == NULL)
		return 0;

	/* A thread without a process has no signals. */
	process = thread->proc;
	if (process == NULL)
		return 0;

	/* Samples both pending sets under the process lock. */
	irq = spin_lock_irqsave(&process->lock);

	killed = signal_kill_pending_locked(thread);

	spin_unlock_irqrestore(&process->lock, irq);

	/* Reports the unmaskable kill. */
	return killed;
}

/*
 * Reports whether the thread is sure to leave without returning to user mode.
 */
enum signal_fatal
signal_fatal_pending(
	const struct thread *thread)
{
	struct process *process;
	unsigned long irq;
	enum signal_fatal fatal;

	/* No thread has nothing to be fatal to. */
	if (thread == NULL)
		return SIGNAL_FATAL_NONE;

	/* A thread without a process has no signals. */
	process = thread->proc;
	if (process == NULL)
		return SIGNAL_FATAL_NONE;

	/* Samples the pending sets and the flags under the process lock. */
	irq = spin_lock_irqsave(&process->lock);

	/*
	 * A kill outranks a retirement: when the process dies, the whole
	 * process goes, and an exec in a sibling gives way.
	 */
	if (signal_kill_pending_locked(thread) ||
	    process->state == PROCESS_EXITING)
		fatal = SIGNAL_FATAL_KILL;
	else if (thread->terminate_requested)
		fatal = SIGNAL_FATAL_RETIRE;
	else
		fatal = SIGNAL_FATAL_NONE;

	spin_unlock_irqrestore(&process->lock, irq);

	/* Reports the decision. */
	return fatal;
}

/*
 * Reports whether an unblocked signal that terminates the process is pending
 * for the thread or its process.
 *
 * Counts SIGKILL (unmaskable) and any unblocked, unclaimed signal whose
 * disposition is SIG_DFL and whose default action terminates.  Signals with
 * handlers, ignored dispositions, stop signals, blocked signals, and
 * process-directed signals claimed by another thread's sigtimedwait() do not
 * count.
 */
int
signal_terminating_pending(
	const struct thread *thread)
{
	struct process *process;
	const struct signal_action *action;
	sigset_t claims;
	sigset_t pending;
	unsigned long irq;
	int signo;
	int ignored;
	int stopped;
	int terminating;

	/* No thread has no signals. */
	if (thread == NULL)
		return 0;

	/* A thread without a process has no signals. */
	process = thread->proc;
	if (process == NULL)
		return 0;

	/* Samples the pending sets, mask, and dispositions under the process lock. */
	irq = spin_lock_irqsave(&process->lock);

	claims = signal_wait_claims_locked(process);
	pending = (thread->signal_pending |
	    (process->signal_pending & ~claims)) & ~thread->signal_mask;
	pending |= (thread->signal_pending | process->signal_pending) &
	    SIGNAL_BIT(SIGKILL);

	/* Finds any pending kill or default-action terminating signal. */
	terminating = 0;
	for (signo = 1; pending != 0 && signo < NSIG; signo++) {
		if ((pending & SIGNAL_BIT(signo)) == 0)
			continue;
		if (signo == SIGKILL) {
			terminating = 1;
			break;
		}

		action = &process->signal_actions[signo];
		if (action->handler != (uintptr_t)SIG_DFL)
			continue;
		ignored = signal_ignored_default(signo);
		if (ignored != 0)
			continue;
		stopped = signal_stop(signo);
		if (stopped != 0)
			continue;
		terminating = 1;
		break;
	}

	spin_unlock_irqrestore(&process->lock, irq);

	/* Reports a pending terminating signal. */
	if (terminating != 0)
		return 1;

	/* Succeeded: no terminating signal is pending. */
	return 0;
}

/*
 * Tests whether a copy to or from user memory that failed is worth making
 * again: a copy that ran short of memory is, until the thread is sure to
 * leave without returning to user mode.  The judgment of that is made once
 * and handed back, so that the caller acts on the one reading: another thread
 * may take a kill of the process before a second one.  A copy to be made again
 * counts its waits for memory anew.
 */
int
signal_copy_again(
	int error,
	enum signal_fatal *fatal)
{
	/* Only a lack of memory passes. */
	*fatal = SIGNAL_FATAL_NONE;
	if (error != ENOMEM)
		return 0;

	/* A thread on its way out does not wait for memory. */
	*fatal = signal_fatal_pending(curthread);
	if (*fatal != SIGNAL_FATAL_NONE)
		return 0;

	/*
	 * The next try waits its whole time again: a copy that goes on until
	 * memory is back is then refused once in that time, not at each wake.
	 */
	curthread->vm_shortage_slept = 0;

	/* Succeeded: the copy is worth making again. */
	return 1;
}

/*
 * Reports whether a SIGKILL is pending for the process as a whole.
 */
int
signal_process_kill_pending_locked(
	const struct process *process)
{
	sigset_t kill;

	/* No process has no signals. */
	if (process == NULL)
		return 0;

	/* Reports the unmaskable kill. */
	kill = SIGNAL_BIT(SIGKILL);
	if ((process->signal_pending & kill) != 0)
		return 1;

	/* Succeeded: no kill is pending. */
	return 0;
}

/*
 * Makes SIGKILL pending on one thread and interrupts it.
 *
 * This is the kill an exiting process puts on each other thread inside the
 * critical section that publishes its exit; it is recorded on the thread
 * alone and without taking the process lock.  A SIGKILL a user sends to a
 * thread is not this: signal_send_thread_info() records that for the whole
 * process.
 */
void
signal_kill_thread_locked(
	struct thread *thread)
{
	/* Keeps the first information record until the kill is taken. */
	if ((thread->signal_pending & SIGNAL_BIT(SIGKILL)) == 0) {
		kern_memset(&thread->signal_info[SIGKILL], 0,
		    sizeof(thread->signal_info[SIGKILL]));
		thread->signal_info[SIGKILL].code = SI_KERNEL;
	}

	/*
	 * SIGKILL cannot be blocked or ignored, so the pending bit alone
	 * sends the thread to exit1_signal() at its next return toward user
	 * mode, and makes an interruptible kernel wait give up.
	 */
	thread->signal_pending |= SIGNAL_BIT(SIGKILL);

	/* Wakes a sleeping thread and makes a running one cross a return to user mode. */
	sched_interrupt(thread);
}

/*
 * Runs the return-to-user policy: termination, stops, and signal delivery.
 */
void
kernel_user_return_handler(
	void)
{
	/*
	 * HAL has finished acknowledging any asynchronous source and keeps
	 * the active user frame attached.  Run sleepable return policy with
	 * IRQs enabled, then close the window before HAL detaches or commits
	 * that frame.
	 */
	if (hal_irq_disable())
		HAL_FATAL("user-return callback entered with IRQs enabled");
	sched_accounting_kernel_enter();
	hal_irq_enable();

	/* A thread woken to run first, on this CPU, runs before we return. */
	sched_preempt_point();

	/* A retired thread exits; a stopped process waits; signals deliver. */
	if (curthread != NULL && curthread->terminate_requested)
		thread_exit(0);
	kern_freeze_user_return();

	/* Settings of a tracer that let go are taken back before user mode. */
	(void)process_trace_withdraw_current();

	/* A stop holds this thread whether or not it has a signal to take. */
	if (process_stop_requested(curthread))
		process_stop_current(0);
	signal_deliver_on_user_return();

	/* A thread retired while it delivered exits rather than return. */
	if (curthread != NULL && curthread->terminate_requested)
		thread_exit(0);

	/* Closes the window again. */
	if (!hal_irq_disable())
		HAL_FATAL("user-return callback returned with IRQs disabled");
	sched_accounting_kernel_leave();
}

/*
 * Sends a kernel-originated signal to a process.
 */
int
signal_send_process(
	struct process *process,
	int signo)
{
	struct signal_info info;
	int error;

	/* Describes the signal as coming from the kernel. */
	kern_memset(&info, 0, sizeof(info));
	info.code = SI_KERNEL;

	/* Reports why the send failed. */
	error = signal_send_process_info(process, signo, &info);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Sends a signal with its information to a process.
 *
 * SIGCONT and the stop signals discard each other.  An ignored signal is
 * dropped at once.  Queued notifications and real-time signals go on the
 * queue, and are refused with EAGAIN, changing nothing, when it is full;
 * anything else keeps one information record.  A thread that can take the
 * signal is interrupted, and SIGCONT and SIGKILL continue a stopped process.
 */
int
signal_send_process_info(
	struct process *process,
	int signo,
	const struct signal_info *info)
{
	struct signal_timer_completion completions[SIGNAL_TIMER_COMPLETION_MAX];
	struct queued_signal *queued;
	struct thread *thread;
	unsigned long irq;
	unsigned completion_count;
	int queued_notification;
	int dropped;

	completion_count = 0;

	/* Rejects the kernel process or a bad signal. */
	if (process == NULL || process == &process0 || !signal_valid(signo))
		return EINVAL;

	/* Queued and real-time notifications each take a queue entry. */
	queued_notification = 0;
	if (info != NULL &&
	    (info->code == SI_QUEUE ||
	     info->code == SI_TIMER ||
	     info->code == SI_MESGQ ||
	     info->code == SI_ASYNCIO ||
	     signo >= SIGRTMIN))
		queued_notification = 1;

	irq = spin_lock_irqsave(&process->lock);

	/* An ignored signal, or one init is spared, will be dropped and takes no entry. */
	dropped = signal_ignored_disposition_locked(process, signo);
	if (!dropped)
		dropped = signal_init_spared(process, signo, info, 1);

	/* Refuses a signal that finds the queue full, before it has any effect. */
	if (!dropped && queued_notification &&
	    process->signal_queue_count == SIGNAL_QUEUE_MAX) {
		spin_unlock_irqrestore(&process->lock, irq);
		return EAGAIN;
	}

	/* Applies the mutual discard of SIGCONT and the stop signals. */
	if (signo == SIGCONT) {
		signal_discard_locked(process, SIGNAL_BIT(SIGSTOP) |
		    SIGNAL_BIT(SIGTSTP) | SIGNAL_BIT(SIGTTIN) |
		    SIGNAL_BIT(SIGTTOU), completions, &completion_count);

		/*
		 * Counts it, so that a thread that took a stop signal before it
		 * begins no stop.
		 */
		process->continue_sequence++;
	} else if (signal_stop(signo)) {
		signal_discard_locked(process, SIGNAL_BIT(SIGCONT), completions,
		    &completion_count);
	}

	/* A dropped signal ends here, but SIGCONT still continues. */
	if (dropped) {
		spin_unlock_irqrestore(&process->lock, irq);
		signal_timer_completions_run(process, completions, completion_count);
		signal_timer_complete_one(process, info);
		if (signo == SIGCONT)
			(void)process_continue(process, 1);
		return 0;
	}

	/* A queued notification takes the entry that was seen to be free. */
	if (queued_notification) {
		queued = &process->signal_queue[process->signal_queue_count++];
		queued->signo = signo;
		queued->info = *info;
		process->signal_queue_sequence++;
		queued->sequence = process->signal_queue_sequence;
	}

	/* Anything else keeps the first information record until taken. */
	if (!queued_notification &&
	    (process->signal_unqueued_pending & SIGNAL_BIT(signo)) == 0) {
		kern_memset(&process->signal_info[signo], 0,
		    sizeof(process->signal_info[signo]));
		if (info != NULL)
			process->signal_info[signo] = *info;
		process->signal_unqueued_pending |= SIGNAL_BIT(signo);
	}

	process->signal_pending |= SIGNAL_BIT(signo);

	/* Interrupts every thread that can take or is waiting for the signal. */
	for (thread = process->threads; thread != NULL;
	     thread = thread->proc_next) {
		if (signal_pending_unblocked_locked(thread) ||
		    (thread->signal_waiting &&
		    (thread->signal_wait_set & SIGNAL_BIT(signo)) != 0))
			sched_interrupt(thread);
	}

	spin_unlock_irqrestore(&process->lock, irq);

	signal_timer_completions_run(process, completions, completion_count);

	/* Continues a stopped process for SIGCONT and SIGKILL. */
	if (signo == SIGCONT || signo == SIGKILL)
		(void)process_continue(process, signo == SIGCONT);

	/* Reports the sent signal. */
	return 0;
}

/*
 * Implements kill(): sends a signal to the processes a selector names.
 *
 * A positive selector names a process, zero the sender's process group,
 * -1 every process but the kernel's, init and the sender itself (as
 * FreeBSD and Linux do), and another negative value a process group.
 * ESRCH reports no matching process and EPERM no permitted one.
 */
int
signal_kill(
	struct process *sender,
	pid_t selector,
	int signo)
{
	struct process *p;
	struct ucred *sender_cred;
	struct signal_info info;
	pid_t cursor;
	int found;
	int permitted;
	int match;

	cursor = -1;
	found = 0;
	permitted = 0;

	/* Rejects a missing sender or a signal out of range. */
	if (sender == NULL || signo < 0 || signo >= NSIG)
		return EINVAL;

	/*
	 * A negative selector names a process group, but INT32_MIN has no
	 * representable positive counterpart in pid_t.
	 */
	if (selector == (pid_t)INT32_MIN)
		return ESRCH;

	/* Describes the signal as sent by the sender's user. */
	kern_memset(&info, 0, sizeof(info));
	info.code = SI_USER;
	info.pid = sender->pid;
	sender_cred = cred_process_ref(sender);
	if (sender_cred != NULL)
		info.uid = sender_cred->ruid;
	else
		info.uid = 0;
	cred_release(sender_cred);

	/* Walks the process table, sending to every permitted match. */
	for (;;) {
		p = process_find_next_ref(cursor);
		if (p == NULL)
			break;
		if (selector > 0)
			match = p->pid == selector;
		else if (selector == 0)
			match = p->pgrp == sender->pgrp;
		else if (selector == -1)
			match = signal_kill_all_selects(sender, p);
		else
			match = p->pgrp == -selector;
		cursor = p->pid;
		if (!match || p == &process0 || p->state == PROCESS_DEAD) {
			process_release(p);
			continue;
		}

		found = 1;
		if (!signal_permitted(sender, p, signo)) {
			process_release(p);
			continue;
		}

		permitted = 1;
		if (signo != 0)
			(void)signal_send_process_info(p, signo, &info);
		process_release(p);
	}

	/* Reports missing or forbidden targets. */
	if (!found)
		return ESRCH;
	if (!permitted)
		return EPERM;
	return 0;
}

/*
 * Tells whether the holder of a credential may send a signal to a process.
 *
 * A signal that has no sender process of its own, such as the one that
 * follows a file's readiness, is sent on the credential saved when the
 * recipient was named.  The superuser may signal any process; anyone else
 * may signal a process whose real or saved user is the credential's real or
 * effective user.  The kernel's own process is never a target.  A missing
 * credential permits nothing.
 */
int
signal_cred_may_send(
	const struct ucred *sender_cred,
	struct process *target)
{
	struct ucred *target_cred;
	int permitted;

	/* The kernel process is never a target, and a sender needs a credential. */
	if (sender_cred == NULL || target == NULL || target == &process0)
		return 0;

	/* Compares the sender with the credential the target holds now. */
	target_cred = cred_process_ref(target);
	permitted = signal_cred_matches(sender_cred, target_cred);
	cred_release(target_cred);

	/* Reports the permission. */
	return permitted;
}

/*
 * Copies the signal state of a parent into a forked child.
 *
 * The actions, mask, and alternate stack are inherited; nothing pending
 * is.  A fork inside a signal handler leaves the child inside the same
 * handlers, so the handler levels are inherited too, and the child's
 * return from a handler is accepted as the parent's would be.
 */
void
signal_fork(
	struct process *child,
	const struct process *parent,
	struct thread *child_thread,
	const struct thread *parent_thread)
{
	/* Ignores a missing operand. */
	if (child == NULL ||
	    parent == NULL ||
	    child_thread == NULL ||
	    parent_thread == NULL)
		return;

	/* The process inherits the actions with nothing pending. */
	kern_memcpy(child->signal_actions, parent->signal_actions,
	    sizeof(child->signal_actions));
	child->signal_pending = 0;
	child->signal_unqueued_pending = 0;
	kern_memset(child->signal_info, 0, sizeof(child->signal_info));

	/* The thread inherits the mask and alternate stack with nothing pending. */
	child_thread->signal_mask = parent_thread->signal_mask;
	child_thread->signal_pending = 0;
	kern_memset(child_thread->signal_info, 0, sizeof(child_thread->signal_info));
	child_thread->signal_trace_signo = 0;
	kern_memset(&child_thread->signal_trace_info, 0,
	    sizeof(child_thread->signal_trace_info));
	child_thread->signal_altstack_base = parent_thread->signal_altstack_base;
	child_thread->signal_altstack_size = parent_thread->signal_altstack_size;
	child_thread->signal_altstack_flags = parent_thread->signal_altstack_flags;
	child_thread->signal_wait_set = 0;
	child_thread->signal_waiting = 0;

	/*
	 * The thread inherits the handler levels it forked inside, matching
	 * the saved contexts the HAL copied into the child's task.  The token
	 * counter goes with them so that a handler the child enters later
	 * never reuses a token one of those levels holds.
	 */
	child_thread->signal_token = parent_thread->signal_token;
	child_thread->signal_token_counter = parent_thread->signal_token_counter;
	child_thread->signal_depth = parent_thread->signal_depth;
	kern_memcpy(child_thread->signal_levels, parent_thread->signal_levels,
	    sizeof(child_thread->signal_levels));
	child_thread->signal_on_altstack_depth =
	    parent_thread->signal_on_altstack_depth;

	/* The child's fork returns normally, with no system call to restart. */
	child_thread->syscall_restart_valid = 0;
	child_thread->syscall_redispatch_valid = 0;
}

/*
 * Resets the signal state of a process across exec.
 *
 * Caught signals revert to their defaults, ignored ones stay ignored,
 * and the current thread loses its handler nesting and alternate stack.
 */
void
signal_exec(
	struct process *process)
{
	struct signal_timer_completion completions[SIGNAL_TIMER_COMPLETION_MAX];
	unsigned long irq;
	unsigned completion_count;
	int i;

	completion_count = 0;

	/* Ignores a missing process. */
	if (process == NULL)
		return;

	irq = spin_lock_irqsave(&process->lock);

	/*
	 * libc's SIGEV_THREAD worker does not survive exec.  Its
	 * implementation signal is outside the public namespace, so discard
	 * queued notifications while preserving every application-visible
	 * pending signal.
	 */
	signal_discard_locked(process,
	    SIGNAL_BIT(__KERN_SIGEV_THREAD_SIGNAL), completions,
	    &completion_count);

	/* Caught signals revert to the default action. */
	for (i = 1; i < NSIG; i++) {
		if (process->signal_actions[i].handler != (uintptr_t)SIG_IGN)
			kern_memset(&process->signal_actions[i], 0,
			    sizeof(process->signal_actions[i]));
	}

	/* The current thread starts the new image with a clean handler state. */
	if (curthread != NULL) {
		curthread->signal_token = 0;
		curthread->signal_token_counter = 0;
		curthread->signal_depth = 0;
		kern_memset(curthread->signal_levels, 0,
		    sizeof(curthread->signal_levels));
		curthread->signal_suspended = 0;
		curthread->signal_trace_signo = 0;
		kern_memset(&curthread->signal_trace_info, 0,
		    sizeof(curthread->signal_trace_info));
		curthread->signal_altstack_base = 0;
		curthread->signal_altstack_size = 0;
		curthread->signal_altstack_flags = SS_DISABLE;
		curthread->signal_on_altstack_depth = 0;
		curthread->signal_wait_set = 0;
		curthread->signal_waiting = 0;
		curthread->syscall_restart_valid = 0;
		curthread->syscall_redispatch_valid = 0;
	}

	spin_unlock_irqrestore(&process->lock, irq);

	signal_timer_completions_run(process, completions, completion_count);
}

/*
 * Forgets the handler levels of a thread that the program has left by
 * longjmp() instead of returning.
 *
 * POSIX lets a program leave a handler with siglongjmp(), and nothing
 * then retires the level the handler was entered with.  A level is left
 * once the user stack pointer has climbed back over the stack the
 * handler ran on; such levels are dropped from the innermost outward,
 * in the thread and in the HAL alike, so that they neither fill the
 * nesting nor keep the alternate stack marked in use.  The thread must
 * be the current one, inside a system call or trap from user mode.
 */
void
signal_forget_left_handlers(
	struct thread *thread,
	uintptr_t user_stack_pointer)
{
	struct thread_signal_level *level;
	unsigned top;
	int left;
	int error;

	/* Only the current thread's HAL contexts can be dropped. */
	if (thread == NULL || thread != curthread)
		return;

	/* Without a user stack pointer nothing can be judged left. */
	if (user_stack_pointer == 0)
		return;

	/* Drops left levels until the innermost one is still running. */
	while (thread->signal_depth > 0) {
		top = thread->signal_depth - 1U;
		level = &thread->signal_levels[top];

		/* Stops at a handler that is still running. */
		left = signal_handler_left(thread, level, user_stack_pointer);
		if (!left)
			break;

		/*
		 * Drops the context the HAL saved for the level without
		 * touching the frame.  The HAL and the thread push and pop
		 * their levels together, so a refusal means they disagree.
		 */
		error = hal_task_signal_discard(level->token);
		if (error != 0)
			exit1_signal(SIGSEGV);

		/* A level that moved onto the alternate stack gives it up. */
		if (level->used_altstack && thread->signal_on_altstack_depth != 0)
			thread->signal_on_altstack_depth--;

		/* Retires the level and exposes the token of the one below. */
		kern_memset(level, 0, sizeof(*level));
		thread->signal_depth = top;
		if (top == 0) {
			thread->signal_token = 0;
		} else {
			thread->signal_token = thread->signal_levels[top - 1U].token;
		}
	}
}

/*
 * Fills the description of a signal that a handler and a debugger both
 * read.  The two see the same account of what happened.
 */
static void
signal_fill_user_info(
	siginfo_t *user_info,
	int signo,
	const struct signal_info *info)
{
	kern_memset(user_info, 0, sizeof(*user_info));
	user_info->si_signo = signo;
	user_info->si_errno = info->error;
	user_info->si_code = info->code;
	user_info->si_pid = info->pid;
	user_info->si_uid = info->uid;
	user_info->si_status = info->status;
	user_info->si_addr = (void *)info->address;
	kern_memcpy(&user_info->si_value, &info->value, sizeof(info->value));
}

/*
 * Delivers one pending signal to the current thread on its way to user mode.
 *
 * The lowest deliverable signal is taken.  An ignored one is dropped, a
 * default stop stops the process unless its group is orphaned or a SIGCONT
 * came after it was taken, a default fatal one exits it, and a handled one
 * gets a signal frame pushed and the thread redirected to its handler with
 * the handler's mask installed.
 */
void
signal_deliver_on_user_return(
	void)
{
	struct thread *thread;
	struct process *process;
	struct signal_action action;
	struct signal_info selected_info;
	struct thread_signal_level *level;
	uintptr_t interrupted_pc;
	uintptr_t interrupted_sp;
	intptr_t interrupted_return;
	struct signal_frame frame;
	siginfo_t user_info;
	struct uapi_ucontext user_context;
	sigset_t pending;
	uintptr_t sp;
	uintptr_t restorer;
	uintptr_t info_pointer;
	uintptr_t context_pointer;
	uintptr_t restart_args[HAL_SYSCALL_ARGS];
	uint32_t restart_number;
	unsigned restart_valid;
	uint32_t token;
	unsigned long irq;
	unsigned continue_sequence;
	int signo;
	unsigned used_altstack;
	int context_error;
	int offer_stop;
	int spared;
	int copy_error;
	int copy_again;
	enum signal_fatal fatal;
	int replaced;

	/* Kernel threads and threads without a process deliver nothing. */
	thread = curthread;
	if (thread == NULL)
		return;
	process = thread->proc;
	if (process == NULL || process == &process0)
		return;

	/*
	 * A restart candidate belongs exclusively to this return-to-user
	 * boundary.  Consume it before inspecting dispositions: a signal may
	 * be changed to SIG_IGN after it interrupted the wait, and retaining
	 * the candidate would let an unrelated, later SA_RESTART handler
	 * redispatch a syscall whose EINTR was already observed by user
	 * space.
	 */
	restart_number = thread->syscall_restart_number;
	kern_memcpy(restart_args, thread->syscall_restart_args,
	    sizeof(restart_args));
	restart_valid = thread->syscall_restart_valid;
	thread->syscall_restart_valid = 0;
retry:
	/* Nothing the tracer chose is being delivered yet. */
	replaced = 0;

	/* Gathers the unblocked pending signals, always including the unmaskable. */
	irq = spin_lock_irqsave(&process->lock);

	/*
	 * A thread that exec retires takes no signal but a kill: the other
	 * signals stay pending for the image that exec builds.
	 */
	if (thread->terminate_requested &&
	    !signal_kill_pending_locked(thread)) {
		spin_unlock_irqrestore(&process->lock, irq);
		return;
	}

	pending = (thread->signal_pending |
	    (process->signal_pending & ~signal_wait_claims_locked(process))) &
	    ~thread->signal_mask;
	pending |= (thread->signal_pending | process->signal_pending) &
	    (SIGNAL_BIT(SIGKILL) | SIGNAL_BIT(SIGSTOP));

	/*
	 * With nothing pending and no signal left by a tracer, a sigsuspend()
	 * restores its mask and returns.
	 */
	if (pending == 0 && thread->signal_trace_signo == 0) {
		if (thread->signal_suspended) {
			thread->signal_mask = thread->signal_suspend_mask;
			thread->signal_suspended = 0;
		}

		spin_unlock_irqrestore(&process->lock, irq);
		return;
	}

	/*
	 * Takes SIGKILL before anything else: a killed thread, or one whose
	 * process is exiting, must not run another handler on its way out.
	 * Next takes a signal the tracer put in place of a stop inside a
	 * system call.  Otherwise takes the lowest pending signal from the
	 * thread or the process.
	 */
	if ((pending & SIGNAL_BIT(SIGKILL)) != 0) {
		signo = SIGKILL;
	} else if (thread->signal_trace_signo != 0) {
		signo = thread->signal_trace_signo;
		replaced = 1;
	} else {
		signo = 1;
		while (signo < NSIG && (pending & SIGNAL_BIT(signo)) == 0)
			signo++;
	}

	action = process->signal_actions[signo];
	if (replaced != 0) {
		selected_info = thread->signal_trace_info;
		thread->signal_trace_signo = 0;
		kern_memset(&thread->signal_trace_info, 0,
		    sizeof(thread->signal_trace_info));
	} else if ((thread->signal_pending & SIGNAL_BIT(signo)) != 0) {
		thread->signal_pending &= ~SIGNAL_BIT(signo);
		selected_info = thread->signal_info[signo];
		kern_memset(&thread->signal_info[signo], 0,
		    sizeof(thread->signal_info[signo]));
	} else {
		signal_take_process_locked(process, signo, &selected_info);
	}

	/*
	 * Notes the SIGCONTs sent so far: a later one ends a stop this signal
	 * would begin, also one that comes during a stop for a tracer.
	 */
	continue_sequence = process->continue_sequence;

	spin_unlock_irqrestore(&process->lock, irq);

	/*
	 * A signal the tracer put in place of a stop already completed any
	 * timer notification when that stop was taken.
	 */
	if (replaced == 0)
		signal_timer_complete_one(process, &selected_info);

	/*
	 * A traced process stops here, before its own disposition is
	 * consulted: what a debugger wants to see is every signal the
	 * process was about to take, including the ones it ignores.  The
	 * tracer decides what is delivered, and may decide nothing is.
	 * SIGKILL is not offered, because nothing may refuse it.  A SIGTRAP is
	 * offered also with no tracer: one that let go just now may have made
	 * it, which the trace stop finds out under the lock.  A signal the
	 * tracer chose in place of a stop was offered already.
	 */
	offer_stop = 0;
	if (replaced == 0) {
		if (signo == SIGTRAP)
			offer_stop = 1;
		else if (signo != SIGKILL && process->traced)
			offer_stop = 1;
	}

	/* Stops for the tracer and takes what it says to deliver. */
	if (offer_stop != 0) {
		siginfo_t traced_info;
		int traced_signo;
		int stop_kind;

		/*
		 * A trap the process took is told apart by what caused it,
		 * because a debugger treats its own breakpoint, a step it
		 * asked for, and a debug point it set as three different
		 * events; every other signal is reported as itself.
		 */
		signal_fill_user_info(&traced_info, signo, &selected_info);
		stop_kind = PTRACE_STOP_SIGNAL;
		if (signo == SIGTRAP) {
			if (selected_info.code == TRAP_BRKPT)
				stop_kind = PTRACE_STOP_BREAKPOINT;
			else if (selected_info.code == TRAP_TRACE)
				stop_kind = PTRACE_STOP_STEP;
			else if (selected_info.code == TRAP_HWBKPT)
				stop_kind = PTRACE_STOP_WATCHPOINT;
		}
		traced_signo = process_trace_stop(stop_kind, signo,
		    &traced_info);
		if (traced_signo >= 0) {
			if (traced_signo == 0)
				goto retry;
			signo = traced_signo;
			irq = spin_lock_irqsave(&process->lock);
			action = process->signal_actions[signo];
			spin_unlock_irqrestore(&process->lock, irq);
		}
	}

	/* An ignored signal is dropped and the next one considered. */
	if (action.handler == (uintptr_t)SIG_IGN &&
	    signo != SIGKILL &&
	    signo != SIGSTOP)
		goto retry;

	/* A default action ignores, stops, or terminates. */
	if (action.handler == (uintptr_t)SIG_DFL) {
		if (signal_ignored_default(signo))
			goto retry;
		if (signal_stop(signo)) {
			/*
			 * Begins the stop for the signal, unless it is to be
			 * dropped, and joins the stop under way.
			 */
			process_stop_for_signal(signo, continue_sequence);

			/* SIGCONT may have made SIGHUP or another signal deliverable. */
			goto retry;
		}

		/* Init outlives a signal it had blocked when it was sent. */
		spared = signal_init_spared(process, signo, &selected_info, 0);
		if (spared && signo != SIGKILL)
			goto retry;

		/*
		 * A fault-derived signal means the program went wrong, so it
		 * is worth a line; the trap handler left the faulting
		 * instruction and address on the thread. A service stopped
		 * with SIGTERM takes the default action too, and says nothing.
		 */
		if (signo == SIGSEGV || signo == SIGBUS || signo == SIGILL ||
		    signo == SIGFPE || signo == SIGTRAP || signo == SIGABRT) {
			kern_logf("kern: pid %ld killed by signal %d "
				  "(vector %u) at %p, address %p\n",
				  (long)process->pid, signo,
				  (unsigned)thread->fault_vector,
				  (void *)thread->fault_eip,
				  (void *)thread->fault_address);
			signal_log_fault_context(process, thread);
		}

		exit1_signal(signo);
	}

	/* Reads the interrupted user context; an unreadable frame is fatal. */
	context_error = hal_task_get_user_context(&interrupted_pc,
						  &interrupted_sp,
						  &interrupted_return);
	if (context_error != 0)
		exit1_signal(SIGSEGV);

	/* Forgets the levels of handlers the program has left by longjmp(). */
	signal_forget_left_handlers(thread, interrupted_sp);

	/* Too deep a handler nesting is fatal. */
	if (thread->signal_depth >= SIGNAL_NEST_MAX)
		exit1_signal(SIGSEGV);

	/*
	 * Starts below the red zone of the interrupted stack, or switches to
	 * the alternate stack when the handler asked for it.
	 */
	sp = interrupted_sp - SIGNAL_USER_RED_ZONE;
	if ((action.flags & SA_ONSTACK) != 0 &&
	    (thread->signal_altstack_flags & SS_DISABLE) == 0 &&
	    thread->signal_on_altstack_depth == 0) {
		sp = thread->signal_altstack_base + thread->signal_altstack_size;
		thread->signal_on_altstack_depth++;
		level = &thread->signal_levels[thread->signal_depth];
		level->used_altstack = 1;
	}

	/* Records the handler level with a fresh non-zero token. */
	restorer = action.restorer;
	thread->signal_token_counter++;
	token = thread->signal_token_counter;
	if (token == 0) {
		thread->signal_token_counter++;
		token = thread->signal_token_counter;
	}

	level = &thread->signal_levels[thread->signal_depth];
	used_altstack = level->used_altstack;
	kern_memset(level, 0, sizeof(*level));
	level->used_altstack = used_altstack;
	level->token = token;
	if (thread->signal_suspended)
		level->saved_mask = thread->signal_suspend_mask;
	else
		level->saved_mask = thread->signal_mask;
	level->restart_number = restart_number;
	kern_memcpy(level->restart_args, restart_args,
	    sizeof(level->restart_args));
	level->restart_on_return = restart_valid &&
	    (action.flags & SA_RESTART) != 0;

	/* Builds the user-visible signal information and context. */
	signal_fill_user_info(&user_info, signo, &selected_info);
	kern_memset(&user_context, 0, sizeof(user_context));
	user_context.uc_sigmask = level->saved_mask;
	user_context.uc_mcontext.mc_pc = (uint64_t)interrupted_pc;
	user_context.uc_mcontext.mc_sp = (uint64_t)interrupted_sp;
	user_context.uc_mcontext.mc_retval = (int64_t)interrupted_return;

	/*
	 * Reports the alternate stack the handler may be running on: none when
	 * it is disabled, and on it when the interrupted code already was.
	 */
	user_context.uc_stack.ss_sp = (uapi_ptr_t)thread->signal_altstack_base;
	user_context.uc_stack.ss_size = (uapi_ptr_t)thread->signal_altstack_size;
	if ((thread->signal_altstack_flags & SS_DISABLE) != 0)
		user_context.uc_stack.ss_flags = SS_DISABLE;
	else if (signal_on_altstack(thread, interrupted_sp))
		user_context.uc_stack.ss_flags = SS_ONSTACK;
	else
		user_context.uc_stack.ss_flags = 0;

	/* Keeps the context to compare with the one the handler returns. */
	level->saved_ucontext = user_context;
	thread->signal_depth++;
	thread->signal_token = token;

	/*
	 * Pushes the signal frame on the chosen stack.
	 *
	 * Where the frame carries the address the handler returns to, the
	 * handler is entered exactly as a call would have entered it: that
	 * address lies one pointer below an aligned boundary, because a
	 * call pushes it from an aligned stack.  A handler whose compiler
	 * believes the calling convention puts its own aligned data where
	 * the boundary says, and a processor that is asked to move sixteen
	 * bytes at once faults when it is one word out.
	 */
	kern_memset(&frame, 0, sizeof(frame));
	sp = (sp - sizeof(frame)) &
	    ~((uintptr_t)HAL_TASK_SIGNAL_FRAME_ALIGNMENT - 1U);
#if HAL_TASK_SIGNAL_FRAME_HAS_RESTORER
	sp -= sizeof(uintptr_t);
#endif
	info_pointer = sp + offsetof(struct signal_frame, info);
	context_pointer = sp + offsetof(struct signal_frame, context);
#if HAL_TASK_SIGNAL_FRAME_HAS_RESTORER
	frame.head.restorer = restorer;
#endif
#if HAL_TASK_SIGNAL_FRAME_HAS_SIGNO
	frame.head.signo = (uint32_t)signo;
#endif
#if HAL_TASK_SIGNAL_FRAME_HAS_INFO_POINTER
	frame.head.info_pointer = info_pointer;
#endif
	frame.head.token = token;
	frame.head.context_pointer = context_pointer;
	frame.info = user_info;
	frame.context = user_context;

	/*
	 * Writes the frame.  A shortage of memory is not the program's
	 * mistake: the copy has waited for memory already, and is made again
	 * until it succeeds or the thread is on its way out.
	 */
	thread->vm_shortage_slept = 0;
	do {
		copy_error = copyout(&frame, sp, sizeof(frame));
		copy_again = signal_copy_again(copy_error, &fatal);
	} while (copy_again != 0);

	/* A thread that ran short on its way out leaves as that way says. */
	if (fatal == SIGNAL_FATAL_KILL)
		exit1_signal(SIGKILL);
	if (fatal == SIGNAL_FATAL_RETIRE)
		return;

	/* A frame that cannot be written is fatal. */
	if (copy_error != 0)
		exit1_signal(SIGSEGV);
	level->user_ucontext = context_pointer;

	/* Installs the handler's mask, and resets a one-shot handler. */
	irq = spin_lock_irqsave(&process->lock);

	if (thread->signal_suspended) {
		thread->signal_mask = thread->signal_suspend_mask;
		thread->signal_suspended = 0;
	}

	thread->signal_mask |= action.mask;
	if ((action.flags & SA_NODEFER) == 0)
		thread->signal_mask |= SIGNAL_BIT(signo);
	if ((action.flags & SA_RESETHAND) != 0) {
		if (process->signal_actions[signo].handler == action.handler) {
			process->signal_actions[signo].handler =
			    (uintptr_t)SIG_DFL;
			process->signal_actions[signo].mask = 0;
			process->signal_actions[signo].flags = 0;
			process->signal_actions[signo].restorer = 0;
		}
	}

	spin_unlock_irqrestore(&process->lock, irq);

	/* Redirects the thread into the handler. */
	if (hal_task_signal_enter(action.handler, sp, signo, info_pointer,
	    context_pointer, restorer, token) != 0)
		exit1_signal(SIGSEGV);
}

/*
 * Sends a kernel-originated signal to a thread.
 */
int
signal_send_thread(
	struct thread *thread,
	int signo)
{
	struct signal_info info;
	int error;

	/* Describes the signal as coming from the kernel. */
	kern_memset(&info, 0, sizeof(info));
	info.code = SI_KERNEL;

	/* Reports why the send failed. */
	error = signal_send_thread_info(thread, signo, &info);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Sends a signal with its information to one thread.
 *
 * The discard and ignore rules are those of a process-directed signal;
 * the signal itself is recorded on the thread alone, except SIGKILL, which
 * ends the whole process and is recorded for it.
 */
int
signal_send_thread_info(
	struct thread *thread,
	int signo,
	const struct signal_info *info)
{
	struct signal_timer_completion completions[SIGNAL_TIMER_COMPLETION_MAX];
	struct process *process;
	unsigned long irq;
	unsigned completion_count;
	int dropped;

	/* No timer has completed yet. */
	completion_count = 0;

	/* Rejects a thread without a process or a bad signal. */
	if (thread == NULL)
		return EINVAL;
	process = thread->proc;
	if (process == NULL || !signal_valid(signo))
		return EINVAL;

	/*
	 * SIGKILL ends the whole process whichever thread it names, so it is
	 * recorded for the process: every thread sees it, and a target that
	 * is already leaving cannot strand it.
	 */
	if (signo == SIGKILL)
		return signal_send_process_info(process, SIGKILL, info);

	/* Applies the mutual discard of SIGCONT and the stop signals. */
	irq = spin_lock_irqsave(&process->lock);

	if (signo == SIGCONT) {
		signal_discard_locked(process, SIGNAL_BIT(SIGSTOP) |
		    SIGNAL_BIT(SIGTSTP) | SIGNAL_BIT(SIGTTIN) |
		    SIGNAL_BIT(SIGTTOU), completions, &completion_count);

		/* Counts it, as a process-directed SIGCONT is counted. */
		process->continue_sequence++;
	} else if (signal_stop(signo)) {
		signal_discard_locked(process, SIGNAL_BIT(SIGCONT), completions,
		    &completion_count);
	}

	/* An ignored signal, or one init is spared, is dropped, but SIGCONT still continues. */
	dropped = signal_ignored_disposition_locked(process, signo);
	if (!dropped)
		dropped = signal_init_spared(process, signo, info, 1);
	if (dropped) {
		spin_unlock_irqrestore(&process->lock, irq);
		signal_timer_completions_run(process, completions, completion_count);
		signal_timer_complete_one(process, info);
		if (signo == SIGCONT)
			(void)process_continue(process, 1);
		return 0;
	}

	/* Keeps the first information record until the signal is taken. */
	if ((thread->signal_pending & SIGNAL_BIT(signo)) == 0) {
		kern_memset(&thread->signal_info[signo], 0,
		    sizeof(thread->signal_info[signo]));
		if (info != NULL)
			thread->signal_info[signo] = *info;
	}

	thread->signal_pending |= SIGNAL_BIT(signo);

	/* Interrupts the thread when it can take or is waiting for the signal. */
	if (signal_pending_unblocked_locked(thread) ||
	    (thread->signal_waiting &&
	    (thread->signal_wait_set & SIGNAL_BIT(signo)) != 0))
		sched_interrupt(thread);

	spin_unlock_irqrestore(&process->lock, irq);

	signal_timer_completions_run(process, completions, completion_count);

	/* Continues a stopped process for SIGCONT. */
	if (signo == SIGCONT)
		(void)process_continue(process, 1);

	/* Reports the sent signal. */
	return 0;
}

/*
 * Sends the signal of a fault the thread took to that thread.
 *
 * The thread returns to the instruction that faulted, so a fault signal
 * the thread cannot take now would fault again at once, for ever.  A
 * blocked or ignored SIGSEGV, SIGBUS, SIGILL or SIGFPE is therefore
 * unblocked and reset to the default action, as Linux does; a blocked
 * signal loses its handler too, because a handler that the program kept
 * blocked is not one it expects to run here.  Other fault signals, such as
 * SIGTRAP, are sent as they are: the trap returns past the instruction.
 */
int
signal_send_fault_info(
	struct thread *thread,
	int signo,
	const struct signal_info *info)
{
	struct signal_action *action;
	struct process *process;
	unsigned long irq;
	sigset_t bit;
	int valid;
	int forced;
	int reset;
	int error;

	/* Rejects a thread without a process. */
	if (thread == NULL)
		return EINVAL;
	process = thread->proc;
	if (process == NULL || process == &process0)
		return EINVAL;

	/* Rejects a bad signal. */
	valid = signal_valid(signo);
	if (!valid)
		return EINVAL;

	/* Only the signals of a fault that retakes its instruction are forced. */
	forced = 0;
	if (signo == SIGSEGV)
		forced = 1;
	else if (signo == SIGBUS)
		forced = 1;
	else if (signo == SIGILL)
		forced = 1;
	else if (signo == SIGFPE)
		forced = 1;

	/* Sends any other fault signal as an ordinary thread signal. */
	if (!forced) {
		error = signal_send_thread_info(thread, signo, info);
		if (error != 0)
			return error;

		/* Succeeded: the signal is pending on the thread. */
		return 0;
	}

	/*
	 * Records the fault on the thread, making sure it is taken.
	 *
	 * The disposition, the mask and the pending bit change under one
	 * hold of the process lock, so another thread cannot ignore or block
	 * the signal again between the reset and the record.
	 */
	bit = SIGNAL_BIT(signo);
	irq = spin_lock_irqsave(&process->lock);

	/* A signal that is ignored or blocked cannot be taken as it stands. */
	action = &process->signal_actions[signo];
	reset = 0;
	if (action->handler == (uintptr_t)SIG_IGN)
		reset = 1;
	else if ((thread->signal_mask & bit) != 0)
		reset = 1;

	/* Unblocks the signal and restores the default, which terminates. */
	if (reset) {
		action->handler = (uintptr_t)SIG_DFL;
		action->mask = 0;
		action->flags = 0;
		action->restorer = 0;
		thread->signal_mask &= ~bit;
	}

	/*
	 * The fault's own information replaces an older record of the same
	 * signal: what the handler or the exit reports is this fault.
	 */
	kern_memset(&thread->signal_info[signo], 0,
	    sizeof(thread->signal_info[signo]));
	if (info != NULL)
		thread->signal_info[signo] = *info;
	thread->signal_pending |= bit;

	spin_unlock_irqrestore(&process->lock, irq);

	/* Succeeded: the thread takes the fault's signal on its way back. */
	return 0;
}

/*
 * Implements sigtimedwait(): takes one signal of a set, waiting for it.
 *
 * The wait ends with EINTR for a termination request or another
 * deliverable signal, and with EAGAIN when the deadline passes.  A stop
 * request stops the thread and resumes the wait.
 */
int
signal_timedwait(
	struct thread *thread,
	sigset_t set,
	uint64_t deadline,
	int timed,
	struct signal_info *info,
	int *signo_out)
{
	struct process *process;
	sigset_t pending;
	unsigned long irq;
	int signo;

	/* Rejects a thread without a process, a missing result, or an empty set. */
	if (thread == NULL)
		return EINVAL;
	process = thread->proc;
	if (process == NULL || info == NULL || signo_out == NULL || set == 0)
		return EINVAL;

	/* The unmaskable signals cannot be waited for. */
	set &= SIGNAL_VALID_MASK &
	    ~(SIGNAL_BIT(SIGKILL) | SIGNAL_BIT(SIGSTOP));
	if (set == 0)
		return EINVAL;

	/* Waits, claiming the set so that nobody else takes its signals. */
	irq = spin_lock_irqsave(&process->lock);

	for (;;) {
		pending = (thread->signal_pending |
		    process->signal_pending) & set;

		/* A termination request ends the wait. */
		if (thread->terminate_requested) {
			thread->signal_waiting = 0;
			thread->signal_wait_set = 0;
			spin_unlock_irqrestore(&process->lock, irq);
			return EINTR;
		}

		/* A stop request stops the thread, then the wait resumes. */
		if (process->stop_requested) {
			thread->signal_waiting = 0;
			thread->signal_wait_set = 0;
			spin_unlock_irqrestore(&process->lock, irq);
			process_stop_current(0);
			irq = spin_lock_irqsave(&process->lock);
			continue;
		}

		/* Takes the lowest pending signal of the set. */
		if (pending != 0) {
			signo = 1;
			while (signo < NSIG && (pending & SIGNAL_BIT(signo)) == 0)
				signo++;
			if ((thread->signal_pending & SIGNAL_BIT(signo)) != 0) {
				thread->signal_pending &= ~SIGNAL_BIT(signo);
				*info = thread->signal_info[signo];
				kern_memset(&thread->signal_info[signo], 0,
				    sizeof(thread->signal_info[signo]));
			} else {
				signal_take_process_locked(process, signo, info);
			}

			thread->signal_waiting = 0;
			thread->signal_wait_set = 0;
			spin_unlock_irqrestore(&process->lock, irq);
			signal_timer_complete_one(process, info);
			*signo_out = signo;
			return 0;
		}

		/* The deadline or another deliverable signal ends the wait. */
		if (timed && sched_ticks() >= deadline) {
			thread->signal_waiting = 0;
			thread->signal_wait_set = 0;
			spin_unlock_irqrestore(&process->lock, irq);
			return EAGAIN;
		}

		if (signal_pending_unblocked_locked(thread)) {
			thread->signal_waiting = 0;
			thread->signal_wait_set = 0;

			/* The call runs again if this signal goes elsewhere. */
			thread->signal_interrupted = 1;

			spin_unlock_irqrestore(&process->lock, irq);
			return EINTR;
		}

		/* Sleeps with the claim published. */
		thread->signal_wait_set = set;
		thread->signal_waiting = 1;
		kern_thread_sleep_signal_locked(deadline, &process->lock,
		    "sigwait");
	}
}

/* Tests whether a signal number is in range. */
static int
signal_valid(
	int signo)
{
	/* Signals are numbered from one below NSIG. */
	if (signo <= 0)
		return 0;
	if (signo >= NSIG)
		return 0;
	return 1;
}

/* Tests whether a signal is a job control stop signal. */
static int
signal_stop(
	int s)
{
	/* The four stop signals. */
	if (s == SIGSTOP)
		return 1;
	if (s == SIGTSTP)
		return 1;
	if (s == SIGTTIN)
		return 1;
	if (s == SIGTTOU)
		return 1;
	return 0;
}

/* Tests whether a signal's default action is to ignore it. */
static int
signal_ignored_default(
	int s)
{
	/* The four signals ignored by default. */
	if (s == SIGCHLD)
		return 1;
	if (s == SIGCONT)
		return 1;
	if (s == SIGURG)
		return 1;
	if (s == SIGWINCH)
		return 1;
	return 0;
}

/* Tests whether a process's disposition ignores a signal; the caller holds the lock. */
static int
signal_ignored_disposition_locked(
	const struct process *process,
	int signo)
{
	const struct signal_action *action;

	action = &process->signal_actions[signo];

	/* SIGKILL and SIGSTOP can never be ignored. */
	if (signo == SIGKILL || signo == SIGSTOP)
		return 0;

	/* An explicit ignore, or a default that ignores, ignores. */
	if (action->handler == (uintptr_t)SIG_IGN)
		return 1;
	if (action->handler == (uintptr_t)SIG_DFL && signal_ignored_default(signo))
		return 1;
	return 0;
}

/*
 * Tests whether init (PID 1) is spared the default action of a signal, for
 * nothing else adopts the orphans or shuts the system down.  A sender holds the
 * lock, and a signal that init handles or that a thread blocks is kept: init may
 * take it with sigwait().  A thread that takes the default action asks again.
 */
static int
signal_init_spared(
	const struct process *process,
	int signo,
	const struct signal_info *info,
	int sending)
{
	const struct thread *thread;

	/* Any other process, or an init that handles the signal, takes it. */
	if (process->pid != 1 || info == NULL)
		return 0;
	if (sending && process->signal_actions[signo].handler != (uintptr_t)SIG_DFL)
		return 0;

	/* The kernel's own kill and stop, for a limit or a tracer, are meant. */
	if (signo == SIGKILL || signo == SIGSTOP) {
		if (info->code == SI_KERNEL)
			return 0;
		return 1;
	}

	/* A fault, which has a code of its own, would only be taken again. */
	if (info->code > 0 && info->code != SI_KERNEL)
		return 0;

	/* Keeps a signal that is sent while a thread blocks it. */
	for (thread = process->threads; sending && thread != NULL;
	     thread = thread->proc_next) {
		if ((thread->signal_mask & SIGNAL_BIT(signo)) != 0)
			return 0;
	}

	/* Nothing but the default action could come of the signal. */
	return 1;
}

/*
 * Reports the number of the lowest signal that ends a system call of the
 * thread with EINTR, or zero when there is none; the caller holds the process
 * lock.
 *
 * Signals claimed by a sigtimedwait() of another thread, masked and ignored
 * ones, and the default stops do not count; SIGKILL always does.
 */
static int
signal_interrupting_locked(
	const struct thread *thread)
{
	const struct process *process;
	const struct signal_action *action;
	sigset_t pending;
	int signo;

	/* Gathers the unblocked pending signals, always including the kill. */
	process = thread->proc;
	pending = (thread->signal_pending |
	    (process->signal_pending & ~signal_wait_claims_locked(process))) &
	    ~thread->signal_mask;
	pending |= (thread->signal_pending | process->signal_pending) &
	    SIGNAL_BIT(SIGKILL);

	/* Finds the first one that neither ignores nor stops the process. */
	for (signo = 1; signo < NSIG; signo++) {
		if ((pending & SIGNAL_BIT(signo)) == 0)
			continue;
		action = &process->signal_actions[signo];
		if (action->handler == (uintptr_t)SIG_IGN ||
		    (action->handler == (uintptr_t)SIG_DFL &&
		     signal_ignored_default(signo)))
			continue;
		if (signal_stop(signo) &&
		    (signo == SIGSTOP ||
		     action->handler == (uintptr_t)SIG_DFL))
			continue;
		return signo;
	}

	/* No signal interrupts the call. */
	return 0;
}

/*
 * Takes for the calling thread the signal that interrupts its system call,
 * and reports whether there is one; the caller holds the process lock.
 *
 * A caught signal sent to the process moves to the thread, so that the thread
 * whose call returns EINTR is the one that runs the handler.  A default action
 * stays with the process, where it outlives an exec and ends the process from
 * any thread; a thread that exec retires leaves every signal to the new image.
 * The caller zeroes completed, and after letting go of the lock completes the
 * timer notification it then holds, if a signal moved.
 */
static int
signal_interrupt_claim_locked(
	struct thread *thread,
	struct signal_info *completed)
{
	struct process *process;
	int signo;

	/* Finds the signal that interrupts the call; without one there is nothing to take. */
	signo = signal_interrupting_locked(thread);
	if (signo == 0)
		return 0;

	/* A default action is taken where the signal is. */
	process = thread->proc;
	if (process->signal_actions[signo].handler == (uintptr_t)SIG_DFL)
		return 1;

	/* A retiring thread takes no signal with it. */
	if (thread->terminate_requested)
		return 1;

	/* The thread has one already, and one record holds it. */
	if ((thread->signal_pending & SIGNAL_BIT(signo)) != 0)
		return 1;

	/*
	 * Moves the signal and its information to the thread.  The timer
	 * notification is completed here, so the thread's record names none.
	 */
	signal_take_process_locked(process, signo, completed);
	thread->signal_info[signo] = *completed;
	thread->signal_info[signo].timer_generation = 0;
	thread->signal_pending |= SIGNAL_BIT(signo);

	/* Succeeded: the signal is this thread's. */
	return 1;
}

/* Remembers a discarded timer notification once for completion. */
static void
signal_timer_completion_add(
	struct signal_timer_completion *completions,
	unsigned *count,
	const struct signal_info *info)
{
	unsigned index;

	/* Only timer notifications need completing. */
	if (info == NULL ||
	    info->code != SI_TIMER ||
	    info->timer_generation == 0)
		return;

	/* Each timer generation is completed once. */
	for (index = 0; index < *count; index++) {
		if (completions[index].slot == info->timer_slot &&
		    completions[index].generation == info->timer_generation)
			return;
	}

	if (*count >= SIGNAL_TIMER_COMPLETION_MAX)
		HAL_FATAL("signal timer completion overflow");
	completions[*count].slot = info->timer_slot;
	completions[*count].generation = info->timer_generation;
	(*count)++;
}

/* Completes the remembered timer notifications outside the process lock. */
static void
signal_timer_completions_run(
	struct process *process,
	const struct signal_timer_completion *completions,
	unsigned count)
{
	unsigned index;

	/* Reports each completion to the process timers. */
	for (index = 0; index < count; index++)
		process_timer_notification_complete(process, completions[index].slot,
		    completions[index].generation);
}

/* Completes the timer notification a taken signal carried, if any. */
static void
signal_timer_complete_one(
	struct process *process,
	const struct signal_info *info)
{
	/* Only a timer notification needs completing. */
	if (info != NULL &&
	    info->code == SI_TIMER &&
	    info->timer_generation != 0)
		process_timer_notification_complete(process, info->timer_slot,
		    info->timer_generation);
}

/* Unions the signal sets the waiting threads claimed; the caller holds the lock. */
static sigset_t
signal_wait_claims_locked(
	const struct process *process)
{
	const struct thread *thread;
	sigset_t claims;

	/*
	 * A process-directed signal selected by sigtimedwait() must not be
	 * consumed by another thread's ordinary return to user mode before
	 * the waiter runs.
	 */
	claims = 0;
	for (thread = process->threads; thread != NULL;
	     thread = thread->proc_next) {
		if (thread->signal_waiting)
			claims |= thread->signal_wait_set;
	}

	/* Reports the claimed signals. */
	return claims;
}

/* Takes a process-directed signal and its information; the caller holds the lock. */
static void
signal_take_process_locked(
	struct process *process,
	int signo,
	struct signal_info *info)
{
	unsigned i;
	unsigned selected;

	selected = SIGNAL_QUEUE_MAX;

	/* A queued instance is taken before the unqueued record. */
	for (i = 0; i < process->signal_queue_count; i++) {
		if (process->signal_queue[i].signo == signo) {
			selected = i;
			break;
		}
	}

	if (selected != SIGNAL_QUEUE_MAX) {
		*info = process->signal_queue[selected].info;
		for (i = selected + 1U; i < process->signal_queue_count; i++)
			process->signal_queue[i - 1U] = process->signal_queue[i];
		process->signal_queue_count--;

		/* The signal stays pending while another instance remains. */
		for (i = 0; i < process->signal_queue_count; i++) {
			if (process->signal_queue[i].signo == signo)
				return;
		}

		if ((process->signal_unqueued_pending & SIGNAL_BIT(signo)) != 0)
			return;
	} else {
		*info = process->signal_info[signo];
		process->signal_unqueued_pending &= ~SIGNAL_BIT(signo);

		/*
		 * Only a tracer's attach sends a SIGSTOP from the kernel, and
		 * it stops the process for the tracer alone; one from a
		 * process is taken for itself.
		 */
		if (signo == SIGSTOP && info->code == SI_KERNEL)
			curthread->trace_attach_taken = 1;
	}

	/* Clears the last instance. */
	process->signal_pending &= ~SIGNAL_BIT(signo);
	kern_memset(&process->signal_info[signo], 0,
	    sizeof(process->signal_info[signo]));
}

/* Removes every instance of a signal set from the process and its threads. */
static void
signal_discard_locked(
	struct process *process,
	sigset_t set,
	struct signal_timer_completion *completions,
	unsigned *completion_count)
{
	struct thread *thread;
	unsigned read_index;
	unsigned write_index;
	int signo;

	write_index = 0;

	/*
	 * The caller holds the process lock; stop/continue generation uses
	 * this to implement POSIX's mutual-discard rule atomically with
	 * enqueuing the new signal.
	 */
	process->signal_pending &= ~set;
	process->signal_unqueued_pending &= ~set;

	/* Forgets the records, remembering the timer notifications. */
	for (signo = 1; signo < NSIG; signo++) {
		if ((set & SIGNAL_BIT(signo)) != 0) {
			signal_timer_completion_add(completions, completion_count,
			    &process->signal_info[signo]);
			kern_memset(&process->signal_info[signo], 0,
			    sizeof(process->signal_info[signo]));
		}
	}

	/* Compacts the queue, remembering the discarded timer notifications. */
	for (read_index = 0; read_index < process->signal_queue_count;
	     read_index++) {
		if ((set & SIGNAL_BIT(
		    process->signal_queue[read_index].signo)) != 0) {
			signal_timer_completion_add(completions, completion_count,
			    &process->signal_queue[read_index].info);
			continue;
		}

		if (write_index != read_index)
			process->signal_queue[write_index] =
			    process->signal_queue[read_index];
		write_index++;
	}

	process->signal_queue_count = write_index;

	/* Clears the thread-directed instances too. */
	for (thread = process->threads; thread != NULL;
	     thread = thread->proc_next) {
		thread->signal_pending &= ~set;
		for (signo = 1; signo < NSIG; signo++) {
			if ((set & SIGNAL_BIT(signo)) != 0) {
				kern_memset(&thread->signal_info[signo], 0,
				    sizeof(thread->signal_info[signo]));
			}
		}
	}
}

/*
 * Tests whether one credential may send a signal to the holder of another:
 * the sender is the superuser, or its real or effective user is the
 * target's real or saved user.
 */
static int
signal_cred_matches(
	const struct ucred *sender_cred,
	const struct ucred *target_cred)
{
	/* Both sides need a credential. */
	if (sender_cred == NULL || target_cred == NULL)
		return 0;

	/* The superuser may send to anyone. */
	if (cred_is_superuser(sender_cred))
		return 1;

	/* A matching user may send. */
	if (sender_cred->ruid == target_cred->ruid)
		return 1;
	if (sender_cred->euid == target_cred->ruid)
		return 1;
	if (sender_cred->ruid == target_cred->suid)
		return 1;
	if (sender_cred->euid == target_cred->suid)
		return 1;

	/* Nothing matched. */
	return 0;
}

/* Tests whether a process may send a signal to another. */
static int
signal_permitted(
	const struct process *sender,
	const struct process *target,
	int signo)
{
	struct ucred *sender_cred;
	struct ucred *target_cred;
	int permitted;

	/* The kernel process is never a target. */
	if (sender == NULL || target == NULL || target == &process0)
		return 0;

	/* The superuser, a matching user, or SIGCONT within a session may send. */
	sender_cred = cred_process_ref((struct process *)sender);
	target_cred = cred_process_ref((struct process *)target);
	permitted = 0;
	if (sender_cred != NULL && target_cred != NULL) {
		if (signal_cred_matches(sender_cred, target_cred))
			permitted = 1;
		else if (signo == SIGCONT && sender->session == target->session)
			permitted = 1;
	}
	cred_release(target_cred);
	cred_release(sender_cred);

	/* Reports the permission. */
	return permitted;
}

/*
 * Tests whether kill(-1) selects a process: every process but the
 * kernel's, init (PID 1) and the sender.  A program that signals all of a
 * user's processes is not itself among them, and the superuser's kill(-1)
 * does not take down init, which every orphan is handed to.
 */
static int
signal_kill_all_selects(
	const struct process *sender,
	const struct process *target)
{
	/* The kernel's own process is never a target. */
	if (target == &process0)
		return 0;

	/* init stays: it adopts the orphans and runs the shutdown. */
	if (target->pid == 1)
		return 0;

	/* The sender does not signal itself. */
	if (target == sender)
		return 0;

	/* Any other process is selected; permission is checked by the caller. */
	return 1;
}

/*
 * Writes, after the line of a thread a fault killed, which thread of which
 * program it was and its user stack: the stack pointer, the first
 * argument register, and the words at the stack pointer (where the
 * functions called on the way saved their return addresses), as far as
 * they can be read.  Of init (process 1) only the registers are written.
 */
static void
signal_log_fault_context(
	const struct process *process,
	const struct thread *thread)
{
	uint64_t words[SIGNAL_FAULT_STACK_WORDS];
	uintptr_t pc;
	uintptr_t sp;
	intptr_t argument;
	unsigned index;
	int error;

	/* The context the thread left user mode with; without one, nothing more. */
	error = hal_task_get_user_context(&pc, &sp, &argument);
	if (error != 0)
		return;
	kern_logf("kern: pid %ld tid %ld (%s) pc %p sp %p a0 %p\n",
		  (long)process->pid, (long)thread->tid, process->command,
		  (void *)pc, (void *)sp, (void *)argument);

	/*
	 * init's stack is not read: its end is the end of the system and must
	 * not wait, as the copy may, for good, on a disk that is gone.
	 */
	if (process->pid == 1)
		return;

	/* The words at the stack pointer, when they can be read. */
	kern_memset(words, 0, sizeof(words));
	error = copyin(sp, words, sizeof(words));
	if (error != 0)
		return;

	/* Eight words a line. */
	for (index = 0U; index < SIGNAL_FAULT_STACK_WORDS; index += 8U) {
		kern_logf("kern: pid %ld stack +%u: %llx %llx %llx %llx %llx %llx %llx %llx\n",
			  (long)process->pid, index * 8U,
			  (unsigned long long)words[index], (unsigned long long)words[index + 1U],
			  (unsigned long long)words[index + 2U], (unsigned long long)words[index + 3U],
			  (unsigned long long)words[index + 4U], (unsigned long long)words[index + 5U],
			  (unsigned long long)words[index + 6U], (unsigned long long)words[index + 7U]);
	}
}

/*
 * Tests whether the program has left a handler, judged by where the user
 * stack pointer is now; the caller asks only about the innermost level.
 */
static int
signal_handler_left(
	const struct thread *thread,
	const struct thread_signal_level *level,
	uintptr_t user_stack_pointer)
{
	uintptr_t interrupted;
	int now_on_altstack;
	int interrupted_on_altstack;

	/*
	 * A handler that moved onto the alternate stack runs on it, with
	 * everything it calls, so it is still running while the stack
	 * pointer is there.
	 */
	now_on_altstack = signal_on_altstack(thread, user_stack_pointer);
	if (level->used_altstack && now_on_altstack)
		return 0;

	/* The program has left it once the stack pointer is anywhere else. */
	if (level->used_altstack)
		return 1;

	/*
	 * Any other handler runs below the stack pointer it interrupted, on
	 * the same stack; on the other stack its frames have been given up.
	 */
	interrupted = (uintptr_t)level->saved_ucontext.uc_mcontext.mc_sp;
	interrupted_on_altstack = signal_on_altstack(thread, interrupted);
	if (now_on_altstack != interrupted_on_altstack)
		return 1;

	/* At or above the stack pointer it interrupted, they have been too. */
	if (user_stack_pointer >= interrupted)
		return 1;

	/* The handler is still running. */
	return 0;
}

/* Tests whether a stack pointer lies on the thread's alternate stack. */
static int
signal_on_altstack(
	const struct thread *thread,
	uintptr_t stack_pointer)
{
	uintptr_t base;
	uintptr_t top;

	/* A disabled alternate stack holds nothing. */
	if ((thread->signal_altstack_flags & SS_DISABLE) != 0)
		return 0;

	/*
	 * The top is inclusive: a handler entered on the alternate stack
	 * starts with the stack pointer at its very top.
	 */
	base = thread->signal_altstack_base;
	top = base + thread->signal_altstack_size;
	if (stack_pointer < base)
		return 0;

	/* Nor does memory above its top. */
	if (stack_pointer > top)
		return 0;

	/* The pointer is on the alternate stack. */
	return 1;
}
