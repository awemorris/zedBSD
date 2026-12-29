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
 * Every function below but the readers of a string's characters (vm_text_)
 * reports 0, or why it failed: an errno, or VM_THROWN or VM_TERMINATED.  Any
 * of them may collect, as often as it likes, so a value the caller holds in
 * no slot the collector knows (vm/gc.h) is of no use after the call.  They
 * are called by their names only: nothing takes the address of one.  The
 * vm_text_ functions only read, and none of them collects.  The two that
 * make a key or an atom of a string's characters (vm_key_from_text, and
 * vm_atom_from_text, which reports the atom) make no cell that moves: what
 * the caller holds, the characters too, is as good after them as before.
 *
 * What a caller gives:
 *
 * - A const vm_value * of one value is the address of a slot the collector
 *   knows: a pinned variable, a field of a pinned local structure, a slot of
 *   a VM frame or of the arguments, a slot the caller was itself given this
 *   way, or vm_undefined_slot and vm_null_slot.  It is never a field of a
 *   cell, of a native body or of a realm, which the script that runs inside
 *   the call may write: such a value is copied to a pinned variable first.
 *   The address of a variable that is not pinned will do when what it holds
 *   is no cell (a number, a boolean, undefined), or a cell that is never
 *   moved and is kept alive otherwise (an atom): the collector has nothing to
 *   change in it.
 * - A key is an atom, a symbol, or an array index as a number.  Any other
 *   string goes through vm_key_from_text first: the functions compare a key
 *   by its address, and do not find the property of a string that is no atom.
 * - A vm_value or a pointer to a cell given by value is kept by the function
 *   itself for as long as it needs it.
 * - Characters (bytes, units) are in memory that no collection moves or
 *   frees: not in a string that may be moved, nor in memory an object owns
 *   (an ArrayBuffer's bytes) unless the caller keeps that object pinned.  The
 *   allocation comes first and may collect, and the characters are read after
 *   it.
 * - args is a list of slots of the same kinds, or NULL when count is 0.
 * - result is a slot the collector knows, and never NULL: a caller with no
 *   use for the result gives a pinned variable all the same.  It may be the
 *   variable that is also an input, but never one of args[0] to
 *   args[count - 1].  It may be written any number of times before the
 *   function returns (a native function may write it before it has read its
 *   arguments).
 *
 * After a failure *result says nothing, and an input that was the same
 * variable is lost with it; the makers write it only when they succeed.
 *
 * A function that takes inputs in slots does not read them any more once it
 * gave result to a call that reaches a native function or a script: what it
 * needs later it copies to variables of its own before.
 *
 * A file that holds its values in slots says so before its first include
 * (#define VM_SLOT_API 1).  The functions that take or give the same values
 * outside slots are not declared to it, so it does not compile when it calls
 * one.
 *
 * vm/vm.h includes this file at its end, after vm/gc.h; the bodies are in
 * vm/object.c, vm/access.c, vm/function.c, vm/operation.c, vm/string.c,
 * vm/atom.c and vm/core.c.  The two makers of bytecode functions and
 * environments are declared in vm/bytecode.h.
 */

#ifndef KEILAND_BROWSER_VM_CORE_H
#define KEILAND_BROWSER_VM_CORE_H

#include "vm/vm.h"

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
int vm_property_get(struct vm_realm *realm, const vm_value *base, vm_key key, vm_value *result);
/* Reads a property of base with another value as the this of a getter. */
int vm_property_get_as(struct vm_realm *realm, const vm_value *base, vm_key key, const vm_value *receiver, vm_value *result);
/* Reads a method of a value: undefined when it is undefined or null, a TypeError when it is anything else that cannot be called. */
int vm_method_get(struct vm_realm *realm, const vm_value *value, vm_key key, vm_value *method);
/* Writes a property of any value as a sloppy assignment does. */
int vm_property_put(struct vm_realm *realm, const vm_value *base, vm_key key, const vm_value *value);
/* Writes a property of any value; a refusal is a TypeError when strict is set. */
int vm_property_set(struct vm_realm *realm, const vm_value *base, vm_key key, const vm_value *value, int strict);
/* Writes a property found from an object on, for receiver; *done tells whether it was not refused. */
int vm_property_set_as(struct vm_realm *realm, const vm_value *object, vm_key key, const vm_value *value, const vm_value *receiver, int *done);
/* Defines a writable, enumerable and configurable data property on an object. */
int vm_property_define_data(struct vm_realm *realm, const vm_value *object, vm_key key, const vm_value *value);
/*
 * Defines an object's own property from a descriptor; *done tells whether
 * the object did not refuse it.  The descriptor is the caller's variable,
 * with its three values pinned (vm_pin_descriptor).
 */
int vm_property_define(struct vm_realm *realm, const vm_value *object, vm_key key, const struct vm_descriptor *descriptor, int *done);
/*
 * Puts an own property with its attributes (VM_PROPERTY_*) on an object,
 * which calls nothing of the script's.  It throws nothing either: a new
 * property of an object that takes none is EPERM, and an array's length that
 * is no length is EINVAL.  The slot object holds an object, never
 * VM_VALUE_EMPTY or a value of another kind: that is not looked at.
 */
int vm_property_put_own(struct vm_heap *heap, const vm_value *object, vm_key key, const vm_value *value, uint32_t attributes);

/*
 * The lookups below call neither a getter nor a trap, and take nothing but the
 * object's slot, so they need no pin of the caller's beyond it.  They report
 * missing 0, found 1, or a negative errno, VM_THROWN or VM_TERMINATED
 * (vm_lookup_status makes a status of it).  They may collect: a native object
 * may make the objects its virtual properties hold, and a value made later
 * (VM_VALUE_LAZY_TAG) is made before it is given, for which the engine may run
 * its own built-ins written in the language.  What they put in property
 * is where the object and the value are then, and is good until the next call
 * that may collect; a virtual property's value is in property itself (its
 * temporary), which is not pinned.  So a caller that needs the value longer
 * copies *property->value to a slot of its own before it calls anything that
 * may collect.  A native object's get_own keeps the other half: it writes the
 * temporary last, and calls nothing that may collect after it did.
 *
 * Neither the native object nor the maker runs a script of the page's or
 * changes the prototype of an object that is there, which the walk along the
 * chain relies on: a chain that became shorter under it is -EINVAL.
 *
 * The slot holds an object (a function, an array, a Proxy, any cell that is
 * an object).  vm_property_find and vm_property_read alone take
 * VM_VALUE_EMPTY as well, for no object: nothing has the property then.  No
 * other value will do, not null, undefined or a string: none of these looks,
 * and each would take the value for an object's address.
 */
/* Finds a property of an object's own. */
int vm_property_find_own(const vm_value *object, vm_key key, struct vm_property *property);
/* Finds a property of an object or of its prototypes. */
int vm_property_find(const vm_value *object, vm_key key, struct vm_property *property);
/* Finds the attributes alone of a property of an object's own, and makes no value made later. */
int vm_property_own_attributes(const vm_value *object, vm_key key, uint32_t *attributes);
/*
 * Reads a property of an object's own as a descriptor, which is empty when
 * there is none.  The descriptor is the caller's variable; its values are
 * where they are then, as the one in property above.
 */
int vm_property_own_descriptor(const vm_value *object, vm_key key, struct vm_descriptor *descriptor);
/* Reads a property of an object or of its prototypes as it is kept: a data property's value, the pair of an accessor, or undefined; 0 or a failure. */
int vm_property_read(const vm_value *object, vm_key key, vm_value *value);

/*
 * The calls are macros, so that the engine knows the name of the function
 * that calls: they are always called, and their address is never taken.  As
 * functions they are declared without the first two parameters.  vm/gc.h has
 * the same calls with a cover.
 */
/* Calls a function; a value that is none is a TypeError. */
int vm_function_call_from(struct vm_cover cover, const char *name, struct vm_realm *realm, const vm_value *callee, const vm_value *this_value, const vm_value *args, unsigned count, vm_value *result);
#define vm_function_call(...)		vm_function_call_from(VM_COVER_NONE, __func__, __VA_ARGS__)
/* Calls a function from the engine's own bytecode/JIT paths that hold no unpinned cell across the call. */
int vm_function_call_engine(struct vm_realm *realm, const vm_value *callee, const vm_value *this_value, const vm_value *args, unsigned count, vm_value *result);
/* Constructs an object, as new does, for new_target (usually the constructor itself). */
int vm_function_construct_from(struct vm_cover cover, const char *name, struct vm_realm *realm, const vm_value *constructor, const vm_value *args, unsigned count, const vm_value *new_target, vm_value *result);
#define vm_function_construct(...)	vm_function_construct_from(VM_COVER_NONE, __func__, __VA_ARGS__)
/* Constructs an object from the engine's own paths, as vm_function_call_engine calls. */
int vm_function_construct_engine(struct vm_realm *realm, const vm_value *constructor, const vm_value *args, unsigned count, const vm_value *new_target, vm_value *result);
/* Calls a function, or constructs with it (the function is the new target too), with the elements of an array as its arguments. */
int vm_function_call_array_from(struct vm_cover cover, const char *name, struct vm_realm *realm, const vm_value *function, const vm_value *this_value, const vm_value *array, int construct, vm_value *result);
#define vm_function_call_array(...)	vm_function_call_array_from(VM_COVER_NONE, __func__, __VA_ARGS__)

/* Makes an empty object with a prototype (NULL for none). */
int vm_object_new(struct vm_heap *heap, struct vm_object *prototype, vm_value *result);
int vm_object_new_arguments(struct vm_heap *heap, struct vm_object *prototype, uint32_t count, vm_value *result);
/* Makes a realm's global object, an empty object whose cell can later become a Proxy (vm_realm_give_over). */
int vm_object_new_window(struct vm_heap *heap, struct vm_object *prototype, vm_value *result);
/* Gives a realm a new global holding what its old one held, whose cell becomes the Proxy given; the caller keeps the realm. */
int vm_realm_give_over(struct vm_realm *realm, vm_value proxy);
/* Hands a realm's window on: a new global takes what the old one held, whose cell from then on stands for window; the caller keeps the realm and window. */
int vm_realm_hand_on(struct vm_realm *realm, struct vm_object *window);
/* Makes a plain object or a Proxy stale, standing for window from then on; it makes no cell. */
int vm_object_stand_for(struct vm_heap *heap, struct vm_object *old, struct vm_object *window);
/* Gives an object that has no identity yet the identity of old, which it is to stand in for. */
void vm_object_adopt_identity(struct vm_heap *heap, struct vm_object *made, struct vm_object *old);
/* Makes an empty array with a prototype. */
int vm_array_new(struct vm_heap *heap, struct vm_object *prototype, vm_value *result);
/* Makes a pending promise with a prototype (NULL for the realm's own). */
int vm_promise_new(struct vm_realm *realm, struct vm_object *prototype, vm_value *result);
/* Makes a Proxy of a target with a handler; either that is no object is a TypeError. */
int vm_proxy_new(struct vm_realm *realm, vm_value target, vm_value handler, vm_value *result);
/* Makes the pair of a getter and a setter an accessor property holds (undefined for a missing one). */
int vm_accessor_new(struct vm_heap *heap, vm_value getter, vm_value setter, vm_value *result);
/* Makes the function of a native C function, with its name and its length property. */
int vm_function_new_native(struct vm_realm *realm, const char *name, unsigned length, vm_native native, vm_value *result);
/* Makes a string of Latin-1 bytes. */
int vm_string_new_latin1(struct vm_heap *heap, const unsigned char *bytes, size_t length, vm_value *result);
/* Makes a string of UTF-16 units. */
int vm_string_new_units(struct vm_heap *heap, const uint16_t *units, size_t length, vm_value *result);
/* Makes a string of UTF-8 bytes (a malformed sequence is U+FFFD). */
int vm_string_new_utf8(struct vm_heap *heap, const char *bytes, size_t length, vm_value *result);
/* Makes the string of one UTF-16 unit. */
int vm_string_new_unit(struct vm_heap *heap, uint16_t unit, vm_value *result);
/* Makes the string of one string's characters followed by another's. */
int vm_string_new_concat(struct vm_heap *heap, vm_value left, vm_value right, vm_value *result);

/* Converts a value to a string, as JavaScript's ToString does: an object's methods run, and a symbol is a TypeError. */
int vm_value_to_string(struct vm_realm *realm, vm_value value, vm_value *string);
/* Makes the string of one string's characters followed by another's; one too long is a RangeError. */
int vm_value_concat(struct vm_realm *realm, vm_value left, vm_value right, vm_value *result);
/* Makes a string of UTF-16 units; one too long is a RangeError. */
int vm_value_from_units(struct vm_realm *realm, const uint16_t *units, size_t length, vm_value *result);

/* Makes the key of a string: the number of an array index, the string's atom otherwise.  key needs no pin. */
int vm_key_from_text(struct vm_heap *heap, const struct vm_text *text, vm_key *key);
/* Finds or makes the atom with a string's characters, never the string itself unless it stays where it is; NULL without memory. */
struct vm_string *vm_atom_from_text(struct vm_heap *heap, const struct vm_text *text);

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

#ifndef VM_SLOT_API
/*
 * The same outside slots, for the files that do not hold their values so.
 * Each gives the function above the address of its own copy, and pins the
 * copy until the function returns, so a collection in between keeps the cell
 * and writes where it moved; the copy is gone with the call, and what the
 * caller holds stays its own to keep.  A result goes straight to the caller's
 * variable: the function that writes it keeps it for as long as it still may
 * collect.
 */

/* Puts an own property with its attributes on an object. */
static __inline int
vm_object_define(
	struct vm_heap *heap,
	struct vm_object *object,
	vm_value key,
	vm_value value,
	uint32_t attributes)
{
	vm_value inputs[2];
	size_t mark;
	int status;

	/* The object and the value are pinned, as one entry, while the property is put. */
	inputs[0] = vm_value_cell(object);
	inputs[1] = value;
	mark = vm_pin_enter(heap);
	vm_pin_local_values(heap, inputs, 2U);
	status = vm_property_put_own(heap, &inputs[0], key, &inputs[1], attributes);
	vm_pin_leave(heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the object has the property. */
	return 0;
}

/* Finds an own native or stored property: 1, 0 when there is none, or a failure. */
static __inline int
vm_object_get_own(
	struct vm_heap *heap,
	struct vm_object *object,
	vm_value key,
	struct vm_property *property)
{
	vm_value owner;
	size_t mark;
	int found;

	/* The object is pinned while it is looked at. */
	owner = vm_value_cell(object);
	mark = vm_pin_enter(heap);
	vm_pin_argument(heap, &owner);
	found = vm_property_find_own(&owner, key, property);
	vm_pin_leave(heap, mark);
	if (found < 0)
		return found;

	/* Succeeded: reports whether the object has the property. */
	return found;
}

/* Finds a property on an object (NULL has none) or its prototypes: 1, 0 when none has it, or a failure. */
static __inline int
vm_object_find(
	struct vm_heap *heap,
	struct vm_object *object,
	vm_value key,
	struct vm_property *property)
{
	vm_value owner;
	size_t mark;
	int found;

	/* The object is pinned while its chain is looked at. */
	owner = vm_value_cell(object);
	mark = vm_pin_enter(heap);
	vm_pin_argument(heap, &owner);
	found = vm_property_find(&owner, key, property);
	vm_pin_leave(heap, mark);
	if (found < 0)
		return found;

	/* Succeeded: reports whether an object of the chain has the property. */
	return found;
}

/* Reads a property through the prototype chain as it is kept. */
static __inline int
vm_object_get(
	struct vm_heap *heap,
	struct vm_object *object,
	vm_value key,
	vm_value *value)
{
	vm_value owner;
	size_t mark;
	int status;

	/* The object is pinned while its chain is looked at. */
	owner = vm_value_cell(object);
	mark = vm_pin_enter(heap);
	vm_pin_argument(heap, &owner);
	status = vm_property_read(&owner, key, value);
	vm_pin_leave(heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the caller has the value, undefined when no object of the chain has the property. */
	return 0;
}

/* Makes an empty object with a prototype (NULL for none); NULL when out of memory. */
static __inline struct vm_object *
vm_object_create(
	struct vm_heap *heap,
	struct vm_object *prototype)
{
	vm_value made;
	size_t mark;
	int error;

	/* The object, without a property, is pinned while it is made. */
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &made);
	error = vm_object_new(heap, prototype, &made);
	vm_pin_leave(heap, mark);
	if (error != 0)
		return NULL;

	/* Succeeded: the caller has the object. */
	return vm_object_of(made);
}

/* Makes an empty array with a prototype; NULL when out of memory. */
static __inline struct vm_object *
vm_array_create(
	struct vm_heap *heap,
	struct vm_object *prototype)
{
	vm_value made;
	size_t mark;
	int error;

	/* The array, of length 0, is pinned while it is made. */
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &made);
	error = vm_array_new(heap, prototype, &made);
	vm_pin_leave(heap, mark);
	if (error != 0)
		return NULL;

	/* Succeeded: the caller has the array. */
	return vm_object_of(made);
}

/* Makes a Proxy of a target with a handler; either that is no object is a TypeError. */
static __inline int
vm_proxy_create(
	struct vm_realm *realm,
	vm_value target,
	vm_value handler,
	vm_value *result)
{
	int status;

	/* The function above takes the two by value as well. */
	status = vm_proxy_new(realm, target, handler, result);
	if (status != 0)
		return status;

	/* Succeeded: the caller has the Proxy. */
	return 0;
}

/* Makes the pair of a getter and a setter an accessor property holds; NULL when out of memory. */
static __inline struct vm_accessor *
vm_accessor_create(
	struct vm_heap *heap,
	vm_value getter,
	vm_value setter)
{
	vm_value made;
	size_t mark;
	int error;

	/* The pair is a cell of its own, pinned while it is made. */
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &made);
	error = vm_accessor_new(heap, getter, setter, &made);
	vm_pin_leave(heap, mark);
	if (error != 0)
		return NULL;

	/* Succeeded: the caller has the pair. */
	return vm_accessor_of(made);
}

/* Reads a property of any value. */
static __inline int
vm_get(
	struct vm_realm *realm,
	vm_value base,
	vm_value key,
	vm_value *result)
{
	size_t mark;
	int status;

	/* A getter runs with base as its this, which is pinned meanwhile. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &base);
	status = vm_property_get(realm, &base, key, result);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the caller has the property's value, or undefined. */
	return 0;
}

/* Reads a property of base with another value as the this of a getter. */
static __inline int
vm_get_receiver(
	struct vm_realm *realm,
	vm_value base,
	vm_value key,
	vm_value receiver,
	vm_value *result)
{
	size_t mark;
	int status;

	/* The property is looked for from base on, and read for receiver; both are pinned. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &base);
	vm_pin_argument(realm->heap, &receiver);
	status = vm_property_get_as(realm, &base, key, &receiver, result);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the caller has the property's value, or undefined. */
	return 0;
}

/* Reads a method of a value: undefined when it is undefined or null, a TypeError when it is anything else that cannot be called. */
static __inline int
vm_get_method(
	struct vm_realm *realm,
	vm_value value,
	vm_value key,
	vm_value *method)
{
	size_t mark;
	int status;

	/* Reads the property of the pinned value and checks what it holds. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &value);
	status = vm_method_get(realm, &value, key, method);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the caller has a function or undefined. */
	return 0;
}

/* Writes a property of any value as a sloppy assignment does. */
static __inline int
vm_put(
	struct vm_realm *realm,
	vm_value base,
	vm_value key,
	vm_value value)
{
	size_t mark;
	int status;

	/* A setter runs with base as its this; both values are pinned meanwhile. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &base);
	vm_pin_argument(realm->heap, &value);
	status = vm_property_put(realm, &base, key, &value);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the assignment is done, or was refused silently. */
	return 0;
}

/* Writes a property of any value; a refusal is a TypeError when strict is set. */
static __inline int
vm_set(
	struct vm_realm *realm,
	vm_value base,
	vm_value key,
	vm_value value,
	int strict)
{
	size_t mark;
	int status;

	/* A setter runs with base as its this; both values are pinned meanwhile. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &base);
	vm_pin_argument(realm->heap, &value);
	status = vm_property_set(realm, &base, key, &value, strict);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the assignment is done, or was refused silently. */
	return 0;
}

/* Writes a property found from an object on, for receiver; *done tells whether it was not refused. */
static __inline int
vm_set_receiver(
	struct vm_realm *realm,
	struct vm_object *object,
	vm_value key,
	vm_value value,
	vm_value receiver,
	int *done)
{
	vm_value owner;
	size_t mark;
	int status;

	/* The property is looked for from object on, and written for receiver; the three are pinned. */
	owner = vm_value_cell(object);
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &owner);
	vm_pin_argument(realm->heap, &value);
	vm_pin_argument(realm->heap, &receiver);
	status = vm_property_set_as(realm, &owner, key, &value, &receiver, done);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: *done has the answer. */
	return 0;
}

