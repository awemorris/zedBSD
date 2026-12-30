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

#include "viewer.h"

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
	error = pv_document_open(document, path, NULL);
	if (error != 0) {
		printf("FAIL open %s: %d\n", path, error);
		exit(1);
	}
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

	error = pv_document_raster(document, 0U, 1.0, &page);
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
	error = pv_document_raster(&document, 0U, 1.0, &page);
	CHECK(error == 0 && page->raster != NULL, "raster %d", error);
	first = malloc(200U * 100U * 4U);
	if (first == NULL || error != 0 || page->raster == NULL)
		exit(1);
	memcpy(first, page->raster, 200U * 100U * 4U);
	for (turn = 0; turn < 4; turn++)
		pv_document_turn(&document, 1U);
	error = pv_document_raster(&document, 0U, 1.0, &page);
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
	error = pv_document_thumbnail(&document, 0U, &page);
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
	struct pdf_page_text *text;
	const double *a;
	const double *b;
	size_t index;
	unsigned corner;
	int error;

	/* Read, then turned with the document. */
	open_document(&before, path);
	error = pdf_page_text_open(before.document, 0U, &before.pages[0].text);
	CHECK(error == 0, "text %d", error);
	if (error != 0)
		exit(1);
	before.pages[0].text_read = 1;
	pv_document_turn(&before, 1U);

	/* Turned, then read and turned as the page is shown. */
	open_document(&after, path);
	pv_document_turn(&after, 1U);
	text = NULL;
	error = pdf_page_text_open(after.document, 0U, &text);
	CHECK(error == 0, "text %d", error);
	if (error != 0)
		exit(1);
	pv_document_turn_text(&after, 0U, text);
	after.pages[0].text = text;
	after.pages[0].text_read = 1;

	CHECK(before.pages[0].text->count == 2U && text->count == 2U, "counts %lu %lu",
	      (unsigned long)before.pages[0].text->count, (unsigned long)text->count);
	for (index = 0; index < text->count && index < before.pages[0].text->count; index++) {
		a = before.pages[0].text->characters[index].quad;
		b = text->characters[index].quad;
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
