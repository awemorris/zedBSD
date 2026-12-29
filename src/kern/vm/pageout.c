/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The free-page estimate, the page-out worker and the wait of a caller that
 * ran short of memory.
 */

#include "kern/vm-object.h"
#include "kern/cred.h"
#include "kern/file.h"
#include "kern/kmem.h"
#include "kern/page.h"
#include "kern/vm-reclaim.h"
#include "kern/vm-lock.h"
#include "kern/vmspace.h"
#include "kern/io-pool.h"
#include "kern/disk.h"
#include "kern/cache-memory.h"
#include "kern/writeback.h"
#include <uapi/errno.h>
#include <uapi/mman.h>
#include "kern/lock.h"
#include "kern/swap.h"
#include <hal/hal.h>
#include <kern/pmem.h>
#include <limits.h>
#include "kern/sched.h"
#include "kern/clock.h"
#include "kern/thread.h"
#include "kern/process.h"
#include "kern/signal.h"
#include <kern/kcrt.h>
#include "reclaim-internal.h"

#define stats				vm_reclaim_counters

/*
 * Guards the page-out worker's state and the wait queues below.
 */
struct spinlock pageout_lock;

/*
 * Where the page-out worker sleeps until the free count falls below the
 * low mark.
 */
struct wait_queue pageout_waitq;

/*
 * Where a fault that found no frame above the reserve sleeps until the
 * worker or a free makes room.
 */
struct wait_queue free_waitq;

/*
 * Where a caller short of memory sleeps out its short time when free memory
 * already reached the worker's target; nothing wakes this queue.
 */
struct wait_queue retry_waitq;

/*
 * Whether the page-out worker has been started, and whether it has been
 * asked to run since it last looked.
 */
int pageout_started;
int pageout_requested;

/*
 * The page-out worker's thread once it runs, so that a caller waiting for
 * memory can tell it is the worker itself, which would only wait for
 * itself.  Written once by the worker; read without a lock.
 */
static struct thread *pageout_thread;

/*
 * The free-page count as the allocator last reported it, and how many
 * frames the fault path has asked for since.
 *
 * Reading the allocator takes its global lock and walks its extents, too
 * much for every frame.  Between readings the count is estimated as the
 * snapshot less the frames asked for since; frees are not counted, so the
 * estimate errs low.  The allocator is read again after a bounded number
 * of frames, or whenever the estimate comes near the reserve, where the
 * decision has to be exact.  Both are updated without a lock: a lost
 * increment only makes the next reading come a little later.
 */
static size_t free_snapshot_pages;
static size_t free_snapshot_taken;

/*
 * The waits for memory made since the start, and how many of them reached
 * the time limit, for the stall report.  Added to atomically, without a
 * lock; 32 bits, which every port adds to without a library.
 */
static uint32_t shortage_waits;
static uint32_t shortage_timeouts;

static size_t vm_free_pages_exact(void);
static void pageout_worker(void *argument);
static int pageout_pass(void);
static int vm_exit_deadline_passed(struct thread *thread, uint64_t now, uint64_t limit);

/*
 * Waits until memory has been freed or a short time has passed.
 *
 * Used by a fault that could not map a page for lack of page-table memory:
 * it wakes the page-out worker and sleeps on the same queue as a fault
 * that could not get a frame.
 */
void
vm_reclaim_wait_free(
	void)
{
	unsigned long irq;
	uint64_t sequence;

	/* Asks the worker to refill. */
	vm_reclaim_pageout_kick();

	/* Sleeps until memory is freed, briefly. */
	irq = spin_lock_irqsave(&pageout_lock);
	sequence = waitq_sequence(&free_waitq);
	(void)waitq_sleep(&free_waitq, &pageout_lock, sequence,
	    sched_ticks() + kern_ms_to_ticks(VM_FREE_WAIT_MS), 0);
	spin_unlock_irqrestore(&pageout_lock, irq);
}