/* Defines a writable, enumerable and configurable data property on an object. */
static __inline int
vm_define_data(
	struct vm_realm *realm,
	vm_value object,
	vm_value key,
	vm_value value)
{
	size_t mark;
	int status;

	/* The object and the value are pinned.  A refusal is a TypeError. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &object);
	vm_pin_argument(realm->heap, &value);
	status = vm_property_define_data(realm, &object, key, &value);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the object has the property. */
	return 0;
}

/* Defines an object's own property from a descriptor; *done tells whether the object did not refuse it. */
static __inline int
vm_define_own_property(
	struct vm_realm *realm,
	struct vm_object *object,
	vm_value key,
	const struct vm_descriptor *descriptor,
	int *done)
{
	vm_value owner;
	size_t mark;
	int status;

	/* The object's own operation: a Proxy's trap, or the ordinary one.  The descriptor is pinned where it is. */
	owner = vm_value_cell(object);
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &owner);
	vm_pin_descriptor(realm->heap, (struct vm_descriptor *)descriptor);
	status = vm_property_define(realm, &owner, key, descriptor, done);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: *done has the answer. */
	return 0;
}

/*
 * Calls a function.  The arguments may be in memory the collector does not
 * know: the list itself is known to it until the function returns, and is
 * read at each collection, so its memory is neither freed nor moved before.
 */
