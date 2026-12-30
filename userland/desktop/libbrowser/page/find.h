/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The search in the page browser_view_find asks for (find.c): the view keeps
 * what is looked for, and each page it shows gathers its text once, searches
 * it a little at a time and reads it again when it changed.
 */

#ifndef BROWSER_PAGE_FIND_H
#define BROWSER_PAGE_FIND_H

#include "base/base.h"

#include <browser/browser.h>

#include <stdint.h>

struct dom_document;
struct dom_node;
struct page;
struct vm_heap;

/*
 * What the view looks for in whichever page it shows: the words, their flags
 * (FIND_TEXT_*), whether it looks, and a number that grows with each change;
 * the places to move on (or back, when negative) from the one marked, and
 * whether new words have their first place brought into view.
 */
struct page_find_ask {
	struct wb_units words;
	unsigned flags;
	int on;
	uint64_t serial;
	int steps;
	int reveal;
};

/* A part of a text node's data that a search paints, and whether it is of the place marked. */
struct page_find_mark {
	const struct dom_node *node;
	uint32_t from;
	uint32_t to;
	int current;
};

int page_find_round(struct page *page, struct page_find_ask *ask, struct browser_find *found);
int page_find_timeout(struct page *page, const struct page_find_ask *ask);
void page_find_trace(struct vm_heap *heap, const struct page *page);
void page_find_release(struct page *page);
int page_find_marked(const struct page *page, const struct dom_document *document);
int page_find_marks(const struct page *page, const struct dom_document *document, struct wb_vector *marks);
int page_find_select(struct page *page);

#endif /* BROWSER_PAGE_FIND_H */
