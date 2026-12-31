/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * StratoHAL
 * Font and stroke unit/integration tests
 */

/*-
 * SPDX-License-Identifier: Zlib
 *
 * Copyright (C) 2026 Awe Morris
 *
 * This software is provided 'as-is', without any express or implied
 * warranty. In no event will the authors be held liable for any damages
 * arising from the use of this software.
 *
 * Permission is granted to anyone to use this software for any purpose,
 * including commercial applications, and to alter it and redistribute it
 * freely, subject to the following restrictions:
 *
 * 1. The origin of this software must not be misrepresented; you must not
 *      claim that you wrote the original software. If you use this software
 *      in a product, an acknowledgment in the product documentation would be
 *      appreciated but is not required.
 * 2. Altered source versions must be plainly marked as such, and must not
 *      misrepresented as being the original software.
 * 3. This notice may not be removed or altered from any source distribution.
 */

#include <strato/strato.h>
#include <truetype/truetype.h>
#include <zlib/zlib.h>

#include "fontstroke.h"

#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI	3.14159265358979323846
#endif

static int notify_count;
static int error_log_count;

bool hal_init_glyph(void);
void hal_cleanup_glyph(void);

bool
hal_log_error(
	const char *s,
	...)
{
	va_list ap;

	UNUSED_PARAMETER(s);
	va_start(ap, s);
	va_end(ap);
	error_log_count++;
	return true;
}

bool
hal_log_out_of_memory(void)
{
	error_log_count++;
	return true;
}

void
hal_notify_image_update(
	struct hal_image *img)
{
	UNUSED_PARAMETER(img);
	notify_count++;
}

static void
put_be32(
	uint8_t *dst,
	uint32_t v)
{
	dst[0] = (uint8_t)((v >> 24) & 0xffU);
	dst[1] = (uint8_t)((v >> 16) & 0xffU);
	dst[2] = (uint8_t)((v >> 8) & 0xffU);
	dst[3] = (uint8_t)(v & 0xffU);
}

static int
write_chunk(
	FILE *fp,
	const char tag[4],
	const uint8_t *data,
	size_t len)
{
	uint8_t hdr[8];
	uint8_t crc_buf[4];
	uLong crc;

	put_be32(hdr, (uint32_t)len);
	memcpy(hdr + 4, tag, 4U);
	if (fwrite(hdr, 1U, 8U, fp) != 8U)
		return -1;
	if (len > 0U && fwrite(data, 1U, len, fp) != len)
		return -1;

	crc = crc32(0UL, (const Bytef *)tag, 4U);
	if (len > 0U)
		crc = crc32(crc, (const Bytef *)data, (uInt)len);
	put_be32(crc_buf, (uint32_t)crc);
	if (fwrite(crc_buf, 1U, 4U, fp) != 4U)
		return -1;
	return 0;
}

