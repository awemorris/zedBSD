/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The interfaces of the system's security keys (kl-security-key-protocol.h
 * has the opcodes), described as wayland-scanner would make them, over
 * libwayland's marshalling.  They stay inside the library (exports.map).
 */

#include "security-key-protocol.h"

#include "kl-security-key-protocol.h"

#include <stddef.h>

/* create_request's argument types: the request it makes, the window's surface, the operation. */
static const struct wl_interface *key_create_types[] = {
	&kl_security_key_request_v1_interface,
	&wl_surface_interface,
	NULL,
};

/* The arguments of messages that name no interface (at most five, the credential's). */
static const struct wl_interface *key_plain_types[] = {
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
};

/* The requests of kl_security_key_manager_v1. */
static const struct wl_message key_manager_requests[] = {
	{ "destroy", "", NULL },
	{ "create_request", "nou", key_create_types },
};

/* The events of kl_security_key_manager_v1. */
static const struct wl_message key_manager_events[] = {
	{ "capabilities", "u", key_plain_types },
};

/* kl_security_key_manager_v1: two requests and one event. */
const struct wl_interface kl_security_key_manager_v1_interface = {
	KL_SECURITY_KEY_MANAGER_NAME,
	KL_SECURITY_KEY_MANAGER_VERSION,
	2,
	key_manager_requests,
	1,
	key_manager_events
};

/* The requests of kl_security_key_request_v1. */
static const struct wl_message key_request_requests[] = {
	{ "destroy", "", NULL },
	{ "set_relying_party", "s?s", key_plain_types },
	{ "set_client_data", "a", key_plain_types },
	{ "set_appid", "s", key_plain_types },
	{ "set_user", "ass", key_plain_types },
	{ "set_options", "uuuu", key_plain_types },
	{ "set_timeout", "u", key_plain_types },
	{ "add_algorithm", "i", key_plain_types },
	{ "add_credential", "au", key_plain_types },
	{ "start", "", NULL },
};

/* The events of kl_security_key_request_v1. */
static const struct wl_message key_request_events[] = {
	{ "asking", "", NULL },
	{ "credential", "auuiu", key_plain_types },
	{ "authenticator_data", "a", key_plain_types },
	{ "assertion", "aa", key_plain_types },
	{ "attestation", "sa", key_plain_types },
	{ "done", "", NULL },
	{ "failed", "u", key_plain_types },
};

/* kl_security_key_request_v1: ten requests and seven events. */
const struct wl_interface kl_security_key_request_v1_interface = {
	KL_SECURITY_KEY_REQUEST_NAME,
	KL_SECURITY_KEY_MANAGER_VERSION,
	10,
	key_request_requests,
	7,
	key_request_events
};
