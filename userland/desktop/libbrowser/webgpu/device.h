/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A WebGPU device: opening one with the features and limits a page asks for,
 * losing it, and its errors and error scopes.
 *
 * A device is an object like the others, held by the page's handle and by
 * every object made from it.  A lost device stays lost: it raises no error,
 * and its objects cannot be used.
 */

#ifndef KEILAND_BROWSER_WEBGPU_DEVICE_H
#define KEILAND_BROWSER_WEBGPU_DEVICE_H

#include "base/base.h"
#include "webgpu/limits.h"
#include "webgpu/object.h"

#include <stdint.h>

/* The most devices a session has open at once. */
#define WEBGPU_DEVICES_MOST	16U

/* The most error scopes of a device; a push past it loses the device. */
#define WEBGPU_SCOPES_MOST	65536U

/* The room the text of an error is made in; the most that is kept is one byte less. */
#define WEBGPU_ERROR_ROOM	512U

struct webgpu_session;

/*
 * One error scope of a device: what kind of error it catches, and the first one
 * it has caught.  It lives from its push to its pop, or to the loss of its
 * device.
 */
struct webgpu_error_scope {
	enum webgpu_error filter;
	enum webgpu_error error;	/* WEBGPU_ERROR_NONE until one is caught */
	char *text;			/* owned; NULL when there is no message */
};

/* One limit a page asks for. */
struct webgpu_limit_request {
	uint32_t name, length;		/* the name's place in the text of the descriptor */
	uint64_t value;
};

/* What a page asks of requestDevice. */
struct webgpu_device_descriptor {
	uint32_t features;		/* bits; one the page named that is not known never comes here */
	const struct webgpu_limit_request *limits;
	uint32_t limit_count;
	const char *text;
	int compatibility;
	const char *label;
};

/* A device; see the comment above. */
struct webgpu_device {
	struct webgpu_object object;
	struct webgpu_session *session;
	uint64_t token;			/* the page's number for it, which the replies carry */
	uint32_t features;
	struct webgpu_limits limits;
	struct wb_vector scopes;	/* struct webgpu_error_scope: the innermost last */
	struct wb_vector forms;		/* struct webgpu_form *: the shapes of its pipelines' descriptors (set-form.c) */
	struct webgpu_object *resources;	/* its buffers, textures and query sets that are not freed (object.c) */
	uint8_t lost;
};

/* Opening and losing a device (device.c). */
void webgpu_device_open(struct webgpu_session *session, struct webgpu_device *device, uint64_t token, uint64_t promise, const struct webgpu_device_descriptor *descriptor);
void webgpu_device_lose(struct webgpu_device *device, int destroyed, const char *text);
void webgpu_device_free(struct webgpu_object *object);

/* The errors of a device (error.c). */
void webgpu_report(struct webgpu_device *device, enum webgpu_error type, const char *format, ...) PORTABLE_PRINTF(3, 4);
void webgpu_report_failure(struct webgpu_device *device, int error, const char *why);
void webgpu_errors_push(struct webgpu_device *device, enum webgpu_error filter);
void webgpu_errors_pop(struct webgpu_device *device, uint64_t promise);
void webgpu_errors_release(struct webgpu_device *device);

#endif
