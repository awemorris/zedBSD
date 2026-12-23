/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The words of a security key's dialog that the compositor did not write
 * (key-text.c): a site's, an app's, a window's title or a key's account
 * names, made fit to be drawn.
 */

#ifndef KWL_KEY_TEXT_H
#define KWL_KEY_TEXT_H

#include <stddef.h>

/*
 * Copies text for the security key dialog: at most characters characters of
 * it, whole ones, always ending with a NUL within size.  Control characters
 * and the ones that turn or hide text are left out, and the text ends at the
 * first byte that is not UTF-8.  A text cut at either limit ends with U+2026
 * where that still fits; a size of 4 * characters + 4 always has room for it.
 * Returns the length written.
 */
size_t kwl_key_text_clean(char *out, size_t size, const char *text, size_t length, size_t characters);

#endif
