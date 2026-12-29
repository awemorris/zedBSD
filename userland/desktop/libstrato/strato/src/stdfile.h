/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * StratoHAL
 * File HAL for standard C I/O
 */

/*-
 * SPDX-License-Identifier: Zlib
 *
 * Copyright (C) 1996-2026 Awe Morris
 *
 * This software is provided 'as-is', without any express or implied
 * warranty. In no event will the authors be held liable for any damages
 * arising from the use of this software.
 *
 * Permission is granted to anyone to use this software for any purpose,
 * including commercial applications, and to alter it and redistribute it
 * freely, subject to the following restrictions:
 *
 * 1. The origin of this software must not be misrepresented; you must not
 *      claim that you wrote the original software. If you use this software
 *      in a product, an acknowledgment in the product documentation would be
 *      appreciated but is not required.
 * 2. Altered source versions must be plainly marked as such, and must not be
 *      misrepresented as being the original software.
 * 3. This notice may not be removed or altered from any source distribution.
 */

#ifndef STRATOHAL_STDFILE_H
#define STRATOHAL_STDFILE_H

#include <strato/strato.h>

#if defined(HAL_TARGET_ZEDBSD)
#include <limits.h>
#endif

bool
init_file(void);

void
cleanup_file(void);

bool
make_save_directory(void);

char *
make_real_path(
	const char *fname);

#if defined(HAL_TARGET_ZEDBSD)
/* Maximum number of non-empty path components accepted in a save name. */
#define SAVE_NAME_MAX_PARTS	64

/*
 * Parsed path classification shared across save reads, writes, and removals.
 */
struct save_name {
	char storage[PATH_MAX];
	const char *parts[SAVE_NAME_MAX_PARTS];
	size_t part_count;
	bool is_empty;
	bool is_absolute;
	bool has_dotdot;
	bool in_save;
	bool not_file;
	bool too_long;
	bool too_many_parts;
};

bool
split_save_name(
	const char *name,
	struct save_name *out);

void
init_save_paths(
	const char *program);

void
cleanup_save_paths(void);

int
open_save_write_fd(
	const char *const *parts,
	size_t part_count);

int
open_save_read_fd(
	const char *const *parts,
	size_t part_count);

bool
remove_save_at(
	const char *const *parts,
	size_t part_count);
#endif

#if defined(HAL_TARGET_WINDOWS)
const wchar_t *win32_utf8_to_utf16(const char *s);
const char *win32_utf16_to_utf8(const wchar_t *s);
#endif

#endif