/*
 * Waits once for memory that a caller found short, and says whether it may
 * try again.
 *
 * The caller holds no mark of the VM or of an object: no BUSY mapping, no
 * region hold, no backing ownership, and no lock that the frees it waits
 * for could need.  It keeps *started, zero at first, across the tries of
 * one operation.  The wait gives up after VM_STALL_REPORT_MS, so that a
 * caller holding something of its own (a driver's mutex, a read lease) gives
 * it back, and the stall is reported once.  For a system call of a process
 * that is so much sleep, added up over all of its waits; for a kernel thread
 * and an interruptible wait, so long since the first try.
 *
 * Reports 0 to try again, EINTR when an interruptible sleep was cut, and
 * ENOMEM when the caller must give up: inside the metadata lock, without a
 * thread, inside a fault, in the page-out worker, for a thread that is going
 * to die or be retired, and after the time limit.
 *
 * A thread marked as ending (vm_exit_deadline) is the exception to the last
 * two: it waits even with a kill pending, since what it does lets others go
 * on, and until a deadline the threads of its process share.
 */
int
vm_reclaim_wait_retry(
	uint64_t *started,
	enum vm_stall_site site,
	unsigned flags)
{
	struct thread *thread;
	struct wait_queue *queue;
	uint64_t now;
	uint64_t limit;
	uint64_t sequence;
	uint64_t deadline;
	uint64_t before;
	uint64_t after;
	uint64_t waited;
	uint64_t ticks;
	size_t free_pages;
	size_t target;
	unsigned long irq;
	int owned;
	int worker;
	int killed;
	int exiting;
	int counted;
	int slept;
	int expired;
	int error;

	/* A caller inside the metadata lock must not sleep while others wait on it. */
	owned = vm_metadata_owned();
	if (owned)
		return ENOMEM;

	/* Without a thread there is nothing to put to sleep. */
	thread = thread_current();
	if (thread == NULL)
		return ENOMEM;

	/* A fault holds a BUSY mapping and a region, which must not wait. */
	if (thread->vm_fault_active != 0)
		return ENOMEM;

	/* The worker is who makes the room, and would wait for itself. */
	worker = vm_reclaim_current_is_pageout();
	if (worker)
		return ENOMEM;

	/*
	 * A thread on its way out does not wait, so that its memory comes back,
	 * unless it is marked as ending.
	 */
	exiting = thread->vm_exit_deadline != 0;
	if (!exiting) {
		killed = signal_kill_pending(thread);
		if (killed || thread->terminate_requested)
			return ENOMEM;
	}

	/* Times the operation from its first try, which made no sleep yet. */
	now = sched_ticks();
	slept = *started != 0;
	if (!slept)
		*started = now;

	/*
	 * A system call of a process counts the time its waits sleep, all of
	 * them, so that neither the work between two waits nor a wait of each
	 * page starts the time anew.  A kernel thread makes no system call, and
	 * a wait a signal may cut is a fault of a user instruction: they count
	 * the time since the first try.
	 */
	counted = 0;
	if (!exiting &&
	    (flags & WAITQ_INTERRUPTIBLE) == 0 &&
	    thread->proc != NULL &&
	    thread->proc != &process0)
		counted = 1;
	waited = now - *started;
	if (counted)
		waited = thread->vm_shortage_slept;

	/*
	 * Gives up after the limit, or at the deadline of an ending thread.
	 * What is tried sleeps once before that, so that a caller that goes on
	 * trying after it was refused does not spin.
	 */
	limit = kern_ms_to_ticks(VM_STALL_REPORT_MS);
	if (exiting)
		expired = vm_exit_deadline_passed(thread, now, limit);
	else
		expired = slept && waited >= limit;
	if (expired) {
		__atomic_fetch_add(&shortage_timeouts, 1U, __ATOMIC_RELAXED);

		/* A stall is reported when the caller did sleep for it. */
		if (slept)
			vm_commit_stall_note(site, kern_ticks_to_ms(waited));
		return ENOMEM;
	}

	/*
	 * Waits for the worker to free memory when it has work to do.  With
	 * the free memory already at its target it frees nothing and would
	 * wake the queue at once: the shortage is not of frames then (the
	 * kernel's commit, say), and the sleep is taken whole on a queue
	 * nothing wakes.
	 */
	free_pages = vm_free_pages_exact();
	target = 3U * vm_free_min_pages();
	queue = &free_waitq;
	if (free_pages >= target)
		queue = &retry_waitq;
	else
		vm_reclaim_pageout_kick();

	/* Sleeps briefly, or until memory is freed. */
	irq = spin_lock_irqsave(&pageout_lock);

	sequence = waitq_sequence(queue);
	before = sched_ticks();
	deadline = before + kern_ms_to_ticks(VM_FREE_WAIT_MS);
	error = waitq_sleep(queue, &pageout_lock, sequence, deadline, flags);

	spin_unlock_irqrestore(&pageout_lock, irq);

	/* Adds the sleep to the call's; one woken at once counts a tick, so that the limit comes. */
	if (counted) {
		after = sched_ticks();
		ticks = after - before;
		if (ticks == 0)
			ticks = 1;
		thread->vm_shortage_slept += ticks;
	}

	/* Counts the wait that was made. */
	__atomic_fetch_add(&shortage_waits, 1U, __ATOMIC_RELAXED);

	/* A signal cuts an interruptible wait. */
	if ((flags & WAITQ_INTERRUPTIBLE) != 0 && error == EINTR)
		return EINTR;

	/* A thread killed or retired while it slept stops here. */
	if (!exiting) {
		killed = signal_kill_pending(thread);
		if (killed || thread->terminate_requested)
			return ENOMEM;
	}

	/* Succeeded: the caller may try again. */
	return 0;
}

