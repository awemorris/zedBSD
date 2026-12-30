/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The open document of PDF Viewer and the cache of its pages.
 *
 * A page is interpreted once into its display list, when it is first
 * shown, and rasterized on white at the scale it is shown at; the raster
 * is kept until the scale changes or the cache needs its memory, the least
 * recently shown page going first.
 *
 * A page's thumbnail (ws079-p015) is rasterized once to fit the sidebar's
 * box.  A page interpreted only for its thumbnail gives its display list
 * up again, so that a long document's thumbnails do not keep every page's
 * list; the thumbnails far from the sidebar's view go when they pass their
 * share of memory.
 *
 * The pages may be turned by quarter turns clockwise (Rotate): their sizes
 * and their words are then as shown, and their rasters are drawn unturned
 * and copied turned.
 */

#include "viewer.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The memory the page rasters may take together. */
#define DOCUMENT_CACHE_BYTES	((size_t)192 * 1024 * 1024)

/* The largest raster side, in pixels. */
#define DOCUMENT_RASTER_SIDE	8192

/* The white of a page. */
#define DOCUMENT_PAGE_WHITE	0xffffffffU

/* The memory the thumbnails may take together before those out of view go. */
#define DOCUMENT_THUMBNAIL_BYTES	((size_t)32 * 1024 * 1024)

static int usable_size(double width, double height);
static void read_outline(struct pv_document *document);
static void turn_point(double width, double height, unsigned quarters, double *x, double *y);
static void turn_text(double width, double height, unsigned quarters, struct pdf_page_text *text);
static uint32_t *draw_turned(struct pv_document *document, struct pv_page *page, double scale, int width, int height, const char *what, size_t index);
static void turn_pixels(const uint32_t *source, int width, int height, unsigned quarters, uint32_t *out);
static void unturned_size(const struct pv_document *document, const struct pv_page *page, double *width, double *height);
static int interpret(struct pv_document *document, size_t index);
static void drop_thumbnail(struct pv_document *document, struct pv_page *page);
static void drop_raster(struct pv_document *document, struct pv_page *page);
static void evict(struct pv_document *document, size_t needed, size_t keep);

/*
 * Opens a PDF file with a password (NULL: none) and reads the shown size of
 * each of its pages.
 *
 * Returns 0, or an errno value (libpdf's: ENOTSUP for a PDF that uses what
 * the reader does not read yet, PDF_EFORMAT for a malformed one,
 * PDF_EPASSWORD for an encrypted one the password does not open, EINVAL
 * for a document without pages).
 */
int
pv_document_open(
	struct pv_document *document,
	const char *path,
	const char *password)
{
	struct pdf_page_box box;
	size_t index;
	int usable;
	int error;

	/* Starts with nothing open. */
	memset(document, 0, sizeof(*document));
	snprintf(document->path, sizeof(document->path), "%s", path);

	/* Opens the file with libpdf. */
	error = pdf_document_open_password(path, password, &document->document);
	if (error != 0) {
		document->document = NULL;
		return error;
	}

	/* A document without pages has nothing to show. */
	document->count = pdf_document_page_count(document->document);
	if (document->count == 0) {
		pv_document_close(document);
		return EINVAL;
	}

	/* Allocates the pages. */
	document->pages = calloc(document->count, sizeof(document->pages[0]));
	if (document->pages == NULL) {
		pv_document_close(document);
		return ENOMEM;
	}

	/* Reads each page's shown size; a page whose boxes cannot be read is shown as A4. */
	for (index = 0; index < document->count; index++) {
		document->pages[index].width = 595.276;
		document->pages[index].height = 841.89;
		error = pdf_document_page_box(document->document, index, &box);
		if (error == 0) {
			usable = usable_size(box.width, box.height);
			if (usable) {
				document->pages[index].width = box.width;
				document->pages[index].height = box.height;
			}
		}

		/* The widest and the tallest page, which the scroll mode fits. */
		if (document->pages[index].width > document->widest)
			document->widest = document->pages[index].width;
		if (document->pages[index].height > document->tallest)
			document->tallest = document->pages[index].height;
	}

	/* The table of contents, when the document has one. */
	read_outline(document);

	/* Succeeded: the pages can be shown. */
	return 0;
}

/*
 * Closes the document and frees its pages' lists and rasters.
 */
void
pv_document_close(
	struct pv_document *document)
{
	size_t index;

