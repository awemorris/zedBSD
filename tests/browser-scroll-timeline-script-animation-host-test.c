/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of what the animations of scripts on progress timelines
 * cost (libbrowser).  A page animates three elements on one ScrollTimeline
 * and 200 more, each on a ScrollTimeline of its own.  A hundred scrolls then
 * make no call that builds an animation again (only the calls that hold it at
 * another time).  Then half of the 200 elements are removed and the other
 * half's animations cancelled: they leave the lists, and a scroll holds only
 * the three left, and none once those are cancelled too.  Last, elements
 * animating on a timeline with nothing to scroll, whose animations are still
 * pending, are removed: a collection frees their timelines with them.
 *
 *   browser-scroll-timeline-script-animation-host-test FONT
 *
 * Run with BROWSER_SCROLL_TIMELINE=on by
 * tests/browser-scroll-timeline-script-animation-host-test.sh.  Last line:
 * count: PASS or count: FAIL.
 */

#include "bind/internal.h"
#include "js/js.h"
#include "page/page.h"
#include "vm/gc.h"

#include <stdio.h>
#include <string.h>

/* The animations with a timeline of their own, and the scrolls. */
#define OWN	200U
#define SCROLLS	100U

/* The animations that stay pending. */
#define PENDING	50U

/* The milliseconds the page's clock moves at each frame. */
#define FRAME_MS	20.0

static const char PAGE[] =
    "<!doctype html><html><body>"
    "<div id=\"s\" style=\"width:100px;height:100px;overflow:auto\"><div style=\"height:500px\"></div></div>"
    "<div id=\"box\"></div><script>"
    "var s = document.getElementById('s'), box = document.getElementById('box');"
    "var line = new ScrollTimeline({ source: s }), kept = [];"
    "for (var i = 0; i < 3; i++) kept.push(box.appendChild(document.createElement('div')).animate("
    "    [{ opacity: 0 }, { opacity: 1 }], { timeline: line, fill: 'both' }));"
    "for (var i = 0; i < 200; i++) box.appendChild(document.createElement('p')).animate("
    "    [{ opacity: 0 }, { opacity: 1 }], { timeline: new ScrollTimeline({ source: s }), fill: 'both' });"
    "var wait = document.createElement('div'); wait.style.cssText = 'width:10px;height:10px;overflow:auto';"
    "document.body.appendChild(wait);"
    "function pend() {"
    "    for (var i = 0; i < 50; i++) box.appendChild(document.createElement('b')).animate("
    "        [{ opacity: 0 }, { opacity: 1 }], { timeline: new ScrollTimeline({ source: wait }), fill: 'both' });"
    "}"
    "</script></body></html>";

/* The calls that build an animation again, and those that only hold it at another time. */
static unsigned built;
static unsigned held;
static int (*build_real)(void *context, struct dom_element *element, uint32_t id, const uint16_t *keyframes, size_t length, const struct css_animation *timing, const char *easing, double current, double rate, int state);
static int (*hold_real)(void *context, struct dom_element *element, uint32_t id, double current, int edge);

static int
build_counted(
	void *context,
	struct dom_element *element,
	uint32_t id,
	const uint16_t *keyframes,
	size_t length,
	const struct css_animation *timing,
	const char *easing,
	double current,
	double rate,
	int state)
{
	built++;
	return build_real(context, element, id, keyframes, length, timing, easing, current, rate, state);
}

static int
hold_counted(
	void *context,
	struct dom_element *element,
	uint32_t id,
	double current,
	int edge)
{
	held++;
	return hold_real(context, element, id, current, edge);
}

/* Runs a script of one line in the page. */
static int
run(
	struct page *page,
	const char *source)
{
	struct js_syntax_error syntax;
	uint16_t units[256];
	size_t length;
	vm_value result;

	for (length = 0; source[length] != '\0' && length < sizeof(units) / sizeof(units[0]); length++)
		units[length] = (uint16_t)(unsigned char)source[length];
	return js_run_script(page->realm, units, length, 0U, &result, &syntax);
}

/* Collects as the end of a round does. */
static void
collect(
	struct page *page)
{
	struct vm_cover cover;

