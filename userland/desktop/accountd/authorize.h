/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The page of one OAuth sign-in and what comes back from it: the PKCE values
 * (RFC 7636), base64url (RFC 4648 section 5), the loopback address the service
 * sends the browser to (RFC 8252), the URL of the authorization page and of an
 * administrator's approval page, and the classification of a refusal.
 *
 * Nothing here reaches the network.
 */

#ifndef ACCOUNTD_AUTHORIZE_H
#define ACCOUNTD_AUTHORIZE_H

#include "oauth.h"
#include "provider.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 32 random bytes, and a SHA-256, as base64url without padding: 43 characters. */
#define AC_PROOF_TEXT	44U

/* The random values of one sign-in.  Kept in the worker's memory alone and wiped at its end. */
struct ac_proof {
	char verifier[AC_PROOF_TEXT];
	char challenge[AC_PROOF_TEXT];
	char state[AC_PROOF_TEXT];
	char nonce[AC_PROOF_TEXT];
};

/* What the page of one sign-in is asked for. */
struct ac_authorization {
	const struct ac_provider *provider;
	const char *client_id;
	const char *redirect_uri;
	const struct ac_proof *proof;
	unsigned uses;
	const char *address;	/* the account to sign in again, or NULL */
	const char *claims;	/* what the service asked to be sent back once, or NULL */
};

/* Writes bytes as base64url without padding: 0, or ENOSPC when text is too small. */
int ac_base64url_write(const unsigned char *bytes, size_t length, char *text, size_t size);

/* Reads base64url without padding: 0, EINVAL for text no encoding has, or ENOSPC. */
int ac_base64url_read(const char *text, size_t length, unsigned char *bytes, size_t size, size_t *got);

/* Writes the S256 challenge of a verifier: 0 or errno. */
int ac_proof_challenge(const char *verifier, char challenge[AC_PROOF_TEXT]);

/* Makes the random values of one sign-in and the challenge of its verifier: 0 or errno. */
int ac_proof_make(struct ac_proof *proof);

/* Writes the loopback address the service sends the browser back to: 0 or EMSGSIZE. */
int ac_redirect_uri(const struct ac_provider *provider, unsigned port, char *uri, size_t size);

/* Writes the scopes of the uses, those every sign-in asks for first: 0 or EMSGSIZE. */
int ac_scopes_of_uses(const struct ac_provider *provider, unsigned uses, char *scopes, size_t size);

/* Writes the URL of the authorization page: 0, EMSGSIZE or ENOMEM. */
int ac_authorize_url(const struct ac_authorization *asked, char *url, size_t size);

/* Writes the URL an administrator approves the program on: 0, ENOTSUP, EMSGSIZE or ENOMEM. */
int ac_admin_url(const struct ac_provider *provider, const char *client_id, unsigned uses, const char *subject, const char *state, char *url, size_t size);

/* Classifies what the service said when it refused a sign-in into failure. */
void ac_sign_in_classify(const char *word, const char *description, struct ac_failure *failure);

#ifdef __cplusplus
}
#endif

#endif
