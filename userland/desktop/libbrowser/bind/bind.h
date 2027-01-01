/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The DOM binding: what a page's scripts see
 * of the page.  The realm's global object becomes the window, with the
 * document, the console, the timers and queueMicrotask; each DOM node a
 * script reaches gets one object whose prototype chain follows the DOM's
 * interfaces (EventTarget, Node, Element, HTMLElement, Document, Text...);
 * and events are dispatched along the node tree with the capture, target
 * and bubble phases.
 *
 * The page drives time: it tells the window what time it is and asks it
 * to run the timers that are due, and a microtask checkpoint follows every
 * script, callback and event.
 */

#ifndef KEILAND_BROWSER_BIND_H
#define KEILAND_BROWSER_BIND_H

#include "dom/dom.h"
#include "image/image.h"
#include "js/js.h"

#include <browser/browser.h>

/*
 * The flags of bind_fire_event: the event bubbles; it can be canceled; its
 * target is the document although it is dispatched at the window (the
 * window's load event); it is composed (it crosses a shadow root's edge).
 */
#define BIND_EVENT_BUBBLES 0x1U
#define BIND_EVENT_CANCELABLE 0x2U
#define BIND_EVENT_DOCUMENT 0x4U
#define BIND_EVENT_COMPOSED 0x8U

/*
 * The modifier keys an input event says were held (shiftKey, ctrlKey,
 * altKey and metaKey of MouseEvent and KeyboardEvent, and the other
 * modifiers EventModifierInit names).
 */
#define BIND_MOD_SHIFT 0x01U
#define BIND_MOD_CTRL 0x02U
#define BIND_MOD_ALT 0x04U
#define BIND_MOD_META 0x08U
#define BIND_MOD_ALTGRAPH 0x10U
#define BIND_MOD_CAPSLOCK 0x20U
#define BIND_MOD_FN 0x40U
#define BIND_MOD_NUMLOCK 0x80U
#define BIND_MOD_SCROLLLOCK 0x100U
#define BIND_MOD_SYMBOL 0x200U

/*
 * The levels of the console's methods, which the host may show apart.
 */
enum bind_console_level {
	BIND_CONSOLE_LOG,
	BIND_CONSOLE_INFO,
	BIND_CONSOLE_WARN,
	BIND_CONSOLE_ERROR,
	BIND_CONSOLE_DEBUG
};

/*
 * The two storage areas of a window: sessionStorage's and
 * localStorage's.
 */
enum bind_storage_area {
	BIND_STORAGE_SESSION,
	BIND_STORAGE_LOCAL
};

/*
 * The parts of the document's location the host's location callback
 * writes (the parts of the URL interface).
 */
enum bind_location_part_index {
	BIND_LOCATION_HREF,
	BIND_LOCATION_ORIGIN,
	BIND_LOCATION_PROTOCOL,
	BIND_LOCATION_HOST,
	BIND_LOCATION_HOSTNAME,
	BIND_LOCATION_PORT,
	BIND_LOCATION_PATHNAME,
	BIND_LOCATION_SEARCH,
	BIND_LOCATION_HASH
};

struct canvas_spares;
struct css_animation;
struct css_canvas_font;
struct css_engine;
struct css_motion_listed;
struct bind_timeline_query;
struct bind_timeline_measure;
struct css_style;
struct html_parser;
struct js_prepared;
struct text_system;
struct webaudio_seat;
struct webaudio_tap;

/* Where the web faces a font names for a text are (fonts_load): all in or none named, some on their way, some not asked for, some failed, or (fonts_list only) already in before its current identifier was assigned. */
enum bind_fonts_state {
	BIND_FONTS_IN,
	BIND_FONTS_COMING,
	BIND_FONTS_UNASKED,
	BIND_FONTS_FAILED,
	BIND_FONTS_IN_BEFORE
};

/*
 * One active sheet face of a document in cascade order (bind_host.fonts_list):
 * its document-set identifier and its current enum bind_fonts_state.
 */
struct bind_font_place {
	uint32_t id;
	int state;
};

/*
 * The file of a face a script made from bytes (bind_host.fonts_declare): the bytes, the caller's, and the number of the
 * face's first declaration for the document, whose file this one may share (0: this is the first).
 */
struct bind_font_file {
	const unsigned char *bytes;
	size_t length;
	uint32_t first;
};

/* What element_bitmap says of a picture besides its pixels. */
#define BIND_PICTURE_BROKEN	0x1U
#define BIND_PICTURE_TAINTED	0x2U
/* What bind_canvas_upload_picture adds: a picture larger than an upload takes, or than there is memory for. */
#define BIND_PICTURE_TOO_LARGE	0x4U
/* Or a picture that has no size of its own and whose element gives it none. */
#define BIND_PICTURE_SIZELESS	0x8U

/*
 * Where a node is on the laid out page, for the geometry scripts ask for
 * (getBoundingClientRect, clientWidth and the like), in CSS
 * pixels from the document's top left: the union of the node's boxes,
 * whether its first box is a block (an inline element has no client area
 * of its own), and that box's border widths, together with that
 * box's used margins and paddings (getComputedStyle's resolved values).
 */
/* One rectangle of an inline element's lines, in CSS pixels from the document's top left. */
struct bind_rect {
	double x;
	double y;
	double width;
	double height;
};

/*
 * One candidate of the largest contentful paint (bind_host.paint_candidates): the element it is for, its kind
 * (BIND_PAINT_NONE for a place the list keeps for one that was not found), its area in CSS pixels (a picture's scaled
 * down to its natural size), and the URL a background picture names (NULL for the others).
 */
#define BIND_PAINT_NONE		(-1)
#define BIND_PAINT_TEXT		0
#define BIND_PAINT_IMAGE	1
#define BIND_PAINT_BACKGROUND	2

struct bind_paint_candidate {
	struct dom_node *node;
	int kind;
	double size;
	const struct vm_string *url;
};

/*
 * One UTF-16 unit of an SVG text as it is laid out, in the text element's own space: where its baseline starts, how far
 * the pen moves over it, its font's ascent and descent, how far below y the baseline is put (dominant-baseline) and the
 * angle it is turned by about (x, y), in degrees.  lead is 1 for the first unit of a character and 0 for the units after
 * it, which have the same values.
 */
struct bind_svg_char {
	float x;
	float y;
	float advance;
	float ascent;
	float descent;
	float drop;
	float turn;
	int lead;
};

/* The units of a text; [first, last) are the ones inside the element that was asked for.  The caller frees items. */
struct bind_svg_chars {
	struct bind_svg_char *items;
	size_t count;
	size_t capacity;
	size_t first;
	size_t last;
	const struct dom_element *reader;
};

/* The axes bind_host.node_size is asked for. */
#define BIND_SIZE_WIDTH		0x1U
#define BIND_SIZE_HEIGHT	0x2U

struct bind_box {
	double x;
	double y;
	double width;
	double height;
	int block;
	double border_top;
	double border_right;
	double border_bottom;
	double border_left;
	double margin_top;
	double margin_right;
	double margin_bottom;
	double margin_left;
	double padding_top;
	double padding_right;
	double padding_bottom;
	double padding_left;
	/* scroll-margin and scroll-padding (top, right, bottom, left). */
	double scroll_margin[4];
	double scroll_padding[4];
	/* Whether scroll-behavior is smooth: a scroll that names no behavior moves by itself. */
	unsigned char scroll_smooth;
	/* Whether it is a table: its client area is the whole of its box, which holds its borders and captions. */
	unsigned char table;
	/* Whether the margins and paddings resolve to the style's values: the box is a row a control draws for an element of no box of its own. */
	int spacing_styled;
	/* Successful layout proved this node generates no box; zero also covers unavailable geometry. */
	int no_generated_box;
	/* Whether the box is in content that is skipped (content-visibility, a closed details): it was measured in a layout with that content made. */
	int skipped;
	/* A box out of the flow's used insets (top, right, bottom, left) from its containing block, when inset_known. */
	int inset_known;
	double inset[4];
	/* What a block scrolls over: its padding box and the overflow of its content (0 when not known). */
	double scroll_width;
	double scroll_height;
	/* Whether the scroll origin is at the right (flip_x) or bottom (flip_y) edge, so the scroll positions are zero or negative; and whether the block axis is horizontal. */
	int scroll_flip_x;
	int scroll_flip_y;
	int scroll_vertical;
	/* Whether the block scrolls its content (overflow other than visible and clip). */
	int scrolls;
	/* The zoom the box's lengths are under (0 when not known). */
	double zoom;
	/* The whole zoom the box's lengths are under in its layout, its document's base zoom included (0 when not known). */
	double device_zoom;
	/* Whether the box's writing mode is vertical (its inline axis is vertical). */
	int vertical;
	/* Where the box is painted: x, y, width and height with the transforms' scales of it and its ancestors. */
	struct bind_rect drawn;
	/*
	 * What offsetLeft, offsetTop, offsetWidth and offsetHeight measure, where the layout places it: for an inline
	 * box, the top left corner of its first line's rectangle and the size of its lines' rectangles together; else
	 * x, y, width and height.
	 */
	struct bind_rect offset;
	/* How far the transforms of the box and of the boxes around it moved x and y from where the layout places the box. */
	double moved_x;
	double moved_y;
	/* Whether the layout makes the box the containing block of the absolute (contains_absolute) or the fixed (contains_fixed) boxes inside it. */
	int contains_absolute;
	int contains_fixed;
	/*
	 * Set for an SVG element whose box is where its svg's picture draws it: its bounding box in its own user space (x, y,
	 * width, height) and the size of the viewport its percentage lengths are of.
	 */
	int svg_known;
	double svg_box[4];
	double svg_view[2];
	/* How the box is out of the flow: 0 (in the flow), CSS_POSITION_ABSOLUTE or CSS_POSITION_FIXED. */
	int out_of_flow;
	/* Whether the box, or a box around it, is fixed to the viewport: it stays where the viewport is as the document scrolls. */
	int viewport_fixed;
};

/*
 * What the window asks of its host for Web Storage: the
 * items of a storage area of an origin, keys and values in UTF-16.
 * origin is the origin of the window's document, a tuple or the file profile
 * (the window refuses an opaque one before it asks); NULL stands for the page's own.
 * key reports the index-th key in the host's order (found is 0 past the
 * last); get reports a key's value (found is 0 for a key not there); set
 * reports ENOSPC when the item would take the origin past its quota; each
 * reports ENOMEM when memory runs out. The Window borrows this immutable
 * callback table for its lifetime; returned units are appended to caller storage.
 */
struct bind_origin;
struct bind_storage_calls {
	int (*length)(void *context, const struct bind_origin *origin, int area, size_t *count);
	int (*key)(void *context, const struct bind_origin *origin, int area, size_t index, struct wb_units *key, int *found);
	int (*get)(void *context, const struct bind_origin *origin, int area, const uint16_t *key, size_t key_length, struct wb_units *value, int *found);
	int (*set)(void *context, const struct bind_origin *origin, int area, const uint16_t *key, size_t key_length, const uint16_t *value, size_t value_length);
	int (*remove)(void *context, const struct bind_origin *origin, int area, const uint16_t *key, size_t key_length);
	int (*clear)(void *context, const struct bind_origin *origin, int area);
};

/*
 * A media element's state as the host reports it: whether it has media,
 * its network and ready states (HTMLMediaElement's NETWORK_* and HAVE_*
 * numbers), whether it is paused, ended or seeking, where it is and how
 * long it is (seconds), its rates, volume and muting, its error, the
 * video's size, and the pictures decoded and dropped.  The host fills one
 * for every request.
 */
struct bind_media {
	int has;			/* the element has a media entry (else the rest are the defaults) */
	int network_state;		/* BIND_MEDIA_NETWORK_* */
	int ready_state;		/* BIND_MEDIA_HAVE_* */
	int paused;
	int ended;
	int seeking;
	double current_time;		/* the official playback position, seconds */
	double duration;		/* seconds; NaN unknown, +inf unbounded */
	double playback_rate;
	double default_playback_rate;
	double volume;			/* 0 to 1 */
	int muted;
	int preserves_pitch;
	int error;			/* BIND_MEDIA_ERR_*, 0 for none */
	int width;			/* the video's size, 0 unknown */
	int height;
	uint64_t decoded;		/* pictures decoded and dropped (getVideoPlaybackQuality) */
	uint64_t dropped;
	uint64_t presented;		/* the latest picture told to requestVideoFrameCallback: its number since the load, */
	double picture_time;		/* its time in the media (seconds) */
	double picture_seen;		/* and when the page saw it (ms, the window's clock) */
};

/* A media element's network state (HTMLMediaElement.networkState). */
#define BIND_MEDIA_NETWORK_EMPTY	0
#define BIND_MEDIA_NETWORK_IDLE		1
#define BIND_MEDIA_NETWORK_LOADING	2
#define BIND_MEDIA_NETWORK_NO_SOURCE	3

/* A media element's ready state (HTMLMediaElement.readyState). */
#define BIND_MEDIA_HAVE_NOTHING		0
#define BIND_MEDIA_HAVE_METADATA	1
#define BIND_MEDIA_HAVE_CURRENT_DATA	2
#define BIND_MEDIA_HAVE_FUTURE_DATA	3
#define BIND_MEDIA_HAVE_ENOUGH_DATA	4

/* A media element's error code (MediaError.code). */
#define BIND_MEDIA_ERR_ABORTED		1
#define BIND_MEDIA_ERR_NETWORK		2
#define BIND_MEDIA_ERR_DECODE		3
#define BIND_MEDIA_ERR_SRC_NOT_SUPPORTED	4

/*
 * What a script asks of a media element's host (bind_host.media), with
 * its value.  PLAY fails with ENOTSUP when the element's error is
 * SRC_NOT_SUPPORTED; RATE and DEFAULT_RATE fail with ENOTSUP for a rate
 * out of range (nothing changes).
 */
#define BIND_MEDIA_STATE	0
#define BIND_MEDIA_PLAY		1
#define BIND_MEDIA_PAUSE	2
#define BIND_MEDIA_SEEK		3	/* value: the time (seconds) */
#define BIND_MEDIA_LOAD		4	/* value: 1 a srcObject is set, 0 none, -1 unchanged (load() and a change of src) */
#define BIND_MEDIA_RATE		5	/* value: playbackRate */
#define BIND_MEDIA_DEFAULT_RATE	6	/* value: defaultPlaybackRate */
#define BIND_MEDIA_VOLUME	7	/* value: 0 to 1 */
#define BIND_MEDIA_MUTED	8	/* value: 1 or 0 */
#define BIND_MEDIA_PRESERVES_PITCH	9	/* value: 1 or 0 */
#define BIND_MEDIA_CUE_AT	10	/* value: the next time (seconds) a text track cue starts or ends, NaN for none */
#define BIND_MEDIA_FRAMES	11	/* value: 1 a script waits to be told of the video's new pictures, 0 none */

/* Which time ranges of a media element bind_host.media_ranges gives. */
#define BIND_MEDIA_BUFFERED	0
#define BIND_MEDIA_SEEKABLE	1
#define BIND_MEDIA_PLAYED	2

/*
 * One cue a video shows (bind_host.media_captions): its words, where VTTCue's
 * members put it (line and position may be auto), its size (percent) and its
 * alignment (0 center, 1 left, 2 right).
 */
struct bind_caption {
	const uint16_t *units;
	size_t length;
	double line;
	int line_auto;
	int snap;
	double position;
	int position_auto;
	double size;
	int align;
};

/* What bind_media_notify tells a media element's script side (text, and the answer). */
#define BIND_MEDIA_NOTIFY_EVENT		1	/* text: the type of an event queued at the element */
#define BIND_MEDIA_NOTIFY_SETTLE	2	/* text: NULL resolves the pending play promises, else the DOMException's name rejects them */
#define BIND_MEDIA_NOTIFY_SELECT	3	/* text: the URL chosen (NULL: the srcObject); *answer 0 no MediaSource, 1 attached, 2 not taken */
#define BIND_MEDIA_NOTIFY_DETACH	4	/* text: NULL; the MediaSource attached to the element is closed */
#define BIND_MEDIA_NOTIFY_CUES		5	/* text: NULL; the media reached the time of BIND_MEDIA_CUE_AT */
#define BIND_MEDIA_NOTIFY_ADDED		6	/* text: NULL; an element with a <track> child has media now */

/*
 * What an append is given and reports (bind_mse_calls.append).
 *
 * The script side fills it from a SourceBuffer's attributes for one
 * appendBuffer and reads the flags back.
 */
struct bind_mse_append {
	double timestamp_offset;	/* seconds */
	double window_start;
	double window_end;		/* +inf allowed */
	unsigned flags;			/* out: MSE_APPEND_* of page/mse.h (the bits are the same numbers) */
};

/*
 * The host's MediaSource and SourceBuffer stores (bind_host.mse), by id
 * (a MediaSource's from attach, a SourceBuffer's from add; never 0).
 * An unknown id is EINVAL (InvalidStateError).
 */
struct bind_mse_calls {
	int (*attach)(void *context, struct dom_element *element, uint32_t *source);
	int (*add)(void *context, uint32_t source, unsigned kinds, uint32_t *buffer);	/* ENOSPC: too many */
	int (*remove)(void *context, uint32_t source, uint32_t buffer);
	int (*append)(void *context, uint32_t source, uint32_t buffer, const unsigned char *bytes, size_t length, struct bind_mse_append *append);
	/* append: 0; ENOSPC: no room (QuotaExceededError, nothing appended); EPROTO: the append error (the parser is reset) */
	int (*buffered)(void *context, uint32_t source, uint32_t buffer, struct wb_vector *ranges);
	int (*duration)(void *context, uint32_t source, int set, double *value);	/* set: EINVAL below the highest buffered time */
	int (*end)(void *context, uint32_t source, int error);	/* 0, 1 network, 2 decode; -1: an ended stream goes on (the script opened it again) */
	int (*erase)(void *context, uint32_t source, uint32_t buffer, double start, double end);
	/* erase: remove() (the coded frame removal; start >= 0, end > start); an ended stream goes on; 0, EINVAL */
	int (*reset)(void *context, uint32_t source, uint32_t buffer, int change_type, unsigned kinds);
	/* reset: abort() (0) or changeType() (1, which also takes an ended stream on, with the new type's kinds; kinds is 0 with 0): the parser's reset; 0, EINVAL, ENOMEM */
	int (*live)(void *context, uint32_t source, int set, double start, double end);
	/* live: setLiveSeekableRange (set 1, 0 <= start <= end) or clearLiveSeekableRange (set 0); 0, EINVAL */
};

/* An image element's state for scripts (bind_host.image): no source, loading, decoded at a natural size, or broken. */
#define BIND_IMAGE_NONE		0
#define BIND_IMAGE_LOADING	1
#define BIND_IMAGE_LOADED	2
#define BIND_IMAGE_BROKEN	3

struct bind_image {
	int state;
	int width;
	int height;
};

/*
 * How a request treats cookies (bind_request.credentials, from the request's credentials mode) and how far it may
 * reach across origins (bind_request.mode, from the request's mode).  0 is the default of each.
 */
#define BIND_CREDENTIALS_SAME_ORIGIN	0
#define BIND_CREDENTIALS_OMIT		1
#define BIND_CREDENTIALS_INCLUDE	2
#define BIND_MODE_CORS			0
#define BIND_MODE_SAME_ORIGIN		1
#define BIND_MODE_NO_CORS		2
#define BIND_MODE_NAVIGATE		3

/* What a request does with a redirect (bind_request.redirect, from the request's redirect mode).  0 is the default. */
#define BIND_REDIRECT_FOLLOW		0
#define BIND_REDIRECT_ERROR		1
#define BIND_REDIRECT_MANUAL		2

/* How a request uses the HTTP cache (bind_request.cache, from the request's cache mode).  0 is the default. */
#define BIND_CACHE_DEFAULT		0
#define BIND_CACHE_NO_STORE		1
#define BIND_CACHE_RELOAD		2
#define BIND_CACHE_NO_CACHE		3
#define BIND_CACHE_FORCE_CACHE		4
#define BIND_CACHE_ONLY_IF_CACHED	5

/*
 * The head of a response that is still coming (its status, final URL, header
 * lines as bind_request_done has them, and type), called at most once, before
 * the first chunk and before the request's completion.
 */
typedef void (*bind_request_head)(void *context, int status, const char *url, const char *headers, int type);

/*
 * The next bytes of the body of a response that is still coming, which follow
 * one another without a gap from the first byte of the body.
 */
typedef void (*bind_request_chunk)(void *context, const unsigned char *bytes, size_t length);

/*
 * How much of a request's body went out so far (sent bytes of total, from the
 * body's first byte), which only grows.
 */
typedef void (*bind_request_sent)(void *context, size_t sent, size_t total);

