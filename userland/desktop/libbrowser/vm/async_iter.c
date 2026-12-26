/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Asynchronous iteration under yield*: the iterator record an
 * async generator's yield* keeps, the steps that forward each resumption to
 * it, and %AsyncFromSyncIteratorPrototype%, the wrapper that lets a
 * synchronous iterator stand in for an asynchronous one.
 *
 * A wrapper's next, return and throw call the synchronous iterator's
 * method, read done and value of what it gave, and make a promise for the
 * value; a continuation job (VM_JOB_ITER_UNWRAP) turns that promise's
 * settlement into the wrapper's own iterator result, or rejects it (after
 * closing the synchronous iterator when the value was a rejection).
 */

#include "vm/bytecode.h"
#include "vm/internal.h"

#include <errno.h>
#include <string.h>

/* The most native-only values one step keeps alive. */
#define ASYNC_ROOTS_MAX	6U

/* The slots of one step: the realm, then whatever the step is working with. */
struct async_roots {
	struct vm_cell *slots[ASYNC_ROOTS_MAX];
	unsigned registered;
};

/*
 * An iterator and its next method: what a yield* in an async generator
 * keeps for the whole delegation, and what an async-from-sync iterator
 * object keeps of its synchronous iterator.
 */
struct async_record {
	struct vm_cell cell;
	vm_value iterator;
	vm_value next;
};

/* Reads a value as the async_record it is, until the next call that may collect. */
static __inline struct async_record *
async_record_cast(
	vm_value value)
{
	/* The caller knows the kind; the address is not kept. */
	return (struct async_record *)(void *)vm_value_as_cell(value);
}

static void async_record_trace(struct vm_visitor *visitor, struct vm_cell *cell);

/* The cell type of the record. */
static const struct vm_cell_type async_record_type = {
	"async iterator record", async_record_trace, NULL, 0
};

/* Marks both protocol edges of a record. */
static void
async_record_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct async_record *record;

	/* The iterator and its next method. */
	record = (struct async_record *)cell;
	vm_visit_value(visitor, &record->iterator);
	vm_visit_value(visitor, &record->next);
}

/* Registers the slots of a step (all empty, the first the realm's cell); an errno value when one cannot be. */
static int
async_roots_open(
	struct vm_realm *realm,
	struct async_roots *roots)
{
	unsigned index;
	int status;

	/* Empty slots first, so a collection in between sees nothing stale. */
	for (index = 0; index < ASYNC_ROOTS_MAX; index++)
		roots->slots[index] = NULL;
	if (realm->managed)
		roots->slots[0] = &realm->cell;
	roots->registered = 0;
	for (index = 0; index < ASYNC_ROOTS_MAX; index++) {
		status = vm_heap_add_root_fast(realm->heap, &roots->slots[index]);
		if (status != 0)
			return status;

		/* Close owns this slot only after the heap registry has acquired it. */
		roots->registered++;
	}

	/* Succeeded: every slot is registered. */
	return 0;
}

/* Releases the slots in the reverse order of their registration. */
static void
async_roots_close(
	struct vm_realm *realm,
	struct async_roots *roots)
{
	/* Only the acquired registrations. */
	while (roots->registered != 0U) {
		roots->registered--;
		vm_heap_remove_root_fast(realm->heap, &roots->slots[roots->registered]);
	}
}

/* Keeps a value alive in a slot (a value that is no cell leaves it empty). */
static void
async_root_set(
	struct async_roots *roots,
	unsigned index,
	vm_value value)
{
	int is_cell;

	/* Only a cell needs keeping. */
	roots->slots[index] = NULL;
	is_cell = vm_value_is_cell(value);
	if (is_cell)
		roots->slots[index] = vm_value_as_cell(value);
}

