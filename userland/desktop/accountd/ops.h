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
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Carries out one request, whose body has passed acp_check, and answers it over the connection. */
void op_run(struct ac_store *store, struct ac_connection *connection, const struct acp_header *header, const void *body, size_t length);

/* Evaluates a TOKEN request for one account from the beginning (used both directly and on refresh retry). */
void op_token_serve(struct ac_store *store, struct ac_connection *connection, uint32_t request, const char *id, uint32_t use, uint64_t rejected);

/* Sends an ACP_OP_END reply with optional detail text and retry_after delay (1..600). */
void op_send_end(struct ac_connection *connection, uint32_t request, uint32_t result, const char *detail, uint32_t retry_after);

/* Sends an ACP_OP_END reply carrying an account identifier (for a completed sign-in). */
void op_send_end_id(struct ac_connection *connection, uint32_t request, uint32_t result, const char *id);

/* Sends an ACP_OP_OPEN with the page of a sign-in, and the administrator's page when there is one. */
void op_send_open(struct ac_connection *connection, uint32_t request, const char *url, const char *admin_url);

/* Sends the ACP_OP_END of a sign-in that an administrator has to approve; admin_url may be NULL. */
void op_send_end_admin(struct ac_connection *connection, uint32_t request, const char *detail, const char *admin_url);

/* Sends an ACP_OP_SECRET reply for a token (user == NULL) or password (user != NULL). */
void op_send_secret(struct ac_connection *connection, uint32_t request, const char *secret, size_t length, const char *user, uint64_t serial, uint32_t valid);

#ifdef __cplusplus
}
#endif

#endif
