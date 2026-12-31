/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Bounded HTTPS/1.1 client (http.h), layered over ol_tls (tls.h).
 *
 * Enforces strict https:// URL parsing, RFC 9110 header validation, explicit
 * credential host allowlists, streaming file uploads (pread) and 2xx file
 * downloads (pwrite) without buffering large bodies in memory, Range and
 * Content-Range verification, GET-only redirects (none when the request asks
 * to stay) with sticky credential stripping off-allowlist, per-host idle
 * connection pooling for idempotent methods, and OPENSSL_cleanse wiping of all
 * sensitive buffers before release.
 */

#include "userland/desktop/libonline/http.h"

#include <arpa/inet.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <crypto/crypto.h>

/* Maximum length of one chunk-size line and of chunk trailers. */
#define HTTP_CHUNK_LINE_MAX	1024U
#define HTTP_TRAILER_MAX	OL_HTTP_RESP_HEAD_MAX

/* Maximum number of 1xx interim responses skipped before a final status line. */
#define HTTP_INTERIM_MAX	8U

/* Upper bound for parsed Retry-After delays (24 hours in seconds). */
#define HTTP_RETRY_AFTER_MAX	86400U

/* Size of the streaming read/write chunk buffer (64 KiB). */
#define HTTP_IO_CHUNK		65536U

/*
 * Parsed components of an https:// URL.
 *
 * host holds the unbracketed DNS name or literal IP address; target points
 * into the caller's URL string (or "/" when the URL omitted a path).
 */
struct http_url {
	char host[256];
	unsigned port;
	int is_ipv6;
	const char *target;
	size_t target_len;
	int need_slash;
};

/*
 * Buffered TLS reader used across response headers (including 1xx interim
 * blocks) and response bodies without losing unread bytes past "\r\n\r\n".
 */
struct http_reader {
	struct ol_tls *tls;
	int64_t total_deadline;
	int64_t idle_deadline;
	unsigned char *buf;
	size_t buf_cap;
	size_t off;
	size_t avail;
	int clean_eof;
	int any_read;
	int cut;			/* 1: the connection ended inside the body */
};

/*
 * Response body sink directing 2xx file downloads to pwrite and memory or
 * non-2xx error bodies to a bounded memory buffer (discarding excess bytes
 * when discard_excess is set).
 */
struct http_sink {
	int to_file;
	int discard_excess;
	int fd;
	int64_t offset;
	uint64_t max_bytes;
	uint64_t total_known;
	uint64_t received;
	char *body;
	size_t body_len;
	size_t body_cap;
	void (*progress)(void *context, uint64_t done, uint64_t total);
	void *context;
};

/*
 * Parsed metadata from one final HTTP response header block.
 */
struct http_meta {
	int status;
	int http_10;
	int conn_close;
	int has_length;
	int length_repeated;		/* 1: Content-Length came more than once */
	uint64_t content_length;
	int chunked;
	int has_retry_after;
	uint32_t retry_after;
	char type[64];
	char etag[256];
	char request[65];
	char dav[256];
	char range[128];
	int has_content_range;
	int bad_content_range;
	int64_t content_start;
	int64_t content_end;
	int64_t content_total;
	char *location;
};

/*
 * One pooled idle keep-alive TLS connection keyed by host and port.
 *
 * seq increases monotonically so the oldest idle connection is evicted when
 * all OL_HTTP_POOL_MAX slots are occupied.
 */
struct http_pool_slot {
	int in_use;
	char host[256];
	unsigned port;
	struct ol_tls *tls;
	int64_t stored_at;
	uint64_t seq;
};

/*
 * Per-thread HTTPS client context holding CA configuration and up to
 * OL_HTTP_POOL_MAX idle keep-alive connections (at most one per host:port).
 */
struct ol_http {
	char *ca_file;
	struct http_pool_slot pool[OL_HTTP_POOL_MAX];
	uint64_t pool_seq;
};

static int http_ascii_lower(int ch);
static int http_ascii_equal_ci(const char *left, size_t left_len, const char *right);
static int http_is_tchar(unsigned char ch);
static int http_is_valid_token(const char *text, size_t length);
static int http_has_controls(const char *text, int allow_space);
static int http_host_is_ip(const char *host);
static int http_parse_port(const char *text, size_t length, unsigned *out_port);
static int http_parse_url(const char *url, struct http_url *out, int limit_error, int syntax_error);
static int http_parse_host_pattern(const char *pattern, char host_out[256], unsigned *port_out);
static int http_method_allowed(const char *method);
static int http_method_reusable(const char *method);
static int http_header_forbidden(const char *name, size_t length);
static int http_validate_request(const struct ol_request *request, struct http_url *url_out);
static int http_append_bytes(unsigned char *buf, size_t cap, size_t *pos, const void *src, size_t len);
static int http_append_text(unsigned char *buf, size_t cap, size_t *pos, const char *text);
static int http_encode_basic_auth(const char *user, const char *secret, char **out_header, size_t *out_len);
static int http_build_request_head(const struct ol_request *request, const struct http_url *url, int send_auth, uint64_t body_len, int emit_length, unsigned char **out_buf, size_t *out_len);
static int64_t http_effective_deadline(int64_t idle_deadline, int64_t total_deadline);
static void http_pool_prune(struct ol_http *http, int64_t now);
static struct ol_tls *http_pool_take(struct ol_http *http, const char *host, unsigned port, int64_t now);
static void http_pool_put(struct ol_http *http, const char *host, unsigned port, struct ol_tls *tls, int64_t now);
static int http_pread_exact(int fd, int64_t offset, unsigned char *buf, size_t length);
static int http_pwrite_all(int fd, int64_t offset, const unsigned char *buf, size_t length);
static int http_send_request(struct ol_tls *tls, const struct ol_request *request, const unsigned char *head_buf, size_t head_len, int64_t total_deadline, int64_t *idle_deadline, int *sent_flag);
static int http_reader_init(struct http_reader *reader, struct ol_tls *tls, int64_t idle_deadline, int64_t total_deadline);
static void http_reader_destroy(struct http_reader *reader);
static int http_reader_refill(struct http_reader *reader);
static int http_read_header_block(struct http_reader *reader, unsigned char *head_buf, size_t *out_len);
static int http_parse_status_line(const char *line, size_t length, int *out_status, int *out_http_10);
static int http_parse_u64_decimal(const char *text, size_t length, uint64_t *out_value);
static int http_days_in_month(int year, unsigned month);
static int64_t http_days_from_civil(int year, unsigned month, unsigned day);
static int http_parse_imf_date(const char *text, size_t length, time_t *out_epoch);
static int http_parse_retry_after(const char *text, size_t length, uint32_t *out_seconds);
static void http_parse_content_type(const char *text, size_t length, char out[64]);
static void http_copy_printable(const char *text, size_t length, char *out, size_t room);
static void http_copy_value(const char *text, size_t length, char *out, size_t room);
static void http_append_dav(char out[256], const char *text, size_t length);
static int http_connection_has_close(const char *text, size_t length);
static int http_parse_content_range(const char *text, size_t length, int64_t *start_out, int64_t *end_out, int64_t *total_out);
static int http_parse_interim_block(const unsigned char *bytes, size_t length);
static int http_parse_headers(const unsigned char *bytes, size_t length, struct http_meta *meta);
static void http_meta_clear(struct http_meta *meta);
static int http_sink_write(struct http_sink *sink, const unsigned char *data, size_t len);
static int http_reader_read_line(struct http_reader *reader, char *line, size_t room, size_t *out_len);
static int http_parse_chunk_size(const char *line, size_t length, uint64_t *out_size);
static int http_read_body_length(struct http_reader *reader, uint64_t content_length, struct http_sink *sink);
static int http_read_body_chunked(struct http_reader *reader, struct http_sink *sink);
static int http_read_body_eof(struct http_reader *reader, struct http_sink *sink);
static int http_is_redirect_status(int status);
static int http_resolve_redirect(const struct http_url *current, const char *location, char **out_url);
static int http_exchange_hop(struct ol_http *http, const struct ol_request *request, const struct http_url *url, int send_auth, int64_t total_deadline, int follow_redirects, struct http_meta *meta, struct http_sink *sink, int *sent_flag, int *status_out, int *cut_out);

/*
 * Initializes every optional field of request to its documented "none" value.
 */
void
ol_request_init(
	struct ol_request *request)
{
	/* Ignores a missing request pointer. */
	if (request == NULL)
		return;

	/* Zeroes all fields and marks descriptor and range fields unset. */
	memset(request, 0, sizeof(*request));
	request->body_file = -1;
	request->range_start = -1;
	request->range_end = -1;
	request->output = -1;
}

/*
 * Opens a per-thread HTTPS client context configured with ca_file.
 *
 * When ca_file is NULL, connections verify against /etc/ssl/cert.pem.
 */
int
ol_http_open(
	const char *ca_file,
	struct ol_http **http)
{
	struct ol_http *client;
	size_t len;

	/* Refuses a missing output pointer. */
	if (http == NULL)
		return EINVAL;
	*http = NULL;

	/* Allocates the client handle and its empty connection pool. */
	client = calloc(1U, sizeof(*client));
	if (client == NULL)
		return ENOMEM;

	/* Copies the CA bundle path when provided. */
	if (ca_file != NULL && ca_file[0] != '\0') {
		len = strlen(ca_file);
		client->ca_file = malloc(len + 1U);
		if (client->ca_file == NULL) {
			free(client);
			return ENOMEM;
		}
		memcpy(client->ca_file, ca_file, len + 1U);
	}

	/* Succeeded: caller owns *http until ol_http_close. */
	*http = client;
	return 0;
}

/*
 * Performs one HTTPS/1.1 exchange (following GET redirects up to 5 hops) and
 * populates reply.
 *
 * Returns 0 on a complete well-framed response (of any status code), or an
 * errno value on validation, transport, TLS, framing, limit, range, file I/O
 * or timeout error.  Even on failure, reply->sent reflects whether any request
 * byte left, reply->status holds the parsed final status code when read and
 * reply->cut says whether the connection ended inside the body.
 */
int
ol_http_exchange(
	struct ol_http *http,
	const struct ol_request *request,
	struct ol_reply *reply)
{
	struct http_url url;
	struct http_meta meta;
	struct http_sink sink;
	char *current_url;
	char *next_url;
	size_t url_len;
	int64_t total_deadline;
	unsigned hop;
	int is_get;
	int is_redir;
	int cmp;
	int send_auth;
	int allowed;
	int saved_sent;
	int saved_status;
	int saved_cut;
	int error;

	/* Clears the reply early whenever the caller supplied one. */
	if (reply != NULL) {
		memset(reply, 0, sizeof(*reply));
		reply->content_start = -1;
		reply->content_total = -1;
	}

	/* Refuses missing handles. */
	if (http == NULL || request == NULL || reply == NULL)
		return EINVAL;

	/* Validates every request parameter before touching the network. */
	error = http_validate_request(request, &url);
	if (error != 0)
		return error;

	/* Duplicates the starting URL so redirect hops share uniform lifetime handling. */
	url_len = strlen(request->url);
	current_url = malloc(url_len + 1U);
	if (current_url == NULL)
		return ENOMEM;
	memcpy(current_url, request->url, url_len + 1U);

	/* Establishes the overall exchange deadline and initial credential permission. */
	total_deadline = 0;
	if (request->total_ms > 0)
		total_deadline = ol_clock_ms() + (int64_t)request->total_ms;
	is_get = 0;
	cmp = strcmp(request->method, "GET");
	if (cmp == 0 && request->stay == 0)
		is_get = 1;
	send_auth = 0;
	if (request->auth != OL_AUTH_NONE)
		send_auth = 1;

	/* Executes the initial hop and follows up to 5 GET redirects. */
	memset(&meta, 0, sizeof(meta));
	meta.content_start = -1;
	meta.content_end = -1;
	meta.content_total = -1;
	memset(&sink, 0, sizeof(sink));
	next_url = NULL;
	error = 0;
	for (hop = 0U; ; hop++) {
		error = http_parse_url(current_url, &url, EMSGSIZE, EPROTO);
		if (error != 0)
			break;
		reply->status = 0;
		error = http_exchange_hop(http,
					  request,
					  &url,
					  send_auth,
					  total_deadline,
					  is_get,
					  &meta,
					  &sink,
					  &reply->sent,
					  &reply->status,
					  &reply->cut);
		if (error != 0)
			break;

		/* Stops immediately unless this is a GET redirect carrying a Location header. */
		is_redir = http_is_redirect_status(meta.status);
		if (is_get == 0 || is_redir == 0 || meta.location == NULL || meta.location[0] == '\0')
			break;

		/* Enforces the 5-redirect ceiling to stop loops and long chains. */
		if (hop >= OL_HTTP_REDIRECT_MAX) {
			error = EPROTO;
			break;
		}

		/* Resolves and strictly validates the next https:// redirect target. */
		next_url = NULL;
		error = http_resolve_redirect(&url, meta.location, &next_url);
		if (error != 0)
			break;

		/*
		 * Strips Authorization permanently as soon as any redirect leaves
		 * the host allowlist; later redirects back into it never re-attach it.
		 */
		if (send_auth != 0) {
			allowed = ol_http_host_allowed(next_url, request->hosts, request->host_count);
			if (allowed == 0)
				send_auth = 0;
		}

		/* Releases the previous hop's URL, headers and body before following next_url. */
		OPENSSL_cleanse(current_url, strlen(current_url) + 1U);
		free(current_url);
		current_url = next_url;
		next_url = NULL;
		if (sink.body != NULL) {
			OPENSSL_cleanse(sink.body, sink.body_cap);
			free(sink.body);
		}
		memset(&sink, 0, sizeof(sink));
		http_meta_clear(&meta);
		meta.content_start = -1;
		meta.content_end = -1;
		meta.content_total = -1;
	}

