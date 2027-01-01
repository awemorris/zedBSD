/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of a screenshot of a desktop the compositor turns for its
 * panel (userland/desktop/wayland/screenshot.c): the pixels copied from
 * the panel's image are turned back before they are encoded, so that the
 * file shows the desktop as it was drawn, at each angle.
 *
 *   sh tests/wayland-screenshot-turned-host-test.sh
 */

#include "userland/desktop/wayland/screenshot.c"

/* The desktop's size, as it is drawn. */
#define TEST_WIDTH	5U
#define TEST_HEIGHT	3U

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

static void test_angle(unsigned rotation);

/*
 * Runs the cases and reports the count.
 */
int
main(
	void)
{
	/* Each angle. */
	test_angle(KWL_ROTATE_0);
	test_angle(KWL_ROTATE_90);
	test_angle(KWL_ROTATE_180);
	test_angle(KWL_ROTATE_270);

	/* The count. */
	printf("wayland-screenshot-turned: %u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0U)
		return 1;
	return 0;
}

/* Turns a small desktop's picture as the compositor does for its panel, and checks that it comes back as it was drawn. */
static void
test_angle(
	unsigned rotation)
{
	struct screenshot_job job;
	const uint8_t *pixel;
	uint32_t width;
	uint32_t height;
	uint32_t row;
	uint32_t column;
	int32_t x;
	int32_t y;
	int error;

	/* The panel's image: each pixel of the desktop names its own place. */
	memset(&job, 0, sizeof(job));
	kwl_rotate_size(rotation, TEST_WIDTH, TEST_HEIGHT, &width, &height);
	job.pixels = calloc((size_t)width * height, 4U);
	job.width = width;
	job.height = height;
	job.rotation = rotation;
	for (row = 0U; row < TEST_HEIGHT; row++) {
		for (column = 0U; column < TEST_WIDTH; column++) {
			kwl_rotate_point(rotation, width, height, (int32_t)column, (int32_t)row, &x, &y);
			job.pixels[((size_t)y * width + (size_t)x) * 4U] = (uint8_t)column;
			job.pixels[((size_t)y * width + (size_t)x) * 4U + 1U] = (uint8_t)row;
		}
	}

	/* The desktop's own size comes back. */
	error = screenshot_upright(&job);
	test_checks++;
	if (error != 0 || job.width != TEST_WIDTH || job.height != TEST_HEIGHT) {
		printf("FAIL %u: %ux%u (error %d)\n", rotation, job.width, job.height, error);
		test_failures++;
		free(job.pixels);
		return;
	}

	/* And each pixel where it was drawn. */
	for (row = 0U; row < TEST_HEIGHT; row++) {
		for (column = 0U; column < TEST_WIDTH; column++) {
			pixel = job.pixels + ((size_t)row * TEST_WIDTH + column) * 4U;
			test_checks++;
			if (pixel[0] != column || pixel[1] != row) {
				printf("FAIL %u: %u,%u has %u,%u\n", rotation, column, row, pixel[0], pixel[1]);
				test_failures++;
			}
		}
	}

	/* The picture. */
	free(job.pixels);
}
