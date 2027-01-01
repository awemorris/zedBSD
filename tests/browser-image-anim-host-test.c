/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the moving pictures (image/anim.h).  For each file it prints
 * the frames read and the colour of five places of each, which
 * tests/browser-image-anim-host-test.sh compares with the expected list, and
 * checks that a frame's picture is the same however it is reached, that
 * nothing outside the changed rectangle differs, that the first frame is the
 * still picture (but for a PNG whose default picture is no frame), and that a
 * file cut short or with a damaged byte is read without a fault.
 */

#include "image/anim.h"
#include "base/stats.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The checks that have failed, over all the files. */
static int failures;

static unsigned char *read_file(const char *path, size_t *length);
static void print_pictures(struct img_anim *anim, const char *name, struct img_bitmap *pictures, int count);
static void print_pixel(const struct img_bitmap *bitmap, int x, int y);
static void check_replays(struct img_anim *anim, const char *name, const struct img_bitmap *pictures, int count);
static void check_compose(struct img_anim *anim, const char *name, const struct img_bitmap *pictures, int index, struct img_bitmap *last);
static void check_first(const unsigned char *bytes, size_t length, const char *name, const struct img_bitmap *first);
static void check_damage(const unsigned char *bytes, size_t length);
static void read_damaged(const unsigned char *bytes, size_t length);
static int same_picture(const struct img_bitmap *a, const struct img_bitmap *b);
static void fail(const char *name, const char *what, int index);

/* Stubs for the counters of the decoders. */
void
wb_stats_memory_add(
	enum wb_memory kind,
	int64_t delta)
{
	(void)kind;
	(void)delta;
}

void
wb_stats_add(
	enum wb_stat stat,
	int64_t delta)
{
	(void)stat;
	(void)delta;
}

/* Stubs for the JPEG decoder, which no picture here needs. */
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

/* Reads and checks each file of the command line; the status is 1 when a check failed. */
int
main(
	int argc,
	char **argv)
{
	struct img_bitmap *pictures;
	struct img_anim *anim;
	unsigned char *bytes;
	const char *name;
	const char *slash;
	size_t length;
	int argument;
	int count;
	int index;
	int error;
	int apart;

	/* Each file in turn. */
	for (argument = 1; argument < argc; argument++) {
		/* The file and its name without the directory. */
		bytes = read_file(argv[argument], &length);
		if (bytes == NULL) {
			fail(argv[argument], "cannot be read", 0);
			continue;
		}
		name = argv[argument];
		slash = strrchr(name, '/');
		if (slash != NULL)
			name = slash + 1;

		/* A picture that does not move. */
		error = img_anim_open(bytes, length, &anim);
		if (error == ENOTSUP) {
			printf("%s still\n", name);
			check_damage(bytes, length);
			free(bytes);
			continue;
		}
		if (error != 0) {
			fail(name, "open", error);
			free(bytes);
			continue;
		}

		/* The pictures laid in order, then reached in other ways. */
		count = img_anim_frames(anim);
		pictures = calloc((size_t)count, sizeof(*pictures));
		if (pictures == NULL)
			exit(2);
		print_pictures(anim, name, pictures, count);
		check_replays(anim, name, pictures, count);
		apart = strcmp(name, "default.png");
		if (apart != 0)
			check_first(bytes, length, name, &pictures[0]);
		check_damage(bytes, length);

		/* Nothing is left behind. */
		for (index = 0; index < count; index++)
			img_bitmap_release(&pictures[index]);
		free(pictures);
		img_anim_close(anim);
		free(bytes);
	}

	/* A failed check fails the run. */
	if (failures != 0)
		return 1;

	/* Succeeded: every check held. */
	return 0;
}

/* A file's bytes in a buffer of their size (NULL when it cannot be read). */
static unsigned char *
read_file(
	const char *path,
	size_t *length)
{
	unsigned char *bytes;
	FILE *file;
	long size;
	size_t got;

	/* The file and its size. */
	file = fopen(path, "rb");
	if (file == NULL)
		return NULL;
	fseek(file, 0, SEEK_END);
	size = ftell(file);
	fseek(file, 0, SEEK_SET);
	if (size <= 0) {
		fclose(file);
		return NULL;
	}
	/* Its bytes, all of them. */
	bytes = malloc((size_t)size);
	if (bytes == NULL)
		exit(2);
	got = fread(bytes, 1, (size_t)size, file);
	fclose(file);
	if (got != (size_t)size) {
		free(bytes);
		return NULL;
	}
	*length = got;
	return bytes;
}