static int
write_png_image(
	const char *path,
	const struct hal_image *img)
{
	static const uint8_t sig[8] = {
		137U, 80U, 78U, 71U, 13U, 10U, 26U, 10U
	};
	uint8_t ihdr[13];
	uint8_t *raw;
	uint8_t *comp;
	uLongf comp_len;
	size_t row_bytes;
	size_t raw_len;
	int y;
	int x;
	FILE *fp;
	int rc;

	row_bytes = 1U + (size_t)img->width * 4U;
	raw_len = row_bytes * (size_t)img->height;
	raw = malloc(raw_len);
	if (raw == NULL)
		return -1;

	for (y = 0; y < img->height; y++) {
		uint8_t *row;

		row = raw + (size_t)y * row_bytes;
		row[0] = 0U;
		for (x = 0; x < img->width; x++) {
			hal_pixel_t p;

			p = img->pixels[(size_t)y * (size_t)img->width + (size_t)x];
			row[1 + x * 4 + 0] = (uint8_t)hal_get_pixel_r(p);
			row[1 + x * 4 + 1] = (uint8_t)hal_get_pixel_g(p);
			row[1 + x * 4 + 2] = (uint8_t)hal_get_pixel_b(p);
			row[1 + x * 4 + 3] = (uint8_t)hal_get_pixel_a(p);
		}
	}

	comp_len = (uLongf)(raw_len + raw_len / 100U + 64U);
	comp = malloc((size_t)comp_len);
	if (comp == NULL) {
		free(raw);
		return -1;
	}

	if (compress2(comp, &comp_len, raw, (uLong)raw_len, 6) != Z_OK) {
		free(comp);
		free(raw);
		return -1;
	}
	free(raw);

	fp = fopen(path, "wb");
	if (fp == NULL) {
		free(comp);
		return -1;
	}

	rc = 0;
	if (fwrite(sig, 1U, 8U, fp) != 8U)
		rc = -1;
	put_be32(ihdr, (uint32_t)img->width);
	put_be32(ihdr + 4, (uint32_t)img->height);
	ihdr[8] = 8U;
	ihdr[9] = 6U;
	ihdr[10] = 0U;
	ihdr[11] = 0U;
	ihdr[12] = 0U;
	if (rc == 0)
		rc = write_chunk(fp, "IHDR", ihdr, 13U);
	if (rc == 0)
		rc = write_chunk(fp, "IDAT", comp, (size_t)comp_len);
	if (rc == 0)
		rc = write_chunk(fp, "IEND", NULL, 0U);

	fclose(fp);
	free(comp);
	return rc;
}

static uint8_t *
read_entire_file(
	const char *path,
	size_t *out_len)
{
	FILE *fp;
	long fsize;
	uint8_t *buf;
	size_t nread;

	fp = fopen(path, "rb");
	if (fp == NULL)
		return NULL;
	if (fseek(fp, 0L, SEEK_END) != 0) {
		fclose(fp);
		return NULL;
	}
	fsize = ftell(fp);
	if (fsize <= 0L) {
		fclose(fp);
		return NULL;
	}
	if (fseek(fp, 0L, SEEK_SET) != 0) {
		fclose(fp);
		return NULL;
	}
	buf = malloc((size_t)fsize);
	if (buf == NULL) {
		fclose(fp);
		return NULL;
	}
	nread = fread(buf, 1U, (size_t)fsize, fp);
	fclose(fp);
	if (nread != (size_t)fsize) {
		free(buf);
		return NULL;
	}
	*out_len = (size_t)fsize;
	return buf;
}

static uint8_t
clamp_coverage_byte(
	float radius,
	float d)
{
	float a;

	a = radius - d + 0.5f;
	if (a < 0.0f)
		a = 0.0f;
	if (a > 1.0f)
		a = 1.0f;
	return (uint8_t)(a * 255.0f + 0.5f);
}