	/* Releases the active URL copy. */
	if (current_url != NULL) {
		OPENSSL_cleanse(current_url, strlen(current_url) + 1U);
		free(current_url);
	}
	if (next_url != NULL) {
		OPENSSL_cleanse(next_url, strlen(next_url) + 1U);
		free(next_url);
	}

	/* On error, wipes temporary buffers while preserving reply->sent, status and cut. */
	if (error != 0) {
		if (sink.body != NULL) {
			OPENSSL_cleanse(sink.body, sink.body_cap);
			free(sink.body);
		}
		http_meta_clear(&meta);
		saved_sent = reply->sent;
		saved_status = reply->status;
		saved_cut = reply->cut;
		ol_reply_clear(reply);
		reply->sent = saved_sent;
		reply->status = saved_status;
		reply->cut = saved_cut;
		return error;
	}

	/* Publishes the final response metadata and body into reply. */
	reply->status = meta.status;
	reply->body = sink.body;
	reply->length = sink.body_len;
	reply->received = sink.received;
	reply->has_retry_after = meta.has_retry_after;
	reply->retry_after = meta.retry_after;
	memcpy(reply->type, meta.type, sizeof(reply->type));
	memcpy(reply->etag, meta.etag, sizeof(reply->etag));
	memcpy(reply->request, meta.request, sizeof(reply->request));
	memcpy(reply->dav, meta.dav, sizeof(reply->dav));
	memcpy(reply->range, meta.range, sizeof(reply->range));
	reply->content_start = meta.content_start;
	reply->content_total = meta.content_total;
	reply->location = meta.location;
	meta.location = NULL;
	http_meta_clear(&meta);

	/* Succeeded: reply holds the complete framed HTTP response. */
	return 0;
}

/*
 * Wipes and frees every buffer owned by reply and resets it to empty state.
 */
void
ol_reply_clear(
	struct ol_reply *reply)
{
	/* Ignores a missing reply. */
	if (reply == NULL)
		return;

	/* Wipes and frees the response body and Location string if allocated. */
	if (reply->body != NULL) {
		OPENSSL_cleanse(reply->body, reply->length + 1U);
		free(reply->body);
	}
	if (reply->location != NULL) {
		OPENSSL_cleanse(reply->location, strlen(reply->location) + 1U);
		free(reply->location);
	}

	/* Wipes the reply structure and restores unset sentinels. */
	OPENSSL_cleanse(reply, sizeof(*reply));
	reply->content_start = -1;
	reply->content_total = -1;
}

/*
 * Closes all pooled keep-alive connections and frees http; safe with NULL.
 */
void
ol_http_close(
	struct ol_http *http)
{
	size_t index;

	/* Ignores a missing handle. */
	if (http == NULL)
		return;

	/* Closes every remaining pooled TLS connection. */
	for (index = 0U; index < OL_HTTP_POOL_MAX; index++) {
		if (http->pool[index].in_use != 0) {
			ol_tls_close(http->pool[index].tls);
			http->pool[index].tls = NULL;
			http->pool[index].in_use = 0;
		}
	}

	/* Releases the saved CA file path and handle. */
	free(http->ca_file);
	free(http);
}

/*
 * Reports whether url's host and port match an entry in hosts (1) or not (0).
 *
 * Host comparisons are ASCII case-insensitive.  Patterns starting with '.'
 * match suffixes preceded by at least one non-empty label on DNS names only
 * (never IP literals).  An omitted port defaults to 443.
 */
int
ol_http_host_allowed(
	const char *url,
	const char *const *hosts,
	size_t count)
{
	struct http_url parsed;
	char pat_host[256];
	unsigned pat_port;
	size_t url_len;
	size_t pat_len;
	size_t index;
	int url_is_ip;
	int matched;
	int error;

	/* Rejects missing inputs or an empty allowlist. */
	if (url == NULL || hosts == NULL || count == 0U)
		return 0;

	/* Parses and strictly validates the https:// URL. */
	error = http_parse_url(url, &parsed, EMSGSIZE, EINVAL);
	if (error != 0)
		return 0;
	url_len = strlen(parsed.host);
	url_is_ip = http_host_is_ip(parsed.host);

	/* Tests each allowlist pattern for an exact or dotted-suffix host and port match. */
	for (index = 0U; index < count; index++) {
		if (hosts[index] == NULL || hosts[index][0] == '\0')
			continue;
		error = http_parse_host_pattern(hosts[index], pat_host, &pat_port);
		if (error != 0)
			continue;
		if (pat_port != parsed.port)
			continue;
		pat_len = strlen(pat_host);
		if (pat_host[0] == '.') {
			if (url_is_ip != 0)
				continue;
			if (pat_len < 2U || pat_host[1] == '.')
				continue;
			if (url_len <= pat_len)
				continue;
			if (parsed.host[0] == '.' || parsed.host[url_len - pat_len - 1U] == '.')
				continue;
			matched = http_ascii_equal_ci(parsed.host + (url_len - pat_len),
						      pat_len,
						      pat_host);
			if (matched != 0)
				return 1;
		} else {
			matched = http_ascii_equal_ci(parsed.host, url_len, pat_host);
			if (matched != 0)
				return 1;
		}
	}

	/* Reports that no allowlist entry matched url. */
	return 0;
}

/* Lowercases one ASCII letter without depending on locale. */
static int
http_ascii_lower(
	int ch)
{
	/* Maps 'A'..'Z' to 'a'..'z'. */
	if (ch >= 'A' && ch <= 'Z')
		return ch + ('a' - 'A');

	/* Leaves every other byte unchanged. */
	return ch;
}

/* Compares a length-bounded slice against a NUL-terminated ASCII string case-insensitively. */
static int
http_ascii_equal_ci(
	const char *left,
	size_t left_len,
	const char *right)
{
	size_t index;
	size_t right_len;
	int left_ch;
	int right_ch;

	/* Rejects unequal lengths immediately. */
	right_len = strlen(right);
	if (left_len != right_len)
		return 0;

	/* Compares each byte lowercased in ASCII. */
	for (index = 0U; index < left_len; index++) {
		left_ch = http_ascii_lower((unsigned char)left[index]);
		right_ch = http_ascii_lower((unsigned char)right[index]);
		if (left_ch != right_ch)
			return 0;
	}

	/* Succeeded: both strings match case-insensitively. */
	return 1;
}

/* Reports whether ch is an RFC 9110 HTTP token character (tchar). */
static int
http_is_tchar(
	unsigned char ch)
{
	/* Accepts ASCII letters and digits. */
	if ((ch >= '0' && ch <= '9') ||
	    (ch >= 'A' && ch <= 'Z') ||
	    (ch >= 'a' && ch <= 'z'))
		return 1;

	/* Accepts the punctuation characters permitted in HTTP tokens. */
	switch (ch) {
	case '!':
	case '#':
	case '$':
	case '%':
	case '&':
	case '\'':
	case '*':
	case '+':
	case '-':
	case '.':
	case '^':
	case '_':
	case '`':
	case '|':
	case '~':
		return 1;
	default:
		return 0;
	}
}

/* Reports whether text[0..length) is a non-empty RFC 9110 token. */
static int
http_is_valid_token(
	const char *text,
	size_t length)
{
	size_t index;
	int ok;

	/* Rejects an empty token. */
	if (text == NULL || length == 0U)
		return 0;

	/* Checks every byte against tchar. */
	for (index = 0U; index < length; index++) {
		ok = http_is_tchar((unsigned char)text[index]);
		if (ok == 0)
			return 0;
	}

	/* Succeeded: valid HTTP token. */
	return 1;
}

/* Reports whether text contains control characters, DEL or disallowed spaces. */
static int
http_has_controls(
	const char *text,
	int allow_space)
{
	const unsigned char *cursor;

	/* Scans every byte for controls, DEL, or forbidden spaces. */
	for (cursor = (const unsigned char *)text; *cursor != '\0'; cursor++) {
		if (*cursor < 0x20U || *cursor == 0x7fU)
			return 1;
		if (allow_space == 0 && *cursor == ' ')
			return 1;
	}

	/* Succeeded: no disallowed byte was found. */
	return 0;
}

