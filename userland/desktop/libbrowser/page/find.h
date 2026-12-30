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

struct page;
struct vm_heap;

/* What the view looks for in whichever page it shows: the words, their flags (FIND_TEXT_*), whether it looks, and a number that grows with each change. */
struct page_find_ask {
	struct wb_units words;
	unsigned flags;
	int on;
	uint64_t serial;
};

int page_find_round(struct page *page, struct page_find_ask *ask, struct browser_find *found);
int page_find_timeout(struct page *page, const struct page_find_ask *ask);
void page_find_trace(struct vm_heap *heap, const struct page *page);
void page_find_release(struct page *page);

#endif /* BROWSER_PAGE_FIND_H */
