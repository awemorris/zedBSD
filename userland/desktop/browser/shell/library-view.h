/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the window of the browser's history shows (library-view.c): a search
 * field, and below it the pages visited, under a heading for each day.  It
 * draws one frame into a canvas and says what the person chose.  It knows no
 * window, no thread and no file, so that a host test draws it into pictures.
 */

#ifndef KEILAND_BROWSER_SHELL_LIBRARY_VIEW_H
#define KEILAND_BROWSER_SHELL_LIBRARY_VIEW_H

#include "shell/history.h"
#include "shell/library-rows.h"

#include <keiland/keiland.h>

#include <stddef.h>
#include <stdint.h>

/* What the person chose in a frame. */
enum library_act_kind {
	LIBRARY_ACT_NONE,
	LIBRARY_ACT_OPEN,		/* the page in the tab in front */
	LIBRARY_ACT_OPEN_BEHIND		/* the page in a new tab behind */
};

struct library_act {
	enum library_act_kind kind;
	const char *url;		/* the view's, until its next change */
};

/* What the window shows, kept from one frame to the next. */
struct library_view {
	struct history_list visits;
	struct library_rows rows;
	struct kl_list list;
	struct kl_field search;
	int loading;			/* the history is being read (the owner sets it) */
	int error;			/* why it could not be read, or 0 */
	int64_t now_ms;			/* the day the headings are told from */
	int control;			/* Control is held (the owner sets it) */
	int moving;			/* something still moves: draw again */
	int redraw;			/* the frame drawn is already behind: draw again */
	uint32_t focus_wanted;		/* the widget to give the keyboard at the next frame, or 0 */
	int to_list;			/* the next frame moves the keyboard to the first page */
	int typing;			/* the search field has the keyboard */
	enum library_act_kind opening;	/* what a key asked, for the next frame */
};

/* Sets up a view with no visits, the keyboard going to the search.  Returns 0 or an errno value. */
int library_view_init(struct library_view *view);

/* Frees what the view holds. */
void library_view_release(struct library_view *view);

/*
 * Takes the visits of a load (and the moment it is, and why it failed, or 0),
 * which the view keeps and the caller's struct is set to zero.  The search,
 * the scroll and the selected page are kept.
 */
void library_view_take(struct library_view *view, struct history_list *visits, int error, int64_t now_ms);

/*
 * Draws one frame of the window (its own kl_ui frame) and says in *act what
 * the person chose in it.
 */
void library_view_draw(struct library_view *view, struct kl_ui *ui, const struct kl_style *style, int width, int height, uint64_t now_us, struct library_act *act);

/* A key no widget took (kl_ui_take): returns 1 when the view used it. */
int library_view_key(struct library_view *view, const struct kl_event *event);

/* The row under a point of a window of width by height units, or -1. */
long library_view_row_at(const struct library_view *view, const struct kl_style *style, int width, int height, int x, int y);

/*
 * Lists the window's glass panels for a window of width by height units, in
 * units.  Returns how many were written.
 */
size_t library_view_panels(int width, int height, struct kl_glass_panel *panels, size_t capacity);

#endif
