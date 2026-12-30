/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The viewer of a PDF document.  See pdf-view.h.
 *
 * The markup is fixed: nothing of the document, its name or its title goes
 * into it.  What the reader tells is written into it by the DOM's calls:
 * the count, the note, whether the password form shows, the label and the
 * size of the box of the pages.  The box is a canvas element whose natural
 * size the document records for the layout (dom_document.pdf_box), since a
 * canvas's attributes cannot say a size as large as a long document's.
 *
 * What the box shows is drawn into the display list by the viewer
 * (dom_document.pdf_paint): a grey ground, the pages white, and the tiles of
 * the pages (pdf/pdf-tiles.h) over the screen and one screen around it, past
 * which a white column stands.  The page's thread asks the tiles that show,
 * puts at most one that came into its record at a time, and has the list
 * painted again when the screen comes near the end of what it draws.
 */

#include "pdf/pdf-view.h"

#include "base/encoding.h"
#include "base/os-net.h"
#include "base/os-time.h"
#include "base/stats.h"
#include "bind/internal.h"
#include "dom/dom.h"
#include "html/html.h"
#include "paint/paint.h"
#include "pdf/pdf-client.h"
#include "pdf/pdf-pages.h"
#include "pdf/pdf-text.h"
#include "pdf/pdf-tiles.h"
#include "vm/vm.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/*
 * The room above the box of the pages (the bar and a gap; the gap alone without the bar) and below it, in CSS
 * pixels, as the markup's style says.
 */
#define VIEW_TOP		52.0
#define VIEW_TOP_BARE		8.0
#define VIEW_BOTTOM		8.0

/* The room at each side of the widest page when the zoom fits the window's width, in CSS pixels. */
#define VIEW_SIDE		8.0

/* The least zoom, and the most the first one takes (a small page in a large window is not made larger). */
#define VIEW_ZOOM_LEAST		0.25
#define VIEW_ZOOM_FIRST_MOST	1.0
#define VIEW_ZOOM_MOST		5.0

/* The window below which the bar of controls is left out, in CSS pixels. */
#define VIEW_BAR_WIDTH_LEAST	240.0
#define VIEW_BAR_HEIGHT_LEAST	160.0

/* The CSS pixels of a point of a page at 100 %. */
#define VIEW_PIXELS_POINT	(96.0 / 72.0)

/* How far an arrow key moves the pages sideways, in CSS pixels. */
#define VIEW_ARROW_STEP		40.0

/* The zoom a second tap in a row gives pages fitted to the window's width. */
#define VIEW_ZOOM_TAPPED	2.0

/* How the zoom grows with a turn of the wheel under Control: a notch of 100 units is one step of about a quarter. */
#define VIEW_WHEEL_ZOOM		0.0022314355131420976

/* How long the zoom must rest before the tiles of the new scale are asked. */
#define VIEW_QUIET_NS		150000000ULL

/* The least distance two fingers of a pinch are taken to be apart, in CSS pixels. */
#define VIEW_PINCH_LEAST	16.0

/* A tap: how far its finger may move and how long it may stay, and how soon and how near a second one must come. */
#define VIEW_TAP_SLOP		10.0
#define VIEW_TAP_NS		500000000ULL
#define VIEW_DOUBLE_TAP_NS	300000000ULL
#define VIEW_DOUBLE_TAP_SLOP	40.0

/* The fingers a viewer follows: those of a pinch. */
#define VIEW_FINGERS		2U

/* How the zoom is chosen. */
#define VIEW_MODE_FIRST		0	/* the width, and never more than 100 % */
#define VIEW_MODE_WIDTH		1
#define VIEW_MODE_PAGE		2
#define VIEW_MODE_CHOSEN	3

/* The sizes asked of the reader at a time. */
#define VIEW_SIZES_ASKED	4096U

/* The longest text written into the viewer, in bytes. */
#define VIEW_TEXT_MAX		160U

/* The sixty-fourths of a pixel in a pixel (a layout_unit's). */
#define VIEW_UNITS_PIXEL	64.0

/* What a width in device pixels may be over a whole number and still be that number, as the tiles take it. */
#define VIEW_WIDTH_SLACK	(1.0 / 256.0)

/* The ground behind the pages, and the pages under their tiles. */
#define VIEW_GROUND		0xff525659U
#define VIEW_PAPER		0xffffffffU

/* The tiles' answers kept until they are put into their records (no more are ever out). */
#define VIEW_RESULTS_MAX	(2U * WB_PDF_TILES_ASKED_MAX)

/* The most tiles of a scale before drawn under one place of a new one. */
#define VIEW_PREVIOUS_MAX	16U

/* The pages whose links are kept, and how far a page's record has come. */
#define VIEW_LINKS_PAGES	32U
#define VIEW_LINKS_NONE		0
#define VIEW_LINKS_ASKED	1
#define VIEW_LINKS_READ		2

/*
 * The text kept for selections: how far a page's has come, the questions out at once, the characters kept before the
 * pages off the screen and outside the selection are let go, the longest copy in bytes, and the selection's colour
 * (the page's own selection's).
 */
#define VIEW_TEXT_ASKED		1
#define VIEW_TEXT_READ		2
#define VIEW_TEXT_ASKED_MAX	8U
#define VIEW_TEXT_TOTAL_MAX	(1U << 20)
#define VIEW_COPY_MAX		(4U << 20)
#define VIEW_SELECTED		0x59338fffU

/* The last wait for readers let go: how long each pause is, and how long the whole wait may be. */
#define VIEW_WAIT_MS		10
#define VIEW_WAIT_NS		2000000000ULL

/* The viewer's page. */
static const char view_markup[] =
	"<!DOCTYPE html>\n<html lang=\"en\">\n<head>\n<meta charset=\"utf-8\">\n<style>\n"
	"body { margin: 0; padding: 52px 0 8px; background: #525659; color: #ffffff; font-family: sans-serif; font-size: 14px; }\n"
	"[hidden] { display: none !important; }\n"
	"#pdf-bar { position: fixed; top: 0; left: 0; right: 0; height: 44px; display: flex; align-items: center; justify-content: center; gap: 8px; background: #323639; }\n"
	"#pdf-page { width: 5em; height: 32px; }\n"
	"#pdf-bar button, #pdf-lock button { min-width: 44px; height: 44px; }\n"
	"#pdf-note { position: fixed; top: 44px; left: 0; right: 0; padding: 8px 16px; background: #fff3c4; color: #33290a; text-align: center; }\n"
	"#pdf-lock { position: fixed; top: 96px; left: 50%; transform: translateX(-50%); display: flex; gap: 8px; margin: 0; padding: 16px; background: #323639; }\n"
	"#pdf-password { height: 40px; }\n"
	"#pdf-pages { display: block; margin: 0 auto; touch-action: pan-x pan-y; }\n"
	"#pdf-bar button:focus-visible, #pdf-page:focus-visible, #pdf-password:focus-visible, #pdf-open:focus-visible { outline: 2px solid #8ab4f8; outline-offset: 2px; }\n"
	/* The pages fill the view and take the focus with no ring round them. */
	"#pdf-pages:focus, #pdf-pages:focus-visible { outline: none; }\n"
	"@media (prefers-color-scheme: light) { #pdf-bar, #pdf-lock { background: #f1f3f4; color: #202124; } }\n"
	"@media (max-width: 420px) { #pdf-count, #pdf-zoom { display: none !important; } #pdf-bar { gap: 2px; } }\n"
	"</style>\n</head>\n<body id=\"pdf-body\">\n"
	"<div id=\"pdf-bar\" role=\"toolbar\" aria-label=\"PDF tools\" title=\"PDF tools\">\n"
	"<input id=\"pdf-page\" type=\"number\" min=\"1\" value=\"1\" aria-label=\"Page number\" title=\"Page number\">\n"
	"<span id=\"pdf-count\" aria-label=\"Number of pages\" title=\"Number of pages\" hidden></span>\n"
	"<button id=\"pdf-out\" type=\"button\" aria-label=\"Zoom out\" title=\"Zoom out\">&#x2212;</button>\n"
	"<span id=\"pdf-zoom\" aria-label=\"Zoom\" title=\"Zoom\">100%</span>\n"
	"<button id=\"pdf-in\" type=\"button\" aria-label=\"Zoom in\" title=\"Zoom in\">+</button>\n"
	"<button id=\"pdf-fit\" type=\"button\" aria-label=\"Fit width\" title=\"Fit width\">Fit width</button>\n"
	"</div>\n"
	"<div id=\"pdf-note\" role=\"status\" hidden></div>\n"
	"<form id=\"pdf-lock\" hidden>\n"
	"<input id=\"pdf-password\" type=\"password\" autocomplete=\"off\" aria-label=\"Password\" title=\"Password\">\n"
	"<button id=\"pdf-open\" type=\"submit\" aria-label=\"Open\" title=\"Open\">Open</button>\n"
	"</form>\n"
	"<canvas id=\"pdf-pages\" tabindex=\"0\" aria-label=\"PDF document\"></canvas>\n"
	"</body>\n</html>\n";

/* The texts the viewer writes, in English. */
#define VIEW_LOCKED		"This PDF is protected by a password."
#define VIEW_WRONG		"The password is wrong."
#define VIEW_FORMAT		"This file is not a PDF document, or it is damaged."
#define VIEW_UNSUPPORTED	"This PDF cannot be shown: it uses a feature the viewer does not read."
#define VIEW_EMPTY		"This PDF has no pages."
#define VIEW_TOO_LARGE		"This PDF is too large to show."
#define VIEW_TOO_MANY		"Too many PDF documents are open."
#define VIEW_LOST		"This PDF was unloaded to make room. Reload it to show it."
#define VIEW_START		"The PDF viewer could not be started."
#define VIEW_CRASHED		"The PDF viewer stopped while reading this document."
#define VIEW_NO_ROOM		"There is no room to load this PDF."
#define VIEW_TRUNCATED		"Only the first %u of %u pages are shown."
#define VIEW_FIT_WIDTH		"Fit width"
#define VIEW_FIT_PAGE		"Fit page"
#define VIEW_COUNT		"/ %u"
#define VIEW_ZOOM		"%u%%"
#define VIEW_BOX_LABEL		"PDF document, %u pages"
#define VIEW_NOT_DRAWN		"Some pages could not be drawn."
#define VIEW_COPY_TOO_LONG	"The selection is too long to copy."

/* The place a viewer was read at, taken before the pages are arranged anew. */
struct view_place {
	int anchored;			/* the view is past the document's top, or a point was given */
	int pointed;			/* the place is a point of the viewport, not the one below the bar */
	double at_x;			/* that point, in CSS pixels of the viewport */
	double at_y;
	uint32_t page;
	double fraction;		/* of the page's height */
	double across;			/* the point's (else the window's middle's) part of the pages' width; below 0: nothing to keep */
	double scroll_y;
};

/* A finger on a viewer's window. */
struct view_finger {
	int used;
	uint32_t contact;
	double x;			/* where it is, in CSS pixels of the viewport */
	double y;
	double down_x;			/* where it went down, and when */
	double down_y;
	uint64_t down_ns;
	int moved;			/* 1: it went too far, or pinched, to be a tap */
	int on_pages;			/* it went down on the box of the pages */
};

/* The links of a page: asked of the reader once, and kept while there is room. */
struct view_links {
	int state;			/* VIEW_LINKS_* */
	uint32_t page;
	uint32_t count;
	struct wb_pdf_link *links;
	char *uris;			/* what the links' uri point into */
	uint64_t used;			/* links_clock when the page was last on the screen */
};

/* The characters of a page, asked of the reader when a selection reaches it. */
struct view_text {
	int state;			/* VIEW_TEXT_* */
	uint32_t page;
	uint32_t count;
	struct wb_pdf_character *characters;
};

/* A point of a page, in points as shown. */
struct view_place_text {
	uint32_t page;
	double x;
	double y;
};

/*
 * The selection of the text, kept as the points its two ends were put at, so
 * that it holds while the text comes and the zoom changes, and the copy of it
 * under way.
 */
struct view_selection {
	int anchored;			/* a press or select all gave it its ends */
	int set;			/* text is selected */
	int all;			/* the whole document */
	int unit;			/* WB_PDF_UNIT_*, what its ends reach to */
	struct view_place_text anchor;
	struct view_place_text focus;
	int copying;			/* 1: a copy waits for its pages' text */
	uint32_t copy_next;		/* the first page of the copy not asked for yet */
	size_t copy_characters;		/* those read of the pages wholly in the copy */
	int too_long;			/* 1: the note says a copy was too long */
};

/*
 * The viewer of one document.  It holds no cell of the heap: the document
 * is read from the window, a record that outlasts the viewer (the window's
 * detaching lets the viewer go).
 */
struct page_pdf {
	struct page_pdf *next;
	struct page_pdf **link;		/* the pointer of the list that points at this one */
	struct bind_window *window;
	struct wb_pdf_client *client;
	struct wb_pdf_pages pages;	/* empty until the document opens */
	int state;			/* enum wb_pdf_state, 0 before the first answer */
	int failure;			/* enum wb_pdf_failure */
	int password_wrong;
	int opened;			/* the pages have been made */
	uint32_t pages_total;
	uint32_t asked;			/* the pages whose sizes have been asked */
	double viewport;		/* the window's width the pages were arranged for, in CSS pixels */
	double viewport_height;		/* and its height */
	double scale;			/* and its device pixels in a CSS pixel */

	/* The tiles, and the answers for them not put into their records yet. */
	struct wb_pdf_tiles *tiles;
	struct wb_pdf_tile_result results[VIEW_RESULTS_MAX];
	unsigned results_count;
	int noted;			/* the note says some pages could not be drawn */
	int visible;			/* what the reader was last told */
	double top;			/* the room above the box, in CSS pixels */
	int mode;			/* VIEW_MODE_* */
	double chosen;			/* the zoom of VIEW_MODE_CHOSEN */
	double pan;			/* how far the pages wider than the window are moved across the box, in CSS pixels */
	int bar_off;			/* the fragment asked for no bar */
	uint32_t numbered;		/* the page the number's field says, from 1 */
	uint32_t wanted;		/* the page (from 1) the fragment asked for, held at the view's top; 0: none */
	double wanted_at;		/* where the view was left for that page; below 0: not moved yet */

	/* How the last list drew the pages, in device pixels. */
	struct wb_pdf_tile_view shown;
	struct wb_pdf_tile_area range;	/* the part of the box it drew tiles for */
	double origin_x;		/* the box's place in the document */
	double origin_y;
	double screen_width;		/* the viewport's size then */
	double screen_height;
	double box_height;
	int listed;			/* a list drew the box since the viewer was made */
	int stale;			/* 1: the list no longer draws what is wanted; 2: and the page was told */

	/* The fingers on the window, and the pinch of two of them: what it started from, and where it was put last. */
	struct view_finger fingers[VIEW_FINGERS];
	int pinching;
	int pinch_changed;
	double pinch_distance;
	double pinch_zoom;
	int pinch_mode;
	double pinch_chosen;
	double pinch_x;
	double pinch_y;
	double pinch_last_x;
	double pinch_last_y;
	struct view_place pinch_place;

	/* The tap before, for a second one in a row (tap_ns 0: none). */
	double tap_x;
	double tap_y;
	uint64_t tap_ns;

	/* The end of the rest the zoom needs before tiles are asked (0: none). */
	uint64_t quiet_until;

	/* 1: a password is wanted and its field has not been given the focus yet. */
	int focus_wanted;

	/* The links of the pages on the screen and some before them, and a count of the times they were asked for. */
	struct view_links links[VIEW_LINKS_PAGES];
	uint64_t links_clock;

	/* The text of the pages asked for, in the order of their numbers, its characters and the questions out. */
	struct view_text *texts;
	size_t texts_count;
	size_t texts_room;
	size_t texts_total;
	unsigned texts_asked;
	struct view_selection selection;
};

/* What the list's painting of the tiles works on. */
struct view_painting {
	struct page_pdf *pdf;
	struct paint_list *list;
	int error;
};

