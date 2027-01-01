/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The open document of PDF Viewer and the cache of its pages.
 *
 * The document is read by a worker of its own (worker.h), which has a
 * confined helper draw each page on white at the scale it is shown at.  No
 * call here waits: a raster that is not there is asked for, one question at a
 * time, and is put in its page when the answer is collected.  A page's words
 * are asked for the same way, once, and only while no page in view waits for
 * its pixels.  A raster is
 * kept until another scale of it arrives or the cache needs its memory, the
 * least recently shown page going first, and never one in the last frame.
 *
 * A page's thumbnail is drawn once to fit the sidebar's box; the thumbnails
 * far from the sidebar's view go when they pass their share of memory.
 *
 * The pages may be turned by quarter turns clockwise (Rotate): their sizes
 * and their words are then as shown, and their pixels arrive unturned and are
 * copied turned.
 */

#include "viewer.h"

#include "reader.h"
#include "worker.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The memory the page rasters may take together. */
#define DOCUMENT_CACHE_BYTES	((size_t)192 * 1024 * 1024)

/* The largest raster side, in pixels. */
#define DOCUMENT_RASTER_SIDE	8192

/* The memory the thumbnails may take together before those out of view go. */
#define DOCUMENT_THUMBNAIL_BYTES	((size_t)32 * 1024 * 1024)

static int usable_size(double width, double height);
static void open_outline(struct pv_document *document);
static void turn_point(double width, double height, unsigned quarters, double *x, double *y);
static void turn_text(double width, double height, unsigned quarters, struct pdf_page_text *text);
static void keep_text(struct pv_document *document, struct pv_answer *answer);
static void keep_drawing(struct pv_document *document, struct pv_answer *answer);
static void keep_raster(struct pv_document *document, struct pv_page *page, size_t index, struct pv_answer *answer);
static void keep_thumbnail(struct pv_document *document, struct pv_page *page, size_t index, struct pv_answer *answer);
static uint32_t *take_pixels(const struct pv_document *document, struct pv_answer *answer, int *width, int *height);
static void thumbnail_size(const struct pv_page *page, double *scale, int *width, int *height);
static void turn_pixels(const uint32_t *source, int width, int height, unsigned quarters, uint32_t *out);
static void unturned_size(const struct pv_document *document, const struct pv_page *page, double *width, double *height);
static void drop_thumbnail(struct pv_document *document, struct pv_page *page);
static void drop_raster(struct pv_document *document, struct pv_page *page);
static void evict(struct pv_document *document, size_t needed, size_t keep);

/*
 * Makes an open document of a worker and of its answer to the opening (no
 * error): the pages with their shown sizes, and the table of contents.  The
 * document takes the worker and what it needs of the answer, and the caller
 * releases the rest.
 *
 * Returns 0, or an errno value (EINVAL for a document without pages, ENOMEM),
 * with the document empty and the worker and the answer still the caller's.
 */
int
pv_document_adopt(
	struct pv_document *document,
	const char *path,
	struct pv_worker *worker,
	struct pv_answer *answer)
{
	struct pv_page *page;
	double width;
	double height;
	size_t index;
	int usable;

	/* Starts with nothing open. */
	memset(document, 0, sizeof(*document));
	snprintf(document->path, sizeof(document->path), "%s", path);

	/* A document without pages has nothing to show. */
	if (answer->count == 0U || answer->sides == NULL)
		return EINVAL;

	/* Allocates the pages. */
	document->pages = calloc(answer->count, sizeof(document->pages[0]));
	if (document->pages == NULL)
		return ENOMEM;
	document->count = answer->count;

	/* Takes each page's shown size; a size that cannot be laid out is shown as A4. */
	for (index = 0; index < document->count; index++) {
		page = &document->pages[index];
		page->width = 595.276;
		page->height = 841.89;
		width = (double)answer->sides[2U * index];
		height = (double)answer->sides[2U * index + 1U];
		usable = usable_size(width, height);
		if (usable) {
			page->width = width;
			page->height = height;
		}

		/* The widest and the tallest page, which the scroll mode fits. */
		if (page->width > document->widest)
			document->widest = page->width;
		if (page->height > document->tallest)
			document->tallest = page->height;
	}

