/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The characters of a PDF's pages (pdf/pdf-client.h, in the order of their
 * lines): found near a point, grouped into words and lines, and written out
 * as UTF-8.  Nothing here touches a viewer.
 */

#ifndef KEILAND_BROWSER_PDF_TEXT_H
#define KEILAND_BROWSER_PDF_TEXT_H

#include "base/base.h"

#include <stdint.h>

struct wb_pdf_character;

/* How far a selection's ends reach: to a character, a word or a line. */
#define WB_PDF_UNIT_CHARACTER	0
#define WB_PDF_UNIT_WORD	1
#define WB_PDF_UNIT_LINE	2

/*
 * Finds the character whose box holds a point of the page (in points as
 * shown), or else the nearest, up and down counting more than across: one
 * whose height, widened by half of it above and below, holds the point's
 * before any other, and in the same column the line at the point's own
 * height before a nearer one above or below it.  Returns 1 with *index set,
 * or 0 when the page has no characters.
 */
int wb_pdf_text_nearest(const struct wb_pdf_character *characters, uint32_t count, double x, double y, uint32_t *index);

/*
 * Gives the first and last characters of the unit (WB_PDF_UNIT_*) around the
 * character at index, which is below count: a word is the run of letters,
 * ideographs or kana of one kind within its line.
 */
void wb_pdf_text_unit(const struct wb_pdf_character *characters, uint32_t count, uint32_t index, int unit, uint32_t *from, uint32_t *to);

/*
 * Appends the characters from from to to as UTF-8, a newline after each
 * line's end but the last; 0 or ENOMEM.
 */
int wb_pdf_text_write(const struct wb_pdf_character *characters, uint32_t from, uint32_t to, struct wb_buffer *out);

#endif
