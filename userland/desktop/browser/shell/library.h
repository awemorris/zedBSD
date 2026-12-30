/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The browser's history and bookmarks, as the window's thread uses them
 * (library.c): a thread of its own does everything that waits for the disk, in
 * the order it was asked, so that the window never waits.  Visits are written
 * without an answer; loads, erases and changes of the bookmarks answer, and the
 * thread wakes the program when an answer is there to take.  A program with no
 * data directory has no library, and every call then takes a NULL one.
 */

#ifndef KEILAND_BROWSER_SHELL_LIBRARY_H
#define KEILAND_BROWSER_SHELL_LIBRARY_H

#include "shell/bookmark.h"
#include "shell/history.h"

#include <stddef.h>
#include <stdint.h>

/* The visits and titles waiting beyond which new ones are dropped (the disk has stopped). */
#define SHELL_LIBRARY_QUEUE_MOST	1024U

/* The bit of the numbers the library's window asks changes with, which no browser window's number has. */
#define SHELL_LIBRARY_TICKET		0x80000000U

/* What the library's thread finished. */
enum shell_library_answer_kind {
	SHELL_LIBRARY_HISTORY,		/* a load: list is the taker's */
	SHELL_LIBRARY_ERASED,		/* an erase: removed, and error */
	SHELL_LIBRARY_BOOKMARKS,	/* a load or a change of the bookmarks: bookmarks is the taker's */
	SHELL_LIBRARY_EXPORTED		/* the bookmarks written to a file the person chose: error, and ticket */
};

/*
 * One finished load, erase, change, import or export; a history load's list is released with
 * history_release, and the bookmarks with bookmark_release (both may be called
 * on what an answer of another kind holds).  A change that failed gives no
 * bookmarks.
 */
struct shell_library_answer {
	enum shell_library_answer_kind kind;
	int error;
	size_t removed;
	struct history_list list;
	int changed;			/* the bookmarks came of a change */
	uint32_t made;			/* the id a change's addition made, or 0 */
	uint32_t ticket;		/* the number a change was asked with, or 0 */
	int import;			/* the change was the reading of a file (changed is set too) */
	enum bookmark_import outcome;	/* how that reading went */
	size_t imported;		/* the pages it put in */
	struct bookmark_list bookmarks;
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

/* Asks for the bookmarks; the answer comes to shell_library_take.  Returns 0 or an errno. */
int shell_library_bookmarks(struct shell_library *library);

/*
 * Asks to make one change to the bookmarks; its words are copied, and the
 * answer holds the new bookmarks and ticket (0: nobody waits).  Returns 0 or
 * an errno.
 */
int shell_library_change(struct shell_library *library, const struct bookmark_change *change, uint32_t ticket);

/*
 * Asks to read another browser's file of bookmarks at path into a new folder
 * of the root named folder; now_ms is the moment of what the file gives none.
 * The answer is a change's (SHELL_LIBRARY_BOOKMARKS) with import set.  Returns
 * 0 or an errno.
 */
int shell_library_import(struct shell_library *library, const char *path, const char *folder, int64_t now_ms, uint32_t ticket);

/*
 * Asks to write the bookmarks as they are in their file to the file at path, in
 * the form other browsers read; the answer is SHELL_LIBRARY_EXPORTED.  Returns
 * 0 or an errno.
 */
int shell_library_export(struct shell_library *library, const char *path, uint32_t ticket);

/*
 * Gives a number for a library's window to ask its changes with, another at
 * each call, so that an answer to a window now closed is not taken for a new
 * one's; 0 with no library.  Called on the window's thread.
 */
uint32_t shell_library_ticket(struct shell_library *library);

/* Tells whether an answer is of a change or an export asked with ticket. */
int shell_library_answers(const struct shell_library_answer *answer, uint32_t ticket);

/* Takes the oldest answer: 1 with *answer, 0 when none waits. */
int shell_library_take(struct shell_library *library, struct shell_library_answer *answer);

/* Writes what waits, ends the thread and frees the library. */
void shell_library_close(struct shell_library *library);

/* The time now, in ms since 1970. */
int64_t shell_library_now(void);

/*
 * The library's window (library-window.c): the program's one window of the
 * history and the bookmarks, opened and carried out by the window's thread.  It says what the
 * person chose in library_act (library-view.h); the program opens the page.
 */
struct shell_library_window;

struct browser_fonts;
struct kl_app;
struct kl_window;
struct kl_window_event;
struct library_act;

/*
 * Makes the window, with library for its loads (NULL: there is no history to
 * read) and drawn with fonts.  present is KL_PRESENT_*.  Returns 0 with
 * *made, or an errno value.
 */
int shell_library_window_open(struct shell_library_window **made, struct kl_app *app, struct shell_library *library, const struct browser_fonts *fonts, unsigned present);

/* Closes the window and frees what it read. */
void shell_library_window_close(struct shell_library_window *window);

/* The kl_window the window is (for the dispatch and the activation). */
struct kl_window *shell_library_window_kui(const struct shell_library_window *window);

/* Reads the history again. */
void shell_library_window_reload(struct shell_library_window *window);

/*
 * Gives the window the program's bookmarks (NULL while they are not read yet;
 * they stay the program's) and why they could not be read, or 0.
 */
void shell_library_window_bookmarks(struct shell_library_window *window, const struct bookmark_list *bookmarks, int error);

/* Shows the history (bookmarks 0) or the bookmarks; bookmarks already shown keep their folder. */
void shell_library_window_place(struct shell_library_window *window, int bookmarks);

/* Takes the history a load read (the answer's list becomes the window's), or the end of a removal. */
void shell_library_window_answer(struct shell_library_window *window, struct shell_library_answer *answer);

/* Takes one input of the window. */
void shell_library_window_event(struct shell_library_window *window, const struct kl_window_event *event);

/*
 * Draws the window when it changed.  *act says a page the person chose, or
 * the visits being removed (its words are good until the next call for the
 * window).  Returns 1 when the person closed the window, else 0.
 */
int shell_library_window_round(struct shell_library_window *window, struct library_act *act);

/* How long the program may wait for input for the window's sake (ms), or -1. */
int shell_library_window_wait(const struct shell_library_window *window);

/* Draws the window again, with the theme and words as they now are. */
void shell_library_window_mark(struct shell_library_window *window);

/* Tells whether Control with Q was pressed in the window, once. */
int shell_library_window_quit(struct shell_library_window *window);

#endif
