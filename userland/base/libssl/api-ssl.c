/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The public SSL_ and SSL_CTX_ functions.
 *
 * A context keeps the settings of the connections made from it; SSL_new
 * copies them into the SSL (the version bounds, the options, the verify
 * mode and callback), as OpenSSL does, so a change made to the context
 * after SSL_new does not reach that SSL.  The version bounds set on the
 * SSL itself (SSL_ctrl) replace its copies until its handshake starts.
 *
 * Every public function that fails queues exactly one error of the SSL
 * library (or of the X509 or system library for a file or a socket) and
 * returns the failure value of its interface; a function that succeeds,
 * and a call that only has to wait for the socket, queue nothing.  What a
 * failed SSL_connect, SSL_read, SSL_write or SSL_shutdown was is stored in
 * the SSL for SSL_get_error, which does not look at the queue again.
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "sslc-api.h"
#include "../libcrypto/cryc-pem.h"

/* The kinds of call whose failure SSL_get_error classifies, which decide how an end of the stream and a closed connection read. */
enum ssl_operation {
	SSL_OPERATION_HANDSHAKE = 1,
	SSL_OPERATION_READ = 2,
	SSL_OPERATION_WRITE = 3,
	SSL_OPERATION_SHUTDOWN = 4
};

/*
 * The reasons libssl queues, in the order of sslc_reason_texts: the
 * SSL_R_ reasons of <ssl/ssl.h>, then the alerts a peer can send,
 * each as SSL_AD_REASON_OFFSET plus the alert's description.
 * Values referenced: OpenSSL 3.5.8 include/openssl/sslerr.h (SSL_R_*),
 * include/openssl/ssl.h.in (SSL_AD_REASON_OFFSET); RFC 8446 Appendix B.2
 * and RFC 5246 7.2.2 (the alert descriptions: close_notify 0,
 * unexpected_message 10, bad_record_mac 20, record_overflow 22,
 * handshake_failure 40, bad_certificate 42, unsupported_certificate 43,
 * certificate_revoked 44, certificate_expired 45, certificate_unknown 46,
 * illegal_parameter 47, unknown_ca 48, access_denied 49, decode_error 50,
 * decrypt_error 51, protocol_version 70, insufficient_security 71,
 * internal_error 80, inappropriate_fallback 86, user_canceled 90,
 * no_renegotiation 100, missing_extension 109, unsupported_extension 110,
 * unrecognized_name 112, bad_certificate_status_response 113,
 * unknown_psk_identity 115, certificate_required 116,
 * no_application_protocol 120).
 */
const unsigned sslc_reason_numbers[] = {
	SSL_R_BAD_ECPOINT,
	SSL_R_BAD_EXTENSION,
	SSL_R_BAD_HANDSHAKE_LENGTH,
	SSL_R_BAD_KEY_SHARE,
	SSL_R_BAD_LENGTH,
	SSL_R_BAD_SIGNATURE,
	SSL_R_BAD_WRITE_RETRY,
	SSL_R_CERTIFICATE_VERIFY_FAILED,
	SSL_R_DECRYPTION_FAILED_OR_BAD_RECORD_MAC,
	SSL_R_DIGEST_CHECK_FAILED,
	SSL_R_EXCESSIVE_MESSAGE_SIZE,
	SSL_R_HTTP_REQUEST,
	SSL_R_LENGTH_MISMATCH,
	SSL_R_NO_PROTOCOLS_AVAILABLE,
	SSL_R_NO_SHARED_CIPHER,
	SSL_R_NO_SUITABLE_KEY_SHARE,
	SSL_R_PACKET_LENGTH_TOO_LONG,
	SSL_R_PROTOCOL_IS_SHUTDOWN,
	SSL_R_RECORD_LENGTH_MISMATCH,
	SSL_R_SHUTDOWN_WHILE_IN_INIT,
	SSL_R_SSL_HANDSHAKE_FAILURE,
	SSL_R_UNINITIALIZED,
	SSL_R_UNEXPECTED_EOF_WHILE_READING,
	SSL_R_UNEXPECTED_MESSAGE,
	SSL_R_UNSUPPORTED_PROTOCOL,
	SSL_R_WRONG_CIPHER_RETURNED,
	SSL_R_WRONG_CURVE,
	SSL_R_WRONG_SIGNATURE_TYPE,
	SSL_R_WRONG_VERSION_NUMBER,
	SSL_AD_REASON_OFFSET + 0,
	SSL_AD_REASON_OFFSET + 10,
	SSL_AD_REASON_OFFSET + 20,
	SSL_AD_REASON_OFFSET + 22,
	SSL_AD_REASON_OFFSET + 40,
	SSL_AD_REASON_OFFSET + 42,
	SSL_AD_REASON_OFFSET + 43,
	SSL_AD_REASON_OFFSET + 44,
	SSL_AD_REASON_OFFSET + 45,
	SSL_AD_REASON_OFFSET + 46,
	SSL_AD_REASON_OFFSET + 47,
	SSL_AD_REASON_OFFSET + 48,
	SSL_AD_REASON_OFFSET + 49,
	SSL_AD_REASON_OFFSET + 50,
	SSL_AD_REASON_OFFSET + 51,
	SSL_AD_REASON_OFFSET + 70,
	SSL_AD_REASON_OFFSET + 71,
	SSL_AD_REASON_OFFSET + 80,
	SSL_AD_REASON_OFFSET + 86,
	SSL_AD_REASON_OFFSET + 90,
	SSL_AD_REASON_OFFSET + 100,
	SSL_AD_REASON_OFFSET + 109,
	SSL_AD_REASON_OFFSET + 110,
	SSL_AD_REASON_OFFSET + 112,
	SSL_AD_REASON_OFFSET + 113,
	SSL_AD_REASON_OFFSET + 115,
	SSL_AD_REASON_OFFSET + 116,
	SSL_AD_REASON_OFFSET + 120
};

/* The texts of those reasons, in libssl's own words, in the same order. */
const char *const sslc_reason_texts[] = {
	"elliptic curve point not valid",
	"extension of a handshake message not valid",
	"handshake message length not valid",
	"key share not valid",
	"length not valid",
	"signature not valid",
	"write retried with a different length",
	"certificate verification failed",
	"record could not be decrypted or did not authenticate",
	"digest check failed",
	"message larger than allowed",
	"peer sent an HTTP request",
	"length does not match",
	"no protocol version available",
	"no cipher suite in common",
	"no usable key share",
	"record length too long",
	"connection is shut down",
	"record length does not match",
	"shutdown before the handshake finished",
	"handshake failed",
	"connection not set up",
	"stream ended without a close_notify",
	"unexpected message",
	"protocol version not supported",
	"server chose a cipher suite that was not offered",
	"server chose a group that was not offered",
	"signature scheme not allowed",
	"version number not valid",
	"peer closed the connection (alert close_notify)",
	"peer sent alert unexpected_message",
	"peer sent alert bad_record_mac",
	"peer sent alert record_overflow",
	"peer sent alert handshake_failure",
	"peer sent alert bad_certificate",
	"peer sent alert unsupported_certificate",
	"peer sent alert certificate_revoked",
	"peer sent alert certificate_expired",
	"peer sent alert certificate_unknown",
	"peer sent alert illegal_parameter",
	"peer sent alert unknown_ca",
	"peer sent alert access_denied",
	"peer sent alert decode_error",
	"peer sent alert decrypt_error",
	"peer sent alert protocol_version",
	"peer sent alert insufficient_security",
	"peer sent alert internal_error",
	"peer sent alert inappropriate_fallback",
	"peer sent alert user_canceled",
	"peer sent alert no_renegotiation",
	"peer sent alert missing_extension",
	"peer sent alert unsupported_extension",
	"peer sent alert unrecognized_name",
	"peer sent alert bad_certificate_status_response",
	"peer sent alert unknown_psk_identity",
	"peer sent alert certificate_required",
	"peer sent alert no_application_protocol"
};

/* The number of reasons in the two tables. */
const size_t sslc_reason_count = sizeof(sslc_reason_numbers) / sizeof(sslc_reason_numbers[0]);

/*
 * The one client method: SSL_CTX_new accepts only the address of this
 * object, so a pointer that is not it is never read.
 */
static const struct ssl_method_st ssl_client_method = { 1 };
static const struct ssl_method_st ssl_server_method = { 0 };

/* Calls a user's verify callback for the handshake: records the verdict, then asks the callback. */
static int ssl_verify_adapter(void *context, int preverified, enum cryc_verify_code code);

/* Reads from the SSL's socket for the connection, keeping errno of a failure. */
static int ssl_transport_read(void *context, uint8_t *buffer, size_t size, size_t *done, int *os_error);

/* Writes to the SSL's socket for the connection, keeping errno of a failure. */
static int ssl_transport_write(void *context, const uint8_t *buffer, size_t size, size_t *done, int *os_error);

/* Queues one error of the SSL library. */
static void ssl_queue(unsigned reason);

/* Queues one error of the X509 library for a failed store operation, by what cryc_store_ reported. */
static void ssl_queue_store(int error);

/* Notes a failed call of an SSL: the classification SSL_ERROR_SSL and one queued reason. */
static void ssl_refuse(SSL *ssl, unsigned reason);

/* Begins a call on an SSL: refuses a missing SSL and resets what the last call left; returns 0 or -1. */
static int ssl_enter(SSL *ssl);

/* Makes the connection at the first use: the configuration from the context and the SSL; returns 0, or -1 after refusing. */
static int ssl_start(SSL *ssl);

/* Works out the version range of a handshake from the settings; returns 1, or 0 when no version is left. */
static int ssl_versions(const SSL *ssl, uint16_t *minimum, uint16_t *maximum);

/* Runs the handshake when it is not done and keeps the server's certificate; returns 0 when connected, else -1 with the public return value in *result. */
static int ssl_handshake(SSL *ssl, enum ssl_operation operation, int *result);

