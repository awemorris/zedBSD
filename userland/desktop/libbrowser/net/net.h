/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The network side of browser: the
 * URL (the WHATWG URL Standard's parser and serializer, url.c), its hosts
 * (host.c: domains, IPv4 and IPv6 addresses, the punycode of
 * internationalized domains), data: URLs (data.c), HTTP/1.1 (http.c), TLS
 * (tls.c), cookies (cookie.c) and the asynchronous loader (loader.c).
 *
 * A URL's parts are kept as they are serialized: ASCII strings, already
 * percent-encoded, which the caller owns through the URL and frees with
 * net_url_release.
 */

#ifndef KEILAND_BROWSER_NET_H
#define KEILAND_BROWSER_NET_H

#include "base/base.h"
#include "base/os-net.h"

/*
 * A parsed URL.
 *
 * scheme is in lower case without its colon.  host is NULL for a URL
 * without one, and the empty string for an empty host (file:///).  port
 * is -1 when there is none (or it is the scheme's default).  path is the
 * serialized path: the segments each after a slash, or, when opaque_path
 * is set, the opaque path as it is (mailto:, data:).  query and fragment
 * are NULL when the URL has none (they may be empty).
 */
struct net_url {
	char *scheme;
	char *username;
	char *password;
	char *host;
	int port;
	char *path;
	int opaque_path;
	char *query;
	char *fragment;
};

/*
 * The parts of a URL the URL interface reports (net_url_component).
 */
enum net_url_part {
	NET_URL_HREF,
	NET_URL_ORIGIN,
	NET_URL_PROTOCOL,
	NET_URL_USERNAME,
	NET_URL_PASSWORD,
	NET_URL_HOST,
	NET_URL_HOSTNAME,
	NET_URL_PORT,
	NET_URL_PATHNAME,
	NET_URL_SEARCH,
	NET_URL_HASH
};

/*
 * A data: URL's body: its MIME type (serialized, such as
 * "text/plain;charset=US-ASCII") and its bytes.
 */
struct net_data {
	struct wb_buffer mime;
	struct wb_buffer body;
};

/* The longest reason of a TLS failure kept (with its NUL). */
#define NET_TLS_REASON_MAX	256U

/*
 * The response of an HTTP fetch: the final URL (after the redirects), the
 * status, the Content-Type header's value, the body (decoded from
 * chunks), and what the response says of caching it: Cache-Control's
 * max-age in seconds (-1 without one), no-store and no-cache, and its
 * ETag (empty without one).  A response the cache answered says the
 * seconds it stays fresh from now in max_age (0 when it is stale).  A
 * fetch that failed over TLS leaves why in reason ("" otherwise).
 */
struct net_response {
	struct wb_buffer url;
	int status;
	struct wb_buffer content_type;
	struct wb_buffer body;
	long max_age;
	int no_store;
	int no_cache;
	struct wb_buffer etag;
	/* The response headers but Set-Cookie and Set-Cookie2, one "Name: value" per line, each ending in LF. */
	struct wb_buffer headers;
	/* Set when the body is in a content coding it could not be decoded from (it stays as it came). */
	int undecoded;
	/* The redirects of the fetch that went to another origin than the URL they came from, wherever it ended. */
	int origin_changes;
	/* Set when a CORS redirect tainted the request origin to opaque ("null"). */
	int origin_tainted;
	/* The redirects the fetch followed, and how many of their responses had a Cross-Origin-Opener-Policy. */
	int redirects;
	int opener_policy_hops;
	char reason[NET_TLS_REASON_MAX];
	/* Set when the body ended before the last byte its length or its chunks tell of (kept for a document or media only). */
	int cut;
};

/* What holds the document a request loads (struct net_send's frame), which Sec-Fetch-Dest names. */
#define NET_NESTED_NONE		0
#define NET_NESTED_IFRAME	1
#define NET_NESTED_OBJECT	2
#define NET_NESTED_EMBED	3

/* The furthest behind the other images an image may wait for a place (net_send's background). */
#define NET_BACKGROUND_LAST	2

/*
 * What a script's request adds to a plain GET: the method
 * (NULL is GET), extra header lines (each "Name: value" ending in CR LF,
 * NULL for none; the fixed headers a name replaces are left out, and
 * the connection's own, such as Host, are ignored) and the body (NULL for none).
 */
struct net_send {
	const char *method;
	const char *headers;
	const unsigned char *body;
	size_t body_length;
	int credentials;
	/* What a redirect does: a NET_REDIRECT_* (0 follows it). */
	int redirect;
	/* The URL the request's Referer is made from (NULL: none); a script's own Referer line wins. */
	const char *referrer;
	/* The referrer policy the Referer is made with (a NET_REFERRER_*; 0 is the default one). */
	int referrer_policy;
	/*
	 * What its SameSite cookies are judged by (net_cookie_context): the site
	 * for cookies, the URL or origin of the top-level document above the
	 * document that makes it ("null" when a document between them is of
	 * another site; NULL: the request's own URL, as for a top-level
	 * navigation), the origin of the document that started it ("null" for an
	 * opaque one; NULL: the browser, the same site), and whether it
	 * navigates the top-level document.
	 */
	const char *cookie_site;
	const char *cookie_initiator;
	int cookie_top_level;
	/* Whether the document that makes it, or one that embeds that document, came over https (net_http_secure_url). */
	int from_secure;
	/* The origin a document's POST is started from, "null" for an opaque one (its Origin line under the referrer policy; NULL: no line). */
	const char *origin;
	/* Whether it must reach the server at most once (a document's POST): it takes no kept connection and is not sent again after one is lost. */
	int once;
	/* The request's mode, what Sec-Fetch-Mode says (a NET_MODE_*; 0 follows from what it is for). */
	int mode;
	/* What element of another document holds the document it loads (a NET_NESTED_*; 0: none, a page of its own). */
	int frame;
	/* Whether a script started this navigation without a user's activation (no Sec-Fetch-User). */
	int scripted;
	/* How it uses the HTTP cache: a NET_CACHE_* (0 is the default mode). */
	int cache;
	/* Whether it fetches ahead what may not be used (a preload): it waits for a place behind all but images until it is urged (net_request_urge). */
	int speculative;
	/* How far behind the other images an image waits for a place: 0 with them, 1 behind them, 2 behind those too (net_request_background changes it). */
	int background;
	/*
	 * What a redirect's next URL is asked of before it is followed (NULL: nothing): hop_check tells whether the rules
	 * (a text the loader copies) refuse the URL.  It runs on the network thread and may read its arguments only.
	 */
	int (*hop_check)(const char *rules, const struct net_url *next);
	const char *hop_rules;
	/* Set for a blocking fetch that stays of the kind set for this thread (net_http_set_kind), with that kind's header lines, not a script request's. */
	int keep_kind;
	/* Whether it fetches a dedicated worker's script (Sec-Fetch-Dest: worker). */
	int worker;
	/* Whether it fetches a <track>'s file (Sec-Fetch-Dest: track). */
	int track;
};

/* The modes of a request (net_send). */
#define NET_MODE_CORS		1
#define NET_MODE_NO_CORS	2
#define NET_MODE_SAME_ORIGIN	3
#define NET_MODE_NAVIGATE	4

/*
 * How a request, or a document's script, stands to the site of its
 * cookies (net_cookie_context): the same site (every cookie), a top-level
 * navigation from another site with a safe method (not the Strict ones),
 * one with another method (the None ones, and those without SameSite set
 * in the last two minutes), or any other cross-site one (the None ones).
 */
#define NET_COOKIE_SAME_SITE	0
#define NET_COOKIE_LAX		1
#define NET_COOKIE_LAX_UNSAFE	2
#define NET_COOKIE_CROSS_SITE	3

/*
 * The referrer policies (what a Referer holds of the URL it is made from):
 * 0 is none given, which a document or an element leaves to what is above
 * it and a request takes as strict-origin-when-cross-origin.
 */
enum net_referrer_policy {
	NET_REFERRER_DEFAULT = 0,
	NET_REFERRER_NO_REFERRER,
	NET_REFERRER_NO_REFERRER_WHEN_DOWNGRADE,
	NET_REFERRER_SAME_ORIGIN,
	NET_REFERRER_ORIGIN,
	NET_REFERRER_STRICT_ORIGIN,
	NET_REFERRER_ORIGIN_WHEN_CROSS_ORIGIN,
	NET_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN,
	NET_REFERRER_UNSAFE_URL
};

/*
 * How net_referrer_policy_parse reads its text: one token (an element's
 * referrerpolicy attribute, a script's request), a comma-separated list
 * whose last known token wins (the Referrer-Policy header), or one token
 * or a legacy keyword (never, default, always, origin-when-crossorigin) of
 * <meta name=referrer>.
 */
#define NET_REFERRER_PARSE_TOKEN 0
#define NET_REFERRER_PARSE_LIST 1
#define NET_REFERRER_PARSE_META 2

/*
 * Whether a request carries and stores cookies (net_send credentials):
 * on every hop of its redirects (the default, 0), on none, or only while
 * the hops stay in the origin of the first URL (once a hop leaves it, no
 * later hop sends or stores cookies, even when it comes back).
 */
#define NET_CREDENTIALS_INCLUDE 0
#define NET_CREDENTIALS_OMIT 1
#define NET_CREDENTIALS_SAME_ORIGIN 2

/*
 * What a request does with a redirect (net_send redirect): follows it (the
 * default, 0), or ends there, the redirect being its response (its status,
 * its headers with the Location, and the URL that gave it).
 */
#define NET_REDIRECT_FOLLOW 0
#define NET_REDIRECT_MANUAL 1

/*
 * How a request uses the HTTP cache (net_send cache; the cache modes of
 * Fetch): the default (a fresh response answers, a stale one with a
 * validator is revalidated), neither reading nor writing it, bypassing it
 * for reading, always revalidating, taking any response kept, or taking one
 * kept and failing when there is none.
 */
#define NET_CACHE_DEFAULT	0
#define NET_CACHE_NO_STORE	1
#define NET_CACHE_RELOAD	2
#define NET_CACHE_NO_CACHE	3
#define NET_CACHE_FORCE_CACHE	4
#define NET_CACHE_ONLY_IF_CACHED 5

/* The steps of a walk through a chunked body (net_http_chunks' state). */
#define NET_HTTP_CHUNK_SIZE		0	/* the hexadecimal digits of a size line */
#define NET_HTTP_CHUNK_LINE		1	/* the rest of the size line: spaces, or an extension after ; */
#define NET_HTTP_CHUNK_DATA		2	/* the chunk's bytes */
#define NET_HTTP_CHUNK_TAIL		3	/* the CR LF after the chunk's bytes */
#define NET_HTTP_CHUNK_TRAILER		4	/* the lines after the zero chunk, up to the empty one */
#define NET_HTTP_CHUNK_DONE		5	/* the empty line that ends the response has been read */
#define NET_HTTP_CHUNK_MALFORMED	6	/* the bytes are no chunked body */

/*
 * A walk through a chunked body's bytes, from where it stopped
 * (net_http_chunks_walk): the step it is at, whether the size line had a
 * digit and whether its extension began, the size being read or the chunk's
 * bytes still to come, the bytes of the size line or of all the trailers so
 * far, and whether the trailer line being read is empty so far.  All zero is
 * a walk not begun.
 */
struct net_http_chunks {
	int state;
	int digits;
	int extension;
	size_t left;
	size_t line;
	int blank;
};

/* How a response ended (net_http_framing_ended). */
#define NET_HTTP_ENDED_WHOLE	0	/* all of it came, or nothing tells that it did not */
#define NET_HTTP_ENDED_SHORT	1	/* its body was cut short, or its chunks are malformed */
#define NET_HTTP_ENDED_REFUSED	2	/* its header lines never ended, or they contradict each other */

/*
 * How far the bytes of a response read so far go (net_http_framing_update):
 * whether the headers are complete and where the body starts, how the body
 * ends (its length, its chunks, or the end of the connection), the walk
 * through the chunks and the next byte it reads (position), whether its
 * header lines give lengths that differ (conflict), how far the empty line
 * that ends them has been looked for (scanned), whether any byte was walked
 * (walked: an HTTP/2 response's is not, and nothing is checked of it),
 * whether the header lines are of an interim response (interim: body_start
 * is their end), whether the connection may carry another request after it,
 * and whether the response is complete.
 */
struct net_http_framing {
	int walked;
	int headers_done;
	int interim;
	size_t body_start;
	int chunked;
	int until_close;
	size_t body_end;
	size_t position;
	struct net_http_chunks chunks;
	size_t scanned;
	int conflict;
	int keep_alive;
	int done;
};

/*
 * What a response's header lines say of its caching, read before its body
 * comes (net_http_peek_caching): the status, Cache-Control's max-age (-1
 * when not given), no-store and no-cache, whether it has an ETag that is
 * not empty, whether Vary names *, and its Content-Length when it gives
 * one (has_length).
 */
struct net_http_caching {
	int status;
	long max_age;
	int no_store;
	int no_cache;
	int etag;
	int vary_any;
	int has_length;
	size_t length;
};

/* A request of the asynchronous loader, the loader, and a client of it (the requests of one thread). */
struct net_loader;
struct net_request;
struct net_loader_client;

/* An instance's cookie jar (cookie.c) and the storage queue it keeps its persistent cookies in (storage/queue.h). */
struct net_cookie_jar;
struct net_cookie_watch;
struct wb_storage_queue;

/* An instance's persistent HTTP cache (cache.c), and the record of one stored response (storage/records.h). */
struct net_cache;
struct wb_storage_cache_entry;

/*
 * When the steps of a request of the loader happened (microseconds of the
 * engine's monotonic clock; 0 for a step that did not happen, such as the
 * lookup of a kept connection or the TLS of http).  The times are of the
 * last redirect's request.  protocol is how the response came: 0 from the
 * cache or a replay, 1 over HTTP/1.1, 2 over HTTP/2.
 */
struct net_timing {
	int64_t begun_us;
	int64_t resolved_us;
	int64_t connected_us;
	int64_t secured_us;
	int64_t sent_us;
	int64_t first_byte_us;
	int64_t finished_us;
	int waited_for_host;
	int protocol;
};

/* A request's callback: called once when it ends (net_request_error tells how), from net_loader_dispatch. */
typedef void (*net_request_done)(void *context, struct net_request *request);

/*
 * What a WebSocket's opening asks: its URL (ws or wss), the origin its
 * Origin line names ("null" for an opaque one), the subprotocols asked
 * ("a, b"; NULL for none), and what its SameSite cookies are judged by (as
 * struct net_send's cookie_site and cookie_initiator).
 */
struct net_socket_open {
	const char *url;
	const char *origin;
	const char *protocols;
	const char *cookie_site;
	const char *cookie_initiator;
};

/* The news of a WebSocket, in the order they came: the server accepted it (the bytes are the subprotocol it chose). */
#define NET_SOCKET_OPEN		1
#define NET_SOCKET_TEXT		2	/* the bytes are a message's UTF-8 text, checked */
#define NET_SOCKET_BINARY	3	/* the bytes are a binary message */
#define NET_SOCKET_SENT		4	/* amount bytes of queued messages were written */
#define NET_SOCKET_CLOSING	5	/* the server asked to close */

/* The most bytes of one message of a WebSocket. */
#define NET_SOCKET_MESSAGE_MAX	(256U * 1024U * 1024U)

/* One news of a WebSocket, with the bytes it brought. */
struct net_socket_event {
	struct net_socket_event *next;
	int kind;
	size_t amount;
	struct wb_buffer bytes;
};

/*
 * A request's progress callback: called, from the same dispatch, any number
 * of times (or never) before the callback of its end, with the same context,
 * while the response of a request still goes on.  net_request_take_progress
 * hands over what the response is so far.
 */
typedef void (*net_request_progress)(void *context, struct net_request *request);

/*
 * What a response is so far, as net_request_take_progress hands it over: the
 * head (status, header lines and URL) when it is the first time, and the
 * body bytes (after the transfer and content codings) that came since the
 * last time.  The body bytes are always a prefix of the body the callback of
 * the request's end gives, and follow one another without a gap.  A request
 * with a body is also told how much of the body went out: sent_moved says it
 * grew since the last time, and sent is how many bytes of the body went.  With
 * the head come the times of the fetch as they are then (those of the steps
 * not taken yet, such as its end, are 0).
 */
struct net_progress {
	int head;
	int status;
	/* With the head: the redirects followed, how many of their responses had a Cross-Origin-Opener-Policy, and how many went to another origin. */
	int redirects;
	int opener_policy_hops;
	int origin_changes;
	int sent_moved;
	size_t sent;
	struct wb_buffer headers;
	struct wb_buffer url;
	struct wb_buffer bytes;
	struct net_timing timing;
};

/*
 * The loader's notify: called from the loader's network thread when there
 * is news for net_loader_dispatch (once, until the caller has run it).
 */
typedef void (*net_loader_notify)(void *context);

/* URLs (url.c). */
int net_url_parse(const char *input, size_t length, const struct net_url *base, struct net_url *url);
void net_url_release(struct net_url *url);
int net_url_is_special(const struct net_url *url);
int net_url_default_port(const char *scheme);
int net_url_serialize(const struct net_url *url, int exclude_fragment, struct wb_buffer *out);
int net_url_component(const struct net_url *url, int part, struct wb_buffer *out);
int net_url_same_origin(const struct net_url *a, const struct net_url *b);
/* Tells whether url includes a non-empty username or password (URL standard includes credentials). */
int net_url_includes_credentials(const struct net_url *url);
int net_url_rewritable(const struct net_url *document, const struct net_url *target);
int net_url_file_path(const struct net_url *url, struct wb_buffer *out);
int net_url_from_file_path(const char *path, struct wb_buffer *out);
/*
 * Takes the fragment directive (from the first ":~:" of the fragment) off a
 * serialized URL, in place, and gives a copy of what followed the mark (NULL
 * when there was none or it was empty).
 */
int net_url_take_directive(char *url, char **directive);
const char *net_user_agent(void);

/* The user's language (url.c): the longest tag net_language gives, in bytes, and the most tags of the list. */
#define NET_LANGUAGE_TAG_MAX	35U
#define NET_LANGUAGES_MAX	4U
const char *net_language(void);
size_t net_languages(const char *const **list);
const char *net_accept_language(void);
int net_language_normalize(const char *name, char tag[NET_LANGUAGE_TAG_MAX + 1U]);

/* How many brands the browser names itself by (net_agent_brands). */
#define NET_AGENT_BRANDS	2U

/* A brand the browser names itself by (net_agent_brands): its name, its major version and its full version. */
struct net_agent_brand {
	const char *name;
	char major[8];
	char full[24];
};
size_t net_agent_brands(struct net_agent_brand out[NET_AGENT_BRANDS]);
int net_agent_brand_header(int full, struct wb_buffer *out);
void net_agent_machine(const char **family, const char **bits);
void net_agent_platform_version(char *out, size_t size);
int net_percent_decode(const char *text, size_t length, struct wb_buffer *out);

/* Hosts (host.c). */
int net_host_parse(const char *input, size_t length, int opaque, struct wb_buffer *out);

/* HTTP (http.c). */
/* The cookies of a request go to and come from a jar (NULL for none). */
int net_http_fetch(struct net_cookie_jar *jar, const char *url, struct net_response *response);
int net_http_fetch_send(struct net_cookie_jar *jar, const char *url, const struct net_send *send, struct net_response *response);
void net_http_set_kind(int kind);
int net_http_request_text(struct net_cookie_jar *jar, const struct net_url *url, struct wb_buffer *request, int keep_alive, const char *extra);
int net_http_request_text_kind(struct net_cookie_jar *jar, const struct net_url *url, struct wb_buffer *request, int keep_alive, const char *extra, int kind);
int net_http_request_text_send(struct net_cookie_jar *jar, const struct net_url *url, struct wb_buffer *request, int keep_alive, const char *extra, int kind, const struct net_send *send);

/* What a request is for: the Accept header follows it. */
#define NET_FETCH_DOCUMENT	0
#define NET_FETCH_IMAGE		1
#define NET_FETCH_SCRIPT_API	2
#define NET_FETCH_STYLE		3	/* a style sheet: a link, an @import */
#define NET_FETCH_SCRIPT	4	/* a classic or module script's file */
#define NET_FETCH_FONT		5
#define NET_FETCH_MEDIA		6	/* audio, video */

/*
 * What the header lines of a response say that its body's decoding needs: the
 * status, whether its body is chunked, its content coding (NET_HTTP_CODING_*)
 * and its length when it has one.
 */
struct net_http_head {
	int status;
	int chunked;
	int coding;
	int has_length;
	size_t length;
};

#define NET_HTTP_CODING_NONE	0
#define NET_HTTP_CODING_GZIP	1
#define NET_HTTP_CODING_DEFLATE	2
#define NET_HTTP_CODING_BR	3
#define NET_HTTP_CODING_ZSTD	4
void net_response_init(struct net_response *response);
int net_http_parse_head(const struct net_url *url, const unsigned char *raw, size_t length, struct net_http_head *head, struct wb_buffer *headers);
void net_http_framing_init(struct net_http_framing *framing);
void net_http_framing_update(struct net_http_framing *framing, const unsigned char *raw, size_t length);
void net_http_framing_headless(struct net_http_framing *framing);
int net_http_framing_ended(const struct net_http_framing *framing);
int net_http_frame(struct net_http_framing *framing, struct wb_buffer *raw, size_t *interim_bytes, int headless);
void net_http_chunks_init(struct net_http_chunks *chunks);
int net_http_chunks_walk(struct net_http_chunks *chunks, const unsigned char *raw, size_t length, size_t *at, struct wb_buffer *out);
int net_http_peek_caching(const unsigned char *raw, size_t length, struct net_http_caching *caching);
int net_http_parse_response(struct net_cookie_jar *jar, const struct net_url *url, int cookie_context, const struct wb_buffer *raw, struct net_response *response, struct wb_buffer *location);
int net_http_is_redirect(int status);
int net_http_redirect_fragment(const struct net_url *from, struct net_url *next);
int net_http_header_facts(const char *headers, size_t length, struct wb_buffer *content_type, int *no_store);
int net_http_is_web(const char *scheme);
int net_http_referer(const char *source, const struct net_url *target, int policy, struct wb_buffer *out);
int net_referrer_policy_parse(const char *text, size_t length, int form);
void net_http_drop_body_headers(char *headers);
/* Tells whether the Origin header in headers is same-origin with url (0 when missing, null, or unparseable). */
int net_http_header_origin_same(const struct net_url *url, const char *headers);
/* Allocates a copy of headers with its Origin header replaced by "Origin: null\r\n". */
int net_http_header_origin_null(const char *headers, char **out);
/* Tells whether response headers permit a CORS read from origin (serialized; "null" for an opaque origin). */
int net_cors_allows_origin(const char *origin, const char *headers, size_t length, int credentials);
/* Tells whether a CORS redirect response from url may be followed. */
int net_http_cors_redirect_allowed(const struct net_url *url, const char *req_headers, int origin_changes, int origin_tainted, int credentials, const char *resp_headers, size_t resp_headers_length);
/* Tells whether a CORS redirect from current to next is refused because next includes credentials. */
int net_http_cors_redirect_credentials_refused(const struct net_url *current, const struct net_url *next, const char *req_headers, int origin_changes, int origin_tainted);
int net_http_referrer_policy_header(const char *headers, size_t length);
/* Tells whether a response's Cross-Origin-Resource-Policy lets a document of an origin use it (its text; "null" for an opaque one). */
int net_http_resource_allows(const char *headers, size_t headers_length, const char *origin, const char *url, size_t url_length);
/* Keeps what a document that came over https loads off insecure addresses: changes the URL to an https one or refuses it (EACCES). */
int net_http_secure_url(int kind, int from_secure, struct net_url *url);
/* Tells whether that policy keeps a response from the request it answers (a no-cors one for a document's picture, script or style, or a script's own). */
int net_http_resource_refused(int kind, int mode, const char *initiator, const struct net_url *url, const struct wb_buffer *headers);
/* Tells whether response headers give a Cross-Origin-Opener-Policy other than the single value unsafe-none. */
int net_http_opener_policy_present(const char *headers, size_t length);
void net_response_release(struct net_response *response);

/* TLS for https (tls.c): libssl and libcrypto, linked. */
struct net_tls;

/* What a connection offers in ALPN (net_tls_start_offer). */
#define NET_TLS_OFFER_H1	0	/* "http/1.1" */
#define NET_TLS_OFFER_H2	1	/* "h2", then "http/1.1" */

/* The protocol a connection's handshake settled (net_tls_protocol). */
#define NET_TLS_PROTOCOL_H1	1	/* "http/1.1", or no ALPN answer */
#define NET_TLS_PROTOCOL_H2	2	/* "h2" */

int net_tls_add_ca_file(const char *path);
int net_tls_open(wb_os_socket socket, const char *host, char *reason, struct net_tls **tls);
int net_tls_start(wb_os_socket socket, const char *host, char *reason, struct net_tls **tls);
int net_tls_start_offer(wb_os_socket socket, const char *host, int offer, char *reason, struct net_tls **tls);
int net_tls_protocol(const struct net_tls *tls);
int net_tls_handshake(struct net_tls *tls, unsigned *wants);
int net_tls_read_some(struct net_tls *tls, unsigned char *bytes, size_t length, size_t *received, unsigned *wants);
int net_tls_write_some(struct net_tls *tls, const unsigned char *bytes, size_t length, size_t *sent, unsigned *wants);
int net_tls_read(struct net_tls *tls, unsigned char *bytes, size_t length, size_t *received);
int net_tls_write(struct net_tls *tls, const unsigned char *bytes, size_t length);
int net_tls_pending(const struct net_tls *tls);
void net_tls_close(struct net_tls *tls);
const char *net_tls_reason(const struct net_tls *tls);

/* The asynchronous loader (loader.c). */
int net_loader_create(net_loader_notify notify, void *context, struct net_loader **loader);
void net_loader_destroy(struct net_loader *loader);
/* The jar of the loader's requests (NULL, the start, for none); set before the first request. */
void net_loader_set_cookies(struct net_loader *loader, struct net_cookie_jar *jar);
/* The persistent cache behind the loader's memory cache (NULL, the start, for none); set before the first request. */
void net_loader_set_cache(struct net_loader *loader, struct net_cache *cache);
int net_loader_fetch(struct net_loader *loader, const char *url, net_request_done done, void *context, struct net_request **request);
int net_loader_fetch_kind(struct net_loader *loader, const char *url, int kind, net_request_done done, void *context, struct net_request **request);
int net_loader_send(struct net_loader *loader, const char *url, int kind, const struct net_send *send, net_request_done done, void *context, struct net_request **request);
/* The same, with a callback for the response's progress; a cache's answer, a replay or a request of another scheme has none (its end comes alone). */
int net_loader_client_send_progress(struct net_loader_client *client, const char *url, int kind, const struct net_send *send, net_request_done done, net_request_progress progress, void *context, struct net_request **request);
void net_progress_init(struct net_progress *progress);
void net_progress_release(struct net_progress *progress);
/* Moves what a response is so far to the caller's, in the progress callback of the request (the request keeps nothing of it). */
void net_request_take_progress(struct net_request *request, struct net_progress *progress);
/*
 * Starts a WebSocket of a client (loader-ws.c): news is called, from the
 * client's dispatch, when there is news for net_request_take_socket, and done
 * once when the connection is over, however it ended.  A request that cannot
 * even start fails here.
 */
int net_loader_client_open_socket(struct net_loader_client *client, const struct net_socket_open *open, net_request_done done, net_request_progress news, void *context, struct net_request **request);
/* The first of a WebSocket's news, the caller's to free (net_socket_event_free); NULL when none waits. */
struct net_socket_event *net_request_take_socket(struct net_request *request);
void net_socket_event_free(struct net_socket_event *event);
/* Tells whether the server accepted a WebSocket, for its client's thread. */
int net_request_socket_opened(struct net_request *request);

/*
 * net_request_socket_send: queues one message of an open WebSocket (kind is
 *   NET_SOCKET_TEXT or NET_SOCKET_BINARY), and net_request_socket_close: the close frame that
 *   starts closing it (code 0: none).  Both return 0 or why nothing was
 *   queued.
 * net_request_socket_end: in the callback of the request's end, the close the
 *   server sent (clean is 1; code 1005 for none) or 1006 and no reason.
 */
int net_request_socket_send(struct net_request *request, int kind, const unsigned char *bytes, size_t length);
int net_request_socket_close(struct net_request *request, int code, const unsigned char *reason, size_t length);
void net_request_socket_end(const struct net_request *request, int *code, const char **reason, size_t *length, int *clean);

/* Has the progress callback called again for the news a WebSocket's request still holds, from its client's thread. */
void net_request_socket_again(struct net_request *request);
void net_request_cancel(struct net_request *request);
/* Whether a request was cancelled (net_request_cancel), from its client's thread. */
int net_request_cancelled(const struct net_request *request);
/* Whether a request has ended and its callback, which the next dispatch calls, was not called yet; from its client's thread. */
int net_request_ended(const struct net_request *request);
/* Lets a speculative request that something now needs wait for a place as the others do; from its client's thread, before its callback. */
void net_request_urge(struct net_request *request);
/* Changes how far behind the other images an image waits for a place (net_send's background, 0 to NET_BACKGROUND_LAST); from its client's thread, before its callback. */
void net_request_background(struct net_request *request, int background);
/*
 * Has a request end with ETIMEDOUT if it has not ended by a time of wb_os_monotonic_ns, whatever it is doing then
 * (waiting for its place too); its callback is called as at any end.  From its client's thread, or one that cannot
 * run beside it, before its callback.
 */
void net_request_expire(struct net_request *request, uint64_t when_ns);
/* Leaves a request out of its client's pending count (one nothing waits for), from its client's thread. */
void net_request_uncount(struct net_request *request);
/* Tells whether the request that brought a response was a POST, after its redirects. */
int net_request_posted(const struct net_request *request);
/* The URL of the redirect that a request's rules refused (it was not followed), or NULL. */
const char *net_request_stopped(const struct net_request *request);
/* Copies a request's times; any thread that holds the request may ask. */
void net_request_timing(const struct net_request *request, struct net_timing *timing);
int net_request_error(const struct net_request *request);
const struct net_response *net_request_response(const struct net_request *request);
/*
 * Moves a request's response body into the caller's buffer (the caller
 * releases it); only its callback may, and the response's body is empty
 * afterwards.  Bytes the callback was already given stay where they are.
 * The buffer is overwritten, so the caller passes an empty one.
 */
void net_request_take_body(struct net_request *request, struct wb_buffer *body);
const char *net_request_reason(const struct net_request *request);
size_t net_loader_pending(const struct net_loader *loader);
void net_loader_wait(struct net_loader *loader, int timeout);
void net_loader_dispatch(struct net_loader *loader);
int net_loader_dispatch_until(struct net_loader *loader, uint64_t deadline);
/* Begins a unit of the caller's work around a callback (returns what the end takes), and ends it. */
typedef void *(*net_loader_unit_begin)(void *context);
typedef void (*net_loader_unit_end)(void *context, void *unit);
int net_loader_dispatch_until_units(struct net_loader *loader, uint64_t deadline, net_loader_unit_begin begin, net_loader_unit_end end, void *context);
/* Called from a media engine's thread too: sets a mark and wakes the network thread, nothing more. */
void net_loader_ring(struct net_loader *loader);
int net_loader_takes(const char *location);
/* The loader's clients: one per thread that makes requests (the loader's own for the thread that made it). */
struct net_loader_client *net_loader_own_client(struct net_loader *loader);
int net_loader_client_open(struct net_loader *loader, net_loader_notify notify, void *context, struct net_loader_client **client);
void net_loader_client_close(struct net_loader_client *client);
int net_loader_client_send(struct net_loader_client *client, const char *url, int kind, const struct net_send *send, net_request_done done, void *context, struct net_request **request);
int net_loader_client_start_waited(struct net_loader_client *client, const char *url, int kind, const struct net_send *send, struct net_request **request);
size_t net_loader_client_pending(const struct net_loader_client *client);
size_t net_loader_client_live(struct net_loader_client *client);
void net_loader_client_wait(struct net_loader_client *client, int timeout);
int net_loader_client_dispatch_until(struct net_loader_client *client, uint64_t deadline);
void net_loader_client_set_epoch(struct net_loader_client *client, uint64_t epoch);
/* Any thread may abort: a request, or a client's requests made before an epoch. */
void net_loader_client_abort_before(struct net_loader_client *client, uint64_t epoch);
void net_loader_client_abort_waited(struct net_loader_client *client);
/* As above, with the called-back requests its thread waits for, and no request made to be waited for starts on the client any more. */
void net_loader_client_refuse_waits(struct net_loader_client *client);
void net_request_abort(struct net_request *request);
/*
 * A request that goes on when what made it goes: marked, then moved to another client of its loader (the source's thread
 * over), or all of a client's to the loader's own; a loader handed to another thread keeps only the marked ones of its own
 * client and tells that thread of them.
 */
void net_request_keep(struct net_request *request);
void net_request_move(struct net_request *request, struct net_loader_client *client);
/*
 * Gives a live request to another client of its loader, with other callbacks, from the thread of the client it is of (also
 * from its own progress callback): what waits for the dispatch goes with it, and the new client's thread dispatches once
 * after it is told of it.  EINVAL: it is not told of progress, or progress is NULL.  EALREADY: it has ended, and stays.
 *
 * stream 1: the body is given only by progress, with no size limit.  The loader drops what it decoded, and stops reading
 * while too much waits to be taken; the end of a request whose head was handed over gives no body (ECONNABORTED for one
 * cut short, EILSEQ for one that cannot be decoded) and keeps nothing in the cache.
 */
int net_request_give(struct net_request *request, struct net_loader_client *client, net_request_done done, net_request_progress progress, void *context, int stream);
struct net_loader *net_request_loader(struct net_request *request);
void net_loader_client_keep(struct net_loader_client *client);
void net_loader_keep_only(struct net_loader *loader);
void net_loader_set_notify(struct net_loader *loader, net_loader_notify notify, void *context);
/* A waited request: its client's thread waits for it, reads it, and lets it go. */
int net_request_wait(struct net_request *request);
void net_request_release(struct net_request *request);
void net_request_take_response(struct net_request *request, struct net_response *response);

/* Cookies (cookie.c): an instance's jar over its storage queue; a NULL jar keeps and sends nothing. */
int net_cookie_jar_open(struct wb_storage_queue *queue, struct net_cookie_jar **jar);
void net_cookie_jar_close(struct net_cookie_jar *jar);
int net_cookie_store(struct net_cookie_jar *jar, const struct net_url *url, int context, const char *header, size_t length);
int net_cookie_store_served(struct net_cookie_jar *jar, const struct net_url *url, int context, int64_t served, const char *header, size_t length);
int net_cookie_date(const char *text, size_t length, int64_t *time);
int net_cookie_header(struct net_cookie_jar *jar, const struct net_url *url, int context, struct wb_buffer *out);
int net_cookie_store_script(struct net_cookie_jar *jar, const struct net_url *url, int context, const char *text, size_t length);
int net_cookie_string(struct net_cookie_jar *jar, const struct net_url *url, int context, struct wb_buffer *out);
int net_cookie_list(struct net_cookie_jar *jar, const struct net_url *url, int context, struct wb_buffer *out);
/* The changes of a jar's cookies, for those that watch it (cookie.c). */
int net_cookie_watch_add(struct net_cookie_jar *jar, void (*wake)(void *context), void *context, struct net_cookie_watch **watch);
void net_cookie_watch_remove(struct net_cookie_jar *jar, struct net_cookie_watch *watch);
uint64_t net_cookie_changed(struct net_cookie_jar *jar);
int net_cookie_changes(struct net_cookie_jar *jar, const struct net_url *url, int context, uint64_t *since, struct wb_buffer *out);
int net_cookie_context(const struct net_url *url, const struct net_send *send);
int net_site_same(const char *text, const struct net_url *url);
/* The site of a URL as text ("scheme://registrable domain or host", cookie.c); ENOENT for a URL without a host. */
int net_site_text(const struct net_url *url, struct wb_buffer *out);

/*
 * The persistent HTTP cache (cache.c): an instance's index of the responses
 * its storage keeps.  net_cache_store never waits and returns EAGAIN without
 * evicting older responses when the storage queue is full.
 */
int net_cache_open(struct wb_storage_queue *queue, size_t limit, struct net_cache **cache);
void net_cache_close(struct net_cache *cache);
int net_cache_read(struct net_cache *cache, const char *url, size_t length, struct wb_buffer *record, int *found);
int net_cache_store(struct net_cache *cache, const struct wb_storage_cache_entry *entry);
void net_cache_remove(struct net_cache *cache, const char *url, size_t length);

/* data: URLs (data.c). */
int net_data_parse(const struct net_url *url, struct net_data *data);
void net_data_release(struct net_data *data);

#endif
