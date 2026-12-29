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
#include "pdf/pdf-tiles.h"
#include "vm/vm.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
	"#pdf-pages { display: block; margin: 0 auto; }\n"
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
#define VIEW_COUNT		"/ %u"
#define VIEW_ZOOM		"%u%%"
#define VIEW_BOX_LABEL		"PDF document, %u pages"
#define VIEW_NOT_DRAWN		"Some pages could not be drawn."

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
	double scale;			/* and its device pixels in a CSS pixel */

	/* The tiles, and the answers for them not put into their records yet. */
	struct wb_pdf_tiles *tiles;
	struct wb_pdf_tile_result results[VIEW_RESULTS_MAX];
	unsigned results_count;
	int noted;			/* the note says some pages could not be drawn */
	int visible;			/* what the reader was last told */
	double top;			/* the room above the box, in CSS pixels */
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
static void view_toolbar_hide(struct page_pdf *pdf, struct dom_document *document);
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
static int view_paint_ground(struct page_pdf *pdf, struct paint_list *list, const struct paint_box *box);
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

	/* Each viewer of the page. */
	for (pdf = first; pdf != NULL; pdf = pdf->next)
		view_take(pdf);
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
	void *context)
{
	struct wb_pdf_tile_area visible;
	struct page_pdf *pdf;
	struct dom_document *document;
	double scale;
	double width;
	double height;
	int shown;
	int repaint;
	int done;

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

		/* The tiles the screen shows; with all of them there, the ones of the scale before are done with. */
		view_screen(pdf, &scale, &width, &height, &visible);
		done = wb_pdf_tiles_ask(pdf->tiles, &pdf->shown, &visible);
		if (done)
			wb_pdf_tiles_forget_previous(pdf->tiles);
	}

	/* Succeeded: whether the list is to be painted again. */
	return repaint;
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
		if (viewport != pdf->viewport || pdf->window->device_scale != pdf->scale)
			return 1;
	}

	/* None changed. */
	return 0;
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
	if (toolbar_off)
		view_toolbar_hide(pdf, document);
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

/* Leaves the bar out (#toolbar=0): the pages start at the top, and the note with them. */
static void
view_toolbar_hide(
	struct page_pdf *pdf,
	struct dom_document *document)
{
	double scroll_x;
	double scroll_y;

	/* The room above the box goes; a place past the old room stays where it was in the pages. */
	bind_window_scroll(pdf->window, &scroll_x, &scroll_y);
	if (pdf->opened && pdf->top > VIEW_TOP_BARE && scroll_y > pdf->top)
		bind_window_scroll_move(pdf->window, scroll_x, scroll_y - (pdf->top - VIEW_TOP_BARE));

	/* The room above the box, as the style now says. */
	pdf->top = VIEW_TOP_BARE;
	view_show(document, "pdf-bar", 0);
	view_attribute(document, "pdf-body", "style", "padding-top: 8px");
	view_attribute(document, "pdf-note", "style", "top: 0");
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
	struct dom_document *document;
	double scroll_x;
	double scroll_y;
	double viewport;
	double height;
	double fraction;
	double place;
	uint64_t began;
	uint32_t page;
	int anchored;
	int changed;
	int taken;

	/* The document the viewer is in. */
	document = pdf->window->document;
	if (document == NULL || document->pdf != pdf)
		return;

	/* The place being read, as a page and a part of it, before anything moves (none above the box). */
	bind_window_scroll(pdf->window, &scroll_x, &scroll_y);
	anchored = pdf->opened && pdf->pages.shown != 0U && scroll_y > pdf->top;
	page = 0U;
	fraction = 0.0;
	if (anchored)
		wb_pdf_pages_anchor(&pdf->pages, scroll_y - pdf->top, &page, &fraction);

	/* The page a fragment asked for is held until the reader scrolls away from where the view was left for it. */
	if (pdf->wanted != 0U && pdf->wanted_at >= 0.0 && fabs(scroll_y - pdf->wanted_at) >= 0.5)
		pdf->wanted = 0U;

