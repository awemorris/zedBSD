/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the files of wgsl/ share among themselves.
 */

#ifndef KEILAND_BROWSER_WGSL_INTERNAL_H
#define KEILAND_BROWSER_WGSL_INTERNAL_H

#include "wgsl/token.h"

/* Records what is wrong with a source and the bytes it is about (lexer.c). */
void wgsl_error_set(struct wgsl_error *error, size_t offset, size_t bytes, const char *text);

/* Reads the number that begins at offset into token (number.c). */
int wgsl_number_read(const char *source, size_t length, size_t offset, struct wgsl_token *token, struct wgsl_error *error);

/* Marks the template lists of a token array and joins the other '<' and '>' (template.c). */
int wgsl_templates_find(struct wgsl_token *tokens, uint32_t *count);

#endif