/*
 * Copies what the shortages of memory have cost since the start.
 */
void
vm_reclaim_get_shortage_stats(
	struct vm_shortage_stats *output)
{
	/* Ignores a missing result. */
	if (output == NULL)
		return;

	/* Takes each wait counter; no lock keeps them still. */
	output->waits = __atomic_load_n(&shortage_waits, __ATOMIC_RELAXED);
	output->timeouts = __atomic_load_n(&shortage_timeouts, __ATOMIC_RELAXED);

	/* Adds the walks reclaim made over the private pages. */
	vm_reclaim_copy_scan_stats(output);
}

/*
 * Reports whether the calling thread is the page-out worker.
 */
int
vm_reclaim_current_is_pageout(
	void)
{
	struct thread *worker;
	struct thread *current;

	/* Compares the caller with the worker's thread, none before it runs. */
	worker = __atomic_load_n(&pageout_thread, __ATOMIC_ACQUIRE);
	current = thread_current();
	if (worker == NULL || worker != current)
		return 0;

	/* Succeeded: the caller is the worker. */
	return 1;
}

/*
 * Reports the free physical memory in bytes for a caller about to take a page.
 *
 * The value is the fault path's estimate, which errs low and is read
 * exactly near the reserve; a cache deciding whether to grow needs no more.
 */
size_t
vm_free_bytes_estimate(
	void)
{
	size_t pages;

	/* Counts the caller's page against the current reading. */
	pages = vm_free_pages();

	/* Reports the estimate in bytes. */
	return pages * PAGE_SIZE;
}

/*
 * Reports the free physical pages for one frame the caller is about to take.
 *
 * The count is an estimate that errs low, see free_snapshot_pages; it is
 * read exactly whenever it matters for the reserve.
 */
