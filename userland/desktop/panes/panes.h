/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * User-resizable side panes shared by the desktop applications.
 *
 * Keeps each pane's chosen, default and current widths, computes the layout
 * widths under window-size limits, handles pointer, touch and keyboard input
 * on the gaps between panes, draws the hover bar, focus ring and drag line,
 * switches between live and guide dragging based on frame time, and loads and
 * saves chosen widths through the desktop's application settings.
 */

#ifndef KEILAND_PANES_H
#define KEILAND_PANES_H

#include <keiland/keiland.h>

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The most resizable panes one window holds. */
#define PN_PANES_MAX		2U

/* Which side of the main content a pane stands on. */
#define PN_LEFT			0
#define PN_RIGHT		1

/* What an input did (bits). */
#define PN_TOOK			1U	/* it was the panes': do not give it to anything else */
#define PN_PART			2U	/* a part is to be drawn (kl_ui_damage was told) */
#define PN_WHOLE		4U	/* the widths change: draw the whole window */
#define PN_STOLE		8U	/* a finger let through until now is the panes': take it back from the others */

/* The most fingers tracked at once; extra fingers are not watched. */
#define PN_FINGERS_MAX		10U

/* The most damage rectangles kept when kl_ui is NULL. */
#define PN_PARTS_MAX		2U

/*
 * The kind of normalized input handed to pn_feed.
 */
enum pn_act_kind {
	PN_ACT_MOTION,
	PN_ACT_BUTTON,
	PN_ACT_WHEEL,
	PN_ACT_LEAVE,
	PN_ACT_FINGER_DOWN,
	PN_ACT_FINGER_MOTION,
	PN_ACT_FINGER_UP,
	PN_ACT_FINGER_CANCEL,
	PN_ACT_ESCAPE,
	PN_ACT_FOCUS_LOST
};

/*
 * One input already turned into logical window units for pn_feed.
 *
 * Applications that drive kl_ui call pn_input, which converts a window event
 * into this form; applications with their own input layer fill it directly
 * and call pn_feed with a NULL ui.
 */
struct pn_act {
	enum pn_act_kind kind;
	int32_t finger;
	int main_button;
	int pressed;
	int gap_only;
	double x;
	double y;
	uint64_t time_us;
};

/*
 * The static description of one resizable pane: its settings key, side, and
 * minimum and maximum widths in logical units.
 *
 * The array lives in the caller and is only pointed to by struct pn_panes.
 */
struct pn_spec {
	const char *key;
	int side;
	int minimum;
	int maximum;
};

/*
 * The gap between cards and the cards' corner radius for one look (opaque or
 * glass), kept together so a layout reads both from one table.
 */
struct pn_look {
	int gap;
	float radius;
};

/*
 * The summary of one completed drag, handed out once by pn_take_report for
 * logging frame timings and drag mode.
 */
struct pn_report {
	unsigned index;
	int from;
	int to;
	const char *way;
	unsigned frames;
	uint64_t longest_us;
	uint64_t whole_us;
};

/*
 * The runtime state of one pane inside struct pn_panes.
 *
 * Holds the three widths (chosen, normal, now), visibility, the gap rectangle
 * recorded during the current frame, keyboard focus state, and delayed save
 * bookkeeping.
 */
struct pn_pane {
	int chosen;
	int normal;
	int now;
	int shown;
	struct kl_rect between;
	int between_valid;
	int focused;
	int save_pending;
	int save_ready;
	uint64_t save_at_us;
};

/*
 * One active touch contact remembered by its touch identifier.
 */
struct pn_finger {
	int used;
	int32_t id;
};

/*
 * The full state of a window's resizable panes, embedded in the application's
 * view structure and initialized once with pn_init.
 */
struct pn_panes {
	const struct pn_spec *specs;
	unsigned count;
	int main_least;
	uint32_t id;
	int width;
	int gap;
	int has_layout;
	struct pn_pane panes[PN_PANES_MAX];

	/* Pointer position, button hold count outside drags, and hover bar index (-1 for none). */
	int pointer_inside;
	double pointer_x;
	double pointer_y;
	unsigned buttons_held;
	int hover_pane;

	/* Active drag state for either the pointer or a finger. */
	int dragging;
	int drag_touch;
	int drag_from_gap;
	int32_t drag_finger;
	int drag_pane;
	double drag_start_x;
	double drag_last_x;
	int drag_start_now;
	int drag_start_chosen;
	int drag_moved;
	int drag_guide;
	int drag_guide_width;
	unsigned drag_slow_streak;
	unsigned drag_frames;
	uint64_t drag_longest_us;

	/* Active touch contacts and the single watched finger outside the gap. */
	struct pn_finger fingers[PN_FINGERS_MAX];
	unsigned finger_count;
	int watch_active;
	int32_t watch_finger;
	int watch_pane;
	double watch_down_x;
	double watch_down_y;
	uint64_t watch_down_us;

	/* Last click and last gap tap for double-click / double-tap reset. */
	int last_click_pane;
	uint64_t last_click_us;
	int last_tap_pane;
	uint64_t last_tap_us;

	/* Last drag line drawn by pn_over, and last whole-window frame duration. */
	int drawn_line_valid;
	int drawn_line_x;
	int drawn_line_pane;
	uint64_t last_whole_us;

	/* Pending full redraw after Enter or Space reset in pn_handle. */
	int redraw_pending;

	/* Damage bands kept when kl_ui is NULL. */
	struct kl_rect parts[PN_PARTS_MAX];
	unsigned part_count;

	/* Summary of the last completed drag waiting for pn_take_report. */
	int report_ready;
	struct pn_report report;
};

int pn_init(struct pn_panes *panes, const struct pn_spec *specs, unsigned count, int main_least, uint32_t id);
void pn_layout(struct pn_panes *panes, int width, int gap, const int *normal, unsigned shown);
int pn_width(const struct pn_panes *panes, unsigned index);
unsigned pn_cursor(const struct pn_panes *panes);
void pn_handle(struct pn_panes *panes, struct kl_ui *ui, const struct kl_style *style, unsigned index, const struct kl_rect *between);
void pn_over(struct pn_panes *panes, const struct kl_style *style);
unsigned pn_input(struct pn_panes *panes, struct kl_ui *ui, const struct kl_window_event *event, unsigned scale);
unsigned pn_feed(struct pn_panes *panes, struct kl_ui *ui, const struct pn_act *act);
unsigned pn_let_go(struct pn_panes *panes, struct kl_ui *ui);
unsigned pn_key(struct pn_panes *panes, struct kl_ui *ui, const struct kl_event *event, uint64_t now_us);
void pn_drawn(struct pn_panes *panes, uint64_t started_us, uint64_t ended_us, int whole);
int pn_wait(const struct pn_panes *panes, uint64_t now_us);
unsigned pn_tick(struct pn_panes *panes, struct kl_ui *ui, uint64_t now_us);
unsigned pn_parts(struct pn_panes *panes, struct kl_rect *parts, unsigned capacity);
int pn_take_report(struct pn_panes *panes, struct pn_report *report);
size_t pn_glass(const struct kl_rect *cards, size_t count, float radius, struct kl_glass_panel *panels, size_t capacity);
void pn_keep_load(struct pn_panes *panes, const char *app);
int pn_keep_save(struct pn_panes *panes, const char *app, uint64_t now_us, int all);

#ifdef __cplusplus
}
#endif

#endif
