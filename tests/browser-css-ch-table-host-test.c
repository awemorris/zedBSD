/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks that the style engine goes on keeping the widths of the digit 0 it
 * measures for the ch unit when a page has passed through more sizes than it
 * keeps: an element is zoomed CH_STEPS times with a ch length below it, and
 * a style computed again at the last size asks for no new measure.
 */

#include "css/css.h"
#include "dom/dom.h"
#include "layout/layout.h"
#include "page/page.h"
#include "vm/vm.h"

#include <stdio.h>
#include <string.h>

/* The zooms the element goes through, more than the widths an engine keeps. */
#define CH_STEPS	40

static unsigned ch_measured;

float __real_layout_zero_width(struct text_system *text, uint32_t scope, const struct css_zero_font *font);
float __wrap_layout_zero_width(struct text_system *text, uint32_t scope, const struct css_zero_font *font);

/* Counts each width of a 0 the engine asks the text for. */
float
__wrap_layout_zero_width(
	struct text_system *text,
	uint32_t scope,
	const struct css_zero_font *font)
{
	ch_measured++;
	return __real_layout_zero_width(text, scope, font);
}

/* Gives the zoomed element a style and lays the page out; returns 0 or the error. */
static int
ch_restyle(
	struct page *page,
	const char *style)
{
	struct dom_element *element;
	struct vm_string *name;
	struct vm_string *value;
	int error;

	error = dom_document_first_id(page->document, "zoomed", &element);
	if (error != 0)
		return error;
	if (element == NULL)
		return -1;

	/* Atoms stay while the heap does not collect, which nothing here lets it do. */
	name = vm_atom_from_ascii(page->heap, "style");
	value = vm_atom_from_ascii(page->heap, style);
	if (name == NULL || value == NULL)
		return -1;
	error = dom_element_set_attribute(element, name, value);
	if (error != 0)
		return error;
	return page_layout(page, 800, 600);
}

int
main(
	int argc,
	char **argv)
{
	static const char html[] = "<!DOCTYPE html><style>body{margin:0;font-size:16px}#wide{width:10ch}</style>"
	    "<body><div id=\"zoomed\"><div id=\"wide\">0</div></div></body>";
	struct text_font_paths paths;
	struct page *page;
	unsigned before;
	char style[64];
	int step;
	int error;

	if (argc < 2) {
		fprintf(stderr, "usage: %s <font.ttf>\n", argv[0]);
		return 1;
	}

	/* The page, laid out once. */
	page = NULL;
	error = page_create(&page, PORTABLE_FRAME_ADDRESS());
	if (error != 0) {
		fprintf(stderr, "FAIL: page_create %d\n", error);
		return 1;
	}
	memset(&paths, 0, sizeof(paths));
	paths.sans = argv[1];
	paths.mono = argv[1];
	paths.fallback = argv[1];
	error = page_open_fonts(page, &paths);
	if (error == 0)
		error = page_load_html(page, (const unsigned char *)html, sizeof(html) - 1U);
	if (error == 0)
		error = page_layout(page, 800, 600);
	if (error != 0) {
		fprintf(stderr, "FAIL: the page is not laid out: %d\n", error);
		page_destroy(page);
		return 1;
	}

	/* Each zoom is a size of its own, measured once at least. */
	before = ch_measured;
	for (step = 1; step <= CH_STEPS && error == 0; step++) {
		(void)snprintf(style, sizeof(style), "zoom:%d%%", 100 + step);
		error = ch_restyle(page, style);
	}
	if (error != 0 || ch_measured - before < CH_STEPS) {
		fprintf(stderr, "FAIL: zoomed error=%d measured=%u\n", error, ch_measured - before);
		page_destroy(page);
		return 1;
	}

	/* The last size again, for styles computed anew (the color is inherited): the width is kept. */
	before = ch_measured;
	(void)snprintf(style, sizeof(style), "color:red;zoom:%d%%", 100 + CH_STEPS);
	error = ch_restyle(page, style);
	if (error != 0 || ch_measured != before) {
		fprintf(stderr, "FAIL: the last size again: error=%d measured=%u\n", error, ch_measured - before);
		page_destroy(page);
		return 1;
	}

	/* Succeeded: the engine keeps the widths of the sizes the page has now. */
	page_destroy(page);
	printf("browser-css-ch-table-host-test: PASS\n");
	return 0;
}
