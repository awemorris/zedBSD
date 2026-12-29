/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The tiles of a PDF document and the cache of their pixels.  See
 * pdf-tiles.h.
 *
 * The cache is one list of records for the process, under one mutex.  Each
 * record counts its holders: the cache itself and each display list that
 * draws it.  A list lets go without the mutex (it may be the drawing's
 * thread), and the record goes with the last holder.  Only a record the
 * cache alone holds is evicted, and only the mutex's holder adds a list.
 */

#include "pdf/pdf-tiles.h"

#include "base/stats.h"
#include "base/thread.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The points of a page are 96/72 CSS pixels. */
#define TILES_PIXELS_PER_POINT	(96.0 / 72.0)

/* What a size drawn may be over a whole number and still be that number (a float's scale is not exact). */
#define TILES_SIZE_SLACK	(1.0 / 256.0)

/* The most records no list holds the cache keeps (those without pixels weigh nothing). */
#define TILES_UNHELD_MOST	1024U

/* One tile's record. */
struct wb_pdf_tile_record {
	struct wb_pdf_tile_record *next;	/* the cache's list */
	struct wb_pdf_tiles *tiles;		/* the viewer it belongs to */
	struct img_bitmap bitmap;
	uint32_t refs;				/* the cache and each list that draws it */
	uint64_t used;				/* when a list last held it */
	size_t bytes;				/* the pixels' bytes the cache counts */
	int state;				/* enum wb_pdf_tile_state */
	uint32_t page;
	uint32_t column;
	uint32_t row;
	uint32_t x;
	uint32_t y;
	float scale;
};

/* The pixels of a record, which the record's picture and the lists' copies of it hold. */
struct tiles_pixels {
	uint32_t *pixels;
	size_t bytes;
};

/* A request out. */
struct tiles_asked {
	uint64_t tag;		/* 0: none */
	uint32_t page;
	uint32_t column;
	uint32_t row;
	uint32_t width;		/* the size asked */
	uint32_t height;
	float scale;
	int wanted;		/* found among the tiles shown at the last look */
};

/* One viewer's tiles. */
struct wb_pdf_tiles {
	struct wb_pdf_tiles *next;	/* the cache's list of viewers */
	const struct pdf_tile_maker *maker;
	void *context;
	size_t budget;			/* what the viewport asks of the cache */
	float scale;			/* drawn at */
	float previous;			/* the scale before, or 0 */
	int failed;			/* a page could not be drawn */
	uint64_t next_tag;		/* of the next request */
	struct tiles_asked asked[WB_PDF_TILES_ASKED_MAX];
};

/* What wb_pdf_tiles_ask works on as it looks at the tiles shown. */
struct tiles_look {
	struct wb_pdf_tiles *tiles;
	int asking;		/* 1: ask what is missing; 0: only mark what is wanted */
	int missing;		/* a tile shown has no pixels yet */
};

/* The cache of the process. */
static struct wb_static_mutex tiles_lock = WB_STATIC_MUTEX_INIT;
static struct wb_pdf_tile_record *tiles_records;
static struct wb_pdf_tiles *tiles_viewers;
static size_t tiles_bytes;
static size_t tiles_budget_given;
static uint64_t tiles_stamp;

static int tiles_page_rows(const struct wb_pdf_tile_view *view, const struct wb_pdf_tile_page *page, uint32_t index, const struct wb_pdf_tile_area *area,
    int (*visit)(void *context, const struct wb_pdf_tile_place *place), void *context);
static int32_t tiles_edge(uint32_t raster, double rate);
static int tiles_look_visit(void *context, const struct wb_pdf_tile_place *place);
static struct wb_pdf_tile_record *tiles_find(const struct wb_pdf_tiles *tiles, const struct wb_pdf_tile_place *place);
static void tiles_unlink(struct wb_pdf_tile_record **link);
static size_t tiles_budget(void);
static void tiles_trim(void);
static int tiles_put(struct wb_pdf_tile_record *record, const struct wb_pdf_tile_result *result);
static void tiles_pixels_release(void *owner);
static void tiles_cancel(struct wb_pdf_tiles *tiles, struct tiles_asked *asked);

/*
 * Chooses how many pixels are drawn for one shown.
 */
