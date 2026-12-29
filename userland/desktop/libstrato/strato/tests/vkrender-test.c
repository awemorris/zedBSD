/*
 * StratoHAL
 * Host tests for the Vulkan 2D renderer (off-screen on lavapipe)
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
 * 2. Altered source versions must be plainly marked as such, and must not be
 *      misrepresented as being the original software.
 * 3. This notice may not be removed or altered from any source distribution.
 */

#include "vkrender-private.h"

#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define TEST_W	128
#define TEST_H	96

/* Scanline conversion glue for including drawimage.h directly in host tests. */
#define SC_LINES	TEST_H

struct scbuf {
	int sc_min_x;
	int sc_max_x;
	float sc_min_tx;
	float sc_max_tx;
	float sc_min_ty;
	float sc_max_ty;
};

static struct scbuf scbuf1[SC_LINES];
static struct scbuf scbuf2[SC_LINES];

bool is_avx2_available = false;
bool is_avx_available = false;
bool is_sse42_available = false;
bool is_sse4_available = false;
bool is_sse3_available = false;
bool is_sse2_available = false;
bool is_sse_available = false;
uint8_t alphatable[256][256];

/* Reference pipeline kinds matching vkdraw.c. */
enum ref_kind {
	REF_KIND_NORMAL = 0,
	REF_KIND_ADD,
	REF_KIND_SUB,
	REF_KIND_DIM,
	REF_KIND_RULE,
	REF_KIND_MELT,
	REF_KIND_CROSS,
	REF_KIND_COUNT
};

/* Double-precision reference pixel buffer (premultiplied RGB accumulated over black). */
struct ref_canvas {
	int width;
	int height;
	double *r;
	double *g;
	double *b;
};

static int test_checks;
static int test_failures;
static int warn_count;

#define CHECK(cond) check_cond((cond) != 0, __LINE__, #cond)

static void
check_cond(
	int ok,
	int line,
	const char *expr)
{
	test_checks++;
	if (ok == 0) {
		test_failures++;
		fprintf(stderr, "FAIL line %d: %s\n", line, expr);
	}
}

bool
hal_log_info(
	const char *s,
	...)
{
	UNUSED_PARAMETER(s);
	return true;
}

bool
hal_log_warn(
	const char *s,
	...)
{
	UNUSED_PARAMETER(s);
	warn_count++;
	return true;
}

bool
hal_log_error(
	const char *s,
	...)
{
	UNUSED_PARAMETER(s);
	return true;
}

bool
hal_log_out_of_memory(void)
{
	return true;
}

void
hal_notify_image_update(
	struct hal_image *img)
{
	vulkan_notify_image_update(img);
}

void
hal_notify_image_free(
	struct hal_image *img)
{
	vulkan_notify_image_free(img);
}

bool
hal_clip_by_source(
	int src_cx,
	int src_cy,
	int *cx,
	int *cy,
	int *dst_x,
	int *dst_y,
	int *src_x,
	int *src_y)
{
	if (*src_x < 0 && -*src_x >= *cx)
		return false;
	if (*src_y < 0 && -*src_y >= *cy)
		return false;
	if (*src_x > 0 && *src_x >= src_cx)
		return false;
	if (*src_y > 0 && *src_y >= src_cy)
		return false;

	if (*src_x < 0) {
		*cx += *src_x;
		*dst_x -= *src_x;
		*src_x = 0;
	}
	if (*src_y < 0) {
		*cy += *src_y;
		*dst_y -= *src_y;
		*src_y = 0;
	}
	if (*src_x + *cx > src_cx)
		*cx = src_cx - *src_x;
	if (*src_y + *cy > src_cy)
		*cy = src_cy - *src_y;
	if (*cx <= 0 || *cy <= 0)
		return false;

	return true;
}

bool
hal_clip_by_dest(
	int dst_cx,
	int dst_cy,
	int *cx,
	int *cy,
	int *dst_x,
	int *dst_y,
	int *src_x,
	int *src_y)
{
	if (*dst_x < 0 && -*dst_x >= *cx)
		return false;
	if (*dst_y < 0 && -*dst_y >= *cy)
		return false;
	if (*dst_x > 0 && *dst_x >= dst_cx)
		return false;
	if (*dst_y > 0 && *dst_y >= dst_cy)
		return false;

	if (*dst_x < 0) {
		*cx += *dst_x;
		*src_x -= *dst_x;
		*dst_x = 0;
	}
	if (*dst_y < 0) {
		*cy += *dst_y;
		*src_y -= *dst_y;
		*dst_y = 0;
	}
	if (*dst_x + *cx > dst_cx)
		*cx = dst_cx - *dst_x;
	if (*dst_y + *cy > dst_cy)
		*cy = dst_cy - *dst_y;
	if (*cx <= 0 || *cy <= 0)
		return false;

	return true;
}

bool
check_draw_image(
	struct hal_image *dst_image,
	int *dst_left,
	int *dst_top,
	struct hal_image *src_image,
	int *width,
	int *height,
	int *src_left,
	int *src_top,
	int alpha)
{
	if (alpha == 0 || *width == 0 || *height == 0)
		return false;
	if (!hal_clip_by_source(src_image->width, src_image->height, width, height, dst_left, dst_top, src_left, src_top))
		return false;
	if (!hal_clip_by_dest(dst_image->width, dst_image->height, width, height, dst_left, dst_top, src_left, src_top))
		return false;

	return true;
}

static int
fp32_eq(
	float a,
	float b)
{
	float d;

	d = a - b;
	return d > -0.0001f && d < 0.0001f;
}

static void
scanline_edge(
	struct scbuf *scbuf,
	int lines,
	float x1,
	float y1,
	float tx1,
	float ty1,
	float x2,
	float y2,
	float tx2,
	float ty2)
{
	int iy;

	if (fp32_eq(y1, y2)) {
		iy = (int)lroundf(y1);
		if (iy < 0 || iy >= lines)
			return;
		if (x1 < x2) {
			if (x1 < scbuf[iy].sc_min_x) {
				scbuf[iy].sc_min_x = (int)floorf(x1);
				scbuf[iy].sc_min_tx = tx1;
				scbuf[iy].sc_min_ty = ty1;
			}
			if (x2 > scbuf[iy].sc_max_x) {
				scbuf[iy].sc_max_x = (int)ceilf(x2);
				scbuf[iy].sc_max_tx = tx2;
				scbuf[iy].sc_max_ty = ty2;
			}
		} else {
			if (x2 < scbuf[iy].sc_min_x) {
				scbuf[iy].sc_min_x = (int)floorf(x2);
				scbuf[iy].sc_min_tx = tx2;
				scbuf[iy].sc_min_ty = ty2;
			}
			if (x1 > scbuf[iy].sc_max_x) {
				scbuf[iy].sc_max_x = (int)ceilf(x1);
				scbuf[iy].sc_max_tx = tx1;
				scbuf[iy].sc_max_ty = ty1;
			}
		}
		return;
	}

	if (y1 > y2) {
		float tmp;
		tmp = x1; x1 = x2; x2 = tmp;
		tmp = y1; y1 = y2; y2 = tmp;
		tmp = tx1; tx1 = tx2; tx2 = tmp;
		tmp = ty1; ty1 = ty2; ty2 = tmp;
	}

	if (fp32_eq(x1, x2)) {
		int ix;

		ix = (int)ceilf(x1);
		for (iy = (int)ceilf(y1); iy <= (int)ceilf(y2); iy++) {
			float t;
			float tx;
			float ty;

			if (iy < 0)
				continue;
			if (iy >= lines)
				break;

			t = ((float)iy - y1) / (y2 - y1);
			if (t < 0.0f)
				t = 0.0f;
			if (t > 1.0f)
				t = 1.0f;
			tx = tx1 + (tx2 - tx1) * t;
			ty = ty1 + (ty2 - ty1) * t;

			if (x1 < scbuf[iy].sc_min_x) {
				scbuf[iy].sc_min_x = ix;
				scbuf[iy].sc_min_tx = tx;
				scbuf[iy].sc_min_ty = ty;
			}
			if (x1 > scbuf[iy].sc_max_x) {
				scbuf[iy].sc_max_x = ix;
				scbuf[iy].sc_max_tx = tx;
				scbuf[iy].sc_max_ty = ty;
			}
		}
		return;
	}

	for (iy = (int)ceilf(y1); iy <= (int)ceilf(y2); iy++) {
		float t;
		float x;
		float tx;
		float ty;
		int ix;

		if (iy < 0)
			continue;
		if (iy >= lines)
			break;

		t = ((float)iy - y1) / (y2 - y1);
		if (t < 0.0f)
			t = 0.0f;
		if (t > 1.0f)
			t = 1.0f;
		x = x1 + (x2 - x1) * t;
		tx = tx1 + (tx2 - tx1) * t;
		ty = ty1 + (ty2 - ty1) * t;

		ix = (int)floorf(x);
		if (ix < scbuf[iy].sc_min_x) {
			scbuf[iy].sc_min_x = ix;
			scbuf[iy].sc_min_tx = tx;
			scbuf[iy].sc_min_ty = ty;
		}
		if (ix > scbuf[iy].sc_max_x) {
			scbuf[iy].sc_max_x = ix;
			scbuf[iy].sc_max_tx = tx;
			scbuf[iy].sc_max_ty = ty;
		}
	}
}

static void
scanline_conversion_body(
	struct scbuf *scbuf,
	int lines,
	float x1, float y1, float tx1, float ty1,
	float x2, float y2, float tx2, float ty2,
	float x3, float y3, float tx3, float ty3,
	float x4, float y4, float tx4, float ty4)
{
	int y;

	for (y = 0; y < lines; y++) {
		scbuf[y].sc_min_x = INT_MAX;
		scbuf[y].sc_max_x = INT_MIN;
		scbuf[y].sc_min_tx = 0.0f;
		scbuf[y].sc_max_tx = 0.0f;
		scbuf[y].sc_min_ty = 0.0f;
		scbuf[y].sc_max_ty = 0.0f;
	}

	scanline_edge(scbuf, lines, x1, y1, tx1, ty1, x2, y2, tx2, ty2);
	scanline_edge(scbuf, lines, x2, y2, tx2, ty2, x3, y3, tx3, ty3);
	scanline_edge(scbuf, lines, x3, y3, tx3, ty3, x1, y1, tx1, ty1);
	scanline_edge(scbuf, lines, x3, y3, tx3, ty3, x4, y4, tx4, ty4);
	scanline_edge(scbuf, lines, x4, y4, tx4, ty4, x2, y2, tx2, ty2);
}

void
scanline_conversion(
	float x1, float y1, float tx1, float ty1,
	float x2, float y2, float tx2, float ty2,
	float x3, float y3, float tx3, float ty3,
	float x4, float y4, float tx4, float ty4,
	int lines)
{
	scanline_conversion_body(scbuf1, lines, x1, y1, tx1, ty1, x2, y2, tx2, ty2, x3, y3, tx3, ty3, x4, y4, tx4, ty4);
}

void
scanline_conversion_2(
	float x1, float y1, float tx1, float ty1,
	float x2, float y2, float tx2, float ty2,
	float x3, float y3, float tx3, float ty3,
	float x4, float y4, float tx4, float ty4,
	int lines)
{
	scanline_conversion_body(scbuf2, lines, x1, y1, tx1, ty1, x2, y2, tx2, ty2, x3, y3, tx3, ty3, x4, y4, tx4, ty4);
}

#define DRAW_IMAGE_COPY		cpu_draw_image_copy
#define DRAW_IMAGE_ALPHA	cpu_draw_image_alpha
#define DRAW_IMAGE_GLYPH	cpu_draw_image_glyph
#define DRAW_IMAGE_EMOJI	cpu_draw_image_emoji
#define DRAW_IMAGE_ADD		cpu_draw_image_add
#define DRAW_IMAGE_SUB		cpu_draw_image_sub
#define DRAW_IMAGE_DIM		cpu_draw_image_dim
#define DRAW_IMAGE_RULE		cpu_draw_image_rule
#define DRAW_IMAGE_MELT		cpu_draw_image_melt
#define DRAW_IMAGE_CROSS	cpu_draw_image_cross
#define DRAW_IMAGE_3D_ALPHA	cpu_draw_image_3d_alpha
#define DRAW_IMAGE_3D_ADD	cpu_draw_image_3d_add
#define DRAW_IMAGE_3D_SUB	cpu_draw_image_3d_sub
#define DRAW_IMAGE_3D_DIM	cpu_draw_image_3d_dim
#define DRAW_IMAGE_3D_CROSS	cpu_draw_image_3d_cross
#include "drawimage.h"

static struct hal_image *
make_image(
	int w,
	int h)
{
	struct hal_image *img;

	img = calloc(1U, sizeof(*img));
	if (img == NULL)
		abort();

	img->width = w;
	img->height = h;
	img->pixels = calloc((size_t)w * (size_t)h, sizeof(hal_pixel_t));
	if (img->pixels == NULL)
		abort();

	return img;
}

static void
fill_solid(
	struct hal_image *img,
	uint32_t a,
	uint32_t r,
	uint32_t g,
	uint32_t b)
{
	hal_pixel_t pix;
	int i;
	int count;

	pix = hal_make_pixel(a, r, g, b);
	count = img->width * img->height;
	for (i = 0; i < count; i++)
		img->pixels[i] = pix;
}

