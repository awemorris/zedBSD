/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The kernel side of robust mutexes.
 *
 * A thread registers the head of its list of held robust mutexes with
 * thread_self(SET_ROBUST).  When the thread ends, by thread_exit() or by the
 * exit of its process, robust_release_current() walks that list in the
 * thread's own address space, marks each mutex it still holds as owner-died
 * and wakes one waiter of each.  The end of init (process 1) is the exception
 * and walks no list: the walk reads memory that may sit on a disk that is
 * gone.
 */

#include "kern/robust.h"
#include "kern/robust-logic.h"
#include "kern/atomic.h"
#include "kern/clock.h"
#include "kern/klog.h"
#include "kern/sched.h"
#include "kern/process.h"
#include "kern/thread.h"
#include "kern/uaccess.h"
#include "kern/usync.h"
#include "kern/vm-object.h"
#include "kern/vmspace.h"

#include <uapi/errno.h>
#include <uapi/thread.h>
#include <stdint.h>

/* The least seconds between two lines about walks that ran short of memory. */
#define ROBUST_SHORT_LOG_SECONDS	60U

/*
 * What the accesses of one walk need to know: the process whose address
 * space the list lives in, and whether an access ran short of memory.  It
 * exists for the length of one walk, on the walking thread's stack.
 */
struct robust_context {
	struct process *process;
	int short_memory;
};

/*
 * The second of the last line about a walk that ran short, plus one, so that
 * 0 stands for none.
 */
static atomic_uint_t robust_short_logged;

/* Forward declarations. */
static int robust_read_head(void *context, uint64_t address, struct kern_robust_head *head);
static int robust_read_link(void *context, uint64_t address, uint64_t *next);
static int robust_read_word(void *context, uint64_t address, uint32_t *word);
static int robust_write_word(void *context, uint64_t address, uint32_t word);
static void robust_wake(void *context, uint64_t address, unsigned wake_all);
static void robust_note_error(void *context, int error);
static void robust_report_short(const struct process *process);

/*
 * The accesses of a walk in the calling thread's address space.
 *
 * The reads and the write are not atomic.  The lock word of a mutex whose
 * owner ended is written by nobody but the owner, except that a waiter sets
 * the waiter flag with a compare-and-swap.  A waiter that sets the flag
 * after this walk has read the word may find the flag cleared by this
 * walk's write; but the walk wakes one waiter right after the write, and a
 * waiter that wakes takes the mutex with the flag set, so no waiter sleeps
 * for good.
 */
static const struct robust_walk_ops robust_ops = {
	robust_read_head,
	robust_read_link,
	robust_read_word,
	robust_write_word,
	robust_wake
};

/*
 * Marks the robust mutexes the calling thread still holds as owner-died.
 *
 * Every mutex the thread's registered list still holds is rewritten and
 * one waiter of each is woken; the registration is forgotten afterwards.
 */
void
robust_release_current(
	void)
{
	struct robust_context context;
	struct process *process;
	struct thread *thread;

	/* Needs a current thread. */
	thread = curthread;
	if (thread == NULL)
		return;

	/* A thread that registered no list has nothing to release. */
	if (thread->robust_head == 0)
		return;

	/* A thread without a process has no user list to walk. */
	process = thread->proc;
	if (process == NULL)
		return;

	/* A kernel thread has no user list to walk. */
	if (process == &process0)
		return;

	/*
	 * Walks the list, which lives in the thread's own address space.  The
	 * thread is marked as ending for the walk: what it marks lets others
	 * go on, so its copies may wait for memory past a kill, for a bounded
	 * time, and take frames below the floor of the faults.
	 */
	context.process = process;
	context.short_memory = 0;
	thread->vm_exit_deadline = UINT64_MAX;
	(void)robust_logic_walk(&robust_ops, &context,
	    (uint64_t)thread->robust_head, (uint32_t)thread->tid);
	thread->vm_exit_deadline = 0;

	/* Says so when the walk could not reach all of the list. */
	if (context.short_memory)
		robust_report_short(process);

	/* Forgets the list, so that a second call finds nothing to do. */
	thread->robust_head = 0;
}

/* Reads the registered head from user memory. */
static int
robust_read_head(
	void *context,
	uint64_t address,
	struct kern_robust_head *head)
{
	int error;

	/* A head beyond the address range of this kernel cannot be read. */
	if (address > (uint64_t)UINTPTR_MAX)
		return EFAULT;

	/* Copies the head out of the thread's address space. */
	error = copyin((uintptr_t)address, head, sizeof(*head));
	if (error != 0) {
		robust_note_error(context, error);
		return error;
	}

	/* Succeeded. */
	return 0;
}

