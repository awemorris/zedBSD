/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The promises that wait for the GPU: mapAsync and onSubmittedWorkDone.
 *
 * Each waits for a serial of the backend, in the order it was asked.  When the
 * serials complete, those whose serial is reached are answered in that order,
 * so a map asked before an onSubmittedWorkDone settles before it.  A lost
 * device ends its waits: a map is rejected, the rest resolve.
 *
 * A wait holds its device, and a map's wait its buffer, until it is answered
 * or dropped.
 */

#include "webgpu/session.h"

#include "webgpu/backend.h"
#include "webgpu/buffer.h"
#include "webgpu/device.h"

#include <errno.h>
#include <string.h>

static void webgpu_wait_take(struct webgpu_session *session, size_t index, struct webgpu_wait *wait);
static void webgpu_wait_end(struct webgpu_wait *wait);
static void webgpu_wait_done(struct webgpu_session *session, uint64_t promise);

/*
 * Adds a wait and takes its holds; 0, or ENOMEM with nothing held.
 */
int
webgpu_session_wait(
	struct webgpu_session *session,
	const struct webgpu_wait *wait)
{
	int error;

	/* The list keeps them in the order they are asked. */
	error = wb_vector_push(&session->waits, wait);
	if (error != 0)
		return error;

	/* The wait keeps what it answers for alive. */
	webgpu_object_hold(&wait->device->object);
	if (wait->buffer != NULL)
		webgpu_object_hold(&wait->buffer->object);

	/* Succeeded: the wait is listed. */
	return 0;
}

/*
 * Notes that the work up to a serial is over, and answers every wait that
 * asked for no more than it, in the order they were asked.
 */
void
webgpu_session_complete(
	struct webgpu_session *session,
	uint64_t serial)
{
	struct webgpu_wait *waits;
	struct webgpu_wait wait;
	size_t index;

	/* The completed serial only moves on. */
	if (serial > session->completed)
		session->completed = serial;

	/* One at a time, since answering a map can lose the session, which ends others. */
	for (;;) {
		waits = session->waits.items;
		for (index = 0; index < session->waits.count; index++) {
			if (waits[index].serial <= session->completed)
				break;
		}

		/* Nothing more is ready. */
		if (index == session->waits.count)
			break;

		/* It leaves the list before it is answered, and its holds go after. */
		webgpu_wait_take(session, index, &wait);
		if (wait.kind == WEBGPU_WAIT_MAP) {
			webgpu_buffer_map_complete(wait.buffer, wait.promise);
		} else {
			webgpu_wait_done(session, wait.promise);
		}

		webgpu_wait_end(&wait);
	}
}

/*
 * Drops the waits of a buffer without answering them: the page has settled
 * their promises itself.
 */
void
webgpu_session_unwait(
	struct webgpu_session *session,
	const struct webgpu_buffer *buffer)
{
	struct webgpu_wait *waits;
	struct webgpu_wait wait;
	size_t index;

	/* Goes through the list, taking the buffer's waits out of it. */
	index = 0;
	while (index < session->waits.count) {
		waits = session->waits.items;
		if (waits[index].buffer != buffer) {
			index++;
			continue;
		}

		webgpu_wait_take(session, index, &wait);
		webgpu_wait_end(&wait);
	}
}

/*
 * Ends the waits of a device that was lost: a map is rejected with an
 * AbortError and an onSubmittedWorkDone resolves.
 */
void
webgpu_session_waits_lost(
	struct webgpu_session *session,
	struct webgpu_device *device)
{
	struct webgpu_wait *waits;
	struct webgpu_wait wait;
	size_t index;

	/* The device stays while its waits are compared with it. */
	webgpu_object_hold(&device->object);

	/* Goes through the list in order. */
	index = 0;
	while (index < session->waits.count) {
		waits = session->waits.items;
		if (waits[index].device != device) {
			index++;
			continue;
		}

		/* A map is rejected, anything else resolves. */
		webgpu_wait_take(session, index, &wait);
		if (wait.kind == WEBGPU_WAIT_MAP) {
			webgpu_buffer_map_lost(wait.buffer, wait.promise);
		} else {
			webgpu_wait_done(session, wait.promise);
		}

		webgpu_wait_end(&wait);
	}

	/* The hold taken above. */
	webgpu_object_release(&device->object);
}

/*
 * Drops every wait without answering it: the session is ending.
 */
void
webgpu_session_waits_drop(
	struct webgpu_session *session)
{
	struct webgpu_wait wait;

	/* The holds go, one wait at a time. */
	while (session->waits.count > 0) {
		webgpu_wait_take(session, 0, &wait);
		webgpu_wait_end(&wait);
	}
}

/*
 * Answers the promise of an onSubmittedWorkDone with a DONE reply when the work
 * recorded so far is over.
 */
void
webgpu_queue_done(
	struct webgpu_device *device,
	uint64_t promise)
{
	struct webgpu_session *session;
	struct webgpu_wait wait;
	uint64_t serial;
	int error;

	/* The session of the device. */
	session = device->session;

	/* A lost device has no work left to wait for. */
	if (device->lost != 0) {
		webgpu_wait_done(session, promise);
		return;
	}

	/* Everything recorded up to now. */
	serial = session->backend->serial(session->native);
	if (serial <= session->completed) {
		webgpu_wait_done(session, promise);
		return;
	}

	/* Waits for the serial; a wait that cannot be listed has no other way to be answered. */
	memset(&wait, 0, sizeof(wait));
	wait.serial = serial;
	wait.kind = WEBGPU_WAIT_DONE;
	wait.promise = promise;
	wait.device = device;
	error = webgpu_session_wait(session, &wait);
	if (error != 0)
		session->broken = 1;
}

/* Copies a wait out of the list and closes the gap it leaves. */
static void
webgpu_wait_take(
	struct webgpu_session *session,
	size_t index,
	struct webgpu_wait *wait)
{
	struct webgpu_wait *waits;

	/* The copy, then the rest moves down one. */
	waits = session->waits.items;
	*wait = waits[index];
	memmove(&waits[index], &waits[index + 1U], (session->waits.count - index - 1U) * sizeof(waits[0]));
	session->waits.count--;
}

/* Gives up the holds of a wait that is over. */
static void
webgpu_wait_end(
	struct webgpu_wait *wait)
{
	/* The buffer holds the device too, so it goes first. */
	if (wait->buffer != NULL)
		webgpu_object_release(&wait->buffer->object);

	webgpu_object_release(&wait->device->object);
}

/* Resolves the promise of an onSubmittedWorkDone. */
static void
webgpu_wait_done(
	struct webgpu_session *session,
	uint64_t promise)
{
	struct webgpu_reply reply;

	/* A DONE reply carries nothing but the promise. */
	memset(&reply, 0, sizeof(reply));
	reply.kind = WEBGPU_REPLY_DONE;
	reply.token = promise;
	webgpu_session_reply(session, &reply);
}
