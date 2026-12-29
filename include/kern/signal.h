/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * signal
 */

#ifndef KERN_KERN_SIGNAL_H
#define KERN_KERN_SIGNAL_H

#include <kern/kcrt.h>
#include <uapi/signal.h>
#include <stdint.h>
#include <uapi/types.h>

struct process;

struct thread;

struct ucred;

struct signal_info {
	int code;
	int error;
	pid_t pid;
	uid_t uid;
	int status;
	uintptr_t address;
	uint64_t value;

	/*
	 * Nonzero generation identifies one in-kernel POSIX timer
	 * notification.  These fields are kernel-private and are not
	 * copied into the public siginfo_t layout.
	 */
	unsigned timer_slot;
	uint32_t timer_generation;
};

/*
 * Builds the value a signal carries from the word the sigqueue call passes.
 *
 * The word holds the first pointer-wide bytes of the sender's union sigval,
 * where sival_int and sival_ptr live.  They are put at the start of the
 * stored byte image, which is what signal_fill_user_info() copies back into
 * si_value.  A numeric conversion would instead leave them in the bytes
 * after the start on a big endian machine with 32-bit pointers.
 */
static __inline uint64_t
signal_value_from_user_word(
	uapi_ptr_t word)
{
	uint64_t image;

	/* The bytes of the word, byte for byte, at the start of the image. */
	image = 0;
	kern_memcpy(&image, &word, sizeof(word));

	/* Returns the image that si_value is copied from. */
	return image;
}

struct signal_action {
	uintptr_t handler, restorer;
	sigset_t mask;
	unsigned flags;
};

#define SIGNAL_QUEUE_MAX	32U

struct queued_signal {
	int signo;
	struct signal_info info;
	uint64_t sequence;
};

void
signal_init(void);

int
signal_send_process(
	struct process *process,
	int signo);

int
signal_send_process_info(
	struct process *process,
	int signo,
	const struct signal_info *info);

int
signal_send_thread(
	struct thread *thread,
	int signo);

int
signal_send_thread_info(
	struct thread *thread,
	int signo,
	const struct signal_info *info);

/*
 * Sends the signal of a fault the thread took to that thread.
 *
 * A blocked or ignored SIGSEGV, SIGBUS, SIGILL or SIGFPE would send the
 * thread back to the faulting instruction for ever, so such a signal is
 * unblocked and its disposition reset to the default, which terminates.
 */
int
signal_send_fault_info(
	struct thread *thread,
	int signo,
	const struct signal_info *info);

/*
 * Atomically snapshot and optionally replace one disposition.
 * Installing an ignored disposition also discards every process- and
 * thread-directed instance of that signal before releasing the
 * process lock.
 */
int
signal_action_set(
	struct process *process,
	int signo,
	const struct signal_action *requested,
	struct signal_action *previous);

int
signal_kill(
	struct process *sender,
	pid_t selector,
	int signo);

/*
 * Tells whether the holder of a credential may send a signal to a process.
 *
 * The test is the one kill(2) makes for a process of that credential, without
 * the exception for SIGCONT within a session.  A missing credential and the
 * kernel's own process permit nothing.
 */
int
signal_cred_may_send(
	const struct ucred *sender_cred,
	struct process *target);

int
signal_pending_unblocked(
	const struct thread *thread);

/*
 * Reports whether a SIGKILL is pending for the thread or its process, so
 * that a kernel path waiting for a resource can stop waiting and let the
 * thread go to its death.
 */
int
signal_kill_pending(
	const struct thread *thread);

/*
 * Reports whether a SIGKILL is pending for the thread or its process; the
 * signal mask is not consulted.  Caller holds thread->proc->lock, and the
 * thread has a process.
 */
int
signal_kill_pending_locked(
	const struct thread *thread);

/*
 * Whether a thread is already sure to leave without returning to user mode.
 */
enum signal_fatal {
	SIGNAL_FATAL_NONE = 0,	/* the thread may go on */
	SIGNAL_FATAL_KILL,	/* the process is killed or exiting */
	SIGNAL_FATAL_RETIRE,	/* exec retires this thread */
};