/* Makes the iterator result { value, done }. */
static int
async_make_result(
	struct vm_realm *realm,
	vm_value value,
	int done,
	vm_value *result)
{
	vm_value object;
	struct async_roots roots;
	vm_value key;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &object);
	vm_pin_argument(realm->heap, &value);

	/* The value stays alive while the object is made. */
	*result = VM_VALUE_UNDEFINED;
	status = async_roots_open(realm, &roots);
	if (status != 0)
		goto cleanup;
	async_root_set(&roots, 1, value);
	object = vm_value_cell(vm_object_create(realm->heap, realm->object_prototype));
	if (object == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}
	roots.slots[2] = vm_value_as_cell(object);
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
	*result = object;

cleanup:
	/* The slots are let go. */
	async_roots_close(realm, &roots);

	/* Any failed native operation preserves its original error status. */
	if (status != 0) {
		vm_pin_leave(realm->heap, mark);
		return status;
	}

	/* Succeeded: the iterator result. */
	vm_pin_leave(realm->heap, mark);
	return 0;
}

/*
 * Settles a promise with an exception that a step threw: VM_THROWN takes
 * the realm's exception as the reason and rejects the promise, and any
 * other status is returned as it is.
 */
static int
async_reject_thrown(
	struct vm_realm *realm,
	vm_value promise,
	int status)
{
	vm_value reason;

	/* Only a thrown exception becomes a rejection. */
	if (status != VM_THROWN)
		return status;
	reason = realm->exception;
	realm->exception = VM_VALUE_UNDEFINED;
	status = vm_promise_reject(realm, promise, reason);
	return status;
}

/* Rejects a promise with a new TypeError. */
static int
async_reject_type_error(
	struct vm_realm *realm,
	vm_value promise,
	const char *message)
{
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &promise);

	/* The error the engine throws, taken as the reason. */
	status = vm_throw_type_error(realm, message);
	status = async_reject_thrown(realm, promise, status);

	/* Gives the slots back. */
	vm_pin_leave(realm->heap, mark);

	return status;
}

/*
 * Calls an iterator's return method for its side effect when an exception
 * is leaving anyway (IteratorClose with a throw completion): nothing it
 * does or throws matters, and it is not looked for twice.
 */
static int
async_close_quiet(
	struct vm_realm *realm,
	vm_value iterator)
{
	vm_value method;
	vm_value ignored;
	vm_value key;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &ignored);
	vm_pin_argument(realm->heap, &iterator);
	vm_pin_local(realm->heap, &method);

	/* The return method, and its call when there is one. */
	key = vm_key_from_ascii(realm->heap, "return");
	if (key == VM_VALUE_EMPTY) {
		vm_pin_leave(realm->heap, mark);
		return ENOMEM;
	}
	status = vm_get_method(realm, iterator, key, &method);
	if (status == 0 && method != VM_VALUE_UNDEFINED)
		status = vm_call(realm, method, iterator, NULL, 0, &ignored);

	/* What it threw is dropped. */
	if (status == VM_THROWN) {
		realm->exception = VM_VALUE_UNDEFINED;
		vm_pin_leave(realm->heap, mark);
		return 0;
	}
	vm_pin_leave(realm->heap, mark);
	return status;
}

/*
 * Starts the delegation of a yield* in an async generator (GetIterator
 * with the async kind): the operand's Symbol.asyncIterator method, or else
 * its Symbol.iterator method whose iterator is wrapped as an
 * async-from-sync iterator.  The result is a record of the iterator and
 * its cached next method.
 */
