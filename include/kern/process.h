/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Kernel process objects
 */

#ifndef KERN_KERN_PROCESS_H
#define KERN_KERN_PROCESS_H

#include <uapi/limits.h>
#include <uapi/types.h>
#include <stdbool.h>
#include <stdint.h>
#include <uapi/signal.h>
#include <kern/signal.h>
#include <kern/atomic.h>
#include <kern/desktop-balancer.h>
#include <kern/lock.h>
#include <kern/waitq.h>
#include <kern/resource-limit.h>

struct cwdinfo;
struct filedesc;
struct thread;
struct vmspace;
struct ucred;
struct tty;

#define PROCESS_AUTOREAP	0x00000001U
#define PROCESS_PGRP_ORPHANED	0x00000002U
#define PROCESS_PGRP_NOTIFY	0x00000004U

enum process_state {
	PROCESS_NEW = 0,
	PROCESS_RUNNING,
	PROCESS_STOPPED,
	PROCESS_EXITING,
	PROCESS_ZOMBIE,
	PROCESS_DEAD,
};

enum process_wait_kind {
	PROCESS_WAIT_NONE = 0,
	PROCESS_WAIT_EXITED,
	PROCESS_WAIT_STOPPED,
	PROCESS_WAIT_CONTINUED,
};

struct process_wait_event {
	struct process *parent;
	struct process *child;
	pid_t pid;
	int status;
	uid_t uid;
	enum process_wait_kind kind;

	/*
	 * The wait was asked not to block (WNOHANG).  Committing it then does
	 * not wait for the child's address space to be destroyed either: the
	 * caller must be able to go on at once.
	 */
	int no_hang;
};

#define PROCESS_WAIT_EVENT_EXITED	0x01U
#define PROCESS_WAIT_EVENT_STOPPED	0x02U
#define PROCESS_WAIT_EVENT_CONTINUED	0x04U

/*
 * A bit of the options of process_wait_select() and
 * process_wait_select_mask() inside the kernel: the sleep may end on a
 * pending cancellation of the calling thread.  It is never taken from the
 * options a user passes.
 */
#define PROCESS_WAIT_CANCELABLE		0x10000

struct process_vfork_wait;

struct process {
	refcount_t refs;
	struct spinlock lock;
	struct mutex resource_lock;
	struct wait_queue child_waitq;
	pid_t pid;

	/*
	 * Which process this one is, once its number has been given to another.
	 * It is taken from a counter that only grows when the number is
	 * assigned, so a holder of a number and this value can tell a later
	 * process of the same number from the one it named.  Zero means none.
	 */
	uint64_t generation;
	pid_t pgrp;
	pid_t session;
	mode_t umask;
	struct process_limits limits;

	/*
	 * The process credential.  Written under lock with a release store;
	 * each thread holds its own reference to the one its system calls use
	 * (thread->cred), so a replaced credential lives as long as a thread
	 * still uses it.
	 */
	struct ucred *cred;
	struct signal_action signal_actions[NSIG];
	sigset_t signal_pending;

	/*
	 * Subset represented by signal_info rather than signal_queue.  Keeping
	 * it separate prevents a queued RT/timer instance from erasing a
	 * coalesced classic instance of the same signal when the queue entry is
	 * consumed.
	 */
	sigset_t signal_unqueued_pending;

	struct signal_info signal_info[NSIG];
	struct queued_signal signal_queue[SIGNAL_QUEUE_MAX];
	unsigned signal_queue_count;
	uint64_t signal_queue_sequence;
	enum process_state state;
	unsigned flags;
	unsigned did_exec;
	unsigned execing;
	unsigned thread_count;

	/*
	 * The vfork parent's wait (on the parent's kernel stack) while the
	 * child has not yet told the parent, or NULL.  Under lock, the first
	 * of exec, the child's end, and a dying parent leaving the wait sets
	 * it to NULL.  Only the child that took it may write released or wake
	 * the wait; a parent that left finds it NULL and waits for released
	 * before its stack goes.
	 */
	struct process_vfork_wait *vfork_wait;

	/*
	 * Nonzero while this process runs on the address space of its vfork
	 * parent, until its exec replaces it.  Only the process's own thread
	 * writes it (fork before the child runs, exec), so it reads it without
	 * a lock.  The space's System V segments are not this process's.
	 */
	unsigned vfork_borrowing;

