/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks that CSS animation delay, duration, and end times in both the motion
 * table and cascade in-effect checks round single-precision seconds to whole
 * microseconds identically to the timer clock, matching bit-for-bit across
 * 0.3s, 0.7s, and 1.1s with iteration-count 3.
 */

#include "css/css.h"
#include "dom/dom.h"
#include "page/page.h"
#include "userland/tests/browser-threads/threads-posix.h"
#include "vm/vm.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static double clock_seconds;

static double
test_clock(
	void *context)
{
	(void)context;
	return clock_seconds;
}

static double
js_rounded_end_seconds(
	float delay_s,
	float duration_s,
	float iterations)
{
	double delay_ms;
	double duration_ms;

	delay_ms = floor(((double)delay_s * 1000.0) * 1000.0 + 0.5) / 1000.0;
	duration_ms = floor(((double)duration_s * 1000.0) * 1000.0 + 0.5) / 1000.0;
	return (delay_ms + duration_ms * (double)iterations) / 1000.0;
}

static int
bits_equal(
	double a,
	double b)
{
	return memcmp(&a, &b, sizeof(double)) == 0;
}

int
main(
	void)
{
	static const struct {
		const char *label;
		const char *css;
		float delay_s;
		float duration_s;
		float iterations;
	} cases[] = {
		{ "0.3s x 3", "animation: p 0.3s 3 linear", 0.0f, 0.3f, 3.0f },
		{ "0.7s x 3", "animation: p 0.7s 3 linear", 0.0f, 0.7f, 3.0f },
		{ "1.1s x 3", "animation: p 1.1s 3 linear", 0.0f, 1.1f, 3.0f },
		{ "0.1s delay + 0.3s x 3", "animation: p 0.3s 0.1s 3 linear", 0.1f, 0.3f, 3.0f }
	};
	struct page *page;
	struct text_font_paths paths;
	struct dom_element *element;
	struct css_style style;
	struct css_animation animation;
	struct wb_vector listed;
	struct css_motion_listed *entry;
	unsigned char animated[CSS_STYLE_HELD_BYTES];
	unsigned char declared[CSS_STYLE_HELD_BYTES];
	char html[512];
	double js_end;
	double c_end;
	double start;
	float progress;
	size_t index;
	int bit;
	int moving;
	int running;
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
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		page = NULL;
		if (page_create(&page, __builtin_frame_address(0)) != 0) {
			fprintf(stderr, "FAIL: page_create\n");
			return 1;
		}
		page_set_fonts(page, &paths);
		page_set_viewport(page, 800, 600);
		snprintf(html, sizeof(html),
		    "<!doctype html><style>@keyframes p{from{width:50px}to{width:300px}}"
		    "#e{width:100px;height:20px;transition:width 1s linear;%s}</style>"
		    "<div id=e>x</div>",
		    cases[index].css);
		if (page_load_html(page, (const unsigned char *)html, strlen(html)) != 0 ||
		    page_open_fonts(page, &paths) != 0) {
			fprintf(stderr, "FAIL: page_load_html/fonts (%s)\n", cases[index].label);
			page_destroy(page);
			return 1;
		}
		clock_seconds = 1.0;
		css_motions_set_clock(page->motions, test_clock, NULL);
		int rc = page_layout(page, 800, 600);
		if (rc != 0) {
			fprintf(stderr, "FAIL: page_layout (%s) rc=%d\n", cases[index].label, rc);
			page_destroy(page);
			return 1;
		}
		css_motions_start_pending(page->motions);
		element = NULL;
		if (dom_document_first_id(page->document, "e", &element) != 0 || element == NULL ||
		    page_computed_style(page, element, &style) != 0) {
			fprintf(stderr, "FAIL: element/style (%s)\n", cases[index].label);
			page_destroy(page);
			return 1;
		}
		css_animation_at(&style, 0, &animation);
		progress = 0.0f;
		(void)css_motions_animation_progress(page->motions, element, CSS_PSEUDO_ELEMENT_NONE, 0, &animation, &progress);

		/* Read the native clock's delay and duration via css_motions_list and check bit-exact end. */
		wb_vector_init(&listed, sizeof(struct css_motion_listed));
		(void)css_motions_list(page->motions, &element->node, &listed);
		if (listed.count == 0U) {
			fprintf(stderr, "FAIL: %s: no animation listed\n", cases[index].label);
			failures++;
			wb_vector_release(&listed);
			page_destroy(page);
			continue;
		}
		entry = wb_vector_at(&listed, 0);
		start = entry->start;
		js_end = js_rounded_end_seconds(cases[index].delay_s, cases[index].duration_s, cases[index].iterations);
		c_end = (entry->delay * 1000.0 + entry->duration * 1000.0 * (double)cases[index].iterations) / 1000.0;
		wb_vector_release(&listed);

		if (!bits_equal(c_end, js_end)) {
			fprintf(stderr, "FAIL: %s: bit mismatch c_end=%.17g js_end=%.17g\n",
			    cases[index].label, c_end, js_end);
			failures++;
		}

		/* At the exact JS end timestamp, cascade_animation_in_effect must report not in effect (moving == 0). */
		clock_seconds = start + js_end;
		memset(animated, 0, sizeof(animated));
		memset(declared, 0, sizeof(declared));
		(void)css_engine_animated_properties(page->css, element, &style, animated, declared);
		bit = css_style_animation_bit(&style, "width");
		moving = bit >= 0 && (animated[bit / 8] & (1U << (bit % 8))) != 0;
		if (moving) {
			fprintf(stderr, "FAIL: %s: still moving at exact js_end=%.17g\n",
			    cases[index].label, js_end);
			failures++;
		}

		/* css_motions_mark at exact start + js_end must end the animation (running == 0). */
		running = css_motions_mark(page->motions, NULL, NULL);
		if (running != 0) {
			fprintf(stderr, "FAIL: %s: css_motions_mark still running=%d at exact start+js_end\n",
			    cases[index].label, running);
			failures++;
		}
		page_destroy(page);
	}

	if (failures == 0) {
		printf("browser-animation-end-rounding-host-test: PASS\n");
		return 0;
	}
	printf("browser-animation-end-rounding-host-test: FAIL\n");
	return 1;
}