int
vm_async_delegate_start(
	struct vm_realm *realm,
	vm_value iterable,
	vm_value *result)
{
	struct async_record *record;
	struct vm_object *wrapper;
	struct async_roots roots;
	vm_value method;
	vm_value made;
	vm_value next;
	vm_value key;
	int is_object;
	int sync;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &iterable);
	vm_pin_local(realm->heap, &made);
	vm_pin_local(realm->heap, &method);
	vm_pin_local(realm->heap, &next);

	/* The operand, the method and the unpublished record stay alive across user code. */
	*result = VM_VALUE_UNDEFINED;
	status = async_roots_open(realm, &roots);
	if (status != 0)
		goto cleanup;
	async_root_set(&roots, 1, iterable);

	/* The asynchronous method, else the synchronous one (undefined and null have neither). */
	sync = 0;
	method = VM_VALUE_UNDEFINED;
	if (iterable != VM_VALUE_UNDEFINED && iterable != VM_VALUE_NULL) {
		status = vm_get_method(realm, iterable, vm_symbol_key(realm, VM_SYMBOL_ASYNC_ITERATOR), &method);
		if (status != 0)
			goto cleanup;
		if (method == VM_VALUE_UNDEFINED) {
			status = vm_get_method(realm, iterable, vm_symbol_key(realm, VM_SYMBOL_ITERATOR), &method);
			if (status != 0)
				goto cleanup;
			sync = 1;
		}
	}
	if (method == VM_VALUE_UNDEFINED) {
		status = vm_throw_type_error(realm, "yield* operand is not async iterable");
		goto cleanup;
	}
	async_root_set(&roots, 2, method);

	/* The record, with every traced edge set before user code can run. */
	record = vm_heap_alloc(realm->heap, &async_record_type, sizeof(*record));
	if (record == NULL) {
		status = ENOMEM;
		goto cleanup;
	}
	roots.slots[3] = &record->cell;
	record->iterator = VM_VALUE_UNDEFINED;
	record->next = VM_VALUE_UNDEFINED;

	/* The iterator, which must be an object, and its next method. */
	status = vm_call(realm, method, iterable, NULL, 0, &made);
	if (status != 0)
		goto cleanup;
	is_object = vm_value_is_object(made);
	if (!is_object) {
		status = vm_throw_type_error(realm, "yield* iterator is not an object");
		goto cleanup;
	}
	record->iterator = made;
	vm_heap_barrier_value(realm->heap, &record->cell, made);
	key = vm_key_from_ascii(realm->heap, "next");
	if (key == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}
	status = vm_get(realm, made, key, &next);
	if (status != 0)
		goto cleanup;
	record->next = next;
	vm_heap_barrier_value(realm->heap, &record->cell, next);

	/* A synchronous iterator is wrapped, and the wrapper's own next is what the delegation calls. */
	if (sync) {
		status = vm_async_from_sync_create(realm, made, next, &made);
		if (status != 0)
			goto cleanup;
		record->iterator = made;
		vm_heap_barrier_value(realm->heap, &record->cell, made);
		wrapper = (struct vm_object *)vm_value_as_cell(made);
		roots.slots[4] = &wrapper->cell;
		status = vm_get(realm, made, key, &next);
		if (status != 0)
			goto cleanup;
		record->next = next;
		vm_heap_barrier_value(realm->heap, &record->cell, next);
	}

	/* Publish the complete record only after both protocol reads succeeded. */
	*result = vm_value_cell(record);

cleanup:
	/* The slots are let go. */
	async_roots_close(realm, &roots);

	/* Any failed native operation preserves its original error status. */
	if (status != 0) {
		vm_pin_leave(realm->heap, mark);
		return status;
	}

	/* Succeeded: the generator can keep the record in its registers. */
	vm_pin_leave(realm->heap, mark);
	return 0;
}

/*
 * Forwards one resumption of a yield* in an async generator to its
 * iterator and gives what the call returned (not yet awaited).  Outcome 0
 * is the result of the call; 1 is the result of closing an iterator that
 * has no throw method (the caller awaits it, checks it and throws a
 * TypeError); 2 says there is no return method and the result is the value
 * the generator was returned with.
 */
