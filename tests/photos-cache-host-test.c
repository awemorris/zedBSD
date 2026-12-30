/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the thumbnails Photos keeps (userland/desktop/photos/
 * thumbs.c, unchanged): one kept by a program that drew a transparent
 * picture on black (a header without the number of how it is drawn) is made
 * again and kept anew, and the new one is read the next time.
 *
 * The argument is a new directory; the last line is PASS or FAIL.
 */

#include "userland/desktop/photos/thumbs.c"

#define CHECK_WHITE	0xffffffffU

static int made;
static int failures;

static void check(int good, const char *what);
static uint32_t check_thumbnail(const char *id);

/* Makes a picture: a white square, counted. */
int
ph_preview(
	const char *path,
	int side,
	int cover,
	struct kl_image *image)
{
	size_t index;
	int error;

	(void)path;
	(void)cover;

	/* A white square of the side. */
	made++;
	error = kl_image_create(image, side, side);
	if (error != 0)
		return error;
	for (index = 0; index < image->stride * (size_t)side; index++)
		image->pixels[index] = CHECK_WHITE;
	return 0;
}

/* No photo is turned here. */
int
ph_turn(
	const struct kl_image *picture,
	int turns,
	struct kl_image *turned)
{
	(void)picture;
	(void)turns;
	(void)turned;
	return ENOTSUP;
}

/* The folder is there already. */
int
ph_db_folders(
	const char *path)
{
	(void)path;
	return 0;
}

/* Runs the check. */
int
main(
	int argc,
	char **argv)
{
	static const unsigned char black[PH_THUMB_SIDE * PH_THUMB_SIDE * 3];
	char path[PH_PATH_MAX + 64];
	uint32_t pixel;
	FILE *file;
	size_t wrote;

	/* The cache folder. */
	if (argc < 2)
		return 2;
	(void)snprintf(worker.cache, sizeof(worker.cache), "%s", argv[1]);

	/* A thumbnail kept in the form before, black. */
	(void)snprintf(path, sizeof(path), "%s/old.ppm", argv[1]);
	file = fopen(path, "wb");
	if (file == NULL)
		return 2;
	(void)fprintf(file, "P6\n%d %d\n255\n", PH_THUMB_SIDE, PH_THUMB_SIDE);
	wrote = fwrite(black, 1, sizeof(black), file);
	(void)fclose(file);
	check(wrote == sizeof(black), "the old thumbnail is written");

	/* It is made again, then read from the cache. */
	pixel = check_thumbnail("old");
	check(pixel == CHECK_WHITE && made == 1, "an old thumbnail is made again");
	pixel = check_thumbnail("old");
	check(pixel == CHECK_WHITE && made == 1, "the new one is read from the cache");

	/* The outcome. */
	if (failures != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}

/* Makes a photo's thumbnail as the thread does; returns its first pixel (0 for none). */
static uint32_t
check_thumbnail(
	const char *id)
{
	static struct worker_job job;
	struct ph_result result;
	uint32_t pixel;

	/* The job, and its result. */
	memset(&job, 0, sizeof(job));
	(void)snprintf(job.id, sizeof(job.id), "%s", id);
	worker_make(&job, &result);
	if (result.error != 0)
		return 0;

	/* Its first pixel. */
	pixel = result.image.pixels[0];
	kl_image_release(&result.image);
	return pixel;
}

/* Tells one check's outcome. */
static void
check(
	int good,
	const char *what)
{
	/* A failure is counted. */
	if (good) {
		printf("ok %s\n", what);
	} else {
		printf("FAIL %s\n", what);
		failures++;
	}
}