	/* The worker, and the table of contents and the way the document asks to be shown. */
	document->worker = worker;
	document->outline = answer->outline;
	answer->outline = NULL;
	document->mode = answer->mode;
	open_outline(document);

	/* Succeeded: the pages can be shown. */
	return 0;
}

/*
 * Tells how many bytes a page's characters from one to another (both
 * included, within the page) take when copied: each character's as UTF-8, and
 * a newline after each line's end but the last character's.
 */
size_t
pv_document_text_bytes(
	const struct pdf_page_text *text,
	size_t from,
	size_t to)
{
	uint32_t character;
	size_t bytes;
	size_t at;

	/* Each character of the range. */
	bytes = 0;
	for (at = from; at <= to; at++) {
		/* One to four bytes, by the character's size. */
		character = text->characters[at].character;
		bytes++;
		if (character >= 0x80U)
			bytes++;
		if (character >= 0x800U)
			bytes++;
		if (character >= 0x10000U)
			bytes++;

		/* A newline after a line's end. */
		if ((text->characters[at].flags & PDF_TEXT_LINE_END) != 0U && at < to)
			bytes++;
	}

	/* Succeeded: the bytes. */
	return bytes;
}

/*
 * Closes the document: frees its pages' rasters and words and lets go of its
 * worker, without waiting for it.
 */
void
pv_document_close(
	struct pv_document *document)
{
	size_t index;

	/* Frees each page's raster, thumbnail, words and Find's keys. */
	for (index = 0; document->pages != NULL && index < document->count; index++) {
		free(document->pages[index].raster);
		free(document->pages[index].thumbnail);
		pv_text_free(document->pages[index].text);
		pv_find_key_free(document->pages[index].find_key);
	}

	/* The pages themselves, and the table of contents. */
	free(document->pages);
	pv_outline_free(document->outline);
	free(document->outline_open);

	/* The worker, whose thread ends the helper. */
	pv_worker_close(document->worker);

	/* Nothing is open any more. */
	memset(document, 0, sizeof(*document));
}

/*
 * Takes the worker's answer, if there is one.  A drawing or a page's words
 * are put in their page.
 *
 * Returns 0 when there was none; 1 for a drawing or words, answer then
 * holding only its question; 2 for any other answer, which the caller uses
 * and releases.
 */
int
pv_document_collect(
	struct pv_document *document,
	struct pv_answer *answer)
{
	struct pv_ask ask;
	int taken;

	/* Nothing to take without a worker or without an answer. */
	if (document->worker == NULL)
		return 0;
	taken = pv_worker_take(document->worker, answer);
	if (taken == 0)
		return 0;

	/* Only a drawing and a page's words are put in the pages here. */
	if (answer->ask.kind != PV_ASK_DRAW && answer->ask.kind != PV_ASK_TEXT)
		return 2;

	/* Keeps it, then frees what was not kept, the question staying. */
	if (answer->ask.kind == PV_ASK_TEXT) {
		keep_text(document, answer);
	} else {
		keep_drawing(document, answer);
	}
	ask = answer->ask;
	pv_answer_release(answer);
	answer->ask = ask;

	/* Succeeded: a drawing or a page's words were collected. */
	return 1;
}

/*
 * Reports a page's words, asking the worker for them when they are not there
 * and no page in view waits for its pixels.
 *
 * Returns 0 with *text (NULL: the page's words cannot be read, or the
 * document does not have the page), or EAGAIN when they are not there yet.
 */
