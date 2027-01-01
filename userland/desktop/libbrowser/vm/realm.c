/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Realms: the global object and the intrinsic objects every object of a
 * script is made from.
 *
 * The first pass makes the skeleton: Object.prototype (the end of every
 * chain), Function.prototype and Array.prototype, and a global object
 * with globalThis.  The constructors and their methods arrive with the
 * built-ins.  A realm also keeps the promises rejected while unhandled, and
 * the heap the queue of microtasks its embedder's checkpoints run.
 */

#define VM_SLOT_API 1

#include "vm/internal.h"
#include "base/os-system.h"

#include <assert.h>
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* How many 64-bit slots the VM stack of a realm has (2 MiB). */
#define REALM_STACK_SLOTS (256U * 1024U)

/* The slots past those kept back from scripts, lent while a value made later is made (vm_realm_headroom). */
#define REALM_STACK_RESERVE (8U * 1024U)

/* The slots committed when a realm is made (64 KiB); the rest of the stack is reserved and committed as runs go deeper. */
#define REALM_STACK_FIRST (8U * 1024U)

/* The bytes of address space a realm's VM stack reserves. */
#define REALM_STACK_BYTES ((size_t)(REALM_STACK_SLOTS + REALM_STACK_RESERVE) * sizeof(vm_value))

static void realm_cell_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static void realm_cell_finalize(struct vm_heap *heap, struct vm_cell *cell);

/* A managed realm owns its C stack and host until no cell reaches it. */
static const struct vm_cell_type realm_type = {
    "realm", realm_cell_trace, realm_cell_finalize, VM_CELL_PRETENURE};

/* The descriptions of the well-known symbols, in the order of enum vm_well_known. */
static const char *const realm_symbol_names[VM_SYMBOLS] = {
    "Symbol.asyncIterator",
    "Symbol.hasInstance",
    "Symbol.isConcatSpreadable",
    "Symbol.iterator",
    "Symbol.match",
    "Symbol.matchAll",
    "Symbol.replace",
    "Symbol.search",
    "Symbol.species",
    "Symbol.split",
    "Symbol.toPrimitive",
    "Symbol.toStringTag",
    "Symbol.unscopables",
    "Symbol.dispose",
    "Symbol.asyncDispose"};

