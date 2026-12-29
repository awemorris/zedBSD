/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The tiles the pages of a PDF document are drawn from: which of them a part
 * of the box of the pages shows, how sharp they are drawn, and the cache of
 * their pixels, one for the process.  A tile is a rectangle of at most
 * WB_PDF_TILE_WIDTH by WB_PDF_TILE_HEIGHT pixels of a page at a scale, in
 * the grid that starts at the page's top left.  Lengths of the box are in
 * device pixels from its content's top left.  Who draws the pixels is a
 * struct pdf_tile_maker's: nothing here knows of the reader of the document.
 *
 * A record is one tile: a picture (struct img_bitmap) with its place's size
 * and no pixels until they come.  A display list that draws it holds it
 * (wb_pdf_tiles_hold) and lets it go when the list is freed
 * (wb_pdf_tiles_drop, on any thread).  A record a list holds is never taken
 * out of the cache; one no list holds is, the longest unused first, when the
 * cache is over its size.  The pixels of a tile no longer wanted when they
 * come are freed at once.
 *
 * One viewer (struct wb_pdf_tiles) is used by the thread of its page only;
 * the cache is shared by the pages of every thread.
 */

#ifndef KEILAND_BROWSER_PDF_TILES_H
#define KEILAND_BROWSER_PDF_TILES_H

#include "image/image.h"
#include "pdf/pdf-pages.h"

#include <stddef.h>
#include <stdint.h>

/* A tile's largest size in pixels. */
#define WB_PDF_TILE_WIDTH		1024U
#define WB_PDF_TILE_HEIGHT		512U

/* The most tiles asked and not answered of one viewer. */
#define WB_PDF_TILES_ASKED_MAX		2U

/* The most bytes of pixels a viewport may show at one rate (the rate is lowered until the worst is within it). */
#define WB_PDF_TILES_WORST_BYTES	(32U * 1024U * 1024U)

/* The least and the most the cache holds, and how many viewports of pixels it holds between them. */
#define WB_PDF_TILES_CACHE_LEAST	((size_t)16 * 1024U * 1024U)
#define WB_PDF_TILES_CACHE_MOST		((size_t)96 * 1024U * 1024U)
#define WB_PDF_TILES_CACHE_VIEWPORTS	3U

/* What a record's pixels are. */
enum wb_pdf_tile_state {
	WB_PDF_TILE_WAITING = 0,	/* none yet */
	WB_PDF_TILE_DRAWN = 1,		/* pixels */
	WB_PDF_TILE_BLANK = 2,		/* all white: none needed */
	WB_PDF_TILE_FAILED = 3		/* the page could not be drawn: none */
};

/* A tile asked of a maker: a rectangle of a page at a scale in the page's pixels, and the tag its result brings back. */
struct wb_pdf_tile_request {
	uint32_t page;
	float scale;		/* pixels a point */
	int32_t x;
	int32_t y;
	uint32_t width;
	uint32_t height;
	uint64_t tag;
};

/* A tile made.  pixels (width by height 0xffRRGGBB, from malloc) belong to the taker; NULL when blank or not drawn. */
struct wb_pdf_tile_result {
	uint64_t tag;
	int drawn;		/* 0: the page could not be drawn */
	int blank;
	uint32_t *pixels;
};

/*
 * Who makes the tiles.  Every function is called on the viewer's thread and
 * waits for nothing: ask takes a request (0, or an errno value), cancel takes
 * back one not started (1) or says it still answers (0), take gives one
 * result (1) or says none waits (0).  Every request asked and not taken back
 * gets one result.
 */
struct pdf_tile_maker {
	int (*ask)(void *context, const struct wb_pdf_tile_request *request);
	int (*cancel)(void *context, uint64_t tag);
	int (*take)(void *context, struct wb_pdf_tile_result *result);
};

/* How the pages of the box are shown. */
struct wb_pdf_tile_view {
	const struct wb_pdf_pages *pages;
	double styled;		/* device pixels in a CSS pixel of the box */
	double rate;		/* pixels drawn for a pixel shown (wb_pdf_tiles_rate) */
	double box_width;	/* the box's content width in device pixels */
};

/* One page as it stands in the box: its place and size shown, the size drawn, and the scale drawn at. */
struct wb_pdf_tile_page {
	int32_t left;
	int32_t top;
	int32_t width;
	int32_t height;
	uint32_t raster_width;
	uint32_t raster_height;
	float scale;		/* pixels a point */
};

/* A part of the box, in device pixels. */
struct wb_pdf_tile_area {
	double left;
	double top;
	double right;
	double bottom;
};

/* One tile of a part of the box: its page, column and row, the pixels it is drawn of, and where it is shown. */
struct wb_pdf_tile_place {
	uint32_t page;
	uint32_t column;
	uint32_t row;
	float scale;		/* pixels a point */
	uint32_t x;		/* in the page's pixels */
	uint32_t y;
	uint32_t width;
	uint32_t height;
	int32_t left;		/* shown, in the box */
	int32_t top;
	int32_t right;
	int32_t bottom;
};

/* One viewer's tiles. */
struct wb_pdf_tiles;

