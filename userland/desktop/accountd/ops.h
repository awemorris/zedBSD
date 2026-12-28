/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The requests of accountd's clients.  Who may ask is decided when the client
 * connects (store.c); every program of the user may then ask anything for the
 * user's own accounts and secrets, and nothing for another user's.
 */

#ifndef ACCOUNTD_OPS_H
#define ACCOUNTD_OPS_H

#include "protocol.h"
#include "store.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Carries out one request, whose body has passed acp_check, and answers it over the connection. */
void op_run(struct ac_store *store, struct ac_connection *connection, const struct acp_header *header, const void *body, size_t length);

#ifdef __cplusplus
}
#endif

#endif
