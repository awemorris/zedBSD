/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Spreading and destructuring: iterating a value for an
 * array pattern or a spread, copying an object's own enumerable properties
 * for an object spread and an object pattern's rest, and calling with the
 * elements of an array as the arguments.
 *
 * Iteration follows the iterator protocol: the value's
 * Symbol.iterator method makes an iterator whose next is called for each
 * value, and a loop left early calls its return.  An array, an arguments
 * object and a string whose Symbol.iterator is still the built-in one are
 * iterated directly instead (their elements by index, the length read at
 * each step; a string by code point), which is what the built-in iterator
 * would do, while that iterator's next is still the built-in one and
 * nothing it inherits has a return.  So is a typed array whose
 * Symbol.iterator is still %TypedArray%.prototype.values, under the same
 * condition on the array iterators: its own length read at each step, out
 * of bounds or detached a TypeError as the built-in iterator's.  An object
 * of the browser's (a NodeList, an HTMLCollection) goes the arguments
 * object's way: its length and members are read as properties at each step.
 */

#include "vm/internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The most arguments a call with a spread passes. */
#define SPREAD_ARGUMENTS_MAX	65535U

/*
 * The state of one iteration of a value: the value, the next index (an
 * element's, or a string's code unit), and whether it has ended.  An
 * iteration by the protocol (protocol set) keeps the iterator and its next
 * method instead.  It is a cell so that a register can hold it while the
 * code between steps runs.
 */
struct spread_iterator {
	struct vm_cell cell;
	vm_value source;
	vm_value iterator;
	vm_value next;
	uint32_t index;
	int done;
	int protocol;
	int reserved;
};

/* Reads a value as the spread_iterator it is, until the next call that may collect. */
static __inline struct spread_iterator *
spread_iterator_cast(
	vm_value value)
{
	/* The caller knows the kind; the address is not kept. */
	return (struct spread_iterator *)(void *)vm_value_as_cell(value);
}

static void spread_iterator_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static int spread_call(const struct vm_cover *cover, const char *name, struct vm_realm *realm, vm_value function, vm_value this_value, vm_value array, int construct, vm_value *result);
static int spread_length(struct vm_realm *realm, vm_value source, uint32_t *length);
static int spread_iterable(vm_value value);
static int spread_is_builtin(struct vm_realm *realm, vm_value value, vm_value method);
static int spread_iterators_intact(struct vm_realm *realm, unsigned prototype_index, unsigned next_index);
static int spread_typed_is_builtin(struct vm_realm *realm, vm_value method);
static int spread_protocol_next(struct vm_realm *realm, struct spread_iterator *state, vm_value *value, int *done);
static int spread_is_excluded(struct vm_realm *realm, vm_value excluded, vm_value key, int *found);

/* The cell type of an iteration's state: it keeps the value it iterates. */
static const struct vm_cell_type spread_iterator_type = {
	"iterator", spread_iterator_trace, NULL, 0
};

static int spread_copy(struct vm_realm *realm, struct vm_object *target, vm_value source, vm_value excluded);

/*
 * Gets the iterator of a for await loop (GetIterator with the async kind):
 * the value's Symbol.asyncIterator method's iterator, or else its
 * Symbol.iterator method's one with *sync set (the loop then awaits each
 * value itself, as CreateAsyncFromSyncIterator would).  A TypeError for a
 * value with neither method, or a method that makes no object.
 */
int
vm_async_iter_start(
	struct vm_realm *realm,
	vm_value value,
	vm_value *iterator,
	int *sync)
{
	struct vm_cell *roots[3];
	vm_value method;
	vm_value made;
	unsigned index;
	unsigned registered;
	int is_cell;
	int is_object;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &made);
	vm_pin_local(realm->heap, &method);
	vm_pin_argument(realm->heap, &value);

	/* Retain the collectible realm, the value and the method while the methods run. */
	*iterator = VM_VALUE_UNDEFINED;
	*sync = 0;
	roots[0] = NULL;
	if (realm->managed)
		roots[0] = &realm->cell;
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

		/* Cleanup owns this slot only after registration succeeds. */
		registered++;
	}

	/* The asynchronous method, else the synchronous one (undefined and null have neither). */
	method = VM_VALUE_UNDEFINED;
	if (value != VM_VALUE_UNDEFINED && value != VM_VALUE_NULL) {
		status = vm_get_method(realm, value, vm_symbol_key(realm, VM_SYMBOL_ASYNC_ITERATOR), &method);
		if (status != 0)
			goto cleanup;
		if (method == VM_VALUE_UNDEFINED) {
			status = vm_get_method(realm, value, vm_symbol_key(realm, VM_SYMBOL_ITERATOR), &method);
			if (status != 0)
				goto cleanup;
			*sync = 1;
		}
	}
	if (method == VM_VALUE_UNDEFINED) {
		status = vm_throw_type_error(realm, "value is not async iterable");
		goto cleanup;
	}
	is_cell = vm_value_is_cell(method);
	if (is_cell)
		roots[2] = vm_value_as_cell(method);

	/* The iterator, which must be an object. */
	status = vm_call(realm, method, value, NULL, 0, &made);
	if (status != 0)
		goto cleanup;
	is_object = vm_value_is_object(made);
	if (!is_object) {
		status = vm_throw_type_error(realm, "The value is not async iterable: its Symbol.asyncIterator method returned no object");
		goto cleanup;
	}
	*iterator = made;

cleanup:
	/* Remove only acquired registrations before local slots expire. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root_fast(realm->heap, &roots[registered]);
	}

	/* Gives the slots back. */
	vm_pin_leave(realm->heap, mark);

	return status;
}

/*
 * Starts iterating a value (an array pattern's or a spread's): the state
 * in a new cell, or a TypeError for a value that cannot be iterated.
 */
