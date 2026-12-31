/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The card of the calculations made: the newest at the top, under the day they
 * were made on, and the question before all of them are removed.
 */

#ifndef CALCULATOR_HISTORY_VIEW_H
#define CALCULATOR_HISTORY_VIEW_H

#include "format.h"
#include "history.h"

#include <keiland/keiland_canvas.h>
#include <keiland/keiland_scroll.h>
#include <keiland/keiland_ui.h>
#include <keiland/keiland_widgets.h>

#include <stdint.h>

/* The ids of the history's parts. */
#define CALC_ID_HISTORY		20U
#define CALC_ID_HISTORY_ROW	21U
#define CALC_ID_HISTORY_CLEAR	22U
#define CALC_ID_HISTORY_CLOSE	23U
#define CALC_ID_HISTORY_DIALOG	24U

/* What was chosen in the history. */
enum calc_history_choice {
	CALC_HISTORY_NOTHING,
	CALC_HISTORY_INSERT,
	CALC_HISTORY_RECALL,
	CALC_HISTORY_CLEAR_ASKED,
	CALC_HISTORY_CLOSE
};

/* The history's card between frames. */
struct calc_history_view {
	struct kl_scroll scroll;
	int content_height;
	int moving;			/* The rows still move: draw again. */
	int chosen;			/* The entry a choice is about, or -1. */
};

/* Starts a history's view.  Returns 0 or an errno value. */
int calc_history_view_init(struct calc_history_view *view);
void calc_history_view_release(struct calc_history_view *view);

/*
 * Draws the card within the frame being drawn, and tells what was chosen
 * (view->chosen: which entry).  over says it stands over the keys, with a
 * button that closes it; now is in seconds since 1970.
 */
enum calc_history_choice calc_history_view_draw(struct calc_history_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *rect, const struct calc_history *history, const struct calc_locale *locale, int over, int64_t now, uint64_t now_us);

/* Finds the entry at a height of the window in a card drawn at rect, or -1. */
int calc_history_view_at(const struct calc_history_view *view, const struct kl_rect *rect, const struct calc_history *history, int64_t now, double y);

/* Draws the question before all calculations are removed, within area.  Returns 0 to remove, 1 to keep, -1 while unanswered. */
int calc_history_view_confirm(struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area);

#endif
