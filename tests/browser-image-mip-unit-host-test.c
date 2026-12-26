/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit and concurrency test for image mip pyramids and local area
 * averaging: threshold, lazy level build, premultiplied alpha, odd
 * dimensions, mutable discard (writable/renew), 64 MiB global cap, memory
 * accounting, and two-thread concurrent downscale publication.
 */

#include "image/image.h"
#include "base/stats.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Atomic image-memory byte counter recorded by the test's wb_stats_memory_add hook. */
static int64_t test_image_memory_bytes;

/* Shared state passed to each worker thread in the concurrency test. */
struct mip_race_arg {
	struct img_bitmap bitmap;
	int level;
	uint32_t expected;
	int failed;
};

static int test_small_and_lazy(void);
static int test_premultiplied_and_odd(void);
static int test_mutable_discard(void);
static int test_global_cap(void);
static int test_local_area_clamp(void);
static int test_large_area_sums(void);
static int test_concurrent_publish(void);
static void *mip_race_worker(void *context);

void
wb_stats_memory_add(
	enum wb_memory kind,
	int64_t delta)
{
	if (kind == WB_MEMORY_IMAGE)
		portable_atomic_fetch_add(&test_image_memory_bytes, delta, PORTABLE_RELAXED);
}

void
wb_stats_add(
	enum wb_stat stat,
	int64_t delta)
{
	(void)stat;
	(void)delta;
}

/* Stubs for decoders referenced by image/decode.c when linked standalone. */
int
img_decode_jpeg(
	const unsigned char *bytes,
	size_t length,
	struct img_bitmap *bitmap)
{
	(void)bytes;
	(void)length;
	(void)bitmap;
	return ENOTSUP;
}

int
img_jpeg_orientation(
	const unsigned char *bytes,
	size_t length)
{
	(void)bytes;
	(void)length;
	return 1;
}

int
img_decode_png(
	const unsigned char *bytes,
	size_t length,
	struct img_bitmap *bitmap)
{
	(void)bytes;
	(void)length;
	(void)bitmap;
	return ENOTSUP;
}

int
img_decode_gif(
	const unsigned char *bytes,
	size_t length,
	struct img_bitmap *bitmap)
{
	(void)bytes;
	(void)length;
	(void)bitmap;
	return ENOTSUP;
}

int
img_decode_webp(
	const unsigned char *bytes,
	size_t length,
	struct img_bitmap *bitmap)
{
	(void)bytes;
	(void)length;
	(void)bitmap;
	return ENOTSUP;
}

int
img_probe_webp(
	const unsigned char *bytes,
	size_t length,
	int *width,
	int *height)
{
	(void)bytes;
	(void)length;
	(void)width;
	(void)height;
	return ENOTSUP;
}

int
main(
	void)
{
	int status;

	/* Runs each mip invariant test in sequence. */
	status = test_small_and_lazy();
	if (status != 0)
		return 1;
	status = test_premultiplied_and_odd();
	if (status != 0)
		return 1;
	status = test_mutable_discard();
	if (status != 0)
		return 1;
	status = test_global_cap();
	if (status != 0)
		return 1;
	status = test_local_area_clamp();
	if (status != 0)
		return 1;
	status = test_large_area_sums();
	if (status != 0)
		return 1;
	status = test_concurrent_publish();
	if (status != 0)
		return 1;

	/* Verifies zero leaked mip bytes at the end. */
	if (img_mip_bytes_used() != 0U) {
		fprintf(stderr, "leaked mip bytes: %zu\n", img_mip_bytes_used());
		return 1;
	}

	/* Succeeded: all unit and concurrency checks passed. */
	printf("browser-image-mip-unit-host-test: OK\n");
	return 0;
}