	/*
	 * Nonzero from the moment the process becomes a zombie that owns the
	 * end of its address space until that space is destroyed and its
	 * commit is returned.  It is set under the tree lock and the lock
	 * above, in the same step that makes the process a zombie, so a
	 * parent that sees the zombie sees it.  Wait does not report the
	 * child before it is zero, except that a wait ended by a kill goes
	 * on without it.  vm_teardown_lock guards the clearing and the
	 * sleep; its waiters sleep on vm_teardown_waitq.
	 */
	atomic_uint_t vm_teardown_pending;
	struct spinlock vm_teardown_lock;
	struct wait_queue vm_teardown_waitq;

	/*
	 * Stop notification is committed only after all live threads
	 * acknowledge the same generation at scheduler safe points.
	 */
	volatile unsigned stop_requested;

	unsigned stop_generation;
	unsigned stop_target_count;
	unsigned stop_ack_count;
	int stop_signo;

	/*
	 * Counts the SIGCONTs sent to the process, under the process lock.  A
	 * thread that took a stop signal compares it before it begins the stop,
	 * to learn whether a SIGCONT came after.
	 */
	volatile unsigned continue_sequence;

	/*
	 * The count above as it was when the signal of the stop under way was
	 * taken.  While the two are equal no SIGCONT came after that signal,
	 * and a SIGCONT sent before it, whose sender is late, leaves the stop
	 * alone.
	 */
	unsigned stop_continue_sequence;
	/*
	 * The counts of the monotonic counter the threads already reaped spent
	 * on CPUs, under the lock.  With the counts of the threads in the list
	 * it makes the process's CPU time.
	 */
	uint64_t reaped_cpu_counts;
	volatile uint64_t cpu_ticks;
	volatile uint64_t child_cpu_ticks;
	volatile uint64_t user_ticks;
	volatile uint64_t system_ticks;
	volatile uint64_t child_user_ticks;
	volatile uint64_t child_system_ticks;
	uint64_t cpu_limit_signal_second;
	int nice_value;
	uint64_t itimer_remaining[3];
	uint64_t itimer_interval[3];
	volatile unsigned itimer_sequence[3];
	uint64_t itimer_real_armed;	/* clock_ticks() when ITIMER_REAL was last set */

	/*
	 * The tick the ending threads of the process wait for memory until,
	 * 0 before any has.  Guarded by lock.
	 */
	uint64_t robust_deadline;
	int exit_status;
	int wait_status;
	unsigned wait_stopped;
	unsigned wait_continued;
	enum process_wait_kind wait_reserved;
	struct process *parent;
	struct process *children;
	struct process *sibling;
	struct process *all_next;

	/*
	 * The PID index, kept by process.c under the process tree lock.
	 * pid_hash_next chains every process that holds a PID, published or
	 * still being created.  pid_next and pid_prev link the published
	 * processes in ascending PID order.
	 */
	struct process *pid_hash_next;
	struct process *pid_next;
	struct process *pid_prev;
	struct thread *threads;
	struct thread *waiter;
	struct thread *child_waiters;
	struct vmspace *vmspace;
	struct filedesc *fd;
	struct cwdinfo *cwdi;
	struct tty *controlling_tty;
	uint64_t controlling_tty_generation;
	char command[64];
	/* The title exec gave, which setproctitle(NULL) restores. */
	char command_initial[64];
	/* The command line exec gave, argv joined by spaces and cut to fit (BUG-274). */
	char arguments[256];
	/* The executable path recorded at exec, or empty when unavailable. */
	char exec_path[PATH_MAX];

	/*
	 * Tracing.
	 *
	 * A traced process reports its stops to whoever is tracing it, and
	 * the machinery that reports a stop already reports it to the
	 * parent.  So a tracer takes the parent's place for as long as it
	 * is attached, and the parent it displaced is kept here and put
	 * back when it detaches.  trace_signal is what the tracer said to
	 * deliver when it let the process go, or -1 for nothing.
	 */
	unsigned traced;
	unsigned trace_stopped;
	struct process *trace_parent;
	int trace_stop_kind;
	int trace_signal;
	tid_t trace_thread;
	siginfo_t trace_siginfo;

	/*
	 * How many ptrace requests are being served on this process, under
	 * lock.  A request begins only while the process is stopped, and no
	 * thread leaves the stop before the count is zero again, whatever
	 * ended the stop: a request finds the address space it was allowed
	 * on until it ends.  The stop does not count a thread that is exiting
	 * (exit_committed), and such a thread can be reaped meanwhile: a
	 * request passes over it, and any other thread stays, with its task.
	 *
	 * trace_detached is set by a detach, under lock, for the request that
	 * brings the count to zero: it marks every thread to take back the
	 * stepping and the debug points set on it before it returns to user
	 * mode.
	 */
	unsigned trace_requests;
	unsigned trace_detached;

