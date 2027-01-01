/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * DOMException (ws074-p083): the exception the DOM's operations throw.
 *
 * A DOMException is a platform object whose cell holds its name, its
 * message and its legacy code (the code the name has in WebIDL's table,
 * 0 for a name that has none).  Its prototype inherits from
 * Error.prototype, so it is an instance of Error, and Error's toString
 * writes it as "Name: message", as the console writes an uncaught one.
 * The interface object and the prototype carry the legacy code constants
 * (INDEX_SIZE_ERR and the rest).  new DOMException(message, name) makes
 * one; the name defaults to "Error".
 *
 * QuotaExceededError (WebIDL's interface that inherits from DOMException)
 * has the quota and the requested size too, or null when they are not
 * known.  new QuotaExceededError(message, options) makes one, and so does
 * the engine when it throws the name; new DOMException with that name makes
 * a plain DOMException.  GPUPipelineError, WebGPU's, has the reason a
 * pipeline was not made, "validation" or "internal".  DOMError, of retired
 * APIs that pages still test for, is a name and a message.  The interface
 * objects of all three are the surface table's (bind/surface.c).
 */

#include "bind/internal.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/*
 * The state of a DOMException: its name and message (strings) and its
 * code; for a QuotaExceededError (is_quota), the quota and the requested
 * size, each only when has_quota or has_requested says it is known; for a
 * GPUPipelineError (is_pipeline), whether its reason is "internal".
 */
struct exception_state {
	struct vm_cell cell;
	struct vm_string *name;
	struct vm_string *message;
	struct vm_stack_trace *trace;
	vm_value stack_override;
	int code;
	int is_quota;
	int has_quota;
	int has_requested;
	int is_pipeline;
	int internal;
	double quota;
	double requested;
};

/* The state of a DOMError: its name and message. */
struct exception_error {
	struct vm_cell cell;
	struct vm_string *name;
	struct vm_string *message;
};

/*
 * One name of WebIDL's table of DOMException names with its legacy code.
 */
struct exception_name {
	const char *name;
	int code;
};

static void exception_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static void exception_error_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static int exception_create_named(struct bind_window *window, struct vm_string *name, struct vm_string *message, vm_value *value);
static int exception_create(struct bind_window *window, struct vm_object *prototype, struct vm_string *name, struct vm_string *message, vm_value *value);
static int exception_surface_prototype(struct bind_window *window, const char *name, struct vm_object **prototype);
static struct exception_state *exception_state_of(vm_value value);
static int exception_quota_option(struct vm_realm *realm, vm_value options, const char *name, int *present, double *number);
static int exception_quota_get(struct vm_realm *realm, vm_value this_value, int requested, vm_value *result);
static int exception_error_get(struct vm_realm *realm, vm_value this_value, int message, vm_value *result);
static int exception_code_of(const struct vm_string *name);
static int exception_of(struct vm_realm *realm, vm_value value, struct exception_state **state);
static int exception_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int exception_name_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int exception_message_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int exception_code_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int exception_stack_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int exception_stack_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int exception_define_stack(struct bind_window *window, vm_value *value);

/* The state of a DOMException, which marks its strings. */
static const struct vm_cell_type exception_state_type = { "dom-exception", exception_trace, NULL, VM_CELL_FIXED };

/* The state of a DOMError, which marks its strings. */
static const struct vm_cell_type exception_error_type = { "dom-error", exception_error_trace, NULL, VM_CELL_FIXED };

/*
 * The names that have a legacy code.  The table is constant for the life
 * of the program.
 */
static const struct exception_name exception_names[] = {
	{ "IndexSizeError", 1 },
	{ "HierarchyRequestError", 3 },
	{ "WrongDocumentError", 4 },
	{ "InvalidCharacterError", 5 },
	{ "NoModificationAllowedError", 7 },
	{ "NotFoundError", 8 },
	{ "NotSupportedError", 9 },
	{ "InUseAttributeError", 10 },
	{ "InvalidStateError", 11 },
	{ "SyntaxError", 12 },
	{ "InvalidModificationError", 13 },
	{ "NamespaceError", 14 },
	{ "InvalidAccessError", 15 },
	{ "TypeMismatchError", 17 },
	{ "SecurityError", 18 },
	{ "NetworkError", 19 },
	{ "AbortError", 20 },
	{ "URLMismatchError", 21 },
	{ "QuotaExceededError", 22 },
	{ "TimeoutError", 23 },
	{ "InvalidNodeTypeError", 24 },
	{ "DataCloneError", 25 },
	{ NULL, 0 }
};

/*
 * The attributes of DOMException.  The table is constant for the life of
 * the program.
 */
static const struct bind_attribute exception_attributes[] = {
	{ "name", exception_name_get, NULL },
	{ "message", exception_message_get, NULL },
	{ "code", exception_code_get, NULL },
	{ NULL, NULL, NULL }
};

/*
 * The legacy code constants of DOMException.  The table is constant for
 * the life of the program.
 */
static const struct bind_constant exception_constants[] = {
	{ "INDEX_SIZE_ERR", 1 },
	{ "DOMSTRING_SIZE_ERR", 2 },
	{ "HIERARCHY_REQUEST_ERR", 3 },
	{ "WRONG_DOCUMENT_ERR", 4 },
	{ "INVALID_CHARACTER_ERR", 5 },
	{ "NO_DATA_ALLOWED_ERR", 6 },
	{ "NO_MODIFICATION_ALLOWED_ERR", 7 },
	{ "NOT_FOUND_ERR", 8 },
	{ "NOT_SUPPORTED_ERR", 9 },
	{ "INUSE_ATTRIBUTE_ERR", 10 },
	{ "INVALID_STATE_ERR", 11 },
	{ "SYNTAX_ERR", 12 },
	{ "INVALID_MODIFICATION_ERR", 13 },
	{ "NAMESPACE_ERR", 14 },
	{ "INVALID_ACCESS_ERR", 15 },
	{ "VALIDATION_ERR", 16 },
	{ "TYPE_MISMATCH_ERR", 17 },
	{ "SECURITY_ERR", 18 },
	{ "NETWORK_ERR", 19 },
	{ "ABORT_ERR", 20 },
	{ "URL_MISMATCH_ERR", 21 },
	{ "QUOTA_EXCEEDED_ERR", 22 },
	{ "TIMEOUT_ERR", 23 },
	{ "INVALID_NODE_TYPE_ERR", 24 },
	{ "DATA_CLONE_ERR", 25 },
	{ NULL, 0 }
};

/*
 * The DOMException interface (window.c gives its prototype
 * Error.prototype's as parent).
 */
const struct bind_interface bind_dom_exception_interface = {
	"DOMException", BIND_NO_PARENT, 0, exception_construct, exception_attributes, NULL, exception_constants
};

/*
 * Throws a DOMException of a name (one of WebIDL's, such as
 * "SyntaxError") with a message.  Before the window has the interface, an
 * Error whose message starts with the name is thrown instead.
 */
int
bind_throw_dom(
	struct vm_realm *realm,
	const char *name,
	const char *message)
{
	struct bind_window *window;
	struct vm_string *name_string;
	struct vm_string *message_string;
	vm_value exception;
	char text[256];
	size_t mark;
	int status;

	/* Without the interface, an Error. */
	window = bind_window_of(realm);
	if (window == NULL || window->prototypes[BIND_DOM_EXCEPTION] == NULL) {
		snprintf(text, sizeof(text), "%s: %s", name, message);
		status = vm_throw_error(realm, VM_ERROR_PLAIN, text);
		return status;
	}

	/* The name and the message as strings. */
	name_string = vm_atom_from_ascii(realm->heap, name);
	if (name_string == NULL)
		return ENOMEM;
	message_string = vm_string_fixed_utf8(realm->heap, message, strlen(message));
	if (message_string == NULL)
		return ENOMEM;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &exception);

	/* The exception. */
	status = exception_create_named(window, name_string, message_string, &exception);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: it is thrown. */
	status = vm_throw(realm, exception);
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * The refusal(message, name) native of the engine's clones: makes the
 * DOMException they throw as the engine's own are, with its stack.
 */
int
bind_dom_refusal(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_string *message;
	struct vm_string *name;
	vm_value kept;
	size_t mark;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The message is kept while the name is read. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &kept);
	status = bind_to_string(realm, js_argument(args, count, 0), &message);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	kept = vm_value_cell(message);

	/* The name of the DOMException. */
	status = bind_to_string(realm, js_argument(args, count, 1), &name);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	message = (struct vm_string *)vm_value_as_cell(kept);

	/* The exception, which the clone throws. */
	window = bind_window_of(realm);
	status = exception_create_named(window, name, message, result);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the exception is made. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Makes the exception the engine throws of a name (one of WebIDL's) with a
 * message: a DOMException, or a QuotaExceededError for that name.
 */
int
bind_dom_exception(
	struct bind_window *window,
	struct vm_string *name,
	struct vm_string *message,
	vm_value *exception)
{
	return exception_create_named(window, name, message, exception);
}

/*
 * Reads the name and message strings of a DOMException directly from its
 * native state without running script.
 *
 * Returns 1 when value is a DOMException, or 0 otherwise.
 */
int
bind_dom_exception_info(
	vm_value value,
	struct vm_string **name,
	struct vm_string **message)
{
	struct exception_state *state;

	/* Resolves the internal DOMException payload cell. */
	state = exception_state_of(value);
	if (state == NULL)
		return 0;

	/* Copies the strings requested by the caller. */
	if (name != NULL)
		*name = state->name;
	if (message != NULL)
		*message = state->message;

	/* Succeeded: value is a DOMException. */
	return 1;
}

/* Makes a QuotaExceededError from new QuotaExceededError(message, options). */
int
bind_quota_exceeded_construct(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct exception_state *state;
	struct vm_object *fallback;
	struct vm_object *prototype;
	struct vm_object *made;
	struct vm_string *message;
	struct vm_string *name;
	vm_value given;
	vm_value options;
	double quota;
	double requested;
	int has_quota;
	int has_requested;
	size_t mark;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The message, empty when not given. */
	given = js_argument(args, count, 0);
	message = vm_atom_from_ascii(realm->heap, "");
	if (message == NULL)
		return ENOMEM;
	if (given != VM_VALUE_UNDEFINED) {
		status = bind_to_string(realm, given, &message);
		if (status != 0)
			return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &options);

	/* The options: a dictionary of quota and requested, read in that order. */
	options = js_argument(args, count, 1);
	if (options != VM_VALUE_UNDEFINED && options != VM_VALUE_NULL && !vm_value_is_object(options)) {
		status = vm_throw_type_error(realm, "Failed to construct 'QuotaExceededError': The provided value is not of type 'QuotaExceededErrorOptions'.");
		return vm_pin_return(realm->heap, mark, status);
	}
	status = exception_quota_option(realm, options, "quota", &has_quota, &quota);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = exception_quota_option(realm, options, "requested", &has_requested, &requested);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Neither is negative, and what was requested is not less than the quota. */
	if (has_quota && quota < 0.0) {
		status = vm_throw_range_error(realm, "Failed to construct 'QuotaExceededError': The quota must not be negative.");
		return vm_pin_return(realm->heap, mark, status);
	}
	if (has_requested && requested < 0.0) {
		status = vm_throw_range_error(realm, "Failed to construct 'QuotaExceededError': The requested value must not be negative.");
		return vm_pin_return(realm->heap, mark, status);
	}
	if (has_quota && has_requested && requested < quota) {
		status = vm_throw_range_error(realm, "Failed to construct 'QuotaExceededError': The requested value must not be less than the quota.");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* The prototype, a class's that extends the interface or the interface's. */
	window = bind_window_of(realm);
	status = exception_surface_prototype(window, "QuotaExceededError", &fallback);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = vm_construct_prototype(realm, realm->new_target, fallback, &prototype);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The exception, with its quota. */
	name = vm_atom_from_ascii(realm->heap, "QuotaExceededError");
	if (name == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	status = exception_create(window, prototype, name, message, result);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	made = vm_object_of(*result);
	state = (struct exception_state *)vm_value_as_cell(made->internal);
	state->is_quota = 1;
	state->has_quota = has_quota;
	state->quota = quota;
	state->has_requested = has_requested;
	state->requested = requested;

	/* Succeeded: the exception is made. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Makes a GPUPipelineError from new GPUPipelineError(message, options),
 * whose options name its reason.
 */
int
bind_gpu_pipeline_construct(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct exception_state *state;
	struct vm_object *fallback;
	struct vm_object *prototype;
	struct vm_object *made;
	struct vm_string *message;
	struct vm_string *name;
	struct vm_string *reason;
	vm_value given;
	vm_value options;
	vm_value kept;
	vm_value value;
	int internal;
	int matched;
	int present;
	size_t mark;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	kept = VM_VALUE_UNDEFINED;
	value = VM_VALUE_UNDEFINED;
	vm_pin_local(realm->heap, &kept);
	vm_pin_local(realm->heap, &value);

	/* The message, empty when not given. */
	given = js_argument(args, count, 0);
	message = vm_atom_from_ascii(realm->heap, "");
	if (message == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	if (given != VM_VALUE_UNDEFINED) {
		status = bind_to_string(realm, given, &message);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}
	kept = vm_value_cell(message);

	/* The options, a dictionary whose reason is required. */
	options = js_argument(args, count, 1);
	if (options != VM_VALUE_UNDEFINED && options != VM_VALUE_NULL && !vm_value_is_object(options)) {
		status = vm_throw_type_error(realm, "Failed to construct 'GPUPipelineError': The provided value is not of type 'GPUPipelineErrorInit'.");
		return vm_pin_return(realm->heap, mark, status);
	}
	status = bind_get_option(realm, options, "reason", &present, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (!present) {
		status = vm_throw_type_error(realm, "Failed to construct 'GPUPipelineError': Failed to read the 'reason' property from 'GPUPipelineErrorInit': Required member is undefined.");
		return vm_pin_return(realm->heap, mark, status);
	}
	status = bind_to_string(realm, value, &reason);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	internal = vm_string_equal_ascii(reason, "internal");
	matched = internal || vm_string_equal_ascii(reason, "validation");
	if (!matched) {
		status = vm_throw_type_error(realm, "Failed to construct 'GPUPipelineError': The provided value is not a valid enum value of type GPUPipelineErrorReason.");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* The prototype, a class's that extends the interface or the interface's. */
	window = bind_window_of(realm);
	status = exception_surface_prototype(window, "GPUPipelineError", &fallback);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = vm_construct_prototype(realm, realm->new_target, fallback, &prototype);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The exception, with its reason. */
	name = vm_atom_from_ascii(realm->heap, "GPUPipelineError");
	if (name == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	message = (struct vm_string *)vm_value_as_cell(kept);
	status = exception_create(window, prototype, name, message, result);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	made = vm_object_of(*result);
	state = (struct exception_state *)vm_value_as_cell(made->internal);
	state->is_pipeline = 1;
	state->internal = internal;

	/* Succeeded: the exception is made. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Reports why a GPUPipelineError's pipeline was not made. */
int
bind_gpu_pipeline_reason(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct exception_state *state;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The receiver must be a GPUPipelineError. */
	state = exception_state_of(this_value);
	if (state == NULL || !state->is_pipeline)
		return bind_throw_illegal(realm);
	status = bind_string(realm, state->internal ? "internal" : "validation", result);
	if (status != 0)
		return status;

	/* Succeeded: the reason. */
	return 0;
}

/*
 * Makes the GPUPipelineError of a window that a promise of a pipeline is
 * rejected with, its reason "internal" or "validation".  0, ENOMEM or
 * VM_THROWN.
 */
int
bind_gpu_pipeline_error(
	struct bind_window *window,
	int internal,
	const char *message,
	vm_value *value)
{
	struct exception_state *state;
	struct vm_object *prototype;
	struct vm_object *made;
	struct vm_string *name;
	struct vm_string *text;
	struct vm_heap *heap;
	vm_value kept;
	vm_value parent;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	heap = window->realm->heap;
	mark = vm_pin_enter(heap);
	kept = VM_VALUE_UNDEFINED;
	parent = VM_VALUE_UNDEFINED;
	vm_pin_local(heap, &kept);
	vm_pin_local(heap, &parent);

	/* The strings and the prototype. */
	text = vm_string_fixed_utf8(heap, message, strlen(message));
	if (text == NULL)
		return vm_pin_return(heap, mark, ENOMEM);
	kept = vm_value_cell(text);
	status = exception_surface_prototype(window, "GPUPipelineError", &prototype);
	if (status != 0)
		return vm_pin_return(heap, mark, status);
	parent = vm_value_cell(prototype);
	name = vm_atom_from_ascii(heap, "GPUPipelineError");
	if (name == NULL)
		return vm_pin_return(heap, mark, ENOMEM);

	/* The exception, with its reason. */
	status = exception_create(window, vm_object_of(parent), name, (struct vm_string *)vm_value_as_cell(kept), value);
	if (status != 0)
		return vm_pin_return(heap, mark, status);
	made = vm_object_of(*value);
	state = (struct exception_state *)vm_value_as_cell(made->internal);
	state->is_pipeline = 1;
	state->internal = internal != 0;

	/* The engine rejects with it, so it has its own stack as an engine-thrown DOMException does. */
	status = exception_define_stack(window, value);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* Succeeded: the exception. */
	return vm_pin_return(heap, mark, 0);
}

/* Reports a QuotaExceededError's quota, null when it is not known. */
int
bind_quota_exceeded_quota(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	return exception_quota_get(realm, this_value, 0, result);
}

/* Reports the size a QuotaExceededError's operation asked for, null when it is not known. */
int
bind_quota_exceeded_requested(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	return exception_quota_get(realm, this_value, 1, result);
}

/* Makes a DOMError from new DOMError(name, message), the message empty when not given. */
int
bind_dom_error_construct(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct exception_error *state;
	struct vm_object *fallback;
	struct vm_object *prototype;
	struct vm_object *object;
	struct vm_string *name;
	struct vm_string *message;
	vm_value given;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The name is required; the message is empty when omitted or undefined. */
	if (count < 1U)
		return vm_throw_type_error(realm, "Failed to construct 'DOMError': 1 argument required, but only 0 present.");
	status = bind_to_string(realm, args[0], &name);
	if (status != 0)
		return status;
	given = js_argument(args, count, 1);
	if (given == VM_VALUE_UNDEFINED) {
		message = vm_atom_from_ascii(realm->heap, "");
		if (message == NULL)
			return ENOMEM;
	} else {
		status = bind_to_string(realm, given, &message);
		if (status != 0)
			return status;
	}

	/* The prototype. */
	window = bind_window_of(realm);
	status = exception_surface_prototype(window, "DOMError", &fallback);
	if (status != 0)
		return status;
	status = vm_construct_prototype(realm, realm->new_target, fallback, &prototype);
	if (status != 0)
		return status;

	/* The state and the object. */
	state = vm_heap_alloc(realm->heap, &exception_error_type, sizeof(*state));
	if (state == NULL)
		return ENOMEM;
	state->name = name;
	state->message = message;
	object = vm_object_create(realm->heap, prototype);
	if (object == NULL)
		return ENOMEM;
	object->kind = VM_KIND_PLATFORM;
	object->internal = vm_value_cell(state);

	/* Succeeded: the error. */
	*result = vm_value_cell(object);
	return 0;
}

/* Reports a DOMError's name. */
int
bind_dom_error_name(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	return exception_error_get(realm, this_value, 0, result);
}

/* Reports a DOMError's message. */
int
bind_dom_error_message(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	return exception_error_get(realm, this_value, 1, result);
}

/* Marks a DOMException's name and message. */
static void
exception_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct exception_state *state;

	/* The two strings and any captured stack state. */
	state = (struct exception_state *)cell;
	if (state->name != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, state->name);
	if (state->message != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, state->message);
	if (state->trace != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, state->trace);
	vm_visit_value(visitor, &state->stack_override);
}

/* Marks a DOMError's name and message. */
static void
exception_error_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct exception_error *state;

	/* The two strings. */
	state = (struct exception_error *)cell;
	if (state->name != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, state->name);
	if (state->message != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, state->message);
}

/*
 * Makes what the engine throws of a name: a QuotaExceededError, whose quota
 * is not known, for that name, and a DOMException for any other.  A window
 * that no longer has its interfaces makes a DOMException.
 */
static int
exception_create_named(
	struct bind_window *window,
	struct vm_string *name,
	struct vm_string *message,
	vm_value *value)
{
	struct exception_state *state;
	struct vm_object *prototype;
	struct vm_object *made;
	int quota;
	int status;

	/* The interface's prototype by the name. */
	prototype = window->prototypes[BIND_DOM_EXCEPTION];
	quota = vm_string_equal_ascii(name, "QuotaExceededError") && window->surface_objects != NULL;
	if (quota) {
		status = exception_surface_prototype(window, "QuotaExceededError", &prototype);
		if (status != 0)
			return status;
	}

	/* The exception. */
	status = exception_create(window, prototype, name, message, value);
	if (status != 0)
		return status;
	made = vm_object_of(*value);
	if (quota) {
		state = (struct exception_state *)vm_value_as_cell(made->internal);
		state->is_quota = 1;
	}

	/* Engine-thrown DOMExceptions receive an own non-enumerable stack property. */
	status = exception_define_stack(window, value);
	if (status != 0)
		return status;

	/* Succeeded: the exception is made. */
	return 0;
}

/*
 * Captures the call's frames in an exception the engine threw and gives it
 * its own "stack" property, whose text is made when it is first read.  Every
 * exception of a window shares one accessor.  The window's own record holds
 * it, not a property or a function the page can change, so the page cannot
 * put another cell in its place.
 */
static int
exception_define_stack(
	struct bind_window *window,
	vm_value *value)
{
	struct vm_realm *realm;
	struct exception_state *state;
	struct vm_stack_trace *trace;
	struct vm_function *getter;
	struct vm_function *setter;
	struct vm_accessor *accessor;
	vm_value getter_value;
	vm_value setter_value;
	vm_value acc_value;
	vm_key key;
	uint32_t limit;
	int has_limit;
	size_t mark;
	int status;

	/* Without Error there is no stack property to define. */
	realm = window->realm;
	if (realm->intrinsics[VM_INTRINSIC_ERROR] == NULL)
		return 0;

	/* Keeps the caller's exception slot, the accessor functions, and the shared accessor pinned across collections. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, value);
	vm_pin_local(realm->heap, &getter_value);
	vm_pin_local(realm->heap, &setter_value);
	vm_pin_local(realm->heap, &acc_value);

	/* Captures only raw call-stack frames without allocating an Error or formatting text. */
	status = vm_stack_limit(realm, &limit, &has_limit);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (has_limit) {
		trace = NULL;
		status = vm_stack_capture(realm, limit, VM_VALUE_UNDEFINED, 0U, &trace);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		state = (struct exception_state *)vm_value_as_cell(vm_object_of(*value)->internal);
		state->trace = trace;
		if (trace != NULL)
			vm_heap_barrier(realm->heap, &state->cell, &trace->cell);
	}

	/* The first exception of the window makes the accessor the later ones share. */
	if (window->stack_accessor == NULL) {
		status = js_builtin_function(realm, "", 0, exception_stack_get, NULL, &getter);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		getter_value = vm_value_cell(getter);
		status = js_builtin_function(realm, "", 1, exception_stack_set, NULL, &setter);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		setter_value = vm_value_cell(setter);
		accessor = vm_accessor_create(realm->heap, getter_value, setter_value);
		if (accessor == NULL)
			return vm_pin_return(realm->heap, mark, ENOMEM);
		window->stack_accessor = accessor;
	}

	/* Defines the own non-enumerable configurable stack accessor using the shared accessor cell. */
	key = vm_key_from_ascii(realm->heap, "stack");
	if (key == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	acc_value = vm_value_cell(window->stack_accessor);
	status = vm_property_put_own(realm->heap, value, key, &acc_value, VM_PROPERTY_ACCESSOR | VM_PROPERTY_CONFIGURABLE);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the exception owns the shared stack accessor. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Formats and caches the captured call stack on first read of an engine-created DOMException. */
static int
exception_stack_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct exception_state *state;
	struct vm_object *err_obj;
	struct vm_cell *roots[2];
	vm_value err;
	vm_value name_val;
	vm_key key;
	unsigned registered;
	unsigned slot;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	*result = VM_VALUE_UNDEFINED;
	state = exception_state_of(this_value);
	if (state == NULL)
		return 0;
	if (state->stack_override != VM_VALUE_EMPTY) {
		*result = state->stack_override;
		return 0;
	}
	if (state->trace == NULL || realm->intrinsics[VM_INTRINSIC_ERROR_STACK_GETTER] == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &err);

	/* Roots state and temporary formatting Error across property and formatting calls. */
	roots[0] = &state->cell;
	roots[1] = NULL;
	registered = 0;
	status = 0;
	for (slot = 0; slot < 2U; slot++) {
		status = vm_heap_add_root(realm->heap, &roots[slot]);
		if (status != 0)
			break;
		registered++;
	}
	if (status != 0)
		goto cleanup;

	/* Builds a temporary Error wrapper holding the captured trace to reuse VM stack formatting. */
	err_obj = vm_object_create(realm->heap, realm->intrinsics[VM_INTRINSIC_ERROR_PROTOTYPE]);
	if (err_obj == NULL) {
		status = ENOMEM;
		goto cleanup;
	}
	roots[1] = &err_obj->cell;
	state = (struct exception_state *)roots[0];
	err_obj->kind = VM_KIND_ERROR;
	vm_write(realm->heap, state->trace, &state->trace->message, vm_value_cell(state->message));
	err_obj->internal = vm_value_cell(state->trace);
	vm_heap_barrier(realm->heap, &err_obj->cell, &state->trace->cell);

	/* Sets the temporary Error's name so the header starts with "<name>: <message>". */
	key = vm_key_from_ascii(realm->heap, "name");
	if (key == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}
	state = (struct exception_state *)roots[0];
	err = vm_value_cell(roots[1]);
	name_val = vm_value_cell(state->name);
	status = vm_property_put_own(realm->heap, &err, key, &name_val, VM_PROPERTY_DEFAULT);
	if (status != 0)
		goto cleanup;

	/* Formats the stack string once and caches it on the exception state. */
	status = vm_call(realm, vm_value_cell(realm->intrinsics[VM_INTRINSIC_ERROR_STACK_GETTER]), err, NULL, 0, result);
	if (status != 0)
		goto cleanup;
	state = (struct exception_state *)roots[0];
	state->stack_override = *result;
	state->trace = NULL;
	if (vm_value_is_cell(*result))
		vm_heap_barrier(realm->heap, &state->cell, vm_value_as_cell(*result));

cleanup:
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}
	return status;
}

/* Replaces the own stack property value on an engine-created DOMException. */
static int
exception_stack_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct exception_state *state;
	vm_value assigned;

	*result = VM_VALUE_UNDEFINED;
	state = exception_state_of(this_value);
	if (state == NULL)
		return 0;
	assigned = js_argument(args, count, 0);
	state->stack_override = assigned;
	if (vm_value_is_cell(assigned))
		vm_heap_barrier(realm->heap, &state->cell, vm_value_as_cell(assigned));
	return 0;
}

/* Makes a DOMException of a prototype with a name and a message; its code follows from the name. */
static int
exception_create(
	struct bind_window *window,
	struct vm_object *prototype,
	struct vm_string *name,
	struct vm_string *message,
	vm_value *value)
{
	struct exception_state *state;
	struct vm_object *object;

	/* The state. */
	state = vm_heap_alloc(window->realm->heap, &exception_state_type, sizeof(*state));
	if (state == NULL)
		return ENOMEM;
	state->name = name;
	state->message = message;
	state->trace = NULL;
	state->stack_override = VM_VALUE_EMPTY;
	state->code = exception_code_of(name);
	state->is_quota = 0;
	state->has_quota = 0;
	state->has_requested = 0;
	state->is_pipeline = 0;
	state->internal = 0;

	/* The object with the prototype. */
	object = vm_object_create(window->realm->heap, prototype);
	if (object == NULL)
		return ENOMEM;
	object->kind = VM_KIND_PLATFORM;
	object->flags |= VM_OBJECT_ERROR_DATA;
	object->internal = vm_value_cell(state);

	/* Succeeded: the exception. */
	*value = vm_value_cell(object);
	return 0;
}

/* Gives the prototype of the interface of a name that the surface table holds, making the interface when needed. */
static int
exception_surface_prototype(
	struct bind_window *window,
	const char *name,
	struct vm_object **prototype)
{
	uint32_t number;
	int status;

	/* The interface's number, then its prototype. */
	status = bind_surface_number(name, &number);
	if (status != 0)
		return status;
	status = bind_surface_prototype(window, number, prototype);
	if (status != 0)
		return status;

	/* Succeeded: the prototype is found. */
	return 0;
}

/* The state of the DOMException a value is, or NULL when it is none. */
static struct exception_state *
exception_state_of(
	vm_value value)
{
	struct vm_object *object;
	struct vm_cell *cell;

	/* A platform object that wraps a DOMException's state. */
	if (!vm_value_is_object(value))
		return NULL;
	object = vm_object_of(value);
	if (object->kind != VM_KIND_PLATFORM || !vm_value_is_cell(object->internal))
		return NULL;
	cell = vm_value_as_cell(object->internal);
	if (cell->type != &exception_state_type)
		return NULL;
	return (struct exception_state *)cell;
}

/* Reads a double member of QuotaExceededErrorOptions, which may be neither NaN nor an infinity; present says whether it is there. */
static int
exception_quota_option(
	struct vm_realm *realm,
	vm_value options,
	const char *name,
	int *present,
	double *number)
{
	vm_value value;
	int given;
	size_t mark;
	int status;

	/* Nothing given: not there. */
	*present = 0;
	*number = 0.0;
	if (options == VM_VALUE_UNDEFINED || options == VM_VALUE_NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);

	/* The member, when it is there. */
	status = bind_get_option(realm, options, name, &given, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (!given || value == VM_VALUE_UNDEFINED)
		return vm_pin_return(realm->heap, mark, 0);
	status = vm_to_number(realm, value, number);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (!isfinite(*number)) {
		status = vm_throw_type_error(realm, "Failed to construct 'QuotaExceededError': The provided double value is non-finite.");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* Succeeded: the member is read. */
	*present = 1;
	return vm_pin_return(realm->heap, mark, 0);
}

/* Reports the quota (requested 0) or the requested size (1) of a QuotaExceededError, null when it is not known. */
static int
exception_quota_get(
	struct vm_realm *realm,
	vm_value this_value,
	int requested,
	vm_value *result)
{
	struct exception_state *state;
	int known;

	/* The receiver must be a QuotaExceededError. */
	state = exception_state_of(this_value);
	if (state == NULL || !state->is_quota)
		return bind_throw_illegal(realm);

	/* Succeeded: the number, or null. */
	known = requested ? state->has_requested : state->has_quota;
	if (!known)
		*result = VM_VALUE_NULL;
	else
		*result = vm_value_number(requested ? state->requested : state->quota);
	return 0;
}

/* Reports the name (message 0) or the message (1) of a DOMError. */
static int
exception_error_get(
	struct vm_realm *realm,
	vm_value this_value,
	int message,
	vm_value *result)
{
	struct exception_error *state;
	struct vm_object *object;
	struct vm_cell *cell;

	/* The receiver must be a DOMError. */
	if (!vm_value_is_object(this_value))
		return bind_throw_illegal(realm);
	object = vm_object_of(this_value);
	if (object->kind != VM_KIND_PLATFORM || !vm_value_is_cell(object->internal))
		return bind_throw_illegal(realm);
	cell = vm_value_as_cell(object->internal);
	if (cell->type != &exception_error_type)
		return bind_throw_illegal(realm);
	state = (struct exception_error *)cell;

	/* Succeeded: the string. */
	*result = vm_value_cell(message ? state->message : state->name);
	return 0;
}

/* Finds the legacy code of a name, 0 for a name that has none. */
static int
exception_code_of(
	const struct vm_string *name)
{
	size_t index;
	int same;

	/* Each name of the table. */
	for (index = 0; exception_names[index].name != NULL; index++) {
		same = vm_string_equal_ascii(name, exception_names[index].name);
		if (same)
			return exception_names[index].code;
	}

	/* A name without a code. */
	return 0;
}

/* Finds the state of the DOMException a value is, throwing a TypeError otherwise. */
static int
exception_of(
	struct vm_realm *realm,
	vm_value value,
	struct exception_state **state)
{
	struct vm_object *object;
	struct vm_cell *cell;
	int is_object;
	int is_cell;
	int status;

	/* A platform object. */
	is_object = vm_value_is_object(value);
	if (!is_object) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* One the binding made. */
	object = vm_object_of(value);
	if (object->kind != VM_KIND_PLATFORM) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Whose cell is a DOMException's state. */
	is_cell = vm_value_is_cell(object->internal);
	if (!is_cell) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* A cell of the state's type. */
	cell = vm_value_as_cell(object->internal);
	if (cell->type != &exception_state_type) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the state. */
	*state = (struct exception_state *)cell;
	return 0;
}

/* Makes a DOMException from a message and a name, "" and "Error" when not given (new DOMException). */
static int
exception_construct(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_object *prototype;
	struct vm_string *message;
	struct vm_string *name;
	vm_value given;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The message, empty when not given. */
	given = js_argument(args, count, 0);
	message = vm_atom_from_ascii(realm->heap, "");
	if (message == NULL)
		return ENOMEM;
	if (given != VM_VALUE_UNDEFINED) {
		status = bind_to_string(realm, given, &message);
		if (status != 0)
			return status;
	}

	/* The name, Error when not given. */
	given = js_argument(args, count, 1);
	name = vm_atom_from_ascii(realm->heap, "Error");
	if (name == NULL)
		return ENOMEM;
	if (given != VM_VALUE_UNDEFINED) {
		status = bind_to_string(realm, given, &name);
		if (status != 0)
			return status;
	}

	/* The prototype a class that extends DOMException gives. */
	window = bind_window_of(realm);
	status = vm_construct_prototype(realm, realm->new_target, window->prototypes[BIND_DOM_EXCEPTION], &prototype);
	if (status != 0)
		return status;

	/* Succeeded: the exception. */
	status = exception_create(window, prototype, name, message, result);
	if (status != 0)
		return status;
	return 0;
}

/* Reports a DOMException's name (name). */
static int
exception_name_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct exception_state *state;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The exception. */
	status = exception_of(realm, this_value, &state);
	if (status != 0)
		return status;

	/* Succeeded: its name. */
	*result = vm_value_cell(state->name);
	return 0;
}

/* Reports a DOMException's message (message). */
static int
exception_message_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct exception_state *state;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The exception. */
	status = exception_of(realm, this_value, &state);
	if (status != 0)
		return status;

	/* Succeeded: its message. */
	*result = vm_value_cell(state->message);
	return 0;
}

/* Reports a DOMException's legacy code, 0 for a name without one (code). */
static int
exception_code_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct exception_state *state;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The exception. */
	status = exception_of(realm, this_value, &state);
	if (status != 0)
		return status;

	/* Succeeded: its code. */
	*result = vm_value_int32(state->code);
	return 0;
}
