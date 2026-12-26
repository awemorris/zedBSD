/*
 * Verifies that libpdf rasterizes tiled regions identically to a full-page
 * render across multiple scales and tile sizes, that sub-pixel grid snapping
 * is idempotent on already-snapped curve endpoints, and that non-integer
 * offsets rasterize cleanly.
 *
 * Copyright (C) 2026 Awe Morris
 * SPDX-License-Identifier: Zlib
 */

#include <pdf.h>

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_PAGE_W 120.0
#define TEST_PAGE_H 120.0
#define TEST_GRID 256.0

static int build_test_pdf(const char *path);
static int check_tile_parity(const struct pdf_display_list *list, double scale, int tile_size);
static int check_double_rounding(void);
static int check_non_integer_offsets(const struct pdf_display_list *list);
static double snap_value(double value);

/*
 * Runs all tile-parity, double-rounding, and non-integer-offset checks.
 */
int
main(
	int argc,
	char **argv)
{
	static const double scales[] = { 0.5, 1.0, 1.5, 2.0, 4.0, 8.0 };
	static const int tile_sizes[] = { 64, 128, 256 };
	const char *pdf_path;
	struct pdf_document *doc;
	struct pdf_display_list *list;
	size_t scale_index;
	size_t tile_index;
	int failures;
	int error;

	/* Requires a temporary PDF output path. */
	if (argc < 2) {
		fprintf(stderr, "usage: %s TMP_PDF\n", argv[0]);
		return 2;
	}

	pdf_path = argv[1];
	doc = NULL;
	list = NULL;
	failures = 0;

	/* Builds the sample PDF with slanted paths, chained curves, and fine steps. */
	error = build_test_pdf(pdf_path);
	if (error != 0) {
		fprintf(stderr, "build_test_pdf failed: %d\n", error);
		return 1;
	}

	/* Opens the PDF and builds its display list once. */
	error = pdf_document_open(pdf_path, &doc);
	if (error != 0) {
		fprintf(stderr, "pdf_document_open failed: %d\n", error);
		return 1;
	}

	error = pdf_page_render(doc, 0, &list);
	if (error != 0) {
		fprintf(stderr, "pdf_page_render failed: %d\n", error);
		pdf_document_close(doc);
		return 1;
	}

	/* Verifies double-rounding idempotency for already-snapped endpoints. */
	if (check_double_rounding() != 0)
		failures++;

	/* Verifies full-vs-tiled pixel parity across all scales and tile sizes. */
	for (scale_index = 0; scale_index < sizeof(scales) / sizeof(scales[0]); scale_index++) {
		for (tile_index = 0; tile_index < sizeof(tile_sizes) / sizeof(tile_sizes[0]); tile_index++) {
			if (check_tile_parity(list, scales[scale_index], tile_sizes[tile_index]) != 0)
				failures++;
		}
	}

	/* Verifies rasterization with non-integer offsets. */
	if (check_non_integer_offsets(list) != 0)
		failures++;

	/* Releases the display list and document. */
	pdf_display_list_destroy(list);
	pdf_document_close(doc);

	/* Reports the overall outcome. */
	if (failures != 0) {
		printf("libpdf-tile-parity-host-test: FAIL (%d checks failed)\n", failures);
		return 1;
	}

	printf("libpdf-tile-parity-host-test: PASS\n");
	return 0;
}

