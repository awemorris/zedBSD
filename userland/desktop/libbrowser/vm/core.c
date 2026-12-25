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

#include <errno.h>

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

/*
 * Makes a string of Latin-1 bytes, which are in no string that may be moved.
 */
int
vm_string_new_latin1(
	struct vm_heap *heap,
	const unsigned char *bytes,
	size_t length,
	vm_value *result)
{
	struct vm_string *string;

	/* The string has a copy of the bytes. */
	string = vm_string_from_latin1(heap, bytes, length);
	if (string == NULL)
		return ENOMEM;
	*result = vm_value_cell(string);

	/* Succeeded: the caller has the string. */
	return 0;
}

/*
 * Makes a string of UTF-16 units, which are in no string that may be moved.
 */
int
vm_string_new_units(
	struct vm_heap *heap,
	const uint16_t *units,
	size_t length,
	vm_value *result)
{
	struct vm_string *string;

	/* The string has a copy of the units, narrowed when they allow it. */
	string = vm_string_from_units(heap, units, length);
	if (string == NULL)
		return ENOMEM;
	*result = vm_value_cell(string);

	/* Succeeded: the caller has the string. */
	return 0;
}

/*
 * Makes a string of UTF-8 bytes (a malformed sequence is U+FFFD).
 */
int
vm_string_new_utf8(
	struct vm_heap *heap,
	const char *bytes,
	size_t length,
	vm_value *result)
{
	struct vm_string *string;

	/* The string has the decoded characters. */
	string = vm_string_from_utf8(heap, bytes, length);
	if (string == NULL)
		return ENOMEM;
	*result = vm_value_cell(string);

	/* Succeeded: the caller has the string. */
	return 0;
}

/*
 * Makes the string of one UTF-16 unit.
 */
int
vm_string_new_unit(
	struct vm_heap *heap,
	uint16_t unit,
	vm_value *result)
{
	struct vm_string *string;

	/* A common character's string is one the heap keeps. */
	string = vm_string_from_unit(heap, unit);
	if (string == NULL)
		return ENOMEM;
	*result = vm_value_cell(string);

	/* Succeeded: the caller has the string. */
	return 0;
}

/*
 * Makes the string of one string's characters followed by another's.
 */
int
vm_string_new_concat(
	struct vm_heap *heap,
	vm_value left,
	vm_value right,
	vm_value *result)
{
	struct vm_string *string;

	/* An empty side gives the other string itself. */
	string = vm_string_concat(heap, (const struct vm_string *)(void *)vm_value_as_cell(left), (const struct vm_string *)(void *)vm_value_as_cell(right));
	if (string == NULL)
		return ENOMEM;
	*result = vm_value_cell(string);

	/* Succeeded: the caller has the string. */
	return 0;
}