static int view_parse(struct dom_document *document);
static void view_release(struct dom_document *document);
static int view_fragment(struct dom_document *document, const char *fragment, size_t length);
static void view_fragment_read(const char *text, size_t length, uint32_t *page, int *toolbar_off);
static void view_bar(struct page_pdf *pdf, struct dom_document *document);
static void view_place_take(struct page_pdf *pdf, struct view_place *place);
static void view_point_take(struct page_pdf *pdf, struct view_place *place, double x, double y);
static double view_box_left(const struct page_pdf *pdf);
static void view_zoom_apply(struct page_pdf *pdf, struct view_place *place, int mode, double zoom);
static void view_zoom_point(struct page_pdf *pdf, int mode, double zoom, double x, double y);
static double view_zoom_held(double zoom);
static struct view_finger *view_finger_find(struct page_pdf *pdf, uint32_t contact);
static void view_finger_down(struct page_pdf *pdf, uint32_t contact, double x, double y, int on_pages);
static void view_finger_lift(struct page_pdf *pdf, struct view_finger *finger, int cancel);
static void view_pinch_begin(struct page_pdf *pdf);
static void view_pinch_move(struct page_pdf *pdf);
static void view_pinch_cancel(struct page_pdf *pdf);
static double view_pinch_apart(const struct page_pdf *pdf);
static void view_tap(struct page_pdf *pdf, double x, double y);
static void view_tiles_ask(struct page_pdf *pdf);
static void view_links_ask(struct page_pdf *pdf);
static struct view_links *view_links_find(struct page_pdf *pdf, uint32_t page);
static struct view_links *view_links_room(struct page_pdf *pdf);
static void view_links_release(struct view_links *record);
static void view_links_answer(struct page_pdf *pdf, struct wb_pdf_answer *answer);
static int view_point_page(const struct page_pdf *pdf, double x, double y, uint32_t *page, double *across, double *down);
static const struct wb_pdf_link *view_link_at(const struct view_links *record, double across, double down);
static void view_link_page(struct page_pdf *pdf, const struct wb_pdf_link *link);
static void view_link_uri(const char *uri, struct wb_buffer *url);
static void view_pages_on_screen(const struct page_pdf *pdf, uint32_t *first, uint32_t *end);
static size_t view_text_place(const struct page_pdf *pdf, uint32_t page);
static struct view_text *view_text_find(const struct page_pdf *pdf, uint32_t page);
static int view_text_ask(struct page_pdf *pdf, uint32_t page);
static void view_text_wanted(struct page_pdf *pdf);
static void view_text_answer(struct page_pdf *pdf, struct wb_pdf_answer *answer);
static void view_text_let_go(struct page_pdf *pdf);
static int view_selection_pages(const struct page_pdf *pdf, uint32_t *first, uint32_t *last);
static int view_selected_range(const struct page_pdf *pdf, uint32_t page, uint32_t *from, uint32_t *to);
static void view_selection_changed(struct page_pdf *pdf);
static void view_selection_anew(struct page_pdf *pdf);
static void view_copy_too_long(struct page_pdf *pdf);
static int view_copy_write(const struct page_pdf *pdf, uint32_t first, uint32_t last, struct wb_buffer *out);
static int view_paint_selection(struct page_pdf *pdf, struct paint_list *list);
static void view_password_send(struct page_pdf *pdf, struct dom_document *document);
static void view_password_clear(struct dom_document *document);
static size_t view_password_utf8(const uint16_t *units, size_t count, char *out, size_t room);
static void view_place_keep(struct page_pdf *pdf, struct dom_document *document, struct view_place *place);
static double view_content_width(const struct page_pdf *pdf);
static double view_box_width(const struct page_pdf *pdf);
static double view_pan_device(const struct page_pdf *pdf);
static void view_pan_set(struct page_pdf *pdf, double pan);
static uint32_t view_current(const struct page_pdf *pdf);
static int view_number(struct page_pdf *pdf, struct dom_document *document, const struct dom_element *focused);
static void view_number_set(struct page_pdf *pdf, struct dom_element *field, uint32_t page);
static void view_zoom(struct page_pdf *pdf, int mode, double zoom);
static void view_zoom_step(struct page_pdf *pdf, int direction);
static void view_go(struct page_pdf *pdf, struct dom_element *field);
static void view_jump(struct page_pdf *pdf);
static void view_free(struct page_pdf *pdf);
static void view_take(struct page_pdf *pdf);
static void view_answer(struct page_pdf *pdf, const struct wb_pdf_answer *answer);
static void view_state(struct page_pdf *pdf, const struct wb_pdf_answer *answer);
static void view_sizes(struct page_pdf *pdf, const struct wb_pdf_answer *answer);
static void view_ask(struct page_pdf *pdf);
static void view_arrange(struct page_pdf *pdf, uint32_t current);
static void view_write(struct page_pdf *pdf, struct dom_document *document);
static const char *view_failure_text(int failure);
static void view_note(struct dom_document *document, const char *text);
static void view_show(struct dom_document *document, const char *id, int shown);
static void view_text(struct dom_document *document, const char *id, const char *text);
static void view_attribute(struct dom_document *document, const char *id, const char *name, const char *value);
static struct dom_element *view_element(struct dom_document *document, const char *id);
static int view_tile_ask(void *context, const struct wb_pdf_tile_request *request);
static int view_tile_cancel(void *context, uint64_t tag);
static int view_tile_take(void *context, struct wb_pdf_tile_result *result);
static void view_tile_answer(struct page_pdf *pdf, struct wb_pdf_answer *answer);
static void view_screen(const struct page_pdf *pdf, double *scale, double *width, double *height, struct wb_pdf_tile_area *visible);
static int view_paint(const struct dom_document *document, struct paint_list *list, const struct paint_box *box);
static void view_measure(struct page_pdf *pdf, const struct paint_box *box);
static int view_paint_ground(struct page_pdf *pdf, struct paint_list *list);
static int view_paint_rect(struct page_pdf *pdf, struct paint_list *list, double left, double top, double width, double height, uint32_t color);
static int view_paint_tile(void *context, const struct wb_pdf_tile_place *place);
static int view_paint_previous(struct view_painting *painting, const struct wb_pdf_tile_place *place);
static int view_paint_record(struct view_painting *painting, const struct wb_pdf_tile_place *place, struct wb_pdf_tile_record *record);
static int view_paint_item(struct view_painting *painting, int kind, const struct img_bitmap *image, double left, double top, double width, double height);
static int view_range_short(const struct page_pdf *pdf);
static void view_client_timed(uint64_t began);

/* The tiles of a viewer are the reader's. */
static const struct pdf_tile_maker view_maker = {
	view_tile_ask,
	view_tile_cancel,
	view_tile_take
};

/*
 * Makes a window's empty document the viewer of a PDF.
 */
int
pdf_view_attach(
	struct bind_window *window,
	struct dom_document *document,
	struct wb_buffer *body,
	const char *location,
	struct page_pdf **list,
	const void *owner,
	void (*wake)(void *context),
	void *context)
{
	struct page_pdf *pdf;
	struct dom_element *box;
	struct vm_string *mime;
	int error;

	/* The location is not read here: its fragment comes to the document as the page's does (view_fragment). */
	UNUSED_PARAMETER(location);

	/*
	 * A window that was in use keeps the access scripts were given to it, a detached one would never let its
	 * reader go, and the markup goes into an empty document.
	 */
	if (window->detached || document->pdf != NULL || document->node.first_child != NULL)
		return EINVAL;

	/* No script runs, and the document has an origin of its own. */
	bind_window_sandbox_add(window, BIND_SANDBOX_ALL);

	/* The fixed markup, as the document. */
	error = view_parse(document);
	if (error != 0)
		return error;

	/* The type the document says it is. */
	mime = vm_string_from_utf8(document->heap, "application/pdf", strlen("application/pdf"));
	if (mime == NULL)
		return ENOMEM;
	document->resource_mime = mime;
	dom_node_barrier(&document->node, mime);

	/* The box of the pages, empty until the document opens. */
	box = view_element(document, "pdf-pages");
	if (box == NULL)
		return ENOMEM;
	document->pdf_box = box;
	dom_node_barrier(&document->node, box);
	document->pdf_box_width = 0;
	document->pdf_box_height = 0;
	dom_note_change(&box->node, DOM_CHANGE_STATE, NULL, NULL);

	/* The viewer's record, its tiles and its reader. */
	pdf = calloc(1, sizeof(*pdf));
	if (pdf == NULL)
		return ENOMEM;
	pdf->window = window;
	pdf->top = VIEW_TOP;
	error = wb_pdf_client_create(body, owner, wake, context, &pdf->client);
	if (error != 0) {
		free(pdf);
		if (error == ENOMEM || error == EINVAL)
			return error;

		/* No reader: the document says why (a full table of readers reads as too many). */
		if (error == EAGAIN || error == EMFILE)
			view_note(document, VIEW_TOO_MANY);
		else
			view_note(document, VIEW_START);
		return 0;
	}
	error = wb_pdf_tiles_create(&view_maker, pdf, &pdf->tiles);
	if (error != 0) {
		wb_pdf_client_detach(&pdf->client);
		free(pdf);
		return error;
	}

	/* Into the page's list, and the document. */
	pdf->next = *list;
	pdf->link = list;
	if (pdf->next != NULL)
		pdf->next->link = &pdf->next;
	*list = pdf;
	document->pdf = pdf;
	document->pdf_release = view_release;
	document->pdf_paint = view_paint;
	document->pdf_fragment = view_fragment;

	/* The reader starts the helper, unless the document is hidden; a frame's waits until the page saw it show. */
	pdf->visible = !window->hidden && window->frame == NULL;
	wb_pdf_client_set_visible(pdf->client, pdf->visible);

	/* Succeeded: the answers come by wake. */
	return 0;
}

/*
 * Takes what the readers of a page answered.
 */
void
pdf_view_process(
	struct page_pdf *first)
{
	struct page_pdf *pdf;

	/* Each viewer of the page; one whose zoom has rested asks the tiles of the new scale now. */
	for (pdf = first; pdf != NULL; pdf = pdf->next) {
		view_take(pdf);
		if (pdf->quiet_until == 0U || wb_os_monotonic_ns() < pdf->quiet_until)
			continue;
		pdf->quiet_until = 0U;
		if (pdf->visible && pdf->listed && pdf->stale == 0)
			view_tiles_ask(pdf);
	}
}

/*
 * Puts at most one tile that came into its record; returns 1 when one did.
 */
int
pdf_view_apply(
	struct page_pdf *first)
{
	struct page_pdf *pdf;
	struct dom_document *document;
	int changed;

	/* The first viewer that has one, shown. */
	for (pdf = first; pdf != NULL; pdf = pdf->next) {
		if (!pdf->visible)
			continue;
		changed = wb_pdf_tiles_apply(pdf->tiles);
		if (!changed)
			continue;

		/* A page that could not be drawn is noted once. */
		document = pdf->window->document;
		if (!pdf->noted && wb_pdf_tiles_failed(pdf->tiles) && document != NULL && document->pdf == pdf) {
			pdf->noted = 1;
			view_write(pdf, document);
		}
		return 1;
	}

	/* None came. */
	return 0;
}

/*
 * Brings each viewer up to where the screen is: whether it shows, the tiles
 * it asks, and whether the list is to be painted again (which is returned).
 */
int
pdf_view_step(
	struct page_pdf *first,
	int (*seen)(void *context, const struct dom_element *frame),
	void *context,
	const struct dom_element *focused)
{
	struct page_pdf *pdf;
	struct dom_document *document;
	int shown;
	int changed;
	int repaint;

	/* Each viewer of the page. */
	repaint = 0;
	for (pdf = first; pdf != NULL; pdf = pdf->next) {
		document = pdf->window->document;
		if (document == NULL || document->pdf != pdf)
			continue;

		/* Shown when the document is, and for a frame's, when the frame shows. */
		shown = !pdf->window->hidden;
		if (shown && pdf->window->frame != NULL)
			shown = seen(context, pdf->window->frame);
		if (shown != pdf->visible) {
			pdf->visible = shown;
			wb_pdf_client_set_visible(pdf->client, shown);
		}
		if (!shown) {
			wb_pdf_tiles_hide(pdf->tiles);
			continue;
		}
		/* The page at the top, told in its field. */
		changed = view_number(pdf, document, focused);
		if (changed)
			repaint = 1;
		if (!pdf->listed)
			continue;

		/* A list that draws another scale, screen or too little around it is painted again. */
		if (pdf->stale == 0 && view_range_short(pdf))
			pdf->stale = 1;
		if (pdf->stale == 1) {
			pdf->stale = 2;
			repaint = 1;
			if (pdf->window->frame != NULL && document->pdf_box != NULL)
				dom_note_change(&document->pdf_box->node, DOM_CHANGE_STATE, NULL, NULL);
		}
		if (pdf->stale != 0)
			continue;
		view_tiles_ask(pdf);
	}

	/* Succeeded: whether the list is to be painted again. */
	return repaint;
}

/*
 * Does what a control of a viewer does.
 */
void
pdf_view_activate(
	struct page_pdf *pdf,
	struct dom_element *element)
{
	struct dom_document *document;
	int mode;

	/* The controls of the viewer's own document. */
	document = pdf->window->document;
	if (document == NULL || document->pdf != pdf)
		return;
	if (element == view_element(document, "pdf-in")) {
		view_zoom_step(pdf, 1);
	} else if (element == view_element(document, "pdf-out")) {
		view_zoom_step(pdf, -1);
	} else if (element == view_element(document, "pdf-fit")) {
		mode = pdf->mode == VIEW_MODE_WIDTH ? VIEW_MODE_PAGE : VIEW_MODE_WIDTH;
		view_zoom(pdf, mode, 0.0);
	} else if (element == view_element(document, "pdf-page")) {
		view_go(pdf, element);
	} else if (element == view_element(document, "pdf-open") || element == view_element(document, "pdf-password")) {
		view_password_send(pdf, document);
	}
}

/*
 * Gives the password field of a viewer of the page's own document that asks
 * for one and has not been given the focus yet, or NULL.
 */
struct dom_element *
pdf_view_focus_take(
	struct page_pdf *first)
{
	struct page_pdf *pdf;
	struct dom_element *field;

	/* A frame's viewer does not take the focus from the page around it. */
	for (pdf = first; pdf != NULL; pdf = pdf->next) {
		if (!pdf->focus_wanted || pdf->window->frame != NULL || pdf->window->document == NULL || pdf->window->document->pdf != pdf)
			continue;
		pdf->focus_wanted = 0;
		field = view_element(pdf->window->document, "pdf-password");
		return field;
	}

	/* None wants it. */
	return NULL;
}

/*
 * Takes a key the viewer has an action for.
 */
int
pdf_view_key(
	struct page_pdf *pdf,
	const char *key,
	unsigned modifiers)
{
	double content;
	double box;
	double step;
	int differs;

	/* Nothing before the pages stand, and nothing with Alt or Meta. */
	if (!pdf->opened || pdf->pages.shown == 0U || (modifiers & (BIND_MOD_ALT | BIND_MOD_META)) != 0U)
		return 0;

	/* Control with the plus, the minus or the zero. */
	if ((modifiers & BIND_MOD_CTRL) != 0U) {
		if (strcmp(key, "+") == 0 || strcmp(key, "=") == 0) {
			view_zoom_step(pdf, 1);
		} else if (strcmp(key, "-") == 0) {
			view_zoom_step(pdf, -1);
		} else if (strcmp(key, "0") == 0) {
			view_zoom(pdf, VIEW_MODE_WIDTH, 0.0);
		} else {
			return 0;
		}
		return 1;
	}

	/* The arrows across, when the pages are wider than the window. */
	differs = strcmp(key, "ArrowLeft");
	step = -VIEW_ARROW_STEP;
	if (differs != 0) {
		differs = strcmp(key, "ArrowRight");
		step = VIEW_ARROW_STEP;
	}
	if (differs != 0)
		return 0;
	content = view_content_width(pdf);
	box = view_box_width(pdf);
	if (content <= box)
		return 0;
	view_pan_set(pdf, pdf->pan + step);
	return 1;
}

