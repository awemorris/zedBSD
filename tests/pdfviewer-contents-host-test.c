/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of PDF Viewer's table of contents (contents.c): the rows shown,
 * their opening and closing, the row under a point, the row of the page in
 * view, the column's scroll and a click on a row, over an outline made by
 * hand; and which rows a document's outline shows at first (document.c),
 * with the document tests/pdfviewer-contents-host-test.sh makes: A holding B
 * holding C, and D, closed by the document, holding E.
 *
 *   pdfviewer-contents-host-test PDF
 */

#include "viewer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NONE	((size_t)-1)

static int failures;
static unsigned checks;

#define CHECK(ok, ...) do { checks++; if (!(ok)) { failures++; printf("FAIL %s:%d ", __func__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* What the view was asked. */
static size_t went_page;
static unsigned went;
static size_t current_page_in_view;

/* The view's and the program's parts contents.c and document.c ask for. */
void
pv_log(
	const char *format,
	...)
{
	(void)format;
}

uint64_t
pv_clock(void)
{
	return 0U;
}

void
pv_find_key_free(
	struct pv_find_key *key)
{
	free(key);
}

size_t
pv_app_current_page(
	const struct pv_app *app)
{
	(void)app;
	return current_page_in_view;
}

void
pv_app_go_to(
	struct pv_app *app,
	size_t index)
{
	went++;
	went_page = index;
	app->scroll_y = 1000.0;
}

double
pv_app_scale(
	const struct pv_app *app,
	size_t index)
{
	(void)app;
	(void)index;
	return 2.0;
}

void
pv_app_clamp(
	struct pv_app *app)
{
	(void)app;
}

/* The eight rows of the outline made by hand: their depths and pages. */
static struct pdf_outline_row rows[8];
static unsigned char open_rows[8];
static struct pdf_document_outline outline = { 8U, rows };

/* Makes the viewer anew over the outline, its top rows open. */
static void
make_app(
	struct pv_app *app)
{
	static const unsigned depths[8] = { 0U, 1U, 2U, 1U, 0U, 1U, 2U, 2U };
	static const size_t pages[8] = { 0U, 1U, 1U, 3U, 5U, PDF_OUTLINE_NO_PAGE, 6U, 7U };
	size_t at;

	memset(app, 0, sizeof(*app));
	memset(open_rows, 0, sizeof(open_rows));
	for (at = 0; at < 8U; at++) {
		rows[at].title = "row";
		rows[at].page = pages[at];
		rows[at].top = 100.0;
		rows[at].depth = depths[at];
		rows[at].flags = 0U;
		if (depths[at] == 0U)
			open_rows[at] = 1U;
	}

	app->has_document = 1;
	app->contents = 1;
	app->height = 600;
	app->document.count = 8U;
	app->document.outline = &outline;
	app->document.outline_open = open_rows;
	went = 0U;
	current_page_in_view = 0U;
}

/* Checks which rows are shown, a letter for each: 1 shown, 0 not. */
static void
expect_shown(
	const struct pv_app *app,
	const char *want,
	const char *when)
{
	char got[9];
	size_t at;
	int shown;

	for (at = 0; at < 8U; at++) {
		shown = pv_contents_visible(app, at);
		got[at] = shown ? '1' : '0';
	}

	got[8] = '\0';
	CHECK(strcmp(got, want) == 0, "%s: shown %s want %s", when, got, want);
}

/* The rows shown, and their opening and closing. */
static void
test_tree(void)
{
	struct pv_app app;
	int height;

	make_app(&app);
	expect_shown(&app, "11011100", "at first");
	height = pv_contents_height(&app);
	CHECK(height == 5 * 28, "height %d", height);

	pv_contents_choose(&app, 1U, 1);
	expect_shown(&app, "11111100", "row 1 opened");
	height = pv_contents_height(&app);
	CHECK(height == 6 * 28, "height %d", height);
	CHECK(went == 0U, "a triangle went somewhere");
	pv_contents_choose(&app, 1U, 1);
	expect_shown(&app, "11011100", "row 1 closed");

	/* A closed row hides the open ones under it, which stay open. */
	pv_contents_choose(&app, 1U, 1);
	pv_contents_choose(&app, 0U, 1);
	expect_shown(&app, "10001100", "row 0 closed");
	pv_contents_choose(&app, 0U, 1);
	expect_shown(&app, "11111100", "row 0 opened again");
}