static int
test_circle_and_square_stroke(void)
{
	struct truetype_outline_point circle_pts[256];
	unsigned circle_end;
	struct truetype_glyph_outline outline;
	struct truetype_glyph box;
	unsigned char *bitmap;
	size_t bsize;
	unsigned row;
	unsigned col;
	float r_circle;
	float stroke_radius;
	int err;
	int max_diff;
	struct truetype_outline_point square_pts[4];
	unsigned square_end;
	float half_sq;

	/* Circle approximation (256-gon) vs analytical circle distance. */
	r_circle = 10.0f;
	stroke_radius = 2.5f;
	for (col = 0U; col < 256U; col++) {
		double ang;

		ang = (2.0 * M_PI * (double)col) / 256.0;
		circle_pts[col].x = (float)(r_circle * cos(ang));
		circle_pts[col].y = (float)(r_circle * sin(ang));
		circle_pts[col].on_curve = 1U;
	}
	circle_end = 255U;
	memset(&outline, 0, sizeof(outline));
	outline.points = circle_pts;
	outline.point_count = 256U;
	outline.point_capacity = 256U;
	outline.contour_ends = &circle_end;
	outline.contour_count = 1U;
	outline.contour_capacity = 1U;
	outline.advance = 24;

	err = strato_font_stroke_outline(&outline, 1.0f, stroke_radius,
					 NULL, NULL, 0U, &box, NULL, 0U, 0U);
	if (err != 0 || box.width == 0U || box.height == 0U) {
		fprintf(stderr, "FAIL: circle box query err=%d\n", err);
		return 1;
	}
	bsize = (size_t)box.width * (size_t)box.height;
	bitmap = malloc(bsize);
	if (bitmap == NULL)
		return 1;
	err = strato_font_stroke_outline(&outline, 1.0f, stroke_radius,
					 NULL, NULL, 0U, &box, bitmap,
					 (size_t)box.width, bsize);
	if (err != 0) {
		fprintf(stderr, "FAIL: circle stroke render err=%d\n", err);
		free(bitmap);
		return 1;
	}

	max_diff = 0;
	for (row = 0U; row < box.height; row++) {
		for (col = 0U; col < box.width; col++) {
			float px;
			float py;
			float d;
			uint8_t expected;
			uint8_t actual;
			int diff;

			px = (float)box.left + (float)col + 0.5f;
			py = (float)box.top - ((float)row + 0.5f);
			d = fabsf(sqrtf(px * px + py * py) - r_circle);
			expected = clamp_coverage_byte(stroke_radius, d);
			actual = bitmap[(size_t)row * (size_t)box.width + (size_t)col];
			diff = (int)actual - (int)expected;
			if (diff < 0)
				diff = -diff;
			if (diff > max_diff)
				max_diff = diff;
		}
	}
	free(bitmap);
	if (max_diff > 1) {
		fprintf(stderr, "FAIL: circle coverage max_diff=%d > 1\n", max_diff);
		return 1;
	}

	/* Square [-10, 10] x [-10, 10] vs analytical square distance. */
	half_sq = 10.0f;
	stroke_radius = 2.0f;
	square_pts[0].x = -half_sq; square_pts[0].y = -half_sq; square_pts[0].on_curve = 1U;
	square_pts[1].x = half_sq;  square_pts[1].y = -half_sq; square_pts[1].on_curve = 1U;
	square_pts[2].x = half_sq;  square_pts[2].y = half_sq;  square_pts[2].on_curve = 1U;
	square_pts[3].x = -half_sq; square_pts[3].y = half_sq;  square_pts[3].on_curve = 1U;
	square_end = 3U;
	memset(&outline, 0, sizeof(outline));
	outline.points = square_pts;
	outline.point_count = 4U;
	outline.point_capacity = 4U;
	outline.contour_ends = &square_end;
	outline.contour_count = 1U;
	outline.contour_capacity = 1U;
	outline.advance = 24;

	err = strato_font_stroke_outline(&outline, 1.0f, stroke_radius,
					 NULL, NULL, 0U, &box, NULL, 0U, 0U);
	if (err != 0) {
		fprintf(stderr, "FAIL: square box query err=%d\n", err);
		return 1;
	}
	bsize = (size_t)box.width * (size_t)box.height;
	bitmap = malloc(bsize);
	if (bitmap == NULL)
		return 1;
	err = strato_font_stroke_outline(&outline, 1.0f, stroke_radius,
					 NULL, NULL, 0U, &box, bitmap,
					 (size_t)box.width, bsize);
	if (err != 0) {
		fprintf(stderr, "FAIL: square stroke render err=%d\n", err);
		free(bitmap);
		return 1;
	}

	max_diff = 0;
	for (row = 0U; row < box.height; row++) {
		for (col = 0U; col < box.width; col++) {
			float px;
			float py;
			float ax;
			float ay;
			float d;
			uint8_t expected;
			uint8_t actual;
			int diff;

			px = (float)box.left + (float)col + 0.5f;
			py = (float)box.top - ((float)row + 0.5f);
			ax = fabsf(px);
			ay = fabsf(py);
			if (ax > half_sq && ay > half_sq) {
				float dx = ax - half_sq;
				float dy = ay - half_sq;
				d = sqrtf(dx * dx + dy * dy);
			} else if (ax > half_sq) {
				d = ax - half_sq;
			} else if (ay > half_sq) {
				d = ay - half_sq;
			} else {
				float dx = half_sq - ax;
				float dy = half_sq - ay;
				d = dx < dy ? dx : dy;
			}
			expected = clamp_coverage_byte(stroke_radius, d);
			actual = bitmap[(size_t)row * (size_t)box.width + (size_t)col];
			diff = (int)actual - (int)expected;
			if (diff < 0)
				diff = -diff;
			if (diff > max_diff)
				max_diff = diff;
		}
	}
	free(bitmap);
	if (max_diff > 1) {
		fprintf(stderr, "FAIL: square coverage max_diff=%d > 1\n", max_diff);
		return 1;
	}

	/* Guard checks: >4096 px box, bad stride/size, negative radius. */
	square_pts[1].x = 5000.0f;
	err = strato_font_stroke_outline(&outline, 1.0f, 1.0f, NULL, NULL, 0U,
					 &box, NULL, 0U, 0U);
	if (err != EINVAL) {
		fprintf(stderr, "FAIL: expected EINVAL for >4096px, got %d\n", err);
		return 1;
	}
	square_pts[1].x = half_sq;
	err = strato_font_stroke_outline(&outline, 1.0f, -1.0f, NULL, NULL, 0U,
					 &box, NULL, 0U, 0U);
	if (err != EINVAL) {
		fprintf(stderr, "FAIL: expected EINVAL for negative radius, got %d\n", err);
		return 1;
	}
	err = strato_font_stroke_outline(&outline, 1.0f, 2.0f, NULL, NULL, 0U,
					 &box, (unsigned char *)&err, 1U, 1U);
	if (err != EINVAL) {
		fprintf(stderr, "FAIL: expected EINVAL for tiny buffer, got %d\n", err);
		return 1;
	}

	printf("PASS: circle & square stroke formula + guard checks\n");
	return 0;
}