/* Verifies < 65,536 threshold, lazy level build, and WB_MEMORY_IMAGE stats. */
static int
test_small_and_lazy(
	void)
{
	struct img_bitmap small;
	struct img_bitmap exact;
	const struct img_mip *mip1;
	const struct img_mip *mip2;
	int64_t mem_before;
	int64_t mem_after;
	int error;

	/* Below 65,536 pixels (255x255 = 65,025): never builds a mip. */
	error = img_bitmap_create(&small, 255, 255);
	if (error != 0)
		return 1;
	mip1 = img_bitmap_mip(&small, 1);
	if (mip1 != NULL || img_mip_bytes_used() != 0U) {
		fprintf(stderr, "small bitmap unexpectedly built mip\n");
		img_bitmap_release(&small);
		return 1;
	}
	img_bitmap_release(&small);

	/* Exactly 65,536 pixels (256x256): builds lazily level by level. */
	error = img_bitmap_create(&exact, 256, 256);
	if (error != 0)
		return 1;
	mem_before = portable_atomic_load(&test_image_memory_bytes, PORTABLE_RELAXED);
	mip1 = img_bitmap_mip(&exact, 1);
	if (mip1 == NULL || mip1->width != 128 || mip1->height != 128) {
		fprintf(stderr, "level 1 build failed\n");
		img_bitmap_release(&exact);
		return 1;
	}
	if (img_mip_bytes_used() != (size_t)128 * 128 * 4U) {
		fprintf(stderr, "level 1 bytes mismatch: %zu\n", img_mip_bytes_used());
		img_bitmap_release(&exact);
		return 1;
	}
	mem_after = portable_atomic_load(&test_image_memory_bytes, PORTABLE_RELAXED);
	if (mem_after - mem_before != (int64_t)(128 * 128 * 4)) {
		fprintf(stderr, "WB_MEMORY_IMAGE did not account level 1 mip\n");
		img_bitmap_release(&exact);
		return 1;
	}
	mip2 = img_bitmap_mip(&exact, 2);
	if (mip2 == NULL || mip2->width != 64 || mip2->height != 64) {
		fprintf(stderr, "level 2 build failed\n");
		img_bitmap_release(&exact);
		return 1;
	}
	if (img_mip_bytes_used() != (size_t)(128 * 128 + 64 * 64) * 4U) {
		fprintf(stderr, "level 2 bytes mismatch: %zu\n", img_mip_bytes_used());
		img_bitmap_release(&exact);
		return 1;
	}
	img_bitmap_release(&exact);
	if (img_mip_bytes_used() != 0U) {
		fprintf(stderr, "mip bytes not freed on release\n");
		return 1;
	}
	return 0;
}

/* Verifies premultiplied alpha averaging (no transparent bleed) and odd sizes. */
static int
test_premultiplied_and_odd(
	void)
{
	struct img_bitmap bitmap;
	struct img_bitmap odd;
	const struct img_mip *mip;
	uint32_t pixel;
	int x;
	int y;
	int error;

	/* Left pixel opaque red, right pixel transparent bright green. */
	error = img_bitmap_create(&bitmap, 256, 256);
	if (error != 0)
		return 1;
	for (y = 0; y < 256; y++) {
		for (x = 0; x < 256; x++)
			bitmap.pixels[(size_t)y * 256U + (size_t)x] = (x & 1) == 0 ? 0xfff01414U : 0x0000ff00U;
	}
	mip = img_bitmap_mip(&bitmap, 1);
	if (mip == NULL) {
		img_bitmap_release(&bitmap);
		return 1;
	}
	pixel = mip->pixels[0];
	if ((pixel >> 24) != 128U || ((pixel >> 16) & 0xffU) != 240U || ((pixel >> 8) & 0xffU) != 20U || (pixel & 0xffU) != 20U) {
		fprintf(stderr, "premultiplied bleed: got 0x%08x\n", pixel);
		img_bitmap_release(&bitmap);
		return 1;
	}
	img_bitmap_release(&bitmap);

	/* Odd dimensions 257x259 -> 128x129 polyphase box filter. */
	error = img_bitmap_create(&odd, 257, 259);
	if (error != 0)
		return 1;
	for (y = 0; y < 259; y++) {
		for (x = 0; x < 257; x++)
			odd.pixels[(size_t)y * 257U + (size_t)x] = 0xff4080c0U;
	}
	mip = img_bitmap_mip(&odd, 1);
	if (mip == NULL || mip->width != 128 || mip->height != 129 || mip->pixels[0] != 0xff4080c0U) {
		fprintf(stderr, "odd polyphase mip failed\n");
		img_bitmap_release(&odd);
		return 1;
	}
	img_bitmap_release(&odd);
	return 0;
}