/* Classifies the failure or wait that a connection call reported; returns the public return value. */
static int ssl_finish(SSL *ssl, enum ssl_operation operation, int error, unsigned wants, int was_failed);

/* Tells the verification result of the handshake so far. */
static long ssl_verify_code(const SSL *ssl);

/* Answers a version ctrl of a context or an SSL: sets or gets one bound. */
static long ssl_version_ctrl(uint16_t *minimum, uint16_t *maximum, int command, long number);

/* Sets the SNI name of an SSL from SSL_ctrl's arguments; returns 1 or 0. */
static long ssl_set_server_name(SSL *ssl, long number, void *pointer);

/* Tells whether protos is a whole ALPN list (names of 1 to 255 bytes each) that fits SSLC_ALPN_LIST_MAX; returns 1 or 0. */
static int ssl_alpn_valid(const unsigned char *protos, unsigned int protos_len);

/* Tells whether a text is written as an IP address: 0 not, 1 four decimal fields, 2 contains a colon. */
static int ssl_address_form(const char *text);

/*
 * Returns the client method (a constant object).
 */
const SSL_METHOD *
TLS_client_method(void)
{
	/* Succeeded: the client method. */
	return &ssl_client_method;
}

/*
 * Returns the server method (a constant object).
 */
const SSL_METHOD *
TLS_server_method(void)
{
	/* Succeeded: the server method. */
	return &ssl_server_method;
}

/*
 * Makes a context: for the client method or the server method (another is
 * NULL with an error); versions TLS 1.2 to 1.3 (a server negotiates TLS 1.3
 * only); SSL_VERIFY_NONE; an empty store.
 */
SSL_CTX *
SSL_CTX_new(
	const SSL_METHOD *method)
{
	SSL_CTX *ctx;
	int error;

	/* Makes the reason texts known to the error queue before any error of this library can be queued. */
	cryc_err_register_ssl(sslc_reason_numbers, sslc_reason_texts, sslc_reason_count);

	/* Refuses a missing method. */
	if (method == NULL) {
		ssl_queue(CRYC_R_PASSED_NULL_PARAMETER);
		return NULL;
	}

	/* Refuses any method other than the client or server method. */
	if (method != &ssl_client_method && method != &ssl_server_method) {
		ssl_queue(CRYC_R_UNSUPPORTED);
		return NULL;
	}

	/* Allocates the context. */
	ctx = calloc(1, sizeof(*ctx));
	if (ctx == NULL) {
		ssl_queue(CRYC_R_MALLOC_FAILURE);
		return NULL;
	}

	/* Makes the lock that guards the settings. */
	error = cryc_os_mutex_init(&ctx->lock);
	if (error != 0) {
		free(ctx);
		ssl_queue(CRYC_R_MALLOC_FAILURE);
		return NULL;
	}

	/* Makes the empty trust store the context owns (it queues its own error). */
	ctx->store = cryc_x509_store_new();
	if (ctx->store == NULL) {
		cryc_os_mutex_destroy(&ctx->lock);
		free(ctx);
		return NULL;
	}

	/* The creator holds the first reference; versions and options are unset, and no peer is verified. */
	ctx->references = 1L;
	ctx->verify_mode = SSL_VERIFY_NONE;
	ctx->server = (method == &ssl_server_method) ? 1 : 0;

	/* Succeeded: a context with one reference, owned by the caller. */
	return ctx;
}

/*
 * Drops one reference to a context (each SSL holds one); NULL is ignored.
 */
void
SSL_CTX_free(
	SSL_CTX *ctx)
{
	long count;

	/* Nothing to free. */
	if (ctx == NULL)
		return;

	/* Drops this holder's reference; the call that brings the count to zero frees the context. */
	count = cryc_os_atomic_add(&ctx->references, -1L);
	if (count != 0L)
		return;

	/* Frees the lock, the store reference, any server cert/key, and the object. */
	cryc_os_mutex_destroy(&ctx->lock);
	cryc_x509_store_free(ctx->store);
	free(ctx->cert_der);
	if (ctx->ec_priv != NULL) {
		cryc_wipe(ctx->ec_priv, ctx->ec_priv_len);
		free(ctx->ec_priv);
	}

	free(ctx);
}

/*
 * Sets the verify mode (SSL_VERIFY_NONE or SSL_VERIFY_PEER; other bits
 * ignored) and callback (may be NULL) of SSLs made after.
 */
void
SSL_CTX_set_verify(
	SSL_CTX *ctx,
	int mode,
	SSL_verify_cb callback)
{
	/* A missing context has no setting to change. */
	if (ctx == NULL) {
		ssl_queue(CRYC_R_PASSED_NULL_PARAMETER);
		return;
	}

	/* Records the two settings together so that a handshake never sees one without the other. */
	cryc_os_mutex_lock(&ctx->lock);

	ctx->verify_mode = mode & SSL_VERIFY_PEER;
	ctx->verify_callback = callback;

	cryc_os_mutex_unlock(&ctx->lock);
}

/*
 * Adds the CERTIFICATE blocks of the PEM file at file (UTF-8) to the
 * store.  path must be NULL (directories of hashed names are not
 * supported: 0).  Returns 1, or 0 when the file cannot be read or holds no
 * certificate or a bad one (the good ones stay added).
 */
int
SSL_CTX_load_verify_locations(
	SSL_CTX *ctx,
	const char *file,
	const char *path)
{
	int error;

	/* Refuses a missing context. */
	if (ctx == NULL) {
		ssl_queue(CRYC_R_PASSED_NULL_PARAMETER);
		return 0;
	}

	/* Refuses a directory of hashed names, which is not supported. */
	if (path != NULL) {
		ssl_queue(CRYC_R_UNSUPPORTED);
		return 0;
	}

	/* Refuses a call that names no place at all. */
	if (file == NULL) {
		ssl_queue(CRYC_R_PASSED_NULL_PARAMETER);
		return 0;
	}

	/* Reads the file and adds its certificates; the store takes its own lock after the file is read. */
	error = cryc_store_add_file(&ctx->store->store, file);
	if (error != 0) {
		ssl_queue_store(error);
		return 0;
	}

	/* Succeeded: every certificate of the file is a trust anchor. */
	return 1;
}

/*
 * Adds the system's roots: /etc/ssl/cert.pem on zedBSD; on Windows the
 * ROOT stores (minus Disallowed) and cert.pem beside the program's .exe,
 * and the Disallowed certificates are refused in every chain from then on.
 * Returns 1 even when there are none (OpenSSL's behaviour), 0 on a read
 * error other than a missing file.
 */
int
SSL_CTX_set_default_verify_paths(
	SSL_CTX *ctx)
{
	int error;

	/* Refuses a missing context. */
	if (ctx == NULL) {
		ssl_queue(CRYC_R_PASSED_NULL_PARAMETER);
		return 0;
	}

	/* Adds what the system trusts; a missing default file is not an error. */
	error = cryc_store_add_system(&ctx->store->store);
	if (error != 0) {
		ssl_queue_store(error);
		return 0;
	}

	/* Succeeded: the system's roots are trust anchors (possibly none). */
	return 1;
}

/*
 * Adds options (OR) and returns the new set.
 */
uint64_t
SSL_CTX_set_options(
	SSL_CTX *ctx,
	uint64_t options)
{
	uint64_t now;

	/* A missing context has no options. */
	if (ctx == NULL) {
		ssl_queue(CRYC_R_PASSED_NULL_PARAMETER);
		return 0;
	}

	/* Adds the bits under the lock and takes the set they make. */
	cryc_os_mutex_lock(&ctx->lock);

	ctx->options |= options;
	now = ctx->options;

	cryc_os_mutex_unlock(&ctx->lock);

	/* Reports the options now in force. */
	return now;
}

/*
 * The context ctrls: SSL_CTRL_SET_MIN_PROTO_VERSION and _MAX_ (number 0
 * for the lowest or highest supported, TLS1_2_VERSION or TLS1_3_VERSION;
 * another value returns 0), _GET_MIN_ and _GET_MAX_ (return the setting, 0
 * when unset).  Another command returns 0.
 */
long
SSL_CTX_ctrl(
	SSL_CTX *ctx,
	int command,
	long number,
	void *pointer)
{
	long answer;

	UNUSED_PARAMETER(pointer);

	/* A missing context has nothing to set or get. */
	if (ctx == NULL) {
		ssl_queue(CRYC_R_PASSED_NULL_PARAMETER);
		return 0;
	}

	/* Only the four version commands are known. */
	if (command != SSL_CTRL_SET_MIN_PROTO_VERSION &&
	    command != SSL_CTRL_SET_MAX_PROTO_VERSION &&
	    command != SSL_CTRL_GET_MIN_PROTO_VERSION &&
	    command != SSL_CTRL_GET_MAX_PROTO_VERSION)
		return 0;

	/* Sets or gets the bound under the lock, as the SSLs made from this context read them. */
	cryc_os_mutex_lock(&ctx->lock);

	answer = ssl_version_ctrl(&ctx->min_version, &ctx->max_version, command, number);

	cryc_os_mutex_unlock(&ctx->lock);

	/* Reports 1 for a set, the setting for a get, 0 for a value refused. */
	return answer;
}

/*
 * Returns the context's store (owned by the context; X509_STORE_add_cert
 * adds to it).
 */
X509_STORE *
SSL_CTX_get_cert_store(
	const SSL_CTX *ctx)
{
	/* A missing context has no store. */
	if (ctx == NULL) {
		ssl_queue(CRYC_R_PASSED_NULL_PARAMETER);
		return NULL;
	}

	/* Succeeded: the store the context made, which lives as long as the context. */
	return ctx->store;
}

/*
 * Makes a connection object from a context (taking a reference to it);
 * NULL on failure.
 */