double
wb_pdf_tiles_rate(
	double viewport_width,
	double viewport_height,
	double zoom,
	double styled,
	double widest)
{
	static const double rates[] = { 1.0, 0.875, 0.75, 0.625, 0.5, 0.375, 0.25 };
	double page;
	double width;
	double height;
	double grid;
	size_t index;

	/* The widest page shown, in device pixels. */
	page = ceil(widest * zoom * styled - TILES_SIZE_SLACK);

	/*
	 * At each rate, the most the tiles a viewport shows can take: across, the page or one more column of tiles than
	 * the viewport covers; down, the viewport and a tile cut at each end.
	 */
	for (index = 0; index + 1 < sizeof(rates) / sizeof(rates[0]); index++) {
		grid = (double)WB_PDF_TILE_WIDTH * (ceil(rates[index] * viewport_width / (double)WB_PDF_TILE_WIDTH) + 1.0);
		width = ceil(rates[index] * page);
		if (grid < width)
			width = grid;
		height = ceil(rates[index] * viewport_height) + 2.0 * (double)WB_PDF_TILE_HEIGHT;
		if (width * height * 4.0 <= (double)WB_PDF_TILES_WORST_BYTES)
			break;
	}

	/* Succeeded: the largest rate within the bytes, or the smallest. */
	return rates[index];
}

/*
 * Places a page in the box.
 */
void
wb_pdf_tiles_page(
	const struct wb_pdf_tile_view *view,
	uint32_t index,
	struct wb_pdf_tile_page *page)
{
	const struct wb_pdf_pages *pages;
	double zoom;
	double width;
	double height;
	double raster;

	/* The scale: pixels drawn a point. */
	pages = view->pages;
	zoom = pages->zoom;
	page->scale = (float)(TILES_PIXELS_PER_POINT * zoom * view->styled * view->rate);

	/* The size drawn, of the page's points, and the size shown, which is it undone by the rate. */
	width = (double)pages->sizes[2U * index] * (double)page->scale;
	height = (double)pages->sizes[2U * index + 1U] * (double)page->scale;
	raster = ceil(width - TILES_SIZE_SLACK);
	if (raster < 1.0)
		raster = 1.0;
	page->raster_width = (uint32_t)raster;
	raster = ceil(height - TILES_SIZE_SLACK);
	if (raster < 1.0)
		raster = 1.0;
	page->raster_height = (uint32_t)raster;
	page->width = (int32_t)ceil(width / view->rate - TILES_SIZE_SLACK);
	page->height = (int32_t)ceil(height / view->rate - TILES_SIZE_SLACK);

	/* Centred across the box, at the top it was arranged at, on whole device pixels. */
	page->left = (int32_t)floor((view->box_width - (double)page->width) / 2.0);
	page->top = (int32_t)floor(pages->tops[index] * view->styled + 0.5);
}

/*
 * Visits the tiles that show inside an area.
 */
int
wb_pdf_tiles_each(
	const struct wb_pdf_tile_view *view,
	const struct wb_pdf_tile_area *area,
	int (*visit)(void *context, const struct wb_pdf_tile_place *place),
	void *context)
{
	struct wb_pdf_tile_page page;
	uint32_t first;
	uint32_t end;
	uint32_t index;
	int status;

	/* The pages that stand in the area, with room for the rounding of their places. */
	if (view->pages->shown == 0U || !(view->styled > 0.0) || !(view->rate > 0.0))
		return 0;
	wb_pdf_pages_visible(view->pages, area->top / view->styled - 2.0, area->bottom / view->styled + 2.0, &first, &end);

	/* Each of them, from the top. */
	for (index = first; index < end; index++) {
		wb_pdf_tiles_page(view, index, &page);
		if ((double)page.left >= area->right || (double)page.left + (double)page.width <= area->left)
			continue;
		if ((double)page.top >= area->bottom || (double)page.top + (double)page.height <= area->top)
			continue;
		status = tiles_page_rows(view, &page, index, area, visit, context);
		if (status != 0)
			return status;
	}

	/* Succeeded: every tile was visited. */
	return 0;
}

/*
 * Makes a viewer's tiles.
 */
int
wb_pdf_tiles_create(
	const struct pdf_tile_maker *maker,
	void *context,
	struct wb_pdf_tiles **tiles)
{
	struct wb_pdf_tiles *made;
	int error;

	/* The record, with no scale yet. */
	*tiles = NULL;
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->maker = maker;
	made->context = context;
	made->budget = WB_PDF_TILES_CACHE_LEAST;
	made->next_tag = 1;

