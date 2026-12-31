/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Error objects: Error and the native errors (TypeError, RangeError,
 * ReferenceError, SyntaxError, EvalError, URIError), their prototypes,
 * Error.prototype.toString, and %ThrowTypeError% (the accessor of strict
 * code's arguments.callee).
 *
 * Every error constructor runs the same native code; the function's data
 * says which kind it makes.  The engine's own errors (vm_throw_error) are
 * made from the same prototypes once they are installed.
 *
 * An error keeps the call stack it was made in (vm_error_capture) and tells
 * it as the text of its own stack property (an accessor that every error
 * shares the getter and setter of, and that keeps a value assigned to it in
 * the error) the first time that is read, in the form of V8's: the error's
 * string, then a line "    at NAME (URL:LINE:COLUMN)" for each frame.
 * Error.captureStackTrace gives any object a plain stack property, and
 * Error.stackTraceLimit says how many frames an error keeps.
 */

#include "js/builtin.h"
#include "js/regexp.h"
#include "js/unicode-props.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * The names of the error kinds, in the order of enum vm_error_kind.  The
 * table is constant for the life of the program.
 */
static const char *const error_names[] = {
	"Error", "TypeError", "RangeError", "ReferenceError", "SyntaxError", "EvalError", "URIError",
	"CompileError", "LinkError", "RuntimeError"
};

static int error_create(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int error_to_string(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int error_header(struct vm_realm *realm, vm_value target, vm_value original, vm_value *result);
static int error_throw_type_error(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int error_install_kind(struct vm_realm *realm, struct vm_object *holder, int kind, struct vm_function *base, struct vm_function **constructor);
static int error_throw_type_error_make(struct vm_realm *realm);
static int error_stack_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int error_stack_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int error_capture_stack_trace(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int error_is_error(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int error_stack_format(struct vm_realm *realm, vm_value target, const struct vm_stack_trace *trace, struct vm_string **text);
static int error_stack_string(struct wb_units *out, const struct vm_string *string);
static int error_stack_ascii(struct wb_units *out, const char *text);
static int error_stack_frame(struct vm_realm *realm, struct wb_units *out, const struct vm_stack_frame *frame);
static int error_stack_define(struct vm_realm *realm, vm_value target, vm_value value, int *done);

/*
 * Installs Error, the native errors and %ThrowTypeError%.
 */
int
js_builtin_install_error(
	struct vm_realm *realm)
{
	vm_value base;
	struct vm_function *constructor;
	vm_value prototype;
	struct vm_function *stack_getter;
	struct vm_function *stack_setter;
	struct vm_property property;
	vm_value empty;
	vm_value key;
	int is_object;
	int found;
	int kind;
	struct vm_function *made;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &base);
	vm_pin_local(realm->heap, &empty);
	vm_pin_local(realm->heap, &prototype);

	/* Error.prototype: its name, an empty message and toString. */
	prototype = vm_value_cell(vm_object_create(realm->heap, realm->object_prototype));
	if (prototype == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	realm->intrinsics[VM_INTRINSIC_ERROR_PROTOTYPE] = vm_object_of(prototype);
	error = js_builtin_string(realm, "", &empty);
	if (error == 0)
		error = js_builtin_value(realm, vm_object_of(prototype), "message", empty, JS_BUILTIN_METHOD);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(prototype), "toString", 0, error_to_string);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Error.prototype.toString, which tells an object a key of an access to undefined or null names as an error. */
	key = vm_common_key_get(realm->heap, VM_COMMON_KEY_TO_STRING);
	found = vm_object_get_own_ordinary(vm_object_of(prototype), key, &property);
	is_object = 0;
	if (found > 0)
		is_object = vm_value_is_object(*property.value);
	if (is_object)
		realm->intrinsics[VM_INTRINSIC_ERROR_TO_STRING] = vm_object_of(*property.value);

	/* Error itself (its data says the kind), and its prototype's name. */
	error = error_install_kind(realm, realm->global, VM_ERROR_PLAIN, NULL, &made);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	base = vm_value_cell(made);

	/* Error is what the stack limit is read from, and where captureStackTrace is. */
	realm->intrinsics[VM_INTRINSIC_ERROR] = vm_object_of(base);
	error = js_builtin_value(realm, vm_object_of(base), "stackTraceLimit", vm_value_int32(10), VM_PROPERTY_DEFAULT);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(base), "captureStackTrace", 2, error_capture_stack_trace);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(base), "isError", 1, error_is_error);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The getter and setter every error's own stack accessor is made of (Error.prototype has no stack). */
	error = js_builtin_function(realm, "", 0, error_stack_get, NULL, &stack_getter);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	realm->intrinsics[VM_INTRINSIC_ERROR_STACK_GETTER] = &stack_getter->object;
	error = js_builtin_function(realm, "", 1, error_stack_set, NULL, &stack_setter);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	realm->intrinsics[VM_INTRINSIC_ERROR_STACK_SETTER] = &stack_setter->object;

	/* The native errors, each a child of Error. */
	for (kind = VM_ERROR_TYPE; kind <= VM_ERROR_URI; kind++) {
		error = error_install_kind(realm, realm->global, kind, vm_function_of(base), &constructor);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
	}

	/* %ThrowTypeError%. */
	error = error_throw_type_error_make(realm);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the errors are installed. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Installs the errors of WebAssembly (CompileError, LinkError and
 * RuntimeError) on holder, the WebAssembly object of the realm: each is made
 * as a native error is, a child of Error, and its prototype is the realm's
 * intrinsic of the kind.  holder is read after calls that may collect, so it
 * is kept in a slot here.  0, or an errno value.
 */
int
js_builtin_install_wasm_errors(
	struct vm_realm *realm,
	struct vm_object *holder)
{
	struct vm_function *constructor;
	vm_value holder_value;
	vm_value base;
	size_t mark;
	int kind;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	holder_value = vm_value_cell(holder);
	vm_pin_argument(realm->heap, &holder_value);
	vm_pin_local(realm->heap, &base);

	/* Error itself, which every error inherits from. */
	base = vm_value_cell(realm->intrinsics[VM_INTRINSIC_ERROR]);

	/* The three kinds, each on the holder. */
	for (kind = VM_ERROR_WASM_COMPILE; kind <= VM_ERROR_WASM_RUNTIME; kind++) {
		error = error_install_kind(realm, vm_object_of(holder_value), kind, vm_function_of(base), &constructor);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
	}

	/* Succeeded: the holder has the errors. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Makes one error kind's prototype (a child of Error.prototype for a native error) and constructor. */
static int
error_install_kind(
	struct vm_realm *realm,
	struct vm_object *holder,
	int kind,
	struct vm_function *base,
	struct vm_function **made)
{
	struct vm_function *constructor;
	vm_value holder_value;
	vm_value prototype;
	vm_value name;
	vm_value empty;
	vm_value base_value;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	base_value = vm_value_cell(base);
	vm_pin_argument(realm->heap, &base_value);
	holder_value = vm_value_cell(holder);
	vm_pin_argument(realm->heap, &holder_value);
	vm_pin_local(realm->heap, &empty);
	vm_pin_local(realm->heap, &name);
	vm_pin_local(realm->heap, &prototype);

	/* The prototype: Error.prototype itself, or a new child of it with an empty message. */
	prototype = vm_value_cell(realm->intrinsics[VM_INTRINSIC_ERROR_PROTOTYPE]);
	if (kind != VM_ERROR_PLAIN) {
		prototype = vm_value_cell(vm_object_create(realm->heap, realm->intrinsics[VM_INTRINSIC_ERROR_PROTOTYPE]));
		if (prototype == VM_VALUE_EMPTY)
			return vm_pin_return(realm->heap, mark, ENOMEM);
		realm->intrinsics[VM_INTRINSIC_ERROR_PROTOTYPE + kind] = vm_object_of(prototype);
		error = js_builtin_string(realm, "", &empty);
		if (error == 0)
			error = js_builtin_value(realm, vm_object_of(prototype), "message", empty, JS_BUILTIN_METHOD);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
	}

	/* The prototype's name. */
	error = js_builtin_string(realm, error_names[kind], &name);
	if (error == 0)
		error = js_builtin_value(realm, vm_object_of(prototype), "name", name, JS_BUILTIN_METHOD);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The constructor (called or constructed alike), which knows its kind from its data. */
	error = js_builtin_constructor_on(realm, vm_object_of(holder_value), error_names[kind], 1, error_create, error_create, vm_object_of(prototype), &constructor);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	constructor->data = vm_value_int32(kind);

	/* A native error's constructor inherits from Error. */
	if (base_value != VM_VALUE_EMPTY) {
		vm_object_put_prototype(realm->heap, &vm_function_now(constructor)->object, vm_object_of(base_value));
	}

	/* Succeeded: the kind is installed. */
	*made = vm_function_now(constructor);
	return vm_pin_return(realm->heap, mark, 0);
}

/* Makes an error of the constructor's kind (Error(message, options), with or without new). */
static int
error_create(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_function *constructor;
	struct vm_object *prototype;
	struct vm_string *empty;
	vm_value made;
	vm_value message;
	vm_value new_target;
	vm_value message_value;
	vm_value options;
	vm_value key;
	vm_value cause;
	vm_value has_cause;
	int kind;
	int is_object;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &cause);
	vm_pin_local(realm->heap, &has_cause);
	vm_pin_local(realm->heap, &made);
	vm_pin_local(realm->heap, &message);
	vm_pin_local(realm->heap, &new_target);
	vm_pin_local(realm->heap, &options);

	/* The constructor and new.target (the constructor itself when called without new). */
	constructor = js_builtin_callee(realm);
	kind = vm_value_as_int32(constructor->data);
	new_target = realm->new_target;
	if (new_target == VM_VALUE_UNDEFINED)
		new_target = vm_value_cell(constructor);

	/* The object, from new.target's prototype. */
	status = vm_construct_prototype(realm, new_target, realm->intrinsics[VM_INTRINSIC_ERROR_PROTOTYPE + kind], &prototype);
	if (status != 0)
		return status;
	made = vm_value_cell(vm_object_create(realm->heap, prototype));
	if (made == VM_VALUE_EMPTY)
		return ENOMEM;
	vm_object_of(made)->kind = VM_KIND_ERROR;

	/* Its own stack property, which tells the call stack when read (before the message, as V8 orders them). */
	status = vm_error_stack_define(realm, vm_object_of(made));
	if (status != 0)
		return status;

	/* The message, when given (without one the stack is headed by the name alone, whatever message is set later). */
	message_value = js_argument(args, count, 0);
	if (message_value != VM_VALUE_UNDEFINED) {
		status = vm_value_to_string(realm, args[0], &message);
		if (status != 0)
			return status;
		status = js_builtin_value(realm, vm_object_of(made), "message", message, JS_BUILTIN_METHOD);
		if (status != 0)
			return status;
	} else {
		empty = vm_atom_from_ascii(realm->heap, "");
		if (empty == NULL)
			return ENOMEM;
		message = vm_value_cell(empty);
	}

	/* The cause, when the options have one. */
	options = js_argument(args, count, 1);
	is_object = vm_value_is_object(options);
	if (is_object) {
		key = vm_key_from_ascii(realm->heap, "cause");
		if (key == VM_VALUE_EMPTY)
			return ENOMEM;
		status = vm_in(realm, key, options, &has_cause);
		if (status != 0)
			return status;
		if (has_cause == VM_VALUE_TRUE) {
			status = vm_get(realm, options, key, &cause);
			if (status != 0)
				return status;
			status = js_builtin_value(realm, vm_object_of(made), "cause", cause, JS_BUILTIN_METHOD);
			if (status != 0)
				return status;
		}
	}

	/* The call stack it was made in, which its stack property tells when read. */
	status = vm_error_capture(realm, vm_object_of(made), new_target, message);
	if (status != 0)
		return status;

	/* Succeeded: the error. */
	*result = made;
	return 0;
}

/* Writes an error as "Name: message" (Error.prototype.toString). */
static int
error_to_string(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int is_object;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only an object has a name and a message. */
	is_object = vm_value_is_object(this_value);
	if (!is_object) {
		status = vm_throw_type_error(realm, "Error.prototype.toString called on a non-object");
		return status;
	}

	/* Its name and its message as they are now. */
	status = error_header(realm, this_value, VM_VALUE_EMPTY, result);
	return status;
}

/*
 * Writes an object as "Name: message", as Error.prototype.toString does: the
 * name it has now, and the message it was made with when original is not
 * VM_VALUE_EMPTY (an error's call stack is headed so, as V8 heads it), else
 * the one it has now.  A getter of either may run, and may throw.
 */
static int
error_header(
	struct vm_realm *realm,
	vm_value target,
	vm_value original,
	vm_value *result)
{
	vm_value name;
	vm_value message;
	vm_value separator;
	vm_value joined;
	vm_value key;
	vm_value value;
	size_t name_length;
	size_t message_length;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &joined);
	vm_pin_local(realm->heap, &message);
	vm_pin_local(realm->heap, &name);
	vm_pin_argument(realm->heap, &original);
	vm_pin_local(realm->heap, &separator);
	vm_pin_argument(realm->heap, &target);
	vm_pin_local(realm->heap, &value);

	/* The name ("Error" when undefined). */
	key = vm_common_key_get(realm->heap, VM_COMMON_KEY_NAME);
	status = vm_get(realm, target, key, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (value == VM_VALUE_UNDEFINED) {
		status = js_builtin_string(realm, "Error", &value);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* As a string. */
	status = vm_value_to_string(realm, value, &name);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The message it was made with, else the one it has ("" when undefined), as a string. */
	message = original;
	if (message == VM_VALUE_EMPTY) {
		key = vm_key_from_ascii(realm->heap, "message");
		if (key == VM_VALUE_EMPTY)
			return vm_pin_return(realm->heap, mark, ENOMEM);
		status = vm_get(realm, target, key, &value);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		if (value == VM_VALUE_UNDEFINED) {
			status = js_builtin_string(realm, "", &value);
			if (status != 0)
				return vm_pin_return(realm->heap, mark, status);
		}
		status = vm_value_to_string(realm, value, &message);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* An empty name gives the message; an empty message the name. */
	name_length = vm_text_length(vm_text_of(name));
	if (name_length == 0) {
		*result = message;
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* An empty message gives the name. */
	message_length = vm_text_length(vm_text_of(message));
	if (message_length == 0) {
		*result = name;
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* Otherwise both with ": " between them. */
	status = vm_string_new_utf8(realm->heap, ": ", 2, &separator);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = vm_value_concat(realm, name, separator, &joined);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = vm_value_concat(realm, joined, message, &joined);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the text. */
	*result = joined;
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * The getter of an error's own stack property: the text of the call stack
 * the error was made in, written when it is first read, so the error's name
 * and message at that time head it; or the value assigned to the property.
 * An object that is not an error made by the engine has none (undefined).
 */
static int
error_stack_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value trace;
	struct vm_object *object;
	struct vm_string *text;
	int is_object;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only an error has a stack. */
	*result = VM_VALUE_UNDEFINED;
	is_object = vm_value_is_object(this_value);
	if (!is_object)
		return 0;
	object = vm_object_of(this_value);
	if (object->kind != VM_KIND_ERROR)
		return 0;

	/* An error that kept no call stack has none. */
	if (object->internal == VM_VALUE_EMPTY)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &trace);

	/* A value assigned to the property is what it tells. */
	if (!vm_value_is_cell(object->internal) ||
	    vm_value_as_cell(object->internal)->type != &vm_stack_trace_type) {
		*result = object->internal;
		return 0;
	}
	trace = object->internal;

	/* The text, written the first time; the frames are no longer kept after it. */
	if (vm_stack_trace_of(trace)->text == VM_VALUE_EMPTY) {
		status = error_stack_format(realm, this_value, vm_stack_trace_of(trace), &text);
		if (status != 0)
			return status;
		vm_write(realm->heap, vm_stack_trace_of(trace), &vm_stack_trace_of(trace)->text, vm_value_cell(text));
		vm_stack_trace_of(trace)->count = 0;
	}

	/* Succeeded: the text. */
	*result = vm_stack_trace_of(trace)->text;
	return 0;
}

/* The setter of an error's own stack property: the assigned value replaces the call stack the error kept; any other object is left as it is. */
static int
error_stack_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_object *object;
	int is_object;

	/* Only an error keeps the value. */
	*result = VM_VALUE_UNDEFINED;
	is_object = vm_value_is_object(this_value);
	if (!is_object)
		return 0;
	object = vm_object_of(this_value);
	if (object->kind != VM_KIND_ERROR)
		return 0;
	object->internal = js_argument(args, count, 0);
	vm_heap_barrier_value(realm->heap, &object->cell, object->internal);

	/* Succeeded: the value is kept. */
	return 0;
}

/* Gives an object an own stack data property that is writable and configurable, not enumerable. */
static int
error_stack_define(
	struct vm_realm *realm,
	vm_value target,
	vm_value value,
	int *done)
{
	struct vm_descriptor descriptor;
	vm_value key;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &descriptor.value);

	/* The key and the descriptor of a plain data property. */
	key = vm_key_from_ascii(realm->heap, "stack");
	if (key == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.has = VM_HAS_VALUE | VM_HAS_WRITABLE | VM_HAS_ENUMERABLE | VM_HAS_CONFIGURABLE;
	descriptor.attributes = VM_PROPERTY_WRITABLE | VM_PROPERTY_CONFIGURABLE;
	descriptor.value = value;

	/* The definition, which an object may refuse. */
	status = vm_define_own_property(realm, vm_object_of(target), key, &descriptor, done);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the property is defined unless *done says the object refused. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Error.captureStackTrace(target, skipUntil): gives the object a stack property of the call stack here, without the frames up to the function skipUntil. */
static int
error_capture_stack_trace(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_stack_trace *trace;
	struct vm_stack_trace *made;
	struct vm_object *object;
	struct vm_string *text;
	struct vm_cell *cell;
	vm_value target;
	vm_value skip;
	uint32_t limit;
	unsigned how;
	int callable;
	int kept;
	int is_object;
	int is_cell;
	int done;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &target);

	/* Only an object can have the property. */
	*result = VM_VALUE_UNDEFINED;
	target = js_argument(args, count, 0);
	is_object = vm_value_is_object(target);
	if (!is_object) {
		status = vm_throw_type_error(realm, "Invalid argument");
		return status;
	}

	/* The frames up to the function given are left out; without one, this function's own frame is. */
	skip = js_argument(args, count, 1);
	how = 0U;
	callable = vm_value_is_callable(skip);
	if (!callable) {
		skip = realm->callee;
		how = VM_STACK_SKIP_SOFT;
	}

	/* The call stack here, and its text at once (the object's name and message are the ones it has now). */
	status = vm_stack_limit(realm, &limit, &kept);
	if (status != 0)
		return status;

	/* A limit that is no number gives the property, undefined. */
	text = NULL;
	if (kept) {
		status = vm_stack_capture(realm, limit, skip, how, &trace);
		if (status != 0)
			return status;

		/* An error keeps the message it was made with, which heads the text (as V8 heads it). */
		object = vm_object_of(target);
		is_cell = 0;
		if (object->kind == VM_KIND_ERROR)
			is_cell = vm_value_is_cell(object->internal);
		if (is_cell) {
			cell = vm_value_as_cell(object->internal);
			if (cell->type == &vm_stack_trace_type) {
				made = (struct vm_stack_trace *)cell;
				vm_write(realm->heap, trace, &trace->message, made->message);
			}
		}
		status = error_stack_format(realm, target, trace, &text);
		if (status != 0)
			return status;
	}

	/* The property; an object that cannot take it is a TypeError. */
	status = error_stack_define(realm, target, text != NULL ? vm_value_cell(text) : VM_VALUE_UNDEFINED, &done);
	if (status != 0)
		return status;
	if (!done) {
		status = vm_throw_type_error(realm, "Cannot define property stack, object is not extensible");
		return status;
	}

	/* Succeeded: the object has its stack. */
	return 0;
}

/* Appends a string's units to the text of a call stack: the RangeError of a text too long. */
static int
error_stack_string(
	struct wb_units *out,
	const struct vm_string *string)
{
	int status;

	/* No string has as many units as this text would have. */
	if (string->length > VM_STRING_LENGTH_MAX - out->length)
		return EOVERFLOW;
	status = vm_string_append_units(string, out);
	return status;
}

/* Appends ASCII text to the text of a call stack: EOVERFLOW for a text too long. */
static int
error_stack_ascii(
	struct wb_units *out,
	const char *text)
{
	size_t index;
	size_t length;
	uint16_t unit;
	int status;

	/* No string has as many units as this text would have. */
	length = strlen(text);
	if (length > VM_STRING_LENGTH_MAX - out->length)
		return EOVERFLOW;

	/* Each byte is one unit. */
	for (index = 0; index < length; index++) {
		unit = (uint16_t)(unsigned char)text[index];
		status = wb_units_append(out, &unit, 1);
		if (status != 0)
			return status;
	}

	/* Succeeded: the text. */
	return 0;
}

/* Writes the text of a call stack: the error string of the target, then a line for each frame. */
static int
error_stack_format(
	struct vm_realm *realm,
	vm_value target,
	const struct vm_stack_trace *trace,
	struct vm_string **text)
{
	struct wb_units out;
	vm_value header;
	uint32_t index;
	vm_value trace_value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &header);
	trace_value = vm_value_cell(trace);
	vm_pin_argument(realm->heap, &trace_value);

	/* The first line is what Error.prototype.toString says of the target, with the message an error was made with (it may throw). */
	status = error_header(realm, target, vm_stack_trace_of(trace_value)->message, &header);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* A getter of the name or the message may have read the stack, which wrote it: that text stands. */
	if (vm_stack_trace_of(trace_value)->text != VM_VALUE_EMPTY) {
		*text = (struct vm_string *)vm_value_as_cell(vm_stack_trace_of(trace_value)->text);
		return vm_pin_return(realm->heap, mark, 0);
	}
	wb_units_init(&out);
	status = error_stack_string(&out, (const struct vm_string *)vm_value_as_cell(header));

	/* A line for each frame, the innermost first. */
	for (index = 0; status == 0 && index < vm_stack_trace_of(trace_value)->count; index++)
		status = error_stack_frame(realm, &out, &vm_stack_trace_of(trace_value)->frames[index]);

	/* A text too long is thrown here, where nothing of the frames is read any more. */
	if (status == EOVERFLOW)
		status = vm_throw_string_length(realm);

	/* The text as a string. */
	if (status == 0)
		status = vm_units_string(realm, out.data, out.length, text);
	wb_units_release(&out);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the text. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * A name in the text of a frame: a string, or ASCII text when the string is
 * NULL; empty when both are NULL.
 */
struct error_name {
	const struct vm_string *string;
	const char *ascii;
};

/* The most objects of a prototype chain the names of a frame are looked for in. */
#define ERROR_CHAIN_MAX	64U

/* The most eval origins one inside another that a frame's text names. */
#define ERROR_ORIGIN_MAX	16U

/* Reports the length of a name in units. */
static uint32_t
error_name_length(
	const struct error_name *name)
{
	/* A string, else the text. */
	if (name->string != NULL)
		return name->string->length;
	if (name->ascii != NULL)
		return (uint32_t)strlen(name->ascii);
	return 0;
}

/* Reports one unit of a name. */
static uint16_t
error_name_at(
	const struct error_name *name,
	uint32_t index)
{
	/* A string, else the text. */
	if (name->string != NULL)
		return vm_string_at(name->string, index);
	return (uint16_t)(unsigned char)name->ascii[index];
}

/* Tells whether a name begins with another (V8: the function's name starts with the type's). */
static int
error_name_starts(
	const struct error_name *name,
	const struct error_name *prefix)
{
	uint32_t length;
	uint32_t name_length;
	uint32_t index;
	uint16_t unit;
	uint16_t expected;

	/* Each unit of the prefix. */
	length = error_name_length(prefix);
	name_length = error_name_length(name);
	if (length > name_length)
		return 0;
	for (index = 0; index < length; index++) {
		unit = error_name_at(name, index);
		expected = error_name_at(prefix, index);
		if (unit != expected)
			return 0;
	}

	/* Succeeded: it begins so. */
	return 1;
}

/* Tells whether a function's name is the method's, or ends with "." and the method's (then no "[as ...]" follows). */
static int
error_name_ends_method(
	const struct error_name *name,
	const struct error_name *method)
{
	uint32_t length;
	uint32_t method_length;
	uint32_t index;

	/* The same name. */
	length = error_name_length(name);
	method_length = error_name_length(method);
	if (length < method_length)
		return 0;
	for (index = 0; index < method_length; index++) {
		if (error_name_at(name, length - method_length + index) != error_name_at(method, index))
			return 0;
	}
	if (length == method_length)
		return 1;

	/* Else a dot before it. */
	return error_name_at(name, length - method_length - 1U) == '.';
}

/* Tells whether two names are the same. */
static int
error_name_equal(
	const struct error_name *name,
	const struct error_name *other)
{
	int starts;

	/* The same length, and the same units. */
	if (error_name_length(name) != error_name_length(other))
		return 0;
	starts = error_name_starts(name, other);
	return starts;
}

/*
 * Tells whether a name is a word, as V8 tests a function's name before it
 * puts the type before it (String::IsIdentifier): unit by unit, the first
 * ID_Start, $, _ or a backslash, each other ID_Continue, $, _, a backslash
 * or a zero-width joiner or non-joiner.  A surrogate is neither, and a
 * backslash counts whatever follows it: V8 leaves "obj.g", "a b" or a name
 * with an emoji as they are, and puts the type before a name with a
 * backslash in it, an escape or not.
 */
static int
error_name_is_word(
	const struct error_name *name)
{
	const struct js_property *start;
	const struct js_property *part;
	uint32_t length;
	uint32_t index;
	uint16_t unit;
	int has;

	/* An empty name is none. */
	length = error_name_length(name);
	if (length == 0U)
		return 0;

	/* Each unit: ASCII's letters, $, _ and the backslash, a digit or a joiner after the first, or a unit of the set past ASCII. */
	start = NULL;
	part = NULL;
	for (index = 0; index < length; index++) {
		unit = error_name_at(name, index);
		if ((unit >= 'a' && unit <= 'z') || (unit >= 'A' && unit <= 'Z') || unit == '$' || unit == '_' || unit == '\\')
			continue;
		if (index != 0U && ((unit >= '0' && unit <= '9') || unit == 0x200CU || unit == 0x200DU))
			continue;
		if (unit < 0x80U)
			return 0;
		if (index == 0U) {
			start = js_unicode_property(JS_PROPERTY_BINARY, "ID_Start");
			has = start != NULL && js_unicode_property_has(start, unit);
		} else {
			if (part == NULL)
				part = js_unicode_property(JS_PROPERTY_BINARY, "ID_Continue");
			has = part != NULL && js_unicode_property_has(part, unit);
		}
		if (!has)
			return 0;
	}

	/* Succeeded: a word. */
	return 1;
}

/* Tells whether a name begins with ASCII text. */
static int
error_name_starts_ascii(
	const struct error_name *name,
	const char *text)
{
	struct error_name prefix;

	/* The text as a name. */
	prefix.string = NULL;
	prefix.ascii = text;
	return error_name_starts(name, &prefix);
}

/* Appends a name to the text of a call stack. */
static int
error_name_append(
	struct wb_units *out,
	const struct error_name *name)
{
	int status;

	/* A string, else the text. */
	status = 0;
	if (name->string != NULL)
		status = error_stack_string(out, name->string);
	else if (name->ascii != NULL)
		status = error_stack_ascii(out, name->ascii);
	return status;
}

/*
 * Finds the name an object is shown with as the receiver of a method (V8's
 * constructor name): a generator object's function's name, its
 * Symbol.toStringTag when that is a string data property, else the name of
 * its constructor property's function, else Object.  Nothing is run: only
 * data properties are read.
 */
static void
error_constructor_name(
	struct vm_realm *realm,
	struct vm_object *object,
	struct error_name *name)
{
	struct vm_property property;
	struct vm_function *generator;
	struct vm_object *holder;
	struct vm_string *found;
	struct vm_string *tag;
	struct vm_cell *cell;
	vm_value tag_key;
	vm_value constructor_key;
	unsigned depth;
	int is_string;
	int is_callable;
	int has;

	/* A generator object: its function's name (V8: the constructor of its map, the generator function). */
	name->string = NULL;
	name->ascii = "Object";
	generator = vm_generator_function(object);
	if (generator != NULL) {
		found = vm_function_debug_name(realm->heap, generator);
		if (found != NULL) {
			name->string = found;
			return;
		}
	}

	/* Its tag, from the nearest object of the chain that has one (a proxy ends the search, and the name is Object). */
	tag_key = vm_symbol_key(realm, VM_SYMBOL_TO_STRING_TAG);
	constructor_key = vm_common_key_get(realm->heap, VM_COMMON_KEY_CONSTRUCTOR);
	holder = object;
	depth = 0;
	while (holder != NULL && depth < ERROR_CHAIN_MAX) {
		if (holder->kind == VM_KIND_PROXY)
			return;
		has = vm_object_get_own_ordinary(holder, tag_key, &property);
		if (has > 0) {
			/* A string that is not empty names it; anything else gives the constructor's name. */
			is_string = 0;
			if ((property.attributes & VM_PROPERTY_ACCESSOR) == 0U)
				is_string = vm_value_is_string(*property.value);
			if (!is_string)
				break;
			tag = (struct vm_string *)vm_value_as_cell(*property.value);
			if (tag->length != 0U) {
				name->string = tag;
				return;
			}
			break;
		}
		holder = vm_object_prototype(holder);
		depth++;
	}

	/* Else its constructor's name, from the nearest object of the chain that has a constructor. */
	holder = object;
	depth = 0;
	while (holder != NULL && depth < ERROR_CHAIN_MAX) {
		if (holder->kind == VM_KIND_PROXY)
			return;
		has = vm_object_get_own_ordinary(holder, constructor_key, &property);
		if (has > 0)
			break;
		holder = vm_object_prototype(holder);
		depth++;
	}
	if (holder == NULL || depth >= ERROR_CHAIN_MAX)
		return;

	/* Only a data property that is a function of the engine names it. */
	if ((property.attributes & VM_PROPERTY_ACCESSOR) != 0U)
		return;
	is_callable = vm_value_is_callable(*property.value);
	if (!is_callable)
		return;
	cell = vm_value_as_cell(*property.value);
	if (cell->type != &vm_function_type)
		return;
	found = vm_function_debug_name(realm->heap, vm_function_of(vm_value_cell(cell)));
	if (found != NULL)
		name->string = found;
}

/*
 * Finds the object a method call's receiver is looked at as (a primitive's
 * prototype) and the name of its type (V8's GetTypeName): a function's own
 * name, a primitive's wrapper's, else the constructor name.
 */
static struct vm_object *
error_type_name(
	struct vm_realm *realm,
	vm_value receiver,
	struct error_name *name)
{
	struct vm_object *object;
	struct vm_cell *cell;
	struct vm_string *found;
	int intrinsic;

	/* A primitive: its wrapper's name, and its prototype. */
	name->string = NULL;
	name->ascii = NULL;
	intrinsic = -1;
	if (vm_value_is_number(receiver)) {
		name->ascii = "Number";
		intrinsic = VM_INTRINSIC_NUMBER_PROTOTYPE;
	} else if (vm_value_is_boolean(receiver)) {
		name->ascii = "Boolean";
		intrinsic = VM_INTRINSIC_BOOLEAN_PROTOTYPE;
	} else if (vm_value_is_string(receiver)) {
		name->ascii = "String";
		intrinsic = VM_INTRINSIC_STRING_PROTOTYPE;
	} else if (vm_value_is_cell(receiver)) {
		cell = vm_value_as_cell(receiver);
		if (cell->type == &vm_symbol_type) {
			name->ascii = "Symbol";
			intrinsic = VM_INTRINSIC_SYMBOL_PROTOTYPE;
		} else if (cell->type == &vm_bigint_type) {
			name->ascii = "BigInt";
			intrinsic = VM_INTRINSIC_BIGINT_PROTOTYPE;
		}
	}
	if (name->ascii != NULL)
		return realm->intrinsics[intrinsic];
	if (!vm_value_is_object(receiver))
		return NULL;

	/* A function: its own name, when it has one. */
	object = vm_object_of(receiver);
	if (object->cell.type == &vm_function_type) {
		found = vm_function_debug_name(realm->heap, (struct vm_function *)object);
		if (found != NULL) {
			name->string = found;
			return object;
		}
	}

	/* An object: its constructor name. */
	error_constructor_name(realm, object, name);
	return object;
}

/* Tells whether a property's value is the function (a data property's value, or an accessor's getter or setter). */
static int
error_property_is(
	const vm_value *value,
	uint32_t attributes,
	vm_value function)
{
	const struct vm_accessor *accessor;

	/* A data property's value. */
	if ((attributes & VM_PROPERTY_ACCESSOR) == 0U)
		return vm_same_object(*value, function);

	/* An accessor's functions. */
	if (!vm_value_is_cell(*value))
		return 0;
	accessor = (const struct vm_accessor *)vm_value_as_cell(*value);
	return vm_same_object(accessor->getter, function) || vm_same_object(accessor->setter, function);
}

/* Tells whether a key is a string of the units of a name from an index on. */
static int
error_key_is(
	vm_value key,
	const struct vm_string *name,
	uint32_t first)
{
	const struct vm_string *string;
	uint32_t index;

	/* A string key of the same length and units. */
	if (!vm_value_is_string(key))
		return 0;
	string = (const struct vm_string *)vm_value_as_cell(key);
	if (string->length != name->length - first)
		return 0;
	for (index = 0; index < string->length; index++) {
		if (vm_string_at(string, index) != vm_string_at(name, first + index))
			return 0;
	}

	/* Succeeded: the same. */
	return 1;
}

/* The most own keys of one object error_method_name reads without allocating (more take one allocation, kept for the rest of the chain). */
#define ERROR_KEYS_LOCAL	32U

/*
 * Finds the name of the property a method call reached the function by (V8's
 * GetMethodName): the function's own name ("get " and "set " left off) when
 * the nearest object of the receiver's chain with that key holds the
 * function there, else the one enumerable string key of the chain's own
 * properties that holds it (none when two do).  Nothing is allocated in the
 * heap, nor run; an object with many keys takes one allocation of memory.
 */
static void
error_method_name(
	struct vm_object *object,
	vm_value function,
	const struct vm_string *own,
	struct error_name *name)
{
	vm_value local_keys[ERROR_KEYS_LOCAL];
	uint32_t local_slots[ERROR_KEYS_LOCAL];
	uint32_t local_attributes[ERROR_KEYS_LOCAL];
	struct vm_object *holder;
	const struct vm_string *found;
	unsigned char *block;
	vm_value *keys;
	uint32_t *slots;
	uint32_t *attributes;
	uint32_t capacity;
	uint32_t count;
	uint32_t index;
	uint32_t first;
	unsigned depth;
	int looking;
	int seen;
	int is_key;
	int holds;

	/* The part of the own name that is a key: "get " and "set " are left off. */
	name->string = NULL;
	name->ascii = NULL;
	first = 0;
	looking = 0;
	if (own != NULL) {
		looking = 1;
		if (own->length > 4U &&
		    (vm_string_at(own, 0) == 'g' || vm_string_at(own, 0) == 's') &&
		    vm_string_at(own, 1) == 'e' && vm_string_at(own, 2) == 't' && vm_string_at(own, 3) == ' ')
			first = 4;
	}

	/* Each object of the chain, its own keys (in the order they were added), read into the local arrays or the one allocation. */
	found = NULL;
	seen = 0;
	block = NULL;
	keys = local_keys;
	slots = local_slots;
	attributes = local_attributes;
	capacity = ERROR_KEYS_LOCAL;
	holder = object;
	if (holder != NULL)
		holder = vm_object_now(holder);
	depth = 0;
	while (holder != NULL && depth < ERROR_CHAIN_MAX && holder->kind != VM_KIND_PROXY) {
		count = vm_shape_count(holder->shape);
		if (count > capacity) {
			/* More keys than there is room for: one allocation for the three arrays. */
			free(block);
			block = malloc((size_t)count * (sizeof(*keys) + sizeof(*slots) + sizeof(*attributes)));
			if (block == NULL)
				return;
			keys = (vm_value *)(void *)block;
			slots = (uint32_t *)(void *)(block + (size_t)count * sizeof(*keys));
			attributes = slots + count;
			capacity = count;
		}
		if (count != 0U)
			vm_shape_keys(holder->shape, keys, slots, attributes);
		for (index = 0; index < count; index++) {
			/* The own name: the nearest object that has the key decides. */
			if (looking) {
				is_key = error_key_is(keys[index], own, first);
				if (is_key) {
					looking = 0;
					holds = error_property_is(vm_object_slot(holder, slots[index]), attributes[index], function);
					if (holds) {
						name->string = (const struct vm_string *)vm_value_as_cell(keys[index]);
						free(block);
						return;
					}
				}
			}

			/* An enumerable string key that holds the function; a second one leaves none. */
			if ((attributes[index] & VM_PROPERTY_ENUMERABLE) == 0U)
				continue;
			is_key = vm_value_is_string(keys[index]);
			if (!is_key)
				continue;
			holds = error_property_is(vm_object_slot(holder, slots[index]), attributes[index], function);
			if (!holds)
				continue;
			if (found != NULL)
				seen = 2;
			found = (const struct vm_string *)vm_value_as_cell(keys[index]);
		}
		holder = vm_object_prototype(holder);
		depth++;
	}
	free(block);

	/* The one key, unless the own name was found later in the chain. */
	if (seen != 2)
		name->string = found;
}

/*
 * Writes where code made at run time was made (V8's eval origin): "eval at
 * NAME" and, when a script made it, the place in parentheses: the URL and
 * the position of the call, or the origin of the code made at run time that
 * made it.
 */
static int
error_stack_origin(
	struct wb_units *out,
	const struct vm_script_source *script,
	unsigned depth)
{
	const struct vm_script_source *origin;
	char position[32];
	int status;

	/* The maker's name. */
	status = error_stack_ascii(out, "eval at ");
	if (status == 0) {
		if (script->origin_name != NULL)
			status = error_stack_string(out, script->origin_name);
		else
			status = error_stack_ascii(out, "<anonymous>");
	}

	/* The maker's place: in code made at run time, that code's origin; in a script, its URL and the call's position. */
	origin = vm_script_source_of(script->origin_source);
	if (status != 0 || origin == NULL)
		return status;
	status = error_stack_ascii(out, " (");
	if (status == 0) {
		if ((origin->flags & VM_SOURCE_DYNAMIC) != 0U && depth < ERROR_ORIGIN_MAX) {
			status = error_stack_origin(out, origin, depth + 1U);
		} else if ((origin->flags & VM_SOURCE_DYNAMIC) == 0U && origin->url != NULL) {
			status = error_stack_string(out, origin->url);
			if (status == 0 && script->origin_line != 0U) {
				snprintf(position, sizeof(position), ":%u:%u", (unsigned)script->origin_line, (unsigned)script->origin_column);
				status = error_stack_ascii(out, position);
			}
		} else {
			status = error_stack_ascii(out, "unknown source");
		}
	}
	if (status == 0)
		status = error_stack_ascii(out, ")");
	return status;
}

/*
 * Writes where a frame stands: the script's URL and the line and column in
 * it; code made at run time is "<anonymous>" after where it was made, and a
 * built-in's frame and code that no script made (the browser's own) are
 * "<anonymous>" without a position.
 */
static int
error_stack_location(
	struct wb_units *out,
	const struct vm_stack_frame *frame,
	const struct vm_script_source *script)
{
	char position[32];
	int status;

	/* A built-in's frame. */
	if ((frame->flags & VM_FRAME_NATIVE) != 0U || script == NULL)
		return error_stack_ascii(out, "<anonymous>");

	/* Code made at run time: where, then its own text. */
	status = 0;
	if ((script->flags & VM_SOURCE_DYNAMIC) != 0U) {
		status = error_stack_origin(out, script, 0);
		if (status == 0)
			status = error_stack_ascii(out, ", ");
	}

	/* The script's URL. */
	if (status == 0) {
		if (script->url != NULL && (script->flags & VM_SOURCE_DYNAMIC) == 0U)
			status = error_stack_string(out, script->url);
		else
			status = error_stack_ascii(out, "<anonymous>");
	}

	/* The position. */
	if (status == 0 && frame->line != 0U) {
		snprintf(position, sizeof(position), ":%u:%u", (unsigned)frame->line, (unsigned)frame->column);
		status = error_stack_ascii(out, position);
	}
	return status;
}

/*
 * Writes the name of a method call's frame (V8's): the receiver's type and
 * a dot before the function's name (unless the name begins with it), then
 * " [as KEY]" when the property it was reached by has another name; for an
 * anonymous function, the type and the property's name.
 */
static int
error_stack_method(
	struct vm_realm *realm,
	struct wb_units *out,
	const struct vm_stack_frame *frame,
	const struct error_name *function_name)
{
	struct error_name type;
	struct error_name method;
	const struct vm_function *function;
	const struct vm_string *own;
	const struct vm_cell *cell;
	struct vm_object *object;
	int is_cell;
	int word;
	int same;
	int status;

	/* The type, and the property (looked for by the function's own name, not one inferred from an assignment: V8 looks with the name its code has). */
	object = error_type_name(realm, frame->receiver, &type);
	own = NULL;
	if (frame->name != VM_VALUE_EMPTY)
		own = (const struct vm_string *)vm_value_as_cell(frame->name);
	function = NULL;
	is_cell = vm_value_is_cell(frame->function);
	if (is_cell) {
		cell = vm_value_as_cell(frame->function);
		if (cell->type == &vm_function_type)
			function = vm_function_of(vm_value_cell(cell));
	}
	if (own != NULL && function != NULL && function->code != NULL && own == function->code->inferred_name)
		own = NULL;
	error_method_name(object, frame->function, own, &method);

	/* A named function: the type before a word that is not the type, the name, and the property when it is another. */
	status = 0;
	if (error_name_length(function_name) != 0U) {
		word = 0;
		same = 1;
		if (error_name_length(&type) != 0U) {
			word = error_name_is_word(function_name);
			same = error_name_equal(function_name, &type);
		}
		if (word && !same) {
			status = error_name_append(out, &type);
			if (status == 0)
				status = error_stack_ascii(out, ".");
		}
		if (status == 0)
			status = error_name_append(out, function_name);
		if (status == 0 && error_name_length(&method) != 0U && !error_name_ends_method(function_name, &method)) {
			status = error_stack_ascii(out, " [as ");
			if (status == 0)
				status = error_name_append(out, &method);
			if (status == 0)
				status = error_stack_ascii(out, "]");
		}
		return status;
	}

	/* An anonymous one: the type and the property. */
	if (error_name_length(&type) != 0U) {
		status = error_name_append(out, &type);
		if (status == 0)
			status = error_stack_ascii(out, ".");
	}
	if (status == 0) {
		if (error_name_length(&method) != 0U)
			status = error_name_append(out, &method);
		else
			status = error_stack_ascii(out, "<anonymous>");
	}
	return status;
}

/*
 * Writes the line of one frame, in V8's form: "    at NAME (WHERE)", or
 * "    at WHERE" for an anonymous function that is not a method.  NAME is
 * "new NAME" for a construction, "TYPE.NAME [as KEY]" for a method call
 * (one whose this is not undefined, null or the global object), and "eval"
 * for the code an eval made (and the function the Function constructor
 * made).  A getter or setter is named only by its own name.
 */
static int
error_stack_frame(
	struct vm_realm *realm,
	struct wb_units *out,
	const struct vm_stack_frame *frame)
{
	const struct vm_script_source *script;
	struct error_name name;
	vm_value receiver;
	int method;
	int accessor;
	int eval_code;
	int status;

	/* The function's name: the code an eval made is "eval", and so is the Function constructor's function. */
	script = NULL;
	if ((frame->flags & VM_FRAME_NATIVE) == 0U)
		script = vm_script_source_of(frame->source);
	name.string = NULL;
	if (frame->name != VM_VALUE_EMPTY)
		name.string = (const struct vm_string *)vm_value_as_cell(frame->name);
	name.ascii = NULL;
	eval_code = 0;
	if (script != NULL && (script->flags & VM_SOURCE_DYNAMIC) != 0U) {
		if (name.string == NULL) {
			name.ascii = "eval";
			eval_code = 1;
		} else if ((script->flags & VM_SOURCE_FUNCTION) != 0U && vm_string_equal_ascii(name.string, "anonymous")) {
			name.string = NULL;
			name.ascii = "eval";
		}
	}

	/* A method call: a this that is not undefined, null or the global object (an eval's own code is never one). */
	receiver = frame->receiver;
	method = 0;
	if (!eval_code &&
	    (frame->flags & VM_FRAME_CONSTRUCT) == 0U &&
	    receiver != VM_VALUE_UNDEFINED &&
	    receiver != VM_VALUE_NULL &&
	    !vm_same_object(receiver, vm_value_cell(realm->shown)))
		method = 1;

	/* Nor is a getter's or a setter's, which is named "get NAME" or "set NAME". */
	if (method) {
		accessor = error_name_starts_ascii(&name, "get ");
		if (!accessor)
			accessor = error_name_starts_ascii(&name, "set ");
		if (accessor)
			method = 0;
	}

	/* The function. */
	status = error_stack_ascii(out, "\n    at ");
	if (status == 0 && (frame->flags & VM_FRAME_CONSTRUCT) != 0U) {
		status = error_stack_ascii(out, "new ");
		if (status == 0) {
			if (error_name_length(&name) != 0U)
				status = error_name_append(out, &name);
			else
				status = error_stack_ascii(out, "<anonymous>");
		}
	} else if (status == 0 && method) {
		status = error_stack_method(realm, out, frame, &name);
	} else if (status == 0 && error_name_length(&name) != 0U) {
		status = error_name_append(out, &name);
	} else if (status == 0) {
		/* An anonymous function that is not a method: only where it stands. */
		status = error_stack_location(out, frame, script);
		return status;
	}

	/* Where it stands. */
	if (status == 0)
		status = error_stack_ascii(out, " (");
	if (status == 0)
		status = error_stack_location(out, frame, script);
	if (status == 0)
		status = error_stack_ascii(out, ")");
	if (status != 0)
		return status;

	/* Succeeded: the line. */
	return 0;
}

/* Throws the TypeError of %ThrowTypeError%. */
static int
error_throw_type_error(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Always the error. */
	*result = VM_VALUE_UNDEFINED;
	status = vm_throw_type_error(realm, "A strict mode function and its arguments object do not give out 'caller', 'callee' or 'arguments'");
	return status;
}

/* Makes %ThrowTypeError%: a function that throws, not extensible, with a fixed name and length. */
static int
error_throw_type_error_make(
	struct vm_realm *realm)
{
	vm_value function;
	vm_value empty;
	struct vm_function *made;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &empty);
	vm_pin_local(realm->heap, &function);

	/* The function. */
	error = js_builtin_function(realm, "", 0, error_throw_type_error, NULL, &made);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	function = vm_value_cell(made);

	/* Its name and length cannot change. */
	error = js_builtin_string(realm, "", &empty);
	if (error == 0)
		error = js_builtin_value(realm, vm_object_of(function), "name", empty, 0);
	if (error == 0)
		error = js_builtin_value(realm, vm_object_of(function), "length", vm_value_int32(0), 0);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* It takes no new property. */
	vm_function_now(vm_function_of(function))->object.flags |= VM_OBJECT_NOT_EXTENSIBLE;
	realm->intrinsics[VM_INTRINSIC_THROW_TYPE_ERROR] = vm_object_of(function);

	/* Succeeded: %ThrowTypeError% exists. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Error.isError(value): whether the value is a real error: one an error
 * constructor or the engine made, or a DOMException, of any realm.  An
 * object that only inherits from an error, and a Proxy, are not.
 */
static int
error_is_error(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_object *object;
	vm_value value;
	int is_object;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);

	/* Only an object made as an error is one. */
	value = js_argument(args, count, 0);
	*result = vm_value_boolean(0);
	is_object = vm_value_is_object(value);
	if (!is_object)
		return 0;
	object = vm_object_of(value);
	if (object->kind == VM_KIND_ERROR || (object->flags & VM_OBJECT_ERROR_DATA) != 0U)
		*result = vm_value_boolean(1);

	/* Succeeded: whether it is one. */
	return 0;
}
