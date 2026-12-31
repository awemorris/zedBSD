/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The TLS of an RDP client (rdp-tls.h).
 *
 * The verification of the chain and the name is left to the library, but its
 * verdict never ends the handshake: a server of one's own has a self-signed
 * certificate, which the user may trust by its SHA-256 fingerprint.  The
 * verdict is read after the handshake, together with that fingerprint.  Nothing
 * secret may be sent before the judgement.
 */

#include "rdp-tls.h"

#include "rdp-known.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <crypto/err.h>
#include <crypto/evp.h>

/* Names an argument a callback does not use. */
#define UNUSED_PARAMETER(x)	((void)(x))

/* The longest host name a connection is made for. */
#define TLS_HOST_MAX		255U

/* The length of a SHA-256 digest, in bytes. */
#define TLS_DIGEST_BYTES	32U

/*
 * The name checked for a host that no certificate can carry, so that such a
 * connection never verifies: no certificate authority issues names under
 * .invalid (RFC 2606).
 */
#define TLS_NAME_NEVER		"name.invalid"

static int tls_verify_later(int preverified, X509_STORE_CTX *store);
static int tls_is_address(const char *host);
static int tls_digest(SSL *ssl, char *fingerprint);

/*
 * Makes a client context.
 */
SSL_CTX *
rdp_tls_context_new(void)
{
	const SSL_METHOD *method;
	SSL_CTX *context;
	int result;

	/* The client context. */
	method = TLS_client_method();
	context = SSL_CTX_new(method);
	if (context == NULL)
		return NULL;

	/* TLS 1.2 or later. */
	result = (int)SSL_CTX_set_min_proto_version(context, TLS1_2_VERSION);
	if (result != 1) {
		SSL_CTX_free(context);
		return NULL;
	}

	/* The server is verified, the verdict judged after the handshake; a close without close_notify reads as the end. */
	SSL_CTX_set_verify(context, SSL_VERIFY_PEER, tls_verify_later);
	(void)SSL_CTX_set_options(context, SSL_OP_IGNORE_UNEXPECTED_EOF);

	/* The system's roots; without them nothing verifies, and the user is asked by the fingerprint. */
	result = SSL_CTX_set_default_verify_paths(context);
	if (result != 1)
		ERR_clear_error();

	/* Succeeded: the caller owns the context. */
	return context;
}

/*
 * Makes a connection's state for a server.
 */
SSL *
rdp_tls_new(
	SSL_CTX *context,
	const char *host)
{
	char name[TLS_HOST_MAX + 1U];
	const char *colon;
	char *zone;
	size_t length;
	SSL *ssl;
	long sent;
	int address;
	int set;

	/* Refuses a missing context, host or an over-long one. */
	if (context == NULL || host == NULL || host[0] == '\0')
		return NULL;

	/* Refuses a host longer than a name can be, and keeps a copy to edit. */
	length = strlen(host);
	if (length > TLS_HOST_MAX)
		return NULL;

	/* Keeps a copy of the name, to edit. */
	memcpy(name, host, length + 1U);

	/* The connection's state. */
	ERR_clear_error();
	ssl = SSL_new(context);
	if (ssl == NULL)
		return NULL;

	/* A name is sent to the server (SNI), an address is not; a name SNI cannot carry is left out. */
	address = tls_is_address(name);
	if (address == 0) {
		sent = SSL_set_tlsext_host_name(ssl, name);
		if (sent != 1)
			ERR_clear_error();
	}

	/* An IPv6 address's zone names a local interface, not anything in a certificate. */
	colon = strchr(name, ':');
	if (colon != NULL) {
		zone = strchr(name, '%');
		if (zone != NULL)
			*zone = '\0';
	}

	/* The name or address the certificate must carry; an empty one would switch the check off. */
	set = 0;
	if (name[0] != '\0')
		set = SSL_set1_host(ssl, name);

	/* A host that no certificate can name never verifies, but can still be trusted by its fingerprint. */
	if (set != 1) {
		ERR_clear_error();
		set = SSL_set1_host(ssl, TLS_NAME_NEVER);
		if (set != 1) {
			SSL_free(ssl);
			return NULL;
		}
	}

	/* Succeeded: the caller owns the connection's state. */
	return ssl;
}

/*
 * Judges the certificate after the handshake.
 */
