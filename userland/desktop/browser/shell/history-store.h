/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The history on disk (history-store.c): the file "history" of the
 * library's folder, in the form of history.h, appended to, read and erased
 * under the folder's lock.  The calls block; a thread of its own makes them.
 */

#ifndef KEILAND_BROWSER_SHELL_HISTORY_STORE_H
#define KEILAND_BROWSER_SHELL_HISTORY_STORE_H

#include "shell/history.h"

#include <stddef.h>
#include <stdint.h>

/*
 * Appends lines that history_line built to the history of folder, making the
 * folder and the file as needed, and prunes it when a day has passed since it
 * was last pruned or it has grown large.  Returns 0, ENOTSUP for a history of
 * another version (which is left as it is), or an errno.
 */
int history_store_append(const char *folder, const char *lines, size_t length, int64_t now_ms);

/*
 * Reads the history of folder into list, which the call sets to zero first; a
 * folder or file that is not there gives an empty list.  Returns 0, ENOTSUP,
 * EFBIG for a file too large to read, or an errno.
 */
int history_store_load(const char *folder, struct history_list *list);

/*
 * Takes the matching visits out of the history of folder and writes it anew
 * with the next generation; a history with none is left as it is.  Gives how
 * many went in *removed.  Returns 0, ENOTSUP, or an errno with the file as it
 * was.
 */
int history_store_erase(const char *folder, const struct history_erase *erase, size_t *removed);

#endif
