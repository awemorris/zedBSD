/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * accountd's HTTPS (https.h) on libonline's tls.c and http.c, which verify the
 * certificate and the host name, bound and frame the exchange and wipe their
 * buffers.  Here: one connection per exchange, no redirect, a body cut short
 * is ECONNRESET, one Content-Length only, a given Retry-After at least 1.
 */

#include "https.h"
#include "userland/base/libpasskey/crypto.h"
#include "userland/desktop/libonline/http.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A verified connection; libonline's handle stays out of https.h. */
struct ac_tls {
	struct ol_tls *inner;
};

/*
 * Returns the current monotonic clock timestamp in milliseconds.
 */
int64_t
ac_clock_now_ms(
	void)
{
	int64_t now;

	/* The clock libonline's deadlines are counted on. */
	now = ol_clock_ms();

	/* Succeeded: monotonic milliseconds. */
	return now;
}

/*
 * Connects and completes a verified TLS 1.2+ handshake with an endpoint; 0 or
 * an errno value (never EPROTO or EMSGSIZE).
 */
int
ac_tls_connect(
	const struct ac_endpoint *to,
	int64_t deadline_ms,
	struct ac_tls **out_tls)
{
	struct ac_tls *tls;
	int error;

	/* Refuses missing endpoint parameters. */
	if (to == NULL || to->host == NULL || to->port == 0U || to->port > 65535U || out_tls == NULL)
		return EINVAL;
	*out_tls = NULL;

	/* Connects, and verifies the certificate chain and the host name. */
	tls = calloc(1U, sizeof(*tls));
	if (tls == NULL)
		return ENOMEM;
	error = ol_tls_connect(to->host, to->port, to->ca_file, deadline_ms, NULL, &tls->inner);
	if (error != 0) {
		free(tls);
		return error;
	}

	/* Succeeded: the verified connection is ready. */
	*out_tls = tls;
	return 0;
}

/*
 * Writes all length bytes before deadline_ms; 0 or an errno value.
 */
int
ac_tls_write(
	struct ac_tls *tls,
	const void *bytes,
	size_t length,
	int64_t deadline_ms)
{
	int error;

	/* Refuses a missing connection. */
	if (tls == NULL)
		return EINVAL;
	error = ol_tls_write(tls->inner, bytes, length, deadline_ms);
	if (error != 0)
		return error;

	/* Succeeded: all bytes were written. */
	return 0;
}

/*
 * Reads up to room bytes before deadline_ms; *got 0 with *clean_eof set is a
 * clean close.  Returns 0 or an errno value.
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

	/* Refuses a missing connection. */
	if (tls == NULL)
		return EINVAL;
	error = ol_tls_read(tls->inner, bytes, room, deadline_ms, got, clean_eof);
	if (error != 0)
		return error;

	/* Succeeded: data or clean EOF recorded. */
	return 0;
}

/*
 * Closes the connection and releases tls; safe with NULL.
 */
void
ac_tls_close(
	struct ac_tls *tls)
{
	/* Ignores a missing handle. */
	if (tls == NULL)
		return;
	ol_tls_close(tls->inner);
	free(tls);
}

/*
 * Performs one HTTPS/1.1 exchange and populates response.
 *
 * Returns 0 on a complete response of any status, EPROTO or EMSGSIZE when the
 * answer breaks the framing or a limit, or another errno value.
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
	static const struct ol_header headers[2] = {
		{ "Accept", "application/json" },
		{ "Content-Type", "application/x-www-form-urlencoded" }
	};
	struct ol_request request;
	struct ol_reply reply;
	struct ol_http *http;
	const char *hosts[1];
	const char *other;
	const char *colon;
	char pattern[300];
	char url[OL_HTTP_URL_MAX + 1U];
	int written;
	int differs;
	int error;

	/* Refuses missing required inputs, and clears the caller's response. */
	if (to == NULL || to->host == NULL || to->port == 0U || to->port > 65535U || response == NULL)
		return EINVAL;
	memset(response, 0, sizeof(*response));
	if (path == NULL)
		path = to->path;
	if (path == NULL || path[0] != '/')
		return EINVAL;

	/* A host that holds a URL's delimiters would name another server once inside one. */
	other = strpbrk(to->host, "/?#@[]\\");
	if (other != NULL)
		return EINVAL;

	/* The allowlist entry names the port too, and an IPv6 address is bracketed. */
	colon = strchr(to->host, ':');
	if (colon != NULL)
		written = snprintf(pattern, sizeof(pattern), "[%s]:%u", to->host, to->port);
	else
		written = snprintf(pattern, sizeof(pattern), "%s:%u", to->host, to->port);
	if (written < 0 || (size_t)written >= sizeof(pattern))
		return EINVAL;

	/* The URL, which the client checks whole before it opens a socket. */
	written = snprintf(url, sizeof(url), "https://%s%s", pattern, path);
	if (written < 0 || (size_t)written >= sizeof(url))
		return EINVAL;

	/*
	 * The request: a redirect is the answer (a token is never carried to
	 * another server), and the answer is bounded in time and size.
	 */
	ol_request_init(&request);
	request.method = method;
	request.url = url;
	request.stay = 1;
	request.one_length = 1;
	request.total_ms = AC_HTTPS_TOTAL_MS;
	request.output_max = AC_HTTPS_BODY_MAX;
	request.body = form;
	request.body_length = form_length;
	request.headers = headers;
	request.header_count = 1U;
	if (form != NULL)
		request.header_count = 2U;

	/* The only authorization taken is a bearer token, which goes to this endpoint alone. */
	if (authorization != NULL) {
		differs = strncmp(authorization, "Bearer ", 7U);
		if (differs != 0)
			return EINVAL;
		request.auth = OL_AUTH_BEARER;
		request.secret = authorization + 7;
		hosts[0] = pattern;
		request.hosts = hosts;
		request.host_count = 1U;
	}

	/* One connection for one exchange: a request is never sent twice. */
	error = ol_http_open(to->ca_file, &http);
	if (error != 0)
		return error;
	error = ol_http_exchange(http, &request, &reply);
	ol_http_close(http);

	/* A body cut short is a lost connection, not a server that answers badly. */
	if (error != 0) {
		if (error == EPROTO && reply.cut != 0)
			error = ECONNRESET;
		ol_reply_clear(&reply);
		return error;
	}

	/* The body is always a string, also when there is none, and it moves: no copy stays behind. */
	if (reply.body == NULL)
		reply.body = calloc(1U, 1U);
	response->status = reply.status;
	response->body = reply.body;
	response->length = reply.length;
	reply.body = NULL;
	memcpy(response->type, reply.type, sizeof(response->type));

	/* A wait that was asked for is at least one second. */
	response->retry_after = reply.retry_after;
	if (reply.has_retry_after != 0 && reply.retry_after == 0U)
		response->retry_after = 1U;
	ol_reply_clear(&reply);
	if (response->body == NULL) {
		ac_response_free(response);
		return ENOMEM;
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