SSL *
SSL_new(
	SSL_CTX *ctx)
{
	SSL *ssl;

	/* Refuses a missing context. */
	if (ctx == NULL) {
		ssl_queue(CRYC_R_PASSED_NULL_PARAMETER);
		return NULL;
	}

	/* Allocates the connection object (the connection itself is made at the first use). */
	ssl = calloc(1, sizeof(*ssl));
	if (ssl == NULL) {
		ssl_queue(CRYC_R_MALLOC_FAILURE);
		return NULL;
	}

	/* No socket yet, no failure, and a verification that has not found fault. */
	ssl->descriptor = -1;
	ssl->last_error = SSL_ERROR_NONE;
	ssl->verify_result = X509_V_OK;

	/* The context's settings, copied together under its lock: later changes to the context do not reach this SSL. */
	cryc_os_mutex_lock(&ctx->lock);

	ssl->min_version = ctx->min_version;
	ssl->max_version = ctx->max_version;
	ssl->options = ctx->options;
	ssl->verify_mode = ctx->verify_mode;
	ssl->verify_callback = ctx->verify_callback;
	memcpy(ssl->alpn, ctx->alpn, ctx->alpn_size);
	ssl->alpn_size = ctx->alpn_size;

	cryc_os_mutex_unlock(&ctx->lock);

	/* The SSL keeps its context, and with it the store, alive until it is freed. */
	cryc_os_atomic_add(&ctx->references, 1L);
	ssl->ctx = ctx;

	/* Succeeded: a connection object, owned by the caller. */
	return ssl;
}

/*
 * Frees a connection (without sending anything; SSL_shutdown first for a
 * clean close), also one never connected; NULL is ignored.
 */
void
SSL_free(
	SSL *ssl)
{
	SSL_CTX *ctx;

	/* Nothing to free. */
	if (ssl == NULL)
		return;

	/* A connection that was started holds buffers and secrets, wiped by its own free. */
	if (ssl->started)
		sslc_conn_free(&ssl->conn);

	/* Gives up the SSL's reference to the server's certificate (a caller of SSL_get1_peer_certificate may still hold one). */
	X509_free(ssl->peer_certificate);

	/* Frees the object, then gives up its reference to the context. */
	ctx = ssl->ctx;
	free(ssl);
	SSL_CTX_free(ctx);
}

/*
 * Sets the socket: a file descriptor on zedBSD, a SOCKET (as int) on
 * Windows, where the program has called WSAStartup before (as with
 * OpenSSL; the library does not).  Returns 1, or 0 for a negative value.
 */
int
SSL_set_fd(
	SSL *ssl,
	int descriptor)
{
	/* Refuses a missing SSL. */
	if (ssl == NULL) {
		ssl_queue(CRYC_R_PASSED_NULL_PARAMETER);
		return 0;
	}

	/* Refuses a value that cannot be a descriptor. */
	if (descriptor < 0) {
		ssl_queue(CRYC_R_PASSED_INVALID_ARGUMENT);
		return 0;
	}

	/* Records the socket the connection reads and writes. */
	ssl->descriptor = (intptr_t)descriptor;

	/* Succeeded: the socket is set. */
	return 1;
}

/*
 * The connection ctrls: SSL_CTRL_SET_TLSEXT_HOSTNAME with
 * TLSEXT_NAMETYPE_host_name and a host name (the SNI name; 1, or 0 for a
 * name that is not a valid host name), and the version ctrls as
 * SSL_CTX_ctrl.  Another command returns 0.
 */
long
SSL_ctrl(
	SSL *ssl,
	int command,
	long number,
	void *pointer)
{
	uint16_t minimum;
	uint16_t maximum;
	long answer;

	/* A missing SSL has nothing to set or get. */
	if (ssl == NULL) {
		ssl_queue(CRYC_R_PASSED_NULL_PARAMETER);
		return 0;
	}

	/* The name for the server name indication. */
	if (command == SSL_CTRL_SET_TLSEXT_HOSTNAME) {
		answer = ssl_set_server_name(ssl, number, pointer);
		return answer;
	}

	/* Only the four version commands are known besides the name. */
	if (command != SSL_CTRL_SET_MIN_PROTO_VERSION &&
	    command != SSL_CTRL_SET_MAX_PROTO_VERSION &&
	    command != SSL_CTRL_GET_MIN_PROTO_VERSION &&
	    command != SSL_CTRL_GET_MAX_PROTO_VERSION)
		return 0;

	/* A bound cannot change once the handshake has begun with the bounds it was given. */
	if (ssl->started &&
	    (command == SSL_CTRL_SET_MIN_PROTO_VERSION || command == SSL_CTRL_SET_MAX_PROTO_VERSION)) {
		ssl_queue(CRYC_R_UNSUPPORTED);
		return 0;
	}

	/* The SSL's own bounds (copied from the context by SSL_new); 0 means unset. */
	minimum = ssl->min_version;
	maximum = ssl->max_version;
	answer = ssl_version_ctrl(&minimum, &maximum, command, number);

	/* A set that was accepted is kept in the SSL. */
	if (command == SSL_CTRL_SET_MIN_PROTO_VERSION || command == SSL_CTRL_SET_MAX_PROTO_VERSION) {
		if (answer == 1L) {
			ssl->min_version = minimum;
			ssl->max_version = maximum;
		}

		/* Reports 1 for a set kept, 0 for a value refused. */
		return answer;
	}

	/* Reports the SSL's bound (0 when unset). */
	return answer;
}

/*
 * Sets the name the certificate must match, as OpenSSL 3.5's
 * SSL_set1_host: clears the host and the address set before, then an IP
 * address literal (X509_VERIFY_PARAM_set1_ip_asc's forms) sets the address
 * and any other text sets the host name (X509_VERIFY_PARAM_set1_host).
 * NULL or an empty text clears both.  Returns 1, or 0 for a text that is neither.
 */
int
SSL_set1_host(
	SSL *ssl,
	const char *host)
{
	int form;
	int done;

	/* Refuses a missing SSL. */
	if (ssl == NULL) {
		ssl_queue(CRYC_R_PASSED_NULL_PARAMETER);
		return 0;
	}

	/* Clears both settings first, so that a failure below leaves no name set. */
	X509_VERIFY_PARAM_set1_host(&ssl->param, NULL, 0);
	memset(ssl->param.params.ip, 0, sizeof(ssl->param.params.ip));
	ssl->param.params.ip_size = 0U;

	/* NULL and the empty text switch the name checks off. */
	if (host == NULL || host[0] == '\0')
		return 1;

	/* Finds out whether the text is written as an address. */
	form = ssl_address_form(host);

	/* An address is set as the address to match (its own error is queued when it is not one). */
	if (form != 0) {
		done = X509_VERIFY_PARAM_set1_ip_asc(&ssl->param, host);
		return done;
	}

	/* Any other text is a host name (the error is queued when it is not a valid one). */
	done = X509_VERIFY_PARAM_set1_host(&ssl->param, host, 0);

	/* Reports whether the name was accepted. */
	return done;
}

/*
 * Returns the SSL's verification parameters (owned by the SSL).
 */
X509_VERIFY_PARAM *
SSL_get0_param(
	SSL *ssl)
{
	/* A missing SSL has no parameters. */
	if (ssl == NULL) {
		ssl_queue(CRYC_R_PASSED_NULL_PARAMETER);
		return NULL;
	}

	/* Succeeded: the parameters inside the SSL. */
	return &ssl->param;
}

/*
 * Sets the protocols a ClientHello of SSLs made after offers in ALPN, in
 * the wire form (each name a length byte of 1 to 255 and its bytes, in
 * preference order); protos_len 0 offers none.  The list is copied.
 * Returns 0 on success and 1 on failure, as OpenSSL does: a missing
 * context, a list that is not whole names, a list over SSLC_ALPN_LIST_MAX
 * bytes.
 */
int
SSL_CTX_set_alpn_protos(
	SSL_CTX *ctx,
	const unsigned char *protos,
	unsigned int protos_len)
{
	/* A missing context has no setting to change. */
	if (ctx == NULL) {
		ssl_queue(CRYC_R_PASSED_NULL_PARAMETER);
		return 1;
	}

	/* A list that is not whole names, or too long, changes nothing. */
	if (!ssl_alpn_valid(protos, protos_len)) {
		ssl_queue(CRYC_R_PASSED_INVALID_ARGUMENT);
		return 1;
	}

	/* Replaces the list as a whole, under the lock the SSLs made from the context copy under. */
	cryc_os_mutex_lock(&ctx->lock);

	memset(ctx->alpn, 0, sizeof(ctx->alpn));
	if (protos_len > 0U)
		memcpy(ctx->alpn, protos, protos_len);
	ctx->alpn_size = protos_len;

	cryc_os_mutex_unlock(&ctx->lock);

	/* Succeeded: the list is set. */
	return 0;
}

/*
 * Sets the protocols this connection's ClientHello offers in ALPN (as
 * SSL_CTX_set_alpn_protos), before the handshake.  Returns 0 on success
 * and 1 on failure: a missing SSL, a bad list, or a connection already
 * started.
 */
int
SSL_set_alpn_protos(
	SSL *ssl,
	const unsigned char *protos,
	unsigned int protos_len)
{
	/* A missing SSL has no setting to change. */
	if (ssl == NULL) {
		ssl_queue(CRYC_R_PASSED_NULL_PARAMETER);
		return 1;
	}

	/* A list that is not whole names, or too long, changes nothing. */
	if (!ssl_alpn_valid(protos, protos_len)) {
		ssl_queue(CRYC_R_PASSED_INVALID_ARGUMENT);
		return 1;
	}

	/* The handshake has copied the list once the connection is made. */
	if (ssl->started) {
		ssl_queue(CRYC_R_PASSED_INVALID_ARGUMENT);
		return 1;
	}

	/* Replaces the list. */
	memset(ssl->alpn, 0, sizeof(ssl->alpn));
	if (protos_len > 0U)
		memcpy(ssl->alpn, protos, protos_len);
	ssl->alpn_size = protos_len;

	/* Succeeded: the list is set. */
	return 0;
}