/* Verifies img_bitmap_writable and img_bitmap_renew discard and disallow mips. */
static int
test_mutable_discard(
	void)
{
	struct img_bitmap bitmap;
	struct img_hold *frame_hold;
	const struct img_mip *mip;
	int error;

	/* Sole owner: writable discards existing mip and disallows new ones. */
	error = img_bitmap_create(&bitmap, 256, 256);
	if (error != 0)
		return 1;
	mip = img_bitmap_mip(&bitmap, 1);
	if (mip == NULL || img_mip_bytes_used() == 0U) {
		img_bitmap_release(&bitmap);
		return 1;
	}
	error = img_bitmap_writable(&bitmap);
	if (error != 0 || img_mip_bytes_used() != 0U) {
		fprintf(stderr, "writable did not discard sole-owner mip\n");
		img_bitmap_release(&bitmap);
		return 1;
	}
	if (img_bitmap_mip(&bitmap, 1) != NULL) {
		fprintf(stderr, "writable hold still allowed mip\n");
		img_bitmap_release(&bitmap);
		return 1;
	}
	img_bitmap_release(&bitmap);

	/* Shared hold: writable forks a new hold while old hold keeps its mip until released. */
	error = img_bitmap_create(&bitmap, 256, 256);
	if (error != 0)
		return 1;
	mip = img_bitmap_mip(&bitmap, 1);
	if (mip == NULL) {
		img_bitmap_release(&bitmap);
		return 1;
	}
	frame_hold = img_hold_retain(&bitmap);
	error = img_bitmap_writable(&bitmap);
	if (error != 0 || img_mip_bytes_used() == 0U) {
		fprintf(stderr, "shared writable broke old hold mip\n");
		img_hold_release(frame_hold);
		img_bitmap_release(&bitmap);
		return 1;
	}
	if (img_bitmap_mip(&bitmap, 1) != NULL) {
		fprintf(stderr, "forked writable hold allowed mip\n");
		img_hold_release(frame_hold);
		img_bitmap_release(&bitmap);
		return 1;
	}
	img_hold_release(frame_hold);
	if (img_mip_bytes_used() != 0U) {
		fprintf(stderr, "old hold mip leaked after release\n");
		img_bitmap_release(&bitmap);
		return 1;
	}
	img_bitmap_release(&bitmap);

	/* img_bitmap_renew discards existing mip and disallows new ones. */
	error = img_bitmap_create(&bitmap, 256, 256);
	if (error != 0)
		return 1;
	mip = img_bitmap_mip(&bitmap, 1);
	if (mip == NULL || img_mip_bytes_used() == 0U) {
		img_bitmap_release(&bitmap);
		return 1;
	}
	img_bitmap_renew(&bitmap);
	if (img_mip_bytes_used() != 0U || img_bitmap_mip(&bitmap, 1) != NULL) {
		fprintf(stderr, "renew did not discard/disallow mip\n");
		img_bitmap_release(&bitmap);
		return 1;
	}
	img_bitmap_release(&bitmap);
	return 0;
}

/* Verifies the global 64 MiB ceiling across all live mip pyramids. */
static int
test_global_cap(
	void)
{
	struct img_bitmap images[5];
	const struct img_mip *mip;
	int i;
	int error;

	/* Five 4096x4096 images: level 1 is 2048x2048x4 = 16 MiB each. */
	memset(images, 0, sizeof(images));
	for (i = 0; i < 5; i++) {
		error = img_bitmap_create(&images[i], 4096, 4096);
		if (error != 0) {
			while (i > 0)
				img_bitmap_release(&images[--i]);
			return 1;
		}
	}

	/* First 4 fit exactly in 64 MiB; the 5th must return NULL cleanly. */
	for (i = 0; i < 4; i++) {
		mip = img_bitmap_mip(&images[i], 1);
		if (mip == NULL) {
			fprintf(stderr, "cap rejected image %d within 64 MiB\n", i);
			goto fail;
		}
	}
	if (img_mip_bytes_used() != (size_t)64 * 1024U * 1024U) {
		fprintf(stderr, "unexpected mip total at cap: %zu\n", img_mip_bytes_used());
		goto fail;
	}
	mip = img_bitmap_mip(&images[4], 1);
	if (mip != NULL) {
		fprintf(stderr, "cap exceeded 64 MiB\n");
		goto fail;
	}

	/* Releasing one frees 16 MiB so the 5th now succeeds. */
	img_bitmap_release(&images[0]);
	mip = img_bitmap_mip(&images[4], 1);
	if (mip == NULL) {
		fprintf(stderr, "5th image failed after freeing 16 MiB\n");
		goto fail;
	}
	for (i = 1; i < 5; i++)
		img_bitmap_release(&images[i]);
	return 0;

fail:
	for (i = 0; i < 5; i++)
		img_bitmap_release(&images[i]);
	return 1;
}