/*
 * Carries out a click or a tap at a place of the viewer's viewport, in device
 * pixels, on the box of the pages: a link into the document moves to its
 * place, and one to an http or https URL puts it in url for the caller to
 * open.  Returns 1 when a link was there, 0 when none was.
 */
int
pdf_view_click(
	struct page_pdf *pdf,
	double x,
	double y,
	struct wb_buffer *url)
{
	struct dom_document *document;
	struct view_links *record;
	const struct wb_pdf_link *link;
	double device;
	double across;
	double down;
	uint32_t page;
	int found;

	/* The viewer of the window's document. */
	document = pdf->window->document;
	if (document == NULL || document->pdf != pdf)
		return 0;

	/* The page under the point, in CSS pixels. */
	device = pdf->window->device_scale;
	if (!(device > 0.0))
		device = 1.0;
	found = view_point_page(pdf, x / device, y / device, &page, &across, &down);
	if (!found)
		return 0;

	/* Links not read yet are not followed. */
	record = view_links_find(pdf, page);
	if (record == NULL || record->state != VIEW_LINKS_READ)
		return 0;
	link = view_link_at(record, across, down);
	if (link == NULL)
		return 0;

	/* A place of the document, or a URL for the caller. */
	if (link->uri == NULL)
		view_link_page(pdf, link);
	else
		view_link_uri(link->uri, url);

	/* Succeeded: a link was there. */
	return 1;
}

/*
 * Takes a press on the box of the pages, at a place of the viewer's viewport
 * in device pixels: the selection begins there (by words on the second press
 * in a row, by lines on the third), or with extend its end moves there from
 * where it began.
 */
void
pdf_view_select_press(
	struct page_pdf *pdf,
	double x,
	double y,
	int clicks,
	int extend)
{
	struct view_selection *selection;
	struct view_place_text point;
	double device;
	int found;

	/* The page and the place on it under the point, the nearest page's beside the pages. */
	device = pdf->window->device_scale;
	if (!(device > 0.0))
		device = 1.0;
	found = view_point_page(pdf, x / device, y / device, &point.page, &point.x, &point.y);
	if (!found)
		return;
	view_selection_anew(pdf);
	selection = &pdf->selection;
	if (selection->set)
		view_selection_changed(pdf);

	/* From where it began, or begun here; words and lines are selected at once. */
	if (extend && selection->anchored) {
		selection->focus = point;
		selection->all = 0;
		selection->set = 1;
	} else {
		selection->anchor = point;
		selection->focus = point;
		selection->anchored = 1;
		selection->all = 0;
		selection->set = 0;
		selection->unit = WB_PDF_UNIT_CHARACTER;
		if (clicks == 2)
			selection->unit = WB_PDF_UNIT_WORD;
		if (clicks >= 3)
			selection->unit = WB_PDF_UNIT_LINE;
		if (selection->unit != WB_PDF_UNIT_CHARACTER)
			selection->set = 1;
	}

	/* The text it needs, and what it draws. */
	view_text_wanted(pdf);
	if (selection->set)
		view_selection_changed(pdf);
}

/*
 * Moves the selection's end to a place of the viewer's viewport, in device
 * pixels, as a drag after a press goes.
 */
void
pdf_view_select_drag(
	struct page_pdf *pdf,
	double x,
	double y)
{
	struct view_place_text point;
	double device;
	int found;

	/* Only after a press. */
	if (!pdf->selection.anchored || pdf->selection.all)
		return;
	device = pdf->window->device_scale;
	if (!(device > 0.0))
		device = 1.0;
	found = view_point_page(pdf, x / device, y / device, &point.page, &point.x, &point.y);
	if (!found)
		return;

	/* The end moves, and a copy of what was selected before stops. */
	view_selection_anew(pdf);
	pdf->selection.focus = point;
	pdf->selection.set = 1;
	view_text_wanted(pdf);
	view_selection_changed(pdf);
}

/*
 * Selects the whole document, as far as its pages are shown.
 */
void
pdf_view_select_all(
	struct page_pdf *pdf)
{
	/* Nothing before the pages stand. */
	if (!pdf->opened || pdf->pages.shown == 0U)
		return;
	view_selection_anew(pdf);
	pdf->selection.anchored = 1;
	pdf->selection.set = 1;
	pdf->selection.all = 1;
	pdf->selection.unit = WB_PDF_UNIT_CHARACTER;
	view_text_wanted(pdf);
	view_selection_changed(pdf);
}

/*
 * Says whether text of the viewer is selected: 1 or 0.
 */
int
pdf_view_selected(
	const struct page_pdf *pdf)
{
	/* Succeeded: what the selection says. */
	return pdf->selection.set;
}

/*
 * Begins a copy of the selection: its pages not read yet are asked for, and
 * pdf_view_copy_take gives the text once all are.
 */
void
pdf_view_copy(
	struct page_pdf *pdf)
{
	uint32_t first;
	uint32_t last;
	size_t at;
	int found;

	/* Only something selected. */
	view_selection_anew(pdf);
	found = view_selection_pages(pdf, &first, &last);
	if (!found)
		return;

	/* The characters already read of the pages wholly in it, which alone may make it too long. */
	pdf->selection.copying = 1;
	pdf->selection.copy_next = first;
	pdf->selection.copy_characters = 0U;
	for (at = 0U; at < pdf->texts_count; at++) {
		if (pdf->texts[at].page > first && pdf->texts[at].page < last)
			pdf->selection.copy_characters += pdf->texts[at].count;
	}
	if (pdf->selection.copy_characters > VIEW_COPY_MAX) {
		view_copy_too_long(pdf);
		return;
	}

	/* The rest are asked. */
	view_text_wanted(pdf);
}

/*
 * Gives the text of a copy whose pages are all read, once: 1 with it in text,
 * or 0.  A copy too long is given up with a note in its viewer.
 */
int
pdf_view_copy_take(
	struct page_pdf *first,
	struct wb_buffer *text)
{
	struct page_pdf *pdf;
	uint32_t from;
	uint32_t last;
	int found;
	int error;

	/* The first viewer whose copy is ready. */
	for (pdf = first; pdf != NULL; pdf = pdf->next) {
		if (!pdf->selection.copying)
			continue;
		found = view_selection_pages(pdf, &from, &last);
		if (!found) {
			pdf->selection.copying = 0;
			continue;
		}
		if (pdf->selection.copy_next <= last || pdf->texts_asked != 0U)
			continue;

		/* Written whole, or not given at all; nothing is not put on the clipboard. */
		pdf->selection.copying = 0;
		wb_buffer_clear(text);
		error = view_copy_write(pdf, from, last, text);
		if (error == E2BIG)
			view_copy_too_long(pdf);
		if (error != 0 || text->length == 0U)
			continue;

		/* Succeeded: the text of the copy. */
		return 1;
	}

	/* No copy is ready. */
	return 0;
}

/*
 * Tells whether a viewer's window changed size since its pages were arranged.
 */
int
pdf_view_resized(
	const struct page_pdf *first)
{
	const struct page_pdf *pdf;
	double viewport;
	double height;

	/* Any viewer shown of a window of another width or scale. */
	for (pdf = first; pdf != NULL; pdf = pdf->next) {
		if (!pdf->visible || pdf->window->document == NULL || pdf->window->document->pdf != pdf)
			continue;
		bind_window_viewport_exact(pdf->window, &viewport, &height);
		if (viewport != pdf->viewport || height != pdf->viewport_height || pdf->window->device_scale != pdf->scale)
			return 1;
	}

	/* None changed. */
	return 0;
}

/*
 * Takes what a finger did on a viewer's window; the place is in device
 * pixels of the window's viewport.
 */
int
pdf_view_finger(
	struct page_pdf *pdf,
	int what,
	uint32_t contact,
	double x,
	double y,
	int on_pages)
{
	struct view_finger *finger;
	double device;
	unsigned index;
	int others;
	int cancel;

	/* In CSS pixels. */
	device = pdf->window->device_scale;
	if (!(device > 0.0))
		device = 1.0;
	x /= device;
	y /= device;

	/* Whether another finger is down: the gesture is then the viewer's, not the page's scroll. */
	others = 0;
	for (index = 0U; index < VIEW_FINGERS; index++) {
		if (pdf->fingers[index].used && pdf->fingers[index].contact != contact)
			others = 1;
	}

	/* A finger that goes down is followed while there is room. */
	finger = view_finger_find(pdf, contact);
	if (what == PDF_VIEW_FINGER_DOWN) {
		if (finger == NULL)
			view_finger_down(pdf, contact, x, y, on_pages);
		return others;
	}
	if (finger == NULL)
		return others;

	/* It moves: a pinch follows it, and a finger that went far is no tap. */
	finger->x = x;
	finger->y = y;
	if (hypot(x - finger->down_x, y - finger->down_y) > VIEW_TAP_SLOP)
		finger->moved = 1;
	if (what == PDF_VIEW_FINGER_MOVE) {
		if (pdf->pinching)
			view_pinch_move(pdf);
		return others;
	}

	/* It is lifted or taken away. */
	cancel = what == PDF_VIEW_FINGER_CANCEL;
	view_finger_lift(pdf, finger, cancel);
	return others;
}

/*
 * Reports the document whose viewer follows a finger, or NULL.
 */
struct dom_document *
pdf_view_finger_document(
	const struct page_pdf *first,
	uint32_t contact)
{
	const struct page_pdf *pdf;
	unsigned index;

	/* Each viewer's fingers. */
	for (pdf = first; pdf != NULL; pdf = pdf->next) {
		for (index = 0U; index < VIEW_FINGERS; index++) {
			if (pdf->fingers[index].used && pdf->fingers[index].contact == contact)
				return pdf->window->document;
		}
	}

	/* None has it. */
	return NULL;
}

/*
 * Zooms a viewer for a turn of the wheel under Control, keeping the point
 * under the pointer (in device pixels of the window's viewport).
 */
void
pdf_view_wheel(
	struct page_pdf *pdf,
	double x,
	double y,
	double delta_y)
{
	double device;
	double zoom;

	/* Nothing before the pages stand, or for no turn. */
	if (!pdf->opened || pdf->pages.shown == 0U || !isfinite(delta_y) || delta_y == 0.0)
		return;
	device = pdf->window->device_scale;
	if (!(device > 0.0))
		device = 1.0;

	/* Turned away from the reader zooms in. */
	zoom = view_zoom_held(pdf->pages.zoom * exp(-delta_y * VIEW_WHEEL_ZOOM));
	view_zoom_point(pdf, VIEW_MODE_CHOSEN, zoom, x / device, y / device);
}

/*
 * Reports how long until a viewer's zoom has rested, in milliseconds, or -1.
 */
int
pdf_view_timeout(
	const struct page_pdf *first)
{
	const struct page_pdf *pdf;
	uint64_t now;
	int least;
	int wait;

	/* The soonest of the viewers that wait. */
	least = -1;
	now = wb_os_monotonic_ns();
	for (pdf = first; pdf != NULL; pdf = pdf->next) {
		if (pdf->quiet_until == 0U)
			continue;
		wait = 0;
		if (pdf->quiet_until > now)
			wait = (int)((pdf->quiet_until - now + 999999U) / 1000000U);
		if (least < 0 || wait < least)
			least = wait;
	}

	/* Succeeded: the wait. */
	return least;
}

/*
 * Tells whether a tile that came waits to be put into its record.
 */
int
pdf_view_waiting(
	const struct page_pdf *first)
{
	const struct page_pdf *pdf;

	/* Any viewer shown with an answer kept. */
	for (pdf = first; pdf != NULL; pdf = pdf->next) {
		if (pdf->visible && pdf->results_count != 0U)
			return 1;
	}

	/* None waits. */
	return 0;
}

/*
 * Ends the helpers of a page put away.
 */
void
pdf_view_suspend(
	struct page_pdf *first)
{
	struct page_pdf *pdf;

	/* Each viewer of the page; the bytes, the sizes and the scroll stay. */
	for (pdf = first; pdf != NULL; pdf = pdf->next) {
		wb_pdf_tiles_hide(pdf->tiles);
		wb_pdf_client_suspend(pdf->client);

		/* A password typed and not sent is not kept with the page put away. */
		if (pdf->window->document != NULL && pdf->window->document->pdf == pdf)
			view_password_clear(pdf->window->document);

		/* Fingers on a page put away never lift on it. */
		memset(pdf->fingers, 0, sizeof(pdf->fingers));
		pdf->pinching = 0;
		pdf->tap_ns = 0U;
		pdf->quiet_until = 0U;
	}
}

/*
 * Reports whether a document of the page has to be loaded again.
 */
int
pdf_view_lost(
	const struct page_pdf *first)
{
	const struct page_pdf *pdf;
	int lost;

	/*
	 * The page's own viewer: what it was told, and what the table has decided since.  A frame's is left to
	 * its note, so that the page around it, with its forms and its POST, is not loaded again.
	 */
	for (pdf = first; pdf != NULL; pdf = pdf->next) {
		if (pdf->window->frame != NULL)
			continue;
		if (pdf->failure == WB_PDF_FAILURE_LOST || pdf->failure == WB_PDF_FAILURE_NO_ROOM)
			return 1;
		lost = wb_pdf_client_lost(pdf->client);
		if (lost)
			return 1;
	}

	/* None. */
	return 0;
}

/*
 * Lets the documents of a page shown again be read.
 */
void
pdf_view_resume(
	struct page_pdf *first)
{
	struct page_pdf *pdf;

	/* Each viewer of the page; what was asked and not answered is read again. */
	for (pdf = first; pdf != NULL; pdf = pdf->next)
		wb_pdf_client_resume(pdf->client);
}

/*
 * Lets every viewer of a page go.
 */
void
pdf_view_release_all(
	struct page_pdf **list)
{
	struct page_pdf *pdf;
	struct dom_document *document;

	/* Each viewer goes from the head of the list. */
	while (*list != NULL) {
		pdf = *list;
		document = pdf->window->document;
		if (document != NULL && document->pdf == pdf)
			view_release(document);
		else
			view_free(pdf);
	}

	/* The threads of readers ended by now are joined, without a wait for the others. */
	(void)wb_pdf_client_collect();
}

/*
 * Waits for the readers let go to end.
 */
void
pdf_view_wait_all(
	void)
{
	uint64_t deadline;
	uint64_t now;
	size_t ready;
	unsigned left;
	int error;

	/* Short pauses until none is left, or the two seconds are over. */
	deadline = wb_os_monotonic_ns() + VIEW_WAIT_NS;
	for (;;) {
		left = wb_pdf_client_collect();
		if (left == 0U)
			break;
		now = wb_os_monotonic_ns();
		if (now >= deadline)
			break;
		error = wb_os_poll(NULL, 0U, VIEW_WAIT_MS, &ready);
		if (error != 0)
			break;
	}
}

/* Parses the viewer's markup into an empty document. */
static int
view_parse(
	struct dom_document *document)
{
	struct html_parser *parser;
	struct wb_units units;
	int used;
	int error;

	/* The markup as the parser takes it. */
	wb_units_init(&units);
	error = wb_encoding_decode(WB_ENCODING_UTF_8, (const unsigned char *)view_markup, strlen(view_markup), &units, &used);
	if (error != 0) {
		wb_units_release(&units);
		return error;
	}

	/* Read at once, with no script. */
	document->character_set = WB_ENCODING_UTF_8;
	parser = NULL;
	error = html_parser_create(&parser, document, 0);
	if (error == 0)
		error = html_parser_feed(parser, units.data, units.length);
	if (error == 0)
		error = html_parser_finish(parser);
	if (parser != NULL)
		html_parser_destroy(parser);
	wb_units_release(&units);
	if (error != 0)
		return error;

	/* Succeeded: the document holds the viewer's elements. */
	return 0;
}

/*
 * Lets a document's viewer go: called as the window is detached, as the
 * page goes, and by the document's finalizer, where it waits for nothing and
 * reads no cell of the heap.
 */
static void
view_release(
	struct dom_document *document)
{
	struct page_pdf *pdf;

	/* Nothing to let go a second time. */
	pdf = document->pdf;
	if (pdf == NULL)
		return;

	/* The document forgets it. */
	document->pdf = NULL;
	document->pdf_release = NULL;
	document->pdf_paint = NULL;
	document->pdf_fragment = NULL;
	document->pdf_box = NULL;