/* Reports whether host is a literal IPv4 or IPv6 address (1) or a DNS name (0). */
static int
http_host_is_ip(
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

/* Parses a decimal TCP port in 1..65535 without sign or leading/trailing whitespace. */
static int
http_parse_port(
	const char *text,
	size_t length,
	unsigned *out_port)
{
	size_t index;
	unsigned value;
	unsigned digit;

	/* Rejects empty or excessively long port strings. */
	if (length == 0U || length > 5U)
		return EINVAL;

	/* Accumulates decimal digits and validates the 1..65535 range. */
	value = 0U;
	for (index = 0U; index < length; index++) {
		if (text[index] < '0' || text[index] > '9')
			return EINVAL;
		digit = (unsigned)(text[index] - '0');
		value = value * 10U + digit;
	}
	if (value == 0U || value > 65535U)
		return EINVAL;

	/* Succeeded: valid TCP port number. */
	*out_port = value;
	return 0;
}

/* Parses and validates an https:// URL into host, port and request target. */
static int
http_parse_url(
	const char *url,
	struct http_url *out,
	int limit_error,
	int syntax_error)
{
	unsigned char addr[16];
	size_t len;
	size_t index;
	size_t auth_start;
	size_t auth_end;
	size_t host_len;
	size_t close_bracket;
	size_t colon;
	unsigned char ch;
	int matched;
	int parsed;
	int error;

	/* Refuses missing or empty URLs and enforces the 16 KiB URL cap. */
	if (url == NULL || out == NULL)
		return syntax_error;
	len = strlen(url);
	if (len == 0U)
		return syntax_error;
	if (len > OL_HTTP_URL_MAX)
		return limit_error;

	/* Rejects whitespace, control characters, non-ASCII bytes and fragments. */
	for (index = 0U; index < len; index++) {
		if ((unsigned char)url[index] <= 0x20U || (unsigned char)url[index] >= 0x7fU)
			return syntax_error;
		if (url[index] == '#')
			return syntax_error;
	}

	/* Requires the https:// scheme exclusively. */
	if (len < 8U)
		return syntax_error;
	matched = http_ascii_equal_ci(url, 8U, "https://");
	if (matched == 0)
		return syntax_error;

	/* Finds the end of the authority component and refuses userinfo or backslashes. */
	auth_start = 8U;
	auth_end = auth_start;
	while (auth_end < len && url[auth_end] != '/' && url[auth_end] != '?') {
		if (url[auth_end] == '@' || url[auth_end] == '\\')
			return syntax_error;
		auth_end++;
	}
	if (auth_end == auth_start)
		return syntax_error;

	/* Parses either a bracketed IPv6 literal or a DNS/IPv4 host and optional port. */
	memset(out, 0, sizeof(*out));
	out->port = 443U;
	if (url[auth_start] == '[') {
		close_bracket = auth_start + 1U;
		while (close_bracket < auth_end && url[close_bracket] != ']')
			close_bracket++;
		if (close_bracket >= auth_end)
			return syntax_error;
		host_len = close_bracket - (auth_start + 1U);
		if (host_len == 0U || host_len >= sizeof(out->host))
			return syntax_error;
		memcpy(out->host, url + auth_start + 1U, host_len);
		out->host[host_len] = '\0';
		parsed = inet_pton(AF_INET6, out->host, addr);
		if (parsed != 1)
			return syntax_error;
		out->is_ipv6 = 1;
		if (close_bracket + 1U < auth_end) {
			if (url[close_bracket + 1U] != ':')
				return syntax_error;
			error = http_parse_port(url + close_bracket + 2U,
						auth_end - (close_bracket + 2U),
						&out->port);
			if (error != 0)
				return syntax_error;
		}
	} else {
		colon = auth_start;
		while (colon < auth_end && url[colon] != ':')
			colon++;
		host_len = colon - auth_start;
		if (host_len == 0U || host_len >= sizeof(out->host))
			return syntax_error;
		if (url[auth_start] == '.')
			return syntax_error;
		for (index = 0U; index < host_len; index++) {
			ch = (unsigned char)url[auth_start + index];
			if (!((ch >= '0' && ch <= '9') ||
			      (ch >= 'A' && ch <= 'Z') ||
			      (ch >= 'a' && ch <= 'z') ||
			      ch == '-' || ch == '.'))
				return syntax_error;
			if (ch == '.' && index > 0U && url[auth_start + index - 1U] == '.')
				return syntax_error;
			out->host[index] = (char)ch;
		}
		out->host[host_len] = '\0';
		if (colon < auth_end) {
			error = http_parse_port(url + colon + 1U,
						auth_end - (colon + 1U),
						&out->port);
			if (error != 0)
				return syntax_error;
		}
	}

	/* Records the request target slice starting at '/' or normalizing "?query" and empty paths. */
	if (auth_end == len) {
		out->target = "/";
		out->target_len = 1U;
		out->need_slash = 0;
	} else if (url[auth_end] == '/') {
		out->target = url + auth_end;
		out->target_len = len - auth_end;
		out->need_slash = 0;
	} else {
		out->target = url + auth_end;
		out->target_len = len - auth_end;
		out->need_slash = 1;
	}

	/* Succeeded: URL components parsed and validated. */
	return 0;
}

/* Parses one allowlist entry ("host", ".suffix", "host:port" or "[ipv6]:port"). */
static int
http_parse_host_pattern(
	const char *pattern,
	char host_out[256],
	unsigned *port_out)
{
	unsigned char addr[16];
	size_t len;
	size_t close_bracket;
	size_t colon;
	size_t host_len;
	size_t index;
	int parsed;
	int error;

	/* Rejects empty patterns or patterns containing control chars or spaces. */
	len = strlen(pattern);
	if (len == 0U)
		return EINVAL;
	for (index = 0U; index < len; index++) {
		if ((unsigned char)pattern[index] <= 0x20U || (unsigned char)pattern[index] >= 0x7fU)
			return EINVAL;
	}

	/* Defaults the port to 443 unless explicitly specified. */
	*port_out = 443U;
	if (pattern[0] == '[') {
		close_bracket = 1U;
		while (close_bracket < len && pattern[close_bracket] != ']')
			close_bracket++;
		if (close_bracket >= len)
			return EINVAL;
		host_len = close_bracket - 1U;
		if (host_len == 0U || host_len >= 256U)
			return EINVAL;
		memcpy(host_out, pattern + 1U, host_len);
		host_out[host_len] = '\0';
		parsed = inet_pton(AF_INET6, host_out, addr);
		if (parsed != 1)
			return EINVAL;
		if (close_bracket + 1U < len) {
			if (pattern[close_bracket + 1U] != ':')
				return EINVAL;
			error = http_parse_port(pattern + close_bracket + 2U,
						len - (close_bracket + 2U),
						port_out);
			if (error != 0)
				return EINVAL;
		}
		return 0;
	}

	/* Splits optional ":port" from a DNS name, suffix pattern or IPv4 address. */
	colon = 0U;
	while (colon < len && pattern[colon] != ':')
		colon++;
	host_len = colon;
	if (host_len == 0U || host_len >= 256U)
		return EINVAL;
	memcpy(host_out, pattern, host_len);
	host_out[host_len] = '\0';
	if (colon < len) {
		error = http_parse_port(pattern + colon + 1U, len - (colon + 1U), port_out);
		if (error != 0)
			return EINVAL;
	}

	/* Succeeded: allowlist pattern parsed. */
	return 0;
}

/* Reports whether method is one of the 7 permitted HTTP methods (HEAD is rejected). */
static int
http_method_allowed(
	const char *method)
{
	int cmp;

	/* Accepts only GET, POST, PUT, PATCH, DELETE, PROPFIND and REPORT. */
	if (method == NULL)
		return 0;
	cmp = strcmp(method, "GET");
	if (cmp == 0)
		return 1;
	cmp = strcmp(method, "POST");
	if (cmp == 0)
		return 1;
	cmp = strcmp(method, "PUT");
	if (cmp == 0)
		return 1;
	cmp = strcmp(method, "PATCH");
	if (cmp == 0)
		return 1;
	cmp = strcmp(method, "DELETE");
	if (cmp == 0)
		return 1;
	cmp = strcmp(method, "PROPFIND");
	if (cmp == 0)
		return 1;
	cmp = strcmp(method, "REPORT");
	if (cmp == 0)
		return 1;

	/* Rejects every other method including HEAD. */
	return 0;
}

/* Reports whether method may reuse a pooled idle connection and retry once on silent disconnect. */
static int
http_method_reusable(
	const char *method)
{
	int cmp;

	/* Only read-only idempotent methods reuse pooled connections. */
	cmp = strcmp(method, "GET");
	if (cmp == 0)
		return 1;
	cmp = strcmp(method, "PROPFIND");
	if (cmp == 0)
		return 1;
	cmp = strcmp(method, "REPORT");
	if (cmp == 0)
		return 1;

	/* Non-idempotent or mutating methods always use a fresh connection. */
	return 0;
}

/* Reports whether a caller-supplied header name is managed exclusively by ol_http. */
static int
http_header_forbidden(
	const char *name,
	size_t length)
{
	int matched;

	/* Rejects headers whose values ol_http generates or enforces itself. */
	matched = http_ascii_equal_ci(name, length, "Host");
	if (matched != 0)
		return 1;
	matched = http_ascii_equal_ci(name, length, "Content-Length");
	if (matched != 0)
		return 1;
	matched = http_ascii_equal_ci(name, length, "Connection");
	if (matched != 0)
		return 1;
	matched = http_ascii_equal_ci(name, length, "Authorization");
	if (matched != 0)
		return 1;
	matched = http_ascii_equal_ci(name, length, "Accept-Encoding");
	if (matched != 0)
		return 1;
	matched = http_ascii_equal_ci(name, length, "Range");
	if (matched != 0)
		return 1;
	matched = http_ascii_equal_ci(name, length, "If-Range");
	if (matched != 0)
		return 1;

	/* Succeeded: header is permitted in request->headers. */
	return 0;
}

/* Validates every field of request before opening any socket; 0, EINVAL or EMSGSIZE. */
static int
http_validate_request(
	const struct ol_request *request,
	struct http_url *url_out)
{
	size_t index;
	size_t name_len;
	const char *colon;
	int ok;
	int bad;
	int forbidden;
	int allowed;
	int error;

	/* Validates the HTTP method. */
	ok = http_method_allowed(request->method);
	if (ok == 0)
		return EINVAL;

	/* Parses and strictly validates the https:// URL and its 16 KiB limit. */
	error = http_parse_url(request->url, url_out, EMSGSIZE, EINVAL);
	if (error != 0)
		return error;

	/* Validates authentication settings and enforces the host allowlist whenever auth != NONE. */
	if (request->auth == OL_AUTH_BEARER) {
		if (request->secret == NULL || request->secret[0] == '\0')
			return EINVAL;
		bad = http_has_controls(request->secret, 0);
		if (bad != 0)
			return EINVAL;
		allowed = ol_http_host_allowed(request->url, request->hosts, request->host_count);
		if (allowed == 0)
			return EINVAL;
	} else if (request->auth == OL_AUTH_BASIC) {
		if (request->user == NULL || request->secret == NULL)
			return EINVAL;
		bad = http_has_controls(request->user, 1);
		colon = strchr(request->user, ':');
		if (bad != 0 || colon != NULL)
			return EINVAL;
		bad = http_has_controls(request->secret, 1);
		if (bad != 0)
			return EINVAL;
		allowed = ol_http_host_allowed(request->url, request->hosts, request->host_count);
		if (allowed == 0)
			return EINVAL;
	} else if (request->auth != OL_AUTH_NONE) {
		return EINVAL;
	}

	/* Validates custom header count, token names, control-free values and forbidden names. */
	if (request->header_count > OL_HTTP_REQ_HEADERS_MAX)
		return EMSGSIZE;
	if (request->header_count > 0U && request->headers == NULL)
		return EINVAL;
	for (index = 0U; index < request->header_count; index++) {
		if (request->headers[index].name == NULL || request->headers[index].value == NULL)
			return EINVAL;
		name_len = strlen(request->headers[index].name);
		ok = http_is_valid_token(request->headers[index].name, name_len);
		if (ok == 0)
			return EINVAL;
		bad = http_has_controls(request->headers[index].value, 1);
		if (bad != 0)
			return EINVAL;
		forbidden = http_header_forbidden(request->headers[index].name, name_len);
		if (forbidden != 0)
			return EINVAL;
	}

	/* Validates body source consistency: memory body and body_file are mutually exclusive. */
	if (request->body == NULL && request->body_length > 0U)
		return EINVAL;
	if (request->body_file < -1)
		return EINVAL;
	if (request->body_file >= 0 && (request->body != NULL || request->body_length > 0U))
		return EINVAL;
	if (request->body_file >= 0) {
		if (request->body_offset < 0 || request->body_file_length < 0)
			return EINVAL;
		if (request->body_offset > INT64_MAX - request->body_file_length)
			return EINVAL;
	}

	/* Validates output sink parameters and memory body ceiling. */
	if (request->output < -1)
		return EINVAL;
	if (request->output >= 0) {
		if (request->output_offset < 0)
			return EINVAL;
	} else {
		if (request->output_max > OL_HTTP_BODY_MAX)
			return EINVAL;
	}

	/* Validates Range, If-Range and total timeout bounds. */
	if (request->range_start < -1 || request->range_end < -1)
		return EINVAL;
	if (request->range_start == -1 && request->range_end != -1)
		return EINVAL;
	if (request->range_start >= 0 && request->range_end >= 0 &&
	    request->range_end < request->range_start)
		return EINVAL;
	if (request->if_range != NULL) {
		bad = http_has_controls(request->if_range, 1);
		if (bad != 0)
			return EINVAL;
	}
	if (request->total_ms < 0)
		return EINVAL;

	/* Succeeded: request is well-formed. */
	return 0;
}

/* Appends len bytes from src into buf[0..cap), failing with EMSGSIZE when out of room. */
static int
http_append_bytes(
	unsigned char *buf,
	size_t cap,
	size_t *pos,
	const void *src,
	size_t len)
{
	/* Checks capacity before copying to prevent overflow. */
	if (len > cap - *pos)
		return EMSGSIZE;
	if (len > 0U)
		memcpy(buf + *pos, src, len);
	*pos += len;

	/* Succeeded: bytes appended. */
	return 0;
}

/* Appends a NUL-terminated ASCII string into buf[0..cap), failing with EMSGSIZE on overflow. */
static int
http_append_text(
	unsigned char *buf,
	size_t cap,
	size_t *pos,
	const char *text)
{
	size_t len;
	int error;

	/* Delegates to http_append_bytes. */
	len = strlen(text);
	error = http_append_bytes(buf, cap, pos, text, len);
	if (error != 0)
		return error;

	/* Succeeded: string appended. */
	return 0;
}

/* Formats "Basic <base64(user:secret)>" into a newly allocated buffer; wipes raw credentials. */
static int
http_encode_basic_auth(
	const char *user,
	const char *secret,
	char **out_header,
	size_t *out_len)
{
	static const char table[65] =
		"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	unsigned char *plain;
	char *encoded;
	size_t user_len;
	size_t secret_len;
	size_t plain_len;
	size_t b64_len;
	size_t total_len;
	size_t src_index;
	size_t dst_index;
	unsigned triple;

	/* Computes raw "user:secret" length and bounds it within the 64 KiB header cap. */
	user_len = strlen(user);
	secret_len = strlen(secret);
	if (user_len > OL_HTTP_REQ_HEAD_MAX || secret_len > OL_HTTP_REQ_HEAD_MAX)
		return EMSGSIZE;
	plain_len = user_len + 1U + secret_len;
	b64_len = ((plain_len + 2U) / 3U) * 4U;
	if (b64_len + 6U > OL_HTTP_REQ_HEAD_MAX)
		return EMSGSIZE;

	/* Assembles "user:secret" in a temporary buffer wiped immediately after encoding. */
	plain = malloc(plain_len);
	if (plain == NULL)
		return ENOMEM;
	if (user_len > 0U)
		memcpy(plain, user, user_len);
	plain[user_len] = ':';
	if (secret_len > 0U)
		memcpy(plain + user_len + 1U, secret, secret_len);

	/* Allocates "Basic " + base64 output + NUL. */
	total_len = 6U + b64_len;
	encoded = malloc(total_len + 1U);
	if (encoded == NULL) {
		OPENSSL_cleanse(plain, plain_len);
		free(plain);
		return ENOMEM;
	}
	memcpy(encoded, "Basic ", 6U);

	/* Encodes 3-byte input groups into 4 Base64 characters. */
	src_index = 0U;
	dst_index = 6U;
	while (src_index < plain_len) {
		triple = (unsigned)plain[src_index] << 16U;
		if (src_index + 1U < plain_len)
			triple |= (unsigned)plain[src_index + 1U] << 8U;
		if (src_index + 2U < plain_len)
			triple |= (unsigned)plain[src_index + 2U];
		encoded[dst_index] = table[(triple >> 18U) & 0x3fU];
		encoded[dst_index + 1U] = table[(triple >> 12U) & 0x3fU];
		if (src_index + 1U < plain_len)
			encoded[dst_index + 2U] = table[(triple >> 6U) & 0x3fU];
		else
			encoded[dst_index + 2U] = '=';
		if (src_index + 2U < plain_len)
			encoded[dst_index + 3U] = table[triple & 0x3fU];
		else
			encoded[dst_index + 3U] = '=';
		src_index += 3U;
		dst_index += 4U;
	}
	encoded[total_len] = '\0';

	/* Wipes the unencoded credentials before returning the encoded header value. */
	OPENSSL_cleanse(plain, plain_len);
	free(plain);
	*out_header = encoded;
	*out_len = total_len;

	/* Succeeded: caller owns *out_header and wipes it after copying. */
	return 0;
}

/* Builds the formatted HTTP/1.1 request head up to "\r\n\r\n" within 64 KiB. */
static int
http_build_request_head(
	const struct ol_request *request,
	const struct http_url *url,
	int send_auth,
	uint64_t body_len,
	int emit_length,
	unsigned char **out_buf,
	size_t *out_len)
{
	char host_header[300];
	char line_scratch[128];
	unsigned char *buf;
	char *basic_val;
	size_t basic_len;
	size_t pos;
	size_t index;
	int written;
	int error;

	/* Formats the Host header value, bracketing IPv6 literals and omitting port 443. */
	if (url->port == 443U) {
		if (url->is_ipv6 != 0)
			written = snprintf(host_header, sizeof(host_header), "[%s]", url->host);
		else
			written = snprintf(host_header, sizeof(host_header), "%s", url->host);
	} else {
		if (url->is_ipv6 != 0)
			written = snprintf(host_header, sizeof(host_header), "[%s]:%u", url->host, url->port);
		else
			written = snprintf(host_header, sizeof(host_header), "%s:%u", url->host, url->port);
	}
	if (written < 0 || (size_t)written >= sizeof(host_header))
		return EINVAL;

	/* Allocates the 64 KiB request header staging buffer. */
	buf = malloc(OL_HTTP_REQ_HEAD_MAX);
	if (buf == NULL)
		return ENOMEM;
	pos = 0U;
	basic_val = NULL;
	basic_len = 0U;

	/* Emits the HTTP/1.1 request line. */
	error = http_append_text(buf, OL_HTTP_REQ_HEAD_MAX, &pos, request->method);
	if (error != 0)
		goto fail;
	error = http_append_bytes(buf, OL_HTTP_REQ_HEAD_MAX, &pos, " ", 1U);
	if (error != 0)
		goto fail;
	if (url->need_slash != 0) {
		error = http_append_bytes(buf, OL_HTTP_REQ_HEAD_MAX, &pos, "/", 1U);
		if (error != 0)
			goto fail;
	}
	error = http_append_bytes(buf, OL_HTTP_REQ_HEAD_MAX, &pos, url->target, url->target_len);
	if (error != 0)
		goto fail;
	error = http_append_text(buf, OL_HTTP_REQ_HEAD_MAX, &pos, " HTTP/1.1\r\n");
	if (error != 0)
		goto fail;

	/* Emits Host and Accept-Encoding: identity. */
	error = http_append_text(buf, OL_HTTP_REQ_HEAD_MAX, &pos, "Host: ");
	if (error != 0)
		goto fail;
	error = http_append_text(buf, OL_HTTP_REQ_HEAD_MAX, &pos, host_header);
	if (error != 0)
		goto fail;
	error = http_append_text(buf, OL_HTTP_REQ_HEAD_MAX, &pos, "\r\nAccept-Encoding: identity\r\n");
	if (error != 0)
		goto fail;

	/* Emits Authorization when allowed for this destination. */
	if (send_auth != 0 && request->auth == OL_AUTH_BEARER) {
		error = http_append_text(buf, OL_HTTP_REQ_HEAD_MAX, &pos, "Authorization: Bearer ");
		if (error != 0)
			goto fail;
		error = http_append_text(buf, OL_HTTP_REQ_HEAD_MAX, &pos, request->secret);
		if (error != 0)
			goto fail;
		error = http_append_bytes(buf, OL_HTTP_REQ_HEAD_MAX, &pos, "\r\n", 2U);
		if (error != 0)
			goto fail;
	} else if (send_auth != 0 && request->auth == OL_AUTH_BASIC) {
		error = http_encode_basic_auth(request->user, request->secret, &basic_val, &basic_len);
		if (error != 0)
			goto fail;
		error = http_append_text(buf, OL_HTTP_REQ_HEAD_MAX, &pos, "Authorization: ");
		if (error != 0)
			goto fail;
		error = http_append_bytes(buf, OL_HTTP_REQ_HEAD_MAX, &pos, basic_val, basic_len);
		OPENSSL_cleanse(basic_val, basic_len + 1U);
		free(basic_val);
		basic_val = NULL;
		basic_len = 0U;
		if (error != 0)
			goto fail;
		error = http_append_bytes(buf, OL_HTTP_REQ_HEAD_MAX, &pos, "\r\n", 2U);
		if (error != 0)
			goto fail;
	}

	/* Emits Range and optional If-Range when requested. */
	if (request->range_start >= 0) {
		if (request->range_end >= 0) {
			written = snprintf(line_scratch, sizeof(line_scratch),
					   "Range: bytes=%lld-%lld\r\n",
					   (long long)request->range_start,
					   (long long)request->range_end);
		} else {
			written = snprintf(line_scratch, sizeof(line_scratch),
					   "Range: bytes=%lld-\r\n",
					   (long long)request->range_start);
		}
		if (written < 0 || (size_t)written >= sizeof(line_scratch)) {
			error = EINVAL;
			goto fail;
		}
		error = http_append_bytes(buf, OL_HTTP_REQ_HEAD_MAX, &pos, line_scratch, (size_t)written);
		if (error != 0)
			goto fail;
		if (request->if_range != NULL && request->if_range[0] != '\0') {
			error = http_append_text(buf, OL_HTTP_REQ_HEAD_MAX, &pos, "If-Range: ");
			if (error != 0)
				goto fail;
			error = http_append_text(buf, OL_HTTP_REQ_HEAD_MAX, &pos, request->if_range);
			if (error != 0)
				goto fail;
			error = http_append_bytes(buf, OL_HTTP_REQ_HEAD_MAX, &pos, "\r\n", 2U);
			if (error != 0)
				goto fail;
		}
	}

	/* Emits every caller-supplied custom header. */
	for (index = 0U; index < request->header_count; index++) {
		error = http_append_text(buf, OL_HTTP_REQ_HEAD_MAX, &pos, request->headers[index].name);
		if (error != 0)
			goto fail;
		error = http_append_bytes(buf, OL_HTTP_REQ_HEAD_MAX, &pos, ": ", 2U);
		if (error != 0)
			goto fail;
		error = http_append_text(buf, OL_HTTP_REQ_HEAD_MAX, &pos, request->headers[index].value);
		if (error != 0)
			goto fail;
		error = http_append_bytes(buf, OL_HTTP_REQ_HEAD_MAX, &pos, "\r\n", 2U);
		if (error != 0)
			goto fail;
	}

	/* Emits Content-Length when sending a body or an empty write method. */
	if (emit_length != 0) {
		written = snprintf(line_scratch, sizeof(line_scratch),
				   "Content-Length: %llu\r\n",
				   (unsigned long long)body_len);
		if (written < 0 || (size_t)written >= sizeof(line_scratch)) {
			error = EINVAL;
			goto fail;
		}
		error = http_append_bytes(buf, OL_HTTP_REQ_HEAD_MAX, &pos, line_scratch, (size_t)written);
		if (error != 0)
			goto fail;
	}

	/* Terminates the header block with the blank CRLF line. */
	error = http_append_bytes(buf, OL_HTTP_REQ_HEAD_MAX, &pos, "\r\n", 2U);
	if (error != 0)
		goto fail;

	/* Succeeded: caller owns *out_buf and wipes it before freeing. */
	*out_buf = buf;
	*out_len = pos;
	return 0;

fail:
	/* Wipes any partially formatted credentials and headers on failure. */
	if (basic_val != NULL) {
		OPENSSL_cleanse(basic_val, basic_len + 1U);
		free(basic_val);
	}
	OPENSSL_cleanse(buf, OL_HTTP_REQ_HEAD_MAX);
	free(buf);
	return error;
}

/* Returns the earlier of idle_deadline and total_deadline (when total_deadline > 0). */
static int64_t
http_effective_deadline(
	int64_t idle_deadline,
	int64_t total_deadline)
{
	/* Picks total_deadline when it expires earlier than the idle window. */
	if (total_deadline > 0 && total_deadline < idle_deadline)
		return total_deadline;

	/* Succeeded: idle deadline governs this step. */
	return idle_deadline;
}

/* Closes every pooled connection that has stayed idle for 60 seconds or longer. */
static void
http_pool_prune(
	struct ol_http *http,
	int64_t now)
{
	size_t index;

	/* Scans all slots and drops entries past OL_HTTP_POOL_IDLE_MS. */
	for (index = 0U; index < OL_HTTP_POOL_MAX; index++) {
		if (http->pool[index].in_use == 0)
			continue;
		if (now - http->pool[index].stored_at >= OL_HTTP_POOL_IDLE_MS) {
			ol_tls_close(http->pool[index].tls);
			http->pool[index].tls = NULL;
			http->pool[index].in_use = 0;
		}
	}
}

/* Removes and returns an idle pooled connection for host:port, or NULL if none is healthy. */
static struct ol_tls *
http_pool_take(
	struct ol_http *http,
	const char *host,
	unsigned port,
	int64_t now)
{
	struct ol_tls *tls;
	size_t host_len;
	size_t index;
	int matched;
	int idle;

	/* Drops expired connections before searching. */
	http_pool_prune(http, now);
	host_len = strlen(host);

	/* Finds the single slot for host:port and verifies it is still open and idle. */
	for (index = 0U; index < OL_HTTP_POOL_MAX; index++) {
		if (http->pool[index].in_use == 0)
			continue;
		if (http->pool[index].port != port)
			continue;
		matched = http_ascii_equal_ci(host, host_len, http->pool[index].host);
		if (matched == 0)
			continue;
		tls = http->pool[index].tls;
		http->pool[index].tls = NULL;
		http->pool[index].in_use = 0;
		idle = ol_tls_idle(tls);
		if (idle != 0)
			return tls;
		ol_tls_close(tls);
		return NULL;
	}

	/* Reports that no idle connection for host:port is cached. */
	return NULL;
}

/* Places a clean idle connection into http's pool (1 per host:port, 8 total, oldest evicted). */
static void
http_pool_put(
	struct ol_http *http,
	const char *host,
	unsigned port,
	struct ol_tls *tls,
	int64_t now)
{
	size_t host_len;
	size_t index;
	size_t target;
	uint64_t oldest_seq;
	int idle;
	int matched;

	/* Detaches any per-request cancellation token before pooling or closing. */
	ol_tls_set_cancel(tls, NULL);
	idle = ol_tls_idle(tls);
	if (idle == 0) {
		ol_tls_close(tls);
		return;
	}

	/* Prunes expired entries before choosing a slot. */
	http_pool_prune(http, now);
	host_len = strlen(host);
	if (host_len >= sizeof(http->pool[0].host)) {
		ol_tls_close(tls);
		return;
	}

	/* Replaces an existing slot for the same host:port, or claims a free slot. */
	target = OL_HTTP_POOL_MAX;
	for (index = 0U; index < OL_HTTP_POOL_MAX; index++) {
		if (http->pool[index].in_use == 0) {
			if (target == OL_HTTP_POOL_MAX)
				target = index;
			continue;
		}
		if (http->pool[index].port == port) {
			matched = http_ascii_equal_ci(host, host_len, http->pool[index].host);
			if (matched != 0) {
				ol_tls_close(http->pool[index].tls);
				http->pool[index].tls = NULL;
				http->pool[index].in_use = 0;
				target = index;
				break;
			}
		}
	}

	/* Evicts the oldest pooled connection when all 8 slots are occupied. */
	if (target == OL_HTTP_POOL_MAX) {
		oldest_seq = UINT64_MAX;
		for (index = 0U; index < OL_HTTP_POOL_MAX; index++) {
			if (http->pool[index].seq <= oldest_seq) {
				oldest_seq = http->pool[index].seq;
				target = index;
			}
		}
		ol_tls_close(http->pool[target].tls);
		http->pool[target].tls = NULL;
		http->pool[target].in_use = 0;
	}

	/* Records the pooled connection metadata. */
	http->pool_seq++;
	http->pool[target].in_use = 1;
	memcpy(http->pool[target].host, host, host_len + 1U);
	http->pool[target].port = port;
	http->pool[target].tls = tls;
	http->pool[target].stored_at = now;
	http->pool[target].seq = http->pool_seq;
}

/* Reads exactly length bytes from fd at offset using pread; EIO if the file ends early. */
static int
http_pread_exact(
	int fd,
	int64_t offset,
	unsigned char *buf,
	size_t length)
{
	size_t done;
	ssize_t got;

	/* Loops across EINTR and short reads until all length bytes are read. */
	done = 0U;
	while (done < length) {
		got = pread(fd, buf + done, length - done, (off_t)(offset + (int64_t)done));
		if (got > 0) {
			done += (size_t)got;
			continue;
		}
		if (got == 0)
			return EIO;
		if (errno == EINTR)
			continue;
		return errno;
	}

	/* Succeeded: exact byte range read from file. */
	return 0;
}

/* Writes all length bytes to fd at offset using pwrite; returns errno on failure. */
static int
http_pwrite_all(
	int fd,
	int64_t offset,
	const unsigned char *buf,
	size_t length)
{
	size_t done;
	ssize_t put;

	/* Loops across EINTR and partial writes until every byte is written. */
	done = 0U;
	while (done < length) {
		put = pwrite(fd, buf + done, length - done, (off_t)(offset + (int64_t)done));
		if (put > 0) {
			done += (size_t)put;
			continue;
		}
		if (put == 0)
			return EIO;
		if (errno == EINTR)
			continue;
		return errno;
	}

	/* Succeeded: all bytes written to output descriptor. */
	return 0;
}

/* Sends the request head together with the first body chunk and streams any remaining body. */
static int
http_send_request(
	struct ol_tls *tls,
	const struct ol_request *request,
	const unsigned char *head_buf,
	size_t head_len,
	int64_t total_deadline,
	int64_t *idle_deadline,
	int *sent_flag)
{
	unsigned char *send_buf;
	unsigned char *file_buf;
	size_t first_body;
	size_t send_len;
	size_t chunk_len;
	uint64_t total_body;
	uint64_t uploaded;
	int64_t deadline;
	int report_upload;
	int error;

	/* Determines whether upload progress callbacks should fire for this request. */
	send_buf = NULL;
	send_len = 0U;
	file_buf = NULL;
	report_upload = 0;
	if (request->progress != NULL && request->body_file >= 0)
		report_upload = 1;

	/* Handles file-backed upload streaming in 64 KiB pread chunks. */
	if (request->body_file >= 0) {
		total_body = (uint64_t)request->body_file_length;
		first_body = HTTP_IO_CHUNK;
		if (total_body < (uint64_t)first_body)
			first_body = (size_t)total_body;
		send_len = head_len + first_body;
		send_buf = malloc(send_len);
		if (send_buf == NULL)
			return ENOMEM;
		memcpy(send_buf, head_buf, head_len);
		if (first_body > 0U) {
			error = http_pread_exact(request->body_file,
						 request->body_offset,
						 send_buf + head_len,
						 first_body);
			if (error != 0)
				goto done;
		}

		/* Marks sent immediately before the first SSL_write leaves the client. */
		*sent_flag = 1;
		*idle_deadline = ol_clock_ms() + OL_HTTP_IDLE_MS;
		deadline = http_effective_deadline(*idle_deadline, total_deadline);
		error = ol_tls_write(tls, send_buf, send_len, deadline);
		OPENSSL_cleanse(send_buf, send_len);
		free(send_buf);
		send_buf = NULL;
		send_len = 0U;
		if (error != 0)
			goto done;

		uploaded = (uint64_t)first_body;
		if (report_upload != 0 && uploaded > 0U)
			request->progress(request->context, uploaded, total_body);
		if (uploaded < total_body) {
			file_buf = malloc(HTTP_IO_CHUNK);
			if (file_buf == NULL) {
				error = ENOMEM;
				goto done;
			}
		}

		/* Streams remaining file bytes via pread in 64 KiB pieces. */
		while (uploaded < total_body) {
			chunk_len = HTTP_IO_CHUNK;
			if (total_body - uploaded < (uint64_t)chunk_len)
				chunk_len = (size_t)(total_body - uploaded);
			error = http_pread_exact(request->body_file,
						 request->body_offset + (int64_t)uploaded,
						 file_buf,
						 chunk_len);
			if (error != 0)
				goto done;
			*idle_deadline = ol_clock_ms() + OL_HTTP_IDLE_MS;
			deadline = http_effective_deadline(*idle_deadline, total_deadline);
			error = ol_tls_write(tls, file_buf, chunk_len, deadline);
			if (error != 0)
				goto done;
			uploaded += (uint64_t)chunk_len;
			if (report_upload != 0)
				request->progress(request->context, uploaded, total_body);
		}
		error = 0;
		goto done;
	}

	/* Handles header-only or memory-backed request bodies without splitting headers and body. */
	first_body = request->body_length;
	if (first_body > HTTP_IO_CHUNK)
		first_body = HTTP_IO_CHUNK;
	send_len = head_len + first_body;
	send_buf = malloc(send_len);
	if (send_buf == NULL)
		return ENOMEM;
	memcpy(send_buf, head_buf, head_len);
	if (first_body > 0U)
		memcpy(send_buf + head_len, request->body, first_body);

	/* Marks sent immediately before the first SSL_write leaves the client. */
	*sent_flag = 1;
	*idle_deadline = ol_clock_ms() + OL_HTTP_IDLE_MS;
	deadline = http_effective_deadline(*idle_deadline, total_deadline);
	error = ol_tls_write(tls, send_buf, send_len, deadline);
	OPENSSL_cleanse(send_buf, send_len);
	free(send_buf);
	send_buf = NULL;
	send_len = 0U;
	if (error != 0)
		goto done;

	/* Streams any remaining memory body bytes in 64 KiB pieces. */
	uploaded = (uint64_t)first_body;
	while (uploaded < (uint64_t)request->body_length) {
		chunk_len = (size_t)((uint64_t)request->body_length - uploaded);
		if (chunk_len > HTTP_IO_CHUNK)
			chunk_len = HTTP_IO_CHUNK;
		*idle_deadline = ol_clock_ms() + OL_HTTP_IDLE_MS;
		deadline = http_effective_deadline(*idle_deadline, total_deadline);
		error = ol_tls_write(tls,
				     (const unsigned char *)request->body + (size_t)uploaded,
				     chunk_len,
				     deadline);
		if (error != 0)
			goto done;
		uploaded += (uint64_t)chunk_len;
	}
	error = 0;

done:
	/* Wipes and frees temporary staging buffers before returning. */
	if (send_buf != NULL) {
		OPENSSL_cleanse(send_buf, send_len);
		free(send_buf);
	}
	if (file_buf != NULL) {
		OPENSSL_cleanse(file_buf, HTTP_IO_CHUNK);
		free(file_buf);
	}
	if (error != 0)
		return error;

	/* Succeeded: full request transmitted. */
	return 0;
}

/* Initializes the buffered TLS reader with a heap-allocated 64 KiB buffer. */
static int
http_reader_init(
	struct http_reader *reader,
	struct ol_tls *tls,
	int64_t idle_deadline,
	int64_t total_deadline)
{
	/* Allocates the 64 KiB streaming read buffer. */
	memset(reader, 0, sizeof(*reader));
	reader->buf = malloc(HTTP_IO_CHUNK);
	if (reader->buf == NULL)
		return ENOMEM;
	reader->tls = tls;
	reader->idle_deadline = idle_deadline;
	reader->total_deadline = total_deadline;
	reader->buf_cap = HTTP_IO_CHUNK;

	/* Succeeded: buffered reader is ready. */
	return 0;
}

/* Wipes and frees the buffered TLS reader's working buffer. */
static void
http_reader_destroy(
	struct http_reader *reader)
{
	/* Wipes any buffered response bytes before freeing. */
	if (reader->buf != NULL) {
		OPENSSL_cleanse(reader->buf, reader->buf_cap);
		free(reader->buf);
		reader->buf = NULL;
	}
	reader->buf_cap = 0U;
	reader->off = 0U;
	reader->avail = 0U;
}

/* Refills the reader buffer from TLS when empty, refreshing the idle timer on progress. */
static int
http_reader_refill(
	struct http_reader *reader)
{
	size_t got;
	int64_t deadline;
	int eof;
	int error;

	/* Keeps unread buffered bytes in place. */
	if (reader->off < reader->avail)
		return 0;

	/* Stops once clean TLS EOF was already observed. */
	if (reader->clean_eof != 0)
		return 0;

	/* Wipes previously consumed bytes before reading the next chunk. */
	OPENSSL_cleanse(reader->buf, reader->buf_cap);
	reader->off = 0U;
	reader->avail = 0U;
	got = 0U;
	eof = 0;
	deadline = http_effective_deadline(reader->idle_deadline, reader->total_deadline);
	error = ol_tls_read(reader->tls, reader->buf, reader->buf_cap, deadline, &got, &eof);
	if (error != 0)
		return error;

	/* Refreshes the idle timer whenever at least one byte arrives. */
	if (got > 0U) {
		reader->any_read = 1;
		reader->idle_deadline = ol_clock_ms() + OL_HTTP_IDLE_MS;
	}
	reader->avail = got;
	reader->clean_eof = eof;

	/* Succeeded: new bytes or clean EOF recorded. */
	return 0;
}

/* Reads one CRLFCRLF-terminated header block (up to 64 KiB), leaving trailing bytes in reader. */
static int
http_read_header_block(
	struct http_reader *reader,
	unsigned char *head_buf,
	size_t *out_len)
{
	size_t have;
	unsigned char byte;
	int crlf_state;
	int error;

	/* Copies bytes out of reader until the "\r\n\r\n" terminator or the 64 KiB cap. */
	have = 0U;
	crlf_state = 0;
	for (;;) {
		error = http_reader_refill(reader);
		if (error != 0)
			return error;
		if (reader->off >= reader->avail)
			return ECONNRESET;
		while (reader->off < reader->avail) {
			if (have >= OL_HTTP_RESP_HEAD_MAX)
				return EMSGSIZE;
			byte = reader->buf[reader->off];
			reader->off++;
			head_buf[have] = byte;
			have++;
			if (crlf_state == 0) {
				if (byte == '\r')
					crlf_state = 1;
			} else if (crlf_state == 1) {
				if (byte == '\n')
					crlf_state = 2;
				else if (byte == '\r')
					crlf_state = 1;
				else
					crlf_state = 0;
			} else if (crlf_state == 2) {
				if (byte == '\r')
					crlf_state = 3;
				else
					crlf_state = 0;
			} else {
				if (byte == '\n') {
					*out_len = have;
					return 0;
				}
				if (byte == '\r')
					crlf_state = 1;
				else
					crlf_state = 0;
			}
		}
	}
}

/* Parses the first CRLF-terminated status line of a header block into status code and version. */
static int
http_parse_status_line(
	const char *line,
	size_t length,
	int *out_status,
	int *out_http_10)
{
	size_t line_end;
	size_t index;
	int match11;
	int match10;
	int code;

	/* Locates the CRLF ending the status line. */
	line_end = 0U;
	while (line_end + 1U < length && !(line[line_end] == '\r' && line[line_end + 1U] == '\n'))
		line_end++;
	if (line_end + 1U >= length)
		return EPROTO;

	/* Rejects bare CR, LF, NUL or control characters in the status line. */
	for (index = 0U; index < line_end; index++) {
		if ((unsigned char)line[index] < 0x20U || (unsigned char)line[index] == 0x7fU)
			return EPROTO;
	}

	/* Requires "HTTP/1.x DDD" at minimum (12 bytes). */
	if (line_end < 12U)
		return EPROTO;
	match11 = memcmp(line, "HTTP/1.1 ", 9U);
	match10 = memcmp(line, "HTTP/1.0 ", 9U);
	if (match11 != 0 && match10 != 0)
		return EPROTO;

	/* Validates the three status digits and the separator before any reason phrase. */
	if (line[9] < '0' || line[9] > '9' ||
	    line[10] < '0' || line[10] > '9' ||
	    line[11] < '0' || line[11] > '9')
		return EPROTO;
	if (line_end > 12U && line[12] != ' ')
		return EPROTO;

	/* Computes the 3-digit status code and accepts 100..599. */
	code = (line[9] - '0') * 100 + (line[10] - '0') * 10 + (line[11] - '0');
	if (code < 100 || code > 599)
		return EPROTO;
	*out_status = code;
	if (match10 == 0)
		*out_http_10 = 1;
	else
		*out_http_10 = 0;

	/* Succeeded: status line decoded. */
	return 0;
}

/* Parses a non-empty unsigned decimal integer up to UINT64_MAX; EPROTO on bad syntax, EMSGSIZE on overflow. */
static int
http_parse_u64_decimal(
	const char *text,
	size_t length,
	uint64_t *out_value)
{
	size_t index;
	uint64_t value;
	uint64_t digit;

	/* Rejects empty strings. */
	if (length == 0U)
		return EPROTO;

	/* Accumulates digits while checking for 64-bit unsigned overflow. */
	value = 0U;
	for (index = 0U; index < length; index++) {
		if (text[index] < '0' || text[index] > '9')
			return EPROTO;
		digit = (uint64_t)(text[index] - '0');
		if (value > (UINT64_MAX - digit) / 10ULL)
			return EMSGSIZE;
		value = value * 10ULL + digit;
	}

	/* Succeeded: decimal value decoded. */
	*out_value = value;
	return 0;
}

/* Returns the number of calendar days in month (1..12) of the Gregorian year. */
static int
http_days_in_month(
	int year,
	unsigned month)
{
	static const int days[12] = {
		31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
	};
	int leap;

	/* Rejects out-of-range month numbers. */
	if (month < 1U || month > 12U)
		return 0;

	/* Adjusts February in Gregorian leap years. */
	if (month == 2U) {
		leap = 0;
		if ((year % 4 == 0 && year % 100 != 0) || year % 400 == 0)
			leap = 1;
		return 28 + leap;
	}

	/* Succeeded: standard month length. */
	return days[month - 1U];
}

/* Converts a proleptic Gregorian civil date to days since 1970-01-01. */
static int64_t
http_days_from_civil(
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
http_parse_imf_date(
	const char *text,
	size_t length,
	time_t *out_epoch)
{
	static const char *const months[12] = {
		"Jan", "Feb", "Mar", "Apr", "May", "Jun",
		"Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
	};
	int year;
	int max_day;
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

	/* Validates every digit position. */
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

	/* Validates date and time ranges against the actual month length. */
	day = (unsigned)((text[5] - '0') * 10 + (text[6] - '0'));
	year = (text[12] - '0') * 1000 + (text[13] - '0') * 100 +
	       (text[14] - '0') * 10 + (text[15] - '0');
	hour = (unsigned)((text[17] - '0') * 10 + (text[18] - '0'));
	minute = (unsigned)((text[20] - '0') * 10 + (text[21] - '0'));
	second = (unsigned)((text[23] - '0') * 10 + (text[24] - '0'));
	max_day = http_days_in_month(year, month);
	if (year < 1970 || day < 1U || (int)day > max_day ||
	    hour > 23U || minute > 59U || second > 60U)
		return EINVAL;

	/* Converts the UTC date and time to seconds since 1970-01-01. */
	days = http_days_from_civil(year, month, day);
	epoch = days * 86400 + (int64_t)hour * 3600 + (int64_t)minute * 60 + (int64_t)second;
	*out_epoch = (time_t)epoch;

	/* Succeeded: UTC timestamp parsed. */
	return 0;
}

/* Parses Retry-After (delay-seconds or IMF-fixdate), capped at 24 hours (86400 seconds). */
static int
http_parse_retry_after(
	const char *text,
	size_t length,
	uint32_t *out_seconds)
{
	size_t index;
	uint32_t seconds;
	uint32_t digit;
	int all_digits;
	time_t target;
	time_t now;
	int64_t diff;
	int error;

	/* Rejects an empty header value. */
	if (length == 0U)
		return EINVAL;

	/* Tests whether the value is an unsigned delay-seconds integer. */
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
			digit = (uint32_t)(text[index] - '0');
			if (seconds > (HTTP_RETRY_AFTER_MAX - digit) / 10U) {
				seconds = HTTP_RETRY_AFTER_MAX;
				break;
			}
			seconds = seconds * 10U + digit;
		}
		*out_seconds = seconds;
		return 0;
	}

	/* Falls back to RFC 9110 IMF-fixdate parsing. */
	error = http_parse_imf_date(text, length, &target);
	if (error != 0)
		return EINVAL;
	now = time(NULL);
	diff = (int64_t)target - (int64_t)now;
	if (diff <= 0)
		*out_seconds = 0U;
	else if (diff > (int64_t)HTTP_RETRY_AFTER_MAX)
		*out_seconds = HTTP_RETRY_AFTER_MAX;
	else
		*out_seconds = (uint32_t)diff;

	/* Succeeded: Retry-After delay computed. */
	return 0;
}

