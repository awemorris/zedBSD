/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Resizable side-pane layout, input handling, and indicator drawing.
 *
 * Uses only <keiland/keiland.h> and the C library (no kl_settings_* and no
 * internal libkeiland symbols) so that host tests can link it standalone.
 */

#include "panes.h"

#include <errno.h>
#include <limits.h>
#include <math.h>
#include <string.h>

/* Marks a parameter kept for API symmetry that this function does not inspect. */
#define UNUSED_PARAMETER(name) ((void)(name))

/* Bounds on logical window dimensions and saved widths. */
#define PN_WINDOW_MIN		1
#define PN_WINDOW_MAX		32767
#define PN_WIDTH_MAX		2000

/* Hit-band and gesture thresholds in logical units and microseconds. */
#define PN_MOUSE_HALF_MIN	5.0
#define PN_GAP_ZERO_HALF	4
#define PN_FINGER_BAND_HALF	16.0
#define PN_DRAG_THRESHOLD	4.0
#define PN_WATCH_THRESHOLD	6.0
#define PN_DOUBLE_US		400000ULL
#define PN_LONG_PRESS_US	500000ULL
#define PN_KEY_SAVE_US		500000ULL

/* Keyboard adjustment steps in logical units. */
#define PN_KEY_STEP		8
#define PN_KEY_STEP_SHIFT	40

/* Whole-frame duration threshold (40 ms) above which dragging uses guide mode. */
#define PN_SLOW_FRAME_US	40000ULL
#define PN_SLOW_STREAK_LIMIT	2U

/* Visual indicator geometry in logical units. */
#define PN_BAR_WIDTH		4
#define PN_BAR_HEIGHT		56
#define PN_BAR_RADIUS		2.0f
#define PN_RING_GAP		3
#define PN_RING_THICKNESS	2.0f
#define PN_RING_RADIUS		5.0f
#define PN_LINE_WIDTH		4
#define PN_LINE_RADIUS		2.0f
#define PN_LINE_INSET		16
#define PN_DAMAGE_HALF		6

/* Static helper declarations. */
static int pn_clamp_int(int value, int low, int high);
static int pn_round_delta(double value);
static int pn_point_finite(double x, double y);
static int pn_pane_want(const struct pn_panes *panes, unsigned index);
static int pn_upper_limit(const struct pn_panes *panes, unsigned index);
static int pn_drag_candidate(const struct pn_panes *panes, double x, int *moved_out);
static void pn_gap_rect(const struct kl_rect *between, struct kl_rect *rect);
static int pn_between_center(const struct kl_rect *between);
static int pn_guide_center(const struct pn_panes *panes, unsigned index, int width);
static int pn_in_mouse_band(const struct pn_panes *panes, unsigned index, double x, double y);
static int pn_in_gap(const struct pn_panes *panes, unsigned index, double x, double y);
static int pn_in_finger_band(const struct pn_panes *panes, unsigned index, double x, double y);
static int pn_find_mouse_band(const struct pn_panes *panes, double x, double y);
static int pn_find_gap(const struct pn_panes *panes, double x, double y);
static int pn_find_finger_band(const struct pn_panes *panes, double x, double y);
static int pn_finger_find(const struct pn_panes *panes, int32_t id);
static int pn_finger_add(struct pn_panes *panes, int32_t id);
static int pn_finger_remove(struct pn_panes *panes, int32_t id);
static void pn_rect_union(struct kl_rect *into, const struct kl_rect *rect);
static int pn_rects_overlap(const struct kl_rect *first, const struct kl_rect *second);
static void pn_damage_rect(struct pn_panes *panes, struct kl_ui *ui, const struct kl_rect *rect);
static void pn_damage_band(struct pn_panes *panes, struct kl_ui *ui, int center_x, const struct kl_rect *between);
static void pn_damage_pane_band(struct pn_panes *panes, struct kl_ui *ui, int pane_index);
static void pn_damage_drag_line(struct pn_panes *panes, struct kl_ui *ui);
static void pn_record_report(struct pn_panes *panes, int final_width);
static void pn_start_drag(struct pn_panes *panes, struct kl_ui *ui, int pane_index, int touch, int from_gap, int32_t finger, double start_x, double last_x);
static unsigned pn_commit_drag(struct pn_panes *panes, struct kl_ui *ui, double release_x, int use_release_x, int notify_ui, int check_double, uint64_t time_us, int is_touch);
static unsigned pn_cancel_drag(struct pn_panes *panes, struct kl_ui *ui);
static unsigned pn_feed_motion(struct pn_panes *panes, struct kl_ui *ui, const struct pn_act *act);
static unsigned pn_feed_button(struct pn_panes *panes, struct kl_ui *ui, const struct pn_act *act);
static unsigned pn_feed_finger_down(struct pn_panes *panes, struct kl_ui *ui, const struct pn_act *act);
static unsigned pn_feed_finger_motion(struct pn_panes *panes, struct kl_ui *ui, const struct pn_act *act);
static unsigned pn_feed_finger_up(struct pn_panes *panes, struct kl_ui *ui, const struct pn_act *act);
static unsigned pn_feed_finger_cancel(struct pn_panes *panes, struct kl_ui *ui);

/*
 * Initializes the pane state with caller-owned specifications.
 *
 * Returns 0 on success or EINVAL when the count, bounds, sides or widget
 * identifier range are not valid.
 */
int
pn_init(
	struct pn_panes *panes,
	const struct pn_spec *specs,
	unsigned count,
	int main_least,
	uint32_t id)
{
	unsigned index;

	/* Refuses missing storage, missing specs, or an out-of-range pane count. */
	if (panes == NULL || specs == NULL)
		return EINVAL;
	if (count == 0U || count > PN_PANES_MAX)
		return EINVAL;

	/* Refuses a negative main minimum or a widget identifier range that wraps. */
	if (main_least < 0)
		return EINVAL;
	if (id > UINT32_MAX - (count - 1U))
		return EINVAL;

	/* Verifies each pane specification's side and width bounds. */
	for (index = 0U; index < count; index++) {
		if (specs[index].side != PN_LEFT && specs[index].side != PN_RIGHT)
			return EINVAL;
		if (specs[index].minimum < 0)
			return EINVAL;
		if (specs[index].minimum > specs[index].maximum)
			return EINVAL;
	}

	/* Clears the state and points to the caller's specification array without copying it. */
	memset(panes, 0, sizeof(*panes));
	panes->specs = specs;
	panes->count = count;
	panes->main_least = main_least;
	panes->id = id;
	panes->hover_pane = -1;
	panes->drag_pane = -1;
	panes->watch_pane = -1;
	panes->last_click_pane = -1;
	panes->last_tap_pane = -1;

	/* Succeeded: the pane state is ready for layout and input. */
	return 0;
}

/*
 * Computes current pane widths for a window width, gap, defaults and shown mask.
 *
 * Resets all recorded gap rectangles for the new frame, ends or discards any
 * drag affected by a resize or hidden pane, and shrinks panes in specification
 * order when the window cannot hold their desired widths alongside the main
 * content minimum.
 */
void
pn_layout(
	struct pn_panes *panes,
	int width,
	int gap,
	const int *normal,
	unsigned shown)
{
	unsigned index;
	unsigned shown_count;
	int main_least;
	int gaps;
	int avail;
	int total;
	int over;
	int room;
	int cut;
	int drag_index;
	int candidate;
	int moved;
	int final_width;

	/* Does nothing on an uninitialized state. */
	if (panes == NULL || panes->specs == NULL || panes->count == 0U)
		return;

	/* Clamps the window width and gap into safe integer bounds before arithmetic. */
	width = pn_clamp_int(width, PN_WINDOW_MIN, PN_WINDOW_MAX);
	gap = pn_clamp_int(gap, 0, PN_WINDOW_MAX);
	main_least = pn_clamp_int(panes->main_least, 0, PN_WINDOW_MAX);

	/* Clears all gap rectangles from the previous frame. */
	for (index = 0U; index < panes->count; index++) {
		memset(&panes->panes[index].between, 0, sizeof(panes->panes[index].between));
		panes->panes[index].between_valid = 0;
	}

	/* Handles a drag whose pane disappeared or whose window resized. */
	if (panes->dragging && panes->drag_pane >= 0 && (unsigned)panes->drag_pane < panes->count) {
		drag_index = panes->drag_pane;
		if ((shown & (1U << (unsigned)drag_index)) == 0U) {
			/* Discards the drag without changing chosen when the grabbed pane hides. */
			panes->panes[drag_index].chosen = panes->drag_start_chosen;
			panes->dragging = 0;
			panes->drag_pane = -1;
			panes->drawn_line_valid = 0;
		} else if (panes->has_layout && width != panes->width) {
			/* Finishes the drag at its current width when the window width changes. */
			if (panes->drag_moved) {
				if (panes->drag_guide) {
					final_width = panes->drag_guide_width;
				} else {
					final_width = panes->panes[drag_index].now;
				}
				panes->panes[drag_index].chosen = final_width;
				panes->panes[drag_index].save_pending = 1;
				panes->panes[drag_index].save_ready = 1;
				pn_record_report(panes, final_width);
			}
			panes->dragging = 0;
			panes->drag_pane = -1;
			panes->drawn_line_valid = 0;
		}
	}

	/* Clears hover or watch state that pointed at a pane now hidden. */
	if (panes->hover_pane >= 0 && (shown & (1U << (unsigned)panes->hover_pane)) == 0U)
		panes->hover_pane = -1;
	if (panes->watch_active && panes->watch_pane >= 0 && (shown & (1U << (unsigned)panes->watch_pane)) == 0U) {
		panes->watch_active = 0;
		panes->watch_pane = -1;
	}

	/* Records the window metrics and each pane's default and visibility. */
	panes->width = width;
	panes->gap = gap;
	panes->has_layout = 1;
	shown_count = 0U;
	for (index = 0U; index < panes->count; index++) {
		if (normal != NULL)
			panes->panes[index].normal = pn_clamp_int(normal[index], 0, PN_WINDOW_MAX);
		panes->panes[index].shown = 0;
		if ((shown & (1U << index)) != 0U) {
			panes->panes[index].shown = 1;
			shown_count++;
		}
	}

	/* During any drag, siblings keep their widths; live updates the grabbed pane, guide freezes it. */
	if (panes->dragging) {
		for (index = 0U; index < panes->count; index++) {
			if (!panes->panes[index].shown) {
				panes->panes[index].now = 0;
			} else if ((int)index != panes->drag_pane && panes->panes[index].now <= 0) {
				panes->panes[index].now = pn_pane_want(panes, index);
			}
		}

		/* Applies the latest pointer position in live mode; guide mode waits for release. */
		if (!panes->drag_guide) {
			drag_index = panes->drag_pane;
			moved = panes->drag_moved;
			candidate = pn_drag_candidate(panes, panes->drag_last_x, &moved);
			panes->drag_moved = moved;
			if (candidate < 0)
				candidate = 0;
			panes->panes[drag_index].now = candidate;
		}

		/* Leaves the normal shrink calculation skipped while dragging. */
		return;
	}

	/* Starts each shown pane at its desired width and each hidden pane at zero. */
	total = 0;
	for (index = 0U; index < panes->count; index++) {
		if (!panes->panes[index].shown) {
			panes->panes[index].now = 0;
		} else {
			panes->panes[index].now = pn_pane_want(panes, index);
			total += panes->panes[index].now;
		}
	}

	/* Shrinks shown panes in specification order down to their minimums if room is short. */
	gaps = (int)shown_count * gap;
	avail = width - gaps - main_least;
	over = total - avail;
	for (index = 0U; index < panes->count && over > 0; index++) {
		if (!panes->panes[index].shown)
			continue;
		room = panes->panes[index].now - panes->specs[index].minimum;
		if (room <= 0)
			continue;
		cut = over;
		if (cut > room)
			cut = room;
		panes->panes[index].now -= cut;
		over -= cut;
	}

	/* Guards against any negative current width. */
	for (index = 0U; index < panes->count; index++) {
		if (panes->panes[index].now < 0)
			panes->panes[index].now = 0;
	}
}

