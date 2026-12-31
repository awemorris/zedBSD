/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the conversion of a picture of pixels into the NV12 planes that the
 * compositor sends to a remote display
 * (userland/desktop/wayland/remote-encoder.c).  The conversion is BT.709 in
 * full range:
 *
 *   Y  = ( 13933 R + 46871 G +  4732 B              + 32768) >> 16
 *   Cb = ( -7509 R - 25259 G + 32768 B + (128 << 16) + 32768) >> 16
 *   Cr = ( 32768 R - 29763 G -  3005 B + (128 << 16) + 32768) >> 16
 *
 * each kept in 0 to 255, the chroma from the mean of 2 by 2 pixels, rounded.
 * The expected values are computed by hand from these lines.  The terminal's
 * conversion back (apps/terminal/common/rdp-h264sw.c) then gives each of
 * 4096 colours back within one step.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -ffunction-sections -fdata-sections \
 *    -Wl,--gc-sections -I. -Iapps/terminal/common -Iuserland/desktop/wayland tests/wayland-i420-host-test.c \
 *    userland/desktop/wayland/remote-encoder.c apps/terminal/common/rdp-h264sw.c -o build/tmp/wayland-i420-host-test && \
 *    build/tmp/wayland-i420-host-test
 */

#include "userland/desktop/wayland/remote-encoder.h"

#include "apps/terminal/common/rdp-decoder.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The value that bytes the conversion must not write are filled with. */
#define SENTINEL	0xAAU

/* A colour and the luma and chroma a picture of it alone gives. */
struct test_colour {
	const char *what;
	uint8_t red;
	uint8_t green;
	uint8_t blue;
	uint8_t luma;
	uint8_t cb;
	uint8_t cr;
};

/* Black, white, the six pure colours and a middle gray. */
static const struct test_colour test_colours[] = {
	{ "black", 0U, 0U, 0U, 0U, 128U, 128U },
	{ "white", 255U, 255U, 255U, 255U, 128U, 128U },
	{ "red", 255U, 0U, 0U, 54U, 99U, 255U },
	{ "green", 0U, 255U, 0U, 182U, 30U, 12U },
	{ "blue", 0U, 0U, 255U, 18U, 255U, 116U },
	{ "yellow", 255U, 255U, 0U, 237U, 1U, 140U },
	{ "cyan", 0U, 255U, 255U, 201U, 157U, 1U },
	{ "magenta", 255U, 0U, 255U, 73U, 226U, 244U },
	{ "gray", 128U, 128U, 128U, 128U, 128U, 128U }
};

/* The checks that did not hold. */
static unsigned failures;

static void check(const char *what, int held);
static void load(const uint8_t *pixels, uint32_t width, uint32_t height, int is_rgba, uint8_t *picture, size_t picture_bytes);
static void put_pixel(uint8_t *pixel, int is_rgba, uint8_t red, uint8_t green, uint8_t blue);
static void test_grays(void);
static void test_pure_colours(void);
static void test_mean(void);
static void test_odd_size(void);
static void test_round_trip(void);
static int near(uint32_t pixel, unsigned red, unsigned green, unsigned blue);

/*
 * Runs every case.
 */
int
main(
	void)
{
	test_grays();
	test_pure_colours();
	test_mean();
	test_odd_size();
	test_round_trip();

	/* Reports whether every check held. */
	if (failures != 0U) {
		printf("wayland-i420: FAIL (%u)\n", failures);
		return 1;
	}
	printf("wayland-i420: PASS\n");

	/* Succeeded: every check held. */
	return 0;
}

/* Counts a check that did not hold. */
static void
check(
	const char *what,
	int held)
{
	if (held)
		return;
	printf("FAIL: %s\n", what);
	failures++;
}

/* Converts pixels into picture with a remote encoder that has no encoder. */
static void
load(
	const uint8_t *pixels,
	uint32_t width,
	uint32_t height,
	int is_rgba,
	uint8_t *picture,
	size_t picture_bytes)
{
	struct kwl_remote_encoder remote;

	/* The conversion reads only the size and the picture. */
	memset(&remote, 0, sizeof(remote));
	remote.picture = picture;
	remote.picture_bytes = picture_bytes;
	remote.width = width;
	remote.height = height;
	kwl_remote_encoder_load(&remote, pixels, is_rgba);
}

/* Writes one pixel in the byte order asked for, with an alpha that must not matter. */
static void
put_pixel(
	uint8_t *pixel,
	int is_rgba,
	uint8_t red,
	uint8_t green,
	uint8_t blue)
{
	/* The first byte is red for an RGBA picture and blue for a BGRA one. */
	if (is_rgba) {
		pixel[0] = red;
		pixel[2] = blue;
	} else {
		pixel[0] = blue;
		pixel[2] = red;
	}
	pixel[1] = green;
	pixel[3] = 7U;
}

/* Every gray keeps its value as its luma, with no chroma. */
static void
test_grays(void)
{
	uint8_t pixels[2U * 2U * 4U];
	uint8_t picture[6];
	unsigned value;
	unsigned at;

	for (value = 0U; value < 256U; value++) {
		for (at = 0U; at < 4U; at++)
			put_pixel(pixels + at * 4U, 0, (uint8_t)value, (uint8_t)value, (uint8_t)value);
		load(pixels, 2U, 2U, 0, picture, sizeof(picture));
		for (at = 0U; at < 4U; at++)
			check("gray luma", picture[at] == value);
		check("gray chroma", picture[4] == 128U && picture[5] == 128U);
	}
}