/*
 * A request a script makes (fetch and XMLHttpRequest): the
 * method, the URL (resolved by the host against the page), the header lines
 * (each "Name: value" ending in CR LF, or NULL; the script's, less the forbidden
 * request-headers of Fetch, and the Referer; the host adds the Origin) and the body (NULL for none;
 * the bytes are sent as they are).  credentials and mode are what the script
 * asked for (a BIND_CREDENTIALS_* and a BIND_MODE_*): the host applies them
 * (the cookies sent and kept, and the CORS check of another origin's
 * response: refused, or opaque for no-cors).  origin is the origin the
 * request is made from when it is not the page's own (a frame's: "null" for
 * an opaque one, or scheme://host[:port]); NULL for the page's.  window is
 * the window whose document makes the request (NULL: the page's own).
 * redirect (a BIND_REDIRECT_*) says whether a redirect is followed, fails the
 * request, or is the response (an opaque redirect).  cache (a BIND_CACHE_*)
 * is the request's cache mode.  head and chunk (NULL for none) are called with
 * the completion's context while the response of an asynchronous request is
 * still coming, before the completion, which still gives the whole body: head
 * at most once, then the chunks, whose bytes are the start of that body.  A
 * request made without them is told only of its completion.  sent (NULL for
 * none) is called with the same context, before head, as more of the body goes
 * out; it is not called for a request without a body, nor for one without head
 * and chunk.  preflight (non-zero) has a CORS request to another origin ask
 * the server's leave first even when its method and headers need none (the
 * use-CORS-preflight flag of Fetch).  keepalive (non-zero) lets the request go
 * on when the window that made it goes (the keepalive flag of Fetch): no
 * callback of it is called any more then.  blob (non-zero) carries the Blob
 * captured when a blob: request was constructed: blob_bytes (borrowed for the
 * duration of the synchronous call, valid across GC), blob_length, and
 * blob_type (UTF-8 MIME type string, or NULL).
 */
struct bind_request {
	const char *method;
	const char *href;
	const char *headers;
	const unsigned char *body;
	size_t body_length;
	int credentials;
	int mode;
	const char *origin;
	struct bind_window *window;
	int redirect;
	int cache;
	bind_request_head head;
	bind_request_chunk chunk;
	bind_request_sent sent;
	int preflight;
	int keepalive;
	/* An EventSource's request: its Last-Event-ID is the browser's header (no preflight), and a refused head ends it at once. */
	int event_source;
	int blob;
	const unsigned char *blob_bytes;
	size_t blob_length;
	const char *blob_type;
	/* Whether it is for a dedicated worker's script: no connect-src is asked, and Sec-Fetch-Dest says so. */
	int worker;
	/* Whether it is for a <track>'s file: no connect-src is asked (the media-src was), and Sec-Fetch-Dest says so. */
	int track;
};

/*
 * The news of a WebSocket, as bind_socket_told takes it: it opened (bytes:
 * the subprotocol the server chose), a text message came (bytes: its UTF-8),
 * a binary message came (bytes), bytes of queued messages were written
 * (length: how many; bytes is NULL), the server asked to close, it failed (bytes: why; BIND_SOCKET_CLOSED
 * follows at once) and it closed (bytes: the close's reason, with its code and
 * whether it was clean; the socket's handle is over once it returns).
 */
#define BIND_SOCKET_OPEN	0
#define BIND_SOCKET_TEXT	1
#define BIND_SOCKET_BINARY	2
#define BIND_SOCKET_SENT	3
#define BIND_SOCKET_CLOSING	4
#define BIND_SOCKET_FAILED	5
#define BIND_SOCKET_CLOSED	6

/* What the binding hears of a WebSocket the host opened for it. */
typedef void (*bind_socket_told)(void *context, int kind, const unsigned char *bytes, size_t length, int code, int clean);

/* The type of a request's response (as Response.type names it). */
#define BIND_RESPONSE_BASIC		0
#define BIND_RESPONSE_CORS		1
#define BIND_RESPONSE_OPAQUE		2
#define BIND_RESPONSE_OPAQUE_REDIRECT	3

/*
 * Completion of a request: the error (0 when a response came), its status,
 * final URL, header lines ("Name: value" each ending in LF), body and type
 * (a BIND_RESPONSE_*: basic when every hop stayed in the request's origin).
 */
typedef void (*bind_request_done)(void *context, int error, int status, const char *url,
				  const char *headers, const unsigned char *bytes, size_t length, int type);

/*
 * What the window asks of its host: where the console's lines go (one
 * line of UTF-8 text at a level, without its line feed), the User-Agent
 * navigator reports, the parts of the document's location (a
 * BIND_LOCATION_*, written as UTF-8), and document.cookie's reading and
 * writing (the cookies a script may see, and one cookie set in the form
 * of a Set-Cookie header).  It also gives the style engine
 * a script's selectors are matched with (querySelector and the like),
 * where a node is on the page laid out as it is now (node_box lays the
 * page out first when it changed, and reports whether the node has a box;
 * document_size gives the laid out document's width and height), and how
 * far the viewport is scrolled; the storage areas (NULL:
 * scripts get storage that holds nothing).  It computes an
 * element's style (computed_style: the style of its box when the page is
 * laid out and the element has one, otherwise the cascade's; 0, ENOENT
 * for an element not in the document, or ENOMEM; cascaded_style, which may
 * be NULL, gives the same values of the properties that do not depend on
 * the layout without laying a changed page out again; custom_style, which
 * may be NULL, gives the style the engine keeps, which the custom properties
 * are read from), and takes a scroll a
 * script asks for (scroll_to, in CSS pixels; the host keeps it inside the
 * document, and scroll reports where it went).  A NULL callback reads as nothing and
 * writes nothing: no engine matches selectors, and missing layout supplies no geometry proof.
 * node_inserted is told after a script changes a DOM tree, or gives a script element a src; checkpoint is
 * called after the outermost script task and its microtasks have finished.
 *
 * The Window copies this record. Its context, user_agent and optional storage
 * table remain borrowed from the host for the Window lifetime. These callbacks
 * are internal engine collaborators; the public view callback contract is in
 * browser.h and does not expose these private records.
 */
struct bind_window;

/*
 * A message's value written out of its heap (bind/remote.c), for a window
 * of another agent: a list of plain items (undefined, null, booleans,
 * numbers, strings, pictures and WebAssembly modules), which that window's
 * heap reads back.
 */
enum bind_tape_type {
	BIND_TAPE_UNDEFINED,
	BIND_TAPE_NULL,
	BIND_TAPE_FALSE,
	BIND_TAPE_TRUE,
	BIND_TAPE_NUMBER,
	BIND_TAPE_STRING,
	/* An ImageBitmap: its picture, held by the item, and whether it may be read. */
	BIND_TAPE_BITMAP,
	/* An OffscreenCanvas without a context: its size. */
	BIND_TAPE_OFFSCREEN,
	/* Bytes of an ArrayBuffer or a Blob, in memory of their own (malloc) that the item owns until a reader takes them. */
	BIND_TAPE_BYTES,
	/* A WebAssembly.Module: a use of its shared module, held by the item, and the origin it was written in. */
	BIND_TAPE_MODULE
};
struct img_bitmap;
struct bind_origin;
struct wasm_shared_module;
struct bind_tape_item {
	int type;
	double number;
	uint16_t *units;
	size_t length;
	unsigned char *bytes;
	struct img_bitmap *bitmap;
	int origin_clean;
	/* An ImageBitmap made with premultiplyAlpha 'none' (struct bind_image_bitmap's straight). */
	int straight;
	uint64_t width;
	uint64_t height;
	/* A module's, and the origin only it may be read in (malloc). */
	struct wasm_shared_module *module;
	struct bind_origin *origin;
};
struct bind_tape {
	struct wb_vector items;
};

/*
 * A tape starts with its head: the number of message ports it carries and
 * their ids (plain numbers), then the value's items.  Lists up to max of
 * the head's ids and reports how many ports the head counts (0 for a tape
 * without a head).
 */
size_t bind_tape_ports(const struct bind_tape *tape, uint64_t *ids, size_t max);

/*
 * A note is a tape of one negative number that the embedder sends over a
 * port about its other end, a worker: not a message of a script.
 * bind_tape_note makes the tape (or sets the note of one that has it,
 * allocating nothing) and bind_tape_note_of reads which one a tape is (0:
 * not a note).
 */
#define BIND_NOTE_ENDED		1	/* the worker ended */
#define BIND_NOTE_FAILED	2	/* the worker could not be started, or ended for want of memory */
int bind_tape_note(struct bind_tape *tape, int what);
int bind_tape_note_of(const struct bind_tape *tape);

/* What a window of another agent is to the caller (struct bind_remote_calls). */
#define BIND_REMOTE_CHILD	0
#define BIND_REMOTE_PARENT	1
#define BIND_REMOTE_TOP		2
#define BIND_REMOTE_WINDOW	3	/* a window of another agent named by its number */
#define BIND_REMOTE_NOBODY	4	/* a message's source that is no window the receiver can name: null */
#define BIND_REMOTE_OPENER	5	/* the top-level window of another view, named by its number in the registry */

/* What a top-level window asks of those of other views (bind_remote_calls's opener). */
#define BIND_OPENER_CLOSED	0	/* whether number is closed (*answer) */
#define BIND_OPENER_MINE	1	/* whether from is the opener of number (*answer) */
#define BIND_OPENER_READ	2	/* the number of from's opener, 0 for none (*answer) */
#define BIND_OPENER_DISOWN	3	/* ends from's tie to its opener (number 0), or that of the window number to from */
#define BIND_OPENER_CLOSE	4	/* asks that number close (0: from itself) */
#define BIND_OPENER_URL		5	/* appends to text the address of number's document, of from's own origin */

/* What a window asks of itself (bind_remote_calls's self). */
#define BIND_REMOTE_SELF_FRAME	0	/* the number of the frame of another agent the window is in (0: the view's agent) */
#define BIND_REMOTE_SELF_PARENT	1	/* the number its parent has among its top's frames (0: its parent is its top) */

/*
 * What a message's sender is to the window it is delivered to: its parent or its top (kind), the frame an iframe
 * element of the receiver's agent shows (BIND_REMOTE_CHILD, the element), a window of another agent named by its number
 * (BIND_REMOTE_WINDOW, with via, BIND_REMOTE_PARENT or _TOP: whose frames the number is one of), the window of another
 * view that number names in the registry (BIND_REMOTE_OPENER), or no window the receiver can name
 * (BIND_REMOTE_NOBODY: null).
 */
struct bind_remote_source {
	int kind;
	uint64_t number;
	int via;
	struct dom_element *element;
};

/*
 * A script's ScrollTimeline or ViewTimeline as the host measures it: the
 * scroller of a ScrollTimeline (source) or the subject of a ViewTimeline
 * (subject, source NULL), the axis (CSS_TIMELINE_BLOCK ...), a view
 * timeline's two insets as text, and whether to lay the document out first.
 *
 * With length_text not NULL nothing of the timeline is measured: what is
 * asked is the length that text (an offset of animation-range) stands for in
 * the style of the subject, or of the source without one, its percentage of
 * length_basis CSS pixels.  The caller owns the text, which the host only
 * reads during the call.
 */
struct bind_timeline_query {
	struct dom_element *source;
	struct dom_element *subject;
	int axis;
	const uint16_t *inset[2];
	size_t inset_length[2];
	int layout;
	const uint16_t *length_text;
	size_t length_text_length;
	double length_basis;
};

/*
 * What an active timeline measures: how far its scroller is along the axis,
 * from the start of the writing direction, and the points it runs between (for
 * a view timeline, where its subject enters and leaves and is contained; a
 * scroll timeline runs from 0 to edge[3]), in CSS pixels, with the scroller
 * (NULL: the document's), whether the axis is horizontal and its direction
 * (-1: the offset grows below 0).  scroll_length is how far a view
 * timeline's source scrolls in all, in CSS pixels (the range named scroll; 0
 * for a scroll timeline).  For a query of a length, only length is set: the
 * pixels of the text.  An inactive answer (an element with no box, as under
 * display: none, or a text that is not an offset) leaves it unset.
 */
struct bind_timeline_measure {
	double scroll;
	double edge[4];
	struct dom_element *scroller;
	int horizontal;
	int direction;
	double scroll_length;
	double length;
};

/* What a frame's window or the page's asks of the other through bind_remote_calls's history: a step recorded, a history.go() (up to the top-level window), a traversal (down to the frame). */
#define BIND_REMOTE_HISTORY_RECORD	0
#define BIND_REMOTE_HISTORY_TRAVERSE	1
#define BIND_REMOTE_HISTORY_GO		2

/* What a caller asks of a window of another agent (bind_remote_calls's info). */
#define BIND_REMOTE_CLOSED	0
#define BIND_REMOTE_LENGTH	1

/* What a window asks of the view's shared user activation (bind_remote_calls's activation). */
#define BIND_REMOTE_ACTIVATION_GIVE	0
#define BIND_REMOTE_ACTIVATION_USE	1
#define BIND_REMOTE_ACTIVATION_READ	2

/*
 * Web Locks: what a window asks of the registry of its views' locks
 * (bind_lock_calls) and what it hears of a request: granted, its lock
 * stolen, or (ifAvailable) none to be had.
 */
#define BIND_LOCK_SHARED	0
#define BIND_LOCK_EXCLUSIVE	1
#define BIND_LOCK_GRANTED	1
#define BIND_LOCK_STOLEN	2
#define BIND_LOCK_EMPTY		3

/* The bytes of a window's client id: 32 hexadecimal digits and the end. */
#define BIND_LOCK_CLIENT_SIZE	33

struct bind_origin;

/* A request for a lock: the origin and name (UTF-16), its mode and flags, the end of the window's pair its news comes from, and its client id. */
struct bind_lock_request {
	const struct bind_origin *origin;
	const uint16_t *name;
	size_t length;
	int mode;
	int if_available;
	int steal;
	uint64_t end;
	const char *client;
};

/* One lock of an origin, held or waited for, as query() lists them. */
struct bind_lock_info {
	int held;
	int mode;
	uint16_t *name;
	size_t length;
	char client[BIND_LOCK_CLIENT_SIZE];
};

/* The calls of the registry of locks (the embedder's); the context is the one bind_remote_calls's locks gives with them. */
struct bind_window;
struct bind_lock_calls {
	int (*request)(void *context, struct bind_window *window, const struct bind_lock_request *request, uint64_t *serial);
	int (*release)(void *context, struct bind_window *window, uint64_t serial);
	int (*abort)(void *context, struct bind_window *window, uint64_t serial);
	int (*query)(void *context, const struct bind_origin *origin, struct bind_lock_info **list, size_t *count);
	void (*leave)(void *context, struct bind_window *window);
	int (*holds)(void *context, struct bind_window *window);
};

/* Writes the note of a request's news into an empty tape; lets a list query() gave go. */
int bind_lock_note(struct bind_tape *tape, uint64_t serial, int kind);
void bind_lock_list_free(struct bind_lock_info *list, size_t count);

struct bind_open_ticket;

/*
 * How a window reaches windows of other agents, the embedder's: a frame
 * of an iframe of its document (BIND_REMOTE_CHILD, by the frame's number,
 * which frame gives for an element), or, for the top-level window of such
 * a frame, its parent and its top (BIND_REMOTE_PARENT, _TOP; frame 0), or
 * a window of another agent named by its number (BIND_REMOTE_WINDOW: the
 * number slot gives for the index-th frame of the parent or of the top; 0
 * for a frame that shows no window, ENOENT when there is none) and, of a
 * window, what it is itself (self).  A number may name a window of the
 * caller's own agent, the top-level one of another frame that shares it:
 * local gives that window (NULL when it is another agent's), which a script
 * sees itself, not through a proxy.
 * post takes a message's tape (it is the callee's then, released on either
 * outcome) with the origin it may go to ("*", or one serialized: "null"
 * goes to no window) and the sender's, to the window kind says (BIND_REMOTE_OPENER:
 * the number is a window of another view, which only a top-level window reaches);
 * navigate points the window at a URL (resolved already; 0, ENOENT, EACCES when
 * the sender may not move it, ENOBUFS or ENOMEM); name tells
 * the embedder the name the top-level window of a frame of another agent gave itself (window.name), which
 * the frame's next documents keep (NULL: no such window); info
 * tells whether it is closed or how many frames it has.  The calls are
 * made on the caller's thread with its agent held.
 *
 * The message ports that cross agents are ends of a pair the embedder
 * keeps (an end is a number; the other end of a pair is the number with its
 * lowest bit flipped).  port_open makes a pair, both ends in transit (reserve
 * messages already wait in the queue of the end that stays); the messages for
 * an end are numbered from 1 in the order they are sent, and a home receives
 * them in that order.  port_claim makes a window the home of an end (0, or
 * ENOENT when the end is closed), lets the messages that waited for it come
 * and gives the number of the message it receives first; port_send takes a
 * message's tape (the callee's then, released on either outcome) for the
 * other end of the end it is sent from, and numbers it; port_requeue sends a
 * message again to an end under the number it has (an empty tape is a message
 * that could not be written: it keeps its number); port_move takes an end out
 * of its home to carry it in a message, next being the number its next home
 * receives first; port_close closes an end (the messages that waited for it
 * and the ends they carry are let go); port_forget closes the ends a window
 * is the home of.
 *
 * history carries the steps of the page's joint session history between the
 * agents: from a frame to its top-level window, a step the frame made (RECORD:
 * a is the entry it left, b the entry it went to) or its history.go() (GO: a is
 * the delta as a signed number); from the top-level window to the frame the
 * element of number frame shows, a traversal to an entry (TRAVERSE: a is its handle).
 */
struct bind_open_request;
struct bind_remote_calls {
	int (*post)(void *context, struct bind_window *from, int kind, uint64_t frame, struct bind_tape *tape, const char *target_origin, const char *origin);
	int (*navigate)(void *context, struct bind_window *from, int kind, uint64_t frame, const char *url, int replace);
	int (*name)(void *context, const char *utf8, size_t length);
	int (*open)(void *context, struct bind_window *from, const struct bind_open_request *request);
	int (*info)(void *context, int kind, uint64_t frame, int what);
	uint64_t (*frame)(void *context, const struct dom_element *element);
	int (*port_open)(void *context, uint64_t reserve, uint64_t *stay, uint64_t *move);
	int (*port_send)(void *context, uint64_t id, struct bind_tape *tape);
	int (*port_requeue)(void *context, uint64_t id, int64_t seq, struct bind_tape *tape);
	int (*port_move)(void *context, uint64_t id, int64_t next);
	int (*port_claim)(void *context, struct bind_window *window, uint64_t id, int64_t *next);
	void (*port_close)(void *context, uint64_t id);
	void (*port_forget)(void *context, struct bind_window *window);
	int (*slot)(void *context, int kind, uint64_t frame, size_t index, uint64_t *number);
	uint64_t (*self)(void *context, int which);
	struct bind_window *(*local)(void *context, uint64_t number);
	int (*history)(void *context, struct bind_window *from, int op, uint64_t frame, uint32_t a, uint32_t b);
	/* The registry of locks of the window's views (NULL: none, and navigator.locks is not given). */
	int (*locks)(void *context, const struct bind_lock_calls **calls, void **calls_context);
	/* Tells the frame of another agent the iframe element shows the state of the full screen (an enum browser_fullscreen). */
	void (*fullscreen)(void *context, struct dom_element *element, int state);
	/*
	 * The user's activation the agents of a view share.  GIVE: the window's user acted at now, which its top-level window
	 * hears.  READ: *given is when a frame of another agent last gave one, *used when any window of the view last used one
	 * up (0: never).  USE: takes the activation of the time *given for the whole view at now, and returns 1, or 0 when the
	 * view used one up at that time or later (of windows that ask at once, one gets it).  GIVE and READ return 0.  NULL: none.
	 */
	int (*activation)(void *context, int op, uint64_t now, uint64_t *given, uint64_t *used);
	/*
	 * What from, a top-level window, asks (op, a BIND_OPENER_) of the window of another view a number names.  0, ENOENT (no
	 * such window for it), EACCES or ENOMEM.  NULL: it reaches none.
	 */
	int (*opener)(void *context, struct bind_window *from, int op, uint64_t number, struct wb_buffer *text, uint64_t *answer);
	/*
	 * Reserves a number for a new window from, a top-level window, opens and reaches; *ticket has it, with how to give it back.
	 * 0, ENOENT (from has no such windows), EAGAIN (too many wait to open) or ENOMEM.  NULL: ENOENT.
	 */
	int (*reserve)(void *context, struct bind_window *from, struct bind_open_ticket *ticket);
};

/* What an element asks of a pointer's capture (bind_host.pointer_capture). */
#define BIND_CAPTURE_SET 0
#define BIND_CAPTURE_RELEASE 1
#define BIND_CAPTURE_HAS 2

/*
 * The host's authenticators for WebAuthn (the embedder's; NULL in bind_host: none, and the page has no WebAuthn).
 * available tells whether the program can ask one.  start hands a request to the program, which gives it its number
 * (request->id) and answers later through bind_webauthn_complete (or, before it returns, through the same call); the
 * request's pointers are valid during the call only.  cancel tells the program a request of this window is over (the
 * page aborted it, it timed out, the window went); it is not called for one answered.
 */