	/*
	 * Where exec left the auxiliary vector on the initial stack, so a
	 * tracer can read what the program was told about its own image.
	 */
	uintptr_t auxv_address;
	size_t auxv_size;

	/*
	 * Whether the process changed its identity (ws160-p001): set when an
	 * exec took an image's set-user-ID or set-group-ID bits, or a set*id
	 * call changed its credential; cleared by an exec that changes
	 * nothing.  A process with it set may only be traced by the
	 * superuser (its memory may hold what its other identity read).
	 *
	 * exec_set_id says the same of an exec under way that will commit
	 * with set_id set.  Exec publishes it in the step that finds the
	 * process untraced, and clears it when it ends.  Both are under lock.
	 */
	unsigned set_id;
	unsigned exec_set_id;

	/*
	 * The process's sandbox (ws168-p002): the calls it may make, set by
	 * sandbox_spawn before the process runs and freed with it; NULL for
	 * an ordinary process.
	 */
	struct sandbox *sandbox;

#if CONFIG_KERN_DESKTOP_BALANCER
	/*
	 * When the process last put work on a GPU or an image on a display,
	 * for the balancer.  Zero in a new process, a child included.
	 */
	struct desktop_balancer_activity desktop_balancer;
#endif
};

extern struct process process0;

void
process_init(void);

int
process_reaper_start(void);

struct process *
process_find_ref(
	pid_t pid);

struct process *
process_find_next_ref(
	pid_t after);

void
process_ref(
	struct process *process);

void
process_release(
	struct process *process);

/*
 * Parent links are protected by the process-tree lock.  The reference form
 * pins the returned parent across concurrent reparenting and reaping.
 */
pid_t
process_parent_pid(
	struct process *process);

struct process *
process_parent_ref(
	struct process *process);

int
process_controlling_tty_snapshot(
	struct process *process,
	struct tty **tty,
	uint64_t *generation);

int
process_controlling_tty_matches(
	struct process *process,
	struct tty *tty,
	uint64_t generation);

int
process_controlling_tty_attach(
	struct process *process,
	struct tty *tty,
	uint64_t generation);

void
process_controlling_tty_detach_one(
	struct process *process,
	struct tty *tty,
	uint64_t generation);

void
process_controlling_tty_detach_session(
	pid_t session,

	struct tty *tty,
	uint64_t generation);

/*
 * Acquire a stable reference to the address space currently published by a
 * process.  Callers inspecting a process other than curthread->proc must not
 * dereference process->vmspace directly.
 */
struct vmspace *
process_vmspace_ref(
	struct process *process);

/*
 * Brings the credential a thread's system calls use up to its process's
 * current one.  Only the thread itself calls this, at a system call entry.
 */
void
process_cred_sync(
	struct thread *thread);

/*
 * Replaces a process's credential with one built from expected, which must
 * still be the process's; otherwise EAGAIN, and the caller builds again
 * from the new one.  A set_id request marks the process in the same step.
 * The process takes over the caller's reference to the replacement.
 */
int
process_cred_replace(
	struct process *process,
	const struct ucred *expected,
	struct ucred *replacement,
	unsigned set_id);

/*
 * Installs an exec's prospective credential and its set_id, which cannot
 * fail.  The process takes over the caller's reference to the
 * replacement; the old credential's process reference is returned for the
 * caller to release once it may free memory.
 */
struct ucred *
process_cred_commit(
	struct process *process,
	struct ucred *replacement,
	unsigned set_id);

struct thread *
thread_find_ref(
	tid_t tid);

/*
 * Reports the counts of the monotonic counter the process's threads have
 * spent on CPUs, the reaped ones included.  The caller holds the process's lock.
 */
uint64_t
process_cpu_counts_locked(
	const struct process *process);

/*
 * Reports the counts one thread of the process has spent on CPUs.  Gives
 * ESRCH when the process has no thread of that number.
 */
int
process_thread_cpu_counts(
	struct process *process,
	tid_t tid,
	uint64_t *counts);

int
process_setpgid(
	struct process *caller,
	pid_t pid,
	pid_t pgid);

pid_t
process_setsid(
	struct process *process);

int
process_signal_pgrp(
	pid_t session,
	pid_t pgrp,
	int signo);

int
process_signal_pgrp_except(
	pid_t session,
	pid_t pgrp,
	int signo,
	struct process *excluded);

int
process_signal_pgrp_id(
	pid_t pgrp,
	int signo,
	const struct ucred *sender_cred);

int process_pgrp_in_session(
	pid_t session,
	pid_t pgrp);

int
process_pgrp_is_orphaned(
	const struct process *process);