/* The colours of the table, in both byte orders. */
static void
test_pure_colours(void)
{
	const struct test_colour *colour;
	uint8_t pixels[4U * 2U * 4U];
	uint8_t picture[4U * 2U * 3U / 2U];
	size_t index;
	unsigned before;
	unsigned at;
	int is_rgba;

	for (is_rgba = 0; is_rgba < 2; is_rgba++) {
		for (index = 0U; index < sizeof(test_colours) / sizeof(test_colours[0]); index++) {
			before = failures;
			colour = &test_colours[index];
			for (at = 0U; at < 4U * 2U; at++)
				put_pixel(pixels + at * 4U, is_rgba, colour->red, colour->green, colour->blue);
			memset(picture, 0, sizeof(picture));
			load(pixels, 4U, 2U, is_rgba, picture, sizeof(picture));
			for (at = 0U; at < 4U * 2U; at++)
				check("colour luma", picture[at] == colour->luma);
			for (at = 8U; at < sizeof(picture); at += 2U)
				check("colour chroma", picture[at] == colour->cb && picture[at + 1U] == colour->cr);
			if (failures != before)
				printf("in %s rgba=%d: Y %u Cb %u Cr %u\n", colour->what, is_rgba, picture[0], picture[8], picture[9]);
		}
	}
}

/* The chroma of a block comes from the mean of its four pixels, rounded. */
static void
test_mean(void)
{
	uint8_t pixels[4U * 2U * 4U];
	uint8_t picture[4U * 2U * 3U / 2U];
	unsigned at;
	unsigned is_red;
	uint8_t green;

	/*
	 * A checkerboard of red and blue: each 2 by 2 block has two of each, so
	 * its mean is R 128, G 0, B 128 (rounded), which is Cb 177 and Cr 186.
	 */
	for (at = 0U; at < 4U * 2U; at++) {
		is_red = ((at % 4U) + (at / 4U)) % 2U == 0U;
		put_pixel(pixels + at * 4U, 0, 0U, 0U, 255U);
		if (is_red)
			put_pixel(pixels + at * 4U, 0, 255U, 0U, 0U);
	}
	load(pixels, 4U, 2U, 0, picture, sizeof(picture));
	check("checker luma", picture[0] == 54U && picture[1] == 18U && picture[4] == 18U && picture[5] == 54U);
	check("checker chroma", picture[8] == 177U && picture[9] == 186U && picture[10] == 177U && picture[11] == 186U);

	/*
	 * Three greens of 100 and one of 98 have the mean 99.5, which rounds to
	 * 100: Cb 89 and Cr 83 (a mean cut to 99 would give Cb 90).
	 */
	for (at = 0U; at < 4U * 2U; at++) {
		green = 100U;
		if (at == 5U)
			green = 98U;
		put_pixel(pixels + at * 4U, 0, 0U, green, 0U);
	}
	load(pixels, 4U, 2U, 0, picture, sizeof(picture));
	check("rounded mean luma", picture[0] == 72U && picture[5] == 70U);
	check("rounded mean chroma", picture[8] == 89U && picture[9] == 83U);
}

/* An odd size leaves the last column and row without chroma and writes nothing past it. */
static void
test_odd_size(void)
{
	uint8_t pixels[5U * 3U * 4U];
	uint8_t picture[40];
	unsigned at;
	int untouched;

	/* A white picture of 5 by 3, the planes followed by the sentinel. */
	for (at = 0U; at < 5U * 3U; at++)
		put_pixel(pixels + at * 4U, 0, 255U, 255U, 255U);
	memset(picture, SENTINEL, sizeof(picture));
	load(pixels, 5U, 3U, 0, picture, 5U * 3U * 3U / 2U);

	/* The 15 luma samples, then one row of two chroma pairs. */
	for (at = 0U; at < 15U; at++)
		check("odd luma", picture[at] == 255U);
	for (at = 15U; at < 19U; at++)
		check("odd chroma", picture[at] == 128U);
	untouched = 1;
	for (at = 19U; at < sizeof(picture); at++) {
		if (picture[at] != SENTINEL)
			untouched = 0;
	}
	check("nothing past the chroma", untouched);
}

/* Every colour in steps of 17 comes back within one step from the terminal's conversion. */
static void
test_round_trip(
	void)
{
	struct rdp_colour colour;
	uint8_t pixels[2U * 2U * 4U];
	uint8_t picture[6];
	uint32_t back;
	unsigned red;
	unsigned green;
	unsigned blue;
	unsigned at;
	unsigned far;

	rdp_colour_choose(1U, 1, &colour);
	far = 0U;
	for (red = 0U; red < 256U; red += 17U) {
		for (green = 0U; green < 256U; green += 17U) {
			for (blue = 0U; blue < 256U; blue += 17U) {
				for (at = 0U; at < 4U; at++)
					put_pixel(pixels + at * 4U, 0, (uint8_t)red, (uint8_t)green, (uint8_t)blue);
				load(pixels, 2U, 2U, 0, picture, sizeof(picture));
				back = rdp_colour_pixel(&colour, picture[0], picture[4], picture[5]);
				if (!near(back, red, green, blue))
					far++;
			}
		}
	}
	if (far != 0U)
		printf("%u colours came back too far\n", far);
	check("round trip", far == 0U);
}

/* Reports whether each channel of pixel is within one of the colour. */
static int
near(
	uint32_t pixel,
	unsigned red,
	unsigned green,
	unsigned blue)
{
	int difference;

	difference = (int)((pixel >> 16) & 0xFFU) - (int)red;
	if (difference < -1 || difference > 1)
		return 0;
	difference = (int)((pixel >> 8) & 0xFFU) - (int)green;
	if (difference < -1 || difference > 1)
		return 0;
	difference = (int)(pixel & 0xFFU) - (int)blue;
	if (difference < -1 || difference > 1)
		return 0;

	/* Succeeded: the pixel is the colour. */
	return 1;
}
