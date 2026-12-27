/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A text made to fit the one line of a text field (field-text.c): the paste
 * of the title bar's field (titlebar-shell.c).
 */

#ifndef KWL_FIELD_TEXT_H
#define KWL_FIELD_TEXT_H

#include <stddef.h>

int kwl_field_text_line(char *line, size_t room, const char *text, size_t length, size_t *made);

#endif