static void
fill_gradient(
	struct hal_image *img)
{
	int x;
	int y;
	uint32_t r;
	uint32_t g;
	uint32_t b;
	uint32_t a;

	for (y = 0; y < img->height; y++) {
		for (x = 0; x < img->width; x++) {
			r = (uint32_t)((x * 255) / (img->width > 1 ? img->width - 1 : 1));
			g = (uint32_t)((y * 255) / (img->height > 1 ? img->height - 1 : 1));
			b = (uint32_t)(((x + y) * 127) / (img->width + img->height > 2 ? img->width + img->height - 2 : 1));
			a = (uint32_t)(64 + ((x * 191) / (img->width > 1 ? img->width - 1 : 1)));
			img->pixels[y * img->width + x] = hal_make_pixel(a, r, g, b);
		}
	}
}

static void
fill_gradient_alt(
	struct hal_image *img)
{
	int x;
	int y;
	uint32_t r;
	uint32_t g;
	uint32_t b;
	uint32_t a;

	for (y = 0; y < img->height; y++) {
		for (x = 0; x < img->width; x++) {
			r = (uint32_t)(255 - (x * 220) / (img->width > 1 ? img->width - 1 : 1));
			g = (uint32_t)(40 + (y * 180) / (img->height > 1 ? img->height - 1 : 1));
			b = (uint32_t)(200 - (y * 160) / (img->height > 1 ? img->height - 1 : 1));
			a = (uint32_t)(32 + ((y * 188) / (img->height > 1 ? img->height - 1 : 1)));
			img->pixels[y * img->width + x] = hal_make_pixel(a, r, g, b);
		}
	}
}

static void
fill_bg_gradient(
	struct hal_image *img)
{
	int x;
	int y;
	uint32_t r;
	uint32_t g;
	uint32_t b;

	for (y = 0; y < img->height; y++) {
		for (x = 0; x < img->width; x++) {
			r = (uint32_t)(90 + (x * 110) / (img->width > 1 ? img->width - 1 : 1));
			g = (uint32_t)(100 + (y * 100) / (img->height > 1 ? img->height - 1 : 1));
			b = (uint32_t)(80 + ((x + y) * 120) / (img->width + img->height > 2 ? img->width + img->height - 2 : 1));
			img->pixels[y * img->width + x] = hal_make_pixel(255, r, g, b);
		}
	}
}

static void
fill_gentle_gradient(
	struct hal_image *img,
	int variant)
{
	int x;
	int y;
	uint32_t r;
	uint32_t g;
	uint32_t b;
	uint32_t a;

	for (y = 0; y < img->height; y++) {
		for (x = 0; x < img->width; x++) {
			if (variant == 0) {
				r = (uint32_t)(80 + (x * 80) / (img->width > 1 ? img->width - 1 : 1));
				g = (uint32_t)(60 + (y * 90) / (img->height > 1 ? img->height - 1 : 1));
				b = (uint32_t)(100 + ((x + y) * 60) / (img->width + img->height > 2 ? img->width + img->height - 2 : 1));
				a = (uint32_t)(120 + (x * 100) / (img->width > 1 ? img->width - 1 : 1));
			} else {
				r = (uint32_t)(160 - (x * 70) / (img->width > 1 ? img->width - 1 : 1));
				g = (uint32_t)(140 - (y * 60) / (img->height > 1 ? img->height - 1 : 1));
				b = (uint32_t)(70 + (y * 80) / (img->height > 1 ? img->height - 1 : 1));
				a = (uint32_t)(60 + (y * 140) / (img->height > 1 ? img->height - 1 : 1));
			}
			img->pixels[y * img->width + x] = hal_make_pixel(a, r, g, b);
		}
	}
}

static void
fill_rule_pattern(
	struct hal_image *img)
{
	int x;
	int y;
	uint32_t v;

	for (y = 0; y < img->height; y++) {
		for (x = 0; x < img->width; x++) {
			v = (uint32_t)(((x * 3 + y * 5) * 255) /
				       ((img->width - 1) * 3 + (img->height - 1) * 5 > 0 ?
					(img->width - 1) * 3 + (img->height - 1) * 5 : 1));
			img->pixels[y * img->width + x] = hal_make_pixel(255, v, v, v);
		}
	}
}

static void
free_image(
	struct hal_image *img)
{
	if (img == NULL)
		return;

	vulkan_notify_image_free(img);
	free(img->pixels);
	free(img);
}

static void
ref_init(
	struct ref_canvas *rc,
	int w,
	int h)
{
	size_t n;

	rc->width = w;
	rc->height = h;
	n = (size_t)w * (size_t)h;
	rc->r = calloc(n, sizeof(double));
	rc->g = calloc(n, sizeof(double));
	rc->b = calloc(n, sizeof(double));
	if (rc->r == NULL || rc->g == NULL || rc->b == NULL)
		abort();
}

static void
ref_clear(
	struct ref_canvas *rc)
{
	size_t n;

	n = (size_t)rc->width * (size_t)rc->height;
	memset(rc->r, 0, n * sizeof(double));
	memset(rc->g, 0, n * sizeof(double));
	memset(rc->b, 0, n * sizeof(double));
}

static void
ref_free(
	struct ref_canvas *rc)
{
	free(rc->r);
	free(rc->g);
	free(rc->b);
	memset(rc, 0, sizeof(*rc));
}

static double
edge_fn(
	double ax,
	double ay,
	double bx,
	double by,
	double px,
	double py)
{
	return (bx - ax) * (py - ay) - (by - ay) * (px - ax);
}

static double
dist_point_segment(
	double px,
	double py,
	double ax,
	double ay,
	double bx,
	double by)
{
	double dx;
	double dy;
	double len2;
	double t;
	double qx;
	double qy;

	dx = bx - ax;
	dy = by - ay;
	len2 = dx * dx + dy * dy;
	if (len2 <= 0.0)
		return hypot(px - ax, py - ay);

	t = ((px - ax) * dx + (py - ay) * dy) / len2;
	if (t < 0.0)
		t = 0.0;
	if (t > 1.0)
		t = 1.0;
	qx = ax + t * dx;
	qy = ay + t * dy;

	return hypot(px - qx, py - qy);
}

static void
sample_bilinear(
	const struct hal_image *img,
	double u,
	double v,
	double *out_r,
	double *out_g,
	double *out_b,
	double *out_a)
{
	double fx;
	double fy;
	int x0;
	int y0;
	int x1;
	int y1;
	double tx;
	double ty;
	hal_pixel_t p00;
	hal_pixel_t p10;
	hal_pixel_t p01;
	hal_pixel_t p11;
	double w00;
	double w10;
	double w01;
	double w11;

	fx = u * (double)img->width - 0.5;
	fy = v * (double)img->height - 0.5;
	if (fx < 0.0)
		fx = 0.0;
	if (fx > (double)(img->width - 1))
		fx = (double)(img->width - 1);
	if (fy < 0.0)
		fy = 0.0;
	if (fy > (double)(img->height - 1))
		fy = (double)(img->height - 1);

	x0 = (int)floor(fx);
	y0 = (int)floor(fy);
	x1 = x0 + 1 < img->width ? x0 + 1 : img->width - 1;
	y1 = y0 + 1 < img->height ? y0 + 1 : img->height - 1;
	tx = fx - (double)x0;
	ty = fy - (double)y0;

	w00 = (1.0 - tx) * (1.0 - ty);
	w10 = tx * (1.0 - ty);
	w01 = (1.0 - tx) * ty;
	w11 = tx * ty;

	p00 = img->pixels[y0 * img->width + x0];
	p10 = img->pixels[y0 * img->width + x1];
	p01 = img->pixels[y1 * img->width + x0];
	p11 = img->pixels[y1 * img->width + x1];

	*out_r = (w00 * hal_get_pixel_r(p00) + w10 * hal_get_pixel_r(p10) +
		  w01 * hal_get_pixel_r(p01) + w11 * hal_get_pixel_r(p11)) / 255.0;
	*out_g = (w00 * hal_get_pixel_g(p00) + w10 * hal_get_pixel_g(p10) +
		  w01 * hal_get_pixel_g(p01) + w11 * hal_get_pixel_g(p11)) / 255.0;
	*out_b = (w00 * hal_get_pixel_b(p00) + w10 * hal_get_pixel_b(p10) +
		  w01 * hal_get_pixel_b(p01) + w11 * hal_get_pixel_b(p11)) / 255.0;
	*out_a = (w00 * hal_get_pixel_a(p00) + w10 * hal_get_pixel_a(p10) +
		  w01 * hal_get_pixel_a(p01) + w11 * hal_get_pixel_a(p11)) / 255.0;
}

static void
ref_tri_kind(
	struct ref_canvas *rc,
	uint8_t *covered,
	int kind,
	const struct hal_image *img,
	double ax, double ay, double au, double av,
	double bx, double by, double bu, double bv,
	double cx, double cy, double cu, double cv,
	double weight)
{
	double area;
	int px;
	int py;
	double x;
	double y;
	double e0;
	double e1;
	double e2;
	double l0;
	double l1;
	double l2;
	double u;
	double v;
	double sr;
	double sg;
	double sb;
	double sa;
	double src_a;
	int idx;

	area = edge_fn(ax, ay, bx, by, cx, cy);
	if (fabs(area) < 1e-12)
		return;

	for (py = 0; py < rc->height; py++) {
		y = (double)py + 0.5;
		for (px = 0; px < rc->width; px++) {
			idx = py * rc->width + px;
			if (covered[idx] != 0)
				continue;

			x = (double)px + 0.5;
			e0 = edge_fn(bx, by, cx, cy, x, y);
			e1 = edge_fn(cx, cy, ax, ay, x, y);
			e2 = edge_fn(ax, ay, bx, by, x, y);
			if (area > 0.0) {
				if (e0 < 0.0 || e1 < 0.0 || e2 < 0.0)
					continue;
			} else {
				if (e0 > 0.0 || e1 > 0.0 || e2 > 0.0)
					continue;
			}

			covered[idx] = 1;
			l0 = e0 / area;
			l1 = e1 / area;
			l2 = e2 / area;
			u = l0 * au + l1 * bu + l2 * cu;
			v = l0 * av + l1 * bv + l2 * cv;
			sample_bilinear(img, u, v, &sr, &sg, &sb, &sa);
			src_a = sa * weight;

			if (kind == REF_KIND_ADD) {
				rc->r[idx] = fmin(1.0, rc->r[idx] + sr * src_a);
				rc->g[idx] = fmin(1.0, rc->g[idx] + sg * src_a);
				rc->b[idx] = fmin(1.0, rc->b[idx] + sb * src_a);
			} else if (kind == REF_KIND_SUB) {
				rc->r[idx] = fmax(0.0, rc->r[idx] - sr * src_a);
				rc->g[idx] = fmax(0.0, rc->g[idx] - sg * src_a);
				rc->b[idx] = fmax(0.0, rc->b[idx] - sb * src_a);
			} else if (kind == REF_KIND_DIM) {
				rc->r[idx] = rc->r[idx] * (1.0 - src_a) + (0.5 * sr) * src_a;
				rc->g[idx] = rc->g[idx] * (1.0 - src_a) + (0.5 * sg) * src_a;
				rc->b[idx] = rc->b[idx] * (1.0 - src_a) + (0.5 * sb) * src_a;
			} else {
				rc->r[idx] = rc->r[idx] * (1.0 - src_a) + sr * src_a;
				rc->g[idx] = rc->g[idx] * (1.0 - src_a) + sg * src_a;
				rc->b[idx] = rc->b[idx] * (1.0 - src_a) + sb * src_a;
			}
		}
	}
}

static void
ref_quad_kind(
	struct ref_canvas *rc,
	int kind,
	const struct hal_image *img,
	double x1, double y1,
	double x2, double y2,
	double x3, double y3,
	double x4, double y4,
	int src_left,
	int src_top,
	int src_width,
	int src_height,
	int alpha)
{
	uint8_t *covered;
	double u0;
	double v0;
	double u1;
	double v1;
	double w;

	if (alpha < 0)
		alpha = 0;
	if (alpha > 255)
		alpha = 255;
	if (alpha == 0)
		return;

	covered = calloc((size_t)rc->width * (size_t)rc->height, 1U);
	if (covered == NULL)
		abort();

	u0 = (double)src_left / (double)img->width;
	v0 = (double)src_top / (double)img->height;
	u1 = (double)(src_left + src_width) / (double)img->width;
	v1 = (double)(src_top + src_height) / (double)img->height;
	w = (double)alpha / 255.0;

	ref_tri_kind(rc, covered, kind, img, x1, y1, u0, v0, x2, y2, u1, v0, x3, y3, u0, v1, w);
	ref_tri_kind(rc, covered, kind, img, x2, y2, u1, v0, x4, y4, u1, v1, x3, y3, u0, v1, w);
	free(covered);
}