/* Extracts the lowercased media type before ';' from Content-Type. */
static void
http_parse_content_type(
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
		out[index] = (char)http_ascii_lower((unsigned char)text[index]);
	out[end] = '\0';
}

/* Copies only printable ASCII bytes (0x20..0x7e) into out[0..room), NUL-terminated. */
static void
http_copy_printable(
	const char *text,
	size_t length,
	char *out,
	size_t room)
{
	size_t index;
	size_t pos;
	unsigned char ch;

	/* Filters to printable ASCII while respecting room - 1. */
	if (room == 0U)
		return;
	pos = 0U;
	for (index = 0U; index < length && pos + 1U < room; index++) {
		ch = (unsigned char)text[index];
		if (ch >= 0x20U && ch <= 0x7eU) {
			out[pos] = (char)ch;
			pos++;
		}
	}
	out[pos] = '\0';
}

/* Copies up to room - 1 bytes of a trimmed header value into out, NUL-terminated. */
static void
http_copy_value(
	const char *text,
	size_t length,
	char *out,
	size_t room)
{
	size_t copy_len;

	/* Truncates safely to room - 1 bytes. */
	if (room == 0U)
		return;
	copy_len = length;
	if (copy_len >= room)
		copy_len = room - 1U;
	if (copy_len > 0U)
		memcpy(out, text, copy_len);
	out[copy_len] = '\0';
}

