/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Where the pages of a PDF document stand in the one box that holds them all:
 * one under another with a gap, at a zoom.  Pure arithmetic in CSS pixels
 * with double; it touches no heap of the engine, no document and no helper,
 * and only wb_pdf_pages_init allocates.
 *
 * The height of the whole document (the box and what stands around it, times
 * the zoom the styles have) is kept within WB_PDF_HEIGHT_MAX, since the
 * layout counts in 32-bit sixty-fourths of a pixel; the pages past it are
 * not shown.
 */

#ifndef KEILAND_BROWSER_PDF_PAGES_H
#define KEILAND_BROWSER_PDF_PAGES_H

#include <stdint.h>

/* The most pages laid out (the client shows no more either). */
#define WB_PDF_PAGES_MAX	100000U

/* The gap between two pages, in CSS pixels. */
#define WB_PDF_PAGE_GAP		8.0

/* The most the whole document is tall, in pixels after the zoom of the styles. */
#define WB_PDF_HEIGHT_MAX	32000000.0

/* A page's size taken before its own is known, in points (a letter page). */
#define WB_PDF_PAGE_WIDTH_DEFAULT	612.0f
#define WB_PDF_PAGE_HEIGHT_DEFAULT	792.0f

/* The pages of one document and where they stand at the zoom last arranged. */
struct wb_pdf_pages {
	uint32_t count;		/* the pages of the document */
	uint32_t shown;		/* the pages that fit within the height, at the zoom arranged */
	float *sizes;		/* 2 * count points: width, height */
	unsigned char *known;	/* 1 for a page whose size has come */
	double *tops;		/* count + 1: the top of each page in the box, then the end with its gap */
	double zoom;		/* 1.0 is 100 % */
	double width;		/* the widest of the pages shown, in CSS pixels */
};

/*
 * Makes the record of count pages (at most WB_PDF_PAGES_MAX), each a letter
 * page at 100 % until its size comes; 0, EINVAL or ENOMEM.  A record of all
 * zero is empty.
 */
int wb_pdf_pages_init(struct wb_pdf_pages *pages, uint32_t count);

/* Frees the record and empties it. */
void wb_pdf_pages_release(struct wb_pdf_pages *pages);

/*
 * Takes the sizes of count pages from first, 2 * count points (width,
 * height).  Before any other size has come, the first page's stands for the
 * pages not known.  The pages are to be arranged again after.
 */
void wb_pdf_pages_set_sizes(struct wb_pdf_pages *pages, uint32_t first, uint32_t count, const float *sizes);

/*
 * Stands the pages at a zoom: the styles' zoom (styled) and the CSS pixels
 * of the document above and below the box (outside) decide how many fit.
 */
void wb_pdf_pages_arrange(struct wb_pdf_pages *pages, double zoom, double styled, double outside);

/* The width of the widest page of the document at 100 %, shown or not, in CSS pixels. */
double wb_pdf_pages_widest(const struct wb_pdf_pages *pages);

/* The height of the box of the pages shown, in CSS pixels (0 when none is shown). */
double wb_pdf_pages_height(const struct wb_pdf_pages *pages);

/* The index of the page shown that holds y of the box (the gap under a page counts as that page's). */
uint32_t wb_pdf_pages_at(const struct wb_pdf_pages *pages, double y);

/* The pages that stand, in part at least, between top and bottom of the box: from *first up to, not including, *end. */
void wb_pdf_pages_visible(const struct wb_pdf_pages *pages, double top, double bottom, uint32_t *first, uint32_t *end);

/* Takes y of the box as a page and a part of that page's height, which a new arrangement keeps. */
void wb_pdf_pages_anchor(const struct wb_pdf_pages *pages, double y, uint32_t *page, double *fraction);

/* The y of the box that a page and a part of its height stand at. */
double wb_pdf_pages_place(const struct wb_pdf_pages *pages, uint32_t page, double fraction);

/*
 * The largest zoom at which the page is still among those shown (styled and
 * outside as wb_pdf_pages_arrange takes them); 0 when there is none.
 */
double wb_pdf_pages_zoom_limit(const struct wb_pdf_pages *pages, uint32_t page, double styled, double outside);

/*
 * A length of sixty-fourths of a pixel from a double, for the box of the pages: nothing below 0 or not a number,
 * and at most WB_PDF_HEIGHT_MAX pixels, which leaves room for what stands around the box in a layout_unit.
 */
int32_t wb_pdf_units(double units);

#endif