/*
 * Reports the current layout width of one pane, or 0 when hidden or out of range.
 */
int
pn_width(
	const struct pn_panes *panes,
	unsigned index)
{
	/* Returns zero for missing state or an index past the configured panes. */
	if (panes == NULL || index >= panes->count)
		return 0;

	/* Returns zero while the pane is hidden. */
	if (!panes->panes[index].shown)
		return 0;

	/* Reports the pane's current width. */
	return panes->panes[index].now;
}

/*
 * Reports the pointer shape the panes' state calls for, as a KL_CURSOR_* value.
 */
unsigned
pn_cursor(
	const struct pn_panes *panes)
{
	/* The arrow stands for missing state. */
	if (panes == NULL)
		return KL_CURSOR_ARROW;

	/* A drag keeps its shape wherever the pointer goes; a finger's drag has no pointer to shape. */
	if (panes->dragging) {
		if (panes->drag_touch)
			return KL_CURSOR_ARROW;
		return KL_CURSOR_RESIZE_WIDTH;
	}

	/* The band under a resting pointer shows the shape too. */
	if (panes->hover_pane >= 0)
		return KL_CURSOR_RESIZE_WIDTH;

	/* Succeeded: the arrow is the shape of a pointer that is over no gap. */
	return KL_CURSOR_ARROW;
}

/*
 * Records a pane's gap rectangle and registers its hidden keyboard focus stop.
 *
 * When ui is NULL, only the gap rectangle is remembered and no focus stop is
 * created.  When Enter or Space activates the focused stop, resets the pane's
 * chosen width to default, marks it ready to save, and queues a whole redraw.
 */
void
pn_handle(
	struct pn_panes *panes,
	struct kl_ui *ui,
	const struct kl_style *style,
	unsigned index,
	const struct kl_rect *between)
{
	struct kl_rect hit;
	struct kl_rect zero;
	int activated;

	/* Ignores invalid arguments or an index past the configured panes. */
	if (panes == NULL || between == NULL || index >= panes->count)
		return;

	/* Remembers the gap rectangle drawn by this frame. */
	panes->panes[index].between = *between;
	panes->panes[index].between_valid = 1;

	/* Without kl_ui or a canvas and theme, there is no keyboard focus stop. */
	if (ui == NULL || style == NULL || style->canvas == NULL || style->theme == NULL) {
		panes->panes[index].focused = 0;
		return;
	}

	/* Registers a quiet icon button inside a zero-width clip to borrow Tab order and activation. */
	pn_gap_rect(between, &hit);
	zero.x = 0;
	zero.y = 0;
	zero.width = 0;
	zero.height = 0;
	kl_canvas_clip_push(style->canvas, &zero);
	activated = kl_icon_button(ui, style, panes->id + index, 0U, &hit, KL_ICON_CHEVRON, 12, KL_BUTTON_QUIET);
	kl_canvas_clip_pop(style->canvas);

	/* Records whether this gap holds keyboard focus for pn_over. */
	panes->panes[index].focused = kl_ui_has_focus(ui, panes->id + index, 0U);

	/* Resets to the default width and requests a whole redraw when activated by Enter or Space. */
	if (activated != 0) {
		panes->panes[index].chosen = 0;
		panes->panes[index].save_pending = 1;
		panes->panes[index].save_ready = 1;
		panes->redraw_pending = 1;
	}
}

/*
 * Draws active hover bars, keyboard focus rings, and drag lines over the frame.
 */
void
pn_over(
	struct pn_panes *panes,
	const struct kl_style *style)
{
	const struct pn_pane *pane;
	unsigned index;
	int center_x;
	int line_y;
	int line_h;
	int bar_y;
	int bar_h;
	int ring_y;
	int ring_h;
	int bottom;

	/* Does nothing without state, canvas or theme. */
	if (panes == NULL || style == NULL || style->canvas == NULL || style->theme == NULL)
		return;

	/* Clears the remembered drawn line once no drag is active. */
	if (!panes->dragging)
		panes->drawn_line_valid = 0;

	/* Draws each shown pane's indicator according to its current interaction state. */
	for (index = 0U; index < panes->count; index++) {
		pane = &panes->panes[index];
		if (!pane->shown || !pane->between_valid || pane->between.height <= 0)
			continue;

		/* Draws the full-height accent line for the pane currently dragged. */
		if (panes->dragging && panes->drag_pane == (int)index) {
			if (panes->drag_guide) {
				center_x = pn_guide_center(panes, index, panes->drag_guide_width);
			} else {
				center_x = pn_between_center(&pane->between);
			}

			/* Leaves 16 units clear at the top and bottom when the pane is tall enough. */
			if (pane->between.height > 2 * PN_LINE_INSET) {
				line_y = pane->between.y + PN_LINE_INSET;
				line_h = pane->between.height - 2 * PN_LINE_INSET;
			} else if (pane->between.height > 4) {
				line_y = pane->between.y + 2;
				line_h = pane->between.height - 4;
			} else {
				line_y = pane->between.y;
				line_h = pane->between.height;
			}

			/* Draws the drag line and remembers its center for subsequent guide damage. */
			kl_canvas_round(style->canvas,
					(float)(center_x - PN_LINE_WIDTH / 2),
					(float)line_y,
					(float)PN_LINE_WIDTH,
					(float)line_h,
					PN_LINE_RADIUS,
					style->theme->accent);
			panes->drawn_line_valid = 1;
			panes->drawn_line_x = center_x;
			panes->drawn_line_pane = (int)index;
			continue;
		}

		/* Draws the resting 4x56 bar when hovered or focused, and the accent ring when focused. */
		if (panes->hover_pane == (int)index || pane->focused) {
			center_x = pn_between_center(&pane->between);
			bar_h = PN_BAR_HEIGHT;
			if (pane->between.height > 12 && pane->between.height - 8 < bar_h) {
				bar_h = pane->between.height - 8;
			} else if (pane->between.height <= 12) {
				bar_h = pane->between.height;
			}
			bar_y = pane->between.y + (pane->between.height - bar_h) / 2;

			/* Draws the secondary-colored grab bar centered in the gap. */
			kl_canvas_round(style->canvas,
					(float)(center_x - PN_BAR_WIDTH / 2),
					(float)bar_y,
					(float)PN_BAR_WIDTH,
					(float)bar_h,
					PN_BAR_RADIUS,
					style->theme->text_secondary);

			/* Draws the 2-unit accent focus ring around the bar when keyboard-focused. */
			if (pane->focused) {
				ring_y = bar_y - PN_RING_GAP;
				ring_h = bar_h + 2 * PN_RING_GAP;
				bottom = pane->between.y + pane->between.height;
				if (ring_y < pane->between.y)
					ring_y = pane->between.y;
				if (ring_y + ring_h > bottom)
					ring_h = bottom - ring_y;
				if (ring_h > 0) {
					kl_canvas_round_border(style->canvas,
							       (float)(center_x - PN_BAR_WIDTH / 2 - PN_RING_GAP),
							       (float)ring_y,
							       (float)(PN_BAR_WIDTH + 2 * PN_RING_GAP),
							       (float)ring_h,
							       PN_RING_RADIUS,
							       PN_RING_THICKNESS,
							       style->theme->accent);
				}
			}
		}
	}
}

/*
 * Translates a window input event into logical units and passes it to pn_feed.
 *
 * Returns a bitmask of PN_TOOK, PN_PART, PN_WHOLE and PN_STOLE.
 */