static int realm_create(struct vm_heap *heap, int managed, struct vm_realm **realm);
static struct vm_realm *realm_record_make(struct vm_heap *heap);
static void realm_record_free(struct vm_realm *realm);
static void realm_release(struct vm_realm *realm);
static int realm_fill(struct vm_realm *realm);
static void realm_trace(struct vm_heap *heap, void *context);
static void realm_visit(struct vm_visitor *visitor, void *context);
static int realm_empty_function(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int realm_define_value(struct vm_realm *realm, const char *name, vm_value value);
static void realm_report_rejections(struct vm_realm *realm, vm_job_report report, void *context);
static int realm_add_rejection(struct vm_realm *realm, const struct vm_rejection *record);
static int realm_rejection_muted(const struct vm_realm *realm, vm_value reason, vm_value thrown_source);
static vm_value realm_error_source(vm_value reason);
static struct vm_realm *realm_callable_realm(vm_value value, struct vm_realm *fallback);
static struct vm_realm *realm_job_owner(struct vm_realm *realm, vm_value callback);
static int realm_run_jobs(struct vm_cover cover, struct vm_realm *realm, vm_job_report report, vm_job_failure failure, void *context);
static void realm_jobs_drop(struct vm_heap *heap);
static void realm_jobs_forget(struct vm_realm *realm);
static void realm_finalizations_retire(struct vm_realm *realm);
static void realm_finalizations_forget(struct vm_finalization *first, const struct vm_realm *realm);
static void realm_finalization_unlink(struct vm_heap *heap, struct vm_finalization *finalization);
static int realm_make_symbols(struct vm_realm *realm);

/*
 * Makes an explicitly owned primary realm with a permanent tracer.
 */
int
vm_realm_create(
	struct vm_heap *heap,
	struct vm_realm **realm)
{
	int error;

	/* Builds the primary realm with its existing explicit lifetime. */
	error = realm_create(heap, 0, realm);
	if (error != 0)
		return error;

	/* Succeeded: the embedder owns the primary realm. */
	return 0;
}

/*
 * Makes a child realm retained by functions, globals and embedding cells.
 */
int
vm_realm_create_managed(
	struct vm_heap *heap,
	struct vm_realm **realm)
{
	int error;

	/* Builds the child as a cell, so raw execution pointers are GC roots. */
	error = realm_create(heap, 1, realm);
	if (error != 0)
		return error;

	/* Succeeded: traced references own the child realm. */
	return 0;
}

/*
 * Releases an explicitly owned primary realm; managed realms belong to GC.
 */
void
vm_realm_destroy(
	struct vm_realm *realm)
{
	struct vm_heap *heap;

	/* A missing realm has no resources; the heap owns every managed realm. */
	if (realm == NULL || realm->managed)
		return;

	/* A heap that shares its agent with none, and runs nothing, has no call from C code left in the counts. */
	heap = realm->heap;
	if (heap->agent == &heap->own_agent && heap->running == NULL && heap->native_depth == 0U)
		VM_COVER_CHECK(heap->agent->calls == 0U && heap->agent->uncovered == 0U);

	/* The agent's queue no longer refers to it. */
	vm_jobs_retire(realm);
	realm_jobs_forget(realm);

	/* No collection visits it any more, before its C resources and record are freed. */
	vm_root_remove(realm->heap, realm_visit, realm);
	realm_release(realm);
	realm_record_free(realm);

	/* Succeeded: only the heap's remaining object references survive. */
	return;
}

/*
 * Lends a realm the stack room kept back from scripts (on), or takes it back
 * (off, once the stack is as it was when it was lent): the VM stack's last
 * slots, a few more entries of the interpreter from C and more of the C
 * stack.  A value made later is made with it, so that the built-ins written
 * in the language that make it run even when a script used up the stack
 * and a read of the name does what it would have done with room to spare.
 */
void
vm_realm_headroom(
	struct vm_realm *realm,
	int on)
{
	/* The VM stack's slots past the scripts' limit. */
	if (on) {
		realm->stack_capacity += REALM_STACK_RESERVE;
	} else {
		realm->stack_capacity -= REALM_STACK_RESERVE;
	}

	/* The interpreter's entries and the C stack (vm_stack_check) look at the flag. */
	realm->headroom = on;
}

/*
 * Commits the VM stack's slots below need before a frame is written there,
 * doubling what is committed so that a deep run commits a few times.  The
 * slots stay committed until the realm is released.  Returns 0, or ENOMEM
 * when the system would not commit more (nothing changed).
 */
int
vm_realm_stack_commit(
	struct vm_realm *realm,
	uint32_t need)
{
	uint32_t total;
	uint32_t want;
	int error;

	/* Nothing to do when the slots are committed already. */
	if (need <= realm->stack_committed)
		return 0;

	/* Twice what is committed, or more when the frame needs it, but never past the stack. */
	total = REALM_STACK_SLOTS + REALM_STACK_RESERVE;
	if (need > total)
		return ENOMEM;
	want = realm->stack_committed;
	while (want < need)
		want = want > total / 2U ? total : want * 2U;

	/* The slots past those committed. */
	error = wb_os_commit(realm->stack, (size_t)realm->stack_committed * sizeof(vm_value),
	    (size_t)(want - realm->stack_committed) * sizeof(vm_value));
	if (error != 0)
		return error;
	realm->stack_committed = want;

	/* Succeeded: frames up to need may be written. */
	return 0;
}

/*
 * Tells the realm a callable value runs in: a bound function's target's,
 * and the fallback when the value is not a function with a realm of its
 * own (a proxy, a value that cannot be called).
 */
static struct vm_realm *
realm_callable_realm(
	vm_value value,
	struct vm_realm *fallback)
{
	struct vm_function *function;
	struct vm_object *object;
	unsigned hops;

	/* A bound function is followed to its target, a bounded number of times. */
	for (hops = 0; hops < 16U; hops++) {
		if (!vm_value_is_callable(value))
			return fallback;
		object = vm_object_of(value);
		if (object->kind == VM_KIND_PROXY)
			return fallback;
		function = vm_function_of(value);
		if (function->bound_target != VM_VALUE_UNDEFINED) {
			value = function->bound_target;
			continue;
		}

		/* The function's own realm. */
		if (function->realm == NULL)
			return fallback;
		return function->realm;
	}

	/* A chain too long to follow runs where it was queued. */
	return fallback;
}

/*
 * Tells the realm a microtask runs in: the realm of the function it
 * calls (of the handler a promise's reaction runs, of the async function
 * an await resumes), the realm it was queued in when it has none.
 */
static struct vm_realm *
realm_job_owner(
	struct vm_realm *realm,
	vm_value callback)
{
	struct vm_promise_job *job;
	struct vm_cell *cell;
	struct vm_realm *owner;
	vm_value handler;

	/* A job that is not a cell is not a function either. */
	if (!vm_value_is_cell(callback))
		return realm;

	/* A function to call. */
	cell = vm_value_as_cell(callback);
	if (cell->type != &vm_promise_job_type) {
		owner = realm_callable_realm(callback, realm);
		return owner->jobs_retired ? realm : owner;
	}

	/* An await resumes its async function in the function's realm. */
	job = vm_promise_job_of(callback);
	if (job->kind == VM_JOB_AWAIT) {
		if (job->generator == NULL || job->generator->function == NULL || job->generator->function->realm == NULL)
			return realm;
		owner = job->generator->function->realm;
		return owner->jobs_retired ? realm : owner;
	}

	/* A reaction or a thenable's job runs the handler it calls in the handler's realm. */
	handler = job->on_fulfilled;
	if (job->rejected)
		handler = job->on_rejected;
	owner = realm_callable_realm(handler, realm);

	/* A retired realm's functions run where its microtasks were taken over. */
	return owner->jobs_retired ? realm : owner;
}

/*
 * Adds a callback microtask to the end of the agent's queue for the next
 * checkpoint.  The microtask runs in the realm of the function it calls;
 * the script that runs now is its incumbent.
 */
int
vm_enqueue_job(
	struct vm_realm *realm,
	vm_value callback,
	vm_value argument)
{
	int error;

	/* The incumbent and the task's state are the ones of now. */
	error = vm_enqueue_job_from(realm, callback, argument, vm_incumbent_realm(realm->heap), realm->heap->task_state);
	if (error != 0)
		return error;

	/* Succeeded: the job waits for the next checkpoint. */
	return 0;
}

/*
 * Adds a callback microtask as vm_enqueue_job does, with the incumbent (NULL
 * for none) and the task state (VM_VALUE_UNDEFINED for none) the caller took
 * earlier: a promise's reaction keeps the ones of when it was added, not of
 * when the promise settled.
 */
int
vm_enqueue_job_from(
	struct vm_realm *realm,
	vm_value callback,
	vm_value argument,
	struct vm_realm *incumbent,
	vm_value task_state)
{
	struct vm_job job;
	int error;

	/* A retired realm's microtasks run in the realm that took them over. */
	while (realm->job_target != NULL)
		realm = realm->job_target;

	/* A realm that was retired itself queues nothing. */
	if (realm->jobs_retired)
		return 0;

	/* The job goes to the end of the queue, which the heap keeps alive. */
	job.callback = callback;
	job.argument = argument;
	job.realm = realm_job_owner(realm, callback);
	job.incumbent = incumbent;
	job.task_state = task_state;
	error = wb_vector_push(&realm->heap->jobs, &job);
	if (error != 0)
		return error;

	/* Succeeded: the job waits for the next checkpoint. */
	return 0;
}

/*
 * Reads the state of the task whose script runs, VM_VALUE_UNDEFINED for none.
 */
vm_value
vm_task_state(
	const struct vm_heap *heap)
{
	/* Succeeded: what the embedder put, or a microtask brought. */
	return heap->task_state;
}

/*
 * Puts the state of the task whose script runs: the script and the microtasks
 * it asks for have it.  VM_VALUE_UNDEFINED is none.
 */
void
vm_set_task_state(
	struct vm_heap *heap,
	vm_value state)
{
	/* A root of the heap's (vm_jobs_trace), so no barrier is needed. */
	heap->task_state = state;
}

/*
 * Reads the embedder's table of the agent's private names, VM_VALUE_UNDEFINED
 * before it puts one.
 */
vm_value
vm_private_names(
	const struct vm_heap *heap)
{
	/* Succeeded: the table the embedder put. */
	return heap->private_names;
}

/*
 * Puts the embedder's table of the agent's private names, which the heap keeps
 * for as long as it lives.
 */
void
vm_set_private_names(
	struct vm_heap *heap,
	vm_value names)
{
	/* A root of the heap's (vm_jobs_trace), so no barrier is needed. */
	heap->private_names = names;
}

/*
 * Makes the agent's queue of a heap.
 */
void
vm_jobs_init(
	struct vm_heap *heap)
{
	/* An empty queue and an empty list of realms with rejections. */
	wb_vector_init(&heap->jobs, sizeof(struct vm_job));
	heap->script_depth = 0;
	wb_vector_init(&heap->rejecting, sizeof(struct vm_realm *));
	heap->rejection_numbers = 0;
	heap->jobs_running = 0;
	heap->jobs_generation = 0;
	wb_vector_init(&heap->kept, sizeof(vm_value));
	heap->kept_epoch = 1;
	heap->finalizing = NULL;
	heap->finalizing_last = NULL;
	heap->finalizations = NULL;
	heap->running = NULL;
	heap->incumbent = NULL;
	heap->incumbent_floor = NULL;
	heap->head.incumbent_saved = NULL;
	heap->task_state = VM_VALUE_UNDEFINED;
	heap->private_names = VM_VALUE_UNDEFINED;
}

/*
 * Releases the agent's queue of a heap.
 */
void
vm_jobs_release(
	struct vm_heap *heap)
{
	/* The buffers only: the cells they name belong to the heap. */
	wb_vector_release(&heap->jobs);
	wb_vector_release(&heap->rejecting);
	wb_vector_release(&heap->kept);
}

/*
 * Keeps a value alive until the running job ends, once for a holder whose
 * note of the job it did so for is *epoch.
 */
int
vm_kept_add(
	struct vm_heap *heap,
	vm_value value,
	uint64_t *epoch)
{
	int error;

	/* The holder's value is among those the job keeps already. */
	if (*epoch == heap->kept_epoch)
		return 0;

	/* A root from now on (vm_jobs_trace), so no barrier is needed. */
	error = wb_vector_push(&heap->kept, &value);
	if (error != 0)
		return error;

	/* The holder asks no more in this job. */
	*epoch = heap->kept_epoch;

	/* Succeeded: no collection before the job ends takes the value. */
	return 0;
}

/*
 * Forgets what the jobs before now kept.
 */
void
vm_kept_clear(
	struct vm_heap *heap)
{
	/* The next number makes every holder's note one of a job that ended. */
	wb_vector_clear(&heap->kept);
	heap->kept_epoch++;
}

/*
 * Puts a new FinalizationRegistry's state among the heap's.  Its calls run in
 * the realm of its cleanup function, as HTML has it, and the script that runs
 * now is their incumbent.
 */
void
vm_finalization_add(
	struct vm_heap *heap,
	struct vm_finalization *made,
	vm_value cleanup,
	struct vm_realm *realm)
{
	struct vm_realm *owner;

	/* A function of a realm that was retired is never called. */
	owner = realm_callable_realm(cleanup, realm);
	made->realm = owner;
	if (owner->jobs_retired)
		made->realm = NULL;

	/* The incumbent goes with the calls. */
	made->incumbent = NULL;
	if (made->realm != NULL)
		made->incumbent = vm_incumbent_realm(heap);

	/* No target of it died yet. */
	made->waits = 0;
	made->previous = NULL;
	made->next = heap->finalizations;
	if (made->next != NULL)
		made->next->previous = made;
	heap->finalizations = made;
}

/*
 * Puts a registry's state last among those that wait for their calls.  A
 * collection may be running: nothing but the lists changes.
 */
void
vm_finalization_wait(
	struct vm_heap *heap,
	struct vm_finalization *finalization)
{
	/* Off the list it is in. */
	realm_finalization_unlink(heap, finalization);

	/* The last of those that wait. */
	finalization->waits = 1;
	finalization->next = NULL;
	finalization->previous = heap->finalizing_last;
	if (finalization->previous != NULL)
		finalization->previous->next = finalization;
	else
		heap->finalizing = finalization;
	heap->finalizing_last = finalization;
}

/*
 * Puts a registry's state back among those that do not wait: from then on
 * only what refers to it keeps it.
 */
void
vm_finalization_rest(
	struct vm_heap *heap,
	struct vm_finalization *finalization)
{
	/* Off the list it is in. */
	realm_finalization_unlink(heap, finalization);

	/* The order of these means nothing. */
	finalization->waits = 0;
	finalization->previous = NULL;
	finalization->next = heap->finalizations;
	if (finalization->next != NULL)
		finalization->next->previous = finalization;
	heap->finalizations = finalization;
}

/*
 * Takes a registry's state off the heap's lists as it is freed.
 */
void
vm_finalization_remove(
	struct vm_heap *heap,
	struct vm_finalization *finalization)
{
	/* No list has its address any more. */
	realm_finalization_unlink(heap, finalization);
}

/*
 * Finds the registry's state that has waited longest for calls in a realm,
 * NULL when none waits.
 */
struct vm_finalization *
vm_finalization_first(
	const struct vm_realm *realm)
{
	struct vm_finalization *walk;

	/* Passes over those of the heap's other realms. */
	for (walk = realm->heap->finalizing; walk != NULL; walk = walk->next) {
		if (walk->realm == realm)
			return walk;
	}

	/* None waits. */
	return NULL;
}

/*
 * Marks what the agent's queue holds: the callbacks and arguments, the
 * realms the jobs run in and the realms with rejections waiting; and what the
 * running job keeps, and the registries that wait for their calls.
 */
void
vm_jobs_trace(
	struct vm_heap *heap)
{
	struct vm_incumbent_saved *saved;
	struct vm_realm **listed;
	struct vm_finalization *waiting;
	struct vm_job *job;
	vm_value *kept;
	size_t index;

	/* The microtasks waiting for a checkpoint, and the managed realms they run in. */
	for (index = 0; index < heap->jobs.count; index++) {
		job = wb_vector_at(&heap->jobs, index);
		if (job->callback == VM_VALUE_EMPTY)
			continue;
		vm_heap_visit_value(heap, &job->callback);
		vm_heap_visit_value(heap, &job->argument);
		vm_heap_visit_value(heap, &job->task_state);
		if (job->realm != NULL && job->realm->managed)
			vm_heap_mark(heap, &job->realm->cell);
		if (job->incumbent != NULL && job->incumbent->managed)
			vm_heap_mark(heap, &job->incumbent->cell);
	}

	/* What the running job has made a weak reference to, or read one of. */
	for (index = 0; index < heap->kept.count; index++) {
		kept = wb_vector_at(&heap->kept, index);
		vm_heap_visit_value(heap, kept);
	}

	/* The registries whose targets died, until the cleanup function was called for each. */
	for (waiting = heap->finalizing; waiting != NULL; waiting = waiting->next)
		vm_heap_mark(heap, (struct vm_cell *)(void *)waiting);

	/* The state of the task that runs now. */
	vm_heap_visit_value(heap, &heap->task_state);

	/* The embedder's private names, which live as long as the heap. */
	vm_heap_visit_value(heap, &heap->private_names);

	/* The incumbent of the callback that runs now, whose registration may be gone (a once listener, a timeout off its queue). */
	if (heap->incumbent != NULL && heap->incumbent->managed)
		vm_heap_mark(heap, &heap->incumbent->cell);

	/* Those set aside for it, which come back when it ends. */
	for (saved = heap->head.incumbent_saved; saved != NULL; saved = saved->outer) {
		if (saved->incumbent != NULL && saved->incumbent->managed)
			vm_heap_mark(heap, &saved->incumbent->cell);
	}

	/* The realms whose rejections the end of the checkpoint reports. */
	for (index = 0; index < heap->rejecting.count; index++) {
		listed = wb_vector_at(&heap->rejecting, index);
		if ((*listed)->managed)
			vm_heap_mark(heap, &(*listed)->cell);
	}
}

/*
 * Tells how many microtasks wait in the agent's queue (dropped ones included).
 */
size_t
vm_jobs_pending(
	const struct vm_heap *heap)
{
	/* The queue's count. */
	return heap->jobs.count;
}

/*
 * Tells how many runs of script are on the agent's stack.
 */
unsigned
vm_script_depth(
	const struct vm_heap *heap)
{
	/* The agent's execution context stack is empty at zero. */
	return heap->script_depth;
}

/*
 * Tells whether a microtask checkpoint is running on the agent.
 */
int
vm_jobs_running(
	const struct vm_heap *heap)
{
	/* HTML's performing a microtask checkpoint flag. */
	return heap->jobs_running;
}

/*
 * Tells how many times the agent's queue was dropped as a whole, so that
 * a holder of "my microtask is queued" can tell it was lost.
 */
uint64_t
vm_jobs_generation(
	const struct vm_heap *heap)
{
	/* The count of drops. */
	return heap->jobs_generation;
}

/*
 * Retires a realm: the microtasks that run in it are dropped (they may be
 * waiting or running; the places in the queue stay), the ones queued for
 * it later are refused, and the rejections it holds are forgotten.
 */
void
vm_jobs_retire(
	struct vm_realm *realm)
{
	struct vm_job *job;
	size_t index;

	/* The realm queues nothing from now on. */
	realm->jobs_retired = 1;

	/* Its microtasks keep their place and hold no references to the retired realm. */
	for (index = 0; index < realm->heap->jobs.count; index++) {
		job = wb_vector_at(&realm->heap->jobs, index);
		if (job->realm == realm) {
			job->callback = VM_VALUE_EMPTY;
			job->argument = VM_VALUE_EMPTY;
			job->realm = NULL;
			job->incumbent = NULL;
			job->task_state = VM_VALUE_UNDEFINED;
		}
	}

	/* No registry calls a function of the realm any more. */
	realm_finalizations_retire(realm);

	/* A rejection of a retired realm is not reported. */
	wb_vector_clear(&realm->rejections);
	wb_vector_clear(&realm->notices);

	/* Succeeded: the realm's work is gone. */
	return;
}

/*
 * Drops the whole queue and the rejections waiting, as a task that ended
 * leaves nothing behind.
 */
void
vm_jobs_clear(
	struct vm_heap *heap)
{
	/* Everything is dropped and the drop counted. */
	realm_jobs_drop(heap);
}

/*
 * Removes every trace of a realm from the agent's queue before its record
 * is freed.
 */
static void
realm_jobs_forget(
	struct vm_realm *realm)
{
	struct vm_incumbent_saved *saved;
	struct vm_realm **listed;
	struct vm_job *job;
	size_t index;

	/* No incumbent that was set aside is the realm, which the collector would look at. */
	for (saved = realm->heap->head.incumbent_saved; saved != NULL; saved = saved->outer) {
		if (saved->incumbent == realm)
			saved->incumbent = NULL;
	}

	/* No job names the realm any more (its own jobs were dropped, the others run elsewhere). */
	for (index = 0; index < realm->heap->jobs.count; index++) {
		job = wb_vector_at(&realm->heap->jobs, index);
		if (job->realm == realm)
			job->realm = NULL;
		if (job->incumbent == realm)
			job->incumbent = NULL;
	}

	/* Nor does a registry: its calls ended when the realm was retired, and those of another realm's go on without the incumbent. */
	realm_finalizations_forget(realm->heap->finalizing, realm);
	realm_finalizations_forget(realm->heap->finalizations, realm);

	/* It is not waiting to report rejections. */
	for (index = 0; index < realm->heap->rejecting.count; index++) {
		listed = wb_vector_at(&realm->heap->rejecting, index);
		if (*listed != realm)
			continue;
		for (; index + 1U < realm->heap->rejecting.count; index++)
			*(struct vm_realm **)wb_vector_at(&realm->heap->rejecting, index) = *(struct vm_realm **)wb_vector_at(&realm->heap->rejecting, index + 1U);
		wb_vector_pop(&realm->heap->rejecting);
		break;
	}
	realm->rejection_listed = 0;
}

/* Ends the calls of the registries whose cleanup function is of a realm: those that wait for them wait no more. */
static void
realm_finalizations_retire(
	struct vm_realm *realm)
{
	struct vm_finalization *finalization;
	struct vm_finalization *next;

	/* The ones that do not wait lose their realms. */
	for (finalization = realm->heap->finalizations; finalization != NULL; finalization = finalization->next) {
		if (finalization->realm == realm) {
			finalization->realm = NULL;
			finalization->incumbent = NULL;
		}
	}

	/* The ones that wait go to the others as well, each after the walk has read what follows it. */
	for (finalization = realm->heap->finalizing; finalization != NULL; finalization = next) {
		next = finalization->next;
		if (finalization->realm != realm)
			continue;
		finalization->realm = NULL;
		finalization->incumbent = NULL;
		vm_finalization_rest(realm->heap, finalization);
	}
}

/* Has no registry of a list, from its first on, name a realm that is about to be freed. */
static void
realm_finalizations_forget(
	struct vm_finalization *first,
	const struct vm_realm *realm)
{
	struct vm_finalization *finalization;

	/* The collector would look at either. */
	for (finalization = first; finalization != NULL; finalization = finalization->next) {
		if (finalization->realm == realm)
			finalization->realm = NULL;
		if (finalization->incumbent == realm)
			finalization->incumbent = NULL;
	}
}

/* Takes a registry's state off the list it is in; the caller puts it on another, or frees it. */
static void
realm_finalization_unlink(
	struct vm_heap *heap,
	struct vm_finalization *finalization)
{
	/* What comes before it, or the list's first. */
	if (finalization->previous != NULL)
		finalization->previous->next = finalization->next;
	else if (finalization->waits)
		heap->finalizing = finalization->next;
	else
		heap->finalizations = finalization->next;

	/* What comes after it, or the last of those that wait. */
	if (finalization->next != NULL)
		finalization->next->previous = finalization->previous;
	else if (finalization->waits)
		heap->finalizing_last = finalization->previous;
}

/*
 * Drops the queue, the rejections waiting and everything that expected a
 * microtask to come, and counts the drop.
 */
static void
realm_jobs_drop(
	struct vm_heap *heap)
{
	struct vm_realm **listed;
	size_t index;

	/* The queue goes, and with it the realms' waiting rejections. */
	wb_vector_clear(&heap->jobs);
	for (index = 0; index < heap->rejecting.count; index++) {
		listed = wb_vector_at(&heap->rejecting, index);
		(*listed)->rejection_listed = 0;
		wb_vector_clear(&(*listed)->rejections);
	}
	wb_vector_clear(&heap->rejecting);
	heap->jobs_generation++;

	/* Succeeded: nothing waits. */
	return;
}

/*
 * Records a promise rejected while unhandled in a realm's list for the
 * checkpoint's report, with where its reason was thrown and whether its
 * script's errors are muted, and puts the realm on the agent's list of
 * realms with rejections.
 */
int
vm_jobs_add_rejection(
	struct vm_realm *realm,
	vm_value promise)
{
	struct vm_rejection record;
	vm_value reason;
	int thrown;
	int error;

	/* A retired realm reports nothing. */
	if (realm->jobs_retired)
		return 0;

	/* The promise, and where its reason was thrown if it was. */
	memset(&record, 0, sizeof(record));
	record.promise = promise;
	record.kind = VM_REJECTION_UNHANDLED;
	record.source = VM_VALUE_UNDEFINED;
	(void)vm_promise_state(promise, &reason);
	thrown = vm_throw_site(realm, reason, &record.line, &record.column);
	if (thrown)
		record.source = realm->throw_source;
	record.muted = (uint32_t)realm_rejection_muted(realm, reason, record.source);

	/* In the order it was rejected, for the end of the checkpoint. */
	error = realm_add_rejection(realm, &record);
	if (error != 0)
		return error;

	/* Succeeded: the checkpoint reports it unless a handler comes. */
	return 0;
}

/*
 * Records a handler that came to a promise a window had told of as
 * unhandled, for the end of the checkpoint; window is that window's number.
 */
int
vm_jobs_add_handled(
	struct vm_realm *realm,
	vm_value promise,
	uint32_t window)
{
	struct vm_rejection record;
	int error;

	/* A retired realm reports nothing. */
	if (realm->jobs_retired)
		return 0;

	/* The promise and who told of it. */
	memset(&record, 0, sizeof(record));
	record.promise = promise;
	record.source = VM_VALUE_UNDEFINED;
	record.kind = VM_REJECTION_HANDLED;
	record.window = window;
	error = realm_add_rejection(realm, &record);
	if (error != 0)
		return error;

	/* Succeeded: the checkpoint hands it to the host. */
	return 0;
}

/*
 * Gives a window of the heap a number, from 1, by which its rejections are
 * told of again.
 */
uint32_t
vm_heap_rejection_number(
	struct vm_heap *heap)
{
	/* One more than the last one given. */
	heap->rejection_numbers++;
	return heap->rejection_numbers;
}

/*
 * Begins a callback that a script registered (a job, a timer, an event listener): the realm of that script is
 * the incumbent while no page's script runs in the callback (HTML's prepare to run a callback).  What it replaces
 * goes to *saved, which vm_incumbent_leave puts back when the callback ends.  The collector keeps what is there
 * until then, so the caller does not return in between.
 */
void
vm_incumbent_enter(
	struct vm_heap *heap,
	struct vm_realm *incumbent,
	struct vm_incumbent_saved *saved)
{
	saved->incumbent = heap->incumbent;
	saved->floor = heap->incumbent_floor;
	heap->incumbent = incumbent;
	heap->incumbent_floor = heap->running;

	/* The collector finds it by the chain. */
	saved->outer = heap->head.incumbent_saved;
	heap->head.incumbent_saved = saved;
}

/* Ends a callback begun by vm_incumbent_enter, the last one that has not ended. */
void
vm_incumbent_leave(
	struct vm_heap *heap,
	const struct vm_incumbent_saved *saved)
{
	/* One that ended by another way out would leave the address of a variable that is gone. */
	VM_COVER_CHECK(heap->head.incumbent_saved == saved);

	/* The realm of before, which the heap itself keeps again; one that did not end goes with this. */
	heap->head.incumbent_saved = saved->outer;
	heap->incumbent = saved->incumbent;
	heap->incumbent_floor = saved->floor;
}

/*
 * Runs every queued microtask of the agent in order, including new jobs,
 * until the queue is empty: the microtask checkpoint.  realm names the heap.
 *
 * A job that throws is reported to report (with the realm it ran in and
 * context) and the rest still run.  A job that ends with any other error but
 * a request to end is told to failure (when given) and the rest still run
 * too.  Returns 0, ENOMEM when a job ran out of memory (after the rest), or
 * VM_TERMINATED when the task was asked to end (the rest are dropped); with
 * no failure, any other error also drops the rest and is returned.  A
 * checkpoint that is running already does nothing.
 */
int
vm_run_jobs(
	struct vm_realm *realm,
	vm_job_report report,
	vm_job_failure failure,
	void *context)
{
	int status;

	/* The caller says nothing of what it holds. */
	status = realm_run_jobs(VM_COVER_NONE, realm, report, failure, context);
	return status;
}

/*
 * Runs the microtask checkpoint as vm_run_jobs does, for C code that has a
 * cover (vm/gc.h).
 */
int
vm_run_jobs_covered(
	struct vm_cover cover,
	struct vm_realm *realm,
	vm_job_report report,
	vm_job_failure failure,
	void *context)
{
	int status;

	/* The cover is the caller's. */
	status = realm_run_jobs(cover, realm, report, failure, context);
	return status;
}

/* Runs the microtask checkpoint, each function of it with the cover. */
static int
realm_run_jobs(
	struct vm_cover cover,
	struct vm_realm *realm,
	vm_job_report report,
	vm_job_failure failure,
	void *context)
{
	struct vm_heap *heap;
	struct vm_realm **listed;
	struct vm_realm *owner;
	struct vm_job *queued;
	struct vm_realm *incumbent;
	struct vm_incumbent_saved saved;
	vm_value callback;
	vm_value argument;
	vm_value kept;
	vm_value ignored;
	vm_value outer_state;
	vm_value state;
	struct vm_cell *cell;
	size_t next;
	size_t index;
	size_t mark;
	int is_promise_job;
	int short_of_memory;
	int status;

	/* One checkpoint at a time: a job's own call for one waits. */
	heap = realm->heap;
	if (heap->jobs_running)
		return 0;
	heap->jobs_running = 1;

	/* The job that runs, whose entry a job may drop with the whole queue, and the realm it runs in, which reports what it throws. */
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &callback);
	vm_pin_local(heap, &argument);
	vm_pin_local(heap, &kept);
	vm_pin_local(heap, &ignored);
	vm_pin_local(heap, &outer_state);
	vm_pin_local(heap, &state);

	/* What a job's own state takes the place of while the job runs. */
	outer_state = heap->task_state;

	/* Takes the jobs from the front while there are any (a job may queue more at the end). */
	next = 0;
	short_of_memory = 0;
	while (next < heap->jobs.count) {
		/* A task asked to end runs no more of them: the queue is dropped. */
		status = vm_termination_poll(heap);
		if (status != 0) {
			realm_jobs_drop(heap);
			goto cleanup;
		}

		/* The job at the front; a dropped one is passed. */
		queued = wb_vector_at(&heap->jobs, next);
		callback = queued->callback;
		argument = queued->argument;
		owner = queued->realm;
		incumbent = queued->incumbent;
		state = queued->task_state;
		next++;
		if (callback == VM_VALUE_EMPTY)
			continue;

		/* A realm that is a cell stays until the job's end is reported. */
		kept = VM_VALUE_EMPTY;
		if (owner->managed)
			vm_keep(&kept, owner);

		/* A promise's job is a cell of its own type rather than a function. */
		is_promise_job = 0;
		if (vm_value_is_cell(callback)) {
			cell = vm_value_as_cell(callback);
			if (cell->type == &vm_promise_job_type)
				is_promise_job = 1;
		}

		/* Runs the job in its own realm: a promise's, or a function to call; the script that queued it is the incumbent. */
		/*
		 * vm_jobs_trace marks heap->incumbent.
		 * A checkpoint runs only with no script running, so the floor is NULL here unless one ever runs inside a run.
		 */
		vm_incumbent_enter(heap, incumbent, &saved);
		heap->task_state = state;
		if (is_promise_job) {
			status = vm_promise_run_job_covered(cover, owner, callback, argument);
		} else {
			status = vm_function_call_covered(cover, owner, &callback, &vm_undefined_slot, &argument, 1, &ignored);
		}
		vm_incumbent_leave(heap, &saved);
		heap->task_state = outer_state;

		/* An exception is reported and cleared; a request to end ends the checkpoint. */
		if (status == VM_THROWN) {
			if (report != NULL)
				report(owner, owner->exception, context);
			owner->exception = VM_VALUE_UNDEFINED;
		} else if (status != 0 && status != VM_TERMINATED && failure != NULL) {
			/* An error the engine could not raise as an exception: said, and the rest still run. */
			owner->exception = VM_VALUE_UNDEFINED;
			failure(owner, status, context);

			/* The caller hears at the end that memory ran out. */
			if (status == ENOMEM)
				short_of_memory = 1;
		} else if (status != 0) {
			realm_jobs_drop(heap);
			goto cleanup;
		}
	}

	/* The queue is empty; the rejections nothing handled are reported, realm by realm. */
	wb_vector_clear(&heap->jobs);
	for (index = 0; index < heap->rejecting.count; index++) {
		listed = wb_vector_at(&heap->rejecting, index);
		(*listed)->rejection_listed = 0;
		realm_report_rejections(*listed, report, context);
	}
	wb_vector_clear(&heap->rejecting);
	status = 0;
	if (short_of_memory)
		status = ENOMEM;

cleanup:
	/* The next checkpoint may begin. */
	heap->jobs_running = 0;
	vm_pin_leave(heap, mark);

	/* The job ends with its microtasks, unless a script that called this still runs: what it kept may die. */
	if (heap->script_depth == 0U)
		vm_kept_clear(heap);

	/* Reports what ended the checkpoint before its queue was empty, or that a job ran out of memory. */
	if (status != 0)
		return status;

	/* Succeeded: the queue is empty. */
	return 0;
}

