/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Where the pages of a PDF document stand in the box that holds them all.
 * See pdf-pages.h.
 */

#include "pdf/pdf-pages.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* CSS pixels a point. */
#define PAGES_PIXELS_POINT	(96.0 / 72.0)

/* The sixty-fourths of a pixel in a pixel (a layout_unit's). */
#define PAGES_UNITS_PIXEL	64.0

/* How far under the zoom that fills the height the largest zoom is, past what summing the heights again rounds by. */
#define PAGES_LIMIT_UNDER	(1.0 - 1e-9)

static double pages_height_of(const struct wb_pdf_pages *pages, uint32_t page);
static double pages_width_of(const struct wb_pdf_pages *pages, uint32_t page);

/*
 * Makes the record of a document's pages.
 */
int
wb_pdf_pages_init(
	struct wb_pdf_pages *pages,
	uint32_t count)
{
	uint32_t index;
	size_t cells;

	/* An empty record to start from, and no more pages than are laid out. */
	memset(pages, 0, sizeof(*pages));
	pages->zoom = 1.0;
	if (count > WB_PDF_PAGES_MAX)
		return EINVAL;

	/* A record of no page needs no room for one. */
	cells = count;
	if (cells == 0U)
		cells = 1U;

	/* The sizes of the pages. */
	pages->sizes = malloc(cells * 2U * sizeof(pages->sizes[0]));
	if (pages->sizes == NULL)
		return ENOMEM;

	/* Which of them are known. */
	pages->known = calloc(cells, sizeof(pages->known[0]));
	if (pages->known == NULL) {
		wb_pdf_pages_release(pages);
		return ENOMEM;
	}

	/* Where each stands, and where the last ends. */
	pages->tops = calloc((size_t)count + 1U, sizeof(pages->tops[0]));
	if (pages->tops == NULL) {
		wb_pdf_pages_release(pages);
		return ENOMEM;
	}

	/* Every page is a letter page until its own size comes. */
	for (index = 0U; index < count; index++) {
		pages->sizes[index * 2U] = WB_PDF_PAGE_WIDTH_DEFAULT;
		pages->sizes[index * 2U + 1U] = WB_PDF_PAGE_HEIGHT_DEFAULT;
	}
	pages->count = count;

	/* Succeeded: the record waits to be arranged. */
	return 0;
}

/*
 * Frees the record of a document's pages.
 */
void
wb_pdf_pages_release(
	struct wb_pdf_pages *pages)
{
	/* The three arrays, then nothing is left to free again. */
	free(pages->sizes);
	free(pages->known);
	free(pages->tops);
	memset(pages, 0, sizeof(*pages));
	pages->zoom = 1.0;
}

/*
 * Takes the sizes of some pages.
 */
void
wb_pdf_pages_set_sizes(
	struct wb_pdf_pages *pages,
	uint32_t first,
	uint32_t count,
	const float *sizes)
{
	uint32_t index;
	uint32_t page;

	/* Each size given that is of a page of the document. */
	for (index = 0U; index < count; index++) {
		if (first >= pages->count || index >= pages->count - first)
			break;
		page = first + index;
		pages->sizes[page * 2U] = sizes[index * 2U];
		pages->sizes[page * 2U + 1U] = sizes[index * 2U + 1U];
		pages->known[page] = 1U;
	}

	/* The first page's size stands for the pages that have not come, which arrive in order after it. */
	if (first != 0U || count == 0U || pages->count == 0U)
		return;
	for (page = 0U; page < pages->count; page++) {
		if (pages->known[page])
			continue;
		pages->sizes[page * 2U] = pages->sizes[0];
		pages->sizes[page * 2U + 1U] = pages->sizes[1];
	}
}

/*
 * Stands the pages at a zoom.
 */
void
wb_pdf_pages_arrange(
	struct wb_pdf_pages *pages,
	double zoom,
	double styled,
	double outside)
{
	uint32_t index;
	double bottom;
	double width;
	int fits;

	/* Each page's top, under the pages before it and their gaps. */
	pages->zoom = zoom;
	pages->shown = 0U;
	pages->width = 0.0;
	if (pages->tops == NULL)
		return;
	pages->tops[0] = 0.0;
	fits = 1;
	for (index = 0U; index < pages->count; index++) {
		bottom = pages->tops[index] + pages_height_of(pages, index);
		pages->tops[index + 1U] = bottom + WB_PDF_PAGE_GAP;

		/* The pages shown are those whose end, with what stands around the box, stays within the height. */
		if (!fits)
			continue;
		if ((outside + bottom) * styled > WB_PDF_HEIGHT_MAX) {
			fits = 0;
			continue;
		}
		pages->shown = index + 1U;

		/* The box is as wide as the widest page it shows. */
		width = pages_width_of(pages, index);
		if (width > pages->width)
			pages->width = width;
	}
}

/*
 * Reports the width of the widest page of the document at 100 %.
 */
double
wb_pdf_pages_widest(
	const struct wb_pdf_pages *pages)
{
	uint32_t index;
	double widest;
	double width;

	/* Every page, shown or not, in points. */
	widest = 0.0;
	for (index = 0U; index < pages->count; index++) {
		width = (double)pages->sizes[index * 2U];
		if (width > widest)
			widest = width;
	}

	/* Succeeded: in CSS pixels. */
	return widest * PAGES_PIXELS_POINT;
}

/*
 * Reports the height of the box of the pages shown.
 */
