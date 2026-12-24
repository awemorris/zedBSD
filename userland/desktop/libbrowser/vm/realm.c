/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Realms (plan/ws074/design.md §11.7): the global object and the
 * intrinsic objects every object of a script is made from.
 *
 * The first pass makes the skeleton: Object.prototype (the end of every
 * chain), Function.prototype and Array.prototype, and a global object
 * with globalThis.  The constructors and their methods arrive with the
 * built-ins (ws074-p026).  A realm also keeps the queue of microtasks its
 * embedder's checkpoints run (ws074-p030).
 */

#include "vm/internal.h"
#include "base/os-system.h"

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

static void realm_cell_trace(struct vm_heap *heap, struct vm_cell *cell);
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
static void realm_release(struct vm_realm *realm);
static int realm_fill(struct vm_realm *realm);
static void realm_trace(struct vm_heap *heap, void *context);
static int realm_empty_function(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int realm_define_value(struct vm_realm *realm, const char *name, vm_value value);
static void realm_report_rejections(struct vm_realm *realm, vm_job_report report, void *context);
static struct vm_realm *realm_callable_realm(vm_value value, struct vm_realm *fallback);
static struct vm_realm *realm_job_owner(struct vm_realm *realm, vm_value callback);
static void realm_jobs_drop(struct vm_heap *heap);
static void realm_jobs_forget(struct vm_realm *realm);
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
	/* A missing realm has no resources; the heap owns every managed realm. */
	if (realm == NULL || realm->managed)
		return;

	/* The agent's queue no longer refers to it. */
	vm_jobs_retire(realm);
	realm_jobs_forget(realm);

	/* Drops the primary tracer before freeing its C resources and record. */
	vm_heap_remove_tracer_fast(realm->heap, realm_trace, realm);
	realm_release(realm);
	free(realm);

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
		object = (struct vm_object *)vm_value_as_cell(value);
		if (object->kind == VM_KIND_PROXY)
			return fallback;
		function = (struct vm_function *)object;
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
	job = (struct vm_promise_job *)cell;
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

	/* The incumbent is the one of now. */
	error = vm_enqueue_job_from(realm, callback, argument, vm_incumbent_realm(realm->heap));
	if (error != 0)
		return error;

	/* Succeeded: the job waits for the next checkpoint. */
	return 0;
}

/*
 * Adds a callback microtask as vm_enqueue_job does, with the incumbent the
 * caller took earlier (NULL for none): a promise's reaction keeps the one of
 * when it was added, not of when the promise settled.
 */
int
vm_enqueue_job_from(
	struct vm_realm *realm,
	vm_value callback,
	vm_value argument,
	struct vm_realm *incumbent)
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
	error = wb_vector_push(&realm->heap->jobs, &job);
	if (error != 0)
		return error;

	/* Succeeded: the job waits for the next checkpoint. */
	return 0;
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
	heap->jobs_running = 0;
	heap->jobs_generation = 0;
	heap->running = NULL;
	heap->incumbent = NULL;
	heap->incumbent_floor = NULL;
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
}

/*
 * Marks what the agent's queue holds: the callbacks and arguments, the
 * realms the jobs run in and the realms with rejections waiting.
 */
void
vm_jobs_trace(
	struct vm_heap *heap)
{
	struct vm_realm **listed;
	struct vm_job *job;
	size_t index;

	/* The microtasks waiting for a checkpoint, and the managed realms they run in. */
	for (index = 0; index < heap->jobs.count; index++) {
		job = wb_vector_at(&heap->jobs, index);
		vm_heap_visit_value(heap, &job->callback);
		vm_heap_visit_value(heap, &job->argument);
		if (job->realm != NULL && job->realm->managed)
			vm_heap_mark(heap, &job->realm->cell);
		if (job->incumbent != NULL && job->incumbent->managed)
			vm_heap_mark(heap, &job->incumbent->cell);
	}

	/* The incumbent of the callback that runs now, whose registration may be gone (a once listener, a timeout off its queue). */
	if (heap->incumbent != NULL && heap->incumbent->managed)
		vm_heap_mark(heap, &heap->incumbent->cell);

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

