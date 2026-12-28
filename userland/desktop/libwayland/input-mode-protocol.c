/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Describes and marshals the compositor's input mode protocol
 * (kl_input_mode_manager_v1 and kl_input_mode_v1, version 1).  A text
 * input's mode object hears what the keys type in it now.
 */

#include "internal.h"

#include "userland/desktop/libwayland/keiland-input-mode-v1-client-protocol.h"

/* The argument types of every message whose arguments name no interface (at most 1). */
static const struct wl_interface *mode_plain_types[] = {
	NULL,
};

/* The requests of kl_input_mode_v1, in wire opcode order. */
static const struct wl_message mode_requests[] = {
	{ "destroy", "", NULL },
};

/* The events of kl_input_mode_v1, in wire opcode order. */
static const struct wl_message mode_events[] = {
	{ "mode", "u", mode_plain_types },
};

/* The immutable kl_input_mode_v1 description. */
const struct wl_interface kl_input_mode_v1_interface = {
	"kl_input_mode_v1", 1, 1, mode_requests,
	1, mode_events
};

/* The arguments of kl_input_mode_manager_v1.get_mode: the new mode object, and the text input. */
static const struct wl_interface *mode_manager_get_types[] = {
	&kl_input_mode_v1_interface,
	&zwp_text_input_v3_interface,
};

/* The requests of kl_input_mode_manager_v1, in wire opcode order. */
static const struct wl_message mode_manager_requests[] = {
	{ "destroy", "", NULL },
	{ "get_mode", "no", mode_manager_get_types },
};

/* The immutable kl_input_mode_manager_v1 description. */
const struct wl_interface kl_input_mode_manager_v1_interface = {
	"kl_input_mode_manager_v1", 1, 2, mode_manager_requests,
	0, NULL
};

/*
 * Installs a listener of kl_input_mode_v1 (mode).
 */
int
kl_input_mode_v1_add_listener(
	struct kl_input_mode_v1 *object,
	const struct kl_input_mode_v1_listener *listener,
	void *data)
{
	int error;

	/* The callback receives the object's events from now on. */
	error = wl_proxy_add_listener((struct wl_proxy *)object, (void (**)(void))listener, data);
	if (error != 0)
		return error;

	/* Succeeded: the listener is installed. */
	return 0;
}

/*
 * Sends kl_input_mode_v1.destroy: the text input's mode is told no more.
 */
void
kl_input_mode_v1_destroy(
	struct kl_input_mode_v1 *object)
{
	/* Queues the destructor and retires the proxy. */
	wl_proxy_marshal_array_flags((struct wl_proxy *)object, KL_INPUT_MODE_V1_DESTROY, NULL, 0, WL_MARSHAL_FLAG_DESTROY, NULL);
}

/*
 * Sends kl_input_mode_manager_v1.destroy: the mode objects it gave stay.
 */
void
kl_input_mode_manager_v1_destroy(
	struct kl_input_mode_manager_v1 *object)
{
	/* Queues the destructor and retires the proxy. */
	wl_proxy_marshal_array_flags((struct wl_proxy *)object, KL_INPUT_MODE_MANAGER_V1_DESTROY, NULL, 0, WL_MARSHAL_FLAG_DESTROY, NULL);
}

/*
 * Sends kl_input_mode_manager_v1.get_mode and returns the text input's new mode object.
 */
struct kl_input_mode_v1 *
kl_input_mode_manager_v1_get_mode(
	struct kl_input_mode_manager_v1 *object,
	struct zwp_text_input_v3 *text_input)
{
	union wl_argument arguments[2];
	struct wl_proxy *created;

	/* The new object's identity, then the text input it speaks of. */
	arguments[0].n = 0;
	arguments[1].o = (struct wl_object *)text_input;

	/* Queues the request together with the new proxy. */
	created = wl_proxy_marshal_array_flags((struct wl_proxy *)object, KL_INPUT_MODE_MANAGER_V1_GET_MODE, &kl_input_mode_v1_interface, 1U, 0, arguments);
	if (created == NULL)
		return NULL;

	/* Succeeded: the caller owns the new mode object. */
	return (struct kl_input_mode_v1 *)created;
}
