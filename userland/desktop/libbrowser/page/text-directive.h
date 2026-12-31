/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text directives of a URL's fragment directive (Text Fragments,
 * https://wicg.github.io/scroll-to-text-fragment/): read, and looked for in
 * the text of a document.
 */

#ifndef BROWSER_PAGE_TEXT_DIRECTIVE_H
#define BROWSER_PAGE_TEXT_DIRECTIVE_H

#include "base/base.h"
#include "dom/dom.h"

#include <stdint.h>

struct bind_window;

/* One text directive, its terms as UTF-16 (length 0: not given, but for start). */
struct text_directive {
	struct wb_units prefix;
	struct wb_units start;
	struct wb_units end;
	struct wb_units suffix;
};

/* Where a directive was found in a collected text: from a unit up to, and not including, another. */
struct text_directive_span {
	uint32_t from;
	uint32_t to;
};

/* The places a directive was found at: text nodes and offsets in their data. */
struct text_directive_place {
	struct dom_node *start;
	uint32_t start_offset;
	struct dom_node *end;
	uint32_t end_offset;
};

int text_directives_parse(const char *value, struct wb_vector *directives);
void text_directives_release(struct wb_vector *directives);
int text_directives_match(const struct wb_units *text, const struct wb_vector *directives, struct wb_vector *spans);
int text_directives_find(struct bind_window *window, const struct wb_vector *directives, struct wb_vector *places);

#endif /* BROWSER_PAGE_TEXT_DIRECTIVE_H */