unsigned
pn_input(
	struct pn_panes *panes,
	struct kl_ui *ui,
	const struct kl_window_event *event,
	unsigned scale)
{
	struct pn_act act;
	unsigned result;
	double factor;
	int finite;

	/* Ignores missing state or event. */
	if (panes == NULL || event == NULL)
		return 0U;

	/* Treats a zero scale as 100 percent. */
	if (scale == 0U)
		scale = KL_SCALE_BASE;
	factor = (double)KL_SCALE_BASE / (double)scale;

	/* Prepares the normalized action with arrival time and default flags. */
	memset(&act, 0, sizeof(act));
	act.time_us = event->arrival_us;
	act.gap_only = 0;

	/* Maps window events handled by the panes to pn_act and passes others through. */
	switch (event->kind) {
	case KL_WINDOW_MOTION:
		finite = pn_point_finite(event->x, event->y);
		if (!finite)
			return 0U;
		act.kind = PN_ACT_MOTION;
		act.x = event->x * factor;
		act.y = event->y * factor;
		break;
	case KL_WINDOW_BUTTON:
		finite = pn_point_finite(event->x, event->y);
		if (!finite)
			return 0U;
		act.kind = PN_ACT_BUTTON;
		if (event->code == KL_BUTTON_LEFT)
			act.main_button = 1;
		if (event->pressed != 0)
			act.pressed = 1;
		act.x = event->x * factor;
		act.y = event->y * factor;
		break;
	case KL_WINDOW_AXIS:
	case KL_WINDOW_AXIS_STOP:
		act.kind = PN_ACT_WHEEL;
		break;
	case KL_WINDOW_LEAVE:
		act.kind = PN_ACT_LEAVE;
		break;
	case KL_WINDOW_TOUCH_DOWN:
		finite = pn_point_finite(event->x, event->y);
		if (!finite)
			return 0U;
		act.kind = PN_ACT_FINGER_DOWN;
		act.finger = event->id;
		act.x = event->x * factor;
		act.y = event->y * factor;
		break;
	case KL_WINDOW_TOUCH_MOTION:
		finite = pn_point_finite(event->x, event->y);
		if (!finite)
			return 0U;
		act.kind = PN_ACT_FINGER_MOTION;
		act.finger = event->id;
		act.x = event->x * factor;
		act.y = event->y * factor;
		break;
	case KL_WINDOW_TOUCH_UP:
		act.kind = PN_ACT_FINGER_UP;
		act.finger = event->id;
		break;
	case KL_WINDOW_TOUCH_CANCEL:
		act.kind = PN_ACT_FINGER_CANCEL;
		break;
	case KL_WINDOW_KEY:
		if (event->pressed == 0 || event->code != KL_KEY_ESC)
			return 0U;
		act.kind = PN_ACT_ESCAPE;
		break;
	case KL_WINDOW_FOCUS:
		if (event->pressed != 0)
			return 0U;
		act.kind = PN_ACT_FOCUS_LOST;
		break;
	default:
		return 0U;
	}

	/* Delegates all interaction rules to pn_feed. */
	result = pn_feed(panes, ui, &act);

	/* Reports what the panes did with the event. */
	return result;
}

/*
 * Processes one normalized logical-unit input action against the panes.
 *
 * When ui is NULL, calls no kl_ui_* function, collects damage bands for
 * pn_parts, and includes PN_STOLE on the motion that steals a watched finger.
 */
unsigned
pn_feed(
	struct pn_panes *panes,
	struct kl_ui *ui,
	const struct pn_act *act)
{
	unsigned result;

	/* Ignores missing state or action. */
	if (panes == NULL || act == NULL)
		return 0U;

	/* Dispatches by normalized action kind. */
	switch (act->kind) {
	case PN_ACT_MOTION:
		result = pn_feed_motion(panes, ui, act);
		return result;
	case PN_ACT_BUTTON:
		result = pn_feed_button(panes, ui, act);
		return result;
	case PN_ACT_WHEEL:
		/* Swallows wheel and touchpad scroll events while a pane is dragged. */
		if (panes->dragging)
			return PN_TOOK;
		return 0U;
	case PN_ACT_LEAVE:
		/* Marks the pointer outside the window; hides hover bar when idle, swallows during drag. */
		panes->pointer_inside = 0;
		if (panes->dragging)
			return PN_TOOK;
		if (panes->hover_pane >= 0) {
			pn_damage_pane_band(panes, ui, panes->hover_pane);
			panes->hover_pane = -1;
			return PN_PART;
		}
		return 0U;
	case PN_ACT_FINGER_DOWN:
		result = pn_feed_finger_down(panes, ui, act);
		return result;
	case PN_ACT_FINGER_MOTION:
		result = pn_feed_finger_motion(panes, ui, act);
		return result;
	case PN_ACT_FINGER_UP:
		result = pn_feed_finger_up(panes, ui, act);
		return result;
	case PN_ACT_FINGER_CANCEL:
		result = pn_feed_finger_cancel(panes, ui);
		return result;
	case PN_ACT_ESCAPE:
		/* Cancels an active drag and restores the pre-drag width; passes Escape through when idle. */
		if (!panes->dragging)
			return 0U;
		result = pn_cancel_drag(panes, ui);
		panes->last_click_pane = -1;
		panes->last_tap_pane = -1;
		return PN_TOOK | result;
	case PN_ACT_FOCUS_LOST:
		/* Ends any active drag at its current width without taking the focus event from the app. */
		panes->buttons_held = 0U;
		if (!panes->dragging)
			return 0U;
		result = pn_commit_drag(panes, ui, panes->drag_last_x, 0, 0, 0, act->time_us, panes->drag_touch);
		return result;
	default:
		break;
	}

	/* Reports that an unknown action kind was ignored. */
	return 0U;
}

/*
 * Finishes any active drag at its current width and forgets all transient input state.
 *
 * Called while a modal dialog, overlay card or competing drag owns window
 * input so releases and finger lifts are never missed.  Never sets PN_TOOK.
 */
unsigned
pn_let_go(
	struct pn_panes *panes,
	struct kl_ui *ui)
{
	unsigned flags;

	/* Ignores missing state. */
	if (panes == NULL)
		return 0U;

	/* Ends any active drag at its current width and schedules its save. */
	flags = 0U;
	if (panes->dragging)
		flags = pn_commit_drag(panes, ui, panes->drag_last_x, 0, 0, 0, 0ULL, panes->drag_touch);

	/* Hides any hover bar that was showing. */
	if (panes->hover_pane >= 0) {
		if ((flags & PN_WHOLE) == 0U) {
			pn_damage_pane_band(panes, ui, panes->hover_pane);
			flags |= PN_PART;
		}
		panes->hover_pane = -1;
	}

	/* Clears finger watch, active finger table, held buttons, and double-click/tap memory. */
	panes->watch_active = 0;
	panes->watch_pane = -1;
	memset(panes->fingers, 0, sizeof(panes->fingers));
	panes->finger_count = 0U;
	panes->buttons_held = 0U;
	panes->last_click_pane = -1;
	panes->last_tap_pane = -1;

	/* Reports only what needs redrawing. */
	return flags;
}

/*
 * Handles keyboard resizing keys when a visible pane gap holds kl_ui focus.
 *
 * Clears focus when a hidden gap still holds it, ignores keys with Ctrl, Alt
 * or Super, and schedules settings persistence 500 ms after the last change.
 */
unsigned
pn_key(
	struct pn_panes *panes,
	struct kl_ui *ui,
	const struct kl_event *event,
	uint64_t now_us)
{
	unsigned index;
	int focused;
	int has_focus;
	int step;
	int delta;
	int upper;
	int target;

	/* Ignores missing arguments or any non-key event. */
	if (panes == NULL || ui == NULL || event == NULL)
		return 0U;
	if (event->kind != KL_EVENT_KEY)
		return 0U;

	/* Finds which pane gap, if any, currently holds keyboard focus. */
	focused = -1;
	for (index = 0U; index < panes->count; index++) {
		has_focus = kl_ui_has_focus(ui, panes->id + index, 0U);
		if (has_focus) {
			focused = (int)index;
			break;
		}
	}

	/* Passes keys through when no pane gap has focus. */
	if (focused < 0)
		return 0U;

	/* Drops focus if the focused pane is no longer visible. */
	if (!panes->panes[focused].shown) {
		kl_ui_clear_focus(ui);
		return 0U;
	}

	/* Leaves Ctrl, Alt and Super shortcuts to the application. */
	if ((event->modifiers & (KL_MOD_CTRL | KL_MOD_ALT | KL_MOD_SUPER)) != 0U)
		return 0U;

	/* Handles Escape to leave focus on the gap. */
	if (event->code == KL_KEY_ESC) {
		if (event->modifiers != 0U)
			return 0U;
		kl_ui_clear_focus(ui);
		panes->panes[focused].focused = 0;
		pn_damage_pane_band(panes, ui, focused);
		return PN_TOOK | PN_PART;
	}

	/* Handles Left and Right arrows (with optional Shift for larger steps). */
	if (event->code == KL_KEY_LEFT || event->code == KL_KEY_RIGHT) {
		step = PN_KEY_STEP;
		if ((event->modifiers & KL_MOD_SHIFT) != 0U)
			step = PN_KEY_STEP_SHIFT;
		delta = step;
		if (event->code == KL_KEY_LEFT)
			delta = -step;
		if (panes->specs[focused].side == PN_RIGHT)
			delta = -delta;

		/* Clamps the new width between minimum and the current upper bound. */
		upper = pn_upper_limit(panes, (unsigned)focused);
		target = pn_clamp_int(panes->panes[focused].now + delta,
				      panes->specs[focused].minimum,
				      upper);
		if (target == panes->panes[focused].now)
			return PN_TOOK;

		/* Applies the new width and defers saving for 500 ms. */
		panes->panes[focused].now = target;
		panes->panes[focused].chosen = target;
		panes->panes[focused].save_pending = 1;
		panes->panes[focused].save_ready = 0;
		panes->panes[focused].save_at_us = now_us + PN_KEY_SAVE_US;
		return PN_TOOK | PN_WHOLE;
	}

	/* Handles Home to jump to the pane's minimum width. */
	if (event->code == KL_KEY_HOME) {
		if (event->modifiers != 0U)
			return 0U;
		target = panes->specs[focused].minimum;
		if (target == panes->panes[focused].now)
			return PN_TOOK;
		panes->panes[focused].now = target;
		panes->panes[focused].chosen = target;
		panes->panes[focused].save_pending = 1;
		panes->panes[focused].save_ready = 0;
		panes->panes[focused].save_at_us = now_us + PN_KEY_SAVE_US;
		return PN_TOOK | PN_WHOLE;
	}

	/* Handles End to jump to the pane's current upper bound. */
	if (event->code == KL_KEY_END) {
		if (event->modifiers != 0U)
			return 0U;
		target = pn_upper_limit(panes, (unsigned)focused);
		if (target == panes->panes[focused].now)
			return PN_TOOK;
		panes->panes[focused].now = target;
		panes->panes[focused].chosen = target;
		panes->panes[focused].save_pending = 1;
		panes->panes[focused].save_ready = 0;
		panes->panes[focused].save_at_us = now_us + PN_KEY_SAVE_US;
		return PN_TOOK | PN_WHOLE;
	}

	/* Handles Enter or Space if delivered as an unclaimed key event while focused. */
	if (event->code == KL_KEY_ENTER ||
	    event->code == KL_KEY_KPENTER ||
	    event->code == KL_KEY_SPACE) {
		if (event->modifiers != 0U)
			return 0U;
		panes->panes[focused].chosen = 0;
		panes->panes[focused].save_pending = 1;
		panes->panes[focused].save_ready = 0;
		panes->panes[focused].save_at_us = now_us + PN_KEY_SAVE_US;
		return PN_TOOK | PN_WHOLE;
	}

	/* Passes all other keys back to the application. */
	return 0U;
}

