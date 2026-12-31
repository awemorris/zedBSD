/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A session: one run of the device timeline, with the backend it works on, the
 * adapter it offers, the devices that are open and the way its answers go back
 * to the page.
 *
 * Every answer is a reply handed to the session's reply function; nothing is
 * returned to whoever called.  A reply that cannot be handed over makes the
 * session broken, and it must end.
 *
 * Only the thread that runs the device timeline touches a session.
 */

#ifndef KEILAND_BROWSER_WEBGPU_SESSION_H
#define KEILAND_BROWSER_WEBGPU_SESSION_H

#include "base/base.h"
#include "webgpu/limits.h"
#include "webgpu/object.h"

#include <stddef.h>
#include <stdint.h>

struct webgpu_backend;
struct webgpu_buffer;
struct webgpu_device;

/* What a reply answers. */
enum webgpu_reply_kind {
	WEBGPU_REPLY_ADAPTER,
	WEBGPU_REPLY_DEVICE,
	WEBGPU_REPLY_LOST,
	WEBGPU_REPLY_ERROR,
	WEBGPU_REPLY_SCOPE,
	WEBGPU_REPLY_MAPPED,
	WEBGPU_REPLY_DONE,
	WEBGPU_REPLY_PIPELINE,
	WEBGPU_REPLY_INFORMATION
};

/*
 * One answer to the page.  The reply function takes text and data over, so an
 * instance on the stack of its sender is only read during the call.
 *
 * state is 1 for a LOST reply of a destroyed device (0 for an unknown loss)
 * and for a SCOPE reply when there was no scope to pop.
 */
struct webgpu_reply {
	enum webgpu_reply_kind kind;
	enum webgpu_error error;
	uint32_t state;			/* by kind */
	uint64_t token;			/* the promise's number, or the device's for LOST and ERROR */
	char *text;			/* owned */
	void *data;			/* owned */
	size_t size;
};

/* The data of a reply that tells the page what an adapter or a device can do. */
struct webgpu_capabilities {
	uint32_t features;
	struct webgpu_limits limits;
};

/* What a wait is for. */
enum webgpu_wait_kind {
	WEBGPU_WAIT_MAP,
	WEBGPU_WAIT_DONE
};

/*
 * One promise that waits for the GPU to reach a serial.  It holds its device,
 * and a map's wait its buffer, until it is answered or dropped.
 */
struct webgpu_wait {
	uint64_t serial;
	enum webgpu_wait_kind kind;
	uint64_t promise;
	struct webgpu_device *device;
	struct webgpu_buffer *buffer;	/* NULL for DONE */
};

/* One run of the device timeline; it lives until webgpu_session_release. */
struct webgpu_session {
	const struct webgpu_backend *backend;
	void *native;
	int (*reply)(void *context, const struct webgpu_reply *reply);	/* takes text and data over: 0 or ENOMEM */
	void *context;
	uint32_t features;		/* the adapter's */
	struct webgpu_limits limits;
	struct wb_vector devices;	/* struct webgpu_device *: those that are not over */
	struct wb_vector waits;		/* struct webgpu_wait: what waits for a serial, in the order it was asked */
	struct wb_vector shapes;	/* the group layout shapes in use, ordered (layout-shape.c) */
	struct wb_vector modules;	/* struct webgpu_module *: not looked at yet, in the order they were made, each held */
	uint64_t next_shape;		/* the last shape number given out */
	uint64_t next_id;
	uint64_t completed;
	uint8_t lost;
	uint8_t broken;			/* a reply could not be made: the session must end */
};

/*
 * The session (session.c).  webgpu_session_init leaves the adapter with no
 * features and the default limits; the caller fills in what it really has.
 * Every object of the session is released before the session is.
 */
void webgpu_session_init(struct webgpu_session *session, const struct webgpu_backend *backend, void *native, int (*reply)(void *context, const struct webgpu_reply *reply), void *context);
void webgpu_session_release(struct webgpu_session *session);
void webgpu_session_lose(struct webgpu_session *session, const char *text);
void webgpu_session_reply(struct webgpu_session *session, struct webgpu_reply *reply);
void webgpu_session_forget(struct webgpu_session *session, const struct webgpu_device *device);

/* The modules whose reading is not looked at yet (module.c). */
void webgpu_session_settle(struct webgpu_session *session);
void webgpu_session_unsettled_drop(struct webgpu_session *session);

/* The waits for the GPU (wait.c), and the queue's onSubmittedWorkDone. */
int webgpu_session_wait(struct webgpu_session *session, const struct webgpu_wait *wait);
void webgpu_session_complete(struct webgpu_session *session, uint64_t serial);
void webgpu_session_unwait(struct webgpu_session *session, const struct webgpu_buffer *buffer);
void webgpu_session_waits_lost(struct webgpu_session *session, struct webgpu_device *device);
void webgpu_session_waits_drop(struct webgpu_session *session);
void webgpu_queue_done(struct webgpu_device *device, uint64_t promise);

#endif
