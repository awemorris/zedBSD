/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * CredSSP (MS-CSSP) + NTLMv2 client state machine for librdp.
 */

#ifndef LIBRDP_CREDSSP_CLIENT_H
#define LIBRDP_CREDSSP_CLIENT_H

#include "rdp.h"

#include <stddef.h>
#include <stdint.h>

struct rdp_buf;

/*
 * Outcome reported by rdp_nla_client_feed() when a PDU was produced.
 */
enum rdp_nla_step {
	RDP_NLA_SEND,
	RDP_NLA_DONE
};

struct rdp_nla_client;	/* opaque; allocated by _new, wiped and freed by _free (NULL allowed) */

struct rdp_nla_client *rdp_nla_client_new(const char *domain, const char *user,
					  const char *password,
					  const char *server_name,
					  const uint8_t *public_key,
					  size_t public_key_len,
					  const uint8_t channel_binding[16]);	/* NULL is no binding */
int rdp_nla_client_start(struct rdp_nla_client *nla, struct rdp_buf *out);
int rdp_nla_client_feed(struct rdp_nla_client *nla, const uint8_t *data,
			size_t len, struct rdp_buf *out,
			enum rdp_nla_step *step, struct rdp_failure *failure);
/* Returns the CredSSP version of the server's last answer, or 0 before any (NULL allowed). */
uint32_t rdp_nla_client_server_version(const struct rdp_nla_client *nla);
void rdp_nla_client_free(struct rdp_nla_client *nla);

#endif