static void
ref_transition(
	struct ref_canvas *rc,
	int kind,
	const struct hal_image *src_img,
	const struct hal_image *rule_img,
	int value)
{
	int w;
	int h;
	int px;
	int py;
	int idx;
	double weight;
	double sr;
	double sg;
	double sb;
	double sa;
	double rr;
	double rg;
	double rb;
	double ra;
	double src_a;

	if (value < 0)
		value = 0;
	if (value > 255)
		value = 255;

	w = rc->width;
	if (src_img->width < w)
		w = src_img->width;
	if (rule_img->width < w)
		w = rule_img->width;

	h = rc->height;
	if (src_img->height < h)
		h = src_img->height;
	if (rule_img->height < h)
		h = rule_img->height;

	weight = (double)value / 255.0;
	for (py = 0; py < h; py++) {
		for (px = 0; px < w; px++) {
			sample_bilinear(src_img,
					((double)px + 0.5) / (double)src_img->width,
					((double)py + 0.5) / (double)src_img->height,
					&sr, &sg, &sb, &sa);
			sample_bilinear(rule_img,
					((double)px + 0.5) / (double)rule_img->width,
					((double)py + 0.5) / (double)rule_img->height,
					&rr, &rg, &rb, &ra);
			if (kind == REF_KIND_RULE) {
				src_a = (rb <= weight + 0.5 / 255.0) ? 1.0 : 0.0;
			} else {
				src_a = (1.0 - rb) + (weight * 2.0 - 1.0);
				if (src_a < 0.0)
					src_a = 0.0;
				if (src_a > 1.0)
					src_a = 1.0;
			}

			idx = py * rc->width + px;
			rc->r[idx] = rc->r[idx] * (1.0 - src_a) + sr * src_a;
			rc->g[idx] = rc->g[idx] * (1.0 - src_a) + sg * src_a;
			rc->b[idx] = rc->b[idx] * (1.0 - src_a) + sb * src_a;
		}
	}
}

static void
ref_affine_uv(
	double x1, double y1,
	double x2, double y2,
	double x3, double y3,
	double px, double py,
	double *out_u,
	double *out_v)
{
	double dx1;
	double dy1;
	double dx2;
	double dy2;
	double det;
	double rx;
	double ry;

	dx1 = x2 - x1;
	dy1 = y2 - y1;
	dx2 = x3 - x1;
	dy2 = y3 - y1;
	det = dx1 * dy2 - dy1 * dx2;
	if (fabs(det) <= 1e-9) {
		*out_u = -1.0;
		*out_v = -1.0;
		return;
	}

	rx = px - x1;
	ry = py - y1;
	*out_u = (dy2 * rx - dx2 * ry) / det;
	*out_v = (-dy1 * rx + dx1 * ry) / det;
}

static void
ref_cross_2d(
	struct ref_canvas *rc,
	const struct hal_image *src1,
	const struct hal_image *src2,
	int src1_left,
	int src1_top,
	int src2_left,
	int src2_top,
	int alpha)
{
	int px;
	int py;
	int idx;
	double t;
	double u1;
	double v1;
	double u2;
	double v2;
	double r1, g1, b1, a1;
	double r2, g2, b2, a2;
	double w1;
	double w2;
	double wsum;

	if (alpha < 0)
		alpha = 0;
	if (alpha > 255)
		alpha = 255;
	t = (double)alpha / 255.0;

	for (py = 0; py < rc->height; py++) {
		for (px = 0; px < rc->width; px++) {
			u1 = ((double)px + 0.5 - (double)src1_left) / (double)src1->width;
			v1 = ((double)py + 0.5 - (double)src1_top) / (double)src1->height;
			u2 = ((double)px + 0.5 - (double)src2_left) / (double)src2->width;
			v2 = ((double)py + 0.5 - (double)src2_top) / (double)src2->height;

			if (u1 >= 0.0 && u1 <= 1.0 && v1 >= 0.0 && v1 <= 1.0) {
				sample_bilinear(src1, u1, v1, &r1, &g1, &b1, &a1);
			} else {
				r1 = 0.0; g1 = 0.0; b1 = 0.0; a1 = 0.0;
			}
			if (u2 >= 0.0 && u2 <= 1.0 && v2 >= 0.0 && v2 <= 1.0) {
				sample_bilinear(src2, u2, v2, &r2, &g2, &b2, &a2);
			} else {
				r2 = 0.0; g2 = 0.0; b2 = 0.0; a2 = 0.0;
			}

			w1 = a1 * t;
			w2 = a2 * (1.0 - t);
			wsum = w1 + w2;
			idx = py * rc->width + px;
			rc->r[idx] = rc->r[idx] * (1.0 - wsum) + r1 * w1 + r2 * w2;
			rc->g[idx] = rc->g[idx] * (1.0 - wsum) + g1 * w1 + g2 * w2;
			rc->b[idx] = rc->b[idx] * (1.0 - wsum) + b1 * w1 + b2 * w2;
		}
	}
}

static void
ref_cross_3d(
	struct ref_canvas *rc,
	const struct hal_image *src1,
	const struct hal_image *src2,
	double s1_x1, double s1_y1, double s1_x2, double s1_y2,
	double s1_x3, double s1_y3, double s1_x4, double s1_y4,
	double s2_x1, double s2_y1, double s2_x2, double s2_y2,
	double s2_x3, double s2_y3, double s2_x4, double s2_y4,
	int alpha)
{
	int px;
	int py;
	int idx;
	double t;
	double u1, v1, u2, v2;
	double r1, g1, b1, a1;
	double r2, g2, b2, a2;
	double w1, w2, wsum;
	double x;
	double y;

	(void)s1_x4; (void)s1_y4; (void)s2_x4; (void)s2_y4;

	if (alpha < 0)
		alpha = 0;
	if (alpha > 255)
		alpha = 255;
	t = (double)alpha / 255.0;

	for (py = 0; py < rc->height; py++) {
		y = (double)py + 0.5;
		for (px = 0; px < rc->width; px++) {
			x = (double)px + 0.5;
			ref_affine_uv(s1_x1, s1_y1, s1_x2, s1_y2, s1_x3, s1_y3, x, y, &u1, &v1);
			ref_affine_uv(s2_x1, s2_y1, s2_x2, s2_y2, s2_x3, s2_y3, x, y, &u2, &v2);

			if (u1 >= 0.0 && u1 <= 1.0 && v1 >= 0.0 && v1 <= 1.0) {
				sample_bilinear(src1, u1, v1, &r1, &g1, &b1, &a1);
			} else {
				r1 = 0.0; g1 = 0.0; b1 = 0.0; a1 = 0.0;
			}
			if (u2 >= 0.0 && u2 <= 1.0 && v2 >= 0.0 && v2 <= 1.0) {
				sample_bilinear(src2, u2, v2, &r2, &g2, &b2, &a2);
			} else {
				r2 = 0.0; g2 = 0.0; b2 = 0.0; a2 = 0.0;
			}

			w1 = a1 * t;
			w2 = a2 * (1.0 - t);
			wsum = w1 + w2;
			idx = py * rc->width + px;
			rc->r[idx] = rc->r[idx] * (1.0 - wsum) + r1 * w1 + r2 * w2;
			rc->g[idx] = rc->g[idx] * (1.0 - wsum) + g1 * w1 + g2 * w2;
			rc->b[idx] = rc->b[idx] * (1.0 - wsum) + b1 * w1 + b2 * w2;
		}
	}
}

static int
near_quad_edge(
	double cx,
	double cy,
	double x1, double y1,
	double x2, double y2,
	double x3, double y3,
	double x4, double y4)
{
	if (dist_point_segment(cx, cy, x1, y1, x2, y2) <= 1.05 ||
	    dist_point_segment(cx, cy, x2, y2, x4, y4) <= 1.05 ||
	    dist_point_segment(cx, cy, x4, y4, x3, y3) <= 1.05 ||
	    dist_point_segment(cx, cy, x3, y3, x1, y1) <= 1.05)
		return 1;

	return 0;
}

static int
compare_against_ref_2quads(
	const uint32_t *actual,
	const struct ref_canvas *rc,
	int skip_edge_1px,
	double q1_x1, double q1_y1, double q1_x2, double q1_y2,
	double q1_x3, double q1_y3, double q1_x4, double q1_y4,
	int has_q2,
	double q2_x1, double q2_y1, double q2_x2, double q2_y2,
	double q2_x3, double q2_y3, double q2_x4, double q2_y4)
{
	int max_diff;
	int px;
	int py;
	int idx;
	double cx;
	double cy;
	int ar;
	int ag;
	int ab;
	int aa;
	int rr;
	int rg;
	int rb;
	int d;

	max_diff = 0;
	for (py = 0; py < rc->height; py++) {
		cy = (double)py + 0.5;
		for (px = 0; px < rc->width; px++) {
			cx = (double)px + 0.5;
			if (skip_edge_1px != 0) {
				if (near_quad_edge(cx, cy, q1_x1, q1_y1, q1_x2, q1_y2, q1_x3, q1_y3, q1_x4, q1_y4))
					continue;
				if (has_q2 != 0 &&
				    near_quad_edge(cx, cy, q2_x1, q2_y1, q2_x2, q2_y2, q2_x3, q2_y3, q2_x4, q2_y4))
					continue;
			}

			idx = py * rc->width + px;
			ar = (int)hal_get_pixel_r(actual[idx]);
			ag = (int)hal_get_pixel_g(actual[idx]);
			ab = (int)hal_get_pixel_b(actual[idx]);
			aa = (int)hal_get_pixel_a(actual[idx]);
			CHECK(aa == 255);

			rr = (int)llround(rc->r[idx] * 255.0);
			rg = (int)llround(rc->g[idx] * 255.0);
			rb = (int)llround(rc->b[idx] * 255.0);

			d = abs(ar - rr);
			if (d > max_diff)
				max_diff = d;
			d = abs(ag - rg);
			if (d > max_diff)
				max_diff = d;
			d = abs(ab - rb);
			if (d > max_diff)
				max_diff = d;
		}
	}

	return max_diff;
}

static int
compare_against_cpu(
	const uint32_t *actual,
	const struct hal_image *cpu_dst,
	int skip_edge_1px,
	double q1_x1, double q1_y1, double q1_x2, double q1_y2,
	double q1_x3, double q1_y3, double q1_x4, double q1_y4,
	int has_q2,
	double q2_x1, double q2_y1, double q2_x2, double q2_y2,
	double q2_x3, double q2_y3, double q2_x4, double q2_y4)
{
	int max_diff;
	int px;
	int py;
	int idx;
	double cx;
	double cy;
	int ar;
	int ag;
	int ab;
	int cr;
	int cg;
	int cb;
	int d;

	max_diff = 0;
	for (py = 0; py < cpu_dst->height; py++) {
		cy = (double)py + 0.5;
		for (px = 0; px < cpu_dst->width; px++) {
			cx = (double)px + 0.5;
			if (skip_edge_1px != 0) {
				if (near_quad_edge(cx, cy, q1_x1, q1_y1, q1_x2, q1_y2, q1_x3, q1_y3, q1_x4, q1_y4))
					continue;
				if (has_q2 != 0 &&
				    near_quad_edge(cx, cy, q2_x1, q2_y1, q2_x2, q2_y2, q2_x3, q2_y3, q2_x4, q2_y4))
					continue;
			}

			idx = py * cpu_dst->width + px;
			ar = (int)hal_get_pixel_r(actual[idx]);
			ag = (int)hal_get_pixel_g(actual[idx]);
			ab = (int)hal_get_pixel_b(actual[idx]);

			cr = (int)hal_get_pixel_r(cpu_dst->pixels[idx]);
			cg = (int)hal_get_pixel_g(cpu_dst->pixels[idx]);
			cb = (int)hal_get_pixel_b(cpu_dst->pixels[idx]);

			d = abs(ar - cr);
			if (d > max_diff)
				max_diff = d;
			d = abs(ag - cg);
			if (d > max_diff)
				max_diff = d;
			d = abs(ab - cb);
			if (d > max_diff)
				max_diff = d;
		}
	}

	return max_diff;
}

static void
test_format_selection(void)
{
	CHECK(vkrender_choose_texture_format(1, 0) == VK_FORMAT_R8G8B8A8_UNORM);
	CHECK(vkrender_choose_texture_format(1, 1) == VK_FORMAT_A8B8G8R8_UNORM_PACK32);
	CHECK(vkrender_choose_texture_format(0, 0) == VK_FORMAT_B8G8R8A8_UNORM);
	CHECK(vkrender_choose_texture_format(0, 1) == VK_FORMAT_UNDEFINED);
}

static void
render_vk_single_2d(
	int kind,
	int dx,
	int dy,
	int dw,
	int dh,
	struct hal_image *img,
	int sl,
	int st,
	int sw,
	int sh,
	int alpha)
{
	switch (kind) {
	case REF_KIND_NORMAL:
		vulkan_render_image_normal(dx, dy, dw, dh, img, sl, st, sw, sh, alpha);
		break;
	case REF_KIND_ADD:
		vulkan_render_image_add(dx, dy, dw, dh, img, sl, st, sw, sh, alpha);
		break;
	case REF_KIND_SUB:
		vulkan_render_image_sub(dx, dy, dw, dh, img, sl, st, sw, sh, alpha);
		break;
	case REF_KIND_DIM:
		vulkan_render_image_dim(dx, dy, dw, dh, img, sl, st, sw, sh, alpha);
		break;
	default:
		abort();
	}
}

