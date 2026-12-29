/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Promises (ws074-p086): the promise object, its resolution and
 * settlement, its reactions, and the jobs that run them in the realm's
 * queue of microtasks.  The Promise constructor and its methods
 * (js/builtin_promise.c) and await (generator.c) are built on these.
 *
 * A reaction waits in its promise's list until the promise settles and is
 * then queued as a microtask (a cell of vm_promise_job_type in the realm's
 * queue, which vm_run_jobs hands to vm_promise_run_job).  A promise
 * rejected while nothing handles it is kept in the realm's list of
 * rejections, which the end of the checkpoint reports if nothing handled
 * it meanwhile.
 */

#include "vm/bytecode.h"
#include "vm/internal.h"

#include <errno.h>
#include <string.h>

/*
 * The shared state of a pair of resolving functions: the promise they
 * settle and whether one of them has been called (after which both do
 * nothing).  Each function holds the record as its data.
 */
struct promise_record {
	struct vm_cell cell;
	vm_value promise;
	int already_resolved;
	int reserved;
};

static void promise_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static void promise_job_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static void promise_record_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static struct vm_promise_job *promise_job_create(struct vm_realm *realm, uint32_t kind);
static int promise_resolve_with(struct vm_realm *realm, vm_value promise, vm_value resolution);
static int promise_settle(struct vm_realm *realm, vm_value promise, uint32_t state, vm_value value);
static int promise_add_job(struct vm_realm *realm, struct vm_promise *promise, struct vm_promise_job *job);
static int promise_run_reaction_covered(struct vm_cover cover, struct vm_realm *realm, struct vm_promise_job *job, vm_value argument);
static int promise_run_thenable_covered(struct vm_cover cover, struct vm_realm *realm, struct vm_promise_job *job, vm_value argument);
static int promise_resolve_function(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int promise_reject_function(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* The cell type of promises: objects that also hold their result and their reactions. */
const struct vm_cell_type vm_promise_type = {
	"promise", promise_trace, NULL, VM_CELL_SIZED | VM_CELL_OBJECT
};

/* The cell type of a promise's jobs: they hold their handlers, the promise they settle and the run they resume. */
const struct vm_cell_type vm_promise_job_type = {
	"promise job", promise_job_trace, NULL, 0
};

/* The cell type of the record a pair of resolving functions share. */
static const struct vm_cell_type promise_record_type = {
	"promise resolution", promise_record_trace, NULL, 0
};

/*
 * Tells whether a value is a promise (an object made by vm_promise_create).
 */
int
vm_value_is_promise(
	vm_value value)
{
	struct vm_cell *cell;
	int is_cell;

	/* Only a cell can be one. */
	is_cell = vm_value_is_cell(value);
	if (!is_cell)
		return 0;

	/* A promise's cell has the promise type. */
	cell = vm_value_as_cell(value);
	if (cell->type == &vm_promise_type)
		return 1;

	/* Another cell. */
	return 0;
}

/*
 * Makes a pending promise with a prototype (NULL for Promise.prototype, or
 * Object.prototype before the built-ins).
 */
int
vm_promise_create(
	struct vm_realm *realm,
	struct vm_object *prototype,
	vm_value *promise)
{
	struct vm_promise *made;
	vm_value prototype_value;
	size_t mark;
	int error;

	/* The prototype the promise gets when none is given. */
	*promise = VM_VALUE_UNDEFINED;
	if (prototype == NULL)
		prototype = realm->intrinsics[VM_INTRINSIC_PROMISE_PROTOTYPE];
	if (prototype == NULL)
		prototype = realm->object_prototype;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	prototype_value = vm_value_cell(prototype);
	vm_pin_argument(realm->heap, &prototype_value);

	/* The cell, an object of the promise kind. */
	made = (struct vm_promise *)(void *)vm_object_alloc(realm->heap, &vm_promise_type, VM_SLOT_BASE(struct vm_promise), VM_KIND_PROMISE, 0U, 0U);
	if (made == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	error = vm_object_init(realm->heap, &made->object, VM_SLOT_BASE(struct vm_promise), vm_object_of(prototype_value));
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Pending, with no reactions yet. */
	made->state = VM_PROMISE_PENDING;
	made->result = VM_VALUE_UNDEFINED;
	made->first = NULL;
	made->last = NULL;

	/* Succeeded: the promise. */
	*promise = vm_value_cell(made);
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Reports a promise's state (VM_PROMISE_*) and, once it is settled, its
 * value or reason.
 */
int
vm_promise_state(
	vm_value promise,
	vm_value *result)
{
	struct vm_promise *object;

	/* The state and the result. */
	object = vm_promise_of(promise);
	*result = object->result;

	/* Reports the state. */
	return (int)object->state;
}

/*
 * Tells whether anything handles a promise's rejection.
 */
int
vm_promise_handled(
	vm_value promise)
{
	struct vm_promise *object;

	/* A reaction added to it, or an await of it, handles it. */
	object = vm_promise_of(promise);
	return object->handled != 0U;
}

/*
 * Records that a window told of a promise's rejection as unhandled.  A
 * handler added later is then told of to that window (window is its number,
 * vm_heap_rejection_number).
 */
void
vm_promise_reported(
	vm_value promise,
	uint32_t window)
{
	struct vm_promise *object;

	/* A plain number: the collector looks at nothing of it. */
	object = vm_promise_of(promise);
	object->reported = window;
}

/*
 * Makes the pair of resolving functions of a promise (what a Promise
 * executor receives): the first call of either settles or resolves the
 * promise, and every later call does nothing.
 */
int
vm_promise_resolving_functions(
	struct vm_realm *realm,
	vm_value promise,
	vm_value *resolve,
	vm_value *reject)
{
	struct promise_record *record;
	vm_value shared;
	size_t mark;
	struct vm_function *function;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &promise);
	vm_pin_local(realm->heap, &shared);

	/* The record the two share. */
	record = vm_heap_alloc(realm->heap, &promise_record_type, sizeof(*record));
	if (record == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	record->promise = promise;
	record->already_resolved = 0;
	shared = vm_value_cell(record);

	/* The resolve function. */
	function = vm_function_create_native(realm, "", 1, promise_resolve_function);
	if (function == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	function->data = shared;
	vm_heap_barrier_value(realm->heap, &function->object.cell, shared);
	*resolve = vm_value_cell(function);

	/* The reject function. */
	function = vm_function_create_native(realm, "", 1, promise_reject_function);
	if (function == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	function->data = shared;
	vm_heap_barrier_value(realm->heap, &function->object.cell, shared);
	*reject = vm_value_cell(function);

	/* Succeeded: the pair. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Resolves a promise the engine made itself (the promise of an async
 * function, of then, of Promise.resolve): with a thenable it follows the
 * thenable, with anything else it is fulfilled.  Only the first
 * resolution or rejection counts.  Returns 0 or an errno value.
 */
int
vm_promise_resolve(
	struct vm_realm *realm,
	vm_value promise,
	vm_value resolution)
{
	struct vm_promise *object;
	int status;

	/* A promise whose resolution is decided keeps it. */
	object = vm_promise_of(promise);
	if (object->resolved)
		return 0;
	object->resolved = 1;

	/* The resolution. */
	status = promise_resolve_with(realm, promise, resolution);
	if (status != 0)
		return status;

	/* Succeeded: the promise is resolved. */
	return 0;
}

/*
 * Rejects a promise the engine made itself with a reason, unless its
 * resolution is already decided.  Returns 0 or an errno value.
 */
int
vm_promise_reject(
	struct vm_realm *realm,
	vm_value promise,
	vm_value reason)
{
	struct vm_promise *object;
	int status;

	/* A promise whose resolution is decided keeps it. */
	object = vm_promise_of(promise);
	if (object->resolved)
		return 0;
	object->resolved = 1;

	/* The rejection. */
	status = promise_settle(realm, promise, VM_PROMISE_REJECTED, reason);
	if (status != 0)
		return status;

	/* Succeeded: the promise is rejected. */
	return 0;
}

/*
 * Adds a reaction to a promise (PerformPromiseThen): when it settles,
 * on_fulfilled or on_rejected (either undefined for none) runs in a
 * microtask, and derived (undefined for none) is resolved with what the
 * handler returns or rejected with what it throws.  resolve and reject
 * are derived's resolving functions, or the empty value when the engine
 * made derived and settles it directly.  The promise counts as handled
 * from then on.
 */
int
vm_promise_then(
	struct vm_realm *realm,
	vm_value promise,
	vm_value on_fulfilled,
	vm_value on_rejected,
	vm_value derived,
	vm_value resolve,
	vm_value reject)
{
	struct vm_promise_job *job;
	int callable;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &derived);
	vm_pin_argument(realm->heap, &on_fulfilled);
	vm_pin_argument(realm->heap, &on_rejected);
	vm_pin_argument(realm->heap, &promise);
	vm_pin_argument(realm->heap, &reject);
	vm_pin_argument(realm->heap, &resolve);

	/* The reaction, with a handler only where one can be called. */
	job = promise_job_create(realm, VM_JOB_REACTION);
	if (job == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	callable = vm_value_is_callable(on_fulfilled);
	if (callable)
		job->on_fulfilled = on_fulfilled;
	callable = vm_value_is_callable(on_rejected);
	if (callable)
		job->on_rejected = on_rejected;
	job->derived = derived;
	job->resolve = resolve;
	job->reject = reject;

	/* It waits for the promise, or is queued at once when the promise is settled. */
	status = promise_add_job(realm, vm_promise_of(promise), job);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the reaction is added. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Turns a value into a promise of Promise (PromiseResolve): the value
 * itself when it is a promise whose constructor is Promise, otherwise a new
 * promise resolved with it.  Returns 0, VM_THROWN (reading a promise's
 * constructor threw) or an errno value.
 */
int
vm_promise_coerce(
	struct vm_realm *realm,
	vm_value value,
	vm_value *promise)
{
	vm_value constructor;
	vm_value intrinsic;
	vm_value key;
	int is_promise;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &constructor);
	vm_pin_argument(realm->heap, &value);

	/* A promise whose constructor is Promise is used as it is. */
	*promise = VM_VALUE_UNDEFINED;
	is_promise = vm_value_is_promise(value);
	if (is_promise) {
		key = vm_key_from_ascii(realm->heap, "constructor");
		if (key == VM_VALUE_EMPTY)
			return vm_pin_return(realm->heap, mark, ENOMEM);
		status = vm_get(realm, value, key, &constructor);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		intrinsic = VM_VALUE_UNDEFINED;
		if (realm->intrinsics[VM_INTRINSIC_PROMISE] != NULL)
			intrinsic = vm_value_cell(realm->intrinsics[VM_INTRINSIC_PROMISE]);
		if (vm_same_object(constructor, intrinsic)) {
			*promise = value;
			return vm_pin_return(realm->heap, mark, 0);
		}
	}

	/* Anything else becomes a new promise resolved with it. */
	status = vm_promise_create(realm, NULL, promise);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = vm_promise_resolve(realm, *promise, value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the promise. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Makes an async function's run wait for a value (await): the value
 * itself when it is a promise made by Promise, otherwise a new promise
 * resolved with it; when that promise settles, a microtask resumes the
 * run.  Returns 0, VM_THROWN (reading a promise's constructor threw) or an
 * errno value.
 */
int
vm_promise_await(
	struct vm_realm *realm,
	vm_value value,
	struct vm_generator *generator,
	uint32_t kind)
{
	struct vm_promise_job *job;
	vm_value promise;
	vm_value generator_value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	generator_value = vm_value_cell(generator);
	vm_pin_argument(realm->heap, &generator_value);
	vm_pin_local(realm->heap, &promise);

	/* The promise of the value. */
	status = vm_promise_coerce(realm, value, &promise);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The job that resumes the run once the promise settles. */
	job = promise_job_create(realm, kind);
	if (job == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	job->generator = vm_generator_of(generator_value);
	status = promise_add_job(realm, vm_promise_of(promise), job);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the run waits. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Makes the promise of an async-from-sync iterator's result follow a
 * promise of the value (PerformPromiseThen with the built-in unwrap
 * handlers): once promise settles, derived is settled with an iterator
 * result { value, done } or rejected, closing the synchronous iterator
 * first when closes is set.  No script-visible function is made, so nothing
 * of the script's can be reached through then.
 */
int
vm_promise_unwrap_then(
	struct vm_realm *realm,
	vm_value promise,
	vm_value derived,
	vm_value iterator,
	int done,
	int closes)
{
	struct vm_promise_job *job;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &derived);
	vm_pin_argument(realm->heap, &iterator);
	vm_pin_argument(realm->heap, &promise);

	/* The job, holding what the settlement needs. */
	job = promise_job_create(realm, VM_JOB_ITER_UNWRAP);
	if (job == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	job->derived = derived;
	job->on_fulfilled = iterator;
	job->done = (uint32_t)done;
	job->closes = (uint32_t)closes;
	status = promise_add_job(realm, vm_promise_of(promise), job);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the job waits for the promise. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Runs a promise's job from the realm's queue of microtasks with its
 * argument (the settled value or reason, or the thenable).  Returns 0,
 * VM_THROWN (the checkpoint reports it) or an errno value.
 */
int
vm_promise_run_job(
	struct vm_realm *realm,
	vm_value job_value,
	vm_value argument)
{
	int status;

	/* Runs without a cover. */
	status = vm_promise_run_job_covered(VM_COVER_NONE, realm, job_value, argument);
	return status;
}

/*
 * Runs a promise's job as vm_promise_run_job does, for C code that has a
 * cover (vm/gc.h).
 */
int
vm_promise_run_job_covered(
	struct vm_cover cover,
	struct vm_realm *realm,
	vm_value job_value,
	vm_value argument)
{
	struct vm_promise_job *job;
	int how;
	int status;

	/* Each kind of job. */
	job = (struct vm_promise_job *)vm_value_as_cell(job_value);
	switch (job->kind) {
	case VM_JOB_AWAIT:
		/* The async function goes on with the value, or with the reason thrown at its await. */
		how = VM_RESUME_NEXT;
		if (job->rejected)
			how = VM_RESUME_THROW;
		status = vm_generator_continue_covered(cover, realm, job->generator, argument, how);
		break;
	case VM_JOB_ASYNC_GEN_RETURN:
		/* An async generator's return value settled: its request completes with it. */
		status = vm_async_generator_return(realm, job->generator, argument, (int)job->rejected);
		break;
	case VM_JOB_ITER_UNWRAP:
		/* An async-from-sync iterator's value settled: its promise follows. */
		status = vm_async_unwrap_run(realm, job, argument);
		break;
	case VM_JOB_THENABLE:
		status = promise_run_thenable_covered(cover, realm, job, argument);
		break;
	default:
		status = promise_run_reaction_covered(cover, realm, job, argument);
		break;
	}

	/* What the job did not survive. */
	if (status != 0)
		return status;

	/* Succeeded: the job ran. */
	return 0;
}

/*
 * Marks the promises and sources of a realm's records of rejections, those
 * of the checkpoint and those left for the host (the realm's tracer calls
 * this).
 */
void
vm_promise_trace_rejections(
	struct vm_heap *heap,
	struct vm_realm *realm)
{
	struct vm_rejection *record;
	size_t index;

	/* Each record the checkpoint takes. */
	for (index = 0; index < realm->rejections.count; index++) {
		record = wb_vector_at(&realm->rejections, index);
		vm_heap_visit_value(heap, &record->promise);
		vm_heap_visit_value(heap, &record->source);
	}

	/* Each record left for the host. */
	for (index = 0; index < realm->notices.count; index++) {
		record = wb_vector_at(&realm->notices, index);
		vm_heap_visit_value(heap, &record->promise);
		vm_heap_visit_value(heap, &record->source);
	}
}

/* Marks what a promise refers to: what every object refers to, its result and its reactions. */
static void
promise_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct vm_promise *promise;

	/* The object's shape, prototype, slots and elements; a stale one has only the promise that took its place. */
	vm_object_trace(visitor, cell);
	if ((cell->gc & VM_GC_STALE) != 0U)
		return;

	/* The value or the reason, and the first reaction (each marks the next) and the last. */
	promise = (struct vm_promise *)cell;
	vm_visit_value(visitor, &promise->result);
	if (promise->first != NULL)
		VM_HEAP_VISIT_FIELD(visitor->heap, promise->first);
	if (promise->last != NULL)
		VM_HEAP_VISIT_FIELD(visitor->heap, promise->last);
}

/* Marks what a promise's job refers to: the next reaction, its handlers, the promise it settles and the run it resumes. */
static void
promise_job_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct vm_promise_job *job;

	/* The next reaction in its promise's list. */
	job = (struct vm_promise_job *)cell;
	if (job->next != NULL)
		VM_HEAP_VISIT_FIELD(visitor->heap, job->next);

	/* The handlers, the derived promise and its functions. */
	vm_visit_value(visitor, &job->on_fulfilled);
	vm_visit_value(visitor, &job->on_rejected);
	vm_visit_value(visitor, &job->derived);
	vm_visit_value(visitor, &job->resolve);
	vm_visit_value(visitor, &job->reject);
	vm_visit_value(visitor, &job->task_state);

	/* The async function's run. */
	if (job->generator != NULL)
		VM_HEAP_VISIT_FIELD(visitor->heap, job->generator);

	/* The realm of the script that added it, when the heap owns it (a realm is never moved). */
	if (job->incumbent != NULL && job->incumbent->managed)
		vm_visit_fixed(visitor, &job->incumbent->cell);
}

/* Marks the promise a pair of resolving functions settles. */
static void
promise_record_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct promise_record *record;

	/* The promise. */
	record = (struct promise_record *)cell;
	vm_visit_value(visitor, &record->promise);
}

/* Makes a promise's job of a kind with nothing in it; NULL when out of memory. */
static struct vm_promise_job *
promise_job_create(
	struct vm_realm *realm,
	uint32_t kind)
{
	struct vm_promise_job *job;

	/* The cell (zeroed: no next, no run). */
	job = vm_heap_alloc(realm->heap, &vm_promise_job_type, sizeof(*job));
	if (job == NULL)
		return NULL;

	/* The kind; no handlers and no promise to settle yet. */
	job->kind = kind;
	job->on_fulfilled = VM_VALUE_UNDEFINED;
	job->on_rejected = VM_VALUE_UNDEFINED;
	job->derived = VM_VALUE_UNDEFINED;
	job->resolve = VM_VALUE_EMPTY;
	job->reject = VM_VALUE_EMPTY;
	job->task_state = VM_VALUE_UNDEFINED;

	/* Succeeded: the job. */
	return job;
}

/*
 * Resolves a promise with a value, whoever decided the resolution: the
 * promise itself is a TypeError, a thenable is followed (a job calls its
 * then), and anything else fulfills the promise.
 */
static int
promise_resolve_with(
	struct vm_realm *realm,
	vm_value promise,
	vm_value resolution)
{
	struct vm_promise_job *job;
	vm_value error_value;
	vm_value reason;
	vm_value then;
	vm_value key;
	int is_object;
	int callable;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &error_value);
	vm_pin_argument(realm->heap, &promise);
	vm_pin_argument(realm->heap, &resolution);
	vm_pin_local(realm->heap, &then);

	/* A promise resolved with itself can never settle: it is rejected. */
	if (vm_same_object(resolution, promise)) {
		status = vm_error_create(realm, VM_ERROR_TYPE, "A promise cannot be resolved with itself, as that makes a cycle", &error_value);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		status = promise_settle(realm, promise, VM_PROMISE_REJECTED, error_value);
		return vm_pin_return(realm->heap, mark, status);
	}

	/* A value that is not an object fulfills it. */
	is_object = vm_value_is_object(resolution);
	if (!is_object) {
		status = promise_settle(realm, promise, VM_PROMISE_FULFILLED, resolution);
		return vm_pin_return(realm->heap, mark, status);
	}

	/* An object's then; reading it may throw, which rejects the promise. */
	key = vm_key_from_ascii(realm->heap, "then");
	if (key == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	status = vm_get(realm, resolution, key, &then);
	if (status == VM_THROWN) {
		reason = realm->exception;
		realm->exception = VM_VALUE_UNDEFINED;
		status = promise_settle(realm, promise, VM_PROMISE_REJECTED, reason);
		return vm_pin_return(realm->heap, mark, status);
	}

	/* What failed goes back to the caller. */
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* An object without a then to call fulfills it. */
	callable = vm_value_is_callable(then);
	if (!callable) {
		status = promise_settle(realm, promise, VM_PROMISE_FULFILLED, resolution);
		return vm_pin_return(realm->heap, mark, status);
	}

	/* A thenable: a job calls its then with the promise's resolving functions. */
	job = promise_job_create(realm, VM_JOB_THENABLE);
	if (job == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	job->derived = promise;
	job->on_fulfilled = then;
	status = vm_enqueue_job(realm, vm_value_cell(job), resolution);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the promise follows the thenable. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Settles a pending promise (a settled one stays as it is): its state and
 * result, its reactions queued in order, and a rejection nothing handles
 * kept for the checkpoint's report.
 */
static int
promise_settle(
	struct vm_realm *realm,
	vm_value promise,
	uint32_t state,
	vm_value value)
{
	struct vm_promise *object;
	struct vm_promise_job *job;
	int status;

	/* A promise settles only once. */
	object = vm_promise_of(promise);
	if (object->state != VM_PROMISE_PENDING)
		return 0;

	/* Its state and its value or reason. */
	object->state = state;
	object->result = value;
	vm_heap_barrier_value(realm->heap, &object->object.cell, value);

	/* Each waiting reaction is queued in the order it came, with the value or the reason. */
	for (job = object->first; job != NULL; job = job->next) {
		if (state == VM_PROMISE_REJECTED)
			job->rejected = 1;
		status = vm_enqueue_job_from(realm, vm_value_cell(job), value, job->incumbent, job->task_state);
		if (status != 0)
			return status;
	}

	/* The list is spent (the queue holds the jobs now). */
	vm_promise_now(object)->first = NULL;
	vm_promise_now(object)->last = NULL;

	/* A rejection nothing handles yet is kept for the checkpoint's report. */
	if (state == VM_PROMISE_REJECTED && !vm_promise_now(object)->handled) {
		status = vm_jobs_add_rejection(realm, promise);
		if (status != 0)
			return status;
	}

	/* Succeeded: the promise is settled. */
	return 0;
}

/*
 * Adds a job to a promise: at the end of the list while it is pending,
 * into the queue at once when it is settled.  The promise is handled from
 * then on.
 */
static int
promise_add_job(
	struct vm_realm *realm,
	struct vm_promise *promise,
	struct vm_promise_job *job)
{
	int status;

	/* The promise in use: the caller may have one that was replaced. */
	promise = vm_promise_now(promise);

	/* A rejection told of as unhandled tells that a handler came, once. */
	if (!promise->handled && promise->reported != 0U) {
		status = vm_jobs_add_handled(realm, vm_value_cell(promise), promise->reported);
		if (status != 0)
			return status;
		promise->reported = 0U;
	}

	/* Any reaction handles the promise (its rejection is not reported); the script that adds it is its incumbent. */
	promise->handled = 1;
	job->incumbent = vm_incumbent_realm(realm->heap);
	vm_heap_barrier(realm->heap, &job->cell, job->incumbent);
	job->task_state = realm->heap->task_state;
	vm_heap_barrier_value(realm->heap, &job->cell, job->task_state);

	/* A pending promise keeps the job until it settles. */
	if (promise->state == VM_PROMISE_PENDING) {
		if (promise->last == NULL) {
			promise->first = job;
		} else {
			promise->last->next = job;
			vm_heap_barrier(realm->heap, &promise->last->cell, job);
		}

		/* The job is the list's last now. */
		promise->last = job;
		vm_heap_barrier(realm->heap, &promise->object.cell, job);
		return 0;
	}

	/* A settled promise queues the job now, with its value or reason. */
	if (promise->state == VM_PROMISE_REJECTED)
		job->rejected = 1;
	status = vm_enqueue_job_from(realm, vm_value_cell(job), promise->result, job->incumbent, job->task_state);
	if (status != 0)
		return status;

	/* Succeeded: the job is queued. */
	return 0;
}

/*
 * Runs a reaction (NewPromiseReactionJob): its handler for the way the
 * promise settled with the argument, or the argument itself without one,
 * and the derived promise resolved or rejected with the outcome.
 */
static int
promise_run_reaction_covered(
	struct vm_cover cover,
	struct vm_realm *realm,
	struct vm_promise_job *job,
	vm_value argument)
{
	vm_value handler;
	vm_value callee;
	vm_value value;
	vm_value ignored;
	int rejects;
	vm_value job_value;
	size_t mark;
	int status;

	/* The handler for the way the promise settled. */
	handler = job->on_fulfilled;
	if (job->rejected)
		handler = job->on_rejected;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &argument);
	vm_pin_argument(realm->heap, &handler);
	vm_pin_local(realm->heap, &callee);
	vm_pin_local(realm->heap, &ignored);
	job_value = vm_value_cell(job);
	vm_pin_argument(realm->heap, &job_value);
	vm_pin_local(realm->heap, &value);

	/* Without one, the value passes on the way it came. */
	if (handler == VM_VALUE_UNDEFINED) {
		value = argument;
		rejects = (int)vm_promise_job_of(job_value)->rejected;
	} else {
		/* The handler's return value resolves, what it throws rejects. */
		status = vm_function_call_covered(cover, realm, &handler, &vm_undefined_slot, &argument, 1, &value);
		rejects = 0;
		if (status == VM_THROWN) {
			value = realm->exception;
			realm->exception = VM_VALUE_UNDEFINED;
			rejects = 1;
		} else if (status != 0) {
			return vm_pin_return(realm->heap, mark, status);
		}
	}

	/* No derived promise: nothing more to do. */
	if (vm_promise_job_of(job_value)->derived == VM_VALUE_UNDEFINED)
		return vm_pin_return(realm->heap, mark, 0);

	/* A promise the engine made is settled directly. */
	if (vm_promise_job_of(job_value)->resolve == VM_VALUE_EMPTY) {
		if (rejects) {
			status = vm_promise_reject(realm, vm_promise_job_of(job_value)->derived, value);
		} else {
			status = vm_promise_resolve(realm, vm_promise_job_of(job_value)->derived, value);
		}

		/* Reports how the settlement went. */
		return vm_pin_return(realm->heap, mark, status);
	}

	/* Another's promise, through its resolving functions (what they throw is the job's). */
	if (rejects) {
		callee = vm_promise_job_of(job_value)->reject;
		status = vm_function_call_covered(cover, realm, &callee, &vm_undefined_slot, &value, 1, &ignored);
	} else {
		callee = vm_promise_job_of(job_value)->resolve;
		status = vm_function_call_covered(cover, realm, &callee, &vm_undefined_slot, &value, 1, &ignored);
	}

	/* What failed goes back to the caller. */
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the derived promise has the outcome. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Runs a thenable's job (NewPromiseResolveThenableJob): its then called
 * with a new pair of resolving functions of the promise; what then throws
 * rejects the promise unless it was resolved already.
 */
static int
promise_run_thenable_covered(
	struct vm_cover cover,
	struct vm_realm *realm,
	struct vm_promise_job *job,
	vm_value argument)
{
	vm_value functions[2];
	vm_value callee;
	vm_value reason;
	vm_value ignored;
	vm_value job_value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &argument);
	functions[0] = VM_VALUE_UNDEFINED;
	functions[1] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, functions, 2U);
	vm_pin_local(realm->heap, &callee);
	vm_pin_local(realm->heap, &ignored);
	job_value = vm_value_cell(job);
	vm_pin_argument(realm->heap, &job_value);
	vm_pin_local(realm->heap, &reason);

	/* The promise's resolving functions. */
	status = vm_promise_resolving_functions(realm, vm_promise_job_of(job_value)->derived, &functions[0], &functions[1]);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* then, called on the thenable. */
	callee = vm_promise_job_of(job_value)->on_fulfilled;
	status = vm_function_call_covered(cover, realm, &callee, &argument, functions, 2, &ignored);
	if (status == VM_THROWN) {
		reason = realm->exception;
		realm->exception = VM_VALUE_UNDEFINED;
		status = vm_function_call_covered(cover, realm, &functions[1], &vm_undefined_slot, &reason, 1, &ignored);
	}

	/* What failed goes back to the caller. */
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the thenable has the promise's functions. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* A promise's resolve function: the first call of the pair resolves the promise with its argument. */
static int
promise_resolve_function(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_function *function;
	struct promise_record *record;
	vm_value resolution;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The pair's record; a later call does nothing. */
	*result = VM_VALUE_UNDEFINED;
	function = vm_function_of(realm->callee);
	record = (struct promise_record *)vm_value_as_cell(function->data);
	if (record->already_resolved)
		return 0;
	record->already_resolved = 1;

	/* The resolution (undefined when none is given). */
	resolution = VM_VALUE_UNDEFINED;
	if (count > 0)
		resolution = args[0];
	status = promise_resolve_with(realm, record->promise, resolution);
	if (status != 0)
		return status;

	/* Succeeded: undefined. */
	return 0;
}

/* A promise's reject function: the first call of the pair rejects the promise with its argument. */
static int
promise_reject_function(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_function *function;
	struct promise_record *record;
	vm_value reason;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The pair's record; a later call does nothing. */
	*result = VM_VALUE_UNDEFINED;
	function = vm_function_of(realm->callee);
	record = (struct promise_record *)vm_value_as_cell(function->data);
	if (record->already_resolved)
		return 0;
	record->already_resolved = 1;

	/* The reason (undefined when none is given). */
	reason = VM_VALUE_UNDEFINED;
	if (count > 0)
		reason = args[0];
	status = promise_settle(realm, record->promise, VM_PROMISE_REJECTED, reason);
	if (status != 0)
		return status;

	/* Succeeded: undefined. */
	return 0;
}
