/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The agent that a thread's heaps run their tasks in, and what goes with a
 * heap that is no work of the collector: the tasks and their end from
 * another thread or at a deadline, the lending of a heap to a thread that
 * runs no script (a borrower), the check of how deep the C stack is, the
 * compiled code kept for the heap's life, the reactions that run after a
 * native function, and the covers of the C code that runs (vm/gc.h).
 */

#define VM_SLOT_API 1

#include "vm/internal.h"
#include "base/os-time.h"
#include "userland/desktop/portable.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#if defined(__clang__) && __GCC_ATOMIC_LLONG_LOCK_FREE != 2
/*
 * Where an 8-byte atomic is not lock-free (i386), the C library's runtime
 * serializes an agent's task word (since) under a lock.  Clang notes that
 * such an operation is slower than a lock-free one, which that target
 * accepts.  The word stays within this process.
 */
#pragma clang diagnostic ignored "-Watomic-alignment"
#endif

/*
 * How much of the C stack, from the base the collector scans to, nested
 * native work may use: half of a script thread's (8 MiB), a quarter where
 * the address space is 32-bit (2 MiB).  The rest is for the recursions
 * bounded by count (the parser, JSON, regular expressions) and the
 * collector.  A thread running scripts on its own stack gets 8 MiB (2 MiB
 * on 32-bit); the main thread's default is 8 MiB.
 */
#define HEAP_STACK_BUDGET_64	(4U * 1024U * 1024U)
#define HEAP_STACK_BUDGET_32	(512U * 1024U)

/* The C stack past the budget that a realm with its headroom may use (vm_realm_headroom). */
#define HEAP_STACK_RESERVE_64	(512U * 1024U)
#define HEAP_STACK_RESERVE_32	(64U * 1024U)

/* How much further the C stack may grow before the room for pins is looked at again. */
#if VM_HEAP_NEW
#define HEAP_PINS_STEP		((size_t)64U * 1024U)
#endif

/* Whether the calling thread is one heaps are lent to (vm_thread_set_borrower): each thread's own, 0 until it is told. */
PORTABLE_THREAD_LOCAL int vm_borrower;

/* How many times a borrower entered a script or would have collected, in the process (atomic). */
static unsigned long heap_borrower_slips;

/*
 * The number the last task of any agent got (vm_agent_task_begin, atomic):
 * one count for the process, so that a number names one task of every
 * agent's and a thread that asks a task to end through a view reaches only
 * the agent that runs it.
 */
static uint32_t heap_task_last;

/* Forward declarations. */
static void heap_unit_noted(struct vm_agent *agent);
static int heap_stack_look(struct vm_realm *realm, size_t used);
static void heap_uncovered_check(struct vm_agent *agent);

/*
 * The key of a common name, for the code outside the vm directory.
 */
vm_value
vm_common_key_get(
	struct vm_heap *heap,
	unsigned which)
{
	return vm_common_key(heap, which);
}

/*
 * Reports the stack base the heap scans to now (vm_heap_set_stack_base),
 * so that a thread that runs the heap's tasks for a while can put back the
 * one it replaced.
 */
const void *
vm_heap_stack_base(
	const struct vm_heap *heap)
{
	/* The base set last. */
	return heap->stack_base;
}

/*
 * Tells whether the C stack has room for one more nested native step, for
 * the code outside the vm directory (vm_stack_step).
 */
int
vm_stack_check(
	struct vm_realm *realm)
{
	int status;

	/* The same look, from this function's frame. */
	status = vm_stack_step(realm);
	return status;
}

/*
 * Looks at the C stack's room for one more nested native step where the quick
 * look (vm_stack_step) could not say that there is some.
 *
 * Returns 0 when there is (or when no stack base is known), and VM_THROWN
 * with a RangeError when the distance from the heap's stack base is past
 * the budget, or when the pins of the running functions have no more room.
 * The frame address and the stack base are only subtracted, to give a count of
 * bytes: nothing is read from memory at either address.
 */
PORTABLE_NOINLINE int
vm_stack_look(
	struct vm_realm *realm)
{
	uintptr_t here;
	uintptr_t base;
	size_t used;
	int status;

