/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks when the pictures of inline svg elements that no box shows any more
 * are freed.  A page with many of them is laid out, then laid out again with
 * all of them hidden.  While a tree of an iframe is held on a stack
 * (frame_cache_busy) the second layout must free none of them, as the tree
 * may point at them; the layout after that must free them all.
 */

#include "dom/dom.h"
#include "layout/layout.h"
#include "page/page.h"
#include "vm/vm.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The inline svg elements of the page: more than a sweep puts up with. */
#define SWEEP_PICTURES	200U

/* The room for the page's text. */
#define SWEEP_HTML	32768U

static int sweep_class(struct page *page, const char *value);
static int sweep_layout(struct page *page, const char *what, int width, size_t want);
static int sweep_check(const char *font);

int
main(
	int argc,
	char **argv)
{
	int failed;

	/* The font the page's text is made with. */
	if (argc < 2) {
		fprintf(stderr, "usage: %s <font.ttf>\n", argv[0]);
		return 1;
	}

	/* The one page. */
	failed = sweep_check(argv[1]);
	if (failed) {
		printf("browser-svg-sweep-held-host-test: FAIL\n");
		return 1;
	}

	/* Succeeded. */
	printf("browser-svg-sweep-held-host-test: PASS\n");
	return 0;
}

/* Gives the element that holds the pictures a class; 0 or an error. */
static int
sweep_class(
	struct page *page,
	const char *value)
{
	struct dom_element *element;
	struct vm_string *name;
	struct vm_string *text;
	int error;

	/* The element. */
	error = dom_document_first_id(page->document, "all", &element);
	if (error != 0)
		return error;
	if (element == NULL)
		return ENOENT;

	/* Atoms stay while the heap does not collect, which nothing here lets it do. */
	name = vm_atom_from_ascii(page->heap, "class");
	text = vm_atom_from_ascii(page->heap, value);
	if (name == NULL || text == NULL)
		return ENOMEM;
	return dom_element_set_attribute(element, name, text);
}

/* Lays the page out at a width and compares how many inline svg pictures it keeps; tells whether that failed. */
static int
sweep_layout(
	struct page *page,
	const char *what,
	int width,
	size_t want)
{
	int error;

	/* The layout, whose end sweeps the pictures. */
	error = page_layout(page, width, 600);
	if (error != 0) {
		fprintf(stderr, "FAIL: %s: the layout %d\n", what, error);
		return 1;
	}

	/* What it left. */
	if (page->images_svg_count != want) {
		fprintf(stderr, "FAIL: %s: %zu pictures, want %zu\n", what, page->images_svg_count, want);
		return 1;
	}
	return 0;
}

/* The page through its layouts; tells whether one of them failed. */
static int
sweep_check(
	const char *font)
{
	static char html[SWEEP_HTML];
	struct text_font_paths paths;
	struct page *page;
	size_t used;
	size_t index;
	int error;
	int failed;

	/* The page's text: one holder with the pictures. */
	used = (size_t)snprintf(html, sizeof(html), "<!DOCTYPE html><style>.gone{display:none}</style><div id=\"all\">");
	for (index = 0; index < SWEEP_PICTURES; index++) {
		used += (size_t)snprintf(html + used, sizeof(html) - used,
		    "<svg width=\"10\" height=\"10\"><rect width=\"%zu\" height=\"5\"/></svg>", index + 1U);
	}
	used += (size_t)snprintf(html + used, sizeof(html) - used, "</div>");
	if (used >= sizeof(html)) {
		fprintf(stderr, "FAIL: the page's text has no room\n");
		return 1;
	}

	/* The page. */
	page = NULL;
	error = page_create(&page, PORTABLE_FRAME_ADDRESS());
	if (error != 0) {
		fprintf(stderr, "FAIL: page_create %d\n", error);
		return 1;
	}
	memset(&paths, 0, sizeof(paths));
	paths.sans = font;
	paths.mono = font;
	paths.fallback = font;
	error = page_open_fonts(page, &paths);
	if (error == 0)
		error = page_load_html(page, (const unsigned char *)html, used);
	if (error != 0) {
		fprintf(stderr, "FAIL: the page is not loaded: %d\n", error);
		page_destroy(page);
		return 1;
	}

	/* All shown, and the sweep made to look at them at the next layout. */
	failed = sweep_layout(page, "all shown", 800, SWEEP_PICTURES);
	page->images_svg_kept = 0;

	/* All hidden while a tree is held: none goes. */
	if (!failed) {
		error = sweep_class(page, "gone");
		if (error != 0) {
			fprintf(stderr, "FAIL: the pictures are not hidden: %d\n", error);
			failed = 1;
		}
	}
	if (!failed) {
		page->frame_cache_busy++;
		failed = sweep_layout(page, "hidden, a tree held", 800, SWEEP_PICTURES);
		page->frame_cache_busy--;
	}

	/* The next layout (at another width, so that it is made), with none held: all go. */
	if (!failed)
		failed = sweep_layout(page, "hidden, no tree held", 700, 0);

	/* The end of it. */
	page_destroy(page);
	return failed;
}
