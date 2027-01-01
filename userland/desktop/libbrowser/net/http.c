/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * HTTP/1.1 (RFC 9112), the first pass: a GET over a new TCP connection
 * per request (Connection: close), the response read to the end of the
 * connection, its body cut by Content-Length or decoded from chunks,
 * redirects followed (twenty at most), and the cookies of each response
 * kept and sent back (cookie.c).  An https URL's connection is TLS
 * (tls.c) under the same requests.
 *
 * net_http_fetch blocks the caller while it runs: the name lookup, the
 * connection (each address within a short time while another remains, all
 * within NET_HTTP_TIMEOUT) and each read (a read waits NET_HTTP_TIMEOUT at most).  The
 * asynchronous loader (loader.c) makes the same requests and reads the
 * same responses without blocking, through net_http_request_text and
 * net_http_parse_response; persistent connections and the cache are the
 * loader's.  The exchanges can be recorded and replayed (record.h).
 */

#include "net/coding.h"
#include "net/net.h"
#include "net/record.h"
#include "base/browser-agent.h"
#include "base/os-net.h"
#include "base/os-time.h"
#include "base/stats.h"
#include "base/thread.h"
#include "userland/desktop/portable.h"

#include <zlib/zlib.h>

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How long a connection may stay silent, in milliseconds. */
#define NET_HTTP_TIMEOUT	30000

/* How long a connect may take while another address remains, in milliseconds. */
#define NET_HTTP_CONNECT_STEP	2000

/* The most redirects a fetch follows. */
#define NET_HTTP_REDIRECTS	20

/* The largest response a fetch reads, in bytes. */
#define NET_HTTP_MAX_RESPONSE	((size_t)256U * 1024U * 1024U)

/*
 * The longest body a Content-Length or a chunk's size tells: larger ones are
 * taken as this.  A reader that keeps the body refuses it past its own limit
 * long before; one that streams it (the loader's) reads all of it.
 */
#define HTTP_LENGTH_MAX		(SIZE_MAX / 4U)

/*
 * The most room taken at once for bytes that a response only says will come:
 * this many times the bytes that did come, and this many bytes, so that a
 * false length does not take much memory.
 */
#define HTTP_ROOM_TIMES		8U
#define HTTP_ROOM_MAX		((size_t)16U * 1024U * 1024U)

/* A buffer with less room than this left is made larger before the next bytes come. */
#define HTTP_ROOM_LOW		32768U

/*
 * The largest header section of a response, in bytes: the status line, the
 * header lines and the empty line after them.  Other browsers' clients
 * refuse the same (256 KiB, as the field section of an HTTP/2 response).
 */
#define NET_HTTP_MAX_HEADERS	((size_t)256U * 1024U)

/* The longest size line of a chunked body, in bytes, with its extension and its end. */
#define HTTP_CHUNK_LINE_MAX	((size_t)16384U)

/*
 * The types a browser's navigation accepts (a document, a frame, an object):
 * the star, the slash and the star (written apart so that they do not read
 * as a comment) last.  WebP and APNG are the image types the decoders read
 * that a navigation names.
 * A server may answer "any type" with nothing a page can use: AWS WAF's
 * challenge (Amazon) sends its page, which gets the token, only
 * to a client that accepts HTML, and an empty 202 otherwise.
 */
#define NET_HTTP_DOCUMENT_ACCEPT	"Accept: text/html,application/xhtml+xml,application/xml;q=0.9,image/webp,image/apng,*" "/" "*;q=0.8\r\n"

/*
 * An image's Accept: the formats the decoders read (WebP, PNG, GIF, JPEG
 * and SVG) are named first.  AVIF and JPEG XL are not named, as the
 * decoders do not read them, so a server that varies by Accept answers
 * with a format they do.
 */
#define NET_HTTP_IMAGE_ACCEPT	"Accept: image/webp,image/apng,image/svg+xml,image/*,*" "/" "*;q=0.8\r\n"

/* A style sheet's Accept. */
#define NET_HTTP_STYLE_ACCEPT	"Accept: text/css,*" "/" "*;q=0.1\r\n"

/* The Accept of a script, a font and a media file: any type. */
#define NET_HTTP_ANY_ACCEPT	"Accept: *" "/" "*\r\n"

/* The kind of the blocking fetches that follow (NET_FETCH_*); each thread has its own, for the fetches it makes. */
static PORTABLE_THREAD_LOCAL int http_fetch_kind = NET_FETCH_DOCUMENT;

/* Sets what the blocking fetches that follow are for, so the Accept header follows. */
void
net_http_set_kind(
	int kind)
{
	http_fetch_kind = kind;
}

/* The Accept line a kind of fetch sends. */
static const char *
http_accept(
	int kind)
{
	switch (kind) {
	case NET_FETCH_IMAGE:
		return NET_HTTP_IMAGE_ACCEPT;
	case NET_FETCH_STYLE:
		return NET_HTTP_STYLE_ACCEPT;
	case NET_FETCH_SCRIPT:
	case NET_FETCH_FONT:
	case NET_FETCH_MEDIA:
		return NET_HTTP_ANY_ACCEPT;
	default:
		return NET_HTTP_DOCUMENT_ACCEPT;
	}
}

/*
 * What the headers of a response say that the fetch uses (besides the
 * Content-Type and the cookies, kept at once).  Where the response ends
 * (http_frame_line): the length the Content-Length lines give (has_length),
 * whether they give different ones (conflict), whether there is a
 * Transfer-Encoding (transfer) and whether its last coding is chunked
 * (chunked), and whether a Connection line says close (close).
 */
struct http_headers {
	size_t content_length;
	int has_length;
	int conflict;
	int transfer;
	int chunked;
	int close;
	int encoding;
};

/* The content codings of a response body that are decoded (the server may send gzip even when only identity was accepted). */
#define HTTP_ENCODING_NONE	0
#define HTTP_ENCODING_GZIP	1
#define HTTP_ENCODING_DEFLATE	2
#define HTTP_ENCODING_BR	3
#define HTTP_ENCODING_ZSTD	4

/*
 * A request's connection: the socket, and its TLS for https (NULL for
 * http).
 */
struct http_connection {
	wb_os_socket socket;
	struct net_tls *tls;
};

static int http_origin_line(const struct net_send *send, const struct net_url *url, struct wb_buffer *request);
static int http_follow(struct net_cookie_jar *jar, const char *url_text, const struct net_send *send, int (*check)(const char *rules, const struct net_url *next), const char *rules, struct net_response *response);
static int http_request(struct net_cookie_jar *jar, const struct net_url *url, const struct net_send *send, struct net_response *response, struct wb_buffer *location);
static int http_decode_body(int encoding, struct net_response *response);
static int http_decode_stream(int encoding, struct net_response *response);
static int http_connect(const struct net_url *url, wb_os_socket *socket);
static int http_connect_one(const struct wb_os_addresses *found, size_t index, int more, uint64_t deadline, wb_os_socket *socket);
static int http_send_all(const struct http_connection *connection, const unsigned char *bytes, size_t length);
static int http_receive_all(const struct http_connection *connection, struct wb_buffer *raw);
static int http_receive(const struct http_connection *connection, unsigned char *bytes, size_t length, size_t *received);
static int http_is_web(const char *scheme);
static int http_header(struct net_cookie_jar *jar, const struct net_url *url, int cookie_context, const char *line, size_t length, struct net_response *response, struct wb_buffer *location, struct http_headers *headers);
static int http_header_value(const char *line, size_t length, const char *name, const char **value, size_t *value_length);
static int http_status_line(const char *text, size_t length, int *status, const char **lines);
static int http_hex_digit(int c);
static void http_frame_line(const char *line, size_t length, struct http_headers *headers);
static int http_list_member(const char *value, size_t length, size_t *at, const char **member, size_t *member_length);
static void http_number_list(const char *value, size_t length, struct http_headers *headers);
static void http_last_token(const char *value, size_t length, struct http_headers *headers);
static int http_has_token(const char *value, size_t length, const char *name);
static int http_headers_end(const unsigned char *raw, size_t length, size_t *scanned, size_t *end);
static int http_dechunk(const unsigned char *body, size_t length, struct wb_buffer *out);
static void http_make_room(struct wb_buffer *buffer, size_t expected, size_t came);
static void http_cache_control(const char *value, size_t length, struct net_response *response);
static int http_case_differs(const char *text, const char *name, size_t length);
static void http_hint_store(const struct net_url *url, const char *value, size_t length);
static int http_hint_lines(const struct net_url *url, struct wb_buffer *request);
static int http_trustworthy_url(const struct net_url *url);
static int http_fetch_lines(const struct net_url *url, int kind, const struct net_send *send, struct wb_buffer *request);

/*
 * Fetches a URL with GET, following redirects: fills the response (its
 * final URL, status, Content-Type and body) or returns an errno value
 * (EPROTONOSUPPORT for a scheme other than http and https, or https
 * when TLS cannot be set up; EPROTO for a TLS failure, whose reason
 * response->reason gives; EINVAL for a response
 * that is not HTTP, ELOOP for too many redirects).  The cookies of the
 * jar (NULL for none) go with each request, and the responses' cookies
 * go into it.
 */
int
net_http_fetch(
	struct net_cookie_jar *jar,
	const char *url_text,
	struct net_response *response)
{
	return net_http_fetch_send(jar, url_text, NULL, response);
}

/*
 * The same with what a script's request adds (send: the method, the header
 * lines and the body; NULL is a plain GET); a 303, or a 301 or 302 of a
 * POST, is asked again with GET and no body.  When the send's rules refuse a
 * redirect's next URL (EPERM), the response holds only that URL, and the
 * caller releases it.
 */
int
net_http_fetch_send(
	struct net_cookie_jar *jar,
	const char *url_text,
	const struct net_send *send,
	struct net_response *response)
{
	int (*check)(const char *rules, const struct net_url *next);
	const char *rules;
	int error;

	/* The send's rules are asked of each redirect. */
	check = NULL;
	rules = NULL;
	if (send != NULL) {
		check = send->hop_check;
		rules = send->hop_rules;
	}
	error = http_follow(jar, url_text, send, check, rules, response);
	return error;
}

/*
 * Whether two URLs are of the same origin.  An origin that cannot be
 * written (out of memory) counts as different, and so does an opaque
 * origin ("null"), which is the same as no other.
 */
int
net_url_same_origin(
	const struct net_url *a,
	const struct net_url *b)
{
	struct wb_buffer left;
	struct wb_buffer right;
	int same;

	/* Both origins. */
	wb_buffer_init(&left);
	wb_buffer_init(&right);
	same = 0;
	if (net_url_component(a, NET_URL_ORIGIN, &left) == 0 && net_url_component(b, NET_URL_ORIGIN, &right) == 0)
		same = strcmp(wb_buffer_string(&left), wb_buffer_string(&right)) == 0 &&
		    strcmp(wb_buffer_string(&left), "null") != 0;
	wb_buffer_release(&left);
	wb_buffer_release(&right);
	return same;
}

/*
 * Frees a response's buffers.
 */
void
net_response_release(
	struct net_response *response)
{
	/* The four buffers. */
	wb_buffer_release(&response->url);
	wb_buffer_release(&response->content_type);
	wb_buffer_release(&response->body);
	wb_buffer_release(&response->etag);
	wb_buffer_release(&response->headers);
}

/*
 * Starts a response empty: no status, no headers, no body, and nothing
 * said of caching (max_age -1).
 */
void
net_response_init(
	struct net_response *response)
{
	/* Everything cleared, with the buffers empty. */
	memset(response, 0, sizeof(*response));
	wb_buffer_init(&response->url);
	wb_buffer_init(&response->content_type);
	wb_buffer_init(&response->body);
	wb_buffer_init(&response->etag);
	wb_buffer_init(&response->headers);
	response->max_age = -1;
}

/*
 * Writes the text of a GET request for a URL: the request line, Host,
 * User-Agent, the fixed headers, Connection: close unless the connection
 * is to be kept, the extra header lines (NULL for none; each ends in CR LF)
 * and the cookies of the jar (NULL for none) for the URL.
 */
int
net_http_request_text(
	struct net_cookie_jar *jar,
	const struct net_url *url,
	struct wb_buffer *request,
	int keep_alive,
	const char *extra)
{
	return net_http_request_text_kind(jar, url, request, keep_alive, extra, NET_FETCH_DOCUMENT);
}

/*
 * The same, for a kind of fetch: each kind has its own Accept (an image is
 * asked for in the formats the decoders read, which do not include AVIF, so a
 * server that varies by Accept answers with one that they do).
 */
int
net_http_request_text_kind(
	struct net_cookie_jar *jar,
	const struct net_url *url,
	struct wb_buffer *request,
	int keep_alive,
	const char *extra,
	int kind)
{
	return net_http_request_text_send(jar, url, request, keep_alive, extra, kind, NULL);
}

/* Tells whether a header block (lines each ending in CR LF) has a header of the name. */
static int
http_has_header(
	const char *lines,
	const char *name)
{
	const char *end;
	size_t length;

	/* Each line's start against the name and a colon. */
	length = strlen(name);
	while (lines != NULL && *lines != '\0') {
		if (http_case_differs(lines, name, length) == 0 && lines[length] == ':')
			return 1;
		end = strchr(lines, '\n');
		if (end == NULL)
			break;
		lines = end + 1;
	}
	return 0;
}

/*
 * Appends the header lines a script gave, but the ones the connection decides itself.  EINVAL when one is not a name
 * without a space, a colon and a value without a CR, which a server may read as something else.
 */
static int
http_append_script_headers(
	struct wb_buffer *request,
	const char *lines)
{
	static const char *const forbidden[] = { "host", "content-length", "connection", "transfer-encoding",
	    "accept-encoding", "cookie", "user-agent", "te", "upgrade", "expect", NULL };
	const char *end;
	const char *colon;
	size_t length;
	size_t text;
	size_t index;
	int skip;
	int error;

	/* Each line that is not forbidden. */
	error = 0;
	while (error == 0 && lines != NULL && *lines != '\0') {
		end = strchr(lines, '\n');
		length = end == NULL ? strlen(lines) : (size_t)(end - lines) + 1U;
		text = end != NULL && end != lines && end[-1] == '\r' ? length - 2U : length;
		colon = lines + strcspn(lines, ": \t\r\n");
		if (colon == lines || *colon != ':' || memchr(lines, '\r', text) != NULL)
			return EINVAL;
		skip = 0;
		for (index = 0; !skip && forbidden[index] != NULL; index++) {
			if ((size_t)(colon - lines) == strlen(forbidden[index]) && http_case_differs(lines, forbidden[index], (size_t)(colon - lines)) == 0)
				skip = 1;
		}
		if (!skip) {
			error = wb_buffer_append(request, lines, length);
			if (error == 0 && lines[length - 1U] != '\n')
				error = wb_buffer_append_string(request, "\r\n");
		}
		lines += length;
	}
	return error;
}

/*
 * The Accept-Encoding line a request writes, or NULL when the extra lines
 * carry their own.  A request for a range is asked for as it is, since the
 * positions of its bytes are those of the coding.
 */