	/* Its microtasks keep their place and do nothing. */
	for (index = 0; index < realm->heap->jobs.count; index++) {
		job = wb_vector_at(&realm->heap->jobs, index);
		if (job->realm == realm)
			job->callback = VM_VALUE_EMPTY;
	}

	/* A rejection of a retired realm is not reported. */
	wb_vector_clear(&realm->rejections);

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
	struct vm_realm **listed;
	struct vm_job *job;
	size_t index;

	/* No job names the realm any more (its own jobs were dropped, the others run elsewhere). */
	for (index = 0; index < realm->heap->jobs.count; index++) {
		job = wb_vector_at(&realm->heap->jobs, index);
		if (job->realm == realm)
			job->realm = NULL;
		if (job->incumbent == realm)
			job->incumbent = NULL;
	}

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
 * checkpoint's report, and puts the realm on the agent's list of realms
 * with rejections.
 */
int
vm_jobs_add_rejection(
	struct vm_realm *realm,
	vm_value promise)
{
	int error;

	/* A retired realm reports nothing. */
	if (realm->jobs_retired)
		return 0;

	/* The promise, in the order it was rejected. */
	error = wb_vector_push(&realm->rejections, &promise);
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

	/* Succeeded: the checkpoint reports it unless a handler comes. */
	return 0;
}

/*
 * Begins a callback that a script registered (a job, a timer, an event listener): the realm of that script is
 * the incumbent while no page's script runs in the callback (HTML's prepare to run a callback).  What it replaces
 * goes to *saved, which vm_incumbent_leave puts back when the callback ends.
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
}

/* Ends a callback begun by vm_incumbent_enter. */
void
vm_incumbent_leave(
	struct vm_heap *heap,
	const struct vm_incumbent_saved *saved)
{
	heap->incumbent = saved->incumbent;
	heap->incumbent_floor = saved->floor;
}

/*
 * Runs every queued microtask of the agent in order, including new jobs,
 * until the queue is empty: the microtask checkpoint.  realm names the heap.
 *
 * A job that throws is reported to report (with the realm it ran in and
 * context) and the rest still run.  A job that ends with any other error but
 * running out of memory or a request to end is told to failure (when given)
 * and the rest still run too.  Returns 0, ENOMEM when a job ran out of memory,
 * or VM_TERMINATED when the task was asked to end (the rest are dropped); with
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
	struct vm_heap *heap;
	struct vm_realm **listed;
	struct vm_realm *owner;
	struct vm_job *queued;
	struct vm_job job;
	struct vm_incumbent_saved saved;
	vm_value ignored;
	struct vm_cell *cell;
	size_t next;
	size_t index;
	int is_promise_job;
	int status;

	/* One checkpoint at a time: a job's own call for one waits. */
	heap = realm->heap;
	if (heap->jobs_running)
		return 0;
	heap->jobs_running = 1;

