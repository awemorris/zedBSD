/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of a video whose picture comes before the page's first
 * committed frame (libbrowser): a view of its own threads must not tell the
 * program to draw (frame_wake) while it has no frame to draw.  The page
 * starts a video and is long to lay out, so that the video's pictures come
 * first.  A drawing thread draws at each wake, as the browser's does:
 * no drawing may be refused, and a picture of the video must be drawn once
 * the page is.
 *
 *   browser-video-first-frame-host-test PAGE.html RRGGBB
 *
 * RRGGBB is the color of the page's video.  Run from the repository's root
 * by tests/browser-video-first-frame-host-test.sh.  The last line is PASS,
 * FAIL or UNDECIDED (no picture came before the first frame).
 */

#include <browser/browser.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define WIDTH		320U
#define HEIGHT		240U
#define PIXELS		(WIDTH * HEIGHT)
#define LIMIT_S		20

/* What the wakes tell the drawing thread. */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static unsigned woken;
static int stop;

/* What the drawing thread saw. */
static struct browser_view *drawn_view;
static uint32_t wanted;
static unsigned drawn;
static unsigned refused;
static int last_error;
static int seen;

/* The view's frame_wake: the drawing thread draws once more. */
static void
frame_wake(
	void *context)
{
	(void)context;
	pthread_mutex_lock(&lock);

	woken++;
	pthread_cond_signal(&changed);

	pthread_mutex_unlock(&lock);
}

/* Whether a color is near the video's (the decoding changes it a little). */
static int
near_color(
	uint32_t pixel)
{
	int shift;
	int difference;

	/* Each of the three channels. */
	for (shift = 0; shift <= 16; shift += 8) {
		difference = (int)((pixel >> shift) & 255U) - (int)((wanted >> shift) & 255U);
		if (difference < -12 || difference > 12)
			return 0;
	}
	return 1;
}

/* The drawing thread: one drawing for each round of wakes. */
static void *
draw_run(
	void *context)
{
	static uint32_t pixels[PIXELS];
	unsigned taken;
	unsigned count;
	unsigned index;
	int error;

	(void)context;
	taken = 0U;
	for (;;) {
		/* The next wake, or the end. */
		pthread_mutex_lock(&lock);

		while (!stop && woken == taken)
			pthread_cond_wait(&changed, &lock);
		taken = woken;
		if (stop) {
			pthread_mutex_unlock(&lock);
			break;
		}

		pthread_mutex_unlock(&lock);

		/* The drawing, and how much of it is the video. */
		error = browser_view_render_pixels(drawn_view, pixels, WIDTH, HEIGHT, (size_t)WIDTH * sizeof(uint32_t));
		count = 0U;
		for (index = 0U; error == 0 && index < PIXELS; index++)
			count += (unsigned)near_color(pixels[index]);

		/* What came of it. */
		pthread_mutex_lock(&lock);

		if (error != 0) {
			refused++;
			last_error = error;
		} else {
			drawn++;
			if (count > 1000U)
				seen = 1;
		}

		pthread_mutex_unlock(&lock);
	}
	return NULL;
}

/* A counter of the view's, or -1. */
static long long
stat_of(
	struct browser_view *view,
	const char *name)
{
	struct browser_stats stats;
	unsigned index;

	memset(&stats, 0, sizeof(stats));
	stats.version = BROWSER_STATS_VERSION;
	if (browser_view_stats(view, &stats) != 0)
		return -1;
	for (index = 0U; index < stats.count; index++) {
		if (strcmp(stats.items[index].name, name) == 0)
			return (long long)stats.items[index].value;
	}
	return -1;
}

int
main(
	int argc,
	char **argv)
{
	struct browser_view_options options;
	struct browser_fonts fonts;
	pthread_t thread;
	time_t end;
	long long commits;
	long long posted;
	int before;
	int done;
	int error;

	if (argc != 3) {
		fprintf(stderr, "usage: browser-video-first-frame-host-test PAGE.html RRGGBB\n");
		return 2;
	}
	wanted = (uint32_t)strtoul(argv[2], NULL, 16);
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: the engine refused the threads (%d)\n", error);
		return 1;
	}

	/* The view of its own threads, and the thread that draws it. */
	memset(&fonts, 0, sizeof(fonts));
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.stack_base = __builtin_frame_address(0);
	options.width = WIDTH;
	options.height = HEIGHT;
	options.fetch = BROWSER_FETCH_BACKGROUND;
	options.threading = BROWSER_THREADING_OWN;
	options.frame_wake = frame_wake;
	error = browser_view_create(&options, &drawn_view);
	if (error == 0)
		error = pthread_create(&thread, NULL, draw_run, NULL);
	if (error == 0)
		error = browser_view_load(drawn_view, argv[1]);
	if (error != 0) {
		printf("FAIL: the page was not opened (%d)\n", error);
		return 1;
	}

	/* Until the video is drawn: whether a picture came while no frame was committed. */
	before = 0;
	done = 0;
	end = time(NULL) + LIMIT_S;
	while (!done && time(NULL) < end) {
		browser_view_process(drawn_view);
		posted = stat_of(drawn_view, "video.cpu.posted.count");
		commits = stat_of(drawn_view, "commit.count");
		if (posted > 0 && commits == 0)
			before = 1;

		pthread_mutex_lock(&lock);

		done = seen;

		pthread_mutex_unlock(&lock);
		usleep(2000);
	}

	/* The drawing ends before the view. */
	pthread_mutex_lock(&lock);

	stop = 1;
	pthread_cond_signal(&changed);

	pthread_mutex_unlock(&lock);
	(void)pthread_join(thread, NULL);
	browser_view_destroy(drawn_view);

	/* The judgment. */
	printf("a picture before the first frame=%d wakes=%u drawn=%u refused=%u (error %d) the video drawn=%d\n", before, woken, drawn,
	    refused, last_error, seen);
	if (refused != 0U || !seen) {
		printf("FAIL\n");
		return 1;
	}
	if (!before) {
		printf("UNDECIDED\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