	/* The reader and the record go. */
	view_free(pdf);
}

/* Takes a viewer off its page's list, lets its reader go and frees it. */
static void
view_free(
	struct page_pdf *pdf)
{
	unsigned index;
	size_t at;

	/* Off the list. */
	*pdf->link = pdf->next;
	if (pdf->next != NULL)
		pdf->next->link = pdf->link;

	/* The reader ends by itself; the answers kept and the tiles go (those a list draws go with it). */
	wb_pdf_client_detach(&pdf->client);
	while (pdf->results_count != 0U) {
		pdf->results_count--;
		free(pdf->results[pdf->results_count].pixels);
	}
	wb_pdf_tiles_destroy(&pdf->tiles);
	wb_pdf_pages_release(&pdf->pages);
	for (index = 0U; index < VIEW_LINKS_PAGES; index++)
		view_links_release(&pdf->links[index]);
	for (at = 0U; at < pdf->texts_count; at++)
		free(pdf->texts[at].characters);
	free(pdf->texts);
	free(pdf);
}

/* Takes the document's fragment as a place in the PDF (dom_document.pdf_fragment). */
static int
view_fragment(
	struct dom_document *document,
	const char *fragment,
	size_t length)
{
	struct page_pdf *pdf;
	struct view_place place;
	uint32_t page;
	int toolbar_off;

	/* A viewer let go reads none. */
	pdf = document->pdf;
	if (pdf == NULL)
		return 0;

	/* Any other fragment is the document's own. */
	view_fragment_read(fragment, length, &page, &toolbar_off);
	if (page == 0U && !toolbar_off)
		return 0;

	/* The bar, and the page to move to (once the pages stand, when they do not yet). */
	if (toolbar_off) {
		pdf->bar_off = 1;
		view_place_take(pdf, &place);
		view_place_keep(pdf, document, &place);
	}
	if (page != 0U) {
		pdf->wanted = page;
		pdf->wanted_at = -1.0;
		if (pdf->opened)
			view_jump(pdf);
	}

	/* Succeeded: the fragment named a place in the PDF. */
	return 1;
}

/*
 * Reads #page=N (from 1) and #toolbar=0 out of a fragment, whose other keys, separated by '&', are left.  *page gets
 * 0 when there is no page.
 */
static void
view_fragment_read(
	const char *text,
	size_t length,
	uint32_t *page,
	int *toolbar_off)
{
	size_t start;
	size_t end;
	size_t digit;
	uint32_t number;
	int differs;

	*page = 0U;
	*toolbar_off = 0;
	start = 0;
	if (length != 0 && text[0] == '#')
		start = 1;

	/* One key and its value at a time. */
	while (start < length) {
		end = start;
		while (end < length && text[end] != '&')
			end++;

		/* A page number: digits only, held down to the most pages shown. */
		differs = 1;
		if (end - start > 5U)
			differs = memcmp(text + start, "page=", 5);
		if (!differs) {
			number = 0U;
			for (digit = start + 5U; digit < end; digit++) {
				if (text[digit] < '0' || text[digit] > '9')
					break;
				if (number <= WB_PDF_PAGES_SHOWN_MAX)
					number = number * 10U + (uint32_t)(text[digit] - '0');
			}
			if (digit == end)
				*page = number;
		}

		/* The bar left out. */
		differs = 1;
		if (end - start == 9U)
			differs = memcmp(text + start, "toolbar=0", 9);
		if (!differs)
			*toolbar_off = 1;
		start = end + 1U;
	}
}

/* Leaves the bar out when the fragment asked or the window is too small for it, the pages' place kept. */
static void
view_bar(
	struct page_pdf *pdf,
	struct dom_document *document)
{
	double viewport;
	double height;
	double top;
	int off;

	/* A window of no size yet keeps the bar. */
	bind_window_viewport_exact(pdf->window, &viewport, &height);
	off = pdf->bar_off || (viewport > 0.0 && viewport < VIEW_BAR_WIDTH_LEAST) || (height > 0.0 && height < VIEW_BAR_HEIGHT_LEAST);
	top = off ? VIEW_TOP_BARE : VIEW_TOP;
	if (top == pdf->top)
		return;

	/* The room above the box, as the style now says. */
	pdf->top = top;
	view_show(document, "pdf-bar", !off);
	view_attribute(document, "pdf-body", "style", off ? "padding-top: 8px" : "");
	view_attribute(document, "pdf-note", "style", off ? "top: 0" : "");
}

/* Takes the place being read, as a page and a part of it, and the middle across the box. */
static void
view_place_take(
	struct page_pdf *pdf,
	struct view_place *place)
{
	double viewport;
	double height;
	double width;
	double scroll_x;

	/* Nothing is anchored at the document's top or before the pages stand. */
	memset(place, 0, sizeof(*place));
	place->across = -1.0;
	bind_window_scroll(pdf->window, &scroll_x, &place->scroll_y);
	if (!pdf->opened || pdf->pages.shown == 0U)
		return;
	/* The point kept is the one just below the bar: the box starts as far down as the bar reaches. */
	if (place->scroll_y > 0.0) {
		place->anchored = 1;
		wb_pdf_pages_anchor(&pdf->pages, place->scroll_y, &place->page, &place->fraction);
	}

	/* The window's middle across the pages; pages within the window keep their middle. */
	bind_window_viewport_exact(pdf->window, &viewport, &height);
	width = view_content_width(pdf);
	if (width > 0.0)
		place->across = width > viewport ? (pdf->pan + viewport / 2.0) / width : 0.5;
}

/* Takes the point of the viewport (in CSS pixels) as a page, a part of it and a part of the pages' width. */
static void
view_point_take(
	struct page_pdf *pdf,
	struct view_place *place,
	double x,
	double y)
{
	double width;
	double scroll_x;

	/* Nothing before the pages stand. */
	memset(place, 0, sizeof(*place));
	place->across = -1.0;
	place->pointed = 1;
	place->at_x = x;
	place->at_y = y;
	bind_window_scroll(pdf->window, &scroll_x, &place->scroll_y);
	if (!pdf->opened || pdf->pages.shown == 0U)
		return;

	/* The page under the point, and the point's place across the pages. */
	place->anchored = 1;
	wb_pdf_pages_anchor(&pdf->pages, place->scroll_y + y - pdf->top, &place->page, &place->fraction);
	width = view_content_width(pdf);
	if (width > 0.0)
		place->across = (x - view_box_left(pdf) + pdf->pan) / width;
}

/* Arranges the pages anew for the window and the zoom, and puts the place read back where it was. */
static void
view_place_keep(
	struct page_pdf *pdf,
	struct dom_document *document,
	struct view_place *place)
{
	double viewport;
	double height;
	double width;
	double pan;
	double at_x;
	double scroll_x;
	double scroll_y;
	uint32_t page;

	/* A page the fragment asked for is kept among those shown, and moved to instead of the place read. */
	view_bar(pdf, document);
	page = place->page;
	if (pdf->wanted != 0U && pdf->opened) {
		page = pdf->wanted - 1U;
		if (page >= pdf->pages.count)
			page = pdf->pages.count - 1U;
		place->anchored = 0;
	}

	/* The pages at the zoom, then the viewer's elements, and the list painted again. */
	view_arrange(pdf, page);
	view_write(pdf, document);
	if (pdf->listed && pdf->stale == 0)
		pdf->stale = 1;

	/* The page asked for, once the pages stand, and again as their sizes come. */
	view_jump(pdf);
	if (pdf->pages.shown == 0U)
		return;

	/* The place read stays where it was: below the bar (a whole page starts there), or at the point. */
	if (place->anchored) {
		if (pdf->mode == VIEW_MODE_PAGE && !place->pointed)
			place->fraction = 0.0;
		bind_window_scroll(pdf->window, &scroll_x, &scroll_y);
		scroll_y = wb_pdf_pages_place(&pdf->pages, page, place->fraction);
		if (place->pointed)
			scroll_y += pdf->top - place->at_y;
		bind_window_scroll_move(pdf->window, scroll_x, scroll_y);
	}

	/* Across, the middle or the point stays; the pages that now fit are not moved. */
	bind_window_viewport_exact(pdf->window, &viewport, &height);
	width = view_content_width(pdf);
	at_x = place->pointed ? place->at_x : viewport / 2.0;
	pan = pdf->pan;
	if (place->across >= 0.0)
		pan = place->across * width - (at_x - view_box_left(pdf));
	view_pan_set(pdf, pan);
}

/* Reports how wide the pages are drawn, in CSS pixels: a whole number of device pixels. */
static double
view_content_width(
	const struct page_pdf *pdf)
{
	double device;

	/* The widest page at the zoom, taken up to the device pixels it is drawn on. */
	device = pdf->scale > 0.0 ? pdf->scale : 1.0;
	return ceil(pdf->pages.width * device - VIEW_WIDTH_SLACK) / device;
}

/* Reports how wide the box of the pages is: the pages' width, and never more than the window's (the viewer moves them across itself). */
static double
view_box_width(
	const struct page_pdf *pdf)
{
	double width;

	/* A window of no size yet holds the box to nothing less than the pages. */
	width = view_content_width(pdf);
	if (pdf->viewport > 0.0 && width > pdf->viewport)
		width = pdf->viewport;
	return width;
}

/* Reports where the box of the pages starts across the window, in CSS pixels: the pages narrower than it are in its middle. */
static double
view_box_left(
	const struct page_pdf *pdf)
{
	double left;

	/* Never left of the window. */
	left = (pdf->viewport - view_box_width(pdf)) / 2.0;
	return left > 0.0 ? left : 0.0;
}

/* Reports how far the pages are moved across, in device pixels. */
static double
view_pan_device(
	const struct page_pdf *pdf)
{
	double device;

	/* On a whole device pixel, so the tiles keep their own. */
	device = pdf->scale > 0.0 ? pdf->scale : 1.0;
	return floor(pdf->pan * device + 0.5);
}

/* Moves the pages across the box, held within them, and marks the list to be painted again. */
static void
view_pan_set(
	struct page_pdf *pdf,
	double pan)
{
	double most;

	/* Within what reaches past the box. */
	most = view_content_width(pdf) - view_box_width(pdf);
	if (pan > most)
		pan = most;
	if (pan < 0.0)
		pan = 0.0;
	if (pan == pdf->pan)
		return;
	pdf->pan = pan;
	if (pdf->listed && pdf->stale == 0)
		pdf->stale = 1;
}

/* The page at the top of the window below the bar, from 0; the last shown at the end of the document. */
static uint32_t
view_current(
	const struct page_pdf *pdf)
{
	double viewport;
	double height;
	double scroll_x;
	double scroll_y;
	double end;

	/* The page whose part stands pdf->top below the window's top (the box starts pdf->top down the document). */
	bind_window_scroll(pdf->window, &scroll_x, &scroll_y);
	bind_window_viewport_exact(pdf->window, &viewport, &height);
	end = pdf->top + wb_pdf_pages_height(&pdf->pages) + VIEW_BOTTOM - height;
	if (scroll_y > 0.0 && scroll_y >= end - 1.0)
		return pdf->pages.shown - 1U;
	return wb_pdf_pages_at(&pdf->pages, scroll_y + 1.0);
}

/* Writes the number of the page at the top into its field, unless the field is focused; 1 when it changed. */
static int
view_number(
	struct page_pdf *pdf,
	struct dom_document *document,
	const struct dom_element *focused)
{
	struct dom_element *field;
	uint32_t page;

	/* Nothing before the pages stand. */
	if (!pdf->opened || pdf->pages.shown == 0U)
		return 0;
	field = view_element(document, "pdf-page");
	if (field == NULL || field == focused)
		return 0;
	page = view_current(pdf) + 1U;
	if (page == pdf->numbered)
		return 0;
	view_number_set(pdf, field, page);
	return 1;
}

/* Writes a page number, from 1, into the field. */
static void
view_number_set(
	struct page_pdf *pdf,
	struct dom_element *field,
	uint32_t page)
{
	char text[VIEW_TEXT_MAX];
	uint16_t units[VIEW_TEXT_MAX];
	size_t length;
	int error;

	/* The number's digits as the value takes them. */
	(void)snprintf(text, sizeof(text), "%u", (unsigned)page);
	for (length = 0U; text[length] != '\0'; length++)
		units[length] = (uint16_t)(unsigned char)text[length];
	error = dom_control_set_value(field, units, length);
	if (error != 0)
		return;
	pdf->numbered = page;
	dom_note_change(&field->node, DOM_CHANGE_STATE, NULL, NULL);
}

/* Chooses how the zoom is taken, and arranges the pages at it around the place read. */
static void
view_zoom(
	struct page_pdf *pdf,
	int mode,
	double zoom)
{
	struct view_place place;

	/* The pages at the zoom, around the place read below the bar. */
	view_place_take(pdf, &place);
	view_zoom_apply(pdf, &place, mode, zoom);
}

/* Chooses how the zoom is taken around a point of the viewport, in CSS pixels. */
static void
view_zoom_point(
	struct page_pdf *pdf,
	int mode,
	double zoom,
	double x,
	double y)
{
	struct view_place place;

	/* The pages at the zoom, the point kept. */
	view_point_take(pdf, &place, x, y);
	view_zoom_apply(pdf, &place, mode, zoom);
}

/* Arranges the pages at a zoom and puts a place taken before back; the tiles of the new scale wait until it rests. */
static void
view_zoom_apply(
	struct page_pdf *pdf,
	struct view_place *place,
	int mode,
	double zoom)
{
	struct dom_document *document;

	/* The viewer's document. */
	document = pdf->window->document;
	if (document == NULL || document->pdf != pdf || !pdf->opened)
		return;

	/* A page the fragment asked for is let go, since the person now moves the view. */
	pdf->mode = mode;
	pdf->chosen = zoom;
	pdf->wanted = 0U;
	pdf->quiet_until = wb_os_monotonic_ns() + VIEW_QUIET_NS;
	view_place_keep(pdf, document, place);
}

/* Holds a zoom within what may be chosen. */
static double
view_zoom_held(
	double zoom)
{
	/* A zoom that is not a number is the least. */
	if (!(zoom > VIEW_ZOOM_LEAST))
		return VIEW_ZOOM_LEAST;
	if (zoom > VIEW_ZOOM_MOST)
		return VIEW_ZOOM_MOST;
	return zoom;
}

/* Finds a finger a viewer follows, or NULL. */
static struct view_finger *
view_finger_find(
	struct page_pdf *pdf,
	uint32_t contact)
{
	unsigned index;

	/* The finger of the number. */
	for (index = 0U; index < VIEW_FINGERS; index++) {
		if (pdf->fingers[index].used && pdf->fingers[index].contact == contact)
			return &pdf->fingers[index];
	}

	/* None. */
	return NULL;
}

/* Follows a finger that went down (a third one is left); the second starts a pinch. */
static void
view_finger_down(
	struct page_pdf *pdf,
	uint32_t contact,
	double x,
	double y,
	int on_pages)
{
	struct view_finger *finger;
	unsigned index;

	/* A free place. */
	finger = NULL;
	for (index = 0U; index < VIEW_FINGERS; index++) {
		if (!pdf->fingers[index].used) {
			finger = &pdf->fingers[index];
			break;
		}
	}
	if (finger == NULL)
		return;
	memset(finger, 0, sizeof(*finger));
	finger->used = 1;
	finger->contact = contact;
	finger->x = x;
	finger->y = y;
	finger->down_x = x;
	finger->down_y = y;
	finger->down_ns = wb_os_monotonic_ns();
	finger->on_pages = on_pages;

	/* With both down the pinch starts. */
	if (pdf->fingers[0].used && pdf->fingers[1].used)
		view_pinch_begin(pdf);
}

/* Lets a finger go: a pinch ends with it (canceled, the zoom goes back), and a tap of it is read. */
static void
view_finger_lift(
	struct page_pdf *pdf,
	struct view_finger *finger,
	int cancel)
{
	uint64_t held;
	int tapped;

	/* The pinch ends with either of its fingers. */
	if (pdf->pinching) {
		if (cancel)
			view_pinch_cancel(pdf);
		pdf->pinching = 0;
	}

	/* A tap: lifted on the pages, neither moved far nor held long. */
	held = wb_os_monotonic_ns() - finger->down_ns;
	tapped = !cancel && finger->on_pages && !finger->moved && held <= VIEW_TAP_NS;
	finger->used = 0;
	if (tapped)
		view_tap(pdf, finger->x, finger->y);
}

