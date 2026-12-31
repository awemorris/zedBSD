/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One HTTPS/1.1 exchange and the verified TLS 1.2+ connector for accountd's
 * network workers, on libonline's tls.c and http.c.
 *
 * Connections require TLS 1.2 or newer and verify both the certificate chain
 * and the server host name (or IP address) without user-defined exceptions.
 * Redirects are not followed.  A response's header block is capped at 64 KiB
 * and 100 lines and its body at 256 KiB; each resolved address has a 10-second
 * connect limit and the whole exchange has a 30-second limit.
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
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Limits on the response body and on the durations of an exchange and a connect. */
#define AC_HTTPS_BODY_MAX		(256U * 1024U)
#define AC_HTTPS_TOTAL_MS		30000
#define AC_HTTPS_CONNECT_MS		10000

/*
 * An established, verified TLS 1.2+ connection over a non-blocking TCP socket.
 * Opened by ac_tls_connect and released with ac_tls_close.
 */
struct ac_tls;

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

/* Returns the current monotonic clock timestamp in milliseconds. */
int64_t ac_clock_now_ms(void);

/* Connects TCP and completes a verified TLS 1.2+ handshake to endpoint before deadline_ms; 0 or errno. */
int ac_tls_connect(const struct ac_endpoint *to, int64_t deadline_ms, struct ac_tls **out_tls);

/* Writes all length bytes over a connected TLS session before deadline_ms; 0 or errno. */
int ac_tls_write(struct ac_tls *tls, const void *bytes, size_t length, int64_t deadline_ms);

/* Reads up to room bytes over TLS before deadline_ms; *got == 0 with *clean_eof == 1 means clean close. */
int ac_tls_read(struct ac_tls *tls, void *bytes, size_t room, int64_t deadline_ms, size_t *got, int *clean_eof);

/* Shuts down TLS, closes the socket and frees tls; safe with NULL. */
void ac_tls_close(struct ac_tls *tls);

/* Performs one HTTPS/1.1 request and reads the bounded response. */
int ac_https_exchange(const struct ac_endpoint *to, const char *method, const char *path, const char *authorization, const char *form, size_t form_length, struct ac_response *response);

/* Wipes and frees a response populated by ac_https_exchange. */
void ac_response_free(struct ac_response *response);

#ifdef __cplusplus
}
#endif

#endif
