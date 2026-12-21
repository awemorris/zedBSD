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

#include <errno.h>
#include <stdio.h>
#include <string.h>

/*
 * The names of the error kinds, in the order of enum vm_error_kind.  The
 * table is constant for the life of the program.
 */
static const char *const error_names[] = {
	"Error", "TypeError", "RangeError", "ReferenceError", "SyntaxError", "EvalError", "URIError"
};

static int error_create(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int error_to_string(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int error_throw_type_error(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int error_install_kind(struct vm_realm *realm, int kind, struct vm_function *base, struct vm_function **constructor);
static int error_throw_type_error_make(struct vm_realm *realm);
static int error_stack_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int error_stack_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int error_capture_stack_trace(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int error_stack_format(struct vm_realm *realm, vm_value target, const struct vm_stack_trace *trace, struct vm_string **text);
static int error_stack_string(struct vm_realm *realm, struct wb_units *out, const struct vm_string *string);
static int error_stack_ascii(struct vm_realm *realm, struct wb_units *out, const char *text);
static int error_stack_frame(struct vm_realm *realm, struct wb_units *out, const struct vm_stack_frame *frame);
static int error_stack_define(struct vm_realm *realm, vm_value target, vm_value value, int *done);

/*
 * Installs Error, the native errors and %ThrowTypeError%.
 */
int
js_builtin_install_error(
	struct vm_realm *realm)
{
	struct vm_function *base;
	struct vm_function *constructor;
	struct vm_object *prototype;
	struct vm_function *stack_getter;
	struct vm_function *stack_setter;
	vm_value empty;
	int kind;
	int error;

	/* Error.prototype: its name, an empty message and toString. */
	prototype = vm_object_create(realm->heap, realm->object_prototype);
	if (prototype == NULL)
		return ENOMEM;
	realm->intrinsics[VM_INTRINSIC_ERROR_PROTOTYPE] = prototype;
	error = js_builtin_string(realm, "", &empty);
	if (error == 0)
		error = js_builtin_value(realm, prototype, "message", empty, JS_BUILTIN_METHOD);
	if (error == 0)
		error = js_builtin_method(realm, prototype, "toString", 0, error_to_string);
	if (error != 0)
		return error;

	/* Error itself (its data says the kind), and its prototype's name. */
	error = error_install_kind(realm, VM_ERROR_PLAIN, NULL, &base);
	if (error != 0)
		return error;

	/* Error is what the stack limit is read from, and where captureStackTrace is. */
	realm->intrinsics[VM_INTRINSIC_ERROR] = &base->object;
	error = js_builtin_value(realm, &base->object, "stackTraceLimit", vm_value_int32(10), JS_BUILTIN_METHOD);
	if (error == 0)
		error = js_builtin_method(realm, &base->object, "captureStackTrace", 2, error_capture_stack_trace);
	if (error != 0)
		return error;

	/* The getter and setter every error's own stack accessor is made of (Error.prototype has no stack). */
	error = js_builtin_function(realm, "", 0, error_stack_get, NULL, &stack_getter);
	if (error != 0)
		return error;
	realm->intrinsics[VM_INTRINSIC_ERROR_STACK_GETTER] = &stack_getter->object;
	error = js_builtin_function(realm, "", 1, error_stack_set, NULL, &stack_setter);
	if (error != 0)
		return error;
	realm->intrinsics[VM_INTRINSIC_ERROR_STACK_SETTER] = &stack_setter->object;

	/* The native errors, each a child of Error. */
	for (kind = VM_ERROR_TYPE; kind <= VM_ERROR_URI; kind++) {
		error = error_install_kind(realm, kind, base, &constructor);
		if (error != 0)
			return error;
	}

	/* %ThrowTypeError%. */
	error = error_throw_type_error_make(realm);
	if (error != 0)
		return error;

	/* Succeeded: the errors are installed. */
	return 0;
}

/* Makes one error kind's prototype (a child of Error.prototype for a native error) and constructor. */
static int
error_install_kind(
	struct vm_realm *realm,
	int kind,
	struct vm_function *base,
	struct vm_function **made)
{
	struct vm_function *constructor;
	struct vm_object *prototype;
	vm_value name;
	vm_value empty;
	int error;

	/* The prototype: Error.prototype itself, or a new child of it with an empty message. */
	prototype = realm->intrinsics[VM_INTRINSIC_ERROR_PROTOTYPE];
	if (kind != VM_ERROR_PLAIN) {
		prototype = vm_object_create(realm->heap, realm->intrinsics[VM_INTRINSIC_ERROR_PROTOTYPE]);
		if (prototype == NULL)
			return ENOMEM;
		realm->intrinsics[VM_INTRINSIC_ERROR_PROTOTYPE + kind] = prototype;
		error = js_builtin_string(realm, "", &empty);
		if (error == 0)
			error = js_builtin_value(realm, prototype, "message", empty, JS_BUILTIN_METHOD);
		if (error != 0)
			return error;
	}

	/* The prototype's name. */
	error = js_builtin_string(realm, error_names[kind], &name);
	if (error == 0)
		error = js_builtin_value(realm, prototype, "name", name, JS_BUILTIN_METHOD);
	if (error != 0)
		return error;

	/* The constructor (called or constructed alike), which knows its kind from its data. */
	error = js_builtin_constructor(realm, error_names[kind], 1, error_create, error_create, prototype, &constructor);
	if (error != 0)
		return error;
	constructor->data = vm_value_int32(kind);

	/* A native error's constructor inherits from Error. */
	if (base != NULL) {
		constructor->object.prototype = &base->object;
		vm_heap_barrier(realm->heap, &constructor->object.cell, &base->object.cell);
	}

	/* Succeeded: the kind is installed. */
	*made = constructor;
	return 0;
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
	struct vm_object *made;
	struct vm_string *message;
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
	made = vm_object_create(realm->heap, prototype);
	if (made == NULL)
		return ENOMEM;
	made->kind = VM_KIND_ERROR;

	/* Its own stack property, which tells the call stack when read (before the message, as V8 orders them). */
	status = vm_error_stack_define(realm, made);
	if (status != 0)
		return status;

	/* The message, when given. */
	message_value = js_argument(args, count, 0);
	if (message_value != VM_VALUE_UNDEFINED) {
		status = vm_to_string(realm, args[0], &message);
		if (status != 0)
			return status;
		status = js_builtin_value(realm, made, "message", vm_value_cell(message), JS_BUILTIN_METHOD);
		if (status != 0)
			return status;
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
			status = js_builtin_value(realm, made, "cause", cause, JS_BUILTIN_METHOD);
			if (status != 0)
				return status;
		}
	}

	/* The call stack it was made in, which its stack property tells when read. */
	status = vm_error_capture(realm, made);
	if (status != 0)
		return status;

	/* Succeeded: the error. */
	*result = vm_value_cell(made);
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
	struct vm_string *name;
	struct vm_string *message;
	struct vm_string *separator;
	struct vm_string *joined;
	vm_value key;
	vm_value value;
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

	/* The name ("Error" when undefined). */
	key = vm_key_from_ascii(realm->heap, "name");
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;
	status = vm_get(realm, this_value, key, &value);
	if (status != 0)
		return status;
	if (value == VM_VALUE_UNDEFINED) {
		status = js_builtin_string(realm, "Error", &value);
		if (status != 0)
			return status;
	}

	/* As a string. */
	status = vm_to_string(realm, value, &name);
	if (status != 0)
		return status;

	/* The message ("" when undefined). */
	key = vm_key_from_ascii(realm->heap, "message");
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;
	status = vm_get(realm, this_value, key, &value);
	if (status != 0)
		return status;
	if (value == VM_VALUE_UNDEFINED) {
		status = js_builtin_string(realm, "", &value);
		if (status != 0)
			return status;
	}

	/* As a string. */
	status = vm_to_string(realm, value, &message);
	if (status != 0)
		return status;

	/* An empty name gives the message; an empty message the name. */
	if (name->length == 0) {
		*result = vm_value_cell(message);
		return 0;
	}

	/* An empty message gives the name. */
	if (message->length == 0) {
		*result = vm_value_cell(name);
		return 0;
	}

	/* Otherwise both with ": " between them. */
	separator = vm_string_from_utf8(realm->heap, ": ", 2);
	if (separator == NULL)
		return ENOMEM;
	status = vm_concat(realm, name, separator, &joined);
	if (status != 0)
		return status;
	status = vm_concat(realm, joined, message, &joined);
	if (status != 0)
		return status;

	/* Succeeded: the text. */
	*result = vm_value_cell(joined);
	return 0;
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
	struct vm_stack_trace *trace;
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
	object = (struct vm_object *)vm_value_as_cell(this_value);
	if (object->kind != VM_KIND_ERROR)
		return 0;

	/* An error that kept no call stack has none. */
	if (object->internal == VM_VALUE_EMPTY)
		return 0;

	/* A value assigned to the property is what it tells. */
	if (!vm_value_is_cell(object->internal) ||
	    vm_value_as_cell(object->internal)->type != &vm_stack_trace_type) {
		*result = object->internal;
		return 0;
	}
	trace = (struct vm_stack_trace *)vm_value_as_cell(object->internal);

	/* The text, written the first time; the frames are no longer kept after it. */
	if (trace->text == NULL) {
		status = error_stack_format(realm, this_value, trace, &text);
		if (status != 0)
			return status;
		trace->text = text;
		vm_heap_barrier(realm->heap, &trace->cell, &text->cell);
		trace->count = 0;
	}

	/* Succeeded: the text. */
	*result = vm_value_cell(trace->text);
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
	object = (struct vm_object *)vm_value_as_cell(this_value);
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
	int status;

	/* The key and the descriptor of a plain data property. */
	key = vm_key_from_ascii(realm->heap, "stack");
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;
	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.has = VM_HAS_VALUE | VM_HAS_WRITABLE | VM_HAS_ENUMERABLE | VM_HAS_CONFIGURABLE;
	descriptor.attributes = VM_PROPERTY_WRITABLE | VM_PROPERTY_CONFIGURABLE;
	descriptor.value = value;

	/* The definition, which an object may refuse. */
	status = vm_define_own_property(realm, (struct vm_object *)vm_value_as_cell(target), key, &descriptor, done);
	if (status != 0)
		return status;

	/* Succeeded: the property is defined unless *done says the object refused. */
	return 0;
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
	struct vm_string *text;
	vm_value target;
	uint32_t limit;
	int kept;
	int is_object;
	int done;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Only an object can have the property. */
	*result = VM_VALUE_UNDEFINED;
	target = js_argument(args, count, 0);
	is_object = vm_value_is_object(target);
	if (!is_object) {
		status = vm_throw_type_error(realm, "Invalid argument");
		return status;
	}

	/* The call stack here, and its text at once (the object's name and message are the ones it has now). */
	status = vm_stack_limit(realm, &limit, &kept);
	if (status != 0)
		return status;

	/* A limit that is no number gives the property, undefined. */
	text = NULL;
	if (kept) {
		status = vm_stack_capture(realm, limit, js_argument(args, count, 1), &trace);
		if (status != 0)
			return status;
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
	struct vm_realm *realm,
	struct wb_units *out,
	const struct vm_string *string)
{
	int status;

	status = vm_string_room(realm, out->length, string->length);
	if (status != 0)
		return status;
	status = vm_string_append_units(string, out);
	return status;
}

/* Appends ASCII text to the text of a call stack: the RangeError of a text too long. */
static int
error_stack_ascii(
	struct vm_realm *realm,
	struct wb_units *out,
	const char *text)
{
	size_t index;
	size_t length;
	uint16_t unit;
	int status;

	length = strlen(text);
	status = vm_string_room(realm, out->length, length);
	if (status != 0)
		return status;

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
	int status;

	/* The first line is what Error.prototype.toString says of the target (it may throw). */
	status = error_to_string(realm, target, NULL, 0, &header);
	if (status != 0)
		return status;

	/* A getter of the name or the message may have read the stack, which wrote it: that text stands. */
	if (trace->text != NULL) {
		*text = trace->text;
		return 0;
	}
	wb_units_init(&out);
	status = error_stack_string(realm, &out, (const struct vm_string *)vm_value_as_cell(header));

	/* A line for each frame, the innermost first. */
	for (index = 0; status == 0 && index < trace->count; index++)
		status = error_stack_frame(realm, &out, &trace->frames[index]);

	/* The text as a string. */
	if (status == 0)
		status = vm_units_string(realm, out.data, out.length, text);
	wb_units_release(&out);
	if (status != 0)
		return status;

	/* Succeeded: the text. */
	return 0;
}

/*
 * Writes the line of one frame: "    at NAME (WHERE)" for a function with a name
 * ("new NAME" when it is being constructed), "    at WHERE" without one.
 * WHERE is the URL of the script and the line and column in it; the code
 * made at run time, and code that no script made (the browser's own), are
 * "<anonymous>" (and the latter has no position).
 */
static int
error_stack_frame(
	struct vm_realm *realm,
	struct wb_units *out,
	const struct vm_stack_frame *frame)
{
	const struct vm_script_source *script;
	char position[32];
	int status;

	/* The frame's function. */
	status = error_stack_ascii(realm, out, "\n    at ");
	if (status == 0 && frame->name != NULL) {
		if ((frame->flags & VM_FRAME_CONSTRUCT) != 0U)
			status = error_stack_ascii(realm, out, "new ");
		if (status == 0)
			status = error_stack_string(realm, out, frame->name);
		if (status == 0)
			status = error_stack_ascii(realm, out, " (");
	}

	/* Where the frame stands: the script's URL when the script is known and not made at run time. */
	script = vm_script_source_of(frame->source);
	if (status == 0) {
		if (script != NULL && script->url != NULL && (script->flags & VM_SOURCE_DYNAMIC) == 0U)
			status = error_stack_string(realm, out, script->url);
		else
			status = error_stack_ascii(realm, out, "<anonymous>");
	}

	/* The position, in a script that was made by the page. */
	if (status == 0 && script != NULL && frame->line != 0U) {
		snprintf(position, sizeof(position), ":%u:%u", (unsigned)frame->line, (unsigned)frame->column);
		status = error_stack_ascii(realm, out, position);
	}
	if (status == 0 && frame->name != NULL)
		status = error_stack_ascii(realm, out, ")");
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
	status = vm_throw_type_error(realm, "'caller', 'callee', and 'arguments' properties may not be accessed on strict mode functions");
	return status;
}

/* Makes %ThrowTypeError%: a function that throws, not extensible, with a fixed name and length. */
static int
error_throw_type_error_make(
	struct vm_realm *realm)
{
	struct vm_function *function;
	vm_value empty;
	int error;

	/* The function. */
	error = js_builtin_function(realm, "", 0, error_throw_type_error, NULL, &function);
	if (error != 0)
		return error;

	/* Its name and length cannot change. */
	error = js_builtin_string(realm, "", &empty);
	if (error == 0)
		error = js_builtin_value(realm, &function->object, "name", empty, 0);
	if (error == 0)
		error = js_builtin_value(realm, &function->object, "length", vm_value_int32(0), 0);
	if (error != 0)
		return error;

	/* It takes no new property. */
	function->object.flags |= VM_OBJECT_NOT_EXTENSIBLE;
	realm->intrinsics[VM_INTRINSIC_THROW_TYPE_ERROR] = &function->object;

	/* Succeeded: %ThrowTypeError% exists. */
	return 0;
}