struct browser_authenticator_request;
struct browser_authenticator_result;
struct bind_authenticator_calls {
	int (*available)(void *context);
	int (*start)(void *context, struct bind_window *window, struct browser_authenticator_request *request);
	void (*cancel)(void *context, struct bind_window *window, uint64_t id);
};

/* The commands of the clipboard, document editing, formatting and breaks, and the history of edits, as keys, menus and execCommand give them. */
#define BIND_CLIPBOARD_COPY		0
#define BIND_CLIPBOARD_CUT		1
#define BIND_CLIPBOARD_PASTE		2
#define BIND_CLIPBOARD_SELECT_ALL	3
#define BIND_CLIPBOARD_DELETE		4
#define BIND_CLIPBOARD_FORWARD_DELETE	5
#define BIND_CLIPBOARD_INSERT_TEXT	6
#define BIND_CLIPBOARD_INSERT_HTML	7
#define BIND_CLIPBOARD_UNDO		8
#define BIND_CLIPBOARD_REDO		9
#define BIND_CLIPBOARD_BOLD		10
#define BIND_CLIPBOARD_ITALIC		11
#define BIND_CLIPBOARD_UNDERLINE	12
#define BIND_CLIPBOARD_STRIKE		13
#define BIND_CLIPBOARD_PARAGRAPH	14
#define BIND_CLIPBOARD_LINE_BREAK	15

/* The longest form of what goes to the clipboard or comes from it, in bytes (and so, for a text, in UTF-16 units). */
#define BIND_CLIPBOARD_LIMIT	((size_t)16 * 1024 * 1024)

/*
 * The types the clipboard carries, numbered in the order the program is
 * offered them (the richest first): text/html, image/png, image/svg+xml,
 * the one type that holds the page's own types and the plain text.
 */
#define BIND_CLIPBOARD_HTML		0
#define BIND_CLIPBOARD_PNG		1
#define BIND_CLIPBOARD_SVG		2
#define BIND_CLIPBOARD_WEB		3
#define BIND_CLIPBOARD_PLAIN		4
#define BIND_CLIPBOARD_TYPES		5

/* The MIME type of each of those numbers. */
extern const char *const bind_clipboard_types[BIND_CLIPBOARD_TYPES];

/*
 * The forms of what is copied or pasted: one item of each type at most, in
 * the order of the numbers above.  An item's type is the string of
 * bind_clipboard_types, and its bytes are the holder's, with a NUL after
 * them that the length does not count (bind_clipboard_data_release lets
 * them go).  left_out says that a form was longer than the limit and is not
 * among them.
 */
struct bind_clipboard_data {
	struct browser_clipboard_item items[BIND_CLIPBOARD_TYPES];
	size_t count;
	int left_out;
};

/*
 * Starts an empty one; adds a copy of a form, in place of one of the same
 * type (EINVAL: the type is not carried; EFBIG: it is over the limit), from
 * bytes or from UTF-16 units made UTF-8; finds the form of a type (NULL:
 * none); and lets them all go.
 */
void bind_clipboard_data_init(struct bind_clipboard_data *data);
int bind_clipboard_data_add(struct bind_clipboard_data *data, const char *type, const void *bytes, size_t length);
int bind_clipboard_data_add_units(struct bind_clipboard_data *data, const char *type, const uint16_t *units, size_t length);
const struct browser_clipboard_item *bind_clipboard_data_find(const struct bind_clipboard_data *data, const char *type);
void bind_clipboard_data_release(struct bind_clipboard_data *data);

/* Whether the person has let the page read the clipboard (bind_clipboard_calls.read_state). */
#define BIND_CLIPBOARD_STATE_PROMPT	0
#define BIND_CLIPBOARD_STATE_GRANTED	1
#define BIND_CLIPBOARD_STATE_DENIED	2

/*
 * What a window asks of the program's clipboard (bind_host.clipboard; NULL: there is none).  A script reads it through read,
 * which asks the person first; what the person pastes comes with the person's own command (bind_clipboard_fire).  focused
 * tells whether the window's document, or one of a frame in it, has the focus of the program's window.  write puts the forms of data on the clipboard: 0, with
 * the write's number in *id (put there before any answer of the write), or an errno value when it does not begin;
 * bind_clipboard_written gives its answer, maybe before write returns, and forget says that the window waits for it no more.  command carries out a copy, a cut, a
 * select-all, or an editing command a script asked for (*done 0: the command did not run); value is non-NULL for commands
 * that carry a string argument.  selected tells whether the command is enabled for the current focus or selection.  read starts
 * a read of the plain text, or with all of every form the engine takes: 0, with its number in *id (put there before any
 * answer), or an errno value when it does not begin; bind_clipboard_read_done gives its answer, maybe before read returns,
 * and forget says that the window waits for it no more.  read_state tells a BIND_CLIPBOARD_STATE_*.
 */
struct bind_clipboard_calls {
	int (*focused)(void *context, struct bind_window *window);
	int (*write)(void *context, struct bind_window *window, const struct bind_clipboard_data *data, uint64_t *id);
	void (*forget)(void *context, uint64_t id);
	int (*command)(void *context, struct bind_window *window, int command, const struct wb_units *value, int *done);
	int (*selected)(void *context, struct bind_window *window, int command);
	int (*read)(void *context, struct bind_window *window, int all, uint64_t *id);
	int (*read_state)(void *context, struct bind_window *window);
};

/* What bind_host.focus is asked: an element's blur(), or its focus() with the ring as the page decides, shown, or not. */
#define BIND_FOCUS_BLUR		0
#define BIND_FOCUS_SCRIPT	1
#define BIND_FOCUS_SHOWN	2
#define BIND_FOCUS_HIDDEN	3
#define BIND_FOCUS_DIALOG	4
#define BIND_FOCUS_POPOVER	5
/* Or a window's focus(): its document has the focus, of which the element is only the root. */
#define BIND_FOCUS_WINDOW	6
/* Or the focus() a label's click of the mouse gives its control, which counts as a press of the mouse and shows no ring. */
#define BIND_FOCUS_MOUSE	7
/* Or the element a fragment navigation just reached: it takes the focus when it can, else the focus goes and Tab starts from it. */
#define BIND_FOCUS_FRAGMENT	8
/* Or the element around a text a URL names: only Tab's starting point moves there; the focus stays where it is. */
#define BIND_FOCUS_START	9
/* Or the element is about to leave its document: a blur() that tells no end of what an input method composes in it. */
#define BIND_FOCUS_LEAVE	10
/* Or-ed into a focus()'s how: the scroll stays (preventScroll); otherwise the element is brought into view. */
#define BIND_FOCUS_KEEP_SCROLL	0x100

struct bind_frame_tally;

/* IntersectionObserver margins: top, right, bottom, left; a bit (1U << side) set: that side is a percentage. */
struct bind_margins {
	double value[4];
	unsigned percent;
};

/*
 * One target of an IntersectionObserver: in, the target; out, whether it has a box, whether it meets the root
 * (edges touching count) through the clipping boxes on the way, its border box and the intersection, in the viewport
 * of the document (x, y, width, height; the intersection all zero when it does not meet).  want_visible asks (of a
 * target that meets the root) whether it is seen: nothing drawn over it, not faded, filtered or turned (visible).
 */
struct bind_intersection {
	struct dom_node *target;
	int found;
	int intersects;
	double target_rect[4];
	double rect[4];
	int want_visible;
	int visible;
};

/*
 * What a <link> of a document says about the style sheet it names: NONE (it names no style sheet in use: its rel, disabled or
 * href rule it out, or it is not in a page), PENDING (the sheet, or one it imports, has not come yet), LOADED, or FAILED (it
 * could not be fetched or parsed: a sheet without rules).
 */
enum bind_link_status { BIND_LINK_NONE, BIND_LINK_PENDING, BIND_LINK_LOADED, BIND_LINK_FAILED };

struct bind_style_sheet;

/*
 * A link's sheet as the host keeps it.  For LOADED and FAILED, location is the key of the host's table (valid while the
 * host lives); for LOADED, bytes and length are the sheet's text (UTF-8, no byte order mark); clean says whether the
 * document may read the sheet's rules (the sheet is of the document's origin, or its CORS check passed).
 */
struct bind_link_state {
	enum bind_link_status status;
	const char *location;
	const unsigned char *bytes;
	size_t length;
	int clean;
};

/* What a link's sheet is for the cascade: as fetched, switched off, or as the CSSOM edited it. */
enum bind_sheet_use { BIND_SHEET_ORIGINAL, BIND_SHEET_DISABLED, BIND_SHEET_EDITED };

/*
 * The sheets a frame's cascade was made without because they were still on their way (struct bind_host's link_sheet):
 * the host's number of each (uint32_t), and whether one could not be noted (out of memory: any sheet that comes or
 * fails then makes the cascade again).
 */
struct bind_sheet_waits {
	struct wb_vector numbers;
	int lost;
};

/* What the script of a worker came as (bind_worker_calls's start). */
struct bind_worker_script {
	const char *url;		/* the response's, after its redirects; a module's: the one asked for */
	const unsigned char *bytes;	/* a classic script's; NULL for a module, which its thread fetches */
	size_t length;
	const char *mime;
	const char *headers;		/* the response's, for its policies; NULL: it takes policies */
	size_t headers_length;
	const char *policies;		/* its maker's, carried (bind_csp_carry), for a data: or blob: URL */
	const char *name;		/* the name option */
	const struct bind_origin *origin;	/* the worker's: its maker's, or a new opaque one for a data: URL */
	int insecure;			/* whether its maker is not in a secure context */
	int module;
	int credentials;		/* BIND_CREDENTIALS_*, of a module's root and its imports */
	struct webaudio_seat *audio;	/* the seat of the context whose worklet this is, or NULL: a dedicated worker; start keeps it */
};

/*
 * How a window makes and ends its dedicated workers (NULL in bind_host: it
 * can make none, and has no Worker).  open reserves a worker of the window:
 * its number and the two ends of its pair, both in transit (view/ports.h);
 * EAGAIN when the view has too many or ends.  start gives it its script
 * (copied); it runs when there is room.  terminate ends one, whatever it
 * does, and one that never started; it never waits.  forget ends those of a
 * window that goes.  closing is the close() of the worker the window is in.
 * The url_* keep copies of the Blobs of object URLs that other agents of the
 * view may name.  Each is called on the window's thread.
 */
struct bind_worker_calls {
	int (*open)(void *context, struct bind_window *owner, uint64_t *worker, uint64_t *stay, uint64_t *move);
	int (*start)(void *context, struct bind_window *owner, uint64_t worker, const struct bind_worker_script *script);
	void (*terminate)(void *context, uint64_t worker);
	void (*forget)(void *context, struct bind_window *owner);
	void (*closing)(void *context);
	/* Keeps a copy of a Blob's bytes and type for the URL that owner made of it.  EAGAIN: too much is kept already. */
	int (*url_put)(void *context, struct bind_window *owner, const char *url, const unsigned char *bytes, size_t length, const char *type);
	/* Lets go of the copy a URL names, when it is of the origin of window. */
	void (*url_drop)(void *context, struct bind_window *window, const char *url);
	/* Appends the bytes and the type a URL names to the buffers (either may be NULL), when it is of the origin of window; ENOENT: none is. */
	int (*url_get)(void *context, struct bind_window *window, const char *url, struct wb_buffer *bytes, struct wb_buffer *type);
};

/*
 * What a heap remembers of collecting it for memory of pixels (canvas.c's
 * bind_reclaim), one for all the windows in the heap: after a collection that
 * did not bring enough back, no other is run for the pixels until a while has
 * passed.
 */
struct bind_canvas_reclaim {
	struct vm_heap *heap;
	/* The monotonic time before which no collection is run (0: none waits), and how long the last one took, in nanoseconds. */
	uint64_t rest_until_ns;
	uint64_t took_ns;
};

struct bind_host {
	void *context;
	/* The origin the window's document runs with from the moment its script can first run (NULL: one no one shares until told); read only while the window is made. */
	const struct bind_origin *origin;
	void (*console)(void *context, int level, const char *text, size_t length);
	const char *user_agent;
	int (*location)(void *context, int part, struct wb_buffer *out);
	/*
	 * Changes this document's URL (resolved against it) without loading another document; refused (EACCES) for a URL of
	 * another origin, or one the document may not take.
	 */
	int (*url_set)(void *context, const char *href, size_t length);
	/*
	 * Reads and sets the cookies a script of window's document may see for a URL (url, of url_length bytes; NULL: the
	 * page's own URL): the document a frame of the page's agent shows gives its own.
	 */
	int (*cookie_get)(void *context, struct bind_window *window, const char *url, size_t url_length, struct wb_buffer *out);
	int (*cookie_set)(void *context, struct bind_window *window, const char *url, size_t url_length, const char *text, size_t length);
	/* The same cookies with their attributes, in the form of net_cookie_list (cookieStore). */
	int (*cookie_list)(void *context, struct bind_window *window, const char *url, size_t url_length, struct wb_buffer *out);
	/*
	 * The changes of the cookies (cookieStore's change events).  cookie_watch starts (on) or stops watching for a
	 * window; while it watches, the page is woken at each change.  cookie_changed is the number of the last change, and
	 * cookie_changes writes those after *since for a URL (net_cookie_changes) and moves *since.
	 */
	int (*cookie_watch)(void *context, struct bind_window *window, int on);
	uint64_t (*cookie_changed)(void *context);
	int (*cookie_changes)(void *context, struct bind_window *window, const char *url, size_t url_length, uint64_t *since, struct wb_buffer *out);
	struct css_engine *(*selector_engine)(void *context);
	/*
	 * Brings the states of the user's doings on the elements (hover and the focus's) up to what the page shows now, before a
	 * script's selector list that asks them is matched; nothing of the tree changes and no event runs (NULL: the host keeps
	 * no such states).
	 */
	void (*user_states_settle)(void *context);
	/* Whether a PDF is shown in a viewer here, as navigator.pdfViewerEnabled says (context is the page's; NULL: it is not). */
	int (*pdf_viewer)(void *context);
	/* Whether the program opens new windows for the page's requests (context is the page's; NULL: it does not). */
	int (*window_opener)(void *context);
	/*
	 * A link with the download attribute that may be saved, from window's document: url (resolved) and name (the
	 * attribute, "" for none).  Returns 0 when it was taken, ENOTSUP when the page saves no files (NULL: it does not).
	 */
	int (*download)(void *context, struct bind_window *window, const char *url, const char *name);
	/* Whether the page saves files at all (context is the page's; NULL: it does not). */
	int (*saves_files)(void *context);
	/* Whether the program can make its window fullscreen for the page's requests (context is the page's; NULL: it cannot). */
	int (*program_fullscreen)(void *context);
	/* May copy no_generated_box proof even when the ordinary bounds query returns zero. */
	int (*node_box)(void *context, struct dom_node *node, struct bind_box *box);
	/*
	 * The size of an element's box for the measures that tell nothing of its place (clientWidth, offsetHeight): axes says
	 * which (BIND_SIZE_WIDTH, BIND_SIZE_HEIGHT; none for the root's client area), and only those sizes, the borders, the
	 * zoom and block are given.  The host may answer without laying the page out when the size cannot have changed.  NULL: node_box.
	 */
	int (*node_size)(void *context, struct dom_node *node, unsigned axes, struct bind_box *box);
	/* The same with what a block scrolls over (scroll_width, scroll_height, scroll_flip_x and _y, scroll_vertical), which node_box leaves zero: it walks the boxes inside the block. */
	int (*node_scroll_box)(void *context, struct dom_node *node, struct bind_box *box);
	/*
	 * Takes a point of node's document (CSS pixels, its scroll included) back through the transforms of node's box and
	 * of the boxes around it, to where the layout placed what is there.  Returns 0 when it cannot (no layout, or a box
	 * scaled to nothing), leaving the point as it is.  NULL: the point is kept.
	 */
	int (*node_local_point)(void *context, struct dom_node *node, double *x, double *y);
	/*
	 * The matrices and the bounding box of an SVG element in an svg that is shown, the page laid out as it is now: near
	 * takes the element's space to its nearest viewport's and screen to the document's (CSS pixels, before the document's
	 * scroll), both as a, b, c, d, e, f; box is x, y, width, height in the element's own space.  Returns 0 (nothing
	 * written) for one in no shown svg.  NULL: no element is in one.
	 */
	int (*node_svg_matrix)(void *context, struct dom_node *node, double near[6], double screen[6], double box[4]);
	/*
	 * The characters of the text an SVG text, tspan or textPath is in, the page laid out as it is now.  Returns 1
	 * when they are given, and 0 (no characters) for an element in no shown svg or without memory.  NULL: no text has
	 * characters.
	 */
	int (*node_svg_text)(void *context, struct dom_node *node, struct bind_svg_chars *chars);
	/*
	 * Finds how the targets (elements of document) meet a root (NULL: the document's viewport; an element of the
	 * document, or the document) grown by margins, the scroll containers on the way grown by scroll_margins; gives
	 * the root's rectangle in the document's viewport.  The viewport of a document in a frame is the top-level
	 * viewport as the frames show it (the rectangle is in the top-level viewport's coordinates); *root_given is
	 * 0 when the document may not know it (a frame of another origin: no margins, no rectangle).  0 or ENOMEM.
	 */
	int (*intersections)(void *context, struct dom_document *document, struct dom_node *root, const struct bind_margins *margins,
	    const struct bind_margins *scroll_margins, double root_rect[4], int *root_given, struct bind_intersection *items, size_t count);
	/*
	 * A window's document changed (BIND_FRAMES_CHANGED) or it or an element of it scrolled (BIND_FRAMES_SCROLLED): the
	 * observers of the windows of the frames below it may have to measure again.
	 */
	void (*frames_note)(void *context, struct bind_window *window, int what);
	/* The same for the box of an element's ::before or ::after pseudo-element (CSS_PSEUDO_ELEMENT_BEFORE or _AFTER). */
	int (*pseudo_box)(void *context, struct dom_node *node, int pseudo, struct bind_box *box);
	/* Paints the document an <iframe> shows now and keeps it, to show while the frame holds its painting. */
	int (*frame_capture)(void *context, struct dom_element *element);
	/* A frame's document's view transition: view_transition's steps, for the <iframe> element holding it. */
	int (*frame_view_transition)(void *context, struct dom_element *element, int step);
	/*
	 * An iframe element is leaving its document (before it is unlinked): the page forgets what it kept for it.  It
	 * allocates no cell, collects nothing, runs no script and does not change the tree.
	 */
	void (*frame_removed)(void *context, struct dom_element *element);
	/*
	 * An object URL of a window that names a Blob is about to be revoked: the page starts the loads of its frames
	 * that point to it now, so that they read it as they were pointed to it.  It runs no script of the page.
	 */
	void (*object_url_leaves)(void *context, struct bind_window *window, const char *url);
	/*
	 * Lists the rectangles of an inline node's lines (one for each line it takes part in): returns 1 and the count
	 * when the node is laid out as inline content, 0 when its one box is its rectangle.  Writes the first max; the
	 * count is of them all, more than max when rects has too little room.
	 */
	int (*node_rects)(void *context, struct dom_node *node, struct bind_rect *rects, size_t max, size_t *count);
	/*
	 * Appends the contentful paints of the document that are larger than largest to list (struct bind_paint_candidate):
	 * a block's text (its nodes' places joined), each picture and each background picture, in the order of the boxes,
	 * from the boxes the layout made, clipped to a viewport of width by height under the scroll.  What an earlier call
	 * found (larger than largest or not) is not listed again: a block's text once, a picture until it shows another
	 * one.  *waiting is set when a background picture that could be listed is still on its way.  Returns 0, a
	 * negative number when the page cannot answer (the document is not its own), or an error number.
	 */
	int (*paint_candidates)(void *context, const struct dom_document *document, double scroll_x, double scroll_y, double width, double height, double largest, struct wb_vector *list, int *waiting);
	/*
	 * Tells whether the page that shows document is to be laid out again (a change of its own document or of a
	 * frame's).  It only reads: neither styles nor layout are made.  NULL: the page does not say.
	 */
	int (*layout_waiting)(void *context, const struct dom_document *document);
	/*
	 * The caret's rectangle at a boundary point, in the page's pixels, where the layout places it or (painted) where the
	 * transforms of its boxes draw it; 0 when it has none.
	 */
	int (*caret_rect)(void *context, struct dom_node *node, uint32_t offset, int painted, struct bind_rect *rect);
	/*
	 * The boundary point nearest a point of the viewport of the root node's document (a frame's too; the page's own
	 * when NULL) among the boxes inside the root, all of them when it is the document or NULL; 0 when the document
	 * has no line there.
	 */
	int (*position_at)(void *context, struct dom_node *root, double x, double y, struct dom_node **node, uint32_t *offset);
	/* The rectangles of the part [start, end) of a text node's data, one for each line, in the page's pixels: returns 1 and the count (at most max). */
	int (*text_rects)(void *context, struct dom_node *node, uint32_t start, uint32_t end, struct bind_rect *rects, size_t max, size_t *count);
	/* The selection of a window's document changed (its highlight and caret are to be painted again). */
	void (*selection_changed)(void *context);
	/*
	 * Appends used CSS-pixel Grid tracks to a caller-owned double vector and
	 * reports how many implicit ones come before the explicit grid and how
	 * many times an automatic repeat was put in it; found=0 requests
	 * computed fallback.
	 */
	int (*grid_tracks)(void *context, struct dom_node *node, int columns, struct wb_vector *sizes, int *leading, int *repeats, int *found);
	void (*document_size)(void *context, double *width, double *height);
	void (*scroll)(void *context, double *x, double *y);
	const struct bind_storage_calls *storage;
	int (*computed_style)(void *context, struct dom_element *element, struct css_style *style);
	int (*cascaded_style)(void *context, struct dom_element *element, struct css_style *style);
	/* Computes the style the engine keeps for an element, whose custom properties are good until the engine is made anew (ENOENT: not in the document; may be NULL). */
	int (*custom_style)(void *context, struct dom_element *element, struct css_style *style);
	void (*scroll_to)(void *context, double x, double y);
	/* Has the content a node is in shown where content-visibility auto skips it, before a scroll brings the node into view (may be NULL). */
	void (*scroll_reveal)(void *context, struct dom_node *node);
	/* Puts the place (the element's pixels; axes: 1 across, 2 down) a script scrolls an element to on a snap position of it; relative: the script gave a distance (may be NULL). */
	int (*snap_place)(void *context, struct dom_element *scroller, double *x, double *y, unsigned axes, int relative);
	/* Brings a scroller that snaps to rest once the person's input has stopped (may be NULL). */
	int (*scroll_rest)(void *context, struct dom_node *target);
	/* Takes a script's scroll of an element to a place (the element's pixels): a smooth one moves there by itself and returns 1; otherwise one under way stops and 0 leaves the scroll to be made at once (may be NULL). */
	int (*scroll_script)(void *context, struct dom_element *scroller, double x, double y, int smooth);
	/* Takes a script's smooth scroll of the page's document to a place (CSS pixels): returns 1 when it moves there by itself, 0 when scroll_to is to put it there at once (may be NULL). */
	int (*scroll_smooth)(void *context, double x, double y);
	/* Brings the scroll that moves by itself to where it is at the time now; returns whether it goes on (may be NULL). */
	int (*scroll_motion)(void *context, double now);
	/* At the first rendering update: whether a view transition carried to the document is revealed, with its types (may be NULL). */
	int (*transition_reveal)(void *context, struct vm_string **types, size_t capacity, size_t *count);
	/* The animation frames of a round of timers ran their callbacks: the rendering update after the last of them happens (may be NULL). */
	void (*rendering)(void *context);
	/* Whether a round of timers should end now, its rest left for the next round (an input waits; may be NULL: never). */
	int (*yield)(void *context);
	/* How many frames were presented, when the animation frames wait for them: 1 and the count, or 0 when they come by the clock (may be NULL: by the clock). */
	int (*frame_count)(void *context, uint64_t *count);
	/* Whether a media of the page plays sound now (NULL: none does): while one does, a hidden page's timers are not slowed. */
	int (*sounding)(void *context);
	int (*node_inserted)(void *context, struct dom_node *node);
	void (*node_removed)(void *context, struct dom_node *node);
	int (*style_changed)(void *context, struct dom_element *element, int prior_removed);
	int (*link_changed)(void *context, struct dom_element *element);
	/*
	 * The page's own parser, which waits for a script as a script-created one does: it is unblocked just before the
	 * script runs and resumed after it (NULL: it never waits).  A frame's window has neither.
	 */
	void (*parser_unblock)(void *context);
	int (*parser_resume)(void *context);

