/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of a view's arithmetic (preview/view.h) and of preview_halve
 * (preview/scale.c).  The expected numbers are worked out by hand from the
 * form view.h describes.  Prints a line for each check that fails and exits
 * with 1 when any did.
 */

#include "userland/desktop/preview/preview.h"
#include "userland/desktop/preview/view.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* Reports a condition that does not hold, with its line. */
#define CHECK(condition)	check((condition), #condition, __LINE__)

/* The checks that have failed so far. */
static int failures;

static void check(int holds, const char *text, int line);
static struct preview_view_head head_of(int file_width, int file_height, int width, int height, unsigned frames);
static void test_levels(void);
static void test_small_levels(void);
static void test_frames(void);
static void test_header(void);
static void test_limits(void);
static void test_refused_heads(void);
static void test_refused_bytes(void);
static void test_halve(void);
static void expect_refused_head(struct preview_view_head head, int line);
static void expect_refused_bytes(const unsigned char bytes[PREVIEW_VIEW_HEADER], int line);

/*
 * Runs every check and reports whether all held.
 */
int
main(void)
{
	/* Each part of the form. */
	test_levels();
	test_small_levels();
	test_frames();
	test_header();
	test_limits();
	test_refused_heads();
	test_refused_bytes();
	test_halve();

	/* Any failed check fails the test. */
	if (failures != 0)
		return 1;

	/* Succeeded: every check held. */
	return 0;
}

/* Counts and prints a check that does not hold. */
static void
check(
	int holds,
	const char *text,
	int line)
{
	/* A check that holds says nothing. */
	if (holds)
		return;

	/* The one that failed. */
	printf("line %d: %s\n", line, text);
	failures++;
}

/* Builds a head from its five values. */
static struct preview_view_head
head_of(
	int file_width,
	int file_height,
	int width,
	int height,
	unsigned frames)
{
	struct preview_view_head head;

	/* The values as given, right or wrong. */
	head.file_width = file_width;
	head.file_height = file_height;
	head.width = width;
	head.height = height;
	head.frames = frames;

	/* The head. */
	return head;
}

/* A still picture of 4032x3024: five levels, one after another from the header's end. */
static void
test_levels(void)
{
	static const int widths[5] = { 4032, 2016, 1008, 504, 252 };
	static const int heights[5] = { 3024, 1512, 756, 378, 189 };
	struct preview_view_head head;
	struct preview_view_part part;
	unsigned index;
	unsigned parts;
	size_t bytes;
	int error;

	/* The head is taken, and has five levels. */
	head = head_of(4032, 3024, 4032, 3024, 0U);
	error = preview_view_check(&head);
	CHECK(error == 0);
	parts = preview_view_parts(&head);
	CHECK(parts == 5U);

	/* Each level's size. */
	for (index = 0; index < 5U; index++) {
		error = preview_view_part(&head, index, &part);
		CHECK(error == 0);
		CHECK(part.width == widths[index]);
		CHECK(part.height == heights[index]);
	}

	/* Level 0 follows the header; level 1 follows level 0. */
	error = preview_view_part(&head, 0U, &part);
	CHECK(error == 0);
	CHECK(part.offset == (size_t)64);
	error = preview_view_part(&head, 1U, &part);
	CHECK(error == 0);
	CHECK(part.offset == (size_t)64 + (size_t)4032 * 3024 * 4);

	/* There is no sixth. */
	error = preview_view_part(&head, 5U, &part);
	CHECK(error == EINVAL);

	/* 64 and 4 bytes of each of the 16241148 pixels of the five levels. */
	bytes = preview_view_bytes(&head);
	CHECK(bytes == (size_t)64964656);
}

/* The levels stop once the longer side is at most 256. */
static void
test_small_levels(void)
{
	struct preview_view_head head;
	struct preview_view_part part;
	unsigned parts;
	int error;

	/* 256x256 is already small. */
	head = head_of(256, 256, 256, 256, 0U);
	parts = preview_view_parts(&head);
	CHECK(parts == 1U);

	/* 257x1 is halved once, to 129x1. */
	head = head_of(257, 1, 257, 1, 0U);
	parts = preview_view_parts(&head);
	CHECK(parts == 2U);
	error = preview_view_part(&head, 0U, &part);
	CHECK(error == 0);
	CHECK(part.width == 257);
	CHECK(part.height == 1);
	error = preview_view_part(&head, 1U, &part);
	CHECK(error == 0);
	CHECK(part.width == 129);
	CHECK(part.height == 1);

	/* One pixel. */
	head = head_of(1, 1, 1, 1, 0U);
	parts = preview_view_parts(&head);
	CHECK(parts == 1U);
}

