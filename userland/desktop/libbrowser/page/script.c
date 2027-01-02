/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A page's scripts and its event loop: the realm and window a page runs
 * its scripts in, the script elements run as the parser reaches them (an
 * inline script's text, or a src file next to the page), the load events,
 * and the timers driven by the page's clock (the user's input becomes DOM
 * events in input.c).
 *
 * The first pass runs classic scripts only, from the page's own files and
 * data: URLs (http arrives with the network, modules later), and runs them
 * while the parser waits, as a browser runs a parser-blocking script.
 */

#include "page/page.h"
#include "base/encoding.h"
#include "bind/internal.h"
#include "bind/webgl.h"
#include "bind/webgpu.h"
#include "canvas/canvas.h"
#include "base/os-file.h"
#include "base/os-time.h"
#include "base/stats.h"
#include "base/thread.h"
#include "js/prepare.h"
#include "net/net.h"
#include "base/os-error.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The longest part of a script's src its errors are named by, in bytes. */
#define SCRIPT_NAME_MAX		200U

/* The task-round limit that detects loops without virtual-clock progress. */
#define SCRIPT_SETTLE_ROUNDS	10000

/* The most actual milliseconds one settle waits for the network. */
#define SCRIPT_SETTLE_NETWORK_MS	30000.0

/* The time between the frames of a page that no window presents, in milliseconds. */
#define SCRIPT_FRAME_MS	16.0

/* What a script element's type says it is (script_kind). */
#define SCRIPT_KIND_NONE	0
#define SCRIPT_KIND_CLASSIC	1
#define SCRIPT_KIND_MODULE	2
#define SCRIPT_KIND_IMPORTMAP	3

/* The deepest inserted subtree searched for scripts. */
#define SCRIPT_INSERT_DEPTH	512

/* The most parser-blocking scripts a document's scan names for fetching ahead. */
#define SCRIPT_PREFETCH_MAX	64U

/* The most preloaded scripts, and the most module preloads, it names besides them. */
#define SCRIPT_PRELOAD_MAX	16U

#define SCRIPT_MODULE_INLINE	1
#define SCRIPT_MODULE_EXTERNAL	2

/* An external script prepared by insertion and waiting for its task or fetch. */
struct page_script {
	struct page *page;
	struct dom_element *element;
	struct dom_document *document;
	char *location;
	struct wb_units source;
	struct net_request *request;
	int ready;
	int queued;
	int failed;
	int done;
	int rooted;
	int document_rooted;

	/* A module script: SCRIPT_MODULE_INLINE or SCRIPT_MODULE_EXTERNAL (0 is a classic script). */
	int module;
	int ordered;

	/* A parser-inserted async external classic script of the page: it runs once the parse ends, and the parse does not wait. */
	int delays_load;

	/* A script-written document's parser stopped at it: the parser goes on once it ran (or is given up). */
	int blocks_parser;

	/* A frame's deferred script, fetched beside its parse, which the end of the parse runs; running while it does. */
	int deferred;
	int running;

	/* An inline script a frame's parser stopped at for the sheets before it: source is its text then, at line and column. */
	int inline_text;
	uint32_t line;
	uint32_t column;

	/* Why a failed entry failed (an errno value; 0 is not known), for the console. */
	int fail_error;

	/* A policy's nonce or 'strict-dynamic' let a classic script in: what it imports is let in too. */
	int csp_trusted;

	/* What each redirect of an external classic script's fetch is asked of (bind_csp_script_rules), or NULL. */
	char *rules;

	/* The integrity attribute its element had when the fetch was prepared (NULL for none). */
	char *integrity;

	/* The CORS mode its crossorigin attribute asked for (a PAGE_CORS_*), and the origin its request was made from; the response is judged against them. */
	int cors;
	char *cors_origin;

	/* The redirects of an external classic script's fetch that changed origin (net_response's origin_changes). */
	int origin_changes;

	/* The preload this script waits for, which has not ended (NULL for none). */
	struct page_prefetched *waiting_on;

	/* The script as it was prepared on a parse thread, in place of its source (NULL for none), and whether it is still being prepared: it is ready once that is done. */
	struct js_prepared *prepared;
	int preparing;
};

/*
 * What a script's request may do across origins, worked out before it is
 * sent: whether its URL is of the page's origin, its mode (a BIND_MODE_*),
 * whether its credentials mode is include, and the cookies the network
 * sends and keeps for it (a NET_CREDENTIALS_*).
 */
#define SCRIPT_ORIGIN_MAX 512

/*
 * How long a request left behind by its page (one kept alive) may still take, in nanoseconds from when it was left, its
 * later hops with it; and how many of one list may be on their way at once (past it, the ones asked for first end at
 * once).
 */
#define SCRIPT_KEPT_NS 30000000000ULL
#define SCRIPT_KEPT_MAX 16U

/* The fewest bytes of a script worth preparing on a parse thread. */
#define SCRIPT_PREPARE_MIN 16384U

/*
 * The bytes from which a script that came is prepared on a parse thread even
 * while all of them are busy; a smaller one is then parsed on the page's
 * thread, where it came, at once.
 *
 * Decoding, parsing and scoping a page's minified script of this size takes 3
 * to 5 ms on a fast desktop processor, but 40 to 65 ms on a small in-order one
 * of 1 GHz: about 50 ms, near where a person notices that the page does not
 * answer.  What is larger is worth the switch to another thread.
 */
#define SCRIPT_PREPARE_BUSY_MIN 32768U

/* The most units of a charset attribute that name an encoding. */
#define SCRIPT_LABEL_MAX 64U

/* The longest value of a CORS-safelisted request-header, and the most bytes the safelisted values of one request hold together. */
#define SCRIPT_SAFELISTED_VALUE_MAX 128U
#define SCRIPT_SAFELISTED_TOTAL_MAX 1024U

/* The most redirects a script's request follows. */
#define SCRIPT_REDIRECTS_MAX 20

/* The most bytes the responses held for a page put away for the history hold together (past it, the page is not shown again as it was). */
#define SCRIPT_HELD_MAX 1024000U

/* Why script_access_readable refuses a response: the request's mode was same-origin, or the response does not allow the request's origin. */
#define SCRIPT_REFUSED_MODE	1
#define SCRIPT_REFUSED_CORS	2

struct script_access {
	int own;
	int mode;
	/* A hop to another origin asks leave first whatever its method and headers (the request's preflight). */
	int preflight;
	int include;
	int credentials;
	int redirect;
	int cache;
	/* An EventSource's request. */
	int event_source;
	char origin[SCRIPT_ORIGIN_MAX];
	/* The site for cookies of a frame's document that makes the request ("": the page's). */
	char site[SCRIPT_ORIGIN_MAX];
	/* The site for cookies a request kept alive sends once its page is gone ("": none). */
	char kept_site[SCRIPT_ORIGIN_MAX];
	/* Whether a request kept alive was made by a secure document (struct net_send's from_secure), once its page is gone. */
	int kept_secure;
};

/*
 * Where a script's request is along its redirects: what its next hop sends (each the request's own copy; method
 * NULL is GET, lines NULL is none, body NULL with has_body an empty one), the redirects followed, whether a hop has
 * left the request's origin (tainted: the response is checked as CORS, or opaque for no-cors), whether a redirect
 * crossed origins away from the request's (origin_null: its origin goes out as "null"), and whether the last hop's
 * redirect is the response (opaque_redirect: the request's redirect mode is manual).  first is the location the request began with (location
 * is where its latest hop goes).
 */
struct script_hop {
	char *first;
	char *location;
	char *method;
	char *lines;
	unsigned char *body;
	size_t body_length;
	int has_body;
	int redirects;
	int tainted;
	int origin_null;
	int opaque_redirect;
	/* It fetches a dedicated worker's script: worker-src is asked about it, not connect-src. */
	int worker;
	int track;

	/*
	 * The connect-src of the window that asked, as it was at the start: the rules each next location is asked
	 * against before it is followed (NULL: none), and the one they stopped (NULL: none did).
	 */
	char *rules;
	char *stopped;
};

/* Where a synchronous GET copies its response: the error, the body and the final URL (NULL: not wanted). */
struct script_sync_copy {
	int error;
	struct wb_buffer *bytes;
	struct wb_buffer *final_url;
};

/* One Fetch API request using the page's asynchronous network loader. */
struct page_fetch_request {
	struct page *page;
	struct net_request *request;
	bind_request_done done;
	void *done_context;
	struct script_access access;
	struct script_hop hop;

	/*
	 * Whether the request goes on when its page or window goes (Fetch's keepalive).  A request left behind has no
	 * page and no callbacks: it is on the list left of the thread that held the page, sends its next hops
	 * through client (the one its current hop went through), takes what it sends from access alone, and ends by
	 * expires (wb_os_monotonic_ns).  began is when the script asked for it (the same clock), which orders the ones
	 * left behind; answered is set once the head of its last response has come.
	 */
	int keepalive;
	int answered;
	uint64_t began;
	uint64_t expires;
	struct net_loader_client *client;
	struct script_left *left;
	struct page_fetch_request *left_next;

	/* Whether the page's own document asked (a frame's request is its frame's, and not the page's resource timeline's). */
	int timing_own;

	/* The window that asked, whose policies are told of its redirects (read only while page is set: a window that goes lets its requests go). */
	struct bind_window *window;

	/*
	 * What tells the script of a response as it comes (NULL when it asked for none), whether it was told of the
	 * head (headed), and whether the rest is left to the completion (progress_off: the response is not one the
	 * script may read, or a part of it was not handed over).
	 */
	bind_request_head head;
	bind_request_chunk chunk;
	bind_request_sent sent;
	int headed;
	int progress_off;

	/* The unsafe header names of a hop whose preflight is out (NULL otherwise; the entry's own). */
	char *names;

	/* The outcome that came while the page was put away (held), its place in the order they came, and its own copies. */
	int held;
	unsigned held_order;
	int held_error;
	int held_status;
	int held_type;
	char *held_url;
	struct wb_buffer held_headers;
	struct wb_buffer held_body;
};

/*
 * The candidate script and meta elements gathered from one inserted subtree
 * before any of them runs.
 *
 * No memory is allocated while count is zero, so inserting ordinary elements
 * with no script or meta descendants never touches the heap.  Once collection
 * finishes, items does not move again and each entry is registered as a GC
 * root while the candidates are processed.
 */
struct script_inserted_list {
	struct dom_node **items;
	size_t count;
	size_t capacity;
};

/*
 * The part of a URL (a NET_URL_*) each part of the window's location
 * reads, in the order of the BIND_LOCATION_* values.  The table is
 * constant for the life of the program.
 */
static const int script_location_parts[] = {
	NET_URL_HREF,
	NET_URL_ORIGIN,
	NET_URL_PROTOCOL,
	NET_URL_HOST,
	NET_URL_HOSTNAME,
	NET_URL_PORT,
	NET_URL_PATHNAME,
	NET_URL_SEARCH,
	NET_URL_HASH
};

/*
 * The MIME types of a classic script's type attribute, in lower case (the
 * standard's JavaScript MIME type essence matches).  The table is constant
 * for the life of the program and ends with NULL.
 */
static const char *const script_types[] = {
	"application/ecmascript",
	"application/javascript",
	"application/x-ecmascript",
	"application/x-javascript",
	"text/ecmascript",
	"text/javascript",
	"text/javascript1.0",
	"text/javascript1.1",
	"text/javascript1.2",
	"text/javascript1.3",
	"text/javascript1.4",
	"text/javascript1.5",
	"text/jscript",
	"text/livescript",
	"text/x-ecmascript",
	"text/x-javascript",
	NULL
};

static void script_share_symbols(struct page *page);
static int script_settle_network(struct page *page, double wait, double *elapsed, int uncovered);
static int script_settle_pause(double wait, double *elapsed);
static int script_settle_rounds(struct page *page, double budget);
static int script_motions_running(const struct page *page);
static int script_requests_waiting(const struct page *page);
static int script_resources_waiting(const struct page *page);
static struct vm_cover page_load_cover(struct vm_cover given, struct vm_cover task);
static int page_fire_load_covered(struct vm_cover cover, struct page *page);
static int page_fire_load_events(struct vm_cover cover, struct page *page);
static void script_layout_fonts(struct page *page);
static int script_needs_layout(struct page *page, int frames_too, int allow_control_only);
static int script_prefetched_same_sheet(const struct page *page, const struct page_prefetched *entry);
static void script_console(void *context, int level, const char *text, size_t length);
static void script_time(void *context, const char *name, int known_inline, int64_t microseconds);
static int script_saves_files(void *context);
static int script_window_opener(void *context);
static int script_pdf_viewer(void *context);
static int script_program_fullscreen(void *context);
static int script_authenticator_available(void *context);
static int script_authenticator_start(void *context, struct bind_window *window, struct browser_authenticator_request *request);
static void script_authenticator_cancel(void *context, struct bind_window *window, uint64_t id);
static int script_location(void *context, int part, struct wb_buffer *out);
static int script_url_set(void *context, const char *href, size_t length);
static int script_cookie_url(struct page *page, const char *text, size_t length, struct net_url *url);
static int script_cookie_get(void *context, struct bind_window *window, const char *url, size_t url_length, struct wb_buffer *out);
static int script_cookie_set(void *context, struct bind_window *window, const char *url, size_t url_length, const char *text, size_t length);
static int script_cookie_list(void *context, struct bind_window *window, const char *url, size_t url_length, struct wb_buffer *out);
static int script_cookie_watch(void *context, struct bind_window *window, int on);
static void script_wake(void *context);
static uint64_t script_cookie_changed(void *context);
static int script_cookie_changes(void *context, struct bind_window *window, const char *url, size_t url_length, uint64_t *since, struct wb_buffer *out);
static int script_attribute(struct page *page, const struct dom_element *element, const char *name, struct dom_attribute **attribute);
static int script_run_file(struct vm_cover cover, struct page *page, struct dom_element *element, const struct vm_string *src, const char *integrity, int *failed);
static int script_range_equal_folded(const struct vm_string *string, size_t start, size_t end, const char *ascii);
static int script_kind(const struct dom_element *script);
static int script_request(void *context, const struct bind_request *request, bind_request_done done, void *done_context, void **handle);
static int script_open_picker(void *context, struct dom_element *element);
static void script_request_cancel(void *context, void *handle);
static void script_request_leave(void *context, void *handle);
static struct page_fetch_request *script_request_find(struct page *page, void *handle);
static int script_access_keep(struct page *page, struct script_access *access);
static void script_fetch_leave(struct page_fetch_request *entry);
static void script_fetch_detach(struct page_fetch_request *entry);
static void script_fetch_left_drop(struct page_fetch_request *entry);
static int script_fetch_file(struct page *page, struct dom_element *element, const char *href, const char *integrity, const char *rules, struct wb_buffer *bytes, struct wb_buffer *final_url, struct wb_buffer *mime, struct js_prepared **prepared, int *origin_changes);
static int script_fetch_judge(struct page *page, const char *integrity, int cors, const struct wb_buffer *final_url, const char *location, int origin_changes, const unsigned char *bytes, size_t length);
static void script_prefetched_prepare(struct page_prefetched *entry);
static struct js_prepared *script_prefetched_prepared(struct page_prefetched *entry, const struct dom_element *element);
static int script_encoding(const struct dom_element *element, const struct dom_document *document, const char *mime, size_t mime_length);
static int script_prepare_bytes(struct page *page, const unsigned char *bytes, size_t length, int encoding, struct js_prepared **prepared);
static void script_prepare_ended(void *context);
static void script_jobs_drop(void *context);
static int script_prepare_entry(struct page_script *entry, const unsigned char *bytes, size_t length, const char *mime, size_t mime_length);
static void script_preparing_begin(struct page_script *entry);
static void script_preparing_end(struct page_script *entry);
static int script_location_url(const char *location, struct wb_buffer *out);
static int script_csp_allowed(struct bind_window *window, struct dom_element *script, const char *location, int *allowed, int *trusted);
static int script_scan_starts(const unsigned char *bytes, size_t length, size_t at, const char *lower);
static int script_scan_undecided(const unsigned char *bytes, size_t length, size_t at);
static int script_scan_body(struct page_scan *scan, const unsigned char *bytes, size_t length, size_t at, size_t body, const char *lower, int final, size_t *end);
static size_t script_scan_find(const unsigned char *bytes, size_t length, size_t at, const char *lower);
static int script_scan_tag(const unsigned char *bytes, size_t length, size_t *at, const char *first_name, struct wb_buffer *first, int *has_first, const char *second_name, struct wb_buffer *second, int *has_second);
static int script_scan_tag_end(const unsigned char *bytes, size_t length, size_t at);
static int script_scan_stylesheet(const struct wb_buffer *rel);
static int script_scan_media_screen(const struct wb_buffer *media);
static int script_scan_rel(const struct wb_buffer *rel, const char *lower);
static int script_scan_value(const unsigned char *bytes, size_t start, size_t end, struct wb_buffer *out);
static int script_scan_type_runs(const struct wb_buffer *type);
static int script_scan_add(const struct bind_csp_set *csp, const char *base, const struct wb_buffer *src, int kind, int policy, struct wb_vector *locations, struct wb_vector *kinds, struct wb_vector *policies, size_t *known);
static int script_scan_policy(const unsigned char *bytes, size_t length, size_t start, int meta, struct wb_buffer *scratch);
static int script_scan_value_is(const struct wb_buffer *value, const char *lower);
static int script_scan_note(size_t count, size_t known, size_t tag, int deferred, int cors, const struct wb_vector *locations, struct wb_vector *offsets, struct wb_vector *late, struct wb_vector *modes, struct wb_vector *refused, struct wb_vector *rules);
static int script_scan_refuse(struct page_scan *scan, const unsigned char *bytes, size_t length, size_t attributes, size_t count, size_t known, int cors, int kind);
static int script_scan_meta_csp(struct page_scan *scan, const unsigned char *bytes, size_t length, size_t at);
static struct page_prefetched *script_prefetched_find(const struct page *page, const char *location, int cors);
static int script_fetch_sync(void *context, const char *href, struct wb_buffer *bytes, struct wb_buffer *final_url);
static void script_fetch_sync_done(void *context, int error, int status, const char *url, const char *headers, const unsigned char *bytes, size_t length, int type);
static int script_request_sync(void *context, const struct bind_request *request, bind_request_done done, void *done_context);
static int script_import(void *context, struct bind_window *window, const char *href, struct wb_buffer *bytes, struct wb_buffer *final_url,
    struct wb_buffer *mime, int *status, int *disclosure);
static int script_local_headers(const char *url, const char *mime, struct wb_buffer *out);
static int script_blob_range(const char *value, size_t length, size_t *first, size_t *count);
static int script_request_blob(const struct bind_request *request, const char *location, bind_request_done done, void *done_context);
static void script_fetch_arrived(void *context, struct net_request *request);
static void script_fetch_progress(void *context, struct net_request *request);
static int script_access_readable(struct page *page, const struct script_access *access, const struct script_hop *hop, const char *url, const char *headers, size_t length, int *opaque, int *cors);
static int script_access_start(struct page *page, const struct bind_request *request, const char *location, struct script_access *access);
static int script_access_check(struct page *page, const struct script_access *access, const struct script_hop *hop, const char *location, const char *url, const char *headers, size_t length, int *opaque, int *cors);
static int script_cors_headers(const char *headers, size_t length, int include, struct wb_buffer *out);
static int script_cors_listed(const char *name, size_t name_length, const char *list, size_t list_length);
static void script_access_refused(struct page *page, const struct script_access *access, const char *location, const char *why);
static void script_access_cookie_send(struct page *page, const struct script_access *access, struct net_send *send);
static int script_access_owns(struct page *page, const struct script_access *access, const char *url);
static void script_fetch_remove(struct page_fetch_request *entry);
static void script_fetch_free(struct page_fetch_request *entry);
static int script_access_origin(struct page *page, const struct script_access *access, struct wb_buffer *out);
static int script_header_joined(const char *headers, size_t length, const char *name, struct wb_buffer *out);
static int script_method_safelisted(const char *method);
static int script_header_unsafe_byte(unsigned char byte);
static int script_header_safelisted(const char *name, size_t name_length, const char *value, size_t value_length);
static int script_no_cors_lines(const char *lines, struct wb_buffer *out);
static int script_name_equal(const char *left, const char *right, size_t length);
static int script_lines_joined(const char *lines, const char *line, size_t name_length, struct wb_buffer *out);
static int script_lines_repeat(const char *lines, const char *line, size_t name_length);
static int script_preflight_names(const char *lines, int event_source, struct wb_buffer *names);
static int script_preflight_lines(struct page *page, const struct script_access *access, const struct script_hop *hop, const char *names, struct wb_buffer *out);
static int script_cors_method_listed(const char *method, const char *list, size_t list_length);
static int script_preflight_check(struct page *page, const struct script_access *access, const struct script_hop *hop, const char *names, const struct net_response *response);
static int script_preflight_now(struct page *page, const struct script_access *access, const struct script_hop *hop, const char *names);
static void script_preflight_send(struct page *page, const struct script_access *access, const char *lines, struct net_send *send);
static int script_cors_send(struct page *page, struct bind_window *window, int cors, const char *location, struct wb_buffer *origin, struct wb_buffer *header, struct net_send *send);
static int script_cors_check(struct page *page, int cors, const char *origin, const char *url, int origin_changes, int origin_tainted, const char *headers, size_t length);
static void script_preflight_arrived(void *context, struct net_request *request);
static int script_hop_init(struct script_hop *hop, const char *location, const struct bind_request *request);
static int script_url_refused(struct bind_window *window, enum bind_csp_kind kind, const char *location, const char *reached);
static enum bind_csp_kind script_hop_kind(const struct script_hop *hop);
static int script_hop_govern(const struct bind_window *window, struct script_hop *hop);
static int script_hop_tell(struct bind_window *window, const struct script_hop *hop);
static void script_hop_release(struct script_hop *hop);
static int script_hop_origin(struct page *page, const struct script_access *access, const struct script_hop *hop, struct wb_buffer *out);
static int script_hop_build(struct page *page, const struct script_access *access, struct script_hop *hop, struct wb_buffer *lines, struct wb_buffer *names, struct net_send *send, int *preflight);
static int script_header_value(const char *headers, size_t length, const char *name, struct wb_buffer *out, int *found);
static int script_lines_without(const char *lines, const char *list, struct wb_buffer *out);
static int script_hop_redirect(struct page *page, const struct script_access *access, struct script_hop *hop, const struct net_response *response, int *follow);
static int script_hops_now(struct page *page, const struct script_access *access, struct script_hop *hop, struct net_response *response);
static int script_fetch_go(struct page_fetch_request *entry, int preflighted);
static void script_fetch_unlink(struct page_fetch_request *entry);
static void script_fetch_end(struct page_fetch_request *entry, int error, int status, const char *url, const char *headers, const unsigned char *bytes, size_t length, int type);
static int script_node_inserted(void *context, struct dom_node *node);
static void script_node_removed(void *context, struct dom_node *node);
static int script_style_changed(void *context, struct dom_element *element, int prior_removed);
static int script_link_changed(void *context, struct dom_element *element);
static int script_render_blocked(void *context);
static void script_parser_unblock(void *context);
static int script_parser_resume(void *context);
static int script_parser_waits_for(struct page *page, struct dom_element *script, const struct vm_string *src, int *waits);
static int script_block_parser(struct page *page, struct dom_element *script, const struct vm_string *src);
static int script_parser_pending(const struct page *page);
static void script_blocking_changed(void *context, struct dom_element *element);
static int script_links_before_meta(void *context, struct dom_document *document, struct dom_element *meta);
static int script_checkpoint(void *context);
static int script_document_write(struct vm_cover cover, void *context, const uint16_t *units, size_t length);
static int script_document_open(void *context, int *replace);
static int script_document_stream_start(void *context, struct bind_window *window, struct html_parser *parser);
static int script_document_stream_end(struct vm_cover cover, void *context);
static int script_inserted_push(struct script_inserted_list *list, struct dom_node *node);
static int script_collect_inserted(struct dom_node *node, int include_meta, int depth, struct script_inserted_list *list);
static int script_walk_inserted(struct page *page, struct bind_window *window, struct dom_node *node);
static int script_element_node(const struct dom_node *node);
static int script_inert(const struct dom_node *node);
static void script_deferred_drop(struct page_modules *m);
static void script_give_up(struct page_script *entry);
static void script_mark_inert(struct dom_node *node, int inert, int depth);
static int script_prepare_dynamic(struct page *page, struct bind_window *window, struct dom_element *script);
static int script_prepare_external(struct page *page, struct bind_window *window, struct dom_element *script, const struct vm_string *src, int kind, struct page_script **made);
static int script_prepare_module(struct page *page, struct bind_window *window, struct dom_element *script, const struct vm_string *src, const struct wb_units *given);
static int script_entry_queue(struct page *page, struct page_script *entry);
static int script_entry_keep(struct page *page, struct page_script *entry);
static int script_import_map_refuse(struct page *page, struct dom_element *script);
static int script_decode(struct page_script *entry, const unsigned char *bytes, size_t length, const char *mime, size_t mime_length);
static int script_run_ready(struct page *page);
static int script_resume_stream(struct page_script *entry, struct bind_window *window);
static int script_finish_inline(struct page_script *entry, struct bind_window *window);
static int script_run_queued(struct page *page);
static void script_load_resume(struct page *page);
static int script_finish(struct page_script *entry, struct bind_window *window);
static struct bind_window *script_entry_window(struct page_script *entry);
static int script_ordered_waits(struct page *page, size_t index, const struct dom_document *document);
static void script_ring(struct page *page, void *runner);
static void script_complete(struct page_script *entry);
static int script_stop_parser(void *context, struct bind_window *window);
static int script_stop_loads(void *context, struct bind_window *window, int *dropped);
static void script_cancel_fetch(struct page_script *entry);
static void script_arrived(void *context, struct net_request *request);
static void script_release(struct page_script *entry);
static int script_take_ahead(struct page_script *entry, struct page_prefetched *ahead);
static int script_take_bytes(struct page_script *entry, struct page_prefetched *ahead);
static int script_judge_redirect(struct page_script *entry, const char *reached, int *refused);
static void script_waiter_go(struct page_script *waiter, struct page_prefetched *entry);
static int script_fetch_remote(struct page *page, struct bind_window *window, struct page_script *entry);

/* Starts the page's list of dynamic external scripts empty. */
void
page_scripts_init(
	struct page *page)
{
	wb_vector_init(&page->scripts, sizeof(struct page_script *));
	wb_vector_init(&page->fetches, sizeof(struct page_fetch_request *));
	wb_vector_init(&page->sockets, sizeof(void *));
	wb_vector_init(&page->prefetched, sizeof(struct page_prefetched *));
	wb_vector_init(&page->prefetch_coming, sizeof(char *));
}

/*
 * Sets where the requests kept alive go when the page or a window of it goes (the list of the thread that holds the
 * page; NULL cancels them).
 */
void
page_set_script_left(
	struct page *page,
	struct script_left *left)
{
	/* The list from now on. */
	page->left = left;
}

/*
 * Frees the requests left behind.  It is called once nothing of them can be called back: after their loader, or the
 * client their hops went through, is gone.
 */
void
page_script_left_release(
	struct script_left *left)
{
	struct page_fetch_request *entry;

	/* Each, its request gone with the loader. */
	while (left->first != NULL) {
		entry = left->first;
		left->first = entry->left_next;
		script_fetch_free(entry);
	}
}

/*
 * Moves the requests left behind by a thread that is over to another list,
 * whose thread sends their next hops through client from now on.
 */
void
page_script_left_move(
	struct script_left *from,
	struct script_left *to,
	struct net_loader_client *client)
{
	struct page_fetch_request *entry;
	struct page_fetch_request *first;

	/* The whole list comes off first: it may be the one they go onto. */
	first = from->first;
	from->first = NULL;

	/* Each onto the other list, its request with it. */
	while (first != NULL) {
		entry = first;
		first = entry->left_next;
		entry->left = to;
		entry->client = client;
		net_request_move(entry->request, client);
		entry->left_next = to->first;
		to->first = entry;
	}
}

/* Cancels and frees the page's dynamic external scripts. */
void
page_scripts_release(
	struct page *page)
{
	struct page_script *entry;
	struct page_fetch_request *fetch;
	struct page_prefetched *prefetched;
	size_t index;

	/* Each entry owns a request, a root while pending, its source and location. */
	for (index = 0; index < page->scripts.count; index++) {
		entry = *(struct page_script **)wb_vector_at(&page->scripts, index);
		script_release(entry);
	}

	/* Fetch API requests: one kept alive goes on without the page, the others are cancelled (no callback runs). */
	while (page->fetches.count != 0) {
		fetch = *(struct page_fetch_request **)wb_vector_at(&page->fetches, page->fetches.count - 1U);
		script_fetch_leave(fetch);
	}

	/* The WebSockets are dropped (no callback runs). */
	page_sockets_release(page);

	/* The scripts fetched ahead own their location and bytes; one still on its way is cancelled, and the view told it is gone. */
	for (index = 0; index < page->prefetched.count; index++) {
		prefetched = *(struct page_prefetched **)wb_vector_at(&page->prefetched, index);
		if (prefetched->pending) {
			if (*prefetched->request != NULL)
				page_net_cancel(*prefetched->request);
			*prefetched->request = NULL;
			*prefetched->owner = NULL;
		}
		page_sheet_job_drop(prefetched->sheet_job);
		js_prepare_drop(prefetched->script_job);
		free(prefetched->location);
		free(prefetched->final_url);
		free(prefetched->cors_origin);
		wb_buffer_release(&prefetched->mime);
		wb_buffer_release(&prefetched->headers);
		wb_buffer_release(&prefetched->bytes);
		free(prefetched);
	}

	/* The locations of the scripts the view was still fetching. */
	for (index = 0; index < page->prefetch_coming.count; index++)
		free(*(char **)wb_vector_at(&page->prefetch_coming, index));

	/* The tables themselves. */
	wb_vector_release(&page->scripts);
	wb_vector_release(&page->fetches);
	wb_vector_release(&page->prefetched);
	wb_vector_release(&page->prefetch_coming);
}

/* Starts the scan of a document's markup from its start, with nothing named yet. */
void
page_scan_init(
	struct page_scan *scan)
{
	/* Nothing read, no policy, no base of the document's own. */
	memset(scan, 0, sizeof(*scan));
	scan->text_at = (size_t)-1;
	wb_buffer_init(&scan->scan_base);

	/* The lists of what the document names. */
	wb_vector_init(&scan->locations, sizeof(char *));
	wb_vector_init(&scan->kinds, sizeof(int));
	wb_vector_init(&scan->offsets, sizeof(size_t));
	wb_vector_init(&scan->late, sizeof(int));
	wb_vector_init(&scan->policies, sizeof(int));
	wb_vector_init(&scan->modes, sizeof(int));
	wb_vector_init(&scan->refused, sizeof(int));
	wb_vector_init(&scan->rules, sizeof(char *));
}

/*
 * Goes on with the scan of a document whose first length bytes are bytes (the
 * whole of what came, from the document's start), with final set when nothing
 * more comes.  Without final it stops at the first tag, comment or text that
 * is not closed yet (scan->at is then where it starts) and goes on from there
 * at the next call, so that what it names is what a scan of the whole document
 * names; with final it reads to the end.  base is the document's URL, the same
 * at every call.  The lists gain what is named; a later tag may change late
 * and offsets of an entry named before (a preload a script tag names makes it
 * an ordinary one).  Returns 0, or ENOMEM (what was found stays).
 */
int
page_scan_feed(
	struct page_scan *scan,
	const char *base,
	const unsigned char *bytes,
	size_t length,
	int final)
{
	struct wb_buffer src;
	struct wb_buffer type;
	struct wb_buffer src_unused;
	struct wb_vector *locations;
	struct wb_vector *kinds;
	struct wb_vector *offsets;
	struct wb_vector *late;
	struct wb_vector *policies;
	struct wb_vector *modes;
	const char *use;
	size_t at;
	size_t start;
	size_t attributes;
	size_t tag;
	size_t end;
	size_t tag_at;
	size_t count;
	size_t known;
	size_t preloads;
	size_t modules;
	size_t templates;
	int admitted;
	int based;
	int has_src;
	int has_type;
	int has_nomodule;
	int has_async;
	int has_defer;
	int has_cors;
	int has_disabled;
	int deferred;
	int cors;
	int runs;
	int module;
	int preload;
	int kind;
	int found;
	int complete;
	int meta;
	int policy;
	int error;

	/* A scan that ended names nothing more: all that came is read. */
	if (scan->done) {
		scan->at = length;
		return 0;
	}

	/* The markup from where the last call stopped, with what it learnt. */
	wb_buffer_init(&src);
	wb_buffer_init(&type);
	wb_buffer_init(&src_unused);
	locations = &scan->locations;
	kinds = &scan->kinds;
	offsets = &scan->offsets;
	late = &scan->late;
	policies = &scan->policies;
	modes = &scan->modes;
	use = base;
	if (scan->rebased)
		use = wb_buffer_string(&scan->scan_base);
	based = scan->based;
	at = scan->at;
	meta = scan->meta;
	templates = scan->templates;
	preloads = scan->preloads;
	modules = scan->modules;
	error = 0;

	/* Each tag or comment, up to the end of what came or the most scripts (the preloads and the module preloads named have their own room). */
	while (at < length && locations->count < SCRIPT_PREFETCH_MAX + preloads + modules) {
		/* A "<" near the end that may yet start a tag or a comment the scan reads waits for the rest. */
		if (!final && script_scan_undecided(bytes, length, at))
			break;

		/* A comment's text is not markup: on past its end (an unclosed one ends the document). */
		found = script_scan_starts(bytes, length, at, "<!--");
		if (found) {
			complete = script_scan_body(scan, bytes, length, at, at + 4U, "-->", final, &end);
			if (!complete || end == length)
				break;
			at = end + 3U;
			continue;
		}

		/* A noscript's content is text when scripts run: on past its end tag. */
		found = script_scan_starts(bytes, length, at, "<noscript");
		if (found && script_scan_tag_end(bytes, length, at + 9U)) {
			complete = script_scan_body(scan, bytes, length, at, at + 9U, "</noscript", final, &end);
			if (!complete)
				break;
			at = end;
			continue;
		}

		/* A template's start tag: one in inert content, or one that is not a declarative shadow root, makes what follows inert up to its end tag (an unclosed tag ends the document). */
		found = script_scan_starts(bytes, length, at, "<template");
		if (found && script_scan_tag_end(bytes, length, at + 9U)) {
			tag_at = at;
			at += 9U;
			wb_buffer_clear(&type);
			wb_buffer_clear(&src_unused);
			error = script_scan_tag(bytes, length, &at, "shadowrootmode", &type, &has_type, "shadowrootclonable", &src_unused, &has_cors);
			if (error == EINVAL) {
				error = 0;
				at = tag_at;
				break;
			}
			if (error != 0)
				break;
			if (templates != 0 || !has_type || (!script_scan_value_is(&type, "open") && !script_scan_value_is(&type, "closed")))
				templates++;
			continue;
		}

		/* A template's end tag ends the inert content it opened (a declarative shadow root's opened none). */
		found = script_scan_starts(bytes, length, at, "</template");
		if (found && script_scan_tag_end(bytes, length, at + 10U)) {
			if (templates != 0)
				templates--;
			at += 10U;
			continue;
		}

		/* Inert content names nothing: a script's text is passed over whole, anything else a byte at a time. */
		if (templates != 0) {
			found = script_scan_starts(bytes, length, at, "<script");
			if (found && script_scan_tag_end(bytes, length, at + 7U)) {
				complete = script_scan_body(scan, bytes, length, at, at + 7U, "</script", final, &end);
				if (!complete)
					break;
				at = end;
			} else {
				at++;
			}
			continue;
		}

		/* A style sheet's link: its href, when its rel names a style sheet that is not an alternate one (an unclosed tag ends the document). */
		found = script_scan_starts(bytes, length, at, "<link");
		if (found && script_scan_tag_end(bytes, length, at + 5U)) {
			tag_at = at;
			at += 5U;
			start = at;
			attributes = at;
			wb_buffer_clear(&src);
			wb_buffer_clear(&type);
			error = script_scan_tag(bytes, length, &at, "rel", &type, &has_type, "href", &src, &has_src);
			if (error == EINVAL) {
				error = 0;
				at = tag_at;
				break;
			}
			runs = error == 0 && has_type && has_src && src.length != 0 && script_scan_stylesheet(&type);
			preload = error == 0 && has_type && has_src && src.length != 0 && !runs && preloads < SCRIPT_PRELOAD_MAX && script_scan_rel(&type, "preload");

			/* A module preload is fetched ahead in the CORS mode a module script asks for; the end of the parse, which runs the modules, needs it. */
			if (error == 0 && has_type && has_src && src.length != 0 && !runs && modules < SCRIPT_PRELOAD_MAX && script_scan_rel(&type, "modulepreload")) {
				tag = start;
				wb_buffer_clear(&type);
				wb_buffer_clear(&src_unused);
				error = script_scan_tag(bytes, length, &tag, "crossorigin", &src_unused, &has_cors, "media", &type, &has_type);
				if (error == 0) {
					cors = has_cors && script_scan_value_is(&src_unused, "use-credentials") ? PAGE_CORS_CREDENTIALS : PAGE_CORS_ANONYMOUS;
					count = locations->count;
					policy = script_scan_policy(bytes, length, attributes, 0, &src_unused);
					error = script_scan_add(scan->csp, use, &src, NET_FETCH_SCRIPT, policy != 0 ? policy : meta, locations, kinds, policies, &known);
				}
				if (error == 0)
					error = script_scan_note(count, known, tag_at, PAGE_SCAN_PRELOAD, cors, locations, offsets, late, modes, &scan->refused, &scan->rules);
				if (error == 0)
					error = script_scan_refuse(scan, bytes, length, attributes, count, known, cors, NET_FETCH_SCRIPT);
				if (error != 0)
					break;
				if (locations->count != count)
					modules++;
				continue;
			}

			/* A preloaded script, sheet or font (in its CORS mode, for a screen) is fetched ahead for the one that names it later, which the parse need not wait for. */
			if (preload) {
				tag = start;
				wb_buffer_clear(&type);
				wb_buffer_clear(&src_unused);
				error = script_scan_tag(bytes, length, &tag, "as", &type, &has_type, "media", &src_unused, &has_disabled);
				kind = 0;
				if (error == 0 && has_type) {
					if (script_scan_value_is(&type, "script"))
						kind = NET_FETCH_SCRIPT;
					else if (script_scan_value_is(&type, "style"))
						kind = NET_FETCH_STYLE;
					else if (script_scan_value_is(&type, "font"))
						kind = NET_FETCH_FONT;
				}
				if (error == 0)
					preload = kind != 0 && (!has_disabled || script_scan_media_screen(&src_unused));
				if (error == 0 && preload) {
					tag = start;
					wb_buffer_clear(&type);
					wb_buffer_clear(&src_unused);
					error = script_scan_tag(bytes, length, &tag, "crossorigin", &src_unused, &has_cors, "media", &type, &has_type);
					preload = error == 0;
					cors = PAGE_CORS_NONE;
					if (preload && has_cors)
						cors = script_scan_value_is(&src_unused, "use-credentials") ? PAGE_CORS_CREDENTIALS : PAGE_CORS_ANONYMOUS;
				}
				if (error == 0 && preload) {
					count = locations->count;
					policy = script_scan_policy(bytes, length, attributes, 0, &src_unused);
					error = script_scan_add(scan->csp, use, &src, kind, policy != 0 ? policy : meta, locations, kinds, policies, &known);
					if (error == 0)
						error = script_scan_note(count, known, tag_at, PAGE_SCAN_PRELOAD, cors, locations, offsets, late, modes, &scan->refused, &scan->rules);
					if (error == 0)
						error = script_scan_refuse(scan, bytes, length, attributes, count, known, cors, kind);
					if (error == 0 && locations->count != count)
						preloads++;
				}
				if (error != 0)
					break;
				continue;
			}

			/* A disabled link, or one whose media may not hold, is left to the parser; a CORS one is fetched ahead as the CORS request it asks for. */
			tag = start;
			cors = PAGE_CORS_NONE;
			if (runs) {
				wb_buffer_clear(&type);
				wb_buffer_clear(&src_unused);
				error = script_scan_tag(bytes, length, &start, "disabled", &src_unused, &has_disabled, "media", &type, &has_type);
				if (error == 0)
					runs = !has_disabled && (!has_type || script_scan_media_screen(&type));
			}
			if (error == 0 && runs) {
				wb_buffer_clear(&src_unused);
				wb_buffer_clear(&type);
				error = script_scan_tag(bytes, length, &tag, "crossorigin", &src_unused, &has_cors, "media", &type, &has_type);
				runs = error == 0;
				if (runs && has_cors)
					cors = script_scan_value_is(&src_unused, "use-credentials") ? PAGE_CORS_CREDENTIALS : PAGE_CORS_ANONYMOUS;
			}
			if (error == 0 && runs) {
				count = locations->count;
				policy = script_scan_policy(bytes, length, attributes, 0, &src_unused);
				error = script_scan_add(scan->csp, use, &src, NET_FETCH_STYLE, policy != 0 ? policy : meta, locations, kinds, policies, &known);
				if (error == 0)
					error = script_scan_note(count, known, tag_at, 0, cors, locations, offsets, late, modes, &scan->refused, &scan->rules);
				if (error == 0)
					error = script_scan_refuse(scan, bytes, length, attributes, count, known, cors, NET_FETCH_STYLE);
			}
			if (error != 0)
				break;
			continue;
		}

		/* A <meta name=referrer> with a valid content sets the policy of the fetches after it. */
		found = script_scan_starts(bytes, length, at, "<meta");
		if (found && script_scan_tag_end(bytes, length, at + 5U)) {
			if (!final) {
				tag = at + 5U;
				wb_buffer_clear(&type);
				wb_buffer_clear(&src_unused);
				error = script_scan_tag(bytes, length, &tag, "name", &type, &has_type, "content", &src_unused, &has_cors);
				if (error == EINVAL) {
					error = 0;
					break;
				}
				if (error != 0)
					break;
			}
			at += 5U;
			policy = script_scan_policy(bytes, length, at, 1, &src_unused);
			if (policy != 0)
				meta = policy;
			error = script_scan_meta_csp(scan, bytes, length, at);
			if (error != 0)
				break;

			/* On past the tag: what its attributes hold is not markup (an unclosed one is read on as it is). */
			tag = at;
			wb_buffer_clear(&type);
			wb_buffer_clear(&src_unused);
			error = script_scan_tag(bytes, length, &tag, "", &type, &has_type, "", &src_unused, &has_cors);
			if (error == 0)
				at = tag;
			else if (error != EINVAL)
				break;
			error = 0;
			continue;
		}

		/* The document's base: the first <base> with an href names what the links after it resolve against (an unclosed tag ends the document). */
		found = script_scan_starts(bytes, length, at, "<base");
		if (found && script_scan_tag_end(bytes, length, at + 5U)) {
			tag_at = at;
			at += 5U;
			wb_buffer_clear(&src);
			wb_buffer_clear(&type);
			error = script_scan_tag(bytes, length, &at, "href", &src, &has_src, "target", &type, &has_type);
			if (error == EINVAL) {
				error = 0;
				at = tag_at;
				break;
			}
			if (error != 0)
				break;
			if (has_src && !based) {
				based = 1;
				wb_buffer_clear(&scan->scan_base);
				error = page_resolve_location(base, wb_buffer_string(&src), &scan->scan_base);

				/* A base the policies read ahead refuse resolves nothing fetched ahead. */
				admitted = 1;
				if (error == 0 && scan->scan_base.length != 0)
					error = bind_csp_set_check(scan->csp, BIND_CSP_BASE, wb_buffer_string(&scan->scan_base), "", 0U, &admitted, NULL);
				if (error == 0 && admitted && scan->scan_base.length != 0 && strncmp(wb_buffer_string(&scan->scan_base), "data:", 5U) != 0 &&
				    strncmp(wb_buffer_string(&scan->scan_base), "javascript:", 11U) != 0) {
					use = wb_buffer_string(&scan->scan_base);
					scan->rebased = 1;
				} else if (error == EINVAL || error == EPROTONOSUPPORT || error == ENOENT)
					error = 0;
				if (error != 0)
					break;
			}
			continue;
		}

		/* Anything but a script's start tag ("<scripts" or "<script-x" is another element): a start tag goes whole, for what its attributes hold is not markup. */
		found = script_scan_starts(bytes, length, at, "<script");
		if (!found || !script_scan_tag_end(bytes, length, at + 7U)) {
			if (bytes[at] != '<' || at + 1U >= length || (bytes[at + 1U] | 0x20U) < 'a' || (bytes[at + 1U] | 0x20U) > 'z') {
				at++;
				continue;
			}
			tag = at + 1U;
			wb_buffer_clear(&type);
			wb_buffer_clear(&src_unused);
			error = script_scan_tag(bytes, length, &tag, "", &type, &has_type, "", &src_unused, &has_cors);
			if (error == EINVAL) {
				error = 0;
				break;
			}
			if (error != 0)
				break;
			at = tag;
			continue;
		}

		/* The tag's attributes: its src and whether its type runs (no type runs; an unclosed tag ends the document). */
		tag_at = at;
		at += 7U;
		start = at;
		attributes = at;
		wb_buffer_clear(&src);
		wb_buffer_clear(&type);
		error = script_scan_tag(bytes, length, &at, "src", &src, &has_src, "type", &type, &has_type);
		if (error == EINVAL) {
			error = 0;
			at = tag_at;
			break;
		}
		if (error != 0)
			break;
		runs = 1;
		module = 0;
		if (has_type) {
			runs = script_scan_type_runs(&type);
			module = !runs && script_scan_value_is(&type, "module");
		}

		/* A classic script with a nomodule attribute does not run, and an async one is handed to the loader by the parser: neither is fetched ahead. */
		deferred = 0;
		cors = PAGE_CORS_NONE;
		if (has_src && runs && src.length != 0) {
			wb_buffer_clear(&type);
			wb_buffer_clear(&src_unused);
			error = script_scan_tag(bytes, length, &start, "nomodule", &src_unused, &has_nomodule, "async", &type, &has_async);
			if (error != 0)
				break;
			runs = !has_nomodule && !has_async;
		}

		/* A module script, async or not, is fetched in the CORS mode, and only the end of the parse needs it. */
		if (has_src && module && src.length != 0)
			runs = 1;
		if (has_src && runs && src.length != 0) {
			/* A deferred one is needed when the parse ends, not before. */
			start = tag_at + 7U;
			wb_buffer_clear(&type);
			wb_buffer_clear(&src_unused);
			error = script_scan_tag(bytes, length, &start, "defer", &src_unused, &has_defer, "crossorigin", &type, &has_cors);
			if (error != 0)
				break;
			deferred = has_defer || module;

			/* One that asks for a CORS request is fetched ahead as that request. */
			if (has_cors || module)
				cors = has_cors && script_scan_value_is(&type, "use-credentials") ? PAGE_CORS_CREDENTIALS : PAGE_CORS_ANONYMOUS;
		}

		/* The script's text, which is not markup, has to be there to go past it: one not closed yet waits where its tag starts. */
		complete = script_scan_body(scan, bytes, length, tag_at, at, "</script", final, &end);
		if (!complete) {
			at = tag_at;
			break;
		}

		/* A script that runs from a web URL is one to fetch ahead (an empty src loads nothing). */
		if (has_src && runs && src.length != 0) {
			count = locations->count;
			policy = script_scan_policy(bytes, length, attributes, 0, &src_unused);
			error = script_scan_add(scan->csp, use, &src, NET_FETCH_SCRIPT, policy != 0 ? policy : meta, locations, kinds, policies, &known);
			if (error == 0)
				error = script_scan_note(count, known, tag_at, deferred, cors, locations, offsets, late, modes, &scan->refused, &scan->rules);
			if (error == 0)
				error = script_scan_refuse(scan, bytes, length, attributes, count, known, cors, NET_FETCH_SCRIPT);
			if (error != 0)
				break;
		}

		/* On past its text to its end tag. */
		at = end;
	}

	/* The scratch goes. */
	wb_buffer_release(&src);
	wb_buffer_release(&type);
	wb_buffer_release(&src_unused);

	/* What was learnt, for the next call. */
	scan->based = based;
	scan->at = at;
	scan->meta = meta;
	scan->templates = templates;
	scan->preloads = preloads;
	scan->modules = modules;

	/* The end of the document, the most resources, or a failure ends the scan. */
	if (final || error != 0 || locations->count >= SCRIPT_PREFETCH_MAX + preloads + modules) {
		scan->done = 1;
		scan->at = length;
	}

	/* Reports a failure (memory) to keep what was found. */
	if (error != 0)
		return error;

	/* Succeeded: the lists hold what the bytes so far name. */
	return 0;
}

/* Lets go of a scan: the locations still in its list and the lists. */
void
page_scan_release(
	struct page_scan *scan)
{
	size_t index;

	/* The copies of the locations are the scan's, and the rules of their redirects. */
	for (index = 0; index < scan->locations.count; index++)
		free(*(char **)wb_vector_at(&scan->locations, index));
	for (index = 0; index < scan->rules.count; index++)
		free(*(char **)wb_vector_at(&scan->rules, index));

	/* The base and the lists. */
	wb_buffer_release(&scan->scan_base);
	wb_vector_release(&scan->locations);
	wb_vector_release(&scan->kinds);
	wb_vector_release(&scan->offsets);
	wb_vector_release(&scan->late);
	wb_vector_release(&scan->policies);
	wb_vector_release(&scan->modes);
	wb_vector_release(&scan->refused);
	wb_vector_release(&scan->rules);

	/* The policy read ahead. */
	bind_csp_set_free(scan->csp);
	scan->csp = NULL;
	free(scan->csp_self);
	scan->csp_self = NULL;
}

/*
 * Finds the parser-blocking scripts and the style sheets a document
 * names, so that the view fetches them before the parser reaches them: the
 * parser runs a <script src> as it reaches it and would otherwise read it
 * at once, and the scripts after the parse wait for the linked sheets,
 * either of which blocks the window while the network works.
 *
 * The scan is a light reading of the markup, not the parser: the src of
 * each <script> outside comments whose type runs, and the href of each
 * <link> whose rel names a style sheet and not an alternate one, resolved
 * against base (against the document's first <base href> from there on),
 * when it is an http or https URL, each once and at most
 * SCRIPT_PREFETCH_MAX.  A disabled link, or one whose media is not all or
 * screen, is left to the parser, which fetches it when it reaches it and
 * holds the scripts after it only when its media hold.  The content of a
 * <template> (but a declarative shadow root's) is inert and that of a
 * <noscript> is text when scripts run, so nothing in either is named.  One it misses (a
 * script writes it) is read as before; one it finds that is not used is
 * only fetched.  locations receives a copy (char *) of each, which the
 * caller frees; kinds receives what each is for (an int, NET_FETCH_STYLE
 * or NET_FETCH_SCRIPT) at the same index, and policies the referrer policy
 * it is fetched with (an int, a NET_REFERRER_*: its referrerpolicy
 * attribute, or the last valid <meta name=referrer> before it; 0 for
 * neither, which leaves the response's header).
 *
 * An async classic script is not fetched ahead: the parser hands it to the
 * loader when it reaches it.  A deferred script is, but only the end of the
 * parse needs it; so is a module script (async or not), in the CORS mode a
 * module asks for.  offsets receives where each one's tag starts in the bytes (a
 * size_t) and late whether only the end of the parse needs it (an int, 1 for
 * a deferred script), at the same index: the parse can go as far as the first
 * tag of one the parse needs that has not come.
 *
 * A <link rel=preload> as a script, a style sheet or a font (and whose media
 * holds) is fetched ahead too, in the CORS mode its crossorigin attribute asks
 * for, for the one of that kind the page adds later: late is
 * PAGE_SCAN_PRELOAD for it, which the parse never waits for, neither before
 * its tag nor at its end (a script tag, or a <link rel=stylesheet>, of the
 * same URL makes it an ordinary one).  At most SCRIPT_PRELOAD_MAX
 * preloads are named, besides the SCRIPT_PREFETCH_MAX others.  A
 * <link rel=modulepreload> is fetched ahead in the CORS mode of a module
 * script, for the modules the end of the parse runs: late is
 * PAGE_SCAN_PRELOAD for it too (a module script of the same URL makes it an
 * ordinary one), and at most SCRIPT_PRELOAD_MAX are named, besides the
 * others.
 *
 * modes receives the CORS mode each is fetched in (an int, a PAGE_CORS_*: the
 * crossorigin attribute of a script or a style sheet's link asks for one;
 * PAGE_CORS_NONE for the others),
 * at the same index.  A location named again in another mode is not named
 * again: the later tag reads it at once.
 */
int
page_scan_scripts(
	const char *base,
	const unsigned char *bytes,
	size_t length,
	struct wb_vector *locations,
	struct wb_vector *kinds,
	struct wb_vector *offsets,
	struct wb_vector *late,
	struct wb_vector *policies,
	struct wb_vector *modes)
{
	struct page_scan scan;
	int error;

	/* The whole document at once. */
	page_scan_init(&scan);
	error = page_scan_feed(&scan, base, bytes, length, 1);

	/* The lists go to the caller, who frees the locations (a failure keeps what was found). */
	wb_vector_release(locations);
	wb_vector_release(kinds);
	wb_vector_release(offsets);
	wb_vector_release(late);
	wb_vector_release(policies);
	wb_vector_release(modes);
	*locations = scan.locations;
	*kinds = scan.kinds;
	*offsets = scan.offsets;
	*late = scan.late;
	*policies = scan.policies;
	*modes = scan.modes;
	wb_vector_init(&scan.locations, sizeof(char *));
	wb_vector_init(&scan.kinds, sizeof(int));
	wb_vector_init(&scan.offsets, sizeof(size_t));
	wb_vector_init(&scan.late, sizeof(int));
	wb_vector_init(&scan.policies, sizeof(int));
	wb_vector_init(&scan.modes, sizeof(int));
	page_scan_release(&scan);

	/* Reports a failure (memory). */
	if (error != 0)
		return error;

	/* Succeeded: locations holds the resources to fetch ahead. */
	return 0;
}

/*
 * Notes where the tag of the resource script_scan_add just added starts (when
 * locations grew past count), whether only the end of the parse needs it, and
 * the CORS mode it is fetched in; it is not refused until script_scan_refuse
 * says so.
 */
static int
script_scan_note(
	size_t count,
	size_t known,
	size_t tag,
	int deferred,
	int cors,
	const struct wb_vector *locations,
	struct wb_vector *offsets,
	struct wb_vector *late,
	struct wb_vector *modes,
	struct wb_vector *refused,
	struct wb_vector *rules)
{
	const char *none;
	int refuse;
	int error;

	/*
	 * A resource already named is needed as early as the earlier tag needs it: late only when both are; one that is not
	 * fetched adds nothing, and nor does one named in another mode (that fetch is not this tag's).
	 */
	if (locations->count == count) {
		if (known == (size_t)-1 || deferred == PAGE_SCAN_PRELOAD || *(const int *)wb_vector_at(modes, known) != cors)
			return 0;

		/* A script the parser needs, named by an earlier preload, is needed where its own tag is. */
		if (*(int *)wb_vector_at(late, known) == PAGE_SCAN_PRELOAD) {
			*(size_t *)wb_vector_at(offsets, known) = tag;
			*(int *)wb_vector_at(late, known) = deferred;
		} else if (!deferred) {
			*(int *)wb_vector_at(late, known) = 0;
		}
		return 0;
	}

	/* Its place, when it is needed, its mode, whether it is refused and the rules of its redirects (none yet), at the same index as its location. */
	refuse = 0;
	none = NULL;
	error = wb_vector_push(offsets, &tag);
	if (error == 0)
		error = wb_vector_push(late, &deferred);
	if (error == 0)
		error = wb_vector_push(modes, &cors);
	if (error == 0)
		error = wb_vector_push(refused, &refuse);
	if (error != 0)
		return error;
	return wb_vector_push(rules, &none);
}

/*
 * Marks the script the tag at attributes names when the document's policy surely refuses it, so it is not fetched ahead:
 * the one just added (locations grew past count), or one an earlier tag was refused for that this one is let load.
 */
static int
script_scan_refuse(
	struct page_scan *scan,
	const unsigned char *bytes,
	size_t length,
	size_t attributes,
	size_t count,
	size_t known,
	int cors,
	int kind)
{
	struct wb_buffer nonce;
	struct wb_buffer unused;
	struct wb_buffer rules;
	const char *location;
	char **slot;
	char *text;
	size_t index;
	size_t at;
	int has_nonce;
	int has_unused;
	int allowed;
	enum bind_csp_kind csp_kind;
	int error;

	/* Only scripts, stylesheets, and preloaded fonts are checked against pre-parse policies. */
	if (scan->csp == NULL)
		return 0;
	if (kind == NET_FETCH_SCRIPT) {
		csp_kind = BIND_CSP_SCRIPT_ELEM;
	} else if (kind == NET_FETCH_STYLE) {
		csp_kind = BIND_CSP_STYLE_ELEM;
	} else if (kind == NET_FETCH_FONT) {
		csp_kind = BIND_CSP_FONT;
	} else {
		return 0;
	}

	/* The one added, or the refused one named again in the same mode. */
	index = count;
	if (scan->locations.count == count) {
		if (known == (size_t)-1 || *(const int *)wb_vector_at(&scan->refused, known) == 0 || *(const int *)wb_vector_at(&scan->modes, known) != cors)
			return 0;
		index = known;
	}

	/* The tag's nonce (for script/style), and what the policy says of the resource with it. */
	wb_buffer_init(&nonce);
	wb_buffer_init(&unused);
	wb_buffer_init(&rules);
	error = 0;
	if (kind == NET_FETCH_SCRIPT || kind == NET_FETCH_STYLE) {
		at = attributes;
		error = script_scan_tag(bytes, length, &at, "nonce", &nonce, &has_nonce, "nonce", &unused, &has_unused);
	}
	location = *(const char *const *)wb_vector_at(&scan->locations, index);
	allowed = 1;
	if (error == 0)
		error = bind_csp_set_check(scan->csp, csp_kind, location, wb_buffer_string(&nonce), nonce.length, &allowed, &rules);
	wb_buffer_release(&nonce);
	wb_buffer_release(&unused);

	/* The mark says whether it is fetched ahead, and the rules what its fetch's redirects are asked of. */
	text = NULL;
	if (error == 0 && rules.length != 0) {
		text = strdup(wb_buffer_string(&rules));
		if (text == NULL)
			error = ENOMEM;
	}
	wb_buffer_release(&rules);
	if (error != 0)
		return error;
	*(int *)wb_vector_at(&scan->refused, index) = !allowed;
	slot = (char **)wb_vector_at(&scan->rules, index);
	free(*slot);
	*slot = text;

	/* Succeeded: the marks say how it is fetched ahead. */
	return 0;
}

/* Reads the policy a <meta> at at carries in a Content-Security-Policy pragma (one that only reports is not read). */
static int
script_scan_meta_csp(
	struct page_scan *scan,
	const unsigned char *bytes,
	size_t length,
	size_t at)
{
	struct wb_buffer equiv;
	struct wb_buffer content;
	int has_equiv;
	int has_content;
	int matches;
	int error;

	/* The element's http-equiv and content (a tag that is not closed gives none). */
	wb_buffer_init(&equiv);
	wb_buffer_init(&content);
	error = script_scan_tag(bytes, length, &at, "http-equiv", &equiv, &has_equiv, "content", &content, &has_content);
	matches = error == 0 && has_equiv && script_scan_value_is(&equiv, "content-security-policy") && has_content;
	if (error == EINVAL)
		error = 0;
	if (error == 0 && matches)
		error = bind_csp_set_add(&scan->csp, wb_buffer_string(&content), content.length, 1, scan->csp_self);
	wb_buffer_release(&equiv);
	wb_buffer_release(&content);
	if (error != 0)
		return error;

	/* Succeeded: a pragma's policy governs what comes after it. */
	return 0;
}

/*
 * Sets what a fetch ahead brought into an entry, taking it: how it ended (an
 * errno value, or the status of the response), its Content-Type, headers and
 * bytes, and the URL it came from after its redirects (NULL for none), which
 * are left empty.  origin_changes counts the redirects that changed
 * origin.  What the entry held before goes.
 */
static void
script_prefetched_set(
	struct page_prefetched *entry,
	char **final_url,
	int error,
	int response_status,
	struct wb_buffer *mime,
	struct wb_buffer *headers,
	struct wb_buffer *bytes,
	int origin_changes,
	int origin_tainted)
{
	/* What it held. */
	wb_buffer_release(&entry->mime);
	wb_buffer_release(&entry->headers);
	wb_buffer_release(&entry->bytes);
	free(entry->final_url);

	/* What the fetch brought, moved over. */
	entry->mime = *mime;
	entry->headers = *headers;
	entry->bytes = *bytes;
	entry->final_url = *final_url;
	wb_buffer_init(mime);
	wb_buffer_init(headers);
	wb_buffer_init(bytes);
	*final_url = NULL;
	entry->error = error;
	entry->status = response_status;
	entry->origin_changes = origin_changes;
	entry->origin_tainted = origin_tainted;
}

/*
 * Lets go the parse begun on another thread of each sheet fetched ahead, once
 * the parse of the document ended and its sheets were taken: one that is still
 * not used (a link the parser passes over, as in a template, a response the
 * sheet refuses, or a preload nothing took yet) is parsed on the page's thread
 * if it ever is.  A sheet that comes later has none begun.
 */
void
page_sheet_jobs_end(
	struct page *page)
{
	struct page_prefetched *entry;
	size_t index;

	page->sheet_jobs_ended = 1;
	for (index = 0; index < page->prefetched.count; index++) {
		entry = *(struct page_prefetched **)wb_vector_at(&page->prefetched, index);
		page_sheet_job_drop(entry->sheet_job);
		entry->sheet_job = NULL;
	}
}

/*
 * Lets go the scripts prepared on a parse thread that nothing took, once the
 * window's load was fired or the document's parse given up: one that is used
 * after all is parsed then, from its bytes, which stay.  A script that comes later is not prepared.
 */
void
page_script_jobs_end(
	struct page *page)
{
	/* None is begun any more. */
	page->script_jobs_ended = 1;

	/* Those begun and not taken go. */
	script_jobs_drop(page);
}

/*
 * Lets go the scripts of a page prepared on a parse thread that nothing took
 * yet, with the trees they hold (context is the page).  It is what a page can
 * do without when the memory runs out for a script that is to run now.
 */
static void
script_jobs_drop(
	void *context)
{
	struct page_prefetched *entry;
	struct page *page;
	size_t index;

	/* The bytes stay: one that is used after all is parsed then. */
	page = context;
	for (index = 0; index < page->prefetched.count; index++) {
		entry = *(struct page_prefetched **)wb_vector_at(&page->prefetched, index);
		js_prepare_drop(entry->script_job);
		entry->script_job = NULL;
	}
}

/*
 * Begins to prepare a script fetched ahead on a parse thread, when it came
 * well, is not a small one, and is likely to be run some time later: a script
 * that waits for it runs at once, and one that comes after the window's load
 * may never.  A CORS one is not begun, for it may be a module.
 *
 * The encoding is the one its Content-Type names, or the document's; the
 * script that takes it finds out whether that is its own
 * (script_prefetched_prepared).
 */
static void
script_prefetched_prepare(
	struct page_prefetched *entry)
{
	int encoding;
	int refused;

	/* Only a script whose response is one a script runs. */
	if (entry->kind != NET_FETCH_SCRIPT || entry->error != 0 || entry->status < 200 || entry->status > 299)
		return;

	/* Only one large enough, that may be a classic script's and that nothing waits for, before the load. */
	if (entry->bytes.length < SCRIPT_PREPARE_MIN || entry->cors != PAGE_CORS_NONE)
		return;
	if (entry->waiter != NULL || entry->page->script_jobs_ended || entry->script_job != NULL)
		return;

	/* Nor one whose type a response that forbids sniffing does not allow to run, or a blocked MIME type. */
	refused = page_nosniff_refuses(NET_FETCH_SCRIPT, wb_buffer_string(&entry->mime), entry->mime.length, (const char *)entry->headers.data, entry->headers.length) ||
	    page_script_mime_blocked(wb_buffer_string(&entry->mime), entry->mime.length);
	if (refused)
		return;

	/* Begun with the encoding known so far; without it the script is parsed where it runs. */
	encoding = script_encoding(NULL, entry->page->document, wb_buffer_string(&entry->mime), entry->mime.length);
	(void)script_prepare_bytes(entry->page, entry->bytes.data, entry->bytes.length, encoding, &entry->script_job);
}

/*
 * Begins to prepare a script of a page on a parse thread, which wakes the
 * page's thread when it is done; when the memory runs out for it the page
 * lets go the scripts it prepares ahead.  Returns 0 with *prepared, or an
 * errno value when nothing began.
 */
static int
script_prepare_bytes(
	struct page *page,
	const unsigned char *bytes,
	size_t length,
	int encoding,
	struct js_prepared **prepared)
{
	struct js_prepare_calls calls;
	int error;

	/* What the page is told. */
	calls.ended = script_prepare_ended;
	calls.reclaim = script_jobs_drop;
	calls.context = page;

	/* Begins. */
	error = js_prepare_start(bytes, length, encoding, &calls, prepared);
	return error;
}

/* Wakes a page's thread (context is the page) once a script of it is prepared: on a parse thread, under the lock the page takes to let the script go. */
static void
script_prepare_ended(
	void *context)
{
	page_wake(context);
}

/*
 * Takes the script prepared from a response fetched ahead for the element
 * that runs it; the caller lets it go.  NULL when there is none, or when the
 * element (or its document) gives the bytes another encoding than the one
 * they were decoded in: that one is let go.
 */
static struct js_prepared *
script_prefetched_prepared(
	struct page_prefetched *entry,
	const struct dom_element *element)
{
	struct js_prepared *prepared;
	int encoding;
	int matches;

	/* The entry holds it no longer. */
	prepared = entry->script_job;
	entry->script_job = NULL;
	if (prepared == NULL)
		return NULL;

	/* The text must be the one the element's encoding gives. */
	encoding = script_encoding(element, element->node.document, wb_buffer_string(&entry->mime), entry->mime.length);
	matches = js_prepare_matches(prepared, encoding);
	if (!matches) {
		js_prepare_drop(prepared);
		return NULL;
	}

	/* Succeeded: the caller's script. */
	return prepared;
}

/* Whether another sheet fetched ahead, its parse begun, has the text of entry and its location up to the query. */
static int
script_prefetched_same_sheet(
	const struct page *page,
	const struct page_prefetched *entry)
{
	const struct page_prefetched *other;
	size_t length;
	size_t index;

	length = strcspn(entry->location, "?#");
	for (index = 0; index < page->prefetched.count; index++) {
		other = *(struct page_prefetched **)wb_vector_at(&page->prefetched, index);
		if (other == entry || other->sheet_job == NULL || other->bytes.length != entry->bytes.length)
			continue;
		if (strcspn(other->location, "?#") != length || memcmp(other->location, entry->location, length) != 0)
			continue;
		if (entry->bytes.length == 0 || memcmp(other->bytes.data, entry->bytes.data, entry->bytes.length) == 0)
			return 1;
	}
	return 0;
}

/*
 * Keeps a script or a style sheet the view fetched before the document
 * was parsed: how its fetch ended (an errno value, or the status, the
 * Content-Type and the headers of the response, NULL for none) and its bytes, under the
 * location it was fetched from; the parser and the sheets take it from
 * here instead of fetching it.  final_url (NULL for none) is the URL the
 * response came from after its redirects, and origin_changes counts the ones
 * of them that changed origin.  The entry takes final_url, mime,
 * headers and bytes when it is kept (they are then left empty).  A preload
 * is taken by the first script, sheet or font of its kind (a NET_FETCH_*) the
 * page adds with its URL, not by the parser.
 * cors is the CORS mode it was fetched in (a PAGE_CORS_*), and cors_origin the
 * origin a CORS one's request was made from (copied; NULL for none).  A style
 * sheet that came before the parse of the document ended has its parse begun
 * on another thread, and so has a script that came before the window's load.
 */
int
page_add_prefetched(
	struct page *page,
	const char *location,
	char **final_url,
	int error,
	int response_status,
	struct wb_buffer *mime,
	struct wb_buffer *headers,
	struct wb_buffer *bytes,
	int origin_changes,
	int origin_tainted,
	int preload,
	int kind,
	int cors,
	const char *cors_origin)
{
	struct page_prefetched *entry;
	size_t index;
	char *coming;
	int status;

	/* The script is no longer on its way. */
	for (index = 0; index < page->prefetch_coming.count; index++) {
		coming = *(char **)wb_vector_at(&page->prefetch_coming, index);
		if (strcmp(coming, location) != 0)
			continue;
		free(coming);
		*(char **)wb_vector_at(&page->prefetch_coming, index) = *(char **)wb_vector_at(&page->prefetch_coming, page->prefetch_coming.count - 1);
		wb_vector_pop(&page->prefetch_coming);
		break;
	}

	/* The entry. */
	entry = calloc(1, sizeof(*entry));
	if (entry == NULL)
		return ENOMEM;
	wb_buffer_init(&entry->bytes);
	wb_buffer_init(&entry->mime);
	wb_buffer_init(&entry->headers);
	entry->preload = preload;
	entry->kind = kind;
	entry->page = page;
	entry->cors = cors;

	/* Its location, and the origin a CORS one was asked from. */
	entry->location = strdup(location);
	if (cors_origin != NULL)
		entry->cors_origin = strdup(cors_origin);
	if (entry->location == NULL || (cors_origin != NULL && entry->cors_origin == NULL)) {
		free(entry->location);
		free(entry->cors_origin);
		free(entry);
		return ENOMEM;
	}

	/* The page's table keeps it until the page goes. */
	status = wb_vector_push(&page->prefetched, &entry);
	if (status != 0) {
		free(entry->location);
		free(entry->cors_origin);
		free(entry);
		return status;
	}

	/* How the fetch ended, and the bytes it brought, taken. */
	script_prefetched_set(entry, final_url, error, response_status, mime, headers, bytes, origin_changes, origin_tainted);

	/*
	 * A style sheet that came well has the first part of its parse made on the parse thread meanwhile (it is parsed on
	 * the page's thread without it when that fails), unless one fetched ahead from the same place up to its query has
	 * the same text: its sheet is lent the parsed one then.
	 */
	if (kind == NET_FETCH_STYLE && !page->sheet_jobs_ended && entry->error == 0 && entry->status >= 200 && entry->status <= 299 &&
	    !script_prefetched_same_sheet(page, entry))
		(void)page_sheet_job_start(&entry->mime, entry->bytes.data, entry->bytes.length, &entry->sheet_job);

	/* A script that came well is made ready on a parse thread too, until its turn comes. */
	script_prefetched_prepare(entry);

	/* A module the parser passed before it came has what it imports start coming (the end of the parse tries again). */
	if (kind == NET_FETCH_SCRIPT && !preload && cors != PAGE_CORS_NONE)
		(void)page_modules_prefetched(page, location);

	/* Succeeded: the parser finds the script here. */
	return 0;
}

/*
 * Keeps a place for a preload whose fetch has not ended: a script of the page
 * that names its location waits for it instead of fetching it again.  owner
 * and request are the view's fields for it: the page clears them (and
 * cancels the request) when it goes first.
 */
int
page_add_prefetched_pending(
	struct page *page,
	const char *location,
	int kind,
	int cors,
	const char *cors_origin,
	struct page_prefetched **owner,
	struct net_request **request)
{
	struct page_prefetched *entry;
	int status;

	/* The entry, which holds nothing yet. */
	entry = calloc(1, sizeof(*entry));
	if (entry == NULL)
		return ENOMEM;
	wb_buffer_init(&entry->bytes);
	wb_buffer_init(&entry->mime);
	wb_buffer_init(&entry->headers);
	entry->preload = 1;
	entry->kind = kind;
	entry->pending = 1;
	entry->page = page;
	entry->owner = owner;
	entry->request = request;
	entry->cors = cors;
	entry->location = strdup(location);
	if (cors_origin != NULL)
		entry->cors_origin = strdup(cors_origin);
	if (entry->location == NULL || (cors_origin != NULL && entry->cors_origin == NULL)) {
		free(entry->location);
		free(entry->cors_origin);
		free(entry);
		return ENOMEM;
	}

	/* The page's table keeps it until the page goes. */
	status = wb_vector_push(&page->prefetched, &entry);
	if (status != 0) {
		free(entry->location);
		free(entry->cors_origin);
		free(entry);
		return status;
	}
	*owner = entry;

	/* Succeeded: the preload's end fills it in. */
	return 0;
}

/*
 * Makes the preload of a resource one the parser reads, once a tag of the
 * document that came after it names the resource (a NET_FETCH_* and the CORS
 * mode it was fetched in).  One that came is kept as fetched ahead; one still
 * on its way loses its place, so that its end gives it to the page as any
 * fetched ahead (page_add_prefetched), its request going on.  One a script
 * already took stays as it is.
 */
void
page_prefetched_require(
	struct page *page,
	const char *location,
	int kind,
	int cors)
{
	struct page_prefetched *entry;
	struct page_prefetched **slot;
	size_t index;
	int differs;

	/* The preload of the location that nothing took. */
	for (index = 0; index < page->prefetched.count; index++) {
		entry = *(struct page_prefetched **)wb_vector_at(&page->prefetched, index);
		if (!entry->preload || entry->used || entry->kind != kind || entry->cors != cors)
			continue;
		differs = strcmp(entry->location, location);
		if (differs == 0)
			break;
	}
	if (index == page->prefetched.count)
		return;

	/* One that came is kept as fetched ahead, its imports started as for one that came so. */
	if (!entry->pending) {
		entry->preload = 0;
		if (kind == NET_FETCH_SCRIPT && cors != PAGE_CORS_NONE)
			(void)page_modules_prefetched(page, location);
		return;
	}

	/* One on its way leaves the table (nothing waits for it, as nothing took it), and the view's field forgets it. */
	slot = (struct page_prefetched **)wb_vector_at(&page->prefetched, index);
	*slot = *(struct page_prefetched **)wb_vector_at(&page->prefetched, page->prefetched.count - 1U);
	wb_vector_pop(&page->prefetched);
	*entry->owner = NULL;
	free(entry->location);
	free(entry->cors_origin);
	wb_buffer_release(&entry->mime);
	wb_buffer_release(&entry->headers);
	wb_buffer_release(&entry->bytes);
	free(entry);
}

/*
 * Notes that the view is fetching a CORS script for the parse whose result
 * has not come (page_add_prefetched forgets it when it comes): a module
 * the parser reaches waits for it instead of fetching it again.
 */
int
page_add_prefetch_coming(
	struct page *page,
	const char *location)
{
	char *copy;
	int status;

	copy = strdup(location);
	if (copy == NULL)
		return ENOMEM;
	status = wb_vector_push(&page->prefetch_coming, &copy);
	if (status != 0)
		free(copy);
	return status;
}

/* Tells whether the view is still fetching a CORS script for the parse from a location (page_add_prefetch_coming). */
int
page_prefetch_coming(
	const struct page *page,
	const char *location)
{
	size_t index;

	for (index = 0; index < page->prefetch_coming.count; index++) {
		if (strcmp(*(char *const *)wb_vector_at(&page->prefetch_coming, index), location) == 0)
			return 1;
	}
	return 0;
}

/*
 * Gives a pending preload what its fetch brought, taking final_url, mime,
 * headers and bytes (they are left empty; the entry is the page's alone from
 * here), and lets the script that waits for it go on: it reads the preload,
 * or fetches the script itself when the preload ended badly.
 */
void
page_prefetched_fill(
	struct page_prefetched *entry,
	char **final_url,
	int error,
	int response_status,
	struct wb_buffer *mime,
	struct wb_buffer *headers,
	struct wb_buffer *bytes,
	int origin_changes,
	int origin_tainted)
{
	struct page_script *waiter;
	struct page_sheet *sheet;
	struct page_font *font;
	struct page_modules *modules;
	struct page *page;

	/* What it brought. */
	script_prefetched_set(entry, final_url, error, response_status, mime, headers, bytes, origin_changes, origin_tainted);

	/* No longer on its way; the view's fields forget it. */
	entry->pending = 0;
	*entry->owner = NULL;
	entry->owner = NULL;
	entry->request = NULL;

	/* A script no other waits for yet is made ready on a parse thread meanwhile. */
	script_prefetched_prepare(entry);

	/* A sheet or a font that waited reads it now. */
	sheet = entry->sheet_waiter;
	entry->sheet_waiter = NULL;
	if (sheet != NULL)
		page_sheets_preload_end(sheet, entry);
	font = entry->font_waiter;
	entry->font_waiter = NULL;
	if (font != NULL)
		page_fonts_preload_end(font, entry);
	modules = entry->module_waiter;
	entry->module_waiter = NULL;
	if (modules != NULL)
		page_modules_preload_end(modules, entry);

	/* The script that waited goes on at once, as a script whose own fetch ended does. */
	waiter = entry->waiter;
	entry->waiter = NULL;
	if (waiter == NULL)
		return;
	page = entry->page;
	script_waiter_go(waiter, entry);
	(void)script_run_ready(page);
	script_load_resume(page);
}

/*
 * Ends a pending preload the view lets go of while its page stays (its fetch
 * is cancelled): the script that waits for it fetches it itself, as one that
 * finds a preload that ended badly does.
 */
void
page_prefetched_cancel(
	struct page_prefetched *entry)
{
	struct page_script *waiter;
	struct page_sheet *sheet;
	struct page_font *font;
	struct page_modules *modules;

	/* No longer on its way; nothing came. */
	entry->pending = 0;
	entry->error = ECANCELED;
	entry->status = 0;
	*entry->owner = NULL;
	entry->owner = NULL;
	entry->request = NULL;

	/* A sheet or a font that waited fetches it itself. */
	sheet = entry->sheet_waiter;
	entry->sheet_waiter = NULL;
	if (sheet != NULL)
		page_sheets_preload_end(sheet, entry);
	font = entry->font_waiter;
	entry->font_waiter = NULL;
	if (font != NULL)
		page_fonts_preload_end(font, entry);
	modules = entry->module_waiter;
	entry->module_waiter = NULL;
	if (modules != NULL)
		page_modules_preload_end(modules, entry);

	/* The script that waited fetches it itself (one that cannot fails at the next checkpoint). */
	waiter = entry->waiter;
	entry->waiter = NULL;
	if (waiter == NULL)
		return;
	script_waiter_go(waiter, entry);
}

/*
 * Parses the page's location as a URL: its URL, or file: for the
 * absolute path of a file.  Returns EINVAL for a page without a location.
 */
int
page_url(
	const struct page *page,
	struct net_url *url)
{
	struct wb_buffer text;
	int local;
	int error;

	/* A page without a location. */
	if (page->base == NULL)
		return EINVAL;

	/* A path becomes a file: URL. */
	wb_buffer_init(&text);
	local = wb_os_path_is_absolute(page->base);
	if (local) {
		error = net_url_from_file_path(page->base, &text);
	} else {
		error = wb_buffer_append_string(&text, page->base);
	}

	/* The URL. */
	if (error == 0)
		error = net_url_parse(wb_buffer_string(&text), text.length, NULL, url);
	wb_buffer_release(&text);
	if (error != 0)
		return error;

	/* Succeeded: the caller releases the URL. */
	return 0;
}

/*
 * Makes the page's realm with the built-ins and makes its global object
 * the document's window.
 */
int
page_start_scripts(
	struct page *page)
{
	struct bind_host host;
	int error;

	/* The realm: in a heap shared with other pages, one their scripts may keep after this page, which goes with its last reference. */
	if (page->shared != NULL) {
		error = vm_realm_create_managed(page->heap, &page->realm);
		if (error != 0)
			return error;
		page->realm_cell = &page->realm->cell;
		script_share_symbols(page);
	} else {
		error = vm_realm_create(page->heap, &page->realm);
		if (error != 0)
			return error;
	}

	/* The language's built-in objects. */
	error = js_install_builtins(page->realm);
	if (error != 0)
		return error;

	/* The window, whose console goes to the page's, and whose location and cookies are the page's URL's. */
	memset(&host, 0, sizeof(host));
	host.context = page;
	host.windows = &page->windows;
	host.console = script_console;
	host.user_agent = net_user_agent();
	host.location = script_location;
	host.url_set = script_url_set;
	host.cookie_get = script_cookie_get;
	host.cookie_set = script_cookie_set;
	host.cookie_list = script_cookie_list;
	host.cookie_watch = script_cookie_watch;
	host.cookie_changed = script_cookie_changed;
	host.cookie_changes = script_cookie_changes;
	host.selector_engine = page_selector_engine;
	host.user_states_settle = page_user_states_settle;
	host.node_box = page_node_box;
	host.node_size = page_node_size;
	host.node_scroll_box = page_node_scroll_box;
	host.node_local_point = page_node_local_point;
	host.node_svg_matrix = page_node_svg_matrix;
	host.node_svg_text = page_node_svg_text;
	host.intersections = page_intersections;
	host.frames_note = page_frames_note;
	host.pseudo_box = page_pseudo_box;
	host.frame_capture = page_frame_capture;
	host.frame_view_transition = page_frame_view_transition;
	host.transition_reveal = page_transition_reveal;
	host.frame_removed = page_frame_removed;
	host.object_url_leaves = page_object_url_leaves;
	host.node_rects = page_node_rects;
	host.paint_candidates = page_paint_candidates;
	host.layout_waiting = page_layout_waiting;
	host.caret_rect = page_caret_rect;
	host.position_at = page_position_at;
	host.text_rects = page_text_rects;
	host.selection_changed = page_selection_changed;
	host.grid_tracks = page_grid_tracks;
	host.document_size = page_document_size;
	host.scroll = page_scroll;
	host.storage = page_storage_calls();
	host.computed_style = page_computed_style;
	host.cascaded_style = page_cascaded_style;
	host.custom_style = page_custom_style;
	host.scroll_to = page_scroll_to;
	host.scroll_reveal = page_auto_reveal;
	host.snap_place = page_snap_place;
	host.scroll_rest = page_snap_rest;
	host.scroll_script = page_scroll_motion_script;
	host.scroll_smooth = page_scroll_motion_document;
	host.scroll_motion = page_motion_step;
	host.rendering = page_rendering;
	host.yield = page_yield;
	host.frame_count = page_frame_count;
	host.parser_unblock = script_parser_unblock;
	host.parser_resume = script_parser_resume;
	host.render_blocked = script_render_blocked;
	host.blocking_changed = script_blocking_changed;
	host.frame_tally = page->frame_tally;
	host.node_inserted = script_node_inserted;
	host.node_removed = script_node_removed;
	host.style_changed = script_style_changed;
	host.link_changed = script_link_changed;
	host.links_before_meta = script_links_before_meta;
	host.checkpoint = script_checkpoint;
	host.thread_wake = script_wake;
	host.script_time = script_time;
	host.request = script_request;
	host.request_cancel = script_request_cancel;
	host.request_leave = script_request_leave;
	host.socket_open = page_socket_open;
	host.socket_drop = page_socket_drop;
	host.socket_send = page_socket_send;
	host.socket_close = page_socket_close;
	host.fetch_sync = script_fetch_sync;
	host.request_sync = script_request_sync;
	host.import_script = script_import;
	host.focused = page_focused_host;
	host.focus = page_focus_host;
	host.open_picker = script_open_picker;
	host.validation_message = page_bubble_open;
	host.press_extends = page_press_extends;
	host.control_restore = page_control_restore;
	host.elements_at = page_elements_at;
	host.child_elements_at = page_child_elements_at;
	host.child_document_size = page_child_document_size;
	host.child_containers_sync = page_child_containers_sync;
	host.zero_refresh = page_zero_refresh;
	host.media_font_unit = page_media_font_unit;
	host.child_scroll_to = page_child_scroll_to;
	host.child_motions = page_child_motions;
	host.child_rendering = page_child_rendering;
	host.child_animation_tick = page_child_animation_tick;
	host.child_animation_catch_up = page_child_animation_catch_up;
	host.child_node_removed = page_child_node_removed;
	host.pointer_capture = page_pointer_capture;
	host.document_write = script_document_write;
	host.document_open = script_document_open;
	host.document_stream_start = script_document_stream_start;
	host.document_stream_end = script_document_stream_end;
	host.stop_parser = script_stop_parser;
	host.stop_loads = script_stop_loads;
	host.before_unload = page_frame_before_unload;
	host.frame_script = page_frame_script;
	host.frame_made = page_frame_made;
	host.media = page_media_host;
	host.media_ranges = page_media_ranges;
	host.media_text = page_media_text;
	host.media_captions = page_media_captions_host;
	host.media_tap = page_media_tap_host;
	host.mse = &page_mse_calls;
	host.sounding = page_media_sounding;
	host.authenticator = &page_authenticator_calls;
	host.clipboard = &page_clipboard_calls;
	host.download = page_download;
	host.saves_files = script_saves_files;
	host.window_opener = script_window_opener;
	host.pdf_viewer = script_pdf_viewer;
	host.program_fullscreen = script_program_fullscreen;
	host.image = page_image_host;
	host.image_current = page_image_current;
	host.canvas_changed = page_canvas_changed;
	host.canvas_spares = page->canvas_spares;
	host.canvas_reclaim = &page->canvas_reclaim;
	if (page->shared != NULL)
		host.canvas_reclaim = &page->shared->canvas_reclaim;
	host.element_bitmap = page_element_bitmap;
	host.element_vector_draw = page_element_vector_draw;
	host.text_system = page_text_system;
	host.vt_pseudo_style = page_vt_pseudo_style;
	host.view_transition_active = page_view_transition_active;
	host.view_transition = page_view_transition;
	host.view_transition_style = page_view_transition_style;
	host.fonts_load = page_fonts_load;
	host.fonts_declare = page_fonts_declare;
	host.fonts_drop = page_fonts_drop;
	host.fonts_state = page_fonts_state;
	host.fonts_list = page_fonts_list;
	host.fonts_describe = page_fonts_describe;
	host.fonts_matching = page_fonts_matching;
	host.fonts_watch = page_fonts_watch;
	host.animation_tick = page_animation_tick;
	host.timeline_tick = page_timeline_tick;
	host.script_timeline = page_timeline_script;
	host.script_timeline_source = page_timeline_script_source;
	host.animation_catch_up = page_animation_catch_up;
	host.animation_time = page_animation_time;
	host.animation_elapsed = page_animation_elapsed;
	host.css_animations = page_css_animations;
	host.css_animation_sync = page_css_animation_sync;
	host.css_animation_control = page_css_animation_control;
	host.css_animation_range = page_css_animation_range;
	host.css_transition_endpoints = page_css_transition_endpoints;
	host.script_animation = page_script_animation;
	host.script_animation_time = page_script_animation_time;
	host.transition_change = page_transition_change;
	host.import_module = page_import_module;
	host.import_worklet = page_import_worklet;
	host.textarea_wrapped_value = page_textarea_wrapped_value;
	host.view_transition_pseudo_name = page_view_transition_pseudo_name;
	host.view_transition_keyframes = page_view_transition_keyframes;
	host.view_transition_rules = page_view_transition_rules_shown;
	host.link_sheet = page_sheets_link;
	host.link_sheet_state = page_sheets_link_state;
	host.import_sheet_state = page_sheets_import_state;
	host.sheets_generation = page_sheets_frame_generation;
	host.sheets_came = page_sheets_came;

	/* A frame keeps its style engine as the page does, unless the cache of style and layout is off. */
	host.keep_styles = page_cache_mode() != PAGE_CACHE_OFF;

	/* The window's interfaces live as long as it does, so they are made among the old cells. */
	vm_heap_pretenure_begin(page->heap);
	error = bind_window_create(page->realm, page->document, &host, &page->window);
	vm_heap_pretenure_end(page->heap);
	if (error != 0)
		return error;

	/* A page whose view is not seen is hidden from its first script. */
	if (page->background)
		bind_window_start_background(page->window);

	/* Succeeded: the page can run scripts. */
	return 0;
}

/* Gives a page's new realm the well-known symbols of the pages that share its heap: an agent has one of each. */
static void
script_share_symbols(
	struct page *page)
{
	struct page *other;
	unsigned symbol;

	/* The first page of the heap makes its own. */
	if (page->shared->pages.count == 0)
		return;

	/* Any page there has them all. */
	other = *(struct page **)wb_vector_at(&page->shared->pages, 0);
	for (symbol = 0; symbol < VM_SYMBOLS; symbol++)
		page->realm->symbols[symbol] = other->realm->symbols[symbol];
}

/* Waits one bounded actual loader step while recording monotonic elapsed waiting time. */
static int
script_settle_network(
	struct page *page,
	double wait,
	double *elapsed,
	int uncovered)
{
	struct vm_agent *agent;
	struct vm_segment_call call;
	uint64_t before;
	uint64_t after;
	int timeout;

	/* Headless network integration uses the same supported monotonic clock as the native view and loader. */
	*elapsed = 0;
	before = wb_os_monotonic_ns();

	/* The loader's network thread times its requests out itself; a missing loader cannot make request progress. */
	if (page->loader == NULL)
		return ENOTSUP;

	/* The wait in whole milliseconds; rounding upward prevents submillisecond busy waits. */
	timeout = (int)wait;
	if ((double)timeout < wait)
		timeout++;

	/* The news of the calling thread's client, waited for without advancing any virtual timer first. */
	net_loader_client_wait(page_client(page), timeout);

	/*
	 * A borrowed completion callback copies C metadata; outer Page timing drains child scripts and events later.
	 * When outer C code holds cells across the wait, callbacks dispatched here must not begin a covered task.
	 */
	agent = NULL;
	if (page->heap != NULL)
		agent = vm_heap_agent(page->heap);
	if (uncovered && agent != NULL)
		vm_segment_enter(agent, VM_COVER_NONE, __func__, &call);
	(void)net_loader_client_dispatch_until(page_client(page), UINT64_MAX);
	if (uncovered && agent != NULL)
		vm_segment_leave(agent, &call);
	after = wb_os_monotonic_ns();

	/* Monotonic elapsed duration, rather than a fabricated fixed tick, advances pending child waits. */
	if (after < before)
		return EIO;
	*elapsed = (double)(after - before) / 1000000;

	/* Succeeded: one actual network step completed outside child script/event dispatch. */
	return 0;
}

/* Waits about wait milliseconds without a loader (only an engine's thread goes on meanwhile), and says how long it waited. */
static int
script_settle_pause(
	double wait,
	double *elapsed)
{
	struct wb_mutex mutex;
	struct wb_cond cond;
	uint64_t before;
	uint64_t after;
	int error;

	/* A condition nobody signals, waited on until its limit. */
	*elapsed = 0;
	before = wb_os_monotonic_ns();
	mutex.handle = NULL;
	cond.handle = NULL;
	error = wb_mutex_init(&mutex);
	if (error == 0)
		error = wb_cond_init(&cond);
	if (error == 0) {
		wb_mutex_lock(&mutex);
		(void)wb_cond_wait_for(&cond, &mutex, (uint32_t)wait + 1U);
		wb_mutex_unlock(&mutex);
	}
	wb_cond_destroy(&cond);
	wb_mutex_destroy(&mutex);
	if (error != 0)
		return error;

	/* The time that went by. */
	after = wb_os_monotonic_ns();
	if (after < before)
		return EIO;
	*elapsed = (double)(after - before) / 1000000;
	return 0;
}

/* A synchronous GET of a web resource ended: its body and final URL are copied before the host's buffers go. */
static void
script_fetch_sync_done(
	void *context,
	int error,
	int status,
	const char *url,
	const char *headers,
	const unsigned char *bytes,
	size_t length,
	int type)
{
	struct script_sync_copy *copy;

	UNUSED_PARAMETER(status);
	UNUSED_PARAMETER(headers);
	UNUSED_PARAMETER(type);
	copy = context;
	copy->error = error;
	if (error != 0)
		return;
	if (copy->final_url != NULL) {
		wb_buffer_clear(copy->final_url);
		copy->error = wb_buffer_append_string(copy->final_url, url == NULL ? "" : url);
	}
	if (copy->error == 0 && length != 0U)
		copy->error = wb_buffer_append(copy->bytes, bytes, length);
}

/*
 * Fetches synchronously for legacy synchronous consumers such as the first
 * XHR pass.  A web resource is requested as a script's GET of the CORS mode,
 * so another origin's response is read only when its headers let the page
 * read it; a local or data resource is read at once.
 */
static int
script_fetch_sync(
	void *context,
	const char *href,
	struct wb_buffer *bytes,
	struct wb_buffer *final_url)
{
	struct script_sync_copy copy;
	struct bind_request request;
	struct wb_buffer location;
	struct page *page;
	int remote;
	int error;

	/* Whether the location is a web one. */
	page = context;
	if (page->base == NULL)
		return EINVAL;
	wb_buffer_init(&location);
	error = page_resolve_href(page, href, &location);
	remote = error == 0 && net_loader_takes(wb_buffer_string(&location));
	wb_buffer_release(&location);
	if (error != 0)
		return error;

	/* A local or data resource is read at once. */
	if (!remote)
		return page_fetch_now(page, href, NET_FETCH_SCRIPT_API, bytes, final_url, NULL, NULL);

	/* A web resource goes with the checks of a script's request, waited for. */
	memset(&request, 0, sizeof(request));
	request.method = "GET";
	request.href = href;
	request.credentials = BIND_CREDENTIALS_SAME_ORIGIN;
	request.mode = BIND_MODE_CORS;
	copy.error = ENOSYS;
	copy.bytes = bytes;
	copy.final_url = final_url;
	error = script_request_sync(page, &request, script_fetch_sync_done, &copy);
	if (error == 0)
		error = copy.error;
	return error;
}

/* Tells the console why a script's request was refused. */
static void
script_access_refused(
	struct page *page,
	const struct script_access *access,
	const char *location,
	const char *why)
{
	struct wb_buffer origin;
	struct wb_buffer message;
	int error;

	/* A request left behind by its page has no console to say it on. */
	if (page == NULL || page->window == NULL)
		return;
	wb_buffer_init(&origin);
	wb_buffer_init(&message);
	error = script_access_origin(page, access, &origin);
	if (error == 0 &&
	    wb_buffer_printf(&message, "Access to %s from origin %s was blocked: %s", location, wb_buffer_string(&origin), why) == 0)
		bind_console(page->window, BIND_CONSOLE_ERROR, wb_buffer_string(&message));
	wb_buffer_release(&message);
	wb_buffer_release(&origin);
}

/*
 * Works out what a script's request to a web location may do (struct
 * script_access) from its mode and credentials mode.  A request of the
 * same-origin mode to another origin is refused (EACCES) before it is sent.
 */
static int
script_access_start(
	struct page *page,
	const struct bind_request *request,
	const char *location,
	struct script_access *access)
{
	struct net_send send;

	/* The origin it is made from, and the site for cookies of a frame's document. */
	access->origin[0] = '\0';
	access->site[0] = '\0';
	if (request->window != NULL && request->window != page->window) {
		memset(&send, 0, sizeof(send));
		page_window_cookie_send(page, request->window, &send);
		if (send.cookie_site != NULL)
			snprintf(access->site, sizeof(access->site), "%s", strlen(send.cookie_site) < sizeof(access->site) ? send.cookie_site : "null");
	}
	if (request->origin == NULL) {
		access->own = page_url_own_origin(page, location);
	} else {
		if (strlen(request->origin) < sizeof(access->origin))
			strcpy(access->origin, request->origin);
		else
			strcpy(access->origin, "null");
		access->own = script_access_owns(page, access, location);
	}
	access->mode = request->mode;
	access->preflight = request->preflight != 0;
	access->event_source = request->event_source != 0;
	access->redirect = request->redirect;
	/* The BIND_CACHE_* and the NET_CACHE_* modes have the same values. */
	access->cache = request->cache;
	access->include = request->credentials == BIND_CREDENTIALS_INCLUDE;
	if (request->credentials == BIND_CREDENTIALS_INCLUDE)
		access->credentials = NET_CREDENTIALS_INCLUDE;
	else if (request->credentials == BIND_CREDENTIALS_OMIT)
		access->credentials = NET_CREDENTIALS_OMIT;
	else
		access->credentials = NET_CREDENTIALS_SAME_ORIGIN;
	if (request->mode == BIND_MODE_SAME_ORIGIN && !access->own) {
		script_access_refused(page, access, location, "the request's mode is same-origin");
		return EACCES;
	}
	if (request->mode == BIND_MODE_NAVIGATE) {
		script_access_refused(page, access, location, "the request's mode is navigate");
		return EACCES;
	}
	if (request->mode == BIND_MODE_NO_CORS && !script_method_safelisted(request->method)) {
		script_access_refused(page, access, location, "the request's mode is no-cors and its method is not GET, HEAD or POST");
		return EACCES;
	}
	return 0;
}

/* Writes the origin a script's request is made from, serialized. */
static int
script_access_origin(
	struct page *page,
	const struct script_access *access,
	struct wb_buffer *out)
{
	if (access->origin[0] != '\0')
		return wb_buffer_append_string(out, access->origin);

	/* A request left behind by its page has kept its origin; one that did not has an opaque one. */
	if (page == NULL)
		return wb_buffer_append_string(out, "null");
	return page_origin_text(page, out);
}

/* Fills what a script's request needs for its SameSite cookies: started by its origin, under its document's site for cookies. */
static void
script_access_cookie_send(
	struct page *page,
	const struct script_access *access,
	struct net_send *send)
{
	/* A request left behind by its page sends what it started with. */
	if (page == NULL) {
		send->cookie_site = NULL;
		send->cookie_initiator = NULL;
		send->cookie_top_level = 0;
		send->from_secure = access->kept_secure;
		if (access->kept_site[0] != '\0') {
			send->cookie_site = access->kept_site;
			send->cookie_initiator = access->origin;
		}
		return;
	}

	page_cookie_send(page, access->origin[0] != '\0' ? access->origin : NULL, send);
	if (send->cookie_site != NULL && access->site[0] != '\0')
		send->cookie_site = access->site;
}

/* Tells whether a URL is of the origin a script's request is made from. */
static int
script_access_owns(
	struct page *page,
	const struct script_access *access,
	const char *url)
{
	if (access->origin[0] == '\0' && page != NULL)
		return page_url_own_origin(page, url);
	return page_origin_owns(access->origin, url);
}

/*
 * Writes into a request's access what its page gives it, so that it can go on without the page (a request kept
 * alive): the origin it is made from and the site for cookies.  Returns 1, or 0 when it cannot.
 */
static int
script_access_keep(
	struct page *page,
	struct script_access *access)
{
	struct wb_buffer origin;
	struct wb_buffer site;
	struct net_url url;
	struct net_send send;
	int error;

	/* The origin, "null" when it is longer than the copy holds. */
	if (access->origin[0] == '\0') {
		wb_buffer_init(&origin);
		error = page_origin_text(page, &origin);
		if (error == 0 && origin.length < sizeof(access->origin))
			strcpy(access->origin, wb_buffer_string(&origin));
		else if (error == 0)
			strcpy(access->origin, "null");
		wb_buffer_release(&origin);
		if (error != 0)
			return 0;
	}

	/* Whether its document is a secure one. */
	memset(&send, 0, sizeof(send));
	page_cookie_send(page, access->origin, &send);
	access->kept_secure = send.from_secure;

	/* The site for cookies of a frame's document that gave its own. */
	if (access->site[0] != '\0') {
		strcpy(access->kept_site, access->site);
		return 1;
	}

	/* A page that is no web page has none. */
	memset(&send, 0, sizeof(send));
	page_cookie_send(page, NULL, &send);
	if (send.cookie_site == NULL)
		return 1;

	/* The page's is its location, which may be longer than the copy holds: its origin is of the same site. */
	memset(&url, 0, sizeof(url));
	wb_buffer_init(&site);
	error = net_url_parse(send.cookie_site, strlen(send.cookie_site), NULL, &url);
	if (error == 0)
		error = net_url_component(&url, NET_URL_ORIGIN, &site);
	if (error == 0 && site.length < sizeof(access->kept_site))
		strcpy(access->kept_site, wb_buffer_string(&site));
	else
		strcpy(access->kept_site, "null");
	wb_buffer_release(&site);
	net_url_release(&url);

	/* Succeeded: the access stands alone. */
	return 1;
}

/*
 * Judges the last response to a script's request against its access without saying why in the console: a response of
 * a request whose hops all stayed in its origin is given as it is; any other is made opaque for the no-cors mode
 * (*opaque is 1), refused for the same-origin mode, and otherwise given only when its headers let the request's origin
 * ("null" after a redirect crossed origins) read it (*cors is 1 then, and script_cors_headers() narrows what it
 * reads).  url is the response's last URL.  Returns 0, SCRIPT_REFUSED_MODE (the same-origin mode) or
 * SCRIPT_REFUSED_CORS.
 */
static int
script_access_readable(
	struct page *page,
	const struct script_access *access,
	const struct script_hop *hop,
	const char *url,
	const char *headers,
	size_t length,
	int *opaque,
	int *cors)
{
	struct wb_buffer origin;
	int allowed;

	*opaque = 0;
	*cors = 0;
	if (!hop->tainted && url != NULL && url[0] != '\0' && script_access_owns(page, access, url))
		return 0;
	if (access->mode == BIND_MODE_NO_CORS) {
		*opaque = 1;
		return 0;
	}
	if (access->mode == BIND_MODE_SAME_ORIGIN)
		return SCRIPT_REFUSED_MODE;
	wb_buffer_init(&origin);
	allowed = script_hop_origin(page, access, hop, &origin) == 0 &&
	    page_cors_allows_origin(wb_buffer_string(&origin), headers, length, access->include);
	wb_buffer_release(&origin);
	if (allowed) {
		*cors = 1;
		return 0;
	}
	return SCRIPT_REFUSED_CORS;
}

/*
 * Checks the last response to a script's request against its access as script_access_readable does, and says in the
 * console why a response is refused.  location is what the message names.  Returns 0 or EACCES.
 */
static int
script_access_check(
	struct page *page,
	const struct script_access *access,
	const struct script_hop *hop,
	const char *location,
	const char *url,
	const char *headers,
	size_t length,
	int *opaque,
	int *cors)
{
	int refused;

	refused = script_access_readable(page, access, hop, url, headers, length, opaque, cors);
	if (refused == SCRIPT_REFUSED_MODE) {
		script_access_refused(page, access, location, "the request's mode is same-origin and it was redirected to another origin");
		return EACCES;
	}
	if (refused == SCRIPT_REFUSED_CORS) {
		script_access_refused(page, access, location, access->include ?
		    "the response does not allow it with credentials (Access-Control-Allow-Origin, Access-Control-Allow-Credentials)" :
		    "the response does not allow it (Access-Control-Allow-Origin)");
		return EACCES;
	}
	return 0;
}

/* Tells whether a header name (name_length bytes) is one of the comma-separated tokens of list. */
static int
script_cors_listed(
	const char *name,
	size_t name_length,
	const char *list,
	size_t list_length)
{
	const char *end;
	size_t start;
	size_t stop;
	size_t index;
	size_t token;
	int same;

	/* Each token, without the white space around it. */
	start = 0;
	while (start <= list_length) {
		end = memchr(list + start, ',', list_length - start);
		stop = end != NULL ? (size_t)(end - list) : list_length;
		token = stop;
		while (start < token && (list[start] == ' ' || list[start] == '\t' || list[start] == '\r'))
			start++;
		while (token > start && (list[token - 1U] == ' ' || list[token - 1U] == '\t' || list[token - 1U] == '\r'))
			token--;
		if (token - start == name_length && name_length != 0) {
			same = 1;
			for (index = 0; index < name_length; index++) {
				if (tolower((unsigned char)list[start + index]) != tolower((unsigned char)name[index]))
					same = 0;
			}
			if (same)
				return 1;
		}
		start = stop + 1U;
	}
	return 0;
}

/* One token of the exposed-names list: bytes points into the (lower-cased) list. */
struct script_cors_token {
	const char *bytes;
	size_t length;
};

/* Orders tokens by their bytes ignoring ASCII case, then by length (for qsort and bsearch). */
static int
script_cors_token_compare(const void *left, const void *right)
{
	const struct script_cors_token *a;
	const struct script_cors_token *b;
	size_t common;
	size_t index;
	int difference;

	a = left;
	b = right;
	common = a->length < b->length ? a->length : b->length;
	for (index = 0; index < common; index++) {
		difference = tolower((unsigned char)a->bytes[index]) - tolower((unsigned char)b->bytes[index]);
		if (difference != 0)
			return difference;
	}
	if (a->length != b->length)
		return a->length < b->length ? -1 : 1;
	return 0;
}

/* Tells whether the sorted tokens (count of them) hold the name (length bytes). */
static int
script_cors_token_found(const struct wb_vector *tokens, const char *name, size_t length)
{
	struct script_cors_token key;

	if (tokens->count == 0 || length == 0)
		return 0;
	key.bytes = name;
	key.length = length;
	return bsearch(&key, tokens->items, tokens->count, sizeof(key), script_cors_token_compare) != NULL;
}

/*
 * Writes into out the header lines another origin's response shows a script: the CORS-safelisted ones and the
 * ones its Access-Control-Expose-Headers names (all of them for "*" when the request carried no credentials).
 * headers is a list of "Name: value" lines, each ending in LF.  Returns 0 or ENOMEM.
 */
static int
script_cors_headers(
	const char *headers,
	size_t length,
	int include,
	struct wb_buffer *out)
{
	static const char expose[] = "access-control-expose-headers";
	static const char safelisted[] = "cache-control,content-language,content-length,content-type,expires,last-modified,pragma";
	struct wb_buffer list;
	struct wb_vector tokens;
	struct script_cors_token token;
	const char *line;
	const char *end;
	const char *colon;
	size_t span;
	size_t name_length;
	size_t remain;
	size_t start;
	size_t stop;
	size_t index;
	int all;
	int error;

	/* The names exposed: every such header line, joined. */
	wb_buffer_init(&list);
	error = script_header_joined(headers, length, expose, &list);

	/* The tokens of the list, lower-cased in place and sorted, so each line costs one binary search. */
	wb_vector_init(&tokens, sizeof(struct script_cors_token));
	for (index = 0; index < list.length; index++)
		list.data[index] = (unsigned char)tolower(list.data[index]);
	start = 0;
	while (error == 0 && start <= list.length && list.length != 0) {
		end = memchr(list.data + start, ',', list.length - start);
		stop = end != NULL ? (size_t)(end - (const char *)list.data) : list.length;
		token.length = stop;
		while (start < token.length && (list.data[start] == ' ' || list.data[start] == '\t' || list.data[start] == '\r'))
			start++;
		while (token.length > start && (list.data[token.length - 1U] == ' ' || list.data[token.length - 1U] == '\t' ||
		    list.data[token.length - 1U] == '\r'))
			token.length--;
		token.length -= start;
		token.bytes = (const char *)list.data + start;
		if (token.length != 0)
			error = wb_vector_push(&tokens, &token);
		start = stop + 1U;
	}
	if (error == 0 && tokens.count > 1U)
		qsort(tokens.items, tokens.count, sizeof(token), script_cors_token_compare);
	all = error == 0 && !include && script_cors_token_found(&tokens, "*", 1U);

	/* The lines to show. */
	line = headers;
	remain = length;
	while (error == 0 && remain != 0) {
		end = memchr(line, '\n', remain);
		span = end != NULL ? (size_t)(end - line) : remain;
		colon = memchr(line, ':', span);
		name_length = colon != NULL ? (size_t)(colon - line) : 0;
		if (name_length != 0 && (all || script_cors_listed(line, name_length, safelisted, sizeof(safelisted) - 1U) ||
		    script_cors_token_found(&tokens, line, name_length))) {
			error = wb_buffer_append(out, line, span);
			if (error == 0)
				error = wb_buffer_append_byte(out, '\n');
		}
		line += end != NULL ? span + 1U : span;
		remain -= end != NULL ? span + 1U : span;
	}
	wb_vector_release(&tokens);
	wb_buffer_release(&list);
	return error;
}

/* Appends to out the values of every header line of a name (in lower case) in headers ("Name: value" lines, each ending in LF), joined by commas.  Returns 0 or ENOMEM. */
static int
script_header_joined(
	const char *headers,
	size_t length,
	const char *name,
	struct wb_buffer *out)
{
	const char *line;
	const char *end;
	const char *colon;
	size_t span;
	size_t remain;
	size_t name_length;
	int error;

	error = 0;
	name_length = strlen(name);
	line = headers;
	remain = length;
	while (error == 0 && remain != 0) {
		end = memchr(line, '\n', remain);
		span = end != NULL ? (size_t)(end - line) : remain;
		colon = memchr(line, ':', span);
		if (colon != NULL && (size_t)(colon - line) == name_length && script_cors_listed(line, name_length, name, name_length)) {
			if (out->length != 0)
				error = wb_buffer_append_byte(out, ',');
			if (error == 0)
				error = wb_buffer_append(out, colon + 1, span - name_length - 1U);
		}
		line += end != NULL ? span + 1U : span;
		remain -= end != NULL ? span + 1U : span;
	}
	return error;
}

/* Tells whether a method is CORS-safelisted (GET, HEAD or POST; NULL is GET): such a method needs no preflight. */
static int
script_method_safelisted(
	const char *method)
{
	return method == NULL || strcmp(method, "GET") == 0 || strcmp(method, "HEAD") == 0 || strcmp(method, "POST") == 0;
}

/* Tells whether a byte may not be in the value of a CORS-safelisted request-header. */
static int
script_header_unsafe_byte(
	unsigned char byte)
{
	return (byte < 0x20U && byte != '\t') || byte == 0x7fU || (byte != 0 && strchr("\"():<>?@[\\]{}", byte) != NULL);
}

/*
 * Tells whether a request header (its name, and its value without the white space around it) is CORS-safelisted:
 * Accept, Accept-Language, Content-Language, a Content-Type of a form or of plain text, or a Range of one range
 * from a first byte, with a value of at most 128 bytes, each of the bytes its name allows.
 */
static int
script_header_safelisted(
	const char *name,
	size_t name_length,
	const char *value,
	size_t value_length)
{
	char essence[40];
	unsigned long long first;
	unsigned long long last;
	size_t index;
	size_t start;
	size_t stop;
	size_t digits;
	int accept;
	unsigned char byte;

	if (value_length > SCRIPT_SAFELISTED_VALUE_MAX)
		return 0;

	/* Accept and Content-Type: no unsafe byte, and for Content-Type the essence of a form or of plain text. */
	accept = script_cors_listed(name, name_length, "accept", 6U);
	if (accept || script_cors_listed(name, name_length, "content-type", 12U)) {
		for (index = 0; index < value_length; index++) {
			if (script_header_unsafe_byte((unsigned char)value[index]))
				return 0;
		}
		if (accept)
			return 1;
		stop = 0;
		while (stop < value_length && value[stop] != ';')
			stop++;
		start = 0;
		while (start < stop && (value[start] == ' ' || value[start] == '\t'))
			start++;
		while (stop > start && (value[stop - 1U] == ' ' || value[stop - 1U] == '\t'))
			stop--;
		if (stop - start >= sizeof(essence))
			return 0;
		for (index = start; index < stop; index++)
			essence[index - start] = (char)tolower((unsigned char)value[index]);
		essence[stop - start] = '\0';
		return strcmp(essence, "application/x-www-form-urlencoded") == 0 || strcmp(essence, "multipart/form-data") == 0 ||
		    strcmp(essence, "text/plain") == 0;
	}

	/* The languages: letters, digits and a few marks. */
	if (script_cors_listed(name, name_length, "accept-language", 15U) || script_cors_listed(name, name_length, "content-language", 16U)) {
		for (index = 0; index < value_length; index++) {
			byte = (unsigned char)value[index];
			if (!((byte >= '0' && byte <= '9') || (byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z') ||
			    (byte != 0 && strchr(" *,-.;=", byte) != NULL)))
				return 0;
		}
		return 1;
	}

	/* Range: bytes=FIRST- or bytes=FIRST-LAST, LAST not below FIRST (the numbers stop growing past 10^17). */
	if (script_cors_listed(name, name_length, "range", 5U)) {
		if (value_length < 8U || memcmp(value, "bytes=", 6U) != 0)
			return 0;
		index = 6U;
		first = 0;
		for (digits = 0; index < value_length && value[index] >= '0' && value[index] <= '9'; digits++, index++) {
			if (first < 100000000000000000ULL)
				first = first * 10U + (unsigned long long)(value[index] - '0');
		}
		if (digits == 0 || index == value_length || value[index] != '-')
			return 0;
		index++;
		last = 0;
		for (digits = 0; index < value_length && value[index] >= '0' && value[index] <= '9'; digits++, index++) {
			if (last < 100000000000000000ULL)
				last = last * 10U + (unsigned long long)(value[index] - '0');
		}
		if (index != value_length)
			return 0;
		return digits == 0 || last >= first;
	}

	/* Any other header is not safelisted. */
	return 0;
}

/* Tells whether two header names of length bytes are the same, whatever the case. */
static int
script_name_equal(
	const char *left,
	const char *right,
	size_t length)
{
	size_t index;

	for (index = 0; index < length; index++) {
		if (tolower((unsigned char)left[index]) != tolower((unsigned char)right[index]))
			return 0;
	}
	return 1;
}

/* Appends to out the values of every line of the name of line (name_length bytes), in lines ("Name: value" ending in CR LF), trimmed and joined by ", ": the value a header of that name has once its lines are combined.  Returns 0 or ENOMEM. */
static int
script_lines_joined(
	const char *lines,
	const char *line,
	size_t name_length,
	struct wb_buffer *out)
{
	const char *current;
	const char *end;
	const char *colon;
	const char *value;
	size_t length;
	size_t value_length;
	int error;

	error = 0;
	current = lines;
	while (error == 0 && *current != '\0') {
		end = strchr(current, '\n');
		length = end != NULL ? (size_t)(end - current) : strlen(current);
		value_length = length != 0 && current[length - 1U] == '\r' ? length - 1U : length;
		colon = memchr(current, ':', value_length);
		if (colon != NULL && (size_t)(colon - current) == name_length && script_name_equal(current, line, name_length)) {
			value = colon + 1;
			value_length -= name_length + 1U;
			while (value_length != 0 && (*value == ' ' || *value == '\t')) {
				value++;
				value_length--;
			}
			while (value_length != 0 && (value[value_length - 1U] == ' ' || value[value_length - 1U] == '\t'))
				value_length--;
			if (out->length != 0)
				error = wb_buffer_append(out, ", ", 2U);
			if (error == 0)
				error = wb_buffer_append(out, value, value_length);
		}
		current += end != NULL ? length + 1U : length;
	}
	return error;
}

/* Tells whether an earlier line of lines (before line) has the name of line (name_length bytes). */
static int
script_lines_repeat(
	const char *lines,
	const char *line,
	size_t name_length)
{
	const char *current;
	const char *end;
	const char *colon;
	size_t length;

	current = lines;
	while (current < line) {
		end = strchr(current, '\n');
		length = end != NULL ? (size_t)(end - current) : strlen(current);
		colon = memchr(current, ':', length);
		if (colon != NULL && (size_t)(colon - current) == name_length && script_name_equal(current, line, name_length))
			return 1;
		current += end != NULL ? length + 1U : length;
	}
	return 0;
}

/*
 * Appends to out the lines of a no-cors request's header lines (each "Name: value" ending in CR LF) that may go:
 * the no-CORS-safelisted ones (Accept, Accept-Language, Content-Language and Content-Type, CORS-safelisted) and the
 * Referer the binding added.  Returns 0 or ENOMEM.
 */
static int
script_no_cors_lines(
	const char *lines,
	struct wb_buffer *out)
{
	struct wb_buffer joined;
	const char *line;
	const char *end;
	const char *colon;
	size_t length;
	size_t name_length;
	int keep;
	int error;

	error = 0;
	line = lines;
	while (error == 0 && *line != '\0') {
		end = strchr(line, '\n');
		length = end != NULL ? (size_t)(end - line) : strlen(line);
		colon = memchr(line, ':', length);
		keep = 0;
		if (colon != NULL && colon != line) {
			name_length = (size_t)(colon - line);
			if (script_cors_listed(line, name_length, "referer", 7U)) {
				keep = 1;
			} else if (script_cors_listed(line, name_length, "accept", 6U) || script_cors_listed(line, name_length, "accept-language", 15U) ||
			    script_cors_listed(line, name_length, "content-language", 16U) || script_cors_listed(line, name_length, "content-type", 12U)) {
				/* The value the lines of the name have together is the one that must be safelisted. */
				wb_buffer_init(&joined);
				error = script_lines_joined(lines, line, name_length, &joined);
				if (error == 0)
					keep = script_header_safelisted(line, name_length, wb_buffer_string(&joined), joined.length);
				wb_buffer_release(&joined);
			}
		}
		if (error == 0 && keep)
			error = wb_buffer_append(out, line, end != NULL ? length + 1U : length);
		line += end != NULL ? length + 1U : length;
	}
	return error;
}

/*
 * Writes into names the CORS-unsafe request-header names of a script's header lines (each "Name: value" ending in
 * CR LF; NULL for none): those of the lines that are not CORS-safelisted, and those of all the safelisted ones when
 * their values together pass 1024 bytes; in lower case, sorted, each once, joined by commas ("" for none).  The
 * Referer the binding added is not the script's, nor the Last-Event-ID of an EventSource.  Returns 0 or ENOMEM.
 */
static int
script_preflight_names(
	const char *lines,
	int event_source,
	struct wb_buffer *names)
{
	struct wb_buffer folded;
	struct wb_buffer joined;
	struct wb_vector unsafe;
	struct wb_vector safe;
	struct script_cors_token token;
	const struct script_cors_token *current;
	const char *line;
	const char *end;
	const char *colon;
	size_t length;
	size_t name_length;
	size_t value_length;
	size_t total;
	size_t index;
	int error;

	/* The lines again in lower case: the names are taken from them. */
	wb_buffer_init(&folded);
	wb_vector_init(&unsafe, sizeof(struct script_cors_token));
	wb_vector_init(&safe, sizeof(struct script_cors_token));
	error = 0;
	if (lines != NULL)
		error = wb_buffer_append_string(&folded, lines);
	for (index = 0; index < folded.length; index++)
		folded.data[index] = (unsigned char)tolower(folded.data[index]);

	/* Each line, safelisted or not. */
	total = 0;
	line = lines;
	while (error == 0 && line != NULL && *line != '\0') {
		end = strchr(line, '\n');
		length = end != NULL ? (size_t)(end - line) : strlen(line);
		value_length = length != 0 && line[length - 1U] == '\r' ? length - 1U : length;
		colon = memchr(line, ':', value_length);
		if (colon != NULL && colon != line && !script_cors_listed(line, (size_t)(colon - line), "referer", 7U) &&
		    !(event_source && script_cors_listed(line, (size_t)(colon - line), "last-event-id", 13U))) {
			name_length = (size_t)(colon - line);
			token.bytes = (const char *)folded.data + (line - lines);
			token.length = name_length;
			/* The value the lines of the name have together is the one that is judged, once. */
			wb_buffer_init(&joined);
			error = script_lines_joined(lines, line, name_length, &joined);
			if (error == 0 && script_header_safelisted(line, name_length, wb_buffer_string(&joined), joined.length)) {
				if (!script_lines_repeat(lines, line, name_length)) {
					total += joined.length;
					error = wb_vector_push(&safe, &token);
				}
			} else if (error == 0) {
				error = wb_vector_push(&unsafe, &token);
			}
			wb_buffer_release(&joined);
		}
		line += end != NULL ? length + 1U : length;
	}
	for (index = 0; error == 0 && total > SCRIPT_SAFELISTED_TOTAL_MAX && index < safe.count; index++)
		error = wb_vector_push(&unsafe, wb_vector_at(&safe, index));

	/* Sorted, each once. */
	if (error == 0 && unsafe.count > 1U)
		qsort(unsafe.items, unsafe.count, sizeof(token), script_cors_token_compare);
	for (index = 0; error == 0 && index < unsafe.count; index++) {
		current = wb_vector_at(&unsafe, index);
		if (index != 0 && script_cors_token_compare(current, wb_vector_at(&unsafe, index - 1U)) == 0)
			continue;
		if (names->length != 0)
			error = wb_buffer_append_byte(names, ',');
		if (error == 0)
			error = wb_buffer_append(names, current->bytes, current->length);
	}
	wb_vector_release(&safe);
	wb_vector_release(&unsafe);
	wb_buffer_release(&folded);
	return error;
}

/*
 * Writes the header lines of the preflight (an OPTIONS request) of a hop of a script's request: its Origin, the method
 * and the unsafe header names (comma-separated; "" for none) it asks leave for, and the Referer of the hop's lines.
 */
static int
script_preflight_lines(
	struct page *page,
	const struct script_access *access,
	const struct script_hop *hop,
	const char *names,
	struct wb_buffer *out)
{
	struct wb_buffer origin;
	const char *line;
	const char *end;
	size_t length;
	int error;

	wb_buffer_init(&origin);
	error = script_hop_origin(page, access, hop, &origin);
	if (error == 0)
		error = wb_buffer_printf(out, "Origin: %s\r\nAccess-Control-Request-Method: %s\r\n", wb_buffer_string(&origin),
		    hop->method != NULL ? hop->method : "GET");
	if (error == 0 && names[0] != '\0')
		error = wb_buffer_printf(out, "Access-Control-Request-Headers: %s\r\n", names);
	wb_buffer_release(&origin);

	/* The Referer goes with it as with the request. */
	line = hop->lines;
	while (error == 0 && line != NULL && *line != '\0') {
		end = strchr(line, '\n');
		length = end != NULL ? (size_t)(end - line) + 1U : strlen(line);
		if (length > 8U && line[7] == ':' && script_cors_listed(line, 7U, "referer", 7U))
			error = wb_buffer_append(out, line, length);
		line += length;
	}
	return error;
}

/* Tells whether a method is one of the comma-separated tokens of list, matched exactly (a method's case counts). */
static int
script_cors_method_listed(
	const char *method,
	const char *list,
	size_t list_length)
{
	const char *end;
	size_t method_length;
	size_t start;
	size_t stop;
	size_t token;

	method_length = strlen(method);
	start = 0;
	while (start <= list_length) {
		end = memchr(list + start, ',', list_length - start);
		stop = end != NULL ? (size_t)(end - list) : list_length;
		token = stop;
		while (start < token && (list[start] == ' ' || list[start] == '\t'))
			start++;
		while (token > start && (list[token - 1U] == ' ' || list[token - 1U] == '\t'))
			token--;
		if (token - start == method_length && method_length != 0 && memcmp(list + start, method, method_length) == 0)
			return 1;
		start = stop + 1U;
	}
	return 0;
}

/*
 * Checks the response to the preflight of a script's request (its method, and its unsafe header names joined by
 * commas): an ok status (a redirect is not followed), the request's origin allowed (with the credentials of an
 * include request), and the method and each name in Access-Control-Allow-Methods and Access-Control-Allow-Headers
 * ("*" stands for any when the request carries no credentials).  Returns 0, EACCES (said on the console) or ENOMEM.
 */
static int
script_preflight_check(
	struct page *page,
	const struct script_access *access,
	const struct script_hop *hop,
	const char *names,
	const struct net_response *response)
{
	struct wb_buffer origin;
	struct wb_buffer methods;
	struct wb_buffer allowed;
	struct wb_buffer why;
	const char *method;
	const char *headers;
	const char *name;
	const char *end;
	size_t length;
	size_t name_length;
	int error;

	method = hop->method != NULL ? hop->method : "GET";
	headers = wb_buffer_string(&response->headers);
	length = response->headers.length;
	wb_buffer_init(&origin);
	wb_buffer_init(&methods);
	wb_buffer_init(&allowed);
	wb_buffer_init(&why);
	error = 0;

	/* The status, then the origin. */
	if (net_http_is_redirect(response->status))
		error = wb_buffer_append_string(&why, "Redirect is not allowed for a preflight request.");
	else if (response->status < 200 || response->status > 299)
		error = wb_buffer_append_string(&why, "Response to preflight request doesn't pass access control check: It does not have HTTP ok status.");
	if (error == 0 && why.length == 0) {
		error = script_hop_origin(page, access, hop, &origin);
		if (error == 0 && !page_cors_allows_origin(wb_buffer_string(&origin), headers, length, access->include))
			error = wb_buffer_append_string(&why, access->include ?
			    "Response to preflight request doesn't pass access control check: the response does not allow it with credentials (Access-Control-Allow-Origin, Access-Control-Allow-Credentials)" :
			    "Response to preflight request doesn't pass access control check: the response does not allow it (Access-Control-Allow-Origin)");
	}

	/* The method and the header names. */
	if (error == 0 && why.length == 0)
		error = script_header_joined(headers, length, "access-control-allow-methods", &methods);
	if (error == 0 && why.length == 0)
		error = script_header_joined(headers, length, "access-control-allow-headers", &allowed);
	if (error == 0 && why.length == 0 && !script_method_safelisted(method) &&
	    !script_cors_method_listed(method, wb_buffer_string(&methods), methods.length) &&
	    (access->include || !script_cors_method_listed("*", wb_buffer_string(&methods), methods.length)))
		error = wb_buffer_printf(&why, "Method %s is not allowed by Access-Control-Allow-Methods in preflight response.", method);
	name = names;
	while (error == 0 && why.length == 0 && *name != '\0') {
		end = strchr(name, ',');
		name_length = end != NULL ? (size_t)(end - name) : strlen(name);
		if (!script_cors_listed(name, name_length, wb_buffer_string(&allowed), allowed.length) &&
		    (access->include || !script_cors_listed("*", 1U, wb_buffer_string(&allowed), allowed.length)))
			error = wb_buffer_printf(&why, "Request header field %.*s is not allowed by Access-Control-Allow-Headers in preflight response.",
			    (int)name_length, name);
		name += end != NULL ? name_length + 1U : name_length;
	}

	/* A refusal is said on the console. */
	if (error == 0 && why.length != 0) {
		script_access_refused(page, access, hop->location, wb_buffer_string(&why));
		error = EACCES;
	}
	wb_buffer_release(&why);
	wb_buffer_release(&allowed);
	wb_buffer_release(&methods);
	wb_buffer_release(&origin);
	return error;
}

/*
 * Fills what a classic script's request needs to be a CORS request (its crossorigin attribute asked for it): the mode, the Origin line
 * (kept in header, which send then points into) and the credentials (an anonymous one sends cookies only to its own origin).
 * origin receives the origin the request is made from.  Returns 0 or an errno value.
 */
static int
script_cors_send(
	struct page *page,
	struct bind_window *window,
	int cors,
	const char *location,
	struct wb_buffer *origin,
	struct wb_buffer *header,
	struct net_send *send)
{
	int error;

	/* The origin the request is made from. */
	error = page_request_origin(page, window, origin);
	if (error != 0)
		return error;
	return page_script_cors_fill(wb_buffer_string(origin), cors, location, header, send);
}

/* Serializes the origin a script's request is made from: the window's own when it names one, else the document's. */
int
page_request_origin(
	struct page *page,
	struct bind_window *window,
	struct wb_buffer *origin)
{
	int given;
	int error;

	given = 0;
	error = bind_window_request_origin(window != NULL ? window : page->window, origin, &given);
	if (error == 0 && !given)
		error = page_origin_text(page, origin);
	return error;
}

/*
 * Fills what a classic script's CORS request to a location made from an origin (serialized) needs: the mode, the Origin
 * line (kept in header, which send then points into) and the credentials (an anonymous one sends cookies only to its own
 * origin).  The view's fetch ahead makes the same request as the parser would.  Returns 0 or ENOMEM.
 */
int
page_script_cors_fill(
	const char *origin,
	int cors,
	const char *location,
	struct wb_buffer *header,
	struct net_send *send)
{
	int error;

	error = wb_buffer_printf(header, "Origin: %s\r\n", origin);
	if (error != 0)
		return error;

	/* A request of this mode always says who asks, even in its own origin. */
	send->headers = wb_buffer_string(header);
	send->mode = NET_MODE_CORS;
	if (cors == PAGE_CORS_ANONYMOUS)
		send->credentials = page_origin_owns(origin, location) ? NET_CREDENTIALS_SAME_ORIGIN : NET_CREDENTIALS_OMIT;
	return 0;
}

/*
 * Judges the response of a CORS classic script: 0 when its origin owns it (the URL, reached by no redirect that
 * changed origin) or the response lets the origin read it, else EACCES with the reason on the console.
 */
static int
script_cors_check(
	struct page *page,
	int cors,
	const char *origin,
	const char *url,
	int origin_changes,
	int origin_tainted,
	const char *headers,
	size_t length)
{
	struct wb_buffer line;
	int allowed;
	int own;
	int error;

	if (origin == NULL)
		return EACCES;

	/* The origin's own: one that once left for another origin is not. */
	own = 0;
	if (origin_changes == 0)
		own = page_origin_owns(origin, url);
	if (own)
		return 0;

	/* Another's, which the response lets the origin read. */
	allowed = page_cors_allows_origin(origin_tainted ? "null" : origin, headers, length, cors == PAGE_CORS_CREDENTIALS);
	if (allowed)
		return 0;
	wb_buffer_init(&line);
	error = wb_buffer_printf(&line, "Access to script at '%s' from origin '%s' has been blocked by CORS policy: No 'Access-Control-Allow-Origin' header is present on the requested resource.", url, origin);
	if (error == 0)
		bind_console(page->window, BIND_CONSOLE_ERROR, wb_buffer_string(&line));
	wb_buffer_release(&line);
	return EACCES;
}

/*
 * Tells what the page may be told of the errors of a classic script (a BIND_SCRIPT_*).  A CORS one fetched from
 * the web runs only once its response passed the CORS judgement, so all of them; else one whose fetch went by way
 * of another origin is muted, and any other is judged by its URL.
 */
int
page_script_disclosure(
	int cors,
	const char *location,
	int origin_changes)
{
	int remote;

	/* The CORS judgement comes first: a response it allowed is read, whatever way it came. */
	remote = net_loader_takes(location);
	if (cors != PAGE_CORS_NONE && remote)
		return BIND_SCRIPT_READABLE;

	/* A request that went out to another origin leaves the script another's. */
	if (origin_changes != 0)
		return BIND_SCRIPT_MUTED;

	/* Succeeded: the URL says whose the script is. */
	return BIND_SCRIPT_BY_URL;
}

/*
 * Judges the bytes of a classic script by the integrity its element asked for.
 * One of a CORS request was judged readable already, and a local, data: or
 * blob: one is not of another origin; any other one is read only when it is of
 * its window's origin and no redirect changed origin on the way.
 * Returns 0, EACCES or ENOMEM.
 */
int
page_script_integrity(
	struct page *page,
	struct bind_window *window,
	const char *metadata,
	int cors,
	const char *url,
	int origin_changes,
	const unsigned char *data,
	size_t length)
{
	struct wb_buffer origin;
	int readable;
	int remote;
	int error;

	/* A script whose element asked nothing is not looked at. */
	if (metadata == NULL)
		return 0;
	if (window == NULL)
		window = page->window;

	/* A response of another origin that was not asked for with CORS cannot be read. */
	readable = 1;
	remote = net_loader_takes(url);
	if (cors == PAGE_CORS_NONE && remote) {
		readable = 0;
		if (origin_changes == 0) {
			wb_buffer_init(&origin);
			error = page_request_origin(page, window, &origin);
			if (error == 0)
				readable = page_origin_owns(wb_buffer_string(&origin), url);
			wb_buffer_release(&origin);
			if (error != 0)
				return error;
		}
	}
	error = page_integrity_judge(window, metadata, readable, url, data, length);
	return error;
}

/*
 * Fetches the bytes of a CORS classic script a web URL names and waits for them, judging the response as script_cors_check does.
 * The URL they came from goes to final_url and their Content-Type to mime.
 * A redirect the window's policies do not allow is not followed (EPERM, and
 * final_url gets the URL it was going to).
 */
int
page_script_fetch_cors_now(
	struct page *page,
	struct bind_window *window,
	struct dom_element *element,
	int cors,
	const char *location,
	struct wb_buffer *bytes,
	struct wb_buffer *final_url,
	struct wb_buffer *mime,
	int *status)
{
	struct net_response response;
	struct net_send send;
	struct wb_buffer referrer;
	struct wb_buffer origin;
	struct wb_buffer header;
	struct wb_buffer rules;
	int policy;
	int refused;
	int failed;
	int error;

	/* The document of the window the script belongs to is the request's referrer. */
	wb_buffer_init(&referrer);
	wb_buffer_init(&origin);
	wb_buffer_init(&header);
	wb_buffer_init(&rules);
	net_response_init(&response);
	memset(&send, 0, sizeof(send));
	error = page_referrer_send(page, window, &referrer, &send);
	policy = bind_element_referrer_policy(element);
	if (policy != 0)
		send.referrer_policy = policy;
	if (error == 0)
		error = script_cors_send(page, window, cors, location, &origin, &header, &send);
	if (error == 0)
		error = bind_csp_script_rules(window, element, &rules);
	if (error == 0 && rules.length != 0) {
		send.hop_check = bind_csp_hop_refused;
		send.hop_rules = wb_buffer_string(&rules);
	}
	if (error == 0)
		error = page_send_response_now(page, location, NET_FETCH_SCRIPT, &send, &response);

	/* A redirect the rules refused leaves the URL it was going to. */
	if (error == EPERM) {
		wb_buffer_clear(final_url);
		failed = wb_buffer_append(final_url, response.url.data, response.url.length);
		if (failed != 0)
			error = failed;
	}

	/* The URL the response came from is kept even for one refused below, whose redirect is still told of. */
	if (error == 0) {
		wb_buffer_clear(final_url);
		error = wb_buffer_append(final_url, response.url.data, response.url.length);
	}

	/* Only an ok response is judged. */
	*status = error == 0 ? response.status : 0;
	if (error == 0 && page_status_ok(response.status))
		error = script_cors_check(page, cors, wb_buffer_string(&origin), response.url.length != 0 ? wb_buffer_string(&response.url) : location,
		    response.origin_changes, response.origin_tainted, (const char *)response.headers.data, response.headers.length);

	/* An ok response that forbids sniffing runs only as a JavaScript one, and blocked MIME types never run. */
	if (error == 0 && page_status_ok(response.status)) {
		refused = page_nosniff_judge(window, NET_FETCH_SCRIPT, response.url.length != 0 ? wb_buffer_string(&response.url) : location,
		    wb_buffer_string(&response.content_type), response.content_type.length, (const char *)response.headers.data, response.headers.length) ||
		    page_script_mime_blocked(wb_buffer_string(&response.content_type), response.content_type.length);
		if (refused)
			error = EACCES;
	}
	if (error == 0)
		error = wb_buffer_append(bytes, response.body.data, response.body.length);
	if (error == 0) {
		wb_buffer_clear(mime);
		error = wb_buffer_append(mime, response.content_type.data, response.content_type.length);
	}
	net_response_release(&response);
	wb_buffer_release(&referrer);
	wb_buffer_release(&origin);
	wb_buffer_release(&header);
	wb_buffer_release(&rules);
	return error;
}

/*
 * Fills what the preflight of a hop of a script's request sends, with its header lines: no credentials, no redirect
 * followed, and started by the request's origin as the hop is (what its Sec-Fetch-Site is judged against).
 */
static void
script_preflight_send(
	struct page *page,
	const struct script_access *access,
	const char *lines,
	struct net_send *send)
{
	memset(send, 0, sizeof(*send));
	send->method = "OPTIONS";
	send->headers = lines;
	send->credentials = NET_CREDENTIALS_OMIT;
	send->redirect = NET_REDIRECT_MANUAL;
	send->mode = NET_MODE_CORS;
	script_access_cookie_send(page, access, send);
}

/*
 * Sends the preflight of a hop of a script's request (its unsafe header names joined by commas) and waits for it.
 * Returns 0 when the response allows the hop, EACCES when it does not, or why the preflight failed.
 */
static int
script_preflight_now(
	struct page *page,
	const struct script_access *access,
	const struct script_hop *hop,
	const char *names)
{
	struct net_response response;
	struct net_send send;
	struct wb_buffer lines;
	int error;

	wb_buffer_init(&lines);
	error = script_preflight_lines(page, access, hop, names, &lines);
	script_preflight_send(page, access, wb_buffer_string(&lines), &send);
	net_response_init(&response);
	if (error == 0) {
		error = page_send_response_now(page, hop->location, NET_FETCH_SCRIPT_API, &send, &response);
		if (error == 0)
			error = script_preflight_check(page, access, hop, names, &response);
		else
			script_access_refused(page, access, hop->location, "the preflight request failed");
	}
	net_response_release(&response);
	wb_buffer_release(&lines);
	return error;
}

/* Starts the first hop of a script's request to a location, with copies of its method, header lines and body.  Returns 0 or ENOMEM. */
static int
script_hop_init(
	struct script_hop *hop,
	const char *location,
	const struct bind_request *request)
{
	memset(hop, 0, sizeof(*hop));
	hop->first = strdup(location);
	hop->location = strdup(location);
	hop->worker = request->worker;
	hop->track = request->track;
	if (request->method != NULL)
		hop->method = strdup(request->method);
	if (request->headers != NULL && request->headers[0] != '\0')
		hop->lines = strdup(request->headers);
	hop->has_body = request->body != NULL;
	if (request->body != NULL && request->body_length != 0) {
		hop->body = malloc(request->body_length);
		if (hop->body != NULL) {
			memcpy(hop->body, request->body, request->body_length);
			hop->body_length = request->body_length;
		}
	}
	if (hop->first == NULL || hop->location == NULL || (request->method != NULL && hop->method == NULL) || (request->headers != NULL && request->headers[0] != '\0' && hop->lines == NULL) ||
	    (request->body != NULL && request->body_length != 0 && hop->body == NULL)) {
		script_hop_release(hop);
		return ENOMEM;
	}
	return 0;
}

/* Frees what a hop of a script's request keeps. */
static void
script_hop_release(
	struct script_hop *hop)
{
	free(hop->first);
	free(hop->location);
	free(hop->method);
	free(hop->lines);
	free(hop->body);
	free(hop->rules);
	free(hop->stopped);
	memset(hop, 0, sizeof(*hop));
}

/*
 * Asks the connect-src of the window that makes a request about its location
 * (reached: where a redirect came to, or NULL), telling of a refusal as the
 * policies report it; a check that cannot be made refuses.  1 when the
 * request is refused.
 */
int
page_connect_refused(
	struct bind_window *window,
	const char *location,
	const char *reached)
{
	/* The same question as of a script's request, of connect-src. */
	return script_url_refused(window, BIND_CSP_CONNECT, location, reached);
}

/* Asks the policies of window about the location of a request of a kind (reached: as page_connect_refused): 1 when refused. */
static int
script_url_refused(
	struct bind_window *window,
	enum bind_csp_kind kind,
	const char *location,
	const char *reached)
{
	struct bind_csp_request check;
	struct wb_buffer from_path;
	int allowed;
	int error;

	/* A window with no policy asks nothing. */
	if (window == NULL || window->csp_count == 0)
		return 0;

	/* A local file's path is named by its file: URL. */
	wb_buffer_init(&from_path);
	memset(&check, 0, sizeof(check));
	check.kind = kind;
	check.url = location;
	error = 0;
	if (wb_os_path_is_absolute(location)) {
		error = net_url_from_file_path(location, &from_path);
		if (error == 0)
			check.url = wb_buffer_string(&from_path);
	}

	/* After a redirect the URL reached is judged, and the report shows the one asked for. */
	if (reached != NULL) {
		check.asked = check.url;
		check.url = reached;
		check.redirected = 1;
	}
	allowed = 0;
	if (error == 0)
		error = bind_csp_check(window, &check, &allowed, NULL);
	wb_buffer_release(&from_path);
	if (error != 0 || !allowed)
		return 1;

	/* Succeeded: the request may be made. */
	return 0;
}

/* The directive a request's redirects are judged by: worker-src for a worker's script, media-src for a track's file, else connect-src. */
static enum bind_csp_kind
script_hop_kind(
	const struct script_hop *hop)
{
	/* The request's kind, as it was made. */
	if (hop->worker)
		return BIND_CSP_WORKER;
	if (hop->track)
		return BIND_CSP_MEDIA;

	/* Succeeded: a script's request. */
	return BIND_CSP_CONNECT;
}

/*
 * Gives a request's hops the rules of the window's connect-src (of its
 * worker-src for a worker's script, its media-src for a track's file) for its
 * redirects.  0 or ENOMEM.
 */
static int
script_hop_govern(
	const struct bind_window *window,
	struct script_hop *hop)
{
	struct wb_buffer rules;
	enum bind_csp_kind kind;
	int error;

	/* A window with no policy asks nothing. */
	if (window == NULL || window->csp_count == 0)
		return 0;

	/* The rules of the enforced policies, when they have any. */
	wb_buffer_init(&rules);
	kind = script_hop_kind(hop);
	error = bind_csp_hop_rules(window, kind, &rules);
	if (error == 0 && rules.length != 0) {
		hop->rules = strdup(wb_buffer_string(&rules));
		if (hop->rules == NULL)
			error = ENOMEM;
	}
	wb_buffer_release(&rules);
	return error;
}

/*
 * Tells the policies of the redirects a request took, once it has ended: one
 * they stopped, or where it came to (for the policies that only report).
 * 1 when the response is refused.
 */
static int
script_hop_tell(
	struct bind_window *window,
	const struct script_hop *hop)
{
	enum bind_csp_kind kind;

	/* Which directive judges the request. */
	kind = script_hop_kind(hop);

	/* A redirect stopped before it was followed. */
	if (hop->stopped != NULL) {
		(void)script_url_refused(window, kind, hop->first, hop->stopped);
		return 1;
	}

	/* A request that was not redirected, or whose redirect is its response, was asked about at its start. */
	if (hop->redirects == 0 || hop->opaque_redirect)
		return 0;
	return script_url_refused(window, kind, hop->first, hop->location);
}

/* Writes the origin a hop of a script's request goes out from: "null" once a redirect has crossed origins away from the request's. */
static int
script_hop_origin(
	struct page *page,
	const struct script_access *access,
	const struct script_hop *hop,
	struct wb_buffer *out)
{
	if (hop->origin_null)
		return wb_buffer_append_string(out, "null");
	return script_access_origin(page, access, out);
}

/*
 * Works out what a hop of a script's request sends (send, whose header lines go to lines) and whether a preflight goes
 * first (*preflight; names has the unsafe header names then).  A hop outside the request's origin taints the request,
 * or is refused (EACCES) in the same-origin mode.  The lines are the binding's (narrowed in the no-cors mode) and an
 * Origin when the hop is a tainted CORS one or its method is not GET or HEAD; cookies go only with an include request
 * or while the request has kept to its origin.  Returns 0, EACCES (said on the console) or ENOMEM.
 */
static int
script_hop_build(
	struct page *page,
	const struct script_access *access,
	struct script_hop *hop,
	struct wb_buffer *lines,
	struct wb_buffer *names,
	struct net_send *send,
	int *preflight)
{
	struct wb_buffer origin;
	const char *method;
	int error;

	/* A hop outside the request's origin. */
	*preflight = 0;
	if (!script_access_owns(page, access, hop->location)) {
		if (access->mode == BIND_MODE_SAME_ORIGIN) {
			script_access_refused(page, access, hop->location, "the request's mode is same-origin and it was redirected to another origin");
			return EACCES;
		}
		hop->tainted = 1;
	}

	/* The header lines. */
	error = 0;
	method = hop->method != NULL ? hop->method : "GET";
	if (hop->lines != NULL && access->mode == BIND_MODE_NO_CORS)
		error = script_no_cors_lines(hop->lines, lines);
	else if (hop->lines != NULL)
		error = wb_buffer_append_string(lines, hop->lines);
	if (error == 0 && ((access->mode == BIND_MODE_CORS && hop->tainted) || (strcmp(method, "GET") != 0 && strcmp(method, "HEAD") != 0))) {
		wb_buffer_init(&origin);
		error = script_hop_origin(page, access, hop, &origin);
		if (error == 0)
			error = wb_buffer_printf(lines, "Origin: %s\r\n", wb_buffer_string(&origin));
		wb_buffer_release(&origin);
	}

	/* A tainted CORS hop with an unsafe method or header, or of a request that asked for it, asks leave first. */
	if (error == 0 && access->mode == BIND_MODE_CORS && hop->tainted) {
		error = script_preflight_names(hop->lines, access->event_source, names);
		*preflight = error == 0 && (access->preflight || !script_method_safelisted(hop->method) || names->length != 0);
	}

	/* What goes; a redirect comes back as the hop's response. */
	memset(send, 0, sizeof(*send));
	send->method = hop->method;
	send->headers = lines->length != 0 ? wb_buffer_string(lines) : NULL;
	send->body = hop->has_body ? (hop->body != NULL ? hop->body : (const unsigned char *)"") : NULL;
	send->body_length = hop->body_length;
	if (access->include)
		send->credentials = NET_CREDENTIALS_INCLUDE;
	else if (access->credentials == NET_CREDENTIALS_OMIT || hop->tainted)
		send->credentials = NET_CREDENTIALS_OMIT;
	else
		send->credentials = access->credentials;
	send->redirect = NET_REDIRECT_MANUAL;
	send->cache = access->cache;
	send->worker = hop->worker;
	send->track = hop->track;
	script_access_cookie_send(page, access, send);
	send->mode = access->mode == BIND_MODE_NO_CORS ? NET_MODE_NO_CORS : access->mode == BIND_MODE_SAME_ORIGIN ? NET_MODE_SAME_ORIGIN : NET_MODE_CORS;
	return error;
}

/*
 * Writes the value of the first header line naming name (in lower case) in
 * headers ("Name: value" lines ending in LF or CR LF), trimmed of surrounding
 * spaces and tabs, into out.  Sets *found (when non-NULL) to 1 if a line
 * matched.  Returns 0 or ENOMEM.
 */
static int
script_header_value(
	const char *headers,
	size_t length,
	const char *name,
	struct wb_buffer *out,
	int *found)
{
	const char *line;
	const char *end;
	size_t name_length;
	size_t span;
	size_t start;
	size_t stop;
	size_t step;
	int listed;
	int error;

	/* No matching line has been seen yet. */
	if (found != NULL)
		*found = 0;

	/* Empty header blocks match nothing. */
	if (headers == NULL)
		return 0;

	/* Walks each line looking for the first matching header name. */
	name_length = strlen(name);
	line = headers;
	while (length != 0U) {
		end = memchr(line, '\n', length);
		span = end != NULL ? (size_t)(end - line) : length;
		listed = 0;
		if (span > name_length && line[name_length] == ':')
			listed = script_cors_listed(line, name_length, name, name_length);

		/* Extracts and trims the value when the header name matches. */
		if (listed) {
			/* Trims leading spaces and tabs from the header value. */
			start = name_length + 1U;
			stop = span;
			while (start < stop && (line[start] == ' ' || line[start] == '\t'))
				start++;

			/* Trims trailing spaces, tabs, and CR from the header value. */
			while (stop > start && (line[stop - 1U] == ' ' || line[stop - 1U] == '\t' || line[stop - 1U] == '\r'))
				stop--;

			/* Records that the header was present even if its trimmed value is empty. */
			if (found != NULL)
				*found = 1;

			/* Appends the trimmed header value to out. */
			error = wb_buffer_append(out, line + start, stop - start);
			if (error != 0)
				return error;

			/* Succeeded: wrote the first matching header value. */
			return 0;
		}

		/* Advances past the current line and its newline if present. */
		if (end != NULL)
			step = span + 1U;
		else
			step = span;

		/* Moves the cursor to the next header line. */
		line += step;
		length -= step;
	}

	/* Succeeded: no header line matched name. */
	return 0;
}

/* Appends to out the header lines of lines ("Name: value" ending in CR LF) whose names are not among the comma-separated ones of list.  Returns 0 or ENOMEM. */
static int
script_lines_without(
	const char *lines,
	const char *list,
	struct wb_buffer *out)
{
	const char *line;
	const char *end;
	const char *colon;
	size_t length;
	int error;

	error = 0;
	line = lines;
	while (error == 0 && *line != '\0') {
		end = strchr(line, '\n');
		length = end != NULL ? (size_t)(end - line) + 1U : strlen(line);
		colon = memchr(line, ':', length);
		if (colon == NULL || !script_cors_listed(line, (size_t)(colon - line), list, strlen(list)))
			error = wb_buffer_append(out, line, length);
		line += length;
	}
	return error;
}

/*
 * Follows the response of a hop of a script's request when it is a redirect with a Location (*follow is 1, and the
 * hop is the next one).  A tainted CORS request goes on only through a redirect that lets its origin read it; twenty
 * redirects at most are followed, and only to http or https.  A 303 (of a method other than GET or HEAD), or a 301 or
 * 302 of a POST, goes on as a GET without the body and the headers that describe it; a redirect to another origin
 * drops the Authorization, and one that crosses origins away from the request's makes its origin "null".  Returns 0,
 * EACCES (said on the console), ELOOP, EPROTONOSUPPORT, EINVAL or ENOMEM.
 */
static int
script_hop_redirect(
	struct page *page,
	const struct script_access *access,
	struct script_hop *hop,
	const struct net_response *response,
	int *follow)
{
	struct wb_buffer target;
	struct wb_buffer origin;
	struct wb_buffer text;
	struct wb_buffer kept;
	struct net_url current;
	struct net_url next;
	const char *headers;
	const char *drop;
	char *location;
	char *lines;
	size_t length;
	int status;
	int same;
	int get;
	int error;

	/* A redirect with a place to go; anything else is the response. */
	*follow = 0;
	status = response->status;
	if (!net_http_is_redirect(status))
		return 0;
	headers = wb_buffer_string(&response->headers);
	length = response->headers.length;
	wb_buffer_init(&target);
	error = script_header_value(headers, length, "location", &target, NULL);
	if (error != 0 || target.length == 0) {
		wb_buffer_release(&target);
		return error;
	}

	/* A tainted CORS request reads on only through a redirect that allows it. */
	if (access->mode == BIND_MODE_CORS && hop->tainted) {
		wb_buffer_init(&origin);
		error = script_hop_origin(page, access, hop, &origin);
		if (error == 0 && !page_cors_allows_origin(wb_buffer_string(&origin), headers, length, access->include)) {
			script_access_refused(page, access, hop->location, access->include ?
			    "the redirect does not allow it with credentials (Access-Control-Allow-Origin, Access-Control-Allow-Credentials)" :
			    "the redirect does not allow it (Access-Control-Allow-Origin)");
			error = EACCES;
		}
		wb_buffer_release(&origin);
	}

	/* The redirect mode error fails the request at a redirect; manual makes the redirect the response. */
	if (error == 0 && access->redirect == BIND_REDIRECT_ERROR) {
		script_access_refused(page, access, hop->location, "the request's redirect mode is error and it was redirected");
		error = EACCES;
	}
	if (error == 0 && access->redirect == BIND_REDIRECT_MANUAL) {
		wb_buffer_release(&target);
		hop->opaque_redirect = 1;
		return 0;
	}
	if (error == 0 && hop->redirects >= SCRIPT_REDIRECTS_MAX)
		error = ELOOP;
	if (error != 0) {
		wb_buffer_release(&target);
		return error;
	}

	/* The next URL, resolved against this one. */
	error = net_url_parse(hop->location, strlen(hop->location), NULL, &current);
	if (error != 0) {
		wb_buffer_release(&target);
		return error;
	}
	error = net_url_parse(wb_buffer_string(&target), target.length, &current, &next);
	wb_buffer_release(&target);
	if (error != 0) {
		net_url_release(&current);
		return error;
	}
	wb_buffer_init(&text);
	wb_buffer_init(&kept);
	if (!net_http_is_web(next.scheme))
		error = EPROTONOSUPPORT;
	if (error == 0)
		error = net_url_serialize(&next, 0, &text);
	/* Fetch HTTP-redirect fetch: reject credentials in Location for cross-origin or CORS-tainted CORS fetches. */
	if (error == 0 && access->mode == BIND_MODE_CORS && net_url_includes_credentials(&next) &&
	    (hop->tainted || !script_access_owns(page, access, wb_buffer_string(&text)))) {
		script_access_refused(page, access, hop->location, "the redirect location includes credentials");
		error = EACCES;
	}
	/* A location the connect-src of the request refuses is not followed: nothing is sent to it. */
	if (error == 0 && hop->rules != NULL && bind_csp_hop_refused(hop->rules, &next)) {
		hop->stopped = strdup(wb_buffer_string(&text));
		error = hop->stopped == NULL ? ENOMEM : EACCES;
	}
	same = net_url_same_origin(&current, &next);
	net_url_release(&next);
	net_url_release(&current);

	/* What the next hop drops: the body and its headers after a change to GET, the Authorization at another origin. */
	get = (status == 303 && hop->method != NULL && strcmp(hop->method, "GET") != 0 && strcmp(hop->method, "HEAD") != 0) ||
	    ((status == 301 || status == 302) && hop->method != NULL && strcmp(hop->method, "POST") == 0);
	drop = get ? (same ? "content-type,content-encoding,content-language,content-location" :
	    "content-type,content-encoding,content-language,content-location,authorization") : (same ? "" : "authorization");
	if (error == 0 && hop->lines != NULL)
		error = script_lines_without(hop->lines, drop, &kept);
	location = NULL;
	lines = NULL;
	if (error == 0) {
		location = strdup(wb_buffer_string(&text));
		if (kept.length != 0)
			lines = strdup(wb_buffer_string(&kept));
		if (location == NULL || (kept.length != 0 && lines == NULL))
			error = ENOMEM;
	}
	wb_buffer_release(&kept);
	wb_buffer_release(&text);
	if (error != 0) {
		free(location);
		free(lines);
		return error;
	}

	/* The request goes on there. */
	if (!same && !script_access_owns(page, access, hop->location))
		hop->origin_null = 1;
	free(hop->location);
	hop->location = location;
	free(hop->lines);
	hop->lines = lines;
	if (get) {
		free(hop->method);
		hop->method = NULL;
		free(hop->body);
		hop->body = NULL;
		hop->body_length = 0;
		hop->has_body = 0;
	}
	hop->redirects++;
	*follow = 1;
	return 0;
}

/*
 * Makes the hops of a script's request and waits for each (its preflight first when it needs one), following the
 * redirects: response is the last hop's (the caller releases it, also on failure).  Returns 0 or why it failed.
 */
static int
script_hops_now(
	struct page *page,
	const struct script_access *access,
	struct script_hop *hop,
	struct net_response *response)
{
	struct wb_buffer lines;
	struct wb_buffer names;
	struct net_send send;
	int preflight;
	int follow;
	int error;

	net_response_init(response);
	for (;;) {
		wb_buffer_init(&lines);
		wb_buffer_init(&names);
		error = script_hop_build(page, access, hop, &lines, &names, &send, &preflight);
		if (error == 0 && preflight)
			error = script_preflight_now(page, access, hop, wb_buffer_string(&names));
		if (error == 0) {
			net_response_release(response);
			error = page_send_response_now(page, hop->location, NET_FETCH_SCRIPT_API, &send, response);
		}
		wb_buffer_release(&names);
		wb_buffer_release(&lines);
		follow = 0;
		if (error == 0)
			error = script_hop_redirect(page, access, hop, response, &follow);
		if (error != 0 || !follow)
			return error;
	}
}

/*
 * Formats the single Content-Type header line for a local or data: response
 * (the Fetch Standard's scheme fetch).  A data: URL carries its parsed MIME
 * type; a file: URL carries the type page_file_mime knows for its extension
 * and omits the header when the extension is unknown (application/octet-stream).
 */
static int
script_local_headers(
	const char *url,
	const char *mime,
	struct wb_buffer *out)
{
	if (url == NULL || mime == NULL || mime[0] == '\0')
		return 0;
	if (strncmp(url, "data:", 5U) != 0 && strcmp(mime, "application/octet-stream") == 0)
		return 0;
	return wb_buffer_printf(out, "Content-Type: %s\r\n", mime);
}

/*
 * Parses a single byte Range header value against a Blob of length bytes:
 * "bytes" OWS "=" OWS [start] OWS "-" OWS [end] OWS, with at least one
 * number present.  Numbers saturate via strtoull without accepting signs.
 * Writes the slice start and byte count into *first and *count.  Returns 0 on
 * a satisfiable range, or ERANGE otherwise (including an empty Blob).
 */
static int
script_blob_range(
	const char *value,
	size_t length,
	size_t *first,
	size_t *count)
{
	const char *cursor;
	char *end;
	unsigned long long start;
	unsigned long long stop;
	int has_start;
	int has_end;
	int differs;

	/* Skips optional leading spaces or tabs before the unit. */
	*first = 0U;
	*count = 0U;
	cursor = value;
	while (*cursor == ' ' || *cursor == '\t')
		cursor++;

	/* Requires the exact lower-case unit "bytes". */
	differs = strncmp(cursor, "bytes", 5U);
	if (differs != 0)
		return ERANGE;

	/* Skips optional spaces or tabs before '='. */
	cursor += 5;
	while (*cursor == ' ' || *cursor == '\t')
		cursor++;

	/* Requires '=' separating the unit from the range specification. */
	if (*cursor != '=')
		return ERANGE;

	/* Skips optional spaces or tabs before the optional start offset. */
	cursor++;
	while (*cursor == ' ' || *cursor == '\t')
		cursor++;

	/* Reads the start offset only when an ASCII digit begins here, refusing signs. */
	has_start = 0;
	start = 0ULL;
	if (*cursor >= '0' && *cursor <= '9') {
		has_start = 1;
		errno = 0;
		start = strtoull(cursor, &end, 10);
		cursor = end;
	}

	/* Skips optional spaces or tabs before '-'. */
	while (*cursor == ' ' || *cursor == '\t')
		cursor++;

	/* Requires '-' separating start and end positions. */
	if (*cursor != '-')
		return ERANGE;

	/* Skips optional spaces or tabs before the optional end offset or suffix length. */
	cursor++;
	while (*cursor == ' ' || *cursor == '\t')
		cursor++;

	/* Reads the end offset or suffix length only when an ASCII digit begins here. */
	has_end = 0;
	stop = 0ULL;
	if (*cursor >= '0' && *cursor <= '9') {
		has_end = 1;
		errno = 0;
		stop = strtoull(cursor, &end, 10);
		cursor = end;
	}

	/* Skips trailing spaces or tabs after the range specification. */
	while (*cursor == ' ' || *cursor == '\t')
		cursor++;

	/* Refuses multiple ranges or any trailing characters. */
	if (*cursor != '\0')
		return ERANGE;

	/* Refuses a range that omits both bounds. */
	if (!has_start && !has_end)
		return ERANGE;

	/* Refuses any byte range on an empty Blob. */
	if (length == 0U)
		return ERANGE;

	/* Suffix range ("bytes=-N"): takes the last N bytes (all if N >= length; 0 fails). */
	if (!has_start) {
		/* A zero-length suffix range is unsatisfiable. */
		if (stop == 0ULL)
			return ERANGE;

		/* Clamps a suffix length past the Blob size to the full Blob. */
		if (stop >= (unsigned long long)length) {
			*first = 0U;
			*count = length;
		} else {
			*count = (size_t)stop;
			*first = length - *count;
		}

		/* Succeeded: computed suffix byte slice. */
		return 0;
	}

	/* Explicit start must fall within the Blob. */
	if (start >= (unsigned long long)length)
		return ERANGE;

	/* Clamps an absent or past-end upper bound to the last byte; refuses reversed ranges. */
	if (has_end) {
		/* A last byte position before the start position is invalid. */
		if (stop < start)
			return ERANGE;

		/* Clamps an end position past the Blob end to the last byte. */
		if (stop >= (unsigned long long)length)
			stop = (unsigned long long)(length - 1U);
	} else {
		stop = (unsigned long long)(length - 1U);
	}

	/* Succeeded: computed bounded byte slice. */
	*first = (size_t)start;
	*count = (size_t)(stop - start) + 1U;
	return 0;
}

/*
 * Answers a script's request of an object URL (blob:...) with the Blob it
 * captured when the request was constructed: only a GET (the caller has asked
 * the connect-src of the document that asks), with an optional single byte
 * Range header answered as 206 Partial Content.  Any other location is left to
 * the caller.  Returns whether done was called.
 */
static int
script_request_blob(
	const struct bind_request *request,
	const char *location,
	bind_request_done done,
	void *done_context)
{
	struct wb_buffer headers;
	struct wb_buffer range;
	struct wb_buffer url;
	const unsigned char *bytes;
	const char *type;
	size_t first;
	size_t count;
	size_t url_length;
	int differs;
	int ranged;
	int status;
	int error;

	/* Leaves non-blob schemes to the caller. */
	differs = strncmp(location, "blob:", 5U);
	if (differs != 0)
		return 0;

	/* Only GET may read an object URL. */
	error = 0;
	if (request->method != NULL) {
		differs = strcmp(request->method, "GET");
		if (differs != 0)
			error = ENOTSUP;
	}

	/* A blob: URL with no captured record was revoked, never made, or of another origin. */
	if (error == 0 && !request->blob)
		error = ENOENT;

	/* Parses an optional Range header against the captured Blob's length. */
	wb_buffer_init(&headers);
	wb_buffer_init(&range);
	wb_buffer_init(&url);
	first = 0U;
	count = request->blob_length;
	ranged = 0;
	status = 200;
	if (error == 0 && request->headers != NULL)
		error = script_header_value(request->headers, strlen(request->headers), "range", &range, &ranged);

	/* Slices the Blob when a Range header is present. */
	if (error == 0 && ranged) {
		error = script_blob_range(wb_buffer_string(&range), request->blob_length, &first, &count);
		if (error == 0)
			status = 206;
	}

	/* Formats the response headers (including Content-Range for 206 responses). */
	type = "";
	if (request->blob_type != NULL)
		type = request->blob_type;

	/* Writes Content-Length, optional Content-Range, and Content-Type. */
	if (error == 0 && ranged) {
		error = wb_buffer_printf(&headers, "Content-Length: %llu\r\nContent-Range: bytes %llu-%llu/%llu\r\nContent-Type: %s\r\n",
		    (unsigned long long)count, (unsigned long long)first, (unsigned long long)(first + count - 1U),
		    (unsigned long long)request->blob_length, type);
	} else if (error == 0) {
		error = wb_buffer_printf(&headers, "Content-Length: %llu\r\nContent-Type: %s\r\n",
		    (unsigned long long)count, type);
	}

	/* Strips any fragment from the response URL. */
	if (error == 0) {
		url_length = strcspn(location, "#");
		error = wb_buffer_append(&url, location, url_length);
	}

	/* Passes the Blob's bytes directly to the binding's completion callback without copying. */
	bytes = NULL;
	if (error != 0) {
		status = 0;
		count = 0U;
	} else if (count != 0U) {
		bytes = request->blob_bytes + first;
	}

	/* Delivers the response or error to the binding. */
	done(done_context, error, status, wb_buffer_string(&url), wb_buffer_string(&headers),
	    bytes, count, BIND_RESPONSE_BASIC);

	/* Releases the temporary response header, range, and URL buffers. */
	wb_buffer_release(&url);
	wb_buffer_release(&range);
	wb_buffer_release(&headers);

	/* Succeeded: handled the blob: URL request. */
	return 1;
}

/*
 * Makes a script's request and waits for it (a synchronous XMLHttpRequest):
 * the method, headers and body go with it, done is called before this
 * returns, with the response or the error.  A local or data resource is
 * read only for a GET.
 */
static int
script_request_sync(
	void *context,
	const struct bind_request *request,
	bind_request_done done,
	void *done_context)
{
	struct page *page;
	struct net_response response;
	struct net_send send;
	struct script_access access;
	struct script_hop hop;
	struct bind_window *window;
	struct wb_buffer location;
	struct wb_buffer exposed;
	enum bind_csp_kind kind;
	int64_t begun;
	int answered;
	int refused;
	int opaque;
	int cors;
	int remote;
	int error;

	/* The location, resolved against this page. */
	page = context;
	if (page->base == NULL)
		return EINVAL;
	wb_buffer_init(&location);
	window = request->window != NULL ? request->window : page->window;
	error = page_resolve_href(page, request->href, &location);
	if (error == 0)
		error = bind_csp_upgrade(window, &location);
	remote = error == 0 && net_loader_takes(wb_buffer_string(&location));
	kind = BIND_CSP_CONNECT;
	if (request->worker)
		kind = BIND_CSP_WORKER;
	refused = error == 0 && !request->track && script_url_refused(window, kind, wb_buffer_string(&location), NULL);
	if (refused) {
		done(done_context, EACCES, 0, NULL, "", NULL, 0, BIND_RESPONSE_BASIC);
		wb_buffer_release(&location);
		return 0;
	}
	memset(&access, 0, sizeof(access));
	memset(&hop, 0, sizeof(hop));
	if (error == 0 && remote)
		error = script_access_start(page, request, wb_buffer_string(&location), &access);
	if (error == 0 && remote)
		error = script_hop_init(&hop, wb_buffer_string(&location), request);
	if (error == 0 && remote)
		error = script_hop_govern(window, &hop);
	answered = 0;
	if (error == 0)
		answered = script_request_blob(request, wb_buffer_string(&location), done, done_context);
	if (error != 0 || answered) {
		wb_buffer_release(&location);
		return error;
	}

	/* A web resource goes hop by hop; another is read with the method, headers and body, waited for. */
	begun = wb_stats_now_us();
	if (remote) {
		error = script_hops_now(page, &access, &hop, &response);
	} else {
		memset(&send, 0, sizeof(send));
		send.method = request->method;
		send.body = request->body;
		send.body_length = request->body_length;
		send.credentials = NET_CREDENTIALS_INCLUDE;
		net_response_init(&response);
		error = page_send_response_now(page, wb_buffer_string(&location), NET_FETCH_SCRIPT_API, &send, &response);
		if (error == 0)
			error = script_local_headers(wb_buffer_string(&response.url), wb_buffer_string(&response.content_type), &response.headers);
	}
	opaque = 0;
	cors = 0;
	if (remote) {
		refused = (error == 0 || hop.stopped != NULL) && script_hop_tell(window, &hop);
		if (refused)
			error = EACCES;
	}
	if (error == 0 && remote) {
		error = script_access_check(page, &access, &hop, wb_buffer_string(&location), wb_buffer_string(&response.url),
		    wb_buffer_string(&response.headers), response.headers.length, &opaque, &cors);
		if (error == 0 && !hop.opaque_redirect && (request->window == NULL || request->window == page->window))
			page_resource_timing_sync(page, "fetch", hop.first, wb_buffer_string(&response.url), hop.tainted,
			    response.status, wb_buffer_string(&response.headers), response.headers.length,
			    wb_buffer_string(&response.content_type), response.content_type.length, response.body.length, begun, 0);
	}
	script_hop_release(&hop);
	wb_buffer_release(&location);
	wb_buffer_init(&exposed);
	if (error == 0 && !opaque && cors)
		error = script_cors_headers(wb_buffer_string(&response.headers), response.headers.length, access.include, &exposed);

	/* The binding copies what it keeps before the response goes. */
	if (error == 0 && opaque) {
		done(done_context, 0, 0, "", "", NULL, 0, BIND_RESPONSE_OPAQUE);
	} else if (error == 0) {
		done(done_context, 0, response.status, wb_buffer_string(&response.url),
		    cors ? wb_buffer_string(&exposed) : wb_buffer_string(&response.headers),
		    response.body.data, response.body.length, cors ? BIND_RESPONSE_CORS : BIND_RESPONSE_BASIC);
	} else {
		done(done_context, error, 0, NULL, "", NULL, 0, BIND_RESPONSE_BASIC);
	}

	/* Gives the response back. */
	wb_buffer_release(&exposed);
	net_response_release(&response);

	/* Succeeded: done has been called. */
	return 0;
}

/* Starts a script's request, resolved against this page; a web resource goes through the page's loader. */
static int
script_request(
	void *context,
	const struct bind_request *request,
	bind_request_done done,
	void *done_context,
	void **handle)
{
	struct page *page;
	struct page_fetch_request *entry;
	struct script_access access;
	struct bind_window *window;
	struct wb_buffer location;
	struct net_response local_response;
	enum bind_csp_kind kind;
	const char *response_url;
	int response_status;
	int refused;
	int answered;
	int kept;
	int remote;
	int plain;
	int error;

	/* Resolve first so remote requests can use the page's non-blocking loader. */
	page = context;
	*handle = NULL;
	if (page->base == NULL)
		return EINVAL;
	wb_buffer_init(&location);
	window = request->window != NULL ? request->window : page->window;
	error = page_resolve_href(page, request->href, &location);
	if (error == 0)
		error = bind_csp_upgrade(window, &location);
	remote = error == 0 && net_loader_takes(wb_buffer_string(&location));
	plain = request->method == NULL || strcmp(request->method, "GET") == 0;
	kind = BIND_CSP_CONNECT;
	if (request->worker)
		kind = BIND_CSP_WORKER;
	refused = error == 0 && !request->track && script_url_refused(window, kind, wb_buffer_string(&location), NULL);
	if (refused) {
		done(done_context, EACCES, 0, NULL, "", NULL, 0, BIND_RESPONSE_BASIC);
		wb_buffer_release(&location);
		return 0;
	}
	memset(&access, 0, sizeof(access));
	if (error == 0 && remote)
		error = script_access_start(page, request, wb_buffer_string(&location), &access);

	/* An object URL's Blob is read at once, so that one revoked after the script asked still answers. */
	answered = 0;
	if (error == 0)
		answered = script_request_blob(request, wb_buffer_string(&location), done, done_context);
	if (answered) {
		wb_buffer_release(&location);
		return 0;
	}

	/* A web resource runs with the same loader as images and inserted scripts, hop by hop. */
	if (error == 0 && page->loader != NULL && remote) {
		kept = 0;
		entry = calloc(1, sizeof(*entry));
		if (entry == NULL) {
			error = ENOMEM;
		} else {
			entry->page = page;
			entry->done = done;
			entry->done_context = done_context;
			entry->head = request->head;
			entry->chunk = request->chunk;
			entry->sent = request->sent;
			entry->access = access;
			entry->timing_own = request->window == NULL || request->window == page->window;
			entry->window = window;
			entry->began = wb_os_monotonic_ns();
			if (request->keepalive)
				entry->keepalive = script_access_keep(page, &entry->access);
			error = script_hop_init(&entry->hop, wb_buffer_string(&location), request);
			if (error == 0)
				error = script_hop_govern(window, &entry->hop);
			if (error == 0)
				error = wb_vector_push(&page->fetches, &entry);
			if (error == 0) {
				kept = 1;
				*handle = entry;
				error = script_fetch_go(entry, 0);
			}

			/* A request that did not start leaves no table entry. */
			if (error != 0) {
				if (kept)
					page->fetches.count--;
				*handle = NULL;
				script_fetch_free(entry);
			}
		}
		wb_buffer_release(&location);
		return error;
	}

	/* Without a loader a web resource is read at once (blocking), hop by hop. */
	if (error == 0 && remote) {
		struct net_response response;
		struct script_hop hop;
		struct wb_buffer exposed;
		int64_t begun;
		int opaque;
		int cors;

		begun = wb_stats_now_us();
		error = script_hop_init(&hop, wb_buffer_string(&location), request);
		if (error == 0)
			error = script_hop_govern(window, &hop);
		if (error == 0)
			error = script_hops_now(page, &access, &hop, &response);
		else
			net_response_init(&response);
		refused = (error == 0 || hop.stopped != NULL) && script_hop_tell(window, &hop);
		if (refused)
			error = EACCES;
		opaque = 0;
		cors = 0;
		if (error == 0 && !hop.opaque_redirect) {
			error = script_access_check(page, &access, &hop, wb_buffer_string(&location), wb_buffer_string(&response.url),
			    wb_buffer_string(&response.headers), response.headers.length, &opaque, &cors);
			if (error == 0 && (request->window == NULL || request->window == page->window))
				page_resource_timing_sync(page, "fetch", hop.first, wb_buffer_string(&response.url), hop.tainted,
				    response.status, wb_buffer_string(&response.headers), response.headers.length,
				    wb_buffer_string(&response.content_type), response.content_type.length, response.body.length, begun, 0);
		}
		wb_buffer_init(&exposed);
		if (error == 0 && !opaque && cors)
			error = script_cors_headers(wb_buffer_string(&response.headers), response.headers.length, access.include, &exposed);
		if (error == 0 && hop.opaque_redirect)
			done(done_context, 0, 0, wb_buffer_string(&response.url), "", NULL, 0, BIND_RESPONSE_OPAQUE_REDIRECT);
		else if (error == 0 && opaque)
			done(done_context, 0, 0, "", "", NULL, 0, BIND_RESPONSE_OPAQUE);
		else if (error == 0)
			done(done_context, 0, response.status, wb_buffer_string(&response.url),
			    cors ? wb_buffer_string(&exposed) : wb_buffer_string(&response.headers),
			    response.body.data, response.body.length, cors ? BIND_RESPONSE_CORS : BIND_RESPONSE_BASIC);
		else
			done(done_context, error, 0, NULL, "", NULL, 0, BIND_RESPONSE_BASIC);
		wb_buffer_release(&exposed);
		net_response_release(&response);
		script_hop_release(&hop);
		wb_buffer_release(&location);
		return 0;
	}

	/* Local and data resources complete in this task (only a GET reads them). */
	net_response_init(&local_response);
	if (error == 0 && !plain)
		error = ENOTSUP;
	if (error == 0) {
		wb_buffer_clear(&location);
		error = page_resolve_href_url(page, request->href, &location);
	}
	if (error == 0 && request->origin != NULL && strncmp(wb_buffer_string(&location), "data:", 5U) != 0)
		error = EACCES;
	if (error == 0 && !page_may_open(page->base, wb_buffer_string(&location)))
		error = EACCES;
	if (error == 0)
		error = page_fetch_response(page_cookies(page), page->base, wb_buffer_string(&location), &local_response);
	if (error == 0)
		error = script_local_headers(wb_buffer_string(&local_response.url),
		    wb_buffer_string(&local_response.content_type), &local_response.headers);
	response_status = 0;
	response_url = NULL;
	if (error == 0) {
		response_status = local_response.status;
		response_url = wb_buffer_string(&local_response.url);
	}

	/* The binding copies the bytes before the temporary buffers go away. */
	done(done_context, error, response_status, response_url,
	    error == 0 ? wb_buffer_string(&local_response.headers) : "",
	    error == 0 ? local_response.body.data : NULL,
	    error == 0 ? local_response.body.length : 0U,
	    BIND_RESPONSE_BASIC);
	net_response_release(&local_response);
	wb_buffer_release(&location);
	return 0;
}

/*
 * Reads a script a worker imports (bind_host.import_script; the context is the
 * worker's page): no CORS, a web one with cookies through the loader, waited
 * for.  A web response must be a JavaScript one.  EACCES for a window with a
 * policy (not judged here) and for what may not be read.
 */
static int
script_import(
	void *context,
	struct bind_window *window,
	const char *href,
	struct wb_buffer *bytes,
	struct wb_buffer *final_url,
	struct wb_buffer *mime,
	int *status,
	int *disclosure)
{
	struct page *page;
	struct wb_buffer location;
	struct wb_buffer rules;
	size_t start;
	size_t end;
	int origin_changes;
	int blob;
	int remote;
	int allowed;
	int trusted;
	int refused;
	int judged;
	int javascript;
	int error;

	/* Nothing is read yet. */
	page = context;
	*status = 0;
	*disclosure = BIND_SCRIPT_BY_URL;
	if (page->base == NULL)
		return EINVAL;

	/* The policies of the worker, as of a script's source. */
	error = bind_csp_check_script(window, NULL, href, NULL, 0, 0, &allowed, &trusted);
	if (error != 0)
		return error;
	if (!allowed)
		return EACCES;

	/* An object URL names a Blob the script side holds. */
	blob = strncmp(href, "blob:", 5U);
	if (blob == 0) {
		error = page_script_fetch_blob(page, window, href, bytes, final_url, mime, status);
		return error;
	}

	/* A local file is read only by what may open it. */
	wb_buffer_init(&location);
	error = page_resolve_href(page, href, &location);
	remote = error == 0 && net_loader_takes(wb_buffer_string(&location));
	wb_buffer_release(&location);
	if (error != 0)
		return error;
	allowed = remote || page_may_open(page->base, href);
	if (!allowed)
		return EACCES;

	/* The bytes, the URL they came from, their type and status, the policies' rules for its redirects with them. */
	origin_changes = 0;
	wb_buffer_init(&rules);
	error = bind_csp_script_rules(window, NULL, &rules);
	if (error == 0)
		error = page_window_fetch_now(page, NULL, href, NET_FETCH_SCRIPT, wb_buffer_string(&rules), bytes, final_url, mime, status, &origin_changes);

	/* What its redirects reached, or were refused at. */
	refused = 0;
	judged = 0;
	if (remote && (error == 0 || error == EPERM))
		judged = bind_csp_script_redirected(window, NULL, wb_buffer_string(&rules), href, wb_buffer_string(final_url), &refused);
	wb_buffer_release(&rules);
	if (judged != 0)
		return judged;
	if (refused)
		return EACCES;
	if (error != 0)
		return error;

	/* A local or data: one has no other URL than the one asked for. */
	if (final_url->length == 0) {
		error = wb_buffer_append_string(final_url, href);
		if (error != 0)
			return error;
	}
	*disclosure = page_script_disclosure(PAGE_CORS_NONE, wb_buffer_string(final_url), origin_changes);

	/* A web response of another type than JavaScript's is not run. */
	if (remote) {
		javascript = 0;
		if (mime->length != 0 && page_mime_essence(wb_buffer_string(mime), mime->length, &start, &end) == 0)
			javascript = page_script_mime_javascript(wb_buffer_string(mime) + start, end - start);
		if (!javascript)
			return EACCES;
	}

	/* Succeeded: the script is read. */
	return 0;
}

/* Opens a control's picker for its script's showPicker() (bind_host.open_picker; the context is the page). */
static int
script_open_picker(
	void *context,
	struct dom_element *element)
{
	return page_picker_open(context, element);
}

/* Cancels a request the page still holds (its callback is not called). */
static void
script_request_cancel(
	void *context,
	void *handle)
{
	struct page_fetch_request *entry;

	/* The entry must still be in the table; completion removed the others. */
	entry = script_request_find(context, handle);
	if (entry == NULL)
		return;
	if (entry->request != NULL)
		net_request_cancel(entry->request);
	entry->request = NULL;
	script_fetch_remove(entry);
}

/* Lets go of a request of a window that goes (its callback is not called): one kept alive goes on without it. */
static void
script_request_leave(
	void *context,
	void *handle)
{
	struct page_fetch_request *entry;

	/* Only one still in the table has anything left to do. */
	entry = script_request_find(context, handle);
	if (entry != NULL)
		script_fetch_leave(entry);
}

/* Finds the request a handle names in the page's table (NULL when it has completed or is gone). */
static struct page_fetch_request *
script_request_find(
	struct page *page,
	void *handle)
{
	struct page_fetch_request *entry;
	size_t index;

	/* Each entry. */
	for (index = 0; index < page->fetches.count; index++) {
		entry = *(struct page_fetch_request **)wb_vector_at(&page->fetches, index);
		if (entry == handle)
			return entry;
	}

	/* Not found. */
	return NULL;
}

/* Completes one script request from the asynchronous loader. */
static void
script_fetch_arrived(
	void *context,
	struct net_request *request)
{
	const struct net_response *response;
	struct page_fetch_request *entry;
	const char *response_url;
	const char *headers;
	const unsigned char *bytes;
	size_t length;
	struct wb_buffer exposed;
	int response_status;
	int type;
	int opaque;
	int cors;
	int follow;
	int error;

	/* The result remains valid for the duration of this loader callback. */
	entry = context;
	entry->request = NULL;
	error = net_request_error(request);
	response = net_request_response(request);

	/* A redirect the request follows sends its next hop, and the entry stays in the table. */
	follow = 0;
	if (error == 0)
		error = script_hop_redirect(entry->page, &entry->access, &entry->hop, response, &follow);
	if (error == 0 && follow) {
		error = script_fetch_go(entry, 0);
		if (error == 0)
			return;
	}

	/* A request left behind by its page has no one to tell of its last response. */
	if (entry->page == NULL) {
		script_fetch_left_drop(entry);
		return;
	}

	/* The policies of the window that asked hear of its redirects. */
	if ((error == 0 || entry->hop.stopped != NULL) && script_hop_tell(entry->window, &entry->hop))
		error = EACCES;

	/* The last response of the request is a resource of the page's own document. */
	if (entry->timing_own)
		page_resource_timing_request(entry->page, "fetch", entry->hop.first, entry->hop.tainted, request, 0);
	response_status = 0;
	response_url = NULL;
	headers = "";
	bytes = NULL;
	length = 0;
	opaque = 0;
	cors = 0;
	type = BIND_RESPONSE_BASIC;
	wb_buffer_init(&exposed);
	if (error == 0 && !entry->hop.opaque_redirect)
		error = script_access_check(entry->page, &entry->access, &entry->hop, wb_buffer_string(&response->url), wb_buffer_string(&response->url),
		    wb_buffer_string(&response->headers), response->headers.length, &opaque, &cors);
	if (error == 0 && !opaque && cors)
		error = script_cors_headers(wb_buffer_string(&response->headers), response->headers.length, entry->access.include, &exposed);
	if (error == 0 && entry->hop.opaque_redirect) {
		response_url = wb_buffer_string(&response->url);
		type = BIND_RESPONSE_OPAQUE_REDIRECT;
	} else if (error == 0 && opaque) {
		response_url = "";
		type = BIND_RESPONSE_OPAQUE;
	} else if (error == 0) {
		type = cors ? BIND_RESPONSE_CORS : BIND_RESPONSE_BASIC;
		response_status = response->status;
		response_url = wb_buffer_string(&response->url);
		headers = cors ? wb_buffer_string(&exposed) : wb_buffer_string(&response->headers);
		bytes = response->body.data;
		length = response->body.length;
	}

	/* The script hears of it now, or when its page is shown again. */
	script_fetch_end(entry, error, response_status, response_url, headers, bytes, length, type);
	wb_buffer_release(&exposed);
}

/*
 * Tells a script's request of its response as it comes (the loader's progress for the hop sent): the head, once the
 * response is one the script may read, then its body as far as it has come.  A response the script may not read
 * (opaque, refused, or a failed check) is left to the completion, which says why; so is everything after a part that
 * was not handed over (while the page is put away, the completion has the whole).  The script may end the request in a
 * callback.  How much of the request's body went out is told first, before the head.
 */
static void
script_fetch_progress(
	void *context,
	struct net_request *request)
{
	struct net_progress progress;
	struct page_fetch_request *entry;
	struct wb_buffer exposed;
	struct page *page;
	const char *headers;
	int told;
	int opaque;
	int cors;
	int error;

	/* What came, taken out of the loader's request. */
	entry = context;
	page = entry->page;
	told = 0;
	net_progress_init(&progress);
	net_request_take_progress(request, &progress);

	/* The head that comes is of the last response. */
	if (progress.head)
		entry->answered = 1;

	/* A request left behind waits for that head alone: its body, which may have no end, is not taken. */
	if (page == NULL) {
		if (progress.head) {
			net_request_cancel(request);
			entry->request = NULL;
			script_fetch_left_drop(entry);
		}
		net_progress_release(&progress);
		return;
	}

	/* A page put away holds the outcome whole (page_bring_back): what came meanwhile is not handed over, nor anything after it. */
	if (page->put_away)
		entry->progress_off = 1;
	if (entry->progress_off || entry->hop.opaque_redirect || entry->head == NULL) {
		net_progress_release(&progress);
		return;
	}

	/* How much of the body went out, before the head (the upload ends where the response begins). */
	if (progress.sent_moved && entry->sent != NULL && !entry->headed) {
		entry->sent(entry->done_context, progress.sent, entry->hop.body_length);
		told = 1;

		/* The script ended the request in its callback (the entry may be gone), or its window went and left it. */
		if (net_request_cancelled(request) || entry->page == NULL) {
			net_progress_release(&progress);
			(void)page_task_checkpoint(page);
			return;
		}
	}

	/* The head, if the response is one the script may read. */
	if (progress.head) {
		wb_buffer_init(&exposed);
		error = script_access_readable(page, &entry->access, &entry->hop, wb_buffer_string(&progress.url),
		    wb_buffer_string(&progress.headers), progress.headers.length, &opaque, &cors);
		if (error == 0 && !opaque && cors)
			error = script_cors_headers(wb_buffer_string(&progress.headers), progress.headers.length, entry->access.include, &exposed);
		if (error != 0 || opaque) {
			entry->progress_off = 1;
			wb_buffer_release(&exposed);

			/* A refused EventSource stream may never end, so it ends here with the refusal, which the console is told of. */
			if (error != 0 && entry->access.event_source) {
				(void)script_access_check(page, &entry->access, &entry->hop, entry->hop.location, wb_buffer_string(&progress.url),
				    wb_buffer_string(&progress.headers), progress.headers.length, &opaque, &cors);
				net_progress_release(&progress);
				net_request_cancel(request);
				entry->request = NULL;
				script_fetch_end(entry, EACCES, 0, NULL, "", NULL, 0U, BIND_RESPONSE_BASIC);
				return;
			}
			net_progress_release(&progress);
			if (told)
				(void)page_task_checkpoint(page);
			return;
		}
		headers = cors ? wb_buffer_string(&exposed) : wb_buffer_string(&progress.headers);
		entry->headed = 1;
		entry->head(entry->done_context, progress.status, wb_buffer_string(&progress.url), headers,
		    cors ? BIND_RESPONSE_CORS : BIND_RESPONSE_BASIC);
		wb_buffer_release(&exposed);
		told = 1;

	}

	/* The body that came, when the script has its head and has not ended the request in its callback (its entry may be gone). */
	if (!net_request_cancelled(request) && entry->page != NULL && entry->headed && progress.bytes.length != 0) {
		entry->chunk(entry->done_context, progress.bytes.data, progress.bytes.length);
		told = 1;
	}
	net_progress_release(&progress);

	/* Promise jobs the script's callbacks queued run now, as at the request's end. */
	if (told)
		(void)page_task_checkpoint(page);
}

/*
 * Ends a script's request with its outcome: its callback hears of it in this task, or, while the page is put away
 * for the history, the outcome is held for page_bring_back.  Past SCRIPT_HELD_MAX held, the page is one not to be
 * shown again: nothing of it is held or fetched any more.  The entry is gone when this returns.
 */
static void
script_fetch_end(
	struct page_fetch_request *entry,
	int error,
	int status,
	const char *url,
	const char *headers,
	const unsigned char *bytes,
	size_t length,
	int type)
{
	struct page *page;
	struct vm_cover cover;
	size_t size;

	/* A request left behind by its page (its preflight failed) has no one to tell. */
	page = entry->page;
	if (page == NULL) {
		script_fetch_left_drop(entry);
		return;
	}

	/* Settlement queues Promise jobs, which this task then runs; the entry is gone before the script can cancel it. */
	if (!page->put_away) {
		script_fetch_unlink(entry);
		entry->done(entry->done_context, error, status, url, headers, bytes, length, type);
		cover = vm_cover_task_begin(page->heap);
		(void)bind_checkpoint_covered(cover, page->window);
		vm_cover_task_end(page->heap, cover);
		script_fetch_free(entry);
		return;
	}

	/* A page put away keeps a copy, which stays in the table (a script shown again may still cancel it). */
	size = length + strlen(headers) + (url != NULL ? strlen(url) : 0U);
	if (size <= SCRIPT_HELD_MAX - page->held_bytes) {
		entry->held_url = url != NULL ? strdup(url) : NULL;
		if ((url == NULL || entry->held_url != NULL) && wb_buffer_append_string(&entry->held_headers, headers) == 0 &&
		    wb_buffer_append(&entry->held_body, bytes, length) == 0) {
			entry->held = 1;
			entry->held_order = page->held_count++;
			entry->held_error = error;
			entry->held_status = status;
			entry->held_type = type;
			page->held_bytes += size;
			return;
		}
	}

	/* Too much (or no memory) to hold: the page's requests go, this one with them; one kept alive goes on. */
	page->held_over = 1;
	page->held_bytes = 0;
	while (page->fetches.count != 0) {
		entry = *(struct page_fetch_request **)wb_vector_at(&page->fetches, page->fetches.count - 1U);
		script_fetch_leave(entry);
	}
}

/* Gives a page shown again what its scripts' requests brought while it was put away, in the order it came. */
void
page_bring_back(
	struct page *page)
{
	struct page_fetch_request *entry;
	struct page_fetch_request *first;
	struct vm_cover cover;
	size_t index;

	/* The first held, each time (a script may cancel the others, or put the page away again). */
	page->put_away = 0;
	while (!page->put_away) {
		first = NULL;
		for (index = 0; index < page->fetches.count; index++) {
			entry = *(struct page_fetch_request **)wb_vector_at(&page->fetches, index);
			if (entry->held && (first == NULL || entry->held_order < first->held_order))
				first = entry;
		}
		if (first == NULL)
			break;
		page->held_bytes -= first->held_body.length + first->held_headers.length + (first->held_url != NULL ? strlen(first->held_url) : 0U);
		script_fetch_unlink(first);
		first->done(first->done_context, first->held_error, first->held_status, first->held_url,
		    wb_buffer_string(&first->held_headers), first->held_body.data, first->held_body.length, first->held_type);
		cover = vm_cover_task_begin(page->heap);
		(void)bind_checkpoint_covered(cover, page->window);
		vm_cover_task_end(page->heap, cover);
		script_fetch_free(first);
	}
}

/*
 * Completes the preflight of a hop of a script's request from the asynchronous loader: a response that allows the hop
 * sends it (script_fetch_arrived completes it); anything else fails the request.
 */
static void
script_preflight_arrived(
	void *context,
	struct net_request *request)
{
	struct page_fetch_request *entry;
	int error;

	/* The preflight's outcome. */
	entry = context;
	entry->request = NULL;
	error = net_request_error(request);
	if (error == 0)
		error = script_preflight_check(entry->page, &entry->access, &entry->hop, entry->names, net_request_response(request));
	else
		script_access_refused(entry->page, &entry->access, entry->hop.location, "the preflight request failed");
	free(entry->names);
	entry->names = NULL;

	/* Allowed: the hop itself goes, and the entry stays in the table. */
	if (error == 0) {
		error = script_fetch_go(entry, 1);
		if (error == 0)
			return;
	}

	/* Refused or failed: the script's callback is told, as for any failed request. */
	script_fetch_end(entry, error, 0, NULL, "", NULL, 0, BIND_RESPONSE_BASIC);
}

/*
 * Sends the hop of a request on the page's loader: its preflight first when it needs one and has not had it (the
 * entry keeps the names it checks), else the hop itself.  Returns 0 or why it could not start (or EACCES).
 */
static int
script_fetch_go(
	struct page_fetch_request *entry,
	int preflighted)
{
	struct wb_buffer lines;
	struct wb_buffer names;
	struct wb_buffer asked;
	struct net_loader_client *client;
	struct net_send send;
	int preflight;
	int error;

	/* A request left behind sends no hop past its time. */
	if (entry->page == NULL && wb_os_monotonic_ns() >= entry->expires)
		return ETIMEDOUT;

	/* A request left behind by its page goes through the client of its hop before. */
	if (entry->page != NULL)
		entry->client = page_client(entry->page);
	client = entry->client;

	wb_buffer_init(&lines);
	wb_buffer_init(&names);
	wb_buffer_init(&asked);
	error = script_hop_build(entry->page, &entry->access, &entry->hop, &lines, &names, &send, &preflight);
	if (error == 0 && preflight && !preflighted) {
		entry->names = strdup(wb_buffer_string(&names));
		error = entry->names == NULL ? ENOMEM : script_preflight_lines(entry->page, &entry->access, &entry->hop, entry->names, &asked);
		script_preflight_send(entry->page, &entry->access, wb_buffer_string(&asked), &send);
		if (error == 0)
			error = net_loader_client_send(client, entry->hop.location, NET_FETCH_SCRIPT_API, &send,
			    script_preflight_arrived, entry, &entry->request);
	} else if (error == 0) {
		error = net_loader_client_send_progress(client, entry->hop.location, NET_FETCH_SCRIPT_API, &send,
		    script_fetch_arrived, entry->head != NULL || entry->keepalive ? script_fetch_progress : NULL, entry, &entry->request);
	}

	/* A hop of a request left behind ends by its time, and nothing waits for it. */
	if (error == 0 && entry->page == NULL) {
		net_request_expire(entry->request, entry->expires);
		net_request_uncount(entry->request);
		net_request_keep(entry->request);
	}
	wb_buffer_release(&asked);
	wb_buffer_release(&names);
	wb_buffer_release(&lines);
	return error;
}

/* Takes a request out of the page's table (the caller frees it). */
static void
script_fetch_unlink(
	struct page_fetch_request *entry)
{
	struct page_fetch_request **slot;
	size_t index;

	/* Completion may have added more requests; find this one in the table. */
	for (index = 0; index < entry->page->fetches.count; index++) {
		slot = wb_vector_at(&entry->page->fetches, index);
		if (*slot != entry)
			continue;
		*slot = *(struct page_fetch_request **)wb_vector_at(&entry->page->fetches,
		    entry->page->fetches.count - 1U);
		entry->page->fetches.count--;
		break;
	}
}

/* Lets go of a request whose page or window goes: one kept alive goes on without them, any other is cancelled. */
static void
script_fetch_leave(
	struct page_fetch_request *entry)
{
	/* One kept alive whose response has not come goes on (one held has ended). */
	script_fetch_unlink(entry);
	if (entry->keepalive &&
	    entry->request != NULL &&
	    !entry->answered &&
	    entry->page->left != NULL) {
		script_fetch_detach(entry);
		return;
	}

	/* Any other is cancelled (one held has no request any more). */
	net_request_cancel(entry->request);
	script_fetch_free(entry);
}

/* Moves a request, already out of its page's table, to the list of the requests left behind: it tells no one any more. */
static void
script_fetch_detach(
	struct page_fetch_request *entry)
{
	struct page_fetch_request *other;
	struct page_fetch_request *oldest;
	uint64_t now;
	size_t count;

	/* The list of the thread that held the page. */
	entry->left = entry->page->left;

	/* The callbacks belong to the page's windows, which go. */
	entry->done = NULL;
	entry->done_context = NULL;
	entry->head = NULL;
	entry->chunk = NULL;
	entry->sent = NULL;
	entry->page = NULL;

	/* It has so long from here, and nothing waits for its end (settling the next page does not). */
	now = wb_os_monotonic_ns();
	entry->expires = now + SCRIPT_KEPT_NS;
	net_request_expire(entry->request, entry->expires);
	net_request_uncount(entry->request);
	net_request_keep(entry->request);

	/* On the list until it ends. */
	entry->left_next = entry->left->first;
	entry->left->first = entry;

	/* Past so many on their way, the one asked for first ends now (its callback takes it off the list). */
	count = 0;
	oldest = NULL;
	for (other = entry->left->first; other != NULL; other = other->left_next) {
		if (other->expires <= now)
			continue;
		count++;
		if (oldest == NULL || other->began < oldest->began)
			oldest = other;
	}
	if (count > SCRIPT_KEPT_MAX) {
		oldest->expires = now;
		net_request_expire(oldest->request, now);
	}
}

/* Takes a request that ended off the list of the ones left behind, and frees it. */
static void
script_fetch_left_drop(
	struct page_fetch_request *entry)
{
	struct page_fetch_request **link;

	/* The link that names it. */
	for (link = &entry->left->first; *link != NULL; link = &(*link)->left_next) {
		if (*link != entry)
			continue;
		*link = entry->left_next;
		break;
	}

	script_fetch_free(entry);
}

/* Removes and frees a request. */
static void
script_fetch_remove(
	struct page_fetch_request *entry)
{
	/* The table no longer refers to the entry. */
	script_fetch_unlink(entry);
	script_fetch_free(entry);
}

/* Frees a request and what it keeps for after its preflight. */
static void
script_fetch_free(
	struct page_fetch_request *entry)
{
	script_hop_release(&entry->hop);
	free(entry->names);
	free(entry->held_url);
	wb_buffer_release(&entry->held_headers);
	wb_buffer_release(&entry->held_body);
	free(entry);
}

/*
 * Runs a script element the parser has reached (the parser's script
 * hook; context is the page): its src file, or its text.  It runs with the
 * cover of the script that wrote it, or as a piece of the host's work.
 */
int
page_run_script_element(
	struct vm_cover cover,
	void *context,
	struct dom_element *script,
	uint32_t line,
	uint32_t column)
{
	struct page *page;
	struct vm_string *src;
	struct dom_attribute *defer;
	struct dom_attribute *async;
	struct dom_node *child;
	const struct dom_character_data *data;
	struct wb_units text;
	struct bind_script_scope scope;
	struct vm_cover task;
	const char *name;
	char *owned;
	char *integrity;
	int present;
	int runs;
	int module;
	int importmap;
	int empty;
	int svg;
	int failed;
	int canceled;
	int allowed;
	int trusted;
	int script_rooted;
	int src_rooted;
	int waits;
	int error;

	/* The blank iframes before the script tell their load first. */
	page = context;
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&script);
	if (error != 0)
		return error;
	error = page_frames_parsed(page, script->node.document);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&script);
	if (error != 0)
		return error;

	/* Then the microtasks of what the parser put in run; a callback may take the script out. */
	error = bind_script_checkpoint(cover, page->window, script, &present);
	if (error != 0)
		return error;
	if (!present)
		return 0;

	/* An empty script or one of another type is given up by the parser: a later change can prepare it. */
	runs = page_script_classic(script);
	module = !runs && page_script_module(script);
	importmap = page_script_importmap(script);
	svg = script->ns == DOM_NS_SVG;
	src = dom_script_source(script);
	empty = src == NULL;
	for (child = script->node.first_child; empty && child != NULL; child = child->next) {
		if ((child->type == DOM_TEXT || child->type == DOM_CDATA_SECTION) &&
		    ((const struct dom_character_data *)child)->data.length != 0)
			empty = 0;
	}
	if (empty || (!runs && !module && !importmap)) {
		script->node.flags &= ~(uint32_t)DOM_NODE_PARSER_CREATED;
		return 0;
	}

	/* A document whose sandbox (its own or inherited) lacks allow-scripts runs none. */
	if ((page->window->sandbox & BIND_SANDBOX_SCRIPTS) != 0) {
		script->node.flags |= DOM_NODE_SCRIPT_STARTED;
		return 0;
	}

	/* Modules wait until parsing ends; classic scripts keep parser order. */
	script->node.flags |= DOM_NODE_SCRIPT_STARTED;
	if (module) {
		page_render_block_script(page, script, 0);
		return page_module_enqueue(page, NULL, script);
	}

	/* An import map is in force at once, for the modules after it. */
	if (importmap) {
		error = page_import_map_prepare(page, page->window, script, NULL);
		return error;
	}

	/* A classic script for browsers without modules does not run (nomodule means nothing on an SVG one). */
	if (!svg && dom_attribute_ascii(script, "nomodule") != NULL)
		return 0;

	/* The element and its src are rooted before any allocation, wait, or script execution so callbacks cannot move or release them. */
	wb_units_init(&text);
	owned = NULL;
	integrity = NULL;
	script_rooted = 0;
	src_rooted = 0;
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&script);
	if (error != 0)
		goto cleanup;
	script_rooted = 1;
	if (src != NULL) {
		error = vm_heap_add_root(page->heap, (struct vm_cell **)&src);
		if (error != 0)
			goto cleanup;
		src_rooted = 1;
	}

	/* For an external one whether it is deferred or async (an SVG one is never deferred). */
	error = 0;
	defer = NULL;
	async = NULL;
	if (src != NULL) {
		if (!svg)
			error = script_attribute(page, script, "defer", &defer);
		if (error == 0)
			error = script_attribute(page, script, "async", &async);
		if (error != 0)
			goto cleanup;
	}

	/* A parser-blocking one asks for the integrity it has now: a listener that runs in the wait may change the attribute. */
	if (src != NULL && defer == NULL && async == NULL) {
		error = page_integrity_attribute(script, &integrity);
		if (error != 0)
			goto cleanup;
	}

	/* The style sheets linked before it block a parser-blocking one (a deferred one waits for them after the parse, an async one for none). */
	if (defer == NULL && async == NULL) {
		error = page_wait_sheets(page);
		if (error != 0)
			goto cleanup;
	}

	/* A script with a src runs the file. */
	if (src != NULL) {
		/* A deferred or async one marked blocking=render holds the rendering back until it ran. */
		if (defer != NULL || async != NULL)
			page_render_block_script(page, script, 0);

		/* A parser-inserted external classic script with defer (and not async) waits until parsing ends. */
		if (defer != NULL && async == NULL) {
			error = page_script_defer(page, page->window, script, src);
			goto cleanup;
		}

		/* A parser-inserted external classic script with async is fetched while the parse goes on and runs after it. */
		if (async != NULL) {
			error = script_prepare_external(page, page->window, script, src, PAGE_SCRIPT_ASYNC, NULL);
			goto cleanup;
		}

		/* One whose bytes are not here yet makes the parser wait, so that timers and frames go on meanwhile. */
		error = script_parser_waits_for(page, script, src, &waits);
		if (error != 0)
			goto cleanup;
		if (waits) {
			error = script_block_parser(page, script, src);
			goto cleanup;
		}

		/* The element hears error when its script could not be fetched, otherwise load after it ran; a fatal failure stops the parser. */
		error = bind_window_enter_script(page->window, script, &scope);
		if (error == 0) {
			error = script_run_file(cover, page, script, src, integrity, &failed);
			bind_window_leave_script(page->window, &scope);
		}
		if (error == 0 && !page->window->detached) {
			task = vm_cover_task_begin(page->heap);
			if (task.segment != 0U)
				cover = task;
			error = bind_fire_event_covered(cover, page->window, &script->node, failed ? "error" : "load", 0, &canceled);
			vm_cover_task_end(page->heap, task);
		}
		goto cleanup;
	}

	/* Otherwise its text (its text children's) runs, named after the page's file. */
	error = 0;
	for (child = script->node.first_child; child != NULL && error == 0; child = child->next) {
		if (child->type != DOM_TEXT && child->type != DOM_CDATA_SECTION)
			continue;
		data = (const struct dom_character_data *)child;
		error = wb_units_append(&text, data->data.data, data->data.length);
	}

	/* The text runs, named after a copy of the page's file: the script may change the page's URL. */
	name = "(inline)";
	if (error == 0 && page->base != NULL) {
		owned = strdup(page->base);
		if (owned == NULL)
			error = ENOMEM;
		else
			name = owned;
	}
	allowed = 1;
	trusted = 0;
	if (error == 0)
		error = bind_csp_check_script(page->window, script, NULL, text.data, text.length, 0, &allowed, &trusted);
	if (error == 0 && allowed)
		error = bind_window_enter_script(page->window, script, &scope);
	if (error == 0 && allowed) {
		task = vm_cover_task_begin(page->heap);
		if (task.segment != 0U)
			cover = task;
		error = bind_run_script_at_covered(cover, page->window, text.data, text.length, name, 1, trusted, line, column);
		vm_cover_task_end(page->heap, task);
		bind_window_leave_script(page->window, &scope);
	}

cleanup:
	/* Releases temporary copies and removes the roots in reverse registration order. */
	wb_units_release(&text);
	free(owned);
	free(integrity);
	if (src_rooted)
		vm_heap_remove_root(page->heap, (struct vm_cell **)&src);
	if (script_rooted)
		vm_heap_remove_root(page->heap, (struct vm_cell **)&script);
	if (error != 0)
		return error;

	/* Succeeded: the script ran or its ordinary exception was reported. */
	return 0;
}

/* Clears focus and composition state when a connected subtree is about to be removed. */
static void
script_node_removed(
	void *context,
	struct dom_node *node)
{
	struct page *page;

	/* Updates page focus state synchronously without running scripts or mutating DOM. */
	page = (struct page *)context;
	if (page == NULL || node == NULL)
		return;
	page_focus_node_removed(page, node);

	/* What leaves the document holds its rendering back no more. */
	page_render_block_removed(page, node);
}

/* Updates a connected <style> element after its children, text, or type changed. */
static int
script_style_changed(
	void *context,
	struct dom_element *element,
	int prior_removed)
{
	struct page *page;
	int error;

	/* Routes to the page owning the element's document. */
	if (context == NULL || element == NULL)
		return 0;

	/* Uses the replacement entry point when prior children were removed before inserting new ones. */
	page = page_of_document(context, element->node.document);
	if (prior_removed != 0) {
		error = page_sheets_style_replaced(page, element);
	} else {
		error = page_sheets_style_changed(page, element);
	}
	if (error != 0)
		return error;

	/* A marked one a script added may hold the rendering back, or no longer. */
	page_render_block_judge(page, element);

	/* Succeeded: the style element was re-evaluated. */
	return 0;
}

/* Re-judges a connected <link> element after its request attributes changed. */
static int
script_link_changed(
	void *context,
	struct dom_element *element)
{
	struct page *page;
	int error;

	/* Routes to the page owning the element's document. */
	if (context == NULL || element == NULL)
		return 0;
	page = page_of_document(context, element->node.document);
	error = page_sheets_link_judge(page, element);
	if (error != 0)
		return error;

	/* Succeeded: the link's request decision was updated. */
	return 0;
}

/* Lets the page's own parser go on to the script it waited for, which runs next. */
static void
script_parser_unblock(
	void *context)
{
	struct page *page;
	int blocked;

	/* Only a parse under way that waits. */
	page = context;
	if (page->parser == NULL)
		return;
	blocked = html_parser_blocked(page->parser);
	if (blocked)
		html_parser_unblock(page->parser);
}

/* Parses on in the page's own document after the script its parser waited for. */
static int
script_parser_resume(
	void *context)
{
	struct page *page;
	int running;
	int error;

	/* A parse that was aborted or given up takes nothing more. */
	page = context;
	if (page->parser == NULL || page->parse_aborted)
		return 0;

	/* As a feed: the parse is under way while it reads. */
	running = page->parse_running;
	page->parse_running = 1;
	error = html_parser_resume(page->parser);
	page->parse_running = running;
	if (error != 0)
		return error;

	/* Succeeded: it read what came, or waits for the next script. */
	return 0;
}

/*
 * Tells whether the page's own parser is to wait for a parser-blocking
 * script rather than fetch it at once: a web one that was not fetched ahead.
 * One read at once (a file, a data: or blob: URL, one fetched ahead) runs
 * where the parser is, as before.
 */
static int
script_parser_waits_for(
	struct page *page,
	struct dom_element *script,
	const struct vm_string *src,
	int *waits)
{
	struct page_prefetched *ahead;
	struct wb_buffer href;
	struct wb_buffer location;
	int running;
	int remote;
	int blank;
	int cors;
	int error;

	/* Only in a script hook of the page's own parser, with a loader that can fetch while the page goes on. */
	*waits = 0;
	if (page->parser == NULL || page->loader == NULL)
		return 0;
	running = html_parser_running_script(page->parser);
	if (!running)
		return 0;

	/* The location; one that names nothing fails where the parser is. */
	wb_buffer_init(&href);
	wb_buffer_init(&location);
	error = vm_string_to_utf8(src, &href);
	blank = 0;
	if (error == 0)
		blank = page_url_blank(wb_buffer_string(&href));
	if (error == 0 && !blank)
		error = page_resolve_href(page, wb_buffer_string(&href), &location);

	/* A web one not fetched ahead. */
	if (error == 0 && !blank) {
		remote = net_loader_takes(wb_buffer_string(&location));
		if (remote) {
			cors = page_cors_mode(script);
			ahead = script_prefetched_find(page, wb_buffer_string(&location), cors);
			if (ahead == NULL || ahead->pending)
				*waits = 1;
		}
	}

	/* A location that cannot be resolved fails as the script run at once reports it. */
	wb_buffer_release(&href);
	wb_buffer_release(&location);
	if (error == ENOMEM)
		return error;
	return 0;
}

/* Fetches a parser-blocking script of the page's own parser, which waits for it. */
static int
script_block_parser(
	struct page *page,
	struct dom_element *script,
	const struct vm_string *src)
{
	struct page_script *made;
	int error;

	/* The entry fetches it and runs it where the parser stopped. */
	made = NULL;
	error = script_prepare_external(page, page->window, script, src, PAGE_SCRIPT_BLOCKING, &made);
	if (error != 0)
		return error;

	/* One that needs no fetch (refused, or preloaded) runs in a task of its own, as nothing else would run it. */
	if (made != NULL && made->ready) {
		made->ready = 0;
		made->queued = 1;
		page->scripts_queued++;
	}

	/* The parser waits, holding the rendering as a script in its head does. */
	html_parser_block(page->parser);
	page_render_block_script(page, script, 1);

	/* Succeeded: it waits. */
	return 0;
}

/* Tells whether a script the page's own parser waits for is still to run. */
static int
script_parser_pending(
	const struct page *page)
{
	const struct page_script *entry;
	size_t index;

	/* The parser waits for one entry of its document. */
	for (index = 0; index < page->scripts.count; index++) {
		entry = *(struct page_script *const *)wb_vector_at(&page->scripts, index);
		if (!entry->done && entry->blocks_parser && entry->document == page->document)
			return 1;
	}

	/* None: it was given up. */
	return 0;
}

/* Tells a window's timers whether the document's rendering is held back. */
static int
script_render_blocked(
	void *context)
{
	int blocked;

	/* The page's own document's elements. */
	blocked = page_render_blocked(context);
	return blocked;
}

/* Judges an element's part in holding the rendering back again after an attribute of it changed. */
static void
script_blocking_changed(
	void *context,
	struct dom_element *element)
{
	/* The page judges only its own document's elements. */
	page_render_block_judge(context, element);
}

/* Freezes connected <link> elements under the current policies before a <meta> policy takes effect. */
static int
script_links_before_meta(
	void *context,
	struct dom_document *document,
	struct dom_element *meta)
{
	struct page *page;
	int error;

	/* Routes to the page owning the document. */
	if (context == NULL || document == NULL)
		return 0;
	page = page_of_document(context, document);
	error = page_sheets_links_before_meta(page, document, meta);
	if (error != 0)
		return error;

	/* Succeeded: existing links were snapshotted under the pre-meta policies. */
	return 0;
}

/* A DOM operation inserted a subtree; connected script elements in it are prepared in tree order. */
static int
script_node_inserted(
	void *context,
	struct dom_node *node)
{
	struct page *page;
	struct dom_document *document;
	struct bind_window *window;
	int inert;
	int known;
	int script;
	int error;

	/* A subtree that went into a template's contents is of their inert document until it moves out again. */
	page = page_of_document(context, node->document);
	if (node->parent != NULL) {
		inert = script_inert(node->parent);
		if (inert != ((node->flags & DOM_NODE_TEMPLATE_INERT) != 0))
			script_mark_inert(node, inert, 0);
	}

	/*
	 * Scripts run in the window of the document they went into: the page's or one of its frames'.
	 * A document without a live window has scripting disabled: its scripts are still
	 * prepared (with no window), so they are marked started and never run, even after a move.
	 */
	if (node->document == NULL)
		return 0;
	document = node->document;
	window = document->view;
	if (window != NULL && window->detached)
		window = NULL;

	/*
	 * Its images start loading first, so that a script it runs cannot take one out before its event is due.
	 * One put under a node outside the tree loads too (as one adopted from a template's contents does), unless it is in a template's contents.
	 */
	if (window != NULL && (node->flags & DOM_NODE_TEMPLATE_INERT) == 0) {
		/* An image the scripts knew before (the load pass or an earlier hook watched it) chooses again under a picture; a new one has just chosen. */
		known = !dom_element_is(node, DOM_NS_HTML, DOM_TAG_IMG) || ((struct dom_element *)node)->image_watched;
		error = page_images_inserted(page, node);
		if (error != 0)
			return error;

		/* A <source> that went into a <picture> changes the choice of the images after it. */
		if (known) {
			error = bind_picture_images_restart(window, node);
			if (error != 0)
				return error;
		}

		/* A video or an audio, or a source put into one, chooses what it plays, in the document's tree or not. */
		error = page_media_inserted(page, node);
		if (error != 0)
			return error;
	}

	/* Only a subtree that went into its document's tree, or a shadow tree in it, is connected. */
	if (!dom_is_connected_changing(node))
		return 0;
	if (window != NULL && document != page->document && window->frame == NULL)
		return 0;

	/* Any <style> elements inside the newly inserted subtree update their style blocks. */
	error = page_sheets_style_inserted(page, node);
	if (error != 0)
		return error;

	/* In policy-governed documents, newly inserted <link> elements capture their one-time request judgment now. */
	if (document->style_elem_governed) {
		error = page_sheets_link_inserted(page, node);
		if (error != 0)
			return error;
	}

	/* Marked links and styles may hold the rendering back, and a new element may be one a rel=expect link waits for. */
	page_render_block_inserted(page, node);

	script = 0;
	if (node->parent != NULL)
		script = script_element_node(node->parent);
	if (script) {
		error = script_prepare_dynamic(page, window, (struct dom_element *)node->parent);
		if (error != 0)
			return error;
	}
	error = script_walk_inserted(page, window, node);
	if (error != 0 || window == NULL)
		return error;
	return page_frames_inserted(page, node);
}

/* Inserts a document write into the parser owned by the current load. */
static int
script_document_write(
	struct vm_cover cover,
	void *context,
	const uint16_t *units,
	size_t length)
{
	struct page *page;
	int blocked;
	int running;
	int error;

	/* A script whose ignore-destructive-writes counter is active ignores document.write. */
	page = context;
	if (page->ignore_writes > 0) {
		bind_console(page->window, BIND_CONSOLE_WARN, "document.write was ignored: a script that runs after the parse cannot write into the document");
		return 0;
	}

	/* Late writes need a script-created parser, outside this implementation. */
	if (page->parser == NULL)
		return ENOTSUP;

	/* A write while the parser waits for a script (a timer's) goes where it stopped. */
	blocked = html_parser_blocked(page->parser);
	running = html_parser_running_script(page->parser);
	if (blocked && !running) {
		error = html_parser_write_waiting(cover, page->parser, units, length);
		return error;
	}

	/* The parser keeps the written prefix ahead of its unread source. */
	error = html_parser_write_covered(cover, page->parser, units, length);

	/* The same script, run while the parse waits for what is fetched ahead, has no insertion point: ignored too. */
	if (error == ENOTSUP && page->ignore_writes > 0) {
		bind_console(page->window, BIND_CONSOLE_WARN, "document.write was ignored: a script that runs after the parse cannot write into the document");
		return 0;
	}
	if (error != 0)
		return error;

	/* Succeeded: the inserted text used the production parser. */
	return 0;
}

/*
 * Opens the document's stream from a script: nothing happens while the parser runs one of its scripts;
 * once the parse is over, a script-created parser replaces the document.
 */
static int
script_document_open(
	void *context,
	int *replace)
{
	struct page *page;

	/* The parser's own script keeps its insertion point, and open returns the document. */
	page = context;
	*replace = 0;
	if (page->parser != NULL && html_parser_running_script(page->parser))
		return 0;

	/* Aborting the page's own parse under way is not implemented. */
	if (page->parser != NULL)
		return ENOTSUP;

	/* Succeeded: a script-created parser replaces the document. */
	*replace = 1;
	return 0;
}

/* Gives a script-created parser of a document of the page's the page's hooks, as its own parser has them. */
static int
script_document_stream_start(
	void *context,
	struct bind_window *window,
	struct html_parser *parser)
{
	struct page *page;
	int error;

	/* A frame's runs its scripts as the frame's own parser does. */
	page = context;
	if (window != page->window) {
		error = page_frame_stream_start(page, window, parser);
		return error;
	}

	/* Its scripts and images go as the page's own parser's do. */
	html_parser_set_script_hook(parser, page_run_script_element, page);
	html_parser_set_image_hook(parser, page_image_parsed, page);
	html_parser_set_style_hook(parser, page_style_parsed, page);

	/* Opened while the window's load is being dispatched, the end of its input fires no load of its own. */
	page->stream_in_load = !page->window->load_ended && strcmp(page->window->ready_state, "complete") == 0;

	/* A stop of the parse before the open does not take the load of the written document. */
	page->load_stopped = 0;

	/* The deferred scripts and modules of the replaced parse that have not run never do; the page's own end not at its events yet stops. */
	error = page_stream_drop(page, window);
	if (error != 0)
		return error;
	if (!page->end_events)
		page->end_dropped = 1;
	return 0;
}

/*
 * Runs the end of a script-created parse of the page's document: it is interactive, its deferred and ready
 * scripts and modules run, then DOMContentLoaded and the window's load as after the page's own parse.  Opened
 * in a listener of the window's load, only DOMContentLoaded fires here: that dispatch runs the rest.  cover is
 * that of the close that ended the input (vm/gc.h), or none.
 */
static int
script_document_stream_end(
	struct vm_cover cover,
	void *context)
{
	struct page *page;
	int error;

	/* The written text is parsed: the document is interactive. */
	page = context;
	page->stream_ends++;
	error = bind_window_update_ready_state_covered(cover, page->window, "interactive");
	if (error != 0)
		return error;

	/* The window's load being dispatched runs the rest. */
	if (!page->window->load_ended && page->stream_in_load) {
		error = bind_fire_dom_content_loaded_covered(cover, page->window);
		if (error == 0 && page->stream_in_load)
			error = bind_window_update_ready_state_covered(cover, page->window, "complete");
		if (error == 0)
			error = page_update_styles(page);
		return error;
	}

	/* The end as after the page's own parse; a window's load the page's own end held back is this end's now. */
	page->load_pending = 0;
	error = page_wait_sheets(page);
	if (error == 0)
		error = page_deferred_run(page, page->window, NULL);
	if (error == 0)
		error = page_scripts_run_ready(page);
	if (error == 0)
		error = page_modules_run(page, NULL);
	if (error == 0)
		error = page_fire_load_covered(cover, page);
	if (error == 0)
		error = page_update_styles(page);
	return error;
}

/* Tells whether the page's own parser waits for a script still to run (one given up leaves it to go on). */
int
page_parse_blocked(
	const struct page *page)
{
	int blocked;
	int pending;

	/* Only a parse under way waits. */
	if (page->parser == NULL)
		return 0;
	blocked = html_parser_blocked(page->parser);
	if (!blocked)
		return 0;
	pending = script_parser_pending(page);
	return pending;
}

/*
 * Waits, in a parse that cannot be left to go on later (a document read in
 * one piece), for the scripts the page's parser waits for: the page's timers
 * and tasks go on meanwhile, on the time that went by.
 */
int
page_scripts_wait_parser(
	struct page *page)
{
	double elapsed;
	int blocked;
	int error;

	/* Until the parser goes on, or the script it waited for is given up. */
	for (;;) {
		blocked = page_parse_blocked(page);
		if (!blocked || page->parse_aborted)
			return 0;

		/* The network brings it (and its arrival runs it), then the timers due run, as between a document's pieces. */
		error = script_settle_network(page, 10, &elapsed, 0);
		if (error != 0)
			return error;
		error = page_set_time(page, page->now + elapsed);
		if (error < 0)
			return ENOMEM;
	}
}

/*
 * Waits for the style sheets the document links so far, which block the
 * scripts that follow them (with the loader; otherwise they were read at
 * once).  The wait is bounded.
 */
int
page_wait_sheets(
	struct page *page)
{
	struct net_loader_client *client;
	double elapsed;
	double waited;
	int blocking;
	int error;

	/* Without the loader the sheets come when they are gathered: they are styled in now, and their links' events fire before what follows. */
	if (page->loader == NULL) {
		error = page_update_styles(page);
		if (error == 0)
			error = page_sheets_fire_links(VM_COVER_NONE, page);
		return error;
	}

	/* The sheets linked so far start loading. */
	error = page_update_styles(page);
	if (error != 0)
		return error;

	/* Each short wait lets the loader bring them in (the ones this thread asked for: their callbacks run here). */
	client = page_client(page);
	blocking = page_sheets_blocking_for(page, client);
	waited = 0;
	while (blocking && waited < 30000) {
		error = script_settle_network(page, 10, &elapsed, 1);
		if (error != 0)
			return error;
		waited += elapsed;

		/* Asks again whether a sheet still blocks. */
		blocking = page_sheets_blocking_for(page, client);
	}

	/* The sheets that came are styled in, and their links' events (some a script's style query left) fire before what follows. */
	error = page_update_styles(page);
	if (error == 0)
		error = page_sheets_fire_links(VM_COVER_NONE, page);
	if (error != 0)
		return error;

	/* Succeeded: no sheet linked so far is on its way (or the bound passed). */
	return 0;
}

/*
 * Runs what a script left ready in its own page as it ended.  What it left
 * in the other pages of its agent, whose documents it may have changed too,
 * is owed: the agent's thread runs it for each page (page_checkpoint).
 */
static int
script_checkpoint(
	void *context)
{
	struct page *page;
	int error;

	/* The others' first: a script that is stopped here has changed them all the same. */
	page = context;
	if (page->shared != NULL)
		page->shared->owed = 1;

	/* Its own page's. */
	error = page_checkpoint(page);
	if (error != 0)
		return error;

	/* Succeeded: its page has no work this script left ready. */
	return 0;
}

/*
 * Runs a page's external scripts whose local bytes became ready at the last
 * script checkpoint, and its frames' loads (in a task of its agent, on its
 * thread).  Returns 0, or why it stopped.
 */
int
page_checkpoint(
	struct page *page)
{
	int error;

	/* Finish primary script work before starting native child resource tasks. */
	error = script_run_ready(page);
	if (error != 0)
		return error;

	/* Reentrant child script checkpoints retain the outer task snapshot. */
	error = page_frames_checkpoint(page);
	if (error != 0)
		return error;

	/* The module states of frames that were removed are let go. */
	page_modules_prune(page);

	/* Succeeded: primary script work and one native child task snapshot are complete. */
	return 0;
}

/* Appends one candidate node to the pre-collected list, growing it on demand. */
static int
script_inserted_push(
	struct script_inserted_list *list,
	struct dom_node *node)
{
	struct dom_node **grown;
	size_t new_capacity;

	/* Allocates or doubles the backing array only when the current capacity is full. */
	if (list->count == list->capacity) {
		if (list->capacity == 0U) {
			new_capacity = 8U;
		} else {
			if (list->capacity > SIZE_MAX / 2U)
				return ENOMEM;
			new_capacity = list->capacity * 2U;
		}

		if (new_capacity > SIZE_MAX / sizeof(*list->items))
			return ENOMEM;

		grown = realloc(list->items, new_capacity * sizeof(*list->items));
		if (grown == NULL)
			return ENOMEM;

		list->items = grown;
		list->capacity = new_capacity;
	}

	/* Records the candidate in shadow-including tree order. */
	list->items[list->count] = node;
	list->count++;

	/* Succeeded: the candidate is stored in the list. */
	return 0;
}

/* Gathers unstarted script elements and HTML meta elements in shadow-including tree order. */
static int
script_collect_inserted(
	struct dom_node *node,
	int include_meta,
	int depth,
	struct script_inserted_list *list)
{
	struct dom_node *child;
	int is_script;
	int is_meta;
	int error;

	/* Stops at the parser's maximum nesting. */
	if (depth > SCRIPT_INSERT_DEPTH)
		return 0;

	/* Collects unstarted script elements that are not waiting on the parser. */
	is_script = script_element_node(node);
	if (is_script && (node->flags & (DOM_NODE_SCRIPT_STARTED | DOM_NODE_PARSER_CREATED)) == 0U) {
		error = script_inserted_push(list, node);
		if (error != 0)
			return error;
	}

	/* Collects HTML meta elements when the document has a live window for CSP pragmas. */
	if (include_meta) {
		is_meta = dom_element_is(node, DOM_NS_HTML, DOM_TAG_META);
		if (is_meta) {
			error = script_inserted_push(list, node);
			if (error != 0)
				return error;
		}
	}

	/* Visits a host's shadow tree before its light-tree children. */
	if (node->type == DOM_ELEMENT && ((struct dom_element *)node)->shadow_root != NULL) {
		error = script_collect_inserted(((struct dom_element *)node)->shadow_root,
						include_meta,
						depth + 1,
						list);
		if (error != 0)
			return error;
	}

	/* Visits each child subtree in tree order. */
	for (child = node->first_child; child != NULL; child = child->next) {
		error = script_collect_inserted(child, include_meta, depth + 1, list);
		if (error != 0)
			return error;
	}

	/* Succeeded: every candidate in this subtree was collected. */
	return 0;
}

/* Prepares each unstarted script and meta in an inserted connected subtree (window is NULL when scripting is disabled). */
static int
script_walk_inserted(
	struct page *page,
	struct bind_window *window,
	struct dom_node *node)
{
	struct script_inserted_list list;
	struct dom_document *document;
	struct dom_node *candidate;
	struct bind_window *active_window;
	size_t index;
	size_t rooted;
	int include_meta;
	int document_rooted;
	int connected;
	int is_script;
	int is_meta;
	int error;

	/* Skips subtrees already disconnected before the walk begins. */
	connected = dom_is_connected_changing(node);
	if (!connected)
		return 0;

	/* Starts with an empty candidate list so ordinary subtrees allocate nothing. */
	list.items = NULL;
	list.count = 0U;
	list.capacity = 0U;
	document = node->document;
	rooted = 0U;
	document_rooted = 0;

	/* Meta CSP pragmas only apply when the document has a live window. */
	include_meta = 0;
	if (window != NULL)
		include_meta = 1;

	/* Gathers all candidate elements in shadow-including tree order before any script runs. */
	error = script_collect_inserted(node, include_meta, 0, &list);
	if (error != 0)
		goto cleanup;

	/* Leaves ordinary subtrees without allocating or touching the GC root list. */
	if (list.count == 0U)
		return 0;

	/* Keeps the target document and every candidate alive across collections during execution. */
	if (page->heap != NULL) {
		if (document != NULL) {
			error = vm_heap_add_root(page->heap, (struct vm_cell **)&document);
			if (error != 0)
				goto cleanup;
			document_rooted = 1;
		}

		for (index = 0U; index < list.count; index++) {
			error = vm_heap_add_root(page->heap, (struct vm_cell **)&list.items[index]);
			if (error != 0)
				goto cleanup;
			rooted++;
		}
	}

	/* Processes each candidate that is still connected to the original document. */
	for (index = 0U; index < list.count; index++) {
		candidate = list.items[index];

		/* Skips candidates disconnected by an earlier script in the same insertion. */
		connected = dom_is_connected(candidate);
		if (!connected)
			continue;

		/* Skips candidates moved into a different document by an earlier script. */
		if (candidate->document != document)
			continue;

		/* Stops running scripts or meta pragmas if an earlier script detached the window. */
		active_window = window;
		if (active_window != NULL && active_window->detached)
			active_window = NULL;

		/* Prepares an unstarted script element. */
		is_script = script_element_node(candidate);
		if (is_script) {
			error = script_prepare_dynamic(page, active_window, (struct dom_element *)candidate);
			if (error != 0)
				goto cleanup;
			continue;
		}

		/* Applies an HTML meta element's CSP pragma while the window is live. */
		is_meta = dom_element_is(candidate, DOM_NS_HTML, DOM_TAG_META);
		if (is_meta && active_window != NULL) {
			candidate->flags &= ~(uint32_t)DOM_NODE_META_PENDING;
			error = bind_csp_meta(active_window, (struct dom_element *)candidate);
			if (error != 0)
				goto cleanup;
		}
	}

cleanup:
	/* Releases candidate roots in reverse order before freeing the backing array. */
	while (rooted > 0U) {
		rooted--;
		vm_heap_remove_root(page->heap, (struct vm_cell **)&list.items[rooted]);
	}

	/* Releases the target document root if it was registered. */
	if (document_rooted)
		vm_heap_remove_root(page->heap, (struct vm_cell **)&document);

	/* Releases the candidate array allocated during collection. */
	free(list.items);

	/* Propagates collection, rooting, or script preparation failures. */
	if (error != 0)
		return error;

	/* Succeeded: every still-connected candidate in the inserted subtree was processed. */
	return 0;
}

/* Tells whether a node is a script element: an HTML or an SVG one. */
static int
script_element_node(
	const struct dom_node *node)
{
	const struct dom_element *element;
	int html;
	int svg;
	int named;

	/* An HTML script. */
	html = dom_element_is(node, DOM_NS_HTML, DOM_TAG_SCRIPT);
	if (html)
		return 1;

	/* An SVG one, whose name is written in lower case (an SVG element's tag is looked up without case). */
	svg = dom_element_is(node, DOM_NS_SVG, DOM_TAG_SCRIPT);
	if (!svg)
		return 0;
	element = (const struct dom_element *)node;
	named = vm_string_equal_ascii(element->local_name, "script");
	if (!named)
		return 0;

	/* Succeeded: an SVG script. */
	return 1;
}

/*
 * Tells whether a node is of a template's inert contents document: a script
 * moved it there (and has not moved it out), or its shadow-including root is
 * a template's contents.
 */
static int
script_inert(
	const struct dom_node *node)
{
	const struct dom_node *root;
	const struct dom_element *host;

	/* A node a script moved into a template's contents. */
	if ((node->flags & DOM_NODE_TEMPLATE_INERT) != 0)
		return 1;

	/* Otherwise its shadow-including root tells: a template's contents are the fragment roots that are not shadow roots. */
	root = dom_tree_root_changing(node);
	for (host = dom_shadow_host(root); host != NULL; host = dom_shadow_host(root))
		root = dom_tree_root_changing(&host->node);
	return (root->flags & DOM_NODE_TEMPLATE_INERT) != 0 || dom_fragment_host(root) != NULL;
}

/* Marks an inserted subtree, shadow trees included, as of a template's inert contents document or not. */
static void
script_mark_inert(
	struct dom_node *node,
	int inert,
	int depth)
{
	struct dom_node *child;

	/* Stops at the parser's maximum nesting. */
	if (depth > SCRIPT_INSERT_DEPTH)
		return;
	if (inert)
		node->flags |= DOM_NODE_TEMPLATE_INERT;
	else
		node->flags &= ~(uint32_t)DOM_NODE_TEMPLATE_INERT;
	if (node->type == DOM_ELEMENT && ((struct dom_element *)node)->shadow_root != NULL)
		script_mark_inert(((struct dom_element *)node)->shadow_root, inert, depth + 1);
	for (child = node->first_child; child != NULL; child = child->next)
		script_mark_inert(child, inert, depth + 1);
}

/* Prepares one script made by DOM operations: inline now, or an external script asynchronously; without a window it is only marked started. */
static int
script_prepare_dynamic(
	struct page *page,
	struct bind_window *window,
	struct dom_element *script)
{
	const struct wb_units *given;
	struct vm_string *src;
	struct vm_cell *root;
	struct wb_units text;
	struct bind_script_scope scope;
	const char *name;
	char *owned;
	int runs;
	int module;
	int importmap;
	int allowed;
	int trusted;
	int connected;
	int rooted;
	int judged;
	int error;

	/* A disconnected script does not run. */
	connected = dom_is_connected(&script->node);
	if (!connected)
		return 0;

	/* A prepared script is never prepared again; the parser prepares the scripts it makes. */
	if ((script->node.flags & (DOM_NODE_SCRIPT_STARTED | DOM_NODE_PARSER_CREATED)) != 0)
		return 0;

	/* What the rest of the function owns and lets go. */
	wb_units_init(&text);
	owned = NULL;
	rooted = 0;
	judged = 0;
	error = 0;

	/* A window that requires trusted values judges a text that was not judged or parsed; a script may run then and take the element away. */
	if (window != NULL && window->trusted_required) {
		root = &script->node.cell;
		error = vm_heap_add_root(page->heap, &root);
		if (error != 0)
			goto cleanup;
		rooted = 1;
		error = bind_child_text_content(&script->node, &text);
		if (error != 0)
			goto cleanup;
		allowed = 1;
		error = bind_trusted_script_text(window, script, &text, &allowed);
		if (error != 0 || !allowed)
			goto cleanup;

		/* The element and its window are looked at again. */
		connected = dom_is_connected(&script->node);
		if (!connected || window->detached)
			goto cleanup;
		judged = 1;
	}

	/* The file it names (src, or an SVG one's href), and otherwise its child text: an empty inline script waits for text. */
	src = dom_script_source(script);
	if (!judged && src == NULL)
		error = bind_child_text_content(&script->node, &text);
	if (error != 0 || (src == NULL && text.length == 0))
		goto cleanup;

	/* A type that is neither a classic script, a module nor an import map leaves it unstarted. */
	runs = page_script_classic(script);
	module = !runs && page_script_module(script);
	importmap = page_script_importmap(script);
	if (!runs && !module && !importmap)
		goto cleanup;
	script->node.flags |= DOM_NODE_SCRIPT_STARTED;

	/* A document without a window, or whose sandbox (its own or inherited) lacks allow-scripts, runs none. */
	if (window == NULL || (window->sandbox & BIND_SANDBOX_SCRIPTS) != 0)
		goto cleanup;

	/* A judged text is what runs; otherwise an import map and a module read it from the children. */
	given = NULL;
	if (judged)
		given = &text;

	/* An import map is in force at once. */
	if (importmap) {
		error = page_import_map_prepare(page, window, script, given);
		goto cleanup;
	}

	/* A module (nomodule does not stop it) runs as a task of its own, holding the rendering back when it is marked. */
	if (module) {
		page_render_block_script(page, script, 0);
		error = script_prepare_module(page, window, script, src, given);
		goto cleanup;
	}

	/* A classic script for browsers without modules does not run (nomodule means nothing on an SVG one). */
	if (script->ns != DOM_NS_SVG && dom_attribute_ascii(script, "nomodule") != NULL)
		goto cleanup;

	/* External dynamic scripts are fetched now and run in a later task. */
	if (src != NULL) {
		page_render_block_script(page, script, 0);
		error = script_prepare_external(page, window, script, src, PAGE_SCRIPT_ADDED, NULL);
		goto cleanup;
	}

	/* An inline dynamic script runs synchronously during its insertion, under a copy of the page's name. */
	/* The inline source runs under a copy of the page's name: the script may change the page's URL. */
	name = "(inline)";
	if (page->base != NULL) {
		owned = strdup(page->base);
		if (owned == NULL) {
			error = ENOMEM;
			goto cleanup;
		}
		name = owned;
	}
	allowed = 1;
	trusted = 0;
	error = bind_csp_check_script(window, script, NULL, text.data, text.length, 0, &allowed, &trusted);
	if (error == 0 && allowed)
		error = bind_window_enter_script(window, script, &scope);
	if (error == 0 && allowed) {
		error = bind_run_script_source(window, text.data, text.length, name, 1, trusted);
		bind_window_leave_script(window, &scope);
	}

cleanup:
	wb_units_release(&text);
	free(owned);
	if (rooted)
		vm_heap_remove_root(page->heap, &root);

	/* Succeeded, or memory ran out. */
	return error;
}

/*
 * Takes the first preload of a location for a kind of resource (a
 * NET_FETCH_*) that nothing took, fetched in a CORS mode (a PAGE_CORS_*)
 * from an origin (its serialization; NULL for none), once the page has the
 * one that arrived well (a pending one too, when the caller can wait for
 * it); NULL when none.  The script, sheet or font then reads it instead of
 * fetching it again.  A font is fetched in no CORS mode of its own here, so
 * a font's preload of any mode serves it.
 */
struct page_prefetched *
page_preload_take(
	struct page *page,
	const char *location,
	int kind,
	int cors,
	const char *origin,
	int pending)
{
	struct page_prefetched *entry;
	size_t index;
	int same;

	/* Each resource fetched ahead, by its location. */
	for (index = 0; index < page->prefetched.count; index++) {
		entry = *(struct page_prefetched **)wb_vector_at(&page->prefetched, index);
		if (!entry->preload || entry->used || entry->kind != kind || (entry->pending && !pending))
			continue;
		/* A font's fetch has no CORS mode yet, so a font compares none; compare them again once it has one. */
		if (kind != NET_FETCH_FONT && entry->cors != cors)
			continue;
		if (kind != NET_FETCH_FONT && cors != PAGE_CORS_NONE && (entry->cors_origin == NULL || origin == NULL || strcmp(entry->cors_origin, origin) != 0))
			continue;
		same = strcmp(entry->location, location);
		if (same != 0)
			continue;

		/* One that ended badly is fetched again by the script. */
		if (!entry->pending && (entry->error != 0 || !page_status_ok(entry->status)))
			continue;

		/* One on its way is waited for: it no longer waits behind the others for its place. */
		if (entry->pending && entry->request != NULL && *entry->request != NULL)
			net_request_urge(*entry->request);
		entry->used = 1;
		return entry;
	}

	/* No preload is left for the location. */
	return NULL;
}

/*
 * Ends a script's wait for what the view fetched ahead as its own fetch
 * ends: its source decoded (or the script prepared from it taken, or begun
 * now) and its URL the one after the redirects, or why it failed.  It is
 * ready, or will be once it is prepared.  Returns 0, or ENOMEM (the entry then
 * has no source).
 */
static int
script_take_ahead(
	struct page_script *entry,
	struct page_prefetched *ahead)
{
	int refused;
	int error;

	/* One that came is judged by the URL its redirects reached. */
	error = 0;
	refused = 0;
	if (ahead->error == 0 && page_status_ok(ahead->status))
		error = script_judge_redirect(entry, ahead->final_url, &refused);

	/* A fetch that ended badly, or that the policies refuse, is a script that fails to load. */
	if (refused) {
		entry->failed = 1;
		entry->fail_error = EPERM;
	} else if (error != 0) {
		/* No memory to judge it: the failure is the caller's. */
	} else if (ahead->error != 0 || !page_status_ok(ahead->status)) {
		entry->failed = 1;
		entry->fail_error = ahead->error != 0 ? ahead->error : EINVAL;
	} else if (entry->cors != PAGE_CORS_NONE &&
	    script_cors_check(entry->page, entry->cors, ahead->cors_origin, ahead->final_url != NULL ? ahead->final_url : entry->location,
	    ahead->origin_changes, ahead->origin_tainted, (const char *)ahead->headers.data, ahead->headers.length) != 0) {
		entry->failed = 1;
		entry->fail_error = EACCES;
	} else if (page_nosniff_judge(script_entry_window(entry), NET_FETCH_SCRIPT, ahead->final_url != NULL ? ahead->final_url : entry->location,
	    wb_buffer_string(&ahead->mime), ahead->mime.length, (const char *)ahead->headers.data, ahead->headers.length) ||
	    page_script_mime_blocked(wb_buffer_string(&ahead->mime), ahead->mime.length)) {
		entry->failed = 1;
		entry->fail_error = EACCES;
	} else {
		/* The bytes have to be what the element's integrity asks for. */
		error = page_script_integrity(entry->page, entry->document->view, entry->integrity, entry->cors,
		    ahead->final_url != NULL ? ahead->final_url : entry->location, ahead->origin_changes, ahead->bytes.data, ahead->bytes.length);
		if (error == EACCES) {
			entry->failed = 1;
			entry->fail_error = EACCES;
			error = 0;
		} else if (error == 0) {
			error = script_take_bytes(entry, ahead);
		}
	}

	/* One without its URL fails now; one still being prepared is ready when that is done (page_scripts_prepared). */
	if (error != 0)
		script_preparing_end(entry);
	if (!entry->preparing)
		entry->ready = 1;
	return error;
}

/*
 * Takes the bytes of a fetch ahead that was accepted: the script prepared from
 * them or their text, and the URL after the redirects.  Returns 0, or ENOMEM.
 */
static int
script_take_bytes(
	struct page_script *entry,
	struct page_prefetched *ahead)
{
	char *location_final;
	int begun;
	int done;
	int error;

	/* The script prepared from the bytes, or one begun from them now, else their text. */
	error = 0;
	entry->prepared = script_prefetched_prepared(ahead, entry->element);
	if (entry->prepared != NULL) {
		/* A small one no thread took yet is prepared where it runs, as one that comes now would be. */
		done = js_prepare_done(entry->prepared);
		if (!done && ahead->bytes.length < SCRIPT_PREPARE_BUSY_MIN)
			done = js_prepare_queued(entry->prepared);
		if (!done)
			script_preparing_begin(entry);
	} else {
		begun = script_prepare_entry(entry, ahead->bytes.data, ahead->bytes.length, wb_buffer_string(&ahead->mime), ahead->mime.length);
		if (!begun)
			error = script_decode(entry, ahead->bytes.data, ahead->bytes.length, wb_buffer_string(&ahead->mime), ahead->mime.length);
	}

	/* The script is of the URL its redirects reached. */
	entry->origin_changes = ahead->origin_changes;
	if (error == 0 && ahead->final_url != NULL) {
		location_final = strdup(ahead->final_url);
		if (location_final == NULL) {
			error = ENOMEM;
		} else {
			free(entry->location);
			entry->location = location_final;
		}
	}
	return error;
}

/*
 * Begins to prepare a script that came on a parse thread, when it is not a
 * small one: it is ready to run once that is done (page_scripts_prepared),
 * and until then nothing waits for the parse on the page's thread.  Returns 1
 * when it began, or 0 when the script is to be decoded, and parsed where it
 * runs.
 */
static int
script_prepare_entry(
	struct page_script *entry,
	const unsigned char *bytes,
	size_t length,
	const char *mime,
	size_t mime_length)
{
	int encoding;
	int is_free;
	int error;

	/* A small one is parsed sooner than another thread could tell of it. */
	if (length < SCRIPT_PREPARE_MIN)
		return 0;

	/* So is a larger one while the threads are all busy, up to a size that would hold the page up. */
	is_free = js_prepare_thread_free();
	if (!is_free && length < SCRIPT_PREPARE_BUSY_MIN)
		return 0;

	/* Its element, and so its encoding, is known. */
	encoding = script_encoding(entry->element, entry->element->node.document, mime, mime_length);
	error = script_prepare_bytes(entry->page, bytes, length, encoding, &entry->prepared);
	if (error != 0)
		return 0;

	/* Succeeded: the script waits for its preparation. */
	script_preparing_begin(entry);
	return 1;
}

/*
 * A script that came waits to be prepared (entry->prepared): before the ones
 * the page only prepares ahead, for it runs, and the window's load goes on,
 * once that is done.
 */
static void
script_preparing_begin(
	struct page_script *entry)
{
	/* One more that waits. */
	entry->preparing = 1;
	entry->page->scripts_preparing++;

	/* The next to be prepared. */
	js_prepare_hurry(entry->prepared);
}

/* A script no longer waits to be prepared: that is done, or the script is given up. */
static void
script_preparing_end(
	struct page_script *entry)
{
	/* It did not wait. */
	if (!entry->preparing)
		return;

	/* One fewer that does. */
	entry->preparing = 0;
	entry->page->scripts_preparing--;
}

/*
 * Ends the wait of a script for a preload that has ended: the preload's bytes
 * are given up once read (a script reads a preload once), and a script that
 * could not read them fails to load.  A preload that ended badly (or was let
 * go) is not read: the script fetches itself, as one that finds such a
 * preload already ended does (page_preload_take).
 */
static void
script_waiter_go(
	struct page_script *waiter,
	struct page_prefetched *entry)
{
	struct page *page;
	int error;

	/* The script no longer waits. */
	waiter->waiting_on = NULL;
	page = waiter->page;

	/* One that ended badly: the script's own fetch, or its failure when that cannot start. */
	if (entry->error != 0 || !page_status_ok(entry->status)) {
		wb_buffer_release(&entry->bytes);
		error = entry->error != 0 ? entry->error : EINVAL;
		if (page->loader != NULL && net_loader_takes(waiter->location))
			error = script_fetch_remote(page, page->window, waiter);
		if (error != 0) {
			waiter->failed = 1;
			waiter->fail_error = error;
			waiter->ready = 1;
		}
		return;
	}

	/* One that came: read, then given up. */
	error = script_take_ahead(waiter, entry);
	wb_buffer_release(&entry->bytes);
	if (error != 0) {
		waiter->failed = 1;
		waiter->fail_error = error;
	}
}

/*
 * Starts the fetch of an external script from the network with the page's
 * loader: the document of the script's window is its referrer, and its
 * element may name the referrer policy.  A crossorigin script (its entry's
 * CORS mode) says who asks, and keeps that origin to judge the response by.
 * Returns 0 or an errno value.
 */
static int
script_fetch_remote(
	struct page *page,
	struct bind_window *window,
	struct page_script *entry)
{
	struct wb_buffer referrer;
	struct wb_buffer origin;
	struct wb_buffer header;
	struct net_send send;
	char *cors_origin;
	int policy;
	int error;

	/* The referrer (the buffer holds its URL while the request is made), and the element's policy. */
	wb_buffer_init(&referrer);
	wb_buffer_init(&origin);
	wb_buffer_init(&header);
	memset(&send, 0, sizeof(send));
	error = page_referrer_send(page, window, &referrer, &send);
	policy = bind_element_referrer_policy(entry->element);
	if (policy != 0)
		send.referrer_policy = policy;

	/* A crossorigin script's request says who asks, and its response is judged against that origin when it arrives. */
	if (error == 0 && entry->cors != PAGE_CORS_NONE) {
		error = script_cors_send(page, window, entry->cors, entry->location, &origin, &header, &send);
		if (error == 0) {
			cors_origin = strdup(wb_buffer_string(&origin));
			if (cors_origin == NULL) {
				error = ENOMEM;
			} else {
				free(entry->cors_origin);
				entry->cors_origin = cors_origin;
			}
		}
	}

	/* A redirect its window's policies do not allow is not followed. */
	if (entry->rules != NULL) {
		send.hop_check = bind_csp_hop_refused;
		send.hop_rules = entry->rules;
	}

	/* The request, whose end the script hears. */
	if (error == 0)
		error = net_loader_client_send(page_client(page), entry->location, NET_FETCH_SCRIPT, &send, script_arrived, entry, &entry->request);
	wb_buffer_release(&referrer);
	wb_buffer_release(&origin);
	wb_buffer_release(&header);
	return error;
}

/*
 * Makes an entry for an external dynamic script (or a parser-inserted async one, or one a script-written document's
 * parser waits for) and starts or performs its fetch.
 */
static int
script_prepare_external(
	struct page *page,
	struct bind_window *window,
	struct dom_element *script,
	const struct vm_string *src,
	int kind,
	struct page_script **made)
{
	struct page_prefetched *ahead;
	struct page_prefetched *taken;
	struct page_script *entry;
	struct wb_buffer href;
	struct wb_buffer location;
	struct wb_buffer bytes;
	struct wb_buffer final;
	struct wb_buffer content_type;
	struct wb_buffer origin;
	struct wb_buffer rules;
	struct page_script *last;
	struct net_url base;
	struct net_url parsed;
	char *location_final;
	int64_t begun;
	int remote;
	int blank;
	int unresolved;
	int allowed;
	int trusted;
	int status;
	int cors;
	int refused;
	int judged;
	int error;

	/* A stable entry owns the source and roots its element while pending. */
	entry = calloc(1, sizeof(*entry));
	if (entry == NULL)
		return ENOMEM;
	entry->page = page;
	entry->element = script;
	entry->document = script->node.document;
	entry->ordered = (script->node.flags & DOM_NODE_SCRIPT_ORDERED) != 0 &&
	    dom_attribute_ascii(script, "async") == NULL;
	entry->delays_load = kind == PAGE_SCRIPT_ASYNC;
	entry->blocks_parser = kind == PAGE_SCRIPT_BLOCKING;
	entry->deferred = kind == PAGE_SCRIPT_DEFERRED;
	wb_units_init(&entry->source);
	wb_buffer_init(&href);
	wb_buffer_init(&location);
	wb_buffer_init(&bytes);
	wb_buffer_init(&rules);

	/* Resolves the source before keeping the entry. */
	memset(&base, 0, sizeof(base));
	memset(&parsed, 0, sizeof(parsed));
	/* The integrity asked for is the one the element has now. */
	error = page_integrity_attribute(script, &entry->integrity);
	if (error == 0)
		error = vm_string_to_utf8(src, &href);
	/* A source that names nothing is fetched from nowhere and fails in a later task. */
	blank = error == 0 && page_url_blank(wb_buffer_string(&href));
	if (blank) {
		/* Nothing to resolve. */
	} else if (window == page->window) {
		if (error == 0 && page->base == NULL)
			error = EINVAL;
		if (error == 0)
			error = page_resolve_href(page, wb_buffer_string(&href), &location);
	} else {
		/* A frame's script resolves against its own document's base. */
		if (error == 0)
			error = bind_reflection_base(script->node.document, &base);
		if (error == 0)
			error = net_url_parse(wb_buffer_string(&href), href.length, &base, &parsed);
		if (error == 0)
			error = net_url_serialize(&parsed, 0, &location);
		if (error == 0)
			error = bind_csp_upgrade(window, &location);
	}
	net_url_release(&base);
	net_url_release(&parsed);

	/* A policy may refuse the script's URL: it then fails to load as one that names no URL does. */
	if (error == 0 && !blank) {
		trusted = 0;
		error = script_csp_allowed(window, script, wb_buffer_string(&location), &allowed, &trusted);
		entry->csp_trusted = trusted;
		if (error == 0 && !allowed)
			error = EACCES;
		if (error == 0)
			error = bind_csp_script_rules(window, script, &rules);
		if (error == 0 && rules.length != 0) {
			entry->rules = strdup(wb_buffer_string(&rules));
			if (entry->rules == NULL)
				error = ENOMEM;
		}
	}
	wb_buffer_release(&rules);

	/* A source that is no URL is a script that fails to load: its element hears error, and the parse goes on. */
	unresolved = 0;
	if (error != 0 && error != ENOMEM) {
		entry->fail_error = error;
		unresolved = 1;
		blank = 1;
		error = 0;
	}
	if (error == 0) {
		entry->location = strdup(unresolved ? wb_buffer_string(&href) : blank ? "" : wb_buffer_string(&location));
		if (entry->location == NULL)
			error = ENOMEM;
	}

	/* The table keeps the entry stable, and its element is a root until completion. */
	if (error == 0)
		error = wb_vector_push(&page->scripts, &entry);
	if (error == 0)
		error = vm_heap_add_root(page->heap, (struct vm_cell **)&entry->element);
	if (error == 0)
		entry->rooted = 1;
	if (error == 0)
		error = vm_heap_add_root(page->heap, (struct vm_cell **)&entry->document);
	if (error == 0)
		entry->document_rooted = 1;
	if (error != 0) {
		last = NULL;
		if (page->scripts.count != 0)
			last = *(struct page_script **)wb_vector_at(&page->scripts, page->scripts.count - 1);
		if (last == entry)
			page->scripts.count--;
		wb_buffer_release(&href);
		wb_buffer_release(&location);
		wb_buffer_release(&bytes);
		script_release(entry);
		return error;
	}

	/* The table holds it from here on, whatever becomes of its fetch. */
	if (made != NULL)
		*made = entry;

	/* Web URLs use the page's asynchronous loader; local bytes are ready for the next checkpoint. */
	remote = net_loader_takes(entry->location);
	ahead = NULL;
	taken = NULL;

	/* A crossorigin script is fetched as the CORS request it is: only a preload in its mode, asked from its origin, is its response. */
	cors = page_cors_mode(script);
	entry->cors = cors;
	if (kind == PAGE_SCRIPT_ASYNC && !blank && window == page->window && cors == PAGE_CORS_NONE)
		ahead = page_prefetched_find(page, entry->location);
	if (ahead == NULL && !blank && window == page->window) {
		wb_buffer_init(&origin);
		status = cors != PAGE_CORS_NONE ? page_request_origin(page, window, &origin) : 0;
		if (status == 0)
			taken = page_preload_take(page, entry->location, NET_FETCH_SCRIPT, cors, cors != PAGE_CORS_NONE ? wb_buffer_string(&origin) : NULL, 1);
		wb_buffer_release(&origin);
		ahead = taken;
	}
	if (blank && kind == PAGE_SCRIPT_ADDED) {
		/* Its error event is a task of its own, after what the parser or the running script still has to run. */
		entry->failed = 1;
		entry->queued = 1;
		page->scripts_queued++;
	} else if (blank) {
		entry->failed = 1;
		entry->ready = 1;
	} else if (taken != NULL && taken->pending) {
		/* A preload still on its way is waited for, not fetched again: its end lets the script go on. */
		entry->waiting_on = taken;
		taken->waiter = entry;
	} else if (ahead != NULL) {
		/* A script the view fetched ahead ends as its fetch ended, without the network. */
		error = script_take_ahead(entry, ahead);
		if (taken != NULL)
			wb_buffer_release(&taken->bytes);
	} else if (page->loader != NULL && remote) {
		/* The network, with the document of the window the script belongs to as the referrer. */
		error = script_fetch_remote(page, window, entry);
	} else {
		wb_buffer_init(&final);
		wb_buffer_init(&content_type);
		begun = wb_stats_now_us();
		if (cors != PAGE_CORS_NONE && remote)
			error = page_script_fetch_cors_now(page, window, script, cors, entry->location, &bytes, &final, &content_type, &status);
		else if (strncmp(entry->location, "blob:", 5U) == 0)
			error = page_script_fetch_blob(page, window, entry->location, &bytes, &final, &content_type, &status);
		else
			error = page_window_fetch_now(page, window, entry->location, NET_FETCH_SCRIPT, entry->rules, &bytes, &final, &content_type, &status,
			    &entry->origin_changes);

		/* A redirect the policies do not allow is a script they refused; one its response fails still tells of its redirect. */
		if ((error == 0 || error == EPERM || error == EACCES) &&
		    remote &&
		    final.length != 0) {
			judged = bind_csp_script_redirected(window, script, entry->rules, entry->location, wb_buffer_string(&final), &refused);
			if (judged != 0)
				error = judged;
			else if (refused)
				error = EPERM;
		}
		if (error == 0 && remote && window == page->window)
			page_resource_timing_sync(page, "script", entry->location, wb_buffer_string(&final), entry->origin_changes, status, NULL, 0,
			    (const char *)content_type.data, content_type.length, bytes.length, begun,
			    dom_attribute_ascii(script, "async") == NULL && dom_attribute_ascii(script, "defer") == NULL);
		if (error == 0 && !page_status_ok(status))
			error = EINVAL;
		if (error == 0 && page_script_mime_blocked(wb_buffer_string(&content_type), content_type.length))
			error = EACCES;
		if (error == 0)
			error = page_script_integrity(page, window, entry->integrity, cors,
			    final.length != 0 ? wb_buffer_string(&final) : entry->location, entry->origin_changes, bytes.data, bytes.length);
		if (error == 0)
			error = script_decode(entry, bytes.data, bytes.length, wb_buffer_string(&content_type), content_type.length);

		/* The script is of the URL its response came from, after the redirects (none when that is not known). */
		if (error == 0) {
			location_final = strdup(wb_buffer_string(&final));
			if (location_final == NULL) {
				error = ENOMEM;
			} else {
				free(entry->location);
				entry->location = location_final;
			}
		}
		wb_buffer_release(&final);
		wb_buffer_release(&content_type);
		entry->ready = 1;
	}

	/* Fetch failures become an error event; only allocation failure aborts the DOM operation. */
	if (error != 0) {
		entry->failed = 1;
		entry->ready = 1;
		entry->fail_error = error;
		if (error == ENOMEM) {
			wb_buffer_release(&href);
			wb_buffer_release(&location);
			wb_buffer_release(&bytes);
			return error;
		}
	}

	/* The temporary buffers no longer own anything. */
	wb_buffer_release(&href);
	wb_buffer_release(&location);
	wb_buffer_release(&bytes);
	return 0;
}

/* Makes an entry for a module script a DOM operation inserted; its graph runs at the next checkpoint. */
static int
script_prepare_module(
	struct page *page,
	struct bind_window *window,
	struct dom_element *script,
	const struct vm_string *src,
	const struct wb_units *given)
{
	struct page_script *entry;
	int error;

	/* A stable entry roots its element and its document while pending. */
	entry = calloc(1, sizeof(*entry));
	if (entry == NULL)
		return ENOMEM;
	entry->page = page;
	entry->element = script;
	entry->document = script->node.document;
	entry->ordered = (script->node.flags & DOM_NODE_SCRIPT_ORDERED) != 0 &&
	    dom_attribute_ascii(script, "async") == NULL;
	entry->module = src != NULL ? SCRIPT_MODULE_EXTERNAL : SCRIPT_MODULE_INLINE;
	wb_units_init(&entry->source);

	/* The root is saved with the page's modules (an empty src fetches nothing and is an error). */
	error = 0;
	if (src == NULL || src->length != 0)
		error = page_module_prepare(page, window, script, &entry->location, given);

	/* A src that names no URL is an error event, not a run. */
	if (error == 0 && entry->location == NULL)
		entry->failed = 1;
	if (error != 0) {
		script_release(entry);
		return error;
	}

	/* The module runs as a task of its own. */
	error = script_entry_queue(page, entry);
	return error;
}

/* Puts an entry into the page's table, keeping its element and its document.  An entry that cannot be kept is released. */
static int
script_entry_keep(
	struct page *page,
	struct page_script *entry)
{
	struct page_script *last;
	int error;

	error = wb_vector_push(&page->scripts, &entry);
	if (error == 0)
		error = vm_heap_add_root(page->heap, (struct vm_cell **)&entry->element);
	if (error == 0)
		entry->rooted = 1;
	if (error == 0)
		error = vm_heap_add_root(page->heap, (struct vm_cell **)&entry->document);
	if (error == 0)
		entry->document_rooted = 1;
	if (error != 0) {
		last = NULL;
		if (page->scripts.count != 0)
			last = *(struct page_script **)wb_vector_at(&page->scripts, page->scripts.count - 1);
		if (last == entry)
			page->scripts.count--;
		script_release(entry);
		return error;
	}

	/* Succeeded: the table holds it. */
	return 0;
}

/*
 * Keeps an entry and queues it to run in a separate task turn rather than
 * during the current checkpoint.
 */
static int
script_entry_queue(
	struct page *page,
	struct page_script *entry)
{
	int error;

	error = script_entry_keep(page, entry);
	if (error != 0)
		return error;

	/* Succeeded: it waits for its task. */
	entry->queued = 1;
	page->scripts_queued++;
	return 0;
}

/*
 * Prepares an inline classic script that a frame's parser stops at because a
 * sheet before it is on its way: its window's policies judge it now, and its
 * text as it is now runs, where the parser stopped, once the sheets are in.
 * *kept tells whether it waits (the caller then blocks the parser); one the
 * policies refuse never runs.
 */
int
page_script_prepare_inline(
	struct page *page,
	struct bind_window *window,
	struct dom_element *script,
	uint32_t line,
	uint32_t column,
	int *kept)
{
	const struct dom_character_data *data;
	const struct dom_node *child;
	struct page_script *entry;
	int allowed;
	int trusted;
	int error;

	/* A stable entry owns the text and roots its element while it waits; it is ready but for the sheets. */
	*kept = 0;
	entry = calloc(1, sizeof(*entry));
	if (entry == NULL)
		return ENOMEM;
	entry->page = page;
	entry->element = script;
	entry->document = script->node.document;
	entry->blocks_parser = 1;
	entry->inline_text = 1;
	entry->line = line;
	entry->column = column;
	entry->ready = 1;
	wb_units_init(&entry->source);

	/* The text is taken as the script is prepared: what changes its element meanwhile does not change what runs. */
	for (child = script->node.first_child; child != NULL; child = child->next) {
		if (child->type != DOM_TEXT && child->type != DOM_CDATA_SECTION)
			continue;
		data = (const struct dom_character_data *)child;
		error = wb_units_append(&entry->source, data->data.data, data->data.length);
		if (error != 0) {
			script_release(entry);
			return error;
		}
	}

	/* The policies are asked as it is prepared, and a later change of them or of the nonce does not count. */
	allowed = 1;
	trusted = 0;
	error = bind_csp_check_script(window, script, NULL, entry->source.data, entry->source.length, 0, &allowed, &trusted);
	if (error != 0) {
		script_release(entry);
		return error;
	}
	entry->csp_trusted = trusted;

	/* The script is started, so nothing prepares it again; a refused one is given up. */
	script->node.flags |= DOM_NODE_SCRIPT_STARTED;
	if (!allowed) {
		script_release(entry);
		return 0;
	}

	/* The table keeps it. */
	error = script_entry_keep(page, entry);
	if (error != 0)
		return error;
	*kept = 1;
	return 0;
}

/*
 * Prepares a script element that is an import map, whose text is in force at
 * once for the modules of its window that have not resolved yet; a src is not
 * fetched, and the element hears error in a task.  The caller has marked it
 * started.  The text is given, or else read from the children when given is
 * NULL.
 *
 * Returns 0, or an errno value.
 */
int
page_import_map_prepare(
	struct page *page,
	struct bind_window *window,
	struct dom_element *script,
	const struct wb_units *given)
{
	struct page_modules *m;
	struct dom_node *child;
	const struct dom_character_data *data;
	struct wb_units text;
	struct wb_buffer base;
	const struct vm_string *src;
	int allowed;
	int trusted;
	int error;

	/* An external map is not allowed. */
	src = dom_script_source(script);
	if (src != NULL) {
		error = script_import_map_refuse(page, script);
		return error;
	}

	/* Its text, which the window's policies may refuse. */
	wb_units_init(&text);
	wb_buffer_init(&base);
	error = 0;
	if (given != NULL) {
		error = wb_units_append(&text, given->data, given->length);
	} else {
		for (child = script->node.first_child; child != NULL && error == 0; child = child->next) {
			if (child->type != DOM_TEXT && child->type != DOM_CDATA_SECTION)
				continue;
			data = (const struct dom_character_data *)child;
			error = wb_units_append(&text, data->data.data, data->data.length);
		}
	}
	allowed = 1;
	trusted = 0;
	if (error == 0)
		error = bind_csp_check_script(window, script, NULL, text.data, text.length, 0, &allowed, &trusted);

	/* The window's module state takes it, resolved against the document's base URL as it is now. */
	m = NULL;
	if (error == 0 && allowed) {
		error = page_modules_of(page, window, 1, &m);
		if (error == ENOENT) {
			m = NULL;
			error = 0;
		}
	}
	if (error == 0 && m != NULL)
		error = page_modules_base_url(m, &base);
	if (error == 0 && m != NULL)
		error = page_import_map_register(m, window, text.data, text.length, wb_buffer_string(&base));
	wb_buffer_release(&base);
	wb_units_release(&text);
	if (error != 0)
		return error;

	/* Succeeded: the map is in force, or was left out. */
	return 0;
}

/* Queues the error event of an import map named by a src, which fetches nothing. */
static int
script_import_map_refuse(
	struct page *page,
	struct dom_element *script)
{
	struct page_script *entry;
	int error;

	/* A failed module entry hears error and runs nothing. */
	entry = calloc(1, sizeof(*entry));
	if (entry == NULL)
		return ENOMEM;
	entry->page = page;
	entry->element = script;
	entry->document = script->node.document;
	entry->module = SCRIPT_MODULE_EXTERNAL;
	entry->failed = 1;
	wb_units_init(&entry->source);
	error = script_entry_queue(page, entry);
	return error;
}

/* Decodes one external script in the encoding its bytes, its Content-Type, its element and its document give it. */
static int
script_decode(
	struct page_script *entry,
	const unsigned char *bytes,
	size_t length,
	const char *mime,
	size_t mime_length)
{
	int error;

	/* The script engine takes UTF-16 units. */
	error = page_script_decode_text(entry->element, mime, mime_length, bytes, length, &entry->source);
	return error;
}

/*
 * Decodes the bytes of a classic script.
 *
 * The encoding is the first of: a byte order mark, the charset of the
 * Content-Type, the charset attribute of the script element, and the
 * encoding of the element's document (the HTML Standard's "fetch a classic
 * script").  The mark is not part of the text.
 */
int
page_script_decode_text(
	const struct dom_element *element,
	const char *mime,
	size_t mime_length,
	const unsigned char *bytes,
	size_t length,
	struct wb_units *out)
{
	int encoding;
	int used;
	int error;

	/* The encoding; a byte order mark wins over it and is dropped. */
	encoding = script_encoding(element, element->node.document, mime, mime_length);
	error = wb_encoding_decode(encoding, bytes, length, out, &used);
	return error;
}

/*
 * Tells the encoding a classic script's bytes are read in when no byte order
 * mark says it: the charset of the Content-Type, the charset attribute of
 * the script element (NULL while it is not known), the encoding of its
 * document (NULL for none), or UTF-8.
 */
static int
script_encoding(
	const struct dom_element *element,
	const struct dom_document *document,
	const char *mime,
	size_t mime_length)
{
	struct vm_string *label;
	uint16_t token[SCRIPT_LABEL_MAX];
	size_t index;
	int encoding;

	/* The charset of the Content-Type. */
	encoding = wb_encoding_from_content_type(mime, mime_length);

	/* The charset attribute of the element. */
	if (encoding == WB_ENCODING_NONE && element != NULL) {
		label = dom_attribute_ascii(element, "charset");
		if (label != NULL && label->length <= SCRIPT_LABEL_MAX) {
			for (index = 0; index < label->length; index++)
				token[index] = vm_string_at(label, index);
			encoding = wb_encoding_from_label(token, label->length);
		}
	}

	/* The encoding of the document. */
	if (encoding == WB_ENCODING_NONE && document != NULL)
		encoding = document->character_set;

	/* UTF-8 when nothing says. */
	if (encoding == WB_ENCODING_NONE)
		encoding = WB_ENCODING_UTF_8;

	/* Reports the encoding. */
	return encoding;
}

/* Runs every ready external script in insertion order; each runs on the thread of its window's tasks, and the others are woken for theirs. */
static int
script_run_ready(
	struct page *page)
{
	struct page_script *entry;
	struct bind_window *window;
	struct bind_window *waiting;
	struct bind_window *view;
	size_t index;
	void *runner;
	void *own;
	int progress;
	int blocking;
	int error;

	/* A script's checkpoint may recurse while this loop runs. */
	if (page->scripts_running)
		return 0;

	/*
	 * Each ready entry runs once, in the table's insertion order.  One before the entry that runs may become ready
	 * while it does (the nested call above returned at once), so the pass repeats while it ran or dropped any; one
	 * left to another thread is not progress.
	 */
	own = bind_thread_runner();
	page->scripts_running = 1;
	error = 0;
	do {
		progress = 0;
		for (index = 0; index < page->scripts.count && error == 0; index++) {
			entry = *(struct page_script **)wb_vector_at(&page->scripts, index);
			if (entry->done)
				continue;

			/* A frame's deferred one is run by the end of its document's parse; one whose document lost its window goes. */
			if (entry->deferred) {
				view = entry->document->view;
				if (!entry->running && (view == NULL || view->detached)) {
					script_give_up(entry);
					progress = 1;
				}
				continue;
			}
			if (!entry->ready)
				continue;

			/* A parser-inserted async script waits until the parse ends. */
			if (entry->delays_load && entry->page->parser != NULL)
				continue;

			/* A script whose window is gone is dropped without running. */
			window = script_entry_window(entry);
			waiting = NULL;
			if (entry->blocks_parser) {
				waiting = entry->document->view;
				if (waiting != NULL && waiting->detached)
					waiting = NULL;
			}

			/* One its parser waits for runs once that parser is off the stack (the script that wrote it may still run). */
			if (waiting != NULL && waiting->document_parser_depth != 0)
				continue;

			/* The page's own parser waits for it: not while it is still on the stack. */
			if (waiting == page->window && page->parse_running)
				continue;

			/* It waits for the sheets before it (stays ready, and is asked again at the next checkpoint); the page's own parser waited for them already. */
			if (waiting != NULL && !waiting->parser_aborted && !(waiting == page->window && page->parser != NULL)) {
				error = page_sheets_frame_blocking(page, entry->document, &blocking);
				if (error != 0)
					break;
				if (blocking)
					continue;
			}
			if (window == NULL && waiting == NULL) {
				script_complete(entry);
				progress = 1;
				continue;
			}

			/* A script waits for the ordered ones before it in its own document; async entries pass it. */
			if (entry->ordered && script_ordered_waits(page, index, entry->document))
				continue;

			/* Another thread's script is left to it. */
			runner = bind_window_runner(window != NULL ? window : waiting);
			if (runner != own) {
				script_ring(page, runner);
				continue;
			}
			entry->ready = 0;

			/* One whose parse was stopped does not run; one whose element cannot run it lets the parser go on. */
			if (waiting != NULL && waiting->parser_aborted) {
				script_complete(entry);
			} else if (window == NULL) {
				error = script_resume_stream(entry, waiting);
			} else {
				error = script_finish(entry, window);
			}
			progress = 1;
		}
	} while (progress && error == 0);

	/* Later checkpoints may drain entries that arrive afterwards. */
	page->scripts_running = 0;
	return error;
}

/* Promotes the scripts queued for a separate task and runs them. */
static int
script_run_queued(
	struct page *page)
{
	struct page_script *entry;
	size_t count;
	size_t index;
	int found;
	int error;

	/* Nothing to do when no script waits for a task turn. */
	if (page->scripts_queued == 0)
		return 0;

	/* Promotes only entries already queued before this task runs. */
	count = page->scripts.count;
	found = 0;
	for (index = 0; index < count; index++) {
		entry = *(struct page_script **)wb_vector_at(&page->scripts, index);
		if (entry->done || !entry->queued)
			continue;
		entry->queued = 0;
		if (page->scripts_queued != 0)
			page->scripts_queued--;
		entry->ready = 1;
		found = 1;
	}
	if (!found)
		return 0;

	/* Runs the promoted entries and resumes any load that waited for them. */
	error = script_run_ready(page);
	script_load_resume(page);
	if (error != 0)
		return error;

	/* Succeeded: the queued scripts ran. */
	return 0;
}

/* Judges the URL an external script's redirects reached (NULL: none) by what its fetch was asked of; *refused is 1 when the script must not run.  Returns 0, or ENOMEM. */
static int
script_judge_redirect(
	struct page_script *entry,
	const char *reached,
	int *refused)
{
	struct bind_window *window;
	int error;

	/* The window the script runs in, or the one of the document it was inserted into. */
	window = script_entry_window(entry);
	if (window == NULL)
		window = entry->document->view;

	/* The window's policies say whether the script may be of that URL. */
	error = bind_csp_script_redirected(window, entry->element, entry->rules, entry->location, reached, refused);
	return error;
}

/* Tells the window a script runs in: the one of the document it was inserted into, or NULL when that is gone. */
static struct bind_window *
script_entry_window(
	struct page_script *entry)
{
	struct bind_window *window;

	/* A script moved to another document, or into a template's contents, does not run (the standard's execution check). */
	if (entry->element->node.document != entry->document || script_inert(&entry->element->node))
		return NULL;
	window = entry->document->view;
	if (window == NULL || window->detached)
		return NULL;
	return window;
}

/* Tells whether an ordered script of the document that is not done precedes the entry at index. */
static int
script_ordered_waits(
	struct page *page,
	size_t index,
	const struct dom_document *document)
{
	const struct page_script *earlier;
	size_t at;

	for (at = 0; at < index; at++) {
		earlier = *(struct page_script **)wb_vector_at(&page->scripts, at);
		if (!earlier->done && earlier->ordered && earlier->document == document)
			return 1;
	}
	return 0;
}

/* Wakes a thread (NULL is the page's) to run its tasks, where the embedder gives frames threads. */
static void
script_ring(
	struct page *page,
	void *runner)
{
	if (page->frame_calls != NULL)
		page->frame_calls->ring(page->frame_calls_context, runner);
}

/*
 * Goes on with the loads that waited for a script: the frames' documents
 * first, then the window's.
 */
static void
script_load_resume(
	struct page *page)
{
	/* A frame's document that waited for the script completes now. */
	(void)page_frames_checkpoint(page);

	/* So does the window's load, when nothing else holds it. */
	(void)page_fire_load_resume(page);
}

/* Marks an entry done: its roots go and its source is released. */
static void
script_complete(
	struct page_script *entry)
{
	entry->done = 1;
	entry->ready = 0;
	if (entry->page != NULL && entry->element != NULL)
		page_render_block_done(entry->page, entry->element);
	if (entry->queued) {
		entry->queued = 0;
		if (entry->page != NULL && entry->page->scripts_queued != 0)
			entry->page->scripts_queued--;
	}
	if (entry->waiting_on != NULL) {
		/* The preload it waited for is left for a later script of its URL. */
		entry->waiting_on->waiter = NULL;
		entry->waiting_on->used = 0;
		entry->waiting_on = NULL;
	}
	if (entry->rooted)
		vm_heap_remove_root(entry->page->heap, (struct vm_cell **)&entry->element);
	if (entry->document_rooted)
		vm_heap_remove_root(entry->page->heap, (struct vm_cell **)&entry->document);
	entry->rooted = 0;
	entry->document_rooted = 0;
	entry->element = NULL;
	entry->document = NULL;
	wb_units_release(&entry->source);
	script_preparing_end(entry);
	js_prepare_drop(entry->prepared);
	entry->prepared = NULL;
}

/* Gives up a script without running it: its request is cancelled and it is done. */
static void
script_give_up(
	struct page_script *entry)
{
	net_request_cancel(entry->request);
	entry->request = NULL;
	script_complete(entry);
}

/*
 * Gives up a script that a script-written document's parser waits for, without
 * running it: the parser of the window goes on past it.
 */
static int
script_resume_stream(
	struct page_script *entry,
	struct bind_window *window)
{
	int error;

	/* The parser parses on as it would after the script. */
	bind_stream_script_begin(window);
	error = bind_stream_script_end(window);

	/* The script's roots held the realm until here. */
	script_complete(entry);
	return error;
}

/*
 * Runs the inline script a frame's parser waited for, where the parser
 * stopped, as one run at once is.
 */
static int
script_finish_inline(
	struct page_script *entry,
	struct bind_window *window)
{
	struct bind_script_scope scope;
	struct vm_cover cover;
	vm_value kept_realm;
	size_t mark;
	int status;
	int error;

	/* Keeps a managed child realm alive across the script's run. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &kept_realm);
	if (window->realm->managed)
		vm_keep(&kept_realm, window->realm);

	/* The parser is at the script again. */
	bind_stream_script_begin(window);
	error = bind_window_enter_script(window, entry->element, &scope);
	if (error == 0) {
		cover = vm_cover_task_begin(window->realm->heap);
		error = bind_run_script_at_covered(cover, window, entry->source.data, entry->source.length, "(document stream)", 1, entry->csp_trusted, entry->line, entry->column);
		vm_cover_task_end(window->realm->heap, cover);
		bind_window_leave_script(window, &scope);
	}

	/* The parser goes on after it, however the script ended. */
	status = bind_stream_script_end(window);
	if (error == 0)
		error = status;

	/* Completion releases the text and the roots. */
	vm_pin_leave(window->realm->heap, mark);
	script_complete(entry);
	return error;
}

/* Runs a fetched script in its window, fires load or error, and lets its element be collected. */
static int
script_finish(
	struct page_script *entry,
	struct bind_window *window)
{
	struct wb_buffer url;
	struct bind_script_scope scope;
	struct vm_cover cover;
	vm_value kept_realm;
	const char *event_type;
	size_t mark;
	unsigned opens;
	int canceled;
	int waited;
	int reopened;
	int status;
	int error;

	/* A module's graph runs with no current script, and an external one hears load or error. */
	error = 0;
	if (entry->module != 0 && !entry->failed) {
		error = bind_window_enter_script(window, NULL, &scope);
		if (error == 0) {
			error = page_module_run(entry->page, window, entry->location,
			    entry->module == SCRIPT_MODULE_EXTERNAL ? entry->element : NULL);
			bind_window_leave_script(window, &scope);
		}
		script_complete(entry);
		return error;
	}

	/* An inline module a policy refused is given up quietly: only a script with a src hears error. */
	if (entry->module == SCRIPT_MODULE_INLINE && entry->failed) {
		script_complete(entry);
		return 0;
	}

	/* An inline script its parser waited for has no element event. */
	if (entry->inline_text) {
		error = script_finish_inline(entry, window);
		return error;
	}

	/* Keeps a managed child realm alive across the script and its load/error event. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &kept_realm);
	if (window->realm->managed)
		vm_keep(&kept_realm, window->realm);

	/* A script its parser waits for runs, and its element hears it, where the parser stopped. */
	waited = entry->blocks_parser;
	if (waited)
		bind_stream_script_begin(window);

	/* Successful bytes run, as the script of the URL they came from; a fetch failure skips execution. */
	opens = window->stream_opens;
	if (!entry->failed) {
		wb_buffer_init(&url);
		error = script_location_url(entry->location, &url);
		if (error == 0) {
			/* document.write is ignored while a file's script runs after the parse. */
			if (!waited) {
				entry->page->ignore_writes++;
				window->ignore_writes++;
			}
			error = bind_window_enter_script(window, entry->element, &scope);
			if (error == 0) {
				/* What was prepared from its bytes, else its source. */
				cover = vm_cover_task_begin(window->realm->heap);
				if (entry->prepared != NULL)
					error = bind_run_script_prepared_covered(cover, window, entry->prepared, wb_buffer_string(&url), entry->csp_trusted,
					    page_script_disclosure(entry->cors, entry->location, entry->origin_changes));
				else
					error = bind_run_script_external_covered(cover, window, entry->source.data, entry->source.length, wb_buffer_string(&url), entry->csp_trusted,
					    page_script_disclosure(entry->cors, entry->location, entry->origin_changes));
				vm_cover_task_end(window->realm->heap, cover);
				bind_window_leave_script(window, &scope);
			}
			if (!waited) {
				window->ignore_writes--;
				entry->page->ignore_writes--;
			}
		}
		wb_buffer_release(&url);
	} else if (entry->module == 0 && entry->fail_error != ECANCELED) {
		/* The console says which script could not load, and why (not one a stop cancelled). */
		wb_buffer_init(&url);
		if (wb_buffer_printf(&url, "Failed to load the script %s: %s", entry->location, wb_os_error_text(entry->fail_error != 0 ? entry->fail_error : EINVAL)) == 0)
			bind_console(window, BIND_CONSOLE_ERROR, wb_buffer_string(&url));
		wb_buffer_release(&url);
	}
	event_type = "load";
	if (entry->failed)
		event_type = "error";

	/* A script that took its own frame away has no window to hear it, and a deferred one that opened its document no listener. */
	reopened = entry->deferred && window->stream_opens != opens;
	if (error == 0 && !window->detached && !reopened) {
		cover = vm_cover_task_begin(window->realm->heap);
		error = bind_fire_event_covered(cover, window, &entry->element->node, event_type, 0, &canceled);
		vm_cover_task_end(window->realm->heap, cover);
	}

	/* The parser goes on after it, however the script ended. */
	if (waited) {
		status = bind_stream_script_end(window);
		if (error == 0)
			error = status;
	}

	/* Completion releases the source and the roots. */
	vm_pin_leave(window->realm->heap, mark);
	script_complete(entry);
	return error;
}

/* The asynchronous loader completed an external script. */
static void
script_arrived(
	void *context,
	struct net_request *request)
{
	const struct net_response *response;
	struct page_script *entry;
	struct page *page;
	const char *reached;
	char *location;
	int refused;
	int sniffed;
	int judged;
	int begun;
	int error;

	/* The request ended and its response is valid for this callback. */
	entry = context;
	entry->request = NULL;
	error = net_request_error(request);
	response = net_request_response(request);

	/* A script of the page's own document is a resource of it; one the parser waits for blocks rendering. */
	if (script_entry_window(entry) == entry->page->window)
		page_resource_timing_request(entry->page, "script", entry->location, 0, request,
		    !entry->delays_load && dom_attribute_ascii(entry->element, "async") == NULL && dom_attribute_ascii(entry->element, "defer") == NULL);
	if (error == 0 && !page_status_ok(response->status))
		error = EINVAL;

	/* The URL its redirects reached, or were refused at, is judged by the window's policies. */
	reached = net_request_stopped(request);
	if (reached == NULL && error == 0 && response->url.length != 0)
		reached = wb_buffer_string(&response->url);
	judged = script_judge_redirect(entry, reached, &refused);
	if (judged != 0)
		error = judged;
	else if (refused)
		error = EPERM;

	/* The way there tells whether the script's errors may be told of. */
	if (error == 0)
		entry->origin_changes = response->origin_changes;

	/* A crossorigin script is read only when its response lets its origin read it. */
	if (error == 0 && entry->cors != PAGE_CORS_NONE)
		error = script_cors_check(entry->page, entry->cors, entry->cors_origin, response->url.length != 0 ? wb_buffer_string(&response->url) : entry->location,
		    response->origin_changes, response->origin_tainted, (const char *)response->headers.data, response->headers.length);

	/* A response that forbids sniffing its type runs only as a JavaScript one, and blocked MIME types never run. */
	if (error == 0) {
		sniffed = page_nosniff_judge(script_entry_window(entry), NET_FETCH_SCRIPT, response->url.length != 0 ? wb_buffer_string(&response->url) : entry->location,
		    wb_buffer_string(&response->content_type), response->content_type.length, (const char *)response->headers.data, response->headers.length) ||
		    page_script_mime_blocked(wb_buffer_string(&response->content_type), response->content_type.length);
		if (sniffed)
			error = EACCES;
	}

	/* The bytes have to be what the element's integrity asks for. */
	if (error == 0)
		error = page_script_integrity(entry->page, entry->document->view, entry->integrity, entry->cors,
		    response->url.length != 0 ? wb_buffer_string(&response->url) : entry->location, response->origin_changes,
		    response->body.data, response->body.length);
	if (error == 0) {
		location = strdup(wb_buffer_string(&response->url));
		if (location == NULL) {
			error = ENOMEM;
		} else {
			free(entry->location);
			entry->location = location;
		}
	}

	/* A script large enough is prepared on a parse thread, and runs in a later task, once that is done. */
	if (error == 0) {
		begun = script_prepare_entry(entry, response->body.data, response->body.length, wb_buffer_string(&response->content_type), response->content_type.length);
		if (begun)
			return;
	}

	/* Decodes any other successful response, or records a load failure. */
	if (error == 0)
		error = script_decode(entry, response->body.data, response->body.length, wb_buffer_string(&response->content_type), response->content_type.length);
	if (error != 0) {
		entry->failed = 1;
		entry->fail_error = error;
	}
	entry->ready = 1;

	/* Loader callbacks are task boundaries; a load held back for the script goes on once it ran. */
	page = entry->page;
	(void)script_run_ready(page);
	script_load_resume(page);
}

/* Runs the scripts that are ready: the parser-inserted async ones that waited for the parse to end. */
int
page_scripts_run_ready(
	struct page *page)
{
	return script_run_ready(page);
}

/*
 * Tells whether a script of the page that came is still to be prepared on a
 * parse thread, or was and the page's thread has not found it done yet
 * (page_scripts_prepared).  One that is ready and waits for something else
 * before it runs, as a script before it, is not counted.
 */
int
page_scripts_preparing(
	const struct page *page)
{
	return page->scripts_preparing != 0;
}

/*
 * Tells whether a script that was being prepared is done, so that the page's
 * next round has it to run (page_scripts_prepared).
 */
int
page_scripts_prepared_ready(
	const struct page *page)
{
	const struct page_script *entry;
	size_t index;
	int done;

	/* None is being prepared, as most often. */
	if (page->scripts_preparing == 0)
		return 0;

	/* Any that is done. */
	for (index = 0; index < page->scripts.count; index++) {
		entry = *(struct page_script *const *)wb_vector_at(&page->scripts, index);
		if (!entry->preparing)
			continue;
		done = js_prepare_done(entry->prepared);
		if (done)
			return 1;
	}

	/* None yet: the parse thread wakes the page's when one is. */
	return 0;
}

/*
 * Runs the scripts that came and whose preparation on a parse thread is done,
 * as their arrival would have run them: a step of the page's rounds.
 */
void
page_scripts_prepared(
	struct page *page)
{
	struct page_script *entry;
	size_t index;
	int found;
	int done;

	/* None is being prepared. */
	if (page->scripts_preparing == 0)
		return;

	/* Each one that is done is ready. */
	found = 0;
	for (index = 0; index < page->scripts.count; index++) {
		entry = *(struct page_script **)wb_vector_at(&page->scripts, index);
		if (!entry->preparing)
			continue;
		done = js_prepare_done(entry->prepared);
		if (!done)
			continue;
		script_preparing_end(entry);
		entry->ready = 1;
		found = 1;
	}
	if (!found)
		return;

	/* They run in their order; a load held back for one of them goes on. */
	(void)script_run_ready(page);
	script_load_resume(page);
}

/*
 * Tells whether a document still waits for one of its external scripts, a
 * module a script added, or a script that the parser of one of its frames'
 * written documents waits for, to run: its window's load waits for them.  Not
 * once the document is complete and its load is not still to come, so that a
 * script added from then on (a load listener, a frame that keeps adding them)
 * holds back nothing.
 */
int
page_scripts_pending(
	const struct page *page,
	const struct dom_document *document)
{
	const struct page_script *entry;
	const struct bind_window *window;
	const struct bind_window *view;
	size_t index;
	int complete;

	/* A document without a window waits for nothing. */
	if (document == NULL)
		return 0;
	window = document->view;
	if (window == NULL)
		return 0;

	/* Neither does one whose load has begun (a written one is complete at its close, and its load is still to come). */
	complete = strcmp(window->ready_state, "complete");
	if (complete == 0 && window->stream_ended == 0)
		return 0;

	/* Any script of it that has not run, and any that the parser of a frame of it waits for. */
	for (index = 0; index < page->scripts.count; index++) {
		entry = *(struct page_script *const *)wb_vector_at(&page->scripts, index);
		if (entry->done)
			continue;
		if (entry->document == document)
			return 1;
		if (!entry->blocks_parser)
			continue;
		view = entry->document->view;
		if (view != NULL && !view->detached && !view->parser_aborted && view->frame != NULL && view->frame->node.document == document)
			return 1;
	}
	return 0;
}

/*
 * Tells whether an external script the page inserted has yet to run: its
 * fetch is under way, or it came and waits for its turn; or whether a
 * preload of a script is still being fetched.  A page put away
 * for the history would run it there, hidden, so such a page is not kept.
 */
int
page_scripts_unfinished(
	const struct page *page)
{
	const struct page_script *entry;
	size_t index;

	for (index = 0; index < page->scripts.count; index++) {
		entry = *(struct page_script *const *)wb_vector_at(&page->scripts, index);
		if (!entry->done)
			return 1;
	}
	for (index = 0; index < page->prefetched.count; index++) {
		if ((*(struct page_prefetched *const *)wb_vector_at(&page->prefetched, index))->pending)
			return 1;
	}

	/* An import() whose module has not run. */
	if (page_modules_importing(page, 0))
		return 1;
	return 0;
}

/* Gives up the parser-inserted async scripts of the page's document that the window's load still waits for. */
void
page_scripts_abort(
	struct page *page)
{
	struct page_script *entry;
	size_t index;

	/* Each one is cancelled and done, so nothing waits for it and none runs. */
	for (index = 0; index < page->scripts.count; index++) {
		entry = *(struct page_script **)wb_vector_at(&page->scripts, index);
		if (!entry->delays_load || entry->done || entry->document != page->document)
			continue;
		script_give_up(entry);
	}

	/* The window's load does not come, so the scripts prepared ahead go here. */
	page_script_jobs_end(page);
}

/*
 * Gives up what waits for the parse of a window's document that a script's open
 * replaces: its deferred scripts and modules that have not run never do, and
 * the script its parser waits for is dropped (its async scripts still run).
 */
int
page_stream_drop(
	struct page *page,
	struct bind_window *window)
{
	struct page_modules *m;
	struct page_script *entry;
	size_t index;
	int error;

	/* A frame with no list has neither. */
	error = page_modules_of(page, window, 0, &m);
	if (error == 0) {
		script_deferred_drop(m);
		page_modules_drop(m);
	} else if (error != ENOENT) {
		return error;
	}

	/* The parser that waited is replaced. */
	for (index = 0; index < page->scripts.count; index++) {
		entry = *(struct page_script **)wb_vector_at(&page->scripts, index);
		if (!entry->blocks_parser || entry->done || entry->document != window->document)
			continue;
		script_give_up(entry);
	}

	/* Succeeded: nothing of the old parse is left to run. */
	return 0;
}

/*
 * Stops what the window's document still does after its parse has no parser
 * (the page's own parse, or a frame's wait for what runs after its parse),
 * drops queued deferred scripts and modules when stopped, and cancels pending
 * fetches of its document's child frames.  Returns 1 when this window's own
 * parse or end was stopped.
 */
static int
script_stop_parser(
	void *context,
	struct bind_window *window)
{
	struct page *page;
	int stopped;

	/* Top-level document: aborts its own parse, drops queued scripts if stopped, and stops child fetches. */
	page = context;
	if (window == page->window) {
		stopped = page_parse_abort(page);
		if (stopped || window->parser_aborted)
			(void)page_stream_drop(page, window);
		page_frames_stop(page, window);
		return stopped;
	}

	/* Child window: stops its frame wait, drops queued deferred scripts and modules if stopped, and stops nested fetches. */
	stopped = page_frame_stop(page, window);
	if (stopped || window->parser_aborted)
		(void)page_stream_drop(page, window);
	page_frames_stop(page, window);
	return stopped;
}

/*
 * Gives up the fetches of the scripts of the window's document for its stop,
 * each of which then hears error in a task of its own.  A module a script
 * added that waits for its task fetches nothing yet, but its fetch is what
 * the stop takes.  The page's own parsed document whose load has not come
 * loses it, and *dropped says so.  A frame's load goes on as it would.
 */
static int
script_stop_loads(
	void *context,
	struct bind_window *window,
	int *dropped)
{
	struct page_script *entry;
	struct page *page;
	size_t index;
	int fetching;
	int interactive;

	/* Each script of the document still on its way. */
	page = context;
	*dropped = 0;
	for (index = 0; index < page->scripts.count; index++) {
		entry = *(struct page_script **)wb_vector_at(&page->scripts, index);
		if (entry->done || entry->document != window->document)
			continue;

		/* One the parse waits for, or runs at its end, is dropped with the parse. */
		if (entry->blocks_parser || entry->deferred)
			continue;

		/* One that came runs as it would have. */
		fetching = entry->request != NULL || entry->waiting_on != NULL;
		if (entry->module == SCRIPT_MODULE_EXTERNAL && entry->queued)
			fetching = 1;
		if (!fetching)
			continue;
		script_cancel_fetch(entry);
	}

	/* The page's own load, when its document is parsed and it has not come: it is not to fire. */
	if (window != page->window || window->load_ended)
		return 0;
	interactive = strcmp(window->ready_state, "interactive");
	if (interactive != 0)
		return 0;
	page->load_stopped = 1;
	page->load_pending = 0;
	*dropped = 1;

	/* The document is shown all the same: its leaving is heard from here on. */
	page->showing = 1;
	return 0;
}

/* Cancels the fetch a script waits for and queues it to hear error in a task of its own. */
static void
script_cancel_fetch(
	struct page_script *entry)
{
	/* The request, or the preload it waited for (left for a later script of its URL). */
	net_request_cancel(entry->request);
	entry->request = NULL;
	if (entry->waiting_on != NULL) {
		entry->waiting_on->waiter = NULL;
		entry->waiting_on->used = 0;
		entry->waiting_on = NULL;
	}

	/* It failed as a cancelled fetch, and waits for its task. */
	entry->failed = 1;
	entry->fail_error = ECANCELED;
	entry->ready = 0;
	if (!entry->queued) {
		entry->queued = 1;
		entry->page->scripts_queued++;
	}
}

/* Releases one dynamic script entry. */
static void
script_release(
	struct page_script *entry)
{
	if (entry == NULL)
		return;
	if (entry->queued) {
		entry->queued = 0;
		if (entry->page != NULL && entry->page->scripts_queued != 0)
			entry->page->scripts_queued--;
	}
	net_request_cancel(entry->request);
	if (entry->waiting_on != NULL) {
		entry->waiting_on->waiter = NULL;
		entry->waiting_on->used = 0;
	}
	if (entry->rooted)
		vm_heap_remove_root(entry->page->heap, (struct vm_cell **)&entry->element);
	if (entry->document_rooted)
		vm_heap_remove_root(entry->page->heap, (struct vm_cell **)&entry->document);
	wb_units_release(&entry->source);
	script_preparing_end(entry);
	js_prepare_drop(entry->prepared);
	free(entry->location);
	free(entry->cors_origin);
	free(entry->rules);
	free(entry->integrity);
	free(entry);
}

/*
 * Tells the scripts the document is parsed: DOMContentLoaded at the
 * document, then load and pageshow at the window.  The window's load waits
 * for the frames the document embeds: it fires when the last of them is
 * done (page_fire_load_resume).
 */
int
page_fire_load(
	struct page *page)
{
	int error;

	/* No script waits for this end. */
	error = page_fire_load_covered(VM_COVER_NONE, page);
	if (error != 0)
		return error;

	/* Succeeded: the load's end ran as far as it could. */
	return 0;
}

/*
 * The cover an event of the load's end is told with: that of the piece of the
 * host's work begun for it, or, under a script, where that piece gets none,
 * the one the caller was given.
 */
static struct vm_cover
page_load_cover(
	struct vm_cover given,
	struct vm_cover task)
{
	/* A piece of work of its own. */
	if (task.segment != 0U)
		return task;

	/* Succeeded: what the caller has, which may be none. */
	return given;
}

/*
 * page_fire_load for a caller that has a cover of its own (vm/gc.h): the end
 * of a script's stream, which runs while the script that closed it waits.
 */
static int
page_fire_load_covered(
	struct vm_cover cover,
	struct page *page)
{
	struct vm_cover task;
	unsigned ends;
	int present;
	int error;

	/*
	 * On the clock, the frames started from here on (by this end or by its listeners' checkpoints) load in a later task,
	 * after the timers next run, as a navigation's document comes after the task that started it: the first rendering
	 * update, due at once, then comes before the window's load they hold.  Frames presented by a drawing thread load
	 * on threads of their own already.
	 */
	page->frames_held = !page->frames_presented;

	/* The document is interactive (an HTML one since its parse ended), and its DOMContentLoaded bubbles to the window. */
	page->end_events = 1;
	ends = page->stream_ends;
	if (!page->load_stopped) {
		/* A stop left the document complete, which it stays. */
		task = vm_cover_task_begin(page->heap);
		error = bind_window_update_ready_state_covered(page_load_cover(cover, task), page->window, "interactive");
		vm_cover_task_end(page->heap, task);
		if (error != 0)
			return error;
	}
	task = vm_cover_task_begin(page->heap);
	error = bind_fire_dom_content_loaded_covered(page_load_cover(cover, task), page->window);
	vm_cover_task_end(page->heap, task);

	/* The time DOMContentLoaded was dispatched, for the view's marks. */
	page->dcl_us = wb_stats_now_us();
	if (error != 0)
		return error;

	/* A script-created parse of the document that ended in its listeners ran the rest of the end. */
	if (page->stream_ends != ends)
		return 0;

	/* The document is parsed and its DOMContentLoaded listeners ran: the URL's fragment is scrolled to. */
	error = bind_scroll_to_url_fragment(page->window, 0, &present);
	if (error != 0)
		return error;
	page->fragment_pending = present;
	page->fragment_y = page_scroll_goal_y(page);

	/* The frames, and with the loader the style sheets, fonts and images the document embeds, start loading now. */
	error = page_frames_checkpoint(page);
	if (error != 0)
		return error;
	if (page->loader != NULL) {
		error = page_load_resources(page);
		if (error != 0)
			return error;
	}

	/* The links whose sheets are in fire before the window's load (one a script's style query styled in waited). */
	task = vm_cover_task_begin(page->heap);
	error = page_sheets_fire_links(page_load_cover(cover, task), page);
	vm_cover_task_end(page->heap, task);
	if (error != 0)
		return error;

	/* The text the document shows asks for its web fonts before the load is decided. */
	script_layout_fonts(page);

	/* window.stop() after the parse took the window's load away. */
	if (page->load_stopped)
		return 0;

	/* A resource still on its way holds the window's load back. */
	if (page_load_waiting(page)) {
		page->load_pending = 1;
		return 0;
	}

	/* Then it is complete, and the window's load fires. */
	error = page_fire_load_events(cover, page);
	if (error != 0)
		return error;

	/* Succeeded: the load events have run. */
	return 0;
}

/*
 * Lays the page out, when its document declared web fonts that no layout
 * has met yet, so that the faces its text wants start loading and hold
 * the window's load back as its other resources do (without a loader they
 * are read in this layout, before the load).  A page that cannot be laid
 * out yet (no size or fonts from its view) leaves them to its first layout.
 */
static void
script_layout_fonts(
	struct page *page)
{
	/* No face waits for a layout to be asked for. */
	if (!page_fonts_unlaid(page))
		return;

	/* The layout a script's geometry query would make. */
	(void)page_layout_current(page);
}

/*
 * Fires the window's load, once the frames a held-back load waited for are done.
 */
int
page_fire_load_resume(
	struct page *page)
{
	struct vm_cover cover;
	int error;

	/* Nothing waits. */
	if (!page->load_pending)
		return 0;

	/* A script left ready and not run (one that came while another ran and failed) runs first; its listeners may fire the load. */
	error = script_run_ready(page);
	if (error != 0)
		return error;
	if (!page->load_pending)
		return 0;

	/* The style sheets that came, styled in: their fonts start loading.  Their links' events (and any a script's style query left) fire before the window's load. */
	error = page_task_update_styles(page);
	if (error == 0) {
		cover = vm_cover_task_begin(page->heap);
		error = page_sheets_fire_links(cover, page);
		vm_cover_task_end(page->heap, cover);
	}
	if (error != 0)
		return error;

	/* A listener that ran for those sheets may have fired the load already; or a resource (a web font their text asks for among them) is still on its way. */
	if (!page->load_pending)
		return 0;
	script_layout_fonts(page);
	if (page_load_waiting(page))
		return 0;

	/* The held-back load fires now. */
	page->load_pending = 0;
	error = page_fire_load_events(VM_COVER_NONE, page);
	if (error != 0)
		return error;

	/* Succeeded: the load events have run. */
	return 0;
}

/*
 * Tells the page, about to be left for next (NULL: none it may know of), of
 * the navigation: pageswap at its window, of session history type 0 push,
 * 1 replace, 2 reload or 3 traverse, telling where it goes only when shared
 * (the same origin, with no other one on the way).  A page without a window
 * hears nothing.  With transition the event gives a view transition of the
 * types of the page's rule, and *live tells whether it is still to be made.
 * Returns 0, ENOMEM or VM_TERMINATED.
 */
int
page_page_swap(
	struct page *page,
	struct page *next,
	int type,
	int shared,
	int transition,
	int *live)
{
	struct vm_string *types[BIND_TRANSITION_TYPES];
	struct bind_window *window;
	size_t count;
	int error;

	/* No window, no listener. */
	*live = 0;
	if (page->window == NULL)
		return 0;
	count = 0;
	if (transition) {
		transition = page_navigation_transition(page, types, BIND_TRANSITION_TYPES, &count);
		if (count > BIND_TRANSITION_TYPES)
			count = BIND_TRANSITION_TYPES;
	}
	window = NULL;
	if (next != NULL)
		window = next->window;

	/* The event. */
	error = bind_fire_page_swap(page->window, window, type, shared, types, count, transition, page->vt_active, live);
	if (error != 0)
		return error;

	/* Succeeded: the page was told. */
	return 0;
}

/* Settles the view transition pageswap gave the page (bind_page_swap_done).  Returns 0, ENOMEM or VM_TERMINATED. */
int
page_page_swap_done(
	struct page *page,
	int failed)
{
	int error;

	/* No window gave none. */
	if (page->window == NULL)
		return 0;
	error = bind_page_swap_done(page->window, failed);
	return error;
}

/*
 * Fires the page's pageshow or pagehide for the pages the view keeps for
 * the history (persisted when it is shown again from them or put in
 * them) or for a page left for good (not persisted), then the microtasks
 * its listeners queued.  A pagehide fires only while the page is showing.
 * A pagehide hides the document (visibilitychange follows it), a pageshow
 * from the kept pages shows it again before the event.  Put in or shown
 * again from the kept pages, the documents of its frames hear it too (all
 * the pagehide or pageshow events first, parents before children, then the
 * visibility changes; on a show the visibility changes come first).
 */
int
page_page_transition(
	struct page *page,
	const char *type,
	int persisted)
{
	struct dom_element *element;
	int not_hide;
	int error;

	/* A page that is put away or left closes its select's picker. */
	not_hide = strcmp(type, "pagehide");
	if (not_hide == 0)
		(void)page_picker_close(page, 0);

	/* A page without a window has no listeners. */
	if (page->window == NULL)
		return 0;

	/* Only a page that is showing is hidden, and it is showing from its pageshow on. */
	if (not_hide == 0) {
		if (!page->showing)
			return 0;
		page->showing = 0;
	} else {
		page->showing = 1;
	}

	/*
	 * A page put in the kept ones hears no release, so its drags end.  What an input method was composing goes into the value:
	 * no input method goes on with it when the page comes back.
	 */
	if (not_hide == 0 && persisted) {
		page_selecting_forget(page);
		element = page_focused_element(page);
		error = page_compose_commit(page, element);
		if (error != 0)
			return error;
	}

	/* A page shown again from the kept pages is visible before its event, and so are its frames' documents. */
	if (not_hide != 0 && persisted) {
		error = bind_window_set_hidden(page->window, 0);
		if (error != 0)
			return error;
		error = bind_window_frames_set_hidden(page->window, 0);
		if (error != 0)
			return error;
	}

	/* The event. */
	error = bind_fire_page_transition(page->window, type, persisted);
	if (error != 0)
		return error;

	/* The microtasks it queued. */
	error = bind_checkpoint(page->window);
	if (error != 0)
		return error;

	/* Back from the kept pages, the document's pagereveal is due again (after its pageshow). */
	if (not_hide != 0 && persisted)
		bind_window_reveal_arm(page->window);

	/* Put in or shown again from the kept pages: the documents of its frames hear it too, each before its own frames'. */
	if (persisted) {
		error = bind_window_frames_page_transition(page->window, not_hide != 0, 1);
		if (error != 0)
			return error;
	}

	/* A page that was hidden has its document hidden, and the microtasks that queued. */
	if (not_hide == 0) {
		error = bind_window_set_hidden(page->window, 1);
		if (error != 0)
			return error;
		error = bind_checkpoint(page->window);
		if (error != 0)
			return error;
		if (persisted) {
			error = bind_window_frames_set_hidden(page->window, 1);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: the event has run. */
	return 0;
}

/*
 * Tells the page whether its view is seen.  Hidden, its document and its
 * frames' are not visible (visibilitychange, then the microtasks it queued),
 * its scripts' timers run less often and no animation frame runs until it is
 * seen again.  The same value again does nothing.  Returns 0, or the first
 * error of firing the events (every window of the page has the new state
 * then, too; the listeners left when a script was stopped do not run).
 */
int
page_set_visible(
	struct page *page,
	int visible)
{
	int background;
	int first;
	int error;

	/* Nothing changes. */
	background = !visible;
	if (page->background == background)
		return 0;
	page->background = background;

	/* A page not seen stops its moving pictures. */
	if (background)
		page_images_still(page);

	/* A page seen again decodes the pictures near its viewport, which one not seen leaves (images.c). */
	page->images_tiers_dirty = 1;

	/* A page without a window has no listeners; its window is made with the state. */
	if (page->window == NULL)
		return 0;

	/* Every window of the page and its frames has the state before any listener runs. */
	bind_window_mark_background(page->window, background);

	/* The document, then the microtasks it queued, then the frames' documents: an error at one does not stop the others. */
	first = bind_window_set_background(page->window, background);
	error = bind_checkpoint(page->window);
	if (first == 0)
		first = error;
	error = bind_window_frames_set_background(page->window, background);
	if (first == 0)
		first = error;
	return first;
}

/*
 * Makes a page whose view is not seen start hidden, without an event: its
 * scripts find it hidden from the first.
 */
void
page_start_hidden(
	struct page *page)
{
	page->background = 1;
	if (page->window != NULL)
		bind_window_start_background(page->window);
}

/*
 * Unloads the page's document as it is left for good, not kept for the
 * history (HTML's unload a document, its salvageable state false):
 * pagehide with persisted false when its page is showing, then unload at
 * the window with the document as its target, each followed by the
 * microtasks its listeners queued; then the documents of its frames the
 * same way, each before its own frames', which are retired.  A navigation
 * its listeners ask for is not taken, as the page goes.
 */
int
page_unload(
	struct page *page)
{
	int canceled;
	int error;

	/* A page without a window has no listeners. */
	if (page->window == NULL)
		return 0;

	/* The document is being left: it is no longer fully active for its scripts. */
	bind_window_set_unloading(page->window);

	/* pagehide, not persisted, when the page is showing. */
	error = page_page_transition(page, "pagehide", 0);
	if (error != 0)
		return error;

	/* unload, with the document as its target as load has. */
	error = bind_fire_event(page->window, NULL, "unload", BIND_EVENT_DOCUMENT, &canceled);
	if (error != 0)
		return error;

	/* The microtasks it queued. */
	error = bind_checkpoint(page->window);
	if (error != 0)
		return error;

	/* Then the documents of its frames, each before its own frames' (they are retired then). */
	error = bind_window_unload_frames(page->window);
	if (error != 0)
		return error;

	/* Succeeded: the document heard that it is left. */
	return 0;
}

/*
 * Closes the page's document as its view goes (HTML's prompt to unload,
 * its answer ignored, then unload a document): beforeunload at the
 * window and at the documents of its frames (page_before_unload), then
 * what page_unload fires, each followed by the microtasks
 * its listeners queued.  A page whose script was stopped hears nothing,
 * and nothing after a listener that was stopped.  Its navigations are
 * refused from the start, and its synchronous requests fail.
 */
int
page_close(
	struct page *page)
{
	int stopped;
	int error;

	/* A page without a window has no listeners; one whose script was stopped runs no more. */
	if (page->window == NULL)
		return 0;
	stopped = bind_window_was_terminated(page->window);
	if (stopped)
		return 0;

	/* The document is being left: no navigation, no synchronous request. */
	page->closing = 1;
	bind_window_set_unloading(page->window);

	/* beforeunload at the document, then at its frames' (those of other agents on their threads); the closing does not ask about a cancel. */
	error = page_before_unload(page);
	stopped = bind_window_was_terminated(page->window);
	if (error != 0 || stopped)
		return error;

	/* pagehide, the hidden state and unload. */
	error = page_unload(page);
	if (error != 0)
		return error;

	/* Succeeded: the document heard that it closes. */
	return 0;
}

/* The document is complete: load, then pageshow, last of the loading's events. */
static int
page_fire_load_events(
	struct vm_cover cover,
	struct page *page)
{
	struct vm_cover task;
	int present;
	int scroll;
	double moved;
	int error;

	/* A reload whose document never reached the old place goes as far toward it as it can, before the load is heard. */
	(void)page_scroll_restore(page, 1);

	/* The fragment is scrolled to again for the layout as it is now, unless the scroll moved since (by a script or the user). */
	if (page->fragment_pending) {
		page->fragment_pending = 0;
		moved = page_scroll_goal_y(page) - page->fragment_y;
		if (moved < 1.0 && moved > -1.0) {
			error = bind_scroll_to_url_fragment(page->window, 1, &present);
			if (error != 0)
				return error;
		}
	}

	/* The text a directive names is marked though nothing is scrolled to: the reader keeps the place, or the history put it back. */
	error = bind_text_target_apply(page->window, 1, &scroll);
	if (error != 0)
		return error;

	/* The document is complete, and the window's load fires. */
	task = vm_cover_task_begin(page->heap);
	error = bind_window_update_ready_state_covered(page_load_cover(cover, task), page->window, "complete");
	vm_cover_task_end(page->heap, task);
	if (error != 0)
		return error;
	task = vm_cover_task_begin(page->heap);
	error = bind_fire_window_load_covered(page_load_cover(cover, task), page->window);
	vm_cover_task_end(page->heap, task);
	bind_window_set_load_ended(page->window);

	/* The scripts prepared ahead that nothing took by now are not likely to be. */
	page_script_jobs_end(page);

	/* The time the window's load was dispatched, for the view's marks. */
	page->load_us = wb_stats_now_us();
	if (error != 0)
		return error;

	/* The document is shown, not from the kept pages: pageshow, and from then on its page is showing. */
	page->showing = 1;
	page->window->in_pageshow = 1;
	task = vm_cover_task_begin(page->heap);
	error = bind_fire_page_transition_covered(page_load_cover(cover, task), page->window, "pageshow", 0);
	vm_cover_task_end(page->heap, task);
	page->window->in_pageshow = 0;
	if (error != 0)
		return error;

	/* The page's icon is fetched once its load is over (one that cannot start only leaves the page without it). */
	(void)page_icon_start(page);

	/* Succeeded: load and pageshow have run. */
	return 0;
}

/*
 * Moves the page's clock to now (milliseconds since the page began) and
 * runs the timers that are due.
 */
int
page_set_time(
	struct page *page,
	double now)
{
	struct vm_cover cover;
	int error;

	/* The clock only moves forward. */
	if (now > page->now)
		page->now = now;
	bind_window_set_time(page->window, page->now);

	/* The spares of the canvases no longer drawn go. */
	canvas_spares_sweep(page->canvas_spares, page->now);
	page_child_tree_settle(page);

	/* The web fonts read while a script ran come before the timers. */
	page_fonts_release_held(page);
	page_fonts_periods(page);

	/* The scripts prepared on a parse thread by now, as if they had come now. */
	page_scripts_prepared(page);

	/* Dynamically inserted module scripts queued for their own task turn. */
	error = script_run_queued(page);
	if (error != 0)
		return error;

	/* The timers due by then, and the steps of a list box's scroll, of a text control's selection and of the page's under a drag. */
	cover = vm_cover_task_begin(page->heap);
	error = bind_run_timers_covered(cover, page->window);
	vm_cover_task_end(page->heap, cover);
	if (error == 0 && page->list_scroll_due != 0.0 && page->list_scroll_due <= page->now)
		error = page_list_box_scroll(page);
	if (error == 0 && page->text_drag.due != 0.0 && page->text_drag.due <= page->now)
		error = page_text_scroll(page);
	if (error == 0 && page->selecting.scroll_due != 0.0 && page->selecting.scroll_due <= page->now)
		error = page_selecting_scroll(page);
	if (error == 0 && page->scroll_shown_due != 0.0 && page->scroll_shown_due <= page->now)
		page_scroll_shown_expire(page);
	if (error == 0 && page->active_due != 0.0 && page->active_due <= page->now)
		page_active_set(page, NULL, 0);
	if (error == 0 && page->bubble.due != 0.0 && page->bubble.due <= page->now)
		page_bubble_close(page);
	if (error != 0)
		return error;

	/* The moving pictures show the frames whose time came and ask for the next. */
	page_images_move(page);

	/* What the layouts left to run a script: the load events of the links they styled in, then document.fonts.ready (before the window's load). */
	cover = vm_cover_task_begin(page->heap);
	error = page_sheets_fire_links(cover, page);
	vm_cover_task_end(page->heap, cover);
	if (error != 0)
		return error;

	/* The sets of the documents whose fonts began to be fetched are told before ready, so loading and loadingdone come first. */
	error = page_fonts_announce(page);
	if (error != 0)
		return error;
	if (page->fonts_ready_due) {
		page->fonts_ready_due = 0;
		error = bind_document_fonts_settle(page->document);
		if (error == 0) {
			cover = vm_cover_task_begin(page->heap);
			error = bind_checkpoint_covered(cover, page->window);
			vm_cover_task_end(page->heap, cover);
		}
		if (error != 0)
			return error;
	}
	error = page_frames_fonts_settle(page);
	if (error != 0)
		return error;

	/* A frame's script that waited for its sheets runs once a response brought them (a sheet's arrival runs none). */
	error = script_run_ready(page);
	if (error != 0)
		return error;

	/* Drain responses only outside loader callbacks, after the ordinary timers (the frames the document's end started among them). */
	page->frames_held = 0;
	error = page_frames_checkpoint(page);
	if (error != 0)
		return error;

	/* Succeeded: no timer is overdue. */
	return 0;
}

/*
 * Moves the page's clock and its frames' to now (milliseconds since the
 * page began) without running a timer: what runs before the timers
 * (an input, a response, a message) reads the time as it is.
 */
void
page_advance_time(
	struct page *page,
	double now)
{
	/* The clock only moves forward. */
	if (now > page->now)
		page->now = now;
	bind_window_advance_time(page->window, page->now);
}

/*
 * Reports how long the caller may wait before page_set_time lets the
 * spare of a canvas no longer drawn go (ms), or -1 when no canvas has one.
 */
int
page_canvas_timeout(
	const struct page *page)
{
	/* The sweep after the next lets a spare not taken since go. */
	if (page->canvas_spares->first == NULL)
		return -1;
	return (int)CANVAS_SPARE_KEEP_MS;
}

/*
 * Reports when the page's next timer is due; zero when it has none.
 */
int
page_next_timer(
	const struct page *page,
	double *due)
{
	double font_due;
	double frame_due;
	int blocked;
	int moving;
	int found;

	/* The window keeps the timers. */
	found = bind_next_timer(page->window, due);

	/* A web font on its way changes what its text shows at the limits of its font-display. */
	if (page_fonts_next_period(page, &font_due) && (!found || font_due < *due)) {
		*due = font_due;
		found = 1;
	}

	/* The next step of a list box's scroll under a drag. */
	if (page->list_scroll_due != 0.0 && (!found || page->list_scroll_due < *due)) {
		*due = page->list_scroll_due;
		found = 1;
	}

	/* The next step of a text control's selection under a drag held outside it. */
	if (page->text_drag.due != 0.0 && (!found || page->text_drag.due < *due)) {
		*due = page->text_drag.due;
		found = 1;
	}

	/* The next step of the scroll of a selection's drag held at an edge. */
	if (page->selecting.scroll_due != 0.0 && (!found || page->selecting.scroll_due < *due)) {
		*due = page->selecting.scroll_due;
		found = 1;
	}

	/* The end of the time a scroller's place stays shown. */
	if (page->scroll_shown_due != 0.0 && (!found || page->scroll_shown_due < *due)) {
		*due = page->scroll_shown_due;
		found = 1;
	}

	/* The end of the time what a tap pressed stays pressed to :active. */
	if (page->active_due != 0.0 && (!found || page->active_due < *due)) {
		*due = page->active_due;
		found = 1;
	}

	/* The end of the time a validation bubble stays. */
	if (page->bubble.due != 0.0 && (!found || page->bubble.due < *due)) {
		*due = page->bubble.due;
		found = 1;
	}

	/* The next frame of a moving picture. */
	moving = page_images_next_frame(page, &frame_due);
	if (moving && (!found || frame_due < *due)) {
		*due = frame_due;
		found = 1;
	}

	/* A rendering held back runs again at the limit of the wait, whatever has not come. */
	blocked = page_render_blocked(page);
	if (blocked && (!found || PAGE_RENDER_WAIT_MS < *due)) {
		*due = PAGE_RENDER_WAIT_MS;
		found = 1;
	}

	/* What a layout or queued module script left for page_set_time is due at once. */
	if (page->link_events.count != 0 || page->sheet_violations.count != 0 || page->fonts_ready_due || page->frame_fonts_due ||
	    page->fonts_held || page->fonts_start_due || page->scripts_queued != 0) {
		if (!found || *due > page->now)
			*due = page->now;
		found = 1;
	}

	/* Whether there is one. */
	return found;
}

/*
 * Reports the page's clock at which a settle of budget milliseconds ends:
 * budget past the time its scripts had read when it was first settled.
 * Its load ran on the monotonic clock, so that time counts the machine's
 * speed; counting from it gives the page the same time to run on a slow
 * machine as on a fast one.
 */
double
page_settle_limit(
	struct page *page,
	double budget)
{
	/* The first settle takes the time the scripts read, before they follow the page's clock. */
	if (!page->settle_based) {
		page->settle_base = bind_window_current_time(page->window);
		if (page->settle_base < page->now)
			page->settle_base = page->now;
		page->settle_based = 1;
	}

	/* The budget past it. */
	return page->settle_base + budget;
}

/*
 * Settles virtual timers and actual pending child resources within explicit bounds.
 * No round of its timers ends early meanwhile: its bound counts whole rounds.
 */
int
page_settle(
	struct page *page,
	double budget)
{
	double limit;
	int error;

	/* Where the budget ends on the page's clock, taken before Date follows it. */
	limit = page_settle_limit(page, budget);

	/* Date follows the page's clock from now on, which leaps to the timers. */
	bind_window_follow_page_clock(page->window);

	/* The rounds, with the early end of a round off. */
	page->settling++;
	error = script_settle_rounds(page, limit);
	page->settling--;

	/* The rounds' result. */
	return error;
}

/* Reports whether the page or any live child frame has a running animation or transition. */
static int
script_motions_running(
	const struct page *page)
{
	const struct bind_window *window;
	int running;

	/* Checks the page's own motions table first. */
	if (page->motions != NULL) {
		running = css_motions_running(page->motions);
		if (running != 0)
			return 1;
	}

	/* Checks each live child frame's motions table as well. */
	for (window = page->windows;
	     window != NULL;
	     window = window->list_next) {
		if (window->detached || window->motions_state == NULL)
			continue;
		running = css_motions_running(window->motions_state->motions);
		if (running != 0)
			return 1;
	}

	/* Succeeded: neither the page nor any child frame has a running motion. */
	return 0;
}

/* Runs the rounds of page_settle. */
static int
script_settle_rounds(
	struct page *page,
	double budget)
{
	double due;
	double wait;
	double elapsed;
	double network_waited;
	double limit;
	double next;
	double timed;
	double counted;
	int rounds;
	int found;
	int frames;
	int images;
	int requests;
	int opening;
	int late;
	int motions_running;
	int error;

	/* Only actual child work slows virtual jumps; ordinary timer-only settling stays fast. */
	network_waited = 0;
	late = 0;
	timed = page->now;
	counted = page->now;
	for (rounds = 0; rounds < SCRIPT_SETTLE_ROUNDS; rounds++) {
		/* The rounds are counted from the clock's last move: a page with many events at each of its times is no loop. */
		if (page->now - counted >= 1.0) {
			counted = page->now;
			rounds = 0;
		}
#if VM_HEAP_NEW
		/* No script and no C code of the round before runs any more, as in the window's rounds. */
		vm_pin_round_end(page->heap);
#endif

		/* Discover newly connected sources and dispatch already copied native response tasks. */
		error = page_frames_checkpoint(page);
		if (error != 0)
			return error;

		/* The images that came by now fire their elements' events. */
		error = page_images_checkpoint(page);
		if (error != 0)
			return error;

		/* The media, found without waiting for a layout and followed as in the window's round: a resource an element waits to choose is chosen now. */
		error = page_load_media(page);
		if (error != 0)
			return error;
		page_media_process(page);
		bind_web_audio_process(page);
		bind_webgl_process(page->heap);
		bind_wasm_process(page);
		bind_webgpu_process(page->heap);

		/*
		 * A document changed since its layout, whose styles may start an animation or a transition, is laid out in
		 * the next frame, as the window's frames lay it out: the clock leaps from timer to timer, so without a frame
		 * of its own what a script set would wait for the next layout a script forces.  One whose last layout had
		 * neither, with no @keyframes rule nor any rule inside @starting-style, is left to the layouts asked for, unless its sheets
		 * changed or came since, a transition or animation is already running, or it has web fonts (only a layout tells which fonts its text wants, to fetch them).  A page whose
		 * frames follow the presents of a drawing thread has its frames already.
		 */
		motions_running = 0;
		if (!page->frames_presented && page->window != NULL && page->css != NULL)
			motions_running = script_motions_running(page);
		if (!page->frames_presented && page->window != NULL && page->css != NULL && page_needs_layout(page) &&
		    (!page->motions_none || motions_running || page->fonts.count != 0 || page->styled_sheets != page->sheets_generation || dom_change_needs_sheets(page->document) ||
		     css_engine_has_keyframes(page->css, NULL, NULL) || css_engine_has_starting(page->css))) {
			error = bind_rendering_request(page->window);
			if (error != 0)
				return error;
		}
		found = page_next_timer(page, &due);

		/*
		 * The paint times are looked for where a frame would come: before a gap of a frame or more, or once in a frame
		 * among the timers.  A timer due at once runs first, as no frame comes between a task and the zero timer it set.
		 */
		if (!page->frames_presented &&
		    (!found || due - page->now >= SCRIPT_FRAME_MS || (page->now - timed >= SCRIPT_FRAME_MS && due - page->now > 1.0))) {
			timed = page->now;
			page_paint_for_timing(page);
			found = page_next_timer(page, &due);
		}

		/* An image, a style sheet, a web font or anything else on its way is waited for within the bound, but does not keep the page unsettled past it. */
		images = script_resources_waiting(page);
		if (late || page->loader == NULL || page->now >= budget || network_waited >= SCRIPT_SETTLE_NETWORK_MS)
			images = 0;

		/* A script's request and a frame's document on their way are waited for past the clock's bound, as the window's clock does. */
		requests = !late && page->loader != NULL && script_requests_waiting(page);
		frames = !late && page->frame_loads.count != 0;

		/*
		 * A media's engine opening its file on its own thread, an audio context computing, a WebGL picture running
		 * on the device, a promise of WebGPU and a WebAssembly module compiling are waited for within the bound too: the
		 * clock's leaps would pass by what takes real time.
		 */
		opening = !late && (page_media_opening(page) || bind_web_audio_busy(page) || bind_webgl_busy(page) || bind_webgpu_busy(page) || bind_wasm_busy(page)) && page->now < budget && network_waited < SCRIPT_SETTLE_NETWORK_MS;

		/* The frames the document's end started load after the timers due now, in a round of their own with no wait. */
		if (page->frames_held && page->frame_loads.count != 0) {
			error = page_set_time(page, page->now);
			if (error != 0)
				return error;
			continue;
		}

		/* Pending real responses need descriptor progress before the virtual clock can leap ahead. */
		if (frames || images || requests || opening) {
			/* Past the bound nothing is waited for any more: the timers run on to the budget, and the page is told not to have settled. */
			limit = SCRIPT_SETTLE_NETWORK_MS;
			if (requests && budget > 0)
				limit += budget;
			if (network_waited >= limit || (page->settle_deadline_ns != 0U && wb_os_monotonic_ns() >= page->settle_deadline_ns)) {
				late = 1;
				continue;
			}

			/* A short wait yields to due timers, including source replacement or cancellation. */
			wait = budget - page->now;
			if (wait > 10 || wait <= 0)
				wait = 10;
			if (found && due <= budget && due - page->now < wait)
				wait = due - page->now;
			if (wait < 0)
				wait = 0;

			/* Without a loader nothing is on its way from the network: what is left waits for a task of the page (a frame's load event among them). */
			if (page->loader == NULL)
				error = script_settle_pause(wait, &elapsed);
			else
				error = script_settle_network(page, wait, &elapsed, 0);
			if (error != 0)
				return error;

			/* Actual monotonic waiting time advances this virtual clock without inventing network completion. */
			network_waited += elapsed;
			next = page->now + elapsed;
			if (next > budget)
				next = budget;
			error = page_set_time(page, next);
			if (error != 0)
				return error;
			continue;
		}

		/* With no pending child response, preserve the original timer-to-timer fast path. */
		if (!found || due > budget) {
			if (late)
				return ETIMEDOUT;
			return 0;
		}
		error = page_set_time(page, due);
		if (error != 0)
			return error;
	}

	/* A request or eligible timer surviving the task bound is an explicit incomplete run. */
	if (page->frame_loads.count != 0)
		return ETIMEDOUT;
	if (page->loader != NULL && script_requests_waiting(page))
		return ETIMEDOUT;
	found = page_next_timer(page, &due);
	if (found && due <= budget)
		return ETIMEDOUT;

	/* Succeeded: no eligible timer or actual pending child work remains. */
	return 0;
}

/*
 * Tells whether something the page's documents embed is on its way or being
 * decoded, or holds the window's load: an image, a style sheet, a font, or
 * any other request of the calling thread's client.
 */
static int
script_resources_waiting(
	const struct page *page)
{
	size_t pending;

	/* What holds the window's load. */
	if (page->load_pending)
		return 1;

	/* An image, a style sheet or a font. */
	if (page_images_waiting(page))
		return 1;
	if (page_images_decoding(page))
		return 1;
	if (page_sheets_pending(page))
		return 1;
	if (page_fonts_fetching(page))
		return 1;
	if (page_fonts_decoding(page))
		return 1;

	/* Any other request (without a loader there is none). */
	if (page->loader == NULL)
		return 0;
	pending = net_loader_client_pending(page_client(page));
	if (pending != 0)
		return 1;

	/* None. */
	return 0;
}

/* Tells whether a request of the page's scripts is on its way: a fetch or XMLHttpRequest, or an inserted script's source. */
static int
script_requests_waiting(
	const struct page *page)
{
	const struct page_script *entry;
	size_t index;

	/* A request of the Fetch API or of an XMLHttpRequest. */
	if (page->fetches.count != 0)
		return 1;

	/* A WebSocket that is not over. */
	if (page->sockets.count != 0)
		return 1;

	/* An inserted script that came and is being prepared. */
	if (page_scripts_preparing(page))
		return 1;

	/* An inserted script whose source is being fetched. */
	for (index = 0; index < page->scripts.count; index++) {
		entry = *(struct page_script *const *)wb_vector_at(&page->scripts, index);
		if (entry->request != NULL)
			return 1;
	}

	/* A module import() asked for that is on its way. */
	if (page_modules_importing(page, 1))
		return 1;

	/* None. */
	return 0;
}

/*
 * Tells whether the document changed since the page was laid out, and with frames_too set, whether the document of a
 * frame changed since then (the page's boxes stay what they are for that change: an iframe's box is not made of its
 * document, but the page is laid out again to show it).
 */
static int
script_needs_layout(
	struct page *page,
	int frames_too,
	int allow_control_only)
{
	uint64_t frames;
	uint32_t generation;
	int pending;

	/* The sizes the SVG documents of objects and embeds give their boxes are current before the generations are compared. */
	page_frame_shapes_sync(page);

	/* A page never laid out needs it. */
	if (!page->laid_out)
		return 1;

	/* A change since the layout, optionally allowing changes caused solely by animation control operations. */
	generation = page_generation(page);
	if (page->laid_out_generation != generation) {
		if (!allow_control_only ||
		    !page->motions_control_clean ||
		    page->motions_control_generation != generation)
			return 1;
	}
	if (page->laid_out_visits != page->visits_generation)
		return 1;

	/* Another viewport, color scheme, screen or full screen: the document is the same, its media queries may not answer the same. */
	if (page->laid_out_environment != page->environment_generation)
		return 1;

	/* A frame's document that changed (a document of no iframe, unchanged since the layout, still has none to walk). */
	if (frames_too && (page->laid_out_iframes != 0 || page->frame_cache.count != 0)) {
		frames = page_frames_generation(page);
		if (page->laid_out_frames != frames)
			return 1;
	}

	/* Styles gathered since the layout (the end of the load gathers them again). */
	if (page->laid_out_gathered != page->gathered)
		return 1;

	/* Images that arrived since the layout. */
	if (page->laid_out_images != page->images_generation)
		return 1;

	/* Elements with content-visibility auto whose content is shown or skipped now. */
	if (page->laid_out_auto != page->auto_generation)
		return 1;

	/* Style sheets that arrived since the styling, once no other is on its way (the page is styled again once for them all). */
	if (page->styled_sheets != page->sheets_generation) {
		pending = page_sheets_pending(page);
		if (!pending)
			return 1;
	}

	/* Web fonts that arrived since the layout. */
	if (page->laid_out_fonts != page->fonts_generation)
		return 1;

	/* A view transition that began, showed or ended. */
	if (page->laid_out_transition != page->transition_generation || page->laid_out_transition_frame != page->transition_frame)
		return 1;

	/* The layout is up to date. */
	return 0;
}

/* Tells whether the page is to be laid out again, for its own document or for that of a frame. */
int
page_needs_layout(
	struct page *page)
{
	return script_needs_layout(page, 1, 0);
}

/* Tells whether the boxes of the page's own document may have changed since the page was laid out (a frame's document aside). */
int
page_needs_layout_boxes(
	struct page *page)
{
	return script_needs_layout(page, 0, 0);
}

/*
 * Tells whether the page needs a layout flush before reading CSS animation state.
 *
 * Returns 0 when the layout is clean or dirty solely because of CSS animation
 * control operations applied since the last clean layout; returns 1 otherwise.
 */
int
page_needs_layout_for_motions(
	struct page *page)
{
	int needed;

	/* Evaluates layout staleness while treating control-only document generations as clean. */
	needed = script_needs_layout(page, 0, 1);

	/* Reports whether a layout flush is required. */
	if (needed != 0)
		return 1;

	/* Succeeded: no layout flush is needed before reading motion state. */
	return 0;
}

/* Writes a console line to the embedder's console, or to standard error. */
static void
script_console(
	void *context,
	int level,
	const char *text,
	size_t length)
{
	struct page *page;

	/* The embedder's console, when it has one. */
	page = context;
	if (page->console != NULL) {
		page->console(page->console_context, level, text, length);
		return;
	}

	/* Otherwise the line goes to standard error. */
	fprintf(stderr, "console: %.*s\n", (int)length, text);
}

/* Passes the time a classic script took to the embedder (the window's host callback; context is the page). */
static void
script_time(
	void *context,
	const char *name,
	int known_inline,
	int64_t microseconds)
{
	struct page *page;

	/* The embedder's function, when it has one. */
	page = context;
	if (page->script_time != NULL)
		page->script_time(page->script_time_context, name, known_inline, microseconds);
}

/* Whether the program opens new windows for this page's requests. */
static int
script_window_opener(
	void *context)
{
	const struct page *page;

	page = context;
	return page->window_opener;
}

/* Whether the page saves files (bind_host.saves_files). */
static int
script_saves_files(
	void *context)
{
	int saves;

	/* A page of an instance with a download folder does. */
	saves = page_downloads(context);
	return saves;
}

/* Whether a PDF is shown in the viewer here (navigator.pdfViewerEnabled). */
static int
script_pdf_viewer(
	void *context)
{
	int shown;

	UNUSED_PARAMETER(context);

	/* The system and the helper decide, the same for every page. */
	shown = page_pdf_available();

	/* Succeeded: the answer is reported. */
	return shown;
}

/* Whether the program can make its window fullscreen for this page's requests. */
static int
script_program_fullscreen(
	void *context)
{
	const struct page *page;

	page = context;
	return page->program_fullscreen;
}

/* The window's calls to the program's authenticators (context is the page): the page's own, or none. */
const struct bind_authenticator_calls page_authenticator_calls = {
	script_authenticator_available,
	script_authenticator_start,
	script_authenticator_cancel
};

/* Whether the program has authenticators for this page. */
static int
script_authenticator_available(
	void *context)
{
	struct page *page;

	page = context;
	return page->authenticator != NULL && page->authenticator->available != NULL &&
	    page->authenticator->available(page->authenticator_context);
}

/* Hands a window's request to the program's authenticators. */
static int
script_authenticator_start(
	void *context,
	struct bind_window *window,
	struct browser_authenticator_request *request)
{
	struct page *page;

	page = context;
	if (page->authenticator == NULL || page->authenticator->start == NULL)
		return ENOTSUP;
	return page->authenticator->start(page->authenticator_context, window, request);
}

/* Tells the program a window's request is over. */
static void
script_authenticator_cancel(
	void *context,
	struct bind_window *window,
	uint64_t id)
{
	struct page *page;

	page = context;
	if (page->authenticator != NULL && page->authenticator->cancel != NULL)
		page->authenticator->cancel(page->authenticator_context, window, id);
}

/*
 * Writes a part of the page's location (a BIND_LOCATION_*; the window's
 * host callback, context is the page): about:blank's for a page without
 * a location.
 */
static int
script_location(
	void *context,
	int part,
	struct wb_buffer *out)
{
	struct net_url url;
	int error;

	/* A part outside the table writes nothing. */
	if (part < 0 || part > BIND_LOCATION_HASH)
		return 0;

	/* The page's URL. */
	error = page_url(context, &url);
	if (error == ENOMEM)
		return error;
	if (error != 0) {
		error = net_url_parse("about:blank", strlen("about:blank"), NULL, &url);
		if (error != 0)
			return error;
	}

	/* The part, as the URL interface writes it. */
	error = net_url_component(&url, script_location_parts[part], out);
	net_url_release(&url);
	if (error != 0)
		return error;

	/* Succeeded: the part is written. */
	return 0;
}

/*
 * Changes this page's URL to another of the same document (a fragment, a
 * history entry a script pushed); the href is resolved against the URL.
 */
static int
script_url_set(
	void *context,
	const char *href,
	size_t length)
{
	struct page *page;
	struct net_url current;
	struct net_url next;
	struct wb_buffer serialized;
	struct wb_buffer before;
	char *copy;
	int local;
	int same;
	int error;

	/* The new URL, resolved against the page's. */
	page = context;
	error = page_url(page, &current);
	if (error != 0)
		return error;
	error = net_url_parse(href, length, &current, &next);
	if (error != 0) {
		net_url_release(&current);
		return error;
	}

	/* A page does not take a URL of another origin, or one it cannot take without loading another document. */
	if (!net_url_rewritable(&current, &next)) {
		net_url_release(&current);
		net_url_release(&next);
		return EACCES;
	}

	/* A page that is not a local file does not become one (its location decides what local files it reads). */
	local = strcmp(current.scheme, "file") == 0;
	if (!local && strcmp(next.scheme, "file") == 0) {
		net_url_release(&current);
		net_url_release(&next);
		return EACCES;
	}

	/* Its text, and the page's when its location is a path. */
	wb_buffer_init(&serialized);
	wb_buffer_init(&before);
	error = net_url_serialize(&next, 0, &serialized);
	if (error == 0 && wb_os_path_is_absolute(page->base))
		error = net_url_serialize(&current, 0, &before);
	net_url_release(&current);
	net_url_release(&next);

	/* A page read from a path keeps the path when its URL stays the same (its location keeps its form). */
	same = error == 0 && before.length != 0 && strcmp(wb_buffer_string(&before), wb_buffer_string(&serialized)) == 0;
	wb_buffer_release(&before);
	if (error != 0 || same) {
		wb_buffer_release(&serialized);
		return error;
	}

	/* The page keeps the text as its URL (the base of before is noted first, for the elements whose URLs were set under it). */
	copy = strdup(wb_buffer_string(&serialized));
	wb_buffer_release(&serialized);
	if (copy == NULL)
		return ENOMEM;
	error = page_base_note(page);
	if (error != 0) {
		free(copy);
		return error;
	}
	free(page->base);
	page->base = copy;
	if (page->document != NULL)
		page->document->url_epoch++;

	/* Succeeded: the page has the new URL. */
	return 0;
}

/*
 * Parses the URL whose cookies a script reads or sets: the given one (a frame's document's), or the page's own when
 * text is NULL.  0, ENOMEM, or another error when there is none (no cookies then).
 */
static int
script_cookie_url(
	struct page *page,
	const char *text,
	size_t length,
	struct net_url *url)
{
	/* The page's own URL. */
	if (text == NULL)
		return page_url(page, url);

	/* The frame's document's. */
	return net_url_parse(text, length, NULL, url);
}

/* Writes the cookies a script may see for a URL (the window's host callback). */
static int
script_cookie_get(
	void *context,
	struct bind_window *window,
	const char *location,
	size_t location_length,
	struct wb_buffer *out)
{
	struct net_url url;
	int error;

	/* A document without a URL has no cookies. */
	error = script_cookie_url(context, location, location_length, &url);
	if (error == ENOMEM)
		return error;
	if (error != 0)
		return 0;

	/* The jar's pairs for the URL. */
	error = net_cookie_string(page_cookies(context), &url, page_cookie_context(context, window, &url), out);
	net_url_release(&url);
	if (error != 0)
		return error;

	/* Succeeded: the cookies are written. */
	return 0;
}

/* Keeps a cookie a script set for a URL (the window's host callback). */
static int
script_cookie_set(
	void *context,
	struct bind_window *window,
	const char *location,
	size_t location_length,
	const char *text,
	size_t length)
{
	struct net_url url;
	int error;

	/* A document without a URL keeps no cookies. */
	error = script_cookie_url(context, location, location_length, &url);
	if (error == ENOMEM)
		return error;
	if (error != 0)
		return 0;

	/* The jar keeps it, unless it would touch an HttpOnly cookie. */
	error = net_cookie_store_script(page_cookies(context), &url, page_cookie_context(context, window, &url), text, length);
	net_url_release(&url);
	if (error != 0)
		return error;

	/* Succeeded: the cookie is kept (or refused). */
	return 0;
}

/* Writes the cookies a script may see for a URL, with their attributes (the window's host callback). */
static int
script_cookie_list(
	void *context,
	struct bind_window *window,
	const char *location,
	size_t location_length,
	struct wb_buffer *out)
{
	struct net_url url;
	int error;

	/* A document without a URL has no cookies. */
	error = script_cookie_url(context, location, location_length, &url);
	if (error == ENOMEM)
		return error;
	if (error != 0)
		return 0;

	/* The jar's cookies for the URL. */
	error = net_cookie_list(page_cookies(context), &url, page_cookie_context(context, window, &url), out);
	net_url_release(&url);
	if (error != 0)
		return error;

	/* Succeeded: the cookies are written. */
	return 0;
}

/* Starts or stops a window's watch of the cookies: the page watches its jar while any of its windows does. */
static int
script_cookie_watch(
	void *context,
	struct bind_window *window,
	int on)
{
	struct page *page;
	int error;

	UNUSED_PARAMETER(window);
	page = context;

	/* One window less, and the page stops with the last. */
	if (!on) {
		if (page->cookie_watchers == 0U)
			return 0;
		page->cookie_watchers--;
		if (page->cookie_watchers == 0U)
			page_cookie_unwatch(page);
		return 0;
	}

	/* The page's first window that watches starts the watch. */
	if (page->cookie_watchers == 0U) {
		page->cookie_watch_jar = page_cookies(page);
		error = net_cookie_watch_add(page->cookie_watch_jar, script_wake, page, &page->cookie_watch);
		if (error != 0)
			return error;
	}

	/* Succeeded: one window more. */
	page->cookie_watchers++;
	return 0;
}

/* Wakes a page's thread (context is the page) from any thread, under a lock: at a change of the cookies or news of an audio context. */
static void
script_wake(
	void *context)
{
	page_wake(context);
}

/* The number of the jar's last change (the window's host callback). */
static uint64_t
script_cookie_changed(
	void *context)
{
	uint64_t changed;

	changed = net_cookie_changed(page_cookies(context));
	return changed;
}

/* Writes the changes of the cookies a script may see for a URL (the window's host callback). */
static int
script_cookie_changes(
	void *context,
	struct bind_window *window,
	const char *location,
	size_t location_length,
	uint64_t *since,
	struct wb_buffer *out)
{
	struct net_url url;
	int error;

	/* A document without a URL has no cookies. */
	error = script_cookie_url(context, location, location_length, &url);
	if (error == ENOMEM)
		return error;
	if (error != 0)
		return 0;

	/* The jar's changes for the URL. */
	error = net_cookie_changes(page_cookies(context), &url, page_cookie_context(context, window, &url), since, out);
	net_url_release(&url);
	if (error != 0)
		return error;

	/* Succeeded: the changes are written. */
	return 0;
}

/* Decides what a script element's type (or language) says it is: a classic script, a module, or neither (a data block). */
static int
script_kind(
	const struct dom_element *script)
{
	const struct vm_string *type;
	const struct vm_string *language;
	size_t start;
	size_t end;
	size_t index;
	uint16_t unit;
	int same;

	/* An SVG script has no language attribute: one written on it says nothing. */
	type = dom_attribute_ascii(script, "type");
	language = NULL;
	if (script->ns != DOM_NS_SVG)
		language = dom_attribute_ascii(script, "language");

	/* An empty type, or no type and no or an empty language, is JavaScript. */
	if ((type != NULL && type->length == 0) ||
	    (type == NULL && (language == NULL || language->length == 0)))
		return SCRIPT_KIND_CLASSIC;

	/* A type is read without the ASCII whitespace around it, in any case. */
	if (type != NULL) {
		start = 0;
		end = type->length;
		while (start < end) {
			unit = vm_string_at(type, start);
			if (unit != 0x09 && unit != 0x0a && unit != 0x0c && unit != 0x0d && unit != 0x20)
				break;
			start++;
		}
		while (end > start) {
			unit = vm_string_at(type, end - 1);
			if (unit != 0x09 && unit != 0x0a && unit != 0x0c && unit != 0x0d && unit != 0x20)
				break;
			end--;
		}
		for (index = 0; script_types[index] != NULL; index++) {
			same = script_range_equal_folded(type, start, end, script_types[index]);
			if (same)
				return SCRIPT_KIND_CLASSIC;
		}
		if (script_range_equal_folded(type, start, end, "module"))
			return SCRIPT_KIND_MODULE;
		if (script->ns != DOM_NS_SVG && script_range_equal_folded(type, start, end, "importmap"))
			return SCRIPT_KIND_IMPORTMAP;
		return SCRIPT_KIND_NONE;
	}

	/* Without a type, the language names a text/ type. */
	for (index = 0; script_types[index] != NULL; index++) {
		if (strncmp(script_types[index], "text/", 5) != 0)
			continue;
		same = script_range_equal_folded(language, 0, language->length, script_types[index] + 5);
		if (same)
			return SCRIPT_KIND_CLASSIC;
	}
	return SCRIPT_KIND_NONE;
}

/*
 * Tells whether a MIME essence is one of the JavaScript types, whatever its case.
 */
int
page_script_mime_javascript(
	const char *essence,
	size_t length)
{
	size_t index;
	int same;

	/* Each of the types a classic script may have. */
	for (index = 0; script_types[index] != NULL; index++) {
		if (strlen(script_types[index]) != length)
			continue;
		same = script_scan_starts((const unsigned char *)essence, length, 0, script_types[index]);
		if (same)
			return 1;
	}

	/* Another type. */
	return 0;
}

/* Tells whether a script asks for the module path. */
int
page_script_module(
	const struct dom_element *script)
{
	return script_kind(script) == SCRIPT_KIND_MODULE;
}

/* Tells whether a script element is an import map. */
int
page_script_importmap(
	const struct dom_element *script)
{
	return script_kind(script) == SCRIPT_KIND_IMPORTMAP;
}

/* Tells whether a script element's type attribute asks for a classic script. */
int
page_script_classic(
	const struct dom_element *script)
{
	return script_kind(script) == SCRIPT_KIND_CLASSIC;
}

/* Finds an element's attribute of no namespace by its ASCII name (*attribute is NULL when it has none). */
static int
script_attribute(
	struct page *page,
	const struct dom_element *element,
	const char *name,
	struct dom_attribute **attribute)
{
	struct vm_string *atom;

	/* The name's atom. */
	*attribute = NULL;
	atom = vm_atom_from_ascii(page->heap, name);
	if (atom == NULL)
		return ENOMEM;

	/* The attribute. */
	*attribute = dom_element_find_attribute(element, DOM_NS_NONE, atom);

	/* Succeeded: the attribute (or none) is found. */
	return 0;
}

/* Asks the window's content security policies whether the external script at a location (a URL, or a local file's path) may load; trusted (optional) tells whether its nonce or 'strict-dynamic' let it in (what it imports is let in too). */
static int
script_csp_allowed(
	struct bind_window *window,
	struct dom_element *script,
	const char *location,
	int *allowed,
	int *trusted)
{
	struct wb_buffer url;
	int error;

	/* A window under no policy lets every script load. */
	*allowed = 1;
	if (trusted != NULL)
		*trusted = 0;
	if (window == NULL || window->csp_count == 0)
		return 0;

	/* The location as the URL the policies' source expressions are matched against. */
	wb_buffer_init(&url);
	error = script_location_url(location, &url);
	if (error == 0)
		error = bind_csp_check_script(window, script, wb_buffer_string(&url), NULL, 0, 0, allowed, trusted);
	wb_buffer_release(&url);
	return error;
}

/* Runs the script file a src names, resolved against the page's file, with the cover given or as a piece of the host's work; a failure goes to the console. */
static int
script_run_file(
	struct vm_cover cover,
	struct page *page,
	struct dom_element *element,
	const struct vm_string *src,
	const char *integrity,
	int *failed)
{
	struct wb_buffer href;
	struct wb_buffer location;
	struct wb_buffer path;
	struct wb_buffer bytes;
	struct wb_buffer mime;
	struct wb_buffer line;
	struct wb_buffer resolved;
	struct wb_buffer rules;
	struct wb_units units;
	struct js_prepared *prepared;
	struct vm_cover task;
	int origin_changes;
	int disclosure;
	int allowed;
	int trusted;
	int blocked;
	int refused;
	int remote;
	int status;
	int error;

	/* The src as UTF-8, and the bytes of the file or data: URL it names; location is the URL they came from. */
	*failed = 0;
	blocked = 0;
	trusted = 0;
	prepared = NULL;
	origin_changes = 0;
	wb_buffer_init(&href);
	wb_buffer_init(&location);
	wb_buffer_init(&path);
	wb_buffer_init(&bytes);
	wb_buffer_init(&mime);
	wb_buffer_init(&line);
	wb_buffer_init(&resolved);
	wb_buffer_init(&rules);
	wb_units_init(&units);
	error = vm_string_to_utf8(src, &href);
	if (error == 0 && page->base == NULL)
		error = EINVAL;

	/* A source that names nothing is not the page's own document. */
	if (error == 0 && page_url_blank(wb_buffer_string(&href)))
		error = EINVAL;

	/* A policy may refuse the script's URL: it is then a script that failed to load, and nothing is fetched. */
	if (error == 0 && page->window->csp_count != 0) {
		status = page_resolve_href(page, wb_buffer_string(&href), &resolved);

		/* A URL that cannot be resolved cannot be checked: the script fails to load. */
		if (status != 0)
			error = status;
		else
			error = script_csp_allowed(page->window, element, wb_buffer_string(&resolved), &allowed, &trusted);
		if (error == 0 && !allowed) {
			*failed = 1;
			blocked = 1;
		}
		if (error == 0 && !blocked)
			error = bind_csp_script_rules(page->window, element, &rules);
	}
	if (error == 0 && !blocked)
		error = script_fetch_file(page, element, wb_buffer_string(&href), integrity, wb_buffer_string(&rules), &bytes, &location, &mime, &prepared,
		    &origin_changes);

	/* A redirect the policies do not allow is a script they refused (only a web one is redirected); one its response fails still tells of its redirect. */
	remote = resolved.length != 0 && net_loader_takes(wb_buffer_string(&resolved));
	if (!blocked &&
	    (error == 0 || error == EPERM || error == EACCES) &&
	    remote &&
	    location.length != 0) {
		status = bind_csp_script_redirected(page->window, element, wb_buffer_string(&rules), wb_buffer_string(&resolved), wb_buffer_string(&location), &refused);
		if (status != 0) {
			error = status;
		} else if (refused) {
			*failed = 1;
			blocked = 1;
			error = 0;
		}
	}

	/*
	 * The script is named by the URL its response came from, after the redirects (an empty name when that is
	 * not known, which no origin matches); a data: URL's name is cut short, as only its start tells what it is.
	 */
	if (error == 0 && !blocked && strncmp(wb_buffer_string(&location), "data:", 5U) == 0 && location.length > SCRIPT_NAME_MAX)
		error = wb_buffer_append(&path, location.data, SCRIPT_NAME_MAX);
	else if (error == 0 && !blocked)
		error = script_location_url(wb_buffer_string(&location), &path);

	/* The bytes as text, in the encoding they, their Content-Type, the element or the document give them, unless the script was prepared from them ahead. */
	if (error == 0 && !blocked && prepared == NULL)
		error = page_script_decode_text(element, wb_buffer_string(&mime), mime.length, bytes.data, bytes.length, &units);

	/* What the page may be told of the script's errors. */
	disclosure = page_script_disclosure(page_cors_mode(element), wb_buffer_string(&location), origin_changes);

	/* The script runs, or the console says why it could not load (failed tells the caller which). */
	if (error == 0 && blocked) {
		/* A script the policy refused has said so already. */
	} else if (error == 0 && prepared != NULL) {
		task = vm_cover_task_begin(page->heap);
		if (task.segment != 0U)
			cover = task;
		error = bind_run_script_prepared_covered(cover, page->window, prepared, wb_buffer_string(&path), trusted, disclosure);
		vm_cover_task_end(page->heap, task);
	} else if (error == 0) {
		task = vm_cover_task_begin(page->heap);
		if (task.segment != 0U)
			cover = task;
		error = bind_run_script_external_covered(cover, page->window, units.data, units.length, wb_buffer_string(&path), trusted, disclosure);
		vm_cover_task_end(page->heap, task);
	} else if (error != ENOMEM) {
		*failed = 1;
		error = wb_buffer_printf(&line, "Failed to load the script %s: %s", wb_buffer_string(&href), wb_os_error_text(error));
		if (error == 0)
			bind_console(page->window, BIND_CONSOLE_ERROR, wb_buffer_string(&line));
	}

	/* Frees the buffers. */
	wb_buffer_release(&href);
	wb_buffer_release(&location);
	wb_buffer_release(&path);
	wb_buffer_release(&bytes);
	wb_buffer_release(&mime);
	wb_buffer_release(&line);
	wb_buffer_release(&resolved);
	wb_buffer_release(&rules);
	wb_units_release(&units);
	js_prepare_drop(prepared);
	if (error != 0 && getenv("BROWSER_STACK") != NULL)
		fprintf(stderr, "script: stopped by error %d (%s)\n", error, wb_os_error_text(error));
	if (error != 0)
		return error;

	/* Succeeded: the script ran, or its failure was reported. */
	return 0;
}

/* Tells whether a range of a string equals lower-case ASCII text, ignoring the case of its ASCII letters. */
static int
script_range_equal_folded(
	const struct vm_string *string,
	size_t start,
	size_t end,
	const char *ascii)
{
	uint16_t unit;
	size_t length;
	size_t index;

	/* The lengths must match. */
	length = strlen(ascii);
	if (end - start != length)
		return 0;

	/* Then every unit, folded. */
	for (index = 0; index < length; index++) {
		unit = vm_string_at(string, start + index);
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit + 0x20U);
		if (unit != (unsigned char)ascii[index])
			return 0;
	}

	/* The same text. */
	return 1;
}

/* Writes the URL of a script from its location: the absolute path of a local file becomes its file: URL, any other location is a URL already. */
static int
script_location_url(
	const char *location,
	struct wb_buffer *out)
{
	int error;

	/* A local file's path. */
	if (location[0] == '/') {
		error = net_url_from_file_path(location, out);
		return error;
	}

	/* Already a URL. */
	error = wb_buffer_append_string(out, location);
	return error;
}

/*
 * Reads a parser-blocking script's bytes: the ones fetched before the document was parsed, or else at once.
 * The URL the response came from after its redirects goes to final_url (left empty when it is not known),
 * and its Content-Type to mime (empty for a local file or a data: URL).  rules are what each redirect of a fetch made
 * now is asked of; a refused one is EPERM, with the URL it was going to in final_url.
 * When the script was prepared ahead from the bytes fetched, it goes to prepared (NULL otherwise), which
 * the caller lets go whatever this returns, and bytes stay empty.  origin_changes gets the redirects that
 * changed origin, of a no-cors response (0 otherwise).
 * A response whose status is not ok is EINVAL, and one whose bytes do not
 * match integrity (NULL: none) is EACCES.
 */
static int
script_fetch_file(
	struct page *page,
	struct dom_element *element,
	const char *href,
	const char *integrity,
	const char *rules,
	struct wb_buffer *bytes,
	struct wb_buffer *final_url,
	struct wb_buffer *mime,
	struct js_prepared **prepared,
	int *origin_changes)
{
	struct page_prefetched *entry;
	struct wb_buffer location;
	struct wb_buffer origin;
	int status;
	int given;
	int cors;
	int refused;
	int error;

	/* The script's location, resolved as the view resolved it when it fetched the scripts ahead, and what was fetched ahead in its mode. */
	*prepared = NULL;
	*origin_changes = 0;
	entry = NULL;
	wb_buffer_init(&location);
	wb_buffer_init(&origin);
	error = page_resolve_href(page, href, &location);
	cors = page_cors_mode(element);
	if (error == 0)
		entry = script_prefetched_find(page, wb_buffer_string(&location), cors);

	/* A CORS one fetched ahead is this script's response only when it was asked from the origin the script's request is made from. */
	if (entry != NULL && cors != PAGE_CORS_NONE) {
		given = 0;
		status = bind_window_request_origin(page->window, &origin, &given);
		if (status == 0 && !given)
			status = page_origin_text(page, &origin);
		if (status == 0 && (entry->cors_origin == NULL || strcmp(entry->cors_origin, wb_buffer_string(&origin)) != 0))
			entry = NULL;
		wb_buffer_release(&origin);
		if (status != 0) {
			wb_buffer_release(&location);
			return status;
		}
	}

	/* An object URL names a Blob the script side holds, not a place to fetch from. */
	if (error == 0 && entry == NULL && strncmp(wb_buffer_string(&location), "blob:", 5U) == 0) {
		error = page_script_fetch_blob(page, page->window, wb_buffer_string(&location), bytes, final_url, mime, &status);
		if (error == 0)
			error = script_fetch_judge(page, integrity, cors, final_url, wb_buffer_string(&location), 0, bytes->data, bytes->length);
		wb_buffer_release(&location);
		return error;
	}

	/* A crossorigin script not fetched ahead is fetched now as the CORS request it is. */
	if (error == 0 && entry == NULL && cors != PAGE_CORS_NONE && net_loader_takes(wb_buffer_string(&location))) {
		error = page_script_fetch_cors_now(page, page->window, element, cors, wb_buffer_string(&location), bytes, final_url, mime, &status);
		if (error == 0 && !page_status_ok(status))
			error = EINVAL;
		if (error == 0)
			error = script_fetch_judge(page, integrity, cors, final_url, wb_buffer_string(&location), 0, bytes->data, bytes->length);
		wb_buffer_release(&location);
		return error;
	}

	/* A script fetched ahead ends as its fetch ended, without the network; a CORS one's ok response is judged as one fetched now is. */
	if (entry != NULL) {
		/* The URL the bytes came from, given for a response that is then refused too, whose redirect is still told of. */
		*origin_changes = entry->origin_changes;
		if (entry->final_url != NULL)
			error = wb_buffer_append_string(final_url, entry->final_url);
		if (error == 0 && entry->error == 0 && page_status_ok(entry->status) && cors != PAGE_CORS_NONE)
			error = script_cors_check(page, cors, entry->cors_origin, entry->final_url != NULL ? entry->final_url : wb_buffer_string(&location),
			    entry->origin_changes, entry->origin_tainted, (const char *)entry->headers.data, entry->headers.length);
		wb_buffer_release(&location);
		if (error != 0)
			return error;
		if (entry->error != 0)
			return entry->error;
		if (!page_status_ok(entry->status))
			return EINVAL;

		/* A response that forbids sniffing its type runs only as a JavaScript one, and blocked MIME types never run. */
		refused = page_nosniff_judge(page->window, NET_FETCH_SCRIPT, entry->final_url != NULL ? entry->final_url : entry->location,
		    wb_buffer_string(&entry->mime), entry->mime.length, (const char *)entry->headers.data, entry->headers.length) ||
		    page_script_mime_blocked(wb_buffer_string(&entry->mime), entry->mime.length);
		if (refused)
			return EACCES;

		/* The bytes are judged here: a script prepared from them gives none back to look at. */
		error = script_fetch_judge(page, integrity, cors, final_url, entry->location, entry->origin_changes, entry->bytes.data, entry->bytes.length);
		if (error != 0)
			return error;

		/* The script prepared from its bytes, or the bytes, copied for the caller, and their Content-Type. */
		*prepared = script_prefetched_prepared(entry, element);
		if (*prepared == NULL) {
			error = wb_buffer_append(bytes, entry->bytes.data, entry->bytes.length);
			if (error != 0)
				return error;
		}
		error = wb_buffer_append(mime, entry->mime.data, entry->mime.length);
		if (error != 0)
			return error;

		/* Succeeded: the bytes fetched ahead. */
		return 0;
	}

	/* Any other (a local file, or one the scan did not find) is read now: a web one through the loader, waited for. */
	error = page_window_fetch_now(page, NULL, href, NET_FETCH_SCRIPT, rules, bytes, final_url, mime, &status, origin_changes);
	if (error == 0 && !page_status_ok(status))
		error = EINVAL;
	if (error == 0 && page_script_mime_blocked(wb_buffer_string(mime), mime->length))
		error = EACCES;
	if (error == 0)
		error = script_fetch_judge(page, integrity, cors, final_url, wb_buffer_string(&location), *origin_changes, bytes->data, bytes->length);
	wb_buffer_release(&location);
	if (error != 0)
		return error;

	/* Succeeded: the bytes are read. */
	return 0;
}

/*
 * Judges what script_fetch_file read by the integrity asked for, as of the URL
 * it came from, or else the one it was asked of.  Returns 0, EACCES or ENOMEM.
 */
static int
script_fetch_judge(
	struct page *page,
	const char *integrity,
	int cors,
	const struct wb_buffer *final_url,
	const char *location,
	int origin_changes,
	const unsigned char *bytes,
	size_t length)
{
	int error;

	error = page_script_integrity(page, page->window, integrity, cors,
	    final_url->length != 0 ? wb_buffer_string(final_url) : location, origin_changes, bytes, length);
	return error;
}

/* Tells whether a script response's MIME type essence is blocked (image, audio, video, or text/csv). */
int
page_script_mime_blocked(
	const char *mime,
	size_t length)
{
	char lower[32];
	size_t start;
	size_t end;
	size_t out;
	unsigned char byte;

	/* Absent or invalid Content-Type has no declared essence to block here. */
	if (mime == NULL || length == 0)
		return 0;
	if (page_mime_essence(mime, length, &start, &end) != 0)
		return 0;

	/* Lowercases up to the prefix needed to match the blocked types. */
	out = 0;
	while (start < end && out + 1U < sizeof(lower)) {
		byte = (unsigned char)mime[start++];
		if (byte >= 'A' && byte <= 'Z')
			byte = (unsigned char)(byte - 'A' + 'a');
		lower[out++] = (char)byte;
	}
	lower[out] = '\0';

	/* Fetch blocks image, audio, video, and text/csv types for script destinations. */
	if (strncmp(lower, "image/", 6U) == 0 ||
	    strncmp(lower, "audio/", 6U) == 0 ||
	    strncmp(lower, "video/", 6U) == 0)
		return 1;
	if (start == end && strcmp(lower, "text/csv") == 0)
		return 1;
	return 0;
}

/*
 * Reads the Blob an object URL (blob:...) names as a script's response: its
 * bytes, its type as the Content-Type, the URL itself and status 200.  The
 * table of the window asking is read first; a frame of the page's origin
 * reads the page's own URLs too.  The bytes are copied now, so a URL revoked
 * after the script asked for it still runs.  Returns 0, ENOENT (revoked,
 * never made, a MediaSource's or another origin's), ENOMEM or EIO.
 */
int
page_script_fetch_blob(
	struct page *page,
	struct bind_window *window,
	const char *url,
	struct wb_buffer *bytes,
	struct wb_buffer *final_url,
	struct wb_buffer *mime,
	int *status)
{
	struct wb_buffer origin;
	struct wb_buffer own;
	int given;
	int differs;
	int opaque;
	int error;

	/* No status until the Blob is read; the window's own table first. */
	*status = 0;
	error = bind_object_url_bytes(window, url, bytes);

	/* The page's object URLs are read only for a frame that is of the page's origin (an about:blank one takes it). */
	if (error == ENOENT && window != page->window) {
		wb_buffer_init(&origin);
		wb_buffer_init(&own);
		given = 0;
		error = bind_window_request_origin(window, &origin, &given);
		if (error == 0 && given) {
			error = page_origin_text(page, &own);
			if (error == 0) {
				opaque = strcmp(wb_buffer_string(&origin), "null");
				differs = strcmp(wb_buffer_string(&origin), wb_buffer_string(&own));
				if (opaque == 0 || differs != 0)
					error = ENOENT;
			}
		}
		wb_buffer_release(&own);
		wb_buffer_release(&origin);
		if (error == 0) {
			window = page->window;
			error = bind_object_url_bytes(window, url, bytes);
		}
	}

	/* The Blob's type, and the URL as the script's own. */
	if (error == 0)
		error = bind_object_url_type(window, url, mime);
	if (error == 0)
		error = wb_buffer_append_string(final_url, url);
	if (error != 0)
		return error;

	/* Succeeded: the Blob answered as a response that is OK. */
	*status = 200;
	return 0;
}

/* Finds the script or sheet fetched ahead without CORS from a location; NULL when there is none. */
struct page_prefetched *
page_prefetched_find(
	const struct page *page,
	const char *location)
{
	return script_prefetched_find(page, location, PAGE_CORS_NONE);
}

/*
 * Finds the script or sheet fetched ahead in a CORS mode (a PAGE_CORS_*) from a
 * location, asked from an origin (its serialization); NULL when there is none.
 */
const struct page_prefetched *
page_prefetched_find_cors(
	const struct page *page,
	const char *location,
	int cors,
	const char *origin)
{
	const struct page_prefetched *entry;

	/* One of another origin's request is not this request's response. */
	entry = script_prefetched_find(page, location, cors);
	if (entry == NULL || entry->cors_origin == NULL || strcmp(entry->cors_origin, origin) != 0)
		return NULL;
	return entry;
}

/* Finds the script or sheet fetched ahead in a CORS mode (a PAGE_CORS_*) from a location; NULL when there is none. */
static struct page_prefetched *
script_prefetched_find(
	const struct page *page,
	const char *location,
	int cors)
{
	struct page_prefetched *entry;
	size_t index;
	int same;

	/* Each script fetched ahead, by its location and mode; one a redirect's rules stopped is not there, so the tag fetches it itself. */
	for (index = 0; index < page->prefetched.count; index++) {
		entry = *(struct page_prefetched **)wb_vector_at(&page->prefetched, index);
		if (entry->preload || entry->cors != cors || entry->error == EPERM)
			continue;
		same = strcmp(entry->location, location);
		if (same == 0)
			return entry;
	}

	/* None was fetched from there. */
	return NULL;
}

/* Tells whether the markup at an offset starts with lower-case ASCII text, ignoring the case of its letters. */
static int
script_scan_starts(
	const unsigned char *bytes,
	size_t length,
	size_t at,
	const char *lower)
{
	size_t index;
	unsigned char c;

	/* Each character of the text against the markup's, in lower case. */
	for (index = 0; lower[index] != '\0'; index++) {
		if (at + index >= length)
			return 0;
		c = bytes[at + index];
		if (c >= 'A' && c <= 'Z')
			c = (unsigned char)(c - 'A' + 'a');
		if (c != (unsigned char)lower[index])
			return 0;
	}

	/* Every character matched. */
	return 1;
}

/*
 * Tells whether the bytes end before it can be told which of the tags or
 * comments the scan reads starts at an offset: a "<" near the end that may
 * yet be one of them.
 */
static int
script_scan_undecided(
	const unsigned char *bytes,
	size_t length,
	size_t at)
{
	static const char *const opens[] = { "<!--", "<noscript", "<template", "</template", "<link", "<meta", "<base", "<script", NULL };
	size_t left;
	size_t need;
	size_t index;
	size_t place;
	unsigned char c;

	/* Only a "<" starts any of them. */
	if (bytes[at] != '<')
		return 0;

	/* Each in turn: a tag needs the character that ends its name too, a comment does not. */
	left = length - at;
	for (index = 0; opens[index] != NULL; index++) {
		need = strlen(opens[index]);
		if (index != 0)
			need++;
		if (left >= need)
			continue;

		/* The bytes that came against the start of its text. */
		for (place = 0; place < left && opens[index][place] != '\0'; place++) {
			c = bytes[at + place];
			if (c >= 'A' && c <= 'Z')
				c = (unsigned char)(c - 'A' + 'a');
			if (c != (unsigned char)opens[index][place])
				break;
		}
		if (place == left || opens[index][place] == '\0')
			return 1;
	}

	/* None can start here. */
	return 0;
}

/*
 * Finds where the text that is not markup starting at body ends (lower starts
 * what ends it), for the tag or comment at at.  Returns 1 with *end (length
 * when final and it does not end), or 0 when it may still end in what comes;
 * the next call then looks from where this one did, not from body again.
 */
static int
script_scan_body(
	struct page_scan *scan,
	const unsigned char *bytes,
	size_t length,
	size_t at,
	size_t body,
	const char *lower,
	int final,
	size_t *end)
{
	size_t from;
	size_t span;

	/* From the body, or from where the last call for this place got to. */
	from = body;
	if (scan->text_at == at && scan->text_from > from)
		from = scan->text_from;
	*end = script_scan_find(bytes, length, from, lower);
	if (*end != length || final)
		return 1;

	/* Not yet: what ends it may start in the last bytes that came. */
	span = strlen(lower) - 1U;
	scan->text_at = at;
	scan->text_from = 0;
	if (length > span)
		scan->text_from = length - span;
	return 0;
}

/* Reports the offset of the first place from an offset where lower-case ASCII text starts (ignoring case); length when it does not. */
static size_t
script_scan_find(
	const unsigned char *bytes,
	size_t length,
	size_t at,
	const char *lower)
{
	int found;

	/* Each place in turn. */
	for (; at < length; at++) {
		found = script_scan_starts(bytes, length, at, lower);
		if (found)
			return at;
	}

	/* The text is not there. */
	return length;
}

/*
 * Reads a start tag's attributes from after its name to past its ">":
 * the values of the first attribute of each of two names (with the
 * character references decoded), and whether each was there.  Returns
 * EINVAL for a tag the document does not close, or ENOMEM.
 */
static int
script_scan_tag(
	const unsigned char *bytes,
	size_t length,
	size_t *at,
	const char *first_name,
	struct wb_buffer *first,
	int *has_first,
	const char *second_name,
	struct wb_buffer *second,
	int *has_second)
{
	size_t place;
	size_t name;
	size_t name_end;
	size_t value;
	size_t value_end;
	unsigned char quote;
	int has_value;
	int is_first;
	int is_second;
	int error;

	/* Neither attribute seen yet. */
	*has_first = 0;
	*has_second = 0;
	place = *at;
	error = 0;

	/* Each attribute up to the ">" that ends the tag. */
	for (;;) {
		/* The spaces and slashes between attributes. */
		while (place < length &&
		       (bytes[place] == ' ' ||
			bytes[place] == '\t' ||
			bytes[place] == '\n' ||
			bytes[place] == '\r' ||
			bytes[place] == '\f' ||
			bytes[place] == '/'))
			place++;

		/* A tag the document does not close. */
		if (place >= length) {
			error = EINVAL;
			break;
		}

		/* The end of the tag. */
		if (bytes[place] == '>') {
			place++;
			break;
		}

		/* The attribute's name, up to a space, "=", "/" or ">". */
		name = place;
		while (place < length &&
		       bytes[place] != ' ' &&
		       bytes[place] != '\t' &&
		       bytes[place] != '\n' &&
		       bytes[place] != '\r' &&
		       bytes[place] != '\f' &&
		       bytes[place] != '=' &&
		       bytes[place] != '/' &&
		       bytes[place] != '>')
			place++;
		name_end = place;

		/* The spaces before a value. */
		while (place < length &&
		       (bytes[place] == ' ' ||
			bytes[place] == '\t' ||
			bytes[place] == '\n' ||
			bytes[place] == '\r' ||
			bytes[place] == '\f'))
			place++;

		/* A value after "=": quoted, or up to a space or ">". */
		has_value = 0;
		value = place;
		value_end = place;
		if (place < length && bytes[place] == '=') {
			place++;

			/* The spaces after the "=". */
			while (place < length &&
			       (bytes[place] == ' ' ||
				bytes[place] == '\t' ||
				bytes[place] == '\n' ||
				bytes[place] == '\r' ||
				bytes[place] == '\f'))
				place++;

			/* A quoted value ends at its quote; another at a space or ">". */
			has_value = 1;
			if (place < length && (bytes[place] == '"' || bytes[place] == '\'')) {
				quote = bytes[place];
				place++;
				value = place;
				while (place < length && bytes[place] != quote)
					place++;
				value_end = place;
				if (place < length)
					place++;
			} else {
				value = place;
				while (place < length &&
				       bytes[place] != ' ' &&
				       bytes[place] != '\t' &&
				       bytes[place] != '\n' &&
				       bytes[place] != '\r' &&
				       bytes[place] != '\f' &&
				       bytes[place] != '>')
					place++;
				value_end = place;
			}
		}

		/* Which attribute it is: the first of each name counts, as in the parser. */
		is_first = 0;
		if (name_end - name == strlen(first_name))
			is_first = script_scan_starts(bytes, name_end, name, first_name);
		is_second = 0;
		if (name_end - name == strlen(second_name))
			is_second = script_scan_starts(bytes, name_end, name, second_name);

		/* The first name's value, its references decoded. */
		if (is_first && !*has_first) {
			*has_first = 1;
			if (has_value)
				error = script_scan_value(bytes, value, value_end, first);
			if (error != 0)
				break;
		}

		/* The second name's value, likewise. */
		if (is_second && !*has_second) {
			*has_second = 1;
			if (has_value)
				error = script_scan_value(bytes, value, value_end, second);
			if (error != 0)
				break;
		}
	}

	/* Reports a tag that could not be read. */
	if (error != 0)
		return error;

	/* Succeeded: the tag is read up to past its ">". */
	*at = place;
	return 0;
}

/* Tells whether a tag's name ends at an offset of the markup (a space, "/" or ">" follows it, not more of a longer name). */
static int
script_scan_tag_end(
	const unsigned char *bytes,
	size_t length,
	size_t at)
{
	/* The end of the markup is no tag. */
	if (at >= length)
		return 0;

	/* The characters that end a tag's name. */
	return bytes[at] == ' ' || bytes[at] == '\t' || bytes[at] == '\n' || bytes[at] == '\r' || bytes[at] == '\f' ||
	    bytes[at] == '/' || bytes[at] == '>';
}

/* Tells whether a link's rel names a style sheet that is not an alternate one (its tokens, ignoring case). */
static int
script_scan_stylesheet(
	const struct wb_buffer *rel)
{
	const unsigned char *text;
	size_t at;
	size_t start;
	int sheet;
	int alternate;

	/* Each token separated by spaces. */
	text = (const unsigned char *)rel->data;
	sheet = 0;
	alternate = 0;
	at = 0;
	while (at < rel->length) {
		while (at < rel->length && (text[at] == ' ' || text[at] == '\t' || text[at] == '\n' || text[at] == '\r' || text[at] == '\f'))
			at++;
		start = at;
		while (at < rel->length && text[at] != ' ' && text[at] != '\t' && text[at] != '\n' && text[at] != '\r' && text[at] != '\f')
			at++;
		if (at - start == 10U && script_scan_starts(text, at, start, "stylesheet"))
			sheet = 1;
		if (at - start == 9U && script_scan_starts(text, at, start, "alternate"))
			alternate = 1;
	}

	/* A style sheet, and not an alternate one. */
	return sheet && !alternate;
}

/* Tells whether a link's rel names a relation (one of its tokens, ignoring case; lower is in lower case). */
static int
script_scan_rel(
	const struct wb_buffer *rel,
	const char *lower)
{
	const unsigned char *text;
	size_t at;
	size_t start;

	/* Each token separated by spaces. */
	text = (const unsigned char *)rel->data;
	at = 0;
	while (at < rel->length) {
		while (at < rel->length && (text[at] == ' ' || text[at] == '\t' || text[at] == '\n' || text[at] == '\r' || text[at] == '\f'))
			at++;
		start = at;
		while (at < rel->length && text[at] != ' ' && text[at] != '\t' && text[at] != '\n' && text[at] != '\r' && text[at] != '\f')
			at++;
		if (at - start == strlen(lower) && script_scan_starts(text, at, start, lower))
			return 1;
	}
	return 0;
}

/* Tells whether a link's media is blank, all or screen (ignoring case and the spaces around it). */
static int
script_scan_media_screen(
	const struct wb_buffer *media)
{
	const unsigned char *text;
	size_t start;
	size_t end;

	/* The value without the spaces around it. */
	text = (const unsigned char *)media->data;
	start = 0;
	end = media->length;
	while (start < end && (text[start] == ' ' || text[start] == '\t' || text[start] == '\n' || text[start] == '\r' || text[start] == '\f'))
		start++;
	while (end > start && (text[end - 1U] == ' ' || text[end - 1U] == '\t' || text[end - 1U] == '\n' || text[end - 1U] == '\r' || text[end - 1U] == '\f'))
		end--;

	/* Blank, or one of the two words that hold on a screen. */
	if (start == end)
		return 1;
	if (end - start == 3U && script_scan_starts(text, end, start, "all"))
		return 1;
	return end - start == 6U && script_scan_starts(text, end, start, "screen");
}

/* Appends an attribute's value with its common character references (&amp; and the like, and numeric ones) decoded. */
static int
script_scan_value(
	const unsigned char *bytes,
	size_t start,
	size_t end,
	struct wb_buffer *out)
{
	unsigned long code;
	unsigned long radix;
	size_t place;
	size_t digits;
	int hexadecimal;
	int error;
	unsigned char c;

	/* Each byte, or each reference. */
	place = start;
	while (place < end) {
		c = bytes[place];

		/* A byte that starts no reference is itself. */
		if (c != '&') {
			error = wb_buffer_append_byte(out, c);
			if (error != 0)
				return error;
			place++;
			continue;
		}

		/* The named references a URL is likely to hold. */
		if (script_scan_starts(bytes, end, place, "&amp;")) {
			error = wb_buffer_append_byte(out, '&');
			place += 5U;
		} else if (script_scan_starts(bytes, end, place, "&quot;")) {
			error = wb_buffer_append_byte(out, '"');
			place += 6U;
		} else if (script_scan_starts(bytes, end, place, "&apos;")) {
			error = wb_buffer_append_byte(out, '\'');
			place += 6U;
		} else if (script_scan_starts(bytes, end, place, "&lt;")) {
			error = wb_buffer_append_byte(out, '<');
			place += 4U;
		} else if (script_scan_starts(bytes, end, place, "&gt;")) {
			error = wb_buffer_append_byte(out, '>');
			place += 4U;
		} else if (script_scan_starts(bytes, end, place, "&#")) {
			/* A numeric reference: decimal, or hexadecimal after "x". */
			place += 2U;
			hexadecimal = 0;
			radix = 10UL;
			if (place < end && (bytes[place] == 'x' || bytes[place] == 'X')) {
				hexadecimal = 1;
				radix = 16UL;
				place++;
			}

			/* Its digits, up to a value no character has. */
			code = 0;
			digits = 0;
			while (place < end && code <= 0x10ffffUL) {
				c = bytes[place];
				if (c >= '0' && c <= '9') {
					code = code * radix + (unsigned long)(c - '0');
				} else if (hexadecimal && c >= 'a' && c <= 'f') {
					code = code * 16UL + (unsigned long)(c - 'a' + 10);
				} else if (hexadecimal && c >= 'A' && c <= 'F') {
					code = code * 16UL + (unsigned long)(c - 'A' + 10);
				} else {
					break;
				}
				place++;
				digits++;
			}

			/* Its ";", and the character (a reference without digits or out of range is a replacement character). */
			if (place < end && bytes[place] == ';')
				place++;
			if (digits == 0 || code == 0 || code > 0x10ffffUL)
				code = 0xfffdUL;
			error = wb_buffer_append_utf8(out, (uint32_t)code);
		} else {
			/* Any other "&" is itself. */
			error = wb_buffer_append_byte(out, '&');
			place++;
		}

		/* Memory ran out. */
		if (error != 0)
			return error;
	}

	/* Succeeded: the value is appended. */
	return 0;
}

/* Tells whether a script tag's type (its value as read) runs as a classic script. */
static int
script_scan_type_runs(
	const struct wb_buffer *type)
{
	size_t index;
	int same;

	/* An empty type is JavaScript. */
	if (type->length == 0)
		return 1;

	/* Otherwise one of the JavaScript MIME types, in any case. */
	for (index = 0; script_types[index] != NULL; index++) {
		if (strlen(script_types[index]) != type->length)
			continue;
		same = script_scan_starts(type->data, type->length, 0, script_types[index]);
		if (same)
			return 1;
	}

	/* Another type (a module, a template, data) does not run. */
	return 0;
}

/* Adds a src's web location, resolved against base, to the scripts to fetch ahead, once. */
static int
script_scan_add(
	const struct bind_csp_set *csp,
	const char *base,
	const struct wb_buffer *src,
	int kind,
	int policy,
	struct wb_vector *locations,
	struct wb_vector *kinds,
	struct wb_vector *policies,
	size_t *known_at)
{
	struct wb_buffer location;
	const char *known;
	char *copy;
	size_t index;
	int remote;
	int same;
	int error;

	/* A src that names nothing is fetched from nowhere. */
	*known_at = (size_t)-1;
	if (page_url_blank(wb_buffer_string(src)))
		return 0;

	/* The location the parser would fetch (a src that is no URL is the parser's to report). */
	wb_buffer_init(&location);
	error = page_resolve_location(base, wb_buffer_string(src), &location);
	if (error == 0)
		error = bind_csp_set_upgrade(csp, &location);
	if (error != 0) {
		wb_buffer_release(&location);
		if (error == ENOMEM)
			return error;
		return 0;
	}

	/* Only an http or https script is fetched ahead; a local one is read at once anyway. */
	remote = net_loader_takes(wb_buffer_string(&location));
	if (!remote) {
		wb_buffer_release(&location);
		return 0;
	}

	/* A location already named is fetched once. */
	for (index = 0; index < locations->count; index++) {
		known = *(const char **)wb_vector_at(locations, index);
		same = strcmp(known, wb_buffer_string(&location));
		if (same == 0) {
			*known_at = index;
			wb_buffer_release(&location);
			return 0;
		}
	}

	/* Its copy, for the caller. */
	copy = strdup(wb_buffer_string(&location));
	wb_buffer_release(&location);
	if (copy == NULL)
		return ENOMEM;

	/* The list keeps it, and what it is for beside it. */
	error = wb_vector_push(locations, &copy);
	if (error != 0) {
		free(copy);
		return error;
	}
	error = wb_vector_push(kinds, &kind);
	if (error == 0) {
		error = wb_vector_push(policies, &policy);
		if (error != 0)
			wb_vector_pop(kinds);
	}
	if (error != 0) {
		wb_vector_pop(locations);
		free(copy);
		return error;
	}

	/* Succeeded: the script is one to fetch ahead. */
	return 0;
}

/* Tells whether an attribute's value is a lower-case word, ASCII case ignored. */
static int
script_scan_value_is(
	const struct wb_buffer *value,
	const char *lower)
{
	const char *text;
	size_t index;
	char c;

	text = wb_buffer_string(value);
	if (value->length != strlen(lower))
		return 0;
	for (index = 0; index < value->length; index++) {
		c = text[index];
		if (c >= 'A' && c <= 'Z')
			c = (char)(c - 'A' + 'a');
		if (c != lower[index])
			return 0;
	}
	return 1;
}

/*
 * Reads the referrer policy of a tag whose attributes start at start: a
 * meta's (meta set) content when its name is "referrer", or another's
 * referrerpolicy attribute.  0 when there is none or it is not valid.
 */
static int
script_scan_policy(
	const unsigned char *bytes,
	size_t length,
	size_t start,
	int meta,
	struct wb_buffer *scratch)
{
	struct wb_buffer name;
	int has_name;
	int has_value;
	int policy;

	/* The attributes (an unclosed tag has none). */
	wb_buffer_init(&name);
	wb_buffer_clear(scratch);
	policy = 0;
	if (meta) {
		if (script_scan_tag(bytes, length, &start, "name", &name, &has_name, "content", scratch, &has_value) == 0 && has_name &&
		    has_value && script_scan_value_is(&name, "referrer"))
			policy = net_referrer_policy_parse(wb_buffer_string(scratch), scratch->length, NET_REFERRER_PARSE_META);
	} else {
		if (script_scan_tag(bytes, length, &start, "referrerpolicy", scratch, &has_value, "referrerpolicy", &name, &has_name) == 0 && has_value)
			policy = net_referrer_policy_parse(wb_buffer_string(scratch), scratch->length, NET_REFERRER_PARSE_TOKEN);
	}
	wb_buffer_release(&name);
	return policy;
}

/*
 * A parser-inserted deferred script waiting for the parse to end: its element, and its src resolved against
 * the document's base when the parser reached it (a later change to the attribute or to the base does not
 * change what is fetched); both are roots.
 */
struct page_deferred {
	struct dom_element *element;
	struct vm_string *src;
	/* The integrity attribute its element had when the parser reached it (NULL for none). */
	char *integrity;
	/* It ran, or a script opened the document before it did: it does not run (again). */
	int dropped;
	/* The window's modules queued when the parser reached it: they run before it, as both wait in one list. */
	size_t modules_before;
	/* A frame's: its entry in the page's script table, which fetches it (NULL: it is fetched as it runs). */
	struct page_script *fetch;
};

/*
 * Queues an external classic script on the page's script queue so its fetch or
 * error event runs asynchronously in a later task.
 */
int
page_script_prepare_external(
	struct page *page,
	struct bind_window *window,
	struct dom_element *script,
	const struct vm_string *src,
	int kind)
{
	int error;

	/* Prepares the external script entry on the shared page queue. */
	error = script_prepare_external(page, window, script, src, kind, NULL);
	if (error != 0)
		return error;

	/* Succeeded: the external script is queued. */
	return 0;
}

/*
 * Keeps a parser-inserted deferred script of a window, with its src, until
 * the window's document is parsed.
 */
int
page_script_defer(
	struct page *page,
	struct bind_window *window,
	struct dom_element *script,
	struct vm_string *src)
{
	struct page_modules *m;
	struct page_deferred *entry;
	struct net_url base;
	struct net_url parsed;
	struct wb_buffer href;
	struct wb_buffer location;
	int error;

	/* The window's list; a detached frame's scripts never run. */
	error = page_modules_of(page, window, 1, &m);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;

	/* The entry roots its element. */
	entry = calloc(1, sizeof(*entry));
	if (entry == NULL)
		return ENOMEM;
	entry->element = script;
	entry->src = src;
	entry->modules_before = m->scripts.count;
	error = page_integrity_attribute(script, &entry->integrity);
	if (error != 0) {
		free(entry);
		return error;
	}
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&entry->element);
	if (error != 0) {
		free(entry->integrity);
		free(entry);
		return error;
	}

	/*
	 * The src is resolved now, as an absolute URL that resolves to itself when it runs; one that names nothing
	 * or is no URL is kept as it is, and fails to load when it runs.  A frame's resolves against its own
	 * document's base.
	 */
	memset(&base, 0, sizeof(base));
	memset(&parsed, 0, sizeof(parsed));
	wb_buffer_init(&href);
	wb_buffer_init(&location);
	error = vm_string_to_utf8(src, &href);
	if (error == 0 && !page_url_blank(wb_buffer_string(&href))) {
		if (window == page->window) {
			error = page_resolve_href_url(page, wb_buffer_string(&href), &location);
		} else {
			error = bind_reflection_base(script->node.document, &base);
			if (error == 0)
				error = net_url_parse(wb_buffer_string(&href), href.length, &base, &parsed);
			if (error == 0)
				error = net_url_serialize(&parsed, 0, &location);
		}
		if (error == 0) {
			entry->src = vm_string_fixed_utf8(page->heap, wb_buffer_string(&location), location.length);
			if (entry->src == NULL)
				error = ENOMEM;
		} else if (error != ENOMEM) {
			error = 0;
		}
	}
	net_url_release(&base);
	net_url_release(&parsed);
	wb_buffer_release(&href);
	wb_buffer_release(&location);
	if (error == 0)
		error = vm_heap_add_root(page->heap, (struct vm_cell **)&entry->src);
	if (error == 0)
		error = wb_vector_push(&m->deferred, &entry);
	if (error != 0) {
		vm_heap_remove_root(page->heap, (struct vm_cell **)&entry->src);
		vm_heap_remove_root(page->heap, (struct vm_cell **)&entry->element);
		free(entry->integrity);
		free(entry);
		return error;
	}

	/* A frame's is fetched from now on, beside the parse (the page's own comes with what its view fetched ahead). */
	if (window != page->window && page->loader != NULL) {
		error = script_prepare_external(page, window, script, entry->src, PAGE_SCRIPT_DEFERRED, &entry->fetch);
		if (error != 0)
			return error;
	}

	/* Succeeded: it waits for the parse to end. */
	return 0;
}

/* Marks the deferred scripts still waiting as dropped: a script opened the document before they ran. */
static void
script_deferred_drop(
	struct page_modules *m)
{
	struct page_deferred *entry;
	size_t index;

	for (index = 0; index < m->deferred.count; index++) {
		entry = *(struct page_deferred **)wb_vector_at(&m->deferred, index);
		if (entry->dropped)
			continue;
		entry->dropped = 1;
		page_render_block_done(m->page, entry->element);

		/* Its fetch is given up with it (one dropped before ran or was given up). */
		if (entry->fetch != NULL && !entry->fetch->done)
			script_give_up(entry->fetch);
	}
}

/* Lets the deferred scripts that ran or were dropped go, with their roots; those still to run stay. */
static void
script_deferred_prune(
	struct page_modules *m)
{
	struct page_deferred *entry;
	size_t index;
	size_t kept;

	kept = 0;
	for (index = 0; index < m->deferred.count; index++) {
		entry = *(struct page_deferred **)wb_vector_at(&m->deferred, index);
		if (!entry->dropped) {
			*(struct page_deferred **)wb_vector_at(&m->deferred, kept++) = entry;
			continue;
		}
		vm_heap_remove_root(m->page->heap, (struct vm_cell **)&entry->src);
		vm_heap_remove_root(m->page->heap, (struct vm_cell **)&entry->element);
		free(entry->integrity);
		free(entry);
	}
	m->deferred.count = kept;
}

/* Drops the deferred scripts still waiting, with their roots. */
void
page_deferred_release(
	struct page_modules *m)
{
	struct page_deferred *entry;
	size_t index;

	for (index = 0; index < m->deferred.count; index++) {
		entry = *(struct page_deferred **)wb_vector_at(&m->deferred, index);
		vm_heap_remove_root(m->page->heap, (struct vm_cell **)&entry->src);
		vm_heap_remove_root(m->page->heap, (struct vm_cell **)&entry->element);
		free(entry->integrity);
		free(entry);
	}
	m->deferred.count = 0;
}

/*
 * Tells whether the next of what waits for the parse of a frame's document
 * cannot run yet (*waits): a sheet before it is on its way (an async module
 * waits for none), or it is not in.
 * The next is the first parser module before end that has not run, else
 * entry (NULL: none).
 *
 * Returns 0, or ENOMEM.
 */
static int
script_deferred_waits(
	struct page *page,
	struct page_modules *m,
	struct bind_window *window,
	const struct page_deferred *entry,
	size_t end,
	int *waits)
{
	size_t next;
	int blocking;
	int error;

	/* Nothing left waits for nothing. */
	*waits = 0;
	next = page_modules_next(m, end);
	if (next == SIZE_MAX && entry == NULL)
		return 0;

	/* The sheets before it, then itself. */
	blocking = 0;
	error = 0;
	if (next == SIZE_MAX || !page_modules_async(m, next))
		error = page_sheets_frame_blocking(page, window->document, &blocking);
	if (error != 0)
		return error;
	if (blocking)
		*waits = 1;
	else if (next != SIZE_MAX)
		*waits = page_modules_coming(m, next);
	else
		*waits = entry->fetch != NULL && !entry->fetch->done && !entry->fetch->ready;
	return 0;
}

/*
 * Runs a frame's parser modules before end one at a time as each can, and
 * tells (*waits) whether the next one, or entry after them, must wait.
 */
static int
script_deferred_advance(
	struct page *page,
	struct page_modules *m,
	struct bind_window *window,
	const struct page_deferred *entry,
	size_t end,
	unsigned opens,
	int *waits)
{
	size_t next;
	int error;

	for (;;) {
		error = script_deferred_waits(page, m, window, entry, end, waits);
		if (error != 0 || *waits)
			return error;
		next = page_modules_next(m, end);
		if (next == SIZE_MAX)
			return 0;

		/* One that opened the document, stopped loading, or removed its frame ends the run. */
		error = page_modules_run_before(page, window, next + 1U);
		if (error != 0 || window->detached || window->parser_aborted || window->stream_opens != opens)
			return error;
	}
}

/*
 * Tells whether the next of a frame's deferred scripts and parser modules
 * cannot run yet: what runs after its parse waits.
 */
int
page_deferred_waiting(
	struct page *page,
	struct bind_window *window)
{
	struct page_modules *m;
	struct page_deferred *entry;
	struct page_deferred *first;
	size_t index;
	size_t end;
	int waits;
	int error;

	/* A frame with no list has neither. */
	error = page_modules_of(page, window, 0, &m);
	if (error != 0)
		return 0;

	/* The first deferred script still to run, and the modules before it. */
	first = NULL;
	end = SIZE_MAX;
	for (index = 0; first == NULL && index < m->deferred.count; index++) {
		entry = *(struct page_deferred **)wb_vector_at(&m->deferred, index);
		if (!entry->dropped) {
			first = entry;
			end = entry->modules_before;
		}
	}
	error = script_deferred_waits(page, m, window, first, end, &waits);
	return error == 0 && waits;
}

/*
 * Runs a window's scripts that wait for its document to be parsed, in
 * document order, once the parse has ended: the parser-inserted deferred
 * scripts and parser-inserted modules (the standard's one list of scripts that
 * will execute when the document has finished parsing).  The window is the
 * page's own or a frame's; a frame's that is removed runs no more of them.
 */
int
page_deferred_run(
	struct page *page,
	struct bind_window *window,
	int *waiting)
{
	struct page_modules *m;
	struct page_deferred *entry;
	struct dom_element *script;
	struct bind_script_scope scope;
	struct vm_cover cover;
	vm_value kept_realm;
	vm_value kept_script;
	char *integrity;
	size_t mark;
	unsigned opens;
	size_t index;
	int own;
	int failed;
	int canceled;
	int waits;
	int error;

	/* A frame with no list has no deferred script and no module. */
	if (waiting != NULL)
		*waiting = 0;
	error = page_modules_of(page, window, 0, &m);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;

	/* The list is not released while it is walked, even when a script removes its frame. */
	m->busy++;

	/* Each runs the file its src named when the parser reached it, even if the attribute was changed or removed since. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &kept_realm);
	vm_pin_local(window->realm->heap, &kept_script);
	own = window == page->window;
	opens = window->stream_opens;
	waits = 0;
	for (index = 0; error == 0 && !window->detached && !window->parser_aborted && index < m->deferred.count; index++) {
		entry = *(struct page_deferred **)wb_vector_at(&m->deferred, index);
		if (entry->dropped)
			continue;

		/* The modules the parser queued before it run first; one that opened or stopped the document ends the run. */
		if (waiting == NULL)
			error = page_modules_run_before(page, window, entry->modules_before);
		else
			error = script_deferred_advance(page, m, window, entry, entry->modules_before, opens, &waits);
		if (error != 0 || window->detached || window->parser_aborted || window->stream_opens != opens || waits)
			break;
		script = entry->element;
		entry->dropped = 1;

		/* One moved to another document, or into a template's contents, does not run, and hears nothing. */
		if (script->node.document != window->document || script_inert(&script->node)) {
			if (entry->fetch != NULL && !entry->fetch->done)
				script_give_up(entry->fetch);
			page_render_block_done(page, script);
			continue;
		}

		/* A frame's script fetched beside its parse runs as it came; one that fails is only that script's failure. */
		if (entry->fetch != NULL) {
			if (entry->fetch->done)
				continue;
			entry->fetch->running = 1;
			error = script_finish(entry->fetch, window);
			if (window->stream_opens != opens || window->parser_aborted)
				break;
			if (error != ENOMEM)
				error = 0;
			continue;
		}

		/* The attribute's copy is this run's now: the entry may be let go while it runs. */
		integrity = entry->integrity;
		entry->integrity = NULL;

		/* document.write is ignored while it runs: the parse is over. */
		if (own)
			page->ignore_writes++;
		window->ignore_writes++;
		failed = 0;
		error = bind_window_enter_script(window, script, &scope);
		if (error == 0) {
			if (own)
				error = script_run_file(VM_COVER_NONE, page, script, entry->src, integrity, &failed);
			else
				error = page_frame_script_run(VM_COVER_NONE, page, window, script, entry->src, integrity, &failed);
			bind_window_leave_script(window, &scope);
		}
		free(integrity);
		window->ignore_writes--;
		if (own)
			page->ignore_writes--;

		/* One that opened or stopped the document ends the run (the end of that parse may have let the entries go). */
		if (window->stream_opens != opens || window->parser_aborted)
			break;
		if (error == 0 && !window->detached) {
			kept_realm = VM_VALUE_UNDEFINED;
			kept_script = VM_VALUE_UNDEFINED;
			vm_keep(&kept_script, script);
			if (window->realm->managed)
				vm_keep(&kept_realm, window->realm);
			cover = vm_cover_task_begin(window->realm->heap);
			error = bind_fire_event_covered(cover, window, &script->node, failed ? "error" : "load", 0, &canceled);
			vm_cover_task_end(window->realm->heap, cover);
			kept_realm = VM_VALUE_UNDEFINED;
			kept_script = VM_VALUE_UNDEFINED;
		}

		/* It ran or failed: the rendering waits for it no more. */
		page_render_block_done(page, script);

		/* A frame's script that fails is only that script's failure. */
		if (!own && error != ENOMEM)
			error = 0;
	}
	vm_pin_leave(window->realm->heap, mark);

	/* The modules the parser queued after the last of them. */
	if (error == 0 && !waits && !window->detached && !window->parser_aborted && window->stream_opens == opens) {
		if (waiting == NULL)
			error = page_modules_run(page, window);
		else
			error = script_deferred_advance(page, m, window, NULL, SIZE_MAX, opens, &waits);
	}
	if (waiting != NULL)
		*waiting = waits;

	/* Those that ran or were dropped go (a fatal error drops the rest, as a removed frame does); a script-created parse's own wait for its end. */
	if (error != 0 || window->detached)
		script_deferred_drop(m);
	script_deferred_prune(m);
	m->busy--;
	return error;
}
