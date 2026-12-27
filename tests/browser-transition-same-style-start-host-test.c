/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks that starting a CSS transition on an element whose style is already
 * unchanged (same == 1) after a ticked restyle in the same pass still notifies
 * the restyle hook so transitionrun fires once and does not double-fire, while
 * active animations and already-running transitions do not inflate restyle
 * notifications.
 */

#include "css/css.h"
#include "dom/dom.h"
#include "js/js.h"
#include "page/page.h"
#include "userland/tests/browser-threads/threads-posix.h"
#include "vm/vm.h"

#include <stdio.h>
#include <string.h>

static double clock_seconds;
static unsigned restyle_calls;

static double
test_clock(
	void *context)
{
	(void)context;
	return clock_seconds;
}

static void
count_restyling(
	void *context,
	struct dom_element *element,
	const struct css_style *before,
	const struct css_style *after,
	int ticked)
{
	(void)context;
	(void)element;
	(void)before;
	(void)after;
	(void)ticked;
	restyle_calls++;
}

static int
run_js(
	struct page *page,
	const char *source,
	vm_value *answer)
{
	struct wb_units units;
	struct js_syntax_error syntax;
	int status;

	wb_units_init(&units);
	status = wb_utf8_to_units((const unsigned char *)source, strlen(source), &units);
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}
	status = js_run_script(page->realm, units.data, units.length, 0, answer, &syntax);
	wb_units_release(&units);
	return status;
}

static int
test_same_style_transition_start(
	const struct text_font_paths *paths)
{
	static const char html[] =
	    "<!doctype html><style>"
	    "@keyframes p{from{opacity:0.5}to{opacity:1}}"
	    "#e{width:100px;height:20px;transition:width 1s linear;animation:p 1s linear}"
	    "</style><div id=e>x</div>";
	struct page *page;
	struct dom_element *element;
	vm_value answer;
	double runs_after_start;
	double runs_after_tick;
	int rest;
	int failures;

	failures = 0;
	page = NULL;
	if (page_create(&page, __builtin_frame_address(0)) != 0) {
		fprintf(stderr, "FAIL: page_create (case 1)\n");
		return 1;
	}
	page_set_fonts(page, paths);
	page_set_viewport(page, 800, 600);
	if (page_load_html(page, (const unsigned char *)html, strlen(html)) != 0 ||
	    page_open_fonts(page, paths) != 0) {
		fprintf(stderr, "FAIL: load/fonts (case 1)\n");
		page_destroy(page);
		return 1;
	}
	clock_seconds = 1.0;
	css_motions_set_clock(page->motions, test_clock, NULL);
	if (run_js(page,
	    "window.runs = 0;"
	    "document.getElementById('e').addEventListener('transitionrun', function() { window.runs++; });",
	    &answer) != 0) {
		fprintf(stderr, "FAIL: attach listener\n");
		page_destroy(page);
		return 1;
	}
	if (page_layout(page, 800, 600) != 0) {
		fprintf(stderr, "FAIL: initial page_layout (case 1)\n");
		page_destroy(page);
		return 1;
	}
	css_motions_start_pending(page->motions);

	/* Advance the animation by one frame: ticked restyle marks transition_ticked for pass 1. */
	element = NULL;
	(void)dom_document_first_id(page->document, "e", &element);
	clock_seconds = 1.1;
	(void)css_motions_mark(page->motions, NULL, NULL);
	css_engine_invalidate(page->css, element, DOM_RESTYLE_SELF | CSS_RESTYLE_TICK);
	{
		struct css_style parent_style;
		struct css_style ticked_style;
		(void)css_engine_compute(page->css, (struct dom_element *)element->node.parent, NULL, &parent_style);
		(void)css_engine_compute(page->css, element, &parent_style, &ticked_style);
	}

	/*
	 * In the same pass (pass 1), mutate width and compute style: the native width transition
	 * starts pending at 100px, so the computed style is identical (same == 1) to the cached style.
	 */
	if (run_js(page, "document.getElementById('e').style.width = '150px';", &answer) != 0) {
		fprintf(stderr, "FAIL: mutate width\n");
		page_destroy(page);
		return 1;
	}
	{
		struct css_style parent_style;
		struct css_style mutated_style;
		(void)css_engine_compute(page->css, (struct dom_element *)element->node.parent, NULL, &parent_style);
		(void)css_engine_compute(page->css, element, &parent_style, &mutated_style);
	}

	/* Next layout advances the transition pass to 2 and schedules transitionrun if not suppressed. */
	if (page_layout(page, 800, 600) != 0) {
		fprintf(stderr, "FAIL: post-start page_layout\n");
		page_destroy(page);
		return 1;
	}
	(void)page_set_time(page, clock_seconds * 1000.0 + 1.0);
	element = NULL;
	(void)dom_document_first_id(page->document, "e", &element);
	if (run_js(page, "window.runs", &answer) != 0 || vm_to_number(page->realm, answer, &runs_after_start) != 0) {
		fprintf(stderr, "FAIL: read window.runs\n");
		page_destroy(page);
		return 1;
	}
	if (runs_after_start != 1.0) {
		fprintf(stderr, "FAIL: transitionrun count after start = %.0f (expected 1)\n", runs_after_start);
		failures++;
	}

	/* Subsequent frame tick + layout must not double-fire transitionrun. */
	clock_seconds = 1.2;
	rest = 0;
	(void)page_animation_tick(page, &rest);
	if (page_layout(page, 800, 600) != 0) {
		fprintf(stderr, "FAIL: post-tick page_layout\n");
		page_destroy(page);
		return 1;
	}
	(void)page_set_time(page, clock_seconds * 1000.0 + 1.0);
	if (run_js(page, "window.runs", &answer) != 0 || vm_to_number(page->realm, answer, &runs_after_tick) != 0) {
		fprintf(stderr, "FAIL: read window.runs after tick\n");
		page_destroy(page);
		return 1;
	}
	if (runs_after_tick != 1.0) {
		fprintf(stderr, "FAIL: transitionrun count after tick = %.0f (expected 1, no double-fire)\n", runs_after_tick);
		failures++;
	}

	(void)element;
	vm_heap_set_stack_base(page->heap, __builtin_frame_address(0));
	page_destroy(page);
	return failures;
}