static void
render_vk_single_3d(
	int kind,
	float x1, float y1,
	float x2, float y2,
	float x3, float y3,
	float x4, float y4,
	struct hal_image *img,
	int sl,
	int st,
	int sw,
	int sh,
	int alpha)
{
	switch (kind) {
	case REF_KIND_NORMAL:
		vulkan_render_image_3d_normal(x1, y1, x2, y2, x3, y3, x4, y4, img, sl, st, sw, sh, alpha);
		break;
	case REF_KIND_ADD:
		vulkan_render_image_3d_add(x1, y1, x2, y2, x3, y3, x4, y4, img, sl, st, sw, sh, alpha);
		break;
	case REF_KIND_SUB:
		vulkan_render_image_3d_sub(x1, y1, x2, y2, x3, y3, x4, y4, img, sl, st, sw, sh, alpha);
		break;
	case REF_KIND_DIM:
		vulkan_render_image_3d_dim(x1, y1, x2, y2, x3, y3, x4, y4, img, sl, st, sw, sh, alpha);
		break;
	default:
		abort();
	}
}

static void
test_all_kinds_against_ref(void)
{
	static const int alphas[6] = { 0, 1, 127, 128, 254, 255 };
	static const int pos_x[3] = { 0, 17, 108 };
	static const int pos_y[3] = { 0, 13, 76 };
	static const char *const kind_names[REF_KIND_COUNT] = {
		"normal", "add", "sub", "dim", "rule", "melt", "cross"
	};
	struct vkrender_host host;
	struct hal_image *bg;
	struct hal_image *img;
	struct hal_image *img2;
	struct hal_image *src_full;
	struct hal_image *src_small;
	struct hal_image *rule_same;
	struct hal_image *rule_small;
	struct hal_image *rule_large;
	struct ref_canvas rc;
	uint32_t *pixels;
	int max_2d_diff[REF_KIND_COUNT];
	int max_3d_diff[REF_KIND_COUNT];
	int k;
	int i;
	int p;
	int c;
	int d;

	memset(&host, 0, sizeof(host));
	CHECK(vulkan_init(&host, TEST_W, TEST_H, TEST_W, TEST_H) == 0);
	CHECK(vulkan_read_pixels(NULL) == EINVAL);

	bg = make_image(TEST_W, TEST_H);
	fill_bg_gradient(bg);
	img = make_image(48, 36);
	fill_gradient(img);
	img2 = make_image(40, 32);
	fill_gradient_alt(img2);
	src_full = make_image(TEST_W, TEST_H);
	fill_gradient(src_full);
	src_small = make_image(70, 50);
	fill_gradient_alt(src_small);
	rule_same = make_image(TEST_W, TEST_H);
	fill_rule_pattern(rule_same);
	rule_small = make_image(64, 48);
	fill_rule_pattern(rule_small);
	rule_large = make_image(160, 120);
	fill_rule_pattern(rule_large);

	ref_init(&rc, TEST_W, TEST_H);
	pixels = calloc((size_t)TEST_W * (size_t)TEST_H, sizeof(uint32_t));
	if (pixels == NULL)
		abort();

	CHECK(vulkan_read_pixels(pixels) == EINVAL);

	for (k = 0; k < REF_KIND_COUNT; k++) {
		max_2d_diff[k] = 0;
		max_3d_diff[k] = 0;
	}

	/* Single-texture kinds: normal, add, sub, dim (2D 1:1 and 3D scale/rotate/trapezoid). */
	for (k = REF_KIND_NORMAL; k <= REF_KIND_DIM; k++) {
		for (i = 0; i < 6; i++) {
			for (p = 0; p < 3; p++) {
				int dx = pos_x[p];
				int dy = pos_y[p];
				int sl = 5;
				int st = 4;
				int sw = 32;
				int sh = 24;

				ref_clear(&rc);
				ref_quad_kind(&rc, REF_KIND_NORMAL, bg,
					      0, 0, TEST_W, 0, 0, TEST_H, TEST_W, TEST_H,
					      0, 0, TEST_W, TEST_H, 255);
				ref_quad_kind(&rc, k, img,
					      (double)dx, (double)dy,
					      (double)(dx + sw), (double)dy,
					      (double)dx, (double)(dy + sh),
					      (double)(dx + sw), (double)(dy + sh),
					      sl, st, sw, sh, alphas[i]);

				CHECK(vulkan_begin() == 0);
				vulkan_render_image_normal(0, 0, TEST_W, TEST_H, bg, 0, 0, TEST_W, TEST_H, 255);
				render_vk_single_2d(k, dx, dy, sw, sh, img, sl, st, sw, sh, alphas[i]);
				CHECK(vulkan_end() == 0);
				CHECK(vulkan_read_pixels(pixels) == 0);

				d = compare_against_ref_2quads(pixels, &rc, 0, 0, 0, 0, 0, 0, 0, 0, 0,
							       0, 0, 0, 0, 0, 0, 0, 0, 0);
				if (d > max_2d_diff[k])
					max_2d_diff[k] = d;
				CHECK(d <= 2);
			}

			{
				struct {
					float x1, y1, x2, y2, x3, y3, x4, y4;
					int sl, st, sw, sh;
				} cases[4] = {
					{ 10.0f, 8.0f, 74.0f, 8.0f, 10.0f, 56.0f, 74.0f, 56.0f, 4, 3, 24, 18 },
					{ 20.0f, 15.0f, 36.0f, 15.0f, 20.0f, 27.0f, 36.0f, 27.0f, 0, 0, 48, 36 },
					{ 40.0f, 12.0f, 92.0f, 28.0f, 24.0f, 58.0f, 76.0f, 74.0f, 6, 5, 30, 22 },
					{ 22.0f, 10.0f, 98.0f, 14.0f, 8.0f, 84.0f, 118.0f, 80.0f, 8, 6, 36, 26 }
				};

				for (c = 0; c < 4; c++) {
					ref_clear(&rc);
					ref_quad_kind(&rc, REF_KIND_NORMAL, bg,
						      0, 0, TEST_W, 0, 0, TEST_H, TEST_W, TEST_H,
						      0, 0, TEST_W, TEST_H, 255);
					ref_quad_kind(&rc, k, img,
						      cases[c].x1, cases[c].y1,
						      cases[c].x2, cases[c].y2,
						      cases[c].x3, cases[c].y3,
						      cases[c].x4, cases[c].y4,
						      cases[c].sl, cases[c].st, cases[c].sw, cases[c].sh,
						      alphas[i]);

					CHECK(vulkan_begin() == 0);
					vulkan_render_image_normal(0, 0, TEST_W, TEST_H, bg, 0, 0, TEST_W, TEST_H, 255);
					render_vk_single_3d(k,
							    cases[c].x1, cases[c].y1,
							    cases[c].x2, cases[c].y2,
							    cases[c].x3, cases[c].y3,
							    cases[c].x4, cases[c].y4,
							    img,
							    cases[c].sl, cases[c].st,
							    cases[c].sw, cases[c].sh,
							    alphas[i]);
					CHECK(vulkan_end() == 0);
					CHECK(vulkan_read_pixels(pixels) == 0);

					d = compare_against_ref_2quads(pixels, &rc, 1,
								       cases[c].x1, cases[c].y1,
								       cases[c].x2, cases[c].y2,
								       cases[c].x3, cases[c].y3,
								       cases[c].x4, cases[c].y4,
								       0, 0, 0, 0, 0, 0, 0, 0, 0);
					if (d > max_3d_diff[k])
						max_3d_diff[k] = d;
					CHECK(d <= 4);
				}
			}
		}
	}

	/* Rule and melt: 6 values x 3 size combinations (same, rule smaller, src smaller & rule larger). */
	for (k = REF_KIND_RULE; k <= REF_KIND_MELT; k++) {
		struct hal_image *srcs[3];
		struct hal_image *rules[3];

		srcs[0] = src_full;  rules[0] = rule_same;
		srcs[1] = src_full;  rules[1] = rule_small;
		srcs[2] = src_small; rules[2] = rule_large;

		for (i = 0; i < 6; i++) {
			for (c = 0; c < 3; c++) {
				ref_clear(&rc);
				ref_quad_kind(&rc, REF_KIND_NORMAL, bg,
					      0, 0, TEST_W, 0, 0, TEST_H, TEST_W, TEST_H,
					      0, 0, TEST_W, TEST_H, 255);
				ref_transition(&rc, k, srcs[c], rules[c], alphas[i]);

				CHECK(vulkan_begin() == 0);
				vulkan_render_image_normal(0, 0, TEST_W, TEST_H, bg, 0, 0, TEST_W, TEST_H, 255);
				if (k == REF_KIND_RULE)
					vulkan_render_image_rule(srcs[c], rules[c], alphas[i]);
				else
					vulkan_render_image_melt(srcs[c], rules[c], alphas[i]);
				CHECK(vulkan_end() == 0);
				CHECK(vulkan_read_pixels(pixels) == 0);

				d = compare_against_ref_2quads(pixels, &rc, 0, 0, 0, 0, 0, 0, 0, 0, 0,
							       0, 0, 0, 0, 0, 0, 0, 0, 0);
				if (d > max_2d_diff[k])
					max_2d_diff[k] = d;
				CHECK(d <= 2);
			}
		}
	}

	/* Cross 2D (different alphas on img vs img2, 3 offsets) and 3D cross (scale, rotate, clipped). */
	for (i = 0; i < 6; i++) {
		static const int c_x1[3] = { 0, 17, -12 };
		static const int c_y1[3] = { 0, 13, 15 };
		static const int c_x2[3] = { 0, 29, 40 };
		static const int c_y2[3] = { 0, 21, -10 };
		struct {
			float s1_x1, s1_y1, s1_x2, s1_y2, s1_x3, s1_y3, s1_x4, s1_y4;
			float s2_x1, s2_y1, s2_x2, s2_y2, s2_x3, s2_y3, s2_x4, s2_y4;
		} cross_cases[3] = {
			/* Scaled up + scaled down */
			{ 8.0f, 8.0f, 80.0f, 8.0f, 8.0f, 62.0f, 80.0f, 62.0f,
			  40.0f, 30.0f, 68.0f, 30.0f, 40.0f, 54.0f, 68.0f, 54.0f },
			/* Two differently rotated parallelograms */
			{ 26.0f, 12.0f, 82.0f, 24.0f, 16.0f, 56.0f, 72.0f, 68.0f,
			  48.0f, 18.0f, 96.0f, 8.0f, 58.0f, 66.0f, 106.0f, 56.0f },
			/* Partially off-screen clipped bounds */
			{ -10.0f, 20.0f, 46.0f, 20.0f, -10.0f, 70.0f, 46.0f, 70.0f,
			  85.0f, 40.0f, 140.0f, 40.0f, 85.0f, 105.0f, 140.0f, 105.0f }
		};

		for (p = 0; p < 3; p++) {
			ref_clear(&rc);
			ref_quad_kind(&rc, REF_KIND_NORMAL, bg,
				      0, 0, TEST_W, 0, 0, TEST_H, TEST_W, TEST_H,
				      0, 0, TEST_W, TEST_H, 255);
			ref_cross_2d(&rc, img, img2, c_x1[p], c_y1[p], c_x2[p], c_y2[p], alphas[i]);

			CHECK(vulkan_begin() == 0);
			vulkan_render_image_normal(0, 0, TEST_W, TEST_H, bg, 0, 0, TEST_W, TEST_H, 255);
			vulkan_render_image_cross(img, img2, c_x1[p], c_y1[p], c_x2[p], c_y2[p], alphas[i]);
			CHECK(vulkan_end() == 0);
			CHECK(vulkan_read_pixels(pixels) == 0);

			d = compare_against_ref_2quads(pixels, &rc, 0, 0, 0, 0, 0, 0, 0, 0, 0,
						       0, 0, 0, 0, 0, 0, 0, 0, 0);
			if (d > max_2d_diff[REF_KIND_CROSS])
				max_2d_diff[REF_KIND_CROSS] = d;
			CHECK(d <= 2);
		}

		for (c = 0; c < 3; c++) {
			ref_clear(&rc);
			ref_quad_kind(&rc, REF_KIND_NORMAL, bg,
				      0, 0, TEST_W, 0, 0, TEST_H, TEST_W, TEST_H,
				      0, 0, TEST_W, TEST_H, 255);
			ref_cross_3d(&rc, img, img2,
				     cross_cases[c].s1_x1, cross_cases[c].s1_y1,
				     cross_cases[c].s1_x2, cross_cases[c].s1_y2,
				     cross_cases[c].s1_x3, cross_cases[c].s1_y3,
				     cross_cases[c].s1_x4, cross_cases[c].s1_y4,
				     cross_cases[c].s2_x1, cross_cases[c].s2_y1,
				     cross_cases[c].s2_x2, cross_cases[c].s2_y2,
				     cross_cases[c].s2_x3, cross_cases[c].s2_y3,
				     cross_cases[c].s2_x4, cross_cases[c].s2_y4,
				     alphas[i]);

			CHECK(vulkan_begin() == 0);
			vulkan_render_image_normal(0, 0, TEST_W, TEST_H, bg, 0, 0, TEST_W, TEST_H, 255);
			vulkan_render_image_3d_cross(img, img2,
						     cross_cases[c].s1_x1, cross_cases[c].s1_y1,
						     cross_cases[c].s1_x2, cross_cases[c].s1_y2,
						     cross_cases[c].s1_x3, cross_cases[c].s1_y3,
						     cross_cases[c].s1_x4, cross_cases[c].s1_y4,
						     cross_cases[c].s2_x1, cross_cases[c].s2_y1,
						     cross_cases[c].s2_x2, cross_cases[c].s2_y2,
						     cross_cases[c].s2_x3, cross_cases[c].s2_y3,
						     cross_cases[c].s2_x4, cross_cases[c].s2_y4,
						     alphas[i]);
			CHECK(vulkan_end() == 0);
			CHECK(vulkan_read_pixels(pixels) == 0);

			d = compare_against_ref_2quads(pixels, &rc, 1,
						       cross_cases[c].s1_x1, cross_cases[c].s1_y1,
						       cross_cases[c].s1_x2, cross_cases[c].s1_y2,
						       cross_cases[c].s1_x3, cross_cases[c].s1_y3,
						       cross_cases[c].s1_x4, cross_cases[c].s1_y4,
						       1,
						       cross_cases[c].s2_x1, cross_cases[c].s2_y1,
						       cross_cases[c].s2_x2, cross_cases[c].s2_y2,
						       cross_cases[c].s2_x3, cross_cases[c].s2_y3,
						       cross_cases[c].s2_x4, cross_cases[c].s2_y4);
			if (d > max_3d_diff[REF_KIND_CROSS])
				max_3d_diff[REF_KIND_CROSS] = d;
			CHECK(d <= 4);
		}
	}

	/* Guard checks: NaN / >100000 coordinates, negative/over-255 alpha/threshold, degenerate 3d_cross. */
	CHECK(vulkan_begin() == 0);
	vulkan_render_image_3d_normal(NAN, 0.0f, 10.0f, 0.0f, 0.0f, 10.0f, 10.0f, 10.0f, img, 0, 0, -1, -1, 255);
	vulkan_render_image_3d_add(0.0f, 0.0f, 100001.0f, 0.0f, 0.0f, 10.0f, 10.0f, 10.0f, img, 0, 0, -1, -1, 255);
	vulkan_render_image_3d_sub(0.0f, 0.0f, 10.0f, -100001.0f, 0.0f, 10.0f, 10.0f, 10.0f, img, 0, 0, -1, -1, 255);
	vulkan_render_image_3d_dim(0.0f, 0.0f, 10.0f, 0.0f, NAN, 10.0f, 10.0f, 10.0f, img, 0, 0, -1, -1, 255);
	vulkan_render_image_3d_cross(img, img2,
				     0.0f, 0.0f, 10.0f, 0.0f, 0.0f, 10.0f, 10.0f, 10.0f,
				     0.0f, 0.0f, 100001.0f, 0.0f, 0.0f, 10.0f, 10.0f, 10.0f,
				     255);
	vulkan_render_image_add(0, 0, 20, 20, img, 0, 0, 20, 20, -10);
	vulkan_render_image_rule(NULL, rule_same, 255);
	vulkan_render_image_melt(src_full, NULL, 255);
	vulkan_render_image_cross(NULL, img2, 0, 0, 0, 0, 128);
	CHECK(vulkan_end() == 0);
	CHECK(vulkan_read_pixels(pixels) == 0);
	CHECK(pixels[5 * TEST_W + 5] == hal_make_pixel(255, 0, 0, 0));

	/* Clamping alpha/threshold > 255 and < 0 behaves identically to 255 and 0. */
	ref_clear(&rc);
	ref_transition(&rc, REF_KIND_RULE, src_full, rule_same, 255);
	CHECK(vulkan_begin() == 0);
	vulkan_render_image_rule(src_full, rule_same, 300);
	CHECK(vulkan_end() == 0);
	CHECK(vulkan_read_pixels(pixels) == 0);
	CHECK(compare_against_ref_2quads(pixels, &rc, 0, 0, 0, 0, 0, 0, 0, 0, 0,
					 0, 0, 0, 0, 0, 0, 0, 0, 0) <= 2);

	/* Degenerate quad1 in 3d_cross stays transparent while quad2 renders. */
	ref_clear(&rc);
	ref_cross_3d(&rc, img, img2,
		     10.0, 10.0, 10.0, 10.0, 10.0, 10.0, 10.0, 10.0,
		     20.0, 20.0, 60.0, 20.0, 20.0, 52.0, 60.0, 52.0,
		     128);
	CHECK(vulkan_begin() == 0);
	vulkan_render_image_3d_cross(img, img2,
				     10.0f, 10.0f, 10.0f, 10.0f, 10.0f, 10.0f, 10.0f, 10.0f,
				     20.0f, 20.0f, 60.0f, 20.0f, 20.0f, 52.0f, 60.0f, 52.0f,
				     128);
	CHECK(vulkan_end() == 0);
	CHECK(vulkan_read_pixels(pixels) == 0);
	CHECK(compare_against_ref_2quads(pixels, &rc, 1,
					 20.0, 20.0, 60.0, 20.0, 20.0, 52.0, 60.0, 52.0,
					 0, 0, 0, 0, 0, 0, 0, 0, 0) <= 4);

	for (k = 0; k < REF_KIND_COUNT; k++) {
		printf("ref comparison [%s]: max 2D diff=%d/255, max 3D diff=%d/255\n",
		       kind_names[k], max_2d_diff[k], max_3d_diff[k]);
	}

	free(pixels);
	ref_free(&rc);
	free_image(rule_large);
	free_image(rule_small);
	free_image(rule_same);
	free_image(src_small);
	free_image(src_full);
	free_image(img2);
	free_image(img);
	free_image(bg);
	vulkan_cleanup();
}