int
pv_document_text(
	struct pv_document *document,
	size_t index,
	const struct pdf_page_text **text)
{
	struct pv_page *page;
	struct pv_ask ask;
	int error;

	/* Nothing until the words are known. */
	*text = NULL;
	if (index >= document->count)
		return 0;

	/* Words that have come, or that could not be read, are kept. */
	page = &document->pages[index];
	if (page->text_read) {
		*text = page->text;
		return 0;
	}

	/* The pixels of a page in view come first. */
	if (document->wanted)
		return EAGAIN;

	/* The question; a busy worker is asked again once it answers. */
	memset(&ask, 0, sizeof(ask));
	ask.kind = PV_ASK_TEXT;
	ask.page = index;
	ask.mark = pv_clock();
	error = pv_worker_ask(document->worker, &ask);
	if (error == 0 || error == EBUSY)
		return EAGAIN;

	/* No question can be put: the page has no words. */
	page->text_read = 1;
	pv_log("TEXT failed page=%lu error=%d", (unsigned long)index, error);
	return 0;
}

/*
 * Says that a frame is about to be drawn: the rasters it asks for are the
 * ones in view, which the cache keeps.
 */
void
pv_document_frame(
	struct pv_document *document)
{
	/* What is used past this point is in the frame. */
	document->frame = document->clock;
	document->wanted = 0;
}

/*
 * Reports a page's raster at a scale (pixels a point), asking the worker for
 * it when it is not there; ahead says that the page is not in view, which
 * neither marks it used nor lets it push other rasters out.
 *
 * *shown is the page, with the raster it has at another scale still in it.
 * A page too large for DOCUMENT_RASTER_SIDE a side is drawn at a smaller
 * scale, which raster_scale says.  Returns 0 with the raster; EAGAIN when it
 * was asked for or the worker is busy; ENOSPC (ahead only) when the cache has
 * no room for it; the page's error; or EINVAL for a page the document does
 * not have.
 */
int
pv_document_raster(
	struct pv_document *document,
	size_t index,
	double scale,
	int ahead,
	const struct pv_page **shown)
{
	struct pv_page *page;
	struct pv_ask ask;
	double difference;
	size_t held;
	size_t needed;
	int width;
	int height;
	int error;

	/* Refuses a page the document does not have. */
	if (index >= document->count)
		return EINVAL;
	page = &document->pages[index];
	*shown = page;

	/* A page in view is used now; one drawn ahead is not, so that it goes first. */
	if (!ahead) {
		document->clock++;
		page->used = document->clock;
	}

	/* Keeps the raster within the largest side, before the scale is compared. */
	if (page->width * scale > (double)DOCUMENT_RASTER_SIDE)
		scale = (double)DOCUMENT_RASTER_SIDE / page->width;
	if (page->height * scale > (double)DOCUMENT_RASTER_SIDE)
		scale = (double)DOCUMENT_RASTER_SIDE / page->height;

	/* A raster at the scale is kept. */
	if (page->raster != NULL) {
		difference = page->raster_scale - scale;
		if (difference < 1e-6 && difference > -1e-6)
			return 0;
	}

	/* A page that could not be drawn is not asked for again. */
	if (page->error != 0)
		return page->error;

	/* The raster's size. */
	width = (int)ceil(page->width * scale - 1e-6);
	height = (int)ceil(page->height * scale - 1e-6);
	if (width < 1)
		width = 1;
	if (height < 1)
		height = 1;

	/* One drawn ahead must fit without pushing another raster out, its own old one aside. */
	if (ahead) {
		needed = (size_t)width * (size_t)height * 4;
		held = document->raster_bytes;
		if (page->raster != NULL)
			held -= (size_t)page->raster_width * (size_t)page->raster_height * 4;
		if (held + needed > DOCUMENT_CACHE_BYTES)
			return ENOSPC;
	}

	/* The question, whose pixels are unturned; the mark is when it was put. */
	memset(&ask, 0, sizeof(ask));
	ask.kind = PV_ASK_DRAW;
	ask.page = index;
	ask.scale = scale;
	ask.width = width;
	ask.height = height;
	if (document->turns % 2U != 0U) {
		ask.width = height;
		ask.height = width;
	}
	ask.mark = pv_clock();

	/* A busy worker is asked again once it answers; a page in view is then wanted. */
	error = pv_worker_ask(document->worker, &ask);
	if (error == EBUSY) {
		if (!ahead)
			document->wanted = 1;
		return EAGAIN;
	}

	/* Anything else says that no question can be put. */
	if (error != 0)
		return error;

	/* Asked: the raster comes with the answer. */
	return EAGAIN;
}

