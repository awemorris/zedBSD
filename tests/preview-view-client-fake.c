/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The fake keiland-preview of tests/preview-view-client-host-test.sh: it
 * writes what the word in its input (fd 0) asks for, mostly outputs that are
 * not what the real program writes, so that the reader's checks are seen.
 * It ends with 64 for a word it does not know, or when its arguments or
 * limits are not those the word expects.
 */

#include "userland/desktop/preview/client.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

/* The side of the small view written, and the bytes of the whole of it. */
#define FAKE_SIDE	2
#define FAKE_BYTES	(PREVIEW_VIEW_HEADER + FAKE_SIDE * FAKE_SIDE * 4U)

/* The frames of the animated view written, and the bytes of the whole of it. */
#define FAKE_FRAMES		2U
#define FAKE_FRAMES_BYTES	(PREVIEW_VIEW_HEADER + FAKE_FRAMES * (4U + FAKE_SIDE * FAKE_SIDE * 4U))

int main(int argc, char **argv);
static int fake_view(const char *word, int argc, char **argv);
static int fake_arguments(const char *word, int argc, char **argv);
static int fake_picture(int argc, char **argv);
static int fake_limits(rlim_t seconds, rlim_t write_max);
static void fake_head(unsigned char *bytes, int side, unsigned frames);
static int fake_write(const unsigned char *bytes, size_t size);

/*
 * Reads the word and does what it asks for.
 */
int
main(
	int argc,
	char **argv)
{
	char word[32];
	ssize_t got;
	int status;
	int sleeping;
	int picture;

	/* The word, without its line's end. */
	got = read(0, word, sizeof(word) - 1U);
	if (got <= 0)
		return 64;
	word[got] = '\0';
	word[strcspn(word, "\n")] = '\0';

	/* A program that says nothing and does not end. */
	sleeping = strcmp(word, "sleep");
	if (sleeping == 0) {
		for (;;)
			(void)sleep(100U);
	}

	/* A small picture, or an output of --view. */
	picture = strcmp(word, "picture");
	if (picture == 0) {
		status = fake_picture(argc, argv);
	} else {
		status = fake_view(word, argc, argv);
	}

	/* The status the word ends with. */
	return status;
}

/* Writes the output of one word of --view. */
static int
fake_view(
	const char *word,
	int argc,
	char **argv)
{
	unsigned char bytes[FAKE_FRAMES_BYTES + 4U];
	size_t size;
	int same;
	int error;

	/* A whole still view of 2x2, each byte of its pixels 0x40. */
	memset(bytes, 0x40, sizeof(bytes));
	fake_head(bytes, FAKE_SIDE, 0U);
	size = FAKE_BYTES;

	/* What the word changes of it. */
	same = strcmp(word, "nothing");
	if (same == 0)
		size = 0U;
	same = strcmp(word, "tiny");
	if (same == 0)
		size = 10U;
	same = strcmp(word, "header");
	if (same == 0)
		size = PREVIEW_VIEW_HEADER;
	same = strcmp(word, "short");
	if (same == 0)
		size = FAKE_BYTES - 1U;
	same = strcmp(word, "long");
	if (same == 0)
		size = FAKE_BYTES + 1U;
	same = strcmp(word, "magic");
	if (same == 0)
		bytes[0] = 'X';

	/* A width over a view's largest side. */
	same = strcmp(word, "size");
	if (same == 0) {
		bytes[16] = 0x40;
		bytes[17] = 0x9c;
		size = FAKE_BYTES;
	}

	/* Three frames said and two written. */
	same = strcmp(word, "frames");
	if (same == 0) {
		fake_head(bytes, FAKE_SIDE, 3U);
		size = FAKE_FRAMES_BYTES;
	}

	/* Two frames with delays of 0 and of all bits. */
	same = strcmp(word, "delays");
	if (same == 0) {
		fake_head(bytes, FAKE_SIDE, FAKE_FRAMES);
		memset(bytes + PREVIEW_VIEW_HEADER, 0, 4U);
		memset(bytes + PREVIEW_VIEW_HEADER + 4U, 0xff, 4U);
		size = FAKE_FRAMES_BYTES;
	}

	/* The words that check what the program was given. */
	same = strncmp(word, "view-", 5U);
	if (same == 0) {
		error = fake_arguments(word, argc, argv);
		if (error != 0)
			return 64;
	}

	/* The output. */
	error = fake_write(bytes, size);
	if (error != 0)
		return 64;

	/* Succeeded: written as asked. */
	return 0;
}