/* Lays the frames in order, prints each and keeps its picture. */
static void
print_pictures(
	struct img_anim *anim,
	const char *name,
	struct img_bitmap *pictures,
	int count)
{
	int changed[4];
	int index;
	int error;

	/* The header line of the file, then a line for each frame. */
	printf("%s frames=%d plays=%d\n", name, count, img_anim_plays(anim));
	for (index = 0; index < count; index++) {
		error = img_anim_compose(anim, index, &pictures[index], changed);
		if (error != 0) {
			fail(name, "compose", index);
			continue;
		}

		/* The first picture is wholly changed. */
		if (index == 0 &&
		    (changed[0] != 0 || changed[1] != 0 || changed[2] != pictures[0].width || changed[3] != pictures[0].height))
			fail(name, "first changed rectangle", index);

		/* The time and the five places. */
		printf("  %d %d", index, img_anim_delay(anim, index));
		print_pixel(&pictures[index], 8, 8);
		print_pixel(&pictures[index], 56, 8);
		print_pixel(&pictures[index], 8, 56);
		print_pixel(&pictures[index], 56, 56);
		print_pixel(&pictures[index], 32, 32);
		printf("\n");
	}
}

/* Prints a pixel as red, green, blue and alpha; a clear one is all zeros. */
static void
print_pixel(
	const struct img_bitmap *bitmap,
	int x,
	int y)
{
	uint32_t pixel;

	/* A place off the picture, and a clear pixel, are zeros. */
	pixel = 0;
	if (x < bitmap->width && y < bitmap->height)
		pixel = bitmap->pixels[(size_t)y * (size_t)bitmap->width + (size_t)x];
	if ((pixel >> 24) == 0U)
		pixel = 0;
	printf(" %u,%u,%u,%u", (pixel >> 16) & 0xffU, (pixel >> 8) & 0xffU, pixel & 0xffU, pixel >> 24);
}

/* Reaches frames again, out of order and after a rest: each picture is the one laid in order. */
static void
check_replays(
	struct img_anim *anim,
	const char *name,
	const struct img_bitmap *pictures,
	int count)
{
	static const int jumps[4] = { 2, 0, 4, 1 };
	struct img_bitmap last;
	struct img_bitmap out;
	int changed[4];
	int round;
	int index;
	int error;

	/* Two rounds in order, from the last frame back to the first. */
	memset(&last, 0, sizeof(last));
	for (round = 0; round < 2; round++) {
		for (index = 0; index < count; index++)
			check_compose(anim, name, pictures, index, &last);
	}

	/* Jumps forward and back. */
	for (index = 0; index < 4; index++)
		check_compose(anim, name, pictures, jumps[index] % count, &last);

	/* The same frame again changes nothing. */
	check_compose(anim, name, pictures, count - 1, &last);
	error = img_anim_compose(anim, count - 1, &out, changed);
	if (error != 0 || changed[2] > changed[0] || changed[3] > changed[1])
		fail(name, "the same frame again", count - 1);
	img_bitmap_release(&out);

	/* Each frame laid again from nothing. */
	for (index = 0; index < count; index++) {
		img_anim_rest(anim);
		if (img_anim_held(anim) != 0)
			fail(name, "held after a rest", index);
		img_bitmap_release(&last);
		check_compose(anim, name, pictures, index, &last);
		if (img_anim_held(anim) == 0)
			fail(name, "nothing held", index);
	}
	img_bitmap_release(&last);
}

/* Composes a frame: it is the picture laid in order, and outside the changed rectangle it is the last one given. */
static void
check_compose(
	struct img_anim *anim,
	const char *name,
	const struct img_bitmap *pictures,
	int index,
	struct img_bitmap *last)
{
	struct img_bitmap out;
	int changed[4];
	size_t at;
	int differs;
	int error;
	int x;
	int y;