static const char *
http_accept_encoding(
	const struct net_url *url,
	const struct net_send *send,
	const char *extra)
{
	int trusted;

	if (http_has_header(extra, "accept-encoding"))
		return NULL;
	if (http_has_header(extra, "range") || http_has_header(send != NULL ? send->headers : NULL, "range"))
		return "Accept-Encoding: identity\r\n";

	/* Over plain HTTP only the codings every proxy on the way knows are offered: some change or break a body of a coding they do not know. */
	trusted = http_trustworthy_url(url);
	if (trusted)
		return "Accept-Encoding: gzip, deflate, br, zstd\r\n";
	return "Accept-Encoding: gzip, deflate\r\n";
}

/* The origins whose Accept-CH is kept, and the longest origin kept. */
#define HTTP_HINT_ORIGINS	32U
#define HTTP_HINT_ORIGIN_MAX	256U

/* The client hints a site can ask for with Accept-CH (the bits of an origin's mask). */
#define HTTP_HINT_ARCH			0x01U
#define HTTP_HINT_BITNESS		0x02U
#define HTTP_HINT_FULL_VERSION		0x04U
#define HTTP_HINT_FULL_VERSION_LIST	0x08U
#define HTTP_HINT_MODEL			0x10U
#define HTTP_HINT_WOW64			0x20U
#define HTTP_HINT_FORM_FACTORS		0x40U
#define HTTP_HINT_PLATFORM_VERSION	0x80U

/* An origin and the hints it asked for, and when (a count) it asked last. */
struct http_hint_entry {
	char origin[HTTP_HINT_ORIGIN_MAX];
	unsigned mask;
	unsigned long when;
};

static struct wb_static_mutex http_hint_lock = WB_STATIC_MUTEX_INIT;
static struct http_hint_entry http_hint_entries[HTTP_HINT_ORIGINS];
static unsigned long http_hint_clock;

/* The tokens of Accept-CH this browser answers, and the bit each is. */
static const struct {
	const char *name;
	unsigned bit;
} http_hint_names[] = {
	{ "sec-ch-ua-arch", HTTP_HINT_ARCH },
	{ "sec-ch-ua-bitness", HTTP_HINT_BITNESS },
	{ "sec-ch-ua-full-version", HTTP_HINT_FULL_VERSION },
	{ "sec-ch-ua-full-version-list", HTTP_HINT_FULL_VERSION_LIST },
	{ "sec-ch-ua-model", HTTP_HINT_MODEL },
	{ "sec-ch-ua-wow64", HTTP_HINT_WOW64 },
	{ "sec-ch-ua-form-factors", HTTP_HINT_FORM_FACTORS },
	{ "sec-ch-ua-platform-version", HTTP_HINT_PLATFORM_VERSION },
	{ NULL, 0 }
};

/* Writes the key of an https URL's origin: the scheme, the host and the port (the default one too). */
static void
http_hint_origin(
	const struct net_url *url,
	char *origin,
	size_t size)
{
	snprintf(origin, size, "https://%s:%d", url->host != NULL ? url->host : "", url->port >= 0 ? url->port : 443);
}

/* Keeps what a response of an https origin asked for in Accept-CH (value: its comma separated tokens), replacing what the origin asked for before. */
static void
http_hint_store(
	const struct net_url *url,
	const char *value,
	size_t length)
{
	struct http_hint_entry *entry;
	char origin[HTTP_HINT_ORIGIN_MAX];
	size_t index;
	size_t start;
	size_t end;
	size_t stop;
	unsigned mask;
	int error;

	/* The tokens it names that this browser answers. */
	mask = 0;
	start = 0;
	while (start < length) {
		stop = start;
		while (stop < length && value[stop] != ',')
			stop++;
		end = stop;
		while (start < end && (value[start] == ' ' || value[start] == '\t'))
			start++;
		while (end > start && (value[end - 1U] == ' ' || value[end - 1U] == '\t'))
			end--;
		for (index = 0; http_hint_names[index].name != NULL; index++) {
			if (strlen(http_hint_names[index].name) == end - start && http_case_differs(value + start, http_hint_names[index].name, end - start) == 0)
				mask |= http_hint_names[index].bit;
		}
		start = stop + 1U;
	}

	/* Its entry: the one it has, else a free one, else the oldest. */
	http_hint_origin(url, origin, sizeof(origin));
	error = wb_static_mutex_lock(&http_hint_lock);
	if (error != 0)
		return;
	entry = NULL;
	for (index = 0; index < HTTP_HINT_ORIGINS; index++) {
		if (strcmp(http_hint_entries[index].origin, origin) == 0) {
			entry = &http_hint_entries[index];
			break;
		}
	}
	for (index = 0; entry == NULL && index < HTTP_HINT_ORIGINS; index++) {
		if (http_hint_entries[index].origin[0] == '\0')
			entry = &http_hint_entries[index];
	}
	for (index = 0; entry == NULL && index < HTTP_HINT_ORIGINS; index++) {
		if (entry == NULL || http_hint_entries[index].when < entry->when)
			entry = &http_hint_entries[index];
	}
	snprintf(entry->origin, sizeof(entry->origin), "%s", origin);
	entry->mask = mask;
	http_hint_clock++;
	entry->when = http_hint_clock;
	wb_static_mutex_unlock(&http_hint_lock);
}

/* Writes the client hints an https origin asked for, one header line each (none for an origin that asked for none). */
static int
http_hint_lines(
	const struct net_url *url,
	struct wb_buffer *request)
{
	char origin[HTTP_HINT_ORIGIN_MAX];
	char version[64];
	const char *family;
	const char *bits;
	size_t index;
	unsigned mask;
	int error;

	/* What the origin asked for. */
	http_hint_origin(url, origin, sizeof(origin));
	mask = 0;
	if (wb_static_mutex_lock(&http_hint_lock) != 0)
		return 0;
	for (index = 0; index < HTTP_HINT_ORIGINS; index++) {
		if (strcmp(http_hint_entries[index].origin, origin) == 0)
			mask = http_hint_entries[index].mask;
	}
	wb_static_mutex_unlock(&http_hint_lock);
	if (mask == 0)
		return 0;

	/* The lines, in the order a Chromium browser writes them. */
	net_agent_machine(&family, &bits);
	error = 0;
	if (mask & HTTP_HINT_ARCH)
		error = wb_buffer_printf(request, "sec-ch-ua-arch: \"%s\"\r\n", family);
	if (error == 0 && (mask & HTTP_HINT_BITNESS))
		error = wb_buffer_printf(request, "sec-ch-ua-bitness: \"%s\"\r\n", bits);
	if (error == 0 && (mask & HTTP_HINT_FULL_VERSION))
		error = wb_buffer_append_string(request, "sec-ch-ua-full-version: \"" WB_AGENT_BUILD "\"\r\n");
	if (error == 0 && (mask & HTTP_HINT_FULL_VERSION_LIST)) {
		error = wb_buffer_append_string(request, "sec-ch-ua-full-version-list: ");
		if (error == 0)
			error = net_agent_brand_header(1, request);
		if (error == 0)
			error = wb_buffer_append_string(request, "\r\n");
	}
	if (error == 0 && (mask & HTTP_HINT_MODEL))
		error = wb_buffer_append_string(request, "sec-ch-ua-model: \"\"\r\n");
	if (error == 0 && (mask & HTTP_HINT_WOW64))
		error = wb_buffer_append_string(request, "sec-ch-ua-wow64: ?0\r\n");
	if (error == 0 && (mask & HTTP_HINT_FORM_FACTORS))
		error = wb_buffer_append_string(request, "sec-ch-ua-form-factors: \"Desktop\"\r\n");
	if (error == 0 && (mask & HTTP_HINT_PLATFORM_VERSION)) {
		net_agent_platform_version(version, sizeof(version));
		error = wb_buffer_printf(request, "sec-ch-ua-platform-version: \"%s\"\r\n", version);
	}

	/* Succeeded or ran out of memory. */
	return error;
}

/*
 * Writes the Origin line of a document's POST to url: the origin it was started
 * from, or "null" where the referrer policy keeps it from url (under the
 * default ones, from https to anything else).
 */
static int
http_origin_line(
	const struct net_send *send,
	const struct net_url *url,
	struct wb_buffer *request)
{
	struct net_url from;
	const char *text;
	int web;
	int differs;
	int secure;
	int same;
	int error;

	/* An opaque origin says nothing but that. */
	text = send->origin;
	web = strcmp(text, "null");
	if (web == 0) {
		error = wb_buffer_append_string(request, "Origin: null\r\n");
		return error;
	}

	/* What the policy lets url know of it. */
	error = net_url_parse(text, strlen(text), NULL, &from);
	if (error != 0)
		return error;
	secure = 0;
	differs = strcmp(from.scheme, "https");
	if (differs == 0) {
		differs = strcmp(url->scheme, "https");
		secure = differs != 0;
	}
	same = net_url_same_origin(&from, url);
	switch (send->referrer_policy) {
	case NET_REFERRER_NO_REFERRER:
		text = "null";
		break;
	case NET_REFERRER_SAME_ORIGIN:
		if (!same)
			text = "null";
		break;
	case NET_REFERRER_ORIGIN:
	case NET_REFERRER_ORIGIN_WHEN_CROSS_ORIGIN:
	case NET_REFERRER_UNSAFE_URL:
		break;
	default:
		if (secure)
			text = "null";
		break;
	}
	net_url_release(&from);
	error = wb_buffer_printf(request, "Origin: %s\r\n", text);
	if (error != 0)
		return error;

	/* Succeeded: the line is written. */
	return 0;
}

/* Tells whether a URL is potentially trustworthy for Fetch Metadata headers (https/wss or loopback). */
static int
http_trustworthy_url(
	const struct net_url *url)
{
	const char *host;
	size_t length;
	size_t index;
	unsigned int value;
	unsigned int dots;
	unsigned int digits;

	/* Secure schemes are always trustworthy. */
	if (strcmp(url->scheme, "https") == 0 || strcmp(url->scheme, "wss") == 0)
		return 1;
	host = url->host;
	if (host == NULL || (strcmp(url->scheme, "http") != 0 && strcmp(url->scheme, "ws") != 0))
		return 0;

	/* Loopback hosts (localhost, *.localhost, each with or without a last dot, 127.0.0.0/8, [::1]) are trustworthy over HTTP. */
	length = strlen(host);
	if (strcmp(host, "localhost") == 0 || strcmp(host, "localhost.") == 0 || strcmp(host, "[::1]") == 0 || strcmp(host, "::1") == 0)
		return 1;
	if (length > 10U && strcmp(host + length - 10U, ".localhost") == 0)
		return 1;
	if (length > 11U && strcmp(host + length - 11U, ".localhost.") == 0)
		return 1;
	if (length >= 7U && strncmp(host, "127.", 4U) == 0) {
		dots = 1U;
		digits = 0U;
		value = 0U;
		for (index = 4U; index < length; index++) {
			if (host[index] == '.') {
				if (digits == 0U || value > 255U || dots >= 3U)
					return 0;
				dots++;
				digits = 0U;
				value = 0U;
			} else if (host[index] >= '0' && host[index] <= '9') {
				if (digits >= 3U)
					return 0;
				value = value * 10U + (unsigned int)(host[index] - '0');
				digits++;
			} else {
				return 0;
			}
		}
		if (dots == 3U && digits > 0U && value <= 255U)
			return 1;
	}

	/* Any other plain HTTP host is not potentially trustworthy. */
	return 0;
}

/*
 * Keeps what a document that came over https loads (from_secure, struct net_send) off insecure addresses, as Mixed
 * Content has it: the URL of an image, audio or video is changed to the https one of its host, and a request of any
 * other kind is refused.  This machine's own addresses are as good as secure ones, and a document (NET_FETCH_DOCUMENT)
 * is judged where it is loaded.  Returns 0, EACCES for a refused request, or ENOMEM.
 */
int
net_http_secure_url(
	int kind,
	int from_secure,
	struct net_url *url)
{
	char *scheme;
	int trusted;

	/* Only what a secure document loads from an insecure address is at stake. */
	if (!from_secure || kind == NET_FETCH_DOCUMENT)
		return 0;
	trusted = http_trustworthy_url(url);
	if (trusted)
		return 0;

	/* A script, a sheet, a font or what a script asks for can change or read the document. */
	if (kind != NET_FETCH_IMAGE && kind != NET_FETCH_MEDIA)
		return EACCES;

	/* A picture or a sound is asked for over https, whose own port is not written. */
	scheme = strdup("https");
	if (scheme == NULL)
		return ENOMEM;
	free(url->scheme);
	url->scheme = scheme;
	if (url->port == net_url_default_port(scheme))
		url->port = -1;

	/* Succeeded: the URL is a secure one. */
	return 0;
}

/*
 * Writes the Sec-Fetch-Site, -Mode, -User and -Dest lines of a request
 * for a kind of fetch.  The site is judged against the document the request
 * comes from (its referrer, else the origin that started it); a request that
 * comes from none is "none" for a document (the user typed it) and
 * "cross-site" otherwise.  A redirect chain is not followed for its worst
 * site.
 */
static int
http_fetch_lines(
	const struct net_url *url,
	int kind,
	const struct net_send *send,
	struct wb_buffer *request)
{
	struct net_url other;
	const char *initiator;
	const char *site;
	const char *mode;
	const char *destination;
	int frame;
	int scripted;

	/* The site. */
	initiator = NULL;
	frame = 0;
	scripted = 0;
	if (send != NULL) {
		initiator = send->referrer != NULL ? send->referrer : send->cookie_initiator;
		frame = send->frame;
		scripted = send->scripted;
	}
	site = kind == NET_FETCH_DOCUMENT ? "none" : "cross-site";
	if (initiator != NULL) {
		site = "cross-site";
		memset(&other, 0, sizeof(other));
		if (net_url_parse(initiator, strlen(initiator), NULL, &other) == 0) {
			if (net_url_same_origin(&other, url))
				site = "same-origin";
			else if (net_site_same(initiator, url))
				site = "same-site";
		}
		net_url_release(&other);
	}

	/* The mode and the destination. */
	mode = "no-cors";
	destination = "empty";
	switch (kind) {
	case NET_FETCH_DOCUMENT:
		mode = "navigate";

		/* The element that holds the document names the destination. */
		destination = "document";
		if (frame == NET_NESTED_IFRAME)
			destination = "iframe";
		else if (frame == NET_NESTED_OBJECT)
			destination = "object";
		else if (frame == NET_NESTED_EMBED)
			destination = "embed";
		break;
	case NET_FETCH_IMAGE:
		destination = "image";
		break;
	case NET_FETCH_STYLE:
		destination = "style";
		break;
	case NET_FETCH_SCRIPT:
		destination = "script";
		break;
	case NET_FETCH_FONT:
		mode = "cors";
		destination = "font";
		break;
	case NET_FETCH_MEDIA:
		destination = "video";
		break;
	default:
		mode = "cors";
		break;
	}
	if (send != NULL && send->worker)
		destination = "worker";
	if (send != NULL && send->track)
		destination = "track";
	if (send != NULL && send->mode != 0) {
		switch (send->mode) {
		case NET_MODE_CORS:
			mode = "cors";
			break;
		case NET_MODE_NO_CORS:
			mode = "no-cors";
			break;
		case NET_MODE_SAME_ORIGIN:
			mode = "same-origin";
			break;
		default:
			mode = "navigate";
			break;
		}
	}

