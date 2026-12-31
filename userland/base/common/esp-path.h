/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Finds a file in an EFI system partition whatever the case of its names.
 *
 * The names of a FAT have no case, but a kernel older than the program may find
 * a name of FAT32 only as it was written, and no kernel makes one that differs
 * from another in case alone.  So a path that another system may have written
 * has to be looked for, and used as it is found.
 */

#ifndef USERLAND_BASE_COMMON_ESP_PATH_H
#define USERLAND_BASE_COMMON_ESP_PATH_H

#include <stddef.h>

/*
 * Finds path, relative to directory_fd, comparing each of its names without
 * the case of the ASCII letters, and writes the path as it is on the disk to
 * found (size bytes).  When a name is there twice, the first whose rest is
 * there too is taken, in the order of the directory.  Returns 0; ENOENT when
 * there is none; ENAMETOOLONG; or the errno of a directory that cannot be read.
 * What found holds is meaningful only when 0 is returned.
 */
int esp_path_find(int directory_fd, const char *path, char *found, size_t size);

#endif