/*
 * Gives the protocol the server selected in ALPN: *data points into the
 * SSL (valid until SSL_free) and *len is its length; *data is NULL and *len
 * 0 when none was selected, or the handshake has not finished.
 */
void
SSL_get0_alpn_selected(
	const SSL *ssl,
	const unsigned char **data,
	unsigned int *len)
{
	/* No answer yet: none selected. */
	if (data != NULL)
		*data = NULL;
	if (len != NULL)
		*len = 0U;
	if (ssl == NULL || data == NULL || len == NULL)
		return;

	/* Only a finished handshake has a selection to report. */
	if (!ssl->started || (ssl->conn.flags & SSLC_CONN_CONNECTED) == 0U)
		return;
	if (ssl->conn.hs.alpn_selected_size == 0U)
		return;

	/* Succeeded: the name the handshake kept. */
	*data = ssl->conn.hs.alpn_selected;
	*len = (unsigned int)ssl->conn.hs.alpn_selected_size;
}

/*
 * Runs the handshake.  Returns 1 when done; 0 or -1 on failure or when the
 * socket would block (SSL_get_error tells which); call again with the same
 * SSL after the socket is ready.
 */
int
SSL_connect(
	SSL *ssl)
{
	int error;
	int result;

	/* Begins the call: a missing SSL fails, the last call's state is reset. */
	error = ssl_enter(ssl);
	if (error != 0)
		return -1;

	/* Makes the connection at the first call. */
	error = ssl_start(ssl);
	if (error != 0)
		return -1;

	/*
	 * Runs the handshake as far as the socket lets it go (a handshake
	 * already done is done, unless the connection failed since: then it is
	 * shut down).
	 */
	result = 0;
	error = ssl_handshake(ssl, SSL_OPERATION_HANDSHAKE, &result);
	if (error != 0)
		return result;

	/* Succeeded: the handshake is complete. */
	return 1;
}

/*
 * Runs the server TLS handshake.  Returns 1 when done, or 0/-1 on error/wait.
 */
int
SSL_accept(
	SSL *ssl)
{
	int error;
	int result;

	error = ssl_enter(ssl);
	if (error != 0)
		return -1;

	error = ssl_start(ssl);
	if (error != 0)
		return -1;

	result = 0;
	error = ssl_handshake(ssl, SSL_OPERATION_HANDSHAKE, &result);
	if (error != 0)
		return result;

	return 1;
}

/*
 * Loads a DER-encoded X.509 certificate into ctx for server TLS.
 */
int
SSL_CTX_use_certificate_ASN1(
	SSL_CTX *ctx,
	int len,
	const unsigned char *d)
{
	uint8_t *copy;

	if (ctx == NULL || d == NULL || len <= 0)
		return 0;

	copy = (uint8_t *)malloc((size_t)len);
	if (copy == NULL)
		return 0;

	memcpy(copy, d, (size_t)len);
	cryc_os_mutex_lock(&ctx->lock);
	free(ctx->cert_der);
	ctx->cert_der = copy;
	ctx->cert_der_len = (size_t)len;
	cryc_os_mutex_unlock(&ctx->lock);
	return 1;
}

/*
 * Loads a raw 32-byte ECDSA P-256 private key into ctx for server TLS.
 */
int
SSL_CTX_use_PrivateKey_ASN1(
	int pk,
	SSL_CTX *ctx,
	const unsigned char *d,
	long len)
{
	uint8_t *copy;

	(void)pk;
	if (ctx == NULL || d == NULL || len <= 0)
		return 0;

	copy = (uint8_t *)malloc((size_t)len);
	if (copy == NULL)
		return 0;

	memcpy(copy, d, (size_t)len);
	cryc_os_mutex_lock(&ctx->lock);
	if (ctx->ec_priv != NULL) {
		cryc_wipe(ctx->ec_priv, ctx->ec_priv_len);
		free(ctx->ec_priv);
	}

	ctx->ec_priv = copy;
	ctx->ec_priv_len = (size_t)len;
	cryc_os_mutex_unlock(&ctx->lock);
	return 1;
}

/*
 * Loads a PEM or DER certificate file into ctx.
 */
int
SSL_CTX_use_certificate_file(
	SSL_CTX *ctx,
	const char *file,
	int type)
{
	uint8_t *buf;
	size_t size;
	uint8_t *der;
	size_t der_len;
	size_t pos;
	int ok;

	if (ctx == NULL || file == NULL)
		return 0;

	buf = NULL;
	size = 0U;
	if (cryc_os_read_file(file, 262144U, &buf, &size) != 0)
		return 0;

	if (type == SSL_FILETYPE_ASN1) {
		ok = SSL_CTX_use_certificate_ASN1(ctx, (int)size, buf);
		free(buf);
		return ok;
	}

	pos = 0U;
	der = NULL;
	der_len = 0U;
	if (cryc_pem_next_certificate((const char *)buf, size, &pos, &der,
				      &der_len) != 0 ||
	    der == NULL) {
		free(buf);
		return 0;
	}

	ok = SSL_CTX_use_certificate_ASN1(ctx, (int)der_len, der);
	free(der);
	free(buf);
	return ok;
}

/*
 * Reads one DER tag-length-value element from buf[pos..len].
 */
static int
sslc_read_der_tlv(
	const uint8_t *buf,
	size_t len,
	size_t *pos,
	uint8_t *out_tag,
	const uint8_t **out_val,
	size_t *out_vlen)
{
	uint8_t tag;
	uint8_t lb;
	size_t vlen;
	size_t nbytes;
	size_t i;

	if (*pos >= len)
		return -1;
	tag = buf[(*pos)++];
	if (*pos >= len)
		return -1;
	lb = buf[(*pos)++];
	if ((lb & 0x80U) == 0U) {
		vlen = lb;
	} else {
		nbytes = lb & 0x7FU;
		if (nbytes == 0U || nbytes > 2U || *pos + nbytes > len)
			return -1;
		vlen = 0U;
		for (i = 0U; i < nbytes; i++)
			vlen = (vlen << 8) | buf[(*pos)++];
	}
	if (*pos + vlen > len)
		return -1;

	*out_tag = tag;
	*out_val = buf + *pos;
	*out_vlen = vlen;
	*pos += vlen;
	return 0;
}

/*
 * Extracts a 32-byte ECDSA P-256 private scalar from SEC1 ECPrivateKey
 * or PKCS#8 PrivateKeyInfo DER.
 */
static int
sslc_extract_p256_priv_der(
	const uint8_t *der,
	size_t der_len,
	uint8_t out_priv[32])
{
	static const uint8_t oid_ec_pubkey[7] = {
		0x2AU, 0x86U, 0x48U, 0xCEU, 0x3DU, 0x02U, 0x01U
	};
	size_t pos;
	uint8_t tag;
	const uint8_t *seq;
	size_t seq_len;
	size_t spos;
	const uint8_t *ver;
	size_t ver_len;
	const uint8_t *val;
	size_t vlen;

	pos = 0U;
	if (sslc_read_der_tlv(der, der_len, &pos, &tag, &seq, &seq_len) != 0 ||
	    tag != 0x30U)
		return -1;

	spos = 0U;
	if (sslc_read_der_tlv(seq, seq_len, &spos, &tag, &ver, &ver_len) != 0 ||
	    tag != 0x02U || ver_len != 1U)
		return -1;

	if (ver[0] == 0x01U) {
		/* SEC1 ECPrivateKey: version INTEGER 1, privateKey OCTET STRING (32). */
		if (sslc_read_der_tlv(seq, seq_len, &spos, &tag, &val, &vlen) != 0 ||
		    tag != 0x04U || vlen != 32U)
			return -1;
		memcpy(out_priv, val, 32U);
		return 0;
	}

	if (ver[0] == 0x00U) {
		/* PKCS#8 PrivateKeyInfo: version 0, AlgorithmIdentifier, privateKey OCTET STRING. */
		const uint8_t *alg;
		size_t alg_len;
		size_t apos;
		const uint8_t *oid;
		size_t oid_len;

		if (sslc_read_der_tlv(seq, seq_len, &spos, &tag, &alg, &alg_len) != 0 ||
		    tag != 0x30U)
			return -1;
		apos = 0U;
		if (sslc_read_der_tlv(alg, alg_len, &apos, &tag, &oid, &oid_len) != 0 ||
		    tag != 0x06U || oid_len != sizeof(oid_ec_pubkey) ||
		    memcmp(oid, oid_ec_pubkey, sizeof(oid_ec_pubkey)) != 0)
			return -1;
		if (sslc_read_der_tlv(seq, seq_len, &spos, &tag, &val, &vlen) != 0 ||
		    tag != 0x04U)
			return -1;
		return sslc_extract_p256_priv_der(val, vlen, out_priv);
	}

	return -1;
}

/*
 * Encodes der[0..der_len) as a PEM block with the given label into a
 * malloc'd NUL-terminated buffer.
 */