/* Sixty frames of 640x360: the delays after the header, then the frames of one size. */
static void
test_frames(void)
{
	struct preview_view_head head;
	struct preview_view_part part;
	unsigned parts;
	size_t bytes;
	int error;

	/* The head is taken, and its parts are its frames. */
	head = head_of(640, 360, 640, 360, 60U);
	error = preview_view_check(&head);
	CHECK(error == 0);
	parts = preview_view_parts(&head);
	CHECK(parts == 60U);

	/* The first follows 60 delays of 4 bytes. */
	error = preview_view_part(&head, 0U, &part);
	CHECK(error == 0);
	CHECK(part.offset == (size_t)64 + 240);

	/* The last follows 59 others, at the same size. */
	error = preview_view_part(&head, 59U, &part);
	CHECK(error == 0);
	CHECK(part.offset == (size_t)304 + (size_t)59 * 640 * 360 * 4);
	CHECK(part.width == 640);
	CHECK(part.height == 360);

	/* There is no sixty-first. */
	error = preview_view_part(&head, 60U, &part);
	CHECK(error == EINVAL);

	/* The whole file. */
	bytes = preview_view_bytes(&head);
	CHECK(bytes == (size_t)304 + (size_t)60 * 640 * 360 * 4);
}

/* The header's bytes, and a head read back as it was written. */
static void
test_header(void)
{
	static const unsigned char still[28] = {
		'K', 'V', 'I', 'W',
		1, 0, 0, 0,
		0xc0, 0x0f, 0, 0,
		0xd0, 0x0b, 0, 0,
		0xe0, 0x07, 0, 0,
		0xe8, 0x05, 0, 0,
		0, 0, 0, 0
	};
	struct preview_view_head head;
	struct preview_view_head back;
	unsigned char bytes[PREVIEW_VIEW_HEADER];
	unsigned index;
	int differs;
	int error;

	/* 4032x3024 written at 2016x1512, little endian, the rest zero. */
	head = head_of(4032, 3024, 2016, 1512, 0U);
	memset(bytes, 0xa5, sizeof(bytes));
	error = preview_view_encode(&head, bytes);
	CHECK(error == 0);
	differs = memcmp(bytes, still, sizeof(still));
	CHECK(differs == 0);
	for (index = 28U; index < PREVIEW_VIEW_HEADER; index++)
		CHECK(bytes[index] == 0);

	/* Read back. */
	memset(&back, 0xa5, sizeof(back));
	error = preview_view_decode(bytes, &back);
	CHECK(error == 0);
	CHECK(back.file_width == 4032);
	CHECK(back.file_height == 3024);
	CHECK(back.width == 2016);
	CHECK(back.height == 1512);
	CHECK(back.frames == 0U);

	/* An animation the same way. */
	head = head_of(640, 360, 320, 180, 300U);
	error = preview_view_encode(&head, bytes);
	CHECK(error == 0);
	CHECK(bytes[24] == 0x2c);
	CHECK(bytes[25] == 0x01);
	error = preview_view_decode(bytes, &back);
	CHECK(error == 0);
	CHECK(back.file_width == 640);
	CHECK(back.file_height == 360);
	CHECK(back.width == 320);
	CHECK(back.height == 180);
	CHECK(back.frames == 300U);
}

/* Heads at the limits are taken, and their files are within the largest. */
static void
test_limits(void)
{
	struct preview_view_head head;
	size_t bytes;
	int error;

	/* The most pixels, square. */
	head = head_of(8192, 8192, 8192, 8192, 0U);
	error = preview_view_check(&head);
	CHECK(error == 0);
	bytes = preview_view_bytes(&head);
	CHECK(bytes <= PREVIEW_VIEW_FILE_MAX);

	/* The most pixels, with the longest side. */
	head = head_of(32768, 2048, 32768, 2048, 0U);
	error = preview_view_check(&head);
	CHECK(error == 0);
	bytes = preview_view_bytes(&head);
	CHECK(bytes <= PREVIEW_VIEW_FILE_MAX);

	/* Two frames, the most frames, and the most bytes of 640x360 frames (291 of 921600 bytes). */
	head = head_of(640, 360, 640, 360, 2U);
	error = preview_view_check(&head);
	CHECK(error == 0);
	head = head_of(1, 1, 1, 1, 16384U);
	error = preview_view_check(&head);
	CHECK(error == 0);
	head = head_of(640, 360, 640, 360, 291U);
	error = preview_view_check(&head);
	CHECK(error == 0);
}

