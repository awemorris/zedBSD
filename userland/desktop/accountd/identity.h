/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Who signed in: the claims of the id_token a token endpoint returned, and for
 * a service that has a profile page, the user's address and name from it.
 *
 * The id_token is read from the token endpoint over a verified TLS connection,
 * so its signature and expiry are not checked (OpenID Connect Core 3.1.3.7).
 */

#ifndef ACCOUNTD_IDENTITY_H
#define ACCOUNTD_IDENTITY_H

#include "provider.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Who signed in.  subject is the service's own unchanging name of the user,
 * the only one accounts are compared by; address and name are shown.
 */
struct ac_identity {
	char subject[256];
	char address[256];
	char name[129];
};

/* Reads the identity from an id_token issued for client_id with nonce: 0, EPROTO or ENOMEM. */
int ac_identity_read(const struct ac_provider *provider, const char *client_id, const char *nonce, const char *id_token, struct ac_identity *identity);

/* Asks the profile page for the address and name; an address and a name are always left. */
void ac_identity_complete(const struct ac_provider *provider, const char *access, struct ac_identity *identity);

#ifdef __cplusplus
}
#endif

#endif
