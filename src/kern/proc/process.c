/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Processes.
 *
 * The process tree, process groups and sessions, credentials with a
 * reader-retired replacement scheme, controlling terminals, interval
 * timers, and the exit, stop, continue, and wait machinery.  The tree
 * lock serializes every relationship change; a zombie is reaped at the
 * single point where it leaves the registry, whether by a waiter or by
 * the kernel reaper thread.
 */

#include "kern/init.h"
#include "kern/process.h"
#include <kern/kcrt.h>
#include <uapi/ptrace.h>
#ifndef KERN_PROCESS_TEST
#include "kern/process-timer.h"
#else
/*
 * Targeted host lifetime tests link only the tree/interval-timer sections.
 * Avoid importing the host's incompatible POSIX signal ABI through
 * <signal.h>; discarded cleanup callers still need a declaration.
 */
void process_timer_cleanup(struct process *);
#endif
#include "kern/thread.h"
#include "thread_private.h"
#include "kern/tty.h"
#include "kern/vmspace.h"
#include "kern/filedesc.h"
#include "kern/kmem.h"
#include "kern/cred.h"
#include "kern/signal.h"
#include "kern/clock.h"
#include "kern/sched.h"
#include "kern/namei.h"
#include "kern/sandbox.h"
#include "kern/sysv-ipc.h"
#include "kern/robust.h"
#include "kern/test-checkpoint.h"
#include "kern/vm-phys-hal.h"
#include "kern/klog.h"

#include <uapi/errno.h>
#include <hal/hal.h>
#include <uapi/wait.h>

struct process process0;
static struct process *all_processes;
static struct process *creating_processes;

/*
 * The PID index, guarded by process_tree_lock.
 *
 * pid_hash holds every process that owns a PID, whether published or still
 * being created, so that a lookup and the test for a PID in use do not walk
 * the registry.  The sorted list holds the published processes in ascending
 * PID order, so that a walk by PID takes the next one in one step.
 */
#define PROCESS_PID_HASH_SIZE 1024U
static struct process *pid_hash[PROCESS_PID_HASH_SIZE];
static struct process *pid_sorted_head;
static struct process *pid_sorted_tail;
static pid_t next_pid = 1;

/*
 * The generation given to the next process that is assigned a PID.
 *
 * It is guarded by process_tree_lock and only grows, so no two processes of
 * one boot share a value.  Zero is left to mean no process.
 */
static uint64_t next_generation = 1;
static struct thread *reaper_thread;

/*
 * How many processes carry PROCESS_PGRP_NOTIFY and still await their
 * SIGHUP and SIGCONT.
 *
 * Kept under process_tree_lock with the flags.  The orphaning recheck
 * runs on every exit and group change, and the delivery pass that follows
 * it walks the whole process table; a zero here lets that pass be skipped,
 * which is nearly always.
 */
static unsigned pgrp_notify_pending;
static struct spinlock process_tree_lock = {
	{ 0 }, LOCK_RANK_PROCESS_TREE, "process tree", 0, 0
};
#define PROCESS_EXT __attribute__((section(".hightext")))

/* How long wait sleeps for a child's address space before it says so. */
#define PROCESS_VM_TEARDOWN_REPORT_MS 10000U

/* The armed real interval timers one tick collects before it walks by PID. */
#define PROCESS_ITIMER_REAL_BATCH 16U

/* The time of CPU 0's last pass over the real interval timers, in ticks; only that pass writes it. */
static uint64_t itimer_real_last;

/* Whether no process is made any more; set once, when init has ended, and never cleared. */
static volatile unsigned process_creation_closed;

/* How long _exit sleeps between two looks at the threads it is waiting for, in milliseconds. */
#define PROCESS_EXIT_POLL_MS 1U

struct process_stop_notification {
	struct process *process;
	unsigned generation;
	int signo;
};

static void pid_hash_insert_locked(struct process *process);
static void pid_hash_remove_locked(struct process *process);
static struct process *pid_hash_find_locked(pid_t pid);
static void pid_sorted_insert_locked(struct process *process);
static void pid_sorted_remove_locked(struct process *process);
static void process_group_recheck_locked(pid_t session, pid_t pgrp, int notify);
static void process_group_deliver_notifications(void);
static PROCESS_EXT void child_waiters_wake(struct process *parent);
static void process_vmspace_reaper_notify(void *argument);
static void process_vm_teardown_done(void *argument);
static PROCESS_EXT void process_wait_vm_teardown(struct process *process);
static PROCESS_EXT void process_wait_vm_commit(struct process *process);
static void process_reaper_notify(void);
static PROCESS_EXT void reparent_children(struct process *process);
static struct process *process_adopter_locked(const struct process *process);
static struct process *process_adopter_for_locked(const struct process *process, const struct process *child);
static void trace_reparent_locked(struct process *process, struct process *parent);
static void trace_drop_attach_stop_locked(struct process *process);
static void trace_withdraw_threads_locked(struct process *process);
static void process_trace_answer_locked(struct process *process);
static int process_trace_withdraw_current_locked(void);
static int process_trace_return_dead_locked(struct process *child);
static void process_trace_exit(struct process *process);
static void process_trace_orphan_locked(struct process *process);
static int process_reap_threads(struct process *process);
static void process_reap_wait_other(struct process *process, struct thread *thread);
static int fork_process(struct process *parent, struct process **result, struct process_vfork_wait *vfork_wait);
static void vfork_wait_bind(struct process_vfork_wait *wait, struct process *child);
static int vfork_wait_unhook(struct process_vfork_wait *wait);
static void vfork_wait_detach(struct process_vfork_wait *wait);
static int vfork_wait_child(struct process_vfork_wait *wait, pid_t *result);
static int process_autoreap_claim(struct process *process);
static int process_autoreap_commit(struct process *process);
static void process_reaper(void *argument);
static void detach_tty_from_list_locked(struct process *list, pid_t session, struct tty *tty, uint64_t generation);
static uid_t process_real_uid(struct process *process);
static int wait_selector_matches(const struct process *child, pid_t selector, pid_t caller_pgrp);
static int process_wait_traced_away_locked(const struct process *parent, pid_t selector);
static void notify_parent_job_event_tree_locked(struct process *process, int code, int status);
static void process_exit_notify_locked(struct process *process, struct process *parent);
static void process_trace_autoreap_locked(struct process *process, struct process *parent);
static int process_stop_locked(struct process *process, int signo);
static void process_stop_begin_locked(struct process *process, int signo, unsigned continue_sequence);
static void process_stop_notify(void *argument);
static int process_continue_locked(struct process *process, int report_continued);
static void process_exit_cleanup(int thread_status) __attribute__((noreturn));
static unsigned process_kill_others_locked(struct process *process);
static void process_thread_exit_publish_locked(struct process *process, struct thread *thread);
static int process_commit_thread_exit(struct thread *thread, int status);
static bool process_other_thread_lives_locked(const struct process *process, const struct thread *excluded);
static void __attribute__((noreturn)) process_exit_final(int thread_status, int wait_status);
static uint64_t itimer_real_elapsed(struct process *process, uint64_t since, uint64_t now);
static uint64_t itimer_real_nearest(struct process *process, uint64_t now, uint64_t nearest);

/*
 * Tests whether a process belongs to an orphaned process group.
 */
int
process_pgrp_is_orphaned(
	const struct process *process)
{
	unsigned long irq;
	int orphaned;

	/* The kernel process has no group. */
	if (process == NULL || process == &process0)
		return 0;

	/* Samples the flag the group recheck maintains. */
	irq = spin_lock_irqsave(&process_tree_lock);

	orphaned = (process->flags & PROCESS_PGRP_ORPHANED) != 0;

	spin_unlock_irqrestore(&process_tree_lock, irq);

	/* Reports the sampled flag. */
	return orphaned;
}

/*
 * Initializes the kernel process and its idle thread once.
 */
void
process_init(
	void)
{
	/* Initializes only once. */
	if (all_processes != NULL)
		return;

	/* Sets up process0 as a running root process in the kernel space. */
	kern_memset(&process0, 0, sizeof(process0));
	kern_memset(&thread0, 0, sizeof(thread0));
	refcount_init(&process0.refs, 1);
	spin_init(&process0.lock, LOCK_RANK_PROCESS, "process0");
	(void)mutex_init(&process0.resource_lock, LOCK_RANK_PROCESS_RESOURCE,
	    "process0 resource limits");
	waitq_init(&process0.child_waitq, "process0 children");
	waitq_init(&thread0.join_waitq, "thread0 join");
	process0.pid = 0;
	process0.pgrp = 0;
	process0.session = 0;
	process0.umask = 0022U;
	resource_limits_default(&process0.limits);
	process0.cred = cred_alloc_root();
	if (process0.cred == NULL)
		HAL_FATAL("process0 credentials");
	process0.state = PROCESS_RUNNING;
	process0.vmspace = &kernel_vmspace;
	process0.threads = &thread0;
	process0.thread_count = 1;

	/* thread0 is the current task, marked idle. */
	thread0.tid = 0;
	refcount_init(&thread0.refs, 1);
	thread0.proc = &process0;
	thread0.task = hal_task_get_current();
	thread0.state = THREAD_RUNNING;
	thread0.flags = THREAD_FLAG_IDLE;
	thread0.sched.priority = SCHED_PRIORITY_DEFAULT;
	thread0.sched.quantum = SCHED_QUANTUM_TICKS;
	thread0.sched.cpu = 0;
	thread0.sched.last_cpu = 0;
	hal_task_set_private(thread0.task, &thread0);
	all_processes = &process0;
	pid_hash_insert_locked(&process0);
	pid_sorted_insert_locked(&process0);
}

#ifdef KERN_PROCESS_TEST
/*
 * Runs one autoreap claim and commit for a host test.
 */
int
process_test_autoreap_once(
	struct process *process)
{
	int reaped;

	if (!process_autoreap_claim(process))
		return 0;
	reaped = process_autoreap_commit(process);
	return reaped;
}
#endif

/*
 * Starts the kernel reaper thread once.
 */