static struct hal_image *
alloc_image(
	int width,
	int height,
	hal_pixel_t bg)
{
	struct hal_image *img;
	int i;

	img = calloc(1U, sizeof(*img));
	if (img == NULL)
		return NULL;
	img->width = width;
	img->height = height;
	img->pixels = malloc((size_t)width * (size_t)height * sizeof(hal_pixel_t));
	if (img->pixels == NULL) {
		free(img);
		return NULL;
	}
	for (i = 0; i < width * height; i++)
		img->pixels[i] = bg;
	return img;
}

static void
free_image(
	struct hal_image *img)
{
	if (img != NULL) {
		free(img->pixels);
		free(img);
	}
}

static int
count_non_bg_pixels(
	const struct hal_image *img,
	hal_pixel_t bg)
{
	int count;
	int i;

	count = 0;
	for (i = 0; i < img->width * img->height; i++) {
		if (img->pixels[i] != bg)
			count++;
	}
	return count;
}

static int
draw_line_text(
	struct hal_image *img,
	int slot,
	int font_size,
	int outline_size,
	int x,
	int y,
	hal_pixel_t color,
	hal_pixel_t outline_color,
	const char *text,
	bool is_dim,
	int *out_end_x,
	int *out_max_h)
{
	const char *p;
	int pen_x;
	int max_h;

	pen_x = x;
	max_h = 0;
	p = text;
	while (*p != '\0') {
		uint32_t cp;
		int mblen;
		int cw;
		int ch;

		mblen = hal_utf8_to_utf32(p, &cp);
		if (mblen <= 0)
			return -1;
		cw = 0;
		ch = 0;
		if (!hal_draw_glyph(img, slot, font_size, font_size,
				    outline_size, pen_x, y,
				    color, outline_color, cp,
				    &cw, &ch, is_dim))
			return -1;
		pen_x += cw;
		if (ch > max_h)
			max_h = ch;
		p += mblen;
	}
	if (out_end_x != NULL)
		*out_end_x = pen_x;
	if (out_max_h != NULL)
		*out_max_h = max_h;
	return 0;
}