static __inline int
vm_call(
	struct vm_realm *realm,
	vm_value callee,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value inputs[2];
	size_t mark;
	int status;

	/* The function and its this are pinned, and the list itself, whose values the collector may move. */
	inputs[0] = callee;
	inputs[1] = this_value;
	mark = vm_pin_enter(realm->heap);
	vm_pin_local_values(realm->heap, inputs, 2U);
	if (count != 0U)
		vm_pin_local_values(realm->heap, (vm_value *)args, count);
	status = vm_function_call(realm, &inputs[0], &inputs[1], args, count, result);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the caller has what the function returned. */
	return 0;
}

/* Constructs an object, as new does.  The arguments may be where those of vm_call may, and their memory stays as long. */
static __inline int
vm_construct(
	struct vm_realm *realm,
	vm_value constructor,
	const vm_value *args,
	unsigned count,
	vm_value new_target,
	vm_value *result)
{
	vm_value inputs[2];
	size_t mark;
	int status;

	/* The constructor and new.target are pinned, and the list itself, whose values the collector may move. */
	inputs[0] = constructor;
	inputs[1] = new_target;
	mark = vm_pin_enter(realm->heap);
	vm_pin_local_values(realm->heap, inputs, 2U);
	if (count != 0U)
		vm_pin_local_values(realm->heap, (vm_value *)args, count);
	status = vm_function_construct(realm, &inputs[0], args, count, &inputs[1], result);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the caller has the new object. */
	return 0;
}

