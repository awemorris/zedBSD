/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The session of one run of the device timeline: its list of open devices, its
 * replies and its loss.
 */

#include "webgpu/session.h"

#include "webgpu/device.h"
#include "webgpu/layout-object.h"
#include "webgpu/module.h"

#include <stdlib.h>
#include <string.h>

/*
 * Prepares a session on a backend whose answers go to reply.
 */
void
webgpu_session_init(
	struct webgpu_session *session,
	const struct webgpu_backend *backend,
	void *native,
	int (*reply)(void *context, const struct webgpu_reply *reply),
	void *context)
{
	/* A session starts with no device, no object and nothing waiting. */
	memset(session, 0, sizeof(*session));
	session->backend = backend;
	session->native = native;
	session->reply = reply;
	session->context = context;

	/* The adapter is the default one until the caller says otherwise. */
	webgpu_limits_default(0, &session->limits);

	/* The devices are listed by their address, the waits by value. */
	wb_vector_init(&session->devices, sizeof(struct webgpu_device *));
	wb_vector_init(&session->waits, sizeof(struct webgpu_wait));
	wb_vector_init(&session->modules, sizeof(struct webgpu_module *));

	/* No shape of a group layout is in use. */
	webgpu_layout_shapes_init(session);
}

/*
 * Frees what the session owns.  Its objects have been released before; what
 * still waits for the GPU is dropped, and with it the holds it has.
 */
void
webgpu_session_release(
	struct webgpu_session *session)
{
	/* The waits and the modules not looked at still hold objects. */
	webgpu_session_waits_drop(session);
	webgpu_session_unsettled_drop(session);

	/* Frees the two lists, and the shapes of the group layouts. */
	wb_vector_release(&session->devices);
	wb_vector_release(&session->waits);
	wb_vector_release(&session->modules);
	webgpu_layout_shapes_release(session);
}

/*
 * Loses the session: every open device is lost for an unknown reason, and a
 * device opened later is lost at once.  A lost session stays lost.
 */
void
webgpu_session_lose(
	struct webgpu_session *session,
	const char *text)
{
	struct webgpu_device **place;

	/* A session is lost once. */
	if (session->lost != 0)
		return;

	session->lost = 1;

	/* Loses the open devices in the order they were opened; each one leaves the list. */
	while (session->devices.count > 0) {
		place = wb_vector_at(&session->devices, 0);
		webgpu_device_lose(*place, 0, text);
	}
}

/*
 * Hands one reply over to the page; a reply that cannot be handed over is freed
 * and breaks the session.
 */
void
webgpu_session_reply(
	struct webgpu_session *session,
	struct webgpu_reply *reply)
{
	int error;

	/* The reply function takes the text and the data when it succeeds. */
	error = session->reply(session->context, reply);
	if (error != 0) {
		free(reply->text);
		free(reply->data);
		session->broken = 1;
	}

	/* Neither is the sender's any longer. */
	reply->text = NULL;
	reply->data = NULL;
}

/*
 * Takes a device off the list of the open ones; one that is not there does
 * nothing.
 */
void
webgpu_session_forget(
	struct webgpu_session *session,
	const struct webgpu_device *device)
{
	struct webgpu_device **items;
	size_t index;

	/* Finds the device and closes the gap it leaves. */
	items = session->devices.items;
	for (index = 0; index < session->devices.count; index++) {
		if (items[index] != device)
			continue;

		memmove(&items[index], &items[index + 1U], (session->devices.count - index - 1U) * sizeof(items[0]));
		session->devices.count--;
		return;
	}
}