/*
 * Records the duration of a completed frame to choose between live and guide dragging.
 *
 * Only whole-window frames (whole != 0) govern mode selection; two consecutive
 * slow whole frames during a live drag switch that drag into guide mode.
 */
void
pn_drawn(
	struct pn_panes *panes,
	uint64_t started_us,
	uint64_t ended_us,
	int whole)
{
	uint64_t duration_us;

	/* Ignores missing state. */
	if (panes == NULL)
		return;

	/* Computes the non-negative elapsed frame duration in microseconds. */
	duration_us = 0ULL;
	if (ended_us >= started_us)
		duration_us = ended_us - started_us;

	/* Updates the last whole-window frame duration when the whole window was drawn. */
	if (whole != 0)
		panes->last_whole_us = duration_us;

	/* Tracks frame count, longest frame, and slow-frame streak while dragging. */
	if (panes->dragging) {
		panes->drag_frames++;
		if (duration_us > panes->drag_longest_us)
			panes->drag_longest_us = duration_us;

		/* Switches a live drag to guide mode after two consecutive whole frames over 40 ms. */
		if (!panes->drag_guide && whole != 0) {
			if (duration_us > PN_SLOW_FRAME_US) {
				panes->drag_slow_streak++;
				if (panes->drag_slow_streak >= PN_SLOW_STREAK_LIMIT) {
					panes->drag_guide = 1;
					if (panes->drag_pane >= 0 && (unsigned)panes->drag_pane < panes->count)
						panes->drag_guide_width = panes->panes[panes->drag_pane].now;
				}
			} else {
				panes->drag_slow_streak = 0U;
			}
		}
	}
}

/*
 * Reports milliseconds until the next scheduled pane timer, or -1 when idle.
 */
int
pn_wait(
	const struct pn_panes *panes,
	uint64_t now_us)
{
	unsigned index;
	int best_ms;
	uint64_t remain_us;
	uint64_t remain_ms;

	/* Returns -1 without state. */
	if (panes == NULL)
		return -1;

	/* A queued redraw after Enter/Space runs immediately. */
	if (panes->redraw_pending)
		return 0;

	/* Finds the earliest pending delayed keyboard save deadline. */
	best_ms = -1;
	for (index = 0U; index < panes->count; index++) {
		if (!panes->panes[index].save_pending || panes->panes[index].save_ready)
			continue;
		if (now_us >= panes->panes[index].save_at_us)
			return 0;
		remain_us = panes->panes[index].save_at_us - now_us;
		remain_ms = (remain_us + 999ULL) / 1000ULL;
		if (remain_ms > (uint64_t)INT_MAX)
			remain_ms = (uint64_t)INT_MAX;
		if (best_ms < 0 || (int)remain_ms < best_ms)
			best_ms = (int)remain_ms;
	}

	/* Reports the nearest deadline in milliseconds, or -1 if none wait. */
	return best_ms;
}

/*
 * Advances due timers: promotes 500 ms delayed saves and flushes queued redraws.
 */
unsigned
pn_tick(
	struct pn_panes *panes,
	struct kl_ui *ui,
	uint64_t now_us)
{
	unsigned index;
	unsigned flags;

	UNUSED_PARAMETER(ui);

	/* Ignores missing state. */
	if (panes == NULL)
		return 0U;

	/* Marks delayed keyboard saves ready once their deadline has arrived. */
	flags = 0U;
	for (index = 0U; index < panes->count; index++) {
		if (!panes->panes[index].save_pending || panes->panes[index].save_ready)
			continue;
		if (now_us >= panes->panes[index].save_at_us)
			panes->panes[index].save_ready = 1;
	}

	/* Drops a finger watch that has lasted long enough for a long press. */
	if (panes->watch_active &&
	    now_us >= panes->watch_down_us &&
	    now_us - panes->watch_down_us >= PN_LONG_PRESS_US) {
		panes->watch_active = 0;
		panes->watch_pane = -1;
	}

	/* Emits and clears a queued redraw requested by Enter or Space in pn_handle. */
	if (panes->redraw_pending) {
		panes->redraw_pending = 0;
		flags |= PN_WHOLE;
	}

	/* Reports whether the window needs redrawing. */
	return flags;
}

/*
 * Takes the damage bands accumulated while kl_ui was NULL and empties the queue.
 */
unsigned
pn_parts(
	struct pn_panes *panes,
	struct kl_rect *parts,
	unsigned capacity)
{
	unsigned count;
	unsigned index;

	/* Returns zero without state. */
	if (panes == NULL)
		return 0U;

	/* Empties the queue regardless of output capacity. */
	count = panes->part_count;
	panes->part_count = 0U;
	if (count == 0U || parts == NULL || capacity == 0U)
		return 0U;

	/* Copies all rectangles when they fit, otherwise unions them into the single slot. */
	if (count <= capacity) {
		for (index = 0U; index < count; index++)
			parts[index] = panes->parts[index];
		return count;
	}

	parts[0] = panes->parts[0];
	for (index = 1U; index < count; index++)
		pn_rect_union(&parts[0], &panes->parts[index]);

	/* Succeeded: reports the merged damage rectangle. */
	return 1U;
}

/*
 * Takes the summary of the last completed drag, returning 1 when one was ready.
 */
int
pn_take_report(
	struct pn_panes *panes,
	struct pn_report *report)
{
	/* Returns zero without state, output buffer, or a pending report. */
	if (panes == NULL || report == NULL || !panes->report_ready)
		return 0;

	/* Hands out the report once and clears the pending flag. */
	*report = panes->report;
	panes->report_ready = 0;

	/* Succeeded: one completed drag report was taken. */
	return 1;
}

/*
 * Builds KL_GLASS_CARD panel descriptors from card rectangles, skipping empty ones.
 */
size_t
pn_glass(
	const struct kl_rect *cards,
	size_t count,
	float radius,
	struct kl_glass_panel *panels,
	size_t capacity)
{
	size_t out;
	size_t index;
	int32_t corner;

	/* Returns zero without input cards or output storage. */
	if (cards == NULL || panels == NULL)
		return 0U;

	/* Clamps negative radii to zero before converting to integer panel radius. */
	corner = 0;
	if (radius > 0.0f)
		corner = (int32_t)radius;

	/* Copies each non-empty card into a KL_GLASS_CARD panel while room remains. */
	out = 0U;
	for (index = 0U; index < count && out < capacity; index++) {
		if (cards[index].width <= 0 || cards[index].height <= 0)
			continue;

		memset(&panels[out], 0, sizeof(panels[out]));
		panels[out].x = cards[index].x;
		panels[out].y = cards[index].y;
		panels[out].width = cards[index].width;
		panels[out].height = cards[index].height;
		panels[out].radius = corner;
		panels[out].kind = KL_GLASS_CARD;
		out++;
	}

	/* Reports how many panels were filled. */
	return out;
}

/* Clamps an integer to [low, high]. */
static int
pn_clamp_int(
	int value,
	int low,
	int high)
{
	/* Clamps below the minimum. */
	if (value < low)
		return low;

	/* Clamps above the maximum. */
	if (value > high)
		return high;

	/* Value is already within bounds. */
	return value;
}

/* Rounds a floating-point delta to the nearest integer. */
static int
pn_round_delta(
	double value)
{
	double rounded;

	/* Clamps extreme values before converting to int. */
	if (value > (double)PN_WINDOW_MAX)
		return PN_WINDOW_MAX;
	if (value < -(double)PN_WINDOW_MAX)
		return -PN_WINDOW_MAX;

	/* Rounds half upward cleanly for both positive and negative values. */
	rounded = floor(value + 0.5);

	/* Reports the rounded integer delta. */
	return (int)rounded;
}

/* Tells whether both coordinates are finite numbers (not NaN or infinity). */
static int
pn_point_finite(
	double x,
	double y)
{
	int ok_x;
	int ok_y;

	/* Tests each coordinate independently. */
	ok_x = isfinite(x);
	if (!ok_x)
		return 0;
	ok_y = isfinite(y);
	if (!ok_y)
		return 0;

	/* Succeeded: both coordinates are finite. */
	return 1;
}

/* Computes a shown pane's unclamped-by-window desired width from chosen or normal. */
static int
pn_pane_want(
	const struct pn_panes *panes,
	unsigned index)
{
	int chosen;
	int want;

	/* Uses chosen when it lies in 1..2000; zero and out-of-range values fall back to normal. */
	chosen = panes->panes[index].chosen;
	if (chosen >= 1 && chosen <= PN_WIDTH_MAX) {
		want = chosen;
	} else {
		want = panes->panes[index].normal;
	}

	/* Clamps the desired width to the pane's minimum and maximum bounds. */
	want = pn_clamp_int(want, panes->specs[index].minimum, panes->specs[index].maximum);

	/* Reports the desired width. */
	return want;
}