	/*
	 * Whether the document's rendering is held back (no animation frame runs while it is; NULL: never), and what is
	 * told after an attribute that may change that was changed (NULL: nothing).  A frame's window has neither.
	 */
	int (*render_blocked)(void *context);
	void (*blocking_changed)(void *context, struct dom_element *element);
	int (*links_before_meta)(void *context, struct dom_document *document, struct dom_element *meta);
	/*
	 * What the host does after a checkpoint.  The pieces of work it begins may get covers (vm/gc.h), so cells nothing has are
	 * freed in it: a function that calls a script puts each cell it uses afterwards in a root or a pin itself.
	 */
	int (*checkpoint)(void *context);
	/* Wakes the page's thread from any thread; called with locks held, it only wakes (NULL: the page is only looked at in its rounds). */
	void (*thread_wake)(void *context);
	/* Starts a request; done is called once, from here or later, and *handle names it for request_cancel. */
	int (*request)(void *context, const struct bind_request *request, bind_request_done done, void *done_context, void **handle);
	void (*request_cancel)(void *context, void *handle);
	/* Lets go of a request of a window that goes, without calling done: the host may let one kept alive go on (may be NULL: request_cancel is called). */
	void (*request_leave)(void *context, void *handle);
	/*
	 * Starts a WebSocket to url (ws or wss) for window's document, with the subprotocols asked ("a, b"; NULL: none):
	 * told hears its news, and *handle names it for socket_drop until told gets BIND_SOCKET_CLOSED.  0, EACCES (a
	 * policy refused it), or why it did not start (may be NULL: no WebSockets).  told is not called from inside it.
	 */
	int (*socket_open)(void *context, struct bind_window *window, const char *url, const char *protocols, bind_socket_told told, void *told_context, void **handle);
	/* Drops a socket, whose told is not called any more. */
	void (*socket_drop)(void *context, void *handle);
	/* Queues a message of an open socket (kind is BIND_SOCKET_TEXT or BIND_SOCKET_BINARY), and the close frame (code 0: none); 0 or why not. */
	int (*socket_send)(void *context, void *handle, int kind, const unsigned char *bytes, size_t length);
	int (*socket_close)(void *context, void *handle, int code, const unsigned char *reason, size_t length);
	int (*fetch_sync)(void *context, const char *href, struct wb_buffer *bytes, struct wb_buffer *final_url);
	/* Makes a request and waits for it: done is called once before it returns (may be NULL: no synchronous requests). */
	int (*request_sync)(void *context, const struct bind_request *request, bind_request_done done, void *done_context);
	/*
	 * Reads a script a worker imports, waited for: its bytes, the URL it came from, its Content-Type and status, and in
	 * *disclosure (a BIND_SCRIPT_*) what may be told of its errors (may be NULL: none can be read).  0 or an errno value.
	 */
	int (*import_script)(void *context, struct bind_window *window, const char *href, struct wb_buffer *bytes, struct wb_buffer *final_url,
	    struct wb_buffer *mime, int *status, int *disclosure);
	/*
	 * The elements at a point of the viewport, from the top (struct dom_node *, as layout_hit_elements lists them, not
	 * retargeted), and in *target the element a click there targets (NULL when none).  ENOENT when the point is outside the viewport or the page has no layout (nothing is there, not even the
	 * root element); another error when the list cannot be made.  Unless all is set, only the first element and the target
	 * are wanted (the rest of the list may be left out).
	 */
	int (*elements_at)(void *context, double x, double y, int all, struct wb_vector *elements, struct dom_node **target);
	/* The same for a frame's document, in that window's own layout. */
	int (*child_elements_at)(void *context, struct bind_window *window, double x, double y, int all, struct wb_vector *elements, struct dom_node **target);
	/* The same for a frame's document: its laid out width and height, and a scroll its scripts ask for (kept inside the document, in its scroll_x and scroll_y). */
	void (*child_document_size)(void *context, struct bind_window *window, double *width, double *height);
	/*
	 * The same frame's document laid out as it is now, a frame of no width or height too, and the sizes of its query
	 * containers given to its cascade, which retires the styles made with other ones.
	 */
	void (*child_containers_sync)(void *context, struct bind_window *window);
	/*
	 * Gives a style engine of a document's how the digit 0 is measured for the ch unit, and forgets the styles it
	 * keeps when a width changed since they were computed (returns 1 then; may be NULL).  Called on the style thread.
	 */
	int (*zero_refresh)(void *context, struct css_engine *engine, struct dom_document *document);
	/*
	 * Gives one font unit (measure, CSS_FONT_MEASURE_*) of a media query in CSS pixels, by the initial font; negative where
	 * no font tells it (may be NULL).
	 */
	float (*media_font_unit)(void *context, int measure);
	void (*child_scroll_to)(void *context, struct bind_window *window, double x, double y);
	/*
	 * An element's capture of a pointer (BIND_CAPTURE_*): set it, release it, or tell whether it holds it (*answer).  ENOENT
	 * says the pointer is not active, EINVAL that the element is not in a document (may be NULL: no pointer is active).
	 */
	int (*pointer_capture)(void *context, struct dom_element *element, int32_t id, int op, int *answer);
	/* Inserts into the active parser; ENOTSUP when no insertion point exists.  cover is the write's (vm/gc.h), for the scripts in the text. */
	int (*document_write)(struct vm_cover cover, void *context, const uint16_t *units, size_t length);
	/*
	 * Opens the document's stream: 0 with *replace 0 when the active parser is running a script (open then does nothing),
	 * 0 with *replace 1 when there is no active parser (a script-created parser replaces the document), ENOTSUP while the
	 * document's own parse goes on outside its scripts (may be NULL: ENOTSUP).
	 */
	int (*document_open)(void *context, int *replace);
	/*
	 * Sets up a script-created parser of a window's document (the page's own, or a frame's, whose parser then already
	 * has the hooks that run inline scripts and load images); NULL: it runs inline scripts only.
	 */
	int (*document_stream_start)(void *context, struct bind_window *window, struct html_parser *parser);
	/*
	 * Runs what follows the end of a script-created parser's input (DOMContentLoaded, the window's load); NULL: none.
	 * cover is the close's (vm/gc.h), for the events, or none where no close gave one.
	 */
	int (*document_stream_end)(struct vm_cover cover, void *context);
	/* Aborts the parse of the window's document that the host runs: 1 when one was running and is aborted, 0 when none was; NULL: none. */
	int (*stop_parser)(void *context, struct bind_window *window);
	/*
	 * Gives up the fetches of the scripts of the window's document, each of which then hears error in a task of its own;
	 * *dropped is set when the document is parsed and its load has not come, which now never does.  0 or ENOMEM; NULL: none.
	 */
	int (*stop_loads)(void *context, struct bind_window *window, int *dropped);
	/*
	 * Fires beforeunload at the documents a frame's window would leave (its own and its frames'), for a navigation a
	 * script of the window makes, while that script runs.  0 or ENOMEM; NULL: none.
	 */
	int (*before_unload)(void *context, struct bind_window *window);
	/* Queues a javascript: URL task on an iframe whose src attribute was set without srcdoc (old_value is the prior src, or NULL); NULL: none. */
	int (*frame_script)(void *context, struct dom_element *element, struct vm_string *old_value);
	/* Replaces an iframe window's document with the HTML string a javascript: URL returned; NULL: none. */
	int (*frame_made)(void *context, struct bind_window *window, const uint16_t *units, size_t length);
	/* A media element's state and what a script asks of it (BIND_MEDIA_*); fills state. */
	int (*media)(void *context, struct dom_element *element, int request, double value, struct bind_media *state);
	/* Appends a media element's time ranges (BIND_MEDIA_BUFFERED, _SEEKABLE or _PLAYED) as pairs of doubles, start and end. */
	int (*media_ranges)(void *context, struct dom_element *element, int which, struct wb_vector *ranges);
	/* Writes a media element's text: which 0 its currentSrc, 1 its error's message. */
	int (*media_text)(void *context, struct dom_element *element, int which, struct wb_buffer *text);
	/* Takes the cues a video shows now in place of those it showed before (may be NULL). */
	int (*media_captions)(void *context, struct dom_element *element, const struct bind_caption *captions, size_t count);
	/* The element's sound goes to the tap from now on; 0, EBUSY or ENOMEM (may be NULL). */
	int (*media_tap)(void *context, struct dom_element *element, struct webaudio_tap *tap);
	/* The MediaSource stores (NULL: no Media Source Extensions; a MediaSource then never attaches). */
	const struct bind_mse_calls *mse;
	/* An <img>'s state (BIND_IMAGE_*); restart loads its source again, a load or error event to follow. */
	int (*image)(void *context, struct dom_element *element, int restart, struct bind_image *state);
	/* Writes the URL an <img> chose from its srcset, sizes and picture (currentSrc); nothing written for none (may be NULL). */
	int (*image_current)(void *context, struct dom_element *element, struct wb_buffer *location);
	/* A canvas's picture changed: resized 1 when its bitmap came, went or changed size (the page is laid out again), 0 when it was only drawn on (painted again; may be NULL). */
	void (*canvas_changed)(void *context, struct dom_element *element, int resized);
	/* The list a canvas is put on while it keeps a spare picture, which the page sweeps (NULL: none). */
	struct canvas_spares *canvas_spares;
	/* The record of the collections the window's heap runs for the pictures' memory (NULL: none are run). */
	struct bind_canvas_reclaim *canvas_reclaim;
	/*
	 * The picture an element gives a canvas to draw (an <img>): its decoded bitmap, or NULL when it has none to draw now
	 * (not loaded yet, or no source).  *flags is set to BIND_PICTURE_BROKEN for an image that failed to load, and
	 * BIND_PICTURE_TAINTED when the picture is of another origin (drawing it makes the canvas's pixels unreadable).  May be NULL.
	 */
	const struct img_bitmap *(*element_bitmap)(void *context, struct dom_element *element, unsigned *flags);
	/*
	 * Draws an <img>'s vector picture at exactly a size in pixels into a new bitmap that the caller releases.
	 * Returns 0, ENOTSUP when the element's picture is no vector one, or another errno value.  May be NULL.
	 */
	int (*element_vector_draw)(void *context, struct dom_element *element, int width, int height, struct img_bitmap *drawn);
	/* The fonts a canvas's text is measured with (may be NULL: none). */
	struct text_system *(*text_system)(void *context);
	/* The style of a view transition pseudo-element of the root (CSS_PSEUDO_ELEMENT_VT_*; name NULL for any) for getComputedStyle; ENOENT for an element that has none. */
	int (*vt_pseudo_style)(void *context, struct dom_element *element, int pseudo, const struct vm_string *name, struct css_style *style);
	/* Tells whether a view transition is active (for :active-view-transition) and its types. */
	void (*view_transition_active)(void *context, int active, struct vm_string **types, size_t count);
	/* A view transition's step: 1 captures the old state, 2 makes the new one and shows the tree, 0 ends it; returns whether it could be made. */
	int (*view_transition)(void *context, int step);
	/*
	 * Notes the change of the elements with a running transition (the next frame computes their styles again); gives how many still
	 * run, and *rest the milliseconds until the next step of the animations that only turn when none does (0: none turns; -1: all of
	 * them are out of sight).
	 */
	int (*animation_tick)(void *context, int *rest);
	/* Samples the scroll timelines of a window's animations, before its frame's callbacks (may be NULL). */
	void (*timeline_tick)(void *context, struct bind_window *window);
	/* Measures the timeline of a script's ScrollTimeline or ViewTimeline: 1 active, 0 inactive, -1 unknown without a layout (may be NULL). */
	int (*script_timeline)(void *context, struct bind_window *window, const struct bind_timeline_query *query, struct bind_timeline_measure *measure);
	/* The element a view timeline of subject scrolls in, or with subject NULL document.scrollingElement; NULL for none (may be NULL). */
	struct dom_element *(*script_timeline_source)(void *context, struct bind_window *window, struct dom_element *subject);
	/* Brings the animations to the window's time between frames, for an animation event a timer sends at it (may be NULL). */
	void (*animation_catch_up)(void *context);
	/*
	 * The time of the animations' clock in milliseconds of the window's clock, which the document's timeline reads: the last frame's
	 * update of the animations, standing still between frames (the window's time when the frames stopped). May be NULL.
	 */
	double (*animation_time)(void *context);
	/* The time an element's @keyframes animation (the index of its name) has run by the page's clock, in seconds; 0 when it has no clock there (may be NULL). */
	int (*animation_elapsed)(void *context, struct dom_element *element, int index, double *elapsed);
	/* Lists the CSS transitions and animations the page runs under root (in composite order), after bringing style and layout up to date. 0 or ENOMEM (may be NULL). */
	int (*css_animations)(void *context, const struct dom_node *root, struct wb_vector *out);
	/* Syncs a single CSS animation or transition by serial (or queries the current stamp when serial is 0): 0 unchanged, 1 found in *out, -1 gone (may be NULL). */
	int (*css_animation_sync)(void *context, struct dom_node *root, uint32_t serial, uint32_t *revision, double *motion_time, struct css_motion_listed *out);
	/* Controls a CSS animation or transition by serial: 0 query elapsed, 1 pause, 2 play, 3 set currentTime (seconds), 4 finish, 5 cancel, 6 hold, 7 start. 0, ENOENT or EINVAL (may be NULL). */
	int (*css_animation_control)(void *context, struct dom_document *document, uint32_t serial, int operation, double time, double *elapsed);
	/* Writes an edge of the animation-range of an element's CSS animation as a script gave it (may be NULL): 0, EINVAL or ENOENT. */
	int (*css_animation_range)(void *context, struct dom_element *element, uint32_t serial, int end, const uint16_t *units, size_t length);
	/* Populates from and to styles with the start and end values of the active CSS transition identified by serial, and reports its property name. 0 or ENOENT (may be NULL). */
	int (*css_transition_endpoints)(void *context, struct dom_document *document, uint32_t serial, struct css_style *from, struct css_style *to, const char **property);
	/*
	 * Sets an element's animation a script gave it (Element.animate) of a number: its keyframes (the text of an @keyframes rule's
	 * block), its timing (no name, no timing function), the easing of its whole iteration, the time it is at (seconds) and the playback
	 * rate that time runs at (negative backwards), which runs (state 1) or is held (2); state 0 ends it.  0 or ENOMEM (may be NULL).
	 */
	int (*script_animation)(void *context, struct dom_element *element, uint32_t id, const uint16_t *keyframes, size_t length, const struct css_animation *timing, const char *easing, double current, double rate, int state);
	/*
	 * Holds an element's script animation of a number at another time (seconds) of its progress timeline, which stands at its
	 * boundary or not; nothing else of it changes.  Gives 1 when it shows another value (may be NULL).
	 */
	int (*script_animation_time)(void *context, struct dom_element *element, uint32_t id, double current, int edge);
	/*
	 * The last change the page's styles saw of a property the prelude moves (by its CSS name) of an element: 1 with a number that tells
	 * it, the seconds its transition has run by the page's clock (0 until its first frame) and the value before it (units the page keeps
	 * until the next change); 0 when none was seen; -1 when the page does not keep them (may be NULL).
	 */
	int (*transition_change)(void *context, struct dom_element *element, const char *name, uint32_t *serial, double *elapsed, const uint16_t **from, size_t *length);
	/* Starts the load of a module (a JSON module when json) a specifier names, resolved against a base URL, for import(); source_flags are the VM_SOURCE_* flags of the script that called import(). Gives a promise of its namespace, or throws. */
	int (*import_module)(void *context, struct bind_window *window, const char *specifier, const char *base, int json, unsigned source_flags, vm_value *promise);
	/*
	 * import_module for an audio worklet's addModule(): credentials (BIND_CREDENTIALS_*) are those of the root and its imports.
	 * The promise resolves with 0 when the module ran and 1 when it could not be fetched, and rejects with what parsing or
	 * linking threw.
	 */
	int (*import_worklet)(void *context, struct bind_window *window, const char *url, int credentials, vm_value *promise);
	/* Writes a wrap=hard textarea's value with line feeds inserted at its visual soft wraps; sets *wrapped to 1 when a box was laid out. */
	int (*textarea_wrapped_value)(void *context, struct dom_element *element, struct wb_units *out, int *wrapped);
	/*
	 * Appends the text of a view transition's pseudo-element by the number the motions keep it by (CSS_PSEUDO_NAMED), in an element's
	 * document: "::view-transition-group(name)".  ENOENT when no transition of it has the number.
	 */
	int (*view_transition_pseudo_name)(void *context, const struct dom_element *element, int pseudo, struct wb_units *units);
	/*
	 * Appends the two keyframes of an @keyframes rule of the user agent for a view transition pseudo-element (the fade, the blending
	 * or a name's group), in an element's document: the declarations at the start, a line break, those at the end.  ENOENT when the
	 * user agent has no rule of the name.
	 */
	int (*view_transition_keyframes)(void *context, const struct dom_element *element, const struct vm_string *name, struct wb_units *units);
	/* Gives the user agent's rules for the pseudo-elements of the view transition shown in a document (length 0: none), which stay the host's. */
	void (*view_transition_rules)(void *context, const struct dom_document *document, const uint16_t **units, size_t *length);
	/* What a script's animation of a view transition pseudo-element (CSS_PSEUDO_ELEMENT_VT_*) of a name gives now, as declarations (empty: nothing). */
	void (*view_transition_style)(void *context, int pseudo, const struct vm_string *name, const char *text);
	/* Tells where the web faces of a document that a font names for a text's code points are (enum bind_fonts_state), fetching those not asked for when start.  0 or ENOMEM. */
	int (*fonts_load)(void *context, struct dom_document *document, const struct css_canvas_font *font, const uint32_t *points, size_t count, int start, int *state);
	/*
	 * Declares for a document the web face of one @font-face rule a script made (css text), with a number that drops it
	 * again (quiet: no page text names it).  0, EINVAL when the text names no face to fetch, or ENOMEM.  fonts_drop
	 * takes that face away again, and fonts_state tells where it is (enum bind_fonts_state).
	 * fonts_state of number 0 tells whether any face of the document is on its way (coming), or else a sheet of it that
	 * may name one (unasked), or neither (in).  file (NULL: none) is the file of a face made from bytes, in place of its src.
	 */
	int (*fonts_declare)(void *context, struct dom_document *document, const uint16_t *units, size_t length, int quiet, const struct bind_font_file *file, uint32_t *id);
	void (*fonts_drop)(void *context, struct dom_document *document, uint32_t id);
	int (*fonts_state)(void *context, struct dom_document *document, uint32_t id, int start);
	/* Lists the active sheet faces of a document in cascade order (struct bind_font_place). */
	int (*fonts_list)(void *context, struct dom_document *document, struct wb_vector *faces);
	/* Writes the family, non-src descriptors, and resolved CSS src list of one sheet face id; ENOENT when absent. */
	int (*fonts_describe)(void *context, struct dom_document *document, uint32_t id, struct wb_units *family, struct wb_units *descriptors, struct wb_units *sources);
	/* Lists the uint32_t ids of active non-quiet faces of a document matching font and text code points. */
	int (*fonts_matching)(void *context, struct dom_document *document, const struct css_canvas_font *font, const uint32_t *points, size_t count, struct wb_vector *ids);
	/*
	 * Notes that the document's set of faces wants to hear of fetches that begin (the page then calls the
	 * function the document keeps for it at its next turn), and gives how many faces of the document's sheets failed.
	 */
	int (*fonts_watch)(void *context, struct dom_document *document);
	/*
	 * The focus of the window's document, which the page keeps (both may be NULL: the window's scripts keep it
	 * themselves).  focused gives a document's active element (the element that has the focus, or the iframe of the
	 * document the focus is in), or NULL (the body stands for it).  The element is not retargeted: one in a shadow
	 * tree is given as it is, and the binding retargets it against the document or shadow root asked about.
	 * focus does what an element's focus() asks (how: BIND_FOCUS_SCRIPT, _SHOWN or _HIDDEN, whether the ring
	 * shows), what a label's click of the mouse does (BIND_FOCUS_MOUSE) or its blur() (BIND_FOCUS_BLUR: the focus
	 * leaves the element if it has it), or moves it into a dialog or a popover that was just shown (BIND_FOCUS_DIALOG,
	 * _POPOVER: to the element of it that takes it, which settles the document's autofocus), or into the element's
	 * document as its window's focus() does (BIND_FOCUS_WINDOW), or to where a fragment navigation went
	 * (BIND_FOCUS_FRAGMENT), or only moves Tab's starting point (BIND_FOCUS_START), or does what blur() does for an
	 * element about to leave its document (BIND_FOCUS_LEAVE).  Nothing happens for an element that cannot be
	 * focused; the events run before focus returns.
	 */
	struct dom_element *(*focused)(void *context, struct dom_document *document);
	int (*focus)(void *context, struct dom_element *element, int how);
	/* Opens the picker of a control, as its showPicker() asks; nothing opens for one that has none (may be NULL). */
	int (*open_picker)(void *context, struct dom_element *element);
	/* Shows why a control is invalid, by the control that a form's check focused (may be NULL: the host shows nothing). */
	int (*validation_message)(void *context, struct dom_element *element, const uint16_t *units, size_t length);
	/* Whether a press with shift is moving the focus to this node, which keeps the selection where it starts (may be NULL). */
	int (*press_extends)(void *context, const struct dom_node *node);
	/*
	 * Gives a text control back the part of its value an undo or a redo changes: count units at at become text, and the selection
	 * is set.  Nothing changes for a control that does not take it now, or whose value was made another since the edit (serial).
	 * 0 or an errno value (NULL: the host has no undo).
	 */
	int (*control_restore)(void *context, struct dom_element *element, size_t at, size_t count, const uint16_t *text, size_t length, size_t start, size_t end, int backward, uint32_t serial);
	/* The frame element of a child window, known from its creation (its scripts may read it at once). */
	struct dom_element *frame;
	/*
	 * The list the window is put on until it is freed (NULL: none), which its frames' windows are put on too: a host
	 * that goes while the heap stays ends them all with it (bind_windows_retire).
	 */
	struct bind_window **windows;
	/*
	 * Gives an iframe's browsing context a thread of its own, before its
	 * first document (0, or why not: it then has none, and its parent goes
	 * on), and ends that thread when the iframe leaves its document (both
	 * may be NULL: the iframe runs on its document's thread).
	 */
	int (*frame_attach)(void *context, struct dom_element *element);
	void (*frame_detach)(void *context, struct dom_element *element);
	/* The frames of the page, in all its agents, and how many it may have (NULL: no bound). */
	struct bind_frame_tally *frame_tally;
	/* How the window reaches windows of other agents (NULL: none are), with its context. */
	const struct bind_remote_calls *remote;
	void *remote_context;
	/* How the window makes workers (NULL: it makes none), with its context. */
	const struct bind_worker_calls *worker;
	void *worker_context;
	/* The authenticators WebAuthn asks (NULL: none; the page then has no PublicKeyCredential). */
	const struct bind_authenticator_calls *authenticator;
	/* The program's clipboard (NULL: none). */
	const struct bind_clipboard_calls *clipboard;
	/* Tells that a classic script (named name; known_inline when it is inline) took microseconds to compile and run (may be NULL). */
	void (*script_time)(void *context, const char *name, int known_inline, int64_t microseconds);
	/*
	 * A <link> of a frame's document (link_sheet): when it names a style sheet in use, that sheet and the ones its @import
	 * rules name are added to engine after the sheets added before it, its href resolved against base (the document's base
	 * URL); a location met the first time is fetched, and the sheets it adds nothing of yet because they are still on
	 * their way (itself, or one it imports) are noted in waits.  sheets_generation changes whenever such a sheet came or
	 * failed; sheets_came then tells whether one of the numbers waits noted did (the frame's cascade is then made again).
	 * A <style> element is asked for too: its own sheet goes in after those its @import rules name, or ENOENT tells that it
	 * may have none.  All may be NULL: a frame's links and @import rules name no sheet.
	 */
	int (*link_sheet)(void *context, struct css_engine *engine, struct dom_element *element, const char *base, struct bind_sheet_waits *waits);
	uint32_t (*sheets_generation)(void *context);
	int (*sheets_came)(void *context, const struct wb_vector *numbers);
	/*
	 * Tells what the sheet of a <link> of the window's document is (a location the host has not met is fetched).  It is
	 * called from the thread that runs the document's scripts only.  May be NULL: no link has a sheet.  0 or ENOMEM.
	 */
	int (*link_sheet_state)(void *context, struct dom_element *element, struct bind_link_state *state);
	/*
	 * Tells what the sheet an @import rule names is, for the sheet of a <style> or <link> element of the window's document
	 * (element is that one).  base is the location of the sheet that holds the rule (NULL: a <style> element's own rule, whose
	 * URL is written against the element's base URL); url is the rule's URL.  A location the host has not met is fetched.  For
	 * LOADED and FAILED the state is as link_sheet_state's and href has the URL the CSSOM shows (no fragment) appended.  Only
	 * the thread that runs the document's scripts calls it.  May be NULL: no @import has a sheet.  0 or ENOMEM.
	 */
	int (*import_sheet_state)(void *context, struct dom_element *element, const char *base, const char *url, struct bind_link_state *state, struct wb_buffer *href);
	/*
	 * A frame's cascade keeps its style engine over the changes of its document, dropping what they reach, instead of
	 * making it again for each (0: made again; the cache of style and layout is off).
	 */
	int keep_styles;
	/*
	 * The transitions and animations of a frame's document (struct bind_motions).  child_motions attaches the window's (made
	 * when it has none) to an engine of its cascade, or with no engine brings it to the clock's time; an engine made to verify
	 * takes them but records no change.  child_rendering tells their events after a rendering update of the frame's window;
	 * child_animation_tick and child_animation_catch_up are animation_tick and animation_catch_up for that window alone, and
	 * child_node_removed forgets what is kept of a subtree that went out of the frame's document.  All may be NULL: frames then
	 * have no transitions or animations.
	 */
	void (*child_motions)(void *context, struct bind_window *window, struct css_engine *engine, int verification);
	void (*child_rendering)(void *context, struct bind_window *window);
	int (*child_animation_tick)(void *context, struct bind_window *window, int *rest);
	void (*child_animation_catch_up)(void *context, struct bind_window *window);
	void (*child_node_removed)(void *context, struct bind_window *window, struct dom_node *node);
};