	/* Among the viewers whose viewports size the cache (the mutex is made by the first; every later lock takes it). */
	error = wb_static_mutex_lock(&tiles_lock);
	if (error != 0) {
		free(made);
		return error;
	}

	made->next = tiles_viewers;
	tiles_viewers = made;

	wb_static_mutex_unlock(&tiles_lock);

	/* Succeeded: the viewer has its tiles. */
	*tiles = made;
	return 0;
}

/*
 * Lets a viewer's tiles go.
 */
void
wb_pdf_tiles_destroy(
	struct wb_pdf_tiles **tiles)
{
	struct wb_pdf_tiles **viewer;
	struct wb_pdf_tile_record **link;
	struct wb_pdf_tiles *gone;

	/* Nothing to let go. */
	gone = *tiles;
	if (gone == NULL)
		return;

	/* Its records leave the cache (those a list still holds go with that list), and it leaves the viewers. */
	(void)wb_static_mutex_lock(&tiles_lock);

	link = &tiles_records;
	while (*link != NULL) {
		if ((*link)->tiles == gone)
			tiles_unlink(link);
		else
			link = &(*link)->next;
	}
	for (viewer = &tiles_viewers; *viewer != NULL; viewer = &(*viewer)->next) {
		if (*viewer == gone) {
			*viewer = gone->next;
			break;
		}
	}
	tiles_trim();

	wb_static_mutex_unlock(&tiles_lock);

	/* The record of the viewer. */
	free(gone);
	*tiles = NULL;
}

/*
 * Sizes the cache by a viewport.
 */
void
wb_pdf_tiles_viewport(
	struct wb_pdf_tiles *tiles,
	double width,
	double height)
{
	double bytes;

	/* A few viewports of pixels, within the least and the most (a size not a number takes the least). */
	bytes = width * height * 4.0 * (double)WB_PDF_TILES_CACHE_VIEWPORTS;
	if (!(bytes >= (double)WB_PDF_TILES_CACHE_LEAST))
		bytes = (double)WB_PDF_TILES_CACHE_LEAST;
	if (bytes > (double)WB_PDF_TILES_CACHE_MOST)
		bytes = (double)WB_PDF_TILES_CACHE_MOST;

	/* Read by the trim of any thread. */
	(void)wb_static_mutex_lock(&tiles_lock);

	tiles->budget = (size_t)bytes;

	wb_static_mutex_unlock(&tiles_lock);
}

/*
 * Notes the scale the next list draws at.
 */
void
wb_pdf_tiles_scale(
	struct wb_pdf_tiles *tiles,
	float scale)
{
	const struct wb_pdf_tile_record *record;
	int drawn;

	/* The same scale changes nothing. */
	if (scale == tiles->scale)
		return;

	/* The scale that had pixels is the one kept to show under the new one. */
	drawn = 0;
	(void)wb_static_mutex_lock(&tiles_lock);

	for (record = tiles_records; record != NULL; record = record->next) {
		if (record->tiles == tiles && record->scale == tiles->scale && record->state == WB_PDF_TILE_DRAWN)
			drawn = 1;
	}

	wb_static_mutex_unlock(&tiles_lock);
	if (drawn)
		tiles->previous = tiles->scale;
	tiles->scale = scale;
	if (tiles->previous == scale)
		tiles->previous = 0.0f;
}

/*
 * Reports the scale kept from before.
 */
float
wb_pdf_tiles_previous_scale(
	const struct wb_pdf_tiles *tiles)
{
	/* Succeeded: the scale, or 0. */
	return tiles->previous;
}

/*
 * Forgets the scale before.
 */
void
wb_pdf_tiles_forget_previous(
	struct wb_pdf_tiles *tiles)
{
	/* The records of it go as any unheld record does. */
	tiles->previous = 0.0f;
}

/*
 * Holds a tile's record for a list, making it when the cache has none.
 */