static void
test_against_cpu_drawimage(void)
{
	static const int alphas[6] = { 0, 1, 127, 128, 254, 255 };
	static const int pos_x[3] = { 0, 17, 108 };
	static const int pos_y[3] = { 0, 13, 76 };
	static const char *const kind_names[REF_KIND_COUNT] = {
		"normal", "add", "sub", "dim", "rule", "melt", "cross"
	};
	struct vkrender_host host;
	struct hal_image *cpu_dst;
	struct hal_image *bg;
	struct hal_image *img;
	struct hal_image *img2;
	struct hal_image *gentle1;
	struct hal_image *gentle2;
	struct hal_image *src_full;
	struct hal_image *rule_full;
	uint32_t *pixels;
	int max_2d_diff[REF_KIND_COUNT];
	int max_3d_diff[REF_KIND_COUNT];
	int k;
	int i;
	int p;
	int c;
	int d;

	memset(&host, 0, sizeof(host));
	CHECK(vulkan_init(&host, TEST_W, TEST_H, TEST_W, TEST_H) == 0);

	cpu_dst = make_image(TEST_W, TEST_H);
	bg = make_image(TEST_W, TEST_H);
	fill_bg_gradient(bg);
	img = make_image(48, 36);
	fill_gradient(img);
	img2 = make_image(40, 32);
	fill_gradient_alt(img2);
	gentle1 = make_image(48, 36);
	fill_gentle_gradient(gentle1, 0);
	gentle2 = make_image(48, 36);
	fill_gentle_gradient(gentle2, 1);
	src_full = make_image(TEST_W, TEST_H);
	fill_gradient(src_full);
	rule_full = make_image(TEST_W, TEST_H);
	fill_rule_pattern(rule_full);

	pixels = calloc((size_t)TEST_W * (size_t)TEST_H, sizeof(uint32_t));
	if (pixels == NULL)
		abort();

	for (k = 0; k < REF_KIND_COUNT; k++) {
		max_2d_diff[k] = 0;
		max_3d_diff[k] = 0;
	}

	/* 2D 1:1 normal, add, sub, dim vs CPU drawimage.h. */
	for (k = REF_KIND_NORMAL; k <= REF_KIND_DIM; k++) {
		for (i = 0; i < 6; i++) {
			for (p = 0; p < 3; p++) {
				int dx = pos_x[p];
				int dy = pos_y[p];
				int sl = 5;
				int st = 4;
				int sw = 32;
				int sh = 24;

				memcpy(cpu_dst->pixels, bg->pixels, (size_t)TEST_W * TEST_H * sizeof(hal_pixel_t));
				if (k == REF_KIND_NORMAL)
					cpu_draw_image_alpha(cpu_dst, dx, dy, img, sw, sh, sl, st, alphas[i]);
				else if (k == REF_KIND_ADD)
					cpu_draw_image_add(cpu_dst, dx, dy, img, sw, sh, sl, st, alphas[i]);
				else if (k == REF_KIND_SUB)
					cpu_draw_image_sub(cpu_dst, dx, dy, img, sw, sh, sl, st, alphas[i]);
				else
					cpu_draw_image_dim(cpu_dst, dx, dy, img, sw, sh, sl, st, alphas[i]);

				CHECK(vulkan_begin() == 0);
				vulkan_render_image_normal(0, 0, TEST_W, TEST_H, bg, 0, 0, TEST_W, TEST_H, 255);
				render_vk_single_2d(k, dx, dy, sw, sh, img, sl, st, sw, sh, alphas[i]);
				CHECK(vulkan_end() == 0);
				CHECK(vulkan_read_pixels(pixels) == 0);

				d = compare_against_cpu(pixels, cpu_dst, 0, 0, 0, 0, 0, 0, 0, 0, 0,
							0, 0, 0, 0, 0, 0, 0, 0, 0);
				if (d > max_2d_diff[k])
					max_2d_diff[k] = d;
				CHECK(d <= 2);
			}

			/* 3D parallelograms, src_left=0, gentle gradient vs CPU drawimage.h. */
			{
				struct {
					float x1, y1, x2, y2, x3, y3, x4, y4;
				} pc[2] = {
					{ 12.0f, 10.0f, 76.0f, 10.0f, 12.0f, 58.0f, 76.0f, 58.0f },
					{ 36.0f, 14.0f, 88.0f, 26.0f, 24.0f, 56.0f, 76.0f, 68.0f }
				};

				for (c = 0; c < 2; c++) {
					memcpy(cpu_dst->pixels, bg->pixels, (size_t)TEST_W * TEST_H * sizeof(hal_pixel_t));
					if (k == REF_KIND_NORMAL) {
						cpu_draw_image_3d_alpha(cpu_dst,
									pc[c].x1, pc[c].y1, pc[c].x2, pc[c].y2,
									pc[c].x3, pc[c].y3, pc[c].x4, pc[c].y4,
									gentle1, 0, 0, gentle1->width, gentle1->height,
									alphas[i]);
					} else if (k == REF_KIND_ADD) {
						cpu_draw_image_3d_add(cpu_dst,
								      pc[c].x1, pc[c].y1, pc[c].x2, pc[c].y2,
								      pc[c].x3, pc[c].y3, pc[c].x4, pc[c].y4,
								      gentle1, 0, 0, gentle1->width, gentle1->height,
								      alphas[i]);
					} else if (k == REF_KIND_SUB) {
						cpu_draw_image_3d_sub(cpu_dst,
								      pc[c].x1, pc[c].y1, pc[c].x2, pc[c].y2,
								      pc[c].x3, pc[c].y3, pc[c].x4, pc[c].y4,
								      gentle1, 0, 0, gentle1->width, gentle1->height,
								      alphas[i]);
					} else {
						cpu_draw_image_3d_dim(cpu_dst,
								      pc[c].x1, pc[c].y1, pc[c].x2, pc[c].y2,
								      pc[c].x3, pc[c].y3, pc[c].x4, pc[c].y4,
								      gentle1, 0, 0, gentle1->width, gentle1->height,
								      alphas[i]);
					}

					CHECK(vulkan_begin() == 0);
					vulkan_render_image_normal(0, 0, TEST_W, TEST_H, bg, 0, 0, TEST_W, TEST_H, 255);
					render_vk_single_3d(k,
							    pc[c].x1, pc[c].y1, pc[c].x2, pc[c].y2,
							    pc[c].x3, pc[c].y3, pc[c].x4, pc[c].y4,
							    gentle1, 0, 0, gentle1->width, gentle1->height,
							    alphas[i]);
					CHECK(vulkan_end() == 0);
					CHECK(vulkan_read_pixels(pixels) == 0);

					d = compare_against_cpu(pixels, cpu_dst, 1,
								pc[c].x1, pc[c].y1, pc[c].x2, pc[c].y2,
								pc[c].x3, pc[c].y3, pc[c].x4, pc[c].y4,
								0, 0, 0, 0, 0, 0, 0, 0, 0);
					if (d > max_3d_diff[k])
						max_3d_diff[k] = d;
					CHECK(d <= 4);
				}
			}
		}
	}

	/* Rule and melt: image size == screen size vs CPU drawimage.h. */
	for (i = 0; i < 6; i++) {
		memcpy(cpu_dst->pixels, bg->pixels, (size_t)TEST_W * TEST_H * sizeof(hal_pixel_t));
		cpu_draw_image_rule(cpu_dst, src_full, rule_full, alphas[i]);
		CHECK(vulkan_begin() == 0);
		vulkan_render_image_normal(0, 0, TEST_W, TEST_H, bg, 0, 0, TEST_W, TEST_H, 255);
		vulkan_render_image_rule(src_full, rule_full, alphas[i]);
		CHECK(vulkan_end() == 0);
		CHECK(vulkan_read_pixels(pixels) == 0);
		d = compare_against_cpu(pixels, cpu_dst, 0, 0, 0, 0, 0, 0, 0, 0, 0,
					0, 0, 0, 0, 0, 0, 0, 0, 0);
		if (d > max_2d_diff[REF_KIND_RULE])
			max_2d_diff[REF_KIND_RULE] = d;
		CHECK(d <= 2);

		memcpy(cpu_dst->pixels, bg->pixels, (size_t)TEST_W * TEST_H * sizeof(hal_pixel_t));
		cpu_draw_image_melt(cpu_dst, src_full, rule_full, alphas[i]);
		CHECK(vulkan_begin() == 0);
		vulkan_render_image_normal(0, 0, TEST_W, TEST_H, bg, 0, 0, TEST_W, TEST_H, 255);
		vulkan_render_image_melt(src_full, rule_full, alphas[i]);
		CHECK(vulkan_end() == 0);
		CHECK(vulkan_read_pixels(pixels) == 0);
		d = compare_against_cpu(pixels, cpu_dst, 0, 0, 0, 0, 0, 0, 0, 0, 0,
					0, 0, 0, 0, 0, 0, 0, 0, 0);
		if (d > max_2d_diff[REF_KIND_MELT])
			max_2d_diff[REF_KIND_MELT] = d;
		CHECK(d <= 2);
	}

	/* Cross 2D (all images / offsets) and 3D cross (parallelograms, gentle gradients) vs CPU drawimage.h. */
	for (i = 0; i < 6; i++) {
		static const int c_x1[3] = { 0, 17, -12 };
		static const int c_y1[3] = { 0, 13, 15 };
		static const int c_x2[3] = { 0, 29, 40 };
		static const int c_y2[3] = { 0, 21, -10 };
		struct {
			float s1_x1, s1_y1, s1_x2, s1_y2, s1_x3, s1_y3, s1_x4, s1_y4;
			float s2_x1, s2_y1, s2_x2, s2_y2, s2_x3, s2_y3, s2_x4, s2_y4;
		} cc[2] = {
			{ 8.0f, 8.0f, 80.0f, 8.0f, 8.0f, 62.0f, 80.0f, 62.0f,
			  34.0f, 24.0f, 70.0f, 24.0f, 34.0f, 54.0f, 70.0f, 54.0f },
			{ 26.0f, 12.0f, 82.0f, 24.0f, 16.0f, 56.0f, 72.0f, 68.0f,
			  44.0f, 16.0f, 92.0f, 8.0f, 54.0f, 64.0f, 102.0f, 56.0f }
		};

		for (p = 0; p < 3; p++) {
			memcpy(cpu_dst->pixels, bg->pixels, (size_t)TEST_W * TEST_H * sizeof(hal_pixel_t));
			cpu_draw_image_cross(cpu_dst, img, img2, c_x1[p], c_y1[p], c_x2[p], c_y2[p], alphas[i]);

			CHECK(vulkan_begin() == 0);
			vulkan_render_image_normal(0, 0, TEST_W, TEST_H, bg, 0, 0, TEST_W, TEST_H, 255);
			vulkan_render_image_cross(img, img2, c_x1[p], c_y1[p], c_x2[p], c_y2[p], alphas[i]);
			CHECK(vulkan_end() == 0);
			CHECK(vulkan_read_pixels(pixels) == 0);

			d = compare_against_cpu(pixels, cpu_dst, 0, 0, 0, 0, 0, 0, 0, 0, 0,
						0, 0, 0, 0, 0, 0, 0, 0, 0);
			if (d > max_2d_diff[REF_KIND_CROSS])
				max_2d_diff[REF_KIND_CROSS] = d;
			CHECK(d <= 2);
		}

		for (c = 0; c < 2; c++) {
			memcpy(cpu_dst->pixels, bg->pixels, (size_t)TEST_W * TEST_H * sizeof(hal_pixel_t));
			cpu_draw_image_3d_cross(cpu_dst, gentle1, gentle2,
						cc[c].s1_x1, cc[c].s1_y1, cc[c].s1_x2, cc[c].s1_y2,
						cc[c].s1_x3, cc[c].s1_y3, cc[c].s1_x4, cc[c].s1_y4,
						cc[c].s2_x1, cc[c].s2_y1, cc[c].s2_x2, cc[c].s2_y2,
						cc[c].s2_x3, cc[c].s2_y3, cc[c].s2_x4, cc[c].s2_y4,
						alphas[i]);

			CHECK(vulkan_begin() == 0);
			vulkan_render_image_normal(0, 0, TEST_W, TEST_H, bg, 0, 0, TEST_W, TEST_H, 255);
			vulkan_render_image_3d_cross(gentle1, gentle2,
						     cc[c].s1_x1, cc[c].s1_y1, cc[c].s1_x2, cc[c].s1_y2,
						     cc[c].s1_x3, cc[c].s1_y3, cc[c].s1_x4, cc[c].s1_y4,
						     cc[c].s2_x1, cc[c].s2_y1, cc[c].s2_x2, cc[c].s2_y2,
						     cc[c].s2_x3, cc[c].s2_y3, cc[c].s2_x4, cc[c].s2_y4,
						     alphas[i]);
			CHECK(vulkan_end() == 0);
			CHECK(vulkan_read_pixels(pixels) == 0);

			d = compare_against_cpu(pixels, cpu_dst, 1,
						cc[c].s1_x1, cc[c].s1_y1, cc[c].s1_x2, cc[c].s1_y2,
						cc[c].s1_x3, cc[c].s1_y3, cc[c].s1_x4, cc[c].s1_y4,
						1,
						cc[c].s2_x1, cc[c].s2_y1, cc[c].s2_x2, cc[c].s2_y2,
						cc[c].s2_x3, cc[c].s2_y3, cc[c].s2_x4, cc[c].s2_y4);
			if (d > max_3d_diff[REF_KIND_CROSS])
				max_3d_diff[REF_KIND_CROSS] = d;
			CHECK(d <= 4);
		}
	}

	for (k = 0; k < REF_KIND_COUNT; k++) {
		printf("cpu comparison [%s]: max 2D diff=%d/255, max 3D diff=%d/255\n",
		       kind_names[k], max_2d_diff[k], max_3d_diff[k]);
	}

	free(pixels);
	free_image(rule_full);
	free_image(src_full);
	free_image(gentle2);
	free_image(gentle1);
	free_image(img2);
	free_image(img);
	free_image(bg);
	free_image(cpu_dst);
	vulkan_cleanup();
}

