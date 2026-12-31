/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Bounded HTTPS/1.1 client for external online service daemons.
 *
 * Supports only https:// URLs over strictly verified TLS 1.2+ sessions,
 * enforces explicit credential host allowlists, streams large request and
 * response bodies through pread/pwrite without holding them in memory,
 * verifies Range/Content-Range responses, follows GET redirects while
 * stripping credentials off-allowlist, and pools idle keep-alive connections
 * per host and port for idempotent methods only.
 */

#ifndef LIBONLINE_HTTP_H
#define LIBONLINE_HTTP_H

#include "userland/desktop/libonline/tls.h"

#include <stddef.h>
#include <stdint.h>

/* Authentication modes for ol_request.auth. */
#define OL_AUTH_NONE		0U
#define OL_AUTH_BEARER		1U
#define OL_AUTH_BASIC		2U

/* Protocol and resource limits enforced by ol_http_exchange. */
#define OL_HTTP_URL_MAX		(16U * 1024U)
#define OL_HTTP_REQ_HEADERS_MAX	32U
#define OL_HTTP_REQ_HEAD_MAX	(64U * 1024U)
#define OL_HTTP_RESP_HEAD_MAX	(64U * 1024U)
#define OL_HTTP_RESP_LINES_MAX	100U
#define OL_HTTP_BODY_DEFAULT	(1024U * 1024U)
#define OL_HTTP_BODY_MAX	(16U * 1024U * 1024U)
#define OL_HTTP_ERROR_BODY_MAX	(64U * 1024U)
#define OL_HTTP_IDLE_MS		60000
#define OL_HTTP_REDIRECT_MAX	5U
#define OL_HTTP_POOL_MAX	8U
#define OL_HTTP_POOL_IDLE_MS	60000

/*
 * One additional request header passed in ol_request.headers.
 */
struct ol_header {
	const char *name;
	const char *value;
};

/*
 * Parameters for a single HTTPS/1.1 exchange.
 *
 * Initialize with ol_request_init before filling fields.  Credentials are
 * sent only when the destination URL matches hosts (checked with
 * ol_http_host_allowed).  A GET follows redirects unless stay is set.
 * Request bodies come from either body or body_file, never both; response
 * bodies go either to memory (output == -1) or, for 2xx replies only, to
 * output via pwrite.
 */
struct ol_request {
	const char *method;		/* GET, POST, PUT, PATCH, DELETE, PROPFIND, REPORT */
	const char *url;		/* https only */
	const char *const *hosts;	/* where the credential may go: "graph.microsoft.com", ".icloud.com", "127.0.0.1:4433" */
	size_t host_count;
	unsigned auth;
	const char *user;		/* BASIC */
	const char *secret;
	const struct ol_header *headers;
	size_t header_count;
	const void *body;		/* memory, or NULL */
	size_t body_length;
	int body_file;			/* -1: none */
	int64_t body_offset;
	int64_t body_file_length;
	int64_t range_start;		/* -1: none */
	int64_t range_end;		/* -1: to the end */
	const char *if_range;
	int output;			/* -1: memory */
	int64_t output_offset;
	uint64_t output_max;		/* the most bytes of a body, 0: OL_HTTP_BODY_DEFAULT */
	int total_ms;			/* 0: only the idle limit */
	int stay;			/* 1: a redirect is the answer, also for GET */
	int one_length;			/* 1: a second Content-Length is refused, also when it says the same */
	struct ol_cancel *cancel;
	void (*progress)(void *context, uint64_t done, uint64_t total);	/* total 0: not known */
	void *context;
};

/*
 * Result of an HTTPS/1.1 exchange populated by ol_http_exchange.
 *
 * Even when ol_http_exchange returns a non-zero error, sent indicates
 * whether any request byte left the client, status holds the parsed HTTP
 * status code if a final status line was read and cut says whether the
 * connection ended inside the body.  Release with ol_reply_clear.
 */
struct ol_reply {
	int status;			/* 0: none was read */
	int sent;			/* 0: no byte of the request left */
	int cut;			/* 1: the connection ended inside the body; also after an error, like sent and status */
	char *body;			/* NUL after length */
	size_t length;
	uint64_t received;		/* bytes written to output */
	int has_retry_after;
	uint32_t retry_after;
	char type[64];
	char etag[256];
	char request[65];		/* request-id or x-request-id, printable ASCII only */
	char dav[256];			/* the DAV header, its lines joined with a comma; cut at the end */
	char range[128];		/* the Range header of a reply (308) */
	int64_t content_start;		/* Content-Range, -1: none */
	int64_t content_total;		/* -1: not known */
	char *location;			/* NULL: none */
};

/*
 * Per-thread HTTPS client context holding CA configuration and pooled idle
 * keep-alive connections.  Not shared across threads without external locking.
 */
struct ol_http;

void ol_request_init(struct ol_request *request);
int ol_http_open(const char *ca_file, struct ol_http **http);
int ol_http_exchange(struct ol_http *http, const struct ol_request *request, struct ol_reply *reply);
void ol_reply_clear(struct ol_reply *reply);
void ol_http_close(struct ol_http *http);
int ol_http_host_allowed(const char *url, const char *const *hosts, size_t count);

#endif