	/* The lines; a top-level document is taken as one the user asked for unless a script
	 * started it without an activation. */
	return wb_buffer_printf(
	    request,
	    "Sec-Fetch-Site: %s\r\nSec-Fetch-Mode: %s\r\n%sSec-Fetch-Dest: %s\r\n",
	    site,
	    mode,
	    kind == NET_FETCH_DOCUMENT && !frame && !scripted ? "Sec-Fetch-User: ?1\r\n" : "",
	    destination);
}

/*
 * The same, with what a script's request adds (send: the method, the
 * headers and the body; NULL for a plain GET).  For the script kind the
 * fixed Accept and Accept-Language are left out when the script gives them.
 */
int
net_http_request_text_send(
	struct net_cookie_jar *jar,
	const struct net_url *url,
	struct wb_buffer *request,
	int keep_alive,
	const char *extra,
	int kind,
	const struct net_send *send)
{
	struct wb_buffer referer;
	const char *target;
	const char *method;
	const char *coding;
	size_t start;
	size_t index;
	int reads;
	int error;

	/* The request line: the method, the path (at least "/") and the query. */
	method = "GET";
	if (send != NULL && send->method != NULL)
		method = send->method;
	target = url->path;
	if (target[0] == '\0')
		target = "/";
	start = request->length;
	error = wb_buffer_printf(request, "%s %s", method, target);
	if (error == 0 && url->query != NULL)
		error = wb_buffer_printf(request, "?%s", url->query);

	/* Whoever made the request, nothing in the line but the one space may end a part of it, or the line. */
	if (method[0] == '\0')
		error = EINVAL;

	/* Nor may a GET or a HEAD have a body, which a server that expects none reads as the next request. */
	if (send != NULL && send->body != NULL && ((strlen(method) == 3U && !http_case_differs(method, "get", 3U)) ||
	    (strlen(method) == 4U && !http_case_differs(method, "head", 4U))))
		error = EINVAL;
	for (index = start; error == 0 && index < request->length; index++) {
		if ((request->data[index] <= 0x20U || request->data[index] == 0x7fU) && index != start + strlen(method))
			error = EINVAL;
	}
	if (error == 0)
		error = wb_buffer_printf(request, " HTTP/1.1\r\nHost: %s", url->host);
	if (error == 0 && url->port >= 0)
		error = wb_buffer_printf(request, ":%d", url->port);
	if (error == 0 && kind == NET_FETCH_DOCUMENT)
		error = wb_buffer_append_string(request, "\r\nUpgrade-Insecure-Requests: 1");
	if (error == 0)
		error = wb_buffer_printf(request, "\r\nUser-Agent: %s\r\n", net_user_agent());

	/*
	 * The low entropy client hints, which a secure connection carries (never plain http); a CORS preflight, the only
	 * request that names the method it asks leave for (no script may give that line), carries none.
	 */
	if (error == 0 && strcmp(url->scheme, "https") == 0 &&
	    (send == NULL || !http_has_header(send->headers, "access-control-request-method"))) {
		error = wb_buffer_append_string(request, "sec-ch-ua: ");
		if (error == 0)
			error = net_agent_brand_header(0, request);
		if (error == 0)
			error = wb_buffer_append_string(
				request,
				"\r\nsec-ch-ua-mobile: ?0\r\n"
				"sec-ch-ua-platform: \"" WB_AGENT_PLATFORM "\"\r\n");

		/* The others, for a site that asked for them. */
		if (error == 0)
			error = http_hint_lines(url, request);
	}

	/* The fixed headers; a script's request keeps its own Accept and Accept-Language. */
	if (error == 0 && kind == NET_FETCH_SCRIPT_API) {
		if (!http_has_header(send != NULL ? send->headers : NULL, "accept"))
			error = wb_buffer_append_string(request, NET_HTTP_ANY_ACCEPT);
		if (error == 0 && !http_has_header(send != NULL ? send->headers : NULL, "accept-language"))
			error = wb_buffer_append_string(request, net_accept_language());
	} else if (error == 0) {
		error = wb_buffer_append_string(request, http_accept(kind));
		if (error == 0)
			error = wb_buffer_append_string(request, net_accept_language());
	}

	/* What the request is for, as Sec-Fetch-* say it (sent only to potentially trustworthy URLs). */
	if (error == 0 && http_trustworthy_url(url))
		error = http_fetch_lines(url, kind, send, request);

	/* The content codings: one line, unless the extra lines give their own. */
	coding = http_accept_encoding(url, send, extra);
	if (error == 0 && coding != NULL)
		error = wb_buffer_append_string(request, coding);
	if (error == 0 && !keep_alive)
		error = wb_buffer_append_string(request, "Connection: close\r\n");
	if (error == 0 && send != NULL)
		error = http_append_script_headers(request, send->headers);

	/* The Referer the document the request comes from gets for this hop's URL; a script's own Referer line wins. */
	if (error == 0 && send != NULL && send->referrer != NULL && !http_has_header(send->headers, "referer")) {
		wb_buffer_init(&referer);
		error = net_http_referer(send->referrer, url, send->referrer_policy, &referer);
		if (error == 0 && referer.length != 0)
			error = wb_buffer_printf(request, "Referer: %s\r\n", wb_buffer_string(&referer));
		wb_buffer_release(&referer);
	}

	/* A document's POST says where it was started from; a GET or HEAD says nothing of it. */
	if (error == 0 && send != NULL && send->origin != NULL) {
		reads = strcmp(method, "GET") == 0;
		if (!reads)
			reads = strcmp(method, "HEAD") == 0;
		if (!reads)
			error = http_origin_line(send, url, request);
	}
	if (error == 0 && extra != NULL)
		error = wb_buffer_append_string(request, extra);

	/* The length of a body (a POST without one says zero). */
	if (error == 0 && send != NULL && (send->body != NULL || strcmp(method, "POST") == 0 || strcmp(method, "PUT") == 0))
		error = wb_buffer_printf(request, "Content-Length: %lu\r\n", (unsigned long)(send->body == NULL ? 0U : send->body_length));

	/* The cookies for the URL, and the end of the headers. */
	if (error == 0)
		error = net_cookie_header(jar, url, net_cookie_context(url, send), request);
	if (error == 0)
		error = wb_buffer_append_string(request, "\r\n");
	if (error == 0 && send != NULL && send->body != NULL)
		error = wb_buffer_append(request, send->body, send->body_length);
	if (error != 0)
		return error;

	/* Succeeded: the request is written. */
	return 0;
}

/*
 * Drops the header lines that describe a body from a request's header lines, in
 * place: a redirect that turned the request into a GET leaves no body for them
 * to describe.  Each line ends in CR LF.
 */
void
net_http_drop_body_headers(
	char *headers)
{
	static const char *const names[] = { "content-type:", "content-length:", "content-encoding:", "content-language:", "content-location:", NULL };
	const char *line;
	const char *next;
	char *out;
	size_t index;
	int differs;

	/* Each line, moved down over the ones dropped before it unless it is dropped itself. */
	out = headers;
	for (line = headers; *line != '\0'; line = next) {
		next = strchr(line, '\n');
		if (next != NULL)
			next++;
		else
			next = line + strlen(line);

		/* The names a body brings. */
		for (index = 0; names[index] != NULL; index++) {
			differs = http_case_differs(line, names[index], strlen(names[index]));
			if (!differs)
				break;
		}
		if (names[index] != NULL)
			continue;
		memmove(out, line, (size_t)(next - line));
		out += next - line;
	}
	*out = '\0';
}

/* The longest Referer holding a whole URL: a longer one holds only the origin. */
#define HTTP_REFERER_URL_MAX 4096U

/*
 * Writes the Referer value a request to target carries when it comes from
 * the document at source_text under a referrer policy (a NET_REFERRER_*,
 * 0 being strict-origin-when-cross-origin): the URL without its fragment
 * and credentials, the origin and "/", or nothing, as the policy says for
 * the same origin, another, and a downgrade from https to http.  Nothing
 * is written, with 0 returned, when the source is not a web URL.
 */
int
net_http_referer(
	const char *source_text,
	const struct net_url *target,
	int policy,
	struct wb_buffer *out)
{
	struct net_url source;
	size_t start;
	int downgrade;
	int same;
	int whole;
	int error;

	/* No-referrer, and a source that is not a web URL, write nothing. */
	if (policy == NET_REFERRER_NO_REFERRER || source_text[0] == '\0')
		return 0;
	memset(&source, 0, sizeof(source));
	if (net_url_parse(source_text, strlen(source_text), NULL, &source) != 0 || !net_http_is_web(source.scheme)) {
		net_url_release(&source);
		return 0;
	}
	source.username[0] = '\0';
	source.password[0] = '\0';

	/* What the policy gives: the whole URL (1), the origin (0) or nothing (-1). */
	same = net_url_same_origin(&source, target);
	downgrade = strcmp(source.scheme, "https") == 0 && strcmp(target->scheme, "http") == 0;
	switch (policy) {
	case NET_REFERRER_UNSAFE_URL:
		whole = 1;
		break;
	case NET_REFERRER_NO_REFERRER_WHEN_DOWNGRADE:
		whole = downgrade ? -1 : 1;
		break;
	case NET_REFERRER_ORIGIN:
		whole = 0;
		break;
	case NET_REFERRER_STRICT_ORIGIN:
		whole = downgrade ? -1 : 0;
		break;
	case NET_REFERRER_ORIGIN_WHEN_CROSS_ORIGIN:
		whole = same ? 1 : 0;
		break;
	case NET_REFERRER_SAME_ORIGIN:
		whole = same ? 1 : -1;
		break;
	default:
		whole = same ? 1 : downgrade ? -1 : 0;
		break;
	}

	/* The value; a whole URL that is too long gives way to the origin. */
	error = 0;
	start = out->length;
	if (whole == 1) {
		error = net_url_serialize(&source, 1, out);
		if (error == 0 && out->length - start > HTTP_REFERER_URL_MAX) {
			out->length = start;
			out->data[start] = '\0';
			whole = 0;
		}
	}
	if (error == 0 && whole == 0) {
		error = net_url_component(&source, NET_URL_ORIGIN, out);
		if (error == 0)
			error = wb_buffer_append_string(out, "/");
	}
	net_url_release(&source);
	return error;
}

/* Tells whether text (length bytes) is a word, ASCII case ignored. */
static int
http_policy_word(
	const char *text,
	size_t length,
	const char *word)
{
	size_t index;
	char c;

	if (strlen(word) != length)
		return 0;
	for (index = 0; index < length; index++) {
		c = text[index];
		if (c >= 'A' && c <= 'Z')
			c = (char)(c - 'A' + 'a');
		if (c != word[index])
			return 0;
	}
	return 1;
}

/*
 * Reads a referrer policy from text (length bytes) in a form
 * (NET_REFERRER_PARSE_*): the NET_REFERRER_* it names, or 0 when it names
 * none (an empty or unknown value, which leaves the policy as it was).
 */
int
net_referrer_policy_parse(
	const char *text,
	size_t length,
	int form)
{
	static const char *const names[] = { "no-referrer", "no-referrer-when-downgrade", "same-origin", "origin", "strict-origin",
	    "origin-when-cross-origin", "strict-origin-when-cross-origin", "unsafe-url", NULL };
	static const struct {
		const char *name;
		int policy;
	} legacy[] = {
		{ "never", NET_REFERRER_NO_REFERRER },
		{ "default", NET_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN },
		{ "always", NET_REFERRER_UNSAFE_URL },
		{ "origin-when-crossorigin", NET_REFERRER_ORIGIN_WHEN_CROSS_ORIGIN },
		{ NULL, 0 }
	};
	const char *token;
	const char *end;
	size_t token_length;
	size_t index;
	int policy;

	/* Each token (the whole text unless it is a list); the last one known wins. */
	policy = 0;
	for (;;) {
		token = text;
		token_length = length;
		if (form == NET_REFERRER_PARSE_LIST) {
			end = memchr(text, ',', length);
			token_length = end == NULL ? length : (size_t)(end - text);
			while (token_length != 0 && (*token == ' ' || *token == '\t')) {
				token++;
				token_length--;
			}
			while (token_length != 0 && (token[token_length - 1U] == ' ' || token[token_length - 1U] == '\t'))
				token_length--;
		}
		for (index = 0; names[index] != NULL; index++) {
			if (http_policy_word(token, token_length, names[index]))
				policy = (int)index + 1;
		}
		for (index = 0; form == NET_REFERRER_PARSE_META && legacy[index].name != NULL; index++) {
			if (http_policy_word(token, token_length, legacy[index].name))
				policy = legacy[index].policy;
		}

		/* The next token of a list. */
		if (form != NET_REFERRER_PARSE_LIST || (end = memchr(text, ',', length)) == NULL)
			break;
		length -= (size_t)(end - text) + 1U;
		text = end + 1;
	}
	return policy;
}

/*
 * Gives the referrer policy (a NET_REFERRER_*; 0: none) the Referrer-Policy
 * headers of a response set: the last known token of them all, in order.
 * headers is the response's header lines ("Name: value", LF each).
 */
int
net_http_referrer_policy_header(
	const char *headers,
	size_t length)
{
	static const char name[] = "referrer-policy:";
	const char *line;
	const char *end;
	const char *value;
	size_t line_length;
	int policy;
	int found;

	policy = 0;
	line = headers;
	while (line != NULL && length != 0) {
		end = memchr(line, '\n', length);
		line_length = end == NULL ? length : (size_t)(end - line);
		if (line_length > sizeof(name) - 1U && http_policy_word(line, sizeof(name) - 1U, name)) {
			value = line + sizeof(name) - 1U;
			found = net_referrer_policy_parse(value, line_length - (sizeof(name) - 1U), NET_REFERRER_PARSE_LIST);
			if (found != 0)
				policy = found;
		}
		if (end == NULL)
			break;
		length -= line_length + 1U;
		line = end + 1;
	}
	return policy;
}

/*
 * Tells whether a response's header lines give it a Cross-Origin-Opener-Policy
 * other than the single value unsafe-none: an unknown value and more than one
 * line count as one.  headers is the response's header lines ("Name: value",
 * LF each).
 */
int
net_http_opener_policy_present(
	const char *headers,
	size_t length)
{
	static const char name[] = "cross-origin-opener-policy:";
	static const char unsafe[] = "unsafe-none";
	const char *line;
	const char *end;
	const char *value;
	size_t line_length;
	size_t value_length;
	size_t count;
	int named;
	int differ;
	int unsafe_value;

	/* Counts the header's lines and remembers whether the last one says unsafe-none. */
	count = 0U;
	unsafe_value = 0;
	line = headers;
	while (line != NULL && length != 0U) {
		end = memchr(line, '\n', length);
		if (end == NULL) {
			line_length = length;
		} else {
			line_length = (size_t)(end - line);
		}

		/* The header's name, whatever its case. */
		named = 0;
		if (line_length >= sizeof(name) - 1U)
			named = http_policy_word(line, sizeof(name) - 1U, name);
		if (named) {
			/* The value without the blanks around it. */
			value = line + sizeof(name) - 1U;
			value_length = line_length - (sizeof(name) - 1U);
			while (value_length != 0U && (*value == ' ' || *value == '\t')) {
				value++;
				value_length--;
			}
			while (value_length != 0U && (value[value_length - 1U] == ' ' || value[value_length - 1U] == '\t'))
				value_length--;

			/* The value is compared with its case. */
			unsafe_value = 0;
			if (value_length == sizeof(unsafe) - 1U) {
				differ = memcmp(value, unsafe, value_length);
				if (differ == 0)
					unsafe_value = 1;
			}
			count++;
		}

		/* The next line. */
		if (end == NULL)
			break;
		length -= line_length + 1U;
		line = end + 1;
	}

	/* No header at all, or the single value unsafe-none, is no policy. */
	if (count == 0U)
		return 0;
	if (count == 1U && unsafe_value)
		return 0;

	/* Succeeded: the response has a policy. */
	return 1;
}