	/* Without a base nothing can be measured. */
	if (realm->heap->stack_base == NULL)
		return 0;

	/* Lent work runs on another thread's stack: its depth is not compared with this heap's base. */
	if (vm_heap_lent_depth(realm->heap) != 0U || vm_borrower)
		return 0;

	/* The distance from the base, whichever way the stack grows. */
	here = (uintptr_t)PORTABLE_FRAME_ADDRESS();
	base = (uintptr_t)realm->heap->stack_base;
	used = (size_t)(base - here);
	if (here > base)
		used = (size_t)(here - base);

	/* Within the budget, which is 0 when there is more to look at. */
	if (used <= realm->heap->stack_budget)
		return 0;

	/* The headroom, the pins or the heap's first check: 0, or what is thrown. */
	status = heap_stack_look(realm, used);
	return status;
}

/*
 * Finds the code kept under a key, or NULL when none is.
 */
struct vm_code *
vm_heap_kept_code(
	struct vm_heap *heap,
	const void *key)
{
	unsigned index;

	for (index = 0; index < VM_KEPT_CODE_MAX; index++) {
		if (heap->kept_codes[index] != NULL && heap->kept_keys[index] == key)
			return heap->kept_codes[index];
	}
	return NULL;
}

/*
 * Keeps compiled code under a key, alive as long as the heap.
 *
 * A full table keeps nothing; the caller still has the code to run.
 */
void
vm_heap_keep_code(
	struct vm_heap *heap,
	const void *key,
	struct vm_code *code)
{
	unsigned index;

	for (index = 0; index < VM_KEPT_CODE_MAX; index++) {
		if (heap->kept_codes[index] == NULL) {
			heap->kept_keys[index] = key;
			heap->kept_codes[index] = code;
			return;
		}
	}
}

void
vm_heap_set_reactions(struct vm_heap *heap, vm_reactions reactions, void *context)
{
	heap->reactions = reactions;
	heap->reactions_context = context;
}

void
vm_heap_reactions_queued(struct vm_heap *heap)
{
	heap->reactions_queued++;
}

int
vm_heap_in_native(const struct vm_heap *heap)
{
	return heap->native_depth != 0;
}

/*
 * Sets the lender an agent's heaps are lent through (NULL: the work runs on
 * the calling thread), before the agent's first task.
 */
void
vm_agent_set_lender(
	struct vm_agent *agent,
	vm_lender lend,
	void *context)
{
	/* The lender and what it gets back. */
	agent->lend = lend;
	agent->lend_context = context;
}

/*
 * Runs a piece of work that runs no script with the heap lent to the
 * agent's lender, which runs it on its own thread while this one waits; the
 * heap does not collect meanwhile.  Without a lender, or on a thread the
 * heap is lent to already, the work runs here.  Reports the work's outcome.
 */
int
vm_heap_lend(
	struct vm_heap *heap,
	vm_lend_work work,
	void *argument)
{
	struct vm_agent *agent;
	int error;

	/* No lender, or lent already: the work is this thread's. */
	agent = heap->agent;
	if (agent->lend == NULL || vm_borrower) {
		error = work(argument);
		if (error != 0)
			return error;
		return 0;
	}

	/* Lent: no collection until the work came back. */
	vm_heap_lent_depth(heap)++;
	error = agent->lend(agent->lend_context, work, argument);
	vm_heap_lent_depth(heap)--;
#if VM_HEAP_NEW
	/* What asked for a collection meanwhile says so again. */
	heap_due_raise(&heap->space, 0);
#endif
	if (error != 0)
		return error;

	/* Succeeded: the work ran. */
	return 0;
}

/* Tells whether the heap is lent to another thread now (the lending thread's question). */
int
vm_heap_lent(
	const struct vm_heap *heap)
{
	/* Not lent. */
	if (vm_heap_lent_depth(heap) == 0U)
		return 0;

	/* Lent. */
	return 1;
}

/*
 * Marks the calling thread as one heaps are lent to (nonzero) or not: it
 * never collects and its vm_heap_lend runs the work at once.
 */
void
vm_thread_set_borrower(
	int borrower)
{
	/* The thread's mark, 0 or 1. */
	vm_borrower = 0;
	if (borrower)
		vm_borrower = 1;
}

