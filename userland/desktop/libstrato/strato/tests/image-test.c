/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit test for libpng's writer (png_image_write_to_memory) and
 * StratoHAL's image codecs (hal_create_image_with_png, hal_write_image,
 * hal_create_image_with_jpeg, hal_create_image_with_webp).
 */

#include <strato/strato.h>

#include <png/png.h>
#include <zlib/zlib.h>

#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * Stub write-file handle used to capture hal_write_image output in memory
 * or into a host file.
 */
struct hal_wfile {
	FILE *fp;
	int fail_write;
};

/* Counts notifications from hal_notify_image_update. */
static int notify_update_count;

/* Counts notifications from hal_notify_image_free. */
static int notify_free_count;

/* Counts test assertions that failed. */
static int test_failures;

static void fail_msg(const char *fmt, ...);
static uint8_t *read_whole_file(const char *path, size_t *out_size);
static int write_whole_file(const char *path, const uint8_t *data, size_t size);
static void fill_pattern_rgba(uint8_t *rgba, int w, int h);
static void convert_rgba_to_format(const uint8_t *rgba, int w, int h, png_uint_32 format, int row_stride, uint8_t *out_buf);
static void test_png_writer_case(const char *work_dir, const char *tag, int w, int h, png_uint_32 format, int row_stride, int save_file);
static void test_png_writer_errors(void);
static void test_png_writer_insufficient_memory(void);
static void test_png_writer_split_idat(void);
static void test_hal_png_roundtrip(const char *work_dir);
static void test_hal_png_too_large(void);
static void test_hal_corrupt_jpeg_webp(void);
static void test_solid_samples(const char *work_dir);
static void test_solid_one(const char *path, int kind, uint8_t er, uint8_t eg, uint8_t eb, int tol);
static void test_game_png_list(const char *list_path);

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
	UNUSED_PARAMETER(img);

	notify_update_count++;
}

void
hal_notify_image_free(
	struct hal_image *img)
{
	UNUSED_PARAMETER(img);

	notify_free_count++;
}

bool
hal_write_wfile_plain(
	struct hal_wfile *wf,
	const void *buf,
	size_t size,
	size_t *ret)
{
	size_t written;

	if (wf == NULL || wf->fail_write) {
		if (ret != NULL)
			*ret = 0;
		return false;
	}

	written = fwrite(buf, 1, size, wf->fp);
	if (ret != NULL)
		*ret = written;
	if (written != size)
		return false;

	return true;
}

int
main(
	int argc,
	char **argv)
{
	const char *work_dir;

	if (argc < 2) {
		fprintf(stderr, "usage: %s WORK_DIR [PNG_LIST]\n", argv[0]);
		return 2;
	}
	work_dir = argv[1];

	/* Run libpng writer tests. */
	test_png_writer_case(work_dir, "1x1_rgba", 1, 1, PNG_FORMAT_RGBA, 0, 1);
	test_png_writer_case(work_dir, "1x17_rgb", 1, 17, PNG_FORMAT_RGB, 0, 1);
	test_png_writer_case(work_dir, "17x1_bgra", 17, 1, PNG_FORMAT_BGRA, 0, 1);
	test_png_writer_case(work_dir, "29x23_gray", 29, 23, PNG_FORMAT_GRAY, 0, 1);
	test_png_writer_case(work_dir, "29x23_ga", 29, 23, PNG_FORMAT_GA, 0, 1);
	test_png_writer_case(work_dir, "29x23_bgr", 29, 23, PNG_FORMAT_BGR, 0, 1);
	test_png_writer_case(work_dir, "29x23_pad_pos", 29, 23, PNG_FORMAT_RGBA, 29 * 4 + 7, 0);
	test_png_writer_case(work_dir, "29x23_neg_stride", 29, 23, PNG_FORMAT_BGRA, -(29 * 4), 1);
	test_png_writer_case(work_dir, "29x23_neg_pad", 29, 23, PNG_FORMAT_RGB, -(29 * 3 + 5), 0);
	test_png_writer_insufficient_memory();
	test_png_writer_split_idat();
	test_png_writer_errors();

	/* Run HAL image codec tests. */
	test_hal_png_roundtrip(work_dir);
	test_hal_png_too_large();
	test_hal_corrupt_jpeg_webp();
	test_solid_samples(work_dir);

	if (argc >= 3)
		test_game_png_list(argv[2]);

	if (test_failures != 0) {
		fprintf(stderr, "image-test: %d failure(s)\n", test_failures);
		return 1;
	}

	printf("image-test: PASS\n");
	return 0;
}