/* Makes the function of a native C function, with its name and its length property; NULL when out of memory. */
static __inline struct vm_function *
vm_function_create_native(
	struct vm_realm *realm,
	const char *name,
	unsigned length,
	vm_native native)
{
	vm_value made;
	size_t mark;
	int error;

	/* The function, of this realm, is pinned while it is made. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &made);
	error = vm_function_new_native(realm, name, length, native, &made);
	vm_pin_leave(realm->heap, mark);
	if (error != 0)
		return NULL;

	/* Succeeded: the caller has the function. */
	return vm_function_of(made);
}

/* Makes a string of length Latin-1 bytes; NULL when out of memory. */
static __inline struct vm_string *
vm_string_from_latin1(
	struct vm_heap *heap,
	const unsigned char *bytes,
	size_t length)
{
	vm_value made;
	size_t mark;
	int error;

	/* The string has a copy of the bytes, and is pinned while it is made. */
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &made);
	error = vm_string_new_latin1(heap, bytes, length, &made);
	vm_pin_leave(heap, mark);
	if (error != 0)
		return NULL;

	/* Succeeded: the caller has the string. */
	return (struct vm_string *)(void *)vm_value_as_cell(made);
}

/* Makes a string of length UTF-16 units, narrow when each fits a byte; NULL when out of memory. */
static __inline struct vm_string *
vm_string_from_units(
	struct vm_heap *heap,
	const uint16_t *units,
	size_t length)
{
	vm_value made;
	size_t mark;
	int error;

	/* The string has a copy of the units, and is pinned while it is made. */
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &made);
	error = vm_string_new_units(heap, units, length, &made);
	vm_pin_leave(heap, mark);
	if (error != 0)
		return NULL;

	/* Succeeded: the caller has the string. */
	return (struct vm_string *)(void *)vm_value_as_cell(made);
}

