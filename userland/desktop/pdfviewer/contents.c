/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * PDF Viewer's table of contents: the document's outline in the sidebar,
 * chosen by a switch at the sidebar's top ("Pages" and "Contents"), its
 * rows as a tree whose children open and close by the triangle before
 * them.  A click on a row shows the place it goes to.  The rows shown are
 * those all of whose parents are open; the one that holds the page in view
 * is marked.  The switch stands only for a document with an outline, above
 * both columns, which scroll below it.
 */

#include "viewer.h"

#include <keiland/keiland.h>

#include <math.h>
#include <string.h>

/* The colours of the column (0xAARRGGBB): the sidebar's ground, the switch's and its chosen half's, the words and the faint ones, the current row's mark. */
#define CONTENTS_GROUND		kl_theme_follow(0xffeceef2U, 0xff292e37U)
#define CONTENTS_SWITCH		kl_theme_follow(0xffdfe2e7U, 0xff21262fU)
#define CONTENTS_CHOSEN		kl_theme_follow(0xffffffffU, 0xff3c424eU)
#define CONTENTS_TEXT		kl_theme_choose(0xff2a2f3aU, 0xffe2e8f0U)
#define CONTENTS_FAINT		kl_theme_choose(0xff5a6070U, kl_theme_default()->text_secondary)
#define CONTENTS_CURRENT	((pv_draw_accent() & 0x00ffffffU) | 0x40000000U)

/* The words' size, and the space before a row's triangle at depth 0. */
#define CONTENTS_PIXELS		13U
#define CONTENTS_LEFT		8

static int contents_has_outline(const struct pv_app *app);
static int contents_has_children(const struct pdf_document_outline *outline, size_t row);
static int contents_has_place(const struct pv_app *app, size_t row);
static size_t contents_next(const struct pv_document *document, size_t row);
static int contents_left(const struct pdf_outline_row *row);
static void contents_toggle(struct pv_app *app, size_t row);
static void contents_draw_row(struct pv_app *app, struct pv_canvas *canvas, struct kl_canvas *kl, size_t row, int y, int current);
static void contents_draw_switch(struct pv_app *app, struct pv_canvas *canvas, struct kl_canvas *kl);

/*
 * Tells whether the sidebar shows the table of contents: the document has
 * one and it is chosen.
 */
int
pv_contents_shown(
	const struct pv_app *app)
{
	int outline;

	/* The document's outline, and the choice. */
	outline = contents_has_outline(app);
	if (!outline)
		return 0;
	return app->contents;
}

/*
 * Opens the sidebar as the document just opened asks to be shown (its
 * PageMode): its table of contents or its pages' thumbnails.  A sidebar the
 * user already had open stays theirs.  Called before the pages' width is
 * worked out.
 */
void
pv_contents_start(
	struct pv_app *app)
{
	unsigned mode;
	int outline;

	/* What the document asks; a table of contents with no rows asks nothing. */
	mode = pdf_document_page_mode(app->document.document);
	if (mode == PDF_PAGE_MODE_OUTLINE) {
		outline = contents_has_outline(app);
		if (!outline)
			mode = PDF_PAGE_MODE_NONE;
	}

	if (mode == PDF_PAGE_MODE_NONE)
		return;

	/* A closed sidebar is opened, and remembered as the document's. */
	if (!app->thumbnails) {
		app->thumbnails = 1;
		app->sidebar_asked = 1;
	}

	if (mode == PDF_PAGE_MODE_OUTLINE)
		app->contents = 1;
	pv_log("CONTENTS asked mode=%u sidebar=%d", mode, app->sidebar_asked);
}

/*
 * Closes again the sidebar a document opened, before the document goes.
 */
void
pv_contents_end(
	struct pv_app *app)
{
	/* Only a sidebar the user has not touched since. */
	if (app->sidebar_asked) {
		app->thumbnails = 0;
		app->sidebar_asked = 0;
	}
}

/*
 * Reports the height of the switch at the sidebar's top, 0 for a document
 * without a table of contents.
 */