/* Records one test failure message. */
static void
fail_msg(
	const char *fmt,
	...)
{
	va_list ap;

	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	test_failures++;
}

/* Reads a host file into a newly allocated buffer. */
static uint8_t *
read_whole_file(
	const char *path,
	size_t *out_size)
{
	FILE *fp;
	long len;
	uint8_t *buf;
	size_t got;

	fp = fopen(path, "rb");
	if (fp == NULL)
		return NULL;
	if (fseek(fp, 0L, SEEK_END) != 0) {
		fclose(fp);
		return NULL;
	}
	len = ftell(fp);
	if (len <= 0) {
		fclose(fp);
		return NULL;
	}
	rewind(fp);
	buf = malloc((size_t)len);
	if (buf == NULL) {
		fclose(fp);
		return NULL;
	}
	got = fread(buf, 1, (size_t)len, fp);
	fclose(fp);
	if (got != (size_t)len) {
		free(buf);
		return NULL;
	}

	*out_size = (size_t)len;
	return buf;
}

/* Writes a buffer to a host file. */
static int
write_whole_file(
	const char *path,
	const uint8_t *data,
	size_t size)
{
	FILE *fp;
	size_t wrote;

	fp = fopen(path, "wb");
	if (fp == NULL)
		return 0;
	wrote = fwrite(data, 1, size, fp);
	fclose(fp);
	return wrote == size;
}

/* Generates a deterministic test RGBA image exercising None and Up filters. */
static void
fill_pattern_rgba(
	uint8_t *rgba,
	int w,
	int h)
{
	int x;
	int y;
	uint8_t *p;

	for (y = 0; y < h; y++) {
		for (x = 0; x < w; x++) {
			p = rgba + ((size_t)y * (size_t)w + (size_t)x) * 4U;
			if ((y % 4) == 0) {
				/* Sharp jump row where None can beat Up. */
				p[0] = (uint8_t)((x * 37 + y * 13) & 0xff);
				p[1] = (uint8_t)((x * 71 + y * 29) & 0xff);
				p[2] = (uint8_t)((x * 19 + y * 53) & 0xff);
				p[3] = (uint8_t)((x * 11 + y * 7 + 128) & 0xff);
			} else {
				/* Smooth vertical step where Up beats None. */
				p[0] = (uint8_t)((x * 17 + y) & 0xff);
				p[1] = (uint8_t)((x * 23 + y * 2) & 0xff);
				p[2] = (uint8_t)((x * 31 + y) & 0xff);
				p[3] = (uint8_t)(200 + ((x + y) & 0x1f));
			}
		}
	}
}

/* Converts reference RGBA pixels into the requested 8-bit format and stride. */
static void
convert_rgba_to_format(
	const uint8_t *rgba,
	int w,
	int h,
	png_uint_32 format,
	int row_stride,
	uint8_t *out_buf)
{
	int ch;
	int abs_stride;
	int y;
	int x;
	const uint8_t *src;
	uint8_t *dst;

	ch = (int)PNG_IMAGE_SAMPLE_CHANNELS(format);
	abs_stride = row_stride == 0 ? w * ch : (row_stride < 0 ? -row_stride : row_stride);
	memset(out_buf, 0xaa, (size_t)h * (size_t)abs_stride);

	for (y = 0; y < h; y++) {
		int dst_y;

		dst_y = row_stride < 0 ? (h - 1 - y) : y;
		dst = out_buf + (size_t)dst_y * (size_t)abs_stride;
		for (x = 0; x < w; x++) {
			src = rgba + ((size_t)y * (size_t)w + (size_t)x) * 4U;
			switch (format) {
			case PNG_FORMAT_GRAY:
				dst[x] = src[0];
				break;
			case PNG_FORMAT_GA:
				dst[x * 2] = src[0];
				dst[x * 2 + 1] = src[3];
				break;
			case PNG_FORMAT_RGB:
				dst[x * 3] = src[0];
				dst[x * 3 + 1] = src[1];
				dst[x * 3 + 2] = src[2];
				break;
			case PNG_FORMAT_BGR:
				dst[x * 3] = src[2];
				dst[x * 3 + 1] = src[1];
				dst[x * 3 + 2] = src[0];
				break;
			case PNG_FORMAT_RGBA:
				dst[x * 4] = src[0];
				dst[x * 4 + 1] = src[1];
				dst[x * 4 + 2] = src[2];
				dst[x * 4 + 3] = src[3];
				break;
			case PNG_FORMAT_BGRA:
				dst[x * 4] = src[2];
				dst[x * 4 + 1] = src[1];
				dst[x * 4 + 2] = src[0];
				dst[x * 4 + 3] = src[3];
				break;
			default:
				break;
			}
		}
	}
}

