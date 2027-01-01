/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The reader's side of tests/preview-view-make-host-test.sh: reads a view
 * keiland-preview wrote and compares it with what Image Viewer's own loading
 * (iv_image_load, of the revision the script names) makes of the same file.
 *
 *   test loads IMAGE                      exits 0 when the loading succeeds
 *   test same VIEW IMAGE SIDE W H FW FH   the view holds the loaded image's
 *                                         levels, byte for byte, loaded with
 *                                         a longest side of SIDE (0: none),
 *                                         of W by H from a file of FW by FH
 *   test frames VIEW IMAGE SIDE W H FW FH N
 *                                         the view holds the loaded image's N
 *                                         frames and delays, byte for byte
 *   test delays VIEW MS...                the view's frames have these delays
 *   test shape VIEW W H FW FH PARTS       the view's header and length only
 */

#include "imageview.h"
#include "userland/desktop/preview/view.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv);
static int read_view(const char *path, unsigned char **bytes, struct preview_view_head *head);
static int check_head(const struct preview_view_head *head, char **expected, unsigned frames);
static int compare(const unsigned char *bytes, const struct preview_view_head *head, const struct iv_image *image);
static int compare_frames(const unsigned char *bytes, const struct preview_view_head *head, const struct iv_image *image);
static unsigned read_delay(const unsigned char *bytes, unsigned index);

/*
 * Keeps the viewer's log quiet.
 */
void
iv_log(
	const char *format,
	...)
{
	/* Nothing is logged. */
	(void)format;
}

/*
 * Gives the viewer a clock; the times are not checked.
 */
uint64_t
iv_clock(void)
{
	/* Always the same time. */
	return 0;
}

/*
 * Runs one check; exits 0 when it holds.
 */
int
main(
	int argc,
	char **argv)
{
	static struct iv_image image;
	struct preview_view_head head;
	unsigned char *bytes;
	unsigned parts;
	unsigned expected_parts;
	unsigned frames;
	unsigned index;
	unsigned delay;
	unsigned expected_delay;
	int same;
	int error;

	/* Whether the viewer loads a file at all. */
	same = strcmp(argv[1], "loads");
	if (same == 0 && argc == 3) {
		error = iv_image_load(&image, argv[2], 0);
		if (error != 0)
			return 1;
		return 0;
	}

	/* A view's header and length. */
	same = strcmp(argv[1], "shape");
	if (same == 0 && argc == 8) {
		error = read_view(argv[2], &bytes, &head);
		if (error != 0)
			return 1;
		error = check_head(&head, argv + 3, 0U);
		if (error != 0)
			return 1;
		parts = preview_view_parts(&head);
		expected_parts = (unsigned)atoi(argv[7]);
		if (parts != expected_parts) {
			printf("parts %u, expected %u\n", parts, expected_parts);
			return 1;
		}

		/* Succeeded: the shape is the expected one. */
		return 0;
	}

	/* The delays of a view's frames. */
	same = strcmp(argv[1], "delays");
	if (same == 0 && argc >= 4) {
		error = read_view(argv[2], &bytes, &head);
		if (error != 0)
			return 1;
		frames = (unsigned)(argc - 3);
		if (head.frames != frames) {
			printf("frames %u, expected %u\n", head.frames, frames);
			return 1;
		}
		for (index = 0; index < frames; index++) {
			delay = read_delay(bytes, index);
			expected_delay = (unsigned)atoi(argv[3 + index]);
			if (delay != expected_delay) {
				printf("delay %u is %u, expected %u\n", index, delay, expected_delay);
				return 1;
			}
		}

		/* Succeeded: the delays are the expected ones. */
		return 0;
	}

	/* An animated view against the viewer's own loading. */
	same = strcmp(argv[1], "frames");
	if (same == 0 && argc == 10) {
		error = read_view(argv[2], &bytes, &head);
		if (error != 0)
			return 1;
		error = check_head(&head, argv + 5, (unsigned)atoi(argv[9]));
		if (error != 0)
			return 1;
		error = iv_image_load(&image, argv[3], atoi(argv[4]));
		if (error != 0) {
			printf("the viewer does not load %s: %s\n", argv[3], image.reason);
			return 1;
		}
		error = compare_frames(bytes, &head, &image);
		if (error != 0)
			return 1;

		/* Succeeded: the view holds the frames. */
		return 0;
	}

	/* A view against the viewer's own loading. */
	same = strcmp(argv[1], "same");
	if (same != 0 || argc != 9) {
		printf("wrong arguments\n");
		return 1;
	}
	error = read_view(argv[2], &bytes, &head);
	if (error != 0)
		return 1;
	error = check_head(&head, argv + 5, 0U);
	if (error != 0)
		return 1;
	error = iv_image_load(&image, argv[3], atoi(argv[4]));
	if (error != 0) {
		printf("the viewer does not load %s: %s\n", argv[3], image.reason);
		return 1;
	}
	error = compare(bytes, &head, &image);
	if (error != 0)
		return 1;

	/* Succeeded: the view holds the image. */
	return 0;
}

/* Reads a view's whole file and its head, and checks the file's length; 0, or -1. */
static int
read_view(
	const char *path,
	unsigned char **bytes,
	struct preview_view_head *head)
{
	unsigned char *buffer;
	FILE *file;
	size_t got;
	size_t length;
	size_t expected;
	long end;
	int error;

