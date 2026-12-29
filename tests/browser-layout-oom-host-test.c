/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks that a layout that fails part way leaves no box of a tree that was
 * freed in the page's index of boxes.  A page with a query container is laid
 * out, its index made, and the container narrowed, so that the next layout
 * builds its boxes twice (again for the container's size).  The large
 * allocations of the second build fail.  Then the box the index gives for an
 * element is the box of the tree the page kept, and the page lays out again.
 */

#include "css/css.h"
#include "dom/dom.h"
#include "layout/layout.h"
#include "page/page.h"
#include "vm/vm.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The smallest allocation that is failed: a block of a layout's arena is larger. */
#define OOM_LARGE	65536U

/* The build whose large allocations fail (0: none), the builds made since it was chosen, and whether it is under way. */
static unsigned oom_build;
static unsigned oom_builds;
static int oom_failing;

void *__real_malloc(size_t size);
void *__wrap_malloc(size_t size);
int __real_layout_build_reusing(struct layout_tree *tree, struct layout_tree *previous, int cache, struct css_engine *css,
    struct text_system *text, struct dom_document *document, layout_image_lookup image_of, layout_url_lookup image_by_url,
    void *image_context, int width, int height, layout_unit scroll_x, layout_unit scroll_y,
    const struct layout_transition *transition, size_t slack);
int __wrap_layout_build_reusing(struct layout_tree *tree, struct layout_tree *previous, int cache, struct css_engine *css,
    struct text_system *text, struct dom_document *document, layout_image_lookup image_of, layout_url_lookup image_by_url,
    void *image_context, int width, int height, layout_unit scroll_x, layout_unit scroll_y,
    const struct layout_transition *transition, size_t slack);

/* Fails the large allocations of the chosen build. */
void *
__wrap_malloc(
	size_t size)
{
	if (oom_failing && size >= OOM_LARGE)
		return NULL;
	return __real_malloc(size);
}

/* Makes the chosen build one whose large allocations fail. */
int
__wrap_layout_build_reusing(
	struct layout_tree *tree,
	struct layout_tree *previous,
	int cache,
	struct css_engine *css,
	struct text_system *text,
	struct dom_document *document,
	layout_image_lookup image_of,
	layout_url_lookup image_by_url,
	void *image_context,
	int width,
	int height,
	layout_unit scroll_x,
	layout_unit scroll_y,
	const struct layout_transition *transition,
	size_t slack)
{
	int error;

	oom_builds++;
	oom_failing = oom_build != 0U && oom_builds == oom_build;
	error = __real_layout_build_reusing(tree, previous, cache, css, text, document, image_of, image_by_url, image_context,
	    width, height, scroll_x, scroll_y, transition, slack);
	oom_failing = 0;
	return error;
}

/* Gives an element of the page a style attribute; 0 or an error. */
static int
oom_style(
	struct page *page,
	const char *id,
	const char *style)
{
	struct dom_element *element;
	struct vm_string *name;
	struct vm_string *value;
	int error;

	error = dom_document_first_id(page->document, id, &element);
	if (error != 0)
		return error;
	if (element == NULL)
		return ENOENT;

	/* Atoms stay while the heap does not collect, which nothing here lets it do. */
	name = vm_atom_from_ascii(page->heap, "style");
	value = vm_atom_from_ascii(page->heap, style);
	if (name == NULL || value == NULL)
		return ENOMEM;
	return dom_element_set_attribute(element, name, value);
}

/* The page with the failing second build; 0, or 1 with the failure told. */
static int
oom_check(
	const char *font)
{
	static const char html[] = "<!DOCTYPE html><style>body{margin:0}#c{container-type:inline-size;width:400px}"
	    ".t{height:40px}@container (min-width:300px){.t{height:20px}}</style>"
	    "<div id=\"c\"><div class=\"t\" id=\"t\">x</div></div>";
	struct text_font_paths paths;
	struct dom_element *element;
	const struct layout_box *indexed;
	const struct layout_box *kept;
	struct page *page;
	int error;
	int result;

	/* The page, laid out once, with its index of boxes made. */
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
		error = page_load_html(page, (const unsigned char *)html, sizeof(html) - 1U);
	if (error == 0)
		error = page_layout(page, 800, 600);
	if (error == 0)
		error = dom_document_first_id(page->document, "t", &element);
	if (error != 0 || element == NULL || page_first_box(page, &element->node) == NULL) {
		fprintf(stderr, "FAIL: the page is not laid out: %d\n", error);
		page_destroy(page);
		return 1;
	}

	/* The container narrowed (and the element made anew, so that its box is not taken from the tree that goes), and a layout whose second build fails. */
	error = oom_style(page, "c", "width:200px");
	if (error == 0)
		error = oom_style(page, "t", "height:30px");
	if (error != 0) {
		fprintf(stderr, "FAIL: the container is not narrowed: %d\n", error);
		page_destroy(page);
		return 1;
	}
	oom_builds = 0U;
	oom_build = 2U;
	error = page_layout(page, 800, 600);
	oom_build = 0U;
	result = 0;
	if (error == 0 || !page->laid_out || oom_builds < 2U) {
		fprintf(stderr, "FAIL: the second build did not fail: error %d, %u builds\n", error, oom_builds);
		result = 1;
	}

	/* The index must answer from the tree the page kept. */
	if (result == 0) {
		indexed = page_first_box(page, &element->node);
		kept = layout_box_of(&page->layout, &element->node);
		if (indexed != kept) {
			fprintf(stderr, "FAIL: the index gives a box of another tree\n");
			result = 1;
		}
	}

	/* The page is laid out again, whole, at the container's new size. */
	if (result == 0) {
		error = page_layout(page, 800, 600);
		indexed = page_first_box(page, &element->node);
		kept = layout_box_of(&page->layout, &element->node);
		if (error != 0 || indexed == NULL || indexed != kept) {
			fprintf(stderr, "FAIL: the layout after it: %d\n", error);
			result = 1;
		}
	}
	page_destroy(page);
	return result;
}

int
main(
	int argc,
	char **argv)
{
	if (argc < 2) {
		fprintf(stderr, "usage: %s <font.ttf>\n", argv[0]);
		return 1;
	}
	if (oom_check(argv[1]) != 0)
		return 1;
	printf("browser-layout-oom-host-test: PASS\n");
	return 0;
}