/* Computes the upper width limit for dragging or End on one pane, at least its minimum. */
static int
pn_upper_limit(
	const struct pn_panes *panes,
	unsigned index)
{
	unsigned other;
	unsigned shown_count;
	int other_sum;
	int gaps;
	int main_least;
	int limit;

	/* Sums all other shown panes and counts all shown panes for gap width. */
	other_sum = 0;
	shown_count = 0U;
	for (other = 0U; other < panes->count; other++) {
		if (!panes->panes[other].shown)
			continue;
		shown_count++;
		if (other != index)
			other_sum += panes->panes[other].now;
	}

	/* Subtracts gaps, sibling panes, and main content minimum from window width. */
	gaps = (int)shown_count * panes->gap;
	main_least = pn_clamp_int(panes->main_least, 0, PN_WINDOW_MAX);
	limit = panes->width - gaps - other_sum - main_least;

	/* Clamps to the pane's maximum and raises to minimum when room is even tighter. */
	if (limit > panes->specs[index].maximum)
		limit = panes->specs[index].maximum;
	if (limit < panes->specs[index].minimum)
		limit = panes->specs[index].minimum;

	/* Reports the effective upper limit. */
	return limit;
}

/* Computes the clamped dragged width for x, enforcing the 4-unit start threshold. */
static int
pn_drag_candidate(
	const struct pn_panes *panes,
	double x,
	int *moved_out)
{
	unsigned index;
	double dx;
	double abs_dx;
	int delta;
	int upper;
	int candidate;
	int moved;

	/* Starts from the current moved state and pointer displacement. */
	index = (unsigned)panes->drag_pane;
	moved = panes->drag_moved;
	dx = x - panes->drag_start_x;

	/* Ignores tiny motions until movement reaches 4 logical units. */
	if (!moved) {
		abs_dx = fabs(dx);
		if (abs_dx < PN_DRAG_THRESHOLD) {
			if (moved_out != NULL)
				*moved_out = 0;
			return panes->drag_start_now;
		}
		moved = 1;
	}

	/* Flips direction for a right-hand pane so dragging left widens it. */
	if (panes->specs[index].side == PN_RIGHT)
		dx = -dx;
	delta = pn_round_delta(dx);

	/* Clamps the resulting width into [minimum, upper]. */
	upper = pn_upper_limit(panes, index);
	candidate = pn_clamp_int(panes->drag_start_now + delta,
				 panes->specs[index].minimum,
				 upper);

	/* Reports whether the 4-unit threshold has been crossed. */
	if (moved_out != NULL)
		*moved_out = moved;

	/* Reports the clamped dragged width. */
	return candidate;
}

/* Turns a gap rectangle into its hit rectangle (line +-4 when the gap width is zero). */
static void
pn_gap_rect(
	const struct kl_rect *between,
	struct kl_rect *rect)
{
	/* Uses between as given when it has positive width. */
	if (between->width > 0) {
		*rect = *between;
		return;
	}

	/* Gives a zero-width separator an 8-unit band centered on its line. */
	rect->x = between->x - PN_GAP_ZERO_HALF;
	rect->y = between->y;
	rect->width = 2 * PN_GAP_ZERO_HALF;
	rect->height = between->height;
}

/* Computes the integer horizontal center of a gap rectangle. */
static int
pn_between_center(
	const struct kl_rect *between)
{
	int center;

	/* Midpoint of the gap (or the line coordinate itself when width is zero). */
	center = between->x + between->width / 2;

	/* Reports the horizontal center. */
	return center;
}

/* Computes the horizontal center of the guide line for a candidate pane width. */
static int
pn_guide_center(
	const struct pn_panes *panes,
	unsigned index,
	int width)
{
	int center;
	int delta;

	/* Shifts the current gap center by the candidate width change in the pane's direction. */
	center = pn_between_center(&panes->panes[index].between);
	delta = width - panes->panes[index].now;
	if (panes->specs[index].side == PN_RIGHT) {
		center -= delta;
	} else {
		center += delta;
	}

	/* Reports the guide line's horizontal center. */
	return center;
}

/* Tells whether a point lies inside one pane's mouse hit band. */
static int
pn_in_mouse_band(
	const struct pn_panes *panes,
	unsigned index,
	double x,
	double y)
{
	const struct kl_rect *between;
	double center;
	double half;

	/* Rejects hidden panes or panes without a valid gap rectangle. */
	if (!panes->panes[index].shown || !panes->panes[index].between_valid)
		return 0;
	between = &panes->panes[index].between;
	if (between->height <= 0)
		return 0;

	/* Tests vertical span first. */
	if (y < (double)between->y || y >= (double)(between->y + between->height))
		return 0;

	/* Mouse band is (gap + 4) / 2 on each side of center, at least 5 units. */
	center = (double)between->x + (double)between->width * 0.5;
	half = ((double)between->width + 4.0) * 0.5;
	if (half < PN_MOUSE_HALF_MIN)
		half = PN_MOUSE_HALF_MIN;
	if (x < center - half || x >= center + half)
		return 0;

	/* Succeeded: the point lies in the mouse band. */
	return 1;
}

/* Tells whether a point lies inside one pane's gap (or +-4 when gap width is 0). */
static int
pn_in_gap(
	const struct pn_panes *panes,
	unsigned index,
	double x,
	double y)
{
	struct kl_rect gap;

	/* Rejects hidden panes or panes without a valid gap rectangle. */
	if (!panes->panes[index].shown || !panes->panes[index].between_valid)
		return 0;
	pn_gap_rect(&panes->panes[index].between, &gap);
	if (gap.height <= 0 || gap.width <= 0)
		return 0;

	/* Tests whether the point falls within the gap rectangle. */
	if (y < (double)gap.y || y >= (double)(gap.y + gap.height))
		return 0;
	if (x < (double)gap.x || x >= (double)(gap.x + gap.width))
		return 0;

	/* Succeeded: the point lies inside the gap. */
	return 1;
}

/* Tells whether a point lies inside one pane's 32-unit finger band. */
static int
pn_in_finger_band(
	const struct pn_panes *panes,
	unsigned index,
	double x,
	double y)
{
	const struct kl_rect *between;
	double center;
	double half;

	/* Rejects hidden panes or panes without a valid gap rectangle. */
	if (!panes->panes[index].shown || !panes->panes[index].between_valid)
		return 0;
	between = &panes->panes[index].between;
	if (between->height <= 0)
		return 0;

	/* Tests vertical span first. */
	if (y < (double)between->y || y >= (double)(between->y + between->height))
		return 0;

	/* Finger band is 32 units centered on the gap (at least the gap width itself). */
	center = (double)between->x + (double)between->width * 0.5;
	half = PN_FINGER_BAND_HALF;
	if ((double)between->width * 0.5 > half)
		half = (double)between->width * 0.5;
	if (x < center - half || x >= center + half)
		return 0;

	/* Succeeded: the point lies in the finger band. */
	return 1;
}

/* Finds the nearest pane whose mouse band contains (x, y), or -1. */
static int
pn_find_mouse_band(
	const struct pn_panes *panes,
	double x,
	double y)
{
	unsigned index;
	int best;
	double best_dist;
	double center;
	double dist;
	int inside;

	/* Checks each pane and prefers the closest gap center if bands ever meet. */
	best = -1;
	best_dist = 0.0;
	for (index = 0U; index < panes->count; index++) {
		inside = pn_in_mouse_band(panes, index, x, y);
		if (!inside)
			continue;
		center = (double)panes->panes[index].between.x + (double)panes->panes[index].between.width * 0.5;
		dist = fabs(x - center);
		if (best < 0 || dist < best_dist) {
			best = (int)index;
			best_dist = dist;
		}
	}

	/* Reports the matching pane index, or -1 if none matched. */
	return best;
}

/* Finds the nearest pane whose gap contains (x, y), or -1. */
static int
pn_find_gap(
	const struct pn_panes *panes,
	double x,
	double y)
{
	unsigned index;
	int best;
	double best_dist;
	double center;
	double dist;
	int inside;

	/* Checks each pane and prefers the closest gap center. */
	best = -1;
	best_dist = 0.0;
	for (index = 0U; index < panes->count; index++) {
		inside = pn_in_gap(panes, index, x, y);
		if (!inside)
			continue;
		center = (double)panes->panes[index].between.x + (double)panes->panes[index].between.width * 0.5;
		dist = fabs(x - center);
		if (best < 0 || dist < best_dist) {
			best = (int)index;
			best_dist = dist;
		}
	}

	/* Reports the matching pane index, or -1 if none matched. */
	return best;
}

/* Finds the nearest pane whose finger band contains (x, y), or -1. */
static int
pn_find_finger_band(
	const struct pn_panes *panes,
	double x,
	double y)
{
	unsigned index;
	int best;
	double best_dist;
	double center;
	double dist;
	int inside;

	/* Checks each pane and prefers the closest gap center. */
	best = -1;
	best_dist = 0.0;
	for (index = 0U; index < panes->count; index++) {
		inside = pn_in_finger_band(panes, index, x, y);
		if (!inside)
			continue;
		center = (double)panes->panes[index].between.x + (double)panes->panes[index].between.width * 0.5;
		dist = fabs(x - center);
		if (best < 0 || dist < best_dist) {
			best = (int)index;
			best_dist = dist;
		}
	}

	/* Reports the matching pane index, or -1 if none matched. */
	return best;
}

/* Finds a tracked finger's slot by its id, or -1 when unknown. */
static int
pn_finger_find(
	const struct pn_panes *panes,
	int32_t id)
{
	unsigned index;

	/* Scans the fixed-size active finger table. */
	for (index = 0U; index < PN_FINGERS_MAX; index++) {
		if (panes->fingers[index].used && panes->fingers[index].id == id)
			return (int)index;
	}

	/* Finger is not tracked. */
	return -1;
}