int
pv_contents_switch_height(
	const struct pv_app *app)
{
	int outline;

	/* Only a document with an outline has the switch. */
	outline = contents_has_outline(app);
	if (!outline)
		return 0;
	return PV_CONTENTS_SWITCH;
}

/*
 * Reports the height of the column of rows shown.
 */
int
pv_contents_height(
	const struct pv_app *app)
{
	size_t row;
	int height;
	int outline;

	/* Nothing without an outline. */
	outline = contents_has_outline(app);
	if (!outline)
		return 0;

	/* A row's height for each one shown. */
	height = 0;
	for (row = 0; row < app->document.outline->count; row = contents_next(&app->document, row))
		height += PV_CONTENTS_ROW;
	return height;
}

/*
 * Keeps the column's scroll within its rows.
 */
void
pv_contents_clamp(
	struct pv_app *app)
{
	double largest;

	/* The view's top within the column. */
	largest = pv_contents_largest(app);
	if (app->contents_scroll > largest)
		app->contents_scroll = largest;
	if (app->contents_scroll < 0.0)
		app->contents_scroll = 0.0;
}

/*
 * Gives the furthest the column of rows scrolls.
 */
double
pv_contents_largest(
	const struct pv_app *app)
{
	double largest;

	/* The rows' height less the view's below the switch. */
	largest = (double)pv_contents_height(app) - (double)(app->height - pv_contents_switch_height(app));
	if (largest < 0.0)
		largest = 0.0;
	return largest;
}

/*
 * Finds the row at a height of the window below the switch, and whether x is
 * on the triangle that opens and closes its children.  Returns 1 when a row
 * is there.
 */
int
pv_contents_row_at(
	const struct pv_app *app,
	int y,
	size_t *row,
	int *arrow,
	int x)
{
	const struct pdf_outline_row *entry;
	double place;
	size_t wanted;
	size_t shown;
	size_t at;
	int outline;
	int left;
	int children;

	/* The column, below the switch. */
	outline = contents_has_outline(app);
	if (!outline || y < PV_CONTENTS_SWITCH)
		return 0;
	place = (double)(y - PV_CONTENTS_SWITCH) + app->contents_scroll + app->sidebar_pull;
	if (place < 0.0)
		return 0;

	/* The row shown that many rows down. */
	wanted = (size_t)(place / (double)PV_CONTENTS_ROW);
	shown = 0;
	for (at = 0; at < app->document.outline->count; at = contents_next(&app->document, at)) {
		if (shown == wanted)
			break;
		shown++;
	}

	if (at >= app->document.outline->count)
		return 0;

	/* Its triangle, when it has children. */
	entry = &app->document.outline->rows[at];
	left = contents_left(entry);
	children = contents_has_children(app->document.outline, at);
	*row = at;
	*arrow = 0;
	if (children && x >= left && x < left + PV_CONTENTS_ARROW)
		*arrow = 1;
	return 1;
}

/*
 * Does a click on a row: its triangle opens or closes its children; the row
 * itself shows its place, or, for one that goes nowhere, opens or closes its
 * children.
 */
void
pv_contents_choose(
	struct pv_app *app,
	size_t row,
	int arrow)
{
	const struct pdf_outline_row *entry;
	int children;
	int place;
	int outline;

	/* Only a row the outline has. */
	outline = contents_has_outline(app);
	if (!outline || row >= app->document.outline->count)
		return;
	entry = &app->document.outline->rows[row];
	children = contents_has_children(app->document.outline, row);
	place = contents_has_place(app, row);

	/* The triangle, or a row that goes nowhere. */
	if ((arrow || !place) && children) {
		contents_toggle(app, row);
		return;
	}

	if (!place)
		return;

	/* The row's page, and its place down it (the page's head when it names none, or the pages are turned). */
	pv_app_go_to(app, entry->page);
	if (app->document.turns == 0U && entry->top > 0.0) {
		app->scroll_y += entry->top * pv_app_scale(app, entry->page);
		pv_app_clamp(app);
	}

	app->dirty = 1;
	pv_log("CONTENTS chose row=%lu page=%lu", (unsigned long)row, (unsigned long)entry->page);
}

/*
 * Finds the row that holds the page in view: the last one shown whose page is
 * not past it, (size_t)-1 when none is.
 */