static void
test_uploads_and_lifetimes(void)
{
	struct vkrender_host host;
	struct vkdraw_stats before;
	struct vkdraw_stats after;
	struct vkrender_frame report;
	struct hal_image *img;
	struct hal_image *oversized;
	struct vkrender_ctx *ctx;
	uint32_t *pixels;
	int i;

	memset(&host, 0, sizeof(host));
	CHECK(vulkan_init(&host, TEST_W, TEST_H, TEST_W, TEST_H) == 0);

	pixels = calloc((size_t)TEST_W * (size_t)TEST_H, sizeof(uint32_t));
	if (pixels == NULL)
		abort();

	/* 1. Drawing the same image 5 times in one frame copies once and creates 1 VkImage. */
	img = make_image(16, 16);
	fill_solid(img, 255, 200, 40, 20);
	vkdraw_get_stats(&before);
	CHECK(vulkan_begin() == 0);
	for (i = 0; i < 5; i++)
		vulkan_render_image_normal(i * 16, 0, 16, 16, img, 0, 0, 16, 16, 255);
	CHECK(vulkan_end() == 0);
	vkdraw_get_stats(&after);
	CHECK(after.copy_count - before.copy_count == 1U);
	CHECK(after.image_create_count - before.image_create_count == 1U);
	CHECK(img->need_upload == false);

	/* 2. Updating a fresh image mid-frame copies twice and creates 2 VkImages. */
	free_image(img);
	img = make_image(16, 16);
	fill_solid(img, 255, 10, 220, 30);
	hal_notify_image_update(img);
	vkdraw_get_stats(&before);
	CHECK(vulkan_begin() == 0);
	vulkan_render_image_normal(0, 0, 16, 16, img, 0, 0, 16, 16, 255);
	fill_solid(img, 255, 30, 50, 240);
	hal_notify_image_update(img);
	vulkan_render_image_normal(32, 0, 16, 16, img, 0, 0, 16, 16, 255);
	CHECK(vulkan_end() == 0);
	vkdraw_get_stats(&after);
	CHECK(after.copy_count - before.copy_count == 2U);
	CHECK(after.image_create_count - before.image_create_count == 2U);
	CHECK(vulkan_read_pixels(pixels) == 0);
	CHECK(hal_get_pixel_g(pixels[8 * TEST_W + 8]) >= 218);
	CHECK(hal_get_pixel_b(pixels[8 * TEST_W + 40]) >= 238);

	/* 3. Destroying an image immediately after drawing (before vulkan_end) keeps the frame valid. */
	CHECK(vulkan_begin() == 0);
	vulkan_render_image_normal(0, 0, 16, 16, img, 0, 0, 16, 16, 255);
	free_image(img);
	img = NULL;
	CHECK(vulkan_end() == 0);
	CHECK(vulkan_read_pixels(pixels) == 0);
	CHECK(hal_get_pixel_b(pixels[8 * TEST_W + 8]) >= 238);

	/* 4. Oversized image exceeds maxImageDimension2D -> warning and skipped without crashing. */
	ctx = vkrender_context();
	oversized = make_image(1, 1);
	oversized->width = (int)ctx->max_image_dim + 1;
	oversized->height = 1;
	warn_count = 0;
	CHECK(vulkan_begin() == 0);
	vulkan_render_image_normal(0, 0, 16, 16, oversized, 0, 0, 16, 16, 255);
	CHECK(vulkan_end() == 0);
	CHECK(warn_count == 1);
	oversized->width = 1;
	free_image(oversized);

	/* 5. Draw limit (65536) drops extra draws and logs a warning once. */
	img = make_image(4, 4);
	fill_solid(img, 255, 120, 180, 90);
	warn_count = 0;
	CHECK(vulkan_begin() == 0);
	for (i = 0; i < 65540; i++)
		vulkan_render_image_normal(0, 0, 4, 4, img, 0, 0, 4, 4, 255);
	CHECK(vulkan_end() == 0);
	CHECK(warn_count == 1);
	free_image(img);

	/* 6. Zero resize drops frame, resizing back renders again. */
	CHECK(vulkan_resize(0, 0) == 0);
	CHECK(vulkan_begin() == 0);
	CHECK(vulkan_end() == 0);
	vulkan_frame_report(&report);
	CHECK(report.outcome == VKRENDER_DROPPED);
	CHECK(vulkan_resize(TEST_W, TEST_H) == 0);
	vulkan_set_viewport(0, 0, TEST_W, TEST_H);

	/* 6. Image destroyed after vulkan_cleanup() frees cleanly without device calls. */
	img = make_image(8, 8);
	fill_solid(img, 255, 255, 255, 255);
	CHECK(vulkan_begin() == 0);
	vulkan_render_image_normal(0, 0, 8, 8, img, 0, 0, 8, 8, 255);
	CHECK(vulkan_end() == 0);
	vulkan_cleanup();
	free_image(img);

	free(pixels);
}

/* Fault-injection and call-counting state for frame/failure tests. */
struct test_hooks {
	uint64_t instance_create_count;
	uint64_t device_create_count;
	uint64_t submit_calls;
	uint64_t present_calls;
	uint64_t wait_fence_calls;
	uint64_t device_wait_idle_calls;
	VkResult acquire_inject;
	VkResult present_inject;
	VkResult submit_inject;
	VkResult wait_inject;
	int wait_sticky;
	int queue_lost;
	void (*on_wait_fences)(void);
};

static struct test_hooks hooks;

static void
reset_hooks(void)
{
	memset(&hooks, 0, sizeof(hooks));
	hooks.acquire_inject = VK_SUCCESS;
	hooks.present_inject = VK_SUCCESS;
	hooks.submit_inject = VK_SUCCESS;
	hooks.wait_inject = VK_SUCCESS;
}

static VkResult
hook_create_instance(
	const VkInstanceCreateInfo *info,
	const VkAllocationCallbacks *alloc,
	VkInstance *instance)
{
	hooks.instance_create_count++;
	return vkCreateInstance(info, alloc, instance);
}

static VkResult
hook_create_device(
	VkPhysicalDevice physical,
	const VkDeviceCreateInfo *info,
	const VkAllocationCallbacks *alloc,
	VkDevice *device)
{
	hooks.device_create_count++;
	return vkCreateDevice(physical, info, alloc, device);
}

static VkResult
hook_acquire_next_image(
	VkDevice device,
	VkSwapchainKHR swapchain,
	uint64_t timeout,
	VkSemaphore semaphore,
	VkFence fence,
	uint32_t *image_index)
{
	VkResult injected;

	if (hooks.acquire_inject != VK_SUCCESS) {
		injected = hooks.acquire_inject;
		hooks.acquire_inject = VK_SUCCESS;
		return injected;
	}

	return vkAcquireNextImageKHR(device, swapchain, timeout, semaphore, fence, image_index);
}