/*
 * Reports whether the thread is decided to run nothing more in user mode:
 * a SIGKILL is pending for it or its process (the signal mask is not
 * consulted), the process is exiting, or an exec asked it to retire.  Other
 * signals and stop requests do not count.  Takes process->lock, so the
 * caller holds no lock that ranks above it.
 */
enum signal_fatal
signal_fatal_pending(
	const struct thread *thread);

/*
 * Reports whether an unblocked signal that terminates the process is pending
 * for the thread or its process: SIGKILL, or a signal whose default action
 * terminates and whose disposition is SIG_DFL.  Takes process->lock, so the
 * caller holds no lock that ranks above it.
 */
int
signal_terminating_pending(
	const struct thread *thread);

/*
 * Reports nonzero when a copy to or from user memory failed with ENOMEM and
 * the current thread may go on, so that the copy is worth making again.  The
 * copy has waited for memory itself.  *fatal gets what signal_fatal_pending()
 * answered for a copy that failed with ENOMEM, and SIGNAL_FATAL_NONE for any
 * other result; the caller acts on it and does not ask again, since another
 * thread may take a kill of the process in between.  When the copy is worth
 * making again, the current thread's count of its waits for memory
 * (vm_shortage_slept) starts over, so that the next try waits its whole time.
 */
int
signal_copy_again(
	int error,
	enum signal_fatal *fatal);

/*
 * Reports whether a SIGKILL is pending for the process as a whole.
 * Caller holds process->lock.
 */
int
signal_process_kill_pending_locked(
	const struct process *process);

/*
 * Makes SIGKILL pending on one thread and interrupts it, so that it
 * leaves at its next return toward user mode.
 * Caller holds thread->proc->lock.
 */
void
signal_kill_thread_locked(
	struct thread *thread);

/*
 * Caller holds thread->proc->lock.
 */
int
signal_pending_unblocked_locked(
	const struct thread *thread);

enum signal_stop_return_result {
	SIGNAL_STOP_RETURN_NONE = 0,
	SIGNAL_STOP_RETURN_REDISPATCH,
	SIGNAL_STOP_RETURN_INTERRUPT,
};

/*
 * Consume and perform one pending default job-control stop, and take for the
 * thread the signal that interrupts its system call.  After the caller resumes
 * through SIGCONT, REDISPATCH means the stop was the only effective pending
 * signal.  INTERRUPT, which needs no stop, means a signal is the calling
 * thread's to take, a caught one of the process having moved to it, and must
 * reach the user-return boundary before a ready condition can turn the
 * interrupted syscall into a success.
 */
enum signal_stop_return_result
signal_stop_before_return(
	struct thread *thread);

enum signal_job_stop_result {
	SIGNAL_JOB_STOP_DONE = 0,
	SIGNAL_JOB_STOP_INTERRUPT,
};

/*
 * Stops the calling thread's process for a default-action stop signal that
 * was taken inside a system call.  The thread is curthread, signo is a stop
 * signal already taken from the pending set, continue_sequence is the
 * process's SIGCONT count noted when the signal was taken, and the process
 * lock is not held.  An untraced process stops through
 * process_stop_for_signal().  A traced process finishes any open stop,
 * reports the signal to its tracer, and acts on what the tracer chooses to
 * deliver the way the return to user mode does.
 *
 * DONE means the stop is over and the call may go on.  INTERRUPT means the
 * tracer replaced the signal with one that must reach user mode, or a kill
 * or retirement ended the stop, so the call returns EINTR.
 */
enum signal_job_stop_result
signal_job_stop_current(
	struct thread *thread,
	int signo,
	const struct signal_info *info,
	unsigned continue_sequence);

/*
 * Job-control generation decision: 0=default stop, EINTR=caught,
 * EIO=the calling thread blocks it or the process ignores it.
 */
int
signal_job_control_decision(
	const struct thread *thread,
	int signo);

void
signal_deliver_on_user_return(void);

void
signal_fork(
	struct process *child,
	const struct process *parent,
	struct thread *child_thread,
	const struct thread *parent_thread);

void
signal_exec(
	struct process *process);

void
signal_forget_left_handlers(
	struct thread *thread,
	uintptr_t user_stack_pointer);

int
signal_timedwait(
	struct thread *thread,
	sigset_t set,
	uint64_t deadline,
	int timed,
	struct signal_info *info,
	int *signo_out);

#endif