size_t
vm_free_pages(
	void)
{
	size_t estimate;
	size_t minimum;
	size_t exact;

	/* The snapshot less the frames taken since bounds the free count from below. */
	minimum = vm_free_min_pages();
	estimate = 0;
	if (free_snapshot_pages > free_snapshot_taken)
		estimate = free_snapshot_pages - free_snapshot_taken;

	/* Trusts a fresh estimate that leaves the reserve well clear. */
	if (free_snapshot_taken < VM_FREE_SNAPSHOT_MAX_TAKEN &&
	    estimate >= minimum + VM_FREE_SNAPSHOT_MARGIN) {
		free_snapshot_taken++;
		return estimate;
	}

	/* Reads the allocator, counting the frame this caller takes next. */
	exact = vm_free_pages_exact();
	free_snapshot_taken = 1;

	/* Reports the fresh reading. */
	return exact;
}

/*
 * Wakes the page-out worker, starting it on first use.
 */
void
vm_reclaim_pageout_kick(
	void)
{
	struct thread *thread;
	unsigned long irq;
	int start;
	int error;

	/* Marks the request and notes whether the worker still has to start. */
	irq = spin_lock_irqsave(&pageout_lock);
	pageout_requested = 1;
	start = !pageout_started;
	if (start)
		pageout_started = 1;
	waitq_wake_all(&pageout_waitq);
	spin_unlock_irqrestore(&pageout_lock, irq);

	/* Starts the worker once; a failure leaves faults to reclaim directly. */
	if (!start)
		return;

	/*
	 * The worker may be made before the commit books start: the frame
	 * floor they publish is zero until then, so it works as it always did.
	 */
	error = kthread_create(pageout_worker, NULL, SCHED_PRIORITY_DEFAULT, &thread);
	if (error != 0) {
		irq = spin_lock_irqsave(&pageout_lock);
		pageout_started = 0;
		spin_unlock_irqrestore(&pageout_lock, irq);
		return;
	}

	/* Lets the worker run. */
	thread_start(thread);
}

/* Reads the allocator's free page count and starts a fresh estimate from it. */
static size_t
vm_free_pages_exact(
	void)
{
	struct hal_memstat stats;

	/* Reads the allocator's free count. */
	hal_get_memstat(&stats);

	/* The reading becomes the snapshot the estimate counts down from. */
	free_snapshot_pages = stats.physical_free / PAGE_SIZE;
	free_snapshot_taken = 0;

	/* Reports the exact count. */
	return free_snapshot_pages;
}

/*
 * Keeps free memory between the low and high marks.
 *
 * It sleeps until woken or a tenth of a second passes, reclaims until the
 * high mark (three times the reserve) or until nothing more can be taken,
 * and wakes the faults waiting for memory.
 */
static void
pageout_worker(
	void *argument)
{
	unsigned long irq;
	uint64_t sequence;
	int failed;

	/* The worker takes no argument. */
	(void)argument;

	/* Names itself, so that a wait for memory inside its own reclaim does not wait for it. */
	__atomic_store_n(&pageout_thread, thread_current(), __ATOMIC_RELEASE);

	/* Runs for the life of the kernel. */
	for (;;) {
		/* Sleeps until asked, or checks again after a tenth of a second. */
		irq = spin_lock_irqsave(&pageout_lock);
		sequence = waitq_sequence(&pageout_waitq);
		if (!pageout_requested) {
			(void)waitq_sleep(&pageout_waitq, &pageout_lock, sequence,
			    sched_ticks() + kern_ms_to_ticks(100U), 0);
		}

		/* Consumes the request it is about to serve. */
		pageout_requested = 0;
		spin_unlock_irqrestore(&pageout_lock, irq);

		/* Reclaims to the high mark. */
		failed = pageout_pass();

		/* Wakes every fault waiting for memory. */
		irq = spin_lock_irqsave(&pageout_lock);
		waitq_wake_all(&free_waitq);
		spin_unlock_irqrestore(&pageout_lock, irq);

		/* Leaves the CPU alone for a moment when nothing could be reclaimed. */
		if (failed)
			kern_usleep_range(5000U, 10000U);
	}
}