/* Tells whether the calling thread is one heaps are lent to. */
int
vm_thread_is_borrower(void)
{
	/* The thread's mark. */
	return vm_borrower;
}

/* Counts a script entered on a borrower thread (a work lent must run none). */
void
vm_borrower_entry(void)
{
	/* Only a borrower's entry counts. */
	if (vm_borrower)
		portable_atomic_fetch_add(&heap_borrower_slips, 1UL, PORTABLE_RELAXED);
}

/*
 * Counts a collection a borrower thread would have begun: a work lent must
 * need none.
 */
void
vm_borrower_slipped(void)
{
	/* One more, for the tests that look for them. */
	portable_atomic_fetch_add(&heap_borrower_slips, 1UL, PORTABLE_RELAXED);
}

/*
 * Reports how many times, in the process, a borrower thread entered a
 * script or would have collected (neither should ever happen).
 */
unsigned long
vm_borrower_slips(void)
{
	/* The count. */
	return portable_atomic_load(&heap_borrower_slips, PORTABLE_RELAXED);
}

/*
 * Gives a native its cover: the word that, wherever it calls a script, it
 * keeps every cell it uses after the call in a pinned slot (vm/gc.h).  self
 * is the native that asks.
 *
 * One that the engine did not call, but other C code by its name, gets none:
 * the stretch of C code is another's then.
 */
struct vm_cover
vm_cover_native(
	struct vm_realm *realm,
	vm_native self)
{
	struct vm_agent *agent;
	struct vm_segment *segment;
	struct vm_cover cover;

	/* The native the engine called last, if none of a script's code runs above it. */
	agent = realm->heap->agent;
	segment = agent->segment;
	if (segment == NULL || segment->native != self)
		return VM_COVER_NONE;

	/* The first to ask in this call of the native numbers it. */
	if (segment->number == 0U) {
		agent->segments++;
		segment->number = agent->segments;
	}

	/* Succeeded: the cover is good until the native returns. */
	cover.agent = agent;
	cover.segment = segment->number;
	return cover;
}

/*
 * Begins a piece of the host's work and gives its cover, or none when it is
 * begun inside another or under a script (vm/gc.h).  The caller gives what it
 * got to vm_cover_task_end, on every way out.
 */
struct vm_cover
vm_cover_task_begin(
	struct vm_heap *heap)
{
	struct vm_agent *agent;
	struct vm_cover cover;

	/* Inside another piece of work, or C code or a script below this has calls that are not over. */
	agent = heap->agent;
	if (agent->task_segment.number != 0U || agent->calls != 0U)
		return VM_COVER_NONE;

	/* Nothing is called, so nothing is waited for. */
	heap_uncovered_check(agent);

	/* The stretch of C code that begins, and its thread. */
	agent->segments++;
	agent->task_segment.number = agent->segments;
	agent->segment = &agent->task_segment;
	agent->began_on = &vm_borrower;

	/* Succeeded: the cover is good until the work ends. */
	cover.agent = agent;
	cover.segment = agent->task_segment.number;
	return cover;
}

/*
 * Ends the piece of the host's work that vm_cover_task_begin gave a cover
 * for; no cover ends nothing.
 */
void
vm_cover_task_end(
	struct vm_heap *heap,
	struct vm_cover cover)
{
	struct vm_agent *agent;
	int is_here;

	/* The work that got no cover is a part of what it was begun in. */
	agent = heap->agent;
	if (cover.segment == 0U || cover.agent != agent || cover.segment != agent->task_segment.number)
		return;

	/* On another thread it ends nothing. */
	is_here = vm_cover_task_check(agent);
	if (!is_here)
		return;

	/* Every call returned, and nothing is waited for. */
	VM_COVER_CHECK(agent->calls == 0U);
	heap_uncovered_check(agent);

	/* No stretch of C code runs, and the cover is no longer good. */
	agent->task_segment.number = 0U;
	agent->segment = NULL;
	agent->began_on = NULL;
}

/*
 * Tells whether the calling thread is the one that began the agent's piece of
 * the host's work: a thread's own variable has an address of its own.  On any
 * other the cover of that work is none.
 */