/* Appends a DAV header value into out[256], joining multiple lines with a comma and cutting at the end. */
static void
http_append_dav(
	char out[256],
	const char *text,
	size_t length)
{
	size_t cur;
	size_t room;
	size_t copy_len;

	/* Ignores empty DAV header lines. */
	if (length == 0U)
		return;
	cur = strlen(out);
	if (cur >= 255U)
		return;

	/* Inserts a comma separator between consecutive DAV header lines. */
	if (cur > 0U) {
		out[cur] = ',';
		cur++;
		out[cur] = '\0';
	}

	/* Appends as many bytes as fit before byte 255. */
	room = 255U - cur;
	copy_len = length;
	if (copy_len > room)
		copy_len = room;
	if (copy_len > 0U)
		memcpy(out + cur, text, copy_len);
	out[cur + copy_len] = '\0';
}

/* Reports whether a comma-separated Connection header value contains the token "close". */
static int
http_connection_has_close(
	const char *text,
	size_t length)
{
	size_t start;
	size_t end;
	size_t tok_start;
	size_t tok_end;
	int matched;

	/* Splits comma-delimited tokens, trims OWS and checks each against "close". */
	start = 0U;
	while (start < length) {
		end = start;
		while (end < length && text[end] != ',')
			end++;
		tok_start = start;
		while (tok_start < end && (text[tok_start] == ' ' || text[tok_start] == '\t'))
			tok_start++;
		tok_end = end;
		while (tok_end > tok_start && (text[tok_end - 1U] == ' ' || text[tok_end - 1U] == '\t'))
			tok_end--;
		if (tok_end > tok_start) {
			matched = http_ascii_equal_ci(text + tok_start, tok_end - tok_start, "close");
			if (matched != 0)
				return 1;
		}
		start = end + 1U;
	}

	/* Succeeded: "close" was not present. */
	return 0;
}