	/* Frees each page's list, raster, thumbnail, words (ws128-p004) and Find's keys (ws177-p041). */
	for (index = 0; document->pages != NULL && index < document->count; index++) {
		pdf_display_list_destroy(document->pages[index].list);
		free(document->pages[index].raster);
		free(document->pages[index].thumbnail);
		pdf_page_text_close(document->pages[index].text);
		pv_find_key_free(document->pages[index].find_key);
	}

	/* The pages themselves, and the table of contents. */
	free(document->pages);
	pdf_document_outline_close(document->outline);
	free(document->outline_open);

	/* Closes libpdf's document. */
	if (document->document != NULL)
		pdf_document_close(document->document);

	/* Nothing is open any more. */
	memset(document, 0, sizeof(*document));
}

/*
 * Makes a page's raster at a scale (pixels per point), interpreting the
 * page first when it has not been.
 *
 * The page's raster may be at another scale when the requested one is too
 * large (larger than DOCUMENT_RASTER_SIDE a side) or cannot be made; the
 * caller draws raster_scale's size.  Returns 0, or an errno value when the
 * page has no raster at all.
 */
int
pv_document_raster(
	struct pv_document *document,
	size_t index,
	double scale,
	const struct pv_page **shown)
{
	struct pv_page *page;
	uint32_t *pixels;
	double difference;
	size_t count;
	int width;
	int height;

	/* Refuses a page the document does not have. */
	if (index >= document->count)
		return EINVAL;
	page = &document->pages[index];
	document->clock++;
	page->used = document->clock;
	*shown = page;

	/* Interprets the page once; a page that cannot be interpreted stays blank. */
	(void)interpret(document, index);

	/* A raster at the scale is kept. */
	if (page->raster != NULL) {
		difference = page->raster_scale - scale;
		if (difference < 1e-6 && difference > -1e-6)
			return 0;
	}

	/* Keeps the raster within the largest side. */
	if (page->width * scale > (double)DOCUMENT_RASTER_SIDE)
		scale = (double)DOCUMENT_RASTER_SIDE / page->width;
	if (page->height * scale > (double)DOCUMENT_RASTER_SIDE)
		scale = (double)DOCUMENT_RASTER_SIDE / page->height;
	width = (int)ceil(page->width * scale - 1e-6);
	height = (int)ceil(page->height * scale - 1e-6);
	if (width < 1)
		width = 1;
	if (height < 1)
		height = 1;

	/* The old raster goes, and others when the cache would pass its size. */
	drop_raster(document, page);
	count = (size_t)width * (size_t)height;
	evict(document, count * 4, index);

	/* Draws the new one on white, turned as the document is. */
	pixels = draw_turned(document, page, scale, width, height, "RASTER", index);
	if (pixels == NULL)
		return ENOMEM;

	/* Keeps the raster. */
	page->raster = pixels;
	page->raster_width = width;
	page->raster_height = height;
	page->raster_scale = scale;
	document->raster_bytes += count * 4;

	/* Succeeded: the page has a raster. */
	return 0;
}

/*
 * Frees the rasters of the pages outside a range, which the view no
 * longer shows (their lists are kept).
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
 * Makes a page's thumbnail, once: the page on white, scaled to fit the
 * sidebar's box.
 *
 * Returns 0 (a page that cannot be interpreted has a white thumbnail), or
 * ENOMEM.
 */