int
vm_cover_task_check(
	const struct vm_agent *agent)
{
	int is_here;

	/* A cover that went to another thread is a fault of the host's. */
	is_here = agent->began_on == &vm_borrower;
	VM_COVER_CHECK(is_here);
	return is_here;
}

/*
 * Makes an agent with no task, no request and no deadline.
 */
void
vm_agent_init(
	struct vm_agent *agent)
{
	/* Nothing runs, nothing is asked. */
	memset(agent, 0, sizeof(*agent));
}

/*
 * Begins a task of the agent's thread: gives it the process's next number
 * (never 0 nor VM_AGENT_DEADLINE, and no other agent's task has it) and
 * forgets any request to end an earlier task.
 * Returns the number, which vm_agent_task_current reports to the other
 * threads until vm_agent_task_end.
 */
uint32_t
vm_agent_task_begin(
	struct vm_agent *agent)
{
	uint64_t since;
	uint32_t task;
	uint32_t next;

	/* The process's next number; 0 means no task and the deadline and look marks are no task's, so the count skips them when it wraps. */
	do {
		task = portable_atomic_add_fetch(&heap_task_last, 1U, PORTABLE_RELAXED);
	} while (task == 0U || task == VM_AGENT_DEADLINE || task == VM_AGENT_LOOK);
	agent->deadline_ns = 0;

	/* When it began, with its number, for the threads that ask how long it runs (vm_agent_task_since). */
	since = ((uint64_t)(uint32_t)(wb_os_monotonic_ns() / 1000000U) << 32) | (uint64_t)task;
	portable_atomic_store(&agent->since, since, PORTABLE_RELEASE);

	/*
	 * The old request goes before the new number is seen: a thread that
	 * reads the new number (acquire) and asks for it stores after this
	 * clearing, so its request stays.  Pending collection signals remain set.
	 */
	next = 0U;
	if (agent->due_heaps != 0U || (agent->body_heaps != 0U && agent->uncovered == 0U))
		next = VM_AGENT_LOOK;
	portable_atomic_store(&agent->terminate, next, PORTABLE_RELAXED);
	portable_atomic_store(&agent->task, task, PORTABLE_RELEASE);

	/* Succeeded: the task runs under its number. */
	return task;
}

/*
 * Ends the agent's thread's task: no task runs until the next
 * vm_agent_task_begin, and a request to end it or its deadline is put
 * back to none.
 */
void
vm_agent_task_end(
	struct vm_agent *agent)
{
	/* No task runs, and nothing is asked of one (a late request names a task that is gone). */
	portable_atomic_store(&agent->since, 0U, PORTABLE_RELEASE);
	portable_atomic_store(&agent->task, 0U, PORTABLE_RELEASE);
	portable_atomic_store(&agent->terminate, 0U, PORTABLE_RELAXED);
	agent->deadline_ns = 0;
}

/*
 * Reports the number of the task the agent's thread runs, 0 between
 * tasks.  Any thread may call it; the number is what
 * vm_agent_request_termination takes.
 */
uint32_t
vm_agent_task_current(
	struct vm_agent *agent)
{
	uint32_t task;

	/* The number the agent's thread published. */
	task = portable_atomic_load(&agent->task, PORTABLE_ACQUIRE);

	/* Succeeded: the task that runs now, or 0. */
	return task;
}

/*
 * Reports whether the agent's thread runs a task (1) or not (0), from any
 * thread: *task the running task's number (what
 * vm_agent_request_termination takes) and *milliseconds how long it has
 * run, both 0 between tasks.
 */
int
vm_agent_task_since(
	struct vm_agent *agent,
	uint32_t *task,
	uint32_t *milliseconds)
{
	uint64_t since;
	uint32_t now;

	/* The number and the moment, as one word. */
	since = portable_atomic_load(&agent->since, PORTABLE_ACQUIRE);
	*task = (uint32_t)since;
	*milliseconds = 0U;
	if (since == 0U)
		return 0;

	/* How long, on the clock cut as the moment was (the difference survives the cut). */
	now = (uint32_t)(wb_os_monotonic_ns() / 1000000U);
	*milliseconds = now - (uint32_t)(since >> 32);

	/* Succeeded: a task runs. */
	return 1;
}