int
vm_async_delegate_call(
	struct vm_realm *realm,
	vm_value record_value,
	vm_value sent,
	int how,
	vm_value *result,
	int *outcome)
{
	vm_value record;
	struct async_roots roots;
	vm_value method;
	vm_value key;
	int callable;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &method);
	vm_pin_local(realm->heap, &record);
	vm_pin_argument(realm->heap, &sent);

	/* The record, the sent value and the method stay alive through the call. */
	record = record_value;
	if (async_record_cast(record)->cell.type != &async_record_type) {
		vm_pin_leave(realm->heap, mark);
		return EINVAL;
	}
	*result = VM_VALUE_UNDEFINED;
	*outcome = 0;
	status = async_roots_open(realm, &roots);
	if (status != 0)
		goto cleanup;
	roots.slots[1] = vm_value_as_cell(record);
	async_root_set(&roots, 2, sent);

	/* A next is cached, while throw and return are looked for on each abrupt resumption. */
	method = async_record_cast(record)->next;
	if (how != VM_RESUME_NEXT) {
		if (how == VM_RESUME_THROW) {
			key = vm_key_from_ascii(realm->heap, "throw");
		} else if (how == VM_RESUME_RETURN) {
			key = vm_key_from_ascii(realm->heap, "return");
		} else {
			status = EINVAL;
			goto cleanup;
		}
		if (key == VM_VALUE_EMPTY) {
			status = ENOMEM;
			goto cleanup;
		}
		status = vm_get_method(realm, async_record_cast(record)->iterator, key, &method);
		if (status != 0)
			goto cleanup;

		/* A return without a return method returns the value it was given. */
		if (method == VM_VALUE_UNDEFINED && how == VM_RESUME_RETURN) {
			*result = sent;
			*outcome = 2;
			goto cleanup;
		}

		/* A throw without a throw method closes the iterator and fails: the close is the caller's to finish. */
		if (method == VM_VALUE_UNDEFINED) {
			key = vm_key_from_ascii(realm->heap, "return");
			if (key == VM_VALUE_EMPTY) {
				status = ENOMEM;
				goto cleanup;
			}
			status = vm_get_method(realm, async_record_cast(record)->iterator, key, &method);
			if (status != 0)
				goto cleanup;
			if (method == VM_VALUE_UNDEFINED) {
				status = vm_throw_type_error(realm, "yield* iterator has no throw method");
				goto cleanup;
			}
			async_root_set(&roots, 3, method);
			status = vm_call(realm, method, async_record_cast(record)->iterator, NULL, 0, result);
			*outcome = 1;
			goto cleanup;
		}
	}

	/* The call, with the value it was resumed with. */
	async_root_set(&roots, 3, method);
	callable = vm_value_is_callable(method);
	if (!callable) {
		status = vm_throw_type_error(realm, "yield* iterator method is not callable");
		goto cleanup;
	}
	status = vm_call(realm, method, async_record_cast(record)->iterator, &sent, 1, result);

cleanup:
	/* The slots are let go. */
	async_roots_close(realm, &roots);

	/* Any failed native operation preserves its original error status. */
	if (status != 0) {
		vm_pin_leave(realm->heap, mark);
		return status;
	}

	/* Succeeded: the result and how to go on. */
	vm_pin_leave(realm->heap, mark);
	return 0;
}

/* Reads the done and value of an iterator result, in that order (done first, the value always). */
int
vm_iter_result(
	struct vm_realm *realm,
	vm_value result,
	vm_value *value,
	int *done)
{
	struct async_roots roots;
	vm_value flag;
	vm_value key;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &flag);
	vm_pin_argument(realm->heap, &result);

	/* The result stays alive through its getters. */
	*value = VM_VALUE_UNDEFINED;
	*done = 0;
	status = async_roots_open(realm, &roots);
	if (status != 0)
		goto cleanup;
	async_root_set(&roots, 1, result);
	key = vm_key_from_ascii(realm->heap, "done");
	if (key == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}
	status = vm_get(realm, result, key, &flag);
	if (status != 0)
		goto cleanup;
	*done = vm_to_boolean(flag);
	key = vm_key_from_ascii(realm->heap, "value");
	if (key == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}
	status = vm_get(realm, result, key, value);

cleanup:
	/* The slots are let go. */
	async_roots_close(realm, &roots);

	/* Any failed native operation preserves its original error status. */
	if (status != 0) {
		vm_pin_leave(realm->heap, mark);
		return status;
	}

	/* Succeeded: both are read. */
	vm_pin_leave(realm->heap, mark);
	return 0;
}