/* Heads that are refused, by the check and by the encoding. */
static void
test_refused_heads(void)
{
	/* Sides of nothing, below nothing and over the largest. */
	expect_refused_head(head_of(100, 100, 0, 100, 0U), __LINE__);
	expect_refused_head(head_of(100, 100, -1, 100, 0U), __LINE__);
	expect_refused_head(head_of(32769, 100, 32769, 100, 0U), __LINE__);
	expect_refused_head(head_of(100, 100, 100, 0, 0U), __LINE__);
	expect_refused_head(head_of(100, 100, 100, -1, 0U), __LINE__);
	expect_refused_head(head_of(100, 32769, 100, 32769, 0U), __LINE__);
	expect_refused_head(head_of(0, 100, 1, 100, 0U), __LINE__);
	expect_refused_head(head_of(100, 0, 100, 1, 0U), __LINE__);
	expect_refused_head(head_of(32769, 100, 100, 100, 0U), __LINE__);
	expect_refused_head(head_of(100, 32769, 100, 100, 0U), __LINE__);

	/* Written larger than the file's picture. */
	expect_refused_head(head_of(100, 100, 101, 100, 0U), __LINE__);
	expect_refused_head(head_of(100, 100, 100, 101, 0U), __LINE__);

	/* One row over the most pixels. */
	expect_refused_head(head_of(8192, 8193, 8192, 8193, 0U), __LINE__);

	/* One frame, one over the most frames, one over the most bytes, and a pair whose product overflows 32 bits. */
	expect_refused_head(head_of(100, 100, 100, 100, 1U), __LINE__);
	expect_refused_head(head_of(1, 1, 1, 1, 16385U), __LINE__);
	expect_refused_head(head_of(640, 360, 640, 360, 292U), __LINE__);
	expect_refused_head(head_of(32768, 2048, 32768, 2048, 16384U), __LINE__);
}

/* Headers that are refused, each a byte away from a good one, leaving the head all zero. */
static void
test_refused_bytes(void)
{
	static const unsigned changed[] = { 0U, 3U, 4U, 7U, 28U, 63U };
	struct preview_view_head head;
	unsigned char good[PREVIEW_VIEW_HEADER];
	unsigned char bytes[PREVIEW_VIEW_HEADER];
	unsigned index;
	int error;

	/* The good header. */
	head = head_of(100, 100, 100, 100, 0U);
	error = preview_view_encode(&head, good);
	CHECK(error == 0);

	/* The magic, the version and the reserved bytes, one byte at a time. */
	for (index = 0; index < sizeof(changed) / sizeof(changed[0]); index++) {
		memcpy(bytes, good, sizeof(bytes));
		bytes[changed[index]] ^= 1U;
		expect_refused_bytes(bytes, __LINE__);
	}

	/* A side no int holds, and a width larger than the file's. */
	memcpy(bytes, good, sizeof(bytes));
	memset(bytes + 16, 0xff, 4U);
	expect_refused_bytes(bytes, __LINE__);
	memcpy(bytes, good, sizeof(bytes));
	bytes[16] = 101;
	expect_refused_bytes(bytes, __LINE__);
}

/* Three pixels in a row halve to two: the first two averaged, the odd last one repeated. */
static void
test_halve(void)
{
	uint32_t pixels[3] = { 0xff000000U, 0xff0000ffU, 0x80808080U };
	struct preview_image source;
	struct preview_image half;
	int error;

	/* The three. */
	source.pixels = pixels;
	source.width = 3;
	source.height = 1;
	error = preview_halve(&source, &half);
	CHECK(error == 0);
	if (error != 0)
		return;

	/* Blue (0 + 255 + 0 + 255 + 2) / 4 = 128; the second is the last pixel four times. */
	CHECK(half.width == 2);
	CHECK(half.height == 1);
	CHECK(half.pixels[0] == 0xff000080U);
	CHECK(half.pixels[1] == 0x80808080U);
	preview_image_release(&half);
}

/* Expects a head to be refused by the check and the encoding. */
static void
expect_refused_head(
	struct preview_view_head head,
	int line)
{
	unsigned char bytes[PREVIEW_VIEW_HEADER];
	int error;

	/* The check. */
	error = preview_view_check(&head);
	check(error == EPROTO, "check refuses the head", line);

	/* The encoding. */
	error = preview_view_encode(&head, bytes);
	check(error == EPROTO, "encode refuses the head", line);
}

/* Expects a header to be refused, and the head left all zero. */
static void
expect_refused_bytes(
	const unsigned char bytes[PREVIEW_VIEW_HEADER],
	int line)
{
	struct preview_view_head head;
	int error;

	/* Filled first, so that the zeroing shows. */
	memset(&head, 0xa5, sizeof(head));
	error = preview_view_decode(bytes, &head);
	check(error == EPROTO, "decode refuses the header", line);
	check(head.file_width == 0 && head.file_height == 0, "the file's size is zero", line);
	check(head.width == 0 && head.height == 0, "the size is zero", line);
	check(head.frames == 0U, "the frames are zero", line);
}