/*
 * Has the agent run its units of work (vm_agent_unit_begin) and tell each
 * one's length to a hook when it ends, or none again (NULL).  Set before
 * the agent's first task.
 */
void
vm_agent_set_unit_hook(
	struct vm_agent *agent,
	vm_unit_hook hook,
	void *context)
{
	/* The hook, and what it is given. */
	agent->unit_hook = hook;
	agent->unit_context = context;
}

/*
 * Begins a unit of work of the agent's thread (a timer's callback, a
 * network callback, an event's dispatch, a microtask checkpoint, or with
 * weak a phase of the round that runs the units: the layout, the parse):
 * a task of its own, numbered and timed, so that the long one is told from
 * the many.  A unit begun inside a task (another unit, or one the caller
 * began with vm_agent_task_begin) is part of it and is no task of its own,
 * but for a phase, which ends where a unit begins in it (what it ran so
 * far is told) and goes on, as a new task, when that unit ends.  An agent
 * with no hook runs no units.
 * Returns the agent when the unit began (vm_agent_unit_end takes it), else
 * NULL.
 */
struct vm_agent *
vm_agent_unit_begin(
	struct vm_agent *agent,
	int weak)
{
	/* An agent that counts no units. */
	if (agent->unit_hook == NULL)
		return NULL;

	/* Inside a task: part of it, unless a phase gives way to a unit. */
	if (vm_agent_task_current(agent) != 0U) {
		if (agent->unit_weak == 0U || weak)
			return NULL;
		heap_unit_noted(agent);
		vm_agent_task_end(agent);
		agent->unit_resume = 1U;
		agent->unit_weak = 0U;
	} else {
		agent->unit_weak = 0U;
		agent->unit_resume = 0U;
		if (weak)
			agent->unit_weak = 1U;
	}

	/* The unit's task, timed. */
	agent->unit_started_ns = wb_os_monotonic_ns();
	vm_agent_task_begin(agent);

	/* Succeeded: the unit runs. */
	return agent;
}

/*
 * Ends the unit vm_agent_unit_begin began (NULL: none began, nothing
 * ends): its length is told, and the phase it interrupted goes on.
 */
void
vm_agent_unit_end(
	struct vm_agent *began)
{
	/* A unit that did not begin. */
	if (began == NULL)
		return;

	/* The length, and the task goes. */
	heap_unit_noted(began);
	vm_agent_task_end(began);
	began->unit_weak = 0U;

	/* The phase this unit interrupted goes on as a task of its own. */
	if (began->unit_resume != 0U) {
		began->unit_resume = 0U;
		began->unit_weak = 1U;
		began->unit_started_ns = wb_os_monotonic_ns();
		vm_agent_task_begin(began);
	}
}

/*
 * Asks the agent's task numbered task to end, from any thread.  The task
 * leaves with VM_TERMINATED at the engine's next look; a number that is
 * not the running task's (it ended, or another began) ends nothing, and 0
 * asks nothing.
 */
void
vm_agent_request_termination(
	struct vm_agent *agent,
	uint32_t task)
{
	/* No task is no request. */
	if (task == 0U || task == VM_AGENT_DEADLINE || task == VM_AGENT_LOOK)
		return;

	/* The request, which the agent's thread reads at its next look. */
	portable_atomic_store(&agent->terminate, task, PORTABLE_RELAXED);
}

/*
 * Gives the running task of the agent's thread a deadline so many
 * milliseconds from now (an unload handler's time): the engine's looks then
 * read the clock, and the task leaves with VM_TERMINATED at it.  For the
 * agent's thread, inside a task; the task's end clears it.
 */
void
vm_agent_set_deadline(
	struct vm_agent *agent,
	uint32_t milliseconds)
{
	uint32_t expected;

	/* The moment, and the mark that sends the engine's looks to it (replacing 0 or LOOK, never a termination request). */
	agent->deadline_ns = wb_os_monotonic_ns() + (uint64_t)milliseconds * 1000000U;
	expected = 0U;
	if (!portable_atomic_compare_exchange(&agent->terminate, &expected, VM_AGENT_DEADLINE, 0, PORTABLE_RELAXED,
	    PORTABLE_RELAXED) && expected == VM_AGENT_LOOK) {
		(void)portable_atomic_compare_exchange(&agent->terminate, &expected, VM_AGENT_DEADLINE, 0, PORTABLE_RELAXED,
		    PORTABLE_RELAXED);
	}
}