/*
 * Reports a well-known symbol of a realm as a property key.
 */
vm_value
vm_symbol_key(
	const struct vm_realm *realm,
	int which)
{
	/* The symbol's value. */
	return vm_value_cell(realm->symbols[which]);
}

/* Makes the intrinsic objects and the global object, each held by the realm as soon as it is made. */
static int
realm_fill(
	struct vm_realm *realm)
{
	struct vm_heap *heap;
	struct vm_object *object;
	vm_value made;
	vm_key key;
	size_t mark;
	int error;

	/* What is made is in this slot until the realm has it. */
	heap = realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &made);

	/* Object.prototype: the end of every prototype chain. */
	error = vm_object_new(heap, NULL, &made);
	if (error != 0)
		goto cleanup;
	realm->object_prototype = vm_object_of(made);

	/*
	 * Function.prototype: itself a function (that returns undefined) whose
	 * prototype is Object.prototype.  It is made while the realm's
	 * function_prototype is still NULL, then given its prototype.
	 */
	error = vm_function_new_native(realm, "", 0, realm_empty_function, &made);
	if (error != 0)
		goto cleanup;
	object = vm_object_of(made);
	vm_object_put_prototype(heap, object, realm->object_prototype);
	realm->function_prototype = object;

	/* Array.prototype: an array whose prototype is Object.prototype. */
	error = vm_array_new(heap, realm->object_prototype, &made);
	if (error != 0)
		goto cleanup;
	realm->array_prototype = vm_object_of(made);

	/* The record of the scripts' top-level let and const, which inherits nothing. */
	error = vm_object_new(heap, NULL, &made);
	if (error != 0)
		goto cleanup;
	realm->lexicals = vm_object_of(made);

	/* The anchor, which refers to the realm alone (its internal is set once the realm is complete). */
	error = vm_object_new(heap, NULL, &made);
	if (error != 0)
		goto cleanup;
	realm->anchor = vm_object_of(made);

	/* The global object, which is shown to scripts as it is, and globalThis on it. */
	error = vm_object_new_window(heap, realm->object_prototype, &made);
	if (error != 0)
		goto cleanup;
	realm->global = vm_object_of(made);
	realm->shown = realm->global;
	key = vm_key_from_ascii(heap, "globalThis");
	if (key == VM_VALUE_EMPTY) {
		error = ENOMEM;
		goto cleanup;
	}
	error = vm_property_put_own(heap, &made, key, &made, VM_PROPERTY_WRITABLE | VM_PROPERTY_CONFIGURABLE);
	if (error != 0)
		goto cleanup;

	/* The well-known symbols. */
	error = realm_make_symbols(realm);
	if (error != 0)
		goto cleanup;

	/* The global values: undefined, NaN and Infinity, which cannot be changed. */
	error = realm_define_value(realm, "undefined", VM_VALUE_UNDEFINED);
	if (error != 0)
		goto cleanup;
	error = realm_define_value(realm, "NaN", vm_value_double(NAN));
	if (error != 0)
		goto cleanup;
	error = realm_define_value(realm, "Infinity", vm_value_double(INFINITY));

