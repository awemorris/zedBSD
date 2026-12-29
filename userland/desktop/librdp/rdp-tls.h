/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * TLS for an RDP client: the context, one connection's settings, and the
 * decision about the server's certificate once the handshake is done.
 *
 * The handshake goes through whatever the verification says; the caller then
 * asks rdp_tls_judge, before it sends a user name or a password.  The program
 * links libssl and libcrypto.
 */

#ifndef RDP_TLS_H
#define RDP_TLS_H

#include <stddef.h>
#include <stdint.h>

#include <ssl/ssl.h>

/* How far the server's certificate is trusted. */
enum rdp_tls_trust {
	RDP_TLS_TRUST_CA,	/* The chain and the name verified. */
	RDP_TLS_TRUST_PIN,	/* It is the certificate remembered for the server. */
	RDP_TLS_TRUST_UNKNOWN,	/* Not verified, and none is remembered. */
	RDP_TLS_TRUST_CHANGED	/* Not verified, and another one is remembered. */
};

/*
 * Makes a client context: TLS 1.2 or later, the server's certificate checked
 * against the system's roots and judged after the handshake.  NULL when it
 * cannot be made; the caller frees it with SSL_CTX_free.
 */
SSL_CTX *rdp_tls_context_new(void);

/*
 * Makes a connection's state for a server: the name sent (SNI, never for an
 * address) and the name or address the certificate must carry.  A host no
 * certificate can name makes a connection whose certificate never verifies.
 * NULL for a missing, empty or over-long host, or without memory; the caller
 * frees it with SSL_free.
 */
SSL *rdp_tls_new(SSL_CTX *context, const char *host);

/*
 * Judges the certificate after the handshake.  pin is the fingerprint
 * remembered for the server (64 small hexadecimal digits), or NULL or "".
 * Returns 0 with *trust and the certificate's fingerprint, EINVAL for missing
 * arguments or a fingerprint room under 65 bytes, or EPROTO when there is no
 * certificate (*trust is then RDP_TLS_TRUST_UNKNOWN).
 */
int rdp_tls_judge(SSL *ssl, const char *pin, enum rdp_tls_trust *trust, char *fingerprint, size_t size);

/*
 * Copies the server's peer certificate in DER form after the handshake.
 * Returns 0 with a newly allocated buffer in *der (the caller frees it with
 * free) and its byte length in *len, EINVAL for missing arguments, ENOMEM
 * without memory, or EPROTO when there is no peer certificate.
 */
int rdp_tls_peer_certificate(SSL *ssl, uint8_t **der, size_t *len);

#endif
