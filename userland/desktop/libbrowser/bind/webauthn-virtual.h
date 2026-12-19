/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A software authenticator for the tests (webauthn-virtual.c): with the environment variable
 * BROWSER_WEBAUTHN_VIRTUAL=1 the engine answers WebAuthn requests itself, as an authenticator of CTAP2 that holds
 * its credentials in memory for the life of the process (ES256, no attestation).
 */

#ifndef KEILAND_BROWSER_BIND_WEBAUTHN_VIRTUAL_H
#define KEILAND_BROWSER_BIND_WEBAUTHN_VIRTUAL_H

#include "bind/webauthn-core.h"

#include <browser/browser.h>

/* What an answer of the software authenticator owns: result's pointers point into it. */
struct webauthn_virtual_answer {
	struct browser_authenticator_result result;
	unsigned char credential_id[32];
	unsigned char user_handle[64];
	struct webauthn_bytes auth_data;
	struct webauthn_bytes signature;
};

/* Tells whether the environment asks for the software authenticator (BROWSER_WEBAUTHN_VIRTUAL is 1). */
int webauthn_virtual_enabled(void);

/*
 * Answers a request: returns 0 with the answer in *answer (released with webauthn_virtual_release), 1 for a request it
 * never answers (a credential of one byte, 0x00, in the list; or, for a create, a user ID of one byte, 0x00: the tests
 * of a timeout, an abort and a second request), or ENOMEM.  A credential of one other byte is one it does not know.
 */
int webauthn_virtual_handle(const struct browser_authenticator_request *request, struct webauthn_virtual_answer *answer);
void webauthn_virtual_release(struct webauthn_virtual_answer *answer);

#endif
