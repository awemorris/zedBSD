/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Steps through text one character of the locale at a time.
 *
 * A byte that begins no character, or ends none, counts as one character of
 * its own, so that a program gets past text in another encoding.
 */

#ifndef USERLAND_COMMON_MULTIBYTE_H
#define USERLAND_COMMON_MULTIBYTE_H

#include <stddef.h>

size_t multibyte_next(const char *text, size_t length, size_t position, wchar_t *character);
size_t multibyte_before(const char *text, size_t position, wchar_t *character);

#endif
