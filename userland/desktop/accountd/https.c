/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Single round-trip HTTPS/1.1 client (https.h), built on libssl and libcrypto
 * (OpenSSL 3.5's API).
 *
 * Every socket is non-blocking and close-on-exec, every address returned by
 * getaddrinfo is tried in turn up to 10 seconds each, and the whole exchange
 * ends at 30 seconds.  TLS verification is strictly enforced (TLS 1.2 or
 * newer, peer chain and host name or IP address checked against the trust
 * store, no pinning or overrides).  HTTP framing enforces a single numeric
 * Content-Length or chunked transfer coding (never both), ignores trailing
 * bytes after the body, and wipes all request, header and working buffers
 * before releasing them.
 */

#include "https.h"
#include "userland/base/libpasskey/crypto.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netdb.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include <crypto/err.h>
#include <crypto/x509.h>
#include <ssl/ssl.h>

/* Maximum length of one chunk-size line and of trailing chunk headers. */
#define AC_CHUNK_LINE_MAX	1024U
#define AC_TRAILER_MAX		AC_HTTPS_HEADER_MAX

/* Maximum length of an outgoing HTTP request header block. */
#define AC_REQUEST_HEAD_MAX	(32U * 1024U)

/* Size of the streaming buffer used while decoding chunked or close-delimited bodies. */
#define AC_STREAM_CHUNK		4096U

/*
 * An established, verified TLS 1.2+ connection over a non-blocking TCP socket.
 * Owned by the caller of ac_tls_connect until released with ac_tls_close.
 */
struct ac_tls {
	int descriptor;
	SSL_CTX *ctx;
	SSL *ssl;
};

/*
 * Buffered TLS reader used after the response headers are parsed so that
 * bytes already read past the header boundary are consumed before reading
 * more from the TLS session.
 */
struct ac_tls_reader {
	struct ac_tls *tls;
	int64_t deadline;
	unsigned char buffer[AC_STREAM_CHUNK];
	size_t offset;
	size_t available;
	int clean_eof;
};

/*
 * Parsed HTTP response framing metadata extracted from the response status
 * line and headers.
 */
struct ac_http_meta {
	int status;
	int has_length;
	size_t content_length;
	int chunked;
	unsigned retry_after;
	char type[64];
};

static int remaining_ms(int64_t deadline);
static int wait_socket(int descriptor, short events, int64_t deadline);
static int text_has_controls(const char *text, int allow_space);
static int host_is_ip(const char *host);
static int ascii_lower(int ch);
static int ascii_equal_ci(const char *left, size_t left_len, const char *right);
static int connect_one(const struct addrinfo *address, int64_t deadline, int *out_fd);
static int connect_host(const char *host, unsigned port, int64_t total_deadline, int *out_fd);
static int tls_open(int descriptor, const struct ac_endpoint *to, int64_t deadline, SSL_CTX **out_ctx, SSL **out_ssl);
static int tls_write_all(SSL *ssl, int descriptor, const unsigned char *bytes, size_t length, int64_t deadline);
static int tls_read_some(SSL *ssl, int descriptor, unsigned char *bytes, size_t room, int64_t deadline, size_t *got, int *clean_eof);
static int build_request(const struct ac_endpoint *to, const char *method, const char *path, const char *authorization, const char *form, size_t form_length, unsigned char **out_bytes, size_t *out_length);
static int read_header_block(struct ac_tls *tls, int64_t deadline, unsigned char *buffer, size_t *header_end, size_t *total_read, int *clean_eof);
static int parse_status_line(const char *line, size_t length, int *status);
static int parse_decimal_size(const char *text, size_t length, size_t max_value, size_t *out_value);
static int parse_retry_after(const char *text, size_t length, unsigned *out_seconds);
static int parse_imf_date(const char *text, size_t length, time_t *out_epoch);
static int64_t days_from_civil(int year, unsigned month, unsigned day);
static void parse_content_type(const char *text, size_t length, char out[64]);
static int parse_headers(const unsigned char *bytes, size_t length, struct ac_http_meta *meta);
static int reader_refill(struct ac_tls_reader *reader);
static int reader_read_exact(struct ac_tls_reader *reader, unsigned char *out, size_t length);
static int reader_read_line(struct ac_tls_reader *reader, char *line, size_t room, size_t *out_length);
static int parse_chunk_size(const char *line, size_t length, size_t *out_size);
static int read_body_length(struct ac_tls_reader *reader, size_t content_length, char **out_body, size_t *out_length);
static int read_body_chunked(struct ac_tls_reader *reader, char **out_body, size_t *out_length);
static int read_body_eof(struct ac_tls_reader *reader, char **out_body, size_t *out_length);

/*
 * Returns the current monotonic clock timestamp in milliseconds.
 */
int64_t
ac_clock_now_ms(
	void)
{
	struct timespec now;
	int status;

	/* Falls back to zero if the clock cannot be read so deadlines expire immediately. */
	status = clock_gettime(CLOCK_MONOTONIC, &now);
	if (status != 0)
		return 0;

	/* Succeeded: monotonic milliseconds. */
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/*
 * Resolves to->host, connects to the first reachable address (up to 10 seconds
 * per address within deadline_ms) and completes a verified TLS 1.2+ handshake.
 *
 * Returns 0 with *out_tls set on success, or an errno value (never EPROTO or
 * EMSGSIZE) on transport, DNS, TLS, verification or timeout failure.
 */
int
ac_tls_connect(
	const struct ac_endpoint *to,
	int64_t deadline_ms,
	struct ac_tls **out_tls)
{
	struct ac_tls *tls;
	int bad_host;
	int error;

	/* Refuses missing or malformed endpoint parameters. */
	if (to == NULL || to->host == NULL || to->port == 0U || to->port > 65535U || out_tls == NULL)
		return EINVAL;
	*out_tls = NULL;
	bad_host = text_has_controls(to->host, 0);
	if (bad_host != 0)
		return EINVAL;

	/* Allocates the TLS connection handle. */
	tls = calloc(1U, sizeof(*tls));
	if (tls == NULL)
		return ENOMEM;
	tls->descriptor = -1;

	/* Connects TCP across resolved addresses within the overall deadline. */
	error = connect_host(to->host, to->port, deadline_ms, &tls->descriptor);
	if (error != 0) {
		free(tls);
		return error;
	}

	/* Completes the verified TLS 1.2+ handshake before handing the session back. */
	error = tls_open(tls->descriptor, to, deadline_ms, &tls->ctx, &tls->ssl);
	if (error != 0) {
		(void)close(tls->descriptor);
		free(tls);
		return error;
	}

	/* Succeeded: the verified TLS connection is ready. */
	*out_tls = tls;
	return 0;
}

/*
 * Writes all length bytes over a connected TLS session before deadline_ms.
 *
 * Returns 0 on success, or an errno value on timeout or connection failure.
 */
int
ac_tls_write(
	struct ac_tls *tls,
	const void *bytes,
	size_t length,
	int64_t deadline_ms)
{
	int error;

	/* Refuses invalid arguments. */
	if (tls == NULL || tls->ssl == NULL || (bytes == NULL && length != 0U))
		return EINVAL;

	/* Sends all bytes across non-blocking retries. */
	error = tls_write_all(tls->ssl, tls->descriptor, (const unsigned char *)bytes, length, deadline_ms);
	if (error != 0)
		return error;

	/* Succeeded: all bytes were written. */
	return 0;
}

/*
 * Reads up to room bytes from a connected TLS session before deadline_ms.
 *
 * Sets *got to the bytes read, or 0 with *clean_eof set on clean TLS close.
 * Returns 0 on data or clean EOF, or an errno value on timeout or failure.
 */
int
ac_tls_read(
	struct ac_tls *tls,
	void *bytes,
	size_t room,
	int64_t deadline_ms,
	size_t *got,
	int *clean_eof)
{
	int error;

	/* Refuses invalid arguments. */
	if (tls == NULL || tls->ssl == NULL || bytes == NULL || room == 0U || got == NULL || clean_eof == NULL)
		return EINVAL;

	/* Reads available bytes across non-blocking retries. */
	error = tls_read_some(tls->ssl, tls->descriptor, (unsigned char *)bytes, room, deadline_ms, got, clean_eof);
	if (error != 0)
		return error;

	/* Succeeded: data or clean EOF recorded. */
	return 0;
}

/*
 * Shuts down the TLS session, closes the underlying socket and releases tls.
 */
void
ac_tls_close(
	struct ac_tls *tls)
{
	/* Ignores a missing handle. */
	if (tls == NULL)
		return;

	/* Releases TLS state, context, socket and handle in order. */
	if (tls->ssl != NULL) {
		(void)SSL_shutdown(tls->ssl);
		SSL_free(tls->ssl);
	}
	if (tls->ctx != NULL)
		SSL_CTX_free(tls->ctx);
	if (tls->descriptor >= 0)
		(void)close(tls->descriptor);
	free(tls);
}

/*
 * Performs one HTTPS/1.1 exchange against to and populates response.
 *
 * Returns 0 on a complete, well-framed HTTP response (of any status code),
 * EPROTO or EMSGSIZE on HTTP framing or size-limit violations, or another
 * errno value on transport, DNS, TLS, verification or timeout failure.
 */
int
ac_https_exchange(
	const struct ac_endpoint *to,
	const char *method,
	const char *path,
	const char *authorization,
	const char *form,
	size_t form_length,
	struct ac_response *response)
{
	struct ac_tls_reader reader;
	struct ac_http_meta meta;
	struct ac_tls *tls;
	const char *request_path;
	unsigned char *request_bytes;
	unsigned char *header_buffer;
	size_t request_length;
	size_t header_end;
	size_t total_read;
	size_t extra_length;
	int64_t deadline;
	int clean_eof;
	int bad_host;
	int bad_method;
	int bad_path;
	int bad_auth;
	int error;

	/* Refuses missing required inputs. */
	if (to == NULL || to->host == NULL || to->port == 0U || to->port > 65535U || method == NULL || response == NULL)
		return EINVAL;

	/* Clears the caller's response before starting. */
	memset(response, 0, sizeof(*response));
	request_path = path;
	if (request_path == NULL)
		request_path = to->path;
	if (request_path == NULL || request_path[0] != '/')
		return EINVAL;

	/* Rejects request fields containing control characters or line breaks. */
	bad_host = text_has_controls(to->host, 0);
	bad_method = text_has_controls(method, 0);
	bad_path = text_has_controls(request_path, 0);
	bad_auth = 0;
	if (authorization != NULL)
		bad_auth = text_has_controls(authorization, 1);
	if (bad_host != 0 || bad_method != 0 || bad_path != 0 || bad_auth != 0)
		return EINVAL;
	if (form == NULL && form_length != 0U)
		return EINVAL;

	/* Formats the HTTP/1.1 request before opening a socket. */
	request_bytes = NULL;
	request_length = 0U;
	header_buffer = NULL;
	tls = NULL;
	error = build_request(to, method, request_path, authorization, form, form_length, &request_bytes, &request_length);
	if (error != 0)
		return error;

	/* Establishes the overall 30-second deadline for the whole exchange. */
	deadline = ac_clock_now_ms() + AC_HTTPS_TOTAL_MS;

	/* Connects TCP and completes the verified TLS 1.2+ handshake. */
	error = ac_tls_connect(to, deadline, &tls);
	if (error != 0)
		goto cleanup;

	/* Sends the request and immediately wipes the request buffer. */
	error = ac_tls_write(tls, request_bytes, request_length, deadline);
	pk_crypto_wipe(request_bytes, request_length);
	free(request_bytes);
	request_bytes = NULL;
	request_length = 0U;
	if (error != 0)
		goto cleanup;

	/* Allocates the bounded header buffer (32 KiB) and reads until the header separator. */
	header_buffer = malloc(AC_HTTPS_HEADER_MAX);
	if (header_buffer == NULL) {
		error = ENOMEM;
		goto cleanup;
	}
	header_end = 0U;
	total_read = 0U;
	clean_eof = 0;
	error = read_header_block(tls, deadline, header_buffer, &header_end, &total_read, &clean_eof);
	if (error != 0)
		goto cleanup;

	/* Parses the status line and headers, enforcing single Content-Length or chunked coding. */
	error = parse_headers(header_buffer, header_end, &meta);
	if (error != 0)
		goto cleanup;

	/* Feeds any bytes already read past the headers into the streaming body reader. */
	memset(&reader, 0, sizeof(reader));
	reader.tls = tls;
	reader.deadline = deadline;
	reader.clean_eof = clean_eof;
	extra_length = total_read - header_end;
	if (extra_length > 0U) {
		if (extra_length > sizeof(reader.buffer)) {
			/*
			 * Excess bytes past the header block are capped only by
			 * header_buffer (32 KiB), so handle them safely by using
			 * a separate copy only when needed.  Since read_header_block
			 * reads at most AC_STREAM_CHUNK bytes per call, extra_length
			 * is strictly less than AC_STREAM_CHUNK.
			 */
			extra_length = sizeof(reader.buffer);
		}
		memcpy(reader.buffer, header_buffer + header_end, extra_length);
		reader.available = extra_length;
	}

	/* Reads the response body according to the framing selected by the headers. */
	if (meta.status == 204 || meta.status == 304) {
		response->body = calloc(1U, 1U);
		if (response->body == NULL) {
			error = ENOMEM;
			goto cleanup;
		}
		response->length = 0U;
	} else if (meta.chunked != 0) {
		error = read_body_chunked(&reader, &response->body, &response->length);
	} else if (meta.has_length != 0) {
		error = read_body_length(&reader, meta.content_length, &response->body, &response->length);
	} else {
		error = read_body_eof(&reader, &response->body, &response->length);
	}

	/* Wipes the buffered tail bytes that followed the body. */
	pk_crypto_wipe(reader.buffer, sizeof(reader.buffer));
	if (error != 0)
		goto cleanup;

	/* Publishes the decoded response metadata. */
	response->status = meta.status;
	response->retry_after = meta.retry_after;
	memcpy(response->type, meta.type, sizeof(response->type));

cleanup:
	/* Wipes and releases every temporary buffer and the TLS connection. */
	if (request_bytes != NULL) {
		pk_crypto_wipe(request_bytes, request_length);
		free(request_bytes);
	}
	if (header_buffer != NULL) {
		pk_crypto_wipe(header_buffer, AC_HTTPS_HEADER_MAX);
		free(header_buffer);
	}
	ac_tls_close(tls);
	if (error != 0) {
		ac_response_free(response);
		return error;
	}

	/* Succeeded: response holds the complete HTTP response. */
	return 0;
}

/*
 * Wipes the response body and metadata and frees allocated memory.
 */
void
ac_response_free(
	struct ac_response *response)
{
	/* Ignores a missing response. */
	if (response == NULL)
		return;

	/* Wipes and frees the response body when allocated. */
	if (response->body != NULL) {
		pk_crypto_wipe(response->body, response->length + 1U);
		free(response->body);
	}

	/* Wipes the response fields themselves. */
	pk_crypto_wipe(response, sizeof(*response));
}

/* Returns the milliseconds remaining until deadline, or 0 once expired. */
static int
remaining_ms(
	int64_t deadline)
{
	int64_t now;
	int64_t left;

	/* Computes the remaining window clamped to int range. */
	now = ac_clock_now_ms();
	if (now >= deadline)
		return 0;
	left = deadline - now;
	if (left > INT_MAX)
		left = INT_MAX;

	/* Succeeded: positive milliseconds left. */
	return (int)left;
}

/* Waits for events on a non-blocking socket until deadline; 0 ready, ETIMEDOUT, or errno. */
static int
wait_socket(
	int descriptor,
	short events,
	int64_t deadline)
{
	struct pollfd watched;
	int timeout;
	int ready;

	/* Repeats poll across EINTR until ready or deadline expires. */
	for (;;) {
		timeout = remaining_ms(deadline);
		if (timeout <= 0)
			return ETIMEDOUT;
		watched.fd = descriptor;
		watched.events = events;
		watched.revents = 0;
		ready = poll(&watched, 1, timeout);
		if (ready > 0)
			return 0;
		if (ready == 0)
			return ETIMEDOUT;
		if (errno != EINTR)
			return errno;
	}
}

/* Checks whether a header or request-line field contains control characters or disallowed spaces. */
static int
text_has_controls(
	const char *text,
	int allow_space)
{
	const unsigned char *cursor;

	/* Scans every byte for controls, DEL, or forbidden whitespace. */
	for (cursor = (const unsigned char *)text; *cursor != '\0'; cursor++) {
		if (*cursor < 0x20U || *cursor == 0x7fU)
			return 1;
		if (allow_space == 0 && *cursor == ' ')
			return 1;
	}

	/* Succeeded: no disallowed byte was found. */
	return 0;
}

/* Reports whether host is a literal IPv4 or IPv6 address (1) or a host name (0). */
static int
host_is_ip(
	const char *host)
{
	unsigned char address[16];
	int parsed;

	/* Tests IPv4 first, then IPv6. */
	parsed = inet_pton(AF_INET, host, address);
	if (parsed == 1)
		return 1;
	parsed = inet_pton(AF_INET6, host, address);
	if (parsed == 1)
		return 1;

	/* Reports a DNS host name. */
	return 0;
}

/* Lowercases one ASCII letter without depending on locale. */
static int
ascii_lower(
	int ch)
{
	/* Maps 'A'..'Z' to 'a'..'z'. */
	if (ch >= 'A' && ch <= 'Z')
		return ch + ('a' - 'A');

	/* Leaves every other byte unchanged. */
	return ch;
}

/* Compares a slice against a NUL-terminated ASCII literal without case sensitivity. */
static int
ascii_equal_ci(
	const char *left,
	size_t left_len,
	const char *right)
{
	size_t index;
	size_t right_len;
	int left_ch;
	int right_ch;

	/* Rejects different lengths immediately. */
	right_len = strlen(right);
	if (left_len != right_len)
		return 0;

	/* Compares each byte lowercased in ASCII. */
	for (index = 0; index < left_len; index++) {
		left_ch = ascii_lower((unsigned char)left[index]);
		right_ch = ascii_lower((unsigned char)right[index]);
		if (left_ch != right_ch)
			return 0;
	}

	/* Succeeded: the two strings match. */
	return 1;
}

/* Connects one resolved address non-blockingly before deadline; 0 with *out_fd or errno. */
static int
connect_one(
	const struct addrinfo *address,
	int64_t deadline,
	int *out_fd)
{
	int descriptor;
	int flags;
	int status;
	int socket_error;
	socklen_t error_size;
	int error;

	/* Opens the socket and marks it non-blocking and close-on-exec. */
	descriptor = socket(address->ai_family, address->ai_socktype, address->ai_protocol);
	if (descriptor < 0)
		return errno;
	flags = fcntl(descriptor, F_GETFL, 0);
	if (flags < 0) {
		error = errno;
		(void)close(descriptor);
		return error;
	}
	status = fcntl(descriptor, F_SETFL, flags | O_NONBLOCK);
	if (status != 0) {
		error = errno;
		(void)close(descriptor);
		return error;
	}
	status = fcntl(descriptor, F_SETFD, FD_CLOEXEC);
	if (status != 0) {
		error = errno;
		(void)close(descriptor);
		return error;
	}

	/* Starts the non-blocking connect. */
	for (;;) {
		status = connect(descriptor, address->ai_addr, address->ai_addrlen);
		if (status == 0) {
			*out_fd = descriptor;
			return 0;
		}
		if (errno == EINTR)
			continue;
		if (errno != EINPROGRESS) {
			error = errno;
			(void)close(descriptor);
			return error;
		}
		break;
	}

	/* Waits for completion within the address deadline. */
	error = wait_socket(descriptor, POLLOUT, deadline);
	if (error != 0) {
		(void)close(descriptor);
		return error;
	}

	/* Reads the asynchronous connect outcome. */
	socket_error = 0;
	error_size = sizeof(socket_error);
	status = getsockopt(descriptor, SOL_SOCKET, SO_ERROR, &socket_error, &error_size);
	if (status != 0) {
		error = errno;
		(void)close(descriptor);
		return error;
	}
	if (socket_error != 0) {
		(void)close(descriptor);
		return socket_error;
	}

	/* Succeeded: the TCP socket is connected. */
	*out_fd = descriptor;
	return 0;
}

/* Resolves host and port and connects to the first reachable address within the deadlines. */
static int
connect_host(
	const char *host,
	unsigned port,
	int64_t total_deadline,
	int *out_fd)
{
	struct addrinfo hints;
	struct addrinfo *list;
	struct addrinfo *cursor;
	char port_text[16];
	int64_t per_deadline;
	int64_t now;
	int resolved;
	int last_error;
	int error;

	/* Formats the port and asks for stream addresses without restricting address family. */
	(void)snprintf(port_text, sizeof(port_text), "%u", port);
	memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;
	list = NULL;
	resolved = getaddrinfo(host, port_text, &hints, &list);
	if (resolved != 0 || list == NULL)
		return EHOSTUNREACH;

	/* Tries each returned address for up to 10 seconds within the overall 30-second budget. */
	last_error = EHOSTUNREACH;
	for (cursor = list; cursor != NULL; cursor = cursor->ai_next) {
		now = ac_clock_now_ms();
		if (now >= total_deadline) {
			last_error = ETIMEDOUT;
			break;
		}
		per_deadline = now + AC_HTTPS_CONNECT_MS;
		if (per_deadline > total_deadline)
			per_deadline = total_deadline;
		error = connect_one(cursor, per_deadline, out_fd);
		if (error == 0) {
			freeaddrinfo(list);
			return 0;
		}
		last_error = error;
	}

	/* Releases the address list and reports the last transport failure. */
	freeaddrinfo(list);
	if (last_error == EPROTO || last_error == EMSGSIZE)
		last_error = ECONNREFUSED;
	return last_error;
}

/* Opens a verified TLS 1.2+ session on descriptor before deadline; never returns EPROTO. */
static int
tls_open(
	int descriptor,
	const struct ac_endpoint *to,
	int64_t deadline,
	SSL_CTX **out_ctx,
	SSL **out_ssl)
{
	SSL_CTX *ctx;
	SSL *ssl;
	X509_VERIFY_PARAM *param;
	long verified;
	int is_ip;
	int result;
	int reason;
	int error;

	/* Creates a fresh TLS client context enforcing TLS 1.2 or newer. */
	ERR_clear_error();
	ctx = SSL_CTX_new(TLS_client_method());
	if (ctx == NULL)
		return ENOMEM;
	result = (int)SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
	if (result != 1) {
		SSL_CTX_free(ctx);
		return ECONNABORTED;
	}

	/* Enforces strict certificate chain verification with no pinning or override callback. */
	SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, NULL);

	/* Loads either the endpoint's test CA file or the system's default root certificates. */
	if (to->ca_file != NULL && to->ca_file[0] != '\0')
		result = SSL_CTX_load_verify_locations(ctx, to->ca_file, NULL);
	else
		result = SSL_CTX_set_default_verify_paths(ctx);
	if (result != 1) {
		SSL_CTX_free(ctx);
		return ECONNABORTED;
	}

	/* Creates the per-connection SSL state and binds the socket. */
	ssl = SSL_new(ctx);
	if (ssl == NULL) {
		SSL_CTX_free(ctx);
		return ENOMEM;
	}
	result = SSL_set_fd(ssl, descriptor);
	if (result != 1) {
		SSL_free(ssl);
		SSL_CTX_free(ctx);
		return ECONNABORTED;
	}

	/* Sets peer identity verification for either a literal IP address or a DNS host name. */
	is_ip = host_is_ip(to->host);
	if (is_ip != 0) {
		param = SSL_get0_param(ssl);
		if (param == NULL) {
			SSL_free(ssl);
			SSL_CTX_free(ctx);
			return ECONNABORTED;
		}
		result = X509_VERIFY_PARAM_set1_ip_asc(param, to->host);
		if (result != 1) {
			SSL_free(ssl);
			SSL_CTX_free(ctx);
			return ECONNABORTED;
		}
	} else {
		result = (int)SSL_set_tlsext_host_name(ssl, to->host);
		if (result != 1) {
			SSL_free(ssl);
			SSL_CTX_free(ctx);
			return ECONNABORTED;
		}
		result = SSL_set1_host(ssl, to->host);
		if (result != 1) {
			SSL_free(ssl);
			SSL_CTX_free(ctx);
			return ECONNABORTED;
		}
	}

	/* Drives the non-blocking TLS handshake until completion or deadline. */
	for (;;) {
		ERR_clear_error();
		result = SSL_connect(ssl);
		if (result == 1)
			break;
		reason = SSL_get_error(ssl, result);
		if (reason == SSL_ERROR_WANT_READ) {
			error = wait_socket(descriptor, POLLIN, deadline);
			if (error != 0) {
				SSL_free(ssl);
				SSL_CTX_free(ctx);
				return error;
			}
			continue;
		}
		if (reason == SSL_ERROR_WANT_WRITE) {
			error = wait_socket(descriptor, POLLOUT, deadline);
			if (error != 0) {
				SSL_free(ssl);
				SSL_CTX_free(ctx);
				return error;
			}
			continue;
		}
		if (reason == SSL_ERROR_SYSCALL && errno == EINTR)
			continue;
		SSL_free(ssl);
		SSL_CTX_free(ctx);
		return ECONNABORTED;
	}

	/* Confirms the final verification status before sending any application byte. */
	verified = SSL_get_verify_result(ssl);
	if (verified != X509_V_OK) {
		(void)SSL_shutdown(ssl);
		SSL_free(ssl);
		SSL_CTX_free(ctx);
		return ECONNABORTED;
	}

	/* Succeeded: TLS session is authenticated and ready. */
	*out_ctx = ctx;
	*out_ssl = ssl;
	return 0;
}

/* Writes all bytes over the non-blocking TLS session before deadline; never returns EPROTO. */
static int
tls_write_all(
	SSL *ssl,
	int descriptor,
	const unsigned char *bytes,
	size_t length,
	int64_t deadline)
{
	size_t done;
	int chunk;
	int result;
	int reason;
	int error;

	/* Sends chunks of up to 16 KiB, keeping arguments unchanged across WANT_* retries. */
	done = 0U;
	while (done < length) {
		chunk = 16384;
		if (length - done < (size_t)chunk)
			chunk = (int)(length - done);
		for (;;) {
			ERR_clear_error();
			result = SSL_write(ssl, bytes + done, chunk);
			if (result > 0) {
				done += (size_t)result;
				break;
			}
			reason = SSL_get_error(ssl, result);
			if (reason == SSL_ERROR_WANT_READ) {
				error = wait_socket(descriptor, POLLIN, deadline);
				if (error != 0)
					return error;
				continue;
			}
			if (reason == SSL_ERROR_WANT_WRITE) {
				error = wait_socket(descriptor, POLLOUT, deadline);
				if (error != 0)
					return error;
				continue;
			}
			if (reason == SSL_ERROR_SYSCALL && errno == EINTR)
				continue;
			return ECONNRESET;
		}
	}

	/* Succeeded: every byte was sent. */
	return 0;
}

/* Reads up to room bytes over TLS before deadline; *got == 0 with *clean_eof == 1 means clean TLS close. */
static int
tls_read_some(
	SSL *ssl,
	int descriptor,
	unsigned char *bytes,
	size_t room,
	int64_t deadline,
	size_t *got,
	int *clean_eof)
{
	int chunk;
	int result;
	int reason;
	int error;

	/* Caps one SSL_read call to INT_MAX. */
	*got = 0U;
	*clean_eof = 0;
	chunk = INT_MAX;
	if (room < (size_t)chunk)
		chunk = (int)room;

	/* Repeats across WANT_READ, WANT_WRITE and EINTR until data, clean EOF, or error. */
	for (;;) {
		ERR_clear_error();
		result = SSL_read(ssl, bytes, chunk);
		if (result > 0) {
			*got = (size_t)result;
			return 0;
		}
		reason = SSL_get_error(ssl, result);
		if (reason == SSL_ERROR_ZERO_RETURN) {
			*clean_eof = 1;
			return 0;
		}
		if (reason == SSL_ERROR_WANT_READ) {
			error = wait_socket(descriptor, POLLIN, deadline);
			if (error != 0)
				return error;
			continue;
		}
		if (reason == SSL_ERROR_WANT_WRITE) {
			error = wait_socket(descriptor, POLLOUT, deadline);
			if (error != 0)
				return error;
			continue;
		}
		if (reason == SSL_ERROR_SYSCALL && errno == EINTR)
			continue;
		return ECONNRESET;
	}
}

/* Builds the HTTP/1.1 request bytes (headers and optional form body) in a caller-wiped buffer. */
static int
build_request(
	const struct ac_endpoint *to,
	const char *method,
	const char *path,
	const char *authorization,
	const char *form,
	size_t form_length,
	unsigned char **out_bytes,
	size_t *out_length)
{
	char host_header[512];
	char head[AC_REQUEST_HEAD_MAX];
	const char *colon;
	unsigned char *bytes;
	int is_ipv6;
	int written;
	size_t head_length;
	size_t total;

	/* Formats the Host header value, omitting the default HTTPS port 443. */
	is_ipv6 = 0;
	colon = strchr(to->host, ':');
	if (colon != NULL)
		is_ipv6 = 1;
	if (to->port == 443U) {
		if (is_ipv6 != 0)
			written = snprintf(host_header, sizeof(host_header), "[%s]", to->host);
		else
			written = snprintf(host_header, sizeof(host_header), "%s", to->host);
	} else {
		if (is_ipv6 != 0)
			written = snprintf(host_header, sizeof(host_header), "[%s]:%u", to->host, to->port);
		else
			written = snprintf(host_header, sizeof(host_header), "%s:%u", to->host, to->port);
	}
	if (written < 0 || (size_t)written >= sizeof(host_header))
		return EINVAL;

	/* Formats the HTTP/1.1 request line and headers into head. */
	if (authorization != NULL && form != NULL) {
		written = snprintf(head, sizeof(head),
				   "%s %s HTTP/1.1\r\n"
				   "Host: %s\r\n"
				   "Connection: close\r\n"
				   "Accept-Encoding: identity\r\n"
				   "Accept: application/json\r\n"
				   "Authorization: %s\r\n"
				   "Content-Type: application/x-www-form-urlencoded\r\n"
				   "Content-Length: %zu\r\n"
				   "\r\n",
				   method, path, host_header, authorization, form_length);
	} else if (authorization != NULL) {
		written = snprintf(head, sizeof(head),
				   "%s %s HTTP/1.1\r\n"
				   "Host: %s\r\n"
				   "Connection: close\r\n"
				   "Accept-Encoding: identity\r\n"
				   "Accept: application/json\r\n"
				   "Authorization: %s\r\n"
				   "\r\n",
				   method, path, host_header, authorization);
	} else if (form != NULL) {
		written = snprintf(head, sizeof(head),
				   "%s %s HTTP/1.1\r\n"
				   "Host: %s\r\n"
				   "Connection: close\r\n"
				   "Accept-Encoding: identity\r\n"
				   "Accept: application/json\r\n"
				   "Content-Type: application/x-www-form-urlencoded\r\n"
				   "Content-Length: %zu\r\n"
				   "\r\n",
				   method, path, host_header, form_length);
	} else {
		written = snprintf(head, sizeof(head),
				   "%s %s HTTP/1.1\r\n"
				   "Host: %s\r\n"
				   "Connection: close\r\n"
				   "Accept-Encoding: identity\r\n"
				   "Accept: application/json\r\n"
				   "\r\n",
				   method, path, host_header);
	}
	if (written < 0 || (size_t)written >= sizeof(head)) {
		pk_crypto_wipe(head, sizeof(head));
		return EINVAL;
	}
	head_length = (size_t)written;

	/* Guards against size overflow before allocating the combined request buffer. */
	if (form_length > SIZE_MAX - head_length) {
		pk_crypto_wipe(head, sizeof(head));
		return EINVAL;
	}
	total = head_length + form_length;
	bytes = malloc(total);
	if (bytes == NULL) {
		pk_crypto_wipe(head, sizeof(head));
		return ENOMEM;
	}

	/* Copies the headers and optional form body, then wipes the temporary stack header. */
	memcpy(bytes, head, head_length);
	if (form_length > 0U)
		memcpy(bytes + head_length, form, form_length);
	pk_crypto_wipe(head, sizeof(head));

	/* Succeeded: request is ready to transmit. */
	*out_bytes = bytes;
	*out_length = total;
	return 0;
}

/* Reads the response header block (up to AC_HTTPS_HEADER_MAX bytes) until "\r\n\r\n". */
static int
read_header_block(
	struct ac_tls *tls,
	int64_t deadline,
	unsigned char *buffer,
	size_t *header_end,
	size_t *total_read,
	int *clean_eof)
{
	size_t have;
	size_t got;
	size_t room;
	size_t scan;
	size_t start;
	int eof;
	int error;

	/* Reads bounded chunks until the end-of-headers marker is located. */
	have = 0U;
	eof = 0;
	for (;;) {
		if (have >= 4U) {
			start = 0U;
			if (have > AC_STREAM_CHUNK + 4U)
				start = have - AC_STREAM_CHUNK - 4U;
			for (scan = start; scan + 4U <= have; scan++) {
				if (buffer[scan] == '\r' &&
				    buffer[scan + 1U] == '\n' &&
				    buffer[scan + 2U] == '\r' &&
				    buffer[scan + 3U] == '\n') {
					*header_end = scan + 4U;
					*total_read = have;
					*clean_eof = eof;
					return 0;
				}
			}
		}

		/* Rejects responses whose headers exceed the 32 KiB cap. */
		if (have >= AC_HTTPS_HEADER_MAX)
			return EMSGSIZE;

		/* Clean EOF before the end of headers is a truncated connection. */
		if (eof != 0)
			return ECONNRESET;

		/* Reads at most AC_STREAM_CHUNK bytes so any leftover body fits in reader.buffer. */
		room = AC_HTTPS_HEADER_MAX - have;
		if (room > AC_STREAM_CHUNK)
			room = AC_STREAM_CHUNK;
		error = ac_tls_read(tls, buffer + have, room, deadline, &got, &eof);
		if (error != 0)
			return error;
		have += got;
	}
}

/* Parses an HTTP/1.0 or HTTP/1.1 status line and extracts its 3-digit status code. */
static int
parse_status_line(
	const char *line,
	size_t length,
	int *status)
{
	int code;
	int match11;
	int match10;

	/* Requires "HTTP/1.x DDD" at minimum (12 bytes). */
	if (length < 12U)
		return EPROTO;

	/* Accepts HTTP/1.1 and HTTP/1.0 only. */
	match11 = memcmp(line, "HTTP/1.1 ", 9U);
	match10 = memcmp(line, "HTTP/1.0 ", 9U);
	if (match11 != 0 && match10 != 0)
		return EPROTO;

	/* Validates the three ASCII status digits and the separator if a reason follows. */
	if (line[9] < '0' || line[9] > '9' ||
	    line[10] < '0' || line[10] > '9' ||
	    line[11] < '0' || line[11] > '9')
		return EPROTO;
	if (length > 12U && line[12] != ' ')
		return EPROTO;

	/* Rejects 1xx interim responses and codes outside 200..599. */
	code = (line[9] - '0') * 100 + (line[10] - '0') * 10 + (line[11] - '0');
	if (code < 200 || code > 599)
		return EPROTO;

	/* Succeeded: status code decoded. */
	*status = code;
	return 0;
}

/* Parses a non-empty decimal size up to max_value without overflow; 0 or EPROTO. */
static int
parse_decimal_size(
	const char *text,
	size_t length,
	size_t max_value,
	size_t *out_value)
{
	size_t index;
	size_t value;
	unsigned digit;

	/* Rejects empty strings. */
	if (length == 0U)
		return EPROTO;

	/* Accumulates decimal digits while checking the upper bound before multiplying. */
	value = 0U;
	for (index = 0U; index < length; index++) {
		if (text[index] < '0' || text[index] > '9')
			return EPROTO;
		digit = (unsigned)(text[index] - '0');
		if (value > (max_value - digit) / 10U)
			return EMSGSIZE;
		value = value * 10U + digit;
	}

	/* Succeeded: parsed size is within max_value. */
	*out_value = value;
	return 0;
}

/* Converts a proleptic Gregorian date to days since 1970-01-01 (Howard Hinnant's civil algorithm). */
static int64_t
days_from_civil(
	int year,
	unsigned month,
	unsigned day)
{
	int64_t y;
	int64_t era;
	unsigned yoe;
	unsigned doy;
	unsigned doe;

	/* Shifts March to month 0 so leap day falls at the end of the year. */
	y = (int64_t)year;
	if (month <= 2U)
		y--;
	if (y >= 0)
		era = y / 400;
	else
		era = (y - 399) / 400;
	yoe = (unsigned)(y - era * 400);
	if (month > 2U)
		doy = (153U * (month - 3U) + 2U) / 5U + day - 1U;
	else
		doy = (153U * (month + 9U) + 2U) / 5U + day - 1U;
	doe = yoe * 365U + yoe / 4U - yoe / 100U + doy;

	/* Succeeded: days relative to 1970-01-01. */
	return era * 146097 + (int64_t)doe - 719468;
}

/* Parses an RFC 9110 IMF-fixdate ("Tue, 29 Dec 2026 08:10:00 GMT") into UTC epoch seconds. */
static int
parse_imf_date(
	const char *text,
	size_t length,
	time_t *out_epoch)
{
	static const char *const months[12] = {
		"Jan", "Feb", "Mar", "Apr", "May", "Jun",
		"Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
	};
	int year;
	unsigned month;
	unsigned day;
	unsigned hour;
	unsigned minute;
	unsigned second;
	unsigned index;
	int64_t days;
	int64_t epoch;
	int differs;

	/* IMF-fixdate is always 29 bytes long and ends in " GMT". */
	if (length != 29U)
		return EINVAL;
	differs = memcmp(text + 25, " GMT", 4U);
	if (differs != 0 || text[3] != ',' || text[4] != ' ' || text[7] != ' ' ||
	    text[11] != ' ' || text[16] != ' ' || text[19] != ':' || text[22] != ':')
		return EINVAL;

	/* Validates all numeric fields. */
	if (text[5] < '0' || text[5] > '9' || text[6] < '0' || text[6] > '9' ||
	    text[12] < '0' || text[12] > '9' || text[13] < '0' || text[13] > '9' ||
	    text[14] < '0' || text[14] > '9' || text[15] < '0' || text[15] > '9' ||
	    text[17] < '0' || text[17] > '9' || text[18] < '0' || text[18] > '9' ||
	    text[20] < '0' || text[20] > '9' || text[21] < '0' || text[21] > '9' ||
	    text[23] < '0' || text[23] > '9' || text[24] < '0' || text[24] > '9')
		return EINVAL;

	/* Resolves the three-letter English month abbreviation. */
	month = 0U;
	for (index = 0U; index < 12U; index++) {
		differs = memcmp(text + 8, months[index], 3U);
		if (differs == 0) {
			month = index + 1U;
			break;
		}
	}
	if (month == 0U)
		return EINVAL;

	/* Decodes the date and time components and checks their ranges. */
	day = (unsigned)((text[5] - '0') * 10 + (text[6] - '0'));
	year = (text[12] - '0') * 1000 + (text[13] - '0') * 100 + (text[14] - '0') * 10 + (text[15] - '0');
	hour = (unsigned)((text[17] - '0') * 10 + (text[18] - '0'));
	minute = (unsigned)((text[20] - '0') * 10 + (text[21] - '0'));
	second = (unsigned)((text[23] - '0') * 10 + (text[24] - '0'));
	if (year < 1970 || day < 1U || day > 31U || hour > 23U || minute > 59U || second > 60U)
		return EINVAL;

	/* Converts the UTC timestamp to seconds since the epoch. */
	days = days_from_civil(year, month, day);
	epoch = days * 86400 + (int64_t)hour * 3600 + (int64_t)minute * 60 + (int64_t)second;
	*out_epoch = (time_t)epoch;

	/* Succeeded: UTC timestamp parsed. */
	return 0;
}

/* Parses Retry-After (delay-seconds or IMF-fixdate); 0 when parsed (clamped >= 1), EINVAL otherwise. */
static int
parse_retry_after(
	const char *text,
	size_t length,
	unsigned *out_seconds)
{
	size_t index;
	unsigned seconds;
	unsigned digit;
	int all_digits;
	time_t target;
	time_t now;
	int64_t diff;
	int error;

	/* Rejects an empty value. */
	if (length == 0U)
		return EINVAL;

	/* Checks whether the header is a delay-seconds integer. */
	all_digits = 1;
	for (index = 0U; index < length; index++) {
		if (text[index] < '0' || text[index] > '9') {
			all_digits = 0;
			break;
		}
	}
	if (all_digits != 0) {
		seconds = 0U;
		for (index = 0U; index < length; index++) {
			digit = (unsigned)(text[index] - '0');
			if (seconds > (UINT_MAX - digit) / 10U) {
				seconds = UINT_MAX;
				break;
			}
			seconds = seconds * 10U + digit;
		}
		if (seconds == 0U)
			seconds = 1U;
		*out_seconds = seconds;
		return 0;
	}

	/* Otherwise attempts RFC 9110 IMF-fixdate parsing. */
	error = parse_imf_date(text, length, &target);
	if (error != 0)
		return EINVAL;
	now = time(NULL);
	diff = (int64_t)target - (int64_t)now;
	if (diff <= 0)
		*out_seconds = 1U;
	else if (diff > (int64_t)UINT_MAX)
		*out_seconds = UINT_MAX;
	else
		*out_seconds = (unsigned)diff;

	/* Succeeded: Retry-After delay computed. */
	return 0;
}

/* Extracts the lowercased media type before ';' from a Content-Type header value. */
static void
parse_content_type(
	const char *text,
	size_t length,
	char out[64])
{
	size_t end;
	size_t index;

	/* Stops at the first parameter separator. */
	end = length;
	for (index = 0U; index < length; index++) {
		if (text[index] == ';') {
			end = index;
			break;
		}
	}

	/* Strips trailing optional whitespace around the media type. */
	while (end > 0U && (text[end - 1U] == ' ' || text[end - 1U] == '\t'))
		end--;

	/* Copies and lowercases up to 63 bytes. */
	if (end > 63U)
		end = 63U;
	for (index = 0U; index < end; index++)
		out[index] = (char)ascii_lower((unsigned char)text[index]);
	out[end] = '\0';
}

/* Parses the status line and all HTTP response headers in bytes[0..length]. */
static int
parse_headers(
	const unsigned char *bytes,
	size_t length,
	struct ac_http_meta *meta)
{
	const char *text;
	size_t pos;
	size_t line_end;
	size_t colon;
	size_t val_start;
	size_t val_end;
	size_t index;
	int first_line;
	int matched;
	int error;

	/* Clears the output metadata. */
	memset(meta, 0, sizeof(*meta));

	/* Refuses embedded NUL bytes anywhere in the header block. */
	for (index = 0U; index < length; index++) {
		if (bytes[index] == '\0')
			return EPROTO;
	}

	/* Walks CRLF-terminated lines until the blank line terminating the headers. */
	text = (const char *)bytes;
	pos = 0U;
	first_line = 1;
	while (pos < length) {
		line_end = pos;
		while (line_end + 1U < length && !(text[line_end] == '\r' && text[line_end + 1U] == '\n'))
			line_end++;
		if (line_end + 1U >= length)
			return EPROTO;

		/* Rejects bare CR or LF inside a line. */
		for (index = pos; index < line_end; index++) {
			if (text[index] == '\r' || text[index] == '\n')
				return EPROTO;
		}

		/* The first line is the status line. */
		if (first_line != 0) {
			error = parse_status_line(text + pos, line_end - pos, &meta->status);
			if (error != 0)
				return error;
			first_line = 0;
			pos = line_end + 2U;
			continue;
		}

		/* An empty line marks the end of the headers. */
		if (line_end == pos)
			break;

		/* Rejects obsolete line folding. */
		if (text[pos] == ' ' || text[pos] == '\t')
			return EPROTO;

		/* Splits name and value at the first colon; rejects whitespace before the colon. */
		colon = pos;
		while (colon < line_end && text[colon] != ':') {
			if (text[colon] == ' ' || text[colon] == '\t')
				return EPROTO;
			colon++;
		}
		if (colon == pos || colon >= line_end)
			return EPROTO;

		/* Trims optional spaces and tabs from the header value. */
		val_start = colon + 1U;
		while (val_start < line_end && (text[val_start] == ' ' || text[val_start] == '\t'))
			val_start++;
		val_end = line_end;
		while (val_end > val_start && (text[val_end - 1U] == ' ' || text[val_end - 1U] == '\t'))
			val_end--;

		/* Handles Content-Length: only one numeric header within the body limit is allowed. */
		matched = ascii_equal_ci(text + pos, colon - pos, "Content-Length");
		if (matched != 0) {
			if (meta->has_length != 0)
				return EPROTO;
			error = parse_decimal_size(text + val_start, val_end - val_start, AC_HTTPS_BODY_MAX, &meta->content_length);
			if (error != 0)
				return error;
			meta->has_length = 1;
			pos = line_end + 2U;
			continue;
		}

		/* Handles Transfer-Encoding: accepts only a single "chunked" coding. */
		matched = ascii_equal_ci(text + pos, colon - pos, "Transfer-Encoding");
		if (matched != 0) {
			if (meta->chunked != 0)
				return EPROTO;
			matched = ascii_equal_ci(text + val_start, val_end - val_start, "chunked");
			if (matched == 0)
				return EPROTO;
			meta->chunked = 1;
			pos = line_end + 2U;
			continue;
		}

		/* Handles Content-Type. */
		matched = ascii_equal_ci(text + pos, colon - pos, "Content-Type");
		if (matched != 0) {
			parse_content_type(text + val_start, val_end - val_start, meta->type);
			pos = line_end + 2U;
			continue;
		}

		/* Handles Retry-After (unparseable values are ignored so the default applies). */
		matched = ascii_equal_ci(text + pos, colon - pos, "Retry-After");
		if (matched != 0) {
			(void)parse_retry_after(text + val_start, val_end - val_start, &meta->retry_after);
			pos = line_end + 2U;
			continue;
		}

		pos = line_end + 2U;
	}

	/* Rejects responses that carry both Content-Length and chunked transfer coding. */
	if (meta->has_length != 0 && meta->chunked != 0)
		return EPROTO;

	/* Succeeded: framing metadata is valid. */
	return 0;
}

/* Refills the streaming TLS reader when its buffer is empty; 0 with data or clean_eof, else errno. */
static int
reader_refill(
	struct ac_tls_reader *reader)
{
	size_t got;
	int eof;
	int error;

	/* Keeps existing unread bytes in place. */
	if (reader->offset < reader->available)
		return 0;

	/* Stops once clean TLS EOF was already observed. */
	if (reader->clean_eof != 0)
		return 0;

	/* Wipes previously consumed bytes before filling the buffer again. */
	pk_crypto_wipe(reader->buffer, sizeof(reader->buffer));
	reader->offset = 0U;
	reader->available = 0U;
	got = 0U;
	eof = 0;
	error = ac_tls_read(reader->tls, reader->buffer, sizeof(reader->buffer), reader->deadline, &got, &eof);
	if (error != 0)
		return error;
	reader->available = got;
	reader->clean_eof = eof;

	/* Succeeded: new bytes or clean EOF recorded. */
	return 0;
}

/* Reads exactly length bytes from the TLS reader; ECONNRESET on premature EOF. */
static int
reader_read_exact(
	struct ac_tls_reader *reader,
	unsigned char *out,
	size_t length)
{
	size_t done;
	size_t take;
	int error;

	/* Loops until the exact byte count is copied. */
	done = 0U;
	while (done < length) {
		error = reader_refill(reader);
		if (error != 0)
			return error;
		if (reader->offset >= reader->available)
			return ECONNRESET;
		take = reader->available - reader->offset;
		if (take > length - done)
			take = length - done;
		memcpy(out + done, reader->buffer + reader->offset, take);
		reader->offset += take;
		done += take;
	}

	/* Succeeded: exact byte count read. */
	return 0;
}

/* Reads one CRLF-terminated line (excluding CRLF) up to room - 1 bytes; EPROTO if malformed or too long. */
static int
reader_read_line(
	struct ac_tls_reader *reader,
	char *line,
	size_t room,
	size_t *out_length)
{
	size_t length;
	unsigned char byte;
	int saw_cr;
	int error;

	/* Reads bytes one by one from the buffered reader until "\r\n". */
	length = 0U;
	saw_cr = 0;
	for (;;) {
		error = reader_refill(reader);
		if (error != 0)
			return error;
		if (reader->offset >= reader->available)
			return ECONNRESET;
		byte = reader->buffer[reader->offset];
		reader->offset++;
		if (saw_cr != 0) {
			if (byte != '\n')
				return EPROTO;
			line[length] = '\0';
			*out_length = length;
			return 0;
		}
		if (byte == '\r') {
			saw_cr = 1;
			continue;
		}
		if (byte == '\n' || byte == '\0')
			return EPROTO;
		if (length + 1U >= room)
			return EPROTO;
		line[length] = (char)byte;
		length++;
	}
}

/* Parses a chunk-size line ("<hex>[;ext]") bounded by AC_HTTPS_BODY_MAX; 0 or EPROTO/EMSGSIZE. */
static int
parse_chunk_size(
	const char *line,
	size_t length,
	size_t *out_size)
{
	size_t index;
	size_t value;
	unsigned digit;
	int digits;
	char ch;

	/* Parses leading hexadecimal digits before an optional semicolon extension. */
	value = 0U;
	digits = 0;
	index = 0U;
	while (index < length) {
		ch = line[index];
		if (ch >= '0' && ch <= '9') {
			digit = (unsigned)(ch - '0');
		} else if (ch >= 'a' && ch <= 'f') {
			digit = (unsigned)(ch - 'a' + 10);
		} else if (ch >= 'A' && ch <= 'F') {
			digit = (unsigned)(ch - 'A' + 10);
		} else {
			break;
		}
		if (value > (AC_HTTPS_BODY_MAX - digit) / 16U)
			return EMSGSIZE;
		value = value * 16U + digit;
		digits = 1;
		index++;
	}

	/* Requires at least one hex digit. */
	if (digits == 0)
		return EPROTO;

	/* Allows optional whitespace followed by a chunk extension starting with ';'. */
	while (index < length && (line[index] == ' ' || line[index] == '\t'))
		index++;
	if (index < length && line[index] != ';')
		return EPROTO;

	/* Succeeded: chunk size parsed. */
	*out_size = value;
	return 0;
}

/* Reads a fixed-length response body, ignoring any trailing bytes past content_length. */
static int
read_body_length(
	struct ac_tls_reader *reader,
	size_t content_length,
	char **out_body,
	size_t *out_length)
{
	char *body;
	int error;

	/* Allocates exact storage plus a terminating NUL. */
	body = malloc(content_length + 1U);
	if (body == NULL)
		return ENOMEM;

	/* Reads the declared body bytes. */
	error = 0;
	if (content_length > 0U)
		error = reader_read_exact(reader, (unsigned char *)body, content_length);
	if (error != 0) {
		pk_crypto_wipe(body, content_length + 1U);
		free(body);
		return error;
	}
	body[content_length] = '\0';

	/* Succeeded: fixed-length body read. */
	*out_body = body;
	*out_length = content_length;
	return 0;
}

/* Reads a chunked response body up to AC_HTTPS_BODY_MAX, discarding any bytes after the final CRLF. */
static int
read_body_chunked(
	struct ac_tls_reader *reader,
	char **out_body,
	size_t *out_length)
{
	char line[AC_CHUNK_LINE_MAX];
	unsigned char crlf[2];
	char *body;
	char *grown;
	size_t length;
	size_t capacity;
	size_t chunk_size;
	size_t line_length;
	size_t trailer_bytes;
	int error;

	/* Starts with an empty growable buffer; grown copies wipe the previous buffer before freeing. */
	body = NULL;
	length = 0U;
	capacity = 0U;
	for (;;) {
		error = reader_read_line(reader, line, sizeof(line), &line_length);
		if (error != 0)
			goto fail;
		error = parse_chunk_size(line, line_length, &chunk_size);
		if (error != 0)
			goto fail;

		/* A zero-sized chunk terminates the body and introduces optional trailer headers. */
		if (chunk_size == 0U)
			break;

		/* Enforces the 256 KiB decoded body cap before allocating. */
		if (chunk_size > AC_HTTPS_BODY_MAX - length) {
			error = EMSGSIZE;
			goto fail;
		}

		/* Grows the body buffer while wiping any replaced allocation. */
		if (length + chunk_size + 1U > capacity) {
			capacity = length + chunk_size + 1U;
			if (capacity < 4096U)
				capacity = 4096U;
			if (capacity > AC_HTTPS_BODY_MAX + 1U)
				capacity = AC_HTTPS_BODY_MAX + 1U;
			grown = malloc(capacity);
			if (grown == NULL) {
				error = ENOMEM;
				goto fail;
			}
			if (body != NULL) {
				memcpy(grown, body, length);
				pk_crypto_wipe(body, length);
				free(body);
			}
			body = grown;
		}

		/* Reads the chunk payload and its mandatory trailing CRLF. */
		error = reader_read_exact(reader, (unsigned char *)(body + length), chunk_size);
		if (error != 0)
			goto fail;
		length += chunk_size;
		error = reader_read_exact(reader, crlf, 2U);
		if (error != 0)
			goto fail;
		if (crlf[0] != '\r' || crlf[1] != '\n') {
			error = EPROTO;
			goto fail;
		}
	}

	/* Reads and bounds optional trailer lines until the terminating empty line. */
	trailer_bytes = 0U;
	for (;;) {
		error = reader_read_line(reader, line, sizeof(line), &line_length);
		if (error != 0)
			goto fail;
		if (line_length == 0U)
			break;
		if (line_length + 2U > AC_TRAILER_MAX - trailer_bytes) {
			error = EMSGSIZE;
			goto fail;
		}
		trailer_bytes += line_length + 2U;
	}

	/* Ensures even a zero-length chunked body returns a valid NUL-terminated buffer. */
	if (body == NULL) {
		body = calloc(1U, 1U);
		if (body == NULL) {
			error = ENOMEM;
			goto fail;
		}
	} else {
		body[length] = '\0';
	}
	pk_crypto_wipe(line, sizeof(line));

	/* Succeeded: complete chunked body decoded. */
	*out_body = body;
	*out_length = length;
	return 0;

fail:
	/* Wipes temporary buffers and partial body on failure. */
	pk_crypto_wipe(line, sizeof(line));
	if (body != NULL) {
		pk_crypto_wipe(body, length);
		free(body);
	}
	return error;
}

/* Reads a close-delimited body until clean TLS EOF, bounded by AC_HTTPS_BODY_MAX. */
static int
read_body_eof(
	struct ac_tls_reader *reader,
	char **out_body,
	size_t *out_length)
{
	char *body;
	char *grown;
	size_t length;
	size_t capacity;
	size_t take;
	int error;

	/* Reads chunks until clean TLS close_notify; unexpected EOF fails with ECONNRESET. */
	body = NULL;
	length = 0U;
	capacity = 0U;
	for (;;) {
		error = reader_refill(reader);
		if (error != 0)
			goto fail;
		if (reader->offset >= reader->available)
			break;
		take = reader->available - reader->offset;
		if (take > AC_HTTPS_BODY_MAX - length) {
			error = EMSGSIZE;
			goto fail;
		}
		if (length + take + 1U > capacity) {
			capacity = length + take + 1U;
			if (capacity < 4096U)
				capacity = 4096U;
			if (capacity > AC_HTTPS_BODY_MAX + 1U)
				capacity = AC_HTTPS_BODY_MAX + 1U;
			grown = malloc(capacity);
			if (grown == NULL) {
				error = ENOMEM;
				goto fail;
			}
			if (body != NULL) {
				memcpy(grown, body, length);
				pk_crypto_wipe(body, length);
				free(body);
			}
			body = grown;
		}
		memcpy(body + length, reader->buffer + reader->offset, take);
		reader->offset += take;
		length += take;
	}

	/* Ensures even an empty close-delimited body has a NUL-terminated buffer. */
	if (body == NULL) {
		body = calloc(1U, 1U);
		if (body == NULL)
			return ENOMEM;
	} else {
		body[length] = '\0';
	}

	/* Succeeded: close-delimited body read to clean EOF. */
	*out_body = body;
	*out_length = length;
	return 0;

fail:
	/* Wipes and releases any partial body. */
	if (body != NULL) {
		pk_crypto_wipe(body, length);
		free(body);
	}
	return error;
}
