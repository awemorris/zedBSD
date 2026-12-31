/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The files a drop on an application's window names, read out of the drag's
 * "text/uri-list".  The desktop applications that take dropped files share
 * it (Text Editor, Image Viewer, PDF Viewer, Video Player, Music, Photos).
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

/*
 * Reads the files of a "text/uri-list" in order: *cursor starts at 0 and is
 * moved past the line read.  Returns 0 with the next file:// path of this
 * machine in path, ENOENT at the end of the list, or EINVAL for a NULL
 * argument; a line that is not such a file, or whose path has a NUL or does
 * not fit, is passed over and counted in *skipped (comments and empty lines
 * are not).
 */
int dp_next_path(const char *list, size_t length, size_t *cursor, char *path, size_t size, unsigned *skipped);

#endif