double
wb_pdf_pages_height(
	const struct wb_pdf_pages *pages)
{
	/* A box of no page has no height. */
	if (pages->shown == 0U)
		return 0.0;

	/* The last page's end, without the gap under it. */
	return pages->tops[pages->shown] - WB_PDF_PAGE_GAP;
}

/*
 * Reports the page shown that holds a y of the box.
 */
uint32_t
wb_pdf_pages_at(
	const struct wb_pdf_pages *pages,
	double y)
{
	uint32_t low;
	uint32_t high;
	uint32_t middle;

	/* Above the first page, or with no page, is the first. */
	if (pages->shown == 0U || !(y > 0.0))
		return 0U;

	/* The last page whose top is not below y. */
	low = 0U;
	high = pages->shown - 1U;
	while (low < high) {
		middle = low + (high - low + 1U) / 2U;
		if (pages->tops[middle] <= y)
			low = middle;
		else
			high = middle - 1U;
	}

	/* Succeeded: the page that holds y. */
	return low;
}

/*
 * Reports the pages that stand between two y of the box.
 */
void
wb_pdf_pages_visible(
	const struct wb_pdf_pages *pages,
	double top,
	double bottom,
	uint32_t *first,
	uint32_t *end)
{
	uint32_t page;
	uint32_t last;
	double page_bottom;

	/* Nothing is visible of an empty range or of a box with no page. */
	*first = 0U;
	*end = 0U;
	if (pages->shown == 0U || !(bottom > top))
		return;

	/* The page at the top, or the one after it when the range starts in the gap under it. */
	page = wb_pdf_pages_at(pages, top);
	page_bottom = pages->tops[page] + pages_height_of(pages, page);
	if (page_bottom <= top)
		page++;

	/* Up to the last page that starts above the bottom. */
	last = wb_pdf_pages_at(pages, bottom);
	if (pages->tops[last] >= bottom && last > 0U)
		last--;
	if (page >= pages->shown || last < page || pages->tops[page] >= bottom)
		return;
	*first = page;
	*end = last + 1U;
}

/*
 * Takes a y of the box as a page and a part of its height.
 */
void
wb_pdf_pages_anchor(
	const struct wb_pdf_pages *pages,
	double y,
	uint32_t *page,
	double *fraction)
{
	uint32_t index;
	double height;

	/* With no page there is nothing to keep. */
	*page = 0U;
	*fraction = 0.0;
	if (pages->shown == 0U)
		return;

	/* How far down the page y stands, past its end in the gap under it. */
	index = wb_pdf_pages_at(pages, y);
	height = pages_height_of(pages, index);
	*page = index;
	if (height > 0.0)
		*fraction = (y - pages->tops[index]) / height;
}

/*
 * Reports the y a page and a part of its height stand at.
 */
double
wb_pdf_pages_place(
	const struct wb_pdf_pages *pages,
	uint32_t page,
	double fraction)
{
	/* A page past those shown is the last one shown. */
	if (pages->shown == 0U)
		return 0.0;
	if (page >= pages->shown)
		page = pages->shown - 1U;

	/* Succeeded: that far down the page. */
	return pages->tops[page] + fraction * pages_height_of(pages, page);
}

/*
 * Reports the largest zoom at which a page is still shown.
 */
double
wb_pdf_pages_zoom_limit(
	const struct wb_pdf_pages *pages,
	uint32_t page,
	double styled,
	double outside)
{
	uint32_t index;
	double heights;
	double room;

	/* A page of the document. */
	if (page >= pages->count || !(styled > 0.0))
		return 0.0;

	/* The heights of the pages down to it at 100 %: only they grow with the zoom, the gaps do not. */
	heights = 0.0;
	for (index = 0U; index <= page; index++)
		heights += (double)pages->sizes[index * 2U + 1U] * PAGES_PIXELS_POINT;

	/* The room left for them. */
	room = WB_PDF_HEIGHT_MAX / styled - outside - (double)page * WB_PDF_PAGE_GAP;
	if (!(room > 0.0) || !(heights > 0.0))
		return 0.0;

	/* Succeeded: just under the zoom that fills that room, so that arranging at it keeps the page. */
	return room / heights * PAGES_LIMIT_UNDER;
}

/*
 * Turns a length of sixty-fourths of a pixel into an integer that holds it.
 */
int32_t
wb_pdf_units(
	double units)
{
	/* Nothing below zero, and nothing that is not a number. */
	if (!(units > 0.0))
		return 0;

	/* Too large is the largest the box may be, which keeps the sums around it within range. */
	if (units >= WB_PDF_HEIGHT_MAX * PAGES_UNITS_PIXEL)
		return (int32_t)(WB_PDF_HEIGHT_MAX * PAGES_UNITS_PIXEL);

	/* Rounded to the nearest. */
	return (int32_t)(units + 0.5);
}

/* The height of a page at the zoom arranged, in CSS pixels. */
static double
pages_height_of(
	const struct wb_pdf_pages *pages,
	uint32_t page)
{
	/* Points to CSS pixels, then the zoom. */
	return (double)pages->sizes[page * 2U + 1U] * PAGES_PIXELS_POINT * pages->zoom;
}

/* The width of a page at the zoom arranged, in CSS pixels. */
static double
pages_width_of(
	const struct wb_pdf_pages *pages,
	uint32_t page)
{
	/* Points to CSS pixels, then the zoom. */
	return (double)pages->sizes[page * 2U] * PAGES_PIXELS_POINT * pages->zoom;
}