int
process_reaper_start(
	void)
{
	int error;

	/* Starts only once. */
	if (reaper_thread != NULL)
		return 0;

	/*
	 * The current scheduler uses strict priority queues.  A low-priority
	 * reaper would starve forever while process0 remains runnable.
	 */
	error = kthread_create(process_reaper, NULL, SCHED_PRIORITY_DEFAULT,
			       &reaper_thread);
	if (error == 0) {
		thread_start(reaper_thread);
		vmspace_set_reaper_notify(process_vmspace_reaper_notify,
		    reaper_thread->task);

		/* Lets file objects that fell idle after an early release wake the same reaper. */
		vm_object_set_retire_notify(process_vmspace_reaper_notify,
		    reaper_thread->task);
	}

	/* Reports why the start failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Takes a reference to a process.
 */
void
process_ref(
	struct process *process)
{
	if (process != NULL)
		refcount_get(&process->refs);
}

/*
 * Drops a reference to a process, freeing a dead one with the last.
 */
void
process_release(
	struct process *process)
{
	/* Only the last reference frees. */
	if (process == NULL || !refcount_put(&process->refs))
		return;

	/* A live process must never lose its last reference. */
	if (process == &process0 || process->state != PROCESS_DEAD)
		HAL_FATAL("releasing live process");
	if (process->sandbox != NULL)
		sandbox_free(process->sandbox);
	kern_free(process);
}

/*
 * Reports the parent's PID, or zero without a parent.
 */
pid_t
process_parent_pid(
	struct process *process)
{
	pid_t pid;
	unsigned long irq;

	pid = 0;

	/* Ignores a missing process. */
	if (process == NULL)
		return 0;

	/* Samples the parent under the tree lock. */
	irq = spin_lock_irqsave(&process_tree_lock);

	if (process->parent != NULL)
		pid = process->parent->pid;

	spin_unlock_irqrestore(&process_tree_lock, irq);

	/* Reports the sampled PID. */
	return pid;
}

/*
 * Takes a reference to a process's parent.
 */
struct process *
process_parent_ref(
	struct process *process)
{
	struct process *parent;
	unsigned long irq;

	/* Ignores a missing process. */
	parent = NULL;
	if (process == NULL)
		return NULL;

	/* References the parent under the tree lock. */
	irq = spin_lock_irqsave(&process_tree_lock);

	parent = process->parent;
	if (parent != NULL) {
		/*
		 * The checkpoint deliberately runs while the tree lock still
		 * excludes reparent/reap, proving that the reference is
		 * acquired inside the lifetime barrier rather than after a
		 * bare pointer snapshot.
		 */
		KERN_TEST_CHECKPOINT(KERN_TEST_PROCESS_PARENT_BEFORE_REF, parent);
		process_ref(parent);
	}

	spin_unlock_irqrestore(&process_tree_lock, irq);

	/* Reports the referenced parent, or NULL. */
	return parent;
}

#ifdef KERN_PROCESS_TEST
/*
 * Changes a process's parent for a host test.
 */
void
process_test_reparent(
	struct process *child,
	struct process *parent)
{
	unsigned long irq;

	irq = spin_lock_irqsave(&process_tree_lock);

	child->parent = parent;

	spin_unlock_irqrestore(&process_tree_lock, irq);
}

/*
 * Replaces the process registry for a host test.
 */
void
process_test_set_registry(
	struct process *head)
{
	struct process *process;
	unsigned long irq;
	unsigned index;

	irq = spin_lock_irqsave(&process_tree_lock);

	all_processes = head;
	creating_processes = NULL;

	/* Starts the PID index empty. */
	for (index = 0; index < PROCESS_PID_HASH_SIZE; index++)
		pid_hash[index] = NULL;
	pid_sorted_head = NULL;
	pid_sorted_tail = NULL;

	/* Indexes every process of the new registry as published. */
	for (process = head; process != NULL; process = process->all_next) {
		process->pid_hash_next = NULL;
		process->pid_next = NULL;
		process->pid_prev = NULL;
		pid_hash_insert_locked(process);
		pid_sorted_insert_locked(process);
	}

	spin_unlock_irqrestore(&process_tree_lock, irq);
}
#endif

/*
 * Samples a process's controlling terminal and its generation.
 */
int
process_controlling_tty_snapshot(
	struct process *process,
	struct tty **tty,
	uint64_t *generation)
{
	unsigned long irq;

	/* Rejects a missing process or result. */
	if (process == NULL || tty == NULL || generation == NULL)
		return EINVAL;

	/* Samples both under the tree lock. */
	irq = spin_lock_irqsave(&process_tree_lock);

	*tty = process->controlling_tty;
	*generation = process->controlling_tty_generation;

	spin_unlock_irqrestore(&process_tree_lock, irq);

	/* Reports the snapshot. */
	return 0;
}

/*
 * Tests whether a process's controlling terminal is a given generation
 * of a terminal.
 */
int
process_controlling_tty_matches(
	struct process *process,
	struct tty *tty,
	uint64_t generation)
{
	int matches;
	unsigned long irq;

	/* Rejects a missing process or terminal, or the null generation. */
	if (process == NULL || tty == NULL || generation == 0)
		return 0;

	/* Compares under the tree lock. */
	irq = spin_lock_irqsave(&process_tree_lock);

	matches = process->controlling_tty == tty &&
	    process->controlling_tty_generation == generation;

	spin_unlock_irqrestore(&process_tree_lock, irq);

	/* Reports the comparison. */
	return matches;
}

/*
 * Makes a terminal generation the controlling terminal of a process.
 */
int
process_controlling_tty_attach(
	struct process *process,
	struct tty *tty,
	uint64_t generation)
{
	unsigned long irq;
	int error;

	error = 0;

	/* Rejects a missing process or terminal, or the null generation. */
	if (process == NULL || tty == NULL || generation == 0)
		return EINVAL;

	/*
	 * Exit publishes PROCESS_EXITING while holding this same tree
	 * serializer.  Refuse a late TIOCSCTTY publication after the early
	 * exit detach.
	 */
	irq = spin_lock_irqsave(&process_tree_lock);

	if (process->state == PROCESS_EXITING ||
	    process->state == PROCESS_ZOMBIE ||
	    process->state == PROCESS_DEAD) {
		error = ESRCH;
	} else if (process->controlling_tty != NULL &&
	    (process->controlling_tty != tty ||
	    process->controlling_tty_generation != generation)) {
		error = EBUSY;
	} else {
		process->controlling_tty = tty;
		process->controlling_tty_generation = generation;
	}

	spin_unlock_irqrestore(&process_tree_lock, irq);

	/* Reports why the attach failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Detaches a terminal generation from one process.
 */
void
process_controlling_tty_detach_one(
	struct process *process,
	struct tty *tty,
	uint64_t generation)
{
	unsigned long irq;

	/* Ignores a missing process or terminal, or the null generation. */
	if (process == NULL || tty == NULL || generation == 0)
		return;

	/* Clears the association only when it is still this generation. */
	irq = spin_lock_irqsave(&process_tree_lock);

	if (process->controlling_tty == tty &&
	    process->controlling_tty_generation == generation) {
		process->controlling_tty = NULL;
		process->controlling_tty_generation = 0;
	}

	spin_unlock_irqrestore(&process_tree_lock, irq);
}

/*
 * Detaches a terminal generation from every process of a session.
 */
void
process_controlling_tty_detach_session(
	pid_t session,
	struct tty *tty,
	uint64_t generation)
{
	unsigned long irq;

	/* Ignores a bad session or terminal, or the null generation. */
	if (session <= 0 || tty == NULL || generation == 0)
		return;

	/*
	 * Include unpublished fork children: association inheritance and
	 * detach are one tree-lock domain, so a child can never escape with
	 * an old slot generation while its session is being detached.
	 */
	irq = spin_lock_irqsave(&process_tree_lock);

	detach_tty_from_list_locked(all_processes, session, tty, generation);
	detach_tty_from_list_locked(creating_processes, session, tty, generation);

	spin_unlock_irqrestore(&process_tree_lock, irq);
}

/*
 * Takes a reference to a process's address space.
 */
struct vmspace *
process_vmspace_ref(
	struct process *process)
{
	struct vmspace *vmspace;
	unsigned long irq;

	vmspace = NULL;

	/* Ignores a missing process. */
	if (process == NULL)
		return NULL;

	/*
	 * The published pointer owns a strong reference.  Taking the
	 * additional reference while process->lock is held closes the
	 * exec/exit detach race.
	 */
	irq = spin_lock_irqsave(&process->lock);

	vmspace = process->vmspace;
	if (vmspace != NULL)
		vmspace_ref(vmspace);

	spin_unlock_irqrestore(&process->lock, irq);

	/* Reports the referenced address space, or NULL. */
	return vmspace;
}

/*
 * Brings the credential a thread's system calls use up to its process's.
 */
void
process_cred_sync(
	struct thread *thread)
{
	struct process *process;
	struct ucred *current;
	struct ucred *old;
	unsigned long irq;

	/* Ignores a thread without a process. */
	if (thread == NULL)
		return;
	process = thread->proc;
	if (process == NULL)
		return;

	/*
	 * The thread's reference keeps its credential's memory from being
	 * reused, so the same pointer means the same credential.
	 */
	current = __atomic_load_n(&process->cred, __ATOMIC_ACQUIRE);
	if (current == thread->cred)
		return;

	/* References the process credential under the process lock. */
	irq = spin_lock_irqsave(&process->lock);

	current = process->cred;
	cred_ref(current);

	spin_unlock_irqrestore(&process->lock, irq);

	/* Moves the thread to it and drops the credential it used before. */
	old = thread->cred;
	thread->cred = current;
	cred_release(old);
}

/*
 * Installs an exec's prospective credential and set_id.
 */
struct ucred *
process_cred_commit(
	struct process *process,
	struct ucred *replacement,
	unsigned set_id)
{
	struct ucred *old;
	unsigned long irq;

	/* Rejects a missing operand or the kernel process. */
	if (process == NULL ||
	    replacement == NULL ||
	    process == &process0)
		HAL_FATAL("invalid credential commit");

	/* Publishes the replacement; threads still using the old one hold their own references. */
	irq = spin_lock_irqsave(&process->lock);

	old = process->cred;
	__atomic_store_n(&process->cred, replacement, __ATOMIC_RELEASE);
	process->set_id = set_id;

	spin_unlock_irqrestore(&process->lock, irq);

	/* Hands the process's old reference to the caller. */
	return old;
}

/*
 * Replaces a process's credential built from the one it still has.
 *
 * An exec in progress owns the credential and refuses the replacement.
 */
int
process_cred_replace(
	struct process *process,
	const struct ucred *expected,
	struct ucred *replacement,
	unsigned set_id)
{
	struct ucred *old;
	unsigned long irq;

	/* Rejects a missing operand or the kernel process. */
	if (process == NULL || replacement == NULL || process == &process0)
		return EPERM;

	/*
	 * Once exec has taken ownership of the process image, sibling
	 * credential syscalls must not race the prospective exec credential.
	 * A credential another thread replaced meanwhile makes the caller
	 * build again, so that no change is lost.
	 */
	irq = spin_lock_irqsave(&process->lock);

	/* Refuses while an exec owns the process image. */
	if (process->execing) {
		spin_unlock_irqrestore(&process->lock, irq);
		return EBUSY;
	}

	/* Refuses a replacement built from a credential that is no longer current. */
	if (process->cred != expected) {
		spin_unlock_irqrestore(&process->lock, irq);
		return EAGAIN;
	}

	/*
	 * Publishes the replacement and the identity change together.  A
	 * thread still using the old credential holds its own reference
	 * until its next system call.
	 */
	old = process->cred;
	__atomic_store_n(&process->cred, replacement, __ATOMIC_RELEASE);
	if (set_id)
		process->set_id = 1;

	spin_unlock_irqrestore(&process->lock, irq);

	/* Drops the process's reference to the old credential. */
	cred_release(old);

	/* Succeeded: the replacement is the process's. */
	return 0;
}

/*
 * Counts the processes and threads in the registry.
 */
void
process_resource_count(
	uint64_t *processes,
	uint64_t *threads)
{
	struct process *process;
	uint64_t pc;
	uint64_t tc;
	unsigned long irq;

	pc = 0;
	tc = 0;
	irq = spin_lock_irqsave(&process_tree_lock);

	/* Sums over the published processes. */
	for (process = all_processes; process != NULL; process = process->all_next) {
		pc++;
		tc += process->thread_count;
	}

	spin_unlock_irqrestore(&process_tree_lock, irq);

	if (processes != NULL)
		*processes = pc;
	if (threads != NULL)
		*threads = tc;
}

/*
 * Sums the CPU time of a process's threads, the reaped ones included.
 */
uint64_t
process_cpu_counts_locked(
	const struct process *process)
{
	const struct thread *thread;
	uint64_t counts;
	uint64_t now;

	/* Reads the counter once, for every thread that is running now. */
	now = sched_perf_counter();

	/* Adds the threads still in the process to the reaped ones. */
	counts = process->reaped_cpu_counts;
	for (thread = process->threads; thread != NULL; thread = thread->proc_next)
		counts += cpu_time_read(&thread->sched.cpu_time, now);

	/* Reports the process's time. */
	return counts;
}

/*
 * Reads the CPU time of one thread of a process.
 */
int
process_thread_cpu_counts(
	struct process *process,
	tid_t tid,
	uint64_t *counts)
{
	const struct thread *thread;
	uint64_t now;
	unsigned long irq;

	/* Finds the live thread among the process's, which its lock keeps stable. */
	irq = spin_lock_irqsave(&process->lock);

	for (thread = process->threads; thread != NULL; thread = thread->proc_next) {
		if (thread->tid == tid && thread->state != THREAD_DEAD)
			break;
	}

	/* Reads the time while the thread cannot be reaped. */
	if (thread != NULL) {
		now = sched_perf_counter();
		*counts = cpu_time_read(&thread->sched.cpu_time, now);
	}

	spin_unlock_irqrestore(&process->lock, irq);

	/* Refuses a number no thread of the process has. */
	if (thread == NULL)
		return ESRCH;

	/* Succeeded. */
	return 0;
}

/*
 * Finds a live process by PID and takes a reference.
 */
struct process *
process_find_ref(
	pid_t pid)
{
	struct process *process;
	struct process *result;
	unsigned long irq;

	result = NULL;
	irq = spin_lock_irqsave(&process_tree_lock);

	/* Looks the PID up in the index, which also holds unpublished processes. */
	process = pid_hash_find_locked(pid);
	if (process != NULL &&
	    process->state != PROCESS_NEW &&
	    process->state != PROCESS_DEAD) {
		process_ref(process);
		result = process;
	}

	spin_unlock_irqrestore(&process_tree_lock, irq);

	/* Reports the referenced process, or NULL. */
	return result;
}

/*
 * Finds the live process with the smallest PID above a cursor.
 */
struct process *
process_find_next_ref(
	pid_t after)
{
	struct process *process;
	struct process *cursor;
	struct process *result;
	unsigned long irq;

	result = NULL;
	irq = spin_lock_irqsave(&process_tree_lock);

	/* Finds where the walk by PID resumes. */
	cursor = pid_hash_find_locked(after);
	if (cursor != NULL && cursor->state != PROCESS_NEW) {
		/* The cursor is published, so its successor is next. */
		process = cursor->pid_next;
	} else {
		/* The cursor is gone or unpublished, so scans from the lowest PID. */
		process = pid_sorted_head;
		while (process != NULL && process->pid <= after)
			process = process->pid_next;
	}

	/* Skips the processes that are dead. */
	while (process != NULL && process->state == PROCESS_DEAD)
		process = process->pid_next;

	if (process != NULL) {
		process_ref(process);
		result = process;
	}

	spin_unlock_irqrestore(&process_tree_lock, irq);

	/* Reports the referenced process, or NULL past the end. */
	return result;
}

/*
 * Finds a live thread by TID and takes a reference.
 */
struct thread *
thread_find_ref(
	tid_t tid)
{
	struct process *process;
	struct thread *result;
	unsigned long tree_irq;
	struct thread *thread;
	unsigned long process_irq;

	result = NULL;
	tree_irq = spin_lock_irqsave(&process_tree_lock);

	/* Searches every process's thread list under its lock. */
	for (process = all_processes; process != NULL && result == NULL;
	     process = process->all_next) {
		process_irq = spin_lock_irqsave(&process->lock);
		for (thread = process->threads; thread != NULL;
		     thread = thread->proc_next) {
			if (thread->tid == tid && thread->state != THREAD_DEAD) {
				thread_ref(thread);
				result = thread;
				break;
			}
		}

		spin_unlock_irqrestore(&process->lock, process_irq);
	}

	spin_unlock_irqrestore(&process_tree_lock, tree_irq);

	/* Reports the referenced thread, or NULL. */
	return result;
}

/*
 * Moves a process into a process group of its session.
 *
 * The caller may move itself or a child that has not exec'd, and only
 * into its own group or an existing group of the same session.
 */
int
process_setpgid(
	struct process *caller,
	pid_t pid,
	pid_t pgid)
{
	struct process *target;
	struct process *member;
	unsigned long irq;
	int error;
	pid_t old_pgrp;

	error = 0;

	/* Rejects a missing caller, the kernel process, or negative ids. */
	if (caller == NULL || caller == &process0 || pid < 0 || pgid < 0)
		return EINVAL;
	if (pid == 0)
		target = caller;
	else
		target = process_find_ref(pid);
	if (target == NULL)
		return ESRCH;

	/* The target must be the caller or a child, in the same session. */
	irq = spin_lock_irqsave(&process_tree_lock);

	if (target != caller && target->parent != caller)
		error = ESRCH;
	else if (target != caller && target->did_exec)
		error = EACCES;
	else if (target->session != caller->session ||
	    target->session == target->pid)
		error = EPERM;
	if (error != 0)
		goto out;

	/* A group other than the target's own must already exist in the session. */
	if (pgid == 0)
		pgid = target->pid;
	if (pgid != target->pid) {
		for (member = all_processes; member != NULL;
		     member = member->all_next) {
			if (member->session == caller->session &&
			    member->pgrp == pgid)
				break;
		}

		if (member == NULL)
			error = EPERM;
	}

	/* Moves the target, rechecking both groups for orphaning. */
	if (error == 0) {
		old_pgrp = target->pgrp;
		process_group_recheck_locked(target->session, old_pgrp, 0);
		process_group_recheck_locked(target->session, pgid, 0);

		/*
		 * The target takes over the flag of the group it joins.  The one
		 * it brings tells of the group it leaves, and would make a group
		 * that was orphaned all along look newly orphaned.
		 */
		for (member = all_processes; member != NULL;
		     member = member->all_next) {
			if (member == target ||
			    member->state == PROCESS_DEAD ||
			    member->session != target->session ||
			    member->pgrp != pgid)
				continue;
			target->flags &= ~PROCESS_PGRP_ORPHANED;
			target->flags |= member->flags & PROCESS_PGRP_ORPHANED;
			break;
		}

		/* Joins the group and looks at what that changed. */
		target->pgrp = pgid;
		process_group_recheck_locked(target->session, old_pgrp, 1);
		process_group_recheck_locked(target->session, pgid, 1);
	}

out:

	spin_unlock_irqrestore(&process_tree_lock, irq);

	process_group_deliver_notifications();
	if (target != caller)
		process_release(target);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Makes a process the leader of a new session and process group.
 */
pid_t
process_setsid(
	struct process *process)
{
	struct process *member;
	struct process *parent;
	unsigned long irq;
	pid_t old_session;
	pid_t old_pgrp;

	/* Rejects a missing process or the kernel process. */
	if (process == NULL || process == &process0)
		return -EPERM;

	/* A process group leader cannot start a session. */
	irq = spin_lock_irqsave(&process_tree_lock);

	for (member = all_processes; member != NULL; member = member->all_next) {
		if (member->pgrp == process->pid) {
			spin_unlock_irqrestore(&process_tree_lock, irq);
			return -EPERM;
		}
	}

	/* Moves the process, rechecking the old group for orphaning. */
	process_group_recheck_locked(process->session, process->pgrp, 0);
	old_session = process->session;
	old_pgrp = process->pgrp;
	process->session = process->pid;
	process->pgrp = process->pid;
	process_group_recheck_locked(old_session, old_pgrp, 1);

	/*
	 * The new group holds this process alone and is orphaned.  It is told
	 * when a stop of the process has begun.
	 */
	process_group_recheck_locked(process->session, process->pgrp, 1);

	/*
	 * A parent in another session does not keep a group from being
	 * orphaned, so the group of every child is looked at too.  A traced
	 * process counts as a child of the parent it was taken from.
	 */
	for (member = all_processes; member != NULL; member = member->all_next) {
		parent = member->parent;
		if (member->traced)
			parent = member->trace_parent;
		if (parent == process)
			process_group_recheck_locked(member->session, member->pgrp, 1);
	}

	spin_unlock_irqrestore(&process_tree_lock, irq);

	/* A new session has no controlling terminal. */
	tty_detach_process(process);
	process_group_deliver_notifications();

	/* Reports the new session id. */
	return process->pid;
}

/*
 * Tests whether a session contains a process group.
 */
int
process_pgrp_in_session(
	pid_t session,
	pid_t pgrp)
{
	struct process *member;
	unsigned long irq;
	int found;

	found = 0;

	/* Rejects bad ids. */
	if (session <= 0 || pgrp <= 0)
		return 0;

	/* Searches for a live member of the group in the session. */
	irq = spin_lock_irqsave(&process_tree_lock);

	for (member = all_processes; member != NULL; member = member->all_next) {
		if (member->state != PROCESS_DEAD &&
		    member->session == session &&
		    member->pgrp == pgrp) {
			found = 1;
			break;
		}
	}

	spin_unlock_irqrestore(&process_tree_lock, irq);

	/* Reports the search result. */
	return found;
}

/*
 * Sends a signal to every process of a group.
 */
int
process_signal_pgrp(
	pid_t session,
	pid_t pgrp,
	int signo)
{
	int error;

	/* Reports why the delivery failed. */
	error = process_signal_pgrp_except(session, pgrp, signo, NULL);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Sends a signal to every process of a group the sender's credential may
 * signal, in whatever session the group is.
 *
 * It is for a caller that was handed the group's number and checked it
 * itself, as F_SETOWN does for the owner of asynchronous notification, and
 * that has no process of its own to send as: the permission is the one the
 * credential would have for kill(2), asked of each member.  A member the
 * credential may not signal is skipped.
 */
int
process_signal_pgrp_id(
	pid_t pgrp,
	int signo,
	const struct ucred *sender_cred)
{
	struct process *member;
	pid_t cursor;
	int found;
	int sent;

	cursor = -1;
	found = 0;
	sent = 0;

	/* Rejects a bad group id or an invalid signal. */
	if (pgrp <= 0 || signo <= 0 || signo >= NSIG)
		return EINVAL;

	/* Walks the registry by PID, holding each member while signaling. */
	member = process_find_next_ref(cursor);
	while (member != NULL) {
		cursor = member->pid;
		if (member->state != PROCESS_DEAD && member->pgrp == pgrp) {
			found = 1;

			/* A member the credential may not signal is left alone. */
			if (signal_cred_may_send(sender_cred, member)) {
				(void)signal_send_process(member, signo);
				sent = 1;
			}
		}

		process_release(member);
		member = process_find_next_ref(cursor);
	}

	/* Reports an empty group as ESRCH. */
	if (!found)
		return ESRCH;

	/* Reports a group none of whose members may be signaled. */
	if (!sent)
		return EPERM;

	/* Succeeded: every permitted member was signaled. */
	return 0;
}

/*
 * Sends a signal to every process of a group except one.
 */
int
process_signal_pgrp_except(
	pid_t session,
	pid_t pgrp,
	int signo,
	struct process *excluded)
{
	struct process *member;
	pid_t cursor;
	int found;

	cursor = -1;
	found = 0;

	/* Rejects bad ids or an invalid signal. */
	if (session <= 0 || pgrp <= 0 || signo <= 0 || signo >= NSIG)
		return EINVAL;

	/* Walks the registry by PID, holding each member while signaling. */
	member = process_find_next_ref(cursor);
	while (member != NULL) {
		cursor = member->pid;
		if (member != excluded &&
		    member->state != PROCESS_DEAD &&
		    member->session == session &&
		    member->pgrp == pgrp) {
			(void)signal_send_process(member, signo);
			found = 1;
		}

		process_release(member);
		member = process_find_next_ref(cursor);
	}

	/* Reports an empty group as ESRCH. */
	if (!found)
		return ESRCH;
	return 0;
}

/*
 * Creates an unpublished child of a parent with a reserved PID.
 *
 * The child inherits the parent's umask, nice value, limits, credential,
 * working directory, and job-control identity.  A requested PID must be
 * free; zero takes the next one from the allocator.
 */
int
process_create(
	struct process *parent,
	pid_t requested_pid,
	struct process **result)
{
	struct process *process;
	struct process *candidate;
	unsigned long parent_irq;
	unsigned long tree_irq;
	pid_t assigned;
	int error;
	int collision;
	unsigned closed;

	/* Rejects a missing parent or result, or a negative PID. */
	if (parent == NULL || result == NULL || requested_pid < 0)
		return EINVAL;

	/*
	 * Makes none once the system is going down after init ended.  A call
	 * that passed this look just before the close still makes its process;
	 * the one who closes sends its kill again to reach it.
	 */
	closed = __atomic_load_n(&process_creation_closed, __ATOMIC_ACQUIRE);
	if (closed)
		return EAGAIN;

	/* Allocates the process and its descriptor table. */
	process = kern_calloc(1, sizeof(*process));
	if (process == NULL)
		return ENOMEM;
	refcount_init(&process->refs, 1);
	spin_init(&process->lock, LOCK_RANK_PROCESS, "process");
	(void)mutex_init(&process->resource_lock, LOCK_RANK_PROCESS_RESOURCE,
	    "process resource limits");
	waitq_init(&process->child_waitq, "process children");
	spin_init(&process->vm_teardown_lock, LOCK_RANK_PROCESS_VM_TEARDOWN,
	    "process vm teardown");
	waitq_init(&process->vm_teardown_waitq, "process vm teardown");
	resource_limits_default(&process->limits);
	process->fd = filedesc_create(process);
	if (process->fd == NULL) {
		kern_free(process);
		return ENOMEM;
	}

	/* Inherits the parent's attributes. */
	process->state = PROCESS_NEW;
	process->parent = parent;
	parent_irq = spin_lock_irqsave(&parent->lock);

	process->umask = parent->umask;
	process->nice_value = parent->nice_value;
	process->limits = parent->limits;
	process->cred = parent->cred;
	cred_ref(process->cred);

	spin_unlock_irqrestore(&parent->lock, parent_irq);

	(void)filedesc_set_limit(process->fd,
	    (unsigned)process->limits.values[RLIMIT_NOFILE].current);
	if (parent->cwdi != NULL) {
		error = cwdinfo_clone(parent->cwdi, &process->cwdi);
		if (error != 0) {
			cred_release(process->cred);
			filedesc_destroy(process->fd);
			kern_free(process);
			return error;
		}
	}

	/*
	 * Reserve the PID before returning an unpublished process.  The
	 * creating list closes both requested-PID races and allocator wrap
	 * collisions without exposing half-initialized processes to lookup.
	 */
	tree_irq = spin_lock_irqsave(&process_tree_lock);

	if (requested_pid != 0)
		assigned = requested_pid;
	else
		assigned = next_pid;
	for (;;) {
		/* A PID in use, published or being created, is a collision. */
		collision = assigned <= 0;
		candidate = pid_hash_find_locked(assigned);
		if (candidate != NULL)
			collision = 1;
		if (!collision)
			break;
		if (requested_pid != 0) {
			spin_unlock_irqrestore(&process_tree_lock, tree_irq);
			cred_release(process->cred);
			cwdinfo_release(process->cwdi);
			filedesc_destroy(process->fd);
			kern_free(process);
			return EBUSY;
		}

		if (assigned == INT32_MAX)
			assigned = 1;
		else
			assigned = assigned + 1;
	}

	process->pid = assigned;
	process->generation = next_generation;
	next_generation++;
	pid_hash_insert_locked(process);
	if (assigned == INT32_MAX)
		next_pid = 1;
	else
		next_pid = assigned + 1;

	/* A child of the kernel process leads its own session and group. */
	if (parent == &process0) {
		process->pgrp = process->pid;
		process->session = process->pid;
	} else {
		process->pgrp = parent->pgrp;
		process->session = parent->session;
		process->controlling_tty = parent->controlling_tty;
		process->controlling_tty_generation =
		    parent->controlling_tty_generation;
	}

	process->all_next = creating_processes;
	creating_processes = process;

	spin_unlock_irqrestore(&process_tree_lock, tree_irq);

	*result = process;

	/* Reports the unpublished child. */
	return 0;
}

/*
 * The wait of a parent whose vfork child borrows its address space.  It
 * lives on the parent's kernel stack for as long as the parent waits; a
 * parent that is going to die leaves it first, after taking itself out of
 * the child.
 */
struct process_vfork_wait {
	struct spinlock lock;		/* guards released */
	struct wait_queue waitq;	/* where the parent sleeps */
	int released;			/* the child has execed or ended */
	pid_t child;			/* noted before the child runs, which may end it at once */
	struct process *child_process;	/* reference taken before the child runs, dropped when the parent leaves the wait */
};

/*
 * Ties a vfork child to its parent's wait, holding a reference to the child
 * so that it outlives the wait even if it ends at once.
 */
static void
vfork_wait_bind(
	struct process_vfork_wait *wait,
	struct process *child)
{
	/* The reference, the pid the parent reports, and the child's side. */
	process_ref(child);
	wait->child_process = child;
	wait->child = child->pid;
	child->vfork_wait = wait;
}

/*
 * Takes the wait out of the child, if the child has not taken it yet.
 * Reports nonzero when this call did, so that the child will never touch
 * the wait.
 *
 * The child's vfork_wait is the wait or NULL.  NULL means the child took the
 * wait in the first section of process_vfork_release() and is on its way to
 * set released in the second; the wait is then not taken out and the caller
 * must wait for released.  Finding NULL must not be counted as having taken
 * the wait out: only the call that changes it from the wait to NULL did.
 */
static int
vfork_wait_unhook(
	struct process_vfork_wait *wait)
{
	struct process *child;
	unsigned long irq;
	int unhooked;

	child = wait->child_process;
	irq = spin_lock_irqsave(&child->lock);
	if (child->vfork_wait == wait) {
		child->vfork_wait = NULL;
		unhooked = 1;
	} else {
		unhooked = 0;
	}
	spin_unlock_irqrestore(&child->lock, irq);

	/* Reports whether the child is out of reach of the wait. */
	return unhooked;
}

/*
 * Makes sure the child will not touch the wait before the caller lets it go.
 *
 * A child that already took the wait does not sleep between its two sections,
 * so waiting for it is short (the exec side runs them with interrupts off).
 * The wait is not interruptible: the caller is already bound to die, so there
 * is no reason to leave early.
 */
static void
vfork_wait_detach(
	struct process_vfork_wait *wait)
{
	unsigned long irq;
	uint64_t sequence;

	/* Out of reach: the child will find nothing. */
	if (vfork_wait_unhook(wait))
		return;

	/* The child holds the wait; waits until it has let it go. */
	irq = spin_lock_irqsave(&wait->lock);
	while (!wait->released) {
		sequence = waitq_sequence(&wait->waitq);
		(void)waitq_sleep(&wait->waitq, &wait->lock, sequence, 0, 0);
	}
	spin_unlock_irqrestore(&wait->lock, irq);
}

/*
 * Waits for the child to exec or end, killably.  Reports the child's pid in
 * *result once it no longer uses the address space.
 *
 * A kill or exit of the process leaves the wait, leaves the child, and ends
 * the thread.  A retirement by an exec in a sibling thread leaves the wait
 * and reports EINTR.  Nothing else ends the wait early.
 */
static int
vfork_wait_child(
	struct process_vfork_wait *wait,
	pid_t *result)
{
	enum signal_fatal fatal;
	unsigned long irq;
	uint64_t sequence;
	int error;

	/* Sleeps until the release; a wake without it sleeps again. */
	irq = spin_lock_irqsave(&wait->lock);
	for (;;) {
		if (wait->released)
			break;
		sequence = waitq_sequence(&wait->waitq);
		error = waitq_sleep(&wait->waitq, &wait->lock, sequence, 0,
		    WAITQ_KILLABLE);
		if (error != EINTR || wait->released)
			continue;

		/*
		 * The fatal state may have gone by the time it is looked at
		 * again (a sibling took a process-wide kill first), so it is
		 * decided outside the wait's lock, and the wait goes on when
		 * nothing is fatal.
		 */
		spin_unlock_irqrestore(&wait->lock, irq);
		fatal = signal_fatal_pending(curthread);
		if (fatal != SIGNAL_FATAL_NONE)
			goto leave;
		irq = spin_lock_irqsave(&wait->lock);
	}
	spin_unlock_irqrestore(&wait->lock, irq);

	/* The child no longer uses this address space. */
	process_release(wait->child_process);
	*result = wait->child;
	return 0;

leave:
	/* No lock is held, and interrupts are as the system call had them. */
	vfork_wait_detach(wait);
	process_release(wait->child_process);

	/* A kill ends the thread here; the system call does not return. */
	if (fatal == SIGNAL_FATAL_KILL)
		exit1_signal(SIGKILL);

	/* A retirement: the thread ends at its return to the caller. */
	return EINTR;
}

/*
 * Forks the calling process.
 *
 * The child gets copies of the descriptor table and address space, a
 * forked task and thread, and the parent's signal state, and is
 * published running.
 */
int
process_fork(
	struct process *parent,
	struct process **result)
{
	int error;

	/* A copy of the address space. */
	error = fork_process(parent, result, NULL);

	/* Reports the child or the failure. */
	return error;
}

/*
 * Forks the calling process into a child that borrows the caller's
 * address space until it execs or ends; the calling thread waits until
 * then (vfork).  The child gets a copy of the descriptor table, as fork
 * gives it.  Reports the child's pid once it no longer uses the address
 * space; the child itself may be gone by then (autoreaped).
 *
 * A kill or exit of the process leaves the wait, takes the thread out of the
 * child, and ends the thread without returning.  An exec in a sibling thread
 * that retires the caller makes this return EINTR.  The child is not killed.
 */
int
process_vfork(
	struct process *parent,
	pid_t *result)
{
	struct process_vfork_wait wait;
	struct process *child;
	int error;

	/* The wait the child ends. */
	spin_init(&wait.lock, LOCK_RANK_PROCESS, "vfork wait");
	waitq_init(&wait.waitq, "vfork wait");
	wait.released = 0;
	wait.child_process = NULL;

	/* The child, sharing the address space. */
	error = fork_process(parent, &child, &wait);
	if (error != 0)
		return error;

	/*
	 * Waits until the child execs or ends: until then it runs on this
	 * process's memory, and this thread's stack is where the child's exec
	 * or end finds this wait.
	 */
	error = vfork_wait_child(&wait, result);

	/* Reports the child's pid or the interruption. */
	return error;
}

/*
 * Ends a vfork child's borrowing of its parent's address space: the
 * child has execed, or ends.  The parent's waiting thread goes on.  Does
 * nothing when the parent has left the wait already.
 *
 * The two sections below must not sleep or take a lock between them: a
 * parent that finds the wait taken waits for the second section to finish.
 */
void
process_vfork_release(
	struct process *process)
{
	struct process_vfork_wait *wait;
	unsigned long irq;

	/* Takes the wait once, whichever of exec and the end comes first. */
	irq = spin_lock_irqsave(&process->lock);

	/* A NULL left behind makes the other of the two find nothing. */
	wait = process->vfork_wait;
	process->vfork_wait = NULL;

	/* Leaves the process's lock. */
	spin_unlock_irqrestore(&process->lock, irq);

	/* A process that is no vfork child, or was released already, has nothing to end. */
	if (wait == NULL)
		return;

	KERN_TEST_CHECKPOINT(KERN_TEST_VFORK_RELEASE_TAKEN, process);

	/*
	 * Releases the parent.  It may return as soon as the lock is let go,
	 * and the wait lives on its stack, so nothing here touches the wait
	 * after that.
	 */
	irq = spin_lock_irqsave(&wait->lock);

	/* released tells the parent's loop that the child no longer uses its memory. */
	wait->released = 1;
	waitq_wake_all(&wait->waitq);

	/* Leaves the wait's lock, after which the wait may be gone. */
	spin_unlock_irqrestore(&wait->lock, irq);
}

/*
 * Makes the child of fork or vfork.  Without a vfork wait the child
 * gets a copy of the address space; with one it shares the parent's
 * until process_vfork_release().  A vfork child is tied to the wait, with
 * a reference the parent holds, just before it can run.
 */
static int
fork_process(
	struct process *parent,
	struct process **result,
	struct process_vfork_wait *vfork_wait)
{
	struct process *child;
	struct filedesc *files;
	struct thread *thread;
	hal_task_t task;
	int error;

	/* Nothing is made yet, so the cleanup has nothing to free. */
	child = NULL;
	files = NULL;
	task = NULL;

	/* Only the calling user process with an address space can fork. */
	if (parent == NULL ||
	    parent == &process0 ||
	    result == NULL ||
	    parent != curthread->proc ||
	    parent->vmspace == NULL ||
	    parent->fd == NULL)
		return EINVAL;

	/* Creates the child and copies the descriptors and address space. */
	error = process_create(parent, 0, &child);
	if (error != 0)
		return error;
	error = filedesc_clone(parent->fd, child, &files);
	if (error != 0)
		goto fail;
	filedesc_destroy(child->fd);
	child->fd = files;
	files = NULL;

	/*
	 * A vfork child borrows the parent's address space, holding a
	 * reference; a fork child gets a copy.
	 */
	if (vfork_wait != NULL) {
		vmspace_ref(parent->vmspace);
		vmspace_borrow_begin(parent->vmspace);
		child->vmspace = parent->vmspace;
		child->vfork_borrowing = 1;
	} else {
		error = vmspace_fork(parent->vmspace, &child->vmspace);
		if (error != 0)
			goto fail;
	}

	/* The copied stack still holds the auxiliary vector where it was. */
	child->auxv_address = parent->auxv_address;
	child->auxv_size = parent->auxv_size;

	/* A process that changed its identity has a child that did too. */
	child->set_id = parent->set_id;

	/* The child runs the same program until it execs, so it has its name. */
	kern_memcpy(child->command, parent->command, sizeof(child->command));
	kern_memcpy(child->command_initial, parent->command_initial,
	    sizeof(child->command_initial));
	kern_memcpy(child->arguments, parent->arguments, sizeof(child->arguments));
	kern_memcpy(child->exec_path, parent->exec_path, sizeof(child->exec_path));

	/* Forks the task and thread, then publishes and starts the child. */
	task = vm_task_fork_current(child->vmspace->space, 0);
	if (task == NULL) {
		error = EAGAIN;
		goto fail;
	}

	/*
	 * Forks the calling thread into the task.  The call owns the task from
	 * here, and has already destroyed it when it fails.
	 */
	error = thread_fork(child, task, &thread);
	task = NULL;
	if (error != 0)
		goto fail;

	/* Nothing fails past here, so the tie to the wait is not undone. */
	if (vfork_wait != NULL)
		vfork_wait_bind(vfork_wait, child);

	/*
	 * A forked child's thread is a copy of the calling thread, and its
	 * thread control block sits at the same place in the child's address
	 * space, so it inherits the registered list.  A vfork child borrows
	 * the parent's address space, so it must not: its end would otherwise
	 * mark the parent's mutexes.
	 */
	if (vfork_wait == NULL)
		thread->robust_head = curthread->robust_head;
	signal_fork(child, parent, thread, curthread);
	process_publish(child);
	thread_start(thread);
	*result = child;

	/* Reports the running child. */
	return 0;

fail:
	if (task != NULL)
		hal_task_destroy(task);
	filedesc_destroy(files);

	/* A child that never ran gives back what it borrowed. */
	if (child->vfork_borrowing) {
		child->vfork_borrowing = 0;
		vmspace_borrow_end(child->vmspace);
	}
	process_free_mem(child);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Publishes a created process in the registry and its parent's children.
 */
void
process_publish(
	struct process *process)
{
	struct process **link;
	unsigned long irq;

	/* Ignores anything but a new process. */
	if (process == NULL ||
	    process == &process0 ||
	    process->state != PROCESS_NEW)
		return;

	/* Moves the process from the creating list to the registry. */
	irq = spin_lock_irqsave(&process_tree_lock);

	link = &creating_processes;
	while (*link != NULL && *link != process)
		link = &(*link)->all_next;
	if (*link != process) {
		spin_unlock_irqrestore(&process_tree_lock, irq);
		return;
	}

	*link = process->all_next;
	process->all_next = all_processes;
	all_processes = process;
	pid_sorted_insert_locked(process);
	process->sibling = process->parent->children;
	process->parent->children = process;
	process->state = PROCESS_RUNNING;
	process_group_recheck_locked(process->session, process->pgrp, 0);
	waitq_wake_all(&process->parent->child_waitq);

	spin_unlock_irqrestore(&process_tree_lock, irq);

	process_group_deliver_notifications();
}

/*
 * Gives the kernel process the boot working directory.
 */
void
process_attach_boot_cwd(
	struct cwdinfo *cwd)
{
	process0.cwdi = cwd;
}

/*
 * Frees a process that has no threads left, removing it from the tree.
 *
 * The removal from the registry and the parent's children is the reap
 * commit that a waiter sleeping on a reserved zombie waits for.
 */
void
process_free_mem(
	struct process *process)
{
	struct process **link;
	struct process **child_link;
	unsigned long tree_irq;
	unsigned long process_irq;
	struct vmspace *vmspace;
	struct filedesc *fd;
	struct ucred *cred;
	struct cwdinfo *cwdi;
	pid_t old_session;
	pid_t old_pgrp;

	/* Ignores a missing process, the kernel process, or the caller's own. */
	if (process == NULL ||
	    process == &process0 ||
	    (curthread != NULL && process == curthread->proc))
		return;

	/* Takes the resources out of a process without threads. */
	tty_detach_process(process);
	process_irq = spin_lock_irqsave(&process->lock);

	if (process->thread_count != 0) {
		spin_unlock_irqrestore(&process->lock, process_irq);
		return;
	}

	vmspace = process->vmspace;
	fd = process->fd;
	cred = process->cred;
	cwdi = process->cwdi;
	process->vmspace = NULL;
	process->fd = NULL;
	__atomic_store_n(&process->cred, NULL, __ATOMIC_RELEASE);
	process->cwdi = NULL;

	spin_unlock_irqrestore(&process->lock, process_irq);

	process_timer_cleanup(process);

	/* Unlinks the process from the registry, or the creating list. */
	tree_irq = spin_lock_irqsave(&process_tree_lock);

	old_session = process->session;
	old_pgrp = process->pgrp;
	process_group_recheck_locked(old_session, old_pgrp, 0);
	if (process->children != NULL)
		HAL_FATAL("freeing process with children");
	link = &all_processes;
	while (*link != NULL && *link != process)
		link = &(*link)->all_next;
	pid_hash_remove_locked(process);
	if (*link == process) {
		*link = process->all_next;
		pid_sorted_remove_locked(process);
	} else {
		link = &creating_processes;
		while (*link != NULL && *link != process)
			link = &(*link)->all_next;
		if (*link == process)
			*link = process->all_next;
	}

	/* Unlinks it from the parent's children and wakes the waiters. */
	if (process->parent != NULL) {
		child_link = &process->parent->children;
		while (*child_link != NULL && *child_link != process)
			child_link = &(*child_link)->sibling;
		if (*child_link == process) {
			*child_link = process->sibling;

			/*
			 * A waiter which skipped this reserved zombie must rescan
			 * now that removal, rather than reservation release, is
			 * the reap commit.
			 */
			child_waiters_wake(process->parent);
		}
	}

	/* A dead process is never signalled, so its mark leaves the pending count. */
	if ((process->flags & PROCESS_PGRP_NOTIFY) != 0) {
		process->flags &= ~PROCESS_PGRP_NOTIFY;
		pgrp_notify_pending--;
	}

	process->state = PROCESS_DEAD;
	process_group_recheck_locked(old_session, old_pgrp, 1);

	spin_unlock_irqrestore(&process_tree_lock, tree_irq);

	process_group_deliver_notifications();

	/* Releases the resources and the registry's reference. */
	if (vmspace != NULL)
		vmspace_put(vmspace);
	filedesc_destroy(fd);
	cred_release(cred);
	cwdinfo_release(cwdi);
	process_release(process);
}

/*
 * Selects a child with a pending wait event and reserves it.
 *
 * The selector is a PID, -1 for any child, 0 for the caller's group, or
 * the negated group id.  A child that a tracer holds is waited for, with
 * nothing to report until it comes back.  The reserved event must be
 * committed or aborted.  Reports the child's PID, zero with WNOHANG, or a
 * negated error.
 */
PROCESS_EXT pid_t
process_wait_select_mask(
	struct process *parent,
	pid_t selector,
	int options,
	unsigned event_mask,
	struct process_wait_event *event)
{
	unsigned long irq;
	struct process *child;
	int matched;
	uint64_t sequence;
	int error;
	unsigned wait_flags;

	/* Rejects anything but the calling process with a valid request. */
	if (parent == NULL ||
	    parent != curthread->proc ||
	    selector == INT32_MIN ||
	    event == NULL ||
	    (options & ~(WNOHANG | PROCESS_WAIT_CANCELABLE)) != 0 ||
	    event_mask == 0 ||
	    (event_mask & ~(PROCESS_WAIT_EVENT_EXITED |
	    PROCESS_WAIT_EVENT_STOPPED | PROCESS_WAIT_EVENT_CONTINUED)) != 0)
		return -EINVAL;
	kern_memset(event, 0, sizeof(*event));
	event->no_hang = (options & WNOHANG) != 0;

	/* A signal ends the sleep; so does a cancellation if the caller asked. */
	wait_flags = WAITQ_INTERRUPTIBLE;
	if ((options & PROCESS_WAIT_CANCELABLE) != 0)
		wait_flags |= WAITQ_CANCELABLE;

	/* Scans the children, sleeping between scans unless WNOHANG. */
	irq = spin_lock_irqsave(&process_tree_lock);

	for (;;) {
		matched = 0;
		for (child = parent->children; child != NULL; child = child->sibling) {
			if (!wait_selector_matches(child, selector, parent->pgrp))
				continue;
			matched = 1;
			if (child->wait_reserved != PROCESS_WAIT_NONE)
				continue;
			/*
			 * A stop is reported when the caller asked for stops --
			 * or, for a child this caller is tracing, always: the
			 * one thing a tracer waits for is its subject stopping,
			 * and software that traces is written against that.
			 */
			if (((event_mask & PROCESS_WAIT_EVENT_STOPPED) != 0 ||
			    child->traced) && child->wait_stopped) {
				event->kind = PROCESS_WAIT_STOPPED;
				event->status = child->wait_status;
				goto reserve;
			}

			if ((event_mask & PROCESS_WAIT_EVENT_CONTINUED) != 0 &&
			    child->wait_continued) {
				event->kind = PROCESS_WAIT_CONTINUED;
				event->status = 0xffff;
				goto reserve;
			}

			if ((event_mask & PROCESS_WAIT_EVENT_EXITED) != 0 &&
			    child->state == PROCESS_ZOMBIE &&
			    (child->flags & PROCESS_AUTOREAP) == 0) {
				event->kind = PROCESS_WAIT_EXITED;
				event->status = child->exit_status;
				goto reserve;
			}

			continue;
reserve:
			/* Reserves the event so another waiter cannot take it. */
			child->wait_reserved = event->kind;
			process_ref(child);
			event->parent = parent;
			event->child = child;
			event->pid = child->pid;
			event->uid = process_real_uid(child);
			spin_unlock_irqrestore(&process_tree_lock, irq);
			return event->pid;
		}

		/* A child a tracer took is still to be waited for: it comes back. */
		if (!matched)
			matched = process_wait_traced_away_locked(parent, selector);

		if (!matched) {
			spin_unlock_irqrestore(&process_tree_lock, irq);
			return -ECHILD;
		}

		if ((options & WNOHANG) != 0) {
			spin_unlock_irqrestore(&process_tree_lock, irq);
			return 0;
		}

		sequence = waitq_sequence(&parent->child_waitq);
		error = waitq_sleep(&parent->child_waitq,
		    &process_tree_lock, sequence, 0, wait_flags);
		if (error != EINTR)
			continue;
		spin_unlock_irqrestore(&process_tree_lock, irq);
		return -EINTR;
	}
}

/*
 * Commits a reserved wait event, reaping an exited child.
 *
 * The exited child's CPU time is charged to the parent's children
 * counters before it is freed.  A process the caller traced away from its
 * parent is not reaped: it goes back to that parent, which reaps it.  A
 * stop or a continue that the caller picked before a tracer took the process
 * is still reported.
 */
PROCESS_EXT int
process_wait_commit(
	struct process_wait_event *event)
{

	/* Commits the event without reporting what the child spent. */
	return process_wait_commit_usage(event, NULL, NULL);
}

/*
 * Commits a reserved wait event, as process_wait_commit() does, and reports
 * the CPU time of the child together with that of the children it waited
 * for itself.  For an exited child it is the time charged to the parent's
 * children counters, read after the child's threads were reaped, so nothing
 * it ran can still be added; for a stopped or continued child, and for one
 * handed back to the parent it was traced away from, it is what it had spent
 * until now.  An output pointer may be NULL; on failure the outputs are left
 * alone.
 */
PROCESS_EXT int
process_wait_commit_usage(
	struct process_wait_event *event,
	uint64_t *user_ticks,
	uint64_t *system_ticks)
{
	struct process *child;
	unsigned long irq;
	int error;
	int reap;
	int returned;
	int taken;
	uint64_t child_ticks;
	uint64_t child_user_ticks;
	uint64_t child_system_ticks;

	error = 0;
	reap = 0;
	returned = 0;
	child_user_ticks = 0;
	child_system_ticks = 0;

	/* Rejects an empty event. */
	if (event == NULL ||
	    event->parent == NULL ||
	    event->child == NULL ||
	    event->kind == PROCESS_WAIT_NONE)
		return EINVAL;

	/* The reservation must still be this event's. */
	irq = spin_lock_irqsave(&process_tree_lock);

	child = event->child;

	/*
	 * A tracer that attached after the caller picked a stop or a continue
	 * has the process now.  The caller, the parent it was taken from,
	 * reports what it picked, and nothing of the process is changed: what
	 * it holds is the tracer's to consume.
	 */
	taken = 0;
	if (event->kind != PROCESS_WAIT_EXITED &&
	    child->parent != event->parent &&
	    child->trace_parent == event->parent)
		taken = 1;

	/* Otherwise the reservation must still be this event's. */
	if (taken == 0 &&
	    (child->parent != event->parent ||
	     child->pid != event->pid ||
	     child->wait_reserved != event->kind)) {
		error = ECHILD;
		goto out;
	}

	/* A stop or continue is consumed; an exit is reaped below. */
	if (event->kind == PROCESS_WAIT_STOPPED) {
		if (taken == 0) {
			child->wait_stopped = 0;
			child->wait_reserved = PROCESS_WAIT_NONE;
		}
	} else if (event->kind == PROCESS_WAIT_CONTINUED) {
		if (taken == 0) {
			child->wait_continued = 0;
			child->wait_reserved = PROCESS_WAIT_NONE;
		}
	} else {
		/*
		 * Detached threads may self-reap immediately after scheduler
		 * retirement, leaving a fully valid zombie with an empty thread
		 * list.
		 */
		if (child->state != PROCESS_ZOMBIE) {
			error = ECHILD;
			goto out;
		}

		/*
		 * A process the caller traced away from its parent goes back
		 * to it, to be reaped and charged there.
		 */
		returned = process_trace_return_dead_locked(child);
		if (returned == 0) {
			reap = 1;
			goto out;
		}
	}

	/* The other waiters of the caller look again, at what they can still wait for. */
	if (taken == 0)
		child_waiters_wake(event->parent);

	/* A child that is not reaped here reports what it spent so far. */
	child_user_ticks =
	    atomic_u64_load_acquire(&child->user_ticks) +
	    atomic_u64_load_acquire(&child->child_user_ticks);
	child_system_ticks =
	    atomic_u64_load_acquire(&child->system_ticks) +
	    atomic_u64_load_acquire(&child->child_system_ticks);
out:

	spin_unlock_irqrestore(&process_tree_lock, irq);

	/*
	 * Keep PROCESS_WAIT_EXITED reserved until process_free_mem() removes
	 * the child from both the registry and the parent's list.  A second
	 * waiter therefore sleeps instead of committing the same zombie.
	 */
	if (error == 0 && reap) {
		KERN_TEST_CHECKPOINT(KERN_TEST_PROCESS_WAIT_REAP_RESERVED, child);
		error = process_reap_threads(child);
		if (error == 0) {
			child_ticks =
			    atomic_u64_load_acquire(&child->cpu_ticks) +
			    atomic_u64_load_acquire(&child->child_cpu_ticks);
			child_user_ticks =
			    atomic_u64_load_acquire(&child->user_ticks) +
			    atomic_u64_load_acquire(&child->child_user_ticks);
			child_system_ticks =
			    atomic_u64_load_acquire(&child->system_ticks) +
			    atomic_u64_load_acquire(&child->child_system_ticks);
			(void)atomic_u64_fetch_add_relaxed(
			    &event->parent->child_cpu_ticks, child_ticks);
			(void)atomic_u64_fetch_add_relaxed(
			    &event->parent->child_user_ticks, child_user_ticks);
			(void)atomic_u64_fetch_add_relaxed(
			    &event->parent->child_system_ticks, child_system_ticks);
			process_free_mem(child);

			/*
			 * The child's address space went to the reaper when
			 * its last thread ended.  The pending mark was set in
			 * the step that made the child a zombie, so it is seen
			 * here.  When the space is still queued it is destroyed
			 * here, in the parent's own context, and a parent that
			 * reaps a child and starts the next one finds the
			 * child's memory already given back; when the reaper has
			 * it already, or it is not queued yet, this waits until
			 * its commit and pages are back.
			 *
			 * A wait that must not block (WNOHANG) does neither: the
			 * parent may be a program that serves others from one
			 * loop, and the destruction can take long (it closes the
			 * devices the child mapped).  The reaper destroys the
			 * space and gives the memory back in its own context.
			 */
			if (!event->no_hang)
				process_wait_vm_commit(child);
		}
	}

	/* Drops the event's reference on success. */
	if (error == 0) {
		process_release(child);
		kern_memset(event, 0, sizeof(*event));
		if (user_ticks != NULL)
			*user_ticks = child_user_ticks;
		if (system_ticks != NULL)
			*system_ticks = child_system_ticks;
	}

	/* Reports why the commit failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Abandons a reserved wait event, making it available again.
 */
PROCESS_EXT void
process_wait_abort(
	struct process_wait_event *event)
{
	unsigned long irq;
	struct process *child;

	/* Ignores an empty event. */
	if (event == NULL || event->child == NULL || event->parent == NULL)
		return;

	/* Releases the reservation when it is still this event's. */
	child = event->child;
	irq = spin_lock_irqsave(&process_tree_lock);

	if (child->parent == event->parent &&
	    child->wait_reserved == event->kind) {
		child->wait_reserved = PROCESS_WAIT_NONE;
		child_waiters_wake(event->parent);
	}

	spin_unlock_irqrestore(&process_tree_lock, irq);

	process_release(child);
	kern_memset(event, 0, sizeof(*event));
}

/*
 * Waits for a child in one step, as waitpid() does.
 */
PROCESS_EXT pid_t
process_waitpid(
	struct process *parent,
	pid_t selector,
	int *status,
	int options)
{
	struct process_wait_event event;
	pid_t pid;
	int error;

	/* Selects and reserves an event. */
	pid = process_wait_select(parent, selector, options, &event);
	if (pid <= 0)
		return pid;
	if (status != NULL)
		*status = event.status;

	/* Commits it, abandoning it on failure. */
	error = process_wait_commit(&event);
	if (error != 0) {
		process_wait_abort(&event);
		return -error;
	}

	/* Reports the child's PID. */
	return pid;
}

/*
 * Holds the calling thread in the stop of its process at a safe point.
 *
 * A stop for a stop signal is begun by process_stop_for_signal(); this
 * function joins a stop under way, and begins one only when signo is not
 * zero.  The thread that completes the generation publishes the stopped
 * state and notifies the parent.  Every thread sleeps until
 * process_continue(), except one that exec retires: it leaves without
 * ending the stop, which the thread that execs takes on its way back to user
 * mode.
 */
void
process_stop_current(
	int signo)
{
	struct process *process;
	unsigned long process_irq;

	if (curthread != NULL)
		process = curthread->proc;
	else
		process = NULL;

	/* Ignores a missing process or the kernel process. */
	if (process == NULL || process == &process0)
		return;

	/* Stops, and comes back when the stop has ended. */
	process_irq = spin_lock_irqsave(&process->lock);

	(void)process_stop_locked(process, signo);

	spin_unlock_irqrestore(&process->lock, process_irq);
}

/*
 * Begins the stop of the calling thread's process for a stop signal the thread
 * took, unless the signal is to be dropped, and joins the stop under way.
 *
 * continue_sequence is what process_continue_sequence() reported before the
 * thread took the signal.  The start is decided and made under the tree lock,
 * so that what orphans a group either is seen here or sees the stop; the wait
 * for the stop is made without that lock.
 */
void
process_stop_for_signal(
	int signo,
	unsigned continue_sequence)
{
	struct process *process;
	unsigned long tree_irq;
	unsigned long process_irq;
	int kill_pending;
	int start;

	if (curthread != NULL)
		process = curthread->proc;
	else
		process = NULL;

	/* Ignores a missing process or the kernel process. */
	if (process == NULL || process == &process0)
		return;

	/* Decides and begins the stop in one step with what could forbid it. */
	tree_irq = spin_lock_irqsave(&process_tree_lock);
	process_irq = spin_lock_irqsave(&process->lock);

	kill_pending = signal_kill_pending_locked(curthread);
	if (kill_pending) {
		/* A process that is about to die starts no stop. */
		start = 0;
	} else if (curthread->trace_attach_taken) {
		/*
		 * The SIGSTOP of an attach stops the process for its tracer
		 * alone, whatever else came since: it starts no stop once the
		 * tracer has let go.
		 */
		curthread->trace_attach_taken = 0;
		start = 0;
		if (process->traced)
			start = 1;
	} else if (process->continue_sequence != continue_sequence) {
		/* A SIGCONT came after the signal was taken, so it ended this stop. */
		start = 0;
	} else if (signo != SIGSTOP &&
	    (process->flags & PROCESS_PGRP_ORPHANED) != 0) {
		/* No one is left to continue an orphaned group. */
		start = 0;
	} else {
		/* Nothing forbids the stop. */
		start = 1;
	}

	/* Begins the stop, unless one is under way or the process is not running. */
	if (start &&
	    !process->stop_requested &&
	    process->state == PROCESS_RUNNING)
		process_stop_begin_locked(process, signo, continue_sequence);

	/*
	 * A stop under way that a SIGCONT is about to end goes on as the stop of
	 * this signal, which came after that SIGCONT.
	 */
	if (start && process->continue_sequence == continue_sequence)
		process->stop_continue_sequence = continue_sequence;

	spin_unlock_irqrestore(&process->lock, process_irq);
	spin_unlock_irqrestore(&process_tree_lock, tree_irq);

	/* Joins the stop, whoever began it; a kill ends it here. */
	process_stop_current(0);
}

/*
 * Reports how many SIGCONTs have been sent to a process, for a later
 * process_stop_for_signal() to compare.
 */
unsigned
process_continue_sequence(
	const struct process *process)
{
	unsigned sequence;

	sequence = atomic_raw_load_acquire(&process->continue_sequence);

	/* Reports the count. */
	return sequence;
}

/*
 * Starts a stop generation, counts its targets and interrupts the other
 * threads.  continue_sequence is the count of SIGCONTs when the signal of the
 * stop was taken.  The caller holds the process lock, and no stop is under way.
 */
static void
process_stop_begin_locked(
	struct process *process,
	int signo,
	unsigned continue_sequence)
{
	struct thread *member;

	process->stop_generation++;
	if (process->stop_generation == 0)
		process->stop_generation++;
	process->stop_requested = 1;
	process->stop_signo = signo;
	process->stop_continue_sequence = continue_sequence;
	process->stop_target_count = 0;
	process->stop_ack_count = 0;

	/* Counts the threads that are to stop. */
	for (member = process->threads; member != NULL;
	     member = member->proc_next) {
		if (!member->exit_committed &&
		    member->state != THREAD_EXITING &&
		    member->state != THREAD_ZOMBIE &&
		    member->state != THREAD_REAPING &&
		    member->state != THREAD_DEAD)
			process->stop_target_count++;
	}

	/* Interrupts the other threads, so that they arrive. */
	for (member = process->threads; member != NULL;
	     member = member->proc_next) {
		if (member != curthread &&
		    !member->exit_committed &&
		    member->state != THREAD_EXITING &&
		    member->state != THREAD_ZOMBIE &&
		    member->state != THREAD_REAPING &&
		    member->state != THREAD_DEAD)
			sched_interrupt(member);
	}
}

/*
 * Stops the calling thread's process as process_stop_current() says.  The
 * caller holds the process lock, and holds it again when the stop has ended.
 * Reports whether what a tracer that let go had set on this thread was taken
 * back on the way.
 */
static int
process_stop_locked(
	struct process *process,
	int signo)
{
	struct process_stop_notification notification;
	int notify;
	int withdrawn;
	int taken_back;

	notify = 0;
	taken_back = 0;

	/*
	 * A thread with a kill pending neither starts nor joins a stop, and
	 * ends any stop under way: the process is about to die, and a stop
	 * begun after the sender's continue would never be woken.
	 */
	if (signal_kill_pending_locked(curthread)) {
		(void)process_continue_locked(process, 0);
		return 0;
	}

	/*
	 * The SIGSTOP of an attach stops the process for its tracer alone.
	 * When that tracer has let go since the thread took the signal, the
	 * thread joins a stop under way but starts none.  A caller that is
	 * only joining an open stop (signo zero) keeps the mark for the
	 * signal it still holds.
	 */
	if (signo != 0 && curthread->trace_attach_taken) {
		curthread->trace_attach_taken = 0;
		if (!process->traced)
			signo = 0;
	}

	/* The first arrival starts the generation, unless there is none to start. */
	if (!process->stop_requested) {
		if (signo == 0 || process->state != PROCESS_RUNNING)
			return 0;

		process_stop_begin_locked(process, signo,
		    process->continue_sequence);
	}

	/*
	 * Re-evaluate after every wake.  A target may retire before reaching
	 * its safe point; thread_sched_retired() then shrinks the generation
	 * target and wakes an acknowledged waiter to finish the transition.
	 */
	while (process->stop_requested) {
		/* A kill seen after a wake ends the stop. */
		if (signal_kill_pending_locked(curthread)) {
			(void)process_continue_locked(process, 0);
			break;
		}

		/*
		 * A thread that exec retires leaves the stop without ending
		 * it: the stop stays for the threads that remain, and the
		 * thread that execs takes it on its way back to user mode.
		 */
		if (curthread->terminate_requested)
			break;

		/*
		 * Acknowledges the generation in force, once per thread.  A
		 * newer generation can have begun while this thread slept in
		 * an older one, and it counts this thread as a target.
		 */
		if (curthread->stop_generation != process->stop_generation) {
			curthread->stop_generation = process->stop_generation;

			/*
			 * A tracer that let go may still have settings on this
			 * thread.  They are taken back before the thread
			 * counts: the stop is published only when every thread
			 * has, so none of the next tracer's settings is taken.
			 */
			withdrawn = process_trace_withdraw_current_locked();
			if (withdrawn != 0)
				taken_back = 1;
			process->stop_ack_count++;
		}

		if (process->state == PROCESS_RUNNING &&
		    process->stop_ack_count == process->stop_target_count) {
			process->state = PROCESS_STOPPED;
			process->wait_status =
			    ((process->stop_signo & 0xff) << 8) | 0x7f;
			process->wait_stopped = 1;
			process->wait_continued = 0;
			notify = 1;

			/*
			 * A traced process that stops without one of its
			 * threads going through process_trace_stop() (a
			 * stop signal taken at the return of an interrupted
			 * call, for one) still has to tell its tracer which
			 * thread to continue and why it stopped; without it
			 * a request naming the stop finds no thread.  A stop
			 * a trace stop joined already carries its own record
			 * and keeps it.
			 */
			if (process->traced && !process->trace_stopped) {
				process->trace_thread = curthread->tid;
				process->trace_stop_kind = PTRACE_STOP_SIGNAL;
				process->trace_signal = -1;
				kern_memset(&process->trace_siginfo, 0,
				    sizeof(process->trace_siginfo));
				process->trace_siginfo.si_signo =
				    process->stop_signo;
			}
		}

		if (notify) {
			notify = 0;

			/*
			 * sched_sleep_locked_notify() calls process_stop_notify()
			 * synchronously, so this stack-backed argument remains
			 * valid for the complete callback and is never retained.
			 */
			notification.process = process;
			notification.generation = process->stop_generation;
			notification.signo = process->stop_signo;
			sched_sleep_locked_notify(0, &process->lock,
			    process_stop_notify, &notification);
		} else {
			sched_sleep_locked(0, &process->lock);
		}
	}

	/*
	 * The stop has ended, but a tracer's request that began in it may
	 * still be reading or writing this process.  Every thread waits for
	 * it here, a killed one too: past this point the process could exec
	 * or end under the request.  The request never waits for a stopped
	 * thread, so this wait ends with it.
	 */
	while (process->trace_requests != 0)
		sched_sleep_locked(0, &process->lock);

	/* A tracer let go while the thread was held here, or in the stop. */
	withdrawn = process_trace_withdraw_current_locked();
	if (withdrawn != 0)
		taken_back = 1;

	/* Succeeded: the stop is over for this thread. */
	return taken_back;
}

/*
 * Tests whether a thread's process has a stop pending.
 */
int
process_stop_requested(
	const struct thread *thread)
{
	if (thread == NULL)
		return 0;
	if (thread->proc == NULL)
		return 0;
	if (atomic_raw_load_acquire(&thread->proc->stop_requested) == 0)
		return 0;
	return 1;
}

/*
 * Cancels a stop and wakes the sleeping threads; the caller holds
 * process->lock.  A caller passing a nonzero report_continued also holds
 * the process tree lock, so that the notification is ordered after the stop.
 * Reports whether the process had been stopped.
 */
static int
process_continue_locked(
	struct process *process,
	int report_continued)
{
	struct thread *thread;
	int continued;

	continued = 0;

	if (process->stop_requested || process->state == PROCESS_STOPPED) {
		continued = process->state == PROCESS_STOPPED;
		process->stop_requested = 0;
		process->state = PROCESS_RUNNING;
		process->wait_stopped = 0;
		process->stop_target_count = 0;
		process->stop_ack_count = 0;
		if (report_continued && continued)
			process->wait_continued = 1;

		/*
		 * The stop a thread recorded for its tracer ends here.  The
		 * answer goes to that thread now, as the process's record is
		 * free for the next stop, of any thread, from here on.
		 */
		if (process->trace_stopped)
			process_trace_answer_locked(process);

		/*
		 * A tracer's request writes a thread's registers while it
		 * sleeps.  The end of the last request wakes it instead.
		 */
		if (process->trace_requests != 0)
			return continued;

		/* Wakes the threads out of the stop. */
		for (thread = process->threads; thread != NULL;
		     thread = thread->proc_next) {
			if (thread->state == THREAD_SLEEPING)
				sched_wakeup(thread);
		}
	}

	return continued;
}

/*
 * Resumes a stopped or stopping process.
 *
 * Reports whether the process was actually stopped; a resumed stop is
 * reported to the parent when asked.  Only the sender of a SIGCONT asks, once
 * it has let go of the lock under which it counted the signal: a stop whose
 * signal was taken in between came after the SIGCONT, and stays.
 */
int
process_continue(
	struct process *process,
	int report_continued)
{
	unsigned long process_irq;
	unsigned long tree_irq;
	int continued;

	continued = 0;

	/* Ignores a missing process or the kernel process. */
	if (process == NULL || process == &process0)
		return 0;

	/* Cancels the stop, unless it is newer than every SIGCONT, and wakes the sleeping threads. */
	tree_irq = spin_lock_irqsave(&process_tree_lock);
	process_irq = spin_lock_irqsave(&process->lock);

	if (!report_continued ||
	    process->stop_continue_sequence != process->continue_sequence)
		continued = process_continue_locked(process, report_continued);

	spin_unlock_irqrestore(&process->lock, process_irq);

	/* Notifies the parent under the tree lock, ordered after the stop. */
	if (continued && report_continued)
		notify_parent_job_event_tree_locked(process, CLD_CONTINUED, SIGCONT);

	spin_unlock_irqrestore(&process_tree_lock, tree_irq);

	/* Reports whether the process had been stopped. */
	return continued;
}

/*
 * Reads an interval timer consistently.
 */
int
process_itimer_get(
	struct process *process,
	int which,
	uint64_t *remaining,
	uint64_t *interval)
{
	unsigned before;
	unsigned after;

	/* Rejects a missing process or result, or an unknown timer. */
	if (process == NULL ||
	    which < 0 ||
	    which >= 3 ||
	    remaining == NULL ||
	    interval == NULL)
		return EINVAL;

	/* Retries until the sequence is even and unchanged around the read. */
	do {
		before = atomic_raw_load_acquire(
		    &process->itimer_sequence[which]);
		if ((before & 1U) != 0)
			continue;
		*remaining = atomic_u64_load_acquire(
		    &process->itimer_remaining[which]);
		*interval = atomic_u64_load_acquire(
		    &process->itimer_interval[which]);
		after = atomic_raw_load_acquire(
		    &process->itimer_sequence[which]);
	} while (before != after || (after & 1U) != 0);

	/* Reports the consistent values. */
	return 0;
}

/*
 * Sets an interval timer, reporting the old values.
 */
int
process_itimer_set(
	struct process *process,
	int which,
	uint64_t remaining,
	uint64_t interval,
	uint64_t *old_remaining,
	uint64_t *old_interval)
{
	unsigned sequence;
	uint64_t now;
	bool enabled;

	/* Rejects a missing process or an unknown timer. */
	if (process == NULL || which < 0 || which >= 3)
		return EINVAL;

	/* Takes the sequence lock by making it odd. */
	enabled = hal_irq_disable();
	for (;;) {
		sequence = atomic_raw_load_acquire(
		    &process->itimer_sequence[which]);
		if ((sequence & 1U) != 0)
			continue;
		if (atomic_raw_compare_exchange(
		    &process->itimer_sequence[which], &sequence, sequence + 1U))
			break;
	}

	/* Swaps the values and releases the sequence. */
	if (old_remaining != NULL)
		*old_remaining = atomic_u64_load_acquire(
		    &process->itimer_remaining[which]);
	if (old_interval != NULL)
		*old_interval = atomic_u64_load_acquire(
		    &process->itimer_interval[which]);
	now = clock_ticks_ceil();
	atomic_u64_store_release(&process->itimer_interval[which], interval);
	atomic_u64_store_release(&process->itimer_remaining[which], remaining);
	if (which == 0)
		atomic_u64_store_release(&process->itimer_real_armed, now);
	atomic_raw_store_release(&process->itimer_sequence[which], sequence + 2U);
	if (enabled)
		hal_irq_enable();

	/* CPU 0, whose tick counts ITIMER_REAL down from when it was set, looks at it in time. */
	if (which == 0 && remaining != 0U && remaining <= UINT64_MAX - now)
		kern_clock_timer_armed(now + remaining);

	/* Reports the set timer. */
	return 0;
}

/*
 * Counts the ticks that passed against an interval timer, reporting its
 * expiry.  Ticks past the expiry count against the reloaded interval, so
 * a timer late by part of its period keeps its phase.
 */
int
process_itimer_tick(
	struct process *process,
	int which,
	uint64_t elapsed)
{
	uint64_t remaining;
	uint64_t interval;
	uint64_t left;
	uint64_t over;
	unsigned sequence;

	/* Ignores a missing process or an unknown timer. */
	if (process == NULL || which < 0 || which >= 3)
		return 0;

	/*
	 * A timer tick is accounting, not a best-effort notification.
	 * Serialize with setitimer() and ticks arriving on other CPUs until
	 * this exact tick owns the sequence; returning on an odd/CAS conflict
	 * loses CPU time.
	 */
	for (;;) {
		sequence = atomic_raw_load_acquire(
		    &process->itimer_sequence[which]);
		if ((sequence & 1U) != 0) {
			KERN_TEST_CHECKPOINT(KERN_TEST_ITIMER_TICK_RETRY, process);
			continue;
		}

		if (atomic_raw_compare_exchange(&process->itimer_sequence[which],
		    &sequence, sequence + 1U))
			break;
		KERN_TEST_CHECKPOINT(KERN_TEST_ITIMER_TICK_RETRY, process);
	}

	KERN_TEST_CHECKPOINT(KERN_TEST_ITIMER_TICK_LOCKED, process);

	/* Counts down, reloading the interval on expiry. */
	remaining = atomic_u64_load_acquire(&process->itimer_remaining[which]);
	interval = atomic_u64_load_acquire(&process->itimer_interval[which]);
	left = remaining;
	if (remaining != 0U && elapsed < remaining) {
		left = remaining - elapsed;
	} else if (remaining != 0U) {
		/* Expired: the ticks past it are taken from the next interval. */
		over = elapsed - remaining;
		left = 0U;
		if (interval != 0U)
			left = interval - over % interval;
	}

	/* Publishes the new remaining count when it changed. */
	if (left != remaining)
		atomic_u64_store_release(&process->itimer_remaining[which], left);

	atomic_raw_store_release(&process->itimer_sequence[which], sequence + 2U);

	/* Reports whether these ticks expired the timer. */
	if (remaining == 0U || elapsed < remaining)
		return 0;
	return 1;
}

/*
 * Counts the ticks since the last call against the real-time interval
 * timer of every process, raising SIGALRM on expiry, and reports the
 * nearest expiry still to come in ticks, or UINT64_MAX.  Only CPU 0's
 * tick calls it, with the time now.
 */
uint64_t
process_itimer_real_tick_all(
	uint64_t now)
{
	struct process *armed[PROCESS_ITIMER_REAL_BATCH];
	struct process *process;
	struct signal_info info;
	unsigned long irq;
	uint64_t remaining;
	uint64_t since;
	uint64_t elapsed;
	uint64_t nearest;
	unsigned count;
	unsigned index;
	int overflow;
	int expired;
	pid_t cursor;

	cursor = -1;
	count = 0;
	overflow = 0;
	nearest = UINT64_MAX;
	kern_memset(&info, 0, sizeof(info));
	info.code = SI_TIMER;

	/* The last pass; each timer counts the ticks since then, or since it was set. */
	since = itimer_real_last;
	itimer_real_last = now;

	/*
	 * Collects the processes whose real timer is armed in one pass.
	 *
	 * This runs on every tick, and almost no process arms the timer, so
	 * the common tick reads each process once and takes no reference.  A
	 * timer armed while the pass runs is counted from the next tick.
	 */
	irq = spin_lock_irqsave(&process_tree_lock);
	for (process = all_processes; process != NULL; process = process->all_next) {
		if (process == &process0 || process->state == PROCESS_DEAD)
			continue;
		remaining = atomic_u64_load_acquire(&process->itimer_remaining[0]);
		if (remaining == 0)
			continue;

		/* Leaves a crowded tick to the ordered walk below. */
		if (count == PROCESS_ITIMER_REAL_BATCH) {
			overflow = 1;
			break;
		}

		/* Keeps the process until its tick is counted. */
		process_ref(process);
		armed[count] = process;
		count++;
	}

	/* Lets fork and exit at the registry again. */
	spin_unlock_irqrestore(&process_tree_lock, irq);

	/*
	 * Holds a process reference, not the global tree lock, while queuing
	 * the signal.  Delivery can wake a remote CPU and must not extend the
	 * process registry critical section on every timer tick.
	 */
	if (!overflow) {
		for (index = 0; index < count; index++) {
			process = armed[index];
			expired = 0;
			if (process->state != PROCESS_DEAD) {
				elapsed = itimer_real_elapsed(process, since, now);
				expired = process_itimer_tick(process, 0, elapsed);
			}
			if (expired)
				(void)signal_send_process_info(process, SIGALRM, &info);
			nearest = itimer_real_nearest(process, now, nearest);
			process_release(process);
		}

		/* Reports the nearest expiry. */
		return nearest;
	}

	/* Drops the batch and ticks every process in PID order instead. */
	for (index = 0; index < count; index++)
		process_release(armed[index]);
	process = process_find_next_ref(cursor);
	while (process != NULL) {
		cursor = process->pid;
		expired = 0;
		if (process != &process0 &&
		    process->state != PROCESS_DEAD) {
			elapsed = itimer_real_elapsed(process, since, now);
			expired = process_itimer_tick(process, 0, elapsed);
		}
		if (expired)
			(void)signal_send_process_info(process, SIGALRM, &info);
		if (process != &process0)
			nearest = itimer_real_nearest(process, now, nearest);
		process_release(process);
		process = process_find_next_ref(cursor);
	}

	/* Reports the nearest expiry. */
	return nearest;
}

/*
 * Reports the ticks a process's real-time timer counts at a pass: those
 * since the last pass, or since the timer was set when that is later, so
 * that a timer set between two passes does not expire early.
 */
static uint64_t
itimer_real_elapsed(
	struct process *process,
	uint64_t since,
	uint64_t now)
{
	uint64_t armed;

	/* From the later of the two. */
	armed = atomic_u64_load_acquire(&process->itimer_real_armed);
	if (armed > since)
		since = armed;
	if (now <= since)
		return 0U;

	/* Succeeded: the ticks between. */
	return now - since;
}

/* Lowers nearest to a process's real-time timer expiry, in ticks from now. */
static uint64_t
itimer_real_nearest(
	struct process *process,
	uint64_t now,
	uint64_t nearest)
{
	uint64_t remaining;

	/* An unarmed timer, or a later one, leaves it. */
	remaining = atomic_u64_load_acquire(&process->itimer_remaining[0]);
	if (remaining == 0U || remaining > UINT64_MAX - now)
		return nearest;
	if (now + remaining >= nearest)
		return nearest;

	/* Succeeded: this one is nearer. */
	return now + remaining;
}

/*
 * Selects a child wait event for the events waitpid() options request.
 */
PROCESS_EXT pid_t
process_wait_select(
	struct process *parent,
	pid_t selector,
	int options,
	struct process_wait_event *event)
{
	unsigned mask;
	pid_t pid;

	/* Maps the options to the event mask. */
	mask = PROCESS_WAIT_EVENT_EXITED;
	if ((options & WUNTRACED) != 0)
		mask |= PROCESS_WAIT_EVENT_STOPPED;
	if ((options & WCONTINUED) != 0)
		mask |= PROCESS_WAIT_EVENT_CONTINUED;
	pid = process_wait_select_mask(parent, selector,
	    options & (WNOHANG | PROCESS_WAIT_CANCELABLE), mask, event);

	/* Reports the selection. */
	return pid;
}

/*
 * Runs when the address space of an exited process has been destroyed: its
 * commit and pages are back.  It runs in the context that destroyed the
 * space, with no lock held (see struct vmspace); the process's own lock does
 * not guard anything it takes.
 */
static void
process_vm_teardown_done(
	void *argument)
{
	struct process *process;
	unsigned long irq;

	process = argument;

	/* The waiters see the flag clear, and the lock orders it against their sleep. */
	irq = spin_lock_irqsave(&process->vm_teardown_lock);

	atomic_store_release(&process->vm_teardown_pending, 0U);
	waitq_wake_all(&process->vm_teardown_waitq);

	spin_unlock_irqrestore(&process->vm_teardown_lock, irq);

	/* Drops the reference taken for the hook; the process may go with it. */
	process_release(process);
}

/*
 * Says that a wait for an address space has gone long, and where the reaper
 * and the teardowns are.  The caller holds no lock.
 */
static void
process_wait_vm_report(
	struct process *process)
{
	struct vmspace_reap_report report;
	uintptr_t reaper_pc;
	const char *reaper_name;

	kern_memset(&report, 0, sizeof(report));
	vmspace_reap_report(&report);
	reaper_pc = 0;
	reaper_name = "";
	if (reaper_thread != NULL) {
		reaper_pc = reaper_thread->wait_pc;
		reaper_name = reaper_thread->wait_name;
	}
	kern_logf("kern: wait: the address space of pid %ld is not yet destroyed after %u s; still waiting (reaper sleeps at %llx on \"%s\"; queued %u, destroying %u, stage %u, region %llx)\n",
	    (long)process->pid, PROCESS_VM_TEARDOWN_REPORT_MS / 1000U,
	    (unsigned long long)reaper_pc, reaper_name, report.queued,
	    report.destroying, report.stage,
	    (unsigned long long)report.region_start);
}

/*
 * Waits until the address space of an exited child is destroyed.  The
 * caller holds a reference to the child.
 *
 * The sleep ends when the calling thread is killed or retired.  The child is
 * reaped by then and its status is not to be lost, so the wait gives up the
 * guarantee and returns: the child's memory is given back all the same, a
 * little later.  A wait that has gone on for a long time says so once.
 *
 * The space may reach the reaper's queue after the wait began (its last
 * holder let go late), and a reaper that is held up in another destruction
 * does not take it.  So each wakeup, and each time the report interval runs
 * out, the wait asks for its own child's space again and destroys it here.
 */
static PROCESS_EXT void
process_wait_vm_teardown(
	struct process *process)
{
	unsigned long irq;
	uint64_t deadline;
	uint64_t sequence;
	int error;
	int reported;

	reported = 0;
	deadline = sched_ticks() + kern_ms_to_ticks(PROCESS_VM_TEARDOWN_REPORT_MS);

	irq = spin_lock_irqsave(&process->vm_teardown_lock);
	while (atomic_load_acquire(&process->vm_teardown_pending) != 0U) {
		sequence = waitq_sequence(&process->vm_teardown_waitq);
		error = waitq_sleep(&process->vm_teardown_waitq,
		    &process->vm_teardown_lock, sequence, deadline,
		    WAITQ_KILLABLE);

		/* Killed: the wait reports the child without the guarantee. */
		if (error == EINTR)
			break;
		spin_unlock_irqrestore(&process->vm_teardown_lock, irq);

		/* Long: says so once, and goes on waiting for another interval. */
		if (error == ETIMEDOUT) {
			deadline = sched_ticks() +
			    kern_ms_to_ticks(PROCESS_VM_TEARDOWN_REPORT_MS);
			if (!reported) {
				reported = 1;
				process_wait_vm_report(process);
			}
		}

		/* Takes the child's space off the queue when it came there late. */
		if (atomic_load_acquire(&process->vm_teardown_pending) != 0U)
			(void)vmspace_reap_owned(process_vm_teardown_done,
			    process);
		irq = spin_lock_irqsave(&process->vm_teardown_lock);
	}
	spin_unlock_irqrestore(&process->vm_teardown_lock, irq);
}

/*
 * Brings a reaped child's address space to its end before wait reports it.
 *
 * The space is taken off the reaper's queue and destroyed here when it is
 * queued; otherwise the reaper, or whoever holds the last reference, has it
 * and this waits for that.
 */
static PROCESS_EXT void
process_wait_vm_commit(
	struct process *process)
{
	if (atomic_load_acquire(&process->vm_teardown_pending) == 0U)
		return;
	(void)vmspace_reap_owned(process_vm_teardown_done, process);
	process_wait_vm_teardown(process);
}

/*
 * Finishes a process whose last thread the scheduler retired.
 *
 * The exiting process becomes a zombie, drops its address space, and
 * notifies its parent with SIGCHLD or the reaper when it is autoreaped.
 */
void
process_thread_retired(
	struct thread *thread)
{
	struct process *process;
	struct process *parent;
	struct thread *member;
	struct vmspace *dead_vmspace;
	unsigned long irq;
	unsigned long process_irq;
	int autoreap;
	int borrowing;
	int final_cleanup;
	int last;

	/* Starts assuming this is the last thread and nothing to notify. */
	borrowing = 0;
	parent = NULL;
	dead_vmspace = NULL;
	autoreap = 0;
	final_cleanup = 0;
	last = 1;

	/* Ignores a thread without a process. */
	if (thread == NULL)
		return;
	process = thread->proc;
	if (process == NULL)
		return;

	/* The last retiring thread of an exiting process makes it a zombie. */
	irq = spin_lock_irqsave(&process_tree_lock);
	process_irq = spin_lock_irqsave(&process->lock);

	for (member = process->threads; member != NULL; member = member->proc_next) {
		if (member->state != THREAD_ZOMBIE &&
		    member->state != THREAD_REAPING &&
		    member->state != THREAD_DEAD) {
			last = 0;
			break;
		}
	}

	if (last && process != &process0 && process->state == PROCESS_EXITING) {
		process->state = PROCESS_ZOMBIE;
		final_cleanup = 1;
		parent = process->parent;
		if (parent != NULL)
			process_ref(parent);
		autoreap = (process->flags & PROCESS_AUTOREAP) != 0;

		/*
		 * No task can enter this address space again, so the zombie
		 * keeps only what wait reports.  A parent asleep in wait may be
		 * waiting for another child and not reap this one for a long
		 * time; keeping the space until then would pin every page and
		 * swap slot of a killed process.  The reaper frees it instead.
		 */
		dead_vmspace = process->vmspace;
		process->vmspace = NULL;

		/*
		 * The parent sees the zombie only under the tree lock, so the
		 * mark and the hook are in place before it can.  A vfork child
		 * that never execed only borrowed its parent's space, and a
		 * space that has borrowers is destroyed by the last of them, at
		 * a time no one here controls: neither has a hook, and the
		 * wait for them has nothing to wait for.
		 */
		borrowing = process->vfork_borrowing;
		if (dead_vmspace != NULL && dead_vmspace != &kernel_vmspace &&
		    !borrowing && !vmspace_is_borrowed(dead_vmspace)) {
			atomic_store_release(&process->vm_teardown_pending, 1U);
			process_ref(process);
			vmspace_set_teardown_hook(dead_vmspace,
			    process_vm_teardown_done, process);
		}

		/*
		 * A vfork child that never execed stops being a borrower
		 * before its lender is let go: the lender's own end, which
		 * may follow at once, must not see a borrower that is gone.
		 */
		if (borrowing && dead_vmspace != NULL)
			vmspace_borrow_end(dead_vmspace);
	}

	spin_unlock_irqrestore(&process->lock, process_irq);

	/*
	 * The parent's wait finds the zombie under the tree lock, so the
	 * SIGCHLD is made pending before that lock is released, and only then
	 * are the waiters woken: a parent whose wait reports the exit already
	 * has the signal pending when it unblocks it.
	 */
	if (final_cleanup)
		process_exit_notify_locked(process, parent);

	spin_unlock_irqrestore(&process_tree_lock, irq);

	/* A vfork child that ends gives its parent's address space back. */
	if (final_cleanup)
		process_vfork_release(process);

	/*
	 * Exit performs an early teardown before terminating sibling threads.
	 * This final idempotent pass closes any device/timer admission which
	 * was already in flight at that point; the retired hook's process
	 * reference protects the object across both calls.
	 */
	if (final_cleanup) {
		process_timer_cleanup(process);
		tty_detach_process(process);
	}

	/* vmspace destruction may enter VFS and is performed by the reaper. */
	if (dead_vmspace != NULL && dead_vmspace != &kernel_vmspace)
		vmspace_put_deferred(dead_vmspace);

	if (parent != NULL)
		process_release(parent);
	if (autoreap)
		process_reaper_notify();
}

/*
 * Exits the calling thread, and the process when it was the last one.
 */
void
process_exit_if_last_thread(
	int status)
{
	struct thread *thread;
	int owner;

	/* Ignores a thread without a user process. */
	thread = curthread;
	if (thread == NULL || thread->proc == NULL || thread->proc == &process0)
		return;

	/* The thread that commits the process exit performs the cleanup. */
	owner = process_commit_thread_exit(thread, status);
	if (owner)
		process_exit_cleanup(status);
}

/*
 * Tells whether init ends with the calling thread.
 *
 * It does when the calling thread belongs to process 1, and process 1 is
 * exiting already or every other thread of it has committed its exit.
 * Thread context, no lock held.
 */
bool
process_ends_init(
	void)
{
	struct thread *thread;
	struct process *process;
	unsigned long irq;
	bool others;
	bool ends;

	/* Only a thread of init can end it. */
	thread = curthread;
	if (thread == NULL ||
	    thread->proc == NULL ||
	    thread->proc->pid != 1)
		return false;

	/* Reads init's state and its other threads under its lock. */
	process = thread->proc;
	ends = false;
	irq = spin_lock_irqsave(&process->lock);

	if (process->state == PROCESS_EXITING) {
		/* Another thread owns the exit already. */
		ends = true;
	} else {
		/* This thread is the last one that has yet to commit its exit. */
		others = process_other_thread_lives_locked(process, thread);
		if (!others)
			ends = true;
	}

	spin_unlock_irqrestore(&process->lock, irq);

	/* Succeeded: reports whether init ends with this thread. */
	return ends;
}

/*
 * Refuses every new process from now on.
 *
 * process_create() returns EAGAIN after this.  It is never undone, and kernel
 * threads are still made.
 */
void
process_creation_close(
	void)
{
	/* Publishes the close to every CPU that creates a process. */
	__atomic_store_n(&process_creation_closed, 1U, __ATOMIC_RELEASE);
}

/*
 * Kills the calling process's other threads again and counts those not ended.
 *
 * Only a process that is exiting may call it.  Thread context, no lock held.
 */
unsigned
process_exit_kill_threads(
	void)
{
	struct process *process;
	unsigned long irq;
	unsigned remaining;

	process = curthread->proc;

	/* Kills and counts the other threads under the process lock. */
	irq = spin_lock_irqsave(&process->lock);

	remaining = process_kill_others_locked(process);

	spin_unlock_irqrestore(&process->lock, irq);

	/* Reports how many other threads have yet to end. */
	return remaining;
}

#ifdef KERN_PROCESS_TEST
/*
 * Commits a thread exit for a host test.
 */
int
process_test_commit_thread_exit(
	struct thread *thread,
	int status)
{
	int owner;

	owner = process_commit_thread_exit(thread, status);
	return owner;
}
#endif

/*
 * Exits the calling process with an exit status.
 */
void
exit1(
	int status)
{
	process_exit_final(status, (status & 0xff) << 8);
}

/*
 * Exits the calling process as killed by a signal.
 */
void
exit1_signal(
	int signo)
{
	process_exit_final(128 + signo, signo & 0x7f);
}

/* Recomputes a process group's orphaned flag; the caller holds the tree lock. */
static void
process_group_recheck_locked(
	pid_t session,
	pid_t pgrp,
	int notify)
{
	struct process *member;
	int have_member;
	int was_orphaned;
	int orphaned;
	int stopped;
	unsigned stop_begun;
	struct process *parent;

	have_member = 0;
	was_orphaned = 1;
	orphaned = 1;
	stopped = 0;

	/* Ignores a bad group. */
	if (pgrp <= 0)
		return;

	/* A group is orphaned when no member's parent is in another group of the session. */
	for (member = all_processes; member != NULL; member = member->all_next) {
		if (member->state == PROCESS_DEAD ||
		    member->session != session ||
		    member->pgrp != pgrp)
			continue;
		have_member = 1;
		if ((member->flags & PROCESS_PGRP_ORPHANED) == 0)
			was_orphaned = 0;

		/*
		 * A stop under a tracer is the tracer's, not one of the job.
		 * A stop that has only begun counts: a stop for a signal begins
		 * under the tree lock, so one begun before this look is counted
		 * here, and one begun after it sees the group flag published
		 * below.
		 */
		stop_begun = atomic_raw_load_acquire(&member->stop_requested);
		if (!member->traced &&
		    (member->state == PROCESS_STOPPED || stop_begun != 0))
			stopped = 1;

		/* A tracer is a parent for the wait only: the one a traced process was taken from still counts. */
		parent = member->parent;
		if (member->traced)
			parent = member->trace_parent;
		if (parent != NULL &&
		    parent != &process0 &&
		    parent->session == session &&
		    parent->pgrp != pgrp)
			orphaned = 0;
	}

	if (!have_member)
		return;

	/* Publishes the flag, marking a newly orphaned stopped group for SIGHUP. */
	for (member = all_processes; member != NULL; member = member->all_next) {
		if (member->state == PROCESS_DEAD ||
		    member->session != session ||
		    member->pgrp != pgrp)
			continue;
		if (orphaned)
			member->flags |= PROCESS_PGRP_ORPHANED;
		else
			member->flags &= ~PROCESS_PGRP_ORPHANED;
		if (notify && !was_orphaned && orphaned && stopped &&
		    (member->flags & PROCESS_PGRP_NOTIFY) == 0) {
			/* The count lets the delivery pass know there is work. */
			member->flags |= PROCESS_PGRP_NOTIFY;
			pgrp_notify_pending++;
		}
	}
}

/* Sends SIGHUP and SIGCONT to every process marked by an orphaning recheck. */
static void
process_group_deliver_notifications(
	void)
{
	struct process *process;
	pid_t cursor;
	unsigned long irq;
	unsigned pending;
	int notify;

	cursor = -1;

	/* Skips the table walk when no process is marked, the usual case. */
	irq = spin_lock_irqsave(&process_tree_lock);
	pending = pgrp_notify_pending;
	spin_unlock_irqrestore(&process_tree_lock, irq);
	if (pending == 0)
		return;

	/* Takes each mark under the tree lock and signals outside it. */
	process = process_find_next_ref(cursor);
	while (process != NULL) {
		cursor = process->pid;
		irq = spin_lock_irqsave(&process_tree_lock);
		notify = (process->flags & PROCESS_PGRP_NOTIFY) != 0;
		process->flags &= ~PROCESS_PGRP_NOTIFY;
		if (notify)
			pgrp_notify_pending--;
		spin_unlock_irqrestore(&process_tree_lock, irq);

		/* Signals the process whose mark was taken. */
		if (notify) {
			(void)signal_send_process(process, SIGHUP);
			(void)signal_send_process(process, SIGCONT);
		}

		process_release(process);
		process = process_find_next_ref(cursor);
	}
}

/* Wakes the waiters on a parent's children. */
static PROCESS_EXT void
child_waiters_wake(
	struct process *parent)
{
	if (parent != NULL)
		waitq_wake_all(&parent->child_waitq);
}

/* Wakes the reaper task; the scheduler latch closes its scan-to-sleep window. */
static void
process_vmspace_reaper_notify(
	void *argument)
{
	hal_task_t task;

	task = argument;

	/*
	 * sched_notify_task() is a retained notification: if the reaper has
	 * not entered sched_wait_task() yet, notify_pending closes that
	 * handoff.
	 */
	sched_notify_task(task);
}

/* Wakes the reaper thread when it exists. */
static void
process_reaper_notify(
	void)
{
	if (reaper_thread != NULL)
		process_vmspace_reaper_notify(reaper_thread->task);
}

/* Gives an exiting process's children to init, or to process0 without one. */
static PROCESS_EXT void
reparent_children(
	struct process *process)
{
	struct process *adopter;
	struct process *init_adopter;
	struct process *child;
	int wake_reaper;
	int woke_process0;
	pid_t child_session;
	pid_t child_pgrp;

	wake_reaper = 0;
	woke_process0 = 0;
	init_adopter = NULL;

	/* Moves each child, choosing its adopter per child and rechecking its group. */
	child = process->children;
	while (child != NULL) {
		adopter = process_adopter_for_locked(process, child);
		child_session = child->session;
		child_pgrp = child->pgrp;
		process_group_recheck_locked(child_session, child_pgrp, 0);
		process->children = child->sibling;
		child->parent = adopter;
		child->sibling = adopter->children;
		adopter->children = child;
		if (adopter == &process0) {
			woke_process0 = 1;
			child->flags |= PROCESS_AUTOREAP;
			if (child->state == PROCESS_ZOMBIE)
				wake_reaper = 1;
		} else {
			init_adopter = adopter;
		}
		process_group_recheck_locked(child_session, child_pgrp, 1);
		child = process->children;
	}

	if (init_adopter != NULL)
		child_waiters_wake(init_adopter);
	if (woke_process0)
		child_waiters_wake(&process0);
	if (wake_reaper)
		process_reaper_notify();
}

/* Picks who takes over from an exiting process: init, or process0 without one; the caller holds the tree lock. */
static struct process *
process_adopter_locked(
	const struct process *process)
{
	struct process *candidate;

	/*
	 * PID 1 is the userspace child reaper.  Falling back to process0 is
	 * only necessary while init itself is exiting or before it has been
	 * spawned.
	 */
	for (candidate = all_processes; candidate != NULL;
	     candidate = candidate->all_next) {
		if (candidate != process &&
		    candidate->pid == 1 &&
		    candidate->state != PROCESS_EXITING &&
		    candidate->state != PROCESS_ZOMBIE &&
		    candidate->state != PROCESS_DEAD)
			return candidate;
	}

	/* Without one the kernel process takes over. */
	return &process0;
}

/* Picks who takes CHILD over from PROCESS, falling back to process0 if it would be CHILD itself. */
static struct process *
process_adopter_for_locked(
	const struct process *process,
	const struct process *child)
{
	struct process *adopter;

	adopter = process_adopter_locked(process);
	if (adopter == child)
		return &process0;

	return adopter;
}

/* Joins every thread of a zombie; claim and commit share waitpid()'s EXITED reservation. */
static int
process_reap_threads(
	struct process *process)
{
	struct thread *thread;
	unsigned long irq;
	int error;

	/*
	 * Detached self-reap removes the list entry under process->lock.
	 * Acquire the reference in that same domain so the scan cannot race
	 * the final unlink/free between loading process->threads and
	 * thread_ref().
	 */
	for (;;) {
		irq = spin_lock_irqsave(&process->lock);

		thread = process->threads;
		if (thread != NULL)
			thread_ref(thread);

		spin_unlock_irqrestore(&process->lock, irq);

		/* Every thread has been reaped. */
		if (thread == NULL)
			return 0;

		/* Reaps the first thread still linked. */
		error = thread_wait(thread, NULL);

		/*
		 * EBUSY means another reaper claimed the thread first: a
		 * detached thread reaping itself in its retirement hook, which
		 * runs after the zombie was already published to this waiter.
		 * That reaper unlinks the thread in a moment, so the scan waits
		 * for it rather than handing waitpid() an errno it never
		 * reports.
		 */
		if (error == EBUSY) {
			process_reap_wait_other(process, thread);
			error = 0;
		}

		/* Drops the scan's reference; the reaper dropped the creator's. */
		thread_release(thread);

		/* Reports a thread that could not be reaped at all. */
		if (error != 0)
			return error;
	}
}

/* Waits until another reaper has unlinked a thread, or left it a zombie again. */
static void
process_reap_wait_other(
	struct process *process,
	struct thread *thread)
{
	unsigned long irq;
	unsigned state;
	uint64_t sequence;

	/*
	 * The joiner's wait queue is woken both when the thread becomes a
	 * zombie and when its reaper marks it dead, so the sleep ends at
	 * whichever comes.  The caller's reference keeps the queue alive
	 * after the reaper drops the creator's.  The sleep is not
	 * interruptible because the other reaper never blocks before the
	 * unlink.
	 */
	irq = spin_lock_irqsave(&process->lock);

	for (;;) {
		state = atomic_raw_load_acquire((volatile unsigned *)&thread->state);

		/* The other reaper has unlinked it. */
		if (state == THREAD_DEAD)
			break;

		/* It is claimable again, and the scan retries the claim. */
		if (state == THREAD_ZOMBIE)
			break;

		/* Sleeps until the reaper or the retirement publishes a change. */
		sequence = waitq_sequence(&thread->join_waitq);
		(void)waitq_sleep(&thread->join_waitq, &process->lock, sequence, 0, 0);
	}

	spin_unlock_irqrestore(&process->lock, irq);
}

/* Reserves an autoreaped zombie for the reaper, as waitpid() reserves for a waiter. */
static int
process_autoreap_claim(
	struct process *process)
{
	unsigned long irq;
	int claimed;

	/* Reserves an unclaimed autoreaping zombie for this caller. */
	irq = spin_lock_irqsave(&process_tree_lock);

	claimed = 0;
	if (process != NULL &&
	    process != &process0 &&
	    (process->flags & PROCESS_AUTOREAP) != 0 &&
	    process->state == PROCESS_ZOMBIE &&
	    process->wait_reserved == PROCESS_WAIT_NONE)
		claimed = 1;
	if (claimed)
		process->wait_reserved = PROCESS_WAIT_EXITED;

	spin_unlock_irqrestore(&process_tree_lock, irq);

	/* Reports whether this caller owns the reap. */
	return claimed;
}

/* Reaps a claimed zombie, releasing the claim when its threads cannot be joined. */
static int
process_autoreap_commit(
	struct process *process)
{
	unsigned long irq;
	int error;

	/* Joins the threads and frees the process. */
	error = process_reap_threads(process);
	if (error == 0) {
		process_free_mem(process);
		return 1;
	}

	/* Releases the reservation for a later attempt. */
	irq = spin_lock_irqsave(&process_tree_lock);

	if (process->wait_reserved == PROCESS_WAIT_EXITED) {
		process->wait_reserved = PROCESS_WAIT_NONE;
		child_waiters_wake(process->parent);
	}

	spin_unlock_irqrestore(&process_tree_lock, irq);

	return 0;
}

/* Runs the kernel reaper: frees dead address spaces and autoreaped zombies. */
static void
process_reaper(
	void *argument)
{
	struct process *process;
	pid_t cursor;
	int reaped;

	(void)argument;

	/* Scans forever, sleeping when a scan found nothing. */
	for (;;) {
		process = NULL;
		cursor = -1;
		reaped = vmspace_reap_pending() != 0;

		/* Writes back and destroys the file objects that fell idle after an early release. */
		if (vm_object_retire_pending() != 0)
			reaped = 1;

		process = process_find_next_ref(cursor);
		while (process != NULL) {
			cursor = process->pid;
			if (process_autoreap_claim(process) &&
			    process_autoreap_commit(process))
				reaped = 1;
			process_release(process);
			process = process_find_next_ref(cursor);
		}

		if (reaped) {
			sched_yield();
		} else {
			/*
			 * The scheduler retains notifications delivered after
			 * the empty scan but before this call, so no
			 * condition-lock inversion is needed to close the
			 * scan-to-sleep handoff.
			 */
			sched_wait_task();
		}
	}
}

/* Clears a terminal generation from every session member of a list. */
static void
detach_tty_from_list_locked(
	struct process *list,
	pid_t session,
	struct tty *tty,
	uint64_t generation)
{
	struct process *member;

	/* Clears the terminal from every process of the session that held it. */
	for (member = list; member != NULL; member = member->all_next) {
		if (member->session == session &&
		    member->controlling_tty == tty &&
		    member->controlling_tty_generation == generation) {
			member->controlling_tty = NULL;
			member->controlling_tty_generation = 0;
		}
	}
}

/* Reads a process's real user ID, or 0 when it has no credential. */
static uid_t
process_real_uid(
	struct process *process)
{
	unsigned long irq;
	uid_t uid;

	/* Reads it under the lock a credential replacement takes. */
	uid = 0;
	irq = spin_lock_irqsave(&process->lock);

	if (process->cred != NULL)
		uid = process->cred->ruid;

	spin_unlock_irqrestore(&process->lock, irq);

	/* Reports the real user ID. */
	return uid;
}

/* Tests whether a child matches a waitpid() selector. */
static int
wait_selector_matches(
	const struct process *child,
	pid_t selector,
	pid_t caller_pgrp)
{
	/* A positive selector is a PID. */
	if (selector > 0) {
		if (child->pid != selector)
			return 0;
		return 1;
	}

	/* -1 is any child, 0 the caller's group, and a negative value a group. */
	if (selector == -1)
		return 1;
	if (selector == 0) {
		if (child->pgrp != caller_pgrp)
			return 0;
		return 1;
	}

	if (child->pgrp != -selector)
		return 0;
	return 1;
}

/* Tests whether a tracer holds a child of this parent that the selector matches; the caller holds the tree lock. */
static int
process_wait_traced_away_locked(
	const struct process *parent,
	pid_t selector)
{
	struct process *other;
	int selected;

	/* Looks through every process for one that was taken from this parent. */
	for (other = all_processes; other != NULL; other = other->all_next) {
		if (!other->traced ||
		    other->trace_parent != parent ||
		    other->state == PROCESS_DEAD)
			continue;
		selected = wait_selector_matches(other, selector, parent->pgrp);
		if (selected != 0)
			return 1;
	}

	/* Reports that no tracer holds a child the caller asked about. */
	return 0;
}

/* Sends SIGCHLD for a stop or continue and wakes the parent's waiters; the caller holds the tree lock. */
static void
notify_parent_job_event_tree_locked(
	struct process *process,
	int code,
	int status)
{
	struct signal_info info;
	struct process *parent;
	unsigned long irq;
	unsigned action_flags;

	/*
	 * Keeping the tree serializer through signal generation makes
	 * job-control transition publication and parent notification one
	 * ordered stream: process_continue() cannot overtake a validated
	 * STOP, and a new STOP callback cannot overtake CONTINUED.
	 */
	if (process != NULL)
		parent = process->parent;
	else
		parent = NULL;
	if (parent == NULL || parent == &process0)
		return;

	/* Describes the event. */
	kern_memset(&info, 0, sizeof(info));
	info.code = code;
	info.pid = process->pid;
	info.uid = process_real_uid(process);
	info.status = status;

	/* SA_NOCLDSTOP suppresses the signal but not the wakeup. */
	irq = spin_lock_irqsave(&parent->lock);

	action_flags = parent->signal_actions[SIGCHLD].flags;

	spin_unlock_irqrestore(&parent->lock, irq);

	if ((action_flags & SA_NOCLDSTOP) == 0)
		(void)signal_send_process_info(parent, SIGCHLD, &info);
	child_waiters_wake(parent);
}

/* Sends the parent of a zombie its SIGCHLD and wakes its waiters; the caller holds the tree lock. */
static void
process_exit_notify_locked(
	struct process *process,
	struct process *parent)
{
	struct signal_info info;

	/* Reports nothing without a parent. */
	if (parent == NULL)
		return;

	/* The kernel process takes no signal; its waiters are woken all the same. */
	if (parent != &process0) {
		/* Describes how the child ended. */
		kern_memset(&info, 0, sizeof(info));
		if ((process->exit_status & 0x7f) == 0)
			info.code = CLD_EXITED;
		else
			info.code = CLD_KILLED;
		info.pid = process->pid;
		info.uid = process_real_uid(process);
		if (info.code == CLD_EXITED)
			info.status = (process->exit_status >> 8) & 0xff;
		else
			info.status = process->exit_status & 0x7f;

		/* Makes the signal pending before the waiters can report the exit. */
		(void)signal_send_process_info(parent, SIGCHLD, &info);
	}

	/* Lets a sleeping wait look again. */
	child_waiters_wake(parent);
}

/*
 * Marks an ending process to be reaped at once when its parent ignores
 * SIGCHLD or asked for no zombies; the caller holds the tree lock.  A
 * process that a tracer took from another parent is left alone: that parent
 * decides when the process goes back to it.
 */
static void
process_trace_autoreap_locked(
	struct process *process,
	struct process *parent)
{
	struct signal_action action;
	unsigned long parent_irq;

	/* Nothing ignores a signal without a parent, nor does the kernel process. */
	if (parent == NULL || parent == &process0)
		return;

	/* A process traced away from its parent stays for the tracer, then for that parent. */
	if (process->traced &&
	    process->trace_parent != NULL &&
	    process->trace_parent != parent)
		return;

	/*
	 * Disposition changes are serialized by parent->lock.  The tree lock
	 * keeps the parent relationship stable while the snapshot decides
	 * whether this child will be visible as a zombie.
	 */
	parent_irq = spin_lock_irqsave(&parent->lock);

	action = parent->signal_actions[SIGCHLD];

	spin_unlock_irqrestore(&parent->lock, parent_irq);

	/* A parent that wants no zombie has the child reaped for it. */
	if ((action.flags & SA_NOCLDWAIT) != 0 ||
	    action.handler == (uintptr_t)SIG_IGN)
		process->flags |= PROCESS_AUTOREAP;
}

/* Notifies the parent of a completed stop, from the stopping thread's sleep. */
static void
process_stop_notify(
	void *argument)
{
	struct process_stop_notification *notification;
	struct process *process;
	unsigned long process_irq;
	unsigned long tree_irq;
	int current;

	notification = argument;
	process = notification->process;

	/* Notifies only while the stop of this generation is still current. */
	KERN_TEST_CHECKPOINT(KERN_TEST_PROCESS_STOP_CALLBACK_BEFORE_NOTIFY,
	    process);
	tree_irq = spin_lock_irqsave(&process_tree_lock);
	process_irq = spin_lock_irqsave(&process->lock);

	current = 0;
	if (process->stop_requested &&
	    process->state == PROCESS_STOPPED &&
	    process->stop_generation == notification->generation &&
	    process->wait_stopped)
		current = 1;

	spin_unlock_irqrestore(&process->lock, process_irq);

	if (current)
		notify_parent_job_event_tree_locked(process, CLD_STOPPED,
		    notification->signo);

	spin_unlock_irqrestore(&process_tree_lock, tree_irq);
}

/* A process that is not ending: it can take a child back, or be traced.  The caller holds the tree lock. */
static int
process_trace_alive_locked(
	const struct process *process)
{
	/* Reports a missing process as not alive. */
	if (process == NULL)
		return 0;

	/* Neither can be asked of a process on its way out. */
	return process->state != PROCESS_EXITING &&
	    process->state != PROCESS_ZOMBIE &&
	    process->state != PROCESS_DEAD;
}

/*
 * Gives a traced process that is ending, or has ended, back to the parent it
 * was taken from, for that parent to reap, and reports whether it did.  A
 * zombie is reported to that parent now; an exiting process is reported when
 * its last thread is retired.  Any reservation of its exit is dropped, so a
 * caller that does not own it looks first.  The caller holds the tree lock.
 */
static int
process_trace_return_dead_locked(
	struct process *child)
{
	struct process *original;
	unsigned long process_irq;
	int alive;

	/* Only a process that is ending, or has ended, is given back this way. */
	if (child->state != PROCESS_EXITING && child->state != PROCESS_ZOMBIE)
		return 0;

	/* Nothing to give back without a tracer. */
	if (!child->traced)
		return 0;

	/* Nor without another parent than the one it has. */
	original = child->trace_parent;
	if (original == NULL ||
	    original == &process0 ||
	    original == child->parent)
		return 0;

	/* A parent on its way out takes nothing back. */
	alive = process_trace_alive_locked(original);
	if (!alive)
		return 0;

	/* Ends the trace under the lock that a stop reads it under. */
	process_irq = spin_lock_irqsave(&child->lock);

	child->traced = 0;
	child->trace_stopped = 0;
	child->trace_parent = NULL;

	spin_unlock_irqrestore(&child->lock, process_irq);

	/* The exit is the original parent's to wait for. */
	child->wait_reserved = PROCESS_WAIT_NONE;

	/* Puts the process back; its group always counted this parent. */
	trace_reparent_locked(child, original);

	/* Whether it is reaped at once is that parent's to say. */
	process_trace_autoreap_locked(child, original);

	/* A zombie is reported now; an exiting process when its last thread is retired. */
	if (child->state == PROCESS_ZOMBIE) {
		process_exit_notify_locked(child, original);
		if ((child->flags & PROCESS_AUTOREAP) != 0)
			process_reaper_notify();
	}

	/* Succeeded: the process is its parent's again. */
	return 1;
}

/*
 * Lets go of one process a dying tracer holds, and reports whether it did.
 *
 * The process stops being traced exactly as a detach request would leave
 * it, and goes back to the parent it was taken from while that parent is
 * alive.  A process that has ended or is ending is given back by
 * process_trace_return_dead_locked(), unless the reaper holds its exit.  One
 * that cannot go back is init's at once: left with the tracer it would have a
 * parent that counts for its process group, and the group would be orphaned
 * anew when reparent_children() took it away.  Without init it stays for
 * reparent_children().  A stop ends in the step that lets the process go: a
 * tracer that attaches next has to stop it anew, and its stop is not ended for
 * this one.  The caller holds the tree lock.
 */
static int
process_trace_release_locked(
	struct process *process)
{
	struct process *child;
	struct process *original;
	struct process *adopter;
	unsigned long process_irq;
	int back;
	int returned;

	/* Finds a child this process is tracing. */
	for (child = process->children; child != NULL; child = child->sibling) {
		if (child->traced)
			break;
	}
	if (child == NULL)
		return 0;

	original = child->trace_parent;

	/*
	 * A process that is ending, or has ended, goes back to its parent to
	 * be reported there.  An exit the reaper holds is not moved.
	 */
	returned = 0;
	if (child->wait_reserved != PROCESS_WAIT_EXITED)
		returned = process_trace_return_dead_locked(child);
	if (returned != 0)
		return 1;

	/*
	 * A parent that ended, or was this process, has nothing to take the
	 * child back.  A process that has ended and was not given back above
	 * does not go back either: init is the one that reaps it.  In every
	 * case the trace ends here, so that the next look does not find this
	 * process again.
	 */
	back = original != NULL && original != process &&
	    original != &process0 && process_trace_alive_locked(original) &&
	    child->state != PROCESS_EXITING &&
	    child->state != PROCESS_ZOMBIE &&
	    child->state != PROCESS_DEAD;

	/*
	 * One instruction at a time is a request the processor keeps making
	 * until told otherwise, and a debug point is the same; left set, they
	 * would trap the process to death with nobody to catch it.  Each
	 * thread takes its own back before it returns to user mode, so the
	 * threads are only marked here.  The mark is set before the stop ends.
	 */
	process_irq = spin_lock_irqsave(&child->lock);
	trace_withdraw_threads_locked(child);
	child->traced = 0;
	child->trace_stopped = 0;
	child->trace_signal = -1;
	child->trace_parent = NULL;
	trace_drop_attach_stop_locked(child);
	(void)process_continue_locked(child, 0);
	spin_unlock_irqrestore(&child->lock, process_irq);

	/* Puts the process back. */
	if (back) {
		trace_reparent_locked(child, original);
		child_waiters_wake(original);
	} else {
		/* Init takes it over, or process0 when init itself was traced. */
		adopter = process_adopter_for_locked(process, child);
		if (adopter != &process0 || child->pid == 1) {
			trace_reparent_locked(child, adopter);
			child_waiters_wake(adopter);
		}

		/* The parent that does not get it back looks again at what it waits for. */
		if (original != NULL && original != process)
			child_waiters_wake(original);
	}

	/* A process whose parent is not there to take it back may leave its group orphaned. */
	process_group_recheck_locked(child->session, child->pgrp, 1);

	/* Reports that a process was let go. */
	return 1;
}

/*
 * Stops a tracer's process from leaving what it traced stuck behind it.
 *
 * Without this a traced process that was stopped for its tracer stays
 * stopped when the tracer ends, now a child of init that nobody can
 * resume.  Each is detached and resumed here, as it would be by a detach
 * request, before reparent_children() moves what remains.
 */
static void
process_trace_exit(
	struct process *process)
{
	unsigned long tree_irq;
	int released;

	/* Releases one traced child at a time until none is left. */
	do {
		tree_irq = spin_lock_irqsave(&process_tree_lock);

		released = process_trace_release_locked(process);

		spin_unlock_irqrestore(&process_tree_lock, tree_irq);
	} while (released);
}

/*
 * Puts the one that takes over a dying parent's children in its place as the
 * parent a traced process goes back to, so that a detach, the tracer's wait or
 * the end of the tracer gives the process to it.  Without init the process is
 * left to the tracer.  The caller holds the tree lock.
 */
static void
process_trace_orphan_locked(
	struct process *process)
{
	struct process *other;
	struct process *adopter;

	/* Names the adopter in every process that was taken from the dying parent, which may orphan its group. */
	for (other = all_processes; other != NULL; other = other->all_next) {
		if (!other->traced || other->trace_parent != process)
			continue;
		adopter = process_adopter_for_locked(process, other);
		if (adopter == &process0)
			adopter = NULL;
		other->trace_parent = adopter;
		process_group_recheck_locked(other->session, other->pgrp, 1);
	}
}

/* Tears the calling process down after its exit was committed, then exits the thread. */
static void
process_exit_cleanup(
	int thread_status)
{
	struct process *process;
	struct process *parent;
	struct filedesc *fd;
	struct cwdinfo *cwdi;
	unsigned long process_irq;
	unsigned long tree_irq;
	unsigned remaining;

	process = curthread->proc;

	/* The end of init is the end of the system, which does not return. */
	if (process->pid == 1)
		kern_init_ended();

	/* Stops the timers and detaches the terminal early. */
	process_timer_cleanup(process);
	tty_detach_process(process);

	/*
	 * _exit terminates the process, not only the calling POSIX thread.
	 * Every other thread was killed when the exit was published; waits
	 * until all of them have ended, killing again on each look so that
	 * a thread that was still new then is interrupted once it runs.
	 */
	for (;;) {
		process_irq = spin_lock_irqsave(&process->lock);

		remaining = process_kill_others_locked(process);

		spin_unlock_irqrestore(&process->lock, process_irq);

		if (remaining == 0)
			break;
		sched_sleep(sched_ticks() + kern_ms_to_ticks(PROCESS_EXIT_POLL_MS));
	}

	/* Undoes the System V semaphores and detaches the segments. */
	sysv_ipc_process_exit(process);

	/* Closes the descriptors and the working directory. */
	process_irq = spin_lock_irqsave(&process->lock);

	fd = process->fd;
	cwdi = process->cwdi;
	process->fd = NULL;
	process->cwdi = NULL;

	spin_unlock_irqrestore(&process->lock, process_irq);

	filedesc_destroy(fd);
	cwdinfo_release(cwdi);

	/* Lets go of what this process was tracing, resuming what it stopped. */
	process_trace_exit(process);

	/* Hands the children over and decides whether a zombie is wanted. */
	tree_irq = spin_lock_irqsave(&process_tree_lock);

	process_trace_orphan_locked(process);
	reparent_children(process);
	parent = process->parent;
	if (parent != NULL)
		process_ref(parent);
	process_trace_autoreap_locked(process, parent);

	spin_unlock_irqrestore(&process_tree_lock, tree_irq);

	process_group_deliver_notifications();
	if (parent != NULL)
		process_release(parent);

	/* Exits the calling thread. */
	curthread->exit_status = thread_status;
	sched_exit_current();
}

/* Kills the other threads of an exiting process and counts those not ended; the caller holds the process lock. */
static unsigned
process_kill_others_locked(
	struct process *process)
{
	struct thread *member;
	unsigned remaining;

	remaining = 0;

	/*
	 * Counts every other thread that has not ended.  A thread whose own
	 * exit is committed is already leaving and never returns to user
	 * mode, so it is waited for but not killed.
	 */
	for (member = process->threads; member != NULL;
	     member = member->proc_next) {
		if (member == curthread ||
		    member->state == THREAD_ZOMBIE ||
		    member->state == THREAD_REAPING ||
		    member->state == THREAD_DEAD)
			continue;
		remaining++;
		if (!member->exit_committed)
			signal_kill_thread_locked(member);
	}

	/* Reports how many other threads have yet to end. */
	return remaining;
}

/* Publishes a thread's exit and retires it from a pending stop; the caller holds the process lock. */
static void
process_thread_exit_publish_locked(
	struct process *process,
	struct thread *thread)
{
	struct thread *member;

	/* A thread exits once. */
	if (thread->exit_committed)
		HAL_FATAL("thread exit committed twice");
	thread->exit_committed = 1;

	/*
	 * A stop generation counts only threads which can still return to a
	 * scheduler/user safe point.  Retire this member at the same
	 * process-lock linearization point as exit_committed, whether or not
	 * it acknowledged.
	 */
	if (!process->stop_requested)
		return;
	if (process->stop_target_count == 0)
		HAL_FATAL("process stop target underflow at thread exit");
	process->stop_target_count--;
	if (thread->stop_generation == process->stop_generation) {
		if (process->stop_ack_count == 0)
			HAL_FATAL("process stop ack underflow at thread exit");
		process->stop_ack_count--;
	}

	/* An acknowledged waiter may now complete the generation. */
	for (member = process->threads; member != NULL;
	     member = member->proc_next) {
		if (member != thread &&
		    member->state == THREAD_SLEEPING &&
		    member->stop_generation == process->stop_generation)
			sched_wakeup(member);
	}
}

/* Commits a thread's exit, reporting whether it owns the process exit. */
static int
process_commit_thread_exit(
	struct thread *thread,
	int status)
{
	struct process *process;
	unsigned long process_irq;
	unsigned long tree_irq;
	bool others;
	int owner;

	if (thread != NULL)
		process = thread->proc;
	else
		process = NULL;
	owner = 0;

	/* Ignores a thread without a user process. */
	if (process == NULL || process == &process0)
		return 0;

	/* The last uncommitted thread of a live process owns the exit. */
	tree_irq = spin_lock_irqsave(&process_tree_lock);
	process_irq = spin_lock_irqsave(&process->lock);

	process_thread_exit_publish_locked(process, thread);
	if (process->state == PROCESS_RUNNING ||
	    process->state == PROCESS_STOPPED) {
		/* The committed thread counts itself out through its own mark. */
		others = process_other_thread_lives_locked(process, NULL);
		if (!others)
			owner = 1;
	}

	if (owner) {
		process->stop_requested = 0;
		process->stop_target_count = 0;
		process->stop_ack_count = 0;
		process->state = PROCESS_EXITING;
		process->exit_status = (status & 0xff) << 8;
	}

	spin_unlock_irqrestore(&process->lock, process_irq);
	spin_unlock_irqrestore(&process_tree_lock, tree_irq);

	KERN_TEST_CHECKPOINT(KERN_TEST_THREAD_EXIT_COMMITTED, thread);
	return owner;
}

/* Tells whether a thread but EXCLUDED has yet to commit its exit; the caller holds the process's lock. */
static bool
process_other_thread_lives_locked(
	const struct process *process,
	const struct thread *excluded)
{
	const struct thread *member;

	/* Looks for a thread that still runs for the process. */
	for (member = process->threads; member != NULL;
	     member = member->proc_next) {
		if (member == excluded)
			continue;
		if (!member->exit_committed &&
		    member->state != THREAD_ZOMBIE &&
		    member->state != THREAD_REAPING &&
		    member->state != THREAD_DEAD)
			return true;
	}

	/* Succeeded: every thread looked at has committed its exit or ended. */
	return false;
}

/* Exits the calling process with a thread status and a wait status. */
static void __attribute__((noreturn))
process_exit_final(
	int thread_status,
	int wait_status)
{
	struct process *process;
	unsigned long process_irq;
	unsigned long tree_irq;
	int owner;

	process = curthread->proc;
	owner = 0;

	/* The kernel process never exits. */
	if (process == NULL || process == &process0)
		HAL_FATAL("process0 exit");

	/*
	 * Hands the robust mutexes this thread still holds to their waiters
	 * (XSH pthread_mutex_lock, EOWNERDEAD), as thread_exit() does.  Every
	 * thread of an exiting process passes here, the owner of the exit and
	 * each thread it kills alike, while the address space is still in
	 * place; the walk may fault and sleep, so it comes before the locks.
	 *
	 * init (process 1) is left out: its end is the end of the system, so
	 * there is no one to hand them to, and reading its memory may wait for
	 * good on a disk that is gone.
	 */
	if (process->pid != 1)
		robust_release_current();

	/* The first thread to exit the process owns the cleanup. */
	tree_irq = spin_lock_irqsave(&process_tree_lock);
	process_irq = spin_lock_irqsave(&process->lock);

	process_thread_exit_publish_locked(process, curthread);
	if (process->state != PROCESS_EXITING) {
		process->stop_requested = 0;
		process->stop_target_count = 0;
		process->stop_ack_count = 0;
		process->state = PROCESS_EXITING;
		process->exit_status = wait_status;
		owner = 1;

		/*
		 * Kills every other thread in the critical section that
		 * publishes the exit.  A thread whose thread_create() then
		 * finds the process exiting already has the kill pending, and
		 * leaves at the end of its system call instead of returning a
		 * failure to user mode.
		 */
		(void)process_kill_others_locked(process);
	}

	spin_unlock_irqrestore(&process->lock, process_irq);
	spin_unlock_irqrestore(&process_tree_lock, tree_irq);

	if (owner)
		process_exit_cleanup(thread_status);

	/* A later thread just exits itself. */
	curthread->exit_status = thread_status;
	sched_exit_current();
}

/*
 * Tracing
 *
 * The stop machinery above already reports a stop to the parent and lets
 * the parent wait for it.  Tracing reuses all of that by putting the
 * tracer in the parent's place while it is attached, so that a stop needs
 * no second path to travel.  The parent it was taken from still has a child
 * to wait for, and gets the process back, with its end, when the tracer has
 * waited for that end or lets go of the process.
 */

/* Moves a process from one parent's child list to another's. */
static void
trace_reparent_locked(
	struct process *process,
	struct process *parent)
{
	struct process **link;

	/* Unlinks the process from the list it is on. */
	if (process->parent != NULL) {
		link = &process->parent->children;
		while (*link != NULL && *link != process)
			link = &(*link)->sibling;
		if (*link == process)
			*link = process->sibling;
	}

	/* Links it into the new parent's list. */
	process->parent = parent;
	process->sibling = parent->children;
	parent->children = process;

	/*
	 * A stop or a continue that a wait of the old parent has picked but
	 * not committed is no longer reserved, so the event is there for the
	 * new parent: the old one's abort does nothing, and its commit
	 * changes nothing of the process.  An exit that is being reaped stays
	 * reserved until the process is freed.
	 */
	if (process->wait_reserved == PROCESS_WAIT_STOPPED ||
	    process->wait_reserved == PROCESS_WAIT_CONTINUED)
		process->wait_reserved = PROCESS_WAIT_NONE;
}

/*
 * Drops the SIGSTOP an attach sent when it is still pending, as it is in a
 * process stopped by an earlier trap (exec's), so that a process let go does
 * not stop again for it.  It is told by its code: only an attach sends a
 * SIGSTOP from the kernel.  The caller holds the process lock from the step
 * that ends the trace: a tracer that attaches next sends a SIGSTOP of its own,
 * which has to stay.
 */
static void
trace_drop_attach_stop_locked(
	struct process *process)
{
	sigset_t stop_bit;
	unsigned index;

	/* None is pending, or one a process sent before the attach, which stays. */
	if (process->signal_info[SIGSTOP].code != SI_KERNEL)
		return;

	/* Forgets the record a signal sent by the kernel is kept in. */
	stop_bit = (sigset_t)1 << ((unsigned)SIGSTOP - 1U);
	process->signal_unqueued_pending &= ~stop_bit;
	kern_memset(&process->signal_info[SIGSTOP], 0,
	    sizeof(process->signal_info[SIGSTOP]));

	/* A SIGSTOP in the queue is someone else's, and stays pending. */
	for (index = 0; index < process->signal_queue_count; index++) {
		if (process->signal_queue[index].signo == SIGSTOP)
			return;
	}

	/* No other is left. */
	process->signal_pending &= ~stop_bit;
}

/*
 * Marks every thread of a process a tracer lets go, for each to take back the
 * stepping and the debug points set on it.  No thread's task is touched and
 * none is woken: a thread does it when it next comes to take it back.  A
 * thread on the list is alive as a structure, also one that is exiting.  The
 * caller holds the process lock.
 */
static void
trace_withdraw_threads_locked(
	struct process *process)
{
	struct thread *thread;

	/* Publishes the mark to each thread. */
	for (thread = process->threads; thread != NULL;
	     thread = thread->proc_next) {
		atomic_raw_store_release(&thread->trace_withdraw, 1U);
	}
}

/*
 * Gives the signal the tracer chose to the thread the stop was reported for,
 * if that thread still waits for one, and frees the record.  The caller holds
 * the process lock.
 */
static void
process_trace_answer_locked(
	struct process *process)
{
	struct thread *thread;

	/* Gives the signal to the thread of the record, when it waits for one. */
	for (thread = process->threads; thread != NULL;
	     thread = thread->proc_next) {
		if (thread->tid != process->trace_thread)
			continue;
		if (process->trace_signal >= 0 && thread->trace_answer < 0)
			thread->trace_answer = process->trace_signal;
		break;
	}

	/* The record is free for the next stop. */
	process->trace_signal = -1;
	process->trace_stopped = 0;
}

/*
 * Takes back what a tracer that has let go set on the calling thread, when it
 * is marked for that, and reports whether it was.  The caller holds the
 * process lock.
 */
static int
process_trace_withdraw_current_locked(
	void)
{
	struct thread *thread;
	sigset_t trap_bit;
	int code;

	thread = curthread;

	/* Reports that nothing is to be taken back. */
	if (thread->trace_withdraw == 0U)
		return 0;

	/* The mark is spent: this thread takes back what was set on it. */
	atomic_raw_store_release(&thread->trace_withdraw, 0U);
	(void)hal_task_set_single_step(thread->task, 0);
	(void)hal_task_set_debug_points(thread->task, NULL, 0);

	/*
	 * A trap that a step or a watched point made before the tracer let go
	 * is still pending with nobody to take it, and would end the thread.
	 * A breakpoint instruction is the program's own, so it stays.
	 */
	trap_bit = (sigset_t)1 << ((unsigned)SIGTRAP - 1U);
	code = thread->signal_info[SIGTRAP].code;
	if ((thread->signal_pending & trap_bit) != 0 &&
	    (code == TRAP_TRACE || code == TRAP_HWBKPT)) {
		thread->signal_pending &= ~trap_bit;
		kern_memset(&thread->signal_info[SIGTRAP], 0,
		    sizeof(thread->signal_info[SIGTRAP]));
	}

	/* Succeeded: the settings are taken back. */
	return 1;
}

/*
 * Asks that this process be traced by its own parent.
 */
int
process_trace_self(
	void)
{
	struct process *process;
	unsigned long process_irq;
	unsigned long tree_irq;
	int error;

	process = curthread != NULL ? curthread->proc : NULL;

	/* Rejects a caller with no process, and the kernel process. */
	if (process == NULL || process == &process0)
		return EINVAL;

	tree_irq = spin_lock_irqsave(&process_tree_lock);
	process_irq = spin_lock_irqsave(&process->lock);

	/*
	 * Rejects a process that is already traced or has no parent, and one
	 * whose other thread is in an exec that takes set-id bits: the
	 * parent would hold the image that exec commits.
	 */
	if (process->traced || process->parent == NULL ||
	    process->parent == &process0) {
		error = EBUSY;
	} else if (process->exec_set_id) {
		error = EPERM;
	} else {
		/*
		 * The parent is already where stops are reported, so
		 * nothing moves; only the displaced parent is recorded, to
		 * keep detach the same in both directions.
		 */
		process->traced = 1;
		process->trace_parent = process->parent;
		process->trace_signal = -1;
		process->trace_stop_kind = PTRACE_STOP_SIGNAL;
		process->trace_thread = 0;
		error = 0;
	}

	spin_unlock_irqrestore(&process->lock, process_irq);
	spin_unlock_irqrestore(&process_tree_lock, tree_irq);

	/* Reports the outcome. */
	return error;
}

/*
 * Attaches a tracer to a process its credential may trace.
 *
 * The process's lock is held from the check of its credential until it is
 * marked traced.  Exec reads the mark and publishes the identity it will
 * take under the same lock, so either exec sees the tracer and takes no
 * set-id bits, or the attach sees the identity and is refused.
 *
 * A process that is ending is refused too: it never stops for a tracer again,
 * and taking it from its parent would take from the parent the wait that
 * reports its end.
 */
int
process_trace_attach(
	struct process *process,
	struct process *tracer,
	const struct ucred *tracer_cred)
{
	unsigned long process_irq;
	unsigned long tree_irq;
	unsigned set_id;
	int allowed;
	int alive;
	int error;

	/* Rejects a missing process, the kernel process, and tracing self. */
	if (process == NULL || tracer == NULL ||
	    process == &process0 || process == tracer)
		return EINVAL;

	tree_irq = spin_lock_irqsave(&process_tree_lock);
	process_irq = spin_lock_irqsave(&process->lock);

	/* Only a process of the tracer's own identity, unless the tracer is the superuser. */
	set_id = process->set_id;
	if (process->exec_set_id)
		set_id = 1;
	allowed = cred_may_trace(tracer_cred, process->cred, set_id);

	/* A process whose exit is committed, or a zombie, cannot be traced. */
	alive = process_trace_alive_locked(process);

	/* Rejects also a process that is already traced, or tracing the tracer. */
	if (!allowed || !alive)
		error = EPERM;
	else if (process->traced)
		error = EBUSY;
	else if (tracer->traced && tracer->trace_parent == process)
		error = EINVAL;
	else if (process->parent == NULL)
		error = ESRCH;
	else {
		process->traced = 1;
		process->trace_parent = process->parent;
		process->trace_signal = -1;
		process->trace_stop_kind = PTRACE_STOP_SIGNAL;
		process->trace_thread = 0;
		trace_reparent_locked(process, tracer);
		error = 0;
	}

	spin_unlock_irqrestore(&process->lock, process_irq);
	spin_unlock_irqrestore(&process_tree_lock, tree_irq);

	/* Reports the outcome. */
	return error;
}

/*
 * Detaches a tracer from a process and ends its stop.
 *
 * The caller is one of the tracer's requests, so the threads stay where they
 * stopped until process_trace_request_end().  The stop ends in the step that
 * lets the process go: a tracer that attaches next has to stop it anew.
 */
int
process_trace_detach(
	struct process *process,
	struct process *tracer)
{
	struct process *parent;
	struct process *taken_back;
	unsigned long process_irq;
	unsigned long tree_irq;
	int error;

	/* Rejects a missing process. */
	if (process == NULL || tracer == NULL)
		return EINVAL;

	taken_back = NULL;
	tree_irq = spin_lock_irqsave(&process_tree_lock);
	process_irq = spin_lock_irqsave(&process->lock);

	/* Rejects a process this caller is not tracing. */
	if (!process->traced || process->parent != tracer) {
		error = ESRCH;
	} else {
		parent = process->trace_parent;
		process->traced = 0;
		process->trace_stopped = 0;
		process->trace_signal = -1;
		process->trace_parent = NULL;
		trace_drop_attach_stop_locked(process);

		/* Puts the displaced parent back. */
		if (parent != NULL && parent != tracer) {
			trace_reparent_locked(process, parent);
			taken_back = parent;
		}

		/* Tells the last request to mark the threads to take back what the tracer set. */
		process->trace_detached = 1;
		(void)process_continue_locked(process, 0);
		error = 0;
	}

	spin_unlock_irqrestore(&process->lock, process_irq);

	/* A wait of the parent that has the process again looks once more. */
	child_waiters_wake(taken_back);

	spin_unlock_irqrestore(&process_tree_lock, tree_irq);

	/* Reports the outcome. */
	return error;
}

/*
 * Begins a tracer's request about a stopped process, holding it there.
 */
int
process_trace_request_begin(
	struct process *process,
	const struct process *tracer)
{
	unsigned long process_irq;
	unsigned long tree_irq;
	int error;

	/* Reports no relation without both processes. */
	if (process == NULL || tracer == NULL)
		return ESRCH;

	/* Checks the tracer and the stop, and holds the stop, in one step. */
	tree_irq = spin_lock_irqsave(&process_tree_lock);
	process_irq = spin_lock_irqsave(&process->lock);

	error = 0;
	if (!process->traced || process->parent != tracer)
		error = ESRCH;
	else if (process->state != PROCESS_STOPPED)
		error = EBUSY;
	else
		process->trace_requests++;

	spin_unlock_irqrestore(&process->lock, process_irq);
	spin_unlock_irqrestore(&process_tree_lock, tree_irq);

	/* Reports whether the request may go on. */
	return error;
}

/*
 * Ends a tracer's request, letting the process go when its stop has ended.
 */
void
process_trace_request_end(
	struct process *process)
{
	struct thread *thread;
	unsigned long process_irq;

	process_irq = spin_lock_irqsave(&process->lock);

	if (process->trace_requests == 0)
		HAL_FATAL("trace request underflow");
	process->trace_requests--;

	/*
	 * A process let go runs as though it had never been traced.  Stepping
	 * and debug points last until they are taken back, and would trap it
	 * to death with nobody to catch it.  The last request marks every
	 * thread to take back its own, as a request that began before the
	 * detach may have set them after it.  The mark is set before the
	 * threads are woken.
	 */
	if (process->trace_requests == 0 && process->trace_detached) {
		process->trace_detached = 0;
		trace_withdraw_threads_locked(process);
	}

	/*
	 * A SIGCONT can end a stop after a request to continue it has begun
	 * and before it has given its signal.  The signal is then given to the
	 * thread here, while it still waits for this request to end.
	 */
	if (process->trace_requests == 0 &&
	    process->traced &&
	    !process->trace_stopped &&
	    process->trace_signal >= 0)
		process_trace_answer_locked(process);

	/*
	 * The last request of a stop that ended wakes the threads held in
	 * process_stop_current().  A process still stopped is left asleep,
	 * as the tracer's next request expects it.
	 */
	if (process->trace_requests == 0 && process->state != PROCESS_STOPPED) {
		for (thread = process->threads; thread != NULL;
		     thread = thread->proc_next) {
			if (thread->state == THREAD_SLEEPING)
				sched_wakeup(thread);
		}
	}

	spin_unlock_irqrestore(&process->lock, process_irq);
}

/*
 * Stops the calling process for its tracer.
 *
 * A stop already under way is finished first, so that each stop has its own
 * record.  The tracer's answer is kept on the thread, apart from the record.
 */
int
process_trace_stop(
	int kind,
	int signo,
	const siginfo_t *info)
{
	struct process *process;
	struct thread *thread;
	unsigned long irq;
	int withdrawn;
	int taken_back;
	int kill_pending;
	int delivered;

	thread = curthread;
	process = thread != NULL ? thread->proc : NULL;

	/* Ignores a missing process. */
	if (process == NULL)
		return -1;

	/*
	 * The lock is held from the last test for a tracer until the stop has
	 * begun.  A tracer that dies then either is gone here, and nothing
	 * happens, or finds the stop when it lets the process go and ends it.
	 */
	irq = spin_lock_irqsave(&process->lock);

	/* Takes back what a tracer that has let go set on this thread. */
	withdrawn = process_trace_withdraw_current_locked();

	/*
	 * Finishes the stops under way, and leaves with the lock held and none
	 * left.  The lock is let go while this thread sleeps in a stop, so what
	 * allows a stop for the tracer is looked at again after each.  The loop
	 * goes round again only when a further stop began before this thread
	 * was done with the one before.  Each round sleeps until its stop is
	 * ended by its tracer or a SIGCONT, so the loop does not spin, and a
	 * kill or a retirement leaves it.
	 */
	for (;;) {
		/*
		 * A step or a watched point was the doing of the tracer that let
		 * go: the trap is discarded rather than stop for the next one or
		 * kill.
		 */
		if (withdrawn != 0 &&
		    (kind == PTRACE_STOP_STEP || kind == PTRACE_STOP_WATCHPOINT)) {
			spin_unlock_irqrestore(&process->lock, irq);
			return 0;
		}

		/* Reports that nothing happened for a process nobody is tracing. */
		if (!process->traced) {
			spin_unlock_irqrestore(&process->lock, irq);
			return -1;
		}

		/* The record is free once no stop is under way. */
		if (!process->stop_requested)
			break;

		/* Joins the stop under way until it is over. */
		taken_back = process_stop_locked(process, 0);
		if (taken_back != 0)
			withdrawn = 1;

		/*
		 * A thread that is to die, or that exec retires, records nothing
		 * and drops the signal.
		 */
		kill_pending = signal_kill_pending_locked(thread);
		if (kill_pending || thread->terminate_requested) {
			spin_unlock_irqrestore(&process->lock, irq);
			return 0;
		}
	}

	/* Records why the stop happened, for the tracer to ask about. */
	process->trace_stop_kind = kind;
	process->trace_thread = thread->tid;
	process->trace_signal = -1;
	process->trace_stopped = 1;
	thread->trace_answer = -1;

	/*
	 * A stop that carries no description of its signal still says which
	 * signal it was, because that is what a debugger asks first.
	 */
	kern_memset(&process->trace_siginfo, 0, sizeof(process->trace_siginfo));
	if (info != NULL)
		process->trace_siginfo = *info;
	else
		process->trace_siginfo.si_signo = signo;

	/*
	 * The stop is the ordinary one, so the tracer sees it through the
	 * same wait() every parent uses.  The signal it carries is the one
	 * that caused the stop, which is what a debugger expects to read
	 * out of the status.
	 */
	(void)process_stop_locked(process, signo);

	/*
	 * A stop that never began, or one this thread left before it ended,
	 * was continued by nobody: the record is still this thread's, and is
	 * put away here.
	 */
	if (process->trace_stopped && process->trace_thread == thread->tid) {
		process->trace_signal = -1;
		process->trace_stopped = 0;
	}

	/* Takes what the tracer said to deliver on the way out. */
	delivered = thread->trace_answer;
	thread->trace_answer = 0;

	spin_unlock_irqrestore(&process->lock, irq);

	/* Reports the signal to deliver, or zero for none. */
	return delivered < 0 ? 0 : delivered;
}

/*
 * Takes back what a tracer that has let go set on the calling thread.
 *
 * The mark is looked at without the lock first, as only this thread clears it
 * and almost every return to user mode finds none.
 */
int
process_trace_withdraw_current(
	void)
{
	struct process *process;
	struct thread *thread;
	unsigned long irq;
	unsigned marked;
	int withdrawn;

	thread = curthread;
	process = thread != NULL ? thread->proc : NULL;

	/* Ignores a missing process. */
	if (process == NULL)
		return 0;

	/* Reports that nothing is to be taken back, without the lock. */
	marked = atomic_raw_load_acquire(&thread->trace_withdraw);
	if (marked == 0U)
		return 0;

	/* Takes it back under the lock the mark is written under. */
	irq = spin_lock_irqsave(&process->lock);

	withdrawn = process_trace_withdraw_current_locked();

	spin_unlock_irqrestore(&process->lock, irq);

	/* Reports whether something was taken back. */
	return withdrawn;
}

/*
 * Adds a process to the PID hash.
 */
static void
pid_hash_insert_locked(
	struct process *process)
{
	unsigned bucket;

	bucket = (unsigned)process->pid & (PROCESS_PID_HASH_SIZE - 1U);
	process->pid_hash_next = pid_hash[bucket];
	pid_hash[bucket] = process;
}

/*
 * Removes a process from the PID hash if it is there.
 */
static void
pid_hash_remove_locked(
	struct process *process)
{
	struct process **link;
	unsigned bucket;

	bucket = (unsigned)process->pid & (PROCESS_PID_HASH_SIZE - 1U);

	/* Walks the bucket to the link that names the process. */
	link = &pid_hash[bucket];
	while (*link != NULL && *link != process)
		link = &(*link)->pid_hash_next;
	if (*link == process)
		*link = process->pid_hash_next;
	process->pid_hash_next = NULL;
}

/*
 * Finds the process that holds a PID in any state, or NULL.
 */
static struct process *
pid_hash_find_locked(
	pid_t pid)
{
	struct process *process;
	unsigned bucket;

	bucket = (unsigned)pid & (PROCESS_PID_HASH_SIZE - 1U);

	/* Walks the bucket for the PID. */
	for (process = pid_hash[bucket]; process != NULL;
	    process = process->pid_hash_next) {
		if (process->pid == pid)
			return process;
	}

	return NULL;
}

/*
 * Inserts a published process into the ascending PID list.
 */
static void
pid_sorted_insert_locked(
	struct process *process)
{
	struct process *position;

	/* Walks back from the highest PID to the process that goes before. */
	position = pid_sorted_tail;
	while (position != NULL && position->pid > process->pid)
		position = position->pid_prev;

	/* Links the process after that position, or at the head. */
	process->pid_prev = position;
	if (position != NULL) {
		process->pid_next = position->pid_next;
		position->pid_next = process;
	} else {
		process->pid_next = pid_sorted_head;
		pid_sorted_head = process;
	}
	if (process->pid_next != NULL)
		process->pid_next->pid_prev = process;
	else
		pid_sorted_tail = process;
}

/*
 * Removes a published process from the ascending PID list.
 */
static void
pid_sorted_remove_locked(
	struct process *process)
{
	if (process->pid_prev != NULL)
		process->pid_prev->pid_next = process->pid_next;
	else
		pid_sorted_head = process->pid_next;
	if (process->pid_next != NULL)
		process->pid_next->pid_prev = process->pid_prev;
	else
		pid_sorted_tail = process->pid_prev;
	process->pid_next = NULL;
	process->pid_prev = NULL;
}
