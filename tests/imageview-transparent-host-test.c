/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A transparent PNG keeps its transparency in the pixels Image Viewer
 * holds, so that a copy of the image has it too; only what is shown is
 * laid over the checkerboard.
 *
 *   test FOLDER	an empty folder of the test's own
 */

#include "userland/desktop/imageview/imageview.h"
#include "userland/desktop/picture/png-write.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The side of the picture. */
#define TEST_SIDE	32

static int failures;

static void expect(int condition, const char *what);

/* Counts a check that failed. */
static void
expect(
	int condition,
	const char *what)
{
	/* A check that holds says nothing. */
	if (condition)
		return;
	failures++;
	printf("FAIL %s\n", what);
}

/* The viewer's log line is not wanted here. */
void
iv_log(
	const char *format,
	...)
{
	UNUSED_PARAMETER(format);
}

/* The viewer's clock, which stands still here. */
uint64_t
iv_clock(void)
{
	return 0;
}

/* Runs the checks. */
int
main(
	int argc,
	char **argv)
{
	uint32_t pixels[TEST_SIDE * TEST_SIDE];
	struct iv_image image;
	char path[1024];
	unsigned char *png;
	uint32_t light;
	uint32_t dark;
	size_t size;
	size_t written;
	FILE *file;
	int index;
	int differs;
	int error;

	/* A picture: the left half clear, the right half a half-transparent red (premultiplied). */
	if (argc < 2)
		return 2;
	for (index = 0; index < TEST_SIDE * TEST_SIDE; index++) {
		pixels[index] = 0U;
		if (index % TEST_SIDE >= TEST_SIDE / 2)
			pixels[index] = 0x80800000U;
	}

	/* The picture in a file. */
	error = kl_picture_png(pixels, TEST_SIDE, TEST_SIDE, TEST_SIDE, &png, &size);
	if (error != 0)
		return 2;
	snprintf(path, sizeof(path), "%s/clear.png", argv[1]);
	file = fopen(path, "wb");
	if (file == NULL)
		return 2;
	written = fwrite(png, 1U, size, file);
	(void)fclose(file);
	free(png);
	if (written != size)
		return 2;

	/* The pixels held are the file's. */
	error = iv_image_load(&image, path, 0);
	expect(error == 0, "the picture is read");
	if (error == 0) {
		expect(image.has_alpha, "it lets something through");
		differs = memcmp(image.levels[0].pixels, pixels, sizeof(pixels));
		expect(differs == 0, "the pixels held are the file's, transparent where it is");
	}

	/* What is shown is opaque, over two squares that differ. */
	light = iv_image_shown(0U, 0, 0);
	dark = iv_image_shown(0U, 8, 0);
	expect(light >> 24 == 255U && dark >> 24 == 255U && light != dark, "clear parts show the checkerboard");
	expect(iv_image_shown(0xff102030U, 8, 0) == 0xff102030U, "an opaque pixel is shown as it is");
	iv_image_free(&image);

	/* The result. */
	if (failures != 0) {
		printf("imageview-transparent: FAIL (%d)\n", failures);
		return 1;
	}
	printf("imageview-transparent: PASS\n");
	return 0;
}
