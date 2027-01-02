/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Writes what Image Viewer's loading made of a file, so that two builds of
 * the loading can be compared byte for byte, and times it.  Built against the
 * tree's image.c and against that of an earlier revision, so it uses only what
 * both have.
 *
 *   dump OUT FILE MAXDIM	write the image read to OUT
 *   dump --time FILE		read the file five times, printing each time (ms)
 */

#include "imageview.h"

/* The loading of an earlier revision reads and waits in one call; the viewer's now does both from its ticks. */
#ifdef DUMP_ORIGIN
#define DUMP_LOAD	iv_image_load
#else
#include "tests/imageview-load-sync.h"
#define DUMP_LOAD	test_image_load
#endif

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* How many times a file is read to time it. */
#define DUMP_TIMES	5

static int dump_image(const struct iv_image *image, FILE *out);
static int dump_time(const char *path);
static void dump_number(FILE *out, const char *name, long long number);

/* The loading's log is not wanted here. */
void
iv_log(
	const char *format,
	...)
{
	UNUSED_PARAMETER(format);
}

/* The monotonic clock in milliseconds. */
uint64_t
iv_clock(void)
{
	struct timespec now;

	/* Monotonic. */
	(void)clock_gettime(CLOCK_MONOTONIC, &now);

	/* In milliseconds. */
	return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}

/* Reads the file and writes or times it. */
int
main(
	int argc,
	char **argv)
{
	struct iv_image image;
	FILE *out;
	int timing;
	int error;

	/* Timing a file. */
	if (argc == 3) {
		timing = strcmp(argv[1], "--time");
		if (timing == 0) {
			error = dump_time(argv[2]);
			return error;
		}
	}

	/* Else the output, the file and the longest side. */
	if (argc != 4)
		return 2;
	error = DUMP_LOAD(&image, argv[2], atoi(argv[3]));
	if (error != 0) {
		fprintf(stderr, "%s: error %d (%s)\n", argv[2], error, image.reason);
		return 1;
	}

	/* The image, written out. */
	out = fopen(argv[1], "wb");
	if (out == NULL)
		return 2;
	error = dump_image(&image, out);
	(void)fclose(out);
	iv_image_free(&image);

	/* Succeeded when the whole of it was written. */
	return error;
}

/* Writes the sizes, every level, every frame and every delay of an image. */
static int
dump_image(
	const struct iv_image *image,
	FILE *out)
{
	const struct iv_level *level;
	size_t index;
	size_t count;
	size_t written;

	/* What the file is and its sizes. */
	fprintf(out, "format=%s\n", image->format);
	dump_number(out, "width", image->width);
	dump_number(out, "height", image->height);
	dump_number(out, "file_width", image->file_width);
	dump_number(out, "file_height", image->file_height);
	dump_number(out, "levels", (long long)image->level_count);
	dump_number(out, "frames", (long long)image->frame_count);

	/* Every level's size and pixels. */
	for (index = 0; index < image->level_count; index++) {
		level = &image->levels[index];
		dump_number(out, "level_width", level->width);
		dump_number(out, "level_height", level->height);
		count = (size_t)level->width * (size_t)level->height;
		written = fwrite(level->pixels, sizeof(uint32_t), count, out);
		if (written != count)
			return 2;
	}

	/* Every frame's delay and pixels. */
	count = (size_t)image->width * (size_t)image->height;
	for (index = 0; index < image->frame_count; index++) {
		dump_number(out, "delay", (long long)image->delays[index]);
		written = fwrite(image->frames[index], sizeof(uint32_t), count, out);
		if (written != count)
			return 2;
	}

	/* Succeeded: written. */
	return 0;
}

/* Reads a file DUMP_TIMES times, printing how long each took. */
static int
dump_time(
	const char *path)
{
	struct iv_image image;
	uint64_t started;
	uint64_t elapsed;
	int index;
	int error;

	/* Each reading from nothing to freed. */
	for (index = 0; index < DUMP_TIMES; index++) {
		started = iv_clock();
		error = DUMP_LOAD(&image, path, 0);
		elapsed = iv_clock() - started;
		if (error != 0)
			return 1;
		iv_image_free(&image);
		printf("%llu ", (unsigned long long)elapsed);
	}

	/* Succeeded: five times printed. */
	printf("ms\n");
	return 0;
}

/* Writes one number with its name. */
static void
dump_number(
	FILE *out,
	const char *name,
	long long number)
{
	fprintf(out, "%s=%lld\n", name, number);
}