/* One tile's record in the cache. */
struct wb_pdf_tile_record;

/*
 * How many pixels are drawn for one shown: the largest of 1, 7/8, 3/4, 5/8,
 * 1/2, 3/8 and 1/4 at which the tiles of a viewport (device pixels) cannot
 * take more than WB_PDF_TILES_WORST_BYTES, whatever the scroll (1/4 when
 * none does).  widest is the widest page of the document at 100 % in CSS
 * pixels, zoom the viewer's and styled the device pixels in a CSS pixel.
 */
double wb_pdf_tiles_rate(double viewport_width, double viewport_height, double zoom, double styled, double widest);

/* Where page index stands in the box and how large it is drawn. */
void wb_pdf_tiles_page(const struct wb_pdf_tile_view *view, uint32_t index, struct wb_pdf_tile_page *page);

/*
 * Visits the tiles that show, in part at least, inside area: from the first
 * page down, a row from the left, the rows from the top.  visit returns 0 to
 * go on, or anything else to stop (which is then returned).
 */
int wb_pdf_tiles_each(const struct wb_pdf_tile_view *view, const struct wb_pdf_tile_area *area, int (*visit)(void *context, const struct wb_pdf_tile_place *place), void *context);

/* Makes a viewer's tiles, made by maker (kept by the caller); 0, ENOMEM, or ENOTSUP before the program gave its threads. */
int wb_pdf_tiles_create(const struct pdf_tile_maker *maker, void *context, struct wb_pdf_tiles **tiles);

/* Takes the viewer's records out of the cache (those a list still holds go with the list) and frees it; *tiles becomes NULL. */
void wb_pdf_tiles_destroy(struct wb_pdf_tiles **tiles);

/* Says how large the viewport is, in device pixels, which sizes the cache. */
void wb_pdf_tiles_viewport(struct wb_pdf_tiles *tiles, double width, double height);

/*
 * Says the scale the next list draws at.  The tiles of the scale before stay
 * shown where the new ones have no pixels yet (wb_pdf_tiles_previous), until
 * wb_pdf_tiles_forget_previous.
 */
void wb_pdf_tiles_scale(struct wb_pdf_tiles *tiles, float scale);

/* The scale before the current one, or 0 when none is kept. */
float wb_pdf_tiles_previous_scale(const struct wb_pdf_tiles *tiles);

/* Forgets the scale before: everything shown has pixels of the current one. */
void wb_pdf_tiles_forget_previous(struct wb_pdf_tiles *tiles);

/*
 * The record of a tile, made when the cache has none, held for a list; NULL
 * when memory is short.
 */
struct wb_pdf_tile_record *wb_pdf_tiles_hold(struct wb_pdf_tiles *tiles, const struct wb_pdf_tile_place *place);

/*
 * Holds, for a list, up to capacity records of a place's page at the scale
 * before that have pixels and reach into the place; returns how many.
 */
size_t wb_pdf_tiles_previous(struct wb_pdf_tiles *tiles, const struct wb_pdf_tile_place *place, struct wb_pdf_tile_record **records, size_t capacity);

/* A list lets a record go (on any thread). */
void wb_pdf_tiles_drop(void *record);

/* A record's picture, the same for as long as the record lasts. */
const struct img_bitmap *wb_pdf_tiles_bitmap(const struct wb_pdf_tile_record *record);

/* What a record's pixels are (enum wb_pdf_tile_state). */
int wb_pdf_tiles_state(const struct wb_pdf_tile_record *record);

/* The pixels of the page a record was drawn of, and its scale (place gets no page positions). */
void wb_pdf_tiles_record_place(const struct wb_pdf_tile_record *record, struct wb_pdf_tile_place *place);

/*
 * Puts at most one result that has come into its record; returns 1 when a
 * record's picture changed, 0 when none did.  A result nobody wants any more
 * is freed.
 */
int wb_pdf_tiles_apply(struct wb_pdf_tiles *tiles);

/*
 * Takes back the requests for tiles that no longer show in visible and asks
 * the ones that show and have no pixels, the topmost first, with at most
 * WB_PDF_TILES_ASKED_MAX out.  Returns 1 when every tile shown has its
 * pixels (or needs none) and nothing is out, 0 otherwise.
 */
int wb_pdf_tiles_ask(struct wb_pdf_tiles *tiles, const struct wb_pdf_tile_view *view, const struct wb_pdf_tile_area *visible);

/* Takes back every request: nothing is shown. */
void wb_pdf_tiles_hide(struct wb_pdf_tiles *tiles);

/* The requests out and not answered. */
unsigned wb_pdf_tiles_asked(const struct wb_pdf_tiles *tiles);

/* Whether a page of the viewer could not be drawn. */
int wb_pdf_tiles_failed(const struct wb_pdf_tiles *tiles);

/* Sets the cache's size for tests (0: as the viewports say). */
void wb_pdf_tiles_set_budget(size_t bytes);

/* The bytes of pixels and the records the cache has, for diagnosis and tests. */
void wb_pdf_tiles_statistics(size_t *bytes, size_t *records);

#endif