/*
 * Frees the rasters of the pages outside a range, which the view no
 * longer shows (their sizes, words and thumbnails are kept).
 */
void
pv_document_trim(
	struct pv_document *document,
	size_t keep_first,
	size_t keep_last)
{
	size_t index;

	/* Frees each raster outside the range while the cache is above half its size. */
	for (index = 0; index < document->count; index++) {
		if (document->raster_bytes <= DOCUMENT_CACHE_BYTES / 2)
			break;
		if (index >= keep_first && index <= keep_last)
			continue;
		drop_raster(document, &document->pages[index]);
	}
}

/*
 * Asks the worker for a page's thumbnail, the page on white scaled to fit the
 * sidebar's box, when it has none; a busy worker is asked another time.
 */
void
pv_document_thumbnail(
	struct pv_document *document,
	size_t index)
{
	struct pv_page *page;
	struct pv_ask ask;
	double scale;
	int width;
	int height;

	/* Refuses a page the document does not have. */
	if (index >= document->count)
		return;
	page = &document->pages[index];

	/* A thumbnail is made once, and none for a page that could not be drawn. */
	if (page->thumbnail != NULL || page->error != 0)
		return;

	/* The size that fits the page in the box. */
	thumbnail_size(page, &scale, &width, &height);

	/* The question, whose pixels are unturned; the mark is when it was put. */
	memset(&ask, 0, sizeof(ask));
	ask.kind = PV_ASK_DRAW;
	ask.page = index;
	ask.scale = scale;
	ask.width = width;
	ask.height = height;
	if (document->turns % 2U != 0U) {
		ask.width = height;
		ask.height = width;
	}
	ask.thumbnail = 1;
	ask.mark = pv_clock();

	/* A refused question leaves the thumbnail missing, to be asked for again. */
	(void)pv_worker_ask(document->worker, &ask);
}

/*
 * Frees the thumbnails of the pages outside a range, which the sidebar no
 * longer shows, while the thumbnails take more than their share of memory.
 */
void
pv_document_trim_thumbnails(
	struct pv_document *document,
	size_t keep_first,
	size_t keep_last)
{
	size_t index;

	/* Nothing goes while the thumbnails fit. */
	if (document->thumbnail_bytes <= DOCUMENT_THUMBNAIL_BYTES)
		return;

	/* Frees each thumbnail outside the range. */
	for (index = 0; index < document->count; index++) {
		if (index >= keep_first && index <= keep_last)
			continue;
		drop_thumbnail(document, &document->pages[index]);
	}
}

/*
 * Turns every page of the document by quarter turns clockwise (1 or 3):
 * their sizes, the words read and the widest and tallest; their rasters and
 * thumbnails are drawn anew.
 */
void
pv_document_turn(
	struct pv_document *document,
	unsigned quarters)
{
	struct pv_page *page;
	double width;
	size_t index;

	/* The turns the document now has. */
	document->turns = (document->turns + quarters) % 4U;

	/* Each page as shown now, turned; the widest and the tallest anew. */
	document->widest = 0.0;
	document->tallest = 0.0;
	for (index = 0; index < document->count; index++) {
		page = &document->pages[index];
		if (page->text != NULL)
			turn_text(page->width, page->height, quarters, page->text);
		if (quarters % 2U != 0U) {
			width = page->width;
			page->width = page->height;
			page->height = width;
		}
		drop_raster(document, page);
		drop_thumbnail(document, page);
		if (page->width > document->widest)
			document->widest = page->width;
		if (page->height > document->tallest)
			document->tallest = page->height;
	}
}

/*
 * Gives a point of a page as shown as the point of the page unturned that
 * the reader knows.
 */
void
pv_document_unturn_point(
	const struct pv_document *document,
	size_t index,
	double *x,
	double *y)
{
	const struct pv_page *page;

	/* The rest of a whole turn, from the page as shown. */
	page = &document->pages[index];
	turn_point(page->width, page->height, (4U - document->turns) % 4U, x, y);
}

