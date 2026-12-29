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
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_W	128
#define TEST_H	96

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
ref_tri(
	struct ref_canvas *rc,
	uint8_t *covered,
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
			rc->r[idx] = rc->r[idx] * (1.0 - src_a) + sr * src_a;
			rc->g[idx] = rc->g[idx] * (1.0 - src_a) + sg * src_a;
			rc->b[idx] = rc->b[idx] * (1.0 - src_a) + sb * src_a;
		}
	}
}

static void
ref_quad_normal(
	struct ref_canvas *rc,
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

	ref_tri(rc, covered, img, x1, y1, u0, v0, x2, y2, u1, v0, x3, y3, u0, v1, w);
	ref_tri(rc, covered, img, x2, y2, u1, v0, x4, y4, u1, v1, x3, y3, u0, v1, w);
	free(covered);
}

static int
compare_against_ref(
	const uint32_t *actual,
	const struct ref_canvas *rc,
	int skip_edge_1px,
	double x1, double y1,
	double x2, double y2,
	double x3, double y3,
	double x4, double y4)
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
				if (dist_point_segment(cx, cy, x1, y1, x2, y2) <= 1.05 ||
				    dist_point_segment(cx, cy, x2, y2, x4, y4) <= 1.05 ||
				    dist_point_segment(cx, cy, x4, y4, x3, y3) <= 1.05 ||
				    dist_point_segment(cx, cy, x3, y3, x1, y1) <= 1.05)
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

static void
test_format_selection(void)
{
	CHECK(vkrender_choose_texture_format(1, 0) == VK_FORMAT_R8G8B8A8_UNORM);
	CHECK(vkrender_choose_texture_format(1, 1) == VK_FORMAT_A8B8G8R8_UNORM_PACK32);
	CHECK(vkrender_choose_texture_format(0, 0) == VK_FORMAT_B8G8R8A8_UNORM);
	CHECK(vkrender_choose_texture_format(0, 1) == VK_FORMAT_UNDEFINED);
}