/*
 * Tells whether a response's Cross-Origin-Resource-Policy lets a document of
 * an origin (its text; "null" for an opaque one) use what is at its URL.  No
 * header, more than one, or a value that is neither same-origin nor same-site
 * (the case counts) lets every origin use it.  same-site keeps out another
 * origin at an IP address.
 * https://fetch.spec.whatwg.org/#cross-origin-resource-policy-header
 */
int
net_http_resource_allows(
	const char *headers,
	size_t headers_length,
	const char *origin,
	const char *url,
	size_t url_length)
{
	static const char name[] = "cross-origin-resource-policy:";
	struct net_url from;
	struct net_url to;
	const char *line;
	const char *end;
	const char *value;
	size_t line_length;
	size_t value_length;
	size_t length;
	unsigned count;
	int named;
	int differs;
	int same;
	int origin_only;
	int site_only;
	int allowed;
	int error;
	char last;

	/* Counts the header's lines, and remembers which of the two values that restrict the last one says. */
	count = 0U;
	origin_only = 0;
	site_only = 0;
	line = headers;
	length = headers_length;
	while (line != NULL && length != 0U) {
		end = memchr(line, '\n', length);
		line_length = end == NULL ? length : (size_t)(end - line);
		named = 0;
		if (line_length >= sizeof(name) - 1U)
			named = http_policy_word(line, sizeof(name) - 1U, name);
		if (named) {
			value = line + sizeof(name) - 1U;
			value_length = line_length - (sizeof(name) - 1U);
			while (value_length != 0U && (*value == ' ' || *value == '\t')) {
				value++;
				value_length--;
			}
			while (value_length != 0U && (value[value_length - 1U] == ' ' || value[value_length - 1U] == '\t'))
				value_length--;
			/* The values that restrict are told with their case. */
			origin_only = 0;
			if (value_length == sizeof("same-origin") - 1U) {
				differs = memcmp(value, "same-origin", value_length);
				origin_only = !differs;
			}
			site_only = 0;
			if (value_length == sizeof("same-site") - 1U) {
				differs = memcmp(value, "same-site", value_length);
				site_only = !differs;
			}
			count++;
		}
		if (end == NULL)
			break;
		length -= line_length + 1U;
		line = end + 1;
	}

	/* Several headers make a joined value, which is no known one. */
	if (count != 1U || (!origin_only && !site_only))
		return 1;

	/* What it is and who asks: an address or an origin that does not parse (an opaque one is "null") is kept out. */
	memset(&from, 0, sizeof(from));
	memset(&to, 0, sizeof(to));
	allowed = 0;
	error = net_url_parse(url, url_length, NULL, &to);
	if (error != 0)
		goto release_urls;
	error = net_url_parse(origin, strlen(origin), NULL, &from);
	if (error != 0)
		goto release_urls;

	/* The same origin may always use it. */
	same = net_url_same_origin(&from, &to);
	if (same) {
		allowed = 1;
		goto release_urls;
	}
	if (origin_only)
		goto release_urls;

	/* Of a same-site value, another origin at an IP address is kept out. */
	if (to.host == NULL || to.host[0] == '\0' || to.host[0] == '[')
		goto release_urls;
	last = to.host[strlen(to.host) - 1U];
	if (last >= '0' && last <= '9')
		goto release_urls;
	allowed = net_site_same(origin, &to);

release_urls:

	/* Both parsed addresses go. */
	net_url_release(&from);
	net_url_release(&to);

	/* Succeeded: allowed tells whether the origin may use it. */
	return allowed;
}

/*
 * Tells whether a response's Cross-Origin-Resource-Policy keeps it from the request it answers.  Only a no-cors request is
 * asked: a CORS one is judged by its own headers, and a document by its frame's rules.  initiator is the origin of the
 * document that asks (NULL: the browser itself, which nothing is kept from).
 */
int
net_http_resource_refused(
	int kind,
	int mode,
	const char *initiator,
	const struct net_url *url,
	const struct wb_buffer *headers)
{
	struct wb_buffer text;
	int judged;
	int allowed;
	int refused;
	int error;

	/* A picture, a script and a style sheet are no-cors requests unless they say another mode. */
	judged = mode == NET_MODE_NO_CORS;
	if (mode == 0)
		judged = kind == NET_FETCH_IMAGE || kind == NET_FETCH_SCRIPT || kind == NET_FETCH_STYLE;
	if (!judged || initiator == NULL || headers->length == 0U)
		return 0;

	/* The URL that answered, against which the asking origin is judged. */
	wb_buffer_init(&text);
	error = net_url_serialize(url, 0, &text);
	refused = 0;
	if (error == 0) {
		allowed = net_http_resource_allows((const char *)headers->data, headers->length, initiator, wb_buffer_string(&text), text.length);
		refused = !allowed;
	}
	wb_buffer_release(&text);

	/* Succeeded: whether the response is kept from it. */
	return refused;
}

/* Tells whether a scheme is one HTTP fetches: http or https. */
int
net_http_is_web(
	const char *scheme)
{
	int web;

	/* The two schemes. */
	web = http_is_web(scheme);
	return web;
}

/*
 * Starts the framing of a response with nothing read.
 */
void
net_http_framing_init(
	struct net_http_framing *framing)
{
	/* No headers, no body, not done. */
	memset(framing, 0, sizeof(*framing));
}

/*
 * Walks the bytes of a response read so far (raw, from its first byte) as
 * far as they go: the headers once they are complete (the status, the
 * length or the chunks, Connection), then the body, and sets done when the
 * response is complete.  A response whose body ends with the connection
 * is never done here (the end of the connection completes it), and its
 * connection is not kept.  Headers that grow past NET_HTTP_MAX_HEADERS
 * without their end are done too, with the connection not kept: the parse
 * refuses them.  The header lines of an interim response (1xx but 101) set
 * interim and nothing more (net_http_frame drops them and walks on).
 */
void
net_http_framing_update(
	struct net_http_framing *framing,
	const unsigned char *raw,
	size_t length)
{
	struct http_headers headers;
	const char *line;
	const char *limit;
	const char *newline;
	size_t header_end;
	size_t line_length;
	int status;
	int found;

	/* A byte of the response has been looked at; an interim response goes no further. */
	framing->walked = 1;
	if (framing->interim)
		return;

	/* The headers, once the empty line after them has come. */
	if (!framing->headers_done) {
		found = http_headers_end(raw, length, &framing->scanned, &header_end);
		if (!found) {
			if (length > NET_HTTP_MAX_HEADERS)
				framing->done = 1;
			return;
		}
		framing->headers_done = 1;
		framing->body_start = header_end;

		/* What the header lines after the status line say of where the response ends. */
		memset(&headers, 0, sizeof(headers));
		limit = (const char *)raw + header_end;
		newline = memchr(raw, '\n', header_end);
		for (line = newline + 1; line < limit; line = newline + 1) {
			newline = memchr(line, '\n', (size_t)(limit - line));
			if (newline == NULL)
				newline = limit;
			line_length = (size_t)(newline - line);
			if (line_length > 0 && line[line_length - 1U] == '\r')
				line_length--;
			http_frame_line(line, line_length, &headers);
		}

		/* An answer before the final one is not the response; 101 ends the exchange in its place. */
		status = 0;
		if (length >= 12U)
			status = (raw[9] - '0') * 100 + (raw[10] - '0') * 10 + (raw[11] - '0');
		if (status >= 100 && status < 200 && status != 101) {
			framing->interim = 1;
			return;
		}

		/* HTTP/1.1 keeps the connection unless it says close; 1.0 does not keep it. */
		framing->keep_alive = 0;
		if (length >= 8U && raw[7] == '1' && !headers.close)
			framing->keep_alive = 1;

		/* Lengths that differ are a fault, unless the chunks frame the body. */
		if (headers.conflict && !headers.chunked)
			framing->conflict = 1;

		/* A connection that changed its protocol carries no more requests. */
		if (status == 101)
			framing->keep_alive = 0;

		/* A status without a body. */
		if (status == 101 || status == 204 || status == 304) {
			framing->body_end = framing->body_start;
			framing->done = 1;
			return;
		}

		/* Chunks, a length (with no coding of the transfer), or the end of the connection. */
		if (headers.chunked) {
			framing->chunked = 1;
			framing->position = framing->body_start;
		} else if (headers.has_length && !headers.transfer) {
			framing->body_end = framing->body_start + headers.content_length;
		} else {
			/* The end of the connection ends the body, and the connection with it. */
			framing->until_close = 1;
			framing->keep_alive = 0;
		}

		/* A response that tells its end both ways leaves a connection that is not used again. */
		if (headers.transfer && headers.has_length)
			framing->keep_alive = 0;
	}

	/* A body cut by its length is complete when all of it has come. */
	if (!framing->chunked) {
		if (!framing->until_close && length >= framing->body_end)
			framing->done = 1;
		return;
	}

	/* Chunks: walked from where the walk stopped, with nothing put together, so nothing can fail. */
	(void)net_http_chunks_walk(&framing->chunks, raw, length, &framing->position, NULL);
	if (framing->chunks.state == NET_HTTP_CHUNK_DONE) {
		framing->body_end = framing->position;
		framing->done = 1;
	}

	/* Bytes that are no chunked body leave a connection that cannot carry another request. */
	if (framing->chunks.state == NET_HTTP_CHUNK_MALFORMED)
		framing->keep_alive = 0;
}

/*
 * Ends an answer to HEAD with its header lines, whatever length or chunks they
 * tell of; does nothing while the header lines are not whole.
 */
void
net_http_framing_headless(
	struct net_http_framing *framing)
{
	/* Only header lines that are whole say which answer this is. */
	if (!framing->headers_done)
		return;

	/* No body follows: nothing of the length or the chunks counts. */
	framing->chunked = 0;
	framing->until_close = 0;
	net_http_chunks_init(&framing->chunks);
	framing->body_end = framing->body_start;
	framing->done = 1;
}

/*
 * Says how a response ended, when its connection did or its walk stopped:
 * NET_HTTP_ENDED_WHOLE, _SHORT or _REFUSED.  A response no byte of which was
 * walked (HTTP/2, whose stream ends with its own error) is whole.
 */
int
net_http_framing_ended(
	const struct net_http_framing *framing)
{
	/* Nothing was walked, so nothing is known against it. */
	if (!framing->walked)
		return NET_HTTP_ENDED_WHOLE;

	/* Lengths that differ, or header lines that never ended, cannot be believed. */
	if (framing->conflict)
		return NET_HTTP_ENDED_REFUSED;
	if (!framing->headers_done && !framing->done)
		return NET_HTTP_ENDED_REFUSED;

	/* Bytes that are no chunked body cut the body where they are. */
	if (framing->chunks.state == NET_HTTP_CHUNK_MALFORMED)
		return NET_HTTP_ENDED_SHORT;

	/* All of it came, or only the end of the connection says where it ends. */
	if (framing->done || framing->until_close)
		return NET_HTTP_ENDED_WHOLE;

	/* The connection ended before the body did. */
	return NET_HTTP_ENDED_SHORT;
}

/*
 * Walks the bytes of a response read so far (raw, from its first byte) with
 * net_http_framing_update: the interim responses at its front are taken out
 * of raw, and an answer to HEAD (headless) ends with its header lines.
 * *interim_bytes counts what was taken out, across calls; more than the
 * largest header section of it is refused.  Returns 0 or EPROTO.
 */
int
net_http_frame(
	struct net_http_framing *framing,
	struct wb_buffer *raw,
	size_t *interim_bytes,
	int headless)
{
	const unsigned char *bytes;
	size_t dropped;

	/* A response no byte of which has come is not walked. */
	if (raw->length == 0)
		return 0;

	/* Past each interim response; they are taken out of raw at once, afterwards. */
	dropped = 0;
	for (;;) {
		bytes = raw->data;
		if (dropped != 0)
			bytes = raw->data + dropped;
		net_http_framing_update(framing, bytes, raw->length - dropped);
		if (!framing->interim)
			break;
		dropped += framing->body_start;
		if (*interim_bytes + dropped > NET_HTTP_MAX_HEADERS)
			return EPROTO;
		net_http_framing_init(framing);
	}

	/* The final response moves to the front (with the NUL after it). */
	if (dropped != 0) {
		memmove(raw->data, raw->data + dropped, raw->length - dropped + 1U);
		raw->length -= dropped;
		*interim_bytes += dropped;
	}

	/* An answer to HEAD has no body. */
	if (headless)
		net_http_framing_headless(framing);

	/* A body of a known length has room made for what is still to come, before the buffer is full. */
	if (framing->headers_done && !framing->done && !framing->conflict && framing->body_end > raw->length &&
	    raw->capacity - raw->length < HTTP_ROOM_LOW)
		http_make_room(raw, framing->body_end, raw->length);

	/* Succeeded: the framing says how far the response goes. */
	return 0;
}

/*
 * Starts a walk through a chunked body at its first size line.
 */
void
net_http_chunks_init(
	struct net_http_chunks *chunks)
{
	/* No size read, nothing left of a chunk. */
	memset(chunks, 0, sizeof(*chunks));
}

/*
 * Walks a chunked body's bytes from *at, where the walk stopped, as far as the
 * length bytes of raw go: each size line, the chunk's bytes and the end of
 * their line, then, after the zero chunk, the trailers and the empty line that
 * ends the response (the state is then NET_HTTP_CHUNK_DONE, and *at is past
 * it).  The chunks' bytes are appended to out (NULL: they are only walked).
 * Bytes that are no chunked body stop the walk for good, with the state
 * NET_HTTP_CHUNK_MALFORMED.  Returns 0, or ENOMEM.
 */
int
net_http_chunks_walk(
	struct net_http_chunks *chunks,
	const unsigned char *raw,
	size_t length,
	size_t *at,
	struct wb_buffer *out)
{
	size_t take;
	int digit;
	int c;
	int error;