/* Parses an RFC 9110 Content-Range header (bytes range or unsatisfied total). */
static int
http_parse_content_range(
	const char *text,
	size_t length,
	int64_t *start_out,
	int64_t *end_out,
	int64_t *total_out)
{
	size_t dash;
	size_t slash;
	uint64_t first;
	uint64_t last;
	uint64_t total;
	int matched;
	int error;

	/* Requires the "bytes " unit prefix. */
	if (length < 9U)
		return EPROTO;
	matched = http_ascii_equal_ci(text, 6U, "bytes ");
	if (matched == 0)
		return EPROTO;

	/* Handles unsatisfied range form ("bytes *" followed by "/total"). */
	if (text[6] == '*') {
		if (length < 9U || text[7] != '/')
			return EPROTO;
		error = http_parse_u64_decimal(text + 8, length - 8U, &total);
		if (error != 0 || total > (uint64_t)INT64_MAX)
			return EPROTO;
		*start_out = -1;
		*end_out = -1;
		*total_out = (int64_t)total;
		return 0;
	}

	/* Locates '-' and '/' in "bytes first-last/total_or_star". */
	dash = 6U;
	while (dash < length && text[dash] != '-')
		dash++;
	if (dash == 6U || dash >= length)
		return EPROTO;
	slash = dash + 1U;
	while (slash < length && text[slash] != '/')
		slash++;
	if (slash == dash + 1U || slash + 1U >= length)
		return EPROTO;

	/* Parses first and last byte offsets and checks ordering. */
	error = http_parse_u64_decimal(text + 6, dash - 6U, &first);
	if (error != 0 || first > (uint64_t)INT64_MAX)
		return EPROTO;
	error = http_parse_u64_decimal(text + dash + 1U, slash - (dash + 1U), &last);
	if (error != 0 || last > (uint64_t)INT64_MAX)
		return EPROTO;
	if (last < first)
		return EPROTO;

	/* Parses either '*' (unknown total) or a complete decimal length > last. */
	if (slash + 2U == length && text[slash + 1U] == '*') {
		*start_out = (int64_t)first;
		*end_out = (int64_t)last;
		*total_out = -1;
		return 0;
	}
	error = http_parse_u64_decimal(text + slash + 1U, length - (slash + 1U), &total);
	if (error != 0 || total > (uint64_t)INT64_MAX)
		return EPROTO;
	if (total == 0U || last >= total)
		return EPROTO;
	*start_out = (int64_t)first;
	*end_out = (int64_t)last;
	*total_out = (int64_t)total;

	/* Succeeded: Content-Range decoded. */
	return 0;
}

/* Validates syntax and line count of an interim 1xx header block before discarding it. */
static int
http_parse_interim_block(
	const unsigned char *bytes,
	size_t length)
{
	const char *text;
	size_t pos;
	size_t line_end;
	size_t colon;
	size_t index;
	unsigned line_count;
	int first_line;
	int ok;

	/* Refuses embedded NUL bytes anywhere in the interim block. */
	for (index = 0U; index < length; index++) {
		if (bytes[index] == '\0')
			return EPROTO;
	}

	/* Walks header lines verifying syntax and the 100-line ceiling. */
	text = (const char *)bytes;
	pos = 0U;
	first_line = 1;
	line_count = 0U;
	while (pos < length) {
		line_end = pos;
		while (line_end + 1U < length && !(text[line_end] == '\r' && text[line_end + 1U] == '\n'))
			line_end++;
		if (line_end + 1U >= length)
			return EPROTO;
		for (index = pos; index < line_end; index++) {
			if (text[index] == '\r' || text[index] == '\n')
				return EPROTO;
		}
		if (first_line != 0) {
			first_line = 0;
			pos = line_end + 2U;
			continue;
		}
		if (line_end == pos)
			break;
		line_count++;
		if (line_count > OL_HTTP_RESP_LINES_MAX)
			return EMSGSIZE;
		if (text[pos] == ' ' || text[pos] == '\t')
			return EPROTO;
		colon = pos;
		while (colon < line_end && text[colon] != ':')
			colon++;
		if (colon == pos || colon >= line_end)
			return EPROTO;
		ok = http_is_valid_token(text + pos, colon - pos);
		if (ok == 0)
			return EPROTO;
		pos = line_end + 2U;
	}

	/* Succeeded: interim 1xx block is structurally valid. */
	return 0;
}

/* Parses the status line and all response headers of a final header block into meta. */
static int
http_parse_headers(
	const unsigned char *bytes,
	size_t length,
	struct http_meta *meta)
{
	const char *text;
	char *loc_copy;
	size_t pos;
	size_t line_end;
	size_t colon;
	size_t val_start;
	size_t val_end;
	size_t val_len;
	size_t loc_len;
	size_t index;
	uint64_t parsed_len;
	int64_t cr_start;
	int64_t cr_end;
	int64_t cr_total;
	unsigned line_count;
	unsigned char ch;
	int first_line;
	int ok;
	int matched;
	int differs;
	int has_close;
	int error;

	/* Resets output metadata and unset sentinels. */
	http_meta_clear(meta);
	meta->content_start = -1;
	meta->content_end = -1;
	meta->content_total = -1;

	/* Refuses embedded NUL bytes anywhere in the header block. */
	for (index = 0U; index < length; index++) {
		if (bytes[index] == '\0')
			return EPROTO;
	}

	/* Walks CRLF-terminated lines until the empty terminator line. */
	text = (const char *)bytes;
	pos = 0U;
	first_line = 1;
	line_count = 0U;
	while (pos < length) {
		line_end = pos;
		while (line_end + 1U < length && !(text[line_end] == '\r' && text[line_end + 1U] == '\n'))
			line_end++;
		if (line_end + 1U >= length)
			return EPROTO;

		/* Rejects bare CR, bare LF or control bytes (other than HTAB) inside a line. */
		for (index = pos; index < line_end; index++) {
			ch = (unsigned char)text[index];
			if (ch == '\r' || ch == '\n' || ch == 0x7fU || (ch < 0x20U && ch != '\t'))
				return EPROTO;
		}

		/* Parses the status line on the first iteration. */
		if (first_line != 0) {
			error = http_parse_status_line(text + pos,
						       length - pos,
						       &meta->status,
						       &meta->http_10);
			if (error != 0)
				return error;
			if (meta->status < 200 || meta->status > 599)
				return EPROTO;
			first_line = 0;
			pos = line_end + 2U;
			continue;
		}

		/* An empty line ends the header block. */
		if (line_end == pos)
			break;

		/* Enforces the 100-header-line cap. */
		line_count++;
		if (line_count > OL_HTTP_RESP_LINES_MAX)
			return EMSGSIZE;

		/* Rejects obsolete line folding. */
		if (text[pos] == ' ' || text[pos] == '\t')
			return EPROTO;

		/* Splits header name and value at the first colon and requires a token name. */
		colon = pos;
		while (colon < line_end && text[colon] != ':')
			colon++;
		if (colon == pos || colon >= line_end)
			return EPROTO;
		ok = http_is_valid_token(text + pos, colon - pos);
		if (ok == 0)
			return EPROTO;

		/* Trims leading and trailing optional whitespace from the value. */
		val_start = colon + 1U;
		while (val_start < line_end && (text[val_start] == ' ' || text[val_start] == '\t'))
			val_start++;
		val_end = line_end;
		while (val_end > val_start && (text[val_end - 1U] == ' ' || text[val_end - 1U] == '\t'))
			val_end--;
		val_len = val_end - val_start;

		/* Content-Length: permits identical duplicates, rejects differing values. */
		matched = http_ascii_equal_ci(text + pos, colon - pos, "Content-Length");
		if (matched != 0) {
			error = http_parse_u64_decimal(text + val_start, val_len, &parsed_len);
			if (error != 0)
				return error;
			if (meta->has_length != 0 && meta->content_length != parsed_len)
				return EPROTO;
			if (meta->has_length != 0)
				meta->length_repeated = 1;
			meta->has_length = 1;
			meta->content_length = parsed_len;
			pos = line_end + 2U;
			continue;
		}

		/* Transfer-Encoding: accepts only a single "chunked" coding. */
		matched = http_ascii_equal_ci(text + pos, colon - pos, "Transfer-Encoding");
		if (matched != 0) {
			if (meta->chunked != 0)
				return EPROTO;
			matched = http_ascii_equal_ci(text + val_start, val_len, "chunked");
			if (matched == 0)
				return EPROTO;
			meta->chunked = 1;
			pos = line_end + 2U;
			continue;
		}

		/* Connection: detects "close" token. */
		matched = http_ascii_equal_ci(text + pos, colon - pos, "Connection");
		if (matched != 0) {
			has_close = http_connection_has_close(text + val_start, val_len);
			if (has_close != 0)
				meta->conn_close = 1;
			pos = line_end + 2U;
			continue;
		}

		/* Content-Type: extracts lowercased media type without parameters. */
		matched = http_ascii_equal_ci(text + pos, colon - pos, "Content-Type");
		if (matched != 0) {
			http_parse_content_type(text + val_start, val_len, meta->type);
			pos = line_end + 2U;
			continue;
		}

		/* Retry-After: parses seconds or IMF-fixdate capped at 24 hours. */
		matched = http_ascii_equal_ci(text + pos, colon - pos, "Retry-After");
		if (matched != 0) {
			error = http_parse_retry_after(text + val_start, val_len, &meta->retry_after);
			if (error == 0)
				meta->has_retry_after = 1;
			pos = line_end + 2U;
			continue;
		}

		/* ETag: copies trimmed entity tag. */
		matched = http_ascii_equal_ci(text + pos, colon - pos, "ETag");
		if (matched != 0) {
			http_copy_value(text + val_start, val_len, meta->etag, sizeof(meta->etag));
			pos = line_end + 2U;
			continue;
		}

		/* request-id / x-request-id: keeps first printable ASCII value up to 64 bytes. */
		matched = http_ascii_equal_ci(text + pos, colon - pos, "request-id");
		if (matched == 0)
			matched = http_ascii_equal_ci(text + pos, colon - pos, "x-request-id");
		if (matched != 0) {
			if (meta->request[0] == '\0')
				http_copy_printable(text + val_start, val_len, meta->request, sizeof(meta->request));
			pos = line_end + 2U;
			continue;
		}

		/* DAV: joins multiple DAV header lines with commas, cutting cleanly at 255 bytes. */
		matched = http_ascii_equal_ci(text + pos, colon - pos, "DAV");
		if (matched != 0) {
			http_append_dav(meta->dav, text + val_start, val_len);
			pos = line_end + 2U;
			continue;
		}

		/* Range: captures reply Range header (for example 308 resumable upload offsets). */
		matched = http_ascii_equal_ci(text + pos, colon - pos, "Range");
		if (matched != 0) {
			http_copy_value(text + val_start, val_len, meta->range, sizeof(meta->range));
			pos = line_end + 2U;
			continue;
		}

		/* Content-Range: parses byte range and optional total length. */
		matched = http_ascii_equal_ci(text + pos, colon - pos, "Content-Range");
		if (matched != 0) {
			cr_start = -1;
			cr_end = -1;
			cr_total = -1;
			error = http_parse_content_range(text + val_start, val_len, &cr_start, &cr_end, &cr_total);
			if (error != 0) {
				meta->bad_content_range = 1;
			} else {
				meta->has_content_range = 1;
				meta->content_start = cr_start;
				meta->content_end = cr_end;
				meta->content_total = cr_total;
			}
			pos = line_end + 2U;
			continue;
		}

		/* Location: allocates a copy of the redirect/resource target, rejecting conflicts. */
		matched = http_ascii_equal_ci(text + pos, colon - pos, "Location");
		if (matched != 0) {
			if (meta->location != NULL) {
				loc_len = strlen(meta->location);
				if (loc_len != val_len)
					return EPROTO;
				differs = memcmp(meta->location, text + val_start, val_len);
				if (differs != 0)
					return EPROTO;
			} else if (val_len > 0U) {
				loc_copy = malloc(val_len + 1U);
				if (loc_copy == NULL)
					return ENOMEM;
				memcpy(loc_copy, text + val_start, val_len);
				loc_copy[val_len] = '\0';
				meta->location = loc_copy;
			}
			pos = line_end + 2U;
			continue;
		}

		pos = line_end + 2U;
	}