	/* The frame, which must be the same picture. */
	error = img_anim_compose(anim, index, &out, changed);
	if (error != 0) {
		fail(name, "compose again", index);
		return;
	}
	differs = !same_picture(&out, &pictures[index]);
	if (differs)
		fail(name, "another picture than in order", index);

	/* Against the last picture given, when there is one. */
	if (last->pixels != NULL) {
		differs = 0;
		for (y = 0; y < out.height; y++) {
			for (x = 0; x < out.width; x++) {
				if (x >= changed[0] && x < changed[2] && y >= changed[1] && y < changed[3])
					continue;
				at = (size_t)y * (size_t)out.width + (size_t)x;
				if (out.pixels[at] != last->pixels[at])
					differs = 1;
			}
		}
		if (differs)
			fail(name, "a change outside the rectangle", index);
	}

	img_bitmap_release(last);
	*last = out;
}

/* The first frame is the picture the still decoder gives. */
static void
check_first(
	const unsigned char *bytes,
	size_t length,
	const char *name,
	const struct img_bitmap *first)
{
	struct img_bitmap still;
	int error;
	int same;

	/* The still decoder's picture of the whole file. */
	error = img_decode(bytes, length, &still);
	if (error != 0) {
		fail(name, "still decode", error);
		return;
	}
	same = same_picture(&still, first);
	if (!same)
		fail(name, "the first frame is not the still picture", 0);
	img_bitmap_release(&still);
}

/* Reads every length of the file cut short, and the file with each byte set to 0xff. */
static void
check_damage(
	const unsigned char *bytes,
	size_t length)
{
	unsigned char *copy;
	size_t at;

	/* Each shorter length, in a buffer of that length so that a read past it is seen. */
	for (at = 0; at < length; at++) {
		copy = malloc(at);
		if (copy == NULL && at != 0)
			exit(2);
		if (at != 0)
			memcpy(copy, bytes, at);
		read_damaged(copy, at);
		free(copy);
	}

	/* Each byte damaged in turn. */
	copy = malloc(length);
	if (copy == NULL)
		exit(2);
	memcpy(copy, bytes, length);
	for (at = 0; at < length; at++) {
		if (bytes[at] == 0xffU)
			continue;
		copy[at] = 0xffU;
		read_damaged(copy, length);
		copy[at] = bytes[at];
	}
	free(copy);
}

/* Opens bytes that may be damaged and lays every frame they still give, then the last from nothing. */
static void
read_damaged(
	const unsigned char *bytes,
	size_t length)
{
	struct img_bitmap out;
	struct img_anim *anim;
	int changed[4];
	int count;
	int index;
	int error;

	/* Damage may leave nothing that moves. */
	error = img_anim_open(bytes, length, &anim);
	if (error != 0)
		return;

	/* Each frame in order; one that fails leaves fewer. */
	count = img_anim_frames(anim);
	for (index = 0; index < count; index++) {
		error = img_anim_compose(anim, index, &out, changed);
		if (error == 0)
			img_bitmap_release(&out);
		count = img_anim_frames(anim);
	}

	/* The last one left, laid again. */
	img_anim_rest(anim);
	if (count > 0) {
		error = img_anim_compose(anim, count - 1, &out, changed);
		if (error == 0)
			img_bitmap_release(&out);
	}
	img_anim_close(anim);
}

/* Tells whether two pictures have the same size and pixels. */
static int
same_picture(
	const struct img_bitmap *a,
	const struct img_bitmap *b)
{
	int differs;

	/* The size, then every pixel. */
	if (a->width != b->width || a->height != b->height)
		return 0;
	if (a->pixels == NULL || b->pixels == NULL)
		return 0;
	differs = memcmp(a->pixels, b->pixels, (size_t)a->width * (size_t)a->height * sizeof(uint32_t));
	if (differs != 0)
		return 0;
	return 1;
}

/* Reports a failed check. */
static void
fail(
	const char *name,
	const char *what,
	int index)
{
	fprintf(stderr, "FAIL: %s: %s (%d)\n", name, what, index);
	failures++;
}
