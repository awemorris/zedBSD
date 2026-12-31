/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Keeping a finished sign-in: the store saves what the network worker brought
 * as one of the user's accounts and tells the user's clients.
 */

#ifndef ACCOUNTD_KEEP_H
#define ACCOUNTD_KEEP_H

#include "state.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * What a finished sign-in brought.  Every pointer is the caller's and lives
 * for the call alone.
 */
struct ac_signed_in {
	const char *target_id;	/* the account signed in again, or NULL */
	unsigned service;
	uint32_t uses;		/* what the user allowed of what was asked */
	const char *subject;
	const char *address;
	const char *name;
	const char *scopes;
	const char *refresh;
	const char *access;
	size_t access_length;
	uint32_t valid;		/* seconds */
};

/* Saves it as an account and tells the user's clients: KL_ONLINE_OK with id, or how it ended. */
unsigned ac_sign_in_keep(struct ac_store *store, uid_t uid, const struct ac_signed_in *signed_in, char id[33]);

#ifdef __cplusplus
}
#endif

#endif