/* Writes one PNG case and reads it back through libpng's reader to compare pixels. */
static void
test_png_writer_case(
	const char *work_dir,
	const char *tag,
	int w,
	int h,
	png_uint_32 format,
	int row_stride,
	int save_file)
{
	uint8_t *ref_rgba;
	uint8_t *src_buf;
	uint8_t *expected_rgba;
	uint8_t *png_bytes;
	uint8_t *decoded_rgba;
	png_image wimg;
	png_image rimg;
	png_alloc_size_t out_size;
	int ch;
	int abs_stride;
	size_t i;
	char path[512];

	ch = (int)PNG_IMAGE_SAMPLE_CHANNELS(format);
	abs_stride = row_stride == 0 ? w * ch : (row_stride < 0 ? -row_stride : row_stride);

	ref_rgba = malloc((size_t)w * (size_t)h * 4U);
	src_buf = malloc((size_t)h * (size_t)abs_stride);
	expected_rgba = malloc((size_t)w * (size_t)h * 4U);
	decoded_rgba = malloc((size_t)w * (size_t)h * 4U);
	assert(ref_rgba != NULL && src_buf != NULL && expected_rgba != NULL && decoded_rgba != NULL);

	fill_pattern_rgba(ref_rgba, w, h);
	/* Make reference RGBA match gray/alpha expectations for formats without all channels. */
	for (i = 0; i < (size_t)w * (size_t)h; i++) {
		uint8_t *p = ref_rgba + i * 4U;

		if (format == PNG_FORMAT_GRAY || format == PNG_FORMAT_GA) {
			p[1] = p[0];
			p[2] = p[0];
		}
		if (format == PNG_FORMAT_GRAY || format == PNG_FORMAT_RGB || format == PNG_FORMAT_BGR)
			p[3] = 255;
	}
	memcpy(expected_rgba, ref_rgba, (size_t)w * (size_t)h * 4U);
	convert_rgba_to_format(ref_rgba, w, h, format, row_stride, src_buf);

	memset(&wimg, 0, sizeof(wimg));
	wimg.version = PNG_IMAGE_VERSION;
	wimg.width = (png_uint_32)w;
	wimg.height = (png_uint_32)h;
	wimg.format = format;

	out_size = 0;
	if (!png_image_write_to_memory(&wimg, NULL, &out_size, 0, src_buf, row_stride, NULL)) {
		fail_msg("%s: size probe failed: %s", tag, wimg.message);
		goto cleanup;
	}
	if (out_size < 45U) {
		fail_msg("%s: probed size %zu too small", tag, (size_t)out_size);
		goto cleanup;
	}

	png_bytes = malloc(out_size);
	assert(png_bytes != NULL);
	if (!png_image_write_to_memory(&wimg, png_bytes, &out_size, 0, src_buf, row_stride, NULL)) {
		fail_msg("%s: write failed: %s", tag, wimg.message);
		free(png_bytes);
		goto cleanup;
	}

	if (save_file) {
		snprintf(path, sizeof(path), "%s/writer_%s.png", work_dir, tag);
		if (!write_whole_file(path, png_bytes, out_size))
			fail_msg("%s: failed to save %s", tag, path);
	}

	memset(&rimg, 0, sizeof(rimg));
	rimg.version = PNG_IMAGE_VERSION;
	if (!png_image_begin_read_from_memory(&rimg, png_bytes, out_size)) {
		fail_msg("%s: reader begin failed: %s", tag, rimg.message);
		free(png_bytes);
		goto cleanup;
	}
	rimg.format = PNG_FORMAT_RGBA;
	if (!png_image_finish_read(&rimg, NULL, decoded_rgba, 0, NULL)) {
		fail_msg("%s: reader finish failed: %s", tag, rimg.message);
		free(png_bytes);
		goto cleanup;
	}

	if (memcmp(decoded_rgba, expected_rgba, (size_t)w * (size_t)h * 4U) != 0)
		fail_msg("%s: decoded pixels do not match expected pixels", tag);

	free(png_bytes);

cleanup:
	free(ref_rgba);
	free(src_buf);
	free(expected_rgba);
	free(decoded_rgba);
}

