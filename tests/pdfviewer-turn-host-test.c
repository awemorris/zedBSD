/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of turning PDF Viewer's pages (document.c): the raster and the
 * thumbnail of a page at each turn, its size, a point unturned, and its
 * words turned whether read before or after.  The document, made by
 * tests/pdfviewer-turn-host-test.sh, is one page of 200 by 100 points with a
 * red mark of 20 by 10 in its top left corner and the letters AB.
 *
 *   pdfviewer-turn-host-test PDF
 */

#include "pdfviewer-support.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RED		0xffff0000U
#define WHITE		0xffffffffU

static int failures;
static unsigned checks;

#define CHECK(ok, ...) do { checks++; if (!(ok)) { failures++; printf("FAIL %s:%d ", __func__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* The viewer's log and clock, and Find's keys, which document.c asks for. */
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

/* Opens the document anew. */
static void
open_document(
	struct pv_document *document,
	const char *path)
{
	int error;

	memset(document, 0, sizeof(*document));
	error = support_open(document, path);
	if (error != 0) {
		printf("FAIL open %s: %d\n", path, error);
		exit(1);
	}
}

/* Gives the first page's raster at a scale of 1, waiting for the drawing. */
static int
raster_of(
	struct pv_document *document,
	const struct pv_page **page)
{
	int error;

	error = pv_document_raster(document, 0U, 1.0, 0, page);
	if (error == EAGAIN) {
		support_settle(document);
		error = pv_document_raster(document, 0U, 1.0, 0, page);
	}
	return error;
}

/* Checks a raster's size, its page's size and the colour at two places. */
static void
expect_raster(
	struct pv_document *document,
	int width,
	int height,
	int red_x,
	int red_y,
	int white_x,
	int white_y)
{
	const struct pv_page *page;
	uint32_t red;
	uint32_t white;
	int error;

	error = raster_of(document, &page);
	CHECK(error == 0 && page->raster != NULL, "raster %d", error);
	if (error != 0 || page->raster == NULL)
		return;
	CHECK(page->raster_width == width && page->raster_height == height, "raster %dx%d want %dx%d",
	      page->raster_width, page->raster_height, width, height);
	CHECK(page->width == (double)width && page->height == (double)height, "page %.0fx%.0f", page->width, page->height);
	CHECK(document->widest == (double)width && document->tallest == (double)height, "widest %.0f tallest %.0f",
	      document->widest, document->tallest);
	if (page->raster_width != width || page->raster_height != height)
		return;
	red = page->raster[red_y * page->raster_width + red_x];
	white = page->raster[white_y * page->raster_width + white_x];
	CHECK(red == RED, "red at %d,%d: %08x", red_x, red_y, red);
	CHECK(white == WHITE, "white at %d,%d: %08x", white_x, white_y, white);
}

/* The rasters and sizes at each turn, and four turns back to the start. */
static void
test_rasters(
	const char *path)
{
	struct pv_document document;
	const struct pv_page *page;
	uint32_t *first;
	double x;
	double y;
	int turn;
	int error;

	open_document(&document, path);
	expect_raster(&document, 200, 100, 5, 5, 195, 5);
	pv_document_turn(&document, 1U);
	expect_raster(&document, 100, 200, 95, 5, 5, 5);
	x = 99.0;
	y = 1.0;
	pv_document_unturn_point(&document, 0U, &x, &y);
	CHECK(fabs(x - 1.0) < 1e-9 && fabs(y - 1.0) < 1e-9, "unturned %.12f,%.12f", x, y);
	pv_document_turn(&document, 1U);
	expect_raster(&document, 200, 100, 195, 95, 5, 5);
	pv_document_close(&document);

	open_document(&document, path);
	pv_document_turn(&document, 3U);
	expect_raster(&document, 100, 200, 5, 195, 5, 5);
	pv_document_close(&document);

	/* Four turns give the very same pixels. */
	open_document(&document, path);
	error = raster_of(&document, &page);
	CHECK(error == 0 && page->raster != NULL, "raster %d", error);
	first = malloc(200U * 100U * 4U);
	if (first == NULL || error != 0 || page->raster == NULL)
		exit(1);
	memcpy(first, page->raster, 200U * 100U * 4U);
	for (turn = 0; turn < 4; turn++)
		pv_document_turn(&document, 1U);
	error = raster_of(&document, &page);
	CHECK(error == 0 && document.turns == 0U, "raster %d turns %u", error, document.turns);
	CHECK(page->raster != NULL && memcmp(first, page->raster, 200U * 100U * 4U) == 0, "four turns changed the pixels");
	free(first);
	pv_document_close(&document);
}

/* The thumbnail of a turned page is tall, the mark in its top right. */
static void
test_thumbnail(
	const char *path)
{
	struct pv_document document;
	const struct pv_page *page;
	uint32_t got;
	int error;

	open_document(&document, path);
	pv_document_turn(&document, 1U);
	pv_document_thumbnail(&document, 0U);
	support_settle(&document);
	page = &document.pages[0];
	error = page->error;
	CHECK(error == 0 && page->thumbnail != NULL, "thumbnail %d", error);
	if (error == 0 && page->thumbnail != NULL) {
		CHECK(page->thumbnail_height > page->thumbnail_width, "thumbnail %dx%d", page->thumbnail_width, page->thumbnail_height);
		got = page->thumbnail[3 * page->thumbnail_width + page->thumbnail_width - 3];
		CHECK(got == RED, "thumbnail's top right %08x", got);
	}
	pv_document_close(&document);
}

/* The words read before a turn and after it have the same corners. */
static void
test_words(
	const char *path)
{
	struct pv_document before;
	struct pv_document after;
	const struct pdf_page_text *first;
	const struct pdf_page_text *second;
	const double *a;
	const double *b;
	size_t index;
	unsigned corner;

	/* Read, then turned with the document. */
	open_document(&before, path);
	first = support_text(&before, 0U);
	CHECK(first != NULL, "no text");
	if (first == NULL)
		exit(1);
	pv_document_turn(&before, 1U);

	/* Turned, then read and turned as the page is shown. */
	open_document(&after, path);
	pv_document_turn(&after, 1U);
	second = support_text(&after, 0U);
	CHECK(second != NULL, "no text");
	if (second == NULL)
		exit(1);

	CHECK(first->count == 2U && second->count == 2U, "counts %lu %lu",
	      (unsigned long)first->count, (unsigned long)second->count);
	for (index = 0; index < second->count && index < first->count; index++) {
		a = first->characters[index].quad;
		b = second->characters[index].quad;
		for (corner = 0; corner < 8U; corner++)
			CHECK(fabs(a[corner] - b[corner]) < 1e-9, "character %lu corner %u: %f %f", (unsigned long)index, corner, a[corner], b[corner]);
		/* AB reads down the turned page. */
		CHECK(fabs(b[2] - b[0]) < 1e-9 && b[3] > b[1], "character %lu runs down: %f,%f to %f,%f", (unsigned long)index, b[0], b[1], b[2], b[3]);
	}
	pv_document_close(&before);
	pv_document_close(&after);
}

int
main(
	int argc,
	char **argv)
{
	if (argc != 2)
		return 2;
	test_rasters(argv[1]);
	test_thumbnail(argv[1]);
	test_words(argv[1]);
	printf("%u checks, %d failed\n", checks, failures);
	return failures == 0 ? 0 : 1;
}
