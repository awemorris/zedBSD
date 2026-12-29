/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Input and indicator bridge between Files and the shared resizable-pane
 * component (userland/desktop/panes/).
 *
 * Files receives pointer, keyboard, and touch input as fm_event and
 * fm_touch_event values and keeps kl_ui only for widget lighting and inline
 * rename.  This file feeds those events into pn_feed with a NULL kl_ui, turns
 * damage bands into fm_ui_damage calls, notifies Files' hover state on drag
 * grab and mouse release, and reports frame durations for live/guide mode
 * selection.
 */

#include "files.h"
#include "touch.h"

#include <string.h>

static int panes_blocked(const struct fm_app *app);
static void panes_apply_flags(struct fm_app *app, unsigned flags);
static void panes_notify_grab(struct fm_app *app, uint64_t time_ms);
static void panes_notify_release(struct fm_app *app, int x, int y, uint32_t modifiers, uint64_t time_ms);

/*
 * Records the sidebar gap rectangle and draws any active hover bar or drag
 * indicator over the frame.
 */
void
fm_panes_draw(
	struct fm_app *app,
	struct kl_canvas *canvas)
{
	struct kl_style style;
	struct kl_rect between;

	/* Draws nothing in desktop mode or while the sidebar is hidden. */
	if (app == NULL || canvas == NULL || app->desktop != 0 || app->show_sidebar == 0)
		return;

	/* Computes the vertical gap between the sidebar and the content card. */
	between.x = app->layout.sidebar.x + app->layout.sidebar.width;
	between.y = app->layout.sidebar.y;
	between.width = app->layout.card.x - between.x;
	between.height = app->layout.sidebar.height;
	if (between.width < 0)
		between.width = 0;

	/* Updates the gap geometry without a kl_ui focus stop, then draws any indicator. */
	fm_style(app, canvas, &style);
	pn_handle(&app->panes, NULL, &style, 0U, &between);
	pn_over(&app->panes, &style);
}

/*
 * Offers one window event to the resizable sidebar gap.
 *
 * Returns 1 when the panes took the event and Files' own dispatcher must not
 * receive it, or 0 otherwise.
 */
int
fm_panes_event(
	struct fm_app *app,
	const struct fm_event *event)
{
	struct pn_act act;
	unsigned flags;
	int blocked;
	int was_dragging;
	int was_touch;

	/* Desktop mode has no resizable sidebar pane. */
	if (app == NULL || event == NULL || app->desktop != 0)
		return 0;

	/* Releases pane state while a modal overlay or another Files drag owns input. */
	blocked = panes_blocked(app);
	if (blocked != 0) {
		flags = pn_let_go(&app->panes, NULL);
		panes_apply_flags(app, flags);
		return 0;
	}

	/* Converts the event types handled by the panes into logical-unit pn_act values. */
	memset(&act, 0, sizeof(act));
	act.time_us = event->time * 1000ULL;
	switch (event->type) {
	case FM_EVENT_MOTION:
		act.kind = PN_ACT_MOTION;
		act.x = (double)event->x;
		act.y = (double)event->y;
		break;
	case FM_EVENT_BUTTON:
		act.kind = PN_ACT_BUTTON;
		act.x = (double)event->x;
		act.y = (double)event->y;
		if (event->button == FM_BUTTON_LEFT)
			act.main_button = 1;
		if (event->pressed != 0)
			act.pressed = 1;
		break;
	case FM_EVENT_AXIS:
		act.kind = PN_ACT_WHEEL;
		break;
	case FM_EVENT_LEAVE:
		act.kind = PN_ACT_LEAVE;
		break;
	case FM_EVENT_KEY:
		if (event->pressed == 0 || event->key != KL_KEY_ESC)
			return 0;
		act.kind = PN_ACT_ESCAPE;
		break;
	case FM_EVENT_FOCUS:
		if (event->focused != 0)
			return 0;
		act.kind = PN_ACT_FOCUS_LOST;
		break;
	default:
		return 0;
	}

	/* Feeds the normalized action and applies any redraw or damage requests. */
	was_dragging = app->panes.dragging;
	was_touch = app->panes.drag_touch;
	flags = pn_feed(&app->panes, NULL, &act);
	panes_apply_flags(app, flags);

	/* Clears Files' pointer hover when a drag starts so old rows do not stay lit. */
	if (was_dragging == 0 && app->panes.dragging != 0)
		panes_notify_grab(app, event->time);

	/* Restores pointer hover at the release point when a mouse drag ends inside the window. */
	if (event->type == FM_EVENT_BUTTON &&
	    event->button == FM_BUTTON_LEFT &&
	    event->pressed == 0 &&
	    was_dragging != 0 &&
	    was_touch == 0 &&
	    app->panes.dragging == 0 &&
	    app->panes.pointer_inside != 0) {
		panes_notify_release(app, event->x, event->y, event->modifiers, event->time);
	}

	/* Tells the caller whether the panes claimed this event. */
	if ((flags & PN_TOOK) != 0U)
		return 1;

	/* Leaves unclaimed events to Files' own dispatcher. */
	return 0;
}