int
process_create(
	struct process *parent,
	pid_t requested_pid,
	struct process **result);

int
process_fork(
	struct process *parent,
	struct process **result);

int
process_vfork(
	struct process *parent,
	pid_t *result);

void
process_vfork_release(
	struct process *process);

void
process_publish(
	struct process *process);

void
process_attach_boot_cwd(
	struct cwdinfo *cwd);

void
process_free_mem(
	struct process *process);

pid_t
process_waitpid(
	struct process *parent,
	pid_t selector,
	int *status,
	int options);

pid_t
process_wait_select(
	struct process *parent,
	pid_t selector,
	int options,
	struct process_wait_event *event);

pid_t
process_wait_select_mask(
	struct process *parent,
	pid_t selector,
	int options,
	unsigned event_mask,
	struct process_wait_event *event);

int
process_wait_commit(
	struct process_wait_event *event);

int
process_wait_commit_usage(
	struct process_wait_event *event,
	uint64_t *user_ticks,
	uint64_t *system_ticks);

void
process_wait_abort(
	struct process_wait_event *event);

void
process_stop_current(
	int signo);

void
process_stop_for_signal(
	int signo,
	unsigned continue_sequence);

unsigned
process_continue_sequence(
	const struct process *process);

int
process_stop_requested(
	const struct thread *thread);

/*
 * Tracing.  A process asks to be traced by its own parent; a tracer
 * attaches to another process, which its credential must allow, and
 * detaches from it again.
 */
int
process_trace_self(void);

int
process_trace_attach(
	struct process *process,
	struct process *tracer,
	const struct ucred *tracer_cred);

int
process_trace_detach(
	struct process *process,
	struct process *tracer);

/*
 * Brackets one request a tracer makes about a stopped process.  Begin
 * refuses with ESRCH a caller that is not the tracer and with EBUSY a
 * process that is not stopped; after it succeeds the process stays where
 * it stopped, even when it is continued or killed, until the matching end.
 */
int
process_trace_request_begin(
	struct process *process,
	const struct process *tracer);

void
process_trace_request_end(
	struct process *process);

/*
 * Takes back the stepping and the debug points of the calling thread when a
 * tracer has let its process go, and drops a pending SIGTRAP that they made.
 * Returns 1 when something was to be taken back and 0 otherwise.  The caller
 * holds no lock.
 */
int
process_trace_withdraw_current(void);

/*
 * Stops the calling process for its tracer and reports why.  Returns the
 * signal the tracer asked to have delivered, which is zero when it asked
 * for none, or -1 when the process is not traced and nothing happened.
 */
int
process_trace_stop(
	int kind,
	int signo,
	const siginfo_t *info);

/*
 * Handles ptrace(2) on behalf of the system call layer.
 */
int
kern_ptrace(
	int request,
	pid_t pid,
	uintptr_t address,
	int data,
	intptr_t *result);

int
process_continue(
	struct process *process,
	int report_continued);

int
process_itimer_get(
	struct process *process,
	int which,
	uint64_t *remaining,
	uint64_t *interval);

int
process_itimer_set(
	struct process *process,
	int which,
	uint64_t remaining,
	uint64_t interval,
	uint64_t *old_remaining,
	uint64_t *old_interval);

int
process_itimer_tick(
	struct process *process,
	int which,
	uint64_t elapsed);

uint64_t
process_itimer_real_tick_all(
	uint64_t now);

void
process_thread_retired(
	struct thread *thread);

/*
 * Returns only when other live threads keep the process alive.
 */
void
process_exit_if_last_thread(
	int status);

/*
 * Tells whether init ends with the calling thread: it is a thread of
 * process 1 that is exiting already, or whose other threads have all
 * committed their exits.  Thread context, no lock held.
 */
bool
process_ends_init(
	void);

/*
 * Refuses every new process from now on: process_create() returns EAGAIN.
 * It is never undone, and kernel threads are still made.
 */
void
process_creation_close(
	void);

/*
 * Kills the calling process's other threads again and returns how many have
 * yet to end.  Only a process that is exiting may call it.  Thread context,
 * no lock held.
 */
unsigned
process_exit_kill_threads(
	void);

void
process_resource_count(
	uint64_t *processes,
	uint64_t *threads);
void
exit1(
	int status) __attribute__((noreturn));

void
exit1_signal(
	int signo) __attribute__((noreturn));

#ifdef KERN_PROCESS_TEST
void
process_test_reparent(
	struct process *,
	struct process *);

void
process_test_set_registry(
	struct process *);

int
process_test_commit_thread_exit(
	struct thread *,
	int);

int
process_test_autoreap_once(
	struct process *);
#endif

#endif