struct wb_pdf_tile_record *
wb_pdf_tiles_hold(
	struct wb_pdf_tiles *tiles,
	const struct wb_pdf_tile_place *place)
{
	struct wb_pdf_tile_record *record;
	int error;

	/* The one the cache has, or a new one with its picture's size and no pixels. */
	(void)wb_static_mutex_lock(&tiles_lock);

	record = tiles_find(tiles, place);
	if (record == NULL) {
		record = calloc(1, sizeof(*record));
		error = ENOMEM;
		if (record != NULL)
			error = img_bitmap_shape(&record->bitmap, (int)place->width, (int)place->height);
		if (error != 0) {
			free(record);
			record = NULL;
		} else {
			record->tiles = tiles;
			record->refs = 1U;
			record->state = WB_PDF_TILE_WAITING;
			record->bitmap.waiting = 1;
			record->page = place->page;
			record->column = place->column;
			record->row = place->row;
			record->x = place->x;
			record->y = place->y;
			record->scale = place->scale;
			record->next = tiles_records;
			tiles_records = record;
		}
	}

	/* The list's hold, and the moment of it. */
	if (record != NULL) {
		portable_atomic_fetch_add(&record->refs, 1U, PORTABLE_RELAXED);
		tiles_stamp++;
		record->used = tiles_stamp;
	}

	wb_static_mutex_unlock(&tiles_lock);

	/* Succeeded: the record, held, or NULL when memory is short. */
	return record;
}

/*
 * Holds the records of a page at the scale before that have pixels.
 */
size_t
wb_pdf_tiles_previous(
	struct wb_pdf_tiles *tiles,
	const struct wb_pdf_tile_place *place,
	struct wb_pdf_tile_record **records,
	size_t capacity)
{
	struct wb_pdf_tile_record *record;
	size_t count;
	double factor;
	double left;
	double top;
	double width;
	double height;

	/* No scale kept has no records. */
	if (tiles->previous == 0.0f)
		return 0;

	/* Those of the page whose pixels stand over the place, up to the room there is. */
	count = 0;
	(void)wb_static_mutex_lock(&tiles_lock);

	for (record = tiles_records; record != NULL && count < capacity; record = record->next) {
		if (record->tiles != tiles || record->page != place->page || record->scale != tiles->previous)
			continue;
		if (record->state != WB_PDF_TILE_DRAWN)
			continue;

		/* A record's pixels stand where they are, in the page's pixels of the scale now. */
		factor = (double)place->scale / (double)record->scale;
		left = (double)record->x * factor;
		top = (double)record->y * factor;
		width = (double)record->bitmap.width * factor;
		height = (double)record->bitmap.height * factor;
		if (left >= (double)place->x + (double)place->width || left + width <= (double)place->x)
			continue;
		if (top >= (double)place->y + (double)place->height || top + height <= (double)place->y)
			continue;
		portable_atomic_fetch_add(&record->refs, 1U, PORTABLE_RELAXED);
		records[count] = record;
		count++;
	}

	wb_static_mutex_unlock(&tiles_lock);

	/* Succeeded: the records held. */
	return count;
}

/*
 * Lets a record go.
 */
void
wb_pdf_tiles_drop(
	void *record)
{
	struct wb_pdf_tile_record *gone;
	uint32_t refs;

	/* One holder less; others still hold it. */
	gone = record;
	refs = portable_atomic_sub_fetch(&gone->refs, 1U, PORTABLE_ACQ_REL);
	if (refs != 0U)
		return;

	/* The last holder: the cache let it go before, and its pixels go with it. */
	img_bitmap_release(&gone->bitmap);
	free(gone);
}

/*
 * Reports a record's picture.
 */
const struct img_bitmap *
wb_pdf_tiles_bitmap(
	const struct wb_pdf_tile_record *record)
{
	/* Succeeded: the picture, which stays where it is. */
	return &record->bitmap;
}

/*
 * Reports what a record's pixels are.
 */
int
wb_pdf_tiles_state(
	const struct wb_pdf_tile_record *record)
{
	/* Succeeded: the state (only the viewer's thread changes it). */
	return record->state;
}

/*
 * Reports what a record was drawn of.
 */
void
wb_pdf_tiles_record_place(
	const struct wb_pdf_tile_record *record,
	struct wb_pdf_tile_place *place)
{
	/* The page's pixels and scale; no place shown. */
	memset(place, 0, sizeof(*place));
	place->page = record->page;
	place->column = record->column;
	place->row = record->row;
	place->scale = record->scale;
	place->x = record->x;
	place->y = record->y;
	place->width = (uint32_t)record->bitmap.width;
	place->height = (uint32_t)record->bitmap.height;
}

/*
 * Puts at most one result that has come into its record.
 */