/*
 * Makes an async-from-sync iterator object (CreateAsyncFromSyncIterator)
 * over a synchronous iterator and its next method.
 */
int
vm_async_from_sync_create(
	struct vm_realm *realm,
	vm_value iterator,
	vm_value next,
	vm_value *result)
{
	struct async_record *record;
	struct vm_object *object;
	struct async_roots roots;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &iterator);
	vm_pin_argument(realm->heap, &next);

	/* The iterator and next stay alive while the record and the object are made. */
	*result = VM_VALUE_UNDEFINED;
	status = async_roots_open(realm, &roots);
	if (status != 0)
		goto cleanup;
	async_root_set(&roots, 1, iterator);
	async_root_set(&roots, 2, next);
	record = vm_heap_alloc(realm->heap, &async_record_type, sizeof(*record));
	if (record == NULL) {
		status = ENOMEM;
		goto cleanup;
	}
	roots.slots[3] = &record->cell;
	record->iterator = iterator;
	record->next = next;

	/* The object, whose internal slot holds the record. */
	object = vm_object_create(realm->heap, realm->intrinsics[VM_INTRINSIC_ASYNC_FROM_SYNC_ITERATOR_PROTOTYPE]);
	if (object == NULL) {
		status = ENOMEM;
		goto cleanup;
	}
	object->internal = vm_value_cell(record);
	*result = vm_value_cell(object);

cleanup:
	/* The slots are let go. */
	async_roots_close(realm, &roots);

	/* Any failed native operation preserves its original error status. */
	if (status != 0) {
		vm_pin_leave(realm->heap, mark);
		return status;
	}

	/* Succeeded: the wrapper. */
	vm_pin_leave(realm->heap, mark);
	return 0;
}

/* Finds the record of an async-from-sync iterator object; NULL for anything else. */
static struct async_record *
async_record_of(
	vm_value value)
{
	struct vm_object *object;
	struct vm_cell *cell;
	int is_object;
	int is_cell;

	/* Only an object made by vm_async_from_sync_create has one. */
	is_object = vm_value_is_object(value);
	if (!is_object)
		return NULL;
	object = (struct vm_object *)vm_value_as_cell(value);
	is_cell = vm_value_is_cell(object->internal);
	if (!is_cell)
		return NULL;
	cell = vm_value_as_cell(object->internal);
	if (cell->type != &async_record_type)
		return NULL;
	return (struct async_record *)cell;
}

/*
 * AsyncFromSyncIteratorContinuation: reads done and value of what the
 * synchronous iterator gave, makes a promise of the value, and chains the
 * wrapper's promise to it.  An iterator that is still going is closed when
 * the value's promise comes out rejected (close_on_rejection), or when
 * making the promise throws.  The roots are the caller's (slots 3 to 5 are
 * used here).
 */
