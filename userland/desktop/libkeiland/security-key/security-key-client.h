/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The parts of the application's side of the security keys: its record of
 * the system's manager and of the operations (security-key-client.c).  The
 * pure rules of a request and of an answer are in security-key-rules.h.
 * Everything here runs on the application's thread.
 */

#ifndef KEIUI_SECURITY_KEY_CLIENT_H
#define KEIUI_SECURITY_KEY_CLIENT_H

#include "security-key-rules.h"

#include <keiland/keiland.h>

#include <stddef.h>
#include <stdint.h>

struct wl_proxy;

/* An application's use of the system's security keys, made by the first call that asks. */
struct keiui_security_keys {
	/* The compositor's manager; NULL: it has none. */
	struct wl_proxy *manager;

	/* What it serves (KL_SECURITY_KEY_WIRE_CAPABILITY_*), as last told. */
	uint32_t capabilities;

	/* The operations not destroyed yet, and how many. */
	struct kl_security_key *operations;
	unsigned count;
};

/* One operation, from its start to its destroy. */
struct kl_security_key {
	struct kl_security_key *next;

	/* The application; NULL once it closed. */
	struct kl_app *app;

	/* The request object; NULL once it went. */
	struct wl_proxy *proxy;

	/* Which operation was asked for. */
	unsigned operation;

	/* Whether it ended, and how (KL_SECURITY_KEY_OK or _ERROR_*). */
	int ended;
	unsigned error;

	/* A part of the answer could not be kept. */
	int no_memory;

	/* Who to tell when it ends. */
	void (*notify)(void *context);
	void *context;

	/* The answer as it arrived, and the attestation object made of it. */
	struct keiui_key_bytes credential_id;
	struct keiui_key_bytes authenticator_data;
	struct keiui_key_bytes signature;
	struct keiui_key_bytes user_handle;
	struct keiui_key_bytes statement;
	struct keiui_key_bytes object;
	char *format;

	/* The answer as the application reads it, pointing into the above. */
	struct kl_security_key_result result;
};

#endif