/* Verifies that providing 1 byte less than needed fails without writing to memory. */
static void
test_png_writer_insufficient_memory(void)
{
	uint8_t pixels[4 * 4 * 4];
	png_image img;
	png_alloc_size_t needed;
	png_alloc_size_t short_size;
	uint8_t *guarded;
	size_t guard_pad;
	size_t i;

	fill_pattern_rgba(pixels, 4, 4);
	memset(&img, 0, sizeof(img));
	img.version = PNG_IMAGE_VERSION;
	img.width = 4U;
	img.height = 4U;
	img.format = PNG_FORMAT_RGBA;

	needed = 0;
	if (!png_image_write_to_memory(&img, NULL, &needed, 0, pixels, 0, NULL)) {
		fail_msg("insufficient_memory: size probe failed: %s", img.message);
		return;
	}

	guard_pad = 32U;
	short_size = needed - 1U;
	guarded = malloc(short_size + guard_pad * 2U);
	assert(guarded != NULL);
	memset(guarded, 0xa5, short_size + guard_pad * 2U);

	if (png_image_write_to_memory(&img, guarded + guard_pad, &short_size, 0, pixels, 0, NULL) != 0) {
		fail_msg("insufficient_memory: unexpectedly succeeded");
		free(guarded);
		return;
	}
	if (!PNG_IMAGE_FAILED(img))
		fail_msg("insufficient_memory: PNG_IMAGE_FAILED not set");
	if (short_size != needed)
		fail_msg("insufficient_memory: returned size %zu != %zu", (size_t)short_size, (size_t)needed);

	for (i = 0; i < (needed - 1U) + guard_pad * 2U; i++) {
		if (guarded[i] != 0xa5) {
			fail_msg("insufficient_memory: buffer was modified at byte %zu", i);
			break;
		}
	}

	free(guarded);
}

/* Writes an image whose compressed stream exceeds 64 KiB so IDAT splits across chunks. */
static void
test_png_writer_split_idat(void)
{
	int w;
	int h;
	uint8_t *pixels;
	uint8_t *decoded;
	uint8_t *png_bytes;
	png_image wimg;
	png_image rimg;
	png_alloc_size_t out_size;
	uint32_t state;
	size_t i;
	size_t at;
	int idat_count;

	w = 256;
	h = 256;
	pixels = malloc((size_t)w * (size_t)h * 4U);
	decoded = malloc((size_t)w * (size_t)h * 4U);
	assert(pixels != NULL && decoded != NULL);

	/* Pseudo-random incompressible pixel values force >64 KiB compressed output. */
	state = 0x12345678U;
	for (i = 0; i < (size_t)w * (size_t)h * 4U; i++) {
		state = state * 1664525U + 1013904223U;
		pixels[i] = (uint8_t)(state >> 24);
	}

	memset(&wimg, 0, sizeof(wimg));
	wimg.version = PNG_IMAGE_VERSION;
	wimg.width = (png_uint_32)w;
	wimg.height = (png_uint_32)h;
	wimg.format = PNG_FORMAT_RGBA;

	out_size = 0;
	if (!png_image_write_to_memory(&wimg, NULL, &out_size, 0, pixels, 0, NULL)) {
		fail_msg("split_idat: probe failed: %s", wimg.message);
		free(pixels);
		free(decoded);
		return;
	}
	png_bytes = malloc(out_size);
	assert(png_bytes != NULL);
	if (!png_image_write_to_memory(&wimg, png_bytes, &out_size, 0, pixels, 0, NULL)) {
		fail_msg("split_idat: write failed: %s", wimg.message);
		free(png_bytes);
		free(pixels);
		free(decoded);
		return;
	}

	/* Count IDAT chunks and confirm each payload <= 65536 bytes. */
	idat_count = 0;
	at = 8U;
	while (at + 12U <= out_size) {
		uint32_t len;

		len = ((uint32_t)png_bytes[at] << 24) |
		      ((uint32_t)png_bytes[at + 1] << 16) |
		      ((uint32_t)png_bytes[at + 2] << 8) |
		      (uint32_t)png_bytes[at + 3];
		if (memcmp(png_bytes + at + 4, "IDAT", 4) == 0) {
			idat_count++;
			if (len > 65536U)
				fail_msg("split_idat: IDAT chunk length %u exceeds 65536", (unsigned)len);
		}
		at += 12U + (size_t)len;
	}
	if (idat_count < 2)
		fail_msg("split_idat: expected >= 2 IDAT chunks, got %d", idat_count);

	memset(&rimg, 0, sizeof(rimg));
	rimg.version = PNG_IMAGE_VERSION;
	if (!png_image_begin_read_from_memory(&rimg, png_bytes, out_size) ||
	    !(rimg.format = PNG_FORMAT_RGBA, png_image_finish_read(&rimg, NULL, decoded, 0, NULL))) {
		fail_msg("split_idat: readback failed");
	} else if (memcmp(decoded, pixels, (size_t)w * (size_t)h * 4U) != 0) {
		fail_msg("split_idat: decoded pixels mismatch");
	}

	free(png_bytes);
	free(pixels);
	free(decoded);
}

