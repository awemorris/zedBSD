/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The calls C code makes on values it holds in slots (vm/core.h) whose work
 * is done by a file that still takes and gives its values outside slots:
 * vm/spread.c and vm/promise.c.  The others are in the files of what they
 * work on.
 *
 * Each reads what it needs from its inputs' slots and hands the values on,
 * so that a result in the slot of an input takes nothing from the call: the
 * slot may be written as soon as the function below has begun.
 */

/* vm_call_array_from and vm_promise_create, which this file calls, are of the older functions. */
#define VM_SLOT_API 1
#define VM_SLOT_API_OLDER 1

#include "vm/bytecode.h"

/*
 * Calls a function, or constructs with it, with the elements of an array as
 * its arguments, for C code with a cover or none (vm/gc.h); name is the
 * function that calls.
 */
int
vm_function_call_array_from(
	struct vm_cover cover,
	const char *name,
	struct vm_realm *realm,
	const vm_value *function,
	const vm_value *this_value,
	const vm_value *array,
	int construct,
	vm_value *result)
{
	int status;

	/* The array is one the engine made: its elements are read directly. */
	status = vm_call_array_from(cover, name, realm, *function, *this_value, *array, construct, result);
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
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &promise);

	/* The promise is written in the slot once it is whole. */
	status = vm_promise_create(realm, prototype, &promise);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	*result = promise;

	/* Succeeded: the caller has the promise. */
	return vm_pin_return(realm->heap, mark, 0);
}
