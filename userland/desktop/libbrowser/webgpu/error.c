/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The errors of a WebGPU device: an error goes into the innermost scope that
 * catches its kind, which keeps only the first, or else to the page as an
 * uncaptured error.  A lost device raises none.
 */

#include "webgpu/device.h"

#include "webgpu/session.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The room past the kept length, so that the cut of an over-long text falls inside what was formatted. */
#define WEBGPU_ERROR_SPARE	8U

static struct webgpu_error_scope *webgpu_errors_scope(struct webgpu_device *device, enum webgpu_error type);

/*
 * Raises one error of a device with a message made of a format.
 */
void
webgpu_report(
	struct webgpu_device *device,
	enum webgpu_error type,
	const char *format,
	...)
{
	struct webgpu_error_scope *scope;
	struct webgpu_reply reply;
	char message[WEBGPU_ERROR_ROOM + WEBGPU_ERROR_SPARE];
	va_list arguments;

	/* Nothing observes the errors of a lost device. */
	if (device->lost != 0)
		return;

	/* The innermost scope that catches this kind, if there is one. */
	scope = webgpu_errors_scope(device, type);

	/* A scope that has one already keeps it. */
	if (scope != NULL && scope->error != WEBGPU_ERROR_NONE)
		return;

	/* Makes the message. */
	va_start(arguments, format);
	vsnprintf(message, sizeof(message), format, arguments);
	va_end(arguments);

	/* The scope keeps it until it is popped; without memory it keeps no message. */
	if (scope != NULL) {
		scope->error = type;
		scope->text = webgpu_text_copy(message, WEBGPU_ERROR_ROOM - 1U);
		return;
	}

	/* No scope catches it, so the page hears of it. */
	memset(&reply, 0, sizeof(reply));
	reply.kind = WEBGPU_REPLY_ERROR;
	reply.error = type;
	reply.token = device->token;
	reply.text = webgpu_text_copy(message, WEBGPU_ERROR_ROOM - 1U);
	webgpu_session_reply(device->session, &reply);
}

/*
 * Turns what a backend function reports into the error of a device: no memory
 * is an out-of-memory error, a thing it cannot do an internal error with why,
 * and anything else loses the session.
 */
void
webgpu_report_failure(
	struct webgpu_device *device,
	int error,
	const char *why)
{
	/* The GPU had no room. */
	if (error == ENOMEM) {
		webgpu_report(device, WEBGPU_ERROR_MEMORY, "out of memory");
		return;
	}

	/* The implementation cannot do it. */
	if (error == ENOTSUP) {
		webgpu_report(device, WEBGPU_ERROR_INTERNAL, "%s", why);
		return;
	}

	/* The GPU is gone, and every device of the session with it. */
	webgpu_session_lose(device->session, "the GPU was lost");
}

/*
 * Pushes a scope that catches one kind of error.  A device that cannot keep
 * the stack of scopes is lost, since a later pop would answer for another
 * scope.
 */
void
webgpu_errors_push(
	struct webgpu_device *device,
	enum webgpu_error filter)
{
	struct webgpu_error_scope scope;
	int error;

	/* A lost device pops nothing but "no error". */
	if (device->lost != 0)
		return;

	/* A page that only pushes must not fill the memory. */
	if (device->scopes.count >= WEBGPU_SCOPES_MOST) {
		webgpu_device_lose(device, 0, "too many error scopes");
		return;
	}

	/* The new scope has caught nothing. */
	memset(&scope, 0, sizeof(scope));
	scope.filter = filter;
	error = wb_vector_push(&device->scopes, &scope);
	if (error != 0)
		webgpu_device_lose(device, 0, "out of memory");
}

/*
 * Pops the innermost scope and answers the promise with a SCOPE reply: the
 * error it caught, or none.  state is 1 when there was no scope.  A lost device
 * answers that there was no error.
 */
void
webgpu_errors_pop(
	struct webgpu_device *device,
	uint64_t promise)
{
	struct webgpu_error_scope *scope;
	struct webgpu_reply reply;

	/* The reply answers the promise. */
	memset(&reply, 0, sizeof(reply));
	reply.kind = WEBGPU_REPLY_SCOPE;
	reply.token = promise;

	/* There is a scope to answer from, or the pop is refused; a lost device does neither. */
	if (device->lost == 0) {
		if (device->scopes.count == 0) {
			reply.state = 1;
		} else {
			scope = wb_vector_at(&device->scopes, device->scopes.count - 1U);
			reply.error = scope->error;
			reply.text = scope->text;
			wb_vector_pop(&device->scopes);
		}
	}

	/* Sends the answer, which takes the scope's message over. */
	webgpu_session_reply(device->session, &reply);
}

/*
 * Drops every scope of a device and what each has caught.
 */
void
webgpu_errors_release(
	struct webgpu_device *device)
{
	struct webgpu_error_scope *scope;
	size_t index;

	/* Frees the message of each. */
	for (index = 0; index < device->scopes.count; index++) {
		scope = wb_vector_at(&device->scopes, index);
		free(scope->text);
	}

	/* The stack is empty. */
	wb_vector_clear(&device->scopes);
}

/* Finds the innermost scope that catches a kind of error; NULL when none does. */
static struct webgpu_error_scope *
webgpu_errors_scope(
	struct webgpu_device *device,
	enum webgpu_error type)
{
	struct webgpu_error_scope *scope;
	size_t index;

	/* Looks from the innermost scope outward. */
	for (index = device->scopes.count; index > 0; index--) {
		scope = wb_vector_at(&device->scopes, index - 1U);
		if (scope->filter == type)
			return scope;
	}

	/* No scope catches the kind. */
	return NULL;
}