int
wb_pdf_tiles_apply(
	struct wb_pdf_tiles *tiles)
{
	struct wb_pdf_tile_result result;
	struct wb_pdf_tile_record *record;
	struct tiles_asked *asked;
	struct wb_pdf_tile_place wanted;
	uint32_t refs;
	unsigned index;
	int taken;
	int changed;

	/* Results until one goes into a record, or none waits (at most as many as were asked). */
	changed = 0;
	while (!changed) {
		memset(&result, 0, sizeof(result));
		taken = tiles->maker->take(tiles->context, &result);
		if (!taken)
			break;

		/* The request it answers is no longer out. */
		asked = NULL;
		for (index = 0; index < WB_PDF_TILES_ASKED_MAX; index++) {
			if (tiles->asked[index].tag == result.tag && result.tag != 0U)
				asked = &tiles->asked[index];
		}
		if (asked == NULL) {
			free(result.pixels);
			continue;
		}
		asked->tag = 0U;

		/* The record it is for, when a list still draws it at the scale drawn at and it has nothing. */
		(void)wb_static_mutex_lock(&tiles_lock);

		wanted.page = asked->page;
		wanted.column = asked->column;
		wanted.row = asked->row;
		wanted.width = asked->width;
		wanted.height = asked->height;
		wanted.scale = asked->scale;
		record = tiles_find(tiles, &wanted);
		refs = 1U;
		if (record != NULL)
			refs = portable_atomic_load(&record->refs, PORTABLE_ACQUIRE);
		if (record != NULL && refs > 1U && asked->scale == tiles->scale && record->state == WB_PDF_TILE_WAITING) {
			changed = tiles_put(record, &result);
			if (changed && record->state == WB_PDF_TILE_FAILED)
				tiles->failed = 1;
			tiles_trim();
		} else {
			free(result.pixels);
		}

		wb_static_mutex_unlock(&tiles_lock);
	}

	/* Succeeded: whether a picture changed. */
	return changed;
}

/*
 * Takes back the requests no longer wanted and asks what shows and has nothing.
 */
int
wb_pdf_tiles_ask(
	struct wb_pdf_tiles *tiles,
	const struct wb_pdf_tile_view *view,
	const struct wb_pdf_tile_area *visible)
{
	struct tiles_look look;
	unsigned index;
	unsigned out;

	/* The requests out whose tiles still show. */
	for (index = 0; index < WB_PDF_TILES_ASKED_MAX; index++)
		tiles->asked[index].wanted = 0;
	look.tiles = tiles;
	look.asking = 0;
	look.missing = 0;
	(void)wb_pdf_tiles_each(view, visible, tiles_look_visit, &look);
	for (index = 0; index < WB_PDF_TILES_ASKED_MAX; index++) {
		if (tiles->asked[index].tag != 0U && !tiles->asked[index].wanted)
			tiles_cancel(tiles, &tiles->asked[index]);
	}

	/* The tiles that show with nothing, the topmost first, while requests may go out. */
	look.asking = 1;
	look.missing = 0;
	(void)wb_pdf_tiles_each(view, visible, tiles_look_visit, &look);

	/* Succeeded: whether everything shown is there. */
	out = wb_pdf_tiles_asked(tiles);
	return !look.missing && out == 0U;
}

/*
 * Takes back every request.
 */
void
wb_pdf_tiles_hide(
	struct wb_pdf_tiles *tiles)
{
	unsigned index;

	/* Those not started yet; a started one's result is freed when it comes. */
	for (index = 0; index < WB_PDF_TILES_ASKED_MAX; index++) {
		if (tiles->asked[index].tag != 0U)
			tiles_cancel(tiles, &tiles->asked[index]);
	}
}

/*
 * Counts the requests out.
 */
unsigned
wb_pdf_tiles_asked(
	const struct wb_pdf_tiles *tiles)
{
	unsigned index;
	unsigned count;

	/* The slots in use. */
	count = 0;
	for (index = 0; index < WB_PDF_TILES_ASKED_MAX; index++) {
		if (tiles->asked[index].tag != 0U)
			count++;
	}

	/* Succeeded: the count. */
	return count;
}

/*
 * Tells whether a page of the viewer could not be drawn.
 */
int
wb_pdf_tiles_failed(
	const struct wb_pdf_tiles *tiles)
{
	/* Succeeded: whether one could not. */
	return tiles->failed;
}

/*
 * Sets the cache's size for tests.
 */
