/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Generators and async functions (ws074-p086): calling one, resuming a
 * generator, and driving an async function from await to await.
 *
 * Both run their code in a run of the interpreter of their own (the frame
 * is the run's entry frame), which a suspend instruction ends: the frame's
 * registers go to the generator cell until the run is resumed.  A call of
 * a generator function runs the code's prologue (its parameters) up to the
 * suspend the compiler puts at the start of the body, and makes the
 * generator object; next, throw and return resume it.  A call of an async
 * function makes its promise and runs the code up to its first await; each
 * await waits on a promise (vm_promise_await) whose settlement resumes the
 * run in a microtask, and the end of the code settles the promise.
 */

#include "vm/bytecode.h"
#include "vm/internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* A synchronous yield* owns the actual iterator and its cached next method independently of user properties. */
struct generator_delegate {
	struct vm_cell cell;
	vm_value iterator;
	vm_value next;
};

/* Reads a value as the generator_delegate it is, until the next call that may collect. */
static __inline struct generator_delegate *
generator_delegate_cast(
	vm_value value)
{
	/* The caller knows the kind; the address is not kept. */
	return (struct generator_delegate *)(void *)vm_value_as_cell(value);
}

/* A request waiting at an async generator: how it resumes the generator, with what, and the promise its result settles. */
struct vm_async_request {
	struct vm_cell cell;
	struct vm_async_request *next;
	vm_value value;
	vm_value promise;
	int how;
};

static void generator_delegate_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static void async_request_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static void generator_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static void generator_registers_trace(struct vm_visitor *visitor, struct vm_cell *cell);

/* The cell type of a generator's run: it holds its function, its saved registers, its frame values and its promise. */
const struct vm_cell_type vm_generator_type = {
	"generator", generator_trace, NULL, 0
};

/* The cell type of a suspended generator's saved register array. */
static const struct vm_cell_type generator_registers_type = {
	"generator registers", generator_registers_trace, NULL, VM_CELL_SIZED
};

/* The delegate record keeps protocol values alive across suspension and reentrant collection. */
static const struct vm_cell_type generator_delegate_type = {
	"generator delegate", generator_delegate_trace, NULL, 0
};

/* The cell type of an async generator's request. */
static const struct vm_cell_type async_request_type = {
	"async generator request", async_request_trace, NULL, 0
};

static PORTABLE_ALWAYS_INLINE int generator_resume(struct vm_cover cover, struct vm_realm *realm, vm_value generator_value, vm_value value, int how, vm_value *result, int *done, int *direct_result, struct vm_realm **result_realm);
static PORTABLE_ALWAYS_INLINE int generator_resume_run(struct vm_realm *realm, vm_value generator_value, vm_value value, int how, vm_value *result, int *done, int *direct_result, struct vm_realm **result_realm);
static PORTABLE_ALWAYS_INLINE int generator_continue(struct vm_cover cover, struct vm_realm *realm, struct vm_generator *generator, vm_value value, int how);
static PORTABLE_ALWAYS_INLINE int generator_continue_run(struct vm_realm *realm, struct vm_generator *generator, vm_value value, int how);
static int async_generator_drain(struct vm_realm *realm, struct vm_generator *generator);
static int async_generator_settle(struct vm_realm *realm, struct vm_generator *generator, int status, vm_value value, int suspended);
static int async_generator_complete(struct vm_realm *realm, struct vm_generator *generator, int reject, vm_value value, int done);
static int async_generator_await_return(struct vm_realm *realm, struct vm_generator *generator);
static struct vm_generator *generator_create(struct vm_realm *realm, struct vm_function *function);
static int generator_object(struct vm_realm *realm, struct vm_function *function, struct vm_generator *generator, vm_value *result);
static int generator_settle(struct vm_realm *realm, struct vm_generator *generator, int status, vm_value value, int suspended);
static void generator_end(struct vm_generator *generator);
static int generator_run(struct vm_realm *realm, struct vm_generator *generator, vm_value value, int how, vm_value *result, int *suspended);

/*
 * Allocates a moving cell that holds a suspended generator's register slots.
 *
 * Returns the initialized cell, or NULL if the requested count overflows or
 * the heap cannot satisfy the allocation.
 */
struct vm_generator_registers *
vm_generator_registers_alloc(
	struct vm_heap *heap,
	uint32_t count,
	int raw)
{
	struct vm_generator_registers *regs;
	size_t slot_count;
	size_t capacity;
	size_t bytes;

	/* Rejects a register count whose byte size would overflow size_t. */
	slot_count = count;
	capacity = (SIZE_MAX - sizeof(*regs)) / sizeof(vm_value);
	if (slot_count > capacity)
		return NULL;

	/* Allocates the zeroed moving cell for the header and register slots. */
	bytes = sizeof(*regs) + slot_count * sizeof(vm_value);
	regs = vm_heap_alloc(heap, &generator_registers_type, bytes);
	if (regs == NULL)
		return NULL;

	/* Records the register count and whether the slots hold untagged raw words. */
	regs->count = count;
	regs->raw = 0U;
	if (raw != 0)
		regs->raw = 1U;

	/* Succeeded: the caller owns the initialized register array cell. */
	return regs;
}

/*
 * Tells whether a function's code is a generator's or an async function's,
 * which a call does not run as an ordinary frame.
 */
int
vm_code_is_suspendable(
	const struct vm_function *function)
{
	/* A native function has no code. */
	if (function->code == NULL)
		return 0;

	/* A generator function. */
	if ((function->code->flags & VM_CODE_GENERATOR) != 0U)
		return 1;

	/* An async function. */
	if ((function->code->flags & VM_CODE_ASYNC) != 0U)
		return 1;

	/* An ordinary function. */
	return 0;
}

/*
 * Calls a generator function or an async function: a generator function's
 * parameters are bound and its generator object is the result; an async
 * function runs up to its first await and its promise is the result.
 * Returns 0, VM_THROWN (a generator's parameters threw) or an errno
 * value.
 */
int
vm_generator_call(
	struct vm_realm *realm,
	struct vm_function *function,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value generator;
	vm_value promise;
	vm_value value;
	int suspended;
	vm_value function_value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	function_value = vm_value_cell(function);
	vm_pin_argument(realm->heap, &function_value);
	vm_pin_local(realm->heap, &generator);
	vm_pin_local(realm->heap, &promise);
	vm_pin_argument(realm->heap, &this_value);
	vm_pin_local(realm->heap, &value);

	/* The run's cell, running from now on. */
	*result = VM_VALUE_UNDEFINED;
	generator = vm_value_cell(generator_create(realm, vm_function_of(function_value)));
	if (generator == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);

	/* An async function: its promise, then its code up to the first await (whatever it throws rejects the promise). */
	if ((vm_function_of(function_value)->code->flags & VM_CODE_ASYNC) != 0U && (vm_function_of(function_value)->code->flags & VM_CODE_GENERATOR) == 0U) {
		status = vm_promise_create(realm, NULL, &promise);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		vm_write(realm->heap, vm_generator_of(generator), &vm_generator_of(generator)->promise, promise);
		status = vm_interpret_start(realm, vm_function_of(function_value), this_value, args, count, vm_generator_of(generator), &value, &suspended);
		status = generator_settle(realm, vm_generator_of(generator), status, value, suspended);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);

		/* Succeeded: the promise of the function's result. */
		*result = vm_generator_of(generator)->promise;
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* A generator function (an async one too): its parameters, up to the suspend at the start of its body. */
	status = vm_interpret_start(realm, vm_function_of(function_value), this_value, args, count, vm_generator_of(generator), &value, &suspended);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (!suspended)
		return vm_pin_return(realm->heap, mark, EINVAL);
	vm_generator_of(generator)->state = VM_GENERATOR_START;

	/* The generator object. */
	status = generator_object(realm, vm_function_of(function_value), vm_generator_of(generator), result);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the generator, not started. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Resumes a generator object (its next, throw or return, by how): the
 * value it yields next (*done 0), or its return value (*done 1).  A
 * generator done, or not started and told to throw or return, does not
 * run.  direct_result identifies a yielded iterator result whose identity
 * the caller must preserve.  result_realm is the realm the iterator
 * result is made in: the generator's function's for a yield (the yield
 * runs there), realm for the end (the run has left the generator).
 * Returns 0, VM_THROWN or an errno value.
 */
int
vm_generator_resume(
	struct vm_realm *realm,
	vm_value generator_value,
	vm_value value,
	int how,
	vm_value *result,
	int *done,
	int *direct_result,
	struct vm_realm **result_realm)
{
	int status;

	/* The caller says nothing of what it holds. */
	status = generator_resume(VM_COVER_NONE, realm, generator_value, value, how, result, done, direct_result, result_realm);
	return status;
}

/*
 * Resumes a generator object as vm_generator_resume does, for C code that
 * has a cover (vm/gc.h).
 */
int
vm_generator_resume_covered(
	struct vm_cover cover,
	struct vm_realm *realm,
	vm_value generator_value,
	vm_value value,
	int how,
	vm_value *result,
	int *done,
	int *direct_result,
	struct vm_realm **result_realm)
{
	int status;

	/* The cover is the caller's. */
	status = generator_resume(cover, realm, generator_value, value, how, result, done, direct_result, result_realm);
	return status;
}

/* Resumes a generator object for C code, counted by the cover for as long as it runs (inlined, with the run too, for one C frame). */
static PORTABLE_ALWAYS_INLINE int
generator_resume(
	struct vm_cover cover,
	struct vm_realm *realm,
	vm_value generator_value,
	vm_value value,
	int how,
	vm_value *result,
	int *done,
	int *direct_result,
	struct vm_realm **result_realm)
{
	struct vm_segment_call call;
	struct vm_agent *agent;
	int status;

	/* The C code that resumes waits meanwhile. */
	agent = realm->heap->agent;
	vm_segment_enter(agent, cover, "vm_generator_resume", &call);
	status = generator_resume_run(realm, generator_value, value, how, result, done, direct_result, result_realm);
	vm_segment_leave(agent, &call);
	return status;
}

/* Resumes a generator object, whatever counted it. */
static PORTABLE_ALWAYS_INLINE int
generator_resume_run(
	struct vm_realm *realm,
	vm_value generator_value,
	vm_value value,
	int how,
	vm_value *result,
	int *done,
	int *direct_result,
	struct vm_realm **result_realm)
{
	vm_value generator;
	struct vm_object *object;
	vm_value yielded;
	int is_object;
	int suspended;
	size_t mark;
	int status;

	/* Only a generator object can be resumed. */
	*result = VM_VALUE_UNDEFINED;
	*done = 1;
	*direct_result = 0;
	*result_realm = realm;
	is_object = vm_value_is_object(generator_value);
	if (!is_object) {
		status = vm_throw_type_error(realm, "next method called on incompatible receiver");
		return status;
	}

	/* An object of another kind is not one either. */
	object = vm_object_of(generator_value);
	if (object->kind != VM_KIND_GENERATOR) {
		status = vm_throw_type_error(realm, "next method called on incompatible receiver");
		return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &generator);
	vm_pin_local(realm->heap, &yielded);

	/* A generator that is running cannot be resumed from inside itself. */
	generator = object->internal;
	if (vm_generator_of(generator)->state == VM_GENERATOR_RUNNING) {
		status = vm_throw_type_error(realm, "Generator is already running");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* A generator not started that is told to throw or return is done without running. */
	if (vm_generator_of(generator)->state == VM_GENERATOR_START && how != VM_RESUME_NEXT)
		generator_end(vm_generator_of(generator));

	/* A generator done: throw throws the value, return returns it, next has nothing more. */
	if (vm_generator_of(generator)->state == VM_GENERATOR_DONE) {
		if (how == VM_RESUME_THROW) {
			status = vm_throw(realm, value);
			return vm_pin_return(realm->heap, mark, status);
		}

		/* Return gives the value back as the end. */
		if (how == VM_RESUME_RETURN)
			*result = value;
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* The run goes on from where it suspended. */
	vm_generator_of(generator)->state = VM_GENERATOR_RUNNING;
	status = generator_run(realm, vm_generator_of(generator), value, how, &yielded, &suspended);
	if (status != 0) {
		generator_end(vm_generator_of(generator));
		return vm_pin_return(realm->heap, mark, status);
	}

	/* It yielded: it waits for the next resumption. */
	if (suspended) {
		vm_generator_of(generator)->state = VM_GENERATOR_SUSPENDED;
		*result = yielded;
		*done = 0;
		*direct_result = (int)vm_generator_of(generator)->direct_result;
		if (vm_generator_of(generator)->function->realm != NULL)
			*result_realm = vm_generator_of(generator)->function->realm;
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* Succeeded: it returned, and is done. */
	generator_end(vm_generator_of(generator));
	*result = yielded;
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Goes on with an async function's run after the promise it awaited
 * settled (how is VM_RESUME_NEXT with the value, VM_RESUME_THROW with the
 * reason), up to its next await or its end.  Returns 0 or an errno value
 * (what the function throws rejects its promise).
 */
int
vm_generator_continue(
	struct vm_realm *realm,
	struct vm_generator *generator,
	vm_value value,
	int how)
{
	int status;

	/* The caller says nothing of what it holds. */
	status = generator_continue(VM_COVER_NONE, realm, generator, value, how);
	return status;
}

/*
 * Goes on with an async function's run as vm_generator_continue does, for C
 * code that has a cover (vm/gc.h).
 */
int
vm_generator_continue_covered(
	struct vm_cover cover,
	struct vm_realm *realm,
	struct vm_generator *generator,
	vm_value value,
	int how)
{
	int status;

	/* The cover is the caller's. */
	status = generator_continue(cover, realm, generator, value, how);
	return status;
}

/* Goes on with an async function's run for C code, counted by the cover for as long as it runs (inlined, with the run too, for one C frame). */
static PORTABLE_ALWAYS_INLINE int
generator_continue(
	struct vm_cover cover,
	struct vm_realm *realm,
	struct vm_generator *generator,
	vm_value value,
	int how)
{
	struct vm_segment_call call;
	struct vm_agent *agent;
	int status;

	/* The C code that goes on with it waits meanwhile. */
	agent = realm->heap->agent;
	vm_segment_enter(agent, cover, "vm_generator_continue", &call);
	status = generator_continue_run(realm, generator, value, how);
	vm_segment_leave(agent, &call);
	return status;
}

/* Goes on with an async function's run, whatever counted it. */
static PORTABLE_ALWAYS_INLINE int
generator_continue_run(
	struct vm_realm *realm,
	struct vm_generator *generator,
	vm_value value,
	int how)
{
	vm_value result;
	int suspended;
	vm_value generator_value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	generator_value = vm_value_cell(generator);
	vm_pin_argument(realm->heap, &generator_value);
	vm_pin_local(realm->heap, &result);

	/* The run from the await. */
	vm_generator_of(generator_value)->state = VM_GENERATOR_RUNNING;
	status = generator_run(realm, vm_generator_of(generator_value), value, how, &result, &suspended);

	/* An async generator's step settles the request it serves, then goes on with the ones waiting. */
	if ((vm_generator_of(generator_value)->function->code->flags & VM_CODE_GENERATOR) != 0U) {
		status = async_generator_settle(realm, vm_generator_of(generator_value), status, result, suspended);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		status = async_generator_drain(realm, vm_generator_of(generator_value));
		return vm_pin_return(realm->heap, mark, status);
	}

	/* What it came to: another await, the end, or an exception. */
	status = generator_settle(realm, vm_generator_of(generator_value), status, result, suspended);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the function waits again, or its promise is settled. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Reports the function a generator object (or an async generator's) was
 * made by; NULL for any other object.
 */
struct vm_function *
vm_generator_function(
	const struct vm_object *object)
{
	const struct vm_generator *generator;
	const struct vm_cell *run;
	int is_cell;

	/* The object in use: the caller may have one that was replaced. */
	object = vm_const_object_now(object);

	/* Only a generator object holds a run. */
	if (object->kind != VM_KIND_GENERATOR && object->kind != VM_KIND_ASYNC_GENERATOR)
		return NULL;
	is_cell = vm_value_is_cell(object->internal);
	if (!is_cell)
		return NULL;
	run = vm_value_as_cell(object->internal);
	if (run->type != &vm_generator_type)
		return NULL;

	/* Succeeded: the function of its run. */
	generator = (const struct vm_generator *)run;
	return generator->function;
}

/*
 * Captures the actual synchronous iterator and its next method for yield*.
 * The private record is managed so a suspended generator owns both edges.
 */
int
vm_delegate_start(
	struct vm_realm *realm,
	vm_value iterable,
	vm_value *result)
{
	struct generator_delegate *created;
	vm_value state;
	struct vm_cell *roots[4];
	vm_value method;
	vm_value made;
	vm_value next;
	vm_value key;
	unsigned index;
	unsigned registered;
	int is_cell;
	int is_object;
	int callable;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &iterable);
	vm_pin_local(realm->heap, &made);
	vm_pin_local(realm->heap, &method);
	vm_pin_local(realm->heap, &next);
	vm_pin_local(realm->heap, &state);

	/* Retain the realm, operand, fetched method and unpublished record across user code. */
	roots[0] = NULL;
	if (realm->managed)
		roots[0] = &realm->cell;
	roots[1] = NULL;
	is_cell = vm_value_is_cell(iterable);
	if (is_cell)
		roots[1] = vm_value_as_cell(iterable);
	roots[2] = NULL;
	roots[3] = NULL;
	registered = 0;
	for (index = 0; index < 4U; index++) {
		status = vm_heap_add_root_fast(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;

		/* Only acquired registrations belong to cleanup. */
		registered++;
	}

	/* Use the well-known symbol directly; the mutable global Symbol binding is irrelevant. */
	key = vm_symbol_key(realm, VM_SYMBOL_ITERATOR);
	status = vm_get(realm, iterable, key, &method);
	if (status != 0)
		goto cleanup;
	callable = vm_value_is_callable(method);
	if (!callable) {
		status = vm_throw_type_error(realm, "yield* operand is not iterable");
		goto cleanup;
	}

	/* A getter may have created the method without storing it anywhere else. */
	roots[2] = vm_value_as_cell(method);
	created = vm_heap_alloc(realm->heap, &generator_delegate_type, sizeof(*created));
	if (created == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Initialize every traced edge before the iterator method can collect. */
	created->iterator = VM_VALUE_UNDEFINED;
	created->next = VM_VALUE_UNDEFINED;
	state = vm_value_cell(created);
	roots[3] = vm_value_as_cell(state);
	status = vm_call(realm, method, iterable, NULL, 0, &made);
	if (status != 0)
		goto cleanup;
	vm_write(realm->heap, generator_delegate_cast(state), &generator_delegate_cast(state)->iterator, made);
	is_object = vm_value_is_object(made);
	if (!is_object) {
		status = vm_throw_type_error(realm, "yield* iterator is not an object");
		goto cleanup;
	}

	/* GetIterator caches next without checking callability until the first step. */
	key = vm_key_from_ascii(realm->heap, "next");
	if (key == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Cache the iterator method before exposing the record to compiled code. */
	status = vm_get(realm, made, key, &next);
	if (status != 0)
		goto cleanup;
	vm_write(realm->heap, generator_delegate_cast(state), &generator_delegate_cast(state)->next, next);

	/* Publish the complete record only after both protocol reads succeeded. */
	*result = state;

cleanup:
	/* Release only registrations acquired before a possible failure. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root_fast(realm->heap, &roots[registered]);
	}

	/* Any failed native operation preserves its original error status. */
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the generator can retain the record in its registers. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Forwards one synchronous yield* resumption and classifies its completion.
 * Outcome -1 exposes the original iterator result; NEXT supplies the
 * expression value, and RETURN carries a return through surrounding finally.
 */
int
vm_delegate_step(
	struct vm_realm *realm,
	vm_value record,
	vm_value sent,
	int how,
	vm_value *result,
	int *outcome)
{
	vm_value state;
	struct vm_cell *roots[5];
	vm_value method;
	vm_value made;
	vm_value key;
	vm_value done_value;
	unsigned index;
	unsigned registered;
	int is_cell;
	int is_object;
	int callable;
	int missing_throw;
	int done;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &done_value);
	vm_pin_local(realm->heap, &made);
	vm_pin_local(realm->heap, &method);
	vm_pin_argument(realm->heap, &sent);
	vm_pin_local(realm->heap, &state);

	/* Retain all native-only values through getters, callbacks and forced collection. */
	state = record;
	if (generator_delegate_cast(state)->cell.type != &generator_delegate_type)
		return vm_pin_return(realm->heap, mark, EINVAL);
	roots[0] = NULL;
	if (realm->managed)
		roots[0] = &realm->cell;
	roots[1] = vm_value_as_cell(state);
	roots[2] = NULL;
	is_cell = vm_value_is_cell(sent);
	if (is_cell)
		roots[2] = vm_value_as_cell(sent);
	roots[3] = NULL;
	roots[4] = NULL;
	registered = 0;
	for (index = 0; index < 5U; index++) {
		status = vm_heap_add_root_fast(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;

		/* Cleanup cannot unregister slots that registration never acquired. */
		registered++;
	}

	/* next is cached, while return and throw are fetched afresh on each abrupt resumption. */
	missing_throw = 0;
	method = generator_delegate_cast(state)->next;
	if (how != VM_RESUME_NEXT) {
		if (how == VM_RESUME_THROW) {
			key = vm_key_from_ascii(realm->heap, "throw");
		} else if (how == VM_RESUME_RETURN) {
			key = vm_key_from_ascii(realm->heap, "return");
		} else {
			status = EINVAL;
			goto cleanup;
		}

		/* A missing property key is allocation failure, not an absent protocol method. */
		if (key == VM_VALUE_EMPTY) {
			status = ENOMEM;
			goto cleanup;
		}

		/* Observe the current abrupt-completion method rather than a cached property. */
		status = vm_get(realm, generator_delegate_cast(state)->iterator, key, &method);
		if (status != 0)
			goto cleanup;

		/* A missing return preserves the caller's return value without running following statements. */
		if (method == VM_VALUE_UNDEFINED || method == VM_VALUE_NULL) {
			if (how == VM_RESUME_RETURN) {
				*result = sent;
				*outcome = VM_RESUME_RETURN;
				status = 0;
				goto cleanup;
			}

			/* Missing throw first closes normally, so a failing close supersedes the protocol TypeError. */
			missing_throw = 1;
			key = vm_key_from_ascii(realm->heap, "return");
			if (key == VM_VALUE_EMPTY) {
				status = ENOMEM;
				goto cleanup;
			}

			/* Closing uses the iterator's current return method and preserves its failure. */
			status = vm_get(realm, generator_delegate_cast(state)->iterator, key, &method);
			if (status != 0)
				goto cleanup;
			if (method == VM_VALUE_UNDEFINED || method == VM_VALUE_NULL) {
				status = vm_throw_type_error(realm, "yield* iterator has no throw method");
				goto cleanup;
			}
		}
	}

	/* A fetched method may exist only in this frame while its call runs. */
	is_cell = vm_value_is_cell(method);
	if (is_cell)
		roots[3] = vm_value_as_cell(method);
	callable = vm_value_is_callable(method);
	if (!callable) {
		status = vm_throw_type_error(realm, "yield* iterator method is not callable");
		goto cleanup;
	}

	/* The initial next receives one undefined argument; closing after missing throw receives none. */
	if (missing_throw) {
		status = vm_call(realm, method, generator_delegate_cast(state)->iterator, NULL, 0, &made);
	} else {
		status = vm_call(realm, method, generator_delegate_cast(state)->iterator, &sent, 1, &made);
	}

	/* Any failed native operation preserves its original error status. */
	if (status != 0)
		goto cleanup;
	is_object = vm_value_is_object(made);
	if (!is_object) {
		status = vm_throw_type_error(realm, "yield* iterator result is not an object");
		goto cleanup;
	}

	/* IteratorClose checks the object alone; done and value are intentionally not observed. */
	if (missing_throw) {
		status = vm_throw_type_error(realm, "yield* iterator has no throw method");
		goto cleanup;
	}

	/* IteratorComplete may run a getter; the original result must remain alive. */
	roots[4] = vm_value_as_cell(made);
	key = vm_key_from_ascii(realm->heap, "done");
	if (key == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}

	/* The result object remains rooted while a done getter executes. */
	status = vm_get(realm, made, key, &done_value);
	if (status != 0)
		goto cleanup;
	done = vm_to_boolean(done_value);
	if (!done) {
		*result = made;
		*outcome = -1;
		status = 0;
		goto cleanup;
	}

	/* A completed result alone reads value; throw-method completion becomes a normal expression value. */
	key = vm_key_from_ascii(realm->heap, "value");
	if (key == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Transfer the completed value only after its getter succeeds. */
	status = vm_get(realm, made, key, result);
	if (status != 0)
		goto cleanup;
	*outcome = VM_RESUME_NEXT;
	if (how == VM_RESUME_RETURN)
		*outcome = VM_RESUME_RETURN;

cleanup:
	/* No native-only roots outlive their stack slots. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root_fast(realm->heap, &roots[registered]);
	}

	/* Any failed native operation preserves its original error status. */
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the compiler can suspend or propagate the classified completion. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Marks what a generator's run refers to: its function, its frame's values, its saved registers and its promise. */
static void
generator_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct vm_generator *generator;

	/* The function, the header's values, the promise and the saved register array cell. */
	generator = (struct vm_generator *)cell;
	if (generator->function != NULL)
		VM_HEAP_VISIT_FIELD(visitor->heap, generator->function);
	vm_visit_value(visitor, &generator->this_value);
	vm_visit_value(visitor, &generator->new_target);
	vm_visit_value(visitor, &generator->promise);
	vm_visit_value(visitor, &generator->registers);

	/* An async generator's waiting requests (each marks the next), and the last. */
	if (generator->queue_first != NULL)
		VM_HEAP_VISIT_FIELD(visitor->heap, generator->queue_first);
	if (generator->queue_last != NULL)
		VM_HEAP_VISIT_FIELD(visitor->heap, generator->queue_last);
}

/* Marks the saved register slots of a suspended generator. */
static void
generator_registers_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct vm_generator_registers *regs;
	vm_value *values;
	uint32_t index;

	/* Raw-word frames pin words pointing into cells; ordinary frames visit tagged values. */
	regs = (struct vm_generator_registers *)cell;
	values = vm_generator_registers_values(regs);
	if (regs->raw != 0U) {
		/* Marks each raw register word that points into a cell. */
		for (index = 0; index < regs->count; index++)
			vm_heap_mark_word(visitor->heap, (uintptr_t)values[index]);
	} else {
		vm_visit_values(visitor, values, regs->count);
	}
}

/* Makes the cell of a run of a function, running; NULL when out of memory. */
static struct vm_generator *
generator_create(
	struct vm_realm *realm,
	struct vm_function *function)
{
	struct vm_generator *generator;
	vm_value function_value;
	size_t mark;

	/* The cell (zeroed: no registers yet), which a collection may come before. */
	mark = vm_pin_enter(realm->heap);
	function_value = vm_value_cell(function);
	vm_pin_argument(realm->heap, &function_value);
	generator = vm_heap_alloc(realm->heap, &vm_generator_type, sizeof(*generator));
	vm_pin_leave(realm->heap, mark);
	if (generator == NULL)
		return NULL;

	/* Its function; nothing else is known before the run first suspends. */
	generator->function = vm_function_of(function_value);
	generator->this_value = VM_VALUE_UNDEFINED;
	generator->new_target = VM_VALUE_UNDEFINED;
	generator->argument_count = 0;
	generator->promise = VM_VALUE_UNDEFINED;
	generator->registers = VM_VALUE_EMPTY;
	generator->register_count = 0;
	generator->state = VM_GENERATOR_RUNNING;
	generator->direct_result = 0;
	generator->suspend_kind = VM_SUSPEND_YIELD;
	generator->queue_first = NULL;
	generator->queue_last = NULL;

	/* Succeeded: the cell. */
	return generator;
}

/*
 * Makes a generator object for a run: its prototype is the function's
 * prototype property when that is an object, %GeneratorPrototype%
 * otherwise.
 */
static int
generator_object(
	struct vm_realm *realm,
	struct vm_function *function,
	struct vm_generator *generator,
	vm_value *result)
{
	struct vm_object *prototype;
	struct vm_object *object;
	vm_value key;
	vm_value value;
	int is_object;
	vm_value generator_value;
	vm_value function_value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	function_value = vm_value_cell(function);
	vm_pin_argument(realm->heap, &function_value);
	generator_value = vm_value_cell(generator);
	vm_pin_argument(realm->heap, &generator_value);
	vm_pin_local(realm->heap, &value);

	/* The function's prototype property. */
	key = vm_key_from_ascii(realm->heap, "prototype");
	if (key == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	status = vm_get(realm, function_value, key, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* An object is the prototype; anything else gives the realm's (Object.prototype before the built-ins). */
	is_object = vm_value_is_object(value);
	if (is_object) {
		prototype = vm_object_of(value);
	} else if ((vm_function_of(function_value)->code->flags & VM_CODE_ASYNC) != 0U && realm->intrinsics[VM_INTRINSIC_ASYNC_GENERATOR_PROTOTYPE] != NULL) {
		prototype = realm->intrinsics[VM_INTRINSIC_ASYNC_GENERATOR_PROTOTYPE];
	} else if ((vm_function_of(function_value)->code->flags & VM_CODE_ASYNC) == 0U && realm->intrinsics[VM_INTRINSIC_GENERATOR_PROTOTYPE] != NULL) {
		prototype = realm->intrinsics[VM_INTRINSIC_GENERATOR_PROTOTYPE];
	} else {
		prototype = realm->object_prototype;
	}

	/* The object, holding the run. */
	object = vm_object_create(realm->heap, prototype);
	if (object == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	object->kind = VM_KIND_GENERATOR;
	if ((vm_function_of(function_value)->code->flags & VM_CODE_ASYNC) != 0U)
		object->kind = VM_KIND_ASYNC_GENERATOR;
	object->internal = generator_value;

	/* Succeeded: the generator object. */
	*result = vm_value_cell(object);
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Takes an async function's run where a step of it left it: an await
 * waits on its promise, the end resolves the function's promise, an
 * exception rejects it.  An await whose value cannot become a promise
 * (reading its constructor threw) throws into the function at once.
 * Returns 0 or an errno value.
 */
static int
generator_settle(
	struct vm_realm *realm,
	struct vm_generator *generator,
	int status,
	vm_value value,
	int suspended)
{
	vm_value generator_value;
	size_t mark;
	vm_value reason;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	generator_value = vm_value_cell(generator);
	vm_pin_argument(realm->heap, &generator_value);
	vm_pin_argument(realm->heap, &value);

	/* Each step, until the function waits or ends. */
	for (;;) {
		/* An exception out of the function rejects its promise. */
		if (status == VM_THROWN) {
			reason = realm->exception;
			realm->exception = VM_VALUE_UNDEFINED;
			generator_end(vm_generator_of(generator_value));
			status = vm_promise_reject(realm, vm_generator_of(generator_value)->promise, reason);
			if (status != 0)
				return vm_pin_return(realm->heap, mark, status);
			return vm_pin_return(realm->heap, mark, 0);
		}

		/* Any other failure ends everything. */
		if (status != 0) {
			generator_end(vm_generator_of(generator_value));
			return vm_pin_return(realm->heap, mark, status);
		}

		/* The end resolves the promise with the value returned. */
		if (!suspended) {
			generator_end(vm_generator_of(generator_value));
			status = vm_promise_resolve(realm, vm_generator_of(generator_value)->promise, value);
			if (status != 0)
				return vm_pin_return(realm->heap, mark, status);
			return vm_pin_return(realm->heap, mark, 0);
		}

		/* An await: the function waits for the value's promise. */
		vm_generator_of(generator_value)->state = VM_GENERATOR_SUSPENDED;
		status = vm_promise_await(realm, value, vm_generator_of(generator_value), VM_JOB_AWAIT);
		if (status != VM_THROWN)
			break;

		/* The value's promise could not be had: the exception goes into the function at the await. */
		reason = realm->exception;
		realm->exception = VM_VALUE_UNDEFINED;
		vm_generator_of(generator_value)->state = VM_GENERATOR_RUNNING;
		status = generator_run(realm, vm_generator_of(generator_value), reason, VM_RESUME_THROW, &value, &suspended);
	}

	/* An await that could not be set up. */
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the function waits for its promise. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Resumes a suspended run in the realm of its function, whichever realm's
 * next, throw, return or microtask resumes it: its global names, literals
 * and errors are its own realm's.  What it throws is moved to realm, as a
 * call into a foreign function moves it.  Stores the value returned,
 * yielded or awaited; returns 0, VM_THROWN or an errno value.
 */
static int
generator_run(
	struct vm_realm *realm,
	struct vm_generator *generator,
	vm_value value,
	int how,
	vm_value *result,
	int *suspended)
{
	struct vm_realm *owner;
	int status;

	/* The realm the generator's function was made in (the caller's when it has none). */
	owner = generator->function->realm;
	if (owner == NULL)
		owner = realm;

	/* The run, on the stack of that realm. */
	status = vm_interpret_resume(owner, generator, value, how, result, suspended);
	if (status != 0) {
		vm_transfer_exception(realm, owner, status);
		return status;
	}

	/* Succeeded: the value it returned or suspended with. */
	return 0;
}

/* Ends a run for good: it is done and its registers are let go. */
static void
generator_end(
	struct vm_generator *generator)
{
	/* Done, which no resumption changes. */
	generator->state = VM_GENERATOR_DONE;

	/* Drops the register cell reference so the collector can reclaim it. */
	generator->registers = VM_VALUE_EMPTY;
	generator->register_count = 0;
}

/* Marks both protocol edges while a delegating generator is suspended or executing native protocol work. */
static void
generator_delegate_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct generator_delegate *state;

	/* The actual iterator and the cached next method can be independently collectible. */
	state = (struct generator_delegate *)cell;
	vm_visit_value(visitor, &state->iterator);
	vm_visit_value(visitor, &state->next);
}

/* Marks what a request waiting at an async generator refers to. */
static void
async_request_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct vm_async_request *request;

	/* The next request, the value it brings and the promise of its result. */
	request = (struct vm_async_request *)cell;
	if (request->next != NULL)
		VM_HEAP_VISIT_FIELD(visitor->heap, request->next);
	vm_visit_value(visitor, &request->value);
	vm_visit_value(visitor, &request->promise);
}

/*
 * Queues a resumption of an async generator (next, return or throw, by
 * how) and gives the promise of its iterator result.  A receiver that is
 * no async generator gives a promise rejected with a TypeError, and does
 * not throw.  The generator's body may run at once; what the C code that asks
 * holds is not known here, so that counts as a call without a cover (vm/gc.h).
 * Returns 0 or an errno value.
 */
int
vm_async_generator_enqueue(
	struct vm_realm *realm,
	vm_value generator_value,
	int how,
	vm_value value,
	vm_value *promise)
{
	struct vm_segment_call call;
	struct vm_async_request *request;
	vm_value generator;
	struct vm_object *object;
	struct vm_agent *agent;
	struct vm_cell *root;
	vm_value reason;
	vm_value made;
	int is_object;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &generator);
	vm_pin_argument(realm->heap, &generator_value);
	vm_pin_local(realm->heap, &made);
	vm_pin_argument(realm->heap, &value);

	/* The promise the caller gets, kept alive while the request is made. */
	*promise = VM_VALUE_UNDEFINED;
	status = vm_promise_create(realm, NULL, &made);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	root = vm_value_as_cell(made);
	status = vm_heap_add_root_fast(realm->heap, &root);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Only an async generator object can be resumed; anything else rejects the promise. */
	generator = VM_VALUE_EMPTY;
	is_object = vm_value_is_object(generator_value);
	if (is_object) {
		object = vm_object_of(generator_value);
		if (object->kind == VM_KIND_ASYNC_GENERATOR)
			generator = object->internal;
	}
	if (generator == VM_VALUE_EMPTY) {
		status = vm_throw_type_error(realm, "next method called on incompatible receiver");
		if (status != VM_THROWN)
			goto cleanup;
		reason = realm->exception;
		realm->exception = VM_VALUE_UNDEFINED;
		status = vm_promise_reject(realm, made, reason);
		goto done;
	}

	/* The request, at the end of the queue. */
	request = vm_heap_alloc(realm->heap, &async_request_type, sizeof(*request));
	if (request == NULL) {
		status = ENOMEM;
		goto cleanup;
	}
	request->how = how;
	request->value = value;
	request->promise = made;
	if (vm_generator_of(generator)->queue_last != NULL) {
		vm_generator_of(generator)->queue_last->next = request;
		vm_heap_barrier(realm->heap, &vm_generator_of(generator)->queue_last->cell, request);
	} else {
		vm_generator_of(generator)->queue_first = request;
	}
	vm_generator_of(generator)->queue_last = request;
	vm_heap_barrier(realm->heap, vm_value_as_cell(generator), request);

	/* A generator that is not running goes on with the queue now, and the C code that asked waits meanwhile. */
	if (vm_generator_of(generator)->state != VM_GENERATOR_RUNNING && vm_generator_of(generator)->state != VM_GENERATOR_AWAITING_RETURN) {
		agent = realm->heap->agent;
		vm_segment_enter(agent, VM_COVER_NONE, __func__, &call);
		status = async_generator_drain(realm, vm_generator_of(generator));
		vm_segment_leave(agent, &call);
		if (status != 0)
			goto cleanup;
	}

done:
	/* The promise is handed over once nothing failed. */
	if (status == 0)
		*promise = made;

cleanup:
	/* The promise is no longer held by this frame alone. */
	vm_heap_remove_root_fast(realm->heap, &root);

	/* Any failed native operation preserves its original error status. */
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the promise of the result. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Goes on with the requests waiting at an async generator for as long as
 * it can: each is served from the state it finds (done: next ends, throw
 * rejects, return awaits its value; otherwise the run is resumed).  It
 * stops when the queue is empty or the run waits for a promise.
 */
static int
async_generator_drain(
	struct vm_realm *realm,
	struct vm_generator *generator)
{
	struct vm_async_request *request;
	vm_value result;
	int suspended;
	vm_value generator_value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	generator_value = vm_value_cell(generator);
	vm_pin_argument(realm->heap, &generator_value);
	vm_pin_local(realm->heap, &result);

	/* Each request, from the first. */
	for (;;) {
		request = vm_generator_of(generator_value)->queue_first;
		if (request == NULL)
			return vm_pin_return(realm->heap, mark, 0);

		/* A run in progress (awaiting a promise or a return value) settles its request itself. */
		if (vm_generator_of(generator_value)->state == VM_GENERATOR_RUNNING || vm_generator_of(generator_value)->state == VM_GENERATOR_AWAITING_RETURN)
			return vm_pin_return(realm->heap, mark, 0);

		/* A generator not started that is told to throw or return is done without running. */
		if (vm_generator_of(generator_value)->state == VM_GENERATOR_START && request->how != VM_RESUME_NEXT)
			generator_end(vm_generator_of(generator_value));

		/* A generator done: next ends, throw rejects, and return waits for its value to settle. */
		if (vm_generator_of(generator_value)->state == VM_GENERATOR_DONE) {
			if (request->how == VM_RESUME_RETURN) {
				vm_generator_of(generator_value)->state = VM_GENERATOR_AWAITING_RETURN;
				status = async_generator_await_return(realm, vm_generator_of(generator_value));
				return vm_pin_return(realm->heap, mark, status);
			}
			if (request->how == VM_RESUME_THROW) {
				status = async_generator_complete(realm, vm_generator_of(generator_value), 1, request->value, 1);
			} else {
				status = async_generator_complete(realm, vm_generator_of(generator_value), 0, VM_VALUE_UNDEFINED, 1);
			}
			if (status != 0)
				return vm_pin_return(realm->heap, mark, status);
			continue;
		}

		/* Otherwise the run goes on from where it suspended. */
		vm_generator_of(generator_value)->state = VM_GENERATOR_RUNNING;
		status = generator_run(realm, vm_generator_of(generator_value), request->value, request->how, &result, &suspended);
		status = async_generator_settle(realm, vm_generator_of(generator_value), status, result, suspended);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}
}

/*
 * Takes an async generator's run where a step of it left it: an await
 * waits on its promise (the run stays running), a yield completes the first
 * request, the end completes it as done, an exception rejects it.  An
 * await whose value cannot become a promise throws into the run at once.
 */
static int
async_generator_settle(
	struct vm_realm *realm,
	struct vm_generator *generator,
	int status,
	vm_value value,
	int suspended)
{
	vm_value generator_value;
	size_t mark;
	vm_value reason;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	generator_value = vm_value_cell(generator);
	vm_pin_argument(realm->heap, &generator_value);
	vm_pin_argument(realm->heap, &value);

	/* Each step, until the run waits, yields or ends. */
	for (;;) {
		/* An exception out of the body rejects the request, and the generator is done. */
		if (status == VM_THROWN) {
			reason = realm->exception;
			realm->exception = VM_VALUE_UNDEFINED;
			generator_end(vm_generator_of(generator_value));
			status = async_generator_complete(realm, vm_generator_of(generator_value), 1, reason, 1);
			return vm_pin_return(realm->heap, mark, status);
		}

		/* Any other failure ends everything. */
		if (status != 0) {
			generator_end(vm_generator_of(generator_value));
			return vm_pin_return(realm->heap, mark, status);
		}

		/* The end resolves the request with the value returned. */
		if (!suspended) {
			generator_end(vm_generator_of(generator_value));
			status = async_generator_complete(realm, vm_generator_of(generator_value), 0, value, 1);
			return vm_pin_return(realm->heap, mark, status);
		}

		/* A yield: the request is answered, and the generator waits for the next one. */
		if (vm_generator_of(generator_value)->suspend_kind != VM_SUSPEND_AWAIT) {
			vm_generator_of(generator_value)->state = VM_GENERATOR_SUSPENDED;
			status = async_generator_complete(realm, vm_generator_of(generator_value), 0, value, 0);
			return vm_pin_return(realm->heap, mark, status);
		}

		/* An await: the run waits for the value's promise. */
		status = vm_promise_await(realm, value, vm_generator_of(generator_value), VM_JOB_AWAIT);
		if (status != VM_THROWN)
			return vm_pin_return(realm->heap, mark, status);

		/* The value's promise could not be had: the exception goes into the run at the await. */
		reason = realm->exception;
		realm->exception = VM_VALUE_UNDEFINED;
		status = generator_run(realm, vm_generator_of(generator_value), reason, VM_RESUME_THROW, &value, &suspended);
	}
}

/*
 * Answers the first request of an async generator with { value, done } (or
 * rejects its promise).  The request leaves the queue first: settling its
 * promise can run script that queues another.
 */
static int
async_generator_complete(
	struct vm_realm *realm,
	struct vm_generator *generator,
	int reject,
	vm_value value,
	int done)
{
	struct vm_async_request *request;
	vm_value object;
	struct vm_cell *roots[3];
	vm_value promise;
	vm_value key;
	unsigned registered;
	unsigned index;
	int is_cell;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &object);
	vm_pin_local(realm->heap, &promise);
	vm_pin_argument(realm->heap, &value);

	/* The request off the queue. */
	request = generator->queue_first;
	if (request == NULL)
		return vm_pin_return(realm->heap, mark, 0);
	generator->queue_first = request->next;
	vm_heap_barrier(realm->heap, &generator->cell, request->next);
	if (generator->queue_first == NULL)
		generator->queue_last = NULL;
	request->next = NULL;
	promise = request->promise;

	/* The promise, the value and the result object stay alive until the promise is settled. */
	roots[0] = vm_value_as_cell(promise);
	roots[1] = NULL;
	is_cell = vm_value_is_cell(value);
	if (is_cell)
		roots[1] = vm_value_as_cell(value);
	roots[2] = NULL;
	registered = 0;
	for (index = 0; index < 3U; index++) {
		status = vm_heap_add_root_fast(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;

		/* Cleanup owns this slot only after the heap registry has acquired it. */
		registered++;
	}

	/* A rejection settles the promise with the reason. */
	if (reject) {
		status = vm_promise_reject(realm, promise, value);
		goto cleanup;
	}

	/* The iterator result object. */
	object = vm_value_cell(vm_object_create(realm->heap, realm->object_prototype));
	if (object == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}
	roots[2] = vm_value_as_cell(object);
	key = vm_key_from_ascii(realm->heap, "value");
	if (key == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}
	status = vm_object_define(realm->heap, vm_object_of(object), key, value, VM_PROPERTY_DEFAULT);
	if (status != 0)
		goto cleanup;
	key = vm_key_from_ascii(realm->heap, "done");
	if (key == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}
	status = vm_object_define(realm->heap, vm_object_of(object), key, vm_value_boolean(done), VM_PROPERTY_DEFAULT);
	if (status != 0)
		goto cleanup;

	/* The promise resolved with it. */
	status = vm_promise_resolve(realm, promise, object);

cleanup:
	/* The registrations go in the reverse order. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root_fast(realm->heap, &roots[registered]);
	}

	/* Any failed native operation preserves its original error status. */
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the request is answered. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * A return waiting at a generator that is done (state awaiting return):
 * its value is made a promise (PromiseResolve) and awaited, and the
 * request is answered when that settles.  A value that cannot become a
 * promise rejects the request at once.
 */
static int
async_generator_await_return(
	struct vm_realm *realm,
	struct vm_generator *generator)
{
	vm_value reason;
	vm_value generator_value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	generator_value = vm_value_cell(generator);
	vm_pin_argument(realm->heap, &generator_value);

	/* The first request's value, awaited as a job that answers the request. */
	status = vm_promise_await(realm, vm_generator_of(generator_value)->queue_first->value, vm_generator_of(generator_value), VM_JOB_ASYNC_GEN_RETURN);
	if (status != VM_THROWN)
		return vm_pin_return(realm->heap, mark, status);

	/* Reading the promise's constructor threw: the request is rejected with it, and the queue goes on. */
	reason = realm->exception;
	realm->exception = VM_VALUE_UNDEFINED;
	vm_generator_of(generator_value)->state = VM_GENERATOR_DONE;
	status = async_generator_complete(realm, vm_generator_of(generator_value), 1, reason, 1);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = async_generator_drain(realm, vm_generator_of(generator_value));
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * Answers the request of a return after its value settled (fulfilled, or
 * rejected when rejected is set), and goes on with the queue.
 */
int
vm_async_generator_return(
	struct vm_realm *realm,
	struct vm_generator *generator,
	vm_value value,
	int rejected)
{
	vm_value generator_value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	generator_value = vm_value_cell(generator);
	vm_pin_argument(realm->heap, &generator_value);

	/* The generator is done again. */
	vm_generator_of(generator_value)->state = VM_GENERATOR_DONE;
	status = async_generator_complete(realm, vm_generator_of(generator_value), rejected, value, 1);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The requests that waited behind it. */
	status = async_generator_drain(realm, vm_generator_of(generator_value));
	return vm_pin_return(realm->heap, mark, status);
}
