/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The calls C code makes on values it holds in slots (vm/core.h).
 *
 * Each reads what it needs from its inputs' slots and hands the values on,
 * so that a result in the slot of an input takes nothing from the call: the
 * slot may be written as soon as the function below has begun.
 */

#include "vm/bytecode.h"

#include <errno.h>

/*
 * Reads a property of any value.
 */
int
vm_property_get(
	struct vm_realm *realm,
	const vm_value *base,
	vm_key key,
	vm_value *result)
{
	int status;

	/* A getter runs with base as its this. */
	status = vm_get(realm, *base, key, result);
	if (status != 0)
		return status;

	/* Succeeded: the caller has the property's value, or undefined. */
	return 0;
}

/*
 * Reads a property of base with another value as the this of a getter.
 */
int
vm_property_get_as(
	struct vm_realm *realm,
	const vm_value *base,
	vm_key key,
	const vm_value *receiver,
	vm_value *result)
{
	int status;

	/* The property is looked for from base on, and read for receiver. */
	status = vm_get_receiver(realm, *base, key, *receiver, result);
	if (status != 0)
		return status;

	/* Succeeded: the caller has the property's value, or undefined. */
	return 0;
}

/*
 * Reads a method of a value: undefined when it is undefined or null, a
 * TypeError when it is anything else that cannot be called.
 */
int
vm_method_get(
	struct vm_realm *realm,
	const vm_value *value,
	vm_key key,
	vm_value *method)
{
	int status;

	/* Reads the property and checks what it holds. */
	status = vm_get_method(realm, *value, key, method);
	if (status != 0)
		return status;

	/* Succeeded: the caller has a function or undefined. */
	return 0;
}

/*
 * Writes a property of any value as a sloppy assignment does.
 */
int
vm_property_put(
	struct vm_realm *realm,
	const vm_value *base,
	vm_key key,
	const vm_value *value)
{
	int status;

	/* A setter runs with base as its this. */
	status = vm_put(realm, *base, key, *value);
	if (status != 0)
		return status;

	/* Succeeded: the assignment is done, or was refused silently. */
	return 0;
}

/*
 * Writes a property of any value; a refusal is a TypeError when strict is set.
 */
int
vm_property_set(
	struct vm_realm *realm,
	const vm_value *base,
	vm_key key,
	const vm_value *value,
	int strict)
{
	int status;

	/* A setter runs with base as its this. */
	status = vm_set(realm, *base, key, *value, strict);
	if (status != 0)
		return status;

	/* Succeeded: the assignment is done, or was refused silently. */
	return 0;
}

/*
 * Writes a property found from an object on, for receiver; *done tells whether
 * it was not refused.
 */
int
vm_property_set_as(
	struct vm_realm *realm,
	const vm_value *object,
	vm_key key,
	const vm_value *value,
	const vm_value *receiver,
	int *done)
{
	int status;

	/* The property is looked for from object on, and written for receiver. */
	status = vm_set_receiver(realm, vm_object_of(*object), key, *value, *receiver, done);
	if (status != 0)
		return status;

	/* Succeeded: *done has the answer. */
	return 0;
}

/*
 * Defines a writable, enumerable and configurable data property on an object.
 */
int
vm_property_define_data(
	struct vm_realm *realm,
	const vm_value *object,
	vm_key key,
	const vm_value *value)
{
	int status;

	/* A refusal is a TypeError. */
	status = vm_define_data(realm, *object, key, *value);
	if (status != 0)
		return status;

	/* Succeeded: the object has the property. */
	return 0;
}

/*
 * Defines an object's own property from a descriptor; *done tells whether the
 * object did not refuse it.  The descriptor is the caller's variable, with its
 * three values pinned (vm_pin_descriptor).
 */
int
vm_property_define(
	struct vm_realm *realm,
	const vm_value *object,
	vm_key key,
	const struct vm_descriptor *descriptor,
	int *done)
{
	int status;

	/* The object's own operation: a Proxy's trap, or the ordinary one. */
	status = vm_define_own_property(realm, vm_object_of(*object), key, descriptor, done);
	if (status != 0)
		return status;

	/* Succeeded: *done has the answer. */
	return 0;
}

/*
 * Puts an own property with its attributes (VM_PROPERTY_*) on an object,
 * which calls nothing of the script's.
 */
