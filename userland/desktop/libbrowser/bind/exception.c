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
 * a plain DOMException.  DOMError, of retired APIs that pages still test
 * for, is a name and a message.  The interface objects of both are the
 * surface table's (bind/surface.c).
 */

#include "bind/internal.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/*
 * The state of a DOMException: its name and message (strings) and its
 * code; for a QuotaExceededError (is_quota), the quota and the requested
 * size, each only when has_quota or has_requested says it is known.
 */
struct exception_state {
	struct vm_cell cell;
	struct vm_string *name;
	struct vm_string *message;
	int code;
	int is_quota;
	int has_quota;
	int has_requested;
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

static void exception_trace(struct vm_heap *heap, struct vm_cell *cell);
static void exception_error_trace(struct vm_heap *heap, struct vm_cell *cell);
static int exception_create_named(struct bind_window *window, struct vm_string *name, struct vm_string *message, vm_value *value);
static int exception_create(struct bind_window *window, struct vm_object *prototype, struct vm_string *name, struct vm_string *message, vm_value *value);
static int exception_surface_prototype(struct bind_window *window, const char *name, struct vm_object **prototype);
static struct exception_state *exception_state_of(vm_value value);
static int exception_quota_option(struct vm_realm *realm, vm_value options, const char *name, int *present, double *number);
static int exception_quota_get(struct vm_realm *realm, vm_value this_value, int requested, vm_value *result);
static int exception_error_string(struct vm_realm *realm, const vm_value *args, unsigned count, unsigned index, struct vm_string **string);
static int exception_error_get(struct vm_realm *realm, vm_value this_value, int message, vm_value *result);
static int exception_code_of(const struct vm_string *name);
static int exception_of(struct vm_realm *realm, vm_value value, struct exception_state **state);
static int exception_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int exception_name_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int exception_message_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int exception_code_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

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
	message_string = vm_string_from_utf8(realm->heap, message, strlen(message));
	if (message_string == NULL)
		return ENOMEM;

	/* The exception. */
	status = exception_create_named(window, name_string, message_string, &exception);
	if (status != 0)
		return status;

	/* Succeeded: it is thrown. */
	status = vm_throw(realm, exception);
	return status;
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

	/* The options: a dictionary of quota and requested, read in that order. */
	options = js_argument(args, count, 1);
	if (options != VM_VALUE_UNDEFINED && options != VM_VALUE_NULL && !vm_value_is_object(options))
		return vm_throw_type_error(realm, "Failed to construct 'QuotaExceededError': The provided value is not of type 'QuotaExceededErrorOptions'.");
	status = exception_quota_option(realm, options, "quota", &has_quota, &quota);
	if (status != 0)
		return status;
	status = exception_quota_option(realm, options, "requested", &has_requested, &requested);
	if (status != 0)
		return status;

	/* Neither is negative, and what was requested is not less than the quota. */
	if (has_quota && quota < 0.0)
		return vm_throw_range_error(realm, "Failed to construct 'QuotaExceededError': The quota must not be negative.");
	if (has_requested && requested < 0.0)
		return vm_throw_range_error(realm, "Failed to construct 'QuotaExceededError': The requested value must not be negative.");
	if (has_quota && has_requested && requested < quota)
		return vm_throw_range_error(realm, "Failed to construct 'QuotaExceededError': The requested value must not be less than the quota.");

	/* The prototype, a class's that extends the interface or the interface's. */
	window = bind_window_of(realm);
	status = exception_surface_prototype(window, "QuotaExceededError", &fallback);
	if (status != 0)
		return status;
	status = vm_construct_prototype(realm, realm->new_target, fallback, &prototype);
	if (status != 0)
		return status;

	/* The exception, with its quota. */
	name = vm_atom_from_ascii(realm->heap, "QuotaExceededError");
	if (name == NULL)
		return ENOMEM;
	status = exception_create(window, prototype, name, message, result);
	if (status != 0)
		return status;
	made = (struct vm_object *)vm_value_as_cell(*result);
	state = (struct exception_state *)vm_value_as_cell(made->internal);
	state->is_quota = 1;
	state->has_quota = has_quota;
	state->quota = quota;
	state->has_requested = has_requested;
	state->requested = requested;

	/* Succeeded: the exception is made. */
	return 0;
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
	int status;

	UNUSED_PARAMETER(this_value);

	/* The name is required. */
	if (count < 1U)
		return vm_throw_type_error(realm, "Failed to construct 'DOMError': 1 argument required, but only 0 present.");
	status = exception_error_string(realm, args, count, 0U, &name);
	if (status != 0)
		return status;
	status = exception_error_string(realm, args, count, 1U, &message);
	if (status != 0)
		return status;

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
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct exception_state *state;

	/* The two strings. */
	state = (struct exception_state *)cell;
	if (state->name != NULL)
		vm_heap_mark(heap, &state->name->cell);
	if (state->message != NULL)
		vm_heap_mark(heap, &state->message->cell);
}

/* Marks a DOMError's name and message. */
static void
exception_error_trace(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct exception_error *state;

	/* The two strings. */
	state = (struct exception_error *)cell;
	if (state->name != NULL)
		vm_heap_mark(heap, &state->name->cell);
	if (state->message != NULL)
		vm_heap_mark(heap, &state->message->cell);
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
	if (quota) {
		made = (struct vm_object *)vm_value_as_cell(*value);
		state = (struct exception_state *)vm_value_as_cell(made->internal);
		state->is_quota = 1;
	}

	/* Succeeded: the exception is made. */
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
	state->code = exception_code_of(name);
	state->is_quota = 0;
	state->has_quota = 0;
	state->has_requested = 0;

	/* The object with the prototype. */
	object = vm_object_create(window->realm->heap, prototype);
	if (object == NULL)
		return ENOMEM;
	object->kind = VM_KIND_PLATFORM;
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
	object = (struct vm_object *)vm_value_as_cell(value);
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
	int status;

	/* Nothing given: not there. */
	*present = 0;
	*number = 0.0;
	if (options == VM_VALUE_UNDEFINED || options == VM_VALUE_NULL)
		return 0;

	/* The member, when it is there. */
	status = bind_get_option(realm, options, name, &given, &value);
	if (status != 0)
		return status;
	if (!given || value == VM_VALUE_UNDEFINED)
		return 0;
	status = vm_to_number(realm, value, number);
	if (status != 0)
		return status;
	if (!isfinite(*number))
		return vm_throw_type_error(realm, "Failed to construct 'QuotaExceededError': The provided double value is non-finite.");

	/* Succeeded: the member is read. */
	*present = 1;
	return 0;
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

/* Reads a DOMString argument of DOMError's constructor, the empty string when not given. */
static int
exception_error_string(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	unsigned index,
	struct vm_string **string)
{
	vm_value given;
	int status;

	/* The empty string when not given. */
	given = js_argument(args, count, index);
	*string = vm_atom_from_ascii(realm->heap, "");
	if (*string == NULL)
		return ENOMEM;
	if (given == VM_VALUE_UNDEFINED && index > 0U)
		return 0;

	/* The argument as a string. */
	status = bind_to_string(realm, given, string);
	if (status != 0)
		return status;

	/* Succeeded: the string is read. */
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
	object = (struct vm_object *)vm_value_as_cell(this_value);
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
	object = (struct vm_object *)vm_value_as_cell(value);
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