/* Makes a string of UTF-8 bytes (a malformed sequence is U+FFFD); NULL when out of memory. */
static __inline struct vm_string *
vm_string_from_utf8(
	struct vm_heap *heap,
	const char *bytes,
	size_t length)
{
	vm_value made;
	size_t mark;
	int error;

	/* The string has the decoded characters, and is pinned while it is made. */
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &made);
	error = vm_string_new_utf8(heap, bytes, length, &made);
	vm_pin_leave(heap, mark);
	if (error != 0)
		return NULL;

	/* Succeeded: the caller has the string. */
	return (struct vm_string *)(void *)vm_value_as_cell(made);
}

/* Makes the string of left followed by right (one of the two when the other is empty); NULL when out of memory or too long. */
static __inline struct vm_string *
vm_string_concat(
	struct vm_heap *heap,
	const struct vm_string *left,
	const struct vm_string *right)
{
	vm_value joined;
	size_t mark;
	int error;

	/* The two as values, which are kept while the string is made; it is pinned. */
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &joined);
	error = vm_string_new_concat(heap, vm_value_cell(left), vm_value_cell(right), &joined);
	vm_pin_leave(heap, mark);
	if (error != 0)
		return NULL;

	/* Succeeded: the caller has the string. */
	return (struct vm_string *)(void *)vm_value_as_cell(joined);
}

