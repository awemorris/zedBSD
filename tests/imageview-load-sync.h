/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reading an image and waiting for it, for the tests of Image Viewer's
 * loading.  The viewer itself only looks at an image being read from its
 * ticks (image.c, load.c).
 */

#ifndef TESTS_IMAGEVIEW_LOAD_SYNC_H
#define TESTS_IMAGEVIEW_LOAD_SYNC_H

#include "userland/desktop/imageview/imageview.h"

#include <time.h>

/* How long a look at the image being read is from the next, in nanoseconds (1 ms). */
#define TEST_LOAD_STEP_NS	1000000L

/*
 * Reads the image in a file with iv_image_begin and iv_image_follow.
 * Returns 0 with the image ready to show, or image->error.
 */
static int
test_image_load(
	struct iv_image *image,
	const char *path,
	int max_dimension)
{
	struct preview_pending pending;
	struct timespec step;
	int error;
	int done;

	/* Starts reading it. */
	error = iv_image_begin(image, path, max_dimension, &pending);
	if (error != 0)
		return error;

	/* Looks at it a millisecond apart until it is done. */
	for (;;) {
		done = iv_image_follow(image, &pending);
		if (done)
			break;

		/* The helper or the copy goes on meanwhile. */
		step.tv_sec = 0;
		step.tv_nsec = TEST_LOAD_STEP_NS;
		(void)nanosleep(&step, NULL);
	}

	/* Reports why there is no image. */
	if (image->error != 0)
		return image->error;

	/* Succeeded: the image can be shown. */
	return 0;
}

#endif
