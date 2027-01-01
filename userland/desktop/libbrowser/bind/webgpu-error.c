/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The errors of WebGPU as a page sees them: GPUError and its three
 * interfaces, a device's pushErrorScope and popErrorScope, and the
 * uncapturederror event of an error no scope caught.
 *
 * The device's thread keeps the scopes; a pop is answered with what the
 * innermost one caught, and an error no scope catches comes as an ERROR reply
 * of its device.  Each such reply becomes a task of its own, which dispatches
 * the event at the device and, unless a listener cancels it, writes a line on
 * the console.  A device whose object went has the line written only, and a
 * lost or destroyed device raises nothing.  A device writes so many lines and
 * no more.
 */

#include "bind/webgpu-internal.h"

#include "bind/surface.h"
#include "js/builtin.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The interface of each kind of error, by enum webgpu_error; NONE has none. */
static const char *const gpu_error_interfaces[] = {
	NULL,
	"GPUValidationError",
	"GPUOutOfMemoryError",
	"GPUInternalError"
};

/* The name of each kind on the console and of each filter of a scope, by enum webgpu_error. */
static const char *const gpu_error_names[] = {
	NULL,
	"validation",
	"out-of-memory",
	"internal"
};

static int gpu_error_construct(struct vm_realm *realm, enum webgpu_error error, const vm_value *args, unsigned count, vm_value *result);
static int gpu_error_object(struct vm_realm *realm, vm_value prototype, vm_value message, vm_value *result);
static int gpu_error_filter(struct vm_realm *realm, const vm_value *args, unsigned count, enum webgpu_error *filter);
static int gpu_scope_settle(struct vm_realm *realm, struct webgpu_event *event, vm_value subject, vm_value promise);
static int gpu_uncaptured_settle(struct vm_realm *realm, struct webgpu_event *event, vm_value subject, vm_value promise);
static void gpu_error_console(struct bind_window *window, uint32_t *written, enum webgpu_error error, const char *text);

/*
 * Makes the GPUError of an error of a kind in a realm, its message the text
 * (NULL for the empty one); WEBGPU_ERROR_NONE gives null.  0, ENOMEM or
 * VM_THROWN.
 */