/* Makes the string of one UTF-16 unit; NULL when out of memory. */
static __inline struct vm_string *
vm_string_from_unit(
	struct vm_heap *heap,
	uint16_t unit)
{
	vm_value made;
	size_t mark;
	int error;

	/* A common character's string is one the heap keeps; another is pinned while it is made. */
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &made);
	error = vm_string_new_unit(heap, unit, &made);
	vm_pin_leave(heap, mark);
	if (error != 0)
		return NULL;

	/* Succeeded: the caller has the string. */
	return (struct vm_string *)(void *)vm_value_as_cell(made);
}

/* Finds or makes the atom with the characters of a string; NULL when out of memory. */
static __inline struct vm_string *
vm_atom(
	struct vm_heap *heap,
	const struct vm_string *string)
{
	struct vm_string *atom;

	/* The string itself becomes no atom, unless it stays where it is. */
	atom = vm_atom_from_text(heap, vm_text_of_string(string));
	if (atom == NULL)
		return NULL;

	/* Succeeded: the caller has the atom. */
	return atom;
}

/* Makes the property key of a string. */
static __inline int
vm_key_from_string(
	struct vm_heap *heap,
	const struct vm_string *string,
	vm_value *key)
{
	int error;

	/* An array index as a number, or the string's atom. */
	error = vm_key_from_text(heap, vm_text_of_string(string), key);
	if (error != 0)
		return error;

	/* Succeeded: the caller has the key. */
	return 0;
}

