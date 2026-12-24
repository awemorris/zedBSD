/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Draws a page in a view of libbrowser at given times, so that a page changed
 * by its script between two drawings takes the boxes of the layout before, as
 * a window does.  Each drawing is written as a PPM for
 * tests/browser-mask-element-host-test.sh, which builds this and checks the
 * pixels.
 *
 *   browser-mask-element-host-test PAGE TIMES DIRECTORY [own|loader|own-loader]
 *
 * Each line of TIMES is a time in milliseconds from the load and a name: the
 * page is drawn at that time into DIRECTORY/NAME.ppm.  The lines are in the
 * order of their times.  With own the view runs its page on threads of its own,
 * as a window's does.  With loader it fetches the page's http pictures without
 * waiting for them, as a window's does, so a drawing may come before they have;
 * own-loader does both.  Run from the repository's root.
 */

#include <browser/browser.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define SIDE	100

static double now_ms(void);
static int draw(struct browser_view *view, const char *path);

int
main(int argc, char **argv)
{
	struct browser_view_options options;
	struct browser_view *view;
	struct browser_fonts fonts;
	FILE *times;
	char picture[256];
	char path[1024];
	double start;
	double at;
	int error;

	if (argc != 4 && argc != 5) {
		fprintf(stderr, "usage: browser-mask-element-host-test PAGE TIMES DIRECTORY [own|loader|own-loader]\n");
		return 2;
	}
	error = browser_threads_set(browser_threads_posix());
	if (error != 0)
		return 2;
	times = fopen(argv[2], "r");
	if (times == NULL)
		return 2;

	memset(&fonts, 0, sizeof(fonts));
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.stack_base = __builtin_frame_address(0);
	options.width = SIDE;
	options.height = SIDE;
	options.fetch = BROWSER_FETCH_AT_ONCE;
	if (argc == 5) {
		if (strcmp(argv[4], "own") != 0)
			options.fetch = BROWSER_FETCH_DEFAULT;
		if (strcmp(argv[4], "loader") != 0)
			options.threading = BROWSER_THREADING_OWN;
	}
	error = browser_view_create(&options, &view);
	if (error != 0)
		return 2;
	error = browser_view_load(view, argv[1]);
	if (error != 0)
		return 1;

	/* Runs the page's tasks up to each time and draws it then. */
	start = now_ms();
	while (fscanf(times, "%lf %255s", &at, picture) == 2) {
		do {
			browser_view_process(view);
			usleep(5000);
		} while (now_ms() - start < at);
		snprintf(path, sizeof(path), "%s/%s.ppm", argv[3], picture);
		error = draw(view, path);
		if (error != 0)
			return 1;
	}
	fclose(times);
	browser_view_destroy(view);
	return 0;
}

/* The monotonic clock in milliseconds. */
static double
now_ms(void)
{
	struct timespec time;

	clock_gettime(CLOCK_MONOTONIC, &time);
	return (double)time.tv_sec * 1000.0 + (double)time.tv_nsec / 1000000.0;
}

/* Draws the view and writes the pixels as a PPM. */
static int
draw(struct browser_view *view, const char *path)
{
	static uint32_t pixels[SIDE * SIDE];
	unsigned char colour[3];
	FILE *file;
	size_t index;
	int error;

	error = browser_view_draw_pixels(view, pixels, SIDE, SIDE, SIDE * sizeof(pixels[0]));
	if (error != 0)
		return error;
	file = fopen(path, "wb");
	if (file == NULL)
		return 1;
	fprintf(file, "P6\n%d %d\n255\n", SIDE, SIDE);
	for (index = 0; index < SIDE * SIDE; index++) {
		colour[0] = (unsigned char)(pixels[index] >> 16);
		colour[1] = (unsigned char)(pixels[index] >> 8);
		colour[2] = (unsigned char)pixels[index];
		fwrite(colour, 1, 3, file);
	}
	return fclose(file) != 0;
}