/*
 * Reclaims until free memory reaches the high mark, and reports whether it
 * stopped because nothing more could be reclaimed.
 *
 * The high mark is read at every pass: the reserve is published when the
 * commit books start, which may be after the worker was made, and a worker
 * that kept the value of its start would go on with the old reserve.
 */
static int
pageout_pass(
	void)
{
	unsigned long irq;
	size_t target;
	size_t free_pages;
	unsigned taken;
	int error;

	/* Reads the high mark afresh. */
	target = 3U * vm_free_min_pages();

	/* Reclaims to the high mark, waking waiters as memory frees. */
	taken = 0;
	for (;;) {
		free_pages = vm_free_pages_exact();
		if (free_pages >= target)
			return 0;
		error = vm_reclaim_one();
		if (error != 0)
			return 1;
		taken++;
		if ((taken % 16U) == 0) {
			irq = spin_lock_irqsave(&pageout_lock);
			waitq_wake_all(&free_waitq);
			spin_unlock_irqrestore(&pageout_lock, irq);
		}
	}
}

/*
 * Gives an ending thread the deadline that the threads of its process share,
 * and reports whether it has passed.  The first of them to wait sets it, to
 * the limit from now, and so does one that waits a further limit after it:
 * threads retired one after another do not each take the whole time.
 */
static int
vm_exit_deadline_passed(
	struct thread *thread,
	uint64_t now,
	uint64_t limit)
{
	struct process *process;
	unsigned long irq;

	/* Takes the deadline at the first wait of this walk. */
	if (thread->vm_exit_deadline == UINT64_MAX) {
		process = thread->proc;

		irq = spin_lock_irqsave(&process->lock);

		if (process->robust_deadline == 0 ||
		    now >= process->robust_deadline + limit)
			process->robust_deadline = now + limit;
		thread->vm_exit_deadline = process->robust_deadline;

		spin_unlock_irqrestore(&process->lock, irq);
	}

	/* Reports a deadline that has passed. */
	if (now >= thread->vm_exit_deadline)
		return 1;

	/* Succeeded: there is time left. */
	return 0;
}

/*
 * The out-of-memory killer.  Strict commit never needs it: no fault waits
 * for memory that was not promised.  It is kept for a configuration that
 * overcommits, which would have to call it again and test it anew.
 */
#if 0
/*
 * How long one out-of-memory decision stands, in seconds.  Within it no
 * other process is killed, so the memory of the last victim has time to
 * come back.
 */
#define VM_OOM_DECISION_SECONDS		10U

/*
 * How many decisions in a row wait for a process that is already dying and
 * still holds memory, before the killer gives up on it and kills another.
 */
#define VM_OOM_DYING_WAITS		3U

/*
 * When the out-of-memory killer last decided, in scheduler ticks, whether
 * it has decided at all, and how many decisions in a row waited for a
 * dying process instead of killing.  Guarded by pageout_lock.
 */
static uint64_t oom_decided_ticks;
static int oom_decided;
static unsigned oom_dying_waits;

static void vm_oom_sample(struct process *process, uint64_t *mapped, int *dying);

/*
 * Kills the process with the most mapped memory, sparing init and the
 * kernel.  Reports whether memory is on its way back: a process was killed,
 * or one killed earlier is still giving its memory back and is waited for.
 *
 * Every fault that waits long enough for a frame calls this, so several may
 * call at once.  One decision is made per VM_OOM_DECISION_SECONDS; a caller
 * inside that time waits for the last decision to take effect instead of
 * killing again.  A process that is already exiting or has a SIGKILL
 * pending is never chosen: killing it again frees nothing.  While such a
 * process still holds memory, the killer waits for it, at most
 * VM_OOM_DYING_WAITS decisions in a row, before it kills the next one, so
 * one burst of pressure does not kill a chain of processes.
 */