int
pv_document_thumbnail(
	struct pv_document *document,
	size_t index,
	const struct pv_page **shown)
{
	struct pv_page *page;
	uint32_t *pixels;
	double scale;
	double tall_scale;
	size_t count;
	int interpreted_here;
	int width;
	int height;

	/* Refuses a page the document does not have. */
	if (index >= document->count)
		return EINVAL;
	page = &document->pages[index];
	*shown = page;

	/* A thumbnail is made once. */
	if (page->thumbnail != NULL)
		return 0;

	/* The scale that fits the page in the box, and the thumbnail's size. */
	scale = (double)PV_THUMBNAIL_WIDTH / page->width;
	tall_scale = (double)PV_THUMBNAIL_HEIGHT / page->height;
	if (tall_scale < scale)
		scale = tall_scale;
	width = (int)ceil(page->width * scale - 1e-6);
	height = (int)ceil(page->height * scale - 1e-6);
	if (width < 1)
		width = 1;
	if (height < 1)
		height = 1;

	/* Interprets the page when it has not been. */
	interpreted_here = 0;
	if (page->list == NULL && page->list_error == 0)
		interpreted_here = 1;
	(void)interpret(document, index);

	/* Draws it on white, turned as the document is. */
	count = (size_t)width * (size_t)height;
	pixels = draw_turned(document, page, scale, width, height, "THUMBNAIL", index);
	if (pixels == NULL)
		return ENOMEM;

	/* A list made only for the thumbnail is given up while the page is not shown. */
	if (interpreted_here && page->raster == NULL) {
		pdf_display_list_destroy(page->list);
		page->list = NULL;
	}

	/* Succeeded: the page keeps its thumbnail. */
	page->thumbnail = pixels;
	page->thumbnail_width = width;
	page->thumbnail_height = height;
	document->thumbnail_bytes += count * 4;
	return 0;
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
 * libpdf knows.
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
 * Turns a page's words, just read from libpdf (the page unturned), as the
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

/*
 * Interprets a page into its display list once, logging the outcome; a
 * page that cannot be interpreted keeps the error and stays blank.
 *
 * Returns 0, or libpdf's error for the page.
 */
static int
interpret(
	struct pv_document *document,
	size_t index)
{
	struct pv_page *page;
	uint64_t started;
	int error;

	/* A page is interpreted once. */
	page = &document->pages[index];
	if (page->list != NULL)
		return 0;
	if (page->list_error != 0)
		return page->list_error;

	/* Interprets it, timing it for the log. */
	started = pv_clock();
	error = pdf_page_render(document->document, index, &page->list);
	if (error != 0) {
		page->list = NULL;
		page->list_error = error;
		pv_log("PAGE index=%lu render-error=%d", (unsigned long)index, error);
		return error;
	}

	/* Succeeded: the flags of what the page left out join the document's. */
	document->flags |= page->list->flags;
	pv_log("PAGE index=%lu items=%lu flags=%u ms=%lu", (unsigned long)index, (unsigned long)page->list->count, page->list->flags,
	    (unsigned long)(pv_clock() - started));
	return 0;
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

/* Reads the document's table of contents, its first two levels shown; without one, or on failure, there is none. */
static void
read_outline(
	struct pv_document *document)
{
	const struct pdf_outline_row *row;
	size_t index;
	int error;

	/* What libpdf reads of it; the document is shown even when it cannot. */
	error = pdf_document_outline_open(document->document, &document->outline);
	if (error != 0) {
		document->outline = NULL;
		pv_log("OUTLINE failed error=%d", error);
		return;
	}

	if (document->outline == NULL)
		return;
	if (document->outline->count == 0U) {
		pdf_document_outline_close(document->outline);
		document->outline = NULL;
		return;
	}

	/* Which rows' children are shown. */
	document->outline_open = calloc(document->outline->count, sizeof(document->outline_open[0]));
	if (document->outline_open == NULL) {
		pdf_document_outline_close(document->outline);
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

/* Frees the least recently shown rasters until a new one of some bytes fits, never the page kept. */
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

/*
 * Draws a page's list on white into pixels of a shown size (NULL without
 * memory): unturned into pixels whose sides are swapped for an odd turn, and
 * copied turned.
 */
static uint32_t *
draw_turned(
	struct pv_document *document,
	struct pv_page *page,
	double scale,
	int width,
	int height,
	const char *what,
	size_t index)
{
	uint32_t *pixels;
	uint32_t *turned;
	uint64_t started;
	size_t count;
	size_t cell;
	int drawn_width;
	int drawn_height;
	int error;

	/* The sides as the page is drawn, unturned. */
	drawn_width = width;
	drawn_height = height;
	if (document->turns % 2U != 0U) {
		drawn_width = height;
		drawn_height = width;
	}

	/* White paper. */
	count = (size_t)width * (size_t)height;
	pixels = malloc(count * 4);
	if (pixels == NULL)
		return NULL;
	for (cell = 0; cell < count; cell++)
		pixels[cell] = DOCUMENT_PAGE_WHITE;

	/* The page's list, when it has one. */
	if (page->list != NULL) {
		started = pv_clock();
		error = pdf_display_list_rasterize(page->list, pixels, (size_t)drawn_width, (size_t)drawn_width, (size_t)drawn_height,
						   scale, 0.0, 0.0);
		if (error != 0)
			pv_log("%s index=%lu raster-error=%d", what, (unsigned long)index, error);
		pv_log("%s index=%lu size=%dx%d ms=%lu", what, (unsigned long)index, width, height, (unsigned long)(pv_clock() - started));
	}

	/* Unturned, it is drawn as it is. */
	if (document->turns == 0U)
		return pixels;

	/* Turned into pixels of the shown sides. */
	turned = malloc(count * 4);
	if (turned == NULL) {
		free(pixels);
		return NULL;
	}
	turn_pixels(pixels, drawn_width, drawn_height, document->turns, turned);
	free(pixels);

	/* Succeeded: the page turned. */
	return turned;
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
