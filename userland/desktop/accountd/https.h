/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Single round-trip HTTPS/1.1 client for accountd's network workers.
 *
 * Connections require TLS 1.2 or newer and verify both the certificate chain
 * and the server host name (or IP address) without user-defined exceptions.
 * Redirects are not followed, headers are capped at 32 KiB, bodies at 256 KiB,
 * each resolved address has a 10-second connect limit, and the whole exchange
 * has a 30-second limit.
 *
 * Return convention of ac_https_exchange:
 *   0        A complete, well-framed HTTP response was received in response.
 *   EPROTO   The server violated HTTP framing or exceeded header/body limits.
 *   EMSGSIZE Same as EPROTO (size limit exceeded).
 *   other    Transport, DNS, TLS, verification, timeout or disconnect failure.
 */

#ifndef ACCOUNTD_HTTPS_H
#define ACCOUNTD_HTTPS_H

#include "provider.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Limits on response headers, response body and exchange durations. */
#define AC_HTTPS_HEADER_MAX		(32U * 1024U)
#define AC_HTTPS_BODY_MAX		(256U * 1024U)
#define AC_HTTPS_TOTAL_MS		30000
#define AC_HTTPS_CONNECT_MS		10000

/*
 * Decoded HTTP response from one HTTPS exchange.  body is NUL-terminated when
 * non-NULL (length excludes the trailing NUL) and may contain secrets; release
 * it with ac_response_free.
 */
struct ac_response {
	int status;
	char *body;
	size_t length;
	unsigned retry_after;
	char type[64];
};

/* Performs one HTTPS/1.1 request and reads the bounded response. */
int ac_https_exchange(const struct ac_endpoint *to, const char *method, const char *path, const char *authorization, const char *form, size_t form_length, struct ac_response *response);

/* Wipes and frees a response populated by ac_https_exchange. */
void ac_response_free(struct ac_response *response);

#ifdef __cplusplus
}
#endif

#endif