int
vm_property_put_own(
	struct vm_heap *heap,
	const vm_value *object,
	vm_key key,
	const vm_value *value,
	uint32_t attributes)
{
	int status;

	/* Replaces the property the object has, or adds it. */
	status = vm_object_define(heap, vm_object_of(*object), key, *value, attributes);
	if (status != 0)
		return status;

	/* Succeeded: the object has the property. */
	return 0;
}

/*
 * Calls a function; a value that is none is a TypeError.
 */
int
vm_function_call(
	struct vm_realm *realm,
	const vm_value *callee,
	const vm_value *this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* An exception of the callee's comes to this realm. */
	status = vm_call(realm, *callee, *this_value, args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: the caller has what the function returned. */
	return 0;
}

/*
 * Constructs an object, as new does, for new_target (usually the constructor
 * itself).
 */
int
vm_function_construct(
	struct vm_realm *realm,
	const vm_value *constructor,
	const vm_value *args,
	unsigned count,
	const vm_value *new_target,
	vm_value *result)
{
	int status;

	/* An exception of the constructor's comes to this realm. */
	status = vm_construct(realm, *constructor, args, count, *new_target, result);
	if (status != 0)
		return status;

	/* Succeeded: the caller has the new object. */
	return 0;
}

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
 * Makes an empty object with a prototype (NULL for none).
 */
int
vm_object_new(
	struct vm_heap *heap,
	struct vm_object *prototype,
	vm_value *result)
{
	struct vm_object *object;

	/* The object, without a property. */
	object = vm_object_create(heap, prototype);
	if (object == NULL)
		return ENOMEM;
	*result = vm_value_cell(object);

	/* Succeeded: the caller has the object. */
	return 0;
}

/*
 * Makes an empty array with a prototype.
 */
int
vm_array_new(
	struct vm_heap *heap,
	struct vm_object *prototype,
	vm_value *result)
{
	struct vm_object *array;

	/* The array, of length 0. */
	array = vm_array_create(heap, prototype);
	if (array == NULL)
		return ENOMEM;
	*result = vm_value_cell(array);

	/* Succeeded: the caller has the array. */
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
 * Makes a Proxy of a target with a handler; either that is no object is a
 * TypeError.
 */
int
vm_proxy_new(
	struct vm_realm *realm,
	vm_value target,
	vm_value handler,
	vm_value *result)
{
	vm_value proxy;
	int status;

	/* The proxy is written in the slot once it is whole. */
	status = vm_proxy_create(realm, target, handler, &proxy);
	if (status != 0)
		return status;
	*result = proxy;

	/* Succeeded: the caller has the proxy. */
	return 0;
}

/*
 * Makes the pair of a getter and a setter an accessor property holds
 * (undefined for a missing one).
 */
int
vm_accessor_new(
	struct vm_heap *heap,
	vm_value getter,
	vm_value setter,
	vm_value *result)
{
	struct vm_accessor *accessor;

	/* The pair is a cell of its own. */
	accessor = vm_accessor_create(heap, getter, setter);
	if (accessor == NULL)
		return ENOMEM;
	*result = vm_value_cell(accessor);

	/* Succeeded: the caller has the pair. */
	return 0;
}

/*
 * Makes the function of a native C function, with its name and its length
 * property.
 */
int
vm_function_new_native(
	struct vm_realm *realm,
	const char *name,
	unsigned length,
	vm_native native,
	vm_value *result)
{
	struct vm_function *function;

	/* The function, of this realm. */
	function = vm_function_create_native(realm, name, length, native);
	if (function == NULL)
		return ENOMEM;
	*result = vm_value_cell(function);

	/* Succeeded: the caller has the function. */
	return 0;
}

/*
 * Makes the function of a code unit, with no environment; what the makers of
 * vm/core.h say holds for it.
 */
int
vm_function_new(
	struct vm_realm *realm,
	struct vm_code *code,
	vm_value *result)
{
	struct vm_function *function;

	/* The function, of this realm. */
	function = vm_function_create(realm, code);
	if (function == NULL)
		return ENOMEM;
	*result = vm_value_cell(function);

	/* Succeeded: the caller has the function. */
	return 0;
}

/*
 * Makes an environment of count slots inside another (NULL for none); what the
 * makers of vm/core.h say holds for it.
 */
int
vm_env_new(
	struct vm_heap *heap,
	struct vm_env *parent,
	uint32_t count,
	vm_value *result)
{
	struct vm_env *env;

	/* The environment, whose slots are not initialized as the program sees them. */
	env = vm_env_create(heap, parent, count);
	if (env == NULL)
		return ENOMEM;
	*result = vm_value_cell(env);

	/* Succeeded: the caller has the environment. */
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