/*
 * Takes the deadline of the running task away (its handler ended in time).
 * For the agent's thread.
 */
void
vm_agent_clear_deadline(
	struct vm_agent *agent)
{
	uint32_t expected;
	uint32_t next;

	/* No deadline, and the mark goes unless a request replaced it; restore LOOK if collection work waits. */
	agent->deadline_ns = 0;
	next = 0U;
	if (agent->due_heaps != 0U || (agent->body_heaps != 0U && agent->uncovered == 0U))
		next = VM_AGENT_LOOK;
	expected = VM_AGENT_DEADLINE;
	(void)portable_atomic_compare_exchange(&agent->terminate, &expected, next, 0, PORTABLE_RELAXED, PORTABLE_RELAXED);
}

/*
 * Reports whether the running task's deadline has come (1) or not, or there
 * is none (0).  For the agent's thread.
 */
int
vm_agent_deadline_passed(
	struct vm_agent *agent)
{
	uint64_t now;

	/* No deadline never passes. */
	if (agent->deadline_ns == 0U)
		return 0;

	/* The clock against it. */
	now = wb_os_monotonic_ns();
	if (now < agent->deadline_ns)
		return 0;

	/* The deadline has come. */
	return 1;
}

/*
 * Has the heap's tasks run in an agent its user shares among heaps (the
 * pages of a view), or in its own again (NULL).  The agent must outlive
 * the heap's use of it.
 */
void
vm_heap_set_agent(
	struct vm_heap *heap,
	struct vm_agent *agent)
{
	struct vm_agent *target;
#if VM_HEAP_NEW
	uint32_t expected;
#endif

	/* The shared agent, or the heap's own. */
	target = &heap->own_agent;
	if (agent != NULL)
		target = agent;

#if VM_HEAP_NEW
	/* Moves any pending collection counts from the old agent to the new one. */
	if (heap->agent != target) {
		if (heap->body_counted) {
			if (heap->agent->body_heaps != 0U)
				heap->agent->body_heaps--;
			target->body_heaps++;
		}
		if (heap->due_counted) {
			if (heap->agent->due_heaps != 0U)
				heap->agent->due_heaps--;
			target->due_heaps++;
		}
		if (target->due_heaps != 0U || (target->body_heaps != 0U && target->uncovered == 0U)) {
			expected = 0U;
			(void)portable_atomic_compare_exchange(&target->terminate, &expected, VM_AGENT_LOOK, 0, PORTABLE_RELAXED,
			    PORTABLE_RELAXED);
		}
	}
#endif
	heap->agent = target;
#if VM_HEAP_NEW
	heap->space.verify_deadline = &target->deadline_ns;
#endif
}

/* Reports the agent the heap's tasks run in. */
struct vm_agent *
vm_heap_agent(
	struct vm_heap *heap)
{
	/* The agent in use. */
	return heap->agent;
}

/* Begins a task in the heap's agent (vm_agent_task_begin). */
uint32_t
vm_heap_task_begin(
	struct vm_heap *heap)
{
	uint32_t task;

	/* The agent's next task. */
	task = vm_agent_task_begin(heap->agent);

	/* Succeeded: its number. */
	return task;
}

/* Ends the task of the heap's agent (vm_agent_task_end). */
void
vm_heap_task_end(
	struct vm_heap *heap)
{
	/* The agent's task ends. */
	vm_agent_task_end(heap->agent);
}

/* Reports the task the heap's agent runs, from any thread (vm_agent_task_current). */
uint32_t
vm_heap_task_current(
	struct vm_heap *heap)
{
	uint32_t task;

	/* The agent's number. */
	task = vm_agent_task_current(heap->agent);

	/* Succeeded: the task, or 0. */
	return task;
}