/* Reports 0 when the arguments and limits of a view are those of the word. */
static int
fake_arguments(
	const char *word,
	int argc,
	char **argv)
{
	int side;
	int same;
	int expected;
	int error;

	/* --view, then the longest side when one was asked. */
	side = strcmp(word, "view-side");
	expected = 2;
	if (side == 0)
		expected = 3;
	if (argc != expected)
		return 1;
	same = strcmp(argv[1], "--view");
	if (same != 0)
		return 1;
	if (side == 0) {
		same = strcmp(argv[2], "--side=500");
		if (same != 0)
			return 1;
	}

	/* The limits of a view. */
	error = fake_limits(PREVIEW_VIEW_CPU_SECONDS, PREVIEW_VIEW_FILE_MAX);
	if (error != 0)
		return 1;

	/* Succeeded: as expected. */
	return 0;
}

/* Writes a picture of one pixel when the arguments and limits are a small picture's. */
static int
fake_picture(
	int argc,
	char **argv)
{
	static const unsigned char picture[] = "P6\n1 1\n255\n\1\2\3";
	int width;
	int height;
	int error;

	/* The size asked, and nothing else. */
	if (argc != 3)
		return 64;
	width = strcmp(argv[1], "--width=512");
	height = strcmp(argv[2], "--height=256");
	if (width != 0 || height != 0)
		return 64;

	/* The limits of a picture. */
	error = fake_limits(PREVIEW_CPU_SECONDS, PREVIEW_WRITE_MAX);
	if (error != 0)
		return 64;

	/* The output, without the literal's NUL. */
	error = fake_write(picture, sizeof(picture) - 1U);
	if (error != 0)
		return 64;

	/* Succeeded: written. */
	return 0;
}

/* Reports 0 when the processor time, the size written and the memory are limited as given. */
static int
fake_limits(
	rlim_t seconds,
	rlim_t write_max)
{
	struct rlimit limit;
	int error;

	/* The processor time. */
	error = getrlimit(RLIMIT_CPU, &limit);
	if (error != 0 || limit.rlim_cur != seconds)
		return 1;

	/* The size written. */
	error = getrlimit(RLIMIT_FSIZE, &limit);
	if (error != 0 || limit.rlim_cur != write_max)
		return 1;

	/* The memory. */
	error = getrlimit(RLIMIT_AS, &limit);
	if (error != 0 || limit.rlim_cur != PREVIEW_MEMORY_MAX)
		return 1;

	/* Succeeded: limited as given. */
	return 0;
}

/* Writes the header of a view of side by side pixels, as view.h gives it. */
static void
fake_head(
	unsigned char *bytes,
	int side,
	unsigned frames)
{
	static const unsigned char magic[4] = { 'K', 'V', 'I', 'W' };

	/* The form, its version, the file's size, the size written and the frames, little endian. */
	memset(bytes, 0, PREVIEW_VIEW_HEADER);
	memcpy(bytes, magic, sizeof(magic));
	bytes[4] = PREVIEW_VIEW_VERSION;
	bytes[8] = (unsigned char)side;
	bytes[12] = (unsigned char)side;
	bytes[16] = (unsigned char)side;
	bytes[20] = (unsigned char)side;
	bytes[24] = (unsigned char)frames;
}

/* Writes all the bytes to fd 1; 0, or 1. */
static int
fake_write(
	const unsigned char *bytes,
	size_t size)
{
	ssize_t written;
	size_t done;

	/* As often as the system takes less than asked. */
	done = 0U;
	while (done < size) {
		written = write(1, bytes + done, size - done);
		if (written <= 0)
			return 1;
		done += (size_t)written;
	}

	/* Succeeded: all written. */
	return 0;
}