	/* Takes the jobs from the front while there are any (a job may queue more at the end). */
	next = 0;
	while (next < heap->jobs.count) {
		/* A task asked to end runs no more of them: the queue is dropped. */
		status = vm_termination_poll(heap);
		if (status != 0) {
			realm_jobs_drop(heap);
			heap->jobs_running = 0;
			return status;
		}

		/* The job at the front; a dropped one is passed. */
		queued = wb_vector_at(&heap->jobs, next);
		job = *queued;
		next++;
		if (job.callback == VM_VALUE_EMPTY)
			continue;

		/* A promise's job (ws074-p086) is a cell of its own type rather than a function. */
		owner = job.realm;
		is_promise_job = 0;
		if (vm_value_is_cell(job.callback)) {
			cell = vm_value_as_cell(job.callback);
			if (cell->type == &vm_promise_job_type)
				is_promise_job = 1;
		}

		/* Runs the job in its own realm: a promise's, or a function to call; the script that queued it is the incumbent. */
		/*
		 * vm_jobs_trace marks heap->incumbent, and the job's entry also stays in the queue until the checkpoint ends.
		 * A checkpoint runs only with no script running, so the floor is NULL here unless one ever runs inside a run.
		 */
		vm_incumbent_enter(heap, job.incumbent, &saved);
		if (is_promise_job) {
			status = vm_promise_run_job(owner, job.callback, job.argument);
		} else {
			status = vm_call(owner, job.callback, VM_VALUE_UNDEFINED, &job.argument, 1, &ignored);
		}
		vm_incumbent_leave(heap, &saved);

		/* An exception is reported and cleared; running out of memory or a request to end ends the checkpoint. */
		if (status == VM_THROWN) {
			if (report != NULL)
				report(owner, owner->exception, context);
			owner->exception = VM_VALUE_UNDEFINED;
		} else if (status != 0 && status != ENOMEM && status != VM_TERMINATED && failure != NULL) {
			/* An error the engine could not raise as an exception: said, and the rest still run. */
			owner->exception = VM_VALUE_UNDEFINED;
			failure(owner, status, context);
		} else if (status != 0) {
			realm_jobs_drop(heap);
			heap->jobs_running = 0;
			return status;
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
	heap->jobs_running = 0;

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
	struct vm_function *prototype_function;
	vm_value key;
	int error;

	/* Object.prototype: the end of every prototype chain. */
	realm->object_prototype = vm_object_create(realm->heap, NULL);
	if (realm->object_prototype == NULL)
		return ENOMEM;

	/*
	 * Function.prototype: itself a function (that returns undefined) whose
	 * prototype is Object.prototype.  It is made while the realm's
	 * function_prototype is still NULL, then given its prototype.
	 */
	prototype_function = vm_function_create_native(realm, "", 0, realm_empty_function);
	if (prototype_function == NULL)
		return ENOMEM;
	prototype_function->object.prototype = realm->object_prototype;
	vm_heap_barrier(realm->heap, &prototype_function->object.cell, realm->object_prototype);
	realm->function_prototype = &prototype_function->object;

	/* Array.prototype: an array whose prototype is Object.prototype. */
	realm->array_prototype = vm_array_create(realm->heap, realm->object_prototype);
	if (realm->array_prototype == NULL)
		return ENOMEM;

	/* The record of the scripts' top-level let and const, which inherits nothing. */
	realm->lexicals = vm_object_create(realm->heap, NULL);
	if (realm->lexicals == NULL)
		return ENOMEM;

	/* The global object, and globalThis on it. */
	realm->global = vm_object_create(realm->heap, realm->object_prototype);
	if (realm->global == NULL)
		return ENOMEM;
	key = vm_key_from_ascii(realm->heap, "globalThis");
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;
	error = vm_object_define(realm->heap, realm->global, key, vm_value_cell(realm->global),
				 VM_PROPERTY_WRITABLE | VM_PROPERTY_CONFIGURABLE);
	if (error != 0)
		return error;

	/* The well-known symbols. */
	error = realm_make_symbols(realm);
	if (error != 0)
		return error;

	/* The global values: undefined, NaN and Infinity, which cannot be changed. */
	error = realm_define_value(realm, "undefined", VM_VALUE_UNDEFINED);
	if (error != 0)
		return error;
	error = realm_define_value(realm, "NaN", vm_value_double(NAN));
	if (error != 0)
		return error;
	error = realm_define_value(realm, "Infinity", vm_value_double(INFINITY));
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
	void *memory;
	int error;

	/* Managed pointers must already denote cells during intrinsic creation. */
	*realm = NULL;
	if (managed) {
		made = vm_heap_alloc(heap, &realm_type, sizeof(*made));
	} else {
		made = calloc(1, sizeof(*made));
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

	/* No realm-aware property operation is active before the realm is published. */
	made->property_depth = 0;
	made->lazy_making = NULL;
	made->headroom = 0;

	/* Initialize the rejection list before the realm can execute script. */
	wb_vector_init(&made->rejections, sizeof(vm_value));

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
			free(made);
		return ENOMEM;
	}
	made->stack = memory;
	made->stack_committed = REALM_STACK_FIRST;

	/* A manual realm needs a root; a managed realm is reached as a cell. */
	made->stack_capacity = REALM_STACK_SLOTS;
	if (!managed) {
		error = vm_heap_add_tracer_fast(heap, realm_trace, made);
		if (error != 0) {
			realm_release(made);
			free(made);
			return error;
		}
	}

	/* Creates the existing globals and intrinsic skeleton in this realm, among the old cells (C structures keep them by address). */
	vm_heap_pretenure_begin(heap);
	error = realm_fill(made);
	vm_heap_pretenure_end(heap);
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
		made->global->internal = vm_value_cell(made);
		vm_heap_barrier(heap, &made->global->cell, &made->cell);
		made->object_prototype->internal = vm_value_cell(made);
		vm_heap_barrier(heap, &made->object_prototype->cell, &made->cell);
	}

	/* Succeeded: the caller receives a fully initialized realm. */
	*realm = made;
	return 0;
}

/* Marks a managed realm and the cells retained by its host. */
static void
realm_cell_trace(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct vm_realm *realm;

	/* Uses the same root walk for explicit and GC ownership. */
	realm = (struct vm_realm *)cell;
	realm_trace(heap, realm);

	/* Host records are malloc objects whose cells need this owner's trace. */
	if (realm->host_trace != NULL)
		realm->host_trace(heap, realm->host);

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
	wb_os_release(realm->stack, REALM_STACK_BYTES);

	/* A failed managed creation can be finalized later without a second free. */
	realm->stack = NULL;
	realm->stack_top = 0;
	realm->stack_capacity = 0;
	realm->stack_committed = 0;

	/* Succeeded: the stack and queued work no longer own C allocations. */
	return;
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
	 * The intrinsic objects, where made, by value: they are made old and
	 * never move, since C structures keep their addresses as well (the test
	 * of moving moves them all the same, VM_HEAP_TRACE_FIELD).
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

	/* The realm that takes the retired realm's microtasks stays alive with it (a realm is never moved). */
	if (realm->job_target != NULL && realm->job_target->managed)
		vm_heap_mark(heap, &realm->job_target->cell);

	/* The promises rejected while unhandled, waiting for the checkpoint's report. */
	vm_promise_trace_rejections(heap, realm);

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
	vm_value key;
	int error;

	/* The name's key. */
	key = vm_key_from_ascii(realm->heap, name);
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;

	/* The property. */
	error = vm_object_define(realm->heap, realm->global, key, value, 0);
	if (error != 0)
		return error;

	/* Succeeded: the value is defined. */
	return 0;
}

/*
 * Reports each promise of the realm's list of rejections that is still
 * unhandled (a rejection nothing handled by the end of the checkpoint),
 * with reporting_rejection set so the embedder writes it as a promise's,
 * and empties the list.
 */
static void
realm_report_rejections(
	struct vm_realm *realm,
	vm_job_report report,
	void *context)
{
	struct vm_promise *object;
	vm_value *promise;
	vm_value reason;
	size_t index;
	int state;

	/* Each promise, in the order it was rejected (a report runs no script, so the list does not change). */
	for (index = 0; index < realm->rejections.count; index++) {
		promise = wb_vector_at(&realm->rejections, index);
		object = (struct vm_promise *)vm_value_as_cell(*promise);
		if (object->handled)
			continue;

		/* The reason, reported as a promise's. */
		state = vm_promise_state(*promise, &reason);
		if (report == NULL || state != (int)VM_PROMISE_REJECTED)
			continue;
		realm->reporting_rejection = 1;
		report(realm, reason, context);
		realm->reporting_rejection = 0;
	}

	/* The list is spent. */
	wb_vector_clear(&realm->rejections);

	/* Succeeded: every unhandled rejection was considered and the list released. */
	return;
}

/* Makes the well-known symbols of a realm, each with its description. */
static int
realm_make_symbols(
	struct vm_realm *realm)
{
	struct vm_string *description;
	size_t length;
	int index;

	/* Each symbol, held by the realm as soon as it is made. */
	for (index = 0; index < (int)VM_SYMBOLS; index++) {
		length = strlen(realm_symbol_names[index]);
		description = vm_string_from_utf8(realm->heap, realm_symbol_names[index], length);
		if (description == NULL)
			return ENOMEM;
		realm->symbols[index] = vm_symbol_create(realm->heap, vm_value_cell(description));
		if (realm->symbols[index] == NULL)
			return ENOMEM;
	}

	/* Succeeded: the realm has its symbols. */
	return 0;
}