static int
sslc_encode_pem(
	const char *label,
	const uint8_t *der,
	size_t der_len,
	char **out_pem,
	size_t *out_len)
{
	static const char b64[] =
		"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	size_t label_len;
	size_t b64_len;
	size_t lines;
	size_t cap;
	char *buf;
	size_t pos;
	size_t i;
	size_t col;

	label_len = strlen(label);
	b64_len = ((der_len + 2U) / 3U) * 4U;
	lines = (b64_len + 63U) / 64U;
	if (lines == 0U)
		lines = 1U;
	cap = 11U + label_len + 6U + b64_len + lines + 9U + label_len + 6U + 1U;
	buf = (char *)malloc(cap);
	if (buf == NULL)
		return -1;

	pos = 0U;
	memcpy(buf + pos, "-----BEGIN ", 11U);
	pos += 11U;
	memcpy(buf + pos, label, label_len);
	pos += label_len;
	memcpy(buf + pos, "-----\n", 6U);
	pos += 6U;

	col = 0U;
	for (i = 0U; i < der_len; i += 3U) {
		uint32_t v = ((uint32_t)der[i]) << 16;
		char q[4];
		size_t k;

		if (i + 1U < der_len)
			v |= ((uint32_t)der[i + 1U]) << 8;
		if (i + 2U < der_len)
			v |= (uint32_t)der[i + 2U];

		q[0] = b64[(v >> 18) & 0x3FU];
		q[1] = b64[(v >> 12) & 0x3FU];
		q[2] = (i + 1U < der_len) ? b64[(v >> 6) & 0x3FU] : '=';
		q[3] = (i + 2U < der_len) ? b64[v & 0x3FU] : '=';
		for (k = 0U; k < 4U; k++) {
			buf[pos++] = q[k];
			col++;
			if (col == 64U) {
				buf[pos++] = '\n';
				col = 0U;
			}
		}
	}
	if (col != 0U)
		buf[pos++] = '\n';

	memcpy(buf + pos, "-----END ", 9U);
	pos += 9U;
	memcpy(buf + pos, label, label_len);
	pos += label_len;
	memcpy(buf + pos, "-----\n", 6U);
	pos += 6U;
	buf[pos] = '\0';

	*out_pem = buf;
	*out_len = pos;
	return 0;
}

/*
 * Finds a PEM block matching begin_hdr / end_hdr in text[0..size) and
 * base64-decodes it into a malloc'd DER buffer.
 */
static int
sslc_decode_pem_block(
	const char *text,
	size_t size,
	const char *begin_hdr,
	const char *end_hdr,
	uint8_t **out_der,
	size_t *out_len)
{
	size_t blen;
	size_t elen;
	size_t i;
	size_t body_start;
	size_t body_end;
	size_t room;
	uint8_t *der;
	size_t written;

	blen = strlen(begin_hdr);
	elen = strlen(end_hdr);
	body_start = size;
	for (i = 0U; i + blen <= size; i++) {
		if (memcmp(text + i, begin_hdr, blen) == 0) {
			body_start = i + blen;
			break;
		}
	}
	if (body_start >= size)
		return -1;

	while (body_start < size &&
	       (text[body_start] == '\r' || text[body_start] == '\n'))
		body_start++;

	body_end = size;
	for (i = body_start; i + elen <= size; i++) {
		if (memcmp(text + i, end_hdr, elen) == 0) {
			body_end = i;
			break;
		}
	}
	if (body_end >= size || body_end <= body_start)
		return -1;

	room = ((body_end - body_start) / 4U + 1U) * 3U;
	der = (uint8_t *)malloc(room);
	if (der == NULL)
		return -1;

	written = 0U;
	if (cryc_base64_decode(text + body_start, body_end - body_start,
			       der, room, &written) != 0 ||
	    written == 0U) {
		cryc_wipe(der, room);
		free(der);
		return -1;
	}

	*out_der = der;
	*out_len = written;
	return 0;
}

/*
 * Loads a private key file (PEM PKCS#8 / SEC1 EC, or raw 32-byte P-256) into ctx.
 */
int
SSL_CTX_use_PrivateKey_file(
	SSL_CTX *ctx,
	const char *file,
	int type)
{
	uint8_t *buf;
	size_t size;
	uint8_t *der;
	size_t der_len;
	uint8_t priv32[32];
	int ok;

	if (ctx == NULL || file == NULL)
		return 0;

	buf = NULL;
	size = 0U;
	if (cryc_os_read_file(file, 65536U, &buf, &size) != 0)
		return 0;

	ok = 0;
	if (size == 32U) {
		ok = SSL_CTX_use_PrivateKey_ASN1(0, ctx, buf, (long)size);
	} else if (type == SSL_FILETYPE_ASN1) {
		if (sslc_extract_p256_priv_der(buf, size, priv32) == 0)
			ok = SSL_CTX_use_PrivateKey_ASN1(0, ctx, priv32, 32L);
	} else {
		der = NULL;
		der_len = 0U;
		if (sslc_decode_pem_block((const char *)buf, size,
					  "-----BEGIN PRIVATE KEY-----",
					  "-----END PRIVATE KEY-----",
					  &der, &der_len) != 0) {
			(void)sslc_decode_pem_block((const char *)buf, size,
						    "-----BEGIN EC PRIVATE KEY-----",
						    "-----END EC PRIVATE KEY-----",
						    &der, &der_len);
		}
		if (der != NULL) {
			if (sslc_extract_p256_priv_der(der, der_len, priv32) == 0)
				ok = SSL_CTX_use_PrivateKey_ASN1(0, ctx, priv32, 32L);
			cryc_wipe(der, der_len);
			free(der);
		}
	}

	cryc_wipe(priv32, sizeof(priv32));
	cryc_wipe(buf, size);
	free(buf);
	return ok;
}

/*
 * Generates an ECDSA P-256 keypair and self-signed X.509 v3 certificate
 * directly on ctx.
 */
int
SSL_CTX_generate_self_signed(
	SSL_CTX *ctx,
	const char *common_name)
{
	uint8_t *cert_der;
	size_t cert_len;
	uint8_t *priv32;

	if (ctx == NULL)
		return 0;

	cert_der = NULL;
	cert_len = 0U;
	priv32 = NULL;
	if (sslc_srv_generate_self_signed(common_name, cryc_os_random, NULL,
					  &cert_der, &cert_len, &priv32) != 0)
		return 0;

	cryc_os_mutex_lock(&ctx->lock);
	free(ctx->cert_der);
	if (ctx->ec_priv != NULL) {
		cryc_wipe(ctx->ec_priv, ctx->ec_priv_len);
		free(ctx->ec_priv);
	}

	ctx->cert_der = cert_der;
	ctx->cert_der_len = cert_len;
	ctx->ec_priv = priv32;
	ctx->ec_priv_len = 32U;
	cryc_os_mutex_unlock(&ctx->lock);
	return 1;
}

/*
 * Returns the DER-encoded leaf certificate configured on the context.
 */
int
SSL_CTX_get0_certificate_ASN1(
	SSL_CTX *ctx,
	const uint8_t **der,
	size_t *len)
{
	if (ctx == NULL || der == NULL || len == NULL)
		return 0;

	cryc_os_mutex_lock(&ctx->lock);
	*der = ctx->cert_der;
	*len = ctx->cert_der_len;
	cryc_os_mutex_unlock(&ctx->lock);
	return (*der != NULL && *len > 0U) ? 1 : 0;
}

/*
 * Exports the configured certificate and P-256 private key as PEM-encoded
 * NUL-terminated buffers (caller frees *cert_pem and *key_pem).
 */
int
SSL_CTX_export_PEM(
	SSL_CTX *ctx,
	char **cert_pem,
	size_t *cert_len,
	char **key_pem,
	size_t *key_len)
{
	static const uint8_t pkcs8_p256_prefix[35] = {
		0x30U, 0x41U,
		0x02U, 0x01U, 0x00U,
		0x30U, 0x13U,
		0x06U, 0x07U, 0x2AU, 0x86U, 0x48U, 0xCEU, 0x3DU, 0x02U, 0x01U,
		0x06U, 0x08U, 0x2AU, 0x86U, 0x48U, 0xCEU, 0x3DU, 0x03U, 0x01U, 0x07U,
		0x04U, 0x27U,
		0x30U, 0x25U,
		0x02U, 0x01U, 0x01U,
		0x04U, 0x20U
	};
	uint8_t *cert_copy;
	size_t cert_copy_len;
	uint8_t pkcs8[67];
	int has_both;

	if (ctx == NULL || cert_pem == NULL || cert_len == NULL ||
	    key_pem == NULL || key_len == NULL)
		return 0;

	*cert_pem = NULL;
	*cert_len = 0U;
	*key_pem = NULL;
	*key_len = 0U;

	cert_copy = NULL;
	cert_copy_len = 0U;
	has_both = 0;

	cryc_os_mutex_lock(&ctx->lock);
	if (ctx->cert_der != NULL && ctx->cert_der_len > 0U &&
	    ctx->ec_priv != NULL && ctx->ec_priv_len == 32U) {
		cert_copy = (uint8_t *)malloc(ctx->cert_der_len);
		if (cert_copy != NULL) {
			memcpy(cert_copy, ctx->cert_der, ctx->cert_der_len);
			cert_copy_len = ctx->cert_der_len;
			memcpy(pkcs8, pkcs8_p256_prefix, sizeof(pkcs8_p256_prefix));
			memcpy(pkcs8 + sizeof(pkcs8_p256_prefix), ctx->ec_priv, 32U);
			has_both = 1;
		}
	}
	cryc_os_mutex_unlock(&ctx->lock);

	if (!has_both) {
		free(cert_copy);
		return 0;
	}

	if (sslc_encode_pem("CERTIFICATE", cert_copy, cert_copy_len,
			    cert_pem, cert_len) != 0 ||
	    sslc_encode_pem("PRIVATE KEY", pkcs8, sizeof(pkcs8),
			    key_pem, key_len) != 0) {
		cryc_wipe(pkcs8, sizeof(pkcs8));
		free(cert_copy);
		free(*cert_pem);
		free(*key_pem);
		*cert_pem = NULL;
		*cert_len = 0U;
		*key_pem = NULL;
		*key_len = 0U;
		return 0;
	}

	cryc_wipe(pkcs8, sizeof(pkcs8));
	free(cert_copy);
	return 1;
}

/*
 * Reads up to length bytes of application data (running the handshake
 * first when it is not done).  A length of 0 or less returns -1 with
 * SSL_R_BAD_LENGTH queued (SSL_ERROR_SSL).  Returns the count (> 0), or 0
 * or -1 (SSL_get_error: WANT_READ, WANT_WRITE, ZERO_RETURN after the
 * peer's close_notify or, with SSL_OP_IGNORE_UNEXPECTED_EOF, after an EOF
 * without it; SYSCALL with errno; SSL otherwise).
 */