	/* Rejects conflicting Content-Length and Transfer-Encoding framing. */
	if (meta->has_length != 0 && meta->chunked != 0)
		return EPROTO;

	/* Marks HTTP/1.0 and close-delimited responses as non-reusable. */
	if (meta->http_10 != 0)
		meta->conn_close = 1;
	if (meta->has_length == 0 && meta->chunked == 0 &&
	    meta->status != 204 && meta->status != 304)
		meta->conn_close = 1;

	/* Succeeded: final header block decoded. */
	return 0;
}

/* Wipes and frees heap state held inside meta. */
static void
http_meta_clear(
	struct http_meta *meta)
{
	/* Wipes and frees any allocated Location copy. */
	if (meta->location != NULL) {
		OPENSSL_cleanse(meta->location, strlen(meta->location) + 1U);
		free(meta->location);
	}
	OPENSSL_cleanse(meta, sizeof(*meta));
}

/* Writes len response body bytes to output via pwrite or appends to memory sink. */
static int
http_sink_write(
	struct http_sink *sink,
	const unsigned char *data,
	size_t len)
{
	char *grown;
	size_t keep;
	size_t next_cap;
	size_t need;
	uint64_t avail_offset;
	int error;

	/* Ignores zero-length chunks. */
	if (len == 0U)
		return 0;

	/* Streams 2xx file bodies straight to fd with pwrite without retaining them in memory. */
	if (sink->to_file != 0) {
		if ((uint64_t)len > sink->max_bytes - sink->received)
			return EMSGSIZE;
		avail_offset = (uint64_t)(INT64_MAX - sink->offset);
		if (sink->received > avail_offset || (uint64_t)len > avail_offset - sink->received)
			return EFBIG;
		error = http_pwrite_all(sink->fd, sink->offset + (int64_t)sink->received, data, len);
		if (error != 0)
			return error;
		sink->received += (uint64_t)len;
		if (sink->progress != NULL)
			sink->progress(sink->context, sink->received, sink->total_known);
		return 0;
	}

	/* In error-discard mode (non-2xx with file output), keeps at most max_bytes and drops the rest. */
	keep = len;
	if (sink->discard_excess != 0) {
		if ((uint64_t)sink->body_len >= sink->max_bytes)
			return 0;
		if ((uint64_t)keep > sink->max_bytes - (uint64_t)sink->body_len)
			keep = (size_t)(sink->max_bytes - (uint64_t)sink->body_len);
	} else {
		if ((uint64_t)len > sink->max_bytes - (uint64_t)sink->body_len)
			return EMSGSIZE;
	}

	/* Grows the backing memory buffer while wiping any replaced allocation. */
	need = sink->body_len + keep + 1U;
	if (need > sink->body_cap) {
		next_cap = sink->body_cap;
		if (next_cap < 4096U)
			next_cap = 4096U;
		while (next_cap < need) {
			if (next_cap > ((size_t)sink->max_bytes + 1U) / 2U) {
				next_cap = (size_t)sink->max_bytes + 1U;
				break;
			}
			next_cap *= 2U;
		}
		if (next_cap < need)
			next_cap = need;
		grown = malloc(next_cap);
		if (grown == NULL)
			return ENOMEM;
		if (sink->body != NULL) {
			memcpy(grown, sink->body, sink->body_len);
			OPENSSL_cleanse(sink->body, sink->body_cap);
			free(sink->body);
		}
		sink->body = grown;
		sink->body_cap = next_cap;
	}

	/* Appends the retained bytes and notifies the progress callback when registered. */
	memcpy(sink->body + sink->body_len, data, keep);
	sink->body_len += keep;
	if (sink->progress != NULL && sink->discard_excess == 0)
		sink->progress(sink->context, (uint64_t)sink->body_len, sink->total_known);

	/* Succeeded: chunk accepted by sink. */
	return 0;
}

/* Reads one CRLF-terminated line from reader into line[0..room), mapping disconnects to EPROTO. */
static int
http_reader_read_line(
	struct http_reader *reader,
	char *line,
	size_t room,
	size_t *out_len)
{
	size_t len;
	unsigned char byte;
	int saw_cr;
	int error;

	/* Reads byte-by-byte from the buffered reader until "\r\n". */
	len = 0U;
	saw_cr = 0;
	for (;;) {
		error = http_reader_refill(reader);
		if (error == ECONNRESET) {
			reader->cut = 1;
			return EPROTO;
		}
		if (error != 0)
			return error;
		if (reader->off >= reader->avail) {
			reader->cut = 1;
			return EPROTO;
		}
		byte = reader->buf[reader->off];
		reader->off++;
		if (saw_cr != 0) {
			if (byte != '\n')
				return EPROTO;
			line[len] = '\0';
			*out_len = len;
			return 0;
		}
		if (byte == '\r') {
			saw_cr = 1;
			continue;
		}
		if (byte == '\n' || byte == '\0')
			return EPROTO;
		if (len + 1U >= room)
			return EMSGSIZE;
		line[len] = (char)byte;
		len++;
	}
}

/* Parses a hexadecimal chunk-size line ("<hex>[;ext]") checking for 64-bit overflow. */
static int
http_parse_chunk_size(
	const char *line,
	size_t length,
	uint64_t *out_size)
{
	size_t index;
	uint64_t value;
	uint64_t digit;
	int digits;
	char ch;

	/* Parses leading hex digits while guarding against uint64_t overflow. */
	value = 0U;
	digits = 0;
	index = 0U;
	while (index < length) {
		ch = line[index];
		if (ch >= '0' && ch <= '9') {
			digit = (uint64_t)(ch - '0');
		} else if (ch >= 'a' && ch <= 'f') {
			digit = (uint64_t)(ch - 'a' + 10);
		} else if (ch >= 'A' && ch <= 'F') {
			digit = (uint64_t)(ch - 'A' + 10);
		} else {
			break;
		}
		if (value > (UINT64_MAX - digit) / 16ULL)
			return EMSGSIZE;
		value = value * 16ULL + digit;
		digits = 1;
		index++;
	}

	/* Requires at least one hex digit and allows only optional OWS + ';ext'. */
	if (digits == 0)
		return EPROTO;
	while (index < length && (line[index] == ' ' || line[index] == '\t'))
		index++;
	if (index < length && line[index] != ';')
		return EPROTO;

	/* Succeeded: chunk size parsed. */
	*out_size = value;
	return 0;
}

/* Reads a fixed Content-Length response body into sink; disconnects mid-body map to EPROTO. */
static int
http_read_body_length(
	struct http_reader *reader,
	uint64_t content_length,
	struct http_sink *sink)
{
	uint64_t remaining;
	size_t take;
	int error;

	/* Compares Content-Length against output_max before writing or allocating any byte. */
	if (sink->discard_excess == 0 && content_length > sink->max_bytes)
		return EMSGSIZE;

	/* Streams buffered chunks into sink until all declared bytes arrive. */
	remaining = content_length;
	while (remaining > 0U) {
		error = http_reader_refill(reader);
		if (error == ECONNRESET) {
			reader->cut = 1;
			return EPROTO;
		}
		if (error != 0)
			return error;
		if (reader->off >= reader->avail) {
			reader->cut = 1;
			return EPROTO;
		}
		take = reader->avail - reader->off;
		if ((uint64_t)take > remaining)
			take = (size_t)remaining;
		error = http_sink_write(sink, reader->buf + reader->off, take);
		if (error != 0)
			return error;
		reader->off += take;
		remaining -= (uint64_t)take;
	}

	/* Ensures memory responses always carry a valid NUL-terminated buffer. */
	if (sink->to_file == 0) {
		if (sink->body == NULL) {
			sink->body = calloc(1U, 1U);
			if (sink->body == NULL)
				return ENOMEM;
			sink->body_cap = 1U;
		} else {
			sink->body[sink->body_len] = '\0';
		}
	}

	/* Succeeded: fixed-length body received completely. */
	return 0;
}

/* Reads a chunked response body into sink, bounding chunk sizes, decoded length and trailers. */
static int
http_read_body_chunked(
	struct http_reader *reader,
	struct http_sink *sink)
{
	char line[HTTP_CHUNK_LINE_MAX];
	unsigned char crlf[2];
	uint64_t chunk_size;
	uint64_t remaining;
	uint64_t current_total;
	size_t line_len;
	size_t take;
	size_t crlf_got;
	size_t trailer_bytes;
	unsigned trailer_lines;
	int error;

	/* Loops over chunks until the terminating 0-sized chunk arrives. */
	for (;;) {
		error = http_reader_read_line(reader, line, sizeof(line), &line_len);
		if (error != 0)
			goto done;
		error = http_parse_chunk_size(line, line_len, &chunk_size);
		if (error != 0)
			goto done;
		if (chunk_size == 0U)
			break;
		if (sink->discard_excess == 0) {
			if (sink->to_file != 0)
				current_total = sink->received;
			else
				current_total = (uint64_t)sink->body_len;
			if (chunk_size > sink->max_bytes - current_total) {
				error = EMSGSIZE;
				goto done;
			}
		}

		/* Streams chunk_size payload bytes into sink. */
		remaining = chunk_size;
		while (remaining > 0U) {
			error = http_reader_refill(reader);
			if (error == ECONNRESET) {
				reader->cut = 1;
				error = EPROTO;
				goto done;
			}
			if (error != 0)
				goto done;
			if (reader->off >= reader->avail) {
				reader->cut = 1;
				error = EPROTO;
				goto done;
			}
			take = reader->avail - reader->off;
			if ((uint64_t)take > remaining)
				take = (size_t)remaining;
			error = http_sink_write(sink, reader->buf + reader->off, take);
			if (error != 0)
				goto done;
			reader->off += take;
			remaining -= (uint64_t)take;
		}

		/* Reads and validates the mandatory trailing CRLF after the chunk payload. */
		crlf_got = 0U;
		while (crlf_got < 2U) {
			error = http_reader_refill(reader);
			if (error == ECONNRESET) {
				reader->cut = 1;
				error = EPROTO;
				goto done;
			}
			if (error != 0)
				goto done;
			if (reader->off >= reader->avail) {
				reader->cut = 1;
				error = EPROTO;
				goto done;
			}
			crlf[crlf_got] = reader->buf[reader->off];
			reader->off++;
			crlf_got++;
		}
		if (crlf[0] != '\r' || crlf[1] != '\n') {
			error = EPROTO;
			goto done;
		}
	}

	/* Reads and bounds optional trailer lines until the blank terminator line. */
	trailer_bytes = 0U;
	trailer_lines = 0U;
	for (;;) {
		error = http_reader_read_line(reader, line, sizeof(line), &line_len);
		if (error != 0)
			goto done;
		if (line_len == 0U)
			break;
		trailer_lines++;
		if (trailer_lines > OL_HTTP_RESP_LINES_MAX) {
			error = EMSGSIZE;
			goto done;
		}
		if (line_len + 2U > HTTP_TRAILER_MAX - trailer_bytes) {
			error = EMSGSIZE;
			goto done;
		}
		trailer_bytes += line_len + 2U;
	}

	/* Ensures memory responses always carry a valid NUL-terminated buffer. */
	if (sink->to_file == 0) {
		if (sink->body == NULL) {
			sink->body = calloc(1U, 1U);
			if (sink->body == NULL) {
				error = ENOMEM;
				goto done;
			}
			sink->body_cap = 1U;
		} else {
			sink->body[sink->body_len] = '\0';
		}
	}
	error = 0;

done:
	/* Wipes the chunk-line scratch buffer before returning. */
	OPENSSL_cleanse(line, sizeof(line));
	if (error != 0)
		return error;

	/* Succeeded: chunked body decoded completely. */
	return 0;
}

/* Reads a close-delimited body until clean TLS close_notify; unclean EOF fails with EPROTO. */
static int
http_read_body_eof(
	struct http_reader *reader,
	struct http_sink *sink)
{
	size_t take;
	int error;

	/* Streams chunks until clean TLS close_notify; missing close_notify maps to EPROTO. */
	for (;;) {
		error = http_reader_refill(reader);
		if (error == ECONNRESET) {
			reader->cut = 1;
			return EPROTO;
		}
		if (error != 0)
			return error;
		if (reader->off >= reader->avail)
			break;
		take = reader->avail - reader->off;
		error = http_sink_write(sink, reader->buf + reader->off, take);
		if (error != 0)
			return error;
		reader->off += take;
	}

