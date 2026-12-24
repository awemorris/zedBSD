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
 */

#include "pdf/pdf-view.h"

#include "base/encoding.h"
#include "base/os-net.h"
#include "base/os-time.h"
#include "bind/internal.h"
#include "dom/dom.h"
#include "html/html.h"
#include "pdf/pdf-client.h"
#include "pdf/pdf-pages.h"
#include "vm/vm.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The room above the box of the pages (the bar and a gap) and below it, in CSS pixels, as the markup's style says. */
#define VIEW_TOP		52.0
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
	"</style>\n</head>\n<body>\n"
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
};

static int view_parse(struct dom_document *document);
static void view_release(struct dom_document *document);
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

	/* The location is not read: the viewer shows the document from its first page. */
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

	/* The viewer's record and its reader. */
	pdf = calloc(1, sizeof(*pdf));
	if (pdf == NULL)
		return ENOMEM;
	pdf->window = window;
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

	/* Into the page's list, and the document. */
	pdf->next = *list;
	pdf->link = list;
	if (pdf->next != NULL)
		pdf->next->link = &pdf->next;
	*list = pdf;
	document->pdf = pdf;
	document->pdf_release = view_release;

	/* The reader starts the helper. */
	wb_pdf_client_set_visible(pdf->client, 1);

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
 * Ends the helpers of a page put away.
 */
void
pdf_view_suspend(
	struct page_pdf *first)
{
	struct page_pdf *pdf;

	/* Each viewer of the page; the bytes, the sizes and the scroll stay. */
	for (pdf = first; pdf != NULL; pdf = pdf->next)
		wb_pdf_client_suspend(pdf->client);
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

	/* The reader ends by itself. */
	wb_pdf_client_detach(&pdf->client);
	wb_pdf_pages_release(&pdf->pages);
	free(pdf);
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
	anchored = pdf->opened && pdf->pages.shown != 0U && scroll_y > VIEW_TOP;
	page = 0U;
	fraction = 0.0;
	if (anchored)
		wb_pdf_pages_anchor(&pdf->pages, scroll_y - VIEW_TOP, &page, &fraction);

	/* A window of another size or scale arranges the pages anew. */
	bind_window_viewport_exact(pdf->window, &viewport, &height);
	changed = viewport != pdf->viewport || pdf->window->device_scale != pdf->scale;

	/* What the reader answered. */
	for (;;) {
		taken = wb_pdf_client_take(pdf->client, &answer);
		if (!taken)
			break;
		view_answer(pdf, &answer);
		if (answer.kind != WB_PDF_ANSWER_TILE)
			changed = 1;
		wb_pdf_answer_release(&answer);
	}
	if (!changed)
		return;

	/* The pages at the zoom for the window, then the viewer's elements. */
	view_arrange(pdf, page);
	view_write(pdf, document);

	/* The place read stays where it was in the window. */
	if (!anchored || pdf->pages.shown == 0U)
		return;
	place = VIEW_TOP + wb_pdf_pages_place(&pdf->pages, page, fraction);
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
	limit = wb_pdf_pages_zoom_limit(&pdf->pages, current, scale, VIEW_TOP + VIEW_BOTTOM);
	if (limit > 0.0 && limit < zoom)
		zoom = limit;
	wb_pdf_pages_arrange(&pdf->pages, zoom, scale, VIEW_TOP + VIEW_BOTTOM);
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
	int locked;

	/* The box of the pages, in layout units before the styles' zoom. */
	width = 0;
	height = 0;
	if (pdf->opened) {
		width = (int64_t)llround(pdf->pages.width * VIEW_UNITS_PIXEL);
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
	string = vm_string_from_utf8(document->heap, value, strlen(value));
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
