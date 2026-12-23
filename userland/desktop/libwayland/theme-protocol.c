/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Describes and marshals the compositor's appearance protocol (kl_theme_v1,
 * version 3): the desktop's appearance, light or dark, the accent, and the
 * theme's colours.
 */

#include "internal.h"

#include "userland/desktop/libwayland/keiland-theme-v1-client-protocol.h"

/* The argument types of the protocol's messages, as many as the longest has (none names an interface). */
static const struct wl_interface *theme_plain_types[] = {
	NULL,
	NULL,
};

/* The requests of kl_theme_v1, in wire opcode order. */
static const struct wl_message theme_requests[] = {
	{ "destroy", "", NULL },
};

/* The events of kl_theme_v1, in wire opcode order (accent since version 2, color and done since version 3). */
static const struct wl_message theme_events[] = {
	{ "appearance", "u", theme_plain_types },
	{ "accent", "2u", theme_plain_types },
	{ "color", "3uu", theme_plain_types },
	{ "done", "3", NULL },
};

/* The immutable kl_theme_v1 description. */
const struct wl_interface kl_theme_v1_interface = {
	"kl_theme_v1", 3, 1, theme_requests,
	4, theme_events
};

/*
 * Installs a listener of kl_theme_v1 (appearance, accent, color, done).
 */
int
kl_theme_v1_add_listener(
	struct kl_theme_v1 *object,
	const struct kl_theme_v1_listener *listener,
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
 * Sends kl_theme_v1.destroy: no more appearance events.
 */
void
kl_theme_v1_destroy(
	struct kl_theme_v1 *object)
{
	/* Queues the destructor and retires the proxy. */
	wl_proxy_marshal_array_flags((struct wl_proxy *)object, KL_THEME_V1_DESTROY, NULL, 0, WL_MARSHAL_FLAG_DESTROY, NULL);
}
