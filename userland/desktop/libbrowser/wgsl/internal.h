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
#include "wgsl/tree.h"

/* Records what is wrong with a source and the bytes it is about (lexer.c). */
void wgsl_error_set(struct wgsl_error *error, size_t offset, size_t bytes, const char *text);

/* Reads the number that begins at offset into token (number.c). */
int wgsl_number_read(const char *source, size_t length, size_t offset, struct wgsl_token *token, struct wgsl_error *error);

/* Marks the template lists of a token array and joins the other '<' and '>' (template.c). */
int wgsl_templates_find(struct wgsl_token *tokens, uint32_t *count);

/* Numbers the spellings of the names of a module, and finds the number of one (symbols.c). */
int wgsl_symbols_read(const struct wgsl_module *module, uint32_t **symbols, uint32_t **representatives, uint32_t *count);
uint32_t wgsl_symbol_find(const struct wgsl_module *module, const uint32_t *representatives, uint32_t count, const char *text);

/* The extensions a module may ask for, and what a name that needs one is told (predeclared.c). */
int wgsl_directives_check(const struct wgsl_module *module, struct wgsl_error *error);
const char *wgsl_need_text(uint8_t need);

#endif