cleanup:
	/* The realm has what was made. */
	vm_pin_leave(heap, mark);
	if (error != 0)
		return error;

	/* Succeeded: the realm has its objects. */
	return 0;
}

/* Builds either ownership kind before publishing the realm to its caller. */
static int
realm_create(
	struct vm_heap *heap,
	int managed,
	struct vm_realm **realm)
{
	struct vm_realm *made;
	struct vm_object *global;
	struct vm_object *anchor;
	struct vm_object *prototype;
	void *memory;
	vm_value kept;
	size_t mark;
	int error;

	/* Managed pointers must already denote cells during intrinsic creation. */
	*realm = NULL;
	if (managed) {
		made = vm_heap_alloc(heap, &realm_type, sizeof(*made));
	} else {
		made = realm_record_make(heap);
	}

	/* No state has been published if the realm record could not be made. */
	if (made == NULL)
		return ENOMEM;

	/* A managed realm is traced whole by every collection of the young cells, so the stores into it take no barrier. */
	if (managed) {
		error = vm_heap_scan_always(heap, &made->cell);
		if (error != 0)
			return error;
	}

	/* Initializes state that both partial and final cleanup can release. */
	made->heap = heap;
	made->managed = managed;
	made->exception = VM_VALUE_UNDEFINED;
	made->throw_value = VM_VALUE_UNDEFINED;
	made->throw_source = VM_VALUE_UNDEFINED;
	made->import_loader = VM_VALUE_UNDEFINED;
	made->callee = VM_VALUE_UNDEFINED;
	made->new_target = VM_VALUE_UNDEFINED;
	made->regexp_last_string = VM_VALUE_UNDEFINED;
	made->regexp_last_input = VM_VALUE_UNDEFINED;