/*
 * Gives a window the answer of the program to a WebAuthn request of the number id (the page's promise settles).
 * The answer is copied; one for a request the window no longer has is dropped.  Returns 0, ENOENT (no such
 * request) or ENOMEM.
 */
int bind_webauthn_complete(struct bind_window *window, uint64_t id, const struct browser_authenticator_result *result);

/*
 * A pointer event's place and button, for bind_fire_mouse_event and
 * bind_fire_wheel_event: the point in the viewport and in the document,
 * in CSS pixels, the DOM's button number (0 is the main button), the
 * buttons held (the DOM's bit for each), the modifiers held (BIND_MOD_*),
 * a wheel event's distances in pixels, and the UIEvent's detail (a press's,
 * a release's or a click's count of the clicks in a row, 0 for the others).
 */
struct bind_mouse {
	double client_x;
	double client_y;
	double page_x;
	double page_y;
	int button;
	unsigned buttons;
	unsigned modifiers;
	double delta_x;
	double delta_y;
	int detail;
	/* How far the pointer went since the move before, in the units of client_x and client_y; 0 for an event that is no move. */
	double movement_x;
	double movement_y;
	/* A mousedown whose press made the user's activation at its pointerdown already makes none of its own. */
	int press_activated;
};

/*
 * A key event's key, for bind_fire_key_event: the key's value and its
 * physical code as the DOM names them (UTF-8, "a" and "KeyA", "Enter"
 * and "Enter"), whether the key is held and repeating, and the modifiers
 * held (BIND_MOD_*).
 */
struct bind_key {
	const char *key;
	const char *code;
	int repeat;
	/* Whether an input method composes text in the element the key goes to. */
	int composing;
	unsigned modifiers;
};

/* The kinds of a pointer (PointerEvent.pointerType); a constructed event starts with none, whose name is empty. */
#define BIND_POINTER_MOUSE 0
#define BIND_POINTER_TOUCH 1
#define BIND_POINTER_PEN 2
#define BIND_POINTER_NONE 3

/*
 * One of the movements a pointermove stands for: its place in the viewport,
 * in the units of bind_mouse, and when it was made (monotonic microseconds).
 */
struct bind_move {
	double client_x;
	double client_y;
	int64_t made_us;
};

/*
 * The pointer a PointerEvent says it comes from, for bind_fire_pointer_event:
 * its number, its kind (BIND_POINTER_MOUSE, BIND_POINTER_TOUCH or
 * BIND_POINTER_PEN), whether it is the primary pointer of its kind, the
 * size of its contact in CSS pixels, and its pressure from 0 to 1.  moves
 * are the movements a merged pointermove stands for, the oldest first and
 * its own place last (move_count 0: it stands for itself alone); the caller
 * keeps them only for the call.
 */
struct bind_pointer {
	int32_t id;
	int type;
	int primary;
	double width;
	double height;
	double pressure;
	const struct bind_move *moves;
	size_t move_count;
};

struct bind_window;

/* Windows of other agents (remote.c). */
void bind_tape_init(struct bind_tape *tape);
void bind_tape_release(struct bind_tape *tape);
/* Tells whether a tape may be stored: 0 for one that holds a WebAssembly.Module, which only a message carries. */
int bind_tape_stored(const struct bind_tape *tape);
void bind_window_set_remote(struct bind_window *window, const struct bind_remote_calls *calls, void *context, int framed, int parent_is_top);
/* Tells a framed window the origins of the documents of other agents that embed it, nearest first, each ended by LF. */
int bind_window_set_embedder_origins(struct bind_window *window, const char *origins, size_t length);

/*
 * Writes the origins location.ancestorOrigins shows a document of an iframe:
 * the parent's, then those the parent's own shows, nearest first, each ended
 * by LF, with those the iframe's referrerpolicy hides as "null".  child is
 * the document's origin.  Returns 0 or ENOMEM.
 */
int bind_frame_ancestor_list(const struct bind_window *parent, const struct dom_element *element, const struct bind_origin *child, struct wb_buffer *out);

/* Gives a window the list its location.ancestorOrigins shows, made by bind_frame_ancestor_list on its parent's side. */
int bind_window_set_ancestor_list(struct bind_window *window, const char *list, size_t length);

/* Notes the referrerpolicy an iframe has as a load of it begins; inserted: at its insertion, for the load that follows too. */
void bind_frame_container_note(struct dom_element *element, int inserted);

/*
 * Workers (worker.c).  bind_window_set_worker gives a window the calls that
 * make workers (NULL calls: the window makes none, and has no Worker);
 * bind_worker_forget ends the workers of a window that goes.
 * bind_worker_scope makes a window a worker's global, with the end of its
 * pair its messages come to, its name (UTF-8) and its script's URL, and
 * bind_worker_open lets the messages be delivered.
 */
int bind_window_set_worker(struct bind_window *window, const struct bind_worker_calls *calls, void *context);
void bind_worker_forget(struct bind_window *window);
int bind_worker_scope(struct bind_window *window, uint64_t move, const char *name, const char *url, int module);
/* Makes a window the global of an audio worklet, whose end of the pair is move; its URLs are read against url.  The window keeps the seat (audio-worklet.c). */
int bind_worklet_scope(struct bind_window *window, uint64_t move, const char *url, struct webaudio_seat *seat);
/* A worker's script's UTF-8 as UTF-16 units, without a byte order mark (a bad sequence is U+FFFD).  0 or ENOMEM. */
int bind_worker_script_units(const unsigned char *bytes, size_t length, struct wb_units *units);
int bind_worker_open(struct bind_window *window);
int bind_remote_deliver(struct bind_window *window, struct bind_tape *tape, const char *origin, const char *target_origin,
    const struct bind_remote_source *source);
/* The object by which a top-level window sees the one of another view a number names (the same one each time).  0 or a fatal error. */
int bind_opener_proxy(struct bind_window *window, uint64_t number, vm_value *value);
int bind_frame_foreign(struct bind_window *parent, const char *url, size_t length);
struct bind_origin;
struct bind_post;
/* Who asks a frame to go to a fragment of its document. */
#define BIND_FRAGMENT_OWN	0	/* A window of the frame's origin: the entry is replaced when the URL is the same or the document still loads. */
#define BIND_FRAGMENT_FOREIGN	1	/* Another origin's: always a new entry. */
#define BIND_FRAGMENT_REPLACE	2	/* A replace(), or an object's or embed's source: the entry is replaced. */

/*
 * Goes to a fragment of the document a frame's window shows: url is that document's URL with the fragment, how one of
 * BIND_FRAGMENT_*.  *moved: the document went there (0: a listener canceled it).  A listener's exception is dropped.
 * Returns 0, ENOMEM, or a fatal status.
 */
int bind_frame_fragment(struct bind_window *window, const char *url, int how, int *moved);
int bind_window_request_navigation(struct bind_window *window, const struct bind_origin *initiator, const char *referrer, int referrer_policy,
    const char *url, int replace, const char *rules, const struct bind_post *post);
/*
 * Writes the origin a window's requests are made from when it is not the page's own (*given 1): "null" for a document of
 * an opaque origin, or its web origin.  *given is 0 for the page's own window (of a web or file origin) and a document of the file profile.
 */
int bind_window_request_origin(struct bind_window *window, struct wb_buffer *origin, int *given);
int bind_port_deliver(struct bind_window *window, uint64_t id, int64_t seq, struct bind_tape *tape);
int bind_port_deliver_covered(struct vm_cover cover, struct bind_window *window, uint64_t id, int64_t seq, struct bind_tape *tape);
void bind_port_drop(struct bind_window *window, const struct bind_tape *tape);
void bind_frame_retire(struct bind_window *parent, struct dom_element *element);
/*
 * Ends the browsing context of an element that shows no document any more (an
 * <object> or <embed> left showing none): its window is detached and the names
 * and proxies of it are forgotten.  The source the element was loaded from is
 * kept, so that the same failure is not loaded again.
 */
void bind_frame_discard(struct bind_window *parent, struct dom_element *element);
int bind_frame_tally_create(struct bind_frame_tally **tally);
void bind_frame_tally_retain(struct bind_frame_tally *tally);
void bind_frame_tally_release(struct bind_frame_tally *tally);
size_t bind_frame_tally_count(struct bind_frame_tally *tally);
void bind_frame_leave(struct dom_element *element);

/* The window (window.c). */
/* The picture a canvas element shows (its context's bitmap), or NULL when it has none now; only reads (canvas.c). */
const struct img_bitmap *bind_canvas_bitmap(const struct dom_element *element);
int bind_window_create(struct vm_realm *realm, struct dom_document *document, const struct bind_host *host, struct bind_window **window);
int bind_document_fonts_settle(struct dom_document *document);
/* Appends the computed value of a property of an element's own style to a text (nothing for one that lists no properties).  0 or ENOMEM. */
int bind_computed_text(struct bind_window *window, struct dom_element *element, const char *property, struct wb_units *out);
/* Explicit primary windows are destroyed here; managed windows belong to GC. */
void bind_window_destroy(struct bind_window *window);
/* Cancels detached context tasks while saved script references remain valid. */
void bind_window_detach(struct bind_window *window);
/* Ends a host's own window and every other on its list (bind_host.windows), as it goes before their heap: they stay as detached windows that ask no host. */
void bind_windows_retire(struct bind_window *own, struct bind_window **windows);

/* Whether an open EventSource is in a host's own window or in a live window of its list (bind_host.windows). */
int bind_windows_event_sources(const struct bind_window *own, const struct bind_window *windows);

/* Whether a lock is held or waited for by a host's own window or a live window of its list (locks.c). */
int bind_windows_holds_locks(struct bind_window *own, struct bind_window *windows);

/* Whether a live window of a host's list (bind_host.windows) has a listener, a handler or its body's attribute for beforeunload (handler.c). */
int bind_windows_hear_unload(struct bind_window *windows);
/* Adds sandboxing flags (those a document's response sets) to a window's, before its document's first script runs. */
void bind_window_sandbox_add(struct bind_window *window, unsigned flags);

/*
 * A document's origin, decided when the document is made and kept with it: a later change of the document's URL
 * (a fragment, a pushed entry) does not change it.
 */
enum bind_origin_kind {
	/* Serialized "null"; the same only as its copies (id). */
	BIND_ORIGIN_OPAQUE = 0,
	/* The profile every local file shares; serialized "null". */
	BIND_ORIGIN_FILE,
	/* scheme://host[:port] of a web URL, or of the web URL a blob: URL names. */
	BIND_ORIGIN_TUPLE
};
#define BIND_ORIGIN_TEXT_MAX 512
struct bind_origin {
	enum bind_origin_kind kind;
	/* Nonzero for an opaque origin made by bind_origin_opaque (0: the same as nothing). */
	uint64_t id;
	/* The tuple's serialization; "null" for the other kinds. */
	char text[BIND_ORIGIN_TEXT_MAX];
};
struct net_url;
/* Makes a new opaque origin, which no other origin (but its copies) is the same as. */
void bind_origin_opaque(struct bind_origin *origin);
/* Makes the origin a URL has: a web URL's tuple, the file profile, a blob: URL's creator's, an opaque one for any other.  Returns 0. */
int bind_origin_of_url(const struct net_url *url, struct bind_origin *origin);
/* Tells whether two origins are the same. */
int bind_origin_same(const struct bind_origin *a, const struct bind_origin *b);
/* Tells whether a URL (an absolute path, or any URL) is of an origin's own: a data: or blob: URL, a local file of the file profile, or a web URL of the tuple. */
int bind_origin_owns_url(const struct bind_origin *origin, const char *url);
/* Tells whether a response is of an origin's own: its URL is, and no redirect on the way changed origin (origin_changes, net_response's count). */
int bind_origin_owns_response(const struct bind_origin *origin, const char *url, int origin_changes);
/* The origin of a window's document. */
const struct bind_origin *bind_window_origin(const struct bind_window *window);
/* Gives a window's document its origin (before its first script runs). */
void bind_window_set_origin(struct bind_window *window, const struct bind_origin *origin);