/* The row under a point, and its triangle. */
static void
expect_row(
	const struct pv_app *app,
	int y,
	int x,
	size_t want,
	int want_arrow)
{
	size_t row;
	int arrow;
	int found;

	row = NONE;
	arrow = -1;
	found = pv_contents_row_at(app, y, &row, &arrow, x);
	if (want == NONE) {
		CHECK(!found, "at %d,%d: row %lu", x, y, (unsigned long)row);
		return;
	}

	CHECK(found && row == want && arrow == want_arrow, "at %d,%d: %d row %lu arrow %d want %lu %d",
	      x, y, found, (unsigned long)row, arrow, (unsigned long)want, want_arrow);
}

static void
test_points(void)
{
	struct pv_app app;

	make_app(&app);
	expect_row(&app, 35, 100, NONE, 0);
	expect_row(&app, 36, 100, 0U, 0);
	expect_row(&app, 63, 100, 0U, 0);
	expect_row(&app, 64, 100, 1U, 0);
	expect_row(&app, 175, 100, 5U, 0);
	expect_row(&app, 176, 100, NONE, 0);
	expect_row(&app, 36, 7, 0U, 0);
	expect_row(&app, 36, 8, 0U, 1);
	expect_row(&app, 36, 25, 0U, 1);
	expect_row(&app, 36, 26, 0U, 0);
	expect_row(&app, 64, 22, 1U, 1);
	/* Row 3 has no children: no triangle. */
	expect_row(&app, 92, 22, 3U, 0);
	app.contents_scroll = 28.0;
	expect_row(&app, 36, 100, 1U, 0);
}

/* The row of the page in view. */
static void
expect_current(
	struct pv_app *app,
	size_t page,
	size_t want)
{
	size_t row;

	current_page_in_view = page;
	row = pv_contents_current(app);
	CHECK(row == want, "page %lu: row %lu want %lu", (unsigned long)page, (unsigned long)row, (unsigned long)want);
}

static void
test_current(void)
{
	struct pv_app app;

	make_app(&app);
	expect_current(&app, 4U, 3U);
	expect_current(&app, 0U, 0U);
	expect_current(&app, 1U, 1U);
	expect_current(&app, 7U, 4U);
	pv_contents_choose(&app, 5U, 1);
	expect_current(&app, 7U, 7U);
}

/* The column's scroll, and the switch without an outline or with the pages chosen. */
static void
test_scroll(void)
{
	struct pv_app app;
	int shown;
	int height;

	make_app(&app);
	app.height = 36 + 56;
	app.contents_scroll = 1000.0;
	pv_contents_clamp(&app);
	CHECK(app.contents_scroll == 84.0, "clamped %f", app.contents_scroll);
	app.contents_scroll = -5.0;
	pv_contents_clamp(&app);
	CHECK(app.contents_scroll == 0.0, "clamped %f", app.contents_scroll);
	app.height = 600;
	app.contents_scroll = 40.0;
	pv_contents_clamp(&app);
	CHECK(app.contents_scroll == 0.0, "clamped %f", app.contents_scroll);

	app.contents = 0;
	shown = pv_contents_shown(&app);
	height = pv_contents_switch_height(&app);
	CHECK(!shown && height == 36, "pages chosen: %d %d", shown, height);
	app.document.outline = NULL;
	app.contents = 1;
	shown = pv_contents_shown(&app);
	height = pv_contents_switch_height(&app);
	CHECK(!shown && height == 0, "no outline: %d %d", shown, height);
	height = pv_contents_height(&app);
	CHECK(height == 0, "no outline: height %d", height);
}

