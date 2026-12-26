/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks what the view's board of videos (libbrowser's view/video.c, built
 * into this test as it is) tells a page the program can show of a video of
 * a size: a video up to the largest the program told it can show has the
 * layer, one past it by a pixel in either direction has none, and a
 * largest of zero, or a size that is not known yet, holds nothing back.
 *
 * Run by browser-video-caps-size-host-test.sh.
 */

#include "view/video.h"
#include "image/image.h"

#include "browser/browser.h"
#include "userland/desktop/libmedia/media.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* One case: what the program told and the video's size, and what the page is to be told. */
struct caps_case {
	const char *name;
	int told;
	unsigned formats;
	uint32_t max_width;
	uint32_t max_height;
	int width;
	int height;
	int expected;
};

static const struct caps_case caps_cases[] = {
	{"no caps", 0, 0U, 0U, 0U, 1920, 1080, VIEW_VIDEO_CAPS_NONE},
	{"below the largest", 1, BROWSER_VIDEO_NV12, 2560U, 1440U, 1920, 1080, VIEW_VIDEO_CAPS_NV12_BELOW},
	{"the largest", 1, BROWSER_VIDEO_NV12, 2560U, 1440U, 2560, 1440, VIEW_VIDEO_CAPS_NV12_BELOW},
	{"too wide", 1, BROWSER_VIDEO_NV12, 2560U, 1440U, 2561, 1080, VIEW_VIDEO_CAPS_NONE},
	{"too high", 1, BROWSER_VIDEO_NV12, 2560U, 1440U, 1080, 1441, VIEW_VIDEO_CAPS_NONE},
	{"both", 1, BROWSER_VIDEO_NV12, 2560U, 1440U, 3840, 2160, VIEW_VIDEO_CAPS_NONE},
	{"a larger plane", 1, BROWSER_VIDEO_NV12, 4096U, 4320U, 3840, 2160, VIEW_VIDEO_CAPS_NV12_BELOW},
	{"no largest told", 1, BROWSER_VIDEO_NV12, 0U, 0U, 3840, 2160, VIEW_VIDEO_CAPS_NV12_BELOW},
	{"the size not known", 1, BROWSER_VIDEO_NV12, 2560U, 1440U, 0, 0, VIEW_VIDEO_CAPS_NV12_BELOW},
	{"another format", 1, 0U, 2560U, 1440U, 1920, 1080, VIEW_VIDEO_CAPS_OTHER},
	{"another format, too large", 1, 0U, 2560U, 1440U, 3840, 2160, VIEW_VIDEO_CAPS_NONE}
};

/* The board under test, which the view of the test has. */
static struct view_video *test_board;

/* The view's board (view.c has it in the library): the test's view has the test's. */
struct view_video *
view_video_of(
	const struct browser_view *view)
{
	(void)view;
	return test_board;
}

/* What frees a picture, which a board without one never calls. */
void
media_frame_free(
	struct media_frame **frame)
{
	(void)frame;
	abort();
}

/* What frees a scaler, never called for the same reason. */
void
media_scaler_free(
	struct media_scaler *scaler)
{
	(void)scaler;
	abort();
}

/* What lets a bitmap go, never called for the same reason. */
void
img_bitmap_release(
	struct img_bitmap *bitmap)
{
	(void)bitmap;
	abort();
}

/* Tells the board each case's caps as the program does, and compares what it answers for the video's size. */
int
main(void)
{
	const struct caps_case *item;
	struct browser_video_caps caps;
	struct browser_view *view;
	unsigned char place;
	unsigned index;
	int failures;
	int answer;
	int error;

	/* The board, whose lock is made through the threads; the view is only a pointer that is not NULL. */
	error = browser_threads_set(browser_threads_posix());
	if (error == 0)
		error = view_video_create(&test_board);
	if (error != 0) {
		printf("FAIL (the board: %d)\n", error);
		return 1;
	}
	view = (struct browser_view *)(void *)&place;

	/* Each case. */
	failures = 0;
	for (index = 0U; index < sizeof(caps_cases) / sizeof(caps_cases[0]); index++) {
		item = &caps_cases[index];
		memset(&caps, 0, sizeof(caps));
		caps.formats = item->formats;
		caps.flags = BROWSER_VIDEO_BELOW;
		caps.max_src_width = item->max_width;
		caps.max_src_height = item->max_height;
		browser_view_set_video_caps(view, item->told ? &caps : NULL);
		answer = view_video_caps(test_board, item->width, item->height);
		if (answer != item->expected) {
			printf("%s: %d, not %d\n", item->name, answer, item->expected);
			failures++;
		}
	}
	view_video_destroy(test_board);

	/* The verdict. */
	if (failures != 0) {
		printf("FAIL (%d of %u cases)\n", failures, index);
		return 1;
	}
	printf("PASS (%u cases)\n", index);
	return 0;
}