int
gpu_error_make(
	struct vm_realm *realm,
	enum webgpu_error error,
	const char *text,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_object *found;
	vm_value prototype;
	vm_value message;
	uint32_t number;
	size_t length;
	size_t mark;
	int status;

	/* No error is null. */
	*result = VM_VALUE_NULL;
	if (error == WEBGPU_ERROR_NONE || (size_t)error >= sizeof(gpu_error_interfaces) / sizeof(gpu_error_interfaces[0]))
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	prototype = VM_VALUE_UNDEFINED;
	message = VM_VALUE_UNDEFINED;
	vm_pin_local(realm->heap, &prototype);
	vm_pin_local(realm->heap, &message);

	/* The prototype of the kind's interface in the realm's window. */
	window = bind_window_of(realm);
	status = bind_surface_number(gpu_error_interfaces[error], &number);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	found = NULL;
	status = bind_surface_prototype(window, number, &found);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	prototype = vm_value_cell(found);

	/* The message, and the object. */
	length = text == NULL ? 0U : strlen(text);
	status = gpu_text_string(realm, text, length, &message);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = gpu_error_object(realm, prototype, message, result);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the error. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * new GPUValidationError(message).
 */
int
bind_webgpu_construct_validation(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(this_value);
	status = gpu_error_construct(realm, WEBGPU_ERROR_VALIDATION, args, count, result);

	/* Reports the error object made. */
	return status;
}

/*
 * new GPUOutOfMemoryError(message).
 */
int
bind_webgpu_construct_memory(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(this_value);
	status = gpu_error_construct(realm, WEBGPU_ERROR_MEMORY, args, count, result);

	/* Reports the error object made. */
	return status;
}

/*
 * new GPUInternalError(message).
 */
int
bind_webgpu_construct_internal(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(this_value);
	status = gpu_error_construct(realm, WEBGPU_ERROR_INTERNAL, args, count, result);

	/* Reports the error object made. */
	return status;
}

/*
 * Tells whether a value is a GPUError of any kind.
 */
int
bind_webgpu_is_error(
	vm_value value)
{
	return gpu_body_of(value, GPU_OBJECT_ERROR) != NULL;
}

/*
 * GPUError.message.
 */
int
gpu_error_message(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct gpu_body *body;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a GPUError has it. */
	body = gpu_body_of(this_value, GPU_OBJECT_ERROR);
	if (body == NULL)
		return bind_throw_illegal(realm);
	*result = body->parts[GPU_OBJECT_ERROR];

	/* Succeeded: the message. */
	return 0;
}

/*
 * GPUDevice.pushErrorScope(filter): the errors of the filter's kind are caught
 * until the matching popErrorScope.
 */
int
gpu_push_error_scope(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct webgpu_command_errors_push command;
	const struct gpu_body *body;
	enum webgpu_error filter;
	int status;

	/* Only a device has it. */
	body = gpu_body_of(this_value, GPU_OBJECT_DEVICE);
	if (body == NULL)
		return bind_throw_illegal(realm);
	*result = VM_VALUE_UNDEFINED;

	/* The filter, whose conversion may run script. */
	status = gpu_error_filter(realm, args, count, &filter);
	if (status != 0)
		return status;

	/* A husk keeps no scopes; a destroyed device's thread ignores the push. */
	if (body->record == NULL || body->handle == NULL)
		return 0;
	memset(&command, 0, sizeof(command));
	command.device = (struct webgpu_device *)(void *)body->handle;
	command.filter = filter;
	webgpu_client_put(body->record->client, WEBGPU_OP_ERRORS_PUSH, &command, sizeof(command), NULL, 0U);
	gpu_queued(body->record);

	/* Succeeded: the scope is pushed. */
	return 0;
}

/*
 * GPUDevice.popErrorScope(): resolves with the first error the innermost scope
 * caught, or null, and also null once the device is lost.
 */
int
gpu_pop_error_scope(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct webgpu_command_promise command;
	const struct gpu_body *body;
	struct gpu_record *record;
	struct bind_window *window;
	struct gpu_window *held;
	uint64_t number;
	vm_value self;
	size_t mark;
	int full;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A this that is no device rejects. */
	body = gpu_body_of(this_value, GPU_OBJECT_DEVICE);
	if (body == NULL) {
		status = bind_throw_illegal(realm);
		return gpu_rejected_thrown(realm, status, result);
	}

	/* A husk has no scopes to answer from. */
	record = body->record;
	window = body->window;
	if (record == NULL || body->handle == NULL || window == NULL || window->detached) {
		status = bind_throw_dom(realm, "OperationError", "Failed to execute 'popErrorScope' on 'GPUDevice': The device's window is gone.");
		return gpu_rejected_thrown(realm, status, result);
	}

	/* A window waits for so many promises and no more. */
	held = window->webgpu;
	full = 0;
	if (held != NULL)
		full = gpu_wait_full(held);
	if (full) {
		status = bind_throw_dom(realm, "OperationError", "Failed to execute 'popErrorScope' on 'GPUDevice': Too many promises are pending.");
		return gpu_rejected_thrown(realm, status, result);
	}

	/* The device's thread answers with what the scope caught. */
	number = webgpu_client_promise(record->client, WEBGPU_REPLY_SCOPE);
	if (number == 0U)
		return ENOMEM;
	memset(&command, 0, sizeof(command));
	command.device = (struct webgpu_device *)(void *)body->handle;
	command.promise = number;
	webgpu_client_put(record->client, WEBGPU_OP_ERRORS_POP, &command, sizeof(command), NULL, 0U);
	gpu_queued(record);

	/* The promise, in the device's realm. */
	mark = vm_pin_enter(realm->heap);
	self = this_value;
	vm_pin_argument(realm->heap, &self);
	status = gpu_wait_add(window->realm, record, number, self, gpu_scope_settle, result);
	if (status != 0)
		webgpu_client_settle(record->client, number);

	/* Reports whether the promise waits. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * GPUDevice.onuncapturederror, as every event handler attribute reads it.
 */
int
gpu_uncaptured_handler(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_string *type;
	vm_value device;
	size_t mark;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a device has it. */
	if (gpu_body_of(this_value, GPU_OBJECT_DEVICE) == NULL)
		return bind_throw_illegal(realm);

	/* Keeps in a slot the device, read after the atom, whose making may collect. */
	mark = vm_pin_enter(realm->heap);
	device = this_value;
	vm_pin_argument(realm->heap, &device);
	type = vm_atom_from_ascii(realm->heap, "uncapturederror");
	if (type == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	status = bind_handler_value(bind_window_of(realm), device, type, result);

	/* Succeeded or not: the handler, or null. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * Sets GPUDevice.onuncapturederror, as every event handler attribute is set.
 */
int
gpu_uncaptured_handler_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_string *type;
	vm_value device;
	size_t mark;
	int status;

	/* Only a device has it. */
	if (gpu_body_of(this_value, GPU_OBJECT_DEVICE) == NULL)
		return bind_throw_illegal(realm);
	*result = VM_VALUE_UNDEFINED;

	/* Keeps in a slot the device, read after the atom, whose making may collect. */
	mark = vm_pin_enter(realm->heap);
	device = this_value;
	vm_pin_argument(realm->heap, &device);
	type = vm_atom_from_ascii(realm->heap, "uncapturederror");
	if (type == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	status = bind_handler_put(bind_window_of(realm), device, type, js_argument(args, count, 0));

	/* Succeeded or not: the handler is set. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * Takes an ERROR reply of a record's client: asks for the task of its event at
 * the device, or writes its line when the device's object went.  Nothing is
 * allocated in the heap; the event's text is taken.
 */
void
gpu_errors_uncaptured(
	struct gpu_record *record,
	struct webgpu_event *event)
{
	const struct gpu_body *body;
	struct gpu_device *own;
	struct gpu_window *held;
	struct bind_window *window;
	size_t index;
	int error;

	/* The device's object, when it lives. */
	body = gpu_device_find(record, event->token);

	/* A lost or destroyed device raises nothing. */
	own = body == NULL ? NULL : body->own;
	if (own != NULL && (own->lost || own->destroyed)) {
		free(event->text);
		free(event->data);
		return;
	}

	/* A task of its window dispatches the event; the wait takes the text. */
	held = NULL;
	if (body != NULL && body->window != NULL)
		held = body->window->webgpu;
	if (held != NULL) {
		free(event->data);
		event->data = NULL;
		(void)gpu_wait_post(held, body->device, gpu_uncaptured_settle, event);
		return;
	}

	/* A device with no object left is told of on the console of a window of its record. */
	window = NULL;
	error = wb_static_mutex_lock(&webgpu_lock);
	if (error == 0) {
		for (held = gpu_windows; held != NULL && window == NULL; held = held->next) {
			for (index = 0; index < GPU_WINDOW_RECORDS; index++) {
				if (held->records[index] == record && !held->forgotten)
					window = held->window;
			}
		}
		wb_static_mutex_unlock(&webgpu_lock);
	}
	if (window != NULL)
		gpu_error_console(window, &record->reported, event->error, event->text);
	free(event->text);
	free(event->data);
}

/* What new of one kind of GPUError does: an error of the message, whose prototype may be a class's that extends the kind's. */
static int
gpu_error_construct(
	struct vm_realm *realm,
	enum webgpu_error error,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_object *fallback;
	struct vm_object *prototype;
	struct vm_string *string;
	char said[160];
	vm_value message;
	vm_value chosen;
	uint32_t number;
	size_t mark;
	int status;

	/* The message is required. */
	if (count < 1U) {
		snprintf(said, sizeof(said), "Failed to construct '%s': 1 argument required, but only 0 present.", gpu_error_interfaces[error]);
		return vm_throw_type_error(realm, said);
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	message = VM_VALUE_UNDEFINED;
	chosen = VM_VALUE_UNDEFINED;
	vm_pin_local(realm->heap, &message);
	vm_pin_local(realm->heap, &chosen);

	/* The message's string. */
	status = bind_to_string(realm, args[0], &string);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	message = vm_value_cell(string);

	/* The prototype, a class's that extends the interface or the interface's. */
	window = bind_window_of(realm);
	status = bind_surface_number(gpu_error_interfaces[error], &number);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	fallback = NULL;
	status = bind_surface_prototype(window, number, &fallback);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = vm_construct_prototype(realm, realm->new_target, fallback, &prototype);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	chosen = vm_value_cell(prototype);

	/* Succeeded or not: the error object. */
	status = gpu_error_object(realm, chosen, message, result);
	return vm_pin_return(realm->heap, mark, status);
}

/* Makes a GPUError object of a prototype with a message string. */
static int
gpu_error_object(
	struct vm_realm *realm,
	vm_value prototype,
	vm_value message,
	vm_value *result)
{
	struct gpu_body *body;
	vm_value kept;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	kept = message;
	vm_pin_argument(realm->heap, &kept);

	/* An object of no run, whose body keeps the message. */
	status = gpu_body_make_of(realm, GPU_OBJECT_ERROR, prototype, NULL, NULL, &body, result);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	vm_write(realm->heap, &body->cell, &body->parts[GPU_OBJECT_ERROR], kept);

	/* Succeeded: the error. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Reads the GPUErrorFilter argument of pushErrorScope. */
static int
gpu_error_filter(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	enum webgpu_error *filter)
{
	struct vm_string *string;
	size_t index;
	int matched;
	int status;

	/* The filter is required. */
	if (count < 1U)
		return vm_throw_type_error(realm, "Failed to execute 'pushErrorScope' on 'GPUDevice': 1 argument required, but only 0 present.");
	status = bind_to_string(realm, args[0], &string);
	if (status != 0)
		return status;

	/* One of the three names. */
	for (index = WEBGPU_ERROR_VALIDATION; index <= WEBGPU_ERROR_INTERNAL; index++) {
		matched = vm_string_equal_ascii(string, gpu_error_names[index]);
		if (matched) {
			*filter = (enum webgpu_error)index;
			return 0;
		}
	}
	return vm_throw_type_error(realm, "Failed to execute 'pushErrorScope' on 'GPUDevice': The provided value is not a valid enum value of type GPUErrorFilter.");
}

/* The task of a pop: resolves with the error caught or null, or rejects when there was no scope. */
static int
gpu_scope_settle(
	struct vm_realm *realm,
	struct webgpu_event *event,
	vm_value subject,
	vm_value promise)
{
	vm_value caught;
	vm_value settled;
	size_t mark;
	int status;

	UNUSED_PARAMETER(subject);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	settled = promise;
	caught = VM_VALUE_NULL;
	vm_pin_argument(realm->heap, &settled);
	vm_pin_argument(realm->heap, &caught);

	/* Nothing to pop. */
	if (event != NULL && event->state != 0U) {
		status = gpu_reject_dom(realm, settled, "OperationError", "Failed to execute 'popErrorScope' on 'GPUDevice': There is no error scope to pop.");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* The error the scope caught, or none. */
	if (event != NULL) {
		status = gpu_error_make(realm, event->error, event->text, &caught);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}
	status = vm_promise_resolve(realm, settled, caught);

	/* Reports the settling. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * The task of an uncaptured error: dispatches uncapturederror at the device,
 * and writes its line unless a listener cancels the event.
 */
static int
gpu_uncaptured_settle(
	struct vm_realm *realm,
	struct webgpu_event *event,
	vm_value subject,
	vm_value promise)
{
	const struct gpu_body *body;
	struct gpu_device *own;
	struct bind_window *window;
	struct bind_event *made;
	vm_value device;
	vm_value error;
	vm_value value;
	size_t mark;
	int canceled;
	int status;

	UNUSED_PARAMETER(promise);

	/* A device lost or destroyed since raises nothing. */
	body = gpu_body_of(subject, GPU_OBJECT_DEVICE);
	if (body == NULL || event == NULL)
		return 0;
	own = body->own;
	if (own->lost || own->destroyed)
		return 0;
	window = bind_window_of(realm);
	if (window->detached)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	device = subject;
	error = VM_VALUE_UNDEFINED;
	value = VM_VALUE_UNDEFINED;
	vm_pin_argument(realm->heap, &device);
	vm_pin_local(realm->heap, &error);
	vm_pin_local(realm->heap, &value);

	/* The event with its error. */
	status = gpu_error_make(realm, event->error, event->text, &error);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = bind_surface_gpu_event(window, error, &value, &made);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The listeners, which may cancel it, and may end the window. */
	canceled = 0;
	status = bind_dispatch(window, device, value, &canceled);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (!canceled && !window->detached)
		gpu_error_console(window, &own->reported, event->error, event->text);

	/* Succeeded: the page was told. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Writes the line of an uncaptured error on a window's console, while the count it keeps allows. */
static void
gpu_error_console(
	struct bind_window *window,
	uint32_t *written,
	enum webgpu_error error,
	const char *text)
{
	char line[GPU_ERROR_LINE_MOST + 4U];	/* with the rest of a character the cut falls in */
	size_t length;

	/* So many lines, then one that says the rest are not shown. */
	if (*written > GPU_ERRORS_SHOWN)
		return;
	(*written)++;
	if (*written > GPU_ERRORS_SHOWN) {
		bind_console(window, BIND_CONSOLE_WARN, "WebGPU: further errors of this device are not shown.");
		return;
	}

	/* The line, cut before the character that would go past the most. */
	length = (size_t)snprintf(line, sizeof(line), "WebGPU: uncaptured %s error: %s",
	    error == WEBGPU_ERROR_NONE ? "unknown" : gpu_error_names[error], text == NULL ? "" : text);
	if (length > GPU_ERROR_LINE_MOST) {
		length = GPU_ERROR_LINE_MOST;
		while (length > 0U && ((unsigned char)line[length] & 0xc0U) == 0x80U)
			length--;
		line[length] = '\0';
	}
	bind_console(window, BIND_CONSOLE_WARN, line);
}