/* A click on a row. */
static void
test_choose(void)
{
	struct pv_app app;

	make_app(&app);

	/* A row that goes nowhere opens its children. */
	pv_contents_choose(&app, 5U, 0);
	CHECK(went == 0U, "went %u", went);
	expect_shown(&app, "11011111", "row 5 opened");

	/* A row goes to its place: 100 points down at a scale of 2. */
	pv_contents_choose(&app, 3U, 0);
	CHECK(went == 1U && went_page == 3U && app.scroll_y == 1200.0, "went %u page %lu scroll %f", went, (unsigned long)went_page, app.scroll_y);

	/* Without a place on the page, or turned, its head. */
	rows[3].top = -1.0;
	pv_contents_choose(&app, 3U, 0);
	CHECK(app.scroll_y == 1000.0, "scroll %f", app.scroll_y);
	rows[3].top = 100.0;
	app.document.turns = 1U;
	pv_contents_choose(&app, 3U, 0);
	CHECK(went == 3U && app.scroll_y == 1000.0, "turned: went %u scroll %f", went, app.scroll_y);

	/* A leaf that goes nowhere does nothing. */
	rows[3].page = PDF_OUTLINE_NO_PAGE;
	pv_contents_choose(&app, 3U, 0);
	CHECK(went == 3U, "went %u", went);
}

/* The rows a document's outline shows at first. */
static void
test_document(
	const char *path)
{
	struct pv_app app;
	int error;
	int shown;
	size_t at;
	char got[8];

	memset(&app, 0, sizeof(app));
	error = pv_document_open(&app.document, path, NULL);
	CHECK(error == 0, "open %d", error);
	if (error != 0)
		return;
	app.has_document = 1;
	app.contents = 1;
	CHECK(app.document.outline != NULL && app.document.outline->count == 5U, "outline");
	if (app.document.outline == NULL || app.document.outline->count != 5U) {
		pv_document_close(&app.document);
		return;
	}

	/* A holds B holds C, D (closed) holds E: C and E are not shown. */
	for (at = 0; at < 5U; at++) {
		shown = pv_contents_visible(&app, at);
		got[at] = shown ? '1' : '0';
	}

	got[5] = '\0';
	CHECK(strcmp(got, "11010") == 0, "shown %s", got);
	pv_document_close(&app.document);
}

/*
 * What a document that asks for its outline does to the sidebar when it is
 * opened and closed: a closed sidebar is opened and closed again, one the
 * user opened stays, and a document with no outline rows changes nothing.
 */
static void
test_start(
	const char *path)
{
	struct pdf_document_outline *kept;
	struct pv_app app;
	int error;

	/* The sidebar closed: the document opens it, and the next one closes it. */
	memset(&app, 0, sizeof(app));
	error = pv_document_open(&app.document, path, NULL);
	CHECK(error == 0, "open %d", error);
	if (error != 0)
		return;
	app.has_document = 1;
	pv_contents_start(&app);
	CHECK(app.thumbnails == 1 && app.contents == 1 && app.sidebar_asked == 1,
	      "asked: %d %d %d", app.thumbnails, app.contents, app.sidebar_asked);
	pv_contents_end(&app);
	CHECK(app.thumbnails == 0 && app.sidebar_asked == 0, "ended: %d %d", app.thumbnails, app.sidebar_asked);

	/* The sidebar the user opened stays. */
	app.contents = 0;
	app.thumbnails = 1;
	pv_contents_start(&app);
	CHECK(app.contents == 1 && app.sidebar_asked == 0, "own: %d %d", app.contents, app.sidebar_asked);
	pv_contents_end(&app);
	CHECK(app.thumbnails == 1, "own ended: %d", app.thumbnails);

	/* No outline rows: nothing happens. */
	app.thumbnails = 0;
	app.contents = 0;
	kept = app.document.outline;
	app.document.outline = NULL;
	pv_contents_start(&app);
	CHECK(app.thumbnails == 0 && app.contents == 0 && app.sidebar_asked == 0,
	      "no outline: %d %d %d", app.thumbnails, app.contents, app.sidebar_asked);
	app.document.outline = kept;
	pv_document_close(&app.document);
}

int
main(
	int argc,
	char **argv)
{
	if (argc != 2)
		return 2;
	test_tree();
	test_points();
	test_current();
	test_scroll();
	test_choose();
	test_document(argv[1]);
	test_start(argv[1]);
	printf("%u checks, %d failed\n", checks, failures);
	return failures == 0 ? 0 : 1;
}
