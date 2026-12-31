/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks that two elements whose gradients have a stop in a space of its own,
 * declared apart (a style sheet and a style attribute), share one computed
 * gradient and its spaced color, as the other gradients are shared.
 */

#include "css/css.h"
#include "dom/dom.h"
#include "page/page.h"
#include "userland/tests/browser-threads/threads-posix.h"
#include "vm/vm.h"

#include <stdio.h>
#include <string.h>

/* The kept styles of the first elements that have a background gradient, up to two of them. */
struct gradient_found {
	const struct css_style *styles[2];
	unsigned count;
};

static void find_gradients(struct css_engine *engine, struct dom_node *node, struct gradient_found *found);

int
main(
	void)
{
	static const char html[] =
	    "<!doctype html><style>#a { background-image: linear-gradient(in lab, color(srgb 1 0 0), lab(50 20 30)) }</style>"
	    "<div id=a></div><div id=b style='background-image: linear-gradient(in lab, color(srgb 1 0 0), lab(50 20 30))'></div>";
	struct text_font_paths paths;
	struct gradient_found found;
	const struct css_gradient *first;
	const struct css_gradient *second;
	struct page *page;
	int failures;
	int error;

	/* The threads of the host and the fonts of the tree. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		fprintf(stderr, "FAIL: browser_threads_set\n");
		return 1;
	}
	memset(&paths, 0, sizeof(paths));
	paths.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	paths.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	paths.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";

	/* The page, laid out so that the styles are kept. */
	page = NULL;
	error = page_create(&page, __builtin_frame_address(0));
	if (error != 0) {
		fprintf(stderr, "FAIL: page_create\n");
		return 1;
	}
	page_set_fonts(page, &paths);
	page_set_viewport(page, 800, 600);
	error = page_load_html(page, (const unsigned char *)html, strlen(html));
	if (error == 0)
		error = page_open_fonts(page, &paths);
	if (error == 0)
		error = page_layout(page, 800, 600);
	if (error != 0) {
		fprintf(stderr, "FAIL: load and layout\n");
		page_destroy(page);
		return 1;
	}

	/* The two elements' gradients. */
	memset(&found, 0, sizeof(found));
	find_gradients(page->css, &page->document->node, &found);
	failures = 0;
	if (found.count != 2U) {
		fprintf(stderr, "FAIL: %u elements with a gradient, want 2\n", found.count);
		failures = 1;
	} else {
		first = found.styles[0]->background_gradient;
		second = found.styles[1]->background_gradient;
		if (first != second) {
			fprintf(stderr, "FAIL: the gradient is not shared\n");
			failures++;
		}
		if (first->stops[0].spaced == NULL || first->stops[1].spaced == NULL) {
			fprintf(stderr, "FAIL: a stop lost its space\n");
			failures++;
		} else if (first->stops[0].spaced != second->stops[0].spaced) {
			fprintf(stderr, "FAIL: the spaced color is not shared\n");
			failures++;
		}
	}

	page_destroy(page);
	if (failures != 0)
		return 1;
	printf("PASS shared gradient\n");
	return 0;
}

/* Walks the elements and takes the styles that have a background gradient. */
static void
find_gradients(
	struct css_engine *engine,
	struct dom_node *node,
	struct gradient_found *found)
{
	const struct css_style *style;
	struct dom_node *child;

	/* An element's kept style with a gradient, the first two. */
	if (node->type == DOM_ELEMENT) {
		style = css_engine_kept_style(engine, (struct dom_element *)node);
		if (style != NULL && style->background_gradient != NULL && found->count < 2U) {
			found->styles[found->count] = style;
			found->count++;
		}
	}

	/* Its children. */
	for (child = node->first_child; child != NULL; child = child->next)
		find_gradients(engine, child, found);
}