int
SSL_read(
	SSL *ssl,
	void *buffer,
	int length)
{
	size_t done;
	unsigned wants;
	int was_failed;
	int error;
	int result;

	/* Begins the call: a missing SSL fails, the last call's state is reset. */
	error = ssl_enter(ssl);
	if (error != 0)
		return -1;

	/* A length that is not positive is the caller's mistake, not an end of the stream. */
	if (length <= 0) {
		ssl_refuse(ssl, SSL_R_BAD_LENGTH);
		return -1;
	}

	/* A missing buffer cannot take the data. */
	if (buffer == NULL) {
		ssl_refuse(ssl, CRYC_R_PASSED_NULL_PARAMETER);
		return -1;
	}

	/* Makes the connection at the first call. */
	error = ssl_start(ssl);
	if (error != 0)
		return -1;

	/* Runs the handshake first when it is not done. */
	result = 0;
	error = ssl_handshake(ssl, SSL_OPERATION_READ, &result);
	if (error != 0)
		return result;

	/* Reads the application data. */
	was_failed = 0;
	if ((ssl->conn.flags & SSLC_CONN_FAILED) != 0U)
		was_failed = 1;
	wants = 0;
	done = 0;
	error = sslc_conn_read(&ssl->conn, (uint8_t *)buffer, (size_t)length, &done, &wants);
	if (error == 0)
		return (int)done;

	/* Classifies why no data came. */
	result = ssl_finish(ssl, SSL_OPERATION_READ, error, wants, was_failed);

	/* Reports -1 for a failure or a wait, 0 for a peer that closed. */
	return result;
}

/*
 * Writes length bytes (all of them, in records of at most 16 KiB) and
 * returns length, or 0 or -1 as SSL_read.  After WANT_WRITE or WANT_READ
 * the call must be repeated with the same buffer and length (OpenSSL's
 * rule); the bytes already taken are not taken again.  A repeated call
 * with a length smaller than the bytes already taken returns -1 with
 * SSL_R_BAD_WRITE_RETRY (SSL_ERROR_SSL); a length of 0 or less returns -1
 * with SSL_R_BAD_LENGTH.
 */
int
SSL_write(
	SSL *ssl,
	const void *buffer,
	int length)
{
	size_t done;
	unsigned wants;
	int was_failed;
	int error;
	int result;

	/* Begins the call: a missing SSL fails, the last call's state is reset. */
	error = ssl_enter(ssl);
	if (error != 0)
		return -1;

	/* A length that is not positive is the caller's mistake. */
	if (length <= 0) {
		ssl_refuse(ssl, SSL_R_BAD_LENGTH);
		return -1;
	}

	/* A missing buffer has nothing to send. */
	if (buffer == NULL) {
		ssl_refuse(ssl, CRYC_R_PASSED_NULL_PARAMETER);
		return -1;
	}

	/* A retry may not name fewer bytes than the earlier try already took. */
	if (ssl->started && ssl->conn.taken > (size_t)length) {
		ssl_refuse(ssl, SSL_R_BAD_WRITE_RETRY);
		return -1;
	}

	/* Makes the connection at the first call. */
	error = ssl_start(ssl);
	if (error != 0)
		return -1;

	/* Runs the handshake first when it is not done. */
	result = 0;
	error = ssl_handshake(ssl, SSL_OPERATION_WRITE, &result);
	if (error != 0)
		return result;

	/* Writes the application data. */
	was_failed = 0;
	if ((ssl->conn.flags & SSLC_CONN_FAILED) != 0U)
		was_failed = 1;
	wants = 0;
	done = 0;
	error = sslc_conn_write(&ssl->conn, (const uint8_t *)buffer, (size_t)length, &done, &wants);
	if (error == 0)
		return length;

	/* Classifies why the write did not finish. */
	result = ssl_finish(ssl, SSL_OPERATION_WRITE, error, wants, was_failed);

	/* Reports -1 for a failure or a wait, 0 for a peer that closed. */
	return result;
}

/*
 * Classifies the result of the last SSL_connect, SSL_read, SSL_write or
 * SSL_shutdown on ssl (result is its return value).  The classification is
 * the one that call stored (it does not look at the error queue again);
 * for SSL_ERROR_SYSCALL it also sets errno back to the value the failing
 * socket call left, so a program may read errno after it.
 * SSL_ERROR_NONE for a positive result; WANT_READ or WANT_WRITE when the
 * socket would block; ZERO_RETURN for a clean close; SYSCALL for a socket
 * failure (errno set; an EOF without close_notify, without
 * SSL_OP_IGNORE_UNEXPECTED_EOF, is SSL_ERROR_SSL with
 * SSL_R_UNEXPECTED_EOF_WHILE_READING queued, as in OpenSSL 3);
 * SSL_ERROR_SSL otherwise.
 */
int
SSL_get_error(
	const SSL *ssl,
	int result)
{
	/* A missing SSL is reported as a failure of the library. */
	if (ssl == NULL)
		return SSL_ERROR_SSL;

	/* A positive result is never an error. */
	if (result > 0)
		return SSL_ERROR_NONE;

	/* A socket failure gives its errno back to the program. */
	if (ssl->last_error == SSL_ERROR_SYSCALL)
		errno = ssl->last_errno;

	/* Succeeded: the classification the last call stored. */
	return ssl->last_error;
}

/*
 * Returns the decrypted bytes buffered and not yet read.
 */
int
SSL_pending(
	const SSL *ssl)
{
	size_t count;

	/* A missing SSL, or one never started, holds nothing. */
	if (ssl == NULL)
		return 0;
	if (!ssl->started)
		return 0;

	/* The bytes of the opened record not yet given out, cut to what an int holds. */
	count = sslc_conn_pending(&ssl->conn);
	if (count > 0x7fffffffUL)
		count = 0x7fffffffUL;

	/* Reports the buffered application bytes. */
	return (int)count;
}

/*
 * Sends close_notify (once).  Returns 0 after sending it when the peer's
 * has not been received, 1 when both have, -1 on failure or blocking
 * (SSL_get_error).  Before the handshake is complete (never started, or in
 * progress) nothing is sent and -1 is returned with
 * SSL_R_SHUTDOWN_WHILE_IN_INIT (SSL_ERROR_SSL); after a fatal alert was
 * sent or received nothing is sent and -1 is returned with
 * SSL_R_PROTOCOL_IS_SHUTDOWN.
 */
int
SSL_shutdown(
	SSL *ssl)
{
	unsigned wants;
	int both;
	int error;
	int result;

	/* Begins the call: a missing SSL fails, the last call's state is reset. */
	error = ssl_enter(ssl);
	if (error != 0)
		return -1;

	/* Nothing can be closed that was never started. */
	if (!ssl->started) {
		ssl_refuse(ssl, SSL_R_SHUTDOWN_WHILE_IN_INIT);
		return -1;
	}

	/* After a fatal alert the connection is over; no close_notify follows it. */
	if ((ssl->conn.flags & SSLC_CONN_FAILED) != 0U) {
		ssl_refuse(ssl, SSL_R_PROTOCOL_IS_SHUTDOWN);
		return -1;
	}

	/* A handshake still in progress is not closed with a close_notify. */
	if ((ssl->conn.flags & SSLC_CONN_CONNECTED) == 0U) {
		ssl_refuse(ssl, SSL_R_SHUTDOWN_WHILE_IN_INIT);
		return -1;
	}

	/* Sends the close_notify (once) and learns whether the peer's has come. */
	wants = 0;
	both = 0;
	error = sslc_conn_shutdown(&ssl->conn, &both, &wants);
	if (error != 0) {
		result = ssl_finish(ssl, SSL_OPERATION_SHUTDOWN, error, wants, 0);
		return result;
	}

	/* Both close_notify alerts is 1. */
	if (both != 0)
		return 1;

	/* Succeeded: this side's is sent and the peer's is not yet received (0 is not an error). */
	return 0;
}

/*
 * Returns the X509_V_ result of the last handshake's verification
 * (X509_V_OK before one).
 */
long
SSL_get_verify_result(
	const SSL *ssl)
{
	long code;

	/* A missing SSL is not a verified one. */
	if (ssl == NULL)
		return X509_V_ERR_UNSPECIFIED;

	/* The verdict of the handshake so far, kept after the handshake failed. */
	code = ssl_verify_code(ssl);

	/* Reports the result. */
	return code;
}

/*
 * Returns the server's leaf certificate with one more reference (the
 * caller frees it with X509_free), or NULL before a handshake is complete.
 */
X509 *
SSL_get1_peer_certificate(
	const SSL *ssl)
{
	X509 *certificate;

	/* A missing SSL has no peer. */
	if (ssl == NULL)
		return NULL;

	/* Before the end of a handshake there is no certificate kept. */
	certificate = ssl->peer_certificate;
	if (certificate == NULL)
		return NULL;

	/* The caller's own reference; the SSL keeps its one. */
	cryc_os_atomic_add(&certificate->references, 1L);

	/* Succeeded: the certificate, with a reference for the caller. */
	return certificate;
}

/*
 * Calls a user's verify callback for the handshake: records the verdict,
 * then asks the callback (no callback: the chain's own verdict decides).
 */
static int
ssl_verify_adapter(
	void *context,
	int preverified,
	enum cryc_verify_code code)
{
	SSL *ssl;
	SSL_verify_cb callback;
	long verdict;
	int answer;

	/* The SSL whose handshake asks. */
	ssl = (SSL *)context;

	/* Records the verdict where SSL_get_verify_result reads it, even after the handshake fails. */
	verdict = cryc_verify_code_to_x509(code);
	ssl->verify_result = verdict;

	/* What the callback is told: the verdict and the depth of the certificate it concerns. */
	ssl->store_ctx.error = verdict;
	ssl->store_ctx.depth = (int)ssl->conn.hs.verify.depth;