/*
 * Offers one touch or touchpad event to the resizable sidebar gap.
 *
 * scrolls is nonzero when a touch-down landed in a scrollable area (content or
 * sidebar); touches over headers, buttons, or tabs pass scrolls == 0 so only
 * touches landing directly in the gap are grabbed.  Returns a bitmask of
 * FM_PANES_TOOK and FM_PANES_STOLE.
 */
unsigned
fm_panes_touch(
	struct fm_app *app,
	const struct fm_touch_event *event,
	int scrolls)
{
	struct pn_act act;
	unsigned flags;
	unsigned result;
	int blocked;
	int was_dragging;

	/* Desktop mode has no resizable sidebar pane. */
	if (app == NULL || event == NULL || app->desktop != 0)
		return 0U;

	/* Releases pane state while a modal overlay or another Files drag owns input. */
	blocked = panes_blocked(app);
	if (blocked != 0) {
		flags = pn_let_go(&app->panes, NULL);
		panes_apply_flags(app, flags);
		return 0U;
	}

	/* Keeps touches from starting a pane grab while a mouse button is held outside the gap. */
	if (event->type != FM_TOUCH_CANCEL &&
	    app->panes.dragging == 0 &&
	    app->panes.buttons_held != 0U)
		return 0U;

	/* Converts the touch or touchpad event into a normalized pn_act. */
	memset(&act, 0, sizeof(act));
	act.time_us = event->arrival;
	switch (event->type) {
	case FM_TOUCH_DOWN:
		act.kind = PN_ACT_FINGER_DOWN;
		act.finger = event->id;
		act.x = (double)event->x;
		act.y = (double)event->y;
		if (scrolls == 0)
			act.gap_only = 1;
		break;
	case FM_TOUCH_MOTION:
		act.kind = PN_ACT_FINGER_MOTION;
		act.finger = event->id;
		act.x = (double)event->x;
		act.y = (double)event->y;
		break;
	case FM_TOUCH_UP:
		act.kind = PN_ACT_FINGER_UP;
		act.finger = event->id;
		break;
	case FM_TOUCH_CANCEL:
		act.kind = PN_ACT_FINGER_CANCEL;
		break;
	case FM_TOUCH_PAD:
	case FM_TOUCH_PAD_STOP:
		act.kind = PN_ACT_WHEEL;
		break;
	default:
		return 0U;
	}

	/* Feeds the touch action and applies any redraw or damage requests. */
	was_dragging = app->panes.dragging;
	flags = pn_feed(&app->panes, NULL, &act);
	panes_apply_flags(app, flags);

	/* Clears Files' pointer hover when a touch grab or steal starts dragging. */
	if (was_dragging == 0 && app->panes.dragging != 0)
		panes_notify_grab(app, event->arrival / 1000ULL);

	/* Maps the pane flags into Files' touch disposition bits. */
	result = 0U;
	if ((flags & PN_TOOK) != 0U)
		result |= FM_PANES_TOOK;
	if ((flags & PN_STOLE) != 0U)
		result |= FM_PANES_STOLE;

	/* Reports whether the touch was claimed or stolen from touch scrolling. */
	return result;
}

/*
 * Finishes any active pane drag at its current width and drops transient hover
 * or touch state (called on resize or when a drag leaves to the compositor).
 */
void
fm_panes_cancel(
	struct fm_app *app)
{
	unsigned flags;

