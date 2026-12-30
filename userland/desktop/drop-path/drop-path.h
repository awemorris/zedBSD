/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The file a drop on an application's window names, read out of the drag's
 * "text/uri-list".  The desktop applications that open a dropped file share
 * it (Text Editor, Image Viewer, PDF Viewer, Video Player).
 */

#ifndef DROP_PATH_H
#define DROP_PATH_H

#include <stddef.h>

/*
 * Reads the first file of a "text/uri-list": the path of its first
 * file:// line of this machine (no host, or localhost), %XX turned back
 * into bytes, into path (size bytes, always ended with a NUL when size is
 * not 0).  *files is how many such lines there are.  Returns 0, ENOENT when
 * the list names no file of this machine, EINVAL for a NUL in a path (%00)
 * or a NULL argument, or ENAMETOOLONG.
 */
int dp_first_path(const char *list, size_t length, char *path, size_t size, unsigned *files);

#endif