void
wb_pdf_tiles_set_budget(
	size_t bytes)
{
	int error;

	/* Kept until set again. */
	error = wb_static_mutex_lock(&tiles_lock);
	if (error != 0)
		return;

	tiles_budget_given = bytes;
	tiles_trim();

	wb_static_mutex_unlock(&tiles_lock);
}

/*
 * Reports what the cache holds.
 */
void
wb_pdf_tiles_statistics(
	size_t *bytes,
	size_t *records)
{
	const struct wb_pdf_tile_record *record;
	size_t count;
	int error;

	/* The bytes counted and the records listed. */
	*bytes = 0;
	*records = 0;
	count = 0;
	error = wb_static_mutex_lock(&tiles_lock);
	if (error != 0)
		return;

	for (record = tiles_records; record != NULL; record = record->next)
		count++;
	*bytes = tiles_bytes;
	*records = count;

	wb_static_mutex_unlock(&tiles_lock);
}

/* Visits the tiles of one page that show inside an area, a row at a time from the top. */
static int
tiles_page_rows(
	const struct wb_pdf_tile_view *view,
	const struct wb_pdf_tile_page *page,
	uint32_t index,
	const struct wb_pdf_tile_area *area,
	int (*visit)(void *context, const struct wb_pdf_tile_place *place),
	void *context)
{
	struct wb_pdf_tile_place place;
	uint32_t columns;
	uint32_t rows;
	uint32_t column;
	uint32_t row;
	uint32_t first_column;
	uint32_t first_row;
	double skip;
	int status;

	/* The grid of the page. */
	columns = (page->raster_width + WB_PDF_TILE_WIDTH - 1U) / WB_PDF_TILE_WIDTH;
	rows = (page->raster_height + WB_PDF_TILE_HEIGHT - 1U) / WB_PDF_TILE_HEIGHT;

	/* The first row and column that may show (one before the one the arithmetic gives, for the rounding). */
	first_row = 0U;
	skip = floor((area->top - (double)page->top) * view->rate / (double)WB_PDF_TILE_HEIGHT) - 1.0;
	if (skip > 0.0 && skip < (double)rows)
		first_row = (uint32_t)skip;
	else if (skip >= (double)rows)
		return 0;
	first_column = 0U;
	skip = floor((area->left - (double)page->left) * view->rate / (double)WB_PDF_TILE_WIDTH) - 1.0;
	if (skip > 0.0 && skip < (double)columns)
		first_column = (uint32_t)skip;
	else if (skip >= (double)columns)
		return 0;

	/* Each row until one starts below the area, and in it each column until one starts right of it. */
	for (row = first_row; row < rows; row++) {
		memset(&place, 0, sizeof(place));
		place.page = index;
		place.row = row;
		place.scale = page->scale;
		place.y = row * WB_PDF_TILE_HEIGHT;
		place.height = page->raster_height - place.y;
		if (place.height > WB_PDF_TILE_HEIGHT)
			place.height = WB_PDF_TILE_HEIGHT;
		place.top = page->top + tiles_edge(place.y, view->rate);
		place.bottom = page->top + page->height;
		if (row + 1U < rows)
			place.bottom = page->top + tiles_edge(place.y + WB_PDF_TILE_HEIGHT, view->rate);
		if ((double)place.top >= area->bottom)
			break;
		if ((double)place.bottom <= area->top)
			continue;
		for (column = first_column; column < columns; column++) {
			place.column = column;
			place.x = column * WB_PDF_TILE_WIDTH;
			place.width = page->raster_width - place.x;
			if (place.width > WB_PDF_TILE_WIDTH)
				place.width = WB_PDF_TILE_WIDTH;
			place.left = page->left + tiles_edge(place.x, view->rate);
			place.right = page->left + page->width;
			if (column + 1U < columns)
				place.right = page->left + tiles_edge(place.x + WB_PDF_TILE_WIDTH, view->rate);
			if ((double)place.left >= area->right)
				break;
			if ((double)place.right <= area->left || place.right <= place.left || place.bottom <= place.top)
				continue;
			status = visit(context, &place);
			if (status != 0)
				return status;
		}
	}

	/* Succeeded: the page's tiles were visited. */
	return 0;
}

/* Where a place of the pixels drawn is shown: undone by the rate, on a whole device pixel. */
static int32_t
tiles_edge(
	uint32_t raster,
	double rate)
{
	/* Succeeded: the nearest pixel. */
	return (int32_t)floor((double)raster / rate + 0.5);
}