static VkResult
hook_queue_present(
	VkQueue queue,
	const VkPresentInfoKHR *present_info)
{
	VkResult injected;

	hooks.present_calls++;
	if (hooks.present_inject != VK_SUCCESS) {
		injected = hooks.present_inject;
		hooks.present_inject = VK_SUCCESS;
		if (injected == VK_SUBOPTIMAL_KHR) {
			(void)vkQueuePresentKHR(queue, present_info);
		}
		return injected;
	}

	return vkQueuePresentKHR(queue, present_info);
}

static VkResult
hook_queue_submit(
	VkQueue queue,
	uint32_t submit_count,
	const VkSubmitInfo *submits,
	VkFence fence)
{
	VkResult injected;

	hooks.submit_calls++;
	if (hooks.submit_inject != VK_SUCCESS) {
		injected = hooks.submit_inject;
		hooks.submit_inject = VK_SUCCESS;
		return injected;
	}

	return vkQueueSubmit(queue, submit_count, submits, fence);
}

static VkResult
hook_wait_for_fences(
	VkDevice device,
	uint32_t fence_count,
	const VkFence *fences,
	VkBool32 wait_all,
	uint64_t timeout)
{
	VkResult injected;

	hooks.wait_fence_calls++;
	if (hooks.on_wait_fences != NULL)
		hooks.on_wait_fences();
	if (hooks.wait_inject != VK_SUCCESS) {
		injected = hooks.wait_inject;
		if (hooks.wait_sticky == 0)
			hooks.wait_inject = VK_SUCCESS;
		return injected;
	}

	return vkWaitForFences(device, fence_count, fences, wait_all, timeout);
}

static VkResult
hook_queue_wait_idle(
	VkQueue queue)
{
	if (hooks.queue_lost != 0)
		return VK_ERROR_DEVICE_LOST;

	return vkQueueWaitIdle(queue);
}

static VkResult
hook_device_wait_idle(
	VkDevice device)
{
	hooks.device_wait_idle_calls++;
	return vkDeviceWaitIdle(device);
}

static void
install_hooks(void)
{
	struct vkrender_ops ops;

	memset(&ops, 0, sizeof(ops));
	ops.acquire_next_image = hook_acquire_next_image;
	ops.queue_present = hook_queue_present;
	ops.queue_submit = hook_queue_submit;
	ops.wait_for_fences = hook_wait_for_fences;
	ops.queue_wait_idle = hook_queue_wait_idle;
	ops.device_wait_idle = hook_device_wait_idle;
	ops.create_instance = hook_create_instance;
	ops.create_device = hook_create_device;
	vkrender_set_ops(&ops);
}

static int
create_headless_surface(
	void *context,
	VkInstance instance,
	VkSurfaceKHR *surface)
{
	PFN_vkCreateHeadlessSurfaceEXT fn;
	VkHeadlessSurfaceCreateInfoEXT info;
	VkResult result;

	UNUSED_PARAMETER(context);

	fn = (PFN_vkCreateHeadlessSurfaceEXT)(void *)vkGetInstanceProcAddr(instance,
									    "vkCreateHeadlessSurfaceEXT");
	if (fn == NULL)
		return ENOTSUP;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT;
	result = fn(instance, &info, NULL, surface);
	if (result != VK_SUCCESS)
		return EIO;

	return 0;
}

static uint64_t
now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000U + (uint64_t)(ts.tv_nsec / 1000000);
}

static void
test_frame_skip_and_swapchain_drops(void)
{
	static const char *const surface_exts[2] = {
		VK_KHR_SURFACE_EXTENSION_NAME,
		VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME
	};
	struct vkrender_host host;
	struct vkrender_frame report;
	struct vkdraw_stats s0;
	struct vkdraw_stats s1;
	struct hal_image *img;
	struct hal_image *img2;
	uint32_t *pixels;
	uint64_t prev_submits;
	uint64_t prev_presents;

	reset_hooks();
	install_hooks();

	/* Part A: Headless swapchain tests (skip, viewport, resize, acquire OUT_OF_DATE/TIMEOUT, present failures). */
	memset(&host, 0, sizeof(host));
	host.extensions = surface_exts;
	host.extension_count = 2U;
	host.create_surface = create_headless_surface;
	CHECK(vulkan_init(&host, TEST_W, TEST_H, TEST_W, TEST_H) == 0);

	img = make_image(24, 24);
	fill_solid(img, 255, 180, 40, 20);
	hal_notify_image_update(img);

	img2 = make_image(24, 24);
	fill_solid(img2, 255, 30, 200, 90);
	hal_notify_image_update(img2);

	/* Frame 1: drawn and presented -> SHOWN. */
	CHECK(vulkan_begin() == 0);
	vulkan_render_image_normal(0, 0, 24, 24, img, 0, 0, 24, 24, 255);
	CHECK(vulkan_end() == 0);
	vulkan_frame_report(&report);
	CHECK(report.outcome == VKRENDER_SHOWN);
	CHECK(hooks.submit_calls == 1U);
	CHECK(hooks.present_calls == 1U);
	CHECK(img->need_upload == false);

	/* Frame 2: identical draw -> SKIPPED, submit and present counts unchanged. */
	CHECK(vulkan_begin() == 0);
	vulkan_render_image_normal(0, 0, 24, 24, img, 0, 0, 24, 24, 255);
	CHECK(vulkan_end() == 0);
	vulkan_frame_report(&report);
	CHECK(report.outcome == VKRENDER_SKIPPED);
	CHECK(hooks.submit_calls == 1U);
	CHECK(hooks.present_calls == 1U);

	/* Frame 3: setting the exact same viewport keeps frame skipped. */
	vulkan_set_viewport(0, 0, TEST_W, TEST_H);
	CHECK(vulkan_begin() == 0);
	vulkan_render_image_normal(0, 0, 24, 24, img, 0, 0, 24, 24, 255);
	CHECK(vulkan_end() == 0);
	vulkan_frame_report(&report);
	CHECK(report.outcome == VKRENDER_SKIPPED);
	CHECK(hooks.submit_calls == 1U);

	/* Frame 4: changing only viewport forces redraw. */
	vulkan_set_viewport(4, 4, TEST_W - 8, TEST_H - 8);
	CHECK(vulkan_begin() == 0);
	vulkan_render_image_normal(0, 0, 24, 24, img, 0, 0, 24, 24, 255);
	CHECK(vulkan_end() == 0);
	vulkan_frame_report(&report);
	CHECK(report.outcome == VKRENDER_SHOWN);
	CHECK(hooks.submit_calls == 2U);

	/* Frame 5: identical draw at new viewport is skipped again. */
	CHECK(vulkan_begin() == 0);
	vulkan_render_image_normal(0, 0, 24, 24, img, 0, 0, 24, 24, 255);
	CHECK(vulkan_end() == 0);
	vulkan_frame_report(&report);
	CHECK(report.outcome == VKRENDER_SKIPPED);
	CHECK(hooks.submit_calls == 2U);

	/* Frame 6: window resize invalidates skip and redraws. */
	CHECK(vulkan_resize(TEST_W + 16, TEST_H + 16) == 0);
	vulkan_set_viewport(0, 0, TEST_W + 16, TEST_H + 16);
	CHECK(vulkan_begin() == 0);
	vulkan_render_image_normal(0, 0, 24, 24, img, 0, 0, 24, 24, 255);
	CHECK(vulkan_end() == 0);
	vulkan_frame_report(&report);
	CHECK(report.outcome == VKRENDER_SHOWN);
	CHECK(hooks.submit_calls == 3U);

	/* Frame 7: image updated, acquire returns OUT_OF_DATE -> DROPPED and upload kept pending. */
	fill_solid(img, 255, 60, 120, 240);
	hal_notify_image_update(img);
	vkdraw_get_stats(&s0);
	hooks.acquire_inject = VK_ERROR_OUT_OF_DATE_KHR;
	CHECK(vulkan_begin() == 0);
	vulkan_render_image_normal(0, 0, 24, 24, img, 0, 0, 24, 24, 255);
	CHECK(vulkan_end() == 0);
	vulkan_frame_report(&report);
	vkdraw_get_stats(&s1);
	CHECK(report.outcome == VKRENDER_DROPPED);
	CHECK(img->need_upload == true);
	CHECK(s1.copy_count == s0.copy_count);

	/* Frame 8: next frame rebuilds swapchain and re-queues the dropped upload. */
	CHECK(vulkan_begin() == 0);
	vulkan_render_image_normal(0, 0, 24, 24, img, 0, 0, 24, 24, 255);
	CHECK(vulkan_end() == 0);
	vulkan_frame_report(&report);
	vkdraw_get_stats(&s1);
	CHECK(report.outcome == VKRENDER_SHOWN);
	CHECK(img->need_upload == false);
	CHECK(s1.copy_count == s0.copy_count + 1U);

	/* Frame 9: a changed draw reaches acquire; TIMEOUT drops and invalidates skip. */
	hooks.acquire_inject = VK_TIMEOUT;
	CHECK(vulkan_begin() == 0);
	vulkan_render_image_normal(2, 0, 24, 24, img, 0, 0, 24, 24, 255);
	CHECK(vulkan_end() == 0);
	vulkan_frame_report(&report);
	CHECK(report.outcome == VKRENDER_DROPPED);
	CHECK(report.timed_out == true);

	/* Frame 10: identical draw after TIMEOUT drop is NOT skipped. */
	prev_submits = hooks.submit_calls;
	CHECK(vulkan_begin() == 0);
	vulkan_render_image_normal(2, 0, 24, 24, img, 0, 0, 24, 24, 255);
	CHECK(vulkan_end() == 0);
	vulkan_frame_report(&report);
	CHECK(report.outcome == VKRENDER_SHOWN);
	CHECK(hooks.submit_calls == prev_submits + 1U);

	/* Frame 11: present SUBOPTIMAL invalidates frame skip for the next frame. */
	hooks.present_inject = VK_SUBOPTIMAL_KHR;
	CHECK(vulkan_begin() == 0);
	vulkan_render_image_normal(0, 0, 24, 24, img2, 0, 0, 24, 24, 255);
	CHECK(vulkan_end() == 0);
	vulkan_frame_report(&report);
	CHECK(report.outcome == VKRENDER_SHOWN);

	/* Frame 12: identical draw after SUBOPTIMAL is NOT skipped. */
	prev_submits = hooks.submit_calls;
	CHECK(vulkan_begin() == 0);
	vulkan_render_image_normal(0, 0, 24, 24, img2, 0, 0, 24, 24, 255);
	CHECK(vulkan_end() == 0);
	vulkan_frame_report(&report);
	CHECK(report.outcome == VKRENDER_SHOWN);
	CHECK(hooks.submit_calls == prev_submits + 1U);

	/* Frame 13: a changed draw reaches present; OUT_OF_DATE drops and invalidates frame skip. */
	hooks.present_inject = VK_ERROR_OUT_OF_DATE_KHR;
	CHECK(vulkan_begin() == 0);
	vulkan_render_image_normal(6, 0, 24, 24, img2, 0, 0, 24, 24, 255);
	CHECK(vulkan_end() == 0);
	vulkan_frame_report(&report);
	CHECK(report.outcome == VKRENDER_DROPPED);

	/* Frame 14: identical draw after present OUT_OF_DATE is NOT skipped. */
	prev_submits = hooks.submit_calls;
	CHECK(vulkan_begin() == 0);
	vulkan_render_image_normal(6, 0, 24, 24, img2, 0, 0, 24, 24, 255);
	CHECK(vulkan_end() == 0);
	vulkan_frame_report(&report);
	CHECK(report.outcome == VKRENDER_SHOWN);
	CHECK(hooks.submit_calls == prev_submits + 1U);

	/* Frame 15: a changed draw reaches present; surface lost triggers 1st recovery cleanly. */
	hooks.present_inject = VK_ERROR_SURFACE_LOST_KHR;
	CHECK(vulkan_begin() == 0);
	vulkan_render_image_normal(4, 0, 24, 24, img2, 0, 0, 24, 24, 255);
	CHECK(vulkan_end() == 0);
	vulkan_frame_report(&report);
	CHECK(report.outcome == VKRENDER_DROPPED);
	CHECK(hooks.device_create_count == 2U);
	CHECK(hooks.instance_create_count == 1U);

	/* Frame 16: identical draw after recovery re-uploads img2 even with need_upload == false. */
	vkdraw_get_stats(&s0);
	prev_presents = hooks.present_calls;
	CHECK(vulkan_begin() == 0);
	vulkan_render_image_normal(4, 0, 24, 24, img2, 0, 0, 24, 24, 255);
	CHECK(vulkan_end() == 0);
	vulkan_frame_report(&report);
	vkdraw_get_stats(&s1);
	CHECK(report.outcome == VKRENDER_SHOWN);
	CHECK(s1.copy_count == s0.copy_count + 1U);
	CHECK(hooks.present_calls == prev_presents + 1U);

	/* Frame 17: identical draw is skipped again on the recovered device. */
	prev_submits = hooks.submit_calls;
	CHECK(vulkan_begin() == 0);
	vulkan_render_image_normal(4, 0, 24, 24, img2, 0, 0, 24, 24, 255);
	CHECK(vulkan_end() == 0);
	vulkan_frame_report(&report);
	CHECK(report.outcome == VKRENDER_SKIPPED);
	CHECK(hooks.submit_calls == prev_submits);

	free_image(img2);
	free_image(img);
	vulkan_cleanup();

	/* Part B: Off-screen identical-frame skip and dropped upload pixel verification. */
	reset_hooks();
	memset(&host, 0, sizeof(host));
	CHECK(vulkan_init(&host, TEST_W, TEST_H, TEST_W, TEST_H) == 0);

	pixels = calloc((size_t)TEST_W * (size_t)TEST_H, sizeof(uint32_t));
	if (pixels == NULL)
		abort();

	img = make_image(24, 24);
	fill_solid(img, 255, 210, 80, 40);

	CHECK(vulkan_begin() == 0);
	vulkan_render_image_normal(8, 8, 24, 24, img, 0, 0, 24, 24, 255);
	CHECK(vulkan_end() == 0);
	vulkan_frame_report(&report);
	CHECK(report.outcome == VKRENDER_SHOWN);
	CHECK(hooks.submit_calls == 1U);

	/* Identical off-screen frame skips submit. */
	CHECK(vulkan_begin() == 0);
	vulkan_render_image_normal(8, 8, 24, 24, img, 0, 0, 24, 24, 255);
	CHECK(vulkan_end() == 0);
	vulkan_frame_report(&report);
	CHECK(report.outcome == VKRENDER_SKIPPED);
	CHECK(hooks.submit_calls == 1U);

	/* Dropping a frame with a fresh image (even without need_upload) re-uploads on the next valid frame. */
	img2 = make_image(20, 20);
	fill_solid(img2, 255, 15, 235, 65);
	CHECK(vulkan_resize(0, 0) == 0);
	CHECK(vulkan_begin() == 0);
	vulkan_render_image_normal(40, 12, 20, 20, img2, 0, 0, 20, 20, 255);
	CHECK(vulkan_end() == 0);
	vulkan_frame_report(&report);
	CHECK(report.outcome == VKRENDER_DROPPED);

	CHECK(vulkan_resize(TEST_W, TEST_H) == 0);
	vulkan_set_viewport(0, 0, TEST_W, TEST_H);
	CHECK(vulkan_begin() == 0);
	vulkan_render_image_normal(8, 8, 24, 24, img, 0, 0, 24, 24, 255);
	vulkan_render_image_normal(40, 12, 20, 20, img2, 0, 0, 20, 20, 255);
	CHECK(vulkan_end() == 0);
	vulkan_frame_report(&report);
	CHECK(report.outcome == VKRENDER_SHOWN);
	CHECK(vulkan_read_pixels(pixels) == 0);
	CHECK(hal_get_pixel_r(pixels[16 * TEST_W + 16]) >= 208);
	CHECK(hal_get_pixel_g(pixels[20 * TEST_W + 48]) >= 233);

	free(pixels);
	free_image(img2);
	free_image(img);
	vulkan_cleanup();
	vkrender_set_ops(NULL);
}