/* Adds a finger id to the active table, returning its slot or -1 when full. */
static int
pn_finger_add(
	struct pn_panes *panes,
	int32_t id)
{
	unsigned index;
	int existing;

	/* Returns the existing slot if this finger is already recorded. */
	existing = pn_finger_find(panes, id);
	if (existing >= 0)
		return existing;

	/* Places the finger in the first free slot while under the 10-finger limit. */
	for (index = 0U; index < PN_FINGERS_MAX; index++) {
		if (!panes->fingers[index].used) {
			panes->fingers[index].used = 1;
			panes->fingers[index].id = id;
			panes->finger_count++;
			return (int)index;
		}
	}

	/* Table is full; extra fingers are ignored. */
	return -1;
}

/* Removes a tracked finger id from the active table; returns 1 if removed. */
static int
pn_finger_remove(
	struct pn_panes *panes,
	int32_t id)
{
	int slot;

	/* Ignores an unknown finger id. */
	slot = pn_finger_find(panes, id);
	if (slot < 0)
		return 0;

	/* Frees the slot and decrements the active finger count. */
	panes->fingers[slot].used = 0;
	panes->fingers[slot].id = 0;
	if (panes->finger_count > 0U)
		panes->finger_count--;

	/* Succeeded: finger removed. */
	return 1;
}

/* Widens one rectangle to enclose another. */
static void
pn_rect_union(
	struct kl_rect *into,
	const struct kl_rect *rect)
{
	int right;
	int bottom;

	/* Computes the outer right and bottom edges. */
	right = into->x + into->width;
	if (rect->x + rect->width > right)
		right = rect->x + rect->width;
	bottom = into->y + into->height;
	if (rect->y + rect->height > bottom)
		bottom = rect->y + rect->height;

	/* Updates top-left corner and size to span both rectangles. */
	if (rect->x < into->x)
		into->x = rect->x;
	if (rect->y < into->y)
		into->y = rect->y;
	into->width = right - into->x;
	into->height = bottom - into->y;
}

/* Tells whether two rectangles overlap or touch along an edge. */
static int
pn_rects_overlap(
	const struct kl_rect *first,
	const struct kl_rect *second)
{
	/* Separated horizontally. */
	if (first->x + first->width < second->x || second->x + second->width < first->x)
		return 0;

	/* Separated vertically. */
	if (first->y + first->height < second->y || second->y + second->height < first->y)
		return 0;

	/* Succeeded: rectangles overlap or touch. */
	return 1;
}

/* Records a damage rectangle in kl_ui, or in panes->parts when ui is NULL. */
static void
pn_damage_rect(
	struct pn_panes *panes,
	struct kl_ui *ui,
	const struct kl_rect *rect)
{
	unsigned index;
	int overlap;

	/* Ignores empty rectangles. */
	if (rect->width <= 0 || rect->height <= 0)
		return;

	/* Hands damage straight to kl_ui when available. */
	if (ui != NULL) {
		kl_ui_damage(ui, rect);
		return;
	}

	/* Merges into an existing overlapping slot when ui is NULL. */
	for (index = 0U; index < panes->part_count; index++) {
		overlap = pn_rects_overlap(&panes->parts[index], rect);
		if (overlap) {
			pn_rect_union(&panes->parts[index], rect);
			if (panes->part_count == PN_PARTS_MAX) {
				overlap = pn_rects_overlap(&panes->parts[0], &panes->parts[1]);
				if (overlap) {
					pn_rect_union(&panes->parts[0], &panes->parts[1]);
					panes->part_count = 1U;
				}
			}
			return;
		}
	}

	/* Adds a new slot while fewer than two distinct bands are queued. */
	if (panes->part_count < PN_PARTS_MAX) {
		panes->parts[panes->part_count] = *rect;
		panes->part_count++;
		return;
	}

	/* Combines all bands into one enclosing box once more than two are queued. */
	pn_rect_union(&panes->parts[0], &panes->parts[1]);
	pn_rect_union(&panes->parts[0], rect);
	panes->part_count = 1U;
}

/* Records a +-6 vertical damage band centered at center_x over between's height. */
static void
pn_damage_band(
	struct pn_panes *panes,
	struct kl_ui *ui,
	int center_x,
	const struct kl_rect *between)
{
	struct kl_rect band;

	/* Ignores an empty height. */
	if (between->height <= 0)
		return;

	/* Builds the 12-unit wide full-height band and records it. */
	band.x = center_x - PN_DAMAGE_HALF;
	band.y = between->y;
	band.width = 2 * PN_DAMAGE_HALF;
	band.height = between->height;
	pn_damage_rect(panes, ui, &band);
}

/* Records the indicator damage band for one pane's current gap center. */
static void
pn_damage_pane_band(
	struct pn_panes *panes,
	struct kl_ui *ui,
	int pane_index)
{
	const struct kl_rect *between;
	int center_x;

	/* Ignores out-of-range indices or panes without a valid gap rectangle. */
	if (pane_index < 0 || (unsigned)pane_index >= panes->count)
		return;
	if (!panes->panes[pane_index].between_valid)
		return;

	/* Damages the +-6 band at the gap's center. */
	between = &panes->panes[pane_index].between;
	center_x = pn_between_center(between);
	pn_damage_band(panes, ui, center_x, between);
}

/* Damages the last drawn drag line band (or current guide line band when not yet drawn). */
static void
pn_damage_drag_line(
	struct pn_panes *panes,
	struct kl_ui *ui)
{
	int pane_index;
	const struct kl_rect *between;
	int center_x;

	/* Ignores an invalid drag pane index. */
	pane_index = panes->drag_pane;
	if (pane_index < 0 || (unsigned)pane_index >= panes->count)
		return;
	if (!panes->panes[pane_index].between_valid)
		return;
	between = &panes->panes[pane_index].between;

	/* Damages the exact line last painted by pn_over, if any. */
	if (panes->drawn_line_valid && panes->drawn_line_pane == pane_index)
		pn_damage_band(panes, ui, panes->drawn_line_x, between);

	/* Also damages the current guide or gap line position in case pn_over has not run yet. */
	if (panes->drag_guide) {
		center_x = pn_guide_center(panes, (unsigned)pane_index, panes->drag_guide_width);
	} else {
		center_x = pn_between_center(between);
	}
	pn_damage_band(panes, ui, center_x, between);
}

/* Snapshots the completed drag summary for pn_take_report. */
static void
pn_record_report(
	struct pn_panes *panes,
	int final_width)
{
	/* Fills all report fields from the drag state about to end. */
	panes->report.index = (unsigned)panes->drag_pane;
	panes->report.from = panes->drag_start_now;
	panes->report.to = final_width;
	if (panes->drag_guide) {
		panes->report.way = "guide";
	} else {
		panes->report.way = "live";
	}
	panes->report.frames = panes->drag_frames;
	panes->report.longest_us = panes->drag_longest_us;
	panes->report.whole_us = panes->last_whole_us;
	panes->report_ready = 1;
}

/* Begins a mouse or finger drag on pane_index, choosing live or guide mode. */
static void
pn_start_drag(
	struct pn_panes *panes,
	struct kl_ui *ui,
	int pane_index,
	int touch,
	int from_gap,
	int32_t finger,
	double start_x,
	double last_x)
{
	/* Clears any hover bar on another pane before switching to drag state. */
	if (panes->hover_pane >= 0 && panes->hover_pane != pane_index)
		pn_damage_pane_band(panes, ui, panes->hover_pane);
	panes->hover_pane = -1;

	/* Initializes drag tracking and selects guide mode when the last whole frame exceeded 40 ms. */
	panes->dragging = 1;
	panes->drag_touch = touch;
	panes->drag_from_gap = from_gap;
	panes->drag_finger = finger;
	panes->drag_pane = pane_index;
	panes->drag_start_x = start_x;
	panes->drag_last_x = last_x;
	panes->drag_start_now = panes->panes[pane_index].now;
	panes->drag_start_chosen = panes->panes[pane_index].chosen;
	panes->drag_moved = 0;
	panes->drag_guide = 0;
	if (panes->last_whole_us > PN_SLOW_FRAME_US)
		panes->drag_guide = 1;
	panes->drag_guide_width = panes->panes[pane_index].now;
	panes->drag_slow_streak = 0U;
	panes->drag_frames = 0U;
	panes->drag_longest_us = 0U;
	panes->drawn_line_valid = 0;

	/* Tells kl_ui the pointer left so no list row stays lit while dragging. */
	if (ui != NULL)
		(void)kl_ui_pointer_leave(ui);
}