/* Starts a pinch from the fingers' distance, the zoom and the point between them; neither finger is a tap now. */
static void
view_pinch_begin(
	struct page_pdf *pdf)
{
	pdf->fingers[0].moved = 1;
	pdf->fingers[1].moved = 1;
	pdf->tap_ns = 0U;
	if (!pdf->opened || pdf->pages.shown == 0U)
		return;
	pdf->pinching = 1;
	pdf->pinch_changed = 0;
	pdf->pinch_distance = view_pinch_apart(pdf);
	pdf->pinch_zoom = pdf->pages.zoom;
	pdf->pinch_mode = pdf->mode;
	pdf->pinch_chosen = pdf->chosen;
	pdf->pinch_x = (pdf->fingers[0].x + pdf->fingers[1].x) / 2.0;
	pdf->pinch_y = (pdf->fingers[0].y + pdf->fingers[1].y) / 2.0;
	pdf->pinch_last_x = pdf->pinch_x;
	pdf->pinch_last_y = pdf->pinch_y;
	view_point_take(pdf, &pdf->pinch_place, pdf->pinch_x, pdf->pinch_y);
}

/* Zooms by the fingers' distance against the start, with the point between them at the start now between them. */
static void
view_pinch_move(
	struct page_pdf *pdf)
{
	struct view_place place;
	double zoom;
	double x;
	double y;

	/* The zoom and the middle now. */
	zoom = view_zoom_held(pdf->pinch_zoom * view_pinch_apart(pdf) / pdf->pinch_distance);
	x = (pdf->fingers[0].x + pdf->fingers[1].x) / 2.0;
	y = (pdf->fingers[0].y + pdf->fingers[1].y) / 2.0;

	/* Nothing arranged again for what does not change. */
	if (fabs(zoom - pdf->pages.zoom) < 0.0005 && fabs(x - pdf->pinch_last_x) < 0.5 && fabs(y - pdf->pinch_last_y) < 0.5)
		return;
	pdf->pinch_last_x = x;
	pdf->pinch_last_y = y;
	pdf->pinch_changed = 1;
	place = pdf->pinch_place;
	place.at_x = x;
	place.at_y = y;
	view_zoom_apply(pdf, &place, VIEW_MODE_CHOSEN, zoom);
}

/* Puts the zoom and the place back as they were when the pinch started. */
static void
view_pinch_cancel(
	struct page_pdf *pdf)
{
	struct view_place place;

	/* A pinch that changed nothing has nothing to put back. */
	if (!pdf->pinch_changed)
		return;
	place = pdf->pinch_place;
	place.at_x = pdf->pinch_x;
	place.at_y = pdf->pinch_y;
	view_zoom_apply(pdf, &place, pdf->pinch_mode, pdf->pinch_chosen);
}

/* Reports how far apart the two fingers are, and never less than a small distance. */
static double
view_pinch_apart(
	const struct page_pdf *pdf)
{
	double apart;

	/* Fingers together would make the ratio run away. */
	apart = hypot(pdf->fingers[1].x - pdf->fingers[0].x, pdf->fingers[1].y - pdf->fingers[0].y);
	return apart > VIEW_PINCH_LEAST ? apart : VIEW_PINCH_LEAST;
}

/*
 * A tap: the second in a row near the first switches between the window's
 * width and 200 %, keeping the point tapped.
 */
static void
view_tap(
	struct page_pdf *pdf,
	double x,
	double y)
{
	double fit;
	double widest;
	uint64_t now;
	int second;

	/* The first of two is kept. */
	now = wb_os_monotonic_ns();
	second = pdf->tap_ns != 0U && now - pdf->tap_ns <= VIEW_DOUBLE_TAP_NS &&
	    hypot(x - pdf->tap_x, y - pdf->tap_y) <= VIEW_DOUBLE_TAP_SLOP;
	if (!second) {
		pdf->tap_ns = now;
		pdf->tap_x = x;
		pdf->tap_y = y;
		return;
	}
	pdf->tap_ns = 0U;
	if (!pdf->opened || pdf->pages.shown == 0U)
		return;

	/* Pages at the window's width grow to 200 %; any others go to the width. */
	fit = 0.0;
	widest = wb_pdf_pages_widest(&pdf->pages);
	if (pdf->viewport > 0.0 && widest > 0.0)
		fit = view_zoom_held((pdf->viewport - 2.0 * VIEW_SIDE) / widest);
	if (fabs(pdf->pages.zoom - fit) < 0.001)
		view_zoom_point(pdf, VIEW_MODE_CHOSEN, VIEW_ZOOM_TAPPED, x, y);
	else
		view_zoom_point(pdf, VIEW_MODE_WIDTH, 0.0, x, y);
}

/*
 * Takes the password typed, gives it to the reader and empties the field; the
 * copies made of it here are wiped.  An empty field sends nothing.
 */
static void
view_password_send(
	struct page_pdf *pdf,
	struct dom_document *document)
{
	char secret[WB_PDF_PASSWORD_MAX + 1U];
	struct dom_element *field;
	struct wb_units value;
	volatile unsigned char *at;
	size_t length;
	size_t index;
	int error;

	/* Only while a password is wanted. */
	field = view_element(document, "pdf-password");
	if (field == NULL || pdf->client == NULL || pdf->state != WB_PDF_STATE_LOCKED)
		return;

	/* The value as UTF-8, cut at the length a PDF uses. */
	wb_units_init(&value);
	error = dom_control_value(field, &value);
	length = 0U;
	if (error == 0)
		length = view_password_utf8(value.data, value.length, secret, WB_PDF_PASSWORD_MAX);
	secret[length] = '\0';

	/* To the reader, which wipes its own copies. */
	if (length != 0U) {
		(void)wb_pdf_client_password(pdf->client, secret);
		view_password_clear(document);
	}

	/* The copies here, through pointers that say each write matters. */
	at = (volatile unsigned char *)secret;
	for (index = 0U; index < sizeof(secret); index++)
		at[index] = 0U;
	at = (volatile unsigned char *)value.data;
	for (index = 0U; index < value.length * sizeof(*value.data); index++)
		at[index] = 0U;
	wb_units_release(&value);
}

/* Empties the password field. */
static void
view_password_clear(
	struct dom_document *document)
{
	static const uint16_t nothing[1] = { 0 };
	struct dom_element *field;
	int error;

	/* The field, when the viewer has it. */
	field = view_element(document, "pdf-password");
	if (field == NULL)
		return;
	error = dom_control_set_value(field, nothing, 0U);
	if (error == 0)
		dom_note_change(&field->node, DOM_CHANGE_STATE, NULL, NULL);
}

/* Writes UTF-16 units as UTF-8 into room bytes, the rest cut off; returns the bytes written. */
static size_t
view_password_utf8(
	const uint16_t *units,
	size_t count,
	char *out,
	size_t room)
{
	unsigned char bytes[4];
	uint32_t point;
	size_t length;
	size_t size;
	size_t index;
	size_t at;

	/* One code point at a time, a lone surrogate as the replacement character. */
	length = 0U;
	for (index = 0U; index < count && length < room; index++) {
		point = units[index];
		if (point >= 0xd800U && point <= 0xdfffU) {
			if (point <= 0xdbffU && index + 1U < count && units[index + 1U] >= 0xdc00U && units[index + 1U] <= 0xdfffU) {
				point = 0x10000U + ((point - 0xd800U) << 10) + (units[index + 1U] - 0xdc00U);
				index++;
			} else {
				point = 0xfffdU;
			}
		}

		/* Its bytes. */
		if (point < 0x80U) {
			bytes[0] = (unsigned char)point;
			size = 1U;
		} else if (point < 0x800U) {
			bytes[0] = (unsigned char)(0xc0U | (point >> 6));
			bytes[1] = (unsigned char)(0x80U | (point & 0x3fU));
			size = 2U;
		} else if (point < 0x10000U) {
			bytes[0] = (unsigned char)(0xe0U | (point >> 12));
			bytes[1] = (unsigned char)(0x80U | ((point >> 6) & 0x3fU));
			bytes[2] = (unsigned char)(0x80U | (point & 0x3fU));
			size = 3U;
		} else {
			bytes[0] = (unsigned char)(0xf0U | (point >> 18));
			bytes[1] = (unsigned char)(0x80U | ((point >> 12) & 0x3fU));
			bytes[2] = (unsigned char)(0x80U | ((point >> 6) & 0x3fU));
			bytes[3] = (unsigned char)(0x80U | (point & 0x3fU));
			size = 4U;
		}

		/* As many as fit: a PDF counts the password's first bytes. */
		for (at = 0U; at < size && length < room; at++)
			out[length++] = (char)bytes[at];
	}

	/* Succeeded: the length. */
	return length;
}

/* Asks the tiles the screen shows, once the zoom has rested; with all of them there, the ones of the scale before are done with. */
static void
view_tiles_ask(
	struct page_pdf *pdf)
{
	struct wb_pdf_tile_area visible;
	double scale;
	double width;
	double height;
	int done;

	/* The tiles wait while the zoom moves; the ones of the scale before are drawn stretched meanwhile. */
	if (pdf->quiet_until != 0U && wb_os_monotonic_ns() < pdf->quiet_until)
		return;
	view_screen(pdf, &scale, &width, &height, &visible);
	done = wb_pdf_tiles_ask(pdf->tiles, &pdf->shown, &visible);
	if (done)
		wb_pdf_tiles_forget_previous(pdf->tiles);

	/* The links of the pages on the screen, for a click, and the text a selection needs. */
	view_links_ask(pdf);
	view_text_wanted(pdf);
}

/*
 * Asks the links of the pages on the screen that are not kept yet.  Those kept
 * are marked first, so that a new question takes the record of a page off the
 * screen.
 */
static void
view_links_ask(
	struct page_pdf *pdf)
{
	struct view_links *record;
	uint32_t first;
	uint32_t end;
	uint32_t page;
	int error;

	/* The pages on the screen. */
	view_pages_on_screen(pdf, &first, &end);

	/* Those kept are wanted still. */
	pdf->links_clock++;
	for (page = first; page < end; page++) {
		record = view_links_find(pdf, page);
		if (record != NULL)
			record->used = pdf->links_clock;
	}

	/* The rest are asked while there is a record for them. */
	for (page = first; page < end; page++) {
		record = view_links_find(pdf, page);
		if (record != NULL)
			continue;
		record = view_links_room(pdf);
		if (record == NULL)
			return;
		error = wb_pdf_client_ask_links(pdf->client, page);
		if (error != 0)
			return;
		record->state = VIEW_LINKS_ASKED;
		record->page = page;
		record->used = pdf->links_clock;
	}
}

/* Finds the record of a page's links, or NULL. */
static struct view_links *
view_links_find(
	struct page_pdf *pdf,
	uint32_t page)
{
	unsigned index;

	/* A record in use for the page. */
	for (index = 0U; index < VIEW_LINKS_PAGES; index++) {
		if (pdf->links[index].state != VIEW_LINKS_NONE && pdf->links[index].page == page)
			return &pdf->links[index];
	}

	/* The page has none. */
	return NULL;
}

/*
 * Gives a record for a new question: a free one, else the one read whose page
 * was on the screen longest ago (never one on it now), emptied; NULL when there
 * is none.
 */
static struct view_links *
view_links_room(
	struct page_pdf *pdf)
{
	struct view_links *record;
	struct view_links *oldest;
	unsigned index;

	/* A free one, or the oldest read. */
	oldest = NULL;
	for (index = 0U; index < VIEW_LINKS_PAGES; index++) {
		record = &pdf->links[index];
		if (record->state == VIEW_LINKS_NONE)
			return record;
		if (record->state != VIEW_LINKS_READ || record->used == pdf->links_clock)
			continue;
		if (oldest == NULL || record->used < oldest->used)
			oldest = record;
	}
	if (oldest == NULL)
		return NULL;

	/* Succeeded: its links are given up. */
	view_links_release(oldest);
	return oldest;
}

/* Frees the links of a record and empties it. */
static void
view_links_release(
	struct view_links *record)
{
	/* The arrays taken from the answer. */
	free(record->links);
	free(record->uris);
	memset(record, 0, sizeof(*record));
}

/*
 * Zooms in (direction above 0) or out by a step; a step at which the page read would fall past the pages the
 * height allows is not taken.
 */
static void
view_zoom_step(
	struct page_pdf *pdf,
	int direction)
{
	static const double steps[] = { 0.25, 0.33, 0.50, 0.67, 0.75, 0.80, 0.90, 1.00, 1.10, 1.25, 1.50, 1.75, 2.00, 2.50, 3.00, 4.00, 5.00 };
	double now;
	double next;
	double limit;
	uint32_t page;
	size_t index;
	size_t count;

	/* Nothing before the pages stand. */
	if (!pdf->opened || pdf->pages.shown == 0U)
		return;

	/* The next step past the zoom now, either way. */
	now = pdf->pages.zoom;
	next = 0.0;
	count = sizeof(steps) / sizeof(steps[0]);
	for (index = 0; index < count; index++) {
		if (direction > 0 && steps[index] > now + 0.001) {
			next = steps[index];
			break;
		}
		if (direction < 0 && steps[index] < now - 0.001)
			next = steps[index];
	}
	if (next == 0.0)
		return;

	/* A step past the height's limit for the page read is left. */
	page = view_current(pdf);
	limit = wb_pdf_pages_zoom_limit(&pdf->pages, page, pdf->scale > 0.0 ? pdf->scale : 1.0, pdf->top + VIEW_BOTTOM);
	if (direction > 0 && limit > 0.0 && next > limit)
		return;
	view_zoom(pdf, VIEW_MODE_CHOSEN, next);
}

/* Goes to the page the number's field holds, held to the pages shown; anything but a number restores it. */
static void
view_go(
	struct page_pdf *pdf,
	struct dom_element *field)
{
	struct wb_units value;
	uint32_t page;
	size_t index;
	uint16_t unit;
	int negative;
	int digits;
	int error;

	/* Nothing before the pages stand. */
	if (!pdf->opened || pdf->pages.shown == 0U)
		return;
	wb_units_init(&value);
	error = dom_control_value(field, &value);
	if (error != 0) {
		wb_units_release(&value);
		return;
	}

	/* A sign, then digits (a part after a point is left out), held within the pages. */
	page = 0U;
	digits = 0;
	index = 0;
	negative = value.length != 0 && value.data[0] == '-';
	if (negative || (value.length != 0 && value.data[0] == '+'))
		index = 1;
	for (; index < value.length; index++) {
		unit = value.data[index];
		if (unit < '0' || unit > '9')
			break;
		digits = 1;
		if (page <= WB_PDF_PAGES_SHOWN_MAX)
			page = page * 10U + (uint32_t)(unit - '0');
	}
	wb_units_release(&value);
	if (!digits) {
		pdf->numbered = 0U;
		view_number_set(pdf, field, view_current(pdf) + 1U);
		return;
	}
	if (negative || page < 1U)
		page = 1U;
	if (page > pdf->pages.shown)
		page = pdf->pages.shown;

	/* The page's top below the bar, held there until the person scrolls. */
	view_number_set(pdf, field, page);
	pdf->wanted = page;
	pdf->wanted_at = -1.0;
	view_jump(pdf);
}

/* Moves to the page a fragment asked for, when the pages stand; a page past the last shown is the last. */
static void
view_jump(
	struct page_pdf *pdf)
{
	double scroll_x;
	double scroll_y;
	double place;
	uint32_t index;

	/* Nothing asked for, or no page stands yet. */
	if (pdf->wanted == 0U || pdf->pages.shown == 0U)
		return;
	index = pdf->wanted - 1U;
	if (index >= pdf->pages.shown)
		index = pdf->pages.shown - 1U;