static void
test_submit_failure_and_reupload(void)
{
	struct vkrender_host host;
	struct vkrender_frame report;
	struct hal_image *bg;
	struct hal_image *fg;
	uint32_t *pixels;
	uint64_t t0;
	uint64_t elapsed;

	reset_hooks();
	install_hooks();

	memset(&host, 0, sizeof(host));
	CHECK(vulkan_init(&host, TEST_W, TEST_H, TEST_W, TEST_H) == 0);

	pixels = calloc((size_t)TEST_W * (size_t)TEST_H, sizeof(uint32_t));
	if (pixels == NULL)
		abort();

	bg = make_image(TEST_W, TEST_H);
	fill_solid(bg, 255, 20, 30, 180);

	/* Frame 1: establish bg on device 1 (need_upload becomes false). */
	CHECK(vulkan_begin() == 0);
	vulkan_render_image_normal(0, 0, TEST_W, TEST_H, bg, 0, 0, TEST_W, TEST_H, 255);
	CHECK(vulkan_end() == 0);
	CHECK(bg->need_upload == false);

	/* Frame 2: queue fg upload and inject non-lost submit failure (OUT_OF_DEVICE_MEMORY). */
	fg = make_image(32, 32);
	fill_solid(fg, 255, 40, 240, 50);
	hal_notify_image_update(fg);

	hooks.queue_lost = 0;
	hooks.submit_inject = VK_ERROR_OUT_OF_DEVICE_MEMORY;
	t0 = now_ms();
	CHECK(vulkan_begin() == 0);
	vulkan_render_image_normal(0, 0, TEST_W, TEST_H, bg, 0, 0, TEST_W, TEST_H, 255);
	vulkan_render_image_normal(16, 16, 32, 32, fg, 0, 0, 32, 32, 255);
	CHECK(vulkan_end() == 0);
	elapsed = now_ms() - t0;
	vulkan_frame_report(&report);
	CHECK(report.outcome == VKRENDER_DROPPED);
	CHECK(elapsed < 1000U);
	CHECK(hooks.device_create_count == 2U);
	CHECK(hooks.instance_create_count == 1U);
	CHECK(fg->need_upload == true);

	/* Frame 3: redraws on recovered device; both bg and dropped fg upload must appear. */
	CHECK(vulkan_begin() == 0);
	vulkan_render_image_normal(0, 0, TEST_W, TEST_H, bg, 0, 0, TEST_W, TEST_H, 255);
	vulkan_render_image_normal(16, 16, 32, 32, fg, 0, 0, 32, 32, 255);
	CHECK(vulkan_end() == 0);
	vulkan_frame_report(&report);
	CHECK(report.outcome == VKRENDER_SHOWN);
	CHECK(fg->need_upload == false);
	CHECK(vulkan_read_pixels(pixels) == 0);
	CHECK(hal_get_pixel_b(pixels[4 * TEST_W + 4]) >= 178);
	CHECK(hal_get_pixel_g(pixels[24 * TEST_W + 24]) >= 238);

	free(pixels);
	free_image(fg);
	free_image(bg);
	vulkan_cleanup();
	vkrender_set_ops(NULL);
}

static void
test_two_failures_matrix(void)
{
	struct vkrender_host host;
	struct vkrender_frame report;
	struct hal_image *img;
	int first_lost;
	int second_lost;
	int f;

	for (first_lost = 0; first_lost <= 1; first_lost++) {
		for (second_lost = 0; second_lost <= 1; second_lost++) {
			reset_hooks();
			install_hooks();

			memset(&host, 0, sizeof(host));
			CHECK(vulkan_init(&host, TEST_W, TEST_H, TEST_W, TEST_H) == 0);

			img = make_image(16, 16);
			fill_solid(img, 255, 100, 150, 200);

			/* First failure: submit OOM (non-lost) or DEVICE_LOST. */
			hooks.queue_lost = first_lost;
			hooks.submit_inject = first_lost != 0 ?
					      VK_ERROR_DEVICE_LOST :
					      VK_ERROR_OUT_OF_DEVICE_MEMORY;
			CHECK(vulkan_begin() == 0);
			vulkan_render_image_normal(0, 0, 16, 16, img, 0, 0, 16, 16, 255);
			CHECK(vulkan_end() == 0);
			vulkan_frame_report(&report);
			CHECK(report.outcome == VKRENDER_DROPPED);
			CHECK(hooks.device_create_count == 2U);
			CHECK(hooks.instance_create_count == 1U);
			hooks.queue_lost = 0;

			/* 100 successful frames in between must not reset the recovery budget. */
			for (f = 0; f < 100; f++) {
				CHECK(vulkan_begin() == 0);
				vulkan_render_image_normal(f % 64, 0, 16, 16, img, 0, 0, 16, 16, 255);
				CHECK(vulkan_end() == 0);
				vulkan_frame_report(&report);
				CHECK(report.outcome == VKRENDER_SHOWN);
			}

			/* Second failure: must return EIO without recreating instance or device. */
			hooks.queue_lost = second_lost;
			hooks.submit_inject = second_lost != 0 ?
					      VK_ERROR_DEVICE_LOST :
					      VK_ERROR_OUT_OF_DEVICE_MEMORY;
			CHECK(vulkan_begin() == 0);
			vulkan_render_image_normal(96, 0, 16, 16, img, 0, 0, 16, 16, 255);
			CHECK(vulkan_end() == EIO);
			CHECK(hooks.instance_create_count <= 2U);
			CHECK(hooks.device_create_count <= 2U);

			hooks.queue_lost = 0;
			free_image(img);
			vulkan_cleanup();
		}
	}

	vkrender_set_ops(NULL);
}

static uint64_t staging_obs_before;
static uint64_t staging_obs_during_wait;
static int staging_obs_seen;

static void
observe_staging_before_wait(void)
{
	struct vkdraw_stats stats;

	vkdraw_get_stats(&stats);
	staging_obs_during_wait = stats.copy_count;
	staging_obs_seen = 1;
}

static void
test_fence_timeout_and_staging_order(void)
{
	struct vkrender_host host;
	struct vkdraw_stats stats;
	struct hal_image *img;
	pid_t pid;
	int status;

	/* Part A: Verify staging/copies are not touched before wait_for_fences completes. */
	reset_hooks();
	install_hooks();

	memset(&host, 0, sizeof(host));
	CHECK(vulkan_init(&host, TEST_W, TEST_H, TEST_W, TEST_H) == 0);

	img = make_image(16, 16);
	fill_solid(img, 255, 50, 90, 210);

	/* Submit two frames so both frame slots have submitted == 1 (slot 0 next). */
	CHECK(vulkan_begin() == 0);
	vulkan_render_image_normal(0, 0, 16, 16, img, 0, 0, 16, 16, 255);
	CHECK(vulkan_end() == 0);

	CHECK(vulkan_begin() == 0);
	vulkan_render_image_normal(16, 0, 16, 16, img, 0, 0, 16, 16, 255);
	CHECK(vulkan_end() == 0);

	vkdraw_get_stats(&stats);
	staging_obs_before = stats.copy_count;
	staging_obs_during_wait = UINT64_MAX;
	staging_obs_seen = 0;
	hooks.on_wait_fences = observe_staging_before_wait;

	CHECK(vulkan_begin() == 0);
	CHECK(staging_obs_seen == 1);
	CHECK(staging_obs_during_wait == staging_obs_before);
	hooks.on_wait_fences = NULL;

	fill_solid(img, 255, 220, 40, 40);
	hal_notify_image_update(img);
	vulkan_render_image_normal(32, 0, 16, 16, img, 0, 0, 16, 16, 255);
	CHECK(vulkan_end() == 0);
	vkdraw_get_stats(&stats);
	CHECK(stats.copy_count == staging_obs_before + 1U);

	free_image(img);
	vulkan_cleanup();
	vkrender_set_ops(NULL);

	/* Part B: Fence timeout -> EIO on first timeout, no vkDeviceWaitIdle, objects left intact. */
	pid = fork();
	CHECK(pid >= 0);
	if (pid == 0) {
		int child_ok;

		test_failures = 0;
		reset_hooks();
		install_hooks();
		memset(&host, 0, sizeof(host));
		if (vulkan_init(&host, TEST_W, TEST_H, TEST_W, TEST_H) != 0)
			_exit(2);

		img = make_image(16, 16);
		fill_solid(img, 255, 80, 160, 240);

		/* Submit two frames so slot 0 has an active fence to wait on. */
		if (vulkan_begin() != 0)
			_exit(3);
		vulkan_render_image_normal(0, 0, 16, 16, img, 0, 0, 16, 16, 255);
		if (vulkan_end() != 0)
			_exit(4);

		if (vulkan_begin() != 0)
			_exit(5);
		vulkan_render_image_normal(16, 0, 16, 16, img, 0, 0, 16, 16, 255);
		if (vulkan_end() != 0)
			_exit(6);

		hooks.device_wait_idle_calls = 0U;
		hooks.wait_inject = VK_TIMEOUT;
		hooks.wait_sticky = 1;

		child_ok = 1;
		if (vulkan_begin() != EIO)
			child_ok = 0;
		if (hooks.device_wait_idle_calls != 0U)
			child_ok = 0;

		/* Cleanup after hung GPU must not call vkDeviceWaitIdle and must leave handles intact. */
		vulkan_cleanup();
		if (hooks.device_wait_idle_calls != 0U)
			child_ok = 0;
		if (vkrender_context()->device == VK_NULL_HANDLE)
			child_ok = 0;

		free_image(img);
		_exit(child_ok != 0 ? 0 : 1);
	}

	status = 0;
	CHECK(waitpid(pid, &status, 0) == pid);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

int
main(void)
{
	test_format_selection();
	test_all_kinds_against_ref();
	test_against_cpu_drawimage();
	test_uploads_and_lifetimes();
	test_frame_skip_and_swapchain_drops();
	test_submit_failure_and_reupload();
	test_two_failures_matrix();
	test_fence_timeout_and_staging_order();

	printf("vkrender-test: checked %d, %d failures\n", test_checks, test_failures);
	return test_failures == 0 ? 0 : 1;
}