int
vm_iter_start(
	struct vm_realm *realm,
	vm_value value,
	vm_value *iterator)
{
	struct vm_cell *value_root;
	vm_value method;
	int is_cell;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &method);
	vm_pin_argument(realm->heap, &value);

	/* The value's Symbol.iterator method (undefined and null have none), read with the value held. */
	method = VM_VALUE_UNDEFINED;
	if (value == VM_VALUE_UNDEFINED || value == VM_VALUE_NULL) {
		status = vm_iter_start_method(realm, value, method, iterator);
		return vm_pin_return(realm->heap, mark, status);
	}
	value_root = NULL;
	is_cell = vm_value_is_cell(value);
	if (is_cell)
		value_root = vm_value_as_cell(value);
	status = vm_heap_add_root_fast(realm->heap, &value_root);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = vm_get(realm, value, vm_symbol_key(realm, VM_SYMBOL_ITERATOR), &method);
	vm_heap_remove_root_fast(realm->heap, &value_root);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the iteration with that method. */
	status = vm_iter_start_method(realm, value, method, iterator);

	/* Gives the answer back. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * Starts iterating a value with its Symbol.iterator method already read
 * (GetIteratorFromMethod), as vm_iter_start does.
 */
int
vm_iter_start_method(
	struct vm_realm *realm,
	vm_value value,
	vm_value method,
	vm_value *iterator)
{
	struct spread_iterator *created;
	vm_value state;
	struct vm_cell *roots[4];
	vm_value made;
	vm_value next;
	vm_value key;
	uint32_t length;
	unsigned index;
	unsigned registered;
	int builtin;
	int callable;
	int is_cell;
	int is_object;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &made);
	vm_pin_argument(realm->heap, &method);
	vm_pin_local(realm->heap, &next);
	vm_pin_local(realm->heap, &state);
	vm_pin_argument(realm->heap, &value);

	/* Retain the collectible realm, direct input, method and unpublished state. */
	roots[0] = NULL;
	if (realm->managed)
		roots[0] = &realm->cell;
	roots[1] = NULL;
	is_cell = vm_value_is_cell(value);
	if (is_cell)
		roots[1] = vm_value_as_cell(value);
	roots[2] = NULL;
	roots[3] = NULL;
	registered = 0;
	for (index = 0; index < 4U; index++) {
		status = vm_heap_add_root_fast(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;

		/* Cleanup owns this slot only after registration succeeds. */
		registered++;
	}

	/* Keep the method alive during state allocation. */
	is_cell = vm_value_is_cell(method);
	if (is_cell)
		roots[2] = vm_value_as_cell(method);

	/* The state, from the first element. */
	created = vm_heap_alloc(realm->heap, &spread_iterator_type, sizeof(*created));
	if (created == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Protect the newborn before any user iterator method can run. */
	created->source = value;
	created->iterator = VM_VALUE_UNDEFINED;
	created->next = VM_VALUE_UNDEFINED;
	created->index = 0;
	created->done = 0;
	created->protocol = 0;
	state = vm_value_cell(created);
	roots[3] = vm_value_as_cell(state);

	/* A value iterated by the built-in iteration needs nothing more (a typed array's values validates it first). */
	builtin = spread_is_builtin(realm, value, method);
	if (builtin) {
		if (vm_value_is_object(value) && (vm_object_of(value))->kind == VM_KIND_TYPED_ARRAY &&
		    !realm->typed_length(value, &length)) {
			status = vm_throw_type_error(realm, "The typed array cannot be iterated, as its ArrayBuffer is detached or has become too small");
			goto cleanup;
		}
		*iterator = state;
		status = 0;
		goto cleanup;
	}

	/* Anything else needs a method to make its iterator. */
	callable = vm_value_is_callable(method);
	if (!callable) {
		status = vm_throw_type_error(realm, "value is not iterable");
		goto cleanup;
	}

	/* The iterator, which must be an object. */
	status = vm_call(realm, method, value, NULL, 0, &made);
	if (status != 0)
		goto cleanup;
	vm_write(realm->heap, spread_iterator_cast(state), &spread_iterator_cast(state)->iterator, made);
	is_object = vm_value_is_object(made);
	if (!is_object) {
		status = vm_throw_type_error(realm, "The value is not iterable: its Symbol.iterator method returned no object");
		goto cleanup;
	}

	/* Its next method, read once. */
	key = vm_key_from_ascii(realm->heap, "next");
	if (key == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}

	/* The state owns the returned iterator before reading its next method. */
	spread_iterator_cast(state)->protocol = 1;
	status = vm_get(realm, made, key, &next);
	if (status != 0)
		goto cleanup;
	vm_write(realm->heap, spread_iterator_cast(state), &spread_iterator_cast(state)->next, next);

	/* Succeeded: the iteration's state. */
	*iterator = state;

cleanup:
	/* Remove only acquired registrations before local slots expire. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root_fast(realm->heap, &roots[registered]);
	}

	/* A failed iterator construction never publishes its private state. */
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the caller owns the complete iterator state. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Moves an iteration one value on without reading the value (an array
 * pattern's hole); an ended one stays ended.  A built-in iteration reads the
 * value all the same, as its next would.
 */
int
vm_iter_skip(
	struct vm_realm *realm,
	vm_value iterator)
{
	vm_value state;
	vm_value value;
	size_t mark;
	int done;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &state);
	vm_pin_local(realm->heap, &value);

	/* An ended iteration stays ended. */
	state = iterator;
	if (spread_iterator_cast(state)->done)
		return vm_pin_return(realm->heap, mark, 0);

	/* By the protocol, only done is read; a built-in iteration takes its value and drops it. */
	if (spread_iterator_cast(state)->protocol) {
		status = spread_protocol_next(realm, spread_iterator_cast(state), NULL, &done);
	} else {
		status = vm_iter_next(realm, state, &value, &done);
	}
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the iteration moved on. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Takes the next value of an iteration; undefined once it has ended (an
 * array pattern's element past the end).  *done says whether it had.
 */
int
vm_iter_next(
	struct vm_realm *realm,
	vm_value iterator,
	vm_value *value,
	int *done)
{
	vm_value state;
	struct vm_cell *roots[2];
	struct vm_string *string;
	uint16_t units[2];
	uint32_t length;
	unsigned index;
	unsigned registered;
	int is_string;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &state);

	/* An ended iteration stays ended. */
	state = iterator;
	*value = VM_VALUE_UNDEFINED;
	*done = 1;
	if (spread_iterator_cast(state)->done)
		return vm_pin_return(realm->heap, mark, 0);

	/* An iteration by the protocol calls the iterator's next. */
	if (spread_iterator_cast(state)->protocol) {
		status = spread_protocol_next(realm, spread_iterator_cast(state), value, done);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* Direct built-in iterators survive length getters and string allocation. */
	roots[0] = NULL;
	if (realm->managed)
		roots[0] = &realm->cell;
	roots[1] = vm_value_as_cell(state);
	registered = 0;
	for (index = 0; index < 2U; index++) {
		status = vm_heap_add_root_fast(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;

		/* Only successfully registered slots are released below. */
		registered++;
	}

	/* A string: the next code point (a surrogate pair together). */
	is_string = vm_value_is_string(spread_iterator_cast(state)->source);
	if (is_string) {
		string = (struct vm_string *)vm_value_as_cell(spread_iterator_cast(state)->source);
		if (spread_iterator_cast(state)->index >= string->length) {
			spread_iterator_cast(state)->done = 1;
			status = 0;
			goto cleanup;
		}

		/* The first unit, and a trailing surrogate that pairs with it. */
		units[0] = vm_string_at(string, spread_iterator_cast(state)->index);
		length = 1;
		if (units[0] >= 0xD800U && units[0] <= 0xDBFFU && spread_iterator_cast(state)->index + 1U < string->length) {
			units[1] = vm_string_at(string, spread_iterator_cast(state)->index + 1U);
			if (units[1] >= 0xDC00U && units[1] <= 0xDFFFU)
				length = 2;
		}

		/* The code point's string. */
		string = vm_string_from_units(realm->heap, units, length);
		if (string == NULL) {
			status = ENOMEM;
			goto cleanup;
		}

		/* Advance past the complete code point after allocation succeeds. */
		spread_iterator_cast(state)->index += length;
		*value = vm_value_cell(string);
		*done = 0;
		status = 0;
		goto cleanup;
	}

	/* An array, an arguments object or an object of the browser's: the element at the index, while it is below the length. */
	status = spread_length(realm, spread_iterator_cast(state)->source, &length);
	if (status != 0)
		goto cleanup;
	if (spread_iterator_cast(state)->index >= length) {
		spread_iterator_cast(state)->done = 1;
		status = 0;
		goto cleanup;
	}

	/* The element at the index. */
	status = vm_get(realm, spread_iterator_cast(state)->source, vm_value_int32((int32_t)spread_iterator_cast(state)->index), value);
	if (status != 0)
		goto cleanup;

	/* Succeeded: the next value. */
	spread_iterator_cast(state)->index++;
	*done = 0;
	status = 0;

cleanup:
	/* Release direct iterator ownership after the last callback or allocation. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root_fast(realm->heap, &roots[registered]);
	}

	/* Report failure only after the root registry is restored. */
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the caller observes a value or an exhausted iterator. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Closes an iteration left before its end (IteratorClose): an iterator of
 * the protocol has its return method called.  quiet is for a loop left by
 * an exception, which keeps its own: whatever return does is ignored.
 * Returns 0, VM_THROWN or an errno value.
 */
int
vm_iter_close(
	struct vm_realm *realm,
	vm_value iterator,
	int quiet)
{
	vm_value state;
	struct vm_cell *roots[2];
	vm_value saved;
	vm_value method;
	vm_value result;
	vm_value key;
	unsigned index;
	unsigned registered;
	int is_object;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &method);
	vm_pin_local(realm->heap, &result);
	vm_pin_local(realm->heap, &saved);
	vm_pin_local(realm->heap, &state);

	/* Retain the direct iterator and collectible realm while return runs. */
	state = iterator;
	roots[0] = NULL;
	if (realm->managed)
		roots[0] = &realm->cell;
	roots[1] = vm_value_as_cell(state);
	registered = 0;
	for (index = 0; index < 2U; index++) {
		status = vm_heap_add_root_fast(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;

		/* Cleanup owns only the acquired registry slot. */
		registered++;
	}

	/* An iteration that ended, or a built-in one, has nothing to close. */
	if (spread_iterator_cast(state)->done || !spread_iterator_cast(state)->protocol) {
		spread_iterator_cast(state)->done = 1;
		status = 0;
		goto cleanup;
	}

	/* Closed from now on, whatever return does. */
	spread_iterator_cast(state)->done = 1;

	/* The iterator's return method, and its call when there is one. */
	saved = realm->exception;
	result = VM_VALUE_UNDEFINED;
	key = vm_key_from_ascii(realm->heap, "return");
	if (key == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Read and invoke the iterator return method with direct ownership held. */
	status = vm_get_method(realm, spread_iterator_cast(state)->iterator, key, &method);
	if (status == 0 && method != VM_VALUE_UNDEFINED)
		status = vm_call(realm, method, spread_iterator_cast(state)->iterator, NULL, 0, &result);

	/* Leaving by an exception: that exception stays, and what return did does not matter. */
	if (quiet && (status == 0 || status == VM_THROWN)) {
		realm->exception = saved;
		status = 0;
		goto cleanup;
	}

	/* A failure of return, or of finding it. */
	if (status != 0)
		goto cleanup;

	/* Without a method there is nothing to check. */
	if (method == VM_VALUE_UNDEFINED)
		goto cleanup;

	/* What return gave must be an object. */
	is_object = vm_value_is_object(result);
	if (!is_object) {
		status = vm_throw_type_error(realm, "Iterator result is not an object");
		goto cleanup;
	}

	/* The return method completed with a valid object. */
	status = 0;

cleanup:
	/* Release the direct iterator after every exit, including a quiet close. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root_fast(realm->heap, &roots[registered]);
	}

	/* The caller observes return's error except when quiet preserves its own. */
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the iterator is closed. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Makes an array of the remaining values in an iteration.
 * The callee retains its unpublished output across native getters and iterator callbacks.
 */
int
vm_iter_rest(
	struct vm_realm *realm,
	vm_value iterator,
	vm_value *array)
{
	vm_value rest;
	struct vm_cell *roots[4];
	vm_value value;
	unsigned index;
	unsigned registered;
	int is_cell;
	int done;
	size_t mark;
	int status;

	/* Retain the collectible realm and direct iterator before the first VM allocation. */
	roots[0] = NULL;
	if (realm->managed)
		roots[0] = &realm->cell;
	roots[1] = NULL;
	is_cell = vm_value_is_cell(iterator);
	if (is_cell)
		roots[1] = vm_value_as_cell(iterator);
	roots[2] = NULL;
	roots[3] = NULL;
	registered = 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &iterator);
	vm_pin_local(realm->heap, &rest);
	vm_pin_local(realm->heap, &value);

	/* Register private publication and element slots before callbacks can invoke collection. */
	for (index = 0; index < 4U; index++) {
		status = vm_heap_add_root_fast(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;

		/* Cleanup owns only slots whose registry allocation actually succeeded. */
		registered++;
	}

	/* Allocate the unpublished result while its caller inputs remain precisely owned. */
	rest = vm_value_cell(vm_array_create(realm->heap, realm->array_prototype));
	if (rest == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}

	/* The callee keeps its complete private array alive until result publication. */
	roots[2] = vm_value_as_cell(rest);

	/* Append each real iterator value after its callback has successfully completed. */
	for (;;) {
		status = vm_iter_next(realm, iterator, &value, &done);
		if (status != 0)
			goto cleanup;

		/* The ordinary iterator's done flag ends this rest construction. */
		if (done)
			break;

		/* A temporary returned cell stays owned while its array property is allocated. */
		roots[3] = NULL;
		is_cell = vm_value_is_cell(value);
		if (is_cell)
			roots[3] = vm_value_as_cell(value);
		status = vm_object_define(realm->heap, vm_object_of(rest), vm_value_int32((int32_t)vm_object_now(vm_object_of(rest))->length), value, VM_PROPERTY_DEFAULT);
		if (status != 0)
			goto cleanup;
	}

	/* Publish only the complete result before releasing callee construction ownership. */
	*array = rest;

cleanup:
	/* Remove only acquired registry pointers before their local slots expire. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root_fast(realm->heap, &roots[registered]);
	}

	/* Propagate a failed iterator step or property publication. */
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the caller receives the complete precisely retained rest array. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Appends every value of an iterable to an array (a spread in an array
 * literal or in a call's arguments).
 */
int
vm_array_spread(
	struct vm_realm *realm,
	vm_value array,
	vm_value value)
{
	vm_value target;
	struct vm_cell *roots[5];
	vm_value iterator;
	vm_value element;
	unsigned index;
	unsigned registered;
	int is_cell;
	int done;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &array);
	vm_pin_local(realm->heap, &element);
	vm_pin_local(realm->heap, &iterator);
	vm_pin_local(realm->heap, &target);

	/* Hold both direct inputs and later iterator/element across user callbacks. */
	roots[0] = NULL;
	if (realm->managed)
		roots[0] = &realm->cell;
	roots[1] = NULL;
	is_cell = vm_value_is_cell(array);
	if (is_cell)
		roots[1] = vm_value_as_cell(array);
	roots[2] = NULL;
	is_cell = vm_value_is_cell(value);
	if (is_cell)
		roots[2] = vm_value_as_cell(value);
	roots[3] = NULL;
	roots[4] = NULL;
	registered = 0;
	for (index = 0; index < 5U; index++) {
		status = vm_heap_add_root_fast(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;

		/* Only successfully inserted slots belong to cleanup. */
		registered++;
	}

	/* The iteration of the value. */
	status = vm_iter_start(realm, value, &iterator);
	if (status != 0)
		goto cleanup;
	roots[3] = vm_value_as_cell(iterator);

	/* Each value at the end of the array. */
	target = vm_value_cell(vm_object_of(array));
	for (;;) {
		status = vm_iter_next(realm, iterator, &element, &done);
		if (status != 0)
			goto cleanup;
		if (done)
			break;
		roots[4] = NULL;
		is_cell = vm_value_is_cell(element);
		if (is_cell)
			roots[4] = vm_value_as_cell(element);
		status = vm_object_define(realm->heap, vm_object_of(target), vm_value_int32((int32_t)vm_object_now(vm_object_of(target))->length), element, VM_PROPERTY_DEFAULT);
		if (status != 0)
			goto cleanup;
	}

	/* The target now owns every copied element. */
	status = 0;

cleanup:
	/* Release precisely the roots acquired by this spread. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root_fast(realm->heap, &roots[registered]);
	}

	/* A failed iterator or property write cannot report complete spread. */
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the values are appended. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Copies the own enumerable properties of a value to an object (an object
 * literal's spread); undefined and null copy nothing.
 */
int
vm_copy_data_properties(
	struct vm_realm *realm,
	vm_value target,
	vm_value source)
{
	int status;

	/* Every property, none excluded. */
	status = spread_copy(realm, vm_object_of(target), source, VM_VALUE_UNDEFINED);
	if (status != 0)
		return status;

	/* Succeeded: the properties are copied. */
	return 0;
}

/*
 * Makes the object of an object pattern's rest: a new object with the own
 * enumerable properties of the source but those whose keys the array
 * excluded lists (the keys the pattern took).
 */
int
vm_object_rest(
	struct vm_realm *realm,
	vm_value source,
	vm_value excluded,
	vm_value *result)
{
	vm_value rest;
	struct vm_cell *roots[4];
	unsigned index;
	unsigned registered;
	int is_cell;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &excluded);
	vm_pin_local(realm->heap, &rest);
	vm_pin_argument(realm->heap, &source);

	/* A direct native caller need not retain the realm or input cells before the first allocation. */
	memset(roots, 0, sizeof(roots));
	if (realm->managed)
		roots[0] = &realm->cell;
	is_cell = vm_value_is_cell(source);
	if (is_cell)
		roots[1] = vm_value_as_cell(source);
	is_cell = vm_value_is_cell(excluded);
	if (is_cell)
		roots[2] = vm_value_as_cell(excluded);
	registered = 0;
	for (index = 0; index < 4U; index++) {
		status = vm_heap_add_root_fast(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;

		/* Cleanup owns this registry slot only after acquisition succeeds. */
		registered++;
	}

	/* The unpublished result acquires its registered slot before any source trap can run. */
	rest = vm_value_cell(vm_object_create(realm->heap, realm->object_prototype));
	if (rest == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Keep the unpublished result alive while exclusions and source accessors run. */
	roots[3] = vm_value_as_cell(rest);

	/* Exclusions and source properties follow the shared CopyDataProperties order. */
	status = spread_copy(realm, vm_object_of(rest), source, excluded);
	if (status != 0)
		goto cleanup;
	*result = rest;

	/* Both partial registration and abrupt source operations retire exactly their acquired roots. */
cleanup:
	while (registered != 0U) {
		registered--;
		vm_heap_remove_root_fast(realm->heap, &roots[registered]);
	}

	/* Preserve abrupt property or root-registration errors after releasing native ownership. */
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the caller owns the completed object rest value. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Calls a function (or, with construct, constructs with it as new.target)
 * with the elements of an array as the arguments: a call with a spread.  The
 * engine's own instructions call it, which hold no cell the collector does
 * not know, so that the call is not counted (vm_function_call_engine).
 */
int
vm_call_array_engine(
	struct vm_realm *realm,
	vm_value function,
	vm_value this_value,
	vm_value array,
	int construct,
	vm_value *result)
{
	int status;

	/* The arguments are pinned here while the call runs. */
	status = spread_call(NULL, NULL, realm, function, this_value, array, construct, result);
	return status;
}

/*
 * Calls a function with the elements of an array as vm_call_array_engine
 * does, for C code with a cover or none (vm/gc.h); name is the function that
 * calls.
 */
int
vm_call_array_from(
	struct vm_cover cover,
	const char *name,
	struct vm_realm *realm,
	vm_value function,
	vm_value this_value,
	vm_value array,
	int construct,
	vm_value *result)
{
	int status;

	/* The call is counted by the cover. */
	status = spread_call(&cover, name, realm, function, this_value, array, construct, result);
	return status;
}

/*
 * Calls a function, or constructs, with the elements of an array: counted by
 * the cover and the name of the function that calls, or not counted when
 * cover is NULL.  A getter of the array's own runs without the cover.
 */
static int
spread_call(
	const struct vm_cover *cover,
	const char *name,
	struct vm_realm *realm,
	vm_value function,
	vm_value this_value,
	vm_value array,
	int construct,
	vm_value *result)
{
	struct vm_object *list;
	struct vm_cell *roots[4];
	struct vm_pin_vector pin;
	vm_value *args;
	vm_value item;
	size_t filled;
	size_t mark;
	uint32_t count;
	uint32_t index;
	unsigned registered;
	int callable;
	int is_cell;
	int status;

	/* A value that is not a function cannot be called. */
	callable = vm_value_is_callable(function);
	if (!callable) {
		status = vm_throw_type_error(realm, "value is not a function");
		return status;
	}

	/* How many arguments; too many is the error a call too deep gives. */
	list = vm_object_of(array);
	count = list->length;
	if (count > SPREAD_ARGUMENTS_MAX) {
		status = vm_throw_stack_overflow(realm);
		return status;
	}

	/* Allocate native argument storage for the fixed-length call. */
	args = calloc((size_t)count + 1U, sizeof(vm_value));
	if (args == NULL)
		return ENOMEM;

	/* Keeps the inputs, the current element and every read argument in slots across getters and the call. */
	filled = 0;
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &array);
	vm_pin_argument(realm->heap, &function);
	vm_pin_local(realm->heap, &item);
	vm_pin_argument(realm->heap, &this_value);
	vm_pin_vector(realm->heap, &pin, &args, &filled);

	/* Retain direct inputs before indexed getters or the call can collect. */
	roots[0] = NULL;
	if (realm->managed)
		roots[0] = &realm->cell;
	roots[1] = NULL;
	is_cell = vm_value_is_cell(function);
	if (is_cell)
		roots[1] = vm_value_as_cell(function);
	roots[2] = NULL;
	is_cell = vm_value_is_cell(this_value);
	if (is_cell)
		roots[2] = vm_value_as_cell(this_value);
	roots[3] = NULL;
	is_cell = vm_value_is_cell(array);
	if (is_cell)
		roots[3] = vm_value_as_cell(array);
	registered = 0;
	for (index = 0; index < 4U; index++) {
		status = vm_heap_add_root_fast(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;

		/* Only acquired root slots can be removed during cleanup. */
		registered++;
	}

	/* Read each argument into a pinned slot, then publish it in the pinned argument buffer. */
	for (index = 0; index < count; index++) {
		status = vm_get(realm, array, vm_value_int32((int32_t)index), &item);
		if (status != 0)
			goto cleanup;
		args[index] = item;
		filled = (size_t)index + 1U;
	}

	/* The call, or the construction, with the function, its receiver and the list itself pinned. */
	if (construct && cover != NULL)
		status = vm_function_construct_from(*cover, name, realm, &function, args, count, &function, result);
	else if (construct)
		status = vm_function_construct_engine(realm, &function, args, count, &function, result);
	else if (cover != NULL)
		status = vm_function_call_from(*cover, name, realm, &function, &this_value, args, count, result);
	else
		status = vm_function_call_engine(realm, &function, &this_value, args, count, result);

	/* Release the direct inputs and every argument on all outcomes. */
cleanup:
	/* Release direct input roots after the last call or getter has returned. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root_fast(realm->heap, &roots[registered]);
	}

	/* Stop pinning the argument buffer before its memory is freed. */
	filled = 0;
	vm_pin_leave(realm->heap, mark);
	free(args);

	/* A getter or invocation error prevents successful publication. */
	if (status != 0)
		return status;

	/* Succeeded: the call's result. */
	return 0;
}

/* Marks the value an iteration's state iterates. */
static void
spread_iterator_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct spread_iterator *state;

	/* The value, and the iterator and its next method. */
	state = (struct spread_iterator *)cell;
	vm_visit_value(visitor, &state->source);
	vm_visit_value(visitor, &state->iterator);
	vm_visit_value(visitor, &state->next);
}

/* Reads the length of an array, a typed array, an arguments object or an object of the browser's. */
static int
spread_length(
	struct vm_realm *realm,
	vm_value source,
	uint32_t *length)
{
	struct vm_object *object;
	vm_value key;
	vm_value value;
	double number;
	size_t mark;
	int status;

	/* An array's length is its own. */
	object = vm_object_of(source);
	if (object->kind == VM_KIND_ARRAY) {
		*length = object->length;
		return 0;
	}

	/* A typed array's is its own too, which an array out of bounds or detached no longer has. */
	if (object->kind == VM_KIND_TYPED_ARRAY) {
		if (!realm->typed_length(source, length))
			return vm_throw_type_error(realm, "The array iterator cannot go on, as the ArrayBuffer under its typed array is detached");
		return 0;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);

	/* An arguments object's is its length property, as that of an object of the browser's. */
	key = vm_key_from_ascii(realm->heap, "length");
	if (key == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	status = vm_get(realm, source, key, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = vm_to_number(realm, value, &number);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* A length that is not a whole number within range is cut to one. */
	*length = 0;
	if (number > 0.0 && number < 4294967295.0)
		*length = (uint32_t)number;

	/* Succeeded: the length. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Tells whether a value may have a built-in iteration: an array, an arguments object, a typed array, a string or an object of the browser's. */
static int
spread_iterable(
	vm_value value)
{
	struct vm_object *object;
	int is_string;
	int is_object;

	/* A string. */
	is_string = vm_value_is_string(value);
	if (is_string)
		return 1;

	/* Only objects are left. */
	is_object = vm_value_is_object(value);
	if (!is_object)
		return 0;

	/* An array, an arguments object or a typed array. */
	object = vm_object_of(value);
	if (object->kind == VM_KIND_ARRAY)
		return 1;
	if (object->kind == VM_KIND_ARGUMENTS)
		return 1;
	if (object->kind == VM_KIND_TYPED_ARRAY)
		return 1;

	/* An object of the browser's (a NodeList, an HTMLCollection and the like), whose length and members are its properties. */
	if (object->kind == VM_KIND_PLATFORM)
		return 1;

	/* Nothing else in this pass. */
	return 0;
}

/*
 * Copies the own enumerable properties of a source to a target, but those
 * whose keys the array excluded lists (undefined for none); undefined and
 * null copy nothing, and a primitive copies its object's.
 */
static int
spread_copy(
	struct vm_realm *realm,
	struct vm_object *target,
	vm_value source,
	vm_value excluded)
{
	struct vm_descriptor descriptor;
	uint32_t attributes;
	vm_value object;
	struct vm_cell *roots[5];
	struct wb_vector keys;
	vm_value key;
	vm_value value;
	size_t index;
	unsigned slot;
	unsigned registered;
	int is_cell;
	int present;
	int found;
	int accepted;
	vm_value target_value;
	size_t mark;
	int status;

	/* Nullish sources have no keys and perform no allocation or target operation. */
	if (source == VM_VALUE_UNDEFINED || source == VM_VALUE_NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &descriptor.value);
	vm_pin_argument(realm->heap, &excluded);
	vm_pin_local(realm->heap, &key);
	vm_pin_local(realm->heap, &object);
	vm_pin_argument(realm->heap, &source);
	target_value = vm_value_cell(target);
	vm_pin_argument(realm->heap, &target_value);
	vm_pin_local(realm->heap, &value);

	/* Empty vector storage and initialized slots make every partial acquisition share one cleanup. */
	wb_vector_init(&keys, sizeof(vm_value));
	vm_pin_wb_vector(realm->heap, &keys);
	memset(roots, 0, sizeof(roots));
	if (realm->managed)
		roots[0] = &realm->cell;
	roots[1] = &vm_object_now(vm_object_of(target_value))->cell;
	is_cell = vm_value_is_cell(source);
	if (is_cell)
		roots[2] = vm_value_as_cell(source);
	is_cell = vm_value_is_cell(excluded);
	if (is_cell)
		roots[3] = vm_value_as_cell(excluded);
	registered = 0;
	for (slot = 0; slot < 5U; slot++) {
		status = vm_heap_add_root_fast(realm->heap, &roots[slot]);
		if (status != 0)
			goto cleanup;

		/* Cleanup owns this registry slot only after acquisition succeeds. */
		registered++;
	}

	/* The source's converted box remains live through native key collection and later getter calls. */
	status = vm_to_object(realm, source, &source);
	if (status != 0)
		goto cleanup;
	object = vm_value_cell(vm_object_of(source));
	roots[2] = vm_value_as_cell(object);

	/* Collect all own property keys into the pinned vector. */
	status = vm_own_property_keys(realm, vm_object_of(object), &keys);
	if (status != 0)
		goto cleanup;

	/* Descriptor and value reads interleave per key; earlier getters may change later enumerability. */
	for (index = 0; index < keys.count; index++) {
		key = *(vm_value *)wb_vector_at(&keys, index);

		/* A rest key already consumed by the pattern causes no descriptor or value read. */
		status = spread_is_excluded(realm, excluded, key, &found);
		if (status != 0)
			goto cleanup;
		if (found)
			continue;

		/* Only an actual enumerable own property contributes a value at this step. */
		status = vm_get_own_attributes(realm, vm_object_of(object), key, &attributes, &present);
		if (status != 0)
			goto cleanup;
		if (!present)
			continue;
		if ((attributes & VM_PROPERTY_ENUMERABLE) == 0U)
			continue;

		/* Retain a fresh getter result independently while target definition can call or collect. */
		status = vm_get(realm, source, key, &value);
		if (status != 0)
			goto cleanup;
		roots[4] = NULL;
		is_cell = vm_value_is_cell(value);
		if (is_cell)
			roots[4] = vm_value_as_cell(value);

		/* CreateDataProperty defines an own default data property without invoking inherited setters. */
		memset(&descriptor, 0, sizeof(descriptor));
		descriptor.has = VM_HAS_VALUE | VM_HAS_WRITABLE | VM_HAS_ENUMERABLE | VM_HAS_CONFIGURABLE;
		descriptor.attributes = VM_PROPERTY_DEFAULT;
		descriptor.value = value;
		status = vm_define_own_property(realm, vm_object_of(target_value), key, &descriptor, &accepted);
		if (status != 0)
			goto cleanup;
		if (!accepted) {
			/* Fresh payload, source and key stay owned through refusal-error allocation. */
			status = vm_throw_type_error(realm, "Cannot create copied data property");
			goto cleanup;
		}
	}

	/* All selected properties were defined without publishing a partial success after an error. */
	status = 0;

	/* Keys and every acquired direct-call root are retired on normal and abrupt paths. */
cleanup:
	wb_vector_release(&keys);
	while (registered != 0U) {
		registered--;
		vm_heap_remove_root_fast(realm->heap, &roots[registered]);
	}

	/* Preserve abrupt property or root-registration errors after releasing native ownership. */
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: each selected own enumerable property has been copied. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Tells whether the array of excluded keys (undefined for none) lists a key. */
static int
spread_is_excluded(
	struct vm_realm *realm,
	vm_value excluded,
	vm_value key,
	int *found)
{
	vm_value list;
	struct vm_cell *listed_root;
	vm_value listed;
	uint32_t index;
	int is_cell;
	size_t mark;
	int status;

	/* Without a list nothing is excluded. */
	*found = 0;
	if (excluded == VM_VALUE_UNDEFINED)
		return 0;

	/* A getter result may exist only in native storage during ToPropertyKey. */
	listed_root = NULL;
	status = vm_heap_add_root_fast(realm->heap, &listed_root);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &excluded);
	vm_pin_argument(realm->heap, &key);
	vm_pin_local(realm->heap, &list);
	vm_pin_local(realm->heap, &listed);

	/* Each listed key, compared as a property key. */
	list = vm_value_cell(vm_object_of(excluded));
	for (index = 0; index < vm_object_of(list)->length; index++) {
		status = vm_get(realm, excluded, vm_value_int32((int32_t)index), &listed);
		if (status != 0)
			goto cleanup;
		listed_root = NULL;
		is_cell = vm_value_is_cell(listed);
		if (is_cell)
			listed_root = vm_value_as_cell(listed);
		status = vm_to_key(realm, listed, &listed);
		if (status != 0)
			goto cleanup;
		if (listed == key) {
			*found = 1;
			break;
		}
	}

	/* The temporary getter result is no longer needed on either path. */
	status = 0;

cleanup:
	vm_heap_remove_root_fast(realm->heap, &listed_root);

	/* A getter or key conversion failure prevents a reliable exclusion answer. */
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: found reports whether the key was listed. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Tells whether a value is iterated by the built-in iteration: an array,
 * an arguments object, an object of the browser's or a string whose
 * Symbol.iterator is still the built-in one, while its iterators are still as built (any of them before
 * the built-ins exist).
 */
static int
spread_is_builtin(
	struct vm_realm *realm,
	vm_value value,
	vm_value method)
{
	struct vm_object *builtin;
	struct vm_object *object;
	vm_value expected;
	int iterable;
	int is_string;

	/* Only the values with a built-in iteration. */
	iterable = spread_iterable(value);
	if (!iterable)
		return 0;

	/* A string: String.prototype's own iterator. */
	is_string = vm_value_is_string(value);
	if (is_string) {
		builtin = realm->intrinsics[VM_INTRINSIC_STRING_ITERATOR];
		if (builtin == NULL)
			return 1;
		expected = vm_value_cell(builtin);
		if (vm_same_object(method, expected))
			return spread_iterators_intact(realm, VM_INTRINSIC_STRING_ITERATOR_PROTOTYPE, VM_INTRINSIC_STRING_ITERATOR_NEXT);
		return 0;
	}

	/* A typed array: %TypedArray%.prototype.values, with the array iterators unchanged. */
	object = vm_object_of(value);
	if (object->kind == VM_KIND_TYPED_ARRAY)
		return spread_typed_is_builtin(realm, method);

	/* An array, an arguments object or an object of the browser's: Array.prototype.values. */
	builtin = realm->intrinsics[VM_INTRINSIC_ARRAY_VALUES];
	if (builtin == NULL)
		return 1;
	expected = vm_value_cell(builtin);
	if (vm_same_object(method, expected))
		return spread_iterators_intact(realm, VM_INTRINSIC_ARRAY_ITERATOR_PROTOTYPE, VM_INTRINSIC_ARRAY_ITERATOR_NEXT);

	/* A user's iterator. */
	return 0;
}

/*
 * Tells whether a family of built-in iterators (the array or the string
 * ones) is still as built: the family prototype's own next is still the
 * built-in data property, and no object of its prototype chain (all
 * ordinary) has a return.  Nothing a script sees is run.
 */
static int
spread_iterators_intact(
	struct vm_realm *realm,
	unsigned prototype_index,
	unsigned next_index)
{
	struct vm_property property;
	struct vm_object *current;
	struct vm_object *prototype;
	vm_value next;
	vm_value object;
	vm_value key;
	size_t mark;
	int found;

	/* The iterators must exist. */
	if (realm->intrinsics[next_index] == NULL || realm->intrinsics[prototype_index] == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	next = vm_value_cell(realm->intrinsics[next_index]);
	vm_pin_argument(realm->heap, &next);
	object = vm_value_cell(realm->intrinsics[prototype_index]);
	vm_pin_argument(realm->heap, &object);

	/* Their own next, still the built-in one. */
	key = vm_key_from_ascii(realm->heap, "next");
	if (key == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, 0);
	found = vm_object_get_own(realm->heap, vm_object_of(object), key, &property);
	if (found <= 0 || (property.attributes & VM_PROPERTY_ACCESSOR) != 0U || !vm_same_object(*property.value, next))
		return vm_pin_return(realm->heap, mark, 0);

	/* No return anywhere they inherit from (a Proxy or a native view would have to be asked). */
	key = vm_key_from_ascii(realm->heap, "return");
	if (key == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, 0);
	while (object != VM_VALUE_EMPTY) {
		current = vm_object_of(object);
		if (current->kind == VM_KIND_PROXY || current->native_operations != NULL)
			return vm_pin_return(realm->heap, mark, 0);
		found = vm_object_get_own(realm->heap, current, key, &property);
		if (found != 0)
			return vm_pin_return(realm->heap, mark, 0);
		prototype = vm_object_prototype(vm_object_of(object));
		if (prototype == NULL) {
			object = VM_VALUE_EMPTY;
		} else {
			object = vm_value_cell(prototype);
		}
	}

	/* Succeeded: the built-in iterators are unchanged. */
	return vm_pin_return(realm->heap, mark, 1);
}

/*
 * Tells whether a typed array whose Symbol.iterator method is this one is
 * iterated by the built-in iteration: the method is
 * %TypedArray%.prototype.values and the array iterators are unchanged.
 */
static int
spread_typed_is_builtin(
	struct vm_realm *realm,
	vm_value method)
{
	struct vm_object *values;

	/* The typed array built-ins must exist. */
	values = realm->intrinsics[VM_INTRINSIC_TYPED_ARRAY_VALUES];
	if (values == NULL || realm->typed_length == NULL)
		return 0;
	if (!vm_same_object(method, vm_value_cell(values)))
		return 0;

	/* The built-in iteration does what the protocol would. */
	return spread_iterators_intact(realm, VM_INTRINSIC_ARRAY_ITERATOR_PROTOTYPE, VM_INTRINSIC_ARRAY_ITERATOR_NEXT);
}

/*
 * Takes the next value of an iteration by the protocol: the iterator's
 * next called, its result's done and value read.  Whatever throws ends the
 * iteration (a loop does not close an iterator whose next failed).  With no
 * value to report (value NULL: the value is skipped), it is not read.
 */
static int
spread_protocol_next(
	struct vm_realm *realm,
	struct spread_iterator *state,
	vm_value *value,
	int *done)
{
	struct vm_cell *roots[3];
	vm_value result;
	vm_value flag;
	vm_value key;
	unsigned index;
	unsigned registered;
	int is_object;
	vm_value state_value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &flag);
	vm_pin_local(realm->heap, &result);
	state_value = vm_value_cell(state);
	vm_pin_argument(realm->heap, &state_value);

	/* Retain the callable state, its realm and the next result across getters. */
	roots[0] = NULL;
	if (realm->managed)
		roots[0] = &realm->cell;
	roots[1] = vm_value_as_cell(state_value);
	roots[2] = NULL;
	registered = 0;
	for (index = 0; index < 3U; index++) {
		status = vm_heap_add_root_fast(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;

		/* Only acquired registrations belong to this call's cleanup. */
		registered++;
	}

	/* The call of next. */
	spread_iterator_cast(state_value)->done = 1;
	status = vm_call(realm, spread_iterator_cast(state_value)->next, spread_iterator_cast(state_value)->iterator, NULL, 0, &result);
	if (status != 0)
		goto cleanup;
	is_object = vm_value_is_object(result);
	if (!is_object) {
		status = vm_throw_type_error(realm, "Iterator result is not an object");
		goto cleanup;
	}

	/* Retain the returned object before reading user-defined done and value. */
	roots[2] = vm_value_as_cell(result);

	/* Its done. */
	key = vm_common_key(realm->heap, VM_COMMON_KEY_DONE);

	/* The done getter can run script and trigger collection. */
	status = vm_get(realm, result, key, &flag);
	if (status != 0)
		goto cleanup;
	*done = vm_to_boolean(flag);
	if (*done)
		goto cleanup;

	/* A value skipped is not read, and the iteration goes on. */
	if (value == NULL) {
		spread_iterator_cast(state_value)->done = 0;
		goto cleanup;
	}

	/* Its value. */
	key = vm_common_key(realm->heap, VM_COMMON_KEY_VALUE);

	/* The value getter runs only for a nonterminal result. */
	status = vm_get(realm, result, key, value);
	if (status != 0)
		goto cleanup;

	/* Succeeded: the iteration goes on. */
	spread_iterator_cast(state_value)->done = 0;

cleanup:
	/* Release the temporary result and state after their final callback. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root_fast(realm->heap, &roots[registered]);
	}

	/* A callback failure ends the iterator without publishing a new value. */
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the caller receives either a value or the done flag. */
	return vm_pin_return(realm->heap, mark, 0);
}