	/* Each byte from where the walk stopped, until the response ends or cannot be one. */
	while (*at < length && chunks->state != NET_HTTP_CHUNK_DONE && chunks->state != NET_HTTP_CHUNK_MALFORMED) {
		/* The chunk's bytes, as many as have come, all at once. */
		if (chunks->state == NET_HTTP_CHUNK_DATA) {
			take = length - *at;
			if (take > chunks->left)
				take = chunks->left;
			if (out != NULL) {
				error = wb_buffer_append(out, raw + *at, take);
				if (error != 0)
					return error;
			}
			*at += take;
			chunks->left -= take;
			if (chunks->left == 0) {
				chunks->state = NET_HTTP_CHUNK_TAIL;
				chunks->line = 0;
			}
			continue;
		}

		/* Every other step reads a byte. */
		c = raw[*at];

		/* The digits of the size; what follows them is the rest of the line. */
		if (chunks->state == NET_HTTP_CHUNK_SIZE) {
			digit = http_hex_digit(c);
			if (digit < 0) {
				chunks->state = NET_HTTP_CHUNK_LINE;
				if (!chunks->digits)
					chunks->state = NET_HTTP_CHUNK_MALFORMED;
				continue;
			}

			/* A size past the longest body, or a line too long, is refused before the size can wrap. */
			chunks->line++;
			if (chunks->left > HTTP_LENGTH_MAX / 16U || chunks->line > HTTP_CHUNK_LINE_MAX) {
				chunks->state = NET_HTTP_CHUNK_MALFORMED;
				continue;
			}
			chunks->left = chunks->left * 16U + (size_t)digit;
			chunks->digits = 1;
			(*at)++;
			continue;
		}

		/* The rest of the size line: spaces, or an extension, then its LF; a size of 0 is the last chunk. */
		if (chunks->state == NET_HTTP_CHUNK_LINE) {
			chunks->line++;
			if (chunks->line > HTTP_CHUNK_LINE_MAX) {
				chunks->state = NET_HTTP_CHUNK_MALFORMED;
				continue;
			}
			if (c == '\n') {
				chunks->state = NET_HTTP_CHUNK_DATA;
				if (chunks->left == 0) {
					chunks->state = NET_HTTP_CHUNK_TRAILER;
					chunks->line = 0;
					chunks->blank = 1;
				}
			} else if (c == ';') {
				chunks->extension = 1;
			} else if (!chunks->extension && c != ' ' && c != '\t' && c != '\r') {
				chunks->state = NET_HTTP_CHUNK_MALFORMED;
			}
			(*at)++;
			continue;
		}

		/* After the chunk's bytes, CR LF or LF and nothing else; then the next size line. */
		if (chunks->state == NET_HTTP_CHUNK_TAIL) {
			if (c == '\n') {
				chunks->state = NET_HTTP_CHUNK_SIZE;
				chunks->digits = 0;
				chunks->extension = 0;
				chunks->line = 0;
			} else if (c == '\r' && chunks->line == 0) {
				chunks->line = 1;
			} else {
				chunks->state = NET_HTTP_CHUNK_MALFORMED;
			}
			(*at)++;
			continue;
		}

		/* The trailers, which are not used, within the size of a header section; the empty line ends the response. */
		chunks->line++;
		if (chunks->line > NET_HTTP_MAX_HEADERS) {
			chunks->state = NET_HTTP_CHUNK_MALFORMED;
			continue;
		}
		if (c == '\n') {
			if (chunks->blank)
				chunks->state = NET_HTTP_CHUNK_DONE;
			chunks->blank = 1;
		} else if (c != '\r') {
			chunks->blank = 0;
		}
		(*at)++;
	}

	/* Succeeded: the walk has gone as far as the bytes. */
	return 0;
}

/* The value of a hexadecimal digit, or -1 for any other byte. */
static int
http_hex_digit(
	int c)
{
	/* A decimal digit, or a letter from a to f in either case. */
	if (c >= '0' && c <= '9')
		return c - '0';
	if ((c | 0x20) >= 'a' && (c | 0x20) <= 'f')
		return (c | 0x20) - 'a' + 10;

	/* Not a digit. */
	return -1;
}

/* Tells whether the Origin header in headers is same-origin with url (0 when missing, null, or unparseable). */
int
net_http_header_origin_same(
	const struct net_url *url,
	const char *headers)
{
	struct net_url origin_url;
	const char *line;
	const char *end;
	const char *val;
	const char *val_end;
	size_t len;
	int same;
	int error;

	if (url == NULL || headers == NULL)
		return 0;
	line = headers;
	while (*line != '\0') {
		end = strchr(line, '\n');
		if (end == NULL)
			end = line + strlen(line);
		len = (size_t)(end - line);
		if (len >= 7U && strncasecmp(line, "Origin:", 7U) == 0) {
			val = line + 7U;
			val_end = end;
			while (val < val_end && (*val == ' ' || *val == '\t'))
				val++;
			while (val_end > val && (val_end[-1] == '\r' || val_end[-1] == ' ' || val_end[-1] == '\t'))
				val_end--;
			if ((size_t)(val_end - val) == 4U && strncmp(val, "null", 4U) == 0)
				return 0;
			error = net_url_parse(val, (size_t)(val_end - val), NULL, &origin_url);
			if (error != 0)
				return 0;
			same = net_url_same_origin(&origin_url, url);
			net_url_release(&origin_url);
			return same;
		}
		line = *end == '\n' ? end + 1 : end;
	}
	return 0;
}

/* Allocates a copy of headers with any Origin header replaced by "Origin: null\r\n" (or appended if absent). */
int
net_http_header_origin_null(
	const char *headers,
	char **out)
{
	struct wb_buffer buf;
	const char *line;
	const char *end;
	const char *next;
	size_t len;
	int seen;
	int error;

	*out = NULL;
	wb_buffer_init(&buf);
	seen = 0;
	error = 0;
	line = headers != NULL ? headers : "";
	while (*line != '\0' && error == 0) {
		end = strchr(line, '\n');
		if (end == NULL) {
			end = line + strlen(line);
			next = end;
		} else {
			next = end + 1;
		}
		len = (size_t)(end - line);
		if (len >= 7U && strncasecmp(line, "Origin:", 7U) == 0) {
			if (!seen) {
				error = wb_buffer_append_string(&buf, "Origin: null\r\n");
				seen = 1;
			}
		} else {
			error = wb_buffer_append(&buf, line, (size_t)(next - line));
		}
		line = next;
	}
	if (error == 0 && !seen)
		error = wb_buffer_append_string(&buf, "Origin: null\r\n");
	if (error == 0) {
		*out = strdup(wb_buffer_string(&buf));
		if (*out == NULL)
			error = ENOMEM;
	}
	wb_buffer_release(&buf);
	return error;
}

/* Finds the first value of header name (lowercase) in newline-separated headers. */
static const char *
http_headers_find(
	const char *headers,
	size_t length,
	const char *name,
	size_t *value_length)
{
	const char *at;
	const char *end;
	const char *nl;
	const char *value;
	size_t line_length;

	if (headers == NULL)
		return NULL;
	at = headers;
	end = headers + length;
	while (at < end) {
		nl = memchr(at, '\n', (size_t)(end - at));
		line_length = nl != NULL ? (size_t)(nl - at) : (size_t)(end - at);
		if (line_length > 0 && at[line_length - 1U] == '\r')
			line_length--;
		if (http_header_value(at, line_length, name, &value, value_length))
			return value;
		if (nl == NULL)
			break;
		at = nl + 1;
	}
	return NULL;
}

/* Finds the sole value of header name (lowercase) in newline-separated headers; returns NULL when absent or duplicated. */
static const char *
http_headers_find_single(
	const char *headers,
	size_t length,
	const char *name,
	size_t *value_length)
{
	const char *at;
	const char *end;
	const char *nl;
	const char *found;
	const char *value;
	size_t found_length;
	size_t line_length;
	size_t vlen;

	if (headers == NULL)
		return NULL;
	found = NULL;
	found_length = 0;
	at = headers;
	end = headers + length;
	while (at < end) {
		nl = memchr(at, '\n', (size_t)(end - at));
		line_length = nl != NULL ? (size_t)(nl - at) : (size_t)(end - at);
		if (line_length > 0 && at[line_length - 1U] == '\r')
			line_length--;
		if (http_header_value(at, line_length, name, &value, &vlen)) {
			if (found != NULL)
				return NULL;
			found = value;
			found_length = vlen;
		}
		if (nl == NULL)
			break;
		at = nl + 1;
	}
	if (found != NULL)
		*value_length = found_length;
	return found;
}

/* Tells whether response headers permit a CORS read from origin (serialized; "null" for an opaque origin). */
int
net_cors_allows_origin(
	const char *origin,
	const char *headers,
	size_t length,
	int credentials)
{
	const char *value;
	size_t value_length;
	int allowed;

	/* Fetch CORS check: header list get combines duplicate lines with ", ", which cannot match an origin, "*", or "true". */
	if (origin == NULL || headers == NULL)
		return 0;
	value = http_headers_find_single(headers, length, "access-control-allow-origin", &value_length);
	if (value == NULL)
		return 0;
	if (!credentials && value_length == 1U && value[0] == '*')
		return 1;
	allowed = value_length == strlen(origin) && memcmp(value, origin, value_length) == 0;
	if (allowed && credentials) {
		value = http_headers_find_single(headers, length, "access-control-allow-credentials", &value_length);
		allowed = value != NULL && value_length == 4U && memcmp(value, "true", 4U) == 0;
	}
	return allowed;
}

/* Tells whether a CORS redirect response from url may be followed. */
int
net_http_cors_redirect_allowed(
	const struct net_url *url,
	const char *req_headers,
	int origin_changes,
	int origin_tainted,
	int credentials,
	const char *resp_headers,
	size_t resp_headers_length)
{
	const char *origin_value;
	size_t origin_length;
	struct wb_buffer origin_buf;
	const char *origin;
	int allowed;

	/* Same-origin first hop requires no CORS check on the redirect response. */
	if (origin_changes == 0 && !origin_tainted && net_http_header_origin_same(url, req_headers))
		return 1;

	/* Cross-origin or opaque-origin hop: verify the redirect response against the sent Origin (or "null"). */
	wb_buffer_init(&origin_buf);
	origin = "null";
	if (!origin_tainted && req_headers != NULL) {
		origin_value = http_headers_find(req_headers, strlen(req_headers), "origin", &origin_length);
		if (origin_value != NULL && origin_length > 0) {
			if (wb_buffer_append(&origin_buf, origin_value, origin_length) != 0) {
				wb_buffer_release(&origin_buf);
				return 0;
			}
			origin = wb_buffer_string(&origin_buf);
		}
	}
	allowed = net_cors_allows_origin(origin, resp_headers, resp_headers_length,
	    credentials == NET_CREDENTIALS_INCLUDE);
	wb_buffer_release(&origin_buf);
	return allowed;
}

/* Tells whether a CORS redirect from current to next is refused because next includes credentials. */
int
net_http_cors_redirect_credentials_refused(
	const struct net_url *current,
	const struct net_url *next,
	const char *req_headers,
	int origin_changes,
	int origin_tainted)
{
	int cors_tainted;

	/* Fetch HTTP-redirect fetch: only location URLs that include credentials can be rejected here. */
	if (!net_url_includes_credentials(next))
		return 0;

	/* Response tainting is "cors" once a cross-origin hop or taint has occurred. */
	cors_tainted = origin_changes > 0 || origin_tainted ||
	    !net_http_header_origin_same(current, req_headers);
	if (cors_tainted)
		return 1;

	/* Mode "cors" with credentials in locationURL whose origin differs from request's origin. */
	if (!net_http_header_origin_same(next, req_headers))
		return 1;
	return 0;
}

/* Fetches a URL and follows its redirects, asking check (with rules; NULL for none) of each next one. */
static int
http_follow(
	struct net_cookie_jar *jar,
	const char *url_text,
	const struct net_send *send,
	int (*check)(const char *rules, const struct net_url *next),
	const char *rules,
	struct net_response *response)
{
	struct net_send again;
	const struct net_send *current;
	struct net_url url;
	struct net_url next;
	struct wb_buffer location;
	struct wb_buffer stopped;
	char *kept_lines;
	char *tainted_lines;
	int redirects;
	int is_web;
	int redirected;
	int refused;
	int hop_policy;
	int same;
	int error;

	/* The URL (and no TLS failure yet: the empty response has no reason). */
	net_response_init(response);
	error = net_url_parse(url_text, strlen(url_text), NULL, &url);
	if (error != 0)
		return error;

	/* What a document that came over https asks for is asked for securely. */
	if (send != NULL)
		error = net_http_secure_url(http_fetch_kind, send->from_secure, &url);
	if (error != 0) {
		net_url_release(&url);
		return error;
	}

	/* A request that sends no cookies leaves the jar out. */
	if (send != NULL && send->credentials == NET_CREDENTIALS_OMIT)
		jar = NULL;

	/* Each request, then the next one a redirect names. */
	wb_buffer_init(&location);
	wb_buffer_init(&stopped);
	kept_lines = NULL;
	refused = 0;
	current = send;
	for (redirects = 0;; redirects++) {
		/* Only http and https. */
		is_web = net_http_is_web(url.scheme);
		if (!is_web) {
			error = EPROTONOSUPPORT;
			break;
		}

		/* The request and its response. */
		wb_buffer_clear(&location);
		error = http_request(jar, &url, current, response, &location);
		if (error != 0)
			break;

		/* Its Cross-Origin-Resource-Policy may keep it from the document that asks, a redirect too. */
		if (current != NULL)
			refused = net_http_resource_refused(http_fetch_kind, current->mode, current->cookie_initiator, &url, &response->headers);
		if (refused) {
			error = EACCES;
			break;
		}

		/* A redirect with a place to go is followed, unless the request takes it as its response; anything else is the response. */
		redirected = net_http_is_redirect(response->status);
		if (!redirected || location.length == 0 || (current != NULL && current->redirect == NET_REDIRECT_MANUAL))
			break;
		if (redirects == NET_HTTP_REDIRECTS) {
			error = ELOOP;
			break;
		}

		/* A CORS fetch must pass a CORS check on every cross-origin redirect response before following it. */
		if (current != NULL && current->mode == NET_MODE_CORS &&
		    !net_http_cors_redirect_allowed(&url, current->headers,
		    response->origin_changes, response->origin_tainted, current->credentials,
		    wb_buffer_string(&response->headers), response->headers.length)) {
			error = EACCES;
			break;
		}

		/* The method after a redirect. */
		if (current != NULL && (response->status == 303 || ((response->status == 301 || response->status == 302)
		    && current->method != NULL && strcmp(current->method, "POST") == 0))) {
			/* The header lines that described the body go with it, from a copy of them. */
			if (current->headers != NULL && kept_lines == NULL) {
				kept_lines = strdup(current->headers);
				if (kept_lines == NULL) {
					error = ENOMEM;
					break;
				}
			}
			if (kept_lines != NULL)
				net_http_drop_body_headers(kept_lines);
			again = *current;
			again.method = NULL;
			again.headers = kept_lines;
			again.body = NULL;
			again.body_length = 0;
			again.once = 0;
			current = &again;
		}

		/* The next URL, resolved against this one. */
		error = net_url_parse(wb_buffer_string(&location), location.length, &url, &next);
		if (error != 0)
			break;

		/* Fetch HTTP-redirect fetch: reject credentials in Location for cross-origin or CORS-tainted CORS fetches. */
		if (current != NULL && current->mode == NET_MODE_CORS &&
		    net_http_cors_redirect_credentials_refused(&url, &next, current->headers,
		    response->origin_changes, response->origin_tainted)) {
			net_url_release(&next);
			error = EACCES;
			break;
		}

		/* A document that came over https is not led to an insecure address. */
		if (current != NULL)
			error = net_http_secure_url(http_fetch_kind, current->from_secure, &next);
		if (error != 0) {
			net_url_release(&next);
			break;
		}

		/* It is asked of the rules before anything goes to it; a refused one ends the fetch. */
		if (check != NULL && rules != NULL && check(rules, &next)) {
			error = net_url_serialize(&next, 0, &stopped);
			net_url_release(&next);
			if (error == 0)
				error = EPERM;
			break;
		}

		/* The fragment of this URL goes on when the next has none. */
		error = net_http_redirect_fragment(&url, &next);
		if (error != 0) {
			net_url_release(&next);
			break;
		}

		/* Each hop is counted, and whether its response had an opener policy. */
		response->redirects++;
		hop_policy = net_http_opener_policy_present((const char *)response->headers.data, response->headers.length);
		if (hop_policy)
			response->opener_policy_hops++;

		/* A hop to another origin is counted: a CORS fetch that left its origin stays one. */
		if (!net_url_same_origin(&url, &next))
			response->origin_changes++;
		if (current != NULL && current->mode == NET_MODE_CORS &&
		    !net_url_same_origin(&url, &next) && !net_http_header_origin_same(&url, current->headers)) {
			response->origin_tainted = 1;
			tainted_lines = NULL;
			error = net_http_header_origin_null(current->headers, &tainted_lines);
			if (error != 0) {
				net_url_release(&next);
				break;
			}
			free(kept_lines);
			kept_lines = tainted_lines;
			again = *current;
			again.headers = kept_lines;
			current = &again;
		}
		if (current != NULL && current->credentials == NET_CREDENTIALS_SAME_ORIGIN && !net_url_same_origin(&url, &next))
			jar = NULL;

		/* Its origin is told to no other origin it is redirected to. */
		if (current != NULL && current->origin != NULL) {
			same = net_url_same_origin(&url, &next);
			if (!same) {
				again = *current;
				again.origin = "null";
				current = &again;
			}
		}
		net_url_release(&url);
		url = next;
	}