static int
test_vl_gothic_and_samples(
	const uint8_t *font_data,
	size_t font_len,
	const char *out_dir)
{
	static const int sizes[4] = { 16, 24, 32, 48 };
	static const int outlines[3] = { 0, 2, 4 };
	static const char *line_jp = "日本語の台詞と選択肢・設定画面テスト";
	static const char *line_en = "Playfield & Suika3 ABCdefg 012345!";
	struct truetype_face *check_face;
	int missing;
	const char *p;
	int si;
	int oi;
	char png_path[512];
	hal_pixel_t bg;
	hal_pixel_t fg;
	hal_pixel_t ol;

	/* Verify zero missing glyphs in VL-Gothic for test strings. */
	if (truetype_open(font_data, font_len, 0U, &check_face) != 0) {
		fprintf(stderr, "FAIL: truetype_open on VL-Gothic failed\n");
		return 1;
	}
	missing = 0;
	for (si = 0; si < 2; si++) {
		p = (si == 0) ? line_jp : line_en;
		while (*p != '\0') {
			uint32_t cp;
			int mblen;

			mblen = hal_utf8_to_utf32(p, &cp);
			if (mblen <= 0) {
				truetype_close(check_face);
				return 1;
			}
			if (truetype_glyph_index(check_face, cp) == 0U)
				missing++;
			p += mblen;
		}
	}
	truetype_close(check_face);
	if (missing != 0) {
		fprintf(stderr, "FAIL: VL-Gothic missing glyphs=%d\n", missing);
		return 1;
	}

	bg = hal_make_pixel(255U, 24U, 28U, 42U);
	fg = hal_make_pixel(255U, 245U, 248U, 255U);
	ol = hal_make_pixel(255U, 10U, 12U, 20U);

	for (si = 0; si < 4; si++) {
		int sz;
		int img_w;
		int img_h;
		struct hal_image *img;
		int y_cursor;

		sz = sizes[si];
		img_w = sz * 24 + 64;
		img_h = sz * 10 + 64;
		img = alloc_image(img_w, img_h, bg);
		if (img == NULL)
			return 1;

		y_cursor = 16;
		for (oi = 0; oi < 3; oi++) {
			int ol_sz;
			int end_x;
			int max_h;
			int str_w;
			int str_h;

			ol_sz = outlines[oi];
			str_w = 0;
			str_h = 0;
			hal_get_string_width_and_height(0, sz, line_jp, &str_w, &str_h);
			if (str_w <= 0 || str_h <= 0) {
				fprintf(stderr, "FAIL: string metrics zero for size=%d\n", sz);
				free_image(img);
				return 1;
			}
			if (draw_line_text(img, 0, sz, ol_sz, 16, y_cursor,
					   fg, ol, line_jp, false,
					   &end_x, &max_h) != 0) {
				fprintf(stderr, "FAIL: draw jp failed size=%d ol=%d\n", sz, ol_sz);
				free_image(img);
				return 1;
			}
			if (end_x - 16 != str_w || end_x + ol_sz >= img_w ||
			    y_cursor + max_h >= img_h) {
				fprintf(stderr, "FAIL: line out of bounds size=%d ol=%d end_x=%d max_h=%d\n",
					sz, ol_sz, end_x, max_h);
				free_image(img);
				return 1;
			}
			y_cursor += sz + ol_sz * 2 + 10;
		}

		if (draw_line_text(img, 0, sz, 2, 16, y_cursor,
				   fg, ol, line_en, false, NULL, NULL) != 0) {
			free_image(img);
			return 1;
		}

		if (snprintf(png_path, sizeof(png_path), "%s/sample-%d.png",
			     out_dir, sz) >= (int)sizeof(png_path)) {
			free_image(img);
			return 1;
		}
		if (write_png_image(png_path, img) != 0) {
			fprintf(stderr, "FAIL: write_png_image(%s) failed\n", png_path);
			free_image(img);
			return 1;
		}
		free_image(img);
	}

	printf("PASS: VL-Gothic 16/24/32/48px x outline 0/2/4 + 4 PNGs\n");
	return 0;
}