int
rdp_tls_judge(
	SSL *ssl,
	const char *pin,
	enum rdp_tls_trust *trust,
	char *fingerprint,
	size_t size)
{
	long verified;
	int error;
	int same;

	/* Refuses missing arguments. */
	if (ssl == NULL || trust == NULL || fingerprint == NULL || size < RDP_KNOWN_FINGERPRINT)
		return EINVAL;

	/* Starts from nothing trusted and no fingerprint. */
	*trust = RDP_TLS_TRUST_UNKNOWN;
	fingerprint[0] = '\0';

	/* The certificate the server showed, and its fingerprint; without one nothing is trusted. */
	error = tls_digest(ssl, fingerprint);
	if (error != 0)
		return EPROTO;

	/* A certificate that verified is trusted, whatever is remembered. */
	verified = SSL_get_verify_result(ssl);
	if (verified == X509_V_OK) {
		*trust = RDP_TLS_TRUST_CA;
		return 0;
	}

	/* Clears the errors the failed verification left in the library. */
	ERR_clear_error();

	/* Without a remembered certificate the user is asked. */
	if (pin == NULL || pin[0] == '\0')
		return 0;

	/* The remembered one is trusted; another one is a change. */
	same = strcmp(pin, fingerprint);
	if (same == 0) {
		*trust = RDP_TLS_TRUST_PIN;
	} else {
		*trust = RDP_TLS_TRUST_CHANGED;
	}

	/* Succeeded: *trust says what the certificate is. */
	return 0;
}

/*
 * Copies the server's peer certificate in DER form after the handshake.
 */
int
rdp_tls_peer_certificate(
	SSL *ssl,
	uint8_t **der,
	size_t *len)
{
	X509 *certificate;
	uint8_t *buffer;
	unsigned char *cursor;
	int needed;
	int written;

	/* Refuses missing arguments. */
	if (ssl == NULL || der == NULL || len == NULL)
		return EINVAL;

	/* Leaves nothing for the caller on a failure. */
	*der = NULL;
	*len = 0U;

	/* Takes the peer's leaf certificate; there is none before a handshake completes. */
	certificate = SSL_get1_peer_certificate(ssl);
	if (certificate == NULL)
		return EPROTO;

	/* Queries the DER encoding length before allocating with standard malloc. */
	needed = i2d_X509(certificate, NULL);
	if (needed <= 0) {
		X509_free(certificate);
		ERR_clear_error();
		return EPROTO;
	}

	/* Allocates exact storage for the DER bytes. */
	buffer = (uint8_t *)malloc((size_t)needed);
	if (buffer == NULL) {
		X509_free(certificate);
		return ENOMEM;
	}

	/* Serializes the certificate DER into buffer and releases the X509 reference. */
	cursor = buffer;
	written = i2d_X509(certificate, &cursor);
	X509_free(certificate);
	if (written != needed) {
		free(buffer);
		ERR_clear_error();
		return EPROTO;
	}

	/* Publishes the allocated DER buffer and its length to the caller. */
	*der = buffer;
	*len = (size_t)written;

	/* Succeeded: caller owns *der and frees it with free. */
	return 0;
}

/*
 * Lets the handshake go on whatever the verification says: the library keeps
 * the verdict, which rdp_tls_judge reads.
 */
static int
tls_verify_later(
	int preverified,
	X509_STORE_CTX *store)
{
	UNUSED_PARAMETER(preverified);
	UNUSED_PARAMETER(store);

	/* Go on. */
	return 1;
}

/* Tells whether a host is an address: it holds a colon (IPv6), or only digits and dots. */
static int
tls_is_address(
	const char *host)
{
	const char *colon;
	size_t length;
	size_t numeric;

	/* A colon is only in an IPv6 address. */
	colon = strchr(host, ':');
	if (colon != NULL)
		return 1;

	/* Digits and dots alone are an IPv4 address in one of its forms. */
	length = strlen(host);
	numeric = strspn(host, "0123456789.");
	if (numeric == length)
		return 1;

	/* Succeeded: the host is a name. */
	return 0;
}

/* Writes the SHA-256 fingerprint of the server's certificate as 64 small hexadecimal digits. */
static int
tls_digest(
	SSL *ssl,
	char *fingerprint)
{
	static const char digits[] = "0123456789abcdef";
	unsigned char bytes[TLS_DIGEST_BYTES];
	unsigned int length;
	const EVP_MD *md;
	X509 *certificate;
	size_t i;
	int result;

	/* The certificate the server showed; there is none before the handshake ends. */
	certificate = SSL_get1_peer_certificate(ssl);
	if (certificate == NULL)
		return EPROTO;

	/* Its digest. */
	length = 0U;
	md = EVP_sha256();
	result = X509_digest(certificate, md, bytes, &length);
	X509_free(certificate);
	if (result != 1 || length != TLS_DIGEST_BYTES) {
		ERR_clear_error();
		return EPROTO;
	}

	/* In hexadecimal. */
	for (i = 0U; i < TLS_DIGEST_BYTES; i++) {
		fingerprint[i * 2U] = digits[bytes[i] >> 4];
		fingerprint[i * 2U + 1U] = digits[bytes[i] & 0x0fU];
	}

	/* Ends the text. */
	fingerprint[TLS_DIGEST_BYTES * 2U] = '\0';

	/* Succeeded: the fingerprint is written. */
	return 0;
}