/* How a document with a fragment directive was loaded (text-target.c). */
struct bind_text_arrival {
	const char *directive;		/* NULL: none */
	const char *initiator;		/* the origin of the document that started it, NULL for the program */
	int user;			/* a user's activation, or the program, stands behind it */
	int program;			/* the program's own (its address field, a bookmark) */
	int history;			/* a traversal or a reload */
	int alone;			/* no other window can reach this one */
	int scrollable_type;		/* text/html or text/plain */
};
/* What may be done with the text a directive names: nothing (it is not looked for), marks alone, or a scroll to it and marks. */
#define BIND_TEXT_REFUSED	0
#define BIND_TEXT_MARK		1
#define BIND_TEXT_SCROLL	2
/*
 * Gives the window the directive its document was loaded with (NULL: none; the window still takes the user's activation
 * the load had), before any script of it runs.  Returns 0 or ENOMEM.
 */
int bind_window_set_text_arrival(struct bind_window *window, const struct bind_text_arrival *arrival);
/* Tells what may be done with that directive (a BIND_TEXT_*). */
int bind_text_target_allowed(const struct bind_window *window, const struct bind_text_arrival *arrival);
/* The sandboxing flags a list of sandbox tokens sets: a sandbox attribute's value, or a policy's sandbox directive's (frame.c). */
unsigned bind_sandbox_tokens_flags(const char *text, size_t length);

/*
 * The Content-Security-Policy of a document (csp.c).  A check asks whether one action the document's policies govern
 * is allowed, says so to the console and with a securitypolicyviolation event, and tells the caller what it may do.
 */
enum bind_csp_kind {
	BIND_CSP_SCRIPT_ELEM,
	BIND_CSP_SCRIPT_ATTR,
	BIND_CSP_EVAL,
	BIND_CSP_STYLE_ELEM,
	BIND_CSP_STYLE_ATTR,
	BIND_CSP_IMG,
	BIND_CSP_FONT,
	BIND_CSP_MEDIA,
	BIND_CSP_CONNECT,
	BIND_CSP_OBJECT,
	BIND_CSP_FRAME,
	BIND_CSP_BASE,
	BIND_CSP_FORM,
	BIND_CSP_JAVASCRIPT_URL,
	/* The making of a Trusted Types policy: the text is its name. */
	BIND_CSP_TRUSTED_POLICY,
	/* A string given to a sink that takes a trusted value: the text is the string. */
	BIND_CSP_TRUSTED_SINK,
	/* The script of a worker the window makes. */
	BIND_CSP_WORKER,
	/* A WebAssembly module compiled from bytes. */
	BIND_CSP_WASM
};

/*
 * What one check asks about: the kind of action, its URL (absolute, UTF-8; NULL for an inline source and for eval),
 * whether the URL is the end of a redirect (its path is not compared then), the inline text (UTF-16) whose hash a
 * policy may name, and the element that asks (its nonce, whether the parser made it, the target of the event), or NULL.
 * asked is the URL a redirected request was made for, which a violation's blockedURI shows (NULL: url is).
 * quiet answers without telling a violation to the console or the page (it is told where the action is first asked).
 * violated, when given, is set to 1 when some policy refuses the action, one that only reports included.
 * policies asks only the first so many of the window's policies, the ones it had when the action was judged (0: all).
 */
struct bind_csp_request {
	enum bind_csp_kind kind;
	const char *url;
	int redirected;
	const uint16_t *text;
	size_t text_length;
	struct dom_element *element;
	const char *asked;
	int quiet;
	int *violated;
	size_t policies;
	/* When set, a violation event's target is the document rather than element (which is still read for its nonce). */
	int target_document;
	/* When given, set to 1 if any policy admitted the action by its nonce (or 'strict-dynamic' for scripts). */
	int *by_nonce;
	/* When has_nonce is nonzero, use nonce (NULL for empty) instead of reading element's live nonce. */
	int has_nonce;
	const char *nonce;
	/* For BIND_CSP_TRUSTED_POLICY: a policy of the name was made before. */
	int duplicate;
	/* For BIND_CSP_TRUSTED_SINK: the sink's name, and what the document requires as a sentence. */
	const char *sink;
	const char *requirement;
};

struct net_url;
int bind_csp_add(struct bind_window *window, const char *text, size_t length, int report_only, int from_meta, const char *self);
/* Policies read ahead of the document they govern (for what is fetched before it): they tell nothing of what they refuse. */
struct bind_csp_set;
int bind_csp_set_add(struct bind_csp_set **set, const char *text, size_t length, int from_meta, const char *self);
int bind_csp_set_check(const struct bind_csp_set *set, enum bind_csp_kind kind, const char *url, const char *nonce, size_t nonce_length, int *allowed, struct wb_buffer *rules);
int bind_csp_set_script(const struct bind_csp_set *set, const char *url, const char *nonce, size_t nonce_length, int *allowed, struct wb_buffer *rules);
void bind_csp_set_free(struct bind_csp_set *set);
/* Writes the URL of a request again as the secure one when a policy asks for it (upgrade-insecure-requests): before the URL is checked. */
int bind_csp_upgrade(const struct bind_window *window, struct wb_buffer *url);
int bind_csp_set_upgrade(const struct bind_csp_set *set, struct wb_buffer *url);
int bind_csp_check(struct bind_window *window, const struct bind_csp_request *request, int *allowed, struct wb_buffer *directive);
int bind_csp_check_script(struct bind_window *window, struct dom_element *element, const char *url, const uint16_t *text, size_t text_length, int redirected, int *allowed, int *trusted);
int bind_csp_inherit(struct bind_window *to, const struct bind_window *from, size_t count);
/* Whether a URL's document takes the policies of the document that started its load, having no response of its own. */
int bind_csp_url_inherits(const char *url);
/* A window's policies written for a navigation to carry, and a window put under the carried ones. */
int bind_csp_carry(const struct bind_window *from, struct wb_buffer *out);
int bind_csp_take(struct bind_window *to, const char *carried);
int bind_csp_meta(struct bind_window *window, struct dom_element *meta);
int bind_csp_meta_parsed(void *context, struct dom_element *meta);
void bind_csp_release(struct bind_window *window);
/* A document's style_admitted hook, style element check, and the asking of a tree that was made without a parser that asks. */
int bind_csp_style_attribute(struct dom_document *document, struct dom_element *element, const struct vm_string *text, int *admitted);
int bind_csp_style_element(struct bind_window *window, struct dom_element *element, int *admitted);
int bind_csp_styles_made(struct dom_node *node);
int bind_refresh(struct bind_window *window, const char *content, size_t length);
int bind_csp_list_matches(const char *list, size_t length, const struct net_url *url, const struct net_url *self, int redirected);
/* The window's number when a policy of it has a directive for the kind (a reporting one too), else 0 (also for NULL). */
uint64_t bind_csp_governs(const struct bind_window *window, enum bind_csp_kind kind);
/* The rules a window's enforced policies give for a redirect of an action of a kind (a text for bind_csp_hop_refused; nothing is added when none governs it). */
int bind_csp_hop_rules(const struct bind_window *window, enum bind_csp_kind kind, struct wb_buffer *out);
/* Whether rules refuse a redirect's next URL; reads only its arguments, so it may run on the network thread. */
int bind_csp_hop_refused(const char *rules, const struct net_url *next);
/* Reads an element's current nonce (property slot, else content attribute) into out as UTF-8. */
int bind_csp_element_nonce(struct bind_window *window, struct dom_element *element, struct wb_buffer *out);
/* The rules the redirects of an element's resource (script or stylesheet) are asked of; element may be NULL (no nonce). */
int bind_csp_element_rules(struct bind_window *window, enum bind_csp_kind kind, struct dom_element *element, struct wb_buffer *out);
/* The rules the redirects of an element's resource are asked of, using a pre-read nonce snapshot. */
int bind_csp_element_rules_nonce(struct bind_window *window, enum bind_csp_kind kind, int has_nonce, const char *nonce, struct wb_buffer *out);
/* The rules the redirects of a script are asked of; element is the script element (NULL: an import, which no nonce lets in). */
int bind_csp_script_rules(struct bind_window *window, struct dom_element *element, struct wb_buffer *out);
/* Judges the URL a script's redirects reached (or were refused at) by the rules it was asked for with, and tells of the violations. */
int bind_csp_script_redirected(struct bind_window *window, struct dom_element *element, const char *rules, const char *asked, const char *reached, int *refused);
/* The rules a form's send to a URL carries for its redirects (nothing is added when no policy has a form-action). */
int bind_csp_form_rules(const struct bind_window *window, const char *url, struct wb_buffer *out);
/* Writes the console's line of a form's redirect that was not followed when the window that sent the form cannot be told. */
int bind_csp_form_refused_line(const char *url, struct wb_buffer *out);
/* Tells the window that sent a form (told 0 when it is not among the windows) of a redirect's URL its form-action policies do not allow. */
int bind_csp_form_redirected(struct bind_window *windows, const char *rules, const char *url, int *told);
void bind_window_set_time(struct bind_window *window, double now);
/* Moves the window's time and its frames' (the nested ones too) forward without running a timer or a script. */
void bind_window_advance_time(struct bind_window *window, double now);
void bind_window_set_viewport(struct bind_window *window, int width, int height);
/* The viewport's whole sizes (innerWidth, innerHeight) and its real sizes in CSS pixels (visualViewport, media queries). */
void bind_window_set_viewport_exact(struct bind_window *window, int width, int height, double exact_width, double exact_height);
/* Gives the viewport's real sizes in CSS pixels (the ones bind_window_set_viewport_exact told). */
void bind_window_viewport_exact(const struct bind_window *window, double *width, double *height);
/* The device pixels per CSS pixel (devicePixelRatio); a value that is not positive is 1. */
void bind_window_set_device_scale(struct bind_window *window, double scale);
/* The screen's size in CSS pixels (0 and 0: not known, the viewport stands for it). */
void bind_window_set_screen(struct bind_window *window, int width, int height);
/* The same for the window and the frames nested in its document. */
void bind_window_set_screen_tree(struct bind_window *window, int width, int height);
void bind_window_inherit_screen(struct bind_window *window, const struct bind_window *parent);
/* Makes the <img> children after a <source> of a <picture> choose their picture again (their load or error event follows); 0 for any other node. */
int bind_picture_images_restart(struct bind_window *window, struct dom_node *source);
/* Makes an <img> load again at the next microtask checkpoint (its source, loading mode or picture changed). */
int bind_image_update_queue(struct bind_window *window, struct dom_element *element);
/* Tells whether an <img>'s change waits for the microtask queued for it, which takes it up (nothing else need). */
int bind_image_update_waits(const struct dom_element *element);
/* Fills what a media query of the window is tested against (its viewport, color scheme, resolution, screen and scripting). */
struct css_media_env;
void bind_window_media_env(const struct bind_window *window, struct css_media_env *env);
/* A document's viewport (the document node) or an element was scrolled; user: by the user (its scrollend waits until the scrolls settle), 2 for a scroller that snaps, which comes to rest then (bind_host.scroll_rest), 3 for a step of a scroll that moves by itself (its last step, not 3, brings the scrollend). 0 or ENOMEM. */
int bind_note_scroll(struct dom_node *target, int user);
/* A scroll of an element or of a document that moves by itself starts: a rendering update takes its steps, and its last one brings the scrollend. */
void bind_scroll_motion_begin(struct dom_node *target);
/* The page moved a document's or an element's scroll itself (to keep what it shows in place or within its range): as a script's scroll, but one of the user's under way goes on. 0 or ENOMEM. */
int bind_note_scroll_kept(struct dom_node *target);
/* The person's input on a scroller that snaps was held where it is: the wait for it to settle starts again. */
void bind_note_scroll_held(struct dom_node *target);
/* Asks for a rendering update when an IntersectionObserver watches something in the window and none runs (the scroll, the layout or the document changed). 0 or ENOMEM. */
int bind_intersection_note(struct bind_window *window);
/* Asks for a rendering update when an IntersectionObserver or a ResizeObserver watches something in the window and none runs (the layout or the document changed). 0 or ENOMEM. */
int bind_layout_observer_note(struct bind_window *window);
/* Which IntersectionObservers bind_intersection_frame_note asks for: those with the implicit root, and those whose root is in another document. */
#define BIND_WATCH_IMPLICIT 1U
#define BIND_WATCH_FOREIGN 2U
/* Asks for a rendering update when an IntersectionObserver of the window that measures against what is outside its document (which: BIND_WATCH_*) watches something and none runs. 0 or ENOMEM. */
int bind_intersection_frame_note(struct bind_window *window, unsigned which);
/* What the host is told of a window: its document changed (BIND_FRAMES_CHANGED), or it or an element of it scrolled (BIND_FRAMES_SCROLLED). */
#define BIND_FRAMES_SCROLLED 0
#define BIND_FRAMES_CHANGED 1
/* Scrolls so that an element is in view as focus() does (its scroll containers, document and frames, centered where it is out of view, to the nearer edge where it is partly in it). */
void bind_scroll_focus_into_view(struct bind_window *window, struct dom_element *element);
/* Brings the caret (the focus end of the window's selection) into view, moving to the nearest edge; nothing selected moves nothing. */
void bind_scroll_caret_into_view(struct bind_window *window);
/* Brings a place in a document's text into view as focus() does an element: centered where it is out of view, to the nearer edge where it is partly in it. */
void bind_scroll_place_into_view(struct bind_window *window, struct dom_node *node, uint32_t offset);
/* Makes the window's selection run from one point to another. */
int bind_selection_span(struct bind_window *window, struct dom_node *start, uint32_t start_offset, struct dom_node *end, uint32_t end_offset);
void bind_window_set_color_scheme(struct bind_window *window, int dark);
/* Tells the window, and the frames nested in its document, whether the program's window is fullscreen (timer.c). */
void bind_window_set_window_fullscreen(struct bind_window *window, int fullscreen);
void bind_window_set_window_fullscreen_tree(struct bind_window *window, int fullscreen);
void bind_window_set_lazy_pending(struct bind_window *window, size_t count);
void bind_window_set_ready_state(struct bind_window *window, const char *state);
int bind_window_update_ready_state(struct bind_window *window, const char *state);
int bind_window_update_ready_state_covered(struct vm_cover cover, struct bind_window *window, const char *state);
/* Fire the document's DOMContentLoaded and the window's load, keeping the moments before and after for the navigation entry.  Return the dispatch's status. */
int bind_fire_dom_content_loaded(struct bind_window *window);
int bind_fire_dom_content_loaded_covered(struct vm_cover cover, struct bind_window *window);
int bind_fire_window_load(struct bind_window *window);
int bind_fire_window_load_covered(struct vm_cover cover, struct bind_window *window);
void bind_window_set_load_ended(struct bind_window *window);
/* Tells a window's queued refresh that the load has completed; drops the refresh of a document that is left or stopped. */
int bind_refresh_loaded(struct bind_window *window);
void bind_window_drop_refresh(struct bind_window *window);
/* Scrolls to the text its directive names or else the fragment of the document's URL, after its parse (environment.c). */
int bind_scroll_to_url_fragment(struct bind_window *window, int last, int *present);
void bind_window_set_unloading(struct bind_window *window);
/* Records that the window's page was left or is shown again, firing visibilitychange at its document when the visibility state ("hidden" or "visible") changes. */
int bind_window_set_hidden(struct bind_window *window, int hidden);
/* Records that the view showing the window's page is seen or not, firing visibilitychange at its document when the visibility state changes. */
int bind_window_set_background(struct bind_window *window, int background);
/* The same for a window made while its view is not seen: its document is born hidden, and no event fires. */
void bind_window_start_background(struct bind_window *window);
/* pagereveal: the view holds it until it shows the page; show releases it; arm makes it due again after the back/forward cache. */
void bind_window_reveal_hold(struct bind_window *window);
void bind_window_reveal_show(struct bind_window *window);
void bind_window_reveal_arm(struct bind_window *window);
/* Nonzero broken: a shown view transition cannot go on and is skipped once the next rendering update is done; 0: it has ended (timer.c). */
void bind_window_view_transition_break(struct bind_window *window, int broken);
/* Fires pageswap at a window about to be left for next's document (session.c). */
/* The most types of a view transition across documents handed to the script side. */
#define BIND_TRANSITION_TYPES	16U
int bind_fire_page_swap(struct bind_window *window, struct bind_window *next, int type, int shared, struct vm_string *const *types, size_t type_count,
    int transition, int running, int *live);
/* Settles the view transition pageswap gave (failed: the old state could not be taken). */
int bind_page_swap_done(struct bind_window *window, int failed);
/* The document has a view transition carried to it: its first rendering update runs, and asks the host (transition_reveal). */
void bind_window_reveal_transition(struct bind_window *window);
int bind_fire_frame_page_swap(struct bind_window *window, const char *url, int shared);
/* Unloads the documents of the frames below the window's document (each before its own frames'), then retires them. */
int bind_window_unload_frames(struct bind_window *window);
/* Fires pageshow (show) or pagehide, persisted as asked, at the documents of the frames below the window's document whose page is not showing or is (each before its own frames'). */
int bind_window_frames_page_transition(struct bind_window *window, int show, int persisted);
/* Sets the visibility state of the documents of the frames below the window's document (each before its own frames'). */
int bind_window_frames_set_hidden(struct bind_window *window, int hidden);
/* Records that the view is seen or not at the documents of the frames below the window's document (each before its own frames'). */
int bind_window_frames_set_background(struct bind_window *window, int background);
void bind_window_mark_background(struct bind_window *window, int background);
/* What a running script replaced as document.currentScript (bind_window_enter_script); both are kept alive until bind_window_leave_script. */
struct bind_script_scope {
	struct vm_cell *saved;
	struct vm_cell *running;
};
int bind_window_enter_script(struct bind_window *window, struct dom_element *script, struct bind_script_scope *scope);
void bind_window_leave_script(struct bind_window *window, struct bind_script_scope *scope);
/*
 * Tells a media element's script side what the host saw (BIND_MEDIA_NOTIFY_*
 * with its text); writes the script's answer into *answer (answer may be
 * NULL; 0 without a script).  Returns 0, or ENOMEM; an exception the script
 * throws is reported and taken as 0.
 */
int bind_media_notify(struct bind_window *window, struct dom_element *element, int what, const char *text, int *answer);
/*
 * A video a script waits on (BIND_MEDIA_FRAMES) has a new picture: the next
 * rendering update calls the video frame callbacks.  Writes into *seen the
 * window's time (ms) the picture was seen at.  Returns 0, or ENOMEM.
 */
int bind_video_frame_seen(struct bind_window *window, double *seen);
/*
 * Appends the bytes of the Blob an object URL (blob:...) names to *out: the
 * window's own table is asked first, then those of the in-process frames of
 * the window's origin below its document (parents before children).  Returns 0; ENOENT when the URL names no Blob (revoked,
 * never made, a MediaSource's or another origin's); ENOMEM; or EIO when the script side threw.  Runs script:
 * call it from the page's thread only.
 */
int bind_object_url_bytes(struct bind_window *window, const char *url, struct wb_buffer *out);
/* The same from the tree of the window top (top's own table first), asking only the windows that viewer may reach. */
int bind_object_url_bytes_within(struct bind_window *viewer, struct bind_window *top, const char *url, struct wb_buffer *out);
/* Appends the type of the Blob an object URL names to *out, as bind_object_url_bytes does its bytes. */
int bind_object_url_type(struct bind_window *window, const char *url, struct wb_buffer *out);
/*
 * The Blob a top-level window keeps for the navigation or the new window it asked for before its object URL was
 * revoked: appends its bytes and type when url names it, else returns ENOENT.  Releasing lets it go.
 */
int bind_object_url_kept(const struct bind_window *window, const char *url, struct wb_buffer *bytes, struct wb_buffer *type);
void bind_object_url_kept_release(struct bind_window *window);
/* Borrows active child cascade/viewport until its next DOM mutation; caller roots its Document. */
int bind_window_child_styles(struct bind_window *window, struct css_engine **engine, int *width, int *height);
/* A child's cascade made from nothing apart from its window's own, for a verification; the holder goes with bind_window_child_styles_discard. */
struct bind_style_context;
int bind_window_child_styles_fresh(struct bind_window *window, struct css_engine **engine, struct bind_style_context **holder);
void bind_window_child_styles_discard(struct bind_style_context *holder);
/* A layout's hold of the cascade whose engine it is made with (NULL: not the window's now), and one more hold of one held. */
struct bind_style_context *bind_window_child_styles_hold(struct bind_window *window, const struct css_engine *engine);
void bind_window_child_styles_keep(struct bind_style_context *holder);
struct dom_document *bind_window_child_document(struct bind_window *window);
/* Appends actual inline source for primary or managed-child rendering without DOM mutation. */
int bind_style_sheet_source(struct dom_element *element, struct wb_units *units);
/*
 * What the cascade does with the sheet of a <link> that names location: BIND_SHEET_EDITED (units then has the sheet's text as
 * the CSSOM left it), DISABLED, or ORIGINAL (also when the link has no CSSOM sheet for that location yet).  *sheet gets that
 * CSSOM sheet, or NULL.  Makes no sheet.
 */
