/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Verified TLS 1.2+ client sessions and cross-thread cancellation pipes for
 * libonline.
 *
 * Every connection requires TLS 1.2 or newer and strictly verifies the peer
 * certificate chain and host name (or literal IP address) against a CA bundle
 * file (/etc/ssl/cert.pem when ca_file is NULL).  SSL_CTX instances are
 * cached per CA file path across the process and rebuilt automatically when
 * the CA file's metadata changes.
 */

#ifndef LIBONLINE_TLS_H
#define LIBONLINE_TLS_H

#include <stddef.h>
#include <stdint.h>

/* Per-address TCP connect timeout in milliseconds. */
#define OL_TLS_CONNECT_MS	10000

/*
 * Cross-thread cancellation token backed by a non-blocking pipe.
 *
 * Set by ol_cancel_set from any thread: waiting I/O wakes immediately with
 * ECANCELED.  ol_cancel_reset unsets it for calls made after; the token itself
 * stays, so a pointer a running call holds remains good.
 */
struct ol_cancel;

/*
 * An established, verified TLS 1.2+ client connection over a non-blocking
 * TCP socket, owned by one thread at a time until released with ol_tls_close.
 */
struct ol_tls;

int ol_cancel_new(struct ol_cancel **cancel);
void ol_cancel_set(struct ol_cancel *cancel);
void ol_cancel_reset(struct ol_cancel *cancel);
int ol_cancel_is_set(const struct ol_cancel *cancel);
void ol_cancel_free(struct ol_cancel *cancel);

int64_t ol_clock_ms(void);
int ol_tls_connect(const char *host, unsigned port, const char *ca_file, int64_t deadline, struct ol_cancel *cancel, struct ol_tls **tls);
void ol_tls_set_cancel(struct ol_tls *tls, struct ol_cancel *cancel);
int ol_tls_write(struct ol_tls *tls, const void *bytes, size_t length, int64_t deadline);
int ol_tls_read(struct ol_tls *tls, void *bytes, size_t room, int64_t deadline, size_t *got, int *end);
int ol_tls_idle(struct ol_tls *tls);
void ol_tls_close(struct ol_tls *tls);

#endif