static int
async_continue(
	struct vm_realm *realm,
	struct async_roots *roots,
	struct async_record *record,
	vm_value promise,
	vm_value result,
	int close_on_rejection)
{
	vm_value value;
	vm_value wrapper;
	vm_value reason;
	int done;
	vm_value record_value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &promise);
	vm_pin_local(realm->heap, &reason);
	record_value = vm_value_cell(record);
	vm_pin_argument(realm->heap, &record_value);
	vm_pin_local(realm->heap, &value);
	vm_pin_local(realm->heap, &wrapper);

	/* done, then value; a throw rejects the promise. */
	status = vm_iter_result(realm, result, &value, &done);
	if (status != 0) {
		status = async_reject_thrown(realm, promise, status);
		vm_pin_leave(realm->heap, mark);
		return status;
	}
	async_root_set(roots, 3, value);

	/* The value as a promise of the realm's Promise (PromiseResolve). */
	status = vm_promise_coerce(realm, value, &wrapper);
	if (status == VM_THROWN) {
		/* An iterator still going is closed first, and the promise is rejected with the error that came. */
		reason = realm->exception;
		realm->exception = VM_VALUE_UNDEFINED;
		async_root_set(roots, 4, reason);
		if (!done && close_on_rejection) {
			status = async_close_quiet(realm, async_record_cast(record_value)->iterator);
			if (status != 0) {
				vm_pin_leave(realm->heap, mark);
				return status;
			}
		}
		status = vm_promise_reject(realm, promise, reason);
		vm_pin_leave(realm->heap, mark);
		return status;
	}
	if (status != 0) {
		vm_pin_leave(realm->heap, mark);
		return status;
	}
	async_root_set(roots, 4, wrapper);

	/* The wrapper's promise follows it: done states how the result is made, and the close applies to a rejection while going. */
	status = vm_promise_unwrap_then(realm, wrapper, promise, async_record_cast(record_value)->iterator, done, close_on_rejection && !done);
	if (status != 0) {
		vm_pin_leave(realm->heap, mark);
		return status;
	}

	/* Succeeded: the promise waits for the value. */
	vm_pin_leave(realm->heap, mark);
	return 0;
}

/* The common start of the three methods: the receiver's record and a new promise, both kept alive. */
static int
async_method_begin(
	struct vm_realm *realm,
	struct async_roots *roots,
	vm_value this_value,
	struct async_record **record,
	vm_value *promise)
{
	int status;

	/* The receiver must be an async-from-sync iterator. */
	status = async_roots_open(realm, roots);
	if (status != 0)
		return status;
	*record = async_record_of(this_value);
	if (*record == NULL) {
		status = vm_throw_type_error(realm, "method called on incompatible receiver");
		return status;
	}
	async_root_set(roots, 1, this_value);

	/* The promise the method gives. */
	status = vm_promise_create(realm, NULL, promise);
	if (status != 0)
		return status;
	async_root_set(roots, 2, *promise);

	/* Succeeded: ready. */
	return 0;
}

/*
 * %AsyncFromSyncIteratorPrototype%.next(value): next of the synchronous
 * iterator, its result continued as a promise.
 */
int
vm_async_from_sync_next(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value record;
	struct async_roots roots;
	vm_value promise;
	vm_value made;
	int is_object;
	struct async_record *made_nc_record;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &made);
	vm_pin_local(realm->heap, &promise);
	vm_pin_local(realm->heap, &record);

	/* The record and the promise. */
	*result = VM_VALUE_UNDEFINED;
	status = async_method_begin(realm, &roots, this_value, &made_nc_record, &promise);
	if (status != 0)
		goto cleanup;
	record = vm_value_cell(made_nc_record);

	/* The synchronous iterator's next, with the value when one was given. */
	if (count > 0U) {
		status = vm_call(realm, async_record_cast(record)->next, async_record_cast(record)->iterator, args, 1, &made);
	} else {
		status = vm_call(realm, async_record_cast(record)->next, async_record_cast(record)->iterator, NULL, 0, &made);
	}
	if (status != 0) {
		status = async_reject_thrown(realm, promise, status);
		goto finish;
	}
	is_object = vm_value_is_object(made);
	if (!is_object) {
		status = async_reject_type_error(realm, promise, "Iterator result is not an object");
		goto finish;
	}
	async_root_set(&roots, 5, made);

	/* The result continues as a promise of its value. */
	status = async_continue(realm, &roots, async_record_cast(record), promise, made, 1);

finish:
	/* The promise is the result when nothing failed outright. */
	if (status == 0)
		*result = promise;

cleanup:
	/* The slots are let go. */
	async_roots_close(realm, &roots);

	/* Any failed native operation preserves its original error status. */
	if (status != 0) {
		vm_pin_leave(realm->heap, mark);
		return status;
	}

	/* Succeeded: the promise. */
	vm_pin_leave(realm->heap, mark);
	return 0;
}

/*
 * %AsyncFromSyncIteratorPrototype%.return(value): return of the
 * synchronous iterator (a result done at once without one).
 */