/* Asks the task of the heap's agent to end, from any thread (vm_agent_request_termination). */
void
vm_heap_request_termination(
	struct vm_heap *heap,
	uint32_t task)
{
	/* The agent's request. */
	vm_agent_request_termination(heap->agent, task);
}

/*
 * Reports VM_TERMINATED when the task the heap's thread runs is asked to
 * end, 0 otherwise.  For the heap's thread: the native functions that run
 * long without calling scripts call it now and then.
 */
int
vm_heap_check_termination(
	struct vm_heap *heap)
{
	int status;

	/* The engine's own look. */
	status = vm_termination_poll(heap);
	if (status != 0)
		return status;

	/* Succeeded: the task goes on. */
	return 0;
}

/*
 * Counts one step of a long native function (an element of a sort, of
 * JSON or of an array method's walk, a copy of a string) and, every few
 * thousand steps, reports VM_TERMINATED when the task was asked to end.
 * For the heap's thread; 0 when the task goes on.
 */
int
vm_heap_count_step(
	struct vm_heap *heap)
{
	int status;

	/* Most steps only count. */
	heap->steps++;
	if ((heap->steps & VM_STEPS_MASK) != 0U)
		return 0;

	/* Now and then, the look. */
	status = vm_termination_poll(heap);
	if (status != 0)
		return status;

	/* Succeeded: the task goes on. */
	return 0;
}

/* Tells the unit's hook how long the running unit ran (a phase's is not counted as a task of its own). */
static void
heap_unit_noted(
	struct vm_agent *agent)
{
	uint64_t now;
	int64_t length;

	/* The length, in microseconds. */
	now = wb_os_monotonic_ns();
	length = 0;
	if (now > agent->unit_started_ns)
		length = (int64_t)((now - agent->unit_started_ns) / 1000U);

	/* The hook counts it. */
	agent->unit_hook(agent->unit_context, length, agent->unit_weak == 0U);
}

/*
 * Tells whether a realm has room for one more nested native step when used
 * bytes of the C stack are past the heap's budget, or the heap has none now.
 * Returns what vm_stack_check does.
 */
static PORTABLE_NOINLINE int
heap_stack_look(
	struct vm_realm *realm,
	size_t used)
{
	size_t budget;
	int is_short;

	/* The budget for the address space. */
	budget = HEAP_STACK_BUDGET_64;
	if (sizeof(void *) < 8U)
		budget = HEAP_STACK_BUDGET_32;

	/* It is the heap's as long as the pins of the running functions have room. */
	is_short = heap_pins_short(realm->heap);
	if (!is_short)
		realm->heap->stack_budget = budget;
#if VM_HEAP_NEW
	/* The room for pins is looked at again when that much more of the stack is in use. */
	if (!is_short && used + HEAP_PINS_STEP < budget)
		realm->heap->stack_budget = used + HEAP_PINS_STEP;
#endif

	/* A realm with its headroom has more of the stack, and goes on without the room for pins: only built-ins run. */
	if (realm->headroom) {
		is_short = 0;
		budget += HEAP_STACK_RESERVE_64;
		if (sizeof(void *) < 8U)
			budget = HEAP_STACK_BUDGET_32 + HEAP_STACK_RESERVE_32;
	}

	/* Room for one more step. */
	if (used <= budget && !is_short)
		return 0;

	/* Past it: a stack overflow for the script. */
	return vm_throw_stack_overflow(realm);
}

/*
 * Checks, where a piece of the host's work begins or ends, that no call is
 * counted as one without a cover.  A program that is no test says so and
 * counts anew, for a wrong count would otherwise keep cells for ever; but
 * where a call is counted as running, the C code below it may hold cells, and
 * the count stays.
 */
static void
heap_uncovered_check(
	struct vm_agent *agent)
{
	/* The count agrees. */
	if (agent->uncovered == 0U)
		return;

	/* A call ended without its count. */
	VM_COVER_CHECK(agent->uncovered == 0U);
	if (agent->calls != 0U)
		return;

	/* None runs, so none is waited for. */
	fprintf(stderr, "browser: gc: %lu calls without a cover are counted while none runs\n", (unsigned long)agent->uncovered);
	agent->uncovered = 0U;
}