/* Finishes an active drag at its current width, optionally checking double click/tap. */
static unsigned
pn_commit_drag(
	struct pn_panes *panes,
	struct kl_ui *ui,
	double release_x,
	int use_release_x,
	int notify_ui,
	int check_double,
	uint64_t time_us,
	int is_touch)
{
	int pane_index;
	int was_guide;
	int old_now;
	int final_width;
	int moved;
	int in_target;
	int is_double;
	double x;

	/* Captures the active drag parameters before clearing drag state. */
	pane_index = panes->drag_pane;
	was_guide = panes->drag_guide;
	old_now = panes->panes[pane_index].now;
	x = panes->drag_last_x;
	if (use_release_x)
		x = release_x;

	/* Evaluates the final width from the drag state or guide position. */
	moved = panes->drag_moved;
	if (was_guide) {
		final_width = panes->drag_guide_width;
	} else {
		final_width = pn_drag_candidate(panes, x, &moved);
	}

	/* Checks for double-click (mouse) or double-tap (gap touch) when no drag occurred. */
	is_double = 0;
	if (check_double && !moved) {
		if (is_touch) {
			in_target = panes->drag_from_gap;
			if (in_target &&
			    panes->last_tap_pane == pane_index &&
			    time_us >= panes->last_tap_us &&
			    time_us - panes->last_tap_us <= PN_DOUBLE_US)
				is_double = 1;
		} else {
			in_target = 0;
			if (panes->pointer_inside)
				in_target = pn_in_mouse_band(panes, (unsigned)pane_index, panes->pointer_x, panes->pointer_y);
			if (in_target &&
			    panes->last_click_pane == pane_index &&
			    time_us >= panes->last_click_us &&
			    time_us - panes->last_click_us <= PN_DOUBLE_US)
				is_double = 1;
		}
	}

	/* Double click or double tap resets the pane width to its default. */
	if (is_double) {
		panes->panes[pane_index].chosen = 0;
		panes->panes[pane_index].save_pending = 1;
		panes->panes[pane_index].save_ready = 1;
		if (is_touch) {
			panes->last_tap_pane = -1;
		} else {
			panes->last_click_pane = -1;
		}
		panes->dragging = 0;
		panes->drag_pane = -1;
		panes->drawn_line_valid = 0;
		if (notify_ui && panes->pointer_inside) {
			panes->hover_pane = pn_find_mouse_band(panes, panes->pointer_x, panes->pointer_y);
			if (ui != NULL)
				(void)kl_ui_pointer_motion(ui, panes->pointer_x, panes->pointer_y);
		} else if (!is_touch) {
			panes->hover_pane = -1;
		}
		return PN_WHOLE;
	}

	/* A press or gap tap without dragging ends by erasing the line and recording double-click eligibility. */
	if (!moved) {
		if (check_double) {
			if (is_touch) {
				if (panes->drag_from_gap) {
					panes->last_tap_pane = pane_index;
					panes->last_tap_us = time_us;
				} else {
					panes->last_tap_pane = -1;
				}
			} else {
				in_target = 0;
				if (panes->pointer_inside)
					in_target = pn_in_mouse_band(panes, (unsigned)pane_index, panes->pointer_x, panes->pointer_y);
				if (in_target) {
					panes->last_click_pane = pane_index;
					panes->last_click_us = time_us;
				} else {
					panes->last_click_pane = -1;
				}
			}
		}

		/* Erases the drag line and updates pointer hover if the pointer is still inside. */
		pn_damage_drag_line(panes, ui);
		panes->dragging = 0;
		panes->drag_pane = -1;
		panes->drawn_line_valid = 0;
		if (notify_ui && panes->pointer_inside) {
			panes->hover_pane = pn_find_mouse_band(panes, panes->pointer_x, panes->pointer_y);
			if (panes->hover_pane >= 0)
				pn_damage_pane_band(panes, ui, panes->hover_pane);
			if (ui != NULL)
				(void)kl_ui_pointer_motion(ui, panes->pointer_x, panes->pointer_y);
		} else if (!is_touch) {
			panes->hover_pane = -1;
		}
		return PN_PART;
	}

	/* Commits the dragged width, schedules immediate saving, and records the drag report. */
	if (is_touch) {
		panes->last_tap_pane = -1;
	} else {
		panes->last_click_pane = -1;
	}
	panes->panes[pane_index].now = final_width;
	panes->panes[pane_index].chosen = final_width;
	panes->panes[pane_index].save_pending = 1;
	panes->panes[pane_index].save_ready = 1;
	pn_record_report(panes, final_width);

	/* Ends drag mode and restores pointer hover if the mouse stayed inside the window. */
	if (!was_guide && final_width == old_now)
		pn_damage_drag_line(panes, ui);
	panes->dragging = 0;
	panes->drag_pane = -1;
	panes->drawn_line_valid = 0;
	if (notify_ui && panes->pointer_inside) {
		panes->hover_pane = pn_find_mouse_band(panes, panes->pointer_x, panes->pointer_y);
		if (!was_guide && final_width == old_now && panes->hover_pane >= 0)
			pn_damage_pane_band(panes, ui, panes->hover_pane);
		if (ui != NULL)
			(void)kl_ui_pointer_motion(ui, panes->pointer_x, panes->pointer_y);
	} else if (!is_touch) {
		panes->hover_pane = -1;
	}

	/* Guide drags and any width change require a full redraw; otherwise only the line band changes. */
	if (was_guide || final_width != old_now)
		return PN_WHOLE;

	/* Reports that only the drag line band needs redrawing. */
	return PN_PART;
}

/* Cancels an active drag, restoring chosen and now to their pre-drag values without saving. */
static unsigned
pn_cancel_drag(
	struct pn_panes *panes,
	struct kl_ui *ui)
{
	int pane_index;
	int changed_layout;

	/* Restores pre-drag widths without touching save flags. */
	pane_index = panes->drag_pane;
	changed_layout = 0;
	if (panes->panes[pane_index].now != panes->drag_start_now)
		changed_layout = 1;
	panes->panes[pane_index].chosen = panes->drag_start_chosen;
	panes->panes[pane_index].now = panes->drag_start_now;

	/* Damages only the line band when the layout itself did not move (guide or <4 move). */
	if (!changed_layout)
		pn_damage_drag_line(panes, ui);

	/* Clears active drag state. */
	panes->dragging = 0;
	panes->drag_pane = -1;
	panes->drawn_line_valid = 0;

	/* Requests a full redraw if live dragging had already changed pane widths. */
	if (changed_layout)
		return PN_WHOLE;

	/* Reports that only the line band needs redrawing. */
	return PN_PART;
}

/* Handles PN_ACT_MOTION for active drags and idle hover bars. */
static unsigned
pn_feed_motion(
	struct pn_panes *panes,
	struct kl_ui *ui,
	const struct pn_act *act)
{
	int finite;
	int candidate;
	int moved;
	int new_hover;
	int pane_index;
	int new_center;
	const struct kl_rect *between;

	/* Ignores non-finite coordinates. */
	finite = pn_point_finite(act->x, act->y);
	if (!finite)
		return 0U;

	/* Remembers that the pointer is inside the window at this point. */
	panes->pointer_inside = 1;
	panes->pointer_x = act->x;
	panes->pointer_y = act->y;

	/* Swallows stray pointer motion during a touch drag without moving the touch drag. */
	if (panes->dragging && panes->drag_touch)
		return PN_TOOK;

	/* Updates an active mouse drag in live or guide mode. */
	if (panes->dragging) {
		pane_index = panes->drag_pane;
		panes->drag_last_x = act->x;
		moved = panes->drag_moved;
		candidate = pn_drag_candidate(panes, act->x, &moved);
		panes->drag_moved = moved;

		/* Live drag waits for pn_layout to apply the new width and requests a whole frame only on change. */
		if (!panes->drag_guide) {
			if (candidate == panes->panes[pane_index].now)
				return PN_TOOK;
			return PN_TOOK | PN_WHOLE;
		}

		/* Guide drag moves only the indicator line and damages the previously drawn and new bands. */
		if (candidate == panes->drag_guide_width)
			return PN_TOOK;
		panes->drag_guide_width = candidate;
		if (panes->panes[pane_index].between_valid) {
			between = &panes->panes[pane_index].between;
			if (panes->drawn_line_valid && panes->drawn_line_pane == pane_index)
				pn_damage_band(panes, ui, panes->drawn_line_x, between);
			new_center = pn_guide_center(panes, (unsigned)pane_index, candidate);
			pn_damage_band(panes, ui, new_center, between);
		}
		return PN_TOOK | PN_PART;
	}

	/* When idle, shows the hover bar only while no mouse button is held outside the bands. */
	new_hover = -1;
	if (panes->buttons_held == 0U)
		new_hover = pn_find_mouse_band(panes, act->x, act->y);

	/* Damages affected bands only when the hovered pane changes. */
	if (new_hover != panes->hover_pane) {
		if (panes->hover_pane >= 0)
			pn_damage_pane_band(panes, ui, panes->hover_pane);
		if (new_hover >= 0)
			pn_damage_pane_band(panes, ui, new_hover);
		panes->hover_pane = new_hover;
		return PN_PART;
	}

	/* Reports that the hover state did not change. */
	return 0U;
}

/* Handles PN_ACT_BUTTON for starting, ending, swallowing, and tracking outside holds. */
static unsigned
pn_feed_button(
	struct pn_panes *panes,
	struct kl_ui *ui,
	const struct pn_act *act)
{
	int finite;
	int pane_index;
	int new_hover;
	unsigned end_flags;
	unsigned flags;

	/* Ignores non-finite coordinates. */
	finite = pn_point_finite(act->x, act->y);
	if (!finite)
		return 0U;

	/* Swallows mouse button events while a touch drag is active. */
	if (panes->dragging && panes->drag_touch)
		return PN_TOOK;

	/* Updates stored coordinates; keeps pointer_inside unchanged on a release that may follow LEAVE. */
	panes->pointer_x = act->x;
	panes->pointer_y = act->y;
	if (act->pressed)
		panes->pointer_inside = 1;

	/* Handles events arriving during an active mouse drag. */
	end_flags = 0U;
	if (panes->dragging) {
		/* Non-primary buttons are swallowed during a drag. */
		if (!act->main_button)
			return PN_TOOK;

		/* Primary release finishes the drag (or resets on double-click). */
		if (!act->pressed) {
			flags = pn_commit_drag(panes, ui, act->x, panes->pointer_inside, 1, 1, act->time_us, 0);
			return PN_TOOK | flags;
		}

		/* Primary press during a drag means a release was missed: finish at current width, then handle press. */
		end_flags = pn_commit_drag(panes, ui, panes->drag_last_x, 0, 0, 0, act->time_us, 0);
		panes->last_click_pane = -1;
	}

	/* Primary press inside a mouse band grabs that pane and draws its drag line. */
	if (act->main_button && act->pressed) {
		pane_index = pn_find_mouse_band(panes, act->x, act->y);
		if (pane_index >= 0) {
			panes->buttons_held = 0U;
			pn_start_drag(panes, ui, pane_index, 0, 0, 0, act->x, act->x);
			pn_damage_pane_band(panes, ui, pane_index);
			return PN_TOOK | PN_PART | end_flags;
		}

		/* Primary press outside any band increments buttons_held and hides any hover bar. */
		panes->buttons_held++;
		if (panes->hover_pane >= 0) {
			pn_damage_pane_band(panes, ui, panes->hover_pane);
			panes->hover_pane = -1;
			end_flags |= PN_PART;
		}
		return end_flags;
	}

	/* Non-primary press while idle tracks buttons_held so crossing a band stays quiet. */
	if (act->pressed) {
		panes->buttons_held++;
		if (panes->hover_pane >= 0) {
			pn_damage_pane_band(panes, ui, panes->hover_pane);
			panes->hover_pane = -1;
			return PN_PART;
		}
		return 0U;
	}

	/* Button release while idle decrements buttons_held and refreshes hover when all are released. */
	if (panes->buttons_held > 0U)
		panes->buttons_held--;
	if (panes->buttons_held == 0U && panes->pointer_inside) {
		new_hover = pn_find_mouse_band(panes, act->x, act->y);
		if (new_hover != panes->hover_pane) {
			if (panes->hover_pane >= 0)
				pn_damage_pane_band(panes, ui, panes->hover_pane);
			if (new_hover >= 0)
				pn_damage_pane_band(panes, ui, new_hover);
			panes->hover_pane = new_hover;
			return PN_PART;
		}
	}

	/* Reports that the button event belongs to the application. */
	return 0U;
}