/* Marks the request of a tile shown as wanted, and asks a tile that has nothing when asking. */
static int
tiles_look_visit(
	void *context,
	const struct wb_pdf_tile_place *place)
{
	struct wb_pdf_tile_request request;
	struct wb_pdf_tile_record *record;
	struct tiles_look *look;
	struct wb_pdf_tiles *tiles;
	struct tiles_asked *asked;
	struct tiles_asked *room;
	unsigned index;
	int state;
	int error;

	/* The request out for this tile, and the first slot free. */
	look = context;
	tiles = look->tiles;
	asked = NULL;
	room = NULL;
	for (index = 0; index < WB_PDF_TILES_ASKED_MAX; index++) {
		if (tiles->asked[index].tag == 0U) {
			if (room == NULL)
				room = &tiles->asked[index];
		} else if (tiles->asked[index].page == place->page && tiles->asked[index].column == place->column &&
		    tiles->asked[index].row == place->row && tiles->asked[index].width == place->width &&
		    tiles->asked[index].height == place->height && tiles->asked[index].scale == place->scale) {
			asked = &tiles->asked[index];
		}
	}
	if (asked != NULL)
		asked->wanted = 1;

	/* Only a tile a list draws has a record; one without is listed by the next list. */
	(void)wb_static_mutex_lock(&tiles_lock);

	record = tiles_find(tiles, place);
	state = WB_PDF_TILE_WAITING;
	if (record != NULL)
		state = record->state;

	wb_static_mutex_unlock(&tiles_lock);
	if (state != WB_PDF_TILE_WAITING)
		return 0;
	look->missing = 1;
	if (!look->asking || record == NULL || asked != NULL || room == NULL)
		return 0;

	/* The request, in the free slot; a tile that cannot be asked is left for the next look. */
	memset(&request, 0, sizeof(request));
	request.page = place->page;
	request.scale = place->scale;
	request.x = (int32_t)place->x;
	request.y = (int32_t)place->y;
	request.width = place->width;
	request.height = place->height;
	request.tag = tiles->next_tag;
	error = tiles->maker->ask(tiles->context, &request);
	if (error != 0)
		return 0;
	room->tag = request.tag;
	room->page = place->page;
	room->column = place->column;
	room->row = place->row;
	room->width = place->width;
	room->height = place->height;
	room->scale = place->scale;
	room->wanted = 1;
	tiles->next_tag++;
	wb_stats_add(WB_STAT_PDF_TILES_ASKED_COUNT, 1);
	return 0;
}

/*
 * The cache's record of a viewer's tile, or NULL (the mutex is held).  The
 * size is part of what a tile is: a page whose size was not yet known was
 * laid out as a letter page, and its tiles cut to that.
 */
static struct wb_pdf_tile_record *
tiles_find(
	const struct wb_pdf_tiles *tiles,
	const struct wb_pdf_tile_place *place)
{
	struct wb_pdf_tile_record *record;

	/* The one of the same viewer, place, size and scale. */
	for (record = tiles_records; record != NULL; record = record->next) {
		if (record->tiles == tiles && record->page == place->page && record->column == place->column && record->row == place->row &&
		    record->bitmap.width == (int)place->width && record->bitmap.height == (int)place->height && record->scale == place->scale)
			break;
	}

	/* Succeeded: it, or none. */
	return record;
}

/* Takes a record out of the cache and lets the cache's hold go (the mutex is held). */
static void
tiles_unlink(
	struct wb_pdf_tile_record **link)
{
	struct wb_pdf_tile_record *record;

	/* Off the list and off the count. */
	record = *link;
	*link = record->next;
	tiles_bytes -= record->bytes;
	record->bytes = 0;
	record->tiles = NULL;
	wb_pdf_tiles_drop(record);
}

/* The size the cache is kept within: the largest a viewer's viewport asks, or the one given to tests (the mutex is held). */
static size_t
tiles_budget(
	void)
{
	const struct wb_pdf_tiles *viewer;
	size_t budget;

	/* The given size for tests stands for all. */
	if (tiles_budget_given != 0)
		return tiles_budget_given;

	/* The largest viewport's. */
	budget = WB_PDF_TILES_CACHE_LEAST;
	for (viewer = tiles_viewers; viewer != NULL; viewer = viewer->next) {
		if (viewer->budget > budget)
			budget = viewer->budget;
	}

	/* Succeeded: the size. */
	return budget;
}