/* Verifies unsupported formats, dimensions, and bad arguments fail cleanly. */
static void
test_png_writer_errors(void)
{
	uint8_t dummy[16];
	png_image img;
	png_alloc_size_t bytes;

	memset(dummy, 0, sizeof(dummy));

	/* Linear 16-bit format is unsupported. */
	memset(&img, 0, sizeof(img));
	img.version = PNG_IMAGE_VERSION;
	img.width = 2U;
	img.height = 2U;
	img.format = PNG_FORMAT_RGBA | PNG_FORMAT_FLAG_LINEAR;
	bytes = 0;
	if (png_image_write_to_memory(&img, NULL, &bytes, 0, dummy, 0, NULL) != 0 || !PNG_IMAGE_FAILED(img))
		fail_msg("errors: linear format should fail");

	/* Colormap format is unsupported. */
	memset(&img, 0, sizeof(img));
	img.version = PNG_IMAGE_VERSION;
	img.width = 2U;
	img.height = 2U;
	img.format = PNG_FORMAT_RGB | PNG_FORMAT_FLAG_COLORMAP;
	bytes = 0;
	if (png_image_write_to_memory(&img, NULL, &bytes, 0, dummy, 0, dummy) != 0 || !PNG_IMAGE_FAILED(img))
		fail_msg("errors: colormap format should fail");

	/* AFIRST format is unsupported. */
	memset(&img, 0, sizeof(img));
	img.version = PNG_IMAGE_VERSION;
	img.width = 2U;
	img.height = 2U;
	img.format = PNG_FORMAT_ARGB;
	bytes = 0;
	if (png_image_write_to_memory(&img, NULL, &bytes, 0, dummy, 0, NULL) != 0 || !PNG_IMAGE_FAILED(img))
		fail_msg("errors: ARGB format should fail");

	/* Zero width and oversized width (> 32768) fail. */
	memset(&img, 0, sizeof(img));
	img.version = PNG_IMAGE_VERSION;
	img.width = 0U;
	img.height = 2U;
	img.format = PNG_FORMAT_RGBA;
	bytes = 0;
	if (png_image_write_to_memory(&img, NULL, &bytes, 0, dummy, 0, NULL) != 0 || !PNG_IMAGE_FAILED(img))
		fail_msg("errors: zero width should fail");

	memset(&img, 0, sizeof(img));
	img.version = PNG_IMAGE_VERSION;
	img.width = 32769U;
	img.height = 2U;
	img.format = PNG_FORMAT_RGBA;
	bytes = 0;
	if (png_image_write_to_memory(&img, NULL, &bytes, 0, dummy, 0, NULL) != 0 || !PNG_IMAGE_FAILED(img))
		fail_msg("errors: width > 32768 should fail");
}

