/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rules of the names and paths of Remote Files.  A name is a string of
 * bytes that is carried as it is, UTF-8 or not; a path is names joined with
 * "/", without a leading or a trailing one, "" for the top.
 */

#ifndef REMOTEFILES_NAMES_H
#define REMOTEFILES_NAMES_H

#include <stddef.h>
#include <stdint.h>

/* The longest name and the longest path, in bytes, without the NUL. */
#define RF_NAME_MOST		255U
#define RF_PATH_MOST		4095U

int rf_name_check(const char *name, uint32_t most);			/* 0, EINVAL or ENAMETOOLONG */
int rf_path_check(const char *path);					/* 0, EINVAL or ENAMETOOLONG */
int rf_path_join(const char *folder, const char *name, char *out, size_t size);	/* "" and a name give the name */
int rf_name_folded(const char *a, const char *b);	/* 1: the same but for the case of the letters */

#endif