	/* The final URL, which relative URLs in the page resolve against. */
	if (error == 0)
		error = net_url_serialize(&url, 0, &response->url);
	net_url_release(&url);
	wb_buffer_release(&location);
	free(kept_lines);
	if (error != 0) {
		net_response_release(response);

		/* A refused redirect leaves only the URL it was going to. */
		if (error == EPERM && stopped.length != 0) {
			net_response_init(response);
			response->url = stopped;
			wb_buffer_init(&stopped);
		}
		wb_buffer_release(&stopped);
		return error;
	}

	/* Succeeded: the response is there. */
	return 0;
}

/*
 * Sends one GET and reads its response; a redirect's Location goes to
 * location.  When the engine records its exchanges the response's bytes
 * and its body are written (record.h), and when it replays them the bytes
 * of the recording are the response, with nothing sent.
 */
static int
http_request(
	struct net_cookie_jar *jar,
	const struct net_url *url,
	const struct net_send *send,
	struct net_response *response,
	struct wb_buffer *location)
{
	struct http_connection connection;
	struct net_http_framing framing;
	struct wb_buffer request;
	struct wb_buffer raw;
	struct wb_buffer url_text;
	const char *method;
	const unsigned char *body;
	size_t body_length;
	size_t interim_bytes;
	long number;
	int kind;
	int headless;
	int differs;
	int ended;
	int recording;
	int replaying;
	int is_https;
	int error;

	/* The request's text. */
	wb_buffer_init(&request);
	wb_buffer_init(&raw);
	wb_buffer_init(&url_text);
	kind = http_fetch_kind;
	if (send != NULL && !send->keep_kind)
		kind = NET_FETCH_SCRIPT_API;
	error = net_http_request_text_send(jar, url, &request, 0, NULL, kind, send);
	if (error != 0) {
		wb_buffer_release(&request);
		return error;
	}

	/* The request is counted (a synchronous one has no timing of its steps). */
	wb_stats_add(WB_STAT_NET_REQUESTS_COUNT, 1);

	/* What is recorded or replayed of the request: its method, URL and body. */
	method = NULL;
	body = NULL;
	body_length = 0;
	if (send != NULL) {
		method = send->method;
		body = send->body;
		body_length = send->body_length;
	}
	number = -1;
	recording = net_record_recording();
	replaying = net_record_replaying();
	if (recording || replaying) {
		error = net_url_serialize(url, 0, &url_text);
		if (error != 0) {
			wb_buffer_release(&request);
			wb_buffer_release(&url_text);
			return error;
		}
	}

	/* The connection, and TLS over it for https. */
	connection.tls = NULL;
	connection.socket = WB_OS_SOCKET_NONE;
	if (replaying) {
		/* The recording answers: nothing is connected or sent. */
		error = net_record_replay(method, wb_buffer_string(&url_text), body, body_length, &raw);
	} else {
		error = http_connect(url, &connection.socket);
		is_https = !strcmp(url->scheme, "https");
		if (error == 0 && is_https)
			error = net_tls_open(connection.socket, url->host, response->reason, &connection.tls);

		/* The request and everything the server sends until it closes. */
		if (error == 0)
			error = http_send_all(&connection, request.data, request.length);
		if (error == 0)
			error = http_receive_all(&connection, &raw);
		if (error == 0)
			wb_stats_add(WB_STAT_NET_RAW_BYTES, (int64_t)raw.length);
	}

	/* Why the connection failed, kept before it closes. */
	if (error != 0 && connection.tls != NULL)
		snprintf(response->reason, sizeof(response->reason), "%s", net_tls_reason(connection.tls));
	net_tls_close(connection.tls);
	wb_os_socket_close(connection.socket);

	/* The request was sent. */
	wb_buffer_release(&request);

	/* The response walked as the loader walks it: interim answers dropped, an answer to HEAD ended with its header lines. */
	headless = 0;
	if (method != NULL) {
		differs = strcmp(method, "HEAD");
		if (differs == 0)
			headless = 1;
	}
	net_http_framing_init(&framing);
	interim_bytes = 0;
	if (error == 0)
		error = net_http_frame(&framing, &raw, &interim_bytes, headless);

	/* The bytes of the response, kept before they are parsed. */
	if (error == 0 && recording)
		number = net_record_exchange(method, wb_buffer_string(&url_text), body, body_length, &raw);

	/* A response that cannot be believed is not parsed. */
	ended = net_http_framing_ended(&framing);
	if (error == 0 && ended == NET_HTTP_ENDED_REFUSED)
		error = EPROTO;

	/* The response. */
	if (error == 0)
		error = net_http_parse_response(jar, url, net_cookie_context(url, send), &raw, response, location);
	wb_buffer_release(&raw);
	if (error != 0) {
		wb_buffer_release(&url_text);
		return error;
	}

	/* The decoded body of a recorded response. */
	if (recording)
		net_record_body(number, wb_buffer_string(&url_text), response);
	wb_buffer_release(&url_text);
	wb_stats_add(WB_STAT_NET_BODY_BYTES, (int64_t)response->body.length);

	/* A body that is not whole is of use only for a document or media, shown and played as far as it came. */
	if (ended == NET_HTTP_ENDED_SHORT && kind != NET_FETCH_DOCUMENT && kind != NET_FETCH_MEDIA)
		return ECONNABORTED;

	/* Succeeded: the response is read. */
	return 0;
}

/*
 * Looks up a URL's host and connects to its port: the addresses in turn, each
 * within NET_HTTP_CONNECT_STEP while another remains and all within
 * NET_HTTP_TIMEOUT; the connected socket is blocking.
 */
static int
http_connect(
	const struct net_url *url,
	wb_os_socket *socket)
{
	struct wb_os_addresses *found;
	char host[256];
	char port[16];
	size_t length;
	size_t count;
	size_t index;
	uint64_t deadline;
	int number;
	int status;
	int error;

	/* The host without an IPv6 address's brackets. */
	*socket = WB_OS_SOCKET_NONE;
	length = strlen(url->host);
	if (length >= sizeof(host))
		return ENAMETOOLONG;
	memcpy(host, url->host, length + 1U);
	if (length >= 2U && host[0] == '[') {
		memmove(host, host + 1, length - 2U);
		host[length - 2U] = '\0';
	}

	/* The port, or the scheme's. */
	number = net_url_default_port(url->scheme);
	if (url->port >= 0)
		number = url->port;
	snprintf(port, sizeof(port), "%d", number);

	/* The addresses of the host. */
	status = wb_os_resolve(host, port, &found);
	if (status != 0)
		return EHOSTUNREACH;

	/* The first that accepts a connection in its time; the socket is made blocking once connected. */
	error = ECONNREFUSED;
	count = wb_os_addresses_count(found);
	deadline = wb_os_monotonic_ns() + (uint64_t)NET_HTTP_TIMEOUT * 1000000U;
	for (index = 0; index < count; index++) {
		error = http_connect_one(found, index, index + 1U < count, deadline, socket);
		if (error == 0)
			break;
		*socket = WB_OS_SOCKET_NONE;
		if (error == ETIMEDOUT && wb_os_monotonic_ns() >= deadline)
			break;
	}

	/* The addresses are no longer needed. */
	wb_os_addresses_free(found);
	if (error != 0)
		return error;

	/* Succeeded: the connection is open. */
	return 0;
}

/* Connects to one address of a list within its time (a step when another address follows, else what is left). */
static int
http_connect_one(
	const struct wb_os_addresses *found,
	size_t index,
	int more,
	uint64_t deadline,
	wb_os_socket *socket)
{
	struct wb_os_poll_item waiting;
	uint64_t now;
	uint64_t until;
	uint64_t left;
	size_t ready;
	int error;

	/* The address's own end. */
	now = wb_os_monotonic_ns();
	until = deadline;
	if (more && now + (uint64_t)NET_HTTP_CONNECT_STEP * 1000000U < deadline)
		until = now + (uint64_t)NET_HTTP_CONNECT_STEP * 1000000U;

	/* A non-blocking connect, waited for (a wait a signal cut short is begun again). */
	error = wb_os_socket_connect(found, index, 0, socket);
	while (error == EINPROGRESS) {
		now = wb_os_monotonic_ns();
		if (now >= until) {
			error = ETIMEDOUT;
			break;
		}
		left = (until - now + 999999U) / 1000000U;
		waiting.socket = *socket;
		waiting.wants = WB_OS_POLL_WRITABLE;
		waiting.found = 0;
		error = wb_os_poll(&waiting, 1U, (int)left, &ready);
		if (error != 0)
			break;
		error = EINPROGRESS;
		if (ready != 0)
			error = wb_os_socket_connect_result(*socket);
	}

	/* Connected: the sends, the reads and TLS that follow wait. */
	if (error == 0)
		error = wb_os_socket_set_blocking(*socket, 1);
	if (error != 0) {
		wb_os_socket_close(*socket);
		*socket = WB_OS_SOCKET_NONE;
		return error;
	}

	/* Succeeded: the socket is connected and blocking. */
	return 0;
}

/* Sends all of a buffer, over TLS or the socket (a closed connection does not raise SIGPIPE). */
static int
http_send_all(
	const struct http_connection *connection,
	const unsigned char *bytes,
	size_t length)
{
	size_t sent;
	size_t done;
	int error;

	/* TLS sends it all itself. */
	if (connection->tls != NULL) {
		error = net_tls_write(connection->tls, bytes, length);
		if (error != 0)
			return error;

		/* Succeeded: the request is sent over TLS. */
		return 0;
	}

	/* Until everything is sent (a send cut by a signal is tried again by the layer). */
	for (done = 0; done < length; done += sent) {
		error = wb_os_socket_send(connection->socket, bytes + done, length - done, &sent);
		if (error != 0)
			return error;
	}

	/* Succeeded: the request is sent. */
	return 0;
}

/* Reads until the server closes the connection (or the response grows too large, or the server falls silent). */
static int
http_receive_all(
	const struct http_connection *connection,
	struct wb_buffer *raw)
{
	struct wb_os_poll_item waiting;
	unsigned char chunk[16384];
	uint64_t started;
	uint64_t waited;
	size_t received;
	size_t ready;
	int pending;
	int error;

	/* Each read, after waiting for the connection to be readable (unless TLS already holds bytes). */
	for (;;) {
		pending = 0;
		if (connection->tls != NULL)
			pending = net_tls_pending(connection->tls);
		if (!pending) {
			waiting.socket = connection->socket;
			waiting.wants = WB_OS_POLL_READABLE;
			waiting.found = 0;
			started = wb_os_monotonic_ns();
			error = wb_os_poll(&waiting, 1U, NET_HTTP_TIMEOUT, &ready);
			if (error != 0)
				return error;

			/* Nothing in time is the end; a wait a signal cut short is begun again. */
			waited = wb_os_monotonic_ns() - started;
			if (ready == 0 && waited >= (uint64_t)NET_HTTP_TIMEOUT * 1000000U)
				return ETIMEDOUT;
			if (ready == 0)
				continue;
		}

		/* The bytes, or the end of the response. */
		error = http_receive(connection, chunk, sizeof(chunk), &received);
		if (error == EINTR)
			continue;
		if (error != 0)
			return error;
		if (received == 0)
			break;
		if (raw->length + received > NET_HTTP_MAX_RESPONSE)
			return EFBIG;
		error = wb_buffer_append(raw, chunk, received);
		if (error != 0)
			return error;
	}

	/* Succeeded: the whole response is read. */
	return 0;
}

/* Reads what is there, over TLS or the socket; *received is 0 at the end of the connection. */
static int
http_receive(
	const struct http_connection *connection,
	unsigned char *bytes,
	size_t length,
	size_t *received)
{
	int error;

	/* TLS decrypts. */
	if (connection->tls != NULL) {
		error = net_tls_read(connection->tls, bytes, length, received);
		if (error != 0)
			return error;

		/* Succeeded: *received bytes (0 at the end). */
		return 0;
	}

	/* The socket's bytes. */
	error = wb_os_socket_receive(connection->socket, bytes, length, received);
	if (error != 0)
		return error;

	/* Succeeded: *received bytes (0 at the end). */
	return 0;
}

/* Tells whether a scheme is one the fetch speaks: http or https. */
static int
http_is_web(
	const char *scheme)
{
	int differs;

	/* The two schemes. */
	differs = strcmp(scheme, "http");
	if (differs == 0)
		return 1;
	differs = strcmp(scheme, "https");
	if (differs == 0)
		return 1;

	/* Any other scheme. */
	return 0;
}

/*
 * Parses a whole response: the status line, the headers (cookies kept in
 * the jar, NULL for none; a redirect's Location into location), and the
 * body (cut by its length or decoded from chunks).  A header section larger
 * than NET_HTTP_MAX_HEADERS is EMSGSIZE.
 */
int
net_http_parse_response(
	struct net_cookie_jar *jar,
	const struct net_url *url,
	int cookie_context,
	const struct wb_buffer *raw,
	struct net_response *response,
	struct wb_buffer *location)
{
	struct http_headers headers;
	const char *text;
	const char *line;
	const char *end;
	const char *newline;
	const unsigned char *body;
	size_t line_length;
	size_t body_length;
	int error;