static int
test_clipping_and_edge_cases(void)
{
	struct hal_image *full_img;
	struct hal_image *clip_img;
	hal_pixel_t bg;
	hal_pixel_t fg;
	hal_pixel_t ol;
	int cw;
	int ch;
	int x;
	int y;
	int ox;
	int oy;
	int bad;
	const char *bad_utf8[4];
	uint32_t cp;
	uint8_t bad_font[32];

	bg = hal_make_pixel(255U, 0U, 0U, 0U);
	fg = hal_make_pixel(255U, 255U, 200U, 100U);
	ol = hal_make_pixel(255U, 40U, 40U, 200U);

	/* Reference rendering centered inside a spacious image. */
	full_img = alloc_image(128, 128, bg);
	clip_img = alloc_image(40, 40, bg);
	if (full_img == NULL || clip_img == NULL) {
		free_image(full_img);
		free_image(clip_img);
		return 1;
	}

	ox = 50;
	oy = 50;
	if (!hal_draw_glyph(full_img, 0, 32, 32, 2, ox, oy, fg, ol, 'A', &cw, &ch, false)) {
		free_image(full_img);
		free_image(clip_img);
		return 1;
	}

	/* Clip on top-left (negative coordinates). */
	if (!hal_draw_glyph(clip_img, 0, 32, 32, 2, -6, -8, fg, ol, 'A', &cw, &ch, false)) {
		free_image(full_img);
		free_image(clip_img);
		return 1;
	}
	bad = 0;
	for (y = 0; y < clip_img->height; y++) {
		for (x = 0; x < clip_img->width; x++) {
			hal_pixel_t exp_p;
			hal_pixel_t got_p;

			exp_p = full_img->pixels[(size_t)(oy + 8 + y) * (size_t)full_img->width +
						 (size_t)(ox + 6 + x)];
			got_p = clip_img->pixels[(size_t)y * (size_t)clip_img->width + (size_t)x];
			if (exp_p != got_p)
				bad++;
		}
	}
	if (bad != 0) {
		fprintf(stderr, "FAIL: negative-coordinate clip mismatch=%d\n", bad);
		free_image(full_img);
		free_image(clip_img);
		return 1;
	}

	/* Clip completely outside bounds (all four sides) must leave image untouched. */
	memset(clip_img->pixels, 0, (size_t)clip_img->width * (size_t)clip_img->height * sizeof(hal_pixel_t));
	hal_draw_glyph(clip_img, 0, 32, 32, 2, -200, 0, fg, ol, 'A', &cw, &ch, false);
	hal_draw_glyph(clip_img, 0, 32, 32, 2, 200, 0, fg, ol, 'A', &cw, &ch, false);
	hal_draw_glyph(clip_img, 0, 32, 32, 2, 0, -200, fg, ol, 'A', &cw, &ch, false);
	hal_draw_glyph(clip_img, 0, 32, 32, 2, 0, 200, fg, ol, 'A', &cw, &ch, false);
	if (count_non_bg_pixels(clip_img, 0U) != 0) {
		fprintf(stderr, "FAIL: out-of-bounds glyph modified image\n");
		free_image(full_img);
		free_image(clip_img);
		return 1;
	}

	/* Dim mode test. */
	if (!hal_draw_glyph(clip_img, 0, 24, 24, 2, 4, 4, fg, ol, 'B', &cw, &ch, true) ||
	    count_non_bg_pixels(clip_img, 0U) == 0) {
		fprintf(stderr, "FAIL: dim mode drew nothing\n");
		free_image(full_img);
		free_image(clip_img);
		return 1;
	}

	/* Missing glyphs (Hangul, Emoji, U+0000, U+10FFFF) must draw mark & return advance. */
	{
		static const uint32_t cps[6] = {
			0xAC00U, 0x1F600U, 0x0000U, 0x10FFFFU, '\n', '\t'
		};
		int i;

		for (i = 0; i < 6; i++) {
			memset(clip_img->pixels, 0,
			       (size_t)clip_img->width * (size_t)clip_img->height * sizeof(hal_pixel_t));
			cw = 0;
			ch = 0;
			if (!hal_draw_glyph(clip_img, 0, 24, 24, 0, 4, 4, fg, ol,
					    cps[i], &cw, &ch, false)) {
				fprintf(stderr, "FAIL: codepoint U+%X failed\n", cps[i]);
				free_image(full_img);
				free_image(clip_img);
				return 1;
			}
			if (cw <= 0 || ch <= 0 || count_non_bg_pixels(clip_img, 0U) == 0) {
				fprintf(stderr, "FAIL: missing glyph U+%X drew empty or 0 advance (cw=%d ch=%d)\n",
					cps[i], cw, ch);
				free_image(full_img);
				free_image(clip_img);
				return 1;
			}
		}
	}

	/* Broken UTF-8 must return -1 without crashing. */
	bad_utf8[0] = "\xff\xfe";
	bad_utf8[1] = "\xc3";
	bad_utf8[2] = "\xe0\x80";
	bad_utf8[3] = "\xf0\x90\x80";
	for (x = 0; x < 4; x++) {
		if (hal_utf8_to_utf32(bad_utf8[x], &cp) != -1 ||
		    hal_get_string_width(0, 24, bad_utf8[x]) != -1) {
			fprintf(stderr, "FAIL: broken UTF-8 case %d not rejected\n", x);
			free_image(full_img);
			free_image(clip_img);
			return 1;
		}
	}

	/* Broken font buffer must fail cleanly without leaking. */
	memset(bad_font, 0xaa, sizeof(bad_font));
	if (hal_load_glyph_data(1, bad_font, sizeof(bad_font))) {
		fprintf(stderr, "FAIL: broken font unexpectedly succeeded\n");
		free_image(full_img);
		free_image(clip_img);
		return 1;
	}

	free_image(full_img);
	free_image(clip_img);
	printf("PASS: clipping, dim mode, missing glyphs, broken UTF-8, broken font\n");
	return 0;
}

int
main(
	int argc,
	char **argv)
{
	const char *font_path;
	const char *out_dir;
	uint8_t *font_data;
	size_t font_len;

	if (argc < 3) {
		fprintf(stderr, "usage: %s FONT_PATH OUT_DIR\n", argv[0]);
		return 2;
	}
	font_path = argv[1];
	out_dir = argv[2];

	if (test_circle_and_square_stroke() != 0)
		return 1;

	font_data = read_entire_file(font_path, &font_len);
	if (font_data == NULL) {
		fprintf(stderr, "FAIL: cannot read font %s\n", font_path);
		return 1;
	}

	if (!hal_init_glyph()) {
		free(font_data);
		return 1;
	}
	if (!hal_load_glyph_data(0, font_data, font_len)) {
		free(font_data);
		return 1;
	}

	if (test_vl_gothic_and_samples(font_data, font_len, out_dir) != 0) {
		free(font_data);
		hal_cleanup_glyph();
		return 1;
	}
	free(font_data);
	if (test_clipping_and_edge_cases() != 0) {
		hal_cleanup_glyph();
		return 1;
	}

	hal_cleanup_glyph();
	printf("PASS: all glyph tests passed (notify=%d)\n", notify_count);
	return 0;
}