	/* Ensures memory responses always carry a valid NUL-terminated buffer. */
	if (sink->to_file == 0) {
		if (sink->body == NULL) {
			sink->body = calloc(1U, 1U);
			if (sink->body == NULL)
				return ENOMEM;
			sink->body_cap = 1U;
		} else {
			sink->body[sink->body_len] = '\0';
		}
	}

	/* Succeeded: close-delimited body read to clean TLS close_notify. */
	return 0;
}

/* Reports whether status is one of the five redirect status codes followed for GET. */
static int
http_is_redirect_status(
	int status)
{
	/* Accepts 301, 302, 303, 307 and 308 only. */
	if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308)
		return 1;

	/* Reports a non-redirect status. */
	return 0;
}

/* Resolves a redirect Location against current into a strictly validated https:// URL. */
static int
http_resolve_redirect(
	const struct http_url *current,
	const char *location,
	char **out_url)
{
	struct http_url parsed;
	char origin[320];
	char *resolved;
	size_t loc_len;
	size_t origin_len;
	size_t total_len;
	int written;
	int matched;
	int error;

	/* Refuses empty or non-https absolute redirects and enforces the 16 KiB URL limit. */
	*out_url = NULL;
	if (location == NULL || location[0] == '\0')
		return EPROTO;
	loc_len = strlen(location);
	if (loc_len > OL_HTTP_URL_MAX)
		return EMSGSIZE;

	/* Expands origin-relative paths ("/...") against the current https:// origin; rejects "//...". */
	if (location[0] == '/') {
		if (loc_len >= 2U && location[1] == '/')
			return EPROTO;
		if (current->port == 443U) {
			if (current->is_ipv6 != 0)
				written = snprintf(origin, sizeof(origin), "https://[%s]", current->host);
			else
				written = snprintf(origin, sizeof(origin), "https://%s", current->host);
		} else {
			if (current->is_ipv6 != 0)
				written = snprintf(origin, sizeof(origin), "https://[%s]:%u", current->host, current->port);
			else
				written = snprintf(origin, sizeof(origin), "https://%s:%u", current->host, current->port);
		}
		if (written < 0 || (size_t)written >= sizeof(origin))
			return EPROTO;
		origin_len = (size_t)written;
		if (origin_len > OL_HTTP_URL_MAX - loc_len)
			return EMSGSIZE;
		total_len = origin_len + loc_len;
		resolved = malloc(total_len + 1U);
		if (resolved == NULL)
			return ENOMEM;
		memcpy(resolved, origin, origin_len);
		memcpy(resolved + origin_len, location, loc_len + 1U);
	} else {
		/* Requires absolute redirects to start with https:// (http:// and others fail with EPROTO). */
		if (loc_len < 8U)
			return EPROTO;
		matched = http_ascii_equal_ci(location, 8U, "https://");
		if (matched == 0)
			return EPROTO;
		resolved = malloc(loc_len + 1U);
		if (resolved == NULL)
			return ENOMEM;
		memcpy(resolved, location, loc_len + 1U);
	}

	/* Validates the resolved URL with the same strict rules as an initial request URL. */
	error = http_parse_url(resolved, &parsed, EMSGSIZE, EPROTO);
	if (error != 0) {
		OPENSSL_cleanse(resolved, strlen(resolved) + 1U);
		free(resolved);
		return error;
	}

	/* Succeeded: caller owns *out_url. */
	*out_url = resolved;
	return 0;
}

/* Executes one HTTP/1.1 hop with connection pooling and single retry for idempotent methods. */
static int
http_exchange_hop(
	struct ol_http *http,
	const struct ol_request *request,
	const struct http_url *url,
	int send_auth,
	int64_t total_deadline,
	int follow_redirects,
	struct http_meta *meta,
	struct http_sink *sink,
	int *sent_flag,
	int *status_out,
	int *cut_out)
{
	struct http_reader reader;
	struct ol_tls *tls;
	unsigned char *head_buf;
	unsigned char *resp_head_buf;
	size_t head_len;
	size_t resp_head_len;
	uint64_t body_total;
	uint64_t expected_range_len;
	int64_t idle_deadline;
	int64_t deadline;
	unsigned interim_count;
	int emit_length;
	int can_reuse;
	int attempt;
	int reused;
	int reader_ready;
	int status_code;
	int http_10;
	int is_2xx;
	int is_redir;
	int cmp_post;
	int cmp_put;
	int cmp_patch;
	int will_redirect;
	int drain_redirect;
	int error;

	/* Computes outgoing body length and whether Content-Length must be emitted. */
	if (request->body_file >= 0) {
		body_total = (uint64_t)request->body_file_length;
		emit_length = 1;
	} else {
		body_total = (uint64_t)request->body_length;
		emit_length = 0;
		cmp_post = strcmp(request->method, "POST");
		cmp_put = strcmp(request->method, "PUT");
		cmp_patch = strcmp(request->method, "PATCH");
		if (request->body != NULL || cmp_post == 0 || cmp_put == 0 || cmp_patch == 0)
			emit_length = 1;
	}

	/* Nothing of this hop's body has been cut yet. */
	*cut_out = 0;

	/* Formats the request headers once for both initial and retry attempts. */
	head_buf = NULL;
	head_len = 0U;
	error = http_build_request_head(request,
					url,
					send_auth,
					body_total,
					emit_length,
					&head_buf,
					&head_len);
	if (error != 0)
		return error;

	/* Allocates the 64 KiB buffer used while reading response headers. */
	resp_head_buf = malloc(OL_HTTP_RESP_HEAD_MAX);
	if (resp_head_buf == NULL) {
		OPENSSL_cleanse(head_buf, head_len);
		free(head_buf);
		return ENOMEM;
	}

	/* Attempts up to 2 tries ONLY when a pooled idempotent connection disconnects before 1 byte of reply. */
	can_reuse = http_method_reusable(request->method);
	tls = NULL;
	reader_ready = 0;
	error = 0;
	for (attempt = 0; attempt < 2; attempt++) {
		reused = 0;
		tls = NULL;
		reader_ready = 0;
		*status_out = 0;
		idle_deadline = ol_clock_ms() + OL_HTTP_IDLE_MS;
		deadline = http_effective_deadline(idle_deadline, total_deadline);

		/* Reuses an idle pooled connection only on attempt 0 for GET, PROPFIND or REPORT. */
		if (attempt == 0 && can_reuse != 0) {
			tls = http_pool_take(http, url->host, url->port, ol_clock_ms());
			if (tls != NULL) {
				reused = 1;
				ol_tls_set_cancel(tls, request->cancel);
			}
		}

		/* Opens a fresh verified TLS connection when none was taken from the pool. */
		if (tls == NULL) {
			error = ol_tls_connect(url->host,
					       url->port,
					       http->ca_file,
					       deadline,
					       request->cancel,
					       &tls);
			if (error != 0)
				break;
		}

		/* Transmits the request headers and body, setting *sent_flag before the first SSL_write. */
		error = http_send_request(tls,
					  request,
					  head_buf,
					  head_len,
					  total_deadline,
					  &idle_deadline,
					  sent_flag);
		if (error != 0) {
			ol_tls_close(tls);
			tls = NULL;
			if (reused != 0 && attempt == 0 &&
			    (error == ECONNRESET || error == EPIPE || error == ECONNABORTED))
				continue;
			break;
		}

		/* Initializes the buffered response reader. */
		error = http_reader_init(&reader, tls, idle_deadline, total_deadline);
		if (error != 0) {
			ol_tls_close(tls);
			tls = NULL;
			break;
		}
		reader_ready = 1;

		/* Reads header blocks, skipping up to 8 non-101 interim 1xx responses. */
		interim_count = 0U;
		for (;;) {
			resp_head_len = 0U;
			error = http_read_header_block(&reader, resp_head_buf, &resp_head_len);
			if (error != 0)
				break;
			status_code = 0;
			http_10 = 0;
			error = http_parse_status_line((const char *)resp_head_buf,
						       resp_head_len,
						       &status_code,
						       &http_10);
			if (error != 0)
				break;
			if (status_code == 101) {
				error = EPROTO;
				break;
			}
			if (status_code >= 100 && status_code <= 199) {
				interim_count++;
				if (interim_count > HTTP_INTERIM_MAX) {
					error = EPROTO;
					break;
				}
				error = http_parse_interim_block(resp_head_buf, resp_head_len);
				OPENSSL_cleanse(resp_head_buf, resp_head_len);
				if (error != 0)
					break;
				continue;
			}
			*status_out = status_code;
			error = http_parse_headers(resp_head_buf, resp_head_len, meta);
			OPENSSL_cleanse(resp_head_buf, resp_head_len);
			break;
		}

		/* Retries once on a fresh connection when a reused connection closed before any reply byte arrived. */
		if (error != 0) {
			if (reused != 0 && attempt == 0 && reader.any_read == 0 &&
			    (error == ECONNRESET || error == EPIPE || error == ECONNABORTED)) {
				http_reader_destroy(&reader);
				reader_ready = 0;
				ol_tls_close(tls);
				tls = NULL;
				http_meta_clear(meta);
				meta->content_start = -1;
				meta->content_end = -1;
				meta->content_total = -1;
				continue;
			}
			break;
		}

		/* Refuses a repeated Content-Length where the request allows one only. */
		if (request->one_length != 0 && meta->length_repeated != 0) {
			error = EPROTO;
			break;
		}

		/* Enforces Range response rules before reading or writing any body byte. */
		if (request->range_start >= 0) {
			if (meta->status == 200) {
				error = ESPIPE;
				break;
			}
			if (meta->status == 206) {
				if (meta->bad_content_range != 0 ||
				    meta->has_content_range == 0 ||
				    meta->content_start < 0 ||
				    meta->content_start != request->range_start) {
					error = EPROTO;
					break;
				}
				if (meta->has_length != 0 && meta->content_end >= meta->content_start) {
					expected_range_len = (uint64_t)(meta->content_end - meta->content_start) + 1ULL;
					if (meta->content_length != expected_range_len) {
						error = EPROTO;
						break;
					}
				}
			}
		}

		/* Determines whether the caller loop will follow this response as a GET redirect. */
		will_redirect = 0;
		is_redir = http_is_redirect_status(meta->status);
		if (follow_redirects != 0 && is_redir != 0 &&
		    meta->location != NULL && meta->location[0] != '\0')
			will_redirect = 1;

		/* Configures the body sink: 2xx goes to output when set; non-2xx with output goes to 64 KiB memory. */
		memset(sink, 0, sizeof(*sink));
		is_2xx = 0;
		if (meta->status >= 200 && meta->status <= 299)
			is_2xx = 1;
		if (meta->has_length != 0)
			sink->total_known = meta->content_length;
		if (request->output >= 0 && is_2xx != 0) {
			sink->to_file = 1;
			sink->discard_excess = 0;
			sink->fd = request->output;
			sink->offset = request->output_offset;
			sink->max_bytes = OL_HTTP_BODY_DEFAULT;
			if (request->output_max > 0U)
				sink->max_bytes = request->output_max;
			sink->progress = request->progress;
			sink->context = request->context;
		} else if (request->output >= 0 || will_redirect != 0) {
			sink->to_file = 0;
			sink->discard_excess = 1;
			sink->max_bytes = OL_HTTP_ERROR_BODY_MAX;
		} else {
			sink->to_file = 0;
			sink->discard_excess = 0;
			sink->max_bytes = OL_HTTP_BODY_DEFAULT;
			if (request->output_max > 0U)
				sink->max_bytes = request->output_max;
			if (request->body_file < 0) {
				sink->progress = request->progress;
				sink->context = request->context;
			}
		}

		/* For redirects we will follow, skips draining huge or non-reusable 3xx bodies. */
		if (will_redirect != 0) {
			drain_redirect = 0;
			if (meta->conn_close == 0 && meta->has_length != 0 &&
			    meta->content_length <= OL_HTTP_ERROR_BODY_MAX)
				drain_redirect = 1;
			if (drain_redirect == 0) {
				meta->conn_close = 1;
				error = 0;
				break;
			}
		}

		/* Reads the response body according to status code and framing headers. */
		if (meta->status == 204 || meta->status == 304) {
			if (sink->to_file == 0) {
				sink->body = calloc(1U, 1U);
				if (sink->body == NULL) {
					error = ENOMEM;
					break;
				}
				sink->body_cap = 1U;
			}
			error = 0;
		} else if (meta->chunked != 0) {
			error = http_read_body_chunked(&reader, sink);
		} else if (meta->has_length != 0) {
			error = http_read_body_length(&reader, meta->content_length, sink);
		} else {
			error = http_read_body_eof(&reader, sink);
		}
		break;
	}

	/* Says whether the connection ended inside the body before the reader goes. */
	if (reader_ready != 0)
		*cut_out = reader.cut;

	/* Returns healthy keep-alive connections to the pool when the whole body was cleanly consumed. */
	if (error == 0 && tls != NULL && reader_ready != 0 &&
	    meta->conn_close == 0 && reader.clean_eof == 0 && reader.off == reader.avail) {
		http_reader_destroy(&reader);
		reader_ready = 0;
		http_pool_put(http, url->host, url->port, tls, ol_clock_ms());
		tls = NULL;
	}

	/* Wipes and releases all hop-local buffers and closes any non-pooled connection. */
	if (reader_ready != 0)
		http_reader_destroy(&reader);
	if (tls != NULL)
		ol_tls_close(tls);
	OPENSSL_cleanse(resp_head_buf, OL_HTTP_RESP_HEAD_MAX);
	free(resp_head_buf);
	OPENSSL_cleanse(head_buf, head_len);
	free(head_buf);
	if (error != 0)
		return error;

	/* Succeeded: hop response headers and body decoded. */
	return 0;
}
