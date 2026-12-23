/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The calls C code makes on values it holds in slots: properties, calls,
 * the makers of objects and strings, and reading a string's characters.
 *
 * Every function below reports 0, or why it failed: an errno, or VM_THROWN
 * or VM_TERMINATED.  Any of them may collect, as often as it likes, so a
 * value the caller holds in no slot the collector knows (vm/gc.h) is of no
 * use after the call.  They are called by their names only: nothing takes
 * the address of one.
 *
 * What a caller gives:
 *
 * - A const vm_value * of one value is the address of a slot the collector
 *   knows: a pinned variable, a field of a pinned local structure, a slot of
 *   a VM frame or of the arguments, a slot the caller was itself given this
 *   way, or vm_undefined_slot and vm_null_slot.  It is never a field of a
 *   cell, of a native body or of a realm, which the script that runs inside
 *   the call may write: such a value is copied to a pinned variable first.
 * - A vm_value or a pointer to a cell given by value is kept by the function
 *   itself for as long as it needs it.
 * - args is a list of slots of the same kinds, or NULL when count is 0.
 * - result is a slot the collector knows.  It may be the variable that is
 *   also an input, but never one of args[0] to args[count - 1].  It may be
 *   written any number of times before the function returns (a native
 *   function may write it before it has read its arguments).
 *
 * After a failure *result says nothing, and an input that was the same
 * variable is lost with it; the makers write it only when they succeed.
 *
 * A function that takes inputs in slots does not read them any more once it
 * gave result to a call that reaches a native function or a script: what it
 * needs later it copies to variables of its own before.
 *
 * vm/vm.h includes this file at its end, after vm/gc.h.  The two makers of
 * bytecode functions and environments are in vm/bytecode.h.
 */

#ifndef KEILAND_BROWSER_VM_CORE_H
#define KEILAND_BROWSER_VM_CORE_H

#include "vm/vm.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>

/*
 * The characters of a string value, for reading: a string that may be moved,
 * seen through a pointer that is good only until the next call that may
 * collect (and so is every pointer to its characters).  A struct vm_string *
 * is the other kind, a string that stays where it is.  Nothing makes one of
 * its own: it is the string's cell itself.
 */
struct vm_text {
	struct vm_string string;
};

/* Reads a property of any value. */
static __inline int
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

/* Reads a property of base with another value as the this of a getter. */
static __inline int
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

/* Reads a method of a value: undefined when it is undefined or null, a TypeError when it is anything else that cannot be called. */
static __inline int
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

/* Writes a property of any value as a sloppy assignment does. */
static __inline int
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

/* Writes a property of any value; a refusal is a TypeError when strict is set. */
static __inline int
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

/* Writes a property found from an object on, for receiver; *done tells whether it was not refused. */
static __inline int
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

/* Defines a writable, enumerable and configurable data property on an object. */
static __inline int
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
 * Defines an object's own property from a descriptor; *done tells whether
 * the object did not refuse it.  The descriptor is the caller's variable,
 * with its three values pinned (vm_pin_descriptor).
 */
static __inline int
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

/* Puts an own property with its attributes (VM_PROPERTY_*) on an object, asking nobody. */
static __inline int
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

/* Calls a function; a value that is none is a TypeError. */
static __inline int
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

/* Constructs an object, as new does, for new_target (usually the constructor itself). */
static __inline int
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

/* Calls a function, or constructs with it, with the elements of an array as its arguments. */
static __inline int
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

/* Makes an empty object with a prototype (NULL for none). */
static __inline int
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

/* Makes an empty array with a prototype. */
static __inline int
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

/* Makes a pending promise with a prototype (NULL for the realm's own). */
static __inline int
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

/* Makes a Proxy of a target with a handler; either that is no object is a TypeError. */
static __inline int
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

/* Makes the pair of a getter and a setter an accessor property holds (undefined for a missing one). */
static __inline int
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

/* Makes the function of a native C function, with its name and its length property. */
static __inline int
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

/* Makes a string of Latin-1 bytes, which are in no string that may be moved. */
static __inline int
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

/* Makes a string of UTF-16 units, which are in no string that may be moved. */
static __inline int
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

/* Makes a string of UTF-8 bytes (a malformed sequence is U+FFFD). */
static __inline int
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

/* Makes the string of one UTF-16 unit. */
static __inline int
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

/* Makes the string of one string's characters followed by another's. */
static __inline int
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

/* Reports the characters of a string's value, good until the next call that may collect. */
static __inline const struct vm_text *
vm_text_of(
	vm_value string)
{
	/* The cell of a string's value begins with the string. */
	return (const struct vm_text *)(void *)vm_value_as_cell(string);
}