	/* The box starts top px down the document: moving by the place in the box shows the page's top below the bar. */
	bind_window_scroll(pdf->window, &scroll_x, &scroll_y);
	place = wb_pdf_pages_place(&pdf->pages, index, 0.0);
	bind_window_scroll_move(pdf->window, scroll_x, place);

	/* Where the view was left (the move keeps it inside the document): the reader's scroll from there ends the hold. */
	bind_window_scroll(pdf->window, &scroll_x, &pdf->wanted_at);
}

/* Takes a viewer's answers and the window's size, and writes what changed, keeping the place read. */
static void
view_take(
	struct page_pdf *pdf)
{
	struct wb_pdf_answer answer;
	struct view_place place;
	struct dom_document *document;
	double viewport;
	double height;
	uint64_t began;
	int changed;
	int taken;

	/* The document the viewer is in. */
	document = pdf->window->document;
	if (document == NULL || document->pdf != pdf)
		return;

	/* The place being read, before anything moves. */
	view_place_take(pdf, &place);

	/* The page a fragment asked for is held until the reader scrolls away from where the view was left for it. */
	if (pdf->wanted != 0U && pdf->wanted_at >= 0.0 && fabs(place.scroll_y - pdf->wanted_at) >= 0.5)
		pdf->wanted = 0U;

	/* A window of another size or scale arranges the pages anew. */
	bind_window_viewport_exact(pdf->window, &viewport, &height);
	changed = viewport != pdf->viewport || height != pdf->viewport_height || pdf->window->device_scale != pdf->scale;

	/* What the reader answered. */
	for (;;) {
		began = wb_os_monotonic_ns();
		taken = wb_pdf_client_take(pdf->client, &answer);
		view_client_timed(began);
		if (!taken)
			break;
		if (answer.kind == WB_PDF_ANSWER_TILE) {
			view_tile_answer(pdf, &answer);
		} else if (answer.kind == WB_PDF_ANSWER_LINKS) {
			/* Links change nothing that is shown. */
			view_links_answer(pdf, &answer);
		} else if (answer.kind == WB_PDF_ANSWER_TEXT) {
			/* Text changes only what a selection draws. */
			view_text_answer(pdf, &answer);
		} else {
			view_answer(pdf, &answer);
			changed = 1;
		}
		wb_pdf_answer_release(&answer);
	}
	if (!changed)
		return;

	/* The pages arranged for the window, and the place kept. */
	view_place_keep(pdf, document, &place);
}

/* Takes one answer into the viewer's record. */
static void
view_answer(
	struct page_pdf *pdf,
	const struct wb_pdf_answer *answer)
{
	/* States and sizes are what the viewer asks; any other answer is left. */
	switch (answer->kind) {
	case WB_PDF_ANSWER_STATE:
		view_state(pdf, answer);
		break;
	case WB_PDF_ANSWER_SIZES:
		view_sizes(pdf, answer);
		break;
	default:
		break;
	}
}

/* Keeps the links an answer brings, taking its arrays, for the record that waits for them. */
static void
view_links_answer(
	struct page_pdf *pdf,
	struct wb_pdf_answer *answer)
{
	struct view_links *record;

	/* An answer nothing waits for is left. */
	record = view_links_find(pdf, answer->page);
	if (record == NULL || record->state != VIEW_LINKS_ASKED)
		return;

	/* A page whose links could not be read has none. */
	record->links = answer->links;
	record->uris = answer->uris;
	record->count = answer->links != NULL ? answer->count : 0U;
	record->state = VIEW_LINKS_READ;
	answer->links = NULL;
	answer->uris = NULL;
}

/*
 * Takes a point of the viewport, in CSS pixels, as a page shown and a place on
 * it in points; returns 0 when there is no page.
 */
static int
view_point_page(
	const struct page_pdf *pdf,
	double x,
	double y,
	uint32_t *page,
	double *across,
	double *down)
{
	double scroll_x;
	double scroll_y;
	double in_box;
	double pixels;
	double width;
	double whole;
	double box;
	uint32_t index;

	/* Nothing before the pages stand. */
	if (!pdf->opened || pdf->pages.shown == 0U)
		return 0;

	/* The page at that height of the box. */
	bind_window_scroll(pdf->window, &scroll_x, &scroll_y);
	in_box = scroll_y + y - pdf->top;
	index = wb_pdf_pages_at(&pdf->pages, in_box);

	/* Across, the page is centred on the pages' width, which the box shows moved. */
	pixels = VIEW_PIXELS_POINT * pdf->pages.zoom;
	width = (double)pdf->pages.sizes[index * 2U] * pixels;
	whole = view_content_width(pdf);
	box = view_box_width(pdf);
	if (box > whole)
		whole = box;

	/* Succeeded: the page and the place on it. */
	*page = index;
	*across = (x - view_box_left(pdf) + pdf->pan - (whole - width) / 2.0) / pixels;
	*down = (in_box - pdf->pages.tops[index]) / pixels;
	return 1;
}

/* Finds the link of a page that holds a place on it, the last first (a later annotation lies above), or NULL. */
static const struct wb_pdf_link *
view_link_at(
	const struct view_links *record,
	double across,
	double down)
{
	const struct wb_pdf_link *link;
	uint32_t index;

	/* From the last. */
	for (index = record->count; index > 0U; index--) {
		link = &record->links[index - 1U];
		if (across >= link->left && across <= link->right && down >= link->top && down <= link->bottom)
			return link;
	}

	/* No link there. */
	return NULL;
}

/* Moves the view to the page a link goes to, and as far down it as the link says. */
static void
view_link_page(
	struct page_pdf *pdf,
	const struct wb_pdf_link *link)
{
	double scroll_x;
	double scroll_y;
	double height;
	double fraction;
	double place;
	uint32_t page;

	/* A page of the document. */
	page = link->page;
	if (page >= pdf->pages.count)
		page = pdf->pages.count - 1U;

	/* A link that says no height goes to the page's top, held there while the sizes come, as the number's field does. */
	if (link->page_top < 0.0f) {
		pdf->wanted = page + 1U;
		pdf->wanted_at = -1.0;
		view_jump(pdf);
		return;
	}

	/* The height it says, within the page, below the bar. */
	fraction = 0.0;
	height = (double)pdf->pages.sizes[page * 2U + 1U];
	if (height > 0.0)
		fraction = (double)link->page_top / height;
	if (fraction > 1.0)
		fraction = 1.0;
	pdf->wanted = 0U;
	bind_window_scroll(pdf->window, &scroll_x, &scroll_y);
	place = wb_pdf_pages_place(&pdf->pages, page, fraction);
	bind_window_scroll_move(pdf->window, scroll_x, place);
}

/* Puts an http or https URI a link names in url; one of any other scheme, or of none, is not followed. */
static void
view_link_uri(
	const char *uri,
	struct wb_buffer *url)
{
	int differs;

	/* The scheme, in any case of letters. */
	differs = strncasecmp(uri, "http://", 7U);
	if (differs != 0)
		differs = strncasecmp(uri, "https://", 8U);
	if (differs != 0)
		return;

	/* Without room for it, the link is not followed. */
	(void)wb_buffer_append_string(url, uri);
}

/* Gives the pages that show on the screen, from *first up to *end. */
static void
view_pages_on_screen(
	const struct page_pdf *pdf,
	uint32_t *first,
	uint32_t *end)
{
	struct wb_pdf_tile_area visible;
	double scale;
	double width;
	double height;
	double styled;

	/* None before a list drew the box. */
	*first = 0U;
	*end = 0U;
	styled = pdf->shown.styled;
	if (!(styled > 0.0))
		return;

	/* The screen, whose places in the box are in its CSS pixels. */
	view_screen(pdf, &scale, &width, &height, &visible);
	wb_pdf_pages_visible(&pdf->pages, visible.top / styled, visible.bottom / styled, first, end);
}

/* Gives where the text of a page is, or where it would go, among those kept. */
static size_t
view_text_place(
	const struct page_pdf *pdf,
	uint32_t page)
{
	size_t low;
	size_t high;
	size_t middle;

	/* They are in the order of their pages. */
	low = 0U;
	high = pdf->texts_count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (pdf->texts[middle].page < page)
			low = middle + 1U;
		else
			high = middle;
	}

	/* Succeeded: the place. */
	return low;
}

/* Finds the text of a page asked for, or NULL. */
static struct view_text *
view_text_find(
	const struct page_pdf *pdf,
	uint32_t page)
{
	size_t at;

	/* Where it would be. */
	at = view_text_place(pdf, page);
	if (at < pdf->texts_count && pdf->texts[at].page == page)
		return &pdf->texts[at];

	/* The page's was not asked for. */
	return NULL;
}

/* Asks a page's text unless it is kept; returns 1 when it is kept or asked, 0 when not now. */
static int
view_text_ask(
	struct page_pdf *pdf,
	uint32_t page)
{
	struct view_text *grown;
	struct view_text *record;
	size_t room;
	size_t at;
	int error;

	/* Kept already, or too many questions out, or no such page. */
	record = view_text_find(pdf, page);
	if (record != NULL)
		return 1;
	if (page >= pdf->pages.shown || pdf->texts_asked >= VIEW_TEXT_ASKED_MAX)
		return 0;

	/* Room for one more. */
	if (pdf->texts_count == pdf->texts_room) {
		room = pdf->texts_room == 0U ? 16U : pdf->texts_room * 2U;
		grown = realloc(pdf->texts, room * sizeof(*grown));
		if (grown == NULL)
			return 0;
		pdf->texts = grown;
		pdf->texts_room = room;
	}

	/* The question, and its record in its place. */
	error = wb_pdf_client_ask_text(pdf->client, page);
	if (error != 0)
		return 0;
	at = view_text_place(pdf, page);
	memmove(&pdf->texts[at + 1U], &pdf->texts[at], (pdf->texts_count - at) * sizeof(pdf->texts[0]));
	record = &pdf->texts[at];
	memset(record, 0, sizeof(*record));
	record->state = VIEW_TEXT_ASKED;
	record->page = page;
	pdf->texts_count++;
	pdf->texts_asked++;

	/* Succeeded: it is asked. */
	return 1;
}

/* Asks the text a selection needs: its ends' pages, its pages on the screen, and every page of a copy. */
static void
view_text_wanted(
	struct page_pdf *pdf)
{
	uint32_t first;
	uint32_t last;
	uint32_t screen;
	uint32_t end;
	uint32_t page;
	int asked;
	int found;

	/* Nothing is asked before a selection is begun. */
	if (!pdf->selection.anchored || !pdf->opened || pdf->pages.shown == 0U)
		return;
	if (!pdf->selection.all) {
		(void)view_text_ask(pdf, pdf->selection.anchor.page);
		(void)view_text_ask(pdf, pdf->selection.focus.page);
	}
	found = view_selection_pages(pdf, &first, &last);
	if (!found)
		return;

	/* The selected pages that show, to draw them. */
	view_pages_on_screen(pdf, &screen, &end);
	for (page = screen; page < end; page++) {
		if (page >= first && page <= last)
			(void)view_text_ask(pdf, page);
	}

	/* The copy's pages, in order, as the questions out allow. */
	if (!pdf->selection.copying)
		return;
	while (pdf->selection.copy_next <= last) {
		asked = view_text_ask(pdf, pdf->selection.copy_next);
		if (!asked)
			return;
		pdf->selection.copy_next++;
	}
}

/* Keeps the text an answer brings, for the record that waits for it, and asks what is wanted next. */
static void
view_text_answer(
	struct page_pdf *pdf,
	struct wb_pdf_answer *answer)
{
	struct view_text *record;
	uint32_t first;
	uint32_t last;
	int found;

	/* An answer nothing waits for is left. */
	record = view_text_find(pdf, answer->page);
	if (record == NULL || record->state != VIEW_TEXT_ASKED)
		return;

	/* A page whose text could not be read has none. */
	record->characters = answer->characters;
	record->count = answer->characters != NULL ? answer->count : 0U;
	record->state = VIEW_TEXT_READ;
	answer->characters = NULL;
	pdf->texts_asked--;
	pdf->texts_total += record->count;

	/* A selected page is drawn; a copy whose whole pages are already too long stops. */
	found = view_selection_pages(pdf, &first, &last);
	if (found && answer->page >= first && answer->page <= last) {
		view_selection_changed(pdf);
		if (pdf->selection.copying && answer->page > first && answer->page < last) {
			pdf->selection.copy_characters += record->count;
			if (pdf->selection.copy_characters > VIEW_COPY_MAX)
				view_copy_too_long(pdf);
		}
	}

	/* Room is made, then the next pages are asked. */
	view_text_let_go(pdf);
	view_text_wanted(pdf);
}

/* Lets go of the text of pages off the screen and outside the selection once too much is kept. */
static void
view_text_let_go(
	struct page_pdf *pdf)
{
	struct view_text *record;
	uint32_t first;
	uint32_t last;
	uint32_t screen;
	uint32_t end;
	size_t at;
	size_t kept;
	int selected;
	int wanted;

	/* Nothing until there is too much. */
	if (pdf->texts_total <= VIEW_TEXT_TOTAL_MAX)
		return;
	selected = view_selection_pages(pdf, &first, &last);
	view_pages_on_screen(pdf, &screen, &end);

	/* The others are kept in their order. */
	kept = 0U;
	for (at = 0U; at < pdf->texts_count; at++) {
		record = &pdf->texts[at];
		wanted = record->state != VIEW_TEXT_READ || (record->page >= screen && record->page < end) ||
		    (selected && record->page >= first && record->page <= last);
		if (!wanted && pdf->texts_total > VIEW_TEXT_TOTAL_MAX) {
			pdf->texts_total -= record->count;
			free(record->characters);
			continue;
		}
		pdf->texts[kept] = *record;
		kept++;
	}
	pdf->texts_count = kept;
}

/* Gives the first and last pages of the selection; returns 0 when nothing is selected. */
static int
view_selection_pages(
	const struct page_pdf *pdf,
	uint32_t *first,
	uint32_t *last)
{
	uint32_t shown;
	uint32_t from;
	uint32_t to;

	/* The pages the two ends were put on. */
	shown = pdf->pages.shown;
	if (!pdf->selection.set || shown == 0U)
		return 0;
	from = pdf->selection.anchor.page;
	to = pdf->selection.focus.page;
	if (pdf->selection.all) {
		from = 0U;
		to = shown - 1U;
	}
	if (from > to) {
		from = pdf->selection.focus.page;
		to = pdf->selection.anchor.page;
	}

	/* Succeeded: within the pages shown. */
	*first = from < shown ? from : shown - 1U;
	*last = to < shown ? to : shown - 1U;
	return 1;
}

/* Gives the characters of a page in the selection, both ends in; returns 0 for none, or while its text is not read. */
static int
view_selected_range(
	const struct page_pdf *pdf,
	uint32_t page,
	uint32_t *from,
	uint32_t *to)
{
	const struct view_selection *selection;
	const struct view_text *record;
	const struct view_place_text *start;
	const struct view_place_text *end;
	const struct view_place_text *swapped;
	uint32_t first;
	uint32_t last;
	uint32_t head;
	uint32_t tail;
	uint32_t other;
	int found;

	/* A page of the selection whose text is here. */
	found = view_selection_pages(pdf, &first, &last);
	if (!found || page < first || page > last)
		return 0;
	record = view_text_find(pdf, page);
	if (record == NULL || record->state != VIEW_TEXT_READ || record->count == 0U)
		return 0;
	selection = &pdf->selection;
	if (selection->all) {
		*from = 0U;
		*to = record->count - 1U;
		return 1;
	}

	/* The two ends in the pages' order, then in the characters' order on one page. */
	start = &selection->anchor;
	end = &selection->focus;
	if (start->page > end->page) {
		swapped = start;
		start = end;
		end = swapped;
	}
	head = 0U;
	tail = record->count - 1U;
	if (page == start->page)
		(void)wb_pdf_text_nearest(record->characters, record->count, start->x, start->y, &head);
	if (page == end->page)
		(void)wb_pdf_text_nearest(record->characters, record->count, end->x, end->y, &tail);
	if (head > tail) {
		other = head;
		head = tail;
		tail = other;
	}

	/* Each end out to its unit. */
	wb_pdf_text_unit(record->characters, record->count, head, selection->unit, from, &other);
	wb_pdf_text_unit(record->characters, record->count, tail, selection->unit, &other, to);

	/* Succeeded: the range. */
	return 1;
}