int bind_link_sheet_use(struct dom_element *element, const char *location, struct wb_units *units, enum bind_sheet_use *use, struct bind_style_sheet **sheet);
/*
 * The same for the sheet of the @import rule that begins at start in the text parent's sheet is parsed from and names
 * location (parent: the CSSOM sheet of the importing sheet, or NULL when there is none, which uses it as fetched).
 */
int bind_import_sheet_use(struct bind_style_sheet *parent, size_t start, const char *location, struct wb_units *units, enum bind_sheet_use *use, struct bind_style_sheet **sheet);
/* Appends the media text of a <style> or <link> that applies now (the CSSOM's, until the attribute changes); *present says there is one. */
int bind_style_sheet_media(struct dom_element *element, struct wb_units *units, int *present);
int bind_run_script(struct bind_window *window, const uint16_t *source, size_t length, const char *name);
int bind_run_script_covered(struct vm_cover cover, struct bind_window *window, const uint16_t *source, size_t length, const char *name);
/*
 * What a navigation posts: its Content-Type and its body.  One allocation holds
 * the structure and both (free() releases it all), and whoever holds the pointer
 * owns it: the window until the navigation is taken, then the program.
 */
struct bind_post {
	size_t length;
	const char *content_type;
	const unsigned char *body;
};
struct bind_post *bind_post_create(const char *content_type, const unsigned char *body, size_t length);
char *bind_take_navigation(struct bind_window *window, int *replace, int *policy, struct bind_post **post, char **rules);
/* Tells whether a top-level window's script called window.stop() since this was last asked (1, once), else 0: the program gives up the load it started. */
int bind_take_stop(struct bind_window *window);
/* The *replace it gives, instead of 1, for a replacement that asks the server again (a reload, or a declarative refresh of the location itself). */
#define BIND_NAVIGATION_REVALIDATE	2
/* Gives the origin of the window whose script asked for a top-level window's pending navigation when it was another's (1), else 0. */
int bind_navigation_initiator(const struct bind_window *window, struct bind_origin *origin);
/* Tells whether the navigation a top-level window has not handed over yet was asked for by a script without a user's activation (1), else 0. */
int bind_navigation_scripted(const struct bind_window *window);
/*
 * Tells whether that navigation may use a text directive though no activation stands behind it: the document that
 * started it handed on the activation its own load had, which it does once.
 */
int bind_navigation_text_token(const struct bind_window *window);
/* Tells whether it is the window's document's reload by a script, not another navigation (1), else 0. */
int bind_navigation_reload(const struct bind_window *window);
/* Appends the referrer URL given with that navigation (1; empty: none), else 0 (the window's own document's applies). */
int bind_navigation_referrer(const struct bind_window *window, struct wb_buffer *out);
int bind_window_referrer_url(const struct bind_window *window, struct wb_buffer *out);
int bind_window_referrer_policy(const struct bind_window *window);
int bind_document_referrer_policy(struct dom_document *document);
int bind_element_referrer_policy(const struct dom_element *element);
/* Tells whether an element is draggable, as its draggable property says (1), else 0. */
int bind_element_draggable(const struct dom_element *element);
/* Tells what an element's draggable attribute says: 1 for true, 0 for false, -1 for neither (images and links are then dragged by their own nature). */
int bind_element_draggable_set(const struct dom_element *element);
void bind_window_set_referrer_policy(struct bind_window *window, int policy);
/* Keeps what a response's Permissions-Policy header (its values joined with ", ") declares of the window's document (webauthn.c). */
int bind_window_declare_policy(struct bind_window *window, const char *value, size_t length);
/* Keeps the time of the Last-Modified header of the response the document of window came from, in seconds since 1970. */
void bind_document_set_last_modified(struct bind_window *window, int64_t seconds);
/* Sets the HTTP status code of the response the document of window came from (0: not from an HTTP response). */
void bind_window_set_response_status(struct bind_window *window, int status);
/*
 * The number reserved for a window a page asked for, with how to give it back.  One holder has it at a time: who passes it
 * on sets its own number to 0.  drop may be called on any thread.
 */
struct bind_open_ticket {
	uint64_t number;
	void (*drop)(void *context, uint64_t number);
	void *context;
};
void bind_open_ticket_drop(struct bind_open_ticket *ticket);
/*
 * A new window a top-level window's script asked for: its location (resolved, absolute), its name ("" for _blank),
 * the location of the document that asked ("" for none, as for an opaque one: no Referer is sent from it) and the location
 * its permission to open local files is judged from (base; about:blank for none), that document's origin (as the program's storage names it),
 * the method ("POST" with a body and its content type, else NULL), the sandboxing flags the window is born in, whether
 * it has no opener, the referrer policy (a NET_REFERRER_*) the request was made under, whether window.open()'s features
 * ask for a popup window, the size of its page they ask for in CSS pixels (0 for none), whether the person asked
 * for it in a window behind the page, and the number reserved for the window (none: 0).
 */
struct bind_open_request {
	char *url;
	char *name;
	char *source;
	char *base;
	char *opener_origin;
	char *method;
	char *content_type;
	unsigned char *body;
	size_t body_length;
	unsigned sandbox;
	int noopener;
	int referrer_policy;
	int popup;
	unsigned width;
	unsigned height;
	int background;
	struct bind_open_ticket ticket;
};
int bind_take_open(struct bind_window *window, struct bind_open_request *request);
/*
 * A top-level window's script and its full screen (prelude.c).  The script asks the program to go fullscreen or leave
 * it: the view takes the request (whether there was one; *enter 1 to go fullscreen).  The program's states (enum
 * browser_fullscreen) are given to the window, which the next rendering update takes.  fullscreen_pending: a request
 * waits for the view.  fullscreen_left: the window's document is left, so its script's fullscreen elements and requests
 * are put away with no event; whether it held or had asked for the program's full screen.
 */
int bind_take_fullscreen(struct bind_window *window, int *enter);
int bind_window_fullscreen_pending(const struct bind_window *window);
void bind_window_set_fullscreen(struct bind_window *window, int state);
int bind_window_fullscreen_left(struct bind_window *window);
/*
 * A frame of another agent shown by element, an iframe of a document of this agent, asked to enter full screen (enter 1)
 * or left it (0); permissions are the features its document was given (BIND_PERMISSION_*).  The embedder has already
 * checked that the person pressed it.  Returns 0, or 1 when the request is refused.
 */
int bind_window_fullscreen_frame(struct dom_element *element, unsigned permissions, int enter);
/*
 * The full screen button of a media element's controls.  The first tells whether the element's document may go fullscreen,
 * so that the button shows; the second is a press of it, which makes the element fullscreen or takes it out of it as
 * requestFullscreen and exitFullscreen do, and needs the person's activation as they do.
 */
int bind_fullscreen_button_able(const struct dom_element *element);
void bind_fullscreen_button_press(struct dom_element *element);
/* Tells whether the window's request that waits for the program's answer is one of its frames'. */
int bind_window_fullscreen_relayed(const struct bind_window *window);
void bind_open_request_release(struct bind_open_request *request);
/* Keeps a copy of request on the top-level window; takes the request's ticket when it returns 0 and kept the request. */
int bind_window_request_open(struct bind_window *window, struct bind_open_request *request);
/* Fills the fields of request that come from the window asking: its document's locations (source and base), its origin and the sandboxing flags it passes on (the caller frees source, base and opener_origin). */
int bind_open_request_fill(struct bind_window *requester, struct bind_open_request *request);
/* Sets (on) or clears whether the window is running the listeners of its beforeunload event, in which it may open no windows. */
void bind_window_dismissal(struct bind_window *window, int on);
int bind_navigation_pending(const struct bind_window *window);
int bind_submission_planned(const struct bind_window *window);
/*
 * A top-level window's session history, whose other documents the program keeps.  The program gives the number of
 * entries before and after the window's document (set), reads the document's own entries (own), takes whether the
 * document pushed one since (pushed: the steps after it are dropped) and the steps to another document its
 * history.go() asked for (go: 0 for none, and none while a navigation is asked for, which wins), asks how many
 * entries the document would keep if it were left for a new step now, up to its current one (kept: 0 when it cannot
 * tell), has a document it leaves for a new step drop the entries after that one (leave), and, when it shows the document again at one
 * of its earlier or later entries, has it go there (land: the entry's number among the document's own, from 0; one
 * the document does not have is ignored).  manual tells whether the current entry restores the scroll by hand
 * (scrollRestoration 'manual').
 *
 * A document loaded in place of another (a reload) is handed the other's entries, with their states: copy reads them
 * into a copy that points into neither window's heap (*copy NULL: the new document would start the same without them),
 * and adopt gives them to the new window before any of its scripts runs (traverse: it is a step of the history gone
 * to, not a reload; whole zero: only the current entry's scroll restoration mode; entry: the one among the document's
 * own the new window is at, or -1 for the one it was copied at).  copy_part copies only the entries before the current
 * one (side -1) or after it (side 1).  The copy is the caller's, to release; count, url and current tell how many
 * entries it holds, the URL of one and whether it was the one the document was at.
 */
struct bind_history_copy;
void bind_window_set_history(struct bind_window *window, uint32_t before, uint32_t after);
uint32_t bind_window_history_own(const struct bind_window *window);
uint32_t bind_window_history_at(const struct bind_window *window);
/* Tells a top-level window that its page is shown (shown nonzero), from when on it hears the activations of frames of other agents, or put away. */
void bind_window_activation_hear(struct bind_window *window, int shown);
/* A user's press or key reached a window's document (or a frame in it): the program's Back and Forward stop at each of its entries. */
void bind_window_history_touch(struct bind_window *window);
/* Whether one did. */
int bind_window_history_touched(const struct bind_window *window);
/* Whether a key's press is such a touch: not Escape, not a modifier alone, not with Alt or Meta, not the keys of Back and Forward. */
int bind_key_touches_history(const char *key, unsigned modifiers);
/* Whether a mouse button's press is one (a DOM button number): every button but Back and Forward. */
int bind_button_touches_history(int button);
int bind_take_history_pushed(struct bind_window *window);
int bind_take_history_go(struct bind_window *window);
int bind_window_history_land(struct bind_window *window, uint32_t entry);
int bind_window_history_leave(struct bind_window *window);
uint32_t bind_window_history_kept(struct bind_window *window);
int bind_window_history_manual(struct bind_window *window);
int bind_window_history_place(struct bind_window *window, double *x, double *y);
/* Whether the document's response asked for it to load at its top (Document-Policy: force-load-at-top), and saying so. */
int bind_window_loads_at_top(const struct bind_window *window);
void bind_window_set_load_at_top(struct bind_window *window, int load_at_top);
int bind_window_history_copy(struct bind_window *window, struct bind_history_copy **copy);
int bind_window_history_copy_part(struct bind_window *window, int side, struct bind_history_copy **copy);
uint32_t bind_history_copy_count(const struct bind_history_copy *copy);
int bind_window_history_adopt(struct bind_window *window, const struct bind_history_copy *copy, int traverse, int whole, int entry);
const char *bind_history_copy_url(const struct bind_history_copy *copy, uint32_t entry);
int bind_history_copy_current(const struct bind_history_copy *copy, uint32_t entry);
void bind_history_copy_release(struct bind_history_copy *copy);
int bind_run_script_source(struct bind_window *window, const uint16_t *source, size_t length, const char *name, int known_inline, int trusted);
int bind_run_script_source_covered(struct vm_cover cover, struct bind_window *window, const uint16_t *source, size_t length, const char *name, int known_inline, int trusted);
/* Runs it as bind_run_script_source does, its text starting on line and in column (1-based) of its document. */
int bind_run_script_at(struct bind_window *window, const uint16_t *source, size_t length, const char *name, int known_inline, int trusted, uint32_t line, uint32_t column);
int bind_run_script_at_covered(struct vm_cover cover, struct bind_window *window, const uint16_t *source, size_t length, const char *name, int known_inline, int trusted, uint32_t line, uint32_t column);
/*
 * What the page may be told of the errors of a script fetched from a URL: what its URL says (told when the URL is of
 * the document's origin), all of them (its CORS judgement let the document's origin read it), or nothing (its fetch
 * went by way of another origin).
 */
#define BIND_SCRIPT_BY_URL 0
#define BIND_SCRIPT_READABLE 1
#define BIND_SCRIPT_MUTED 2
/* Runs a classic script fetched from url (resolved, absolute); disclosure (a BIND_SCRIPT_*) says whether its errors are muted for the page. */
int bind_run_script_external(struct bind_window *window, const uint16_t *source, size_t length, const char *url, int trusted, int disclosure);
int bind_run_script_external_covered(struct vm_cover cover, struct bind_window *window, const uint16_t *source, size_t length, const char *url, int trusted, int disclosure);
/* Runs one prepared ahead (js/prepare.h; borrowed, the caller lets it go) as bind_run_script_external does. */
int bind_run_script_prepared(struct bind_window *window, struct js_prepared *prepared, const char *url, int trusted, int disclosure);
int bind_run_script_prepared_covered(struct vm_cover cover, struct bind_window *window, struct js_prepared *prepared, const char *url, int trusted, int disclosure);
/*
 * Runs a classic script a worker imports from url, as part of the task of the script that imports it: an error is the
 * caller's (VM_THROWN), not reported.  *muted says whether its errors are hidden from the worker.
 */
int bind_run_script_import(struct bind_window *window, const uint16_t *source, size_t length, const char *url, int disclosure, int *muted);
int bind_checkpoint(struct bind_window *window);
/* Writes one property of an element's inline style (window: its document's), as its style.setProperty(name, value) does, with no script run. */
int bind_element_style_put(struct bind_window *window, struct dom_element *element, const char *name, const char *value);
int bind_checkpoint_covered(struct vm_cover cover, struct bind_window *window);
int bind_script_checkpoint(struct vm_cover cover, struct bind_window *window, struct dom_element *script, int *present);
int bind_microtasks_covered(struct vm_cover cover, struct bind_window *window);
/* Judges the text a script element is about to run, when it is not the text that was judged or parsed: puts the text to run in text, or clears *allowed.  Script may run; the caller has rooted the element. */
int bind_trusted_script_text(struct bind_window *window, struct dom_element *script, struct wb_units *text, int *allowed);

/* What a window's close hook has to close: something a close request (Escape) closes, something a press outside does. */
#define BIND_CLOSE_REQUEST	1U
#define BIND_CLOSE_PRESS	2U

unsigned bind_close_needs(const struct bind_window *window);
int bind_close_request(struct bind_window *window, int *handled);
int bind_light_dismiss(struct bind_window *window, struct dom_node *target, int released, double client_x, double client_y);
void bind_window_terminated(struct bind_window *window);
int bind_callback_status(struct bind_window *window, int status, const char *name);
int bind_window_was_terminated(const struct bind_window *window);
void bind_report_exception(struct bind_window *window, vm_value exception);
void bind_report_exception_at(struct bind_window *window, vm_value exception, unsigned line, unsigned column);
void bind_console(struct bind_window *window, int level, const char *text);

/*
 * The threads frames run on (frame.c): the calling thread's runner (the
 * embedder's thread of an iframe, NULL for its page's own thread, set by
 * the thread itself), and the runner of a window and of an element's
 * browsing context (the element's own thread, or its document's).
 */
void bind_set_thread_runner(void *runner);
void *bind_thread_runner(void);
void *bind_window_runner(const struct bind_window *window);
void *bind_element_runner(const struct dom_element *element);

/* The timers (timer.c). */
int bind_next_timer(const struct bind_window *window, double *due);
int bind_run_timers(struct bind_window *window);
int bind_run_timers_covered(struct vm_cover cover, struct bind_window *window);
int bind_run_style_violations(struct bind_window *window);
int bind_frames_waiting(const struct bind_window *window);
int bind_run_presented_frame(struct bind_window *window, int *ran);
int bind_run_presented_frame_covered(struct vm_cover cover, struct bind_window *window, int *ran);

/*
 * Fires the events of a clipboard's command (a BIND_CLIPBOARD_*) for the person (clipboard.c): target is the control the
 * command is for, or NULL (the page's selection, or its body).  data is what is pasted (NULL when there is nothing), which
 * the page can read only in the paste event.  *handled says that nothing is left for the host to do in the control;
 * *left has what the page or its selection puts on the clipboard (nothing when it has no forms), and is the caller's to
 * release.
 */
int bind_clipboard_fire(struct bind_window *window, struct dom_node *target, int command, const struct bind_clipboard_data *data, struct bind_clipboard_data *left, int *handled);

/*
 * Takes what a copy of the page's selection puts on the clipboard, its plain
 * text and its HTML (nothing for an empty selection), into left, which the
 * caller releases (clipboard.c).
 */
int bind_clipboard_selection(struct bind_window *window, struct bind_clipboard_data *left);
/* Makes the read-only DataTransfer of the forms given, for the input events of a paste; *transfer stays NULL where the window has no hook.  The caller keeps it alive. */
int bind_clipboard_transfer(struct bind_window *window, const struct bind_clipboard_data *given, struct vm_cell **transfer);

/* What a listener of a drag's event may do with its data: only see the types, read it, or read and write it. */
#define BIND_DRAG_PROTECTED	4
#define BIND_DRAG_READ		2
#define BIND_DRAG_WRITE		1

/*
 * One event of a drag, for bind_drag_fire: its type, what its listeners may
 * do with the data (a BIND_DRAG_*), the operation its dropEffect starts with
 * (one bit: 1 copy, 2 move, 4 link, or 0 for none), whether it goes to what
 * the pointer is over (an effectAllowed nobody set then reads "all"), the
 * pointer, and the relatedTarget (NULL for none).
 */
struct bind_drag_event {
	const char *type;
	int mode;
	unsigned effect;
	int over;
	const struct bind_mouse *mouse;
	struct dom_node *related;
};

/*
 * The data of a drag and its events (clipboard.c).  bind_drag_begin makes
 * the data, with the forms given (NULL: none), in the window the drag starts
 * in; *store is the caller's to keep alive, and NULL where the window has no
 * hook.  bind_drag_fire fires one event at a node of any window of the
 * agent: *effect is the operation its listeners left in dropEffect, *allowed
 * the operations the source allows (the bits 1, 2 and 4 together), and
 * *canceled whether a listener canceled it.  A window with no hook fires
 * nothing, and leaves *effect as it was given and *allowed at 7.
 * bind_drag_forms takes the data as the forms another program is given, into
 * forms, which the caller releases.
 */
int bind_drag_begin(struct bind_window *window, const struct bind_clipboard_data *forms, struct vm_cell **store);
int bind_drag_fire(struct bind_window *window, struct dom_node *target, const struct bind_drag_event *event, struct vm_cell *store, unsigned *effect, unsigned *allowed, int *canceled);
int bind_drag_forms(struct bind_window *window, struct vm_cell *store, struct bind_clipboard_data *forms);
/* Gives a drag's data one form more, of any type but the picture, unless it has that type already (bytes of text as UTF-8; NULs are left out). */
int bind_drag_add(struct bind_window *window, struct vm_cell *store, const char *type, const void *data, size_t length);

/* A file the person chose, read: its name and type as UTF-8, when it was changed, its bytes, and where it was in the folder chosen. */
struct bind_file {
	const char *name;
	const char *type;
	int64_t modified_ms;
	const void *data;
	size_t length;
	/* The path from the folder chosen, the folder's own name first (NULL: chosen by itself). */
	const char *relative;
};

/*
 * Puts the files the person chose (none for an empty folder) into a file input, in place
 * of those it had (clipboard.c); *changed is 0 when they are the ones it had
 * already.  Returns 0 or an error number.
 */
int bind_input_files_choose(struct bind_window *window, struct dom_element *element, const struct bind_file *files, size_t count, int *changed);
/* Gives a drag's data a file (NULL: one whose name and contents are not known yet), which DataTransfer.files and "Files" then show. */
int bind_drag_add_file(struct bind_window *window, struct vm_cell *store, const struct bind_file *file);

/*
 * The edits of an editing host and the moves of the caret in it (the prelude's editing.js holds the same numbers).
 */
#define BIND_EDIT_INSERT	0
#define BIND_EDIT_BACKWARD	1
#define BIND_EDIT_FORWARD	2
#define BIND_EDIT_PARAGRAPH	3
#define BIND_EDIT_LINE_BREAK	4
#define BIND_EDIT_CUT		5
#define BIND_EDIT_INSERT_HTML	6
#define BIND_EDIT_WORD_BACKWARD	7
#define BIND_EDIT_WORD_FORWARD	8
#define BIND_EDIT_PASTE		9
/* The edits of a text control alone, which its undo keeps apart (an input method's text, and the bytes it deletes around the caret). */
#define BIND_EDIT_COMPOSE	10
#define BIND_EDIT_AROUND	11
/* A paste of the clipboard's HTML into a rich editing host; data is the HTML. */
#define BIND_EDIT_PASTE_HTML	12

