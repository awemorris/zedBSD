/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Declares the zedBSD userland glob interface.
 */

#ifndef KERN_USERLAND_SH_GLOB_H
#define KERN_USERLAND_SH_GLOB_H

#include "userland/base/sh/expand.h"

int sh_glob_fields(struct sh_field_list *, const char **);

/*
 * Matches a whole string against a pattern, for the arms of a case command.
 * The mask says which characters of the pattern were quoted and so stand
 * for themselves; a null mask means none of them were.
 */
int sh_glob_match(const char *, const unsigned char *, const char *);

/*
 * Returns how many bytes the character at the start of a text takes in the
 * locale of the shell: the bytes of a multibyte character, or 1 for a byte
 * that does not start a valid character (or starts one that is cut off by
 * limit).  The text has at least one byte before its end or limit (limit
 * at least 1); a null byte counts as one.
 */
size_t sh_character_length(const char *, size_t);

#endif
