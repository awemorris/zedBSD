/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check that a scroll which moves a fixed box lets go of the
 * display list it made (libbrowser): in a view that runs on its caller's
 * thread, a page with a fixed bar and a tall block scrolls between the top
 * and 300 pixels on each click, and the view draws between the clicks.  The
 * bytes the display lists hold (mem.list.bytes, browser_view_stats) must
 * not grow with the number of scrolls: the last reading is at most twice
 * the first.  The page was scrolled to 300 at least once.
 *
 *   browser-scroll-list-release-host-test BUILD_DIR
 *
 * Run from the repository's root by tests/browser-scroll-list-release-host-
 * test.sh, which builds libbrowser first and passes it a directory for its
 * page and data.  Prints one line per failed check and a summary.
 */

#include <browser/browser.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ROUNDS	100
#define WIDTH	600
#define HEIGHT	400

static unsigned checks;
static unsigned failures;

static void
check(int condition, const char *what)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL: %s\n", what);
	}
}

/* Reads a counter of the view's statistics (-1: not read). */
static long long
stat_of(struct browser_view *view, const char *name)
{
	struct browser_stats stats;
	unsigned index;

	memset(&stats, 0, sizeof(stats));
	stats.version = BROWSER_STATS_VERSION;
	if (browser_view_stats(view, &stats) != 0)
		return -1;
	for (index = 0; index < stats.count; index++) {
		if (strcmp(stats.items[index].name, name) == 0)
			return (long long)stats.items[index].value;
	}
	return -1;
}

/* Writes the page: a fixed bar, a tall block, and a click that scrolls to 0 and 300 in turn. */
static int
write_page(const char *path)
{
	FILE *file;

	file = fopen(path, "w");
	if (file == NULL)
		return -1;
	fprintf(file, "<!DOCTYPE html><html><body style=\"margin:0\">"
	    "<div style=\"position:fixed;top:0;left:0;width:600px;height:50px;background:#c00\">bar</div>"
	    "<div style=\"height:6000px;background:linear-gradient(#fff,#00f)\">x</div>"
	    "<script>var y=0;document.addEventListener('click',function(){y=y?0:300;scrollTo(0,y);});</script>"
	    "</body></html>\n");
	return fclose(file);
}

static void
test_release(const struct browser_fonts *fonts, const char *page)
{
	static uint32_t pixels[WIDTH * HEIGHT];
	struct browser_view_options options;
	struct browser_view *view;
	long long first;
	long long last;
	int scrolled;
	int index;
	int error;

	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = fonts;
	options.stack_base = __builtin_frame_address(0);
	options.width = WIDTH;
	options.height = HEIGHT;
	options.fetch = BROWSER_FETCH_AT_ONCE;
	options.threading = BROWSER_THREADING_CALLER;
	error = browser_view_create(&options, &view);
	check(error == 0, "view: created");
	if (error != 0)
		return;
	error = browser_view_load(view, page);
	check(error == 0, "view: page loaded");
	if (error == 0)
		(void)browser_view_settle(view, 1000.0, BROWSER_SETTLE_LAYOUT);

	first = -1;
	last = -1;
	scrolled = 0;
	for (index = 0; error == 0 && index <= ROUNDS; index++) {
		error = browser_view_draw_pixels(view, pixels, WIDTH, HEIGHT, WIDTH * 4);
		if (error != 0)
			break;
		if (first < 0)
			first = stat_of(view, "mem.list.bytes");
		last = stat_of(view, "mem.list.bytes");
		if (browser_view_scroll_y(view) == 300.0)
			scrolled = 1;
		(void)browser_view_pointer_button(view, 20.0f, 100.0f, BROWSER_BUTTON_PRIMARY, 1, 0);
		(void)browser_view_pointer_button(view, 20.0f, 100.0f, BROWSER_BUTTON_PRIMARY, 0, 0);
	}
	check(error == 0, "view: every round drew");
	check(first > 0, "stats: the display lists hold bytes at first");
	check(last >= 0 && last <= first * 2, "stats: the display lists' bytes did not grow with the scrolls");
	check(scrolled, "page: scrolled to 300 at least once");
	browser_view_destroy(view);
}

int
main(int argc, char **argv)
{
	struct browser_fonts fonts;
	char page[1024];
	int error;

	if (argc < 2) {
		fprintf(stderr, "usage: browser-scroll-list-release-host-test BUILD_DIR\n");
		return 2;
	}
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: the engine refused the threads (%d)\n", error);
		return 2;
	}
	setenv("XDG_DATA_HOME", argv[1], 1);
	snprintf(page, sizeof(page), "%s/scroll-list-release.html", argv[1]);
	if (write_page(page) != 0) {
		printf("FAIL: the page was not written\n");
		return 2;
	}
	memset(&fonts, 0, sizeof(fonts));
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";

	test_release(&fonts, page);

	printf("browser-scroll-list-release-host-test: %u checks, %u failed\n", checks, failures);
	if (failures != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