	/* The whole file. */
	file = fopen(path, "rb");
	if (file == NULL) {
		printf("no view %s\n", path);
		return -1;
	}
	(void)fseek(file, 0L, SEEK_END);
	end = ftell(file);
	rewind(file);
	if (end < (long)PREVIEW_VIEW_HEADER) {
		printf("a view of %ld bytes\n", end);
		fclose(file);
		return -1;
	}
	length = (size_t)end;
	buffer = malloc(length);
	if (buffer == NULL) {
		fclose(file);
		return -1;
	}
	got = fread(buffer, 1U, length, file);
	fclose(file);
	if (got != length) {
		free(buffer);
		return -1;
	}

	/* Its head. */
	error = preview_view_decode(buffer, head);
	if (error != 0) {
		printf("the header is refused\n");
		free(buffer);
		return -1;
	}

	/* The length is exactly the head's. */
	expected = preview_view_bytes(head);
	if (length != expected) {
		printf("length %zu, expected %zu\n", length, expected);
		free(buffer);
		return -1;
	}

	/* Succeeded: the caller has the view. */
	*bytes = buffer;
	return 0;
}

/* Checks a head against the expected width, height, file's width and height and frames; 0, or -1. */
static int
check_head(
	const struct preview_view_head *head,
	char **expected,
	unsigned frames)
{
	int width;
	int height;
	int file_width;
	int file_height;

	/* The expected sizes. */
	width = atoi(expected[0]);
	height = atoi(expected[1]);
	file_width = atoi(expected[2]);
	file_height = atoi(expected[3]);

	/* A view of those sizes and frames. */
	if (head->width != width ||
	    head->height != height ||
	    head->file_width != file_width ||
	    head->file_height != file_height ||
	    head->frames != frames) {
		printf("head %dx%d file %dx%d frames %u\n", head->width, head->height, head->file_width, head->file_height, head->frames);
		return -1;
	}

	/* Succeeded: as expected. */
	return 0;
}

/* Compares a view with a loaded image: the sizes and every level's pixels; 0, or -1. */
static int
compare(
	const unsigned char *bytes,
	const struct preview_view_head *head,
	const struct iv_image *image)
{
	struct preview_view_part part;
	const struct iv_level *level;
	unsigned parts;
	unsigned index;
	size_t length;
	int differs;

	/* The sizes the viewer keeps. */
	if (head->width != image->width ||
	    head->height != image->height ||
	    head->file_width != image->file_width ||
	    head->file_height != image->file_height) {
		printf("the viewer has %dx%d file %dx%d\n", image->width, image->height, image->file_width, image->file_height);
		return -1;
	}

	/* The same levels. */
	parts = preview_view_parts(head);
	if (parts != image->level_count) {
		printf("%u levels, the viewer has %zu\n", parts, (size_t)image->level_count);
		return -1;
	}

	/* Every level, byte for byte. */
	for (index = 0; index < parts; index++) {
		(void)preview_view_part(head, index, &part);
		level = &image->levels[index];
		if (part.width != level->width || part.height != level->height) {
			printf("level %u is %dx%d, the viewer's %dx%d\n", index, part.width, part.height, level->width, level->height);
			return -1;
		}
		length = (size_t)part.width * (size_t)part.height * 4U;
		differs = memcmp(bytes + part.offset, level->pixels, length);
		if (differs != 0) {
			printf("level %u differs\n", index);
			return -1;
		}
	}

	/* Succeeded: the same picture. */
	return 0;
}

/* Compares an animated view with a loaded image: the sizes, every frame's pixels and delay; 0, or -1. */
static int
compare_frames(
	const unsigned char *bytes,
	const struct preview_view_head *head,
	const struct iv_image *image)
{
	struct preview_view_part part;
	unsigned index;
	unsigned delay;
	size_t length;
	int differs;

	/* The sizes the viewer keeps. */
	if (head->width != image->width ||
	    head->height != image->height ||
	    head->file_width != image->file_width ||
	    head->file_height != image->file_height) {
		printf("the viewer has %dx%d file %dx%d\n", image->width, image->height, image->file_width, image->file_height);
		return -1;
	}

	/* The same number of frames. */
	if ((size_t)head->frames != (size_t)image->frame_count) {
		printf("%u frames, the viewer has %zu\n", head->frames, (size_t)image->frame_count);
		return -1;
	}

	/* Every frame and its delay. */
	for (index = 0; index < head->frames; index++) {
		(void)preview_view_part(head, index, &part);
		length = (size_t)part.width * (size_t)part.height * 4U;
		differs = memcmp(bytes + part.offset, image->frames[index], length);
		if (differs != 0) {
			printf("frame %u differs\n", index);
			return -1;
		}
		delay = read_delay(bytes, index);
		if (delay != image->delays[index]) {
			printf("delay %u is %u, the viewer's %u\n", index, delay, image->delays[index]);
			return -1;
		}
	}

	/* Succeeded: the same animation. */
	return 0;
}

/* Reads one frame's delay from a view: four bytes, little endian, after the header. */
static unsigned
read_delay(
	const unsigned char *bytes,
	unsigned index)
{
	const unsigned char *at;

	/* The delay's place in the table. */
	at = bytes + PREVIEW_VIEW_HEADER + (size_t)index * 4U;

	/* The number read. */
	return (unsigned)at[0] | ((unsigned)at[1] << 8) | ((unsigned)at[2] << 16) | ((unsigned)at[3] << 24);
}
