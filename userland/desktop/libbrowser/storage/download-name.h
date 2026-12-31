/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The name of a downloaded file and the way it is put in its folder.
 *
 * The name a server, a link or a URL gives is text someone else wrote; it
 * becomes a name that can be read, that cannot leave the folder and that
 * works on every system.  The bytes are written to "name.part" and moved to
 * "name" at the end; a name that is taken gets a number, and a file that is
 * there is never written over.
 */

#ifndef KEILAND_BROWSER_STORAGE_DOWNLOAD_NAME_H
#define KEILAND_BROWSER_STORAGE_DOWNLOAD_NAME_H

#include "base/base.h"

#include <stddef.h>
#include <stdio.h>

/* The most bytes of a download's file name without its NUL: room for " (999)" and ".part" stays below what file systems take. */
#define WB_DOWNLOAD_NAME_MAX	240U

/*
 * What a download's file name is made from; every member may be NULL, and
 * the bytes are only read during the call.
 */
struct wb_download_source {
	const char *headers;	/* the response's header lines, or NULL */
	size_t headers_length;
	const char *asked;	/* the link's download attribute, or NULL */
	const char *url;	/* the URL the bytes came from, or NULL */
	const char *type;	/* the media type, parameters and all, or NULL */
	size_t type_length;
};

/*
 * Replaces the contents of name with the name the file is to have: never
 * empty, ".", "..", longer than WB_DOWNLOAD_NAME_MAX bytes, or holding a
 * separator or a control character.  name is initialized.  Returns 0 or
 * ENOMEM.
 */
int wb_download_name(const struct wb_download_source *source, struct wb_buffer *name);

/*
 * Makes the folder and creates and opens the file the download is written
 * to, "name.part" or "name (N).part" for the first number whose name and
 * ".part" are both free.
 *
 * partial: initialized; receives the file's whole path (empty on failure).
 * file:    receives the stream, which the caller closes; NULL on failure.
 * Returns 0, EINVAL (a name that is not one file's name), EEXIST (every
 * number to 999 is taken), ENOMEM, or the errors of wb_os_make_directories
 * and wb_os_file_create.
 */
int wb_download_begin(const char *folder, const char *name, struct wb_buffer *partial, FILE **file);

/*
 * Moves a closed ".part" file to the first free name of its numbers,
 * without writing over any file.
 *
 * partial:    the path wb_download_begin gave.
 * final_path: initialized; receives the file's path (empty on failure).
 * Returns 0, EINVAL, EEXIST (every number to 999 is taken), ENOMEM, or the
 * errors of wb_os_file_create and wb_os_file_move.  A failure leaves the
 * ".part" file, which the caller removes.
 */
int wb_download_finish(const char *folder, const char *name, const char *partial, struct wb_buffer *final_path);

#endif
