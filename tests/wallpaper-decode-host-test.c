/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A host test of the wallpaper's decoding (userland/desktop/picture/
 * wallpaper.c) on the pictures tests/wallpaper-decode-fixtures.py writes
 * into the folder given ($1): each EXIF orientation turned upright, EXIF
 * blocks that lie read as stored, large JPEGs scaled within the limits,
 * ordinary pictures decoded as libjpeg and libpng decode them, and cut or
 * impossible ones refused.
 */

#include "userland/desktop/picture/wallpaper.h"

#include <jpeglib.h>
#include <png/png.h>
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do { if (!(condition)) { printf("FAIL line %d (%s): %s\n", __LINE__, label, #condition); failed++; } else { passed++; } } while (0)

static int passed;
static int failed;
static const char *folder;
static const char *label = "";

/* The colours of the 4 by 2 picture, as the fixtures write them. */
static const unsigned char colours[8][3] = {
	{ 255, 0, 0 }, { 0, 255, 0 }, { 0, 0, 255 }, { 255, 255, 0 },
	{ 255, 0, 255 }, { 0, 255, 255 }, { 0, 0, 0 }, { 255, 255, 255 }
};

/* Reads a fixture whole. */
static unsigned char *
load(const char *name, size_t *size)
{
	char path[1024];
	unsigned char *data;
	FILE *file;
	long length;

	label = name;
	(void)snprintf(path, sizeof(path), "%s/%s", folder, name);
	file = fopen(path, "rb");
	assert(file != NULL);
	assert(fseek(file, 0, SEEK_END) == 0);
	length = ftell(file);
	assert(fseek(file, 0, SEEK_SET) == 0);
	data = malloc((size_t)length);
	assert(data != NULL);
	assert(fread(data, 1U, (size_t)length, file) == (size_t)length);
	(void)fclose(file);
	*size = (size_t)length;
	return data;
}

/* Decodes a fixture. */
static int
decode(const char *name, struct kl_wallpaper_image *image)
{
	unsigned char *data;
	size_t size;
	int error;

	data = load(name, &size);
	error = kl_wallpaper_decode(data, size, image);
	free(data);
	return error;
}

/* Tells whether a pixel is near a colour (JPEG at quality 100 loses a little). */
static int
near(const unsigned char *pixel, const unsigned char *colour)
{
	int channel;

	for (channel = 0; channel < 3; channel++) {
		if (abs((int)pixel[channel] - (int)colour[channel]) > 8)
			return 0;
	}
	return 1;
}

/*
 * Checks one orientation: each stored pixel is at the place the EXIF
 * standard gives it (which side the stored row 0 and column 0 are on).
 */
static void
check_orientation(int orientation)
{
	struct kl_wallpaper_image image;
	char name[32];
	int sx;
	int sy;
	int x;
	int y;
	int good;

	(void)snprintf(name, sizeof(name), "o%d.jpg", orientation);
	CHECK(decode(name, &image) == 0);
	CHECK(image.width == (orientation >= 5 ? 2U : 4U));
	CHECK(image.height == (orientation >= 5 ? 4U : 2U));
	good = 1;
	for (sy = 0; sy < 2; sy++) {
		for (sx = 0; sx < 4; sx++) {
			switch (orientation) {
			case 1: x = sx; y = sy; break;	/* row 0 top, column 0 left */
			case 2: x = 3 - sx; y = sy; break;	/* top, right */
			case 3: x = 3 - sx; y = 1 - sy; break;	/* bottom, right */
			case 4: x = sx; y = 1 - sy; break;	/* bottom, left */
			case 5: x = sy; y = sx; break;	/* left, top */
			case 6: x = 1 - sy; y = sx; break;	/* right, top */
			case 7: x = 1 - sy; y = 3 - sx; break;	/* right, bottom */
			default: x = sy; y = 3 - sx; break;	/* left, bottom */
			}
			if (image.rgb != NULL && !near(image.rgb + ((size_t)y * image.width + (size_t)x) * 3U, colours[sy * 4 + sx]))
				good = 0;
		}
	}
	CHECK(good);
	free(image.rgb);
}

/* Decodes a JPEG with libjpeg's defaults into RGB, as the reference. */
static unsigned char *
reference_jpeg(const char *name, unsigned *width, unsigned *height)
{
	struct jpeg_decompress_struct info;
	struct jpeg_error_mgr error;
	unsigned char *data;
	unsigned char *rgb;
	JSAMPROW row;
	size_t size;

	data = load(name, &size);
	info.err = jpeg_std_error(&error);
	jpeg_create_decompress(&info);
	jpeg_mem_src(&info, data, (unsigned long)size);
	(void)jpeg_read_header(&info, TRUE);
	info.out_color_space = JCS_RGB;
	(void)jpeg_start_decompress(&info);
	rgb = malloc((size_t)info.output_width * info.output_height * 3U);
	assert(rgb != NULL);
	while (info.output_scanline < info.output_height) {
		row = rgb + (size_t)info.output_scanline * info.output_width * 3U;
		(void)jpeg_read_scanlines(&info, &row, 1U);
	}
	*width = info.output_width;
	*height = info.output_height;
	(void)jpeg_finish_decompress(&info);
	jpeg_destroy_decompress(&info);
	free(data);
	return rgb;
}

/* A JPEG that must be as libjpeg decodes it. */
static void
check_same_jpeg(const char *name)
{
	struct kl_wallpaper_image image;
	unsigned char *rgb;
	unsigned width;
	unsigned height;

	rgb = reference_jpeg(name, &width, &height);
	CHECK(decode(name, &image) == 0);
	CHECK(image.width == width && image.height == height);
	CHECK(image.rgb != NULL && memcmp(image.rgb, rgb, (size_t)width * height * 3U) == 0);
	free(image.rgb);
	free(rgb);
}

/* A PNG that must be as libpng reads it over black. */
static void
check_same_png(const char *name)
{
	struct kl_wallpaper_image image;
	png_image png;
	png_color black;
	unsigned char *data;
	unsigned char *rgb;
	size_t size;

	data = load(name, &size);
	memset(&png, 0, sizeof(png));
	png.version = PNG_IMAGE_VERSION;
	assert(png_image_begin_read_from_memory(&png, data, size));
	png.format = PNG_FORMAT_RGB;
	rgb = malloc(PNG_IMAGE_SIZE(png));
	assert(rgb != NULL);
	memset(&black, 0, sizeof(black));
	assert(png_image_finish_read(&png, &black, rgb, 0, NULL));
	free(data);
	CHECK(decode(name, &image) == 0);
	CHECK(image.width == png.width && image.height == png.height);
	CHECK(image.rgb != NULL && memcmp(image.rgb, rgb, (size_t)png.width * png.height * 3U) == 0);
	free(image.rgb);
	free(rgb);
}

/* A large one, scaled: its size and its colour. */
static void
check_scaled(const char *name, unsigned width, unsigned height, unsigned char red, unsigned char green, unsigned char blue)
{
	struct kl_wallpaper_image image;
	unsigned char colour[3];

	colour[0] = red;
	colour[1] = green;
	colour[2] = blue;
	CHECK(decode(name, &image) == 0);
	CHECK(image.width == width && image.height == height);
	CHECK(image.rgb != NULL && near(image.rgb, colour));
	free(image.rgb);
}

int
main(int argc, char **argv)
{
	struct kl_wallpaper_image image;
	unsigned char *data;
	char name[32];
	size_t size;
	int orientation;
	int lies;
	int index;
	int error;

	assert(argc == 2);
	folder = argv[1];

	for (orientation = 1; orientation <= 8; orientation++)
		check_orientation(orientation);

	data = load("lies", &size);
	assert(size < sizeof(name));
	memcpy(name, data, size);
	name[size] = '\0';
	lies = atoi(name);
	free(data);
	for (index = 0; index < lies; index++) {
		(void)snprintf(name, sizeof(name), "lie%d.jpg", index);
		error = decode(name, &image);
		CHECK(error == 0 && image.width == 4U && image.height == 2U);
		free(image.rgb);
	}

	check_scaled("wide.jpg", 4500U, 50U, 10, 200, 30);
	check_scaled("large.jpg", 3000U, 2000U, 200, 30, 90);
	check_scaled("large6.jpg", 2000U, 3000U, 200, 30, 90);
	CHECK(decode("huge.jpg", &image) == EFBIG && image.rgb == NULL);
	CHECK(decode("wide.png", &image) == EFBIG && image.rgb == NULL);

	check_same_jpeg("normal.jpg");
	check_same_jpeg("normal1.jpg");
	check_same_png("normal.png");

	/* Cut off: read with what is there, or refused; nothing leaks (LeakSanitizer). */
	error = decode("cut.jpg", &image);
	CHECK(error == 0 || error == EINVAL);
	free(image.rgb);
	CHECK(decode("cuthead.jpg", &image) == EINVAL && image.rgb == NULL);

	printf("wallpaper-decode-host-test: %d passed, %d failed\n", passed, failed);
	return failed != 0;
}