	/* A window of another size or scale arranges the pages anew. */
	bind_window_viewport_exact(pdf->window, &viewport, &height);
	changed = viewport != pdf->viewport || pdf->window->device_scale != pdf->scale;

	/* What the reader answered. */
	for (;;) {
		began = wb_os_monotonic_ns();
		taken = wb_pdf_client_take(pdf->client, &answer);
		view_client_timed(began);
		if (!taken)
			break;
		if (answer.kind == WB_PDF_ANSWER_TILE) {
			view_tile_answer(pdf, &answer);
		} else {
			view_answer(pdf, &answer);
			changed = 1;
		}
		wb_pdf_answer_release(&answer);
	}
	if (!changed)
		return;

	/* A page the fragment asked for is kept among those shown, and moved to instead of the place read. */
	if (pdf->wanted != 0U && pdf->opened) {
		page = pdf->wanted - 1U;
		if (page >= pdf->pages.count)
			page = pdf->pages.count - 1U;
		anchored = 0;
	}

	/* The pages at the zoom for the window, then the viewer's elements, and the list painted again. */
	view_arrange(pdf, page);
	view_write(pdf, document);
	if (pdf->listed && pdf->stale == 0)
		pdf->stale = 1;

	/* The page asked for, once the pages stand, and again as their sizes come. */
	view_jump(pdf);

	/* The place read stays where it was in the window. */
	if (!anchored || pdf->pages.shown == 0U)
		return;
	place = pdf->top + wb_pdf_pages_place(&pdf->pages, page, fraction);
	if (fabs(place - scroll_y) >= 0.5)
		bind_window_scroll_move(pdf->window, scroll_x, place);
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

	/* The window's width and scale. */
	bind_window_viewport_exact(pdf->window, &viewport, &height);
	scale = pdf->window->device_scale;
	pdf->viewport = viewport;
	pdf->scale = scale;
	if (!pdf->opened)
		return;
	if (!(scale > 0.0))
		scale = 1.0;

	/* The window's width, when it is known, and never more than 100 %. */
	zoom = VIEW_ZOOM_FIRST_MOST;
	widest = wb_pdf_pages_widest(&pdf->pages);
	if (viewport > 0.0 && widest > 0.0) {
		fit = (viewport - 2.0 * VIEW_SIDE) / widest;
		if (fit < zoom)
			zoom = fit;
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
	double whole;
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
		whole = ceil(pdf->pages.width * device - VIEW_WIDTH_SLACK);
		width = (int64_t)ceil(whole * VIEW_UNITS_PIXEL / device);
		height = (int64_t)llround(wb_pdf_pages_height(&pdf->pages) * VIEW_UNITS_PIXEL);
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

	/* The screen, in the box's coordinates. */
	visible->left = scroll_x * device - pdf->origin_x;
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
	error = view_paint_ground(pdf, list, box);
	if (error == 0) {
		painting.pdf = pdf;
		painting.list = list;
		painting.error = 0;
		(void)wb_pdf_tiles_each(&pdf->shown, &pdf->range, view_paint_tile, &painting);
		error = painting.error;
	}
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

	/* The box, on whole device pixels. */
	pdf->origin_x = floor((double)box->x / VIEW_UNITS_PIXEL + 0.5);
	pdf->origin_y = floor((double)box->y / VIEW_UNITS_PIXEL + 0.5);
	box_width = (double)box->width / VIEW_UNITS_PIXEL;
	box_height = (double)box->height / VIEW_UNITS_PIXEL;
	pdf->box_height = box_height;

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
	struct paint_list *list,
	const struct paint_box *box)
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

	/* The ground over the box. */
	box_width = (double)box->width / VIEW_UNITS_PIXEL;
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
	error = paint_add_rect(list, (layout_unit)((pdf->origin_x + left) * VIEW_UNITS_PIXEL), (layout_unit)((pdf->origin_y + top) * VIEW_UNITS_PIXEL),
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
	count = wb_pdf_tiles_previous(painting->pdf->tiles, place->page, records, VIEW_PREVIOUS_MAX);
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
	item.x = (layout_unit)((pdf->origin_x + left) * VIEW_UNITS_PIXEL);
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