	/* The SSL's own callback (copied by SSL_new). */
	callback = ssl->verify_callback;

	/* Without a callback the chain's own verdict decides. */
	if (callback == NULL) {
		if (preverified != 0)
			return 1;
		return 0;
	}

	/* The callback decides whether the handshake goes on. */
	answer = callback(preverified, &ssl->store_ctx);
	if (answer != 0)
		return 1;

	/* The callback refused the certificate. */
	return 0;
}

/*
 * Reads from the SSL's socket for the connection, keeping errno of a
 * failure.
 */
static int
ssl_transport_read(
	void *context,
	uint8_t *buffer,
	size_t size,
	size_t *done,
	int *os_error)
{
	SSL *ssl;
	int error;

	/* Reads from the socket the SSL was given. */
	ssl = (SSL *)context;
	error = cryc_os_socket_read(ssl->descriptor, buffer, size, done, os_error);
	if (error == EIO) {
		/* SSL_get_error gives this value back as errno: the call's own, else the system's code, else EIO. */
		ssl->last_errno = errno;
		if (ssl->last_errno == 0)
			ssl->last_errno = *os_error;
		if (ssl->last_errno == 0)
			ssl->last_errno = EIO;
	}

	/* Reports what the socket call reported. */
	return error;
}

/*
 * Writes to the SSL's socket for the connection, keeping errno of a
 * failure.
 */
static int
ssl_transport_write(
	void *context,
	const uint8_t *buffer,
	size_t size,
	size_t *done,
	int *os_error)
{
	SSL *ssl;
	int error;

	/* Writes to the socket the SSL was given. */
	ssl = (SSL *)context;
	error = cryc_os_socket_write(ssl->descriptor, buffer, size, done, os_error);
	if (error == EIO) {
		/* SSL_get_error gives this value back as errno: the call's own, else the system's code, else EIO. */
		ssl->last_errno = errno;
		if (ssl->last_errno == 0)
			ssl->last_errno = *os_error;
		if (ssl->last_errno == 0)
			ssl->last_errno = EIO;
	}

	/* Reports what the socket call reported. */
	return error;
}

/*
 * Queues one error of the SSL library.
 */
static void
ssl_queue(
	unsigned reason)
{
	/* Queues the reason under the SSL library's number. */
	cryc_err_put(CRYC_LIB_SSL, reason);
}

/*
 * Queues one error of the X509 library for a failed store operation, by
 * what cryc_store_ reported.
 */
static void
ssl_queue_store(
	int error)
{
	/* No memory. */
	if (error == ENOMEM) {
		cryc_err_put(CRYC_LIB_X509, CRYC_R_MALLOC_FAILURE);
		return;
	}

	/* The store holds as many certificates as it may. */
	if (error == ENOBUFS) {
		cryc_err_put(CRYC_LIB_X509, CRYC_R_UNSUPPORTED);
		return;
	}

	/* A file that is missing, unreadable, empty of certificates or holding a bad one. */
	cryc_err_put(CRYC_LIB_X509, CRYC_R_PASSED_INVALID_ARGUMENT);
}

/*
 * Notes a failed call of an SSL: the classification SSL_ERROR_SSL and one
 * queued reason.
 */
static void
ssl_refuse(
	SSL *ssl,
	unsigned reason)
{
	/* SSL_get_error will say SSL_ERROR_SSL for this call. */
	ssl->last_error = SSL_ERROR_SSL;

	/* The reason goes to the error queue, once. */
	ssl_queue(reason);
}

/*
 * Begins a call on an SSL: refuses a missing SSL and resets what the last
 * call left; returns 0 or -1.
 */
static int
ssl_enter(
	SSL *ssl)
{
	/* A missing SSL has nowhere to keep a classification; only the queue is told. */
	if (ssl == NULL) {
		ssl_queue(CRYC_R_PASSED_NULL_PARAMETER);
		return -1;
	}

	/* The classification and the errno belong to one call. */
	ssl->last_error = SSL_ERROR_NONE;
	ssl->last_errno = 0;

	/* Succeeded: the call may go on. */
	return 0;
}

/*
 * Makes the connection at the first use: the configuration from the
 * context and the SSL; returns 0, or -1 after refusing.
 */
static int
ssl_start(
	SSL *ssl)
{
	struct sslc_hs_config config;
	struct sslc_transport transport;
	uint32_t flags;
	uint64_t options;
	uint16_t minimum;
	uint16_t maximum;
	int verify_peer;
	int usable;
	int error;

	/* A connection already made is used as it is. */
	if (ssl->started)
		return 0;

	/* A connection without a socket cannot start. */
	if (ssl->descriptor < 0) {
		ssl_refuse(ssl, SSL_R_UNINITIALIZED);
		return -1;
	}

	/* The SSL's own options and verify mode (copied by SSL_new). */
	options = ssl->options;
	verify_peer = 0;
	if ((ssl->verify_mode & SSL_VERIFY_PEER) != 0)
		verify_peer = 1;

	/* Works out the versions the handshake may use from the bounds and the options. */
	minimum = 0U;
	maximum = 0U;
	usable = ssl_versions(ssl, &minimum, &maximum);
	if (usable == 0) {
		ssl_refuse(ssl, SSL_R_NO_PROTOCOLS_AVAILABLE);
		return -1;
	}

	/* Fills the handshake configuration: trust anchors, what to verify, the name for SNI, and where randomness comes from. */
	memset(&config, 0, sizeof(config));
	config.min_version = minimum;
	config.max_version = maximum;
	config.store = &ssl->ctx->store->store;
	config.params = ssl->param.params;
	config.server_name = NULL;
	if (ssl->server_name[0] != '\0')
		config.server_name = ssl->server_name;
	config.verify_peer = verify_peer;
	config.callback = ssl_verify_adapter;
	config.callback_context = ssl;
	config.random = cryc_os_random;
	config.random_context = NULL;
	config.server = ssl->ctx->server;
	config.cert_der = ssl->ctx->cert_der;
	config.cert_der_len = ssl->ctx->cert_der_len;
	config.ec_priv = ssl->ctx->ec_priv;
	config.ec_priv_len = ssl->ctx->ec_priv_len;
	memcpy(config.alpn, ssl->alpn, ssl->alpn_size);
	config.alpn_size = ssl->alpn_size;

	/* The transport reads and writes the SSL's socket. */
	transport.read = ssl_transport_read;
	transport.write = ssl_transport_write;
	transport.context = ssl;

	/* SSL_OP_IGNORE_UNEXPECTED_EOF makes an end of the stream count as the peer's close_notify. */
	flags = 0U;
	if ((options & SSL_OP_IGNORE_UNEXPECTED_EOF) != 0U)
		flags |= SSLC_CONN_IGNORE_EOF;

	/* Makes the connection with the configuration filled above. */
	error = sslc_conn_init(&ssl->conn, &config, &transport, flags);
	if (error == ENOMEM) {
		ssl_refuse(ssl, CRYC_R_MALLOC_FAILURE);
		return -1;
	}

	/* Any other failure of the start is an internal fault. */
	if (error != 0) {
		ssl_refuse(ssl, CRYC_R_INTERNAL_ERROR);
		return -1;
	}

	/* The connection exists from now on, and SSL_free must free it. */
	ssl->started = 1;

	/* Succeeded: the connection is ready for its first call. */
	return 0;
}

/*
 * Tells whether protos is an ALPN list: protos_len bytes of whole names,
 * each a length byte of 1 to 255 and its bytes, at most SSLC_ALPN_LIST_MAX
 * bytes (0 bytes is the empty list, and protos may then be NULL).
 */
static int
ssl_alpn_valid(
	const unsigned char *protos,
	unsigned int protos_len)
{
	unsigned int index;
	unsigned int length;

	/* The empty list clears the setting. */
	if (protos_len == 0U)
		return 1;

	/* A list needs bytes, and as many as the handshake keeps. */
	if (protos == NULL || protos_len > SSLC_ALPN_LIST_MAX)
		return 0;

	/* Each name: a length of at least 1 that fits what is left. */
	index = 0U;
	while (index < protos_len) {
		length = protos[index];
		if (length == 0U || length > protos_len - index - 1U)
			return 0;
		index += length + 1U;
	}

	/* The names end exactly at the end of the list. */
	return 1;
}

/*
 * Works out the version range of a handshake from the settings; returns 1,
 * or 0 when no version is left.
 */
static int
ssl_versions(
	const SSL *ssl,
	uint16_t *minimum,
	uint16_t *maximum)
{
	uint64_t options;
	uint16_t low;
	uint16_t high;
	int has_12;
	int has_13;

	/* The SSL's own bounds and options (copied by SSL_new, the bounds maybe changed by SSL_ctrl). */
	low = ssl->min_version;
	high = ssl->max_version;
	options = ssl->options;

	/* Unset bounds mean the lowest and the highest version this library has. */
	if (low == 0U)
		low = TLS1_2_VERSION;
	if (high == 0U)
		high = TLS1_3_VERSION;

	/* TLS 1.2 is usable when the bounds contain it and it is not switched off. */
	has_12 = 0;
	if (low <= TLS1_2_VERSION && high >= TLS1_2_VERSION && (options & SSL_OP_NO_TLSv1_2) == 0U)
		has_12 = 1;

	/* TLS 1.3 likewise. */
	has_13 = 0;
	if (low <= TLS1_3_VERSION && high >= TLS1_3_VERSION && (options & SSL_OP_NO_TLSv1_3) == 0U)
		has_13 = 1;

	/* No version left. */
	if (!has_12 && !has_13)
		return 0;

	/* The range is the lowest and the highest of the versions left. */
	*minimum = TLS1_2_VERSION;
	if (!has_12)
		*minimum = TLS1_3_VERSION;
	*maximum = TLS1_3_VERSION;
	if (!has_13)
		*maximum = TLS1_2_VERSION;

	/* Succeeded: at least one version is usable. */
	return 1;
}

