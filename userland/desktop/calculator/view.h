/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The calculator's window as drawn: the card of the expression and its answer,
 * the card of the keys, and the card of the history when wished for.
 */

#ifndef CALCULATOR_VIEW_H
#define CALCULATOR_VIEW_H

#include "engine.h"
#include "format.h"
#include "history-view.h"
#include "keypad.h"
#include "layout.h"

#include <keiland/keiland_canvas.h>
#include <keiland/keiland_glass.h>
#include <keiland/keiland_scroll.h>
#include <keiland/keiland_ui.h>
#include <keiland/keiland_widgets.h>

#include <stddef.h>
#include <stdint.h>

/* The ids of the parts of the window the widgets' input names. */
#define CALC_ID_EXPRESSION	1U
#define CALC_ID_ANSWER		2U

/* The most lines an expression is broken into (one item a line at worst). */
#define CALC_LINES_MAX		CALC_ITEMS_MAX

struct pn_panes;

/*
 * What the window shows beyond the calculator itself, kept from one frame to
 * the next.
 */
struct calc_view {
	struct calc_layout layout;
	struct calc_keypad keypad;
	const struct calc_locale *locale;
	int gap;			/* Between the cards, by the look. */
	struct calc_layout_wish wish;	/* What the window shows besides. */
	int active;			/* The window has the keyboard. */
	struct kl_scroll scroll;	/* The expression's lines. */
	int lines[CALC_LINES_MAX + 1];	/* The first item of each line, and the count after the last. */
	int line_count;
	int shown_caret;		/* The caret last brought into sight (-1 while an answer shows). */
	int shown_count;		/* And the count of items then. */
	const char *message;		/* In English, or NULL. */
	uint64_t message_until_us;
	int moving;			/* Something still moves: draw again. */
	int changed;			/* Drawing it changed the calculator: draw again. */
	struct kl_rect area;		/* The whole window. */
	struct calc_history_view history_view;
	const struct calc_history *history;	/* Shown where the layout has a place for it, or NULL. */
	int64_t now;			/* Seconds since 1970, for the history's days. */
	int confirming;			/* Ask whether to clear the history. */
	enum calc_history_choice choice;	/* What the last frame's history chose. */
	int answer;			/* The button of the question chosen in the last frame, or -1. */
	struct pn_panes *panes;		/* The pane's edge to draw and take, or NULL. */
	int inverse;			/* "inv" is on: the next function is its inverse. */
	enum number_angle unit;		/* The unit the key of the unit says; as the last frame drew it. */
};

/* Starts a view.  Returns 0 or an errno value. */
int calc_view_init(struct calc_view *view);
void calc_view_release(struct calc_view *view);

/* The gap between the cards in a style's look. */
int calc_view_gap(const struct kl_style *style);

/* Lays the window out; to be called before any place is asked for and before each frame. */
void calc_view_layout(struct calc_view *view, const struct kl_style *style, int width, int height);

/* Draws one frame (its own kl_ui frame), and puts the caret where the expression was pressed. */
void calc_view_draw(struct calc_view *view, struct kl_ui *ui, const struct kl_style *style, struct calc_engine *engine, uint64_t now_us);

/* Shows words in English over the display for a while. */
void calc_view_message(struct calc_view *view, const char *words, uint64_t now_us);

/* How long until the view changes by itself, in ms; -1 for never. */
int calc_view_wait(const struct calc_view *view, uint64_t now_us);

/* Lists the glass panels of the cards, in units.  Returns how many. */
size_t calc_view_panels(const struct calc_view *view, struct kl_glass_panel *panels, size_t capacity);

#endif