/* Reads the link of a list entry, which holds a pointer to the next link. */
static int
robust_read_link(
	void *context,
	uint64_t address,
	uint64_t *next)
{
	uintptr_t pointer;
	int error;

	/* A link beyond the address range of this kernel cannot be read. */
	if (address > (uint64_t)UINTPTR_MAX)
		return EFAULT;

	/*
	 * The link may sit at any alignment: on a 64-bit target it is
	 * stored at offset 4 of a mutex.  The copy reads bytes.
	 */
	pointer = 0;
	error = copyin((uintptr_t)address, &pointer, sizeof(pointer));
	if (error != 0) {
		robust_note_error(context, error);
		return error;
	}

	/* Reports the pointer to the next link. */
	*next = (uint64_t)pointer;

	/* Succeeded. */
	return 0;
}

/* Reads a 32-bit lock word from user memory. */
static int
robust_read_word(
	void *context,
	uint64_t address,
	uint32_t *word)
{
	int error;

	/* A word beyond the address range of this kernel cannot be read. */
	if (address > (uint64_t)UINTPTR_MAX)
		return EFAULT;

	/* Copies the word out of the thread's address space. */
	error = copyin((uintptr_t)address, word, sizeof(*word));
	if (error != 0) {
		robust_note_error(context, error);
		return error;
	}

	/* Succeeded. */
	return 0;
}

/* Writes a 32-bit lock word to user memory. */
static int
robust_write_word(
	void *context,
	uint64_t address,
	uint32_t word)
{
	int error;

	/* A word beyond the address range of this kernel cannot be written. */
	if (address > (uint64_t)UINTPTR_MAX)
		return EFAULT;

	/* Copies the word into the thread's address space. */
	error = copyout(&word, (uintptr_t)address, sizeof(word));
	if (error != 0) {
		robust_note_error(context, error);
		return error;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Wakes one waiter of the mutex whose lock word is at address.
 *
 * A mutex that is shared between processes keeps its waiters under the key
 * of the object that backs the word, any other under the key of the
 * process; the waiter of each kind is woken, since the walk does not know
 * which kind this mutex is.
 */
static void
robust_wake(
	void *context,
	uint64_t address,
	unsigned wake_all)
{
	struct robust_context *walk;
	struct vm_object *shared_object;
	uintptr_t key_offset;
	uint32_t count;
	int error;

	/* Takes the process from the context the walk was given. */
	walk = context;

	/* An address beyond the range of this kernel has no waiters. */
	if (address > (uint64_t)UINTPTR_MAX)
		return;

	count = wake_all != 0U ? UINT32_MAX : 1U;

	/* Wakes a waiter of a mutex private to the process. */
	(void)usync_wake((uintptr_t)address, (uintptr_t)walk->process,
	    (uintptr_t)address, count);

	/* Looks up the object a process-shared mutex's waiters sleep on. */
	shared_object = NULL;
	key_offset = 0;
	error = vmspace_shared_mapping_key(walk->process->vmspace,
	    (uintptr_t)address, sizeof(uint32_t), &shared_object, &key_offset);
	if (error != 0)
		return;

	/* Wakes a waiter of a mutex shared between processes. */
	(void)usync_wake((uintptr_t)address, (uintptr_t)shared_object,
	    key_offset, count);
	vm_object_put(shared_object);
}

/* Remembers that an access of the walk ran short of memory. */
static void
robust_note_error(
	void *context,
	int error)
{
	struct robust_context *walk;

	/* Takes the walk from the context it was given. */
	walk = context;

	/* Only a lack of memory is worth telling: anything else is the list's fault. */
	if (error == ENOMEM)
		walk->short_memory = 1;
}

/*
 * Says that a walk ran short of memory, at most once every
 * ROBUST_SHORT_LOG_SECONDS in the whole kernel.
 */
static void
robust_report_short(
	const struct process *process)
{
	uint64_t milliseconds;
	uint64_t ticks;
	unsigned now;
	unsigned last;
	int taken;

	/* Reads the clock in seconds, plus one so that it is never 0. */
	ticks = sched_ticks();
	milliseconds = kern_ticks_to_ms(ticks);
	now = (unsigned)(milliseconds / 1000U) + 1U;

	/* Keeps quiet within the interval of the last line. */
	last = atomic_raw_load_relaxed(&robust_short_logged.value);
	if (last != 0 && now - last < ROBUST_SHORT_LOG_SECONDS)
		return;

	/* Claims the line; a thread that loses the race leaves it to the winner. */
	taken = atomic_compare_exchange(&robust_short_logged, &last, now);
	if (!taken)
		return;

	kern_logf("kern: pid %ld (%s): memory ran short, robust mutexes may stay locked\n",
	    (long)process->pid, process->command);
}