/* Has the list painted again, for the selection it draws changed. */
static void
view_selection_changed(
	struct page_pdf *pdf)
{
	if (pdf->listed && pdf->stale == 0)
		pdf->stale = 1;
}

/* Begins a selection anew: the copy of the one before stops, and its note goes. */
static void
view_selection_anew(
	struct page_pdf *pdf)
{
	struct dom_document *document;

	/* A copy still waiting is given up. */
	pdf->selection.copying = 0;
	if (!pdf->selection.too_long)
		return;

	/* The note that a copy was too long goes. */
	pdf->selection.too_long = 0;
	document = pdf->window->document;
	if (document != NULL && document->pdf == pdf)
		view_write(pdf, document);
}

/* Gives up a copy too long to make, and says so. */
static void
view_copy_too_long(
	struct page_pdf *pdf)
{
	struct dom_document *document;

	/* Stopped, and noted. */
	pdf->selection.copying = 0;
	pdf->selection.too_long = 1;
	document = pdf->window->document;
	if (document != NULL && document->pdf == pdf)
		view_write(pdf, document);
}

/* Writes the selected characters of pages first to last, a newline between pages; 0, E2BIG or ENOMEM. */
static int
view_copy_write(
	const struct page_pdf *pdf,
	uint32_t first,
	uint32_t last,
	struct wb_buffer *out)
{
	const struct view_text *record;
	uint32_t page;
	uint32_t from;
	uint32_t to;
	int some;
	int error;

	/* Each page's part. */
	for (page = first; page <= last; page++) {
		some = view_selected_range(pdf, page, &from, &to);
		if (!some)
			continue;
		if (out->length != 0U) {
			error = wb_buffer_append_byte(out, '\n');
			if (error != 0)
				return error;
		}
		record = view_text_find(pdf, page);
		error = wb_pdf_text_write(record->characters, from, to, out);
		if (error != 0)
			return error;
		if (out->length > VIEW_COPY_MAX)
			return E2BIG;
	}

	/* Succeeded: the text is written. */
	return 0;
}

/* Takes a state: the first open makes the pages and asks their sizes. */
static void
view_state(
	struct page_pdf *pdf,
	const struct wb_pdf_answer *answer)
{
	int error;

	/* What the document is now. */
	pdf->state = answer->state;
	pdf->failure = answer->failure;
	pdf->password_wrong = answer->password_wrong;
	if (answer->state == WB_PDF_STATE_LOCKED)
		pdf->focus_wanted = 1;
	if (answer->state != WB_PDF_STATE_OPEN)
		return;

	/* A document opened again keeps its pages, its zoom and its place. */
	pdf->pages_total = answer->pages_total;
	if (pdf->opened)
		return;

	/* The pages, letter pages until their sizes come. */
	error = wb_pdf_pages_init(&pdf->pages, answer->page_count);
	if (error != 0) {
		pdf->state = WB_PDF_STATE_FAILED;
		pdf->failure = WB_PDF_FAILURE_TOO_LARGE;

		/* The reader is let go with its helper, which nothing would ask any more. */
		wb_pdf_client_detach(&pdf->client);
		return;
	}
	pdf->opened = 1;
	view_ask(pdf);
}

/* Takes the sizes of some pages, and asks the next ones; a failed answer asks nothing more. */
static void
view_sizes(
	struct page_pdf *pdf,
	const struct wb_pdf_answer *answer)
{
	/* A failure leaves the pages not known at the first page's size. */
	if (!pdf->opened || answer->count == 0U || answer->sizes == NULL)
		return;

	/* The sizes, and the pages after them. */
	wb_pdf_pages_set_sizes(&pdf->pages, answer->first, answer->count, answer->sizes);
	pdf->asked = answer->first + answer->count;
	view_ask(pdf);
}

/* Asks the sizes of the next pages not asked. */
static void
view_ask(
	struct page_pdf *pdf)
{
	uint32_t count;

	/* All asked. */
	if (pdf->asked >= pdf->pages.count)
		return;

	/* A block at a time; an ask not made leaves the rest at the first page's size. */
	count = pdf->pages.count - pdf->asked;
	if (count > VIEW_SIZES_ASKED)
		count = VIEW_SIZES_ASKED;
	(void)wb_pdf_client_ask_sizes(pdf->client, pdf->asked, count);
}

/* Arranges the pages at the zoom that fits the window's width, keeping the current page among those shown. */
static void
view_arrange(
	struct page_pdf *pdf,
	uint32_t current)
{
	double viewport;
	double height;
	double scale;
	double zoom;
	double widest;
	double fit;
	double limit;
	double page_height;

	/* The window's size and scale. */
	bind_window_viewport_exact(pdf->window, &viewport, &height);
	scale = pdf->window->device_scale;
	pdf->viewport = viewport;
	pdf->viewport_height = height;
	pdf->scale = scale;
	if (!pdf->opened)
		return;
	if (!(scale > 0.0))
		scale = 1.0;

	/*
	 * A chosen zoom stands; else the window's width, when it is known (and never more than 100 % at first), and
	 * for a whole page the window's height below the bar too.
	 */
	widest = wb_pdf_pages_widest(&pdf->pages);
	zoom = pdf->mode == VIEW_MODE_FIRST ? VIEW_ZOOM_FIRST_MOST : VIEW_ZOOM_MOST;
	if (pdf->mode == VIEW_MODE_CHOSEN) {
		zoom = pdf->chosen;
	} else if (viewport > 0.0 && widest > 0.0) {
		fit = (viewport - 2.0 * VIEW_SIDE) / widest;
		if (fit < zoom)
			zoom = fit;
		if (pdf->mode == VIEW_MODE_PAGE && current < pdf->pages.count && height > pdf->top + VIEW_BOTTOM) {
			page_height = (double)pdf->pages.sizes[current * 2U + 1U] * VIEW_PIXELS_POINT;
			fit = (height - pdf->top - VIEW_BOTTOM) / page_height;
			if (page_height > 0.0 && fit < zoom)
				zoom = fit;
		}
		if (zoom < VIEW_ZOOM_LEAST)
			zoom = VIEW_ZOOM_LEAST;
	}

	/* The height's limit does not take the current page away. */
	limit = wb_pdf_pages_zoom_limit(&pdf->pages, current, scale, pdf->top + VIEW_BOTTOM);
	if (limit > 0.0 && limit < zoom)
		zoom = limit;
	wb_pdf_pages_arrange(&pdf->pages, zoom, scale, pdf->top + VIEW_BOTTOM);
}

/* Writes what the viewer knows into its elements and the size of the box. */
static void
view_write(
	struct page_pdf *pdf,
	struct dom_document *document)
{
	char text[VIEW_TEXT_MAX];
	struct dom_element *box;
	int64_t width;
	int64_t height;
	double device;
	double last;
	double bottom;
	const char *fit;
	int locked;

	/*
	 * The box of the pages, in layout units before the styles' zoom (which is the window's device scale).  Its
	 * width is taken up to a whole number of device pixels, the width the widest page is drawn at, so that
	 * the box's edges cut no column of a page in part.
	 */
	width = 0;
	height = 0;
	device = pdf->scale > 0.0 ? pdf->scale : 1.0;
	if (pdf->opened) {
		width = (int64_t)ceil(view_box_width(pdf) * VIEW_UNITS_PIXEL);

		/* The box ends where the last page does: its top and its height, each on whole device pixels, as drawn. */
		if (pdf->pages.shown != 0U) {
			last = wb_pdf_pages_height(&pdf->pages) - pdf->pages.tops[pdf->pages.shown - 1U];
			bottom = floor(pdf->pages.tops[pdf->pages.shown - 1U] * device + 0.5) + ceil(last * device - VIEW_WIDTH_SLACK);
			height = (int64_t)ceil(bottom * VIEW_UNITS_PIXEL / device);
		}
	}
	box = document->pdf_box;
	if (box != NULL && (width != document->pdf_box_width || height != document->pdf_box_height)) {
		document->pdf_box_width = width;
		document->pdf_box_height = height;
		dom_note_change(&box->node, DOM_CHANGE_STATE, NULL, NULL);
	}

	/* The count, the zoom and the box's name, once the document opened. */
	if (pdf->opened) {
		(void)snprintf(text, sizeof(text), VIEW_COUNT, (unsigned)pdf->pages.count);
		view_text(document, "pdf-count", text);
		view_show(document, "pdf-count", 1);
		(void)snprintf(text, sizeof(text), VIEW_ZOOM, (unsigned)lround(pdf->pages.zoom * 100.0));
		view_text(document, "pdf-zoom", text);
		(void)snprintf(text, sizeof(text), VIEW_BOX_LABEL, (unsigned)pdf->pages.count);
		view_attribute(document, "pdf-pages", "aria-label", text);
	}

	/* What the fit button does next: the page once the width is fitted, else the width. */
	fit = pdf->mode == VIEW_MODE_WIDTH ? VIEW_FIT_PAGE : VIEW_FIT_WIDTH;
	view_text(document, "pdf-fit", fit);
	view_attribute(document, "pdf-fit", "aria-label", fit);
	view_attribute(document, "pdf-fit", "title", fit);

	/* The password form while a password is wanted. */
	locked = pdf->state == WB_PDF_STATE_LOCKED;
	view_show(document, "pdf-lock", locked);

	/* One note: why it is not shown, that a password is wanted, or that not all of it shows. */
	if (pdf->state == WB_PDF_STATE_FAILED) {
		view_note(document, view_failure_text(pdf->failure));
		return;
	}
	if (locked) {
		if (pdf->password_wrong)
			view_note(document, VIEW_WRONG);
		else
			view_note(document, VIEW_LOCKED);
		return;
	}
	if (pdf->selection.too_long) {
		view_note(document, VIEW_COPY_TOO_LONG);
		return;
	}
	if (pdf->opened && pdf->pages.shown < pdf->pages_total) {
		(void)snprintf(text, sizeof(text), VIEW_TRUNCATED, (unsigned)pdf->pages.shown, (unsigned)pdf->pages_total);
		view_note(document, text);
		return;
	}
	if (pdf->noted) {
		view_note(document, VIEW_NOT_DRAWN);
		return;
	}
	view_note(document, NULL);
}

/* Gives the note's words for a failure. */
static const char *
view_failure_text(
	int failure)
{
	/* The reader's reason. */
	switch (failure) {
	case WB_PDF_FAILURE_FORMAT:
		return VIEW_FORMAT;
	case WB_PDF_FAILURE_UNSUPPORTED:
		return VIEW_UNSUPPORTED;
	case WB_PDF_FAILURE_EMPTY:
		return VIEW_EMPTY;
	case WB_PDF_FAILURE_TOO_LARGE:
		return VIEW_TOO_LARGE;
	case WB_PDF_FAILURE_TOO_MANY:
		return VIEW_TOO_MANY;
	case WB_PDF_FAILURE_LOST:
		return VIEW_LOST;
	case WB_PDF_FAILURE_START:
		return VIEW_START;
	case WB_PDF_FAILURE_NO_ROOM:
		return VIEW_NO_ROOM;
	default:
		break;
	}

	/* Succeeded: the helper failed too often. */
	return VIEW_CRASHED;
}

/* Shows the note with a text, or hides it (NULL). */
static void
view_note(
	struct dom_document *document,
	const char *text)
{
	/* The words first, so that the note never shows old ones. */
	if (text != NULL)
		view_text(document, "pdf-note", text);
	view_show(document, "pdf-note", text != NULL);
}

/* Takes or gives an element's hidden attribute. */
static void
view_show(
	struct dom_document *document,
	const char *id,
	int shown)
{
	struct dom_element *element;
	struct vm_string *name;

	/* The element, and the name of the attribute. */
	if (!shown) {
		view_attribute(document, id, "hidden", "");
		return;
	}
	element = view_element(document, id);
	name = vm_atom_from_ascii(document->heap, "hidden");
	if (element == NULL || name == NULL)
		return;
	(void)dom_element_remove_attribute(element, name);
}

/* Writes an element's text: its one text node's, made when it has none. */
static void
view_text(
	struct dom_document *document,
	const char *id,
	const char *text)
{
	uint16_t units[VIEW_TEXT_MAX];
	struct dom_element *element;
	struct dom_node *child;
	size_t length;

	/* The viewer's texts are ASCII, so each byte is a unit. */
	for (length = 0U; length < VIEW_TEXT_MAX && text[length] != '\0'; length++)
		units[length] = (uint16_t)(unsigned char)text[length];
	element = view_element(document, id);
	if (element == NULL)
		return;

	/* Into the text node there. */
	child = element->node.first_child;
	if (child != NULL && child->type == DOM_TEXT) {
		(void)dom_text_set(child, units, length);
		return;
	}

	/* A new one. */
	child = dom_text_create(document, units, length);
	if (child != NULL)
		dom_append_child(&element->node, child);
}

/* Sets an attribute of the element of an id; memory that runs out leaves it as it was. */
static void
view_attribute(
	struct dom_document *document,
	const char *id,
	const char *name,
	const char *value)
{
	struct dom_element *element;
	struct vm_string *key;
	struct vm_string *string;

	/* The element. */
	element = view_element(document, id);
	if (element == NULL)
		return;

	/* The attribute's name (an atom, as the parser's names are) and value. */
	key = vm_atom_from_ascii(document->heap, name);
	if (key == NULL)
		return;
	string = vm_string_fixed_utf8(document->heap, value, strlen(value));
	if (string == NULL)
		return;
	(void)dom_element_set_attribute(element, key, string);
}

/* Finds the viewer's element of an id, or NULL. */
static struct dom_element *
view_element(
	struct dom_document *document,
	const char *id)
{
	struct dom_element *element;
	int error;

	/* The document's table of ids. */
	element = NULL;
	error = dom_document_first_id(document, id, &element);
	if (error != 0)
		return NULL;

	/* Succeeded: the element, or NULL when there is none. */
	return element;
}

/* Asks the reader a tile. */
static int
view_tile_ask(
	void *context,
	const struct wb_pdf_tile_request *request)
{
	struct page_pdf *pdf;
	struct wb_pdf_tile tile;
	uint64_t began;
	int error;

	/* The request as the reader takes it. */
	pdf = context;
	memset(&tile, 0, sizeof(tile));
	tile.page = request->page;
	tile.scale = request->scale;
	tile.x = request->x;
	tile.y = request->y;
	tile.width = request->width;
	tile.height = request->height;
	tile.tag = request->tag;
	began = wb_os_monotonic_ns();
	error = wb_pdf_client_ask_tile(pdf->client, &tile);
	view_client_timed(began);
	return error;
}

/* Takes back a tile asked of the reader and not sent. */
static int
view_tile_cancel(
	void *context,
	uint64_t tag)
{
	struct page_pdf *pdf;
	uint64_t began;
	int canceled;

	/* The reader says whether it was still waiting. */
	pdf = context;
	began = wb_os_monotonic_ns();
	canceled = wb_pdf_client_cancel(pdf->client, tag);
	view_client_timed(began);
	return canceled;
}

/* Gives the oldest tile the reader answered. */
static int
view_tile_take(
	void *context,
	struct wb_pdf_tile_result *result)
{
	struct page_pdf *pdf;
	unsigned index;

	/* None waits. */
	pdf = context;
	if (pdf->results_count == 0U)
		return 0;

	/* The first, and the others moved up. */
	*result = pdf->results[0];
	pdf->results_count--;
	for (index = 0; index < pdf->results_count; index++)
		pdf->results[index] = pdf->results[index + 1U];
	return 1;
}

/* Keeps a tile's answer, with its pixels, until it is put into its record. */
static void
view_tile_answer(
	struct page_pdf *pdf,
	struct wb_pdf_answer *answer)
{
	struct wb_pdf_tile_result *result;

	/* No more are ever out than there is room for; one that came past that is dropped. */
	if (pdf->results_count >= VIEW_RESULTS_MAX)
		return;