	/* Nothing is left of a response parsed into it before (a redirect's): neither its body nor what its headers said. */
	wb_buffer_clear(&response->content_type);
	wb_buffer_clear(&response->body);
	wb_buffer_clear(&response->etag);
	wb_buffer_clear(&response->headers);
	response->max_age = -1;
	response->no_store = 0;
	response->no_cache = 0;
	response->undecoded = 0;

	/* The status line: HTTP/1.x, a space, the three digits. */
	text = (const char *)raw->data;
	error = http_status_line(text, raw->length, &response->status, &line);
	if (error != 0)
		return error;

	/* The headers, a line each, up to the empty line. */
	end = text + raw->length;
	memset(&headers, 0, sizeof(headers));
	error = 0;
	while (error == 0 && line < end) {
		/* The line without its CR LF; the empty one ends the headers. */
		newline = memchr(line, '\n', (size_t)(end - line));
		if (newline == NULL)
			newline = end;
		if ((size_t)(newline - text) + 1U > NET_HTTP_MAX_HEADERS) {
			error = EMSGSIZE;
			break;
		}
		line_length = (size_t)(newline - line);
		if (line_length > 0 && line[line_length - 1U] == '\r')
			line_length--;
		if (line_length == 0) {
			line = newline + 1;
			break;
		}

		/* The header, then the next line. */
		error = http_header(jar, url, cookie_context, line, line_length, response, location, &headers);
		line = newline + 1;
	}

	/* A buffer that could not grow, a cookie that could not be kept, or headers too large. */
	if (error != 0)
		return error;

	/* The body: chunks, a length, or the rest of the connection. */
	body = (const unsigned char *)line;
	body_length = 0;
	if (line < end)
		body_length = (size_t)(end - line);
	if (headers.chunked) {
		error = http_dechunk(body, body_length, &response->body);
	} else {
		if (headers.has_length && !headers.transfer && headers.content_length < body_length)
			body_length = headers.content_length;
		error = wb_buffer_append(&response->body, body, body_length);
	}

	/* A body in a content coding is decoded (gzip, zlib's deflate, brotli or zstd). */
	if (error == 0 && headers.encoding != HTTP_ENCODING_NONE)
		error = http_decode_body(headers.encoding, response);

	/* A buffer that could not grow. */
	if (error != 0)
		return error;

	/* Succeeded: the response is parsed. */
	return 0;
}

/*
 * Reads the head of a response whose body has not all come: raw is the
 * response from its status line, and length the bytes of its status line
 * and header lines with the empty line after them.  The body's decoding
 * facts go to head, and the header lines (a line each ending in LF, as
 * net_response keeps them: no Set-Cookie) to headers, which the caller
 * releases.  No cookie is kept.  Returns 0, EINVAL for a status line that
 * is not HTTP/1.x with three digits, or EMSGSIZE for headers too large.
 */
int
net_http_parse_head(
	const struct net_url *url,
	const unsigned char *raw,
	size_t length,
	struct net_http_head *head,
	struct wb_buffer *headers)
{
	struct net_response response;
	struct wb_buffer location;
	struct http_headers read;
	const char *text;
	const char *line;
	const char *end;
	const char *newline;
	size_t line_length;
	int error;

	/* The status line. */
	text = (const char *)raw;
	error = http_status_line(text, length, &head->status, &line);
	if (error != 0)
		return error;

	/* The header lines, up to the empty line. */
	net_response_init(&response);
	wb_buffer_init(&location);
	memset(&read, 0, sizeof(read));
	end = text + length;
	error = 0;
	while (error == 0 && line < end) {
		newline = memchr(line, '\n', (size_t)(end - line));
		if (newline == NULL)
			newline = end;
		if ((size_t)(newline - text) + 1U > NET_HTTP_MAX_HEADERS) {
			error = EMSGSIZE;
			break;
		}
		line_length = (size_t)(newline - line);
		if (line_length > 0 && line[line_length - 1U] == '\r')
			line_length--;
		if (line_length == 0)
			break;

		/* The header, with no jar to keep a cookie in. */
		error = http_header(NULL, url, 0, line, line_length, &response, &location, &read);
		line = newline + 1;
	}

	/* What the body's decoding needs. */
	head->chunked = read.chunked;
	head->coding = NET_HTTP_CODING_NONE;
	if (read.encoding == HTTP_ENCODING_GZIP)
		head->coding = NET_HTTP_CODING_GZIP;
	if (read.encoding == HTTP_ENCODING_DEFLATE)
		head->coding = NET_HTTP_CODING_DEFLATE;
	if (read.encoding == HTTP_ENCODING_BR)
		head->coding = NET_HTTP_CODING_BR;
	if (read.encoding == HTTP_ENCODING_ZSTD)
		head->coding = NET_HTTP_CODING_ZSTD;
	head->has_length = 0;
	if (read.has_length && !read.transfer)
		head->has_length = 1;
	head->length = read.content_length;

	/* The header lines go to the caller. */
	wb_buffer_release(&location);
	if (error == 0) {
		wb_buffer_release(headers);
		*headers = response.headers;
		wb_buffer_init(&response.headers);
	}
	net_response_release(&response);
	return error;
}

/*
 * Reads from a response's header lines (one "Name: value" and LF each, as
 * net_response keeps them) the type of its body (appended to content_type,
 * the last Content-Type header winning; nothing when there is none) and
 * whether a Cache-Control header says no-store, as the parse of the whole
 * response reads them.  Returns 0, or ENOMEM.
 */
int
net_http_header_facts(
	const char *headers,
	size_t length,
	struct wb_buffer *content_type,
	int *no_store)
{
	struct net_response control;
	const char *line;
	const char *end;
	const char *newline;
	const char *value;
	size_t line_length;
	size_t value_length;
	int found;
	int error;

	/* Nothing is said yet. */
	net_response_init(&control);
	wb_buffer_clear(content_type);
	error = 0;

	/* Each line. */
	line = headers;
	end = headers + length;
	while (error == 0 && line < end) {
		newline = memchr(line, '\n', (size_t)(end - line));
		if (newline == NULL)
			newline = end;
		line_length = (size_t)(newline - line);

		/* The type, the last one winning. */
		found = http_header_value(line, line_length, "content-type", &value, &value_length);
		if (found) {
			wb_buffer_clear(content_type);
			error = wb_buffer_append(content_type, value, value_length);
		}

		/* What caching the response may do. */
		found = http_header_value(line, line_length, "cache-control", &value, &value_length);
		if (found)
			http_cache_control(value, value_length, &control);
		line = newline + 1;
	}

	/* Succeeded or out of memory: the no-store directive as found. */
	*no_store = control.no_store;
	net_response_release(&control);
	return error;
}

/*
 * Reads the status line of a response (HTTP/1.x, a space, three digits) from
 * the first length bytes of text: the status, and where the header lines
 * begin.  Returns 0 or EINVAL.
 */
static int
http_status_line(
	const char *text,
	size_t length,
	int *status,
	const char **lines)
{
	const char *newline;
	int differs;

	/* HTTP/1.x, a space, the three digits. */
	if (length < 12U)
		return EINVAL;
	differs = strncmp(text, "HTTP/1.", 7);
	if (differs != 0 || text[8] != ' ')
		return EINVAL;
	*status = (text[9] - '0') * 100 + (text[10] - '0') * 10 + (text[11] - '0');

	/* The line's end: the header lines begin after it. */
	newline = memchr(text, '\n', length);
	if (newline == NULL)
		return EINVAL;
	*lines = newline + 1;
	return 0;
}

/*
 * Reads what a response's header lines say of its caching before its body
 * comes: raw is the response from its status line, and length the bytes of
 * its status line and header lines (the empty line after them may be
 * among them).  A field given more than once counts each time, as
 * net_http_parse_response reads it.  Returns 0, or EINVAL for a status
 * line that is not HTTP/1.x with three digits.
 */
int
net_http_peek_caching(
	const unsigned char *raw,
	size_t length,
	struct net_http_caching *caching)
{
	struct net_response control;
	struct http_headers facts;
	const char *text;
	const char *line;
	const char *limit;
	const char *newline;
	const char *value;
	size_t value_length;
	size_t line_length;
	size_t start;
	size_t end;
	int found;
	int differs;

	/* Nothing said yet: no max-age, no length. */
	memset(caching, 0, sizeof(*caching));
	caching->max_age = -1;

	/* The status line: HTTP/1.x, a space, the three digits. */
	text = (const char *)raw;
	if (length < 12U)
		return EINVAL;
	differs = strncmp(text, "HTTP/1.", 7);
	if (differs != 0 || text[8] != ' ')
		return EINVAL;
	caching->status = (text[9] - '0') * 100 + (text[10] - '0') * 10 + (text[11] - '0');

	/* Cache-Control, and where the response ends, are read as the parse reads them. */
	memset(&control, 0, sizeof(control));
	control.max_age = -1;
	memset(&facts, 0, sizeof(facts));

	/* Each header line after the status line, up to the empty line. */
	limit = text + length;
	newline = memchr(text, '\n', length);
	if (newline == NULL)
		newline = limit;
	for (line = newline + 1; line < limit; line = newline + 1) {
		newline = memchr(line, '\n', (size_t)(limit - line));
		if (newline == NULL)
			newline = limit;
		line_length = (size_t)(newline - line);
		if (line_length > 0 && line[line_length - 1U] == '\r')
			line_length--;
		if (line_length == 0)
			break;

		/* What caching the response may do. */
		found = http_header_value(line, line_length, "cache-control", &value, &value_length);
		if (found)
			http_cache_control(value, value_length, &control);

		/* An ETag that is not empty (the last one counts, as the parse keeps the last). */
		found = http_header_value(line, line_length, "etag", &value, &value_length);
		if (found)
			caching->etag = value_length != 0;

		/* The length of the body. */
		http_frame_line(line, line_length, &facts);

		/* A Vary that names * among its names. */
		found = http_header_value(line, line_length, "vary", &value, &value_length);
		start = 0;
		while (found && start < value_length) {
			while (start < value_length && (value[start] == ' ' || value[start] == '\t' || value[start] == ','))
				start++;
			end = start;
			while (end < value_length && value[end] != ',')
				end++;
			while (end > start && (value[end - 1U] == ' ' || value[end - 1U] == '\t'))
				end--;
			if (end - start == 1U && value[start] == '*')
				caching->vary_any = 1;
			while (start < value_length && value[start] != ',')
				start++;
		}
	}

	/* Succeeded: what the header lines say. */
	if (facts.has_length && !facts.transfer) {
		caching->has_length = 1;
		caching->length = facts.content_length;
	}
	caching->max_age = control.max_age;
	caching->no_store = control.no_store;
	caching->no_cache = control.no_cache;
	return 0;
}

/*
 * Reads what a header line (without its CR LF) says of where the response
 * ends: Content-Length, Transfer-Encoding and Connection.  Every reader of a
 * response's header lines goes through here.
 */
static void
http_frame_line(
	const char *line,
	size_t length,
	struct http_headers *headers)
{
	const char *value;
	size_t value_length;
	int found;
	int closes;

	/* The length of the body. */
	found = http_header_value(line, length, "content-length", &value, &value_length);
	if (found)
		http_number_list(value, value_length, headers);

	/* The coding of the transfer. */
	found = http_header_value(line, length, "transfer-encoding", &value, &value_length);
	if (found) {
		headers->transfer = 1;
		http_last_token(value, value_length, headers);
	}

	/* Whether the server closes the connection after this response. */
	found = http_header_value(line, length, "connection", &value, &value_length);
	if (found) {
		closes = http_has_token(value, value_length, "close");
		if (closes)
			headers->close = 1;
	}
}

/*
 * Takes the next member of a comma-separated value from *at, without the
 * spaces around it (it may be empty); 0 when there is no more.
 */
static int
http_list_member(
	const char *value,
	size_t length,
	size_t *at,
	const char **member,
	size_t *member_length)
{
	size_t start;
	size_t end;

	/* Past the last member. */
	if (*at > length)
		return 0;

	/* Up to the next comma. */
	start = *at;
	end = start;
	while (end < length && value[end] != ',')
		end++;
	*at = end + 1U;

	/* Without the spaces around it. */
	while (start < end && (value[start] == ' ' || value[start] == '\t'))
		start++;
	while (end > start && (value[end - 1U] == ' ' || value[end - 1U] == '\t'))
		end--;
	*member = value + start;
	*member_length = end - start;
	return 1;
}

/*
 * Reads a Content-Length line's value: a list of numbers, which must all be
 * the same as each other and as those of the other lines (else conflict).  A
 * line with a member that is no number says nothing.  A number past the
 * largest response is held at one past it, so that nothing added to it wraps.
 */
static void
http_number_list(
	const char *value,
	size_t length,
	struct http_headers *headers)
{
	const char *member;
	size_t member_length;
	size_t at;
	size_t index;
	size_t number;
	int has_comma;
	int has_valid;
	int has_bad;
	int bad;
	int more;

	/* Every member is digits; a comma-separated list mixing valid and invalid members conflicts. */
	has_comma = memchr(value, ',', length) != NULL;
	has_valid = 0;
	has_bad = 0;
	at = 0;
	for (;;) {
		more = http_list_member(value, length, &at, &member, &member_length);
		if (!more)
			break;
		bad = member_length == 0;
		for (index = 0; !bad && index < member_length; index++) {
			if (member[index] < '0' || member[index] > '9')
				bad = 1;
		}
		if (bad)
			has_bad = 1;
		else
			has_valid = 1;
	}
	if (has_bad) {
		if (has_comma && has_valid)
			headers->conflict = 1;
		return;
	}

	/* Each number against the one already told. */
	at = 0;
	for (;;) {
		more = http_list_member(value, length, &at, &member, &member_length);
		if (!more)
			break;
		number = 0;
		for (index = 0; index < member_length; index++) {
			if (number > (HTTP_LENGTH_MAX - 9U) / 10U) {
				number = HTTP_LENGTH_MAX;
				continue;
			}
			number = number * 10U + (size_t)(member[index] - '0');
		}
		if (!headers->has_length) {
			headers->content_length = number;
			headers->has_length = 1;
		} else if (number != headers->content_length) {
			headers->conflict = 1;
		}
	}
}

/* Reads a Transfer-Encoding line's value: the last coding named, in all the lines, says whether the body is chunked. */
static void
http_last_token(
	const char *value,
	size_t length,
	struct http_headers *headers)
{
	const char *member;
	size_t member_length;
	size_t at;
	int more;
	int differs;

	/* Each coding, in their order. */
	at = 0;
	for (;;) {
		more = http_list_member(value, length, &at, &member, &member_length);
		if (!more)
			break;
		if (member_length == 0)
			continue;
		differs = 1;
		if (member_length == 7U)
			differs = http_case_differs(member, "chunked", 7U);
		headers->chunked = 0;
		if (differs == 0)
			headers->chunked = 1;
	}
}

/* Tells whether a comma-separated value names a token, in either case. */
static int
http_has_token(
	const char *value,
	size_t length,
	const char *name)
{
	const char *member;
	size_t member_length;
	size_t name_length;
	size_t at;
	int more;
	int differs;

	/* Each member. */
	name_length = strlen(name);
	at = 0;
	for (;;) {
		more = http_list_member(value, length, &at, &member, &member_length);
		if (!more)
			break;
		if (member_length != name_length)
			continue;
		differs = http_case_differs(member, name, name_length);
		if (differs == 0)
			return 1;
	}

	/* Not named. */
	return 0;
}

