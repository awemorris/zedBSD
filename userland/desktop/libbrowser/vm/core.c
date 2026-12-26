/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The calls C code makes on values it holds in slots (vm/core.h), as far as
 * their bodies are not in the files of what they work on (vm/object.c,
 * vm/access.c and vm/function.c).
 *
 * Each reads what it needs from its inputs' slots and hands the values on,
 * so that a result in the slot of an input takes nothing from the call: the
 * slot may be written as soon as the function below has begun.
 */

#include "vm/bytecode.h"

/*
 * Calls a function, or constructs with it, with the elements of an array as
 * its arguments.
 */
int
vm_function_call_array(
	struct vm_realm *realm,
	const vm_value *function,
	const vm_value *this_value,
	const vm_value *array,
	int construct,
	vm_value *result)
{
	int status;

	/* The array is one the engine made: its elements are read directly. */
	status = vm_call_array(realm, *function, *this_value, *array, construct, result);
	if (status != 0)
		return status;

	/* Succeeded: the caller has the result or the new object. */
	return 0;
}

/*
 * Makes a pending promise with a prototype (NULL for the realm's own).
 */
int
vm_promise_new(
	struct vm_realm *realm,
	struct vm_object *prototype,
	vm_value *result)
{
	vm_value promise;
	int status;

	/* The promise is written in the slot once it is whole. */
	status = vm_promise_create(realm, prototype, &promise);
	if (status != 0)
		return status;
	*result = promise;

	/* Succeeded: the caller has the promise. */
	return 0;
}