/*
 * Turns a page's words, just read by the reader (the page unturned), as the
 * page is shown.
 */
void
pv_document_turn_text(
	const struct pv_document *document,
	size_t index,
	struct pdf_page_text *text)
{
	double width;
	double height;

	/* The page's size before the turns, then the turns. */
	unturned_size(document, &document->pages[index], &width, &height);
	turn_text(width, height, document->turns, text);
}

/* Frees a page's thumbnail and uncounts its bytes. */
static void
drop_thumbnail(
	struct pv_document *document,
	struct pv_page *page)
{
	size_t bytes;

	/* Nothing to free for a page without one. */
	if (page->thumbnail == NULL)
		return;

	/* Uncounts and frees it. */
	bytes = (size_t)page->thumbnail_width * (size_t)page->thumbnail_height * 4;
	document->thumbnail_bytes -= bytes;
	free(page->thumbnail);
	page->thumbnail = NULL;
	page->thumbnail_width = 0;
	page->thumbnail_height = 0;
}

/* Tells whether a page's shown size is one the viewer can lay out (1 to 20,000 points a side). */
static int
usable_size(
	double width,
	double height)
{
	/* Too small, or not a number. */
	if (!(width >= 1.0 && height >= 1.0))
		return 0;

	/* Too large. */
	if (width >= 20000.0 || height >= 20000.0)
		return 0;

	/* A size to lay out. */
	return 1;
}

/* Opens the rows of the table of contents taken from the worker, the top rows' own; on failure there is no table. */
static void
open_outline(
	struct pv_document *document)
{
	const struct pdf_outline_row *row;
	size_t index;

	/* A document without one has none to open. */
	if (document->outline == NULL)
		return;

	/* Which rows' children are shown. */
	document->outline_open = calloc(document->outline->count, sizeof(document->outline_open[0]));
	if (document->outline_open == NULL) {
		pv_outline_free(document->outline);
		document->outline = NULL;
		return;
	}

	/* The top rows' own, unless the document asks them closed. */
	for (index = 0; index < document->outline->count; index++) {
		row = &document->outline->rows[index];
		if (row->depth == 0U && (row->flags & PDF_OUTLINE_CLOSED) == 0U)
			document->outline_open[index] = 1U;
	}

	pv_log("OUTLINE rows=%lu", (unsigned long)document->outline->count);
}

/* Frees a page's raster and uncounts its bytes. */
static void
drop_raster(
	struct pv_document *document,
	struct pv_page *page)
{
	size_t bytes;

	/* Nothing to free for a page without one. */
	if (page->raster == NULL)
		return;

	/* Uncounts and frees it. */
	bytes = (size_t)page->raster_width * (size_t)page->raster_height * 4;
	document->raster_bytes -= bytes;
	free(page->raster);
	page->raster = NULL;
	page->raster_width = 0;
	page->raster_height = 0;
	page->raster_scale = 0.0;
}

/* Frees the least recently shown rasters until a new one of some bytes fits, never the page kept or one in the last frame. */
static void
evict(
	struct pv_document *document,
	size_t needed,
	size_t keep)
{
	size_t index;
	size_t oldest;
	uint64_t oldest_used;

	/* Frees one raster at a time while the new one does not fit. */
	while (document->raster_bytes + needed > DOCUMENT_CACHE_BYTES) {
		/* Finds the least recently shown raster. */
		oldest = document->count;
		oldest_used = 0;
		for (index = 0; index < document->count; index++) {
			if (index == keep || document->pages[index].raster == NULL)
				continue;
			if (document->pages[index].used > document->frame)
				continue;
			if (oldest == document->count || document->pages[index].used < oldest_used) {
				oldest = index;
				oldest_used = document->pages[index].used;
			}
		}

		/* Nothing is left to free. */
		if (oldest == document->count)
			return;
		drop_raster(document, &document->pages[oldest]);
	}
}