static int
test_no_restyle_inflation(
	const struct text_font_paths *paths)
{
	static const char html[] =
	    "<!doctype html><style>"
	    "@keyframes p{from{opacity:0.5}to{opacity:1}}"
	    "#a{width:100px;height:20px;animation:p 1s linear}"
	    "#t{width:100px;height:20px;transition:width 1s linear}"
	    "</style><div id=a>a</div><div id=t>t</div>";
	struct page *page;
	struct dom_element *a;
	struct dom_element *t;
	struct css_style style;
	vm_value answer;
	unsigned same_calls;
	unsigned tick_calls;
	int i;
	int rest;
	int failures;

	failures = 0;
	page = NULL;
	if (page_create(&page, __builtin_frame_address(0)) != 0) {
		fprintf(stderr, "FAIL: page_create (case 2)\n");
		return 1;
	}
	page_set_fonts(page, paths);
	page_set_viewport(page, 800, 600);
	if (page_load_html(page, (const unsigned char *)html, strlen(html)) != 0 ||
	    page_open_fonts(page, paths) != 0) {
		fprintf(stderr, "FAIL: load/fonts (case 2)\n");
		page_destroy(page);
		return 1;
	}
	clock_seconds = 1.0;
	css_motions_set_clock(page->motions, test_clock, NULL);
	if (page_layout(page, 800, 600) != 0) {
		fprintf(stderr, "FAIL: initial page_layout (case 2)\n");
		page_destroy(page);
		return 1;
	}
	css_motions_start_pending(page->motions);
	if (run_js(page, "document.getElementById('t').style.width = '200px';", &answer) != 0 ||
	    page_layout(page, 800, 600) != 0) {
		fprintf(stderr, "FAIL: start transition (case 2)\n");
		page_destroy(page);
		return 1;
	}
	css_motions_start_pending(page->motions);
	a = NULL;
	t = NULL;
	(void)dom_document_first_id(page->document, "a", &a);
	(void)dom_document_first_id(page->document, "t", &t);

	/* Recomputing unchanged styles on active animation + active transition must not call restyling. */
	restyle_calls = 0;
	css_engine_set_restyling(page->css, count_restyling, NULL);
	for (i = 0; i < 5; i++) {
		css_engine_invalidate(page->css, a, DOM_RESTYLE_SELF);
		css_engine_invalidate(page->css, t, DOM_RESTYLE_SELF);
		(void)page_computed_style(page, a, &style);
		(void)page_computed_style(page, t, &style);
	}
	same_calls = restyle_calls;

	/* Stepping 5 frames during active animation + active transition: record exact count. */
	restyle_calls = 0;
	for (i = 1; i <= 5; i++) {
		clock_seconds = 1.0 + 0.05 * (double)i;
		(void)css_motions_mark(page->motions, NULL, NULL);
		css_engine_invalidate(page->css, a, DOM_RESTYLE_SELF | CSS_RESTYLE_TICK);
		css_engine_invalidate(page->css, t, DOM_RESTYLE_SELF | CSS_RESTYLE_TICK);
		(void)page_computed_style(page, a, &style);
		(void)page_computed_style(page, t, &style);
	}
	(void)rest;
	tick_calls = restyle_calls;
	printf("RESTYLE_SAME_CALLS=%u RESTYLE_TICK_CALLS=%u\n", same_calls, tick_calls);
	if (same_calls != 0U) {
		fprintf(stderr, "FAIL: restyle inflation on unchanged active motions: %u\n", same_calls);
		failures++;
	}

	vm_heap_set_stack_base(page->heap, __builtin_frame_address(0));
	page_destroy(page);
	return failures;
}

int
main(
	void)
{
	struct text_font_paths paths;
	int failures;

	if (browser_threads_set(browser_threads_posix()) != 0) {
		fprintf(stderr, "FAIL: browser_threads_set\n");
		return 1;
	}
	memset(&paths, 0, sizeof(paths));
	paths.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	paths.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	paths.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";

	failures = 0;
	failures += test_same_style_transition_start(&paths);
	failures += test_no_restyle_inflation(&paths);

	if (failures == 0) {
		printf("browser-transition-same-style-start-host-test: PASS\n");
		return 0;
	}
	printf("browser-transition-same-style-start-host-test: FAIL\n");
	return 1;
}