/* Writes a HAL image via hal_write_image and reads it back via hal_create_image_with_png. */
static void
test_hal_png_roundtrip(
	const char *work_dir)
{
	struct hal_image *src;
	struct hal_image *dst;
	struct hal_wfile wf;
	uint8_t *file_bytes;
	size_t file_size;
	int x;
	int y;
	char path[512];

	src = NULL;
	if (!hal_create_image(13, 11, &src)) {
		fail_msg("hal_png_roundtrip: hal_create_image failed");
		return;
	}
	for (y = 0; y < 11; y++) {
		for (x = 0; x < 13; x++) {
			src->pixels[y * 13 + x] = hal_make_pixel(
				(uint32_t)((x * 19 + y * 23) & 0xff),
				(uint32_t)((x * 31 + y * 7) & 0xff),
				(uint32_t)((x * 11 + y * 41) & 0xff),
				(uint32_t)((x * 5 + y * 59) & 0xff));
		}
	}

	/* Failing wfile must cause hal_write_image to return false. */
	memset(&wf, 0, sizeof(wf));
	wf.fail_write = 1;
	if (hal_write_image(src, &wf))
		fail_msg("hal_png_roundtrip: hal_write_image should fail on write error");

	snprintf(path, sizeof(path), "%s/hal_roundtrip.png", work_dir);
	wf.fp = fopen(path, "wb");
	wf.fail_write = 0;
	if (wf.fp == NULL) {
		fail_msg("hal_png_roundtrip: cannot open %s", path);
		hal_destroy_image(src);
		return;
	}
	if (!hal_write_image(src, &wf)) {
		fclose(wf.fp);
		fail_msg("hal_png_roundtrip: hal_write_image failed");
		hal_destroy_image(src);
		return;
	}
	fclose(wf.fp);

	file_bytes = read_whole_file(path, &file_size);
	if (file_bytes == NULL) {
		fail_msg("hal_png_roundtrip: cannot re-read %s", path);
		hal_destroy_image(src);
		return;
	}

	dst = (struct hal_image *)(uintptr_t)0x1;
	if (!hal_create_image_with_png(file_bytes, file_size, &dst)) {
		fail_msg("hal_png_roundtrip: hal_create_image_with_png failed");
		free(file_bytes);
		hal_destroy_image(src);
		return;
	}
	if (dst == NULL || dst->width != 13 || dst->height != 11) {
		fail_msg("hal_png_roundtrip: dimension mismatch");
	} else {
		for (y = 0; y < 11; y++) {
			for (x = 0; x < 13; x++) {
				hal_pixel_t a = src->pixels[y * 13 + x];
				hal_pixel_t b = dst->pixels[y * 13 + x];

				if (hal_get_pixel_a(a) != hal_get_pixel_a(b) ||
				    hal_get_pixel_r(a) != hal_get_pixel_r(b) ||
				    hal_get_pixel_g(a) != hal_get_pixel_g(b) ||
				    hal_get_pixel_b(a) != hal_get_pixel_b(b)) {
					fail_msg("hal_png_roundtrip: pixel mismatch at (%d,%d)", x, y);
					y = 11;
					break;
				}
			}
		}
	}

	free(file_bytes);
	hal_destroy_image(dst);
	hal_destroy_image(src);
}