	/* No realm-aware property operation is active before the realm is published. */
	made->property_depth = 0;
	made->lazy_making = NULL;
	made->headroom = 0;

	/* Initialize the rejection list before the realm can execute script. */
	wb_vector_init(&made->rejections, sizeof(struct vm_rejection));
	wb_vector_init(&made->notices, sizeof(struct vm_rejection));

	/* Reserves the non-moving stack before any execution or tracing, and commits its first slots. */
	memory = NULL;
	error = wb_os_reserve(REALM_STACK_BYTES, &memory);
	if (error == 0) {
		error = wb_os_commit(memory, 0, (size_t)REALM_STACK_FIRST * sizeof(vm_value));
		if (error != 0)
			wb_os_release(memory, REALM_STACK_BYTES);
	}
	if (error != 0) {
		if (!managed)
			realm_record_free(made);
		return ENOMEM;
	}
	made->stack = memory;
	made->stack_committed = REALM_STACK_FIRST;

	/* A manual realm needs a root; a managed realm is reached as a cell. */
	made->stack_capacity = REALM_STACK_SLOTS;
	if (!managed) {
		error = vm_root_add(heap, realm_visit, made, 0U);
		if (error != 0) {
			realm_release(made);
			realm_record_free(made);
			return error;
		}
	}