/* Verifies img_sample_area clamps strictly to [min, max) without neighbor bleed. */
static int
test_local_area_clamp(
	void)
{
	uint32_t sheet[16 * 16];
	uint32_t sample;
	int x;
	int y;

	/* Outer ring bright green, inner [4,12)x[4,12) pure blue. */
	for (y = 0; y < 16; y++) {
		for (x = 0; x < 16; x++) {
			if (x >= 4 && x < 12 && y >= 4 && y < 12)
				sheet[y * 16 + x] = 0xff0000ffU;
			else
				sheet[y * 16 + x] = 0xff00ff00U;
		}
	}

	/* Footprint intentionally overhangs [4,12) into the green border. */
	sample = img_sample_area(sheet, 16U, 4, 4, 12, 12, 2.0, 14.0, 2.0, 14.0);
	if (sample != 0xff0000ffU) {
		fprintf(stderr, "local area bled outside clamp: 0x%08x\n", sample);
		return 1;
	}
	return 0;
}

/* Verifies that a flat color survives an average over many texels, whose channel sums pass 16 bits. */
static int
test_large_area_sums(
	void)
{
	static const uint32_t colors[] = { 0xffffffffU, 0xff0000ffU, 0xffff00ffU, 0x80ffffffU };
	static const int factors[] = { 2, 3, 16, 17, 64, 255, 256 };
	struct img_area_span xspan;
	struct img_area_span yspan;
	uint32_t *pixels;
	uint32_t sample;
	uint32_t row;
	size_t color;
	size_t factor;
	size_t index;
	int size;

	/* One sheet holds the largest block. */
	pixels = malloc((size_t)256 * 256U * sizeof(*pixels));
	if (pixels == NULL)
		return 1;

	/* Each color comes back as it is, by the single sample and by the row. */
	for (color = 0; color < sizeof(colors) / sizeof(colors[0]); color++) {
		for (index = 0; index < (size_t)256 * 256U; index++)
			pixels[index] = colors[color];
		for (factor = 0; factor < sizeof(factors) / sizeof(factors[0]); factor++) {
			size = factors[factor];
			sample = img_sample_area(pixels, 256U, 0, 0, 256, 256, 0.0, (double)size, 0.0, (double)size);
			img_area_span_init(&xspan, 0, 256, 0.0, (double)size);
			img_area_span_init(&yspan, 0, 256, 0.0, (double)size);
			row = 0U;
			img_area_row(pixels, 256U, &xspan, 1, &yspan, &row);
			if (sample != colors[color] || row != colors[color]) {
				fprintf(stderr, "average of %d x %d texels of 0x%08x: sample 0x%08x, row 0x%08x\n", size, size, colors[color], sample, row);
				free(pixels);
				return 1;
			}
		}
	}
	free(pixels);
	return 0;
}

/* Worker thread that builds and reads mip levels on a shared bitmap. */
static void *
mip_race_worker(
	void *context)
{
	struct mip_race_arg *arg;
	const struct img_mip *mip;
	int i;

	arg = context;
	mip = img_bitmap_mip(&arg->bitmap, arg->level);
	if (mip == NULL || mip->width != 16 || mip->height != 16) {
		arg->failed = 1;
	} else {
		for (i = 0; i < mip->width * mip->height; i++) {
			if (mip->pixels[i] != arg->expected) {
				arg->failed = 1;
				break;
			}
		}
	}
	img_hold_release(arg->bitmap.hold);
	return NULL;
}

/* Races two threads building and reading mips on the same img_hold 100 times. */
static int
test_concurrent_publish(
	void)
{
	struct img_bitmap base;
	struct mip_race_arg args[2];
	pthread_t threads[2];
	uint32_t color;
	int round;
	int i;
	int error;

	for (round = 0; round < 100; round++) {
		error = img_bitmap_create(&base, 256, 256);
		if (error != 0)
			return 1;
		color = 0xff000000U | ((uint32_t)(round & 0xff) << 16) | 0x008040U;
		for (i = 0; i < 256 * 256; i++)
			base.pixels[i] = color;

		/* Both threads retain the same hold and race to publish levels 1..4. */
		for (i = 0; i < 2; i++) {
			args[i].bitmap = base;
			args[i].bitmap.hold = img_hold_retain(&base);
			args[i].level = 4;
			args[i].expected = color;
			args[i].failed = 0;
		}
		img_bitmap_release(&base);
		if (pthread_create(&threads[0], NULL, mip_race_worker, &args[0]) != 0)
			return 1;
		if (pthread_create(&threads[1], NULL, mip_race_worker, &args[1]) != 0) {
			pthread_join(threads[0], NULL);
			return 1;
		}
		pthread_join(threads[0], NULL);
		pthread_join(threads[1], NULL);
		if (args[0].failed != 0 || args[1].failed != 0) {
			fprintf(stderr, "concurrent publish failed on round %d\n", round);
			return 1;
		}
	}
	return 0;
}