/* Ensures PNGs exceeding 16384 on a side are refused with *img == NULL. */
static void
test_hal_png_too_large(void)
{
	/* 16385x1 PNG header + empty zlib stream so chunk parser reaches size check. */
	uint8_t data[8 + 25 + 23 + 12];
	static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
	uint8_t ihdr[13];
	uint8_t idat[11];
	uint32_t crc;
	struct hal_image *img;
	size_t at;

	memcpy(data, sig, 8);
	at = 8;

	/* IHDR: width=16385, height=1, 8-bit RGBA. */
	memset(ihdr, 0, sizeof(ihdr));
	ihdr[2] = 0x40;
	ihdr[3] = 0x01;
	ihdr[7] = 0x01;
	ihdr[8] = 8;
	ihdr[9] = 6;

	data[at + 0] = 0; data[at + 1] = 0; data[at + 2] = 0; data[at + 3] = 13;
	memcpy(data + at + 4, "IHDR", 4);
	memcpy(data + at + 8, ihdr, 13);
	crc = (uint32_t)crc32(crc32(0L, NULL, 0), data + at + 4, 17);
	data[at + 21] = (uint8_t)(crc >> 24);
	data[at + 22] = (uint8_t)(crc >> 16);
	data[at + 23] = (uint8_t)(crc >> 8);
	data[at + 24] = (uint8_t)crc;
	at += 25;

	/* Minimal dummy IDAT. */
	memset(idat, 0, sizeof(idat));
	idat[0] = 0x78;
	idat[1] = 0x9c;
	data[at + 0] = 0; data[at + 1] = 0; data[at + 2] = 0; data[at + 3] = 11;
	memcpy(data + at + 4, "IDAT", 4);
	memcpy(data + at + 8, idat, 11);
	crc = (uint32_t)crc32(crc32(0L, NULL, 0), data + at + 4, 15);
	data[at + 19] = (uint8_t)(crc >> 24);
	data[at + 20] = (uint8_t)(crc >> 16);
	data[at + 21] = (uint8_t)(crc >> 8);
	data[at + 22] = (uint8_t)crc;
	at += 23;

	/* IEND. */
	data[at + 0] = 0; data[at + 1] = 0; data[at + 2] = 0; data[at + 3] = 0;
	memcpy(data + at + 4, "IEND", 4);
	crc = (uint32_t)crc32(crc32(0L, NULL, 0), data + at + 4, 4);
	data[at + 8] = (uint8_t)(crc >> 24);
	data[at + 9] = (uint8_t)(crc >> 16);
	data[at + 10] = (uint8_t)(crc >> 8);
	data[at + 11] = (uint8_t)crc;

	img = (struct hal_image *)(uintptr_t)0x1;
	if (hal_create_image_with_png(data, sizeof(data), &img)) {
		fail_msg("png_too_large: width 16385 should fail");
		hal_destroy_image(img);
	} else if (img != NULL) {
		fail_msg("png_too_large: *img not reset to NULL");
	}
}

/* Ensures damaged JPEG and WebP inputs return false without exiting the process. */
static void
test_hal_corrupt_jpeg_webp(void)
{
	static const uint8_t bad_jpeg1[] = { 0x00, 0x01, 0x02, 0x03 };
	static const uint8_t bad_jpeg2[] = { 0xff, 0xd8, 0xff, 0xe0, 0x00, 0x02, 0xff, 0xd9 };
	static const uint8_t bad_webp1[] = { 'R', 'I', 'F', 'F', 12, 0, 0, 0, 'W', 'E', 'B', 'P', 'V', 'P', '8', ' ' };
	static const uint8_t bad_webp2[] = {
		'R', 'I', 'F', 'F', 22, 0, 0, 0, 'W', 'E', 'B', 'P',
		'V', 'P', '8', 'X', 10, 0, 0, 0, 0x00, 0, 0, 0,
		0x00, 0x40, 0x00, /* width - 1 = 16384 -> width = 16385 */
		0x00, 0x00, 0x00  /* height - 1 = 0 -> height = 1 */
	};
	struct hal_image *img;

	img = (struct hal_image *)(uintptr_t)0x1;
	if (hal_create_image_with_jpeg(bad_jpeg1, sizeof(bad_jpeg1), &img) || img != NULL)
		fail_msg("corrupt_jpeg1: failed expectation");

	img = (struct hal_image *)(uintptr_t)0x1;
	if (hal_create_image_with_jpeg(bad_jpeg2, sizeof(bad_jpeg2), &img) || img != NULL)
		fail_msg("corrupt_jpeg2: failed expectation");

	img = (struct hal_image *)(uintptr_t)0x1;
	if (hal_create_image_with_webp(bad_webp1, sizeof(bad_webp1), &img) || img != NULL)
		fail_msg("corrupt_webp1: failed expectation");

	img = (struct hal_image *)(uintptr_t)0x1;
	if (hal_create_image_with_webp(bad_webp2, sizeof(bad_webp2), &img) || img != NULL)
		fail_msg("corrupt_webp2: failed expectation");
}