	/* The answer, the pixels taken over. */
	result = &pdf->results[pdf->results_count];
	result->tag = answer->tile.tag;
	result->drawn = answer->drawn;
	result->blank = answer->blank;
	result->pixels = answer->pixels;
	answer->pixels = NULL;
	pdf->results_count++;
}

/*
 * Reports the screen the viewer's window shows: its device pixels in a CSS
 * pixel, its size, and the part of the box it shows, all in device pixels.
 */
static void
view_screen(
	const struct page_pdf *pdf,
	double *scale,
	double *width,
	double *height,
	struct wb_pdf_tile_area *visible)
{
	double viewport_width;
	double viewport_height;
	double scroll_x;
	double scroll_y;
	double device;

	/* The window's size and scroll, in CSS pixels, at its scale. */
	device = pdf->window->device_scale;
	if (!(device > 0.0))
		device = 1.0;
	bind_window_viewport_exact(pdf->window, &viewport_width, &viewport_height);
	bind_window_scroll(pdf->window, &scroll_x, &scroll_y);
	*scale = device;
	*width = viewport_width * device;
	*height = viewport_height * device;

	/* The screen, in the pages' coordinates: the box's, moved across as the pages are. */
	visible->left = scroll_x * device - pdf->origin_x + view_pan_device(pdf);
	visible->top = scroll_y * device - pdf->origin_y;
	visible->right = visible->left + *width;
	visible->bottom = visible->top + *height;
}

/*
 * Draws what the box of the pages shows into a display list
 * (dom_document.pdf_paint): the ground, the pages and their tiles.
 */
static int
view_paint(
	const struct dom_document *document,
	struct paint_list *list,
	const struct paint_box *box)
{
	struct view_painting painting;
	struct page_pdf *pdf;
	uint64_t began;
	int error;

	/* Nothing before the pages are there. */
	pdf = document->pdf;
	if (pdf == NULL || !pdf->opened || pdf->pages.shown == 0U)
		return 0;
	if (box->width <= 0 || box->height <= 0)
		return 0;

	/* How the pages are shown now, then the ground and the pages, then their tiles. */
	began = wb_os_thread_ns();
	view_measure(pdf, box);
	error = view_paint_ground(pdf, list);
	if (error == 0) {
		painting.pdf = pdf;
		painting.list = list;
		painting.error = 0;
		(void)wb_pdf_tiles_each(&pdf->shown, &pdf->range, view_paint_tile, &painting);
		error = painting.error;
	}
	if (error == 0)
		error = view_paint_selection(pdf, list);
	pdf->listed = error == 0;
	pdf->stale = 0;
	wb_stats_max(WB_STAT_PDF_WORK_MAX_US, (int64_t)((wb_os_thread_ns() - began) / 1000U));
	return error;
}

/* Works out how the pages stand in the box and on the screen, and the part of the box the list draws tiles for. */
static void
view_measure(
	struct page_pdf *pdf,
	const struct paint_box *box)
{
	struct wb_pdf_tile_page page;
	struct wb_pdf_tile_area visible;
	double device;
	double width;
	double height;
	double box_width;
	double box_height;
	double widest;
	double content;

	/* The box, on whole device pixels. */
	pdf->origin_x = floor((double)box->x / VIEW_UNITS_PIXEL + 0.5);
	pdf->origin_y = floor((double)box->y / VIEW_UNITS_PIXEL + 0.5);
	box_width = (double)box->width / VIEW_UNITS_PIXEL;
	box_height = (double)box->height / VIEW_UNITS_PIXEL;
	pdf->box_height = box_height;

	/* Pages wider than the box are placed across their own width, and moved across it. */
	content = floor(view_content_width(pdf) * (pdf->scale > 0.0 ? pdf->scale : 1.0) + 0.5);
	if (content > box_width)
		box_width = content;

	/* The screen, and the rate it draws at. */
	view_screen(pdf, &device, &width, &height, &visible);
	pdf->screen_width = width;
	pdf->screen_height = height;
	widest = wb_pdf_pages_widest(&pdf->pages);
	pdf->shown.pages = &pdf->pages;
	pdf->shown.styled = (double)box->zoom;
	pdf->shown.box_width = box_width;
	pdf->shown.rate = wb_pdf_tiles_rate(width, height, pdf->pages.zoom, (double)box->zoom, widest);
	wb_pdf_tiles_page(&pdf->shown, 0U, &page);
	wb_pdf_tiles_viewport(pdf->tiles, width, height);
	wb_pdf_tiles_scale(pdf->tiles, page.scale);

	/* The screen and a screen on each side of it, within the box. */
	pdf->range.left = visible.left - width;
	pdf->range.right = visible.right + width;
	pdf->range.top = visible.top - height;
	pdf->range.bottom = visible.bottom + height;
	if (pdf->range.left < 0.0)
		pdf->range.left = 0.0;
	if (pdf->range.top < 0.0)
		pdf->range.top = 0.0;
	if (pdf->range.right > box_width)
		pdf->range.right = box_width;
	if (pdf->range.bottom > box_height)
		pdf->range.bottom = box_height;
}

/* Draws the grey ground, the white column past what the list draws, and the pages it draws as white paper. */
static int
view_paint_ground(
	struct page_pdf *pdf,
	struct paint_list *list)
{
	struct wb_pdf_tile_page page;
	double box_width;
	double box_height;
	double column;
	double left;
	uint32_t first;
	uint32_t end;
	uint32_t index;
	int error;

	/* The ground over the box, and as wide as the pages. */
	box_width = pdf->shown.box_width;
	box_height = pdf->box_height;
	error = view_paint_rect(pdf, list, 0.0, 0.0, box_width, box_height, VIEW_GROUND);
	if (error != 0)
		return error;

	/* Above and below what the list draws, a column as wide as the widest page, so a fast scroll shows paper. */
	column = ceil(wb_pdf_pages_widest(&pdf->pages) * pdf->pages.zoom * pdf->shown.styled);
	if (column > box_width)
		column = box_width;
	left = floor((box_width - column) / 2.0);
	if (pdf->range.top > 0.0) {
		error = view_paint_rect(pdf, list, left, 0.0, column, pdf->range.top, VIEW_PAPER);
		if (error != 0)
			return error;
	}
	if (pdf->range.bottom < box_height) {
		error = view_paint_rect(pdf, list, left, pdf->range.bottom, column, box_height - pdf->range.bottom, VIEW_PAPER);
		if (error != 0)
			return error;
	}

	/* The pages in what the list draws. */
	wb_pdf_pages_visible(&pdf->pages, pdf->range.top / pdf->shown.styled - 2.0, pdf->range.bottom / pdf->shown.styled + 2.0, &first, &end);
	for (index = first; index < end; index++) {
		wb_pdf_tiles_page(&pdf->shown, index, &page);
		error = view_paint_rect(pdf, list, (double)page.left, (double)page.top, (double)page.width, (double)page.height, VIEW_PAPER);
		if (error != 0)
			return error;
	}

	/* Succeeded: the paper is drawn. */
	return 0;
}

/* Draws the selection over the pages the list draws: a rectangle for each run of a line. */
static int
view_paint_selection(
	struct page_pdf *pdf,
	struct paint_list *list)
{
	const struct view_text *record;
	const struct wb_pdf_character *at;
	struct wb_pdf_tile_page place;
	double factor;
	double left;
	double top;
	double right;
	double bottom;
	uint32_t first;
	uint32_t end;
	uint32_t page;
	uint32_t from;
	uint32_t to;
	uint32_t index;
	int some;
	int breaks;
	int error;

	/* Nothing selected draws nothing. */
	if (!pdf->selection.set)
		return 0;
	wb_pdf_pages_visible(&pdf->pages, pdf->range.top / pdf->shown.styled - 2.0, pdf->range.bottom / pdf->shown.styled + 2.0, &first, &end);
	for (page = first; page < end; page++) {
		some = view_selected_range(pdf, page, &from, &to);
		if (!some)
			continue;
		record = view_text_find(pdf, page);
		wb_pdf_tiles_page(&pdf->shown, page, &place);
		factor = (double)place.scale / pdf->shown.rate;

		/* The run from from, until a line's end or a character off its height. */
		left = record->characters[from].left;
		top = record->characters[from].top;
		right = record->characters[from].right;
		bottom = record->characters[from].bottom;
		for (index = from + 1U; index <= to + 1U; index++) {
			breaks = 1;
			at = NULL;
			if (index <= to) {
				at = &record->characters[index];
				breaks = record->characters[index - 1U].line_end || at->top >= bottom || at->bottom <= top;
			}
			if (!breaks) {
				left = fmin(left, (double)at->left);
				top = fmin(top, (double)at->top);
				right = fmax(right, (double)at->right);
				bottom = fmax(bottom, (double)at->bottom);
				continue;
			}

			/* The run's rectangle, then the next one. */
			error = view_paint_rect(pdf, list, (double)place.left + left * factor, (double)place.top + top * factor,
			    (right - left) * factor, (bottom - top) * factor, VIEW_SELECTED);
			if (error != 0)
				return error;
			if (at == NULL)
				break;
			left = at->left;
			top = at->top;
			right = at->right;
			bottom = at->bottom;
		}
	}

	/* Succeeded: the selection is drawn. */
	return 0;
}

/* Adds a rectangle of the box, given in device pixels. */
static int
view_paint_rect(
	struct page_pdf *pdf,
	struct paint_list *list,
	double left,
	double top,
	double width,
	double height,
	uint32_t color)
{
	int error;

	/* In the list's units, at the box's place. */
	error = paint_add_rect(list, (layout_unit)((pdf->origin_x + left - view_pan_device(pdf)) * VIEW_UNITS_PIXEL), (layout_unit)((pdf->origin_y + top) * VIEW_UNITS_PIXEL),
	    (layout_unit)(width * VIEW_UNITS_PIXEL), (layout_unit)(height * VIEW_UNITS_PIXEL), color);
	return error;
}

/* Draws one tile of the range: the tiles of the scale before under one with no pixels, then the tile's picture. */
static int
view_paint_tile(
	void *context,
	const struct wb_pdf_tile_place *place)
{
	struct view_painting *painting;
	struct wb_pdf_tile_record *record;
	int state;

	/* The tile's record, held by the list. */
	painting = context;
	record = wb_pdf_tiles_hold(painting->pdf->tiles, place);
	if (record == NULL) {
		painting->error = ENOMEM;
		return 1;
	}
	painting->error = paint_keep_add(painting->list, record, wb_pdf_tiles_drop);
	if (painting->error != 0) {
		wb_pdf_tiles_drop(record);
		return 1;
	}

	/* A blank tile is the white paper; one not drawn too. */
	state = wb_pdf_tiles_state(record);
	if (state == WB_PDF_TILE_BLANK || state == WB_PDF_TILE_FAILED)
		return 0;

	/* While it has nothing, what the scale before showed of the same part. */
	if (state == WB_PDF_TILE_WAITING) {
		painting->error = view_paint_previous(painting, place);
		if (painting->error != 0)
			return 1;
	}

	/* The tile's picture, filled when its pixels come. */
	painting->error = view_paint_item(painting, PAINT_IMAGE, wb_pdf_tiles_bitmap(record), (double)place->left, (double)place->top,
	    (double)(place->right - place->left), (double)(place->bottom - place->top));
	return painting->error != 0;
}

/* Draws, cut to a tile's place, the tiles of the scale before that show the same part of the page. */
static int
view_paint_previous(
	struct view_painting *painting,
	const struct wb_pdf_tile_place *place)
{
	struct wb_pdf_tile_record *records[VIEW_PREVIOUS_MAX];
	size_t count;
	size_t index;
	int error;

	/* The records of the page at the scale before. */
	count = wb_pdf_tiles_previous(painting->pdf->tiles, place, records, VIEW_PREVIOUS_MAX);
	if (count == 0)
		return 0;

	/* Cut to the place, each one that reaches into it; the others are let go. */
	error = view_paint_item(painting, PAINT_CLIP, NULL, (double)place->left, (double)place->top,
	    (double)(place->right - place->left), (double)(place->bottom - place->top));
	for (index = 0; index < count; index++) {
		if (error != 0) {
			wb_pdf_tiles_drop(records[index]);
			continue;
		}
		error = view_paint_record(painting, place, records[index]);
	}
	if (error == 0)
		error = view_paint_item(painting, PAINT_UNCLIP, NULL, 0.0, 0.0, 0.0, 0.0);
	return error;
}

/* Draws a record of the scale before, stretched to the scale now, when it reaches into a place; the list holds it then. */
static int
view_paint_record(
	struct view_painting *painting,
	const struct wb_pdf_tile_place *place,
	struct wb_pdf_tile_record *record)
{
	struct wb_pdf_tile_place old;
	struct wb_pdf_tile_page page;
	const struct page_pdf *pdf;
	double factor;
	double left;
	double top;
	double width;
	double height;
	int error;

	/* Where its part of the page shows now. */
	pdf = painting->pdf;
	wb_pdf_tiles_page(&pdf->shown, place->page, &page);
	wb_pdf_tiles_record_place(record, &old);
	factor = (double)page.scale / (double)old.scale / pdf->shown.rate;
	left = (double)page.left + floor((double)old.x * factor + 0.5);
	top = (double)page.top + floor((double)old.y * factor + 0.5);
	width = floor((double)old.width * factor + 0.5);
	height = floor((double)old.height * factor + 0.5);
	if (left >= (double)place->right || left + width <= (double)place->left || top >= (double)place->bottom || top + height <= (double)place->top) {
		wb_pdf_tiles_drop(record);
		return 0;
	}

	/* The list's hold, then its picture. */
	error = paint_keep_add(painting->list, record, wb_pdf_tiles_drop);
	if (error != 0) {
		wb_pdf_tiles_drop(record);
		return error;
	}
	error = view_paint_item(painting, PAINT_IMAGE, wb_pdf_tiles_bitmap(record), left, top, width, height);
	return error;
}

/* Adds an item of a kind (a picture, or the start or end of a clip) over a rectangle of the box, in device pixels. */
static int
view_paint_item(
	struct view_painting *painting,
	int kind,
	const struct img_bitmap *image,
	double left,
	double top,
	double width,
	double height)
{
	struct paint_item item;
	struct page_pdf *pdf;
	int error;

	/* In the list's units, at the box's place. */
	pdf = painting->pdf;
	memset(&item, 0, sizeof(item));
	item.kind = kind;
	item.color = 0xff000000U;
	item.x = (layout_unit)((pdf->origin_x + left - view_pan_device(pdf)) * VIEW_UNITS_PIXEL);
	item.y = (layout_unit)((pdf->origin_y + top) * VIEW_UNITS_PIXEL);
	item.width = (layout_unit)(width * VIEW_UNITS_PIXEL);
	item.height = (layout_unit)(height * VIEW_UNITS_PIXEL);
	item.image = image;
	error = wb_vector_push(&painting->list->items, &item);
	return error;
}

/* Tells whether the list no longer draws what the screen needs: another scale or screen size, or near the end of what it draws. */
static int
view_range_short(
	const struct page_pdf *pdf)
{
	struct wb_pdf_tile_area visible;
	double device;
	double width;
	double height;

	/* A screen of another size draws at another rate. */
	view_screen(pdf, &device, &width, &height, &visible);
	if (width != pdf->screen_width || height != pdf->screen_height)
		return 1;

	/* Within half a screen of an end of what is drawn that is not the box's end. */
	if (visible.top - height / 2.0 < pdf->range.top && pdf->range.top > 0.5)
		return 1;
	if (visible.bottom + height / 2.0 > pdf->range.bottom && pdf->range.bottom < pdf->box_height - 0.5)
		return 1;
	if (visible.left - width / 2.0 < pdf->range.left && pdf->range.left > 0.5)
		return 1;
	if (visible.right + width / 2.0 > pdf->range.right && pdf->range.right < pdf->shown.box_width - 0.5)
		return 1;
	return 0;
}

/* Notes how long a call into the reader took, its wait for the reader's mutex within. */
static void
view_client_timed(
	uint64_t began)
{
	/* The longest so far. */
	wb_stats_max(WB_STAT_PDF_CLIENT_MAX_US, (int64_t)((wb_os_monotonic_ns() - began) / 1000U));
}