/*
 * Looks, from *scanned, for the empty line that ends a header section: a LF
 * followed by a LF or by CR LF.  Nonzero with *end past it; else *scanned is
 * where the next look begins.
 */
static int
http_headers_end(
	const unsigned char *raw,
	size_t length,
	size_t *scanned,
	size_t *end)
{
	size_t at;

	/* Each LF, and what follows it as far as it has come. */
	for (at = *scanned; at < length; at++) {
		if (raw[at] != '\n')
			continue;
		if (at + 1U < length && raw[at + 1U] == '\n') {
			*end = at + 2U;
			return 1;
		}
		if (at + 2U < length && raw[at + 1U] == '\r' && raw[at + 2U] == '\n') {
			*end = at + 3U;
			return 1;
		}

		/* The bytes that tell have not come: the next look begins at this LF. */
		if (at + 2U >= length)
			break;
	}

	/* Not there yet. */
	*scanned = at;
	return 0;
}

/* Reads one header line: Content-Type, Content-Length, Transfer-Encoding, Location and Set-Cookie. */
static int
http_header(
	struct net_cookie_jar *jar,
	const struct net_url *url,
	int cookie_context,
	const char *line,
	size_t length,
	struct net_response *response,
	struct wb_buffer *location,
	struct http_headers *headers)
{
	const char *value;
	size_t value_length;
	int found;
	int error;

	/* Every header but the cookies (Set-Cookie and Set-Cookie2) is kept for a script, one a line. */
	error = 0;
	found = http_header_value(line, length, "set-cookie", &value, &value_length);
	if (!found)
		found = http_header_value(line, length, "set-cookie2", &value, &value_length);
	if (!found) {
		error = wb_buffer_append(&response->headers, line, length);
		if (error == 0)
			error = wb_buffer_append_byte(&response->headers, '\n');
	}

	/* The type of the body. */
	found = http_header_value(line, length, "content-type", &value, &value_length);
	if (found) {
		wb_buffer_clear(&response->content_type);
		error = wb_buffer_append(&response->content_type, value, value_length);
	}

	/* Where the response ends. */
	http_frame_line(line, length, headers);

	/* The content coding of the body. */
	found = http_header_value(line, length, "content-encoding", &value, &value_length);
	if (found && value_length == 4U && http_case_differs(value, "gzip", 4) == 0)
		headers->encoding = HTTP_ENCODING_GZIP;
	if (found && value_length == 6U && http_case_differs(value, "x-gzip", 6) == 0)
		headers->encoding = HTTP_ENCODING_GZIP;
	if (found && value_length == 7U && http_case_differs(value, "deflate", 7) == 0)
		headers->encoding = HTTP_ENCODING_DEFLATE;
	if (found && value_length == 2U && http_case_differs(value, "br", 2) == 0)
		headers->encoding = HTTP_ENCODING_BR;
	if (found && value_length == 4U && http_case_differs(value, "zstd", 4) == 0)
		headers->encoding = HTTP_ENCODING_ZSTD;

	/* Where a redirect goes. */
	found = http_header_value(line, length, "location", &value, &value_length);
	if (found && error == 0) {
		wb_buffer_clear(location);
		error = wb_buffer_append(location, value, value_length);
	}

	/* The client hints a secure site asks for. */
	found = http_header_value(line, length, "accept-ch", &value, &value_length);
	if (found && strcmp(url->scheme, "https") == 0)
		http_hint_store(url, value, value_length);

	/* A cookie to keep. */
	found = http_header_value(line, length, "set-cookie", &value, &value_length);
	if (found && error == 0)
		error = net_cookie_store(jar, url, cookie_context, value, value_length);

	/* What caching the response may do. */
	found = http_header_value(line, length, "cache-control", &value, &value_length);
	if (found)
		http_cache_control(value, value_length, response);

	/* The version the response is, for revalidating it. */
	found = http_header_value(line, length, "etag", &value, &value_length);
	if (found && error == 0) {
		wb_buffer_clear(&response->etag);
		error = wb_buffer_append(&response->etag, value, value_length);
	}

	/* A header that could not be kept fails. */
	if (error != 0)
		return error;

	/* Succeeded: the header is read. */
	return 0;
}

/* Finds a header's value on a line when the line is that header (the name in any case); nonzero when found. */
static int
http_header_value(
	const char *line,
	size_t length,
	const char *name,
	const char **value,
	size_t *value_length)
{
	size_t name_length;
	size_t index;
	size_t start;
	size_t end;
	int c;

	/* The name and a colon. */
	name_length = strlen(name);
	if (length <= name_length || line[name_length] != ':')
		return 0;
	for (index = 0; index < name_length; index++) {
		c = (unsigned char)line[index];
		if (c >= 'A' && c <= 'Z')
			c += 0x20;
		if (c != (unsigned char)name[index])
			return 0;
	}

	/* The value without the whitespace around it. */
	start = name_length + 1U;
	end = length;
	while (start < end && (line[start] == ' ' || line[start] == '\t'))
		start++;
	while (end > start && (line[end - 1U] == ' ' || line[end - 1U] == '\t'))
		end--;

	/* Succeeded: the value is found. */
	*value = line + start;
	*value_length = end - start;
	return 1;
}

/* Decodes a chunked body: the bytes of its chunks, as far as they are a chunked body. */
static int
http_dechunk(
	const unsigned char *body,
	size_t length,
	struct wb_buffer *out)
{
	struct net_http_chunks chunks;
	size_t at;
	int error;

	/* The chunks' bytes are no more than the body with its size lines. */
	http_make_room(out, length, length);

	/* The walk from the first size line. */
	net_http_chunks_init(&chunks);
	at = 0;
	error = net_http_chunks_walk(&chunks, body, length, &at, out);
	if (error != 0)
		return error;

	/* Succeeded: the body is decoded. */
	return 0;
}

/*
 * Makes a buffer large enough for the length it is expected to reach, so that
 * it is not grown and copied again and again as the bytes come.  came is how
 * many bytes have come from the server for it, which bounds what is believed
 * of the expected length.  Nothing depends on it: without the memory the
 * buffer grows as usual.
 */
static void
http_make_room(
	struct wb_buffer *buffer,
	size_t expected,
	size_t came)
{
	int error;

	/* Within the most taken at once (one byte less, for the NUL after the bytes). */
	if (came < HTTP_ROOM_MAX / HTTP_ROOM_TIMES && expected > came * HTTP_ROOM_TIMES)
		expected = came * HTTP_ROOM_TIMES;
	if (expected > HTTP_ROOM_MAX - 1U)
		expected = HTTP_ROOM_MAX - 1U;

	/* The buffer is as large already, or is grown as its bytes come. */
	if (expected <= buffer->length)
		return;
	error = wb_buffer_reserve(buffer, expected - buffer->length);
	if (error != 0)
		return;

	/* Its bytes, none perhaps, end with the NUL. */
	buffer->data[buffer->length] = '\0';
}

/*
 * Inflates a body's bytes (a zlib stream, or raw deflate after a gzip
 * header) into a buffer; EINVAL when they are no stream, EFBIG when the
 * result passes the largest response.
 */
static int
http_inflate(
	const unsigned char *bytes,
	size_t length,
	int window,
	struct wb_buffer *out)
{
	z_stream stream;
	unsigned char chunk[16384];
	int result;
	int error;

	memset(&stream, 0, sizeof(stream));
	if (inflateInit2(&stream, window) != Z_OK)
		return EINVAL;
	stream.next_in = (Bytef *)(uintptr_t)bytes;
	stream.avail_in = (uInt)length;
	error = 0;
	for (;;) {
		stream.next_out = chunk;
		stream.avail_out = sizeof(chunk);
		result = inflate(&stream, Z_FINISH);
		if (stream.avail_out != sizeof(chunk)) {
			/* A body inflated past what a fetch reads: it is refused. */
			if (out->length + (sizeof(chunk) - stream.avail_out) > NET_HTTP_MAX_RESPONSE) {
				error = EFBIG;
				break;
			}
			error = wb_buffer_append(out, chunk, sizeof(chunk) - stream.avail_out);
			if (error != 0)
				break;
		}
		if (result == Z_STREAM_END)
			break;
		if (result != Z_OK && result != Z_BUF_ERROR) {
			error = EINVAL;
			break;
		}
		if (result == Z_BUF_ERROR && stream.avail_out != 0) {
			/* Truncated input: what was inflated is kept. */
			break;
		}
	}
	inflateEnd(&stream);
	return error;
}

/* Decodes a response's body in place from its content coding. */
static int
http_decode_body(
	int encoding,
	struct net_response *response)
{
	struct wb_buffer decoded;
	const unsigned char *bytes;
	size_t length;
	size_t position;
	size_t inflated;
	unsigned flags;
	int streamed;
	int error;

	/* An empty body has nothing to decode. */
	bytes = response->body.data;
	length = response->body.length;
	if (length == 0)
		return 0;

	/* A coding with a decoder of its own. */
	streamed = net_decoder_knows(encoding);
	if (streamed) {
		error = http_decode_stream(encoding, response);
		return error;
	}

	/* A gzip member: the ten byte header, the optional fields, then raw deflate and an eight byte trailer. */
	wb_buffer_init(&decoded);
	error = 0;
	if (encoding == HTTP_ENCODING_GZIP) {
		if (length < 18U || bytes[0] != 0x1fU || bytes[1] != 0x8bU || bytes[2] != 8U) {
			wb_buffer_release(&decoded);
			response->undecoded = 1;
			return 0;
		}
		flags = bytes[3];
		position = 10;
		if ((flags & 4U) != 0U && position + 2U <= length)
			position += 2U + (size_t)bytes[position] + ((size_t)bytes[position + 1U] << 8);
		if ((flags & 8U) != 0U) {
			while (position < length && bytes[position] != 0)
				position++;
			position++;
		}
		if ((flags & 16U) != 0U) {
			while (position < length && bytes[position] != 0)
				position++;
			position++;
		}
		if ((flags & 2U) != 0U)
			position += 2U;
		if (position >= length) {
			wb_buffer_release(&decoded);
			response->undecoded = 1;
			return 0;
		}

		/* The trailer's last four bytes say the inflated length. */
		inflated = (size_t)bytes[length - 4U] | (size_t)bytes[length - 3U] << 8 | (size_t)bytes[length - 2U] << 16 |
		    (size_t)bytes[length - 1U] << 24;
		http_make_room(&decoded, inflated, length);
		error = http_inflate(bytes + position, length - position, -MAX_WBITS, &decoded);
	} else {
		error = http_inflate(bytes, length, MAX_WBITS, &decoded);
		if (error == EINVAL) {
			/* Some servers send raw deflate under this name. */
			wb_buffer_clear(&decoded);
			error = http_inflate(bytes, length, -MAX_WBITS, &decoded);
		}
	}

	/* A body that is no stream stays as it came. */
	if (error == EINVAL) {
		wb_buffer_release(&decoded);
		response->undecoded = 1;
		return 0;
	}
	if (error != 0) {
		wb_buffer_release(&decoded);
		return error;
	}
	wb_buffer_release(&response->body);
	response->body = decoded;
	return 0;
}

/*
 * Decodes a response's body in place from a content coding whose decoder
 * takes it as a stream (the HTTP_ENCODING_* values are the NET_HTTP_CODING_*
 * ones).  A body cut short keeps what came of it, as a gzip one does; a
 * damaged one fails the response, and is not passed on as it came.  Returns
 * 0, ENOMEM, EILSEQ or EFBIG.
 */
static int
http_decode_stream(
	int encoding,
	struct net_response *response)
{
	struct net_decoder *decoder;
	struct wb_buffer decoded;
	int error;

	/* The decoder of this body. */
	decoder = net_decoder_new(encoding);
	if (decoder == NULL)
		return ENOMEM;

	/* All of it at once, within the most a response may be. */
	wb_buffer_init(&decoded);
	error = net_decoder_feed(decoder, response->body.data, response->body.length, NET_HTTP_MAX_RESPONSE, &decoded);
	net_decoder_free(decoder);
	if (error != 0) {
		wb_buffer_release(&decoded);
		return error;
	}

	/* Succeeded: the decoded bytes are the body. */
	wb_buffer_release(&response->body);
	response->body = decoded;
	return 0;
}

/* Tells whether a status is a redirect a fetch follows. */
int
net_http_is_redirect(
	int status)
{
	/* 301, 302, 303, 307 and 308. */
	if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308)
		return 1;
	return 0;
}

/*
 * Gives the next URL of a redirect the fragment of the one it came from,
 * when the Location gave it none (an empty one counts as one).  Returns 0
 * or ENOMEM.
 */
int
net_http_redirect_fragment(
	const struct net_url *from,
	struct net_url *next)
{
	/* Nothing to take, or a fragment of its own. */
	if (from->fragment == NULL || next->fragment != NULL)
		return 0;

	/* The fragment goes on with the request. */
	next->fragment = strdup(from->fragment);
	if (next->fragment == NULL)
		return ENOMEM;

	/* Succeeded: the next URL names the same place. */
	return 0;
}

/*
 * Reads a Cache-Control header's directives: max-age (seconds), no-store
 * and no-cache (the others are left).
 */
static void
http_cache_control(
	const char *value,
	size_t length,
	struct net_response *response)
{
	size_t start;
	size_t end;
	size_t word;
	int differs;

	/* Each directive between commas. */
	start = 0;
	while (start < length) {
		while (start < length && (value[start] == ' ' || value[start] == '\t' || value[start] == ','))
			start++;
		end = start;
		while (end < length && value[end] != ',')
			end++;
		word = end - start;

		/* max-age=N. */
		differs = 1;
		if (word > 8U)
			differs = http_case_differs(value + start, "max-age=", 8U);
		if (differs == 0)
			response->max_age = strtol(value + start + 8U, NULL, 10);

		/* no-store. */
		differs = 1;
		if (word >= 8U)
			differs = http_case_differs(value + start, "no-store", 8U);
		if (differs == 0)
			response->no_store = 1;

		/* no-cache. */
		differs = 1;
		if (word >= 8U)
			differs = http_case_differs(value + start, "no-cache", 8U);
		if (differs == 0)
			response->no_cache = 1;

		/* The next directive. */
		start = end;
	}
}

/*
 * Compares at most length characters of a text with a name, ASCII letters
 * in either case alike (strncasecmp in the C locale): 0 when they are the
 * same, nonzero when not (a text that ends sooner differs).
 */
static int
http_case_differs(
	const char *text,
	const char *name,
	size_t length)
{
	size_t index;
	int left;
	int right;

	/* Each character, folded to lower case. */
	for (index = 0; index < length; index++) {
		left = (unsigned char)text[index];
		right = (unsigned char)name[index];
		if (left >= 'A' && left <= 'Z')
			left += 'a' - 'A';
		if (right >= 'A' && right <= 'Z')
			right += 'a' - 'A';
		if (left != right)
			return left - right;
		if (left == '\0')
			return 0;
	}

	/* The same. */
	return 0;
}