	/* Nothing refers to a managed realm yet. */
	mark = vm_pin_enter(heap);
	kept = VM_VALUE_EMPTY;
	if (managed)
		vm_keep(&kept, made);
	vm_pin_argument(heap, &kept);

	/* Creates the existing globals and intrinsic skeleton in this realm, among the old cells (C structures keep them by address). */
	vm_heap_pretenure_begin(heap);
	error = realm_fill(made);
	vm_heap_pretenure_end(heap);
	vm_pin_leave(heap, mark);
	if (error != 0) {
		if (managed) {
			realm_release(made);
		} else {
			vm_realm_destroy(made);
		}

		/* No partially initialized realm is published to the caller. */
		return error;
	}

	/* Saved globals and bare prototype objects retain their child's lifetime. */
	if (managed) {
		global = vm_object_now(made->global);
		vm_write(heap, global, &global->internal, vm_value_cell(made));
		anchor = vm_object_now(made->anchor);
		vm_write(heap, anchor, &anchor->internal, vm_value_cell(made));
		prototype = vm_object_now(made->object_prototype);
		vm_write(heap, prototype, &prototype->internal, vm_value_cell(made));
	}

	/* Succeeded: the caller receives a fully initialized realm. */
	*realm = made;
	return 0;
}

/* Makes the record of an explicitly owned realm, all zero, or reports NULL without memory. */
static struct vm_realm *
realm_record_make(
	struct vm_heap *heap)
{
#if VM_HEAP_NEW
	struct vm_realm *made;

	/* Objects have its address in a slot, where the collector takes everything for a cell: so it is one, that its owner ends all the same. */
	made = vm_heap_alloc(heap, &realm_type, sizeof(*made));
	if (made == NULL)
		return NULL;

	/* Succeeded: the heap does not go before it is ended. */
	heap->realms_owned++;
	return made;
#else
	/* The collector passes over an address that is no cell's. */
	(void)heap;
	return calloc(1, sizeof(struct vm_realm));
#endif
}

/* Frees the record of an explicitly owned realm, which has nothing left. */
static void
realm_record_free(
	struct vm_realm *realm)
{
#if VM_HEAP_NEW
	struct vm_heap *heap;

	/* A heap that is gone has none. */
	heap = realm->heap;
	assert(heap != NULL && heap->realms_owned != 0U);
	heap->realms_owned--;