/*
 * The text of a drag dropped into a host, and the dragged selection taken out
 * of its host for a move.  They name the events' inputType; the prelude's DOM
 * edits them as BIND_EDIT_PASTE and BIND_EDIT_CUT.
 */
#define BIND_EDIT_DROP		13
#define BIND_EDIT_DRAG		14

/* The formatting of what is selected in a rich editing host, each put on or taken off. */
#define BIND_EDIT_BOLD		15
#define BIND_EDIT_ITALIC	16
#define BIND_EDIT_UNDERLINE	17
#define BIND_EDIT_STRIKE	18
/*
 * A paste as BIND_EDIT_PASTE_HTML of HTML that has no plain text beside it: what is selected is taken out when nothing
 * of the HTML would be seen.  HTML refused for its size still changes nothing.
 */
#define BIND_EDIT_PASTE_HTML_ALONE	19

#define BIND_CARET_LEFT		0
#define BIND_CARET_RIGHT	1
#define BIND_CARET_HOME		2
#define BIND_CARET_END		3
#define BIND_CARET_UP		4
#define BIND_CARET_DOWN		5
#define BIND_CARET_WORD_LEFT	6
#define BIND_CARET_WORD_RIGHT	7
#define BIND_CARET_START	8
#define BIND_CARET_FINISH	9
#define BIND_CARET_PARAGRAPH_UP	10
#define BIND_CARET_PARAGRAPH_DOWN	11
#define BIND_CARET_PAGE_UP	12
#define BIND_CARET_PAGE_DOWN	13

/*
 * An editing host's edits, carried out in its window through the prelude.
 * bind_editing_target gives the StaticRange an edit would reach in *range
 * (left alone when the selection is not the host's; the caller keeps the
 * slot a root), bind_editing_apply makes the edit (with the text of an
 * insert or a paste) and says whether the document changed, and
 * bind_editing_move moves the caret or, with extend, the selection's focus.
 */
int bind_editing_target(struct bind_window *window, struct dom_node *host, int edit, struct vm_cell **range);
int bind_editing_apply(struct bind_window *window, struct dom_node *host, int edit, const uint16_t *data, size_t length, int *changed);
int bind_editing_move(struct bind_window *window, struct dom_node *host, int move, int extend, int *moved);

/*
 * An input method's edits of an editing host.  bind_editing_composing_target
 * selects the text composed (first says that a composition starts, with none
 * yet) and gives its StaticRange, or that of what is selected;
 * bind_editing_compose puts a text in its place, with its cursor from begin to
 * cursor (no text takes it out); over says that the text is committed, which
 * leaves the caret at begin and nothing composed.
 * bind_editing_around gives the StaticRange a
 * deletion of bytes of UTF-8 before and after the caret would reach, around
 * the composed text while composing says there is one (left alone when there
 * is nothing to delete), and bind_editing_remove_around makes it.  Each slot
 * of a range is a root of the caller's.
 */
int bind_editing_composing_target(struct bind_window *window, struct dom_node *host, int first, struct vm_cell **range);
int bind_editing_compose(struct bind_window *window, struct dom_node *host, const uint16_t *data, size_t length, size_t begin, size_t cursor, int over, int *changed);
int bind_editing_around(struct bind_window *window, struct dom_node *host, uint32_t before, uint32_t after, int composing, struct vm_cell **range);
int bind_editing_remove_around(struct bind_window *window, struct dom_node *host, uint32_t before, uint32_t after, int composing, int *changed);

/*
 * The undo of a window's edits, whose history the prelude keeps (editing-undo.js).
 * bind_undo_note records one edit of a text control: at the units at the offset
 * at, removed gave way to inserted; start, end and backward are the selection it
 * found, serial the control's text_serial, and open whether the selection had
 * not moved since the edit before, which the edit may then join.
 * bind_undo_next gives the element whose edit the next undo (redo: the next
 * redo) takes in *element (NULL: none), and bind_undo_apply takes it back or
 * makes it again, *applied saying whether the history still named element.
 * The edits of editing hosts are recorded by the prelude itself.
 */
int bind_undo_note(struct bind_window *window, struct dom_element *element, int kind, size_t at, const uint16_t *removed, size_t removed_length,
    const uint16_t *inserted, size_t inserted_length, size_t start, size_t end, int backward, uint32_t serial, int open);
int bind_undo_next(struct bind_window *window, struct dom_document *document, int redo, struct dom_element **element);
int bind_undo_apply(struct bind_window *window, struct dom_element *element, int redo, int *applied);

/* The composed text of a window's editing host: bind_composition_points gives its start and end, returning 0 without one; bind_composition_clear forgets it. */
int bind_composition_points(struct bind_window *window, struct dom_node **start, uint32_t *start_offset, struct dom_node **end, uint32_t *end_offset);
void bind_composition_clear(struct bind_window *window);

/*
 * The selection of a window's document.  bind_selection_points gives its
 * range's start and end and whether the focus is the start (backward),
 * returning 0 without a selection in the document (its shadow trees
 * included); bind_selection_place collapses it at a point (a press) or
 * empties it (node NULL), bind_selection_focused tells it that an element
 * gets the focus, and bind_selection_text appends its text, all through the
 * prelude.
 * bind_selection_drawn keeps what a paint drew of it (start NULL: nothing),
 * which a later change of the selection is compared with.  bind_selection_point
 * selects with the pointer at a point the engine found, hit being the node the
 * press or the drag is on: how is BIND_SELECT_START (a press or the start of a
 * drag: selectstart, then the caret there; with BIND_SELECT_KEEP, a point in the
 * selection keeps it; with BIND_SELECT_WORD or BIND_SELECT_PARAGRAPH, the word
 * or paragraph there; with BIND_SELECT_EXTEND it is a press with shift, which
 * extends from where the selection started), BIND_SELECT_EXTEND (from the start
 * to the point),
 * BIND_SELECT_DROP (the release of a press that kept the selection: emptied, or
 * in an editing host the caret there) or BIND_SELECT_INSIDE (changes nothing:
 * BIND_SELECT_KEPT when the point is still in the selection the pointer left,
 * else BIND_SELECT_REFUSED), and *answer is a BIND_SELECT_* of what came of it.
 * For a drop, BIND_SELECT_DRAG_POINT keeps the point as where a drop would land
 * (BIND_SELECT_REFUSED when it is inside what is dragged, see
 * BIND_SELECT_DRAG_OWN; nothing changes),
 * BIND_SELECT_DRAG_PUT puts the caret at the point kept, and
 * BIND_SELECT_DRAG_SPAN selects from it to the selection's end (what a drop
 * put in) and forgets it.
 */
#define BIND_SELECT_EXTEND	0x1
#define BIND_SELECT_WORD	0x2
#define BIND_SELECT_PARAGRAPH	0x4
#define BIND_SELECT_START	0x8
#define BIND_SELECT_KEEP	0x10
#define BIND_SELECT_DROP	0x20
#define BIND_SELECT_INSIDE	0x40
#define BIND_SELECT_DRAG_POINT	0x80
#define BIND_SELECT_DRAG_PUT	0x100
#define BIND_SELECT_DRAG_SPAN	0x200
/* With bind_selection_point: BIND_SELECT_KEPT when the point is in the selection, whoever made it, else BIND_SELECT_REFUSED; nothing changes. */
#define BIND_SELECT_HOLDS	0x400
/*
 * With bind_selection_point too.  BIND_SELECT_DRAG_KEEP keeps the selection as
 * what is dragged, as a range the page's changes move along;
 * BIND_SELECT_DRAG_TAKE selects what was kept again and forgets it
 * (BIND_SELECT_REFUSED when nothing of it is left); BIND_SELECT_DRAG_OWN, with
 * BIND_SELECT_DRAG_POINT, says that what is dragged was kept in this window: a
 * point inside it is refused.
 */
#define BIND_SELECT_DRAG_KEEP	0x800
#define BIND_SELECT_DRAG_TAKE	0x1000
#define BIND_SELECT_DRAG_OWN	0x2000

#define BIND_SELECT_DONE	0
#define BIND_SELECT_REFUSED	1
#define BIND_SELECT_KEPT	2

int bind_selection_points(struct bind_window *window, struct dom_node **start, uint32_t *start_offset, struct dom_node **end, uint32_t *end_offset, int *backward);

/*
 * The custom highlights of a window's document (highlight.c): each registered name with its priority, its type (0 highlight,
 * 1 spelling-error, 2 grammar-error) and the count of its ranges, in the order the names were registered.  The name is NULL for
 * one too long to be matched.  bind_highlights_count brings the copy up to date (0 when there is none); what bind_highlights_at
 * and bind_highlights_range give is good until a script or the document changes.  The last two return 0 past the end.
 * bind_highlights_stale says whether bind_highlights_refresh would make the copy again.  bind_highlights_moved, called when a
 * live Range's ends were set, has a window whose highlights hold ranges painted again (window may be NULL).
 */
struct bind_highlight {
	const struct vm_string *name;
	int priority;
	int type;
	size_t ranges;
};

struct bind_highlight_range {
	struct dom_node *start;
	struct dom_node *end;
	uint32_t start_offset;
	uint32_t end_offset;
};

/*
 * The text a URL's text directive named, marked on the window (text-target.c): bind_text_target_apply puts a waiting
 * directive to the document, saying whether to scroll to the first place; the marked places are read by number.
 */
int bind_text_target_apply(struct bind_window *window, int last, int *scroll);
size_t bind_text_target_count(const struct bind_window *window);
int bind_text_target_range(struct bind_window *window, size_t index, struct bind_highlight_range *out);

int bind_highlights_stale(const struct bind_window *window);
void bind_highlights_moved(struct bind_window *window);
int bind_highlights_refresh(struct bind_window *window);
int bind_highlights_count(struct bind_window *window);
int bind_highlights_at(struct bind_window *window, int index, struct bind_highlight *out);
int bind_highlights_range(struct bind_window *window, int index, size_t at, struct bind_highlight_range *out);
int bind_selection_place(struct bind_window *window, struct dom_node *node, uint32_t offset);
int bind_selection_focused(struct bind_window *window, struct dom_node *node);
int bind_selection_text(struct bind_window *window, struct wb_units *text);
int bind_selection_point(struct bind_window *window, struct dom_node *node, uint32_t offset, struct dom_node *hit, int how, int *answer);
void bind_selection_drawn(struct bind_window *window, const struct dom_node *start, uint32_t start_offset, const struct dom_node *end, uint32_t end_offset);

/* Tells whether anybody would hear a paste event fired at target (as bind_clipboard_fire takes it). */
int bind_clipboard_wants_paste(struct bind_window *window, struct dom_node *target, int *wants);

/* The program's answer to a window's write of the clipboard (bind_clipboard_calls.write): 0, or why it is not done. */
int bind_clipboard_written(struct bind_window *window, uint64_t id, int error);
/* The program's answer to a window's read of the clipboard (bind_clipboard_calls.read): 0 with the forms it holds (NULL or none: nothing), or why it is not read (ENOENT: nothing). */
int bind_clipboard_read_done(struct bind_window *window, uint64_t id, int error, const struct bind_clipboard_data *data);

/* Events (event.c). */
int bind_fire_event(struct bind_window *window, struct dom_node *target, const char *type, unsigned flags, int *canceled);
int bind_fire_event_covered(struct vm_cover cover, struct bind_window *window, struct dom_node *target, const char *type, unsigned flags, int *canceled);
int bind_fire_page_transition(struct bind_window *window, const char *type, int persisted);
int bind_fire_page_transition_covered(struct vm_cover cover, struct bind_window *window, const char *type, int persisted);
/*
 * An edit of the user's for bind_fire_input_event: beforeinput or input, its inputType, the text put in (UTF-16; NULL
 * for none), whether an input method composes it, whether a listener can cancel it (a beforeinput only), and the
 * StaticRange the edit reaches (an editing host's beforeinput; NULL: none, kept alive by the caller).
 */
struct bind_input {
	const char *type;
	const char *input_type;
	const uint16_t *data;
	size_t length;
	int composing;
	int cancelable;
	struct vm_cell *target_range;
	struct vm_cell *transfer; /* a paste's dataTransfer, or NULL */
};
/* The events of a text control the user edits: beforeinput and input, textInput, and an input method's composition events (surface-event.c). */
int bind_fire_input_event(struct bind_window *window, struct dom_node *target, const struct bind_input *input, int *canceled);
int bind_fire_text_event(struct bind_window *window, struct dom_node *target, const uint16_t *data, size_t length, int *canceled);
int bind_fire_composition_event(struct bind_window *window, struct dom_node *target, const char *type, const uint16_t *data, size_t length);
/* Whether an event the browser is about to fire at a node is left unmade, as nothing on its path or its window hears its type; it is counted all the same (event.c). */
int bind_event_skip(struct bind_window *window, struct dom_node *target, const char *type);
int bind_event_wanted(struct bind_window *window, struct dom_node *target, const char *type);
int bind_fire_mouse_event(struct bind_window *window, struct dom_node *target, const char *type, const struct bind_mouse *mouse, int *canceled);
int bind_fire_mouse_event_covered(struct vm_cover cover, struct bind_window *window, struct dom_node *target, const char *type, const struct bind_mouse *mouse, int *canceled);
int bind_fire_mouse_event_ex(struct bind_window *window, struct dom_node *target, const char *type, unsigned flags, const struct bind_mouse *mouse, struct dom_node *related, int *canceled);
int bind_fire_mouse_event_ex_covered(struct vm_cover cover, struct bind_window *window, struct dom_node *target, const char *type, unsigned flags, const struct bind_mouse *mouse, struct dom_node *related, int *canceled);
/* How a link is followed (bind_click_follow): by the user, and in a window behind the page. */
#define BIND_CLICK_USER		1
#define BIND_CLICK_APART	2
int bind_click_follow(struct bind_window *window, struct dom_element *element, int user);
int bind_click_activate(struct bind_window *window, struct dom_element *element, const struct bind_mouse *mouse, int selected, int *handled);
int bind_click_made_summary(struct bind_window *window, struct dom_element *details);
int bind_click_targeted(struct dom_element *element);
int bind_target_named(struct dom_element *element, struct dom_element *submitter);
int bind_target_frame(struct dom_element *element, struct dom_element *submitter);
struct dom_element *bind_click_activator(struct dom_node *node);
/* What a click's activation changed before its dispatch (a checkbox or a radio button; element NULL for nothing), which a cancellation restores; the caller roots element and previous. */
struct bind_click_state {
	struct dom_element *element;
	struct dom_element *previous;
	int checked;
	int indeterminate;
};
int bind_click_pre_activate(struct bind_click_state *state, struct dom_element *element);
int bind_click_post_activate(struct bind_window *window, struct bind_click_state *state, int canceled);
int bind_submit_form(struct bind_window *window, struct dom_element *form, struct dom_element *submitter, int user, int *canceled);
int bind_input_sanitize(const struct dom_element *element, struct wb_units *units);
/* What bind_text_selection_tell tells a text control of: select, when something is selected, and selectionchange (html-input.c). */
#define BIND_TEXT_TELL_SELECT	0x1U
#define BIND_TEXT_TELL_CHANGED	0x2U
int bind_text_selection_tell(struct bind_window *window, struct dom_element *element, unsigned what);
/* Judges the pattern and the URL of a control for the style engine's :valid and :invalid (control-check.c; css_engine_set_control_check). */
int bind_control_check(void *context, struct dom_element *element, unsigned *flags);
int bind_control_check_value(struct dom_element *element, const struct wb_units *value, unsigned *flags);
int bind_reset_form(struct bind_window *window, struct dom_element *form, int *canceled);
int bind_element_disabled(struct dom_element *element);

/* The events of the keyboard, the wheel and the focus (input.c).  bind_event_input_time (event.c) tells when the input that runs on this thread was made. */
int bind_fire_key_event(struct bind_window *window, struct dom_node *target, const char *type, const struct bind_key *key, int *canceled);
int bind_fire_key_event_covered(struct vm_cover cover, struct bind_window *window, struct dom_node *target, const char *type, const struct bind_key *key, int *canceled);
void bind_event_input_time(int64_t input_us);
int bind_fire_wheel_event(struct bind_window *window, struct dom_node *target, const struct bind_mouse *mouse, int cancelable, int *canceled);
int bind_fire_wheel_event_covered(struct vm_cover cover, struct bind_window *window, struct dom_node *target, const struct bind_mouse *mouse, int cancelable, int *canceled);
/* Tells whether the page may cancel a wheel turned over a node (a listener that is not passive on the way up to the window). */
int bind_wheel_held(struct bind_window *window, struct dom_node *target);
int bind_fire_focus_event(struct bind_window *window, struct dom_node *target, const char *type, int bubbles, struct dom_node *related);

/* The pointer events (pointer.c); related is the other target of an enter, leave, over or out, or NULL. */
int bind_fire_pointer_event(struct bind_window *window, struct dom_node *target, const char *type, unsigned flags, const struct bind_mouse *mouse, const struct bind_pointer *pointer, struct dom_node *related, int *canceled);
int bind_fire_pointer_event_covered(struct vm_cover cover, struct bind_window *window, struct dom_node *target, const char *type, unsigned flags, const struct bind_mouse *mouse, const struct bind_pointer *pointer, struct dom_node *related, int *canceled);

/*
 * What the loader knew of a fetch that ended, for the window's performance buffer.  The times are the loader's
 * (microseconds of its monotonic clock; 0 for a step that did not happen), as in struct net_timing.  initiator is
 * a fixed text ("link", "script", "img", "css", "fetch", "xmlhttprequest", "iframe", "other"), content_type the
 * type only (NULL for none), and protocol how the response came (0 from the cache or a replay, 1 HTTP/1.1, 2 HTTP/2).
 * timing_allowed is whether the window's origin may see more than when the fetch began and ended.
 */
struct bind_resource_timing {
	const char *name;
	const char *initiator;
	const char *content_type;
	int status;
	uint64_t body_size;
	int protocol;
	int render_blocking;
	int timing_allowed;
	int64_t begun_us;
	int64_t resolved_us;
	int64_t connected_us;
	int64_t secured_us;
	int64_t sent_us;
	int64_t first_byte_us;
	int64_t finished_us;
};

/* Adds a resource entry to a window's performance buffer (environment.c); nothing when the window cannot take one.  Returns 0 or an errno value. */
int bind_performance_resource(struct bind_window *window, const struct bind_resource_timing *resource);

/* The moments of a document's life its navigation entry tells (environment.c). */
enum {
	BIND_MOMENT_DOM_LOADING,
	BIND_MOMENT_DOM_INTERACTIVE,
	BIND_MOMENT_CONTENT_LOADED_START,
	BIND_MOMENT_CONTENT_LOADED_END,
	BIND_MOMENT_DOM_COMPLETE,
	BIND_MOMENT_LOAD_START,
	BIND_MOMENT_LOAD_END,
	BIND_MOMENT_COUNT
};

/* Keeps the window's time as a moment (a BIND_MOMENT_*) of its document, the first time only. */
void bind_performance_moment(struct bind_window *window, int moment);
/* Records the fetch of the window's document for its navigation entry, before its first script runs.  Returns 0 or an errno value. */
int bind_performance_navigation(struct bind_window *window, const struct bind_resource_timing *resource, const char *type);
/* Ends the load event for the navigation entry and tells its observers.  Returns 0 or an errno value. */
int bind_performance_loaded(struct bind_window *window);
/* Records a change of the document's visibility, before its event, and tells the observers of it.  Returns 0 or an errno value. */
int bind_performance_visibility(struct bind_window *window, int hidden);
/* Records first-paint and first-contentful-paint for the window's document and tells observers of paint entries.  Returns 0 or an errno value. */
int bind_performance_paint(struct bind_window *window, double time);

/*
 * Web Audio (web-audio.c).  bind_web_audio_process tells the scripts of a page what its audio contexts came to since
 * the last call; bind_web_audio_busy tells whether a context of the page computes something a script waits for,
 * bind_web_audio_sounding whether one is heard, bind_web_audio_put_away holds the contexts of a page kept for the
 * history (away nonzero) or lets them go on as it is shown again, and bind_web_audio_leave ends every context of a page
 * that goes, without a wait.  host is the page's (bind_host.context).
 */
void bind_web_audio_process(void *host);
int bind_web_audio_busy(void *host);
int bind_web_audio_sounding(void *host);
void bind_web_audio_put_away(void *host, int away);
void bind_web_audio_leave(void *host);

/*
 * The WebAssembly modules scripts wait for while they are compiled away from the page's thread (wasm-compile.c).
 * bind_wasm_process ends those done, bind_wasm_busy tells whether a script of the page waits for one, and
 * bind_wasm_leave lets go of all of a page that goes, without a wait.  host is the page's (bind_host.context).
 */
void bind_wasm_process(void *host);
int bind_wasm_busy(void *host);
void bind_wasm_leave(void *host);

#endif