/* Reports the characters of a string that stays where it is. */
static __inline const struct vm_text *
vm_text_of_string(
	const struct vm_string *string)
{
	/* The string is the first member. */
	return (const struct vm_text *)(const void *)string;
}

/* Reports how many UTF-16 units a string has. */
static __inline size_t
vm_text_length(
	const struct vm_text *text)
{
	/* The same in both forms. */
	return text->string.length;
}

/* Tells whether a string's characters are UTF-16 units (vm_text_units) rather than Latin-1 bytes (vm_text_latin1). */
static __inline int
vm_text_wide(
	const struct vm_text *text)
{
	/* The form is a flag of the string's. */
	if ((text->string.flags & VM_STRING_WIDE) != 0U)
		return 1;

	/* Bytes. */
	return 0;
}

/* Reads the unit at index, which is below the length, whatever the form. */
static __inline uint16_t
vm_text_at(
	const struct vm_text *text,
	size_t index)
{
	/* A byte is widened. */
	return vm_string_at(&text->string, index);
}

/* Tells whether two strings have the same characters. */
static __inline int
vm_text_equal(
	const struct vm_text *left,
	const struct vm_text *right)
{
	/* Two atoms compare at once. */
	return vm_string_equal(&left->string, &right->string);
}

/* Tells whether a string is exactly the ASCII text. */
static __inline int
vm_text_equal_ascii(
	const struct vm_text *text,
	const char *ascii)
{
	/* The text ends with its NUL. */
	return vm_string_equal_ascii(&text->string, ascii);
}

/* Tells whether a string is exactly length UTF-16 units. */
static __inline int
vm_text_equal_units(
	const struct vm_text *text,
	const uint16_t *units,
	size_t length)
{
	/* The string may have either form. */
	return vm_string_equal_units(&text->string, units, length);
}

/* Compares two strings by their UTF-16 units, as JavaScript's < does: negative, zero or positive. */
static __inline int
vm_text_compare(
	const struct vm_text *left,
	const struct vm_text *right)
{
	/* The strings may have different forms. */
	return vm_string_compare(&left->string, &right->string);
}

/* Reports a string's hash, the same for the same characters in either form. */
static __inline uint32_t
vm_text_hash(
	const struct vm_text *text)
{
	/* The string keeps the hash it computes the first time, which changes nothing a reader sees. */
	return vm_string_hash((struct vm_string *)&text->string);
}

/* Finds the bytes of a string that is not wide, good as long as text is. */
static __inline const unsigned char *
vm_text_latin1(
	const struct vm_text *text)
{
	/* As many bytes as the length. */
	return vm_string_latin1(&text->string);
}

/* Finds the units of a wide string, good as long as text is. */
static __inline const uint16_t *
vm_text_units(
	const struct vm_text *text)
{
	/* As many units as the length. */
	return vm_string_units(&text->string);
}

/* Appends a string to a byte buffer as UTF-8 (a lone surrogate is U+FFFD). */
static __inline int
vm_text_to_utf8(
	const struct vm_text *text,
	struct wb_buffer *buffer)
{
	int error;

	/* The buffer is no cell: growing it does not collect. */
	error = vm_string_to_utf8(&text->string, buffer);
	if (error != 0)
		return error;

	/* Succeeded: the text is at the end of the buffer. */
	return 0;
}

/* Appends a string's characters to a list of UTF-16 units. */
static __inline int
vm_text_append_units(
	const struct vm_text *text,
	struct wb_units *units)
{
	int error;

	/* The list is no cell: growing it does not collect. */
	error = vm_string_append_units(&text->string, units);
	if (error != 0)
		return error;

	/* Succeeded: the characters are at the end of the list. */
	return 0;
}

/* Converts a string to a number as JavaScript does (NaN when it is none). */
static __inline double
vm_text_to_number(
	const struct vm_text *text)
{
	/* An empty string is 0. */
	return vm_string_to_number(&text->string);
}

/*
 * A file that holds its values in slots says so before its first include
 * (#define VM_SLOT_API 1).  The functions below take or give a value outside
 * a slot, so such a file does not compile when it names one.
 */
#if defined(VM_SLOT_API) && defined(__GNUC__)
#pragma GCC poison vm_get vm_get_receiver vm_get_method vm_put vm_set vm_set_receiver
#pragma GCC poison vm_define_data vm_define_own_property vm_object_define
#pragma GCC poison vm_call vm_construct vm_call_array
#pragma GCC poison vm_object_create vm_array_create vm_promise_create vm_proxy_create vm_accessor_create vm_function_create_native
#pragma GCC poison vm_string_from_latin1 vm_string_from_units vm_string_from_utf8 vm_string_from_unit vm_string_concat
#endif

#endif