	/* What still has its address may be visited once more, and finds nothing in it, not even the heap; a collection takes the cell. */
	memset((unsigned char *)realm + sizeof(realm->cell), 0, sizeof(*realm) - sizeof(realm->cell));
#else
	/* Nobody reads what still has its address. */
	free(realm);
#endif
}

/* Marks a managed realm and the cells retained by its host. */
static void
realm_cell_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct vm_realm *realm;

	/* Uses the same root walk for explicit and GC ownership. */
	realm = (struct vm_realm *)cell;
#if VM_HEAP_NEW
	/* An explicitly owned realm is traced by its root, and one that was ended or is still being made has no heap. */
	if (realm->heap == NULL || !realm->managed)
		return;
#endif
	realm_trace(visitor->heap, realm);

	/* Host records are malloc objects whose cells need this owner's trace. */
	if (realm->host_trace != NULL)
		realm->host_trace(visitor->heap, realm->host);

	/* Succeeded: the child and its host's references were marked. */
	return;
}

/* Releases a dead realm's host without dereferencing other finalized cells. */
static void
realm_cell_finalize(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct vm_realm *realm;

	/* Host cleanup may use the C realm record, so it runs before stack cleanup; the heap stops tracing the realm whole. */
	realm = (struct vm_realm *)cell;
#if VM_HEAP_NEW
	/* Its owner released what an explicitly owned one had. */
	if (realm->heap == NULL)
		return;
#endif
	vm_heap_scan_always_remove(heap, cell);
	if (realm->host_release != NULL)
		realm->host_release(realm->host);

	/* Releases C allocations only; the heap frees the cell itself. */
	realm_release(realm);

	/* Succeeded: no child C resource remains. */
	return;
}

/* Releases buffers safely after partial construction or final host cleanup. */
static void
realm_release(
	struct vm_realm *realm)
{
	/* These buffers contain values but cleanup never reads the referenced cells. */
	wb_vector_release(&realm->rejections);
	wb_vector_release(&realm->notices);
	wb_os_release(realm->stack, REALM_STACK_BYTES);

	/* A failed managed creation can be finalized later without a second free. */
	realm->stack = NULL;
	realm->stack_top = 0;
	realm->stack_capacity = 0;
	realm->stack_committed = 0;

	/* Succeeded: the stack and queued work no longer own C allocations. */
	return;
}

/* Visits what a realm its embedder owns keeps. */
static void
realm_visit(
	struct vm_visitor *visitor,
	void *context)
{
	/* The same walk as for a realm that is a cell. */
	realm_trace(visitor->heap, context);
#if VM_HEAP_NEW
	/* Its owner keeps it, whether a cell refers to it or not. */
	vm_visit_fixed(visitor, context);
#endif
}

/* Puts right an object's named properties that have a stale object's value. */
static void
realm_follow_slots(
	struct vm_heap *heap,
	struct vm_object *object)
{
	vm_value *slots;
	uint32_t count;
	uint32_t index;

	/* Each slot in use. */
	slots = vm_object_slots(object);
	count = vm_shape_slot_count(object->shape);
	for (index = 0; index < count; index++) {
		if (vm_value_is_stale(slots[index]))
			vm_write(heap, object, &slots[index], vm_value_newest(slots[index]));
	}
}

/*
 * Puts right the realm's own references to objects that were replaced since
 * they were stored: one that is stale stands for the object in use, but each
 * use of it takes a step more.  The embedder calls it when it has made what
 * scripts are to find; a collection does the same.
 */
void
vm_realm_follow(
	struct vm_realm *realm)
{
	uint32_t index;

	/* The values the objects have of each other: the global object's names, and a prototype's constructor. */
	if (realm->global != NULL)
		realm_follow_slots(realm->heap, vm_object_now(realm->global));
	for (index = 0; index < VM_INTRINSICS; index++) {
		if (realm->intrinsics[index] != NULL)
			realm_follow_slots(realm->heap, vm_object_now(realm->intrinsics[index]));
	}

	/* The prototypes the interpreter makes objects with. */
	if (realm->object_prototype != NULL)
		realm->object_prototype = vm_object_now(realm->object_prototype);
	if (realm->function_prototype != NULL)
		realm->function_prototype = vm_object_now(realm->function_prototype);
	if (realm->array_prototype != NULL)
		realm->array_prototype = vm_object_now(realm->array_prototype);

	/* The other intrinsic objects. */
	for (index = 0; index < VM_INTRINSICS; index++) {
		if (realm->intrinsics[index] != NULL)
			realm->intrinsics[index] = vm_object_now(realm->intrinsics[index]);
	}

	/* The global object, and what stands beside it. */
	if (realm->global != NULL)
		realm->global = vm_object_now(realm->global);
	if (realm->shown != NULL)
		realm->shown = vm_object_now(realm->shown);
	if (realm->anchor != NULL)
		realm->anchor = vm_object_now(realm->anchor);
	if (realm->lexicals != NULL)
		realm->lexicals = vm_object_now(realm->lexicals);
}

/* Marks a realm's objects and its exception. */
static void
realm_trace(
	struct vm_heap *heap,
	void *context)
{
	struct vm_realm *realm;
	uint32_t index;

	/*
	 * The intrinsic objects, where made, by value: they are made old, and a
	 * collection leaves them where they are, since C structures keep their
	 * addresses as well (the test of moving moves them all the same).  One
	 * that got more slots or elements than it had room for is in another
	 * cell since then, which the field has from here on
	 * (VM_HEAP_TRACE_FIELD); its old address leads there.
	 */
	realm = context;
	if (realm->object_prototype != NULL)
		VM_HEAP_TRACE_FIELD(heap, realm->object_prototype);
	if (realm->function_prototype != NULL)
		VM_HEAP_TRACE_FIELD(heap, realm->function_prototype);
	if (realm->array_prototype != NULL)
		VM_HEAP_TRACE_FIELD(heap, realm->array_prototype);

	/* The other intrinsic objects the built-ins made. */
	for (index = 0; index < VM_INTRINSICS; index++) {
		if (realm->intrinsics[index] != NULL)
			VM_HEAP_TRACE_FIELD(heap, realm->intrinsics[index]);
	}

	/* The well-known symbols (a symbol is never moved). */
	for (index = 0; index < VM_SYMBOLS; index++) {
		if (realm->symbols[index] != NULL)
			vm_heap_mark(heap, &realm->symbols[index]->cell);
	}

	/* The global object (made old and kept by C structures too, so as the intrinsic objects), the exception being thrown, and the native call's callee and new.target. */
	if (realm->global != NULL)
		VM_HEAP_TRACE_FIELD(heap, realm->global);
	if (realm->shown != NULL)
		VM_HEAP_TRACE_FIELD(heap, realm->shown);
	if (realm->anchor != NULL)
		VM_HEAP_TRACE_FIELD(heap, realm->anchor);
	vm_heap_visit_value(heap, &realm->exception);
	vm_heap_visit_value(heap, &realm->throw_value);
	vm_heap_visit_value(heap, &realm->throw_source);
	vm_heap_visit_value(heap, &realm->import_loader);
	if (realm->lexicals != NULL)
		VM_HEAP_VISIT_FIELD(heap, realm->lexicals);
	vm_heap_visit_value(heap, &realm->callee);
	vm_heap_visit_value(heap, &realm->new_target);

	/* The compiled regular expressions the realm keeps. */
	for (index = 0; index < VM_REGEXP_CACHE; index++)
		vm_heap_visit_value(heap, &realm->regexp_cache[index]);

	/* The strings of the last match, which RegExp.$1 and the others read. */
	vm_heap_visit_value(heap, &realm->regexp_last_string);
	vm_heap_visit_value(heap, &realm->regexp_last_input);

	/* The realm that takes the retired realm's microtasks stays alive with it (a realm is never moved). */
	if (realm->job_target != NULL && realm->job_target->managed)
		vm_heap_mark(heap, &realm->job_target->cell);

	/* The promises rejected while unhandled, waiting for the checkpoint's report. */
	vm_promise_trace_rejections(heap, realm);

	/* What the native functions that run in it keep. */
	vm_natives_trace(heap, realm);

	/* The frames of the used stack (their values, and the raw words of Wasm's frames). */
	vm_interpreter_trace_stack(heap, realm);

	/* Succeeded: all currently retained realm values were traced. */
	return;
}