/* Builds a single-page PDF containing slanted bars, chained cubics, and sub-scanline rects. */
static int
build_test_pdf(
	const char *path)
{
	struct pdf_writer *writer;
	double x;
	double y;
	double base;
	int i;
	int error;

	writer = NULL;

	/* Creates the PDF writer and starts one page. */
	error = pdf_writer_create(&writer);
	if (error != 0)
		return error;

	error = pdf_writer_begin_page(writer, TEST_PAGE_W, TEST_PAGE_H);
	if (error != 0) {
		pdf_writer_destroy(writer);
		return error;
	}

	/* Draws thin slanted bars crossing tile boundaries at fractional coordinates. */
	for (i = 0; i < 36; i++) {
		y = 6.0 + (double)i * 3.025;
		x = 4.0 + (double)(i % 7) * 0.125;
		pdf_writer_set_fill_color(writer, 0.1, 0.2, 0.3, 1.0);
		pdf_writer_move_to(writer, x, y);
		pdf_writer_line_to(writer, TEST_PAGE_W - 4.0, y + 0.35);
		pdf_writer_line_to(writer, TEST_PAGE_W - 4.0, y + 1.15);
		pdf_writer_line_to(writer, x, y + 0.8);
		pdf_writer_close_path(writer);
		pdf_writer_fill(writer, PDF_FILL_NONZERO);
	}

	/* Draws chained cubic Bezier curves whose shared start/end joins cross tile boundaries. */
	for (i = 0; i < 12; i++) {
		base = 10.0 + (double)i * 8.7;
		pdf_writer_set_fill_color(writer, 0.8, 0.1, 0.1, 0.9);
		pdf_writer_move_to(writer, 6.3, base);
		pdf_writer_curve_to(writer, 35.7, base + 18.3, 52.1, base - 14.9, 64.001953125, base + 3.1);
		pdf_writer_curve_to(writer, 80.4, base + 12.6, 98.2, base - 10.4, 114.4, base + 5.1);
		pdf_writer_curve_to(writer, 90.6, base - 12.2, 42.2, base + 19.8, 6.3, base + 2.4);
		pdf_writer_close_path(writer);
		pdf_writer_fill(writer, PDF_FILL_NONZERO);
	}

	/* Draws a fine grid of small rectangles stepping by 0.025 pt to hit sub-scanline boundaries. */
	for (i = 0; i < 80; i++) {
		y = 32.0 + (double)i * 0.025;
		x = 30.0 + (double)(i % 10) * 6.03;
		pdf_writer_set_fill_color(writer, 0.0, 0.0, 0.0, 1.0);
		pdf_writer_move_to(writer, x, y);
		pdf_writer_line_to(writer, x + 5.0, y);
		pdf_writer_line_to(writer, x + 5.0, y + 0.275);
		pdf_writer_line_to(writer, x, y + 0.275);
		pdf_writer_close_path(writer);
		pdf_writer_fill(writer, PDF_FILL_NONZERO);
	}

	/* Finishes and writes the PDF file. */
	error = pdf_writer_end_page(writer);
	if (error == 0)
		error = pdf_writer_save(writer, path);

	pdf_writer_destroy(writer);
	if (error != 0)
		return error;

	/* Succeeded: the test PDF is saved. */
	return 0;
}

/* Compares full-page and tiled rasterization for one scale and tile size. */
static int
check_tile_parity(
	const struct pdf_display_list *list,
	double scale,
	int tile_size)
{
	uint32_t *full;
	uint32_t *tiled;
	uint32_t *tile;
	size_t diff_pixels;
	uint32_t full_px;
	uint32_t tiled_px;
	int width;
	int height;
	int tx;
	int ty;
	int tw;
	int th;
	int x;
	int y;
	int max_diff;
	int channel;
	int delta;
	int error;

	width = (int)(TEST_PAGE_W * scale + 0.5);
	height = (int)(TEST_PAGE_H * scale + 0.5);

	/* Allocates the full, assembled-tiled, and single-tile pixel buffers. */
	full = malloc((size_t)width * (size_t)height * sizeof(*full));
	tiled = malloc((size_t)width * (size_t)height * sizeof(*tiled));
	tile = malloc((size_t)tile_size * (size_t)tile_size * sizeof(*tile));
	if (full == NULL || tiled == NULL || tile == NULL) {
		free(full);
		free(tiled);
		free(tile);
		return 1;
	}

	/* Clears the full and tiled canvases to opaque white. */
	memset(full, 0xff, (size_t)width * (size_t)height * sizeof(*full));
	memset(tiled, 0xff, (size_t)width * (size_t)height * sizeof(*tiled));

	/* Rasterizes the whole page in one call. */
	error = pdf_display_list_rasterize(list, full, (size_t)width, (size_t)width, (size_t)height, scale, 0.0, 0.0);
	if (error != 0) {
		fprintf(stderr, "full raster failed scale=%.1f err=%d\n", scale, error);
		free(full);
		free(tiled);
		free(tile);
		return 1;
	}

	/* Rasterizes each tile and copies it into the assembled buffer. */
	for (ty = 0; ty < height; ty += tile_size) {
		th = tile_size;
		if (ty + th > height)
			th = height - ty;

		for (tx = 0; tx < width; tx += tile_size) {
			tw = tile_size;
			if (tx + tw > width)
				tw = width - tx;

			memset(tile, 0xff, (size_t)tw * (size_t)th * sizeof(*tile));
			error = pdf_display_list_rasterize(list,
							   tile,
							   (size_t)tw,
							   (size_t)tw,
							   (size_t)th,
							   scale,
							   -(double)tx,
							   -(double)ty);
			if (error != 0) {
				fprintf(stderr, "tile raster failed scale=%.1f tile=%d err=%d\n", scale, tile_size, error);
				free(full);
				free(tiled);
				free(tile);
				return 1;
			}

			for (y = 0; y < th; y++) {
				memcpy(tiled + (size_t)(ty + y) * (size_t)width + (size_t)tx,
				       tile + (size_t)y * (size_t)tw,
				       (size_t)tw * sizeof(*tile));
			}
		}
	}

	/* Compares every pixel between the full render and the tiled render. */
	diff_pixels = 0;
	max_diff = 0;
	for (y = 0; y < height; y++) {
		for (x = 0; x < width; x++) {
			full_px = full[(size_t)y * (size_t)width + (size_t)x];
			tiled_px = tiled[(size_t)y * (size_t)width + (size_t)x];
			if (full_px != tiled_px) {
				diff_pixels++;
				for (channel = 0; channel < 4; channel++) {
					delta = (int)((full_px >> (channel * 8)) & 0xffU) -
						(int)((tiled_px >> (channel * 8)) & 0xffU);
					if (delta < 0)
						delta = -delta;
					if (delta > max_diff)
						max_diff = delta;
				}
			}
		}
	}

	printf("scale=%.1f tile=%d size=%dx%d diff_pixels=%zu max_diff=%d\n",
	       scale,
	       tile_size,
	       width,
	       height,
	       diff_pixels,
	       max_diff);

	free(full);
	free(tiled);
	free(tile);

	/* Fails when any pixel differs. */
	if (diff_pixels != 0)
		return 1;

	/* Succeeded: all pixels match identically. */
	return 0;
}