/* Turns a point of a page of a size by quarter turns clockwise: each takes (x, y) of (w, h) to (h - y, x) of (h, w). */
static void
turn_point(
	double width,
	double height,
	unsigned quarters,
	double *x,
	double *y)
{
	double across;
	double side;
	unsigned quarter;

	/* One quarter at a time, the sides changing places. */
	for (quarter = 0U; quarter < quarters; quarter++) {
		across = height - *y;
		*y = *x;
		*x = across;
		side = width;
		width = height;
		height = side;
	}
}

/* Turns every corner of every character of a page's words, the page of a size before the turns. */
static void
turn_text(
	double width,
	double height,
	unsigned quarters,
	struct pdf_page_text *text)
{
	double *quad;
	size_t at;
	unsigned corner;

	/* Each corner of each character. */
	for (at = 0; at < text->count; at++) {
		quad = text->characters[at].quad;
		for (corner = 0; corner < 4U; corner++)
			turn_point(width, height, quarters, &quad[corner * 2U], &quad[corner * 2U + 1U]);
	}
}

/* Puts a page's words in it, turned as the page is shown; a page whose words could not be read has none. */
static void
keep_text(
	struct pv_document *document,
	struct pv_answer *answer)
{
	struct pv_page *page;
	size_t index;

	/* The page they were asked for, whose words are now known. */
	index = answer->ask.page;
	if (index >= document->count)
		return;
	page = &document->pages[index];
	page->text_read = 1;

	/* Words that could not be read are not asked for again. */
	if (answer->error != 0) {
		pv_log("TEXT failed page=%lu error=%d", (unsigned long)index, answer->error);
		return;
	}

	/* Turned as the document is now, and the page's from here on. */
	pv_document_turn_text(document, index, answer->text);
	page->text = answer->text;
	answer->text = NULL;

	/* The bytes all of them take, for a copy of the whole page. */
	if (page->text->count > 0U)
		page->text_bytes = pv_document_text_bytes(page->text, 0U, page->text->count - 1U);
	pv_log("TEXT page=%lu characters=%lu", (unsigned long)index, (unsigned long)page->text->count);
}

/* Puts a drawing's answer in its page: why it failed, or its raster or thumbnail and flags. */
static void
keep_drawing(
	struct pv_document *document,
	struct pv_answer *answer)
{
	struct pv_page *page;
	size_t index;

	/* The page it was asked for. */
	index = answer->ask.page;
	if (index >= document->count)
		return;
	page = &document->pages[index];

	/* A page that could not be drawn keeps the error, and the pixels it has. */
	if (answer->error != 0) {
		page->error = answer->error;
		pv_log("PAGE index=%lu render-error=%d", (unsigned long)index, answer->error);
		return;
	}

	/* The flags of what the page left out join the document's. */
	page->flags = answer->flags;
	document->flags |= answer->flags;

	/* The sidebar's thumbnail, or the raster of the page. */
	if (answer->ask.thumbnail) {
		keep_thumbnail(document, page, index, answer);
		return;
	}
	keep_raster(document, page, index, answer);
}

/* Keeps a drawing as a page's raster, in place of the one it had. */
static void
keep_raster(
	struct pv_document *document,
	struct pv_page *page,
	size_t index,
	struct pv_answer *answer)
{
	uint32_t *pixels;
	size_t count;
	int width;
	int height;

	/* The pixels turned as the document is now. */
	pixels = take_pixels(document, answer, &width, &height);
	if (pixels == NULL) {
		page->error = ENOMEM;
		return;
	}

	/* The old raster goes, and others out of view when the cache would pass its size. */
	drop_raster(document, page);
	count = (size_t)width * (size_t)height;
	evict(document, count * 4, index);

	/* Keeps the raster. */
	page->raster = pixels;
	page->raster_width = width;
	page->raster_height = height;
	page->raster_scale = answer->ask.scale;
	document->raster_bytes += count * 4;
	pv_log("RASTER index=%lu size=%dx%d ms=%lu", (unsigned long)index, width, height, (unsigned long)(pv_clock() - answer->ask.mark));
}