int
vm_oom_kill(
	void)
{
	struct process *process;
	struct process *victim;
	uint64_t largest;
	uint64_t mapped;
	uint64_t now;
	uint64_t interval;
	uint64_t dying_largest;
	unsigned long irq;
	unsigned waits;
	pid_t cursor;
	pid_t dying_pid;
	int dying;
	int recent;

	/* Claims this decision unless another caller made one recently. */
	now = sched_ticks();
	interval = kern_ms_to_ticks((uint64_t)VM_OOM_DECISION_SECONDS * 1000U);
	irq = spin_lock_irqsave(&pageout_lock);
	recent = oom_decided && now - oom_decided_ticks < interval;
	if (!recent) {
		oom_decided = 1;
		oom_decided_ticks = now;
	}
	spin_unlock_irqrestore(&pageout_lock, irq);

	/* The last decision's memory is still on its way: waits for it. */
	if (recent)
		return 1;

	/*
	 * Walks every process for the largest address space, setting aside
	 * the ones already on their way out.
	 */
	victim = NULL;
	largest = 0;
	dying_pid = 0;
	dying_largest = 0;
	cursor = 1;
	process = process_find_next_ref(cursor);
	while (process != NULL) {
		cursor = process->pid;
		vm_oom_sample(process, &mapped, &dying);

		/* Remembers the dying process that still holds the most. */
		if (dying) {
			if (mapped > dying_largest) {
				dying_pid = process->pid;
				dying_largest = mapped;
			}
			process_release(process);
		} else if (mapped > largest) {
			if (victim != NULL)
				process_release(victim);
			victim = process;
			largest = mapped;
		} else {
			process_release(process);
		}

		/* Moves to the next process by PID. */
		process = process_find_next_ref(cursor);
	}

	/* Counts how many decisions in a row have waited for a dying one. */
	irq = spin_lock_irqsave(&pageout_lock);
	waits = oom_dying_waits;
	if (dying_pid != 0 && (victim == NULL || waits < VM_OOM_DYING_WAITS))
		oom_dying_waits = waits + 1U;
	else
		oom_dying_waits = 0;
	spin_unlock_irqrestore(&pageout_lock, irq);

	/* Waits for a killed process that still holds memory. */
	if (dying_pid != 0 && (victim == NULL || waits < VM_OOM_DYING_WAITS)) {
		kern_logf("kern: out of memory: waiting for pid %ld to exit "
		    "(%llu bytes mapped)\n", (long)dying_pid,
		    (unsigned long long)dying_largest);
		if (victim != NULL)
			process_release(victim);
		return 1;
	}

	/* Reports that no process could be chosen. */
	if (victim == NULL)
		return 0;

	/* Kills the victim and says so. */
	kern_logf("kern: out of memory: killed pid %ld (%llu bytes mapped)\n",
	    (long)victim->pid, (unsigned long long)largest);
	(void)signal_send_process(victim, SIGKILL);
	process_release(victim);
	return 1;
}

/*
 * Reads, under the process lock, how much a process maps and whether it is
 * already on its way out: exiting, a zombie, or with a SIGKILL pending.
 */
static void
vm_oom_sample(
	struct process *process,
	uint64_t *mapped,
	int *dying)
{
	unsigned long irq;

	*mapped = 0;
	*dying = 0;

	/* The lock keeps the address space from being detached and freed. */
	irq = spin_lock_irqsave(&process->lock);

	if (process->vmspace != NULL)
		*mapped = process->vmspace->mapped_virtual_bytes;

	/* A process that is ending gives its memory back without help. */
	if (process->state == PROCESS_EXITING ||
	    process->state == PROCESS_ZOMBIE ||
	    process->state == PROCESS_DEAD)
		*dying = 1;
	if (signal_process_kill_pending_locked(process))
		*dying = 1;

	spin_unlock_irqrestore(&process->lock, irq);
}
#endif