static void
test_normal_and_3d_against_ref(void)
{
	static const int alphas[6] = { 0, 1, 127, 128, 254, 255 };
	static const int pos_x[3] = { 0, 17, 108 };
	static const int pos_y[3] = { 0, 13, 76 };
	struct vkrender_host host;
	struct hal_image *img;
	struct ref_canvas rc;
	uint32_t *pixels;
	int max_2d_diff;
	int max_3d_diff;
	int i;
	int p;
	int d;

	memset(&host, 0, sizeof(host));
	CHECK(vulkan_init(&host, TEST_W, TEST_H, TEST_W, TEST_H) == 0);
	CHECK(vulkan_read_pixels(NULL) == EINVAL);

	img = make_image(48, 36);
	fill_gradient(img);
	ref_init(&rc, TEST_W, TEST_H);
	pixels = calloc((size_t)TEST_W * (size_t)TEST_H, sizeof(uint32_t));
	if (pixels == NULL)
		abort();

	CHECK(vulkan_read_pixels(pixels) == EINVAL);

	/* 2D 1:1 normal across 6 alphas x 3 positions with non-zero src_left/src_top. */
	max_2d_diff = 0;
	for (i = 0; i < 6; i++) {
		for (p = 0; p < 3; p++) {
			int dx = pos_x[p];
			int dy = pos_y[p];
			int sl = 5;
			int st = 4;
			int sw = 32;
			int sh = 24;

			ref_clear(&rc);
			ref_quad_normal(&rc, img,
					(double)dx, (double)dy,
					(double)(dx + sw), (double)dy,
					(double)dx, (double)(dy + sh),
					(double)(dx + sw), (double)(dy + sh),
					sl, st, sw, sh, alphas[i]);

			CHECK(vulkan_begin() == 0);
			vulkan_render_image_normal(dx, dy, sw, sh, img, sl, st, sw, sh, alphas[i]);
			CHECK(vulkan_end() == 0);
			CHECK(vulkan_read_pixels(pixels) == 0);

			d = compare_against_ref(pixels, &rc, 0, 0, 0, 0, 0, 0, 0, 0, 0);
			if (d > max_2d_diff)
				max_2d_diff = d;
			CHECK(d <= 2);
		}
	}

	/* 3D normal: scale up/down, rotation, and trapezoid across all 6 alphas. */
	max_3d_diff = 0;
	for (i = 0; i < 6; i++) {
		struct {
			float x1, y1, x2, y2, x3, y3, x4, y4;
			int sl, st, sw, sh;
		} cases[4] = {
			/* Scaled up */
			{ 10.0f, 8.0f, 74.0f, 8.0f, 10.0f, 56.0f, 74.0f, 56.0f, 4, 3, 24, 18 },
			/* Scaled down */
			{ 20.0f, 15.0f, 36.0f, 15.0f, 20.0f, 27.0f, 36.0f, 27.0f, 0, 0, 48, 36 },
			/* Rotated */
			{ 40.0f, 12.0f, 92.0f, 28.0f, 24.0f, 58.0f, 76.0f, 74.0f, 6, 5, 30, 22 },
			/* Trapezoid */
			{ 22.0f, 10.0f, 98.0f, 14.0f, 8.0f, 84.0f, 118.0f, 80.0f, 8, 6, 36, 26 }
		};
		int c;

		for (c = 0; c < 4; c++) {
			ref_clear(&rc);
			ref_quad_normal(&rc, img,
					cases[c].x1, cases[c].y1,
					cases[c].x2, cases[c].y2,
					cases[c].x3, cases[c].y3,
					cases[c].x4, cases[c].y4,
					cases[c].sl, cases[c].st, cases[c].sw, cases[c].sh,
					alphas[i]);

			CHECK(vulkan_begin() == 0);
			vulkan_render_image_3d_normal(cases[c].x1, cases[c].y1,
						      cases[c].x2, cases[c].y2,
						      cases[c].x3, cases[c].y3,
						      cases[c].x4, cases[c].y4,
						      img,
						      cases[c].sl, cases[c].st,
						      cases[c].sw, cases[c].sh,
						      alphas[i]);
			CHECK(vulkan_end() == 0);
			CHECK(vulkan_read_pixels(pixels) == 0);

			d = compare_against_ref(pixels, &rc, 1,
						cases[c].x1, cases[c].y1,
						cases[c].x2, cases[c].y2,
						cases[c].x3, cases[c].y3,
						cases[c].x4, cases[c].y4);
			if (d > max_3d_diff)
				max_3d_diff = d;
			CHECK(d <= 4);
		}
	}

	/* Invalid 3D coordinates (NaN and > 100000) must draw nothing. */
	CHECK(vulkan_begin() == 0);
	vulkan_render_image_3d_normal(NAN, 0.0f, 10.0f, 0.0f, 0.0f, 10.0f, 10.0f, 10.0f, img, 0, 0, -1, -1, 255);
	vulkan_render_image_3d_normal(0.0f, 0.0f, 100001.0f, 0.0f, 0.0f, 10.0f, 10.0f, 10.0f, img, 0, 0, -1, -1, 255);
	CHECK(vulkan_end() == 0);
	CHECK(vulkan_read_pixels(pixels) == 0);
	CHECK(pixels[5 * TEST_W + 5] == hal_make_pixel(255, 0, 0, 0));

	printf("ref comparison: max 2D diff=%d/255, max 3D diff=%d/255\n", max_2d_diff, max_3d_diff);

	free(pixels);
	ref_free(&rc);
	free_image(img);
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

int
main(void)
{
	test_format_selection();
	test_normal_and_3d_against_ref();
	test_uploads_and_lifetimes();

	printf("vkrender-test: checked %d, %d failures\n", test_checks, test_failures);
	return test_failures == 0 ? 0 : 1;
}
