/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The objects of generators and async functions:
 * %GeneratorFunction.prototype% (what a generator function inherits
 * from), %GeneratorPrototype% with next, return and throw (what its
 * generators inherit from, through the function's prototype object), and
 * %AsyncFunction.prototype%.
 *
 * The prototypes of the functions are made with their constructors in
 * builtin_function.c.  The toStringTag properties come from
 * js_builtin_install_tags.
 */

#include "js/builtin.h"

#include <errno.h>

static int generator_next(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int generator_return(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int generator_throw(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int generator_step(struct vm_realm *realm, vm_value generator, vm_value value, int how, vm_value *result);
static int async_iterator_return_this(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int async_generator_next(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int async_generator_return(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int async_generator_throw(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/*
 * Installs the prototypes of generators and async functions: they are
 * reached from the functions and generators the scripts make, not from
 * the global object.
 */
int
js_builtin_install_generator(
	struct vm_realm *realm)
{
	struct vm_object *iterator_prototype;
	vm_value generator_prototype;
	vm_value function_prototype;
	vm_value async_iterator_prototype;
	vm_value async_generator_prototype;
	struct vm_function *method;
	size_t mark;
	int error;

	/* %IteratorPrototype% (builtin_iterator.c), which every built-in iterator inherits from. */
	iterator_prototype = realm->intrinsics[VM_INTRINSIC_ITERATOR_PROTOTYPE];

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &async_generator_prototype);
	vm_pin_local(realm->heap, &async_iterator_prototype);
	vm_pin_local(realm->heap, &function_prototype);
	vm_pin_local(realm->heap, &generator_prototype);

	/* %GeneratorPrototype%, with the methods that resume a generator. */
	generator_prototype = vm_value_cell(vm_object_create(realm->heap, iterator_prototype));
	if (generator_prototype == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	realm->intrinsics[VM_INTRINSIC_GENERATOR_PROTOTYPE] = vm_object_of(generator_prototype);
	error = js_builtin_method(realm, vm_object_of(generator_prototype), "next", 1, generator_next);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(generator_prototype), "return", 1, generator_return);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(generator_prototype), "throw", 1, generator_throw);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* %GeneratorFunction.prototype%, a function's prototype, linked both ways to %GeneratorPrototype% (configurable only). */
	function_prototype = vm_value_cell(realm->intrinsics[VM_INTRINSIC_GENERATOR_FUNCTION_PROTOTYPE]);
	error = js_builtin_value(realm, vm_object_of(function_prototype), "prototype", generator_prototype, VM_PROPERTY_CONFIGURABLE);
	if (error == 0)
		error = js_builtin_value(realm, vm_object_of(generator_prototype), "constructor", function_prototype, VM_PROPERTY_CONFIGURABLE);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* %AsyncIteratorPrototype%, whose Symbol.asyncIterator gives the iterator itself. */
	async_iterator_prototype = vm_value_cell(vm_object_create(realm->heap, realm->object_prototype));
	if (async_iterator_prototype == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	realm->intrinsics[VM_INTRINSIC_ASYNC_ITERATOR_PROTOTYPE] = vm_object_of(async_iterator_prototype);
	error = js_builtin_function(realm, "[Symbol.asyncIterator]", 0, async_iterator_return_this, NULL, &method);
	if (error == 0)
		error = js_builtin_symbol_value(realm, vm_object_of(async_iterator_prototype), VM_SYMBOL_ASYNC_ITERATOR, vm_value_cell(method), JS_BUILTIN_METHOD);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* %AsyncGeneratorPrototype%, with the methods that queue a resumption of an async generator. */
	async_generator_prototype = vm_value_cell(vm_object_create(realm->heap, vm_object_of(async_iterator_prototype)));
	if (async_generator_prototype == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	realm->intrinsics[VM_INTRINSIC_ASYNC_GENERATOR_PROTOTYPE] = vm_object_of(async_generator_prototype);
	error = js_builtin_method(realm, vm_object_of(async_generator_prototype), "next", 1, async_generator_next);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(async_generator_prototype), "return", 1, async_generator_return);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(async_generator_prototype), "throw", 1, async_generator_throw);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* %AsyncGeneratorFunction.prototype%, linked both ways to %AsyncGeneratorPrototype% (configurable only). */
	function_prototype = vm_value_cell(realm->intrinsics[VM_INTRINSIC_ASYNC_GENERATOR_FUNCTION_PROTOTYPE]);
	error = js_builtin_value(realm, vm_object_of(function_prototype), "prototype", async_generator_prototype, VM_PROPERTY_CONFIGURABLE);
	if (error == 0)
		error = js_builtin_value(realm, vm_object_of(async_generator_prototype), "constructor", function_prototype, VM_PROPERTY_CONFIGURABLE);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* %AsyncFromSyncIteratorPrototype%, whose methods wrap a synchronous iterator's results in promises. */
	function_prototype = vm_value_cell(vm_object_create(realm->heap, vm_object_of(async_iterator_prototype)));
	if (function_prototype == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	realm->intrinsics[VM_INTRINSIC_ASYNC_FROM_SYNC_ITERATOR_PROTOTYPE] = vm_object_of(function_prototype);
	error = js_builtin_method(realm, vm_object_of(function_prototype), "next", 1, vm_async_from_sync_next);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(function_prototype), "return", 1, vm_async_from_sync_return);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(function_prototype), "throw", 1, vm_async_from_sync_throw);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the prototypes are installed. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* %GeneratorPrototype%.next(value): the generator runs to its next yield. */
static int
generator_next(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* Resumed with the value. */
	status = generator_step(realm, this_value, js_argument(args, count, 0), VM_RESUME_NEXT, result);
	if (status != 0)
		return status;

	/* Succeeded: the iterator result. */
	return 0;
}

/* %GeneratorPrototype%.return(value): the generator returns the value from where it is (its finally blocks run). */
static int
generator_return(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* Resumed with a return. */
	status = generator_step(realm, this_value, js_argument(args, count, 0), VM_RESUME_RETURN, result);
	if (status != 0)
		return status;

	/* Succeeded: the iterator result. */
	return 0;
}

/* %GeneratorPrototype%.throw(exception): the exception is thrown where the generator is. */
static int
generator_throw(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* Resumed with a throw. */
	status = generator_step(realm, this_value, js_argument(args, count, 0), VM_RESUME_THROW, result);
	if (status != 0)
		return status;

	/* Succeeded: the iterator result. */
	return 0;
}

/* Resumes a generator and makes the iterator result { value, done } of what it came to. */
static int
generator_step(
	struct vm_realm *realm,
	vm_value generator,
	vm_value value,
	int how,
	vm_value *result)
{
	struct vm_realm *owner;
	vm_value object;
	vm_value produced;
	int done;
	int direct_result;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &object);
	vm_pin_local(realm->heap, &produced);

	/* The generator's step. */
	*result = VM_VALUE_UNDEFINED;
	status = vm_generator_resume(realm, generator, value, how, &produced, &done, &direct_result, &owner);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Delegation exposes the original object without invoking its value getter. */
	if (direct_result) {
		*result = produced;
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* The iterator result, in the realm of the yield or of the caller at the end. */
	object = vm_value_cell(vm_object_create(owner->heap, owner->object_prototype));
	if (object == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	status = vm_object_define(owner->heap, vm_object_of(object), vm_common_key_get(owner->heap, VM_COMMON_KEY_VALUE), produced, VM_PROPERTY_DEFAULT);
	if (status == 0)
		status = vm_object_define(owner->heap, vm_object_of(object), vm_common_key_get(owner->heap, VM_COMMON_KEY_DONE), vm_value_boolean(done), VM_PROPERTY_DEFAULT);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the result. */
	*result = object;
	return vm_pin_return(realm->heap, mark, 0);
}

/* %AsyncIteratorPrototype%[Symbol.asyncIterator](): the iterator itself. */
static int
async_iterator_return_this(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The receiver, whatever it is. */
	*result = this_value;
	return 0;
}

/* %AsyncGeneratorPrototype%.next(value): queues a resumption; the promise of its iterator result. */
static int
async_generator_next(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* Queued with the value. */
	status = vm_async_generator_enqueue(realm, this_value, VM_RESUME_NEXT, js_argument(args, count, 0), result);
	if (status != 0)
		return status;

	/* Succeeded: the promise. */
	return 0;
}

/* %AsyncGeneratorPrototype%.return(value): queues a return. */
static int
async_generator_return(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* Queued with the value. */
	status = vm_async_generator_enqueue(realm, this_value, VM_RESUME_RETURN, js_argument(args, count, 0), result);
	if (status != 0)
		return status;

	/* Succeeded: the promise. */
	return 0;
}

/* %AsyncGeneratorPrototype%.throw(exception): queues a throw. */
static int
async_generator_throw(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* Queued with the exception. */
	status = vm_async_generator_enqueue(realm, this_value, VM_RESUME_THROW, js_argument(args, count, 0), result);
	if (status != 0)
		return status;

	/* Succeeded: the promise. */
	return 0;
}
