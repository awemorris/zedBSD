/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The browser's history, as the window's thread uses it (library.c): a thread
 * of its own does everything that waits for the disk, in the order it was
 * asked, so that the window never waits.  Visits are written without an
 * answer; loads and erases answer, and the thread wakes the program when an
 * answer is there to take.  A program with no data directory has no library,
 * and every call then takes a NULL one.
 */

#ifndef KEILAND_BROWSER_SHELL_LIBRARY_H
#define KEILAND_BROWSER_SHELL_LIBRARY_H

#include "shell/history.h"

#include <stddef.h>
#include <stdint.h>

/* The visits and titles waiting beyond which new ones are dropped (the disk has stopped). */
#define SHELL_LIBRARY_QUEUE_MOST	1024U

/* What the library's thread finished. */
enum shell_library_answer_kind {
	SHELL_LIBRARY_HISTORY,		/* a load: list is the taker's */
	SHELL_LIBRARY_ERASED		/* an erase: removed, and error */
};

/* One finished load or erase; a load's list is released with history_release. */
struct shell_library_answer {
	enum shell_library_answer_kind kind;
	int error;
	size_t removed;
	struct history_list list;
};

struct shell_library;

/*
 * Opens the library under the browser's data directory: its folder is made
 * when the first visit is written.  wake is called, with context, from the
 * library's thread when an answer is there to take.  Returns 0, EINVAL, or
 * ENOMEM.
 */
int shell_library_open(struct shell_library **library, const char *directory, void (*wake)(void *context), void *context);

/* Records a visit; a URL that is not kept (history_url_keep) is left out. */
void shell_library_visit(struct shell_library *library, int64_t when_ms, const char *url, const char *title);

/* Records the later title of the visit made at when_ms. */
void shell_library_title(struct shell_library *library, int64_t when_ms, const char *url, const char *title);

/* Asks for the history; the answer comes to shell_library_take.  Returns 0 or an errno (ENOTSUP with no library). */
int shell_library_load(struct shell_library *library);

/* Asks to erase; the strings are copied.  Returns 0 or an errno (ENOTSUP with no library). */
int shell_library_erase(struct shell_library *library, const struct history_erase *erase);

/* Takes the oldest answer: 1 with *answer, 0 when none waits. */
int shell_library_take(struct shell_library *library, struct shell_library_answer *answer);

/* Writes what waits, ends the thread and frees the library. */
void shell_library_close(struct shell_library *library);

/* The time now, in ms since 1970. */
int64_t shell_library_now(void);

#endif