	/* Desktop mode has no resizable sidebar pane. */
	if (app == NULL || app->desktop != 0)
		return;

	/* Releases the pane state and applies any redraw or damage it asked for. */
	flags = pn_let_go(&app->panes, NULL);
	panes_apply_flags(app, flags);
}

/*
 * Reports a completed frame's start and end times (microseconds) and whether
 * the whole window was drawn, logging one summary line after each finished drag.
 */
void
fm_panes_drawn(
	struct fm_app *app,
	uint64_t started_us,
	uint64_t ended_us,
	int whole)
{
	struct pn_report report;
	int ready;

	/* Desktop mode has no resizable sidebar pane. */
	if (app == NULL || app->desktop != 0)
		return;

	/* Records the frame duration for live/guide mode selection. */
	pn_drawn(&app->panes, started_us, ended_us, whole);

	/* Logs the completed drag summary once when a drag has finished. */
	ready = pn_take_report(&app->panes, &report);
	if (ready != 0) {
		fm_log("PANE index=%u from=%d to=%d way=%s frames=%u longest_us=%llu whole_us=%llu",
		       report.index,
		       report.from,
		       report.to,
		       report.way,
		       report.frames,
		       (unsigned long long)report.longest_us,
		       (unsigned long long)report.whole_us);
	}
}

/* Tells whether modal overlays, active Files drags, or a hidden sidebar block pane input. */
static int
panes_blocked(
	const struct fm_app *app)
{
	/* Modal dialogs and overlay cards own all window input while open. */
	if (app->dialog != FM_DIALOG_NONE)
		return 1;
	if (app->quicklook != 0)
		return 1;
	if (app->info_open != 0)
		return 1;
	if (app->help != FM_HELP_NONE)
		return 1;

	/* Active pointer presses, item drags, incoming drops, and list column drags keep ownership. */
	if (app->pressing != 0)
		return 1;
	if (app->drag != 0)
		return 1;
	if (app->drop_active != 0)
		return 1;
	if (app->column_drag >= 0)
		return 1;

	/* A hidden sidebar has no gap to interact with. */
	if (app->show_sidebar == 0)
		return 1;

	/* Pane input is allowed. */
	return 0;
}

/* Applies PN_WHOLE and PN_PART results from panes to Files' dirty and damage state. */
static void
panes_apply_flags(
	struct fm_app *app,
	unsigned flags)
{
	struct kl_rect parts[PN_PARTS_MAX];
	unsigned count;
	unsigned index;

	/* Drains any queued bands so stale damage does not carry into later frames. */
	count = pn_parts(&app->panes, parts, PN_PARTS_MAX);

	/* Marks the entire frame dirty when pane widths changed. */
	if ((flags & PN_WHOLE) != 0U) {
		app->dirty = 1;
		return;
	}

	/* Does nothing further when no indicator band changed. */
	if ((flags & PN_PART) == 0U)
		return;

	/* Schedules each narrow indicator band for partial redraw. */
	for (index = 0U; index < count; index++)
		fm_ui_damage(app, &parts[index]);
}

/* Sends a synthetic leave to Files' hover state and widgets when a pane drag starts. */
static void
panes_notify_grab(
	struct fm_app *app,
	uint64_t time_ms)
{
	struct fm_event leave;

	/* Clears widget hover, row hover, and scrollbar hover without ending an active rename. */
	memset(&leave, 0, sizeof(leave));
	leave.type = FM_EVENT_LEAVE;
	leave.time = time_ms;
	fm_widgets_input(app, &leave);
	fm_input_leave(app);
	fm_scrollbar_leave(app);
}

/* Sends a synthetic motion to Files' hover state and widgets after a mouse drag ends inside the window. */
static void
panes_notify_release(
	struct fm_app *app,
	int x,
	int y,
	uint32_t modifiers,
	uint64_t time_ms)
{
	struct fm_event motion;

	/* Updates widget lighting and row hover at the pointer's release coordinates. */
	memset(&motion, 0, sizeof(motion));
	motion.type = FM_EVENT_MOTION;
	motion.x = x;
	motion.y = y;
	motion.modifiers = modifiers;
	motion.time = time_ms;
	fm_widgets_input(app, &motion);
	fm_input_motion(app, &motion);
}
