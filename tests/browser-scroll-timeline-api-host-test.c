/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the timelines a window samples (libbrowser): a page makes
 * 1000 ScrollTimeline objects, reads each one's time and keeps one.  The
 * window then counts 1000; after a collection and a sample of the frame the
 * ones thrown away are gone from the count, and once the kept one goes too
 * the count is 0.  A few may be held by words the collector takes for
 * pointers, so the check allows a handful.
 *
 *   browser-scroll-timeline-api-host-test FONT
 *
 * Run with BROWSER_SCROLL_TIMELINE=on by
 * tests/browser-scroll-timeline-api-host-test.sh.  Last line: count: PASS or
 * count: FAIL.
 */

#include "bind/internal.h"
#include "js/js.h"
#include "page/page.h"

#include <stdio.h>
#include <string.h>

/* How many objects the page makes, and how many may stay held by stale words. */
#define MADE	1000U
#define STALE	8U

static const char PAGE[] =
    "<!doctype html><html><body><script>"
    "var kept = new ScrollTimeline();"
    "kept.currentTime;"
    "(function () { for (var i = 1; i < 1000; i++) new ScrollTimeline().currentTime; })();"
    "</script></body></html>";

static const uint16_t DROP[] = { 'k', 'e', 'p', 't', ' ', '=', ' ', 'n', 'u', 'l', 'l', ';' };

/* Collects and samples a frame, and gives the number the window counts then. */
static unsigned
sample_after_collect(
	struct page *page)
{
	vm_heap_collect(page->heap);
	(void)bind_timeline_sample(page->window, 0, 0U);
	return page->window->script_timelines;
}

int
main(
	int argc,
	char **argv)
{
	struct text_font_paths paths;
	struct js_syntax_error syntax;
	struct page *page;
	unsigned made;
	unsigned kept;
	unsigned left;
	vm_value result;
	int error;

	if (argc < 2) {
		fprintf(stderr, "usage: %s FONT\n", argv[0]);
		return 2;
	}
	error = page_create(&page, PORTABLE_FRAME_ADDRESS());
	if (error != 0) {
		printf("count: FAIL (page_create %d)\n", error);
		return 1;
	}
	memset(&paths, 0, sizeof(paths));
	paths.sans = argv[1];
	paths.mono = argv[1];
	paths.fallback = argv[1];
	error = page_open_fonts(page, &paths);
	if (error == 0)
		error = page_load_html(page, (const unsigned char *)PAGE, sizeof(PAGE) - 1U);
	if (error == 0)
		error = page_layout(page, 320, 240);
	if (error != 0) {
		printf("count: FAIL (load %d)\n", error);
		page_destroy(page);
		return 1;
	}

	/* Every read put its timeline on the list. */
	made = page->window->script_timelines;
	kept = sample_after_collect(page);
	kept = sample_after_collect(page);

	/* The kept one goes too. */
	error = js_run_script(page->realm, DROP, sizeof(DROP) / sizeof(DROP[0]), 0U, &result, &syntax);
	left = sample_after_collect(page);
	left = sample_after_collect(page);
	page_destroy(page);

	printf("count: made %u, after a collection %u, with none kept %u\n", made, kept, left);
	if (error != 0 || made != MADE || kept < 1U || kept > STALE + 1U || left > STALE) {
		printf("count: FAIL\n");
		return 1;
	}
	printf("count: PASS\n");
	return 0;
}