/* Function.prototype's own behaviour: it takes anything and returns undefined. */
static int
realm_empty_function(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Succeeded: undefined. */
	*result = VM_VALUE_UNDEFINED;
	return 0;
}

/* Defines a global value that is neither writable, enumerable nor configurable. */
static int
realm_define_value(
	struct vm_realm *realm,
	const char *name,
	vm_value value)
{
	struct vm_heap *heap;
	vm_value global;
	vm_key key;
	size_t mark;
	int error;

	/* The name's key. */
	heap = realm->heap;
	key = vm_key_from_ascii(heap, name);
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;

	/* The property, on the global object, which is not given by the realm's own field. */
	mark = vm_pin_enter(heap);
	vm_pin_argument(heap, &value);
	global = vm_value_cell(realm->global);
	vm_pin_argument(heap, &global);
	error = vm_property_put_own(heap, &global, key, &value, 0);
	vm_pin_leave(heap, mark);
	if (error != 0)
		return error;

	/* Succeeded: the value is defined. */
	return 0;
}

/*
 * Takes the records of the realm's list at the end of a checkpoint.  With a
 * host that sets rejections_ready, those still unhandled and the handled
 * ones move to notices and the host is told (it runs no script here).
 * Without one, each promise still unhandled is reported, with
 * reporting_rejection set so the embedder writes it as a promise's.  The
 * list is emptied.
 */
static void
realm_report_rejections(
	struct vm_realm *realm,
	vm_job_report report,
	void *context)
{
	struct vm_rejection *record;
	vm_value reason;
	size_t index;
	int handled;
	int state;
	int error;

	/* Each record, in the order it came (nothing here runs script, so the list does not change). */
	for (index = 0; index < realm->rejections.count; index++) {
		record = wb_vector_at(&realm->rejections, index);
		if (record->kind == VM_REJECTION_UNHANDLED) {
			/* One a handler came to meanwhile is not told of. */
			handled = vm_promise_handled(record->promise);
			if (handled)
				continue;
		}

		/* The host takes it in a task of its own; one it has no room for is reported here. */
		if (realm->rejections_ready != NULL) {
			error = wb_vector_push(&realm->notices, record);
			if (error == 0)
				continue;
		}
		if (record->kind != VM_REJECTION_UNHANDLED)
			continue;

		/* The reason, reported as a promise's. */
		state = vm_promise_state(record->promise, &reason);
		if (report == NULL || state != (int)VM_PROMISE_REJECTED)
			continue;
		realm->reporting_rejection = 1;
		report(realm, reason, context);
		realm->reporting_rejection = 0;
	}

	/* The list is spent. */
	wb_vector_clear(&realm->rejections);

	/* The host hears of what is left for it. */
	if (realm->rejections_ready != NULL && realm->notices.count != 0)
		realm->rejections_ready(realm);

	/* Succeeded: every record was considered and the list released. */
	return;
}

/* Puts a record on a realm's list of rejections, and the realm on the agent's list of realms with them. */
static int
realm_add_rejection(
	struct vm_realm *realm,
	const struct vm_rejection *record)
{
	int error;

	/* The record, after those before it. */
	error = wb_vector_push(&realm->rejections, record);
	if (error != 0)
		return error;

	/* The realm, once. */
	if (realm->rejection_listed)
		return 0;
	error = wb_vector_push(&realm->heap->rejecting, &realm);
	if (error != 0) {
		wb_vector_pop(&realm->rejections);
		return error;
	}
	realm->rejection_listed = 1;

	/* Succeeded: the realm is listed. */
	return 0;
}

/*
 * Tells whether a rejection comes from a script whose errors are muted: the
 * script that threw its reason, else the one the reason's call stack starts
 * in when it is an error, else the page's script that runs now.
 */
static int
realm_rejection_muted(
	const struct vm_realm *realm,
	vm_value reason,
	vm_value thrown_source)
{
	const struct vm_script_source *script;
	vm_value source;

	/* The script that threw it. */
	script = vm_script_source_of(thrown_source);

	/* An error's innermost frame of a script. */
	if (script == NULL) {
		source = realm_error_source(reason);
		script = vm_script_source_of(source);
	}

	/* The page's script that rejects now. */
	if (script == NULL) {
		source = vm_incumbent_source(realm->heap);
		script = vm_script_source_of(source);
	}

	/* No script known: it is not one of another origin's. */
	if (script == NULL)
		return 0;

	/* Succeeded: what the script's flags say. */
	return (script->flags & VM_SOURCE_MUTED) != 0U;
}

/*
 * The source metadata of the innermost frame of a script in the call stack
 * an error kept, or undefined for none (not an error, or its stack was read
 * and the frames are gone).
 */
static vm_value
realm_error_source(
	vm_value reason)
{
	const struct vm_stack_trace *trace;
	const struct vm_script_source *script;
	struct vm_object *object;
	struct vm_cell *cell;
	uint32_t index;
	int is_cell;
	int is_object;

	/* Only an error keeps a call stack. */
	is_object = vm_value_is_object(reason);
	if (!is_object)
		return VM_VALUE_UNDEFINED;
	object = vm_object_of(reason);
	if (object->kind != VM_KIND_ERROR || object->internal == VM_VALUE_EMPTY)
		return VM_VALUE_UNDEFINED;

	/* A value assigned to its stack is no call stack. */
	is_cell = vm_value_is_cell(object->internal);
	if (!is_cell)
		return VM_VALUE_UNDEFINED;
	cell = vm_value_as_cell(object->internal);
	if (cell->type != &vm_stack_trace_type)
		return VM_VALUE_UNDEFINED;

	/* The innermost frame of code that is a script's. */
	trace = vm_stack_trace_of(object->internal);
	for (index = 0; index < trace->count; index++) {
		script = vm_script_source_of(trace->frames[index].source);
		if (script != NULL)
			return trace->frames[index].source;
	}

	/* None. */
	return VM_VALUE_UNDEFINED;
}

/* Makes the well-known symbols of a realm, each with its description. */
static int
realm_make_symbols(
	struct vm_realm *realm)
{
	struct vm_heap *heap;
	vm_value description;
	size_t length;
	size_t mark;
	int index;
	int error;

	/* A description is its symbol's once that is made. */
	heap = realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &description);

	/* Each symbol, held by the realm as soon as it is made. */
	error = 0;
	for (index = 0; index < (int)VM_SYMBOLS; index++) {
		length = strlen(realm_symbol_names[index]);
		error = vm_string_new_utf8(heap, realm_symbol_names[index], length, &description);
		if (error != 0)
			break;
		realm->symbols[index] = vm_symbol_create(heap, description);
		if (realm->symbols[index] == NULL) {
			error = ENOMEM;
			break;
		}
	}
	vm_pin_leave(heap, mark);
	if (error != 0)
		return error;

	/* Succeeded: the realm has its symbols. */
	return 0;
}