	cover = vm_cover_task_begin(page->heap);
	vm_heap_collect_covered(page->heap, cover);
	vm_cover_task_end(page->heap, cover);
}

/* A frame: the timelines before it, its layout and the timelines after it, as often as they ask; then what was queued, a frame later. */
static int
frame(
	struct page *page)
{
	static double now;
	int error;
	int round;

	now += FRAME_MS;
	page_advance_time(page, now);
	(void)bind_timeline_sample(page->window, 0, page->layout_serial);
	error = page_layout(page, 320, 240);
	for (round = 0; error == 0 && round < 3 && bind_timeline_sample(page->window, 1, page->layout_serial); round++)
		error = page_layout(page, 320, 240);
	if (error == 0)
		error = bind_run_timers(page->window);
	return error;
}

int
main(
	int argc,
	char **argv)
{
	struct text_font_paths paths;
	struct page *page;
	char source[64];
	unsigned made;
	unsigned three;
	unsigned none;
	unsigned before;
	unsigned waiting;
	unsigned left;
	unsigned built_before;
	unsigned rebuilt;
	unsigned held_before;
	unsigned at;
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
	if (error == 0)
		error = frame(page);
	if (error != 0) {
		printf("count: FAIL (load %d)\n", error);
		page_destroy(page);
		return 1;
	}
	build_real = page->window->host.script_animation;
	hold_real = page->window->host.script_animation_time;
	page->window->host.script_animation = build_counted;
	page->window->host.script_animation_time = hold_counted;

	/* A hundred scrolls hold the animations at new times, and build none again. */
	made = page->window->script_timelines;
	built_before = built;
	for (at = 1; error == 0 && at <= SCROLLS; at++) {
		snprintf(source, sizeof(source), "s.scrollTop = %u;", at * 4U);
		error = run(page, source);
		if (error == 0)
			error = frame(page);
	}
	printf("count: %u timelines; %u scrolls built %u and held %u times\n", made, SCROLLS, built - built_before, held);
	if (error != 0 || made != OWN + 1U || built != built_before || held < SCROLLS) {
		printf("count: FAIL\n");
		page_destroy(page);
		return 1;
	}

	/* Half the elements go and the other half's animations are cancelled: a scroll then holds only the three left. */
	error = run(page, "box.querySelectorAll('p').forEach(function (p, i) { if (i % 2) p.remove(); else p.getAnimations()[0].cancel(); });");
	if (error == 0)
		error = frame(page);
	held_before = held;
	built_before = built;
	if (error == 0)
		error = run(page, "s.scrollTop = 100;");
	if (error == 0)
		error = frame(page);
	three = held - held_before;
	rebuilt = built - built_before;

	/* And none once those are cancelled. */
	if (error == 0)
		error = run(page, "kept.forEach(function (a) { a.cancel(); });");
	if (error == 0)
		error = frame(page);
	held_before = held;
	if (error == 0)
		error = run(page, "s.scrollTop = 200;");
	if (error == 0)
		error = frame(page);
	none = held - held_before;

	/* Pending ones on a timeline with no time go with their removed targets (those before are collected first). */
	if (error == 0) {
		collect(page);
		collect(page);
		error = frame(page);
	}
	before = page->window->script_timelines;
	if (error == 0)
		error = run(page, "pend();");
	if (error == 0)
		error = frame(page);
	waiting = page->window->script_timelines - before;
	if (error == 0)
		error = run(page, "box.querySelectorAll('b').forEach(function (b) { b.remove(); });");
	if (error == 0)
		error = frame(page);
	if (error == 0) {
		collect(page);
		collect(page);
		error = frame(page);
	}
	left = page->window->script_timelines > before ? page->window->script_timelines - before : 0U;
	page_destroy(page);

	printf("count: after the removals a scroll held %u (built %u), with all cancelled %u\n", three, rebuilt, none);
	printf("count: %u pending timelines, %u left after their targets went\n", waiting, left);
	if (error != 0 || three != 3U || rebuilt != 0U || none != 0U || waiting != PENDING || left > 2U) {
		printf("count: FAIL\n");
		return 1;
	}
	printf("count: PASS\n");
	return 0;
}