/* Verifies solid red, green, and blue PNG, JPEG, and WebP samples generated in work_dir. */
static void
test_solid_samples(
	const char *work_dir)
{
	char path[512];

	snprintf(path, sizeof(path), "%s/solid_red.png", work_dir);
	test_solid_one(path, 0, 255, 0, 0, 0);
	snprintf(path, sizeof(path), "%s/solid_green.png", work_dir);
	test_solid_one(path, 0, 0, 255, 0, 0);
	snprintf(path, sizeof(path), "%s/solid_blue.png", work_dir);
	test_solid_one(path, 0, 0, 0, 255, 0);

	snprintf(path, sizeof(path), "%s/solid_red.jpg", work_dir);
	test_solid_one(path, 1, 255, 0, 0, 4);
	snprintf(path, sizeof(path), "%s/solid_green.jpg", work_dir);
	test_solid_one(path, 1, 0, 255, 0, 4);
	snprintf(path, sizeof(path), "%s/solid_blue.jpg", work_dir);
	test_solid_one(path, 1, 0, 0, 255, 4);

	snprintf(path, sizeof(path), "%s/solid_red.webp", work_dir);
	test_solid_one(path, 2, 255, 0, 0, 0);
	snprintf(path, sizeof(path), "%s/solid_green.webp", work_dir);
	test_solid_one(path, 2, 0, 255, 0, 0);
	snprintf(path, sizeof(path), "%s/solid_blue.webp", work_dir);
	test_solid_one(path, 2, 0, 0, 255, 0);
}

/* Checks one solid-colour image file (kind: 0=PNG, 1=JPEG, 2=WebP). */
static void
test_solid_one(
	const char *path,
	int kind,
	uint8_t er,
	uint8_t eg,
	uint8_t eb,
	int tol)
{
	uint8_t *data;
	size_t size;
	struct hal_image *img;
	bool ok;
	hal_pixel_t px;
	int r, g, b, a;

	data = read_whole_file(path, &size);
	if (data == NULL) {
		fail_msg("solid: missing %s", path);
		return;
	}

	img = NULL;
	if (kind == 0)
		ok = hal_create_image_with_png(data, size, &img);
	else if (kind == 1)
		ok = hal_create_image_with_jpeg(data, size, &img);
	else
		ok = hal_create_image_with_webp(data, size, &img);

	free(data);
	if (!ok || img == NULL) {
		fail_msg("solid: decode failed for %s", path);
		return;
	}

	px = img->pixels[0];
	r = (int)hal_get_pixel_r(px);
	g = (int)hal_get_pixel_g(px);
	b = (int)hal_get_pixel_b(px);
	a = (int)hal_get_pixel_a(px);
	if (abs(r - (int)er) > tol || abs(g - (int)eg) > tol ||
	    abs(b - (int)eb) > tol || a != 255) {
		fail_msg("solid: %s pixel=(%d,%d,%d,%d) expected=(%u,%u,%u,255)",
			 path, r, g, b, a, er, eg, eb);
	}

	hal_destroy_image(img);
}

/* Decodes every PNG path listed in list_path through hal_create_image_with_png. */
static void
test_game_png_list(
	const char *list_path)
{
	FILE *fp;
	char line[1024];
	int count;

	fp = fopen(list_path, "r");
	if (fp == NULL) {
		fail_msg("game_png_list: cannot open %s", list_path);
		return;
	}

	count = 0;
	while (fgets(line, sizeof(line), fp) != NULL) {
		size_t len;
		uint8_t *data;
		size_t size;
		struct hal_image *img;

		len = strlen(line);
		while (len > 0U && (line[len - 1U] == '\n' || line[len - 1U] == '\r'))
			line[--len] = '\0';
		if (len == 0U)
			continue;

		data = read_whole_file(line, &size);
		if (data == NULL) {
			fail_msg("game_png_list: cannot read %s", line);
			continue;
		}
		img = NULL;
		if (!hal_create_image_with_png(data, size, &img) || img == NULL) {
			fail_msg("game_png_list: decode failed for %s", line);
		} else {
			hal_destroy_image(img);
			count++;
		}
		free(data);
	}

	fclose(fp);
	printf("game PNGs decoded: %d\n", count);
}