/* Keeps a drawing as a page's thumbnail, unless a turn since it was asked for changed its size. */
static void
keep_thumbnail(
	struct pv_document *document,
	struct pv_page *page,
	size_t index,
	struct pv_answer *answer)
{
	uint32_t *pixels;
	double scale;
	int width;
	int height;

	/* A thumbnail asked for before a turn is of the wrong scale, and is asked for again. */
	thumbnail_size(page, &scale, &width, &height);
	if (answer->ask.scale != scale)
		return;

	/* The pixels turned as the document is now. */
	pixels = take_pixels(document, answer, &width, &height);
	if (pixels == NULL) {
		page->error = ENOMEM;
		return;
	}

	/* The page keeps its thumbnail. */
	drop_thumbnail(document, page);
	page->thumbnail = pixels;
	page->thumbnail_width = width;
	page->thumbnail_height = height;
	document->thumbnail_bytes += (size_t)width * (size_t)height * 4;
	pv_log("THUMBNAIL index=%lu size=%dx%d ms=%lu", (unsigned long)index, width, height, (unsigned long)(pv_clock() - answer->ask.mark));
}

/*
 * Takes the pixels of a drawing's answer turned as the document is, with
 * their shown size (NULL without memory, the answer then keeping its own).
 */
static uint32_t *
take_pixels(
	const struct pv_document *document,
	struct pv_answer *answer,
	int *width,
	int *height)
{
	uint32_t *turned;
	uint32_t *pixels;

	/* The sides as shown: an odd turn swaps them. */
	*width = answer->width;
	*height = answer->height;
	if (document->turns % 2U != 0U) {
		*width = answer->height;
		*height = answer->width;
	}

	/* Unturned, the answer's pixels move to the page as they are. */
	if (document->turns == 0U) {
		pixels = answer->pixels;
		answer->pixels = NULL;
		return pixels;
	}

	/* Turned into pixels of the shown sides. */
	turned = malloc((size_t)*width * (size_t)*height * 4);
	if (turned == NULL)
		return NULL;
	turn_pixels(answer->pixels, answer->width, answer->height, document->turns, turned);

	/* Succeeded: the page turned. */
	return turned;
}

/* The scale that fits a page in the sidebar's box, and the thumbnail's size. */
static void
thumbnail_size(
	const struct pv_page *page,
	double *scale,
	int *width,
	int *height)
{
	double tall_scale;

	/* Fits the width, or the height when that is the tighter. */
	*scale = (double)PV_THUMBNAIL_WIDTH / page->width;
	tall_scale = (double)PV_THUMBNAIL_HEIGHT / page->height;
	if (tall_scale < *scale)
		*scale = tall_scale;

	/* At least a pixel each way. */
	*width = (int)ceil(page->width * *scale - 1e-6);
	*height = (int)ceil(page->height * *scale - 1e-6);
	if (*width < 1)
		*width = 1;
	if (*height < 1)
		*height = 1;
}

/* Copies pixels of a size turned by quarter turns (1 to 3) clockwise. */
static void
turn_pixels(
	const uint32_t *source,
	int width,
	int height,
	unsigned quarters,
	uint32_t *out)
{
	uint32_t value;
	int across;
	int down;

	/* Each pixel to its place after the turns. */
	for (down = 0; down < height; down++) {
		for (across = 0; across < width; across++) {
			value = source[(size_t)down * (size_t)width + (size_t)across];
			if (quarters == 1U)
				out[(size_t)across * (size_t)height + (size_t)(height - 1 - down)] = value;
			else if (quarters == 2U)
				out[(size_t)(height - 1 - down) * (size_t)width + (size_t)(width - 1 - across)] = value;
			else
				out[(size_t)(width - 1 - across) * (size_t)height + (size_t)down] = value;
		}
	}
}

/* Gives a page's size before the document's turns. */
static void
unturned_size(
	const struct pv_document *document,
	const struct pv_page *page,
	double *width,
	double *height)
{
	/* An odd turn swapped the sides. */
	*width = page->width;
	*height = page->height;
	if (document->turns % 2U != 0U) {
		*width = page->height;
		*height = page->width;
	}
}