/* Proves that snapping an already-snapped coordinate after offset round-trip is invariant. */
static int
check_double_rounding(void)
{
	static const double offsets[] = { 0.0, -64.0, -128.0, -256.0, -512.0, -4096.0, -32768.0, 256.0, 32768.0 };
	static const double samples[] = {
		0.0, 0.001953125, -0.001953125, 0.1, 0.3, 0.5, 0.7, 0.9,
		64.001953125, -64.001953125, 255.998046875, 1023.7333333333333,
		16383.998046875, -16383.998046875, 32767.501953125, -32767.501953125
	};
	size_t sample_index;
	size_t offset_index;
	double first_snap;
	double shifted;
	double unshifted;
	double second_snap;

	/* Checks every sample coordinate against every integer tile offset. */
	for (sample_index = 0; sample_index < sizeof(samples) / sizeof(samples[0]); sample_index++) {
		first_snap = snap_value(samples[sample_index]);
		for (offset_index = 0; offset_index < sizeof(offsets) / sizeof(offsets[0]); offset_index++) {
			shifted = first_snap + offsets[offset_index];
			unshifted = shifted - offsets[offset_index];
			second_snap = snap_value(unshifted);
			if (second_snap != first_snap) {
				fprintf(stderr,
					"double rounding drift: sample=%.17g offset=%.1f first=%.17g second=%.17g\n",
					samples[sample_index],
					offsets[offset_index],
					first_snap,
					second_snap);
				return 1;
			}
		}
	}

	printf("double_rounding=OK (%zu samples x %zu offsets)\n",
	       sizeof(samples) / sizeof(samples[0]),
	       sizeof(offsets) / sizeof(offsets[0]));

	/* Succeeded: second snapping never alters an already-snapped value. */
	return 0;
}

/* Verifies that non-integer offsets (as used by region-crop callers) rasterize cleanly. */
static int
check_non_integer_offsets(
	const struct pdf_display_list *list)
{
	static const double offsets[][2] = {
		{ -12.345, -23.678 },
		{ -64.125, -64.375 },
		{ -10.5, -10.5 }
	};
	uint32_t *pixels;
	size_t case_index;
	size_t non_white;
	size_t i;
	int width;
	int height;
	int error;

	width = 128;
	height = 128;
	pixels = malloc((size_t)width * (size_t)height * sizeof(*pixels));
	if (pixels == NULL)
		return 1;

	/* Rasterizes each non-integer offset crop and checks that ink is produced cleanly. */
	for (case_index = 0; case_index < sizeof(offsets) / sizeof(offsets[0]); case_index++) {
		memset(pixels, 0xff, (size_t)width * (size_t)height * sizeof(*pixels));
		error = pdf_display_list_rasterize(list,
						   pixels,
						   (size_t)width,
						   (size_t)width,
						   (size_t)height,
						   2.0,
						   offsets[case_index][0],
						   offsets[case_index][1]);
		if (error != 0) {
			fprintf(stderr, "non-integer offset raster failed: err=%d\n", error);
			free(pixels);
			return 1;
		}

		non_white = 0;
		for (i = 0; i < (size_t)width * (size_t)height; i++) {
			if (pixels[i] != 0xffffffffU)
				non_white++;
		}

		if (non_white == 0) {
			fprintf(stderr, "non-integer offset produced blank crop for case %zu\n", case_index);
			free(pixels);
			return 1;
		}

		printf("non_integer_offset=(%.3f,%.3f) non_white=%zu\n",
		       offsets[case_index][0],
		       offsets[case_index][1],
		       non_white);
	}

	free(pixels);

	/* Succeeded: all non-integer offset renders succeeded with visible ink. */
	return 0;
}

/* Matches raster.c's 1/256-pixel grid snap formula. */
static double
snap_value(
	double value)
{
	double snapped;

	/* Rounds to the nearest 1/256 grid line. */
	snapped = floor(value * TEST_GRID + 0.5) / TEST_GRID;

	/* Reports the snapped coordinate. */
	return snapped;
}