/* Handles PN_ACT_FINGER_DOWN: immediate grab in gap, watch in outer 32-unit band, or pass through. */
static unsigned
pn_feed_finger_down(
	struct pn_panes *panes,
	struct kl_ui *ui,
	const struct pn_act *act)
{
	unsigned prev_fingers;
	int finite;
	int existing;
	int slot;
	int gap_pane;
	int band_pane;

	/* Ignores non-finite coordinates. */
	finite = pn_point_finite(act->x, act->y);
	if (!finite)
		return 0U;

	/* Ignores a duplicate down for an already tracked finger id. */
	existing = pn_finger_find(panes, act->finger);
	if (existing >= 0)
		return 0U;

	/* Tracks the finger up to the 10-finger limit; overflow fingers are not watched. */
	prev_fingers = panes->finger_count;
	slot = pn_finger_add(panes, act->finger);
	if (slot < 0)
		return 0U;

	/* A second finger cancels any active watch so multi-touch stays with the application. */
	if (panes->watch_active) {
		panes->watch_active = 0;
		panes->watch_pane = -1;
	}

	/* Does not start a new grab or watch while dragging or while another finger is already down. */
	if (panes->dragging) {
		if (!panes->drag_touch)
			return PN_TOOK;
		return 0U;
	}
	if (prev_fingers > 0U)
		return 0U;

	/* A finger landing directly inside a gap grabs immediately from down. */
	gap_pane = pn_find_gap(panes, act->x, act->y);
	if (gap_pane >= 0) {
		pn_start_drag(panes, ui, gap_pane, 1, 1, act->finger, act->x, act->x);
		pn_damage_pane_band(panes, ui, gap_pane);
		return PN_TOOK | PN_PART;
	}

	/* Does not watch outside the gap when the caller asked for gap-only handling. */
	if (act->gap_only != 0)
		return 0U;

	/* Watches a single finger landing in the outer part of the 32-unit finger band. */
	band_pane = pn_find_finger_band(panes, act->x, act->y);
	if (band_pane >= 0) {
		panes->watch_active = 1;
		panes->watch_finger = act->finger;
		panes->watch_pane = band_pane;
		panes->watch_down_x = act->x;
		panes->watch_down_y = act->y;
		panes->watch_down_us = act->time_us;
	}

	/* Passes watched and outside touches through to the application. */
	return 0U;
}

/* Handles PN_ACT_FINGER_MOTION for active touch drags and watched fingers. */
static unsigned
pn_feed_finger_motion(
	struct pn_panes *panes,
	struct kl_ui *ui,
	const struct pn_act *act)
{
	int finite;
	int slot;
	int pane_index;
	int candidate;
	int moved;
	int new_center;
	double dx;
	double dy;
	double abs_dx;
	double abs_dy;
	double dist;
	unsigned flags;
	const struct kl_rect *between;

	/* Ignores non-finite coordinates or unknown finger ids. */
	finite = pn_point_finite(act->x, act->y);
	if (!finite)
		return 0U;
	slot = pn_finger_find(panes, act->finger);
	if (slot < 0)
		return 0U;

	/* Updates the active touch drag when this motion belongs to the dragging finger. */
	if (panes->dragging && panes->drag_touch && act->finger == panes->drag_finger) {
		pane_index = panes->drag_pane;
		panes->drag_last_x = act->x;
		moved = panes->drag_moved;
		candidate = pn_drag_candidate(panes, act->x, &moved);
		panes->drag_moved = moved;

		/* Live drag requests a whole frame only when the clamped width changes. */
		if (!panes->drag_guide) {
			if (candidate == panes->panes[pane_index].now)
				return PN_TOOK;
			return PN_TOOK | PN_WHOLE;
		}

		/* Guide drag damages the last drawn line and the new line band. */
		if (candidate == panes->drag_guide_width)
			return PN_TOOK;
		panes->drag_guide_width = candidate;
		if (panes->panes[pane_index].between_valid) {
			between = &panes->panes[pane_index].between;
			if (panes->drawn_line_valid && panes->drawn_line_pane == pane_index)
				pn_damage_band(panes, ui, panes->drawn_line_x, between);
			new_center = pn_guide_center(panes, (unsigned)pane_index, candidate);
			pn_damage_band(panes, ui, new_center, between);
		}
		return PN_TOOK | PN_PART;
	}

	/* Evaluates a watched finger once it moves 6 units, or abandons it after 500 ms. */
	if (panes->watch_active && act->finger == panes->watch_finger) {
		/* Leaves the finger to kl_ui's long press once 500 ms have passed since down. */
		if (act->time_us >= panes->watch_down_us &&
		    act->time_us - panes->watch_down_us >= PN_LONG_PRESS_US) {
			panes->watch_active = 0;
			panes->watch_pane = -1;
			return 0U;
		}

		/* Abandons watching if the target pane disappeared. */
		pane_index = panes->watch_pane;
		if (pane_index < 0 ||
		    (unsigned)pane_index >= panes->count ||
		    !panes->panes[pane_index].shown ||
		    !panes->panes[pane_index].between_valid) {
			panes->watch_active = 0;
			panes->watch_pane = -1;
			return 0U;
		}

		/* Waits until total displacement reaches 6 units (before kl_ui's 8-unit drag slop). */
		dx = act->x - panes->watch_down_x;
		dy = act->y - panes->watch_down_y;
		dist = hypot(dx, dy);
		if (dist < PN_WATCH_THRESHOLD)
			return 0U;

		/* Stops watching; steals only when the stroke is mostly horizontal (|dx| >= 2|dy|). */
		panes->watch_active = 0;
		panes->watch_pane = -1;
		abs_dx = fabs(dx);
		abs_dy = fabs(dy);
		if (abs_dx < 2.0 * abs_dy)
			return 0U;

		/* Cancels kl_ui's pending touch and begins a touch drag from the initial down point. */
		if (ui != NULL)
			(void)kl_ui_touch_cancel(ui, act->time_us);
		pn_start_drag(panes, ui, pane_index, 1, 0, act->finger, panes->watch_down_x, act->x);

		/* Applies the stealing motion immediately and sets PN_STOLE when ui is NULL. */
		moved = panes->drag_moved;
		candidate = pn_drag_candidate(panes, act->x, &moved);
		panes->drag_moved = moved;
		flags = PN_TOOK;
		if (ui == NULL)
			flags |= PN_STOLE;
		if (!panes->drag_guide) {
			if (candidate != panes->panes[pane_index].now) {
				flags |= PN_WHOLE;
			} else {
				pn_damage_pane_band(panes, ui, pane_index);
				flags |= PN_PART;
			}
		} else {
			panes->drag_guide_width = candidate;
			between = &panes->panes[pane_index].between;
			new_center = pn_guide_center(panes, (unsigned)pane_index, candidate);
			pn_damage_band(panes, ui, new_center, between);
			flags |= PN_PART;
		}
		return flags;
	}

	/* Swallows finger motion during a mouse drag, otherwise passes other fingers through. */
	if (panes->dragging && !panes->drag_touch)
		return PN_TOOK;
	return 0U;
}

/* Handles PN_ACT_FINGER_UP for active touch drags and watched fingers. */
static unsigned
pn_feed_finger_up(
	struct pn_panes *panes,
	struct kl_ui *ui,
	const struct pn_act *act)
{
	int removed;
	unsigned flags;

	/* Ignores unknown finger ids. */
	removed = pn_finger_remove(panes, act->finger);
	if (!removed)
		return 0U;

	/* A watched finger lifting before moving 6 units is a tap for the application. */
	if (panes->watch_active && act->finger == panes->watch_finger) {
		panes->watch_active = 0;
		panes->watch_pane = -1;
		return 0U;
	}

	/* Finishes the active touch drag (or resets on double-tap inside the gap). */
	if (panes->dragging && panes->drag_touch && act->finger == panes->drag_finger) {
		flags = pn_commit_drag(panes, ui, panes->drag_last_x, 0, 0, 1, act->time_us, 1);
		return PN_TOOK | flags;
	}

	/* Swallows finger lift during a mouse drag, otherwise passes other fingers through. */
	if (panes->dragging && !panes->drag_touch)
		return PN_TOOK;
	return 0U;
}

/* Handles PN_ACT_FINGER_CANCEL: cancels touch drag, forgets all fingers, never sets PN_TOOK. */
static unsigned
pn_feed_finger_cancel(
	struct pn_panes *panes,
	struct kl_ui *ui)
{
	unsigned flags;

	/* Forgets all active fingers, any watch, and double-tap memory. */
	memset(panes->fingers, 0, sizeof(panes->fingers));
	panes->finger_count = 0U;
	panes->watch_active = 0;
	panes->watch_pane = -1;
	panes->last_tap_pane = -1;

	/* Cancels an active touch drag without setting PN_TOOK so the app also cancels kl_ui. */
	if (panes->dragging && panes->drag_touch) {
		flags = pn_cancel_drag(panes, ui);
		return flags;
	}

	/* Reports nothing to redraw when no touch drag was active. */
	return 0U;
}