/*
 * Runs the handshake when it is not done (or the connection failed: the
 * handshake then answers EPROTO), and once it is done keeps the server's
 * leaf certificate for SSL_get1_peer_certificate.  Returns 0 when
 * connected; else -1 with the public return value of the call in *result
 * (ssl_finish's for a wait or a failure of the handshake; -1 with
 * SSL_ERROR_SSL and one error queued when the certificate object cannot
 * be made, which a repeated call tries again).
 */
static int
ssl_handshake(
	SSL *ssl,
	enum ssl_operation operation,
	int *result)
{
	struct sslc_hs *hs;
	unsigned wants;
	uint32_t flags;
	int was_failed;
	int error;

	/* Runs the handshake unless it is done on a connection that has not failed. */
	flags = ssl->conn.flags;
	if ((flags & SSLC_CONN_CONNECTED) == 0U || (flags & SSLC_CONN_FAILED) != 0U) {
		was_failed = 0;
		if ((flags & SSLC_CONN_FAILED) != 0U)
			was_failed = 1;
		wants = 0;
		error = sslc_conn_handshake(&ssl->conn, &wants);
		if (error != 0) {
			*result = ssl_finish(ssl, operation, error, wants, was_failed);
			return -1;
		}
	}

	/* The certificate is kept once (the handshake read at least the leaf: a server always sends one). */
	hs = &ssl->conn.hs;
	if (ssl->peer_certificate != NULL || hs->peer_count == 0U)
		return 0;

	/* An object of its own from the leaf's DER, which outlives the handshake's copies (cryc_x509_from_der queues its own error). */
	ssl->peer_certificate = cryc_x509_from_der(hs->peer_der[0], hs->peer_der_size[0]);
	if (ssl->peer_certificate == NULL) {
		ssl->last_error = SSL_ERROR_SSL;
		*result = -1;
		return -1;
	}

	/* Succeeded: the connection is up and the certificate kept. */
	return 0;
}

/*
 * Classifies the failure or wait that a connection call reported; returns
 * the public return value.
 */
static int
ssl_finish(
	SSL *ssl,
	enum ssl_operation operation,
	int error,
	unsigned wants,
	int was_failed)
{
	uint32_t flags;
	unsigned reason;

	/* The flags of the connection after the call. */
	flags = ssl->conn.flags;

	/* The socket cannot go on yet: the call is repeated when it can. */
	if (error == EAGAIN) {
		ssl->last_error = SSL_ERROR_WANT_READ;
		if ((wants & SSLC_WANT_WRITE) != 0U)
			ssl->last_error = SSL_ERROR_WANT_WRITE;
		return -1;
	}

	/* The stream ended, or this side's close_notify is already sent. */
	if (error == EPIPE) {
		/* A write after this side's close_notify is a use of a closed connection. */
		if (operation == SSL_OPERATION_WRITE &&
		    (flags & SSLC_CONN_CLOSE_SENT) != 0U &&
		    (flags & SSLC_CONN_CONNECTED) != 0U) {
			ssl_refuse(ssl, SSL_R_PROTOCOL_IS_SHUTDOWN);
			return -1;
		}

		/* The peer's close_notify (or an end of the stream the option counts as one) is a clean close. */
		if ((flags & SSLC_CONN_CLOSE_RECEIVED) != 0U) {
			ssl->last_error = SSL_ERROR_ZERO_RETURN;
			return 0;
		}

		/* The peer went away during the handshake without a close_notify. */
		reason = ssl->conn.reason;
		if (reason == 0U)
			reason = SSL_R_UNEXPECTED_EOF_WHILE_READING;
		ssl_refuse(ssl, reason);
		return -1;
	}

	/* A socket failure: errno is kept for SSL_get_error, and the system's code is queued. */
	if (error == EIO && ssl->last_errno != 0) {
		ssl->last_error = SSL_ERROR_SYSCALL;
		cryc_err_put(CRYC_LIB_SYS, (unsigned)ssl->last_errno);
		return -1;
	}

	/* No memory. */
	if (error == ENOMEM) {
		ssl_refuse(ssl, CRYC_R_MALLOC_FAILURE);
		return -1;
	}

	/* A connection that had already failed before this call answers that it is shut down. */
	if (was_failed) {
		ssl_refuse(ssl, SSL_R_PROTOCOL_IS_SHUTDOWN);
		return -1;
	}

	/*
	 * A failure of the protocol, or a stream that ended without a
	 * close_notify (ECONNRESET), with the reason the connection recorded
	 * (none: an internal fault).
	 */
	reason = ssl->conn.reason;
	if (reason == 0U)
		reason = CRYC_R_INTERNAL_ERROR;
	ssl_refuse(ssl, reason);

	/* Reports the failure. */
	return -1;
}

/*
 * Tells the verification result of the handshake so far.
 */
static long
ssl_verify_code(
	const SSL *ssl)
{
	long code;

	/* Before the connection exists, and after a failed handshake wiped it, the result kept by the SSL stands. */
	if (!ssl->started)
		return ssl->verify_result;
	if ((ssl->conn.flags & SSLC_CONN_FAILED) != 0U)
		return ssl->verify_result;

	/* Before the server's certificates are read there is no verdict yet. */
	if (ssl->conn.hs.peer_count == 0U)
		return ssl->verify_result;

	/* The verdict of the chain the handshake validated. */
	code = cryc_verify_code_to_x509(ssl->conn.hs.verify_code);

	/* Reports the code. */
	return code;
}

/*
 * Answers a version ctrl of a context or an SSL: sets or gets one bound.
 */
static long
ssl_version_ctrl(
	uint16_t *minimum,
	uint16_t *maximum,
	int command,
	long number)
{
	/* A bound is set to 0 (the lowest or highest supported) or to one of the two versions; any other value is refused. */
	if (command == SSL_CTRL_SET_MIN_PROTO_VERSION || command == SSL_CTRL_SET_MAX_PROTO_VERSION) {
		if (number != 0L && number != TLS1_2_VERSION && number != TLS1_3_VERSION) {
			ssl_queue(CRYC_R_PASSED_INVALID_ARGUMENT);
			return 0;
		}
	}

	/* Sets the lower bound. */
	if (command == SSL_CTRL_SET_MIN_PROTO_VERSION) {
		*minimum = (uint16_t)number;
		return 1;
	}

	/* Sets the upper bound. */
	if (command == SSL_CTRL_SET_MAX_PROTO_VERSION) {
		*maximum = (uint16_t)number;
		return 1;
	}

	/* Gets the lower bound. */
	if (command == SSL_CTRL_GET_MIN_PROTO_VERSION)
		return (long)*minimum;

	/* Gets the upper bound. */
	return (long)*maximum;
}

/*
 * Sets the SNI name of an SSL from SSL_ctrl's arguments; returns 1 or 0.
 */
static long
ssl_set_server_name(
	SSL *ssl,
	long number,
	void *pointer)
{
	char normalized[CRYC_NAME_HOST_MAX + 1U];
	const char *text;
	int form;
	int error;

	/* Only the host name type exists. */
	if (number != TLSEXT_NAMETYPE_host_name) {
		ssl_queue(CRYC_R_PASSED_INVALID_ARGUMENT);
		return 0;
	}

	/* The hello is sent at the first call; a name set after that would not be the one sent. */
	if (ssl->started) {
		ssl_queue(CRYC_R_UNSUPPORTED);
		return 0;
	}

	/* A missing name switches the extension off. */
	text = (const char *)pointer;
	if (text == NULL) {
		memset(ssl->server_name, 0, sizeof(ssl->server_name));
		return 1;
	}

	/* An address is not a name the extension may carry (RFC 6066 3): nothing is sent for it, and the call is not a failure. */
	form = ssl_address_form(text);
	if (form != 0) {
		memset(ssl->server_name, 0, sizeof(ssl->server_name));
		return 1;
	}

	/* Checks the name and puts it in its sent form (no trailing dot, lower case). */
	error = cryc_name_host_normalize(text, normalized);
	if (error != 0) {
		ssl_queue(CRYC_R_PASSED_INVALID_ARGUMENT);
		return 0;
	}

	/* Keeps the name for the ClientHello. */
	memset(ssl->server_name, 0, sizeof(ssl->server_name));
	memcpy(ssl->server_name, normalized, strlen(normalized));

	/* Succeeded: the name is set. */
	return 1;
}

/*
 * Tells whether a text is written as an IP address: 0 not, 1 four decimal
 * fields, 2 contains a colon.
 */
static int
ssl_address_form(
	const char *text)
{
	const char *cursor;
	const char *colon;
	unsigned fields;
	unsigned digits;
	unsigned value;

	/* A colon makes it an IPv6 candidate; the parser of X509_VERIFY_PARAM_set1_ip_asc decides. */
	colon = strchr(text, ':');
	if (colon != NULL)
		return 2;

	/* Reads four decimal fields of at most 255, without a leading zero, separated by dots. */
	fields = 0U;
	digits = 0U;
	value = 0U;
	for (cursor = text;
	     *cursor != '\0';
	     cursor++) {
		if (*cursor >= '0' && *cursor <= '9') {
			/* A field of two or more digits may not start with 0. */
			if (digits == 1U && value == 0U)
				return 0;

			/* A field has at most three digits and the value 255. */
			value = value * 10U + (unsigned)(*cursor - '0');
			digits++;
			if (digits > 3U || value > 255U)
				return 0;
		} else if (*cursor == '.') {
			/* A dot ends a field that has digits; there are three dots. */
			if (digits == 0U || fields >= 3U)
				return 0;
			fields++;
			digits = 0U;
			value = 0U;
		} else {
			/* Any other character makes it a name. */
			return 0;
		}
	}

	/* The last field has digits and there were three dots. */
	if (digits == 0U || fields != 3U)
		return 0;

	/* Succeeded: an IPv4 address. */
	return 1;
}