size_t
pv_contents_current(
	const struct pv_app *app)
{
	size_t current;
	size_t found;
	size_t row;
	int outline;
	int place;

	/* Nothing without an outline. */
	found = (size_t)-1;
	outline = contents_has_outline(app);
	if (!outline)
		return found;

	/* The last of the rows shown at or before the page in view. */
	current = pv_app_current_page(app);
	for (row = 0; row < app->document.outline->count; row = contents_next(&app->document, row)) {
		place = contents_has_place(app, row);
		if (place && app->document.outline->rows[row].page <= current)
			found = row;
	}

	return found;
}

/*
 * Tells whether a row is shown: all of its parents are open.
 */
int
pv_contents_visible(
	const struct pv_app *app,
	size_t row)
{
	size_t at;
	int outline;

	/* Only a row the outline has. */
	outline = contents_has_outline(app);
	if (!outline || row >= app->document.outline->count)
		return 0;

	/* Met on the way through the rows shown. */
	for (at = 0; at < row; at = contents_next(&app->document, at)) {
	}

	return at == row;
}

/*
 * Draws the sidebar's table of contents (when chosen) and the switch at its
 * top, on the sidebar's canvas.
 */
void
pv_contents_draw(
	struct pv_app *app,
	struct pv_canvas *canvas,
	struct kl_canvas *kl)
{
	size_t current;
	size_t row;
	int outline;
	int shown;
	int y;

	/* Nothing without an outline. */
	outline = contents_has_outline(app);
	if (!outline)
		return;

	/* The rows that meet the view. */
	shown = pv_contents_shown(app);
	if (shown) {
		current = pv_contents_current(app);
		y = PV_CONTENTS_SWITCH - (int)floor(app->contents_scroll + app->sidebar_pull);
		for (row = 0; row < app->document.outline->count; row = contents_next(&app->document, row)) {
			if (y + PV_CONTENTS_ROW > PV_CONTENTS_SWITCH && y < canvas->height)
				contents_draw_row(app, canvas, kl, row, y, row == current);
			y += PV_CONTENTS_ROW;
		}
	}

	/* The switch over whatever scrolled under it. */
	contents_draw_switch(app, canvas, kl);
}

/* Tells whether the open document has a table of contents. */
static int
contents_has_outline(
	const struct pv_app *app)
{
	/* A document, its outline and its rows. */
	if (!app->has_document || app->document.outline == NULL)
		return 0;
	return app->document.outline->count > 0U;
}

/* Tells whether rows follow one deeper than it. */
static int
contents_has_children(
	const struct pdf_document_outline *outline,
	size_t row)
{
	/* The next row, deeper. */
	if (row + 1U >= outline->count)
		return 0;
	return outline->rows[row + 1U].depth > outline->rows[row].depth;
}

/* Tells whether a row goes to a page of the document. */
static int
contents_has_place(
	const struct pv_app *app,
	size_t row)
{
	size_t page;

	/* A page named, within the document. */
	page = app->document.outline->rows[row].page;
	if (page == PDF_OUTLINE_NO_PAGE)
		return 0;
	return page < app->document.count;
}

/* Gives the next row shown after a shown one: its first child when open, else the next not under it. */
static size_t
contents_next(
	const struct pv_document *document,
	size_t row)
{
	const struct pdf_document_outline *outline;
	size_t next;

	/* Its children, when open. */
	outline = document->outline;
	if (document->outline_open[row] != 0U)
		return row + 1U;

	/* Past everything deeper. */
	next = row + 1U;
	while (next < outline->count && outline->rows[next].depth > outline->rows[row].depth)
		next++;
	return next;
}

/* Gives where a row's triangle starts across, by its depth. */
static int
contents_left(
	const struct pdf_outline_row *row)
{
	unsigned depth;

	/* A deeper row's indent stops growing. */
	depth = row->depth;
	if (depth > PV_CONTENTS_DEPTH)
		depth = PV_CONTENTS_DEPTH;
	return CONTENTS_LEFT + (int)depth * PV_CONTENTS_INDENT;
}