/* Reports the name a function is known by in a call stack, or NULL when it has none. */
static __inline struct vm_string *
vm_function_debug_name(
	struct vm_heap *heap,
	struct vm_function *function)
{
	vm_value name;

	/* No name is the empty value. */
	name = vm_function_debug_value(heap, function);
	if (name == VM_VALUE_EMPTY)
		return NULL;

	/* The name where it is now. */
	return (struct vm_string *)(void *)vm_value_as_cell(name);
}

/* Converts a value to a string (ToString). */
static __inline int
vm_to_string(
	struct vm_realm *realm,
	vm_value value,
	struct vm_string **string)
{
	vm_value made;
	size_t mark;
	int is_string;
	int status;

	/* A string is its own string: nothing is made. */
	is_string = vm_value_is_string(value);
	if (is_string) {
		*string = (struct vm_string *)(void *)vm_value_as_cell(value);
		return 0;
	}

	/* An object's methods run; the string is pinned while it is made. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &made);
	status = vm_value_to_string(realm, value, &made);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the caller has the string. */
	*string = (struct vm_string *)(void *)vm_value_as_cell(made);
	return 0;
}

/* Makes the string of left followed by right: the RangeError of a result too long, or ENOMEM. */
static __inline int
vm_concat(
	struct vm_realm *realm,
	const struct vm_string *left,
	const struct vm_string *right,
	struct vm_string **result)
{
	vm_value joined;
	size_t mark;
	int status;

	/* The two as values, which are kept while they are joined; the string is pinned. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &joined);
	status = vm_value_concat(realm, vm_value_cell(left), vm_value_cell(right), &joined);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the caller has the string. */
	*result = (struct vm_string *)(void *)vm_value_as_cell(joined);
	return 0;
}

/* Makes a string of length UTF-16 units: the RangeError of a string too long, or ENOMEM. */
static __inline int
vm_units_string(
	struct vm_realm *realm,
	const uint16_t *units,
	size_t length,
	struct vm_string **result)
{
	vm_value made;
	size_t mark;
	int status;

	/* The units are copied to the string, which is pinned while it is made. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &made);
	status = vm_value_from_units(realm, units, length, &made);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the caller has the string. */
	*result = (struct vm_string *)(void *)vm_value_as_cell(made);
	return 0;
}
#endif

#endif