/*
 * Evicts records no list holds: every one with nothing yet, then the longest
 * unused while the pixels counted are over the cache's size or more records
 * are unheld than it keeps (the mutex is held).
 */
static void
tiles_trim(
	void)
{
	struct wb_pdf_tile_record **link;
	struct wb_pdf_tile_record **oldest;
	size_t unheld;
	size_t budget;
	uint32_t refs;

	/* The records with nothing that no list holds go at once. */
	link = &tiles_records;
	while (*link != NULL) {
		refs = portable_atomic_load(&(*link)->refs, PORTABLE_ACQUIRE);
		if (refs == 1U && (*link)->state == WB_PDF_TILE_WAITING)
			tiles_unlink(link);
		else
			link = &(*link)->next;
	}

	/* The longest unused of the rest, one at a time, while there is too much. */
	budget = tiles_budget();
	for (;;) {
		oldest = NULL;
		unheld = 0;
		for (link = &tiles_records; *link != NULL; link = &(*link)->next) {
			refs = portable_atomic_load(&(*link)->refs, PORTABLE_ACQUIRE);
			if (refs != 1U)
				continue;
			unheld++;
			if (oldest == NULL || (*link)->used < (*oldest)->used)
				oldest = link;
		}
		if (oldest == NULL || (tiles_bytes <= budget && unheld <= TILES_UNHELD_MOST))
			break;
		tiles_unlink(oldest);
	}
}

/* Puts a result into a record that has nothing; returns 1 when its picture changed (the mutex is held). */
static int
tiles_put(
	struct wb_pdf_tile_record *record,
	const struct wb_pdf_tile_result *result)
{
	struct tiles_pixels *owner;
	struct img_hold *hold;
	size_t bytes;

	/* A page that could not be drawn, or a tile all white: no pixels to wait for any more. */
	if (!result->drawn || result->blank || result->pixels == NULL) {
		free(result->pixels);
		record->state = result->drawn && result->blank ? WB_PDF_TILE_BLANK : WB_PDF_TILE_FAILED;
		record->bitmap.waiting = 0;
		img_bitmap_renew(&record->bitmap);
		return 1;
	}

	/* The pixels, held by the record's picture; short of memory they are dropped and asked again later. */
	bytes = (size_t)record->bitmap.width * (size_t)record->bitmap.height * sizeof(uint32_t);
	owner = malloc(sizeof(*owner));
	if (owner == NULL) {
		free(result->pixels);
		return 0;
	}
	owner->pixels = result->pixels;
	owner->bytes = bytes;
	hold = img_hold_owned(owner, tiles_pixels_release);
	if (hold == NULL) {
		free(owner);
		free(result->pixels);
		return 0;
	}
	wb_stats_memory_add(WB_MEMORY_IMAGE, (int64_t)bytes);
	wb_stats_add(WB_STAT_IMAGE_COUNT, 1);

	/* The picture has them now, under a new number. */
	record->bitmap.pixels = result->pixels;
	record->bitmap.hold = hold;
	record->bitmap.waiting = 0;
	img_bitmap_renew(&record->bitmap);
	record->state = WB_PDF_TILE_DRAWN;
	record->bytes = bytes;
	tiles_bytes += bytes;
	wb_stats_add(WB_STAT_PDF_TILES_APPLIED_COUNT, 1);
	wb_stats_max(WB_STAT_PDF_FRAME_MAX_BYTES, (int64_t)bytes);
	return 1;
}

/* Frees a tile's pixels, as the last picture holding them lets go. */
static void
tiles_pixels_release(
	void *owner)
{
	struct tiles_pixels *held;

	/* The pixels and their count. */
	held = owner;
	wb_stats_memory_add(WB_MEMORY_IMAGE, -(int64_t)held->bytes);
	wb_stats_add(WB_STAT_IMAGE_COUNT, -1);
	free(held->pixels);
	free(held);
}

/* Takes back a request out, or leaves it to answer. */
static void
tiles_cancel(
	struct wb_pdf_tiles *tiles,
	struct tiles_asked *asked)
{
	int canceled;

	/* A request taken back answers nothing; a started one stays out until it answers. */
	canceled = tiles->maker->cancel(tiles->context, asked->tag);
	if (canceled)
		asked->tag = 0U;
}
