/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Lays out a page whose buttons name their form (form=) by an id, which the
 * styles (:default) look for, and prints the height of the document.  With
 * the argument "held" it also checks that the layout did not make the
 * document's table of ids, and that a search after it makes the table and
 * answers from it.
 */

#include "base/forkjoin.h"
#include "dom/dom.h"
#include "layout/layout.h"
#include "page/page.h"
#include "userland/tests/browser-threads/threads-posix.h"
#include "vm/vm.h"

#include <stdio.h>
#include <string.h>

/* Elements that name nothing, more than a layout styles on its own thread before it forks. */
#define TEST_PLAIN	400
#define TEST_ITEMS	200
#define TEST_HTML	65536

/* The threads the layout may fork on, and the stack of each. */
#define TEST_LANES	4U
#define TEST_STACK	((size_t)1024 * 1024)

static int test_failures;

static void test_check(int ok, const char *what);
static void test_page_write(char *html, size_t size);

int
main(
	int argc,
	char **argv)
{
	static char html[TEST_HTML];
	struct text_font_paths paths;
	struct page *page;
	struct dom_element *first;
	struct vm_string *name;
	int held;
	int error;

	/* The page, its threads and its fonts. */
	held = argc > 1 && strcmp(argv[1], "held") == 0;
	test_page_write(html, sizeof(html));
	memset(&paths, 0, sizeof(paths));
	paths.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	paths.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	paths.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";
	page = NULL;
	error = browser_threads_set(browser_threads_posix());
	if (error == 0 && held)
		error = wb_fork_configure(TEST_STACK, TEST_LANES, NULL);
	if (error == 0)
		error = page_create(&page, __builtin_frame_address(0));
	test_check(error == 0, "the page is made");
	if (error != 0)
		return 1;
	page_set_fonts(page, &paths);
	page_set_viewport(page, 800, 600);
	error = page_load_html(page, (const unsigned char *)html, strlen(html));
	if (error == 0)
		error = page_open_fonts(page, &paths);
	test_check(error == 0, "the page is loaded");
	if (error != 0)
		return 1;

	/* Nothing asked for an id before the layout. */
	if (held)
		test_check(!page->document->ids_valid, "there is no table of ids before the layout");
	layout_parallel_enable(held);
	error = page_layout(page, 800, 600);
	test_check(error == 0, "the page is laid out");
	if (held)
		test_check(!page->document->ids_valid, "the layout made no table of ids");
	printf("HEIGHT %ld\n", (long)page->layout.document_height);

	/* A search after the layout makes the table and answers from it. */
	name = vm_atom_from_ascii(page->heap, "sent");
	test_check(name != NULL, "the id is made");
	if (name != NULL) {
		first = dom_tree_element_by_id(&page->document->node, name, 0, name->length);
		test_check(first != NULL && first->tag == DOM_TAG_FORM, "the form is found");
		test_check(page->document->ids_valid, "the search after the layout made the table");
	}
	page_destroy(page);

	/* Succeeded when nothing failed. */
	return test_failures != 0;
}

/* Notes a check, printing one that failed. */
static void
test_check(
	int ok,
	const char *what)
{
	if (ok)
		return;
	printf("FAIL: %s\n", what);
	test_failures++;
}

/* Writes the page: elements that name nothing, then buttons that name a form further on. */
static void
test_page_write(
	char *html,
	size_t size)
{
	size_t length;
	int index;

	length = (size_t)snprintf(html, size, "<!doctype html><style>button{height:20px}button:default{height:70px}</style>");
	for (index = 0; index < TEST_PLAIN; index++)
		length += (size_t)snprintf(html + length, size - length, "<i>a</i> ");
	length += (size_t)snprintf(html + length, size - length, "<div>");
	for (index = 0; index < TEST_ITEMS; index++)
		length += (size_t)snprintf(html + length, size - length, "<p><button form=sent>x</button></p>");
	(void)snprintf(html + length, size - length, "</div><form id=sent></form><form id=sent></form>");
}
