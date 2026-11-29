/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Declares the formatter of manual pages written with the man macros.
 */

#ifndef USERLAND_BASE_MAN_FORMAT_H
#define USERLAND_BASE_MAN_FORMAT_H

#include <stddef.h>
#include <stdio.h>

/*
 * How the formatted text marks bold and underlined words.
 *
 * Plain text carries no marks, for a pipe or a file.  Overstrike writes a
 * bold character as the character, a backspace and the character again,
 * and an underlined one as an underscore, a backspace and the character,
 * which a pager turns into bold and underline on the terminal.
 */
enum man_format_style {
	MAN_FORMAT_PLAIN,
	MAN_FORMAT_OVERSTRIKE
};

/*
 * What a caller asks of one formatting run.
 *
 * The width is the number of columns of the terminal or of the page; the
 * text is filled to two columns less, so that a line never touches the
 * last column.
 */
struct man_format_options {
	unsigned width;
	enum man_format_style style;
};

int man_format_page(FILE *input, FILE *output, const struct man_format_options *options);
int man_format_name_line(FILE *input, char *buffer, size_t size);

#endif
