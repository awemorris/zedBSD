/*
 * Draws the first page of a PDF with libpdf at one pixel a point and checks
 * pixels of it.  Run by tests/libpdf-page-host-test.sh, which writes the
 * documents:
 *
 *   test FILE FLAGS X,Y,RRGGBB...
 *
 * FLAGS is the list's PDF_DISPLAY_* flags; a channel may be off by one level.
 *
 * Copyright (C) 2026 Awe Morris
 * SPDX-License-Identifier: Zlib
 */

#include <pdf.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int check_pixel(const char *name, const char *expected, const uint32_t *pixels, size_t width, size_t height);

/*
 * Draws the page and checks each pixel the arguments name.
 */
int
main(
	int argc,
	char **argv)
{
	struct pdf_document *document;
	struct pdf_display_list *list;
	uint32_t *pixels;
	size_t width;
	size_t height;
	int failures;
	int index;
	int error;

	/* Requires the document and the flags. */
	if (argc < 3) {
		fprintf(stderr, "usage: %s FILE FLAGS X,Y,RRGGBB...\n", argv[0]);
		return 2;
	}

	/* Draws the page into a list. */
	error = pdf_document_open(argv[1], &document);
	if (error != 0) {
		fprintf(stderr, "%s: open: %d\n", argv[1], error);
		return 1;
	}
	error = pdf_page_render(document, 0, &list);
	if (error != 0) {
		fprintf(stderr, "%s: render: %d\n", argv[1], error);
		pdf_document_close(document);
		return 1;
	}

	/* Draws the list on white. */
	width = (size_t)list->width;
	height = (size_t)list->height;
	pixels = malloc(width * height * sizeof(*pixels));
	if (pixels == NULL)
		abort();
	memset(pixels, 0xff, width * height * sizeof(*pixels));
	error = pdf_display_list_rasterize(list, pixels, width, width, height, 1.0, 0.0, 0.0);
	failures = 0;
	if (error != 0) {
		fprintf(stderr, "%s: rasterize: %d\n", argv[1], error);
		failures++;
	}

	/* Checks the flags, then each pixel. */
	if (list->flags != (unsigned)atoi(argv[2])) {
		fprintf(stderr, "%s: flags %u, not %s\n", argv[1], list->flags, argv[2]);
		failures++;
	}
	for (index = 3; index < argc; index++)
		failures += check_pixel(argv[1], argv[index], pixels, width, height);

	/* Everything goes. */
	free(pixels);
	pdf_display_list_destroy(list);
	pdf_document_close(document);
	if (failures != 0)
		return 1;
	return 0;
}

/* Checks one pixel against X,Y,RRGGBB; 1 when it differs. */
static int
check_pixel(
	const char *name,
	const char *expected,
	const uint32_t *pixels,
	size_t width,
	size_t height)
{
	unsigned x;
	unsigned y;
	unsigned color;
	unsigned pixel;
	int shift;
	int difference;
	int fields;

	/* Reads the place and the colour. */
	fields = sscanf(expected, "%u,%u,%x", &x, &y, &color);
	if (fields != 3 || x >= width || y >= height) {
		fprintf(stderr, "%s: bad check %s\n", name, expected);
		return 1;
	}

	/* Compares each channel. */
	pixel = pixels[(size_t)y * width + x] & 0xffffffU;
	for (shift = 0; shift < 24; shift += 8) {
		difference = (int)((pixel >> shift) & 0xffU) - (int)((color >> shift) & 0xffU);
		if (difference < -1 || difference > 1) {
			fprintf(stderr, "%s: (%u, %u) is %06x, not %06x\n", name, x, y, pixel, color);
			return 1;
		}
	}

	/* The pixel is the expected one. */
	return 0;
}