int
vm_async_from_sync_return(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value record;
	struct async_roots roots;
	vm_value promise;
	vm_value method;
	vm_value made;
	vm_value key;
	int is_object;
	struct async_record *made_nc_record;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &made);
	vm_pin_local(realm->heap, &method);
	vm_pin_local(realm->heap, &promise);
	vm_pin_local(realm->heap, &record);

	/* The record and the promise. */
	*result = VM_VALUE_UNDEFINED;
	status = async_method_begin(realm, &roots, this_value, &made_nc_record, &promise);
	if (status != 0)
		goto cleanup;
	record = vm_value_cell(made_nc_record);

	/* The synchronous iterator's return method. */
	key = vm_key_from_ascii(realm->heap, "return");
	if (key == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}
	status = vm_get_method(realm, async_record_cast(record)->iterator, key, &method);
	if (status != 0) {
		status = async_reject_thrown(realm, promise, status);
		goto finish;
	}
	async_root_set(&roots, 3, method);

	/* Without one, the result is the value with done set. */
	if (method == VM_VALUE_UNDEFINED) {
		made = VM_VALUE_UNDEFINED;
		if (count > 0U)
			made = args[0];
		status = async_make_result(realm, made, 1, &made);
		if (status != 0)
			goto cleanup;
		status = vm_promise_resolve(realm, promise, made);
		goto finish;
	}

	/* Its call, with the value when one was given. */
	if (count > 0U) {
		status = vm_call(realm, method, async_record_cast(record)->iterator, args, 1, &made);
	} else {
		status = vm_call(realm, method, async_record_cast(record)->iterator, NULL, 0, &made);
	}
	if (status != 0) {
		status = async_reject_thrown(realm, promise, status);
		goto finish;
	}
	is_object = vm_value_is_object(made);
	if (!is_object) {
		status = async_reject_type_error(realm, promise, "Iterator result is not an object");
		goto finish;
	}
	async_root_set(&roots, 5, made);

	/* The result continues as a promise of its value. */
	status = async_continue(realm, &roots, async_record_cast(record), promise, made, 0);

finish:
	/* The promise is the result when nothing failed outright. */
	if (status == 0)
		*result = promise;

cleanup:
	/* The slots are let go. */
	async_roots_close(realm, &roots);

	/* Any failed native operation preserves its original error status. */
	if (status != 0) {
		vm_pin_leave(realm->heap, mark);
		return status;
	}

	/* Succeeded: the promise. */
	vm_pin_leave(realm->heap, mark);
	return 0;
}

/*
 * %AsyncFromSyncIteratorPrototype%.throw(exception): throw of the
 * synchronous iterator; without one the iterator is closed and the promise
 * is rejected with a TypeError.
 */
