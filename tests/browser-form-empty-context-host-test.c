/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the text an input method is told for an empty field: a focused
 * <input> or <textarea> with no value gives an empty text with the caret at
 * its start, with no undefined pointer arithmetic on the way (the script
 * builds page/form.c with the pointer checks of the undefined behaviour
 * sanitizer).
 */

#include "css/css.h"
#include "dom/dom.h"
#include "layout/layout.h"
#include "page/page.h"
#include "vm/vm.h"

#include <stdio.h>
#include <string.h>

/* The empty field of one kind, focused and asked about; 0, or 1 with the failure told. */
static int
context_of(
	const char *font,
	const char *field)
{
	struct text_font_paths paths;
	struct wb_buffer text;
	struct page *page;
	char html[128];
	size_t caret;
	unsigned hints;
	int purpose;
	int found;
	int error;

	/* The page with the one field. */
	(void)snprintf(html, sizeof(html), "<!DOCTYPE html><body>%s", field);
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
		error = page_load_html(page, (const unsigned char *)html, strlen(html));
	if (error == 0)
		error = page_layout(page, 800, 600);
	if (error != 0 || page_focus_move(page, 0, &found) < 0) {
		fprintf(stderr, "FAIL: the field is not focused: %d\n", error);
		page_destroy(page);
		return 1;
	}

	/* What an input method is told of it. */
	wb_buffer_init(&text);
	caret = 9U;
	found = page_compose_context(page, &text, &caret, &purpose, &hints);
	error = found != 1 || text.length != 0U || caret != 0U;
	if (error != 0)
		fprintf(stderr, "FAIL: %s: found %d, %zu bytes, caret %zu\n", field, found, text.length, caret);
	wb_buffer_release(&text);
	page_destroy(page);
	return error;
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
	if (context_of(argv[1], "<input>") != 0 || context_of(argv[1], "<textarea></textarea>") != 0)
		return 1;
	printf("browser-form-empty-context-host-test: PASS\n");
	return 0;
}