/* Opens or closes a row's children, keeping the scroll within the rows. */
static void
contents_toggle(
	struct pv_app *app,
	size_t row)
{
	/* The other way. */
	app->document.outline_open[row] = app->document.outline_open[row] == 0U;
	pv_contents_clamp(app);
	app->dirty = 1;
	pv_log("CONTENTS row=%lu open=%u", (unsigned long)row, (unsigned)app->document.outline_open[row]);
}

/* Draws a row: the current one's mark, its triangle, and its words cut to the column. */
static void
contents_draw_row(
	struct pv_app *app,
	struct pv_canvas *canvas,
	struct kl_canvas *kl,
	size_t row,
	int y,
	int current)
{
	const struct pdf_outline_row *entry;
	double xs[4];
	double ys[4];
	uint32_t color;
	double centre_x;
	double centre_y;
	int children;
	int place;
	int left;
	int words;

	/* The row of the page in view. */
	entry = &app->document.outline->rows[row];
	if (current)
		pv_canvas_round(canvas, 4, y + 1, canvas->width - 9, PV_CONTENTS_ROW - 2, 6, CONTENTS_CURRENT);

	/* The triangle: pointing down when its children are shown, right when not. */
	left = contents_left(entry);
	children = contents_has_children(app->document.outline, row);
	if (children) {
		centre_x = left + PV_CONTENTS_ARROW / 2.0 - 2.0;
		centre_y = y + PV_CONTENTS_ROW / 2.0;
		if (app->document.outline_open[row] != 0U) {
			xs[0] = centre_x - 4.5;
			ys[0] = centre_y - 2.5;
			xs[1] = centre_x + 4.5;
			ys[1] = centre_y - 2.5;
			xs[2] = centre_x;
			ys[2] = centre_y + 3.5;
		} else {
			xs[0] = centre_x - 2.5;
			ys[0] = centre_y - 4.5;
			xs[1] = centre_x + 3.5;
			ys[1] = centre_y;
			xs[2] = centre_x - 2.5;
			ys[2] = centre_y + 4.5;
		}

		xs[3] = xs[2];
		ys[3] = ys[2];
		pv_canvas_blend_quad(canvas, xs, ys, CONTENTS_FAINT);
	}

	/* The words, faint for a row that goes nowhere. */
	place = contents_has_place(app, row);
	color = CONTENTS_FAINT;
	if (place)
		color = CONTENTS_TEXT;
	words = left + PV_CONTENTS_ARROW;
	if (app->text == NULL || kl == NULL || canvas->width - words - 6 <= 0)
		return;
	(void)kl_text_draw_fit(app->text, kl, words, y + 19, entry->title, CONTENTS_PIXELS, 0, canvas->width - words - 6, color);
}

/* Draws the switch at the sidebar's top, the chosen column's half raised. */
static void
contents_draw_switch(
	struct pv_app *app,
	struct pv_canvas *canvas,
	struct kl_canvas *kl)
{
	static const char *const names[2] = { "Pages", "Contents" };
	const char *name;
	int half;
	int chosen;
	int width;
	int at;
	int x;

	/* The ground over the column, and the switch's track. */
	pv_canvas_fill(canvas, 0, 0, canvas->width - 1, PV_CONTENTS_SWITCH, CONTENTS_GROUND);
	half = PV_SIDEBAR_WIDTH / 2;
	pv_canvas_round(canvas, 8, 6, PV_SIDEBAR_WIDTH - 16, PV_CONTENTS_SWITCH - 12, 7, CONTENTS_SWITCH);

	/* The chosen half. */
	chosen = app->contents != 0;
	x = 10;
	if (chosen)
		x = half;
	pv_canvas_round(canvas, x, 8, half - 10, PV_CONTENTS_SWITCH - 16, 5, CONTENTS_CHOSEN);

	/* The two names, centred in their halves. */
	for (at = 0; at < 2; at++) {
		name = kl_tr(names[at]);
		width = pv_draw_text_width(app, name, CONTENTS_PIXELS);
		x = at * half + (half - width) / 2;
		pv_draw_text(app, kl, x, 23, name, CONTENTS_PIXELS, CONTENTS_TEXT);
	}
}