int
vm_async_from_sync_throw(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value record;
	struct async_roots roots;
	vm_value promise;
	vm_value method;
	vm_value made;
	vm_value key;
	int is_object;
	struct async_record *made_nc_record;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &made);
	vm_pin_local(realm->heap, &method);
	vm_pin_local(realm->heap, &promise);
	vm_pin_local(realm->heap, &record);

	/* The record and the promise. */
	*result = VM_VALUE_UNDEFINED;
	status = async_method_begin(realm, &roots, this_value, &made_nc_record, &promise);
	if (status != 0)
		goto cleanup;
	record = vm_value_cell(made_nc_record);

	/* The synchronous iterator's throw method. */
	key = vm_key_from_ascii(realm->heap, "throw");
	if (key == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}
	status = vm_get_method(realm, async_record_cast(record)->iterator, key, &method);
	if (status != 0) {
		status = async_reject_thrown(realm, promise, status);
		goto finish;
	}
	async_root_set(&roots, 3, method);

	/* Without one, the iterator is closed (a failure of that wins) and the promise is rejected. */
	if (method == VM_VALUE_UNDEFINED) {
		key = vm_key_from_ascii(realm->heap, "return");
		if (key == VM_VALUE_EMPTY) {
			status = ENOMEM;
			goto cleanup;
		}
		status = vm_get_method(realm, async_record_cast(record)->iterator, key, &method);
		if (status == 0 && method != VM_VALUE_UNDEFINED) {
			async_root_set(&roots, 3, method);
			status = vm_call(realm, method, async_record_cast(record)->iterator, NULL, 0, &made);
			if (status == 0) {
				is_object = vm_value_is_object(made);
				if (!is_object)
					status = vm_throw_type_error(realm, "Iterator result is not an object");
			}
		}
		if (status != 0) {
			status = async_reject_thrown(realm, promise, status);
			goto finish;
		}
		status = async_reject_type_error(realm, promise, "The iterator has no throw method to hand the error to");
		goto finish;
	}

	/* Its call, with the exception when one was given. */
	if (count > 0U) {
		status = vm_call(realm, method, async_record_cast(record)->iterator, args, 1, &made);
	} else {
		status = vm_call(realm, method, async_record_cast(record)->iterator, NULL, 0, &made);
	}
	if (status != 0) {
		status = async_reject_thrown(realm, promise, status);
		goto finish;
	}
	is_object = vm_value_is_object(made);
	if (!is_object) {
		status = async_reject_type_error(realm, promise, "Iterator result is not an object");
		goto finish;
	}
	async_root_set(&roots, 5, made);

	/* The result continues as a promise of its value; a rejection closes the iterator. */
	status = async_continue(realm, &roots, async_record_cast(record), promise, made, 1);

finish:
	/* The promise is the result when nothing failed outright. */
	if (status == 0)
		*result = promise;

cleanup:
	/* The slots are let go. */
	async_roots_close(realm, &roots);

	/* Any failed native operation preserves its original error status. */
	if (status != 0) {
		vm_pin_leave(realm->heap, mark);
		return status;
	}

	/* Succeeded: the promise. */
	vm_pin_leave(realm->heap, mark);
	return 0;
}

/*
 * Runs the continuation job of an async-from-sync iterator once the value's
 * promise has settled: a fulfilment resolves the wrapper's promise with the
 * iterator result { value, done }; a rejection rejects it, closing the
 * synchronous iterator first when the job says so.
 */
int
vm_async_unwrap_run(
	struct vm_realm *realm,
	struct vm_promise_job *job,
	vm_value argument)
{
	struct async_roots roots;
	vm_value made;
	vm_value job_value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &argument);
	job_value = vm_value_cell(job);
	vm_pin_argument(realm->heap, &job_value);
	vm_pin_local(realm->heap, &made);

	/* The job, the promise it settles and the argument stay alive. */
	status = async_roots_open(realm, &roots);
	if (status != 0)
		goto cleanup;
	roots.slots[1] = vm_value_as_cell(job_value);
	async_root_set(&roots, 2, argument);
	async_root_set(&roots, 3, vm_promise_job_of(job_value)->derived);

	/* A rejection passes on, after the close when there is one. */
	if (vm_promise_job_of(job_value)->rejected) {
		if (vm_promise_job_of(job_value)->closes) {
			status = async_close_quiet(realm, vm_promise_job_of(job_value)->on_fulfilled);
			if (status != 0)
				goto cleanup;
		}
		status = vm_promise_reject(realm, vm_promise_job_of(job_value)->derived, argument);
		goto cleanup;
	}

	/* A fulfilment becomes the iterator result. */
	status = async_make_result(realm, argument, (int)vm_promise_job_of(job_value)->done, &made);
	if (status != 0)
		goto cleanup;
	status = vm_promise_resolve(realm, vm_promise_job_of(job_value)->derived, made);

cleanup:
	/* The slots are let go. */
	async_roots_close(realm, &roots);

	/* Any failed native operation preserves its original error status. */
	if (status != 0) {
		vm_pin_leave(realm->heap, mark);
		return status;
	}

	/* Succeeded: the wrapper's promise follows the value. */
	vm_pin_leave(realm->heap, mark);
	return 0;
}
