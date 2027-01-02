/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The ways into the system indicator's popup beside the pointer's button
 * (status-panel.c): the wheel, a touch pad's fingers and the keys, with the
 * panes' scroll, the turning of the pages and the keyboard's focus they move.
 *
 * The wheel and a touch pad scroll the pane under the pointer, and the pad's
 * sideways way turns one page a gesture.  While it is open the popup has
 * every key: Esc leaves what the page has open, then a page under a top one,
 * then the popup; the arrows, Tab and PageUp and PageDown move the pages and
 * the keyboard's focus, whose ring shows only once a key is used, and Enter
 * and Space press what it is on.
 */

#include "status-frame.h"

#include <string.h>

/* Marks an argument that the popup has no use for. */
#define UNUSED_PARAMETER(name)		((void)(name))

/* The evdev codes of the keys the popup takes a meaning from. */
#define STATUS_KEY_ESC			1U
#define STATUS_KEY_TAB			15U
#define STATUS_KEY_ENTER		28U
#define STATUS_KEY_N			49U
#define STATUS_KEY_SPACE		57U
#define STATUS_KEY_KP_ENTER		96U
#define STATUS_KEY_UP			103U
#define STATUS_KEY_PAGE_UP		104U
#define STATUS_KEY_LEFT			105U
#define STATUS_KEY_RIGHT		106U
#define STATUS_KEY_DOWN			108U
#define STATUS_KEY_PAGE_DOWN		109U

/* The modifier bits of Shift and Super, and the axis source of a touch pad's fingers. */
#define STATUS_MODIFIER_SHIFT		0x01U
#define STATUS_MODIFIER_SUPER		0x40U
#define STATUS_AXIS_FINGER		1U

/* How far a notch of the wheel scrolls (two rows), and how far a key or a notch turns a slider. */
#define STATUS_WHEEL_SCROLL		72
#define STATUS_SLIDER_STEP		5

static void status_turn(struct kwl_server *server, const struct kwl_status_place *place, const struct kwl_status_item *item, int32_t steps);
static int status_focus_at(unsigned number, struct kwl_status_place *place, struct kwl_status_item *item);
static void status_focus_move(struct kwl_server *server, unsigned back);
static void status_key(struct kwl_server *server, uint32_t key);
static void status_key_sideways(struct kwl_server *server, unsigned back);
static void status_key_page(struct kwl_server *server, unsigned back);
static void status_key_press(struct kwl_server *server, uint32_t key);

/*
 * Handles a key while the popup is open: the page's own keys first, then the
 * popup's; every other key is the popup's too, so that none reaches a
 * program.  Returns 1 when the key was the popup's.
 */
int
kwl_status_panel_key(
	struct kwl_server *server,
	uint32_t key,
	uint32_t state)
{
	const struct kwl_status_page_ops *ops;
	int taken;
	int has;

	/* A closed popup takes no key. */
	if (!kwl_status_panel_view.open)
		return 0;

	/* The page's own keys come first, their presses and releases. */
	ops = kwl_status_panel_page_ops(server, kwl_status_panel_view.page);
	if (ops->key != NULL) {
		taken = ops->key(server, key, state);
		if (taken)
			return 1;
	}

	/* Super+N, while the popup has no page of notifications, closes it and goes on to the log's. */
	if (key == STATUS_KEY_N && (server->modifiers & STATUS_MODIFIER_SUPER) != 0U) {
		has = kwl_status_panel_has(KWL_STATUS_NOTIFICATIONS);
		if (!has) {
			if (state != 0U)
				kwl_status_close(server, "key");
			return 0;
		}
	}

	/* A press (a repeat too) does the key's work. */
	if (state != 0U)
		status_key(server, key);

	/* Succeeded: the key was the popup's. */
	return 1;
}

/*
 * Takes the wheel or a touch pad's fingers while the popup is open and the
 * pointer is on its output, whether over it or not: fingers mostly sideways
 * turn a page, a wheel over a place that takes it or over the head's slider
 * turns it, and otherwise the pane under the pointer scrolls.  Returns 1 when
 * the popup took it.
 */
int
kwl_status_panel_axis(
	struct kwl_server *server,
	int32_t vertical,
	int32_t horizontal,
	int32_t vertical_fixed,
	int32_t horizontal_fixed,
	uint32_t source)
{
	struct kwl_status_place place;
	struct kwl_status_item item;
	uint64_t now;
	int32_t across;
	int32_t down;
	int32_t units;
	unsigned pane;
	int found;
	int step;

	UNUSED_PARAMETER(horizontal);

	/* Only an open popup, with the pointer on its output. */
	if (!kwl_status_panel_view.open)
		return 0;
	if (server->pointer_output != kwl_status_panel_view.output)
		return 0;

	/* The places as they are now, but not under a held press. */
	if (!kwl_status_panel_view.press.active)
		kwl_status_layout(server);

	/* The pane under the pointer, else the first. */
	kwl_status_pane_on(server->pointer_x, server->pointer_y, &pane);

	/* A wheel: a notch turns what takes it, else scrolls. */
	if (source != STATUS_AXIS_FINGER) {
		if (vertical == 0)
			return 1;
		found = kwl_status_place_at(server->pointer_x, server->pointer_y, &place, &item);
		if (found && (place.kind == KWL_STATUS_PLACE_HEAD_SLIDER || (item.flags & KWL_STATUS_ITEM_WHEEL) != 0U)) {
			status_turn(server, &place, &item, -vertical);
			return 1;
		}
		kwl_status_scroll_to(server, pane, kwl_status_panel_view.scroll[pane] + vertical * STATUS_WHEEL_SCROLL);
		return 1;
	}

	/* Fingers: the way that moved more counts. */
	across = horizontal_fixed;
	if (across < 0)
		across = -across;
	down = vertical_fixed;
	if (down < 0)
		down = -down;
	if (across > down) {
		now = kwl_milliseconds();
		step = kwl_status_pad_step(&kwl_status_panel_view.pad, horizontal_fixed, now);
		if (step == 0)
			return 1;
		kwl_status_go_step(server, step, "pad");

		/* The gesture that turned a page turns no other, on the new page too. */
		kwl_status_panel_view.pad.spent = 1U;
		kwl_status_panel_view.pad.last_ms = now;
		return 1;
	}

	/* Down or up by the distance, the parts of a unit kept for the next move. */
	kwl_status_panel_view.rest[pane] += vertical_fixed;
	units = kwl_status_panel_view.rest[pane] / 256;
	kwl_status_panel_view.rest[pane] -= units * 256;
	kwl_status_scroll_to(server, pane, kwl_status_panel_view.scroll[pane] + units);

	/* Succeeded: the move was the popup's. */
	return 1;
}

/*
 * Scrolls a pane so that the part of its contents from y, height long, is
 * seen.
 */
void
kwl_status_panel_reveal(
	struct kwl_server *server,
	unsigned pane,
	int32_t y,
	int32_t height)
{
	struct kwl_status_area area;
	int32_t seen;
	int32_t value;

	/* Only a pane the open popup has. */
	if (!kwl_status_panel_view.open)
		return;
	if (pane >= kwl_status_panel_view.frame.pane_count)
		return;
	kwl_status_area_of(&kwl_status_panel_view.frame, kwl_status_panel_view.scroll, pane, &area);
	seen = area.height;

	/* Stacked panes scroll as one, by the first's scroll, in the view's height. */
	if (kwl_status_panel_view.frame.stacked) {
		y += kwl_status_panel_view.frame.panes[pane].y - kwl_status_panel_view.frame.view.y;
		height += 2 * (int32_t)kwl_status_panel_view.frame.inset;
		seen = kwl_status_panel_view.frame.view.height;
		pane = 0U;
	}

	/* The nearest scroll that shows it. */
	value = kwl_status_scroll_reveal(kwl_status_panel_view.scroll[pane], kwl_status_panel_view.frame.limits[pane], seen, y, height);
	kwl_status_scroll_to(server, pane, value);
}

/*
 * Scrolls a pane to a value kept within it, drawing the popup again when it
 * moved.
 */
void
kwl_status_scroll_to(
	struct kwl_server *server,
	unsigned pane,
	int32_t value)
{
	/* Within what there is. */
	value = kwl_status_scroll_clamp(value, kwl_status_panel_view.frame.limits[pane]);
	if (value == kwl_status_panel_view.scroll[pane])
		return;

	/* Moved. */
	kwl_status_panel_view.scroll[pane] = value;
	kwl_status_panel_damage(server);
}

/*
 * Turns the page by a step: a top page to the one beside it, none past the
 * ends; a page under them only back, to where it came from.
 */
void
kwl_status_go_step(
	struct kwl_server *server,
	int step,
	const char *via)
{
	int target;

	/* A lower page goes back, when it was reached from a top one. */
	if (kwl_status_panel_view.page >= KWL_STATUS_TOP_PAGES) {
		if (step < 0 && kwl_status_panel_view.from < KWL_STATUS_TOP_PAGES)
			kwl_status_move(server, kwl_status_panel_view.from, via);
		return;
	}

	/* The top page beside, if there is one. */
	target = (int)kwl_status_panel_view.page + step;
	if (target < 0 || target >= (int)KWL_STATUS_TOP_PAGES)
		return;
	kwl_status_move(server, (enum kwl_status_page)target, via);
}

/*
 * Turns a slider or what takes the wheel by steps (up above 0): the head's
 * slider by 5 a step, a pane's place as its page does.
 */
static void
status_turn(
	struct kwl_server *server,
	const struct kwl_status_place *place,
	const struct kwl_status_item *item,
	int32_t steps)
{
	const struct kwl_status_page_ops *ops;
	struct kwl_status_head head;
	int32_t value;
	int usable;

	/* The page shown. */
	ops = kwl_status_panel_page_ops(server, kwl_status_panel_view.page);

	/* A pane's place is the page's. */
	if (place->kind != KWL_STATUS_PLACE_HEAD_SLIDER) {
		if (ops->wheel != NULL)
			ops->wheel(server, item, steps);
		kwl_status_panel_damage(server);
		return;
	}

	/* The head's slider from where it is now, only while it can be used. */
	usable = kwl_status_place_usable(server, place);
	if (!usable || ops->head == NULL || ops->head_slide == NULL)
		return;
	memset(&head, 0, sizeof(head));
	ops->head(server, &head);
	value = (int32_t)head.value + steps * STATUS_SLIDER_STEP;
	if (value < 0)
		value = 0;
	else if (value > 100)
		value = 100;
	ops->head_slide(server, (unsigned)value, 1U);
	kwl_status_panel_damage(server);
}

/*
 * Gives the place of the keyboard's order with a number (from 1): the panes'
 * places first, then the battery and the titles of a top page or the head's
 * control of a lower one, then Settings and back.  Returns 0 past the last.
 */
static int
status_focus_at(
	unsigned number,
	struct kwl_status_place *place,
	struct kwl_status_item *item)
{
	static const enum kwl_status_place_kind kinds[] = {
		KWL_STATUS_PLACE_BATTERY,
		KWL_STATUS_PLACE_TAB,
		KWL_STATUS_PLACE_HEAD,
		KWL_STATUS_PLACE_HEAD_SLIDER,
		KWL_STATUS_PLACE_SETTINGS,
		KWL_STATUS_PLACE_BACK
	};
	const struct kwl_status_list *list;
	struct kwl_status_area area;
	struct kwl_status_rect rect;
	unsigned index;
	unsigned kind;
	unsigned pane;

	/* A head's or a foot's place has no item. */
	memset(item, 0, sizeof(*item));

	/* The panes' places, in their lists' order. */
	for (pane = 0U; pane < kwl_status_panel_view.frame.pane_count; pane++) {
		list = &kwl_status_panel_view.lists[pane];
		if (number > list->count) {
			number -= list->count;
			continue;
		}
		*item = list->items[number - 1U];
		kwl_status_area_of(&kwl_status_panel_view.frame, kwl_status_panel_view.scroll, pane, &area);
		kwl_status_item_place(&area, item, &rect);
		kwl_status_fill_place(place, pane, item, &rect);
		return 1;
	}

	/* The head's or the foot's, kind by kind. */
	for (kind = 0U; kind < sizeof(kinds) / sizeof(kinds[0]); kind++) {
		for (index = 0U; index < kwl_status_panel_view.place_count; index++) {
			if (kwl_status_panel_view.places[index].kind != kinds[kind])
				continue;
			number--;
			if (number == 0U) {
				*place = kwl_status_panel_view.places[index];
				return 1;
			}
		}
	}

	/* Past the last. */
	return 0;
}

/*
 * Gives the number of the place in focus in the keyboard's order, or 0
 * without one.
 */
unsigned
kwl_status_focus_number(
	void)
{
	struct kwl_status_place place;
	struct kwl_status_item item;
	unsigned number;
	int found;
	int same;

	/* Without a focus there is no number. */
	if (!kwl_status_panel_view.focused)
		return 0U;

	/* The place that is the same one, wherever it is now. */
	for (number = 1U; ; number++) {
		found = status_focus_at(number, &place, &item);
		if (!found)
			return 0U;
		same = kwl_status_same_place(&kwl_status_panel_view.focus, &place);
		if (same)
			return number;
	}
}

/* Moves the keyboard's focus a place on or back, round at the ends, scrolling a pane's place into view. */
static void
status_focus_move(
	struct kwl_server *server,
	unsigned back)
{
	struct kwl_status_place place;
	struct kwl_status_item item;
	unsigned count;
	unsigned current;
	unsigned next;
	unsigned pane;

	/* How many places there are, and the one next to the focus. */
	count = kwl_status_panel_view.place_count;
	for (pane = 0U; pane < kwl_status_panel_view.frame.pane_count; pane++)
		count += kwl_status_panel_view.lists[pane].count;
	current = kwl_status_focus_number();
	next = kwl_status_focus_step(count, current, back);
	kwl_status_panel_damage(server);
	if (next == 0U) {
		kwl_status_panel_view.focused = 0U;
		return;
	}

	/* There. */
	status_focus_at(next, &place, &item);
	kwl_status_panel_view.focus = place;
	kwl_status_panel_view.focused = 1U;
	if (place.kind == KWL_STATUS_PLACE_ITEM)
		kwl_status_panel_reveal(server, place.pane, item.rect.y, item.rect.height);
}

/* Does the work of a key pressed while the popup is open (the page's own keys are taken already). */
static void
status_key(
	struct kwl_server *server,
	uint32_t key)
{
	/* The places as they are now, but not under a held press. */
	if (!kwl_status_panel_view.press.active)
		kwl_status_layout(server);

	/* Each key the popup knows; the others do nothing. */
	switch (key) {
	case STATUS_KEY_ESC:
		/* A page under a top one goes back, any other closes; the release is taken either way. */
		if (kwl_status_panel_view.page >= KWL_STATUS_TOP_PAGES && kwl_status_panel_view.from < KWL_STATUS_TOP_PAGES) {
			kwl_status_move(server, kwl_status_panel_view.from, "key");
		} else {
			kwl_status_close(server, "key");
		}
		kwl_bar_popups_esc_suppress();
		break;
	case STATUS_KEY_TAB:
		status_focus_move(server, server->modifiers & STATUS_MODIFIER_SHIFT);
		break;
	case STATUS_KEY_UP:
		status_focus_move(server, 1U);
		break;
	case STATUS_KEY_DOWN:
		status_focus_move(server, 0U);
		break;
	case STATUS_KEY_LEFT:
		status_key_sideways(server, 1U);
		break;
	case STATUS_KEY_RIGHT:
		status_key_sideways(server, 0U);
		break;
	case STATUS_KEY_PAGE_UP:
		status_key_page(server, 1U);
		break;
	case STATUS_KEY_PAGE_DOWN:
		status_key_page(server, 0U);
		break;
	case STATUS_KEY_ENTER:
	case STATUS_KEY_KP_ENTER:
	case STATUS_KEY_SPACE:
		status_key_press(server, key);
		break;
	default:
		break;
	}
}

/*
 * Left or Right: a slider in focus turns; without a focus a top page turns to
 * the one beside it; else the focus moves.
 */
static void
status_key_sideways(
	struct kwl_server *server,
	unsigned back)
{
	struct kwl_status_place place;
	struct kwl_status_item item;
	unsigned current;
	int step;

	/* Left is back. */
	step = 1;
	if (back != 0U)
		step = -1;

	/* A slider in focus. */
	current = kwl_status_focus_number();
	if (current != 0U) {
		status_focus_at(current, &place, &item);
		if (place.kind == KWL_STATUS_PLACE_HEAD_SLIDER || (item.flags & KWL_STATUS_ITEM_SLIDER) != 0U) {
			status_turn(server, &place, &item, step);
			return;
		}
	} else if (kwl_status_panel_view.page < KWL_STATUS_TOP_PAGES) {
		kwl_status_go_step(server, step, "key");
		return;
	}

	/* The focus a place on or back. */
	status_focus_move(server, back);
}

/*
 * PageUp or PageDown: a top page turns to the one beside it; a lower page
 * scrolls by what is seen the pane in focus, else the first that can.
 */
static void
status_key_page(
	struct kwl_server *server,
	unsigned back)
{
	struct kwl_status_place place;
	struct kwl_status_item item;
	struct kwl_status_area area;
	unsigned current;
	unsigned pane;
	int32_t seen;
	int step;

	/* Up is back. */
	step = 1;
	if (back != 0U)
		step = -1;
	if (kwl_status_panel_view.page < KWL_STATUS_TOP_PAGES) {
		kwl_status_go_step(server, step, "key");
		return;
	}

	/* The first pane that can scroll. */
	for (pane = 0U; pane + 1U < kwl_status_panel_view.frame.pane_count; pane++) {
		if (kwl_status_panel_view.frame.limits[pane] > 0)
			break;
	}

	/* The focus's pane instead, when it is in one. */
	current = kwl_status_focus_number();
	if (current != 0U) {
		status_focus_at(current, &place, &item);
		if (place.kind == KWL_STATUS_PLACE_ITEM)
			pane = place.pane;
	}

	/* By the height seen; stacked panes are one. */
	kwl_status_area_of(&kwl_status_panel_view.frame, kwl_status_panel_view.scroll, pane, &area);
	seen = area.height;
	if (kwl_status_panel_view.frame.stacked) {
		pane = 0U;
		seen = kwl_status_panel_view.frame.view.height;
	}
	kwl_status_scroll_to(server, pane, kwl_status_panel_view.scroll[pane] + step * seen);
}

/*
 * Enter or Space: what is in focus is pressed in its middle, a danger only by
 * Space; a slider has no press of its own.
 */
static void
status_key_press(
	struct kwl_server *server,
	uint32_t key)
{
	struct kwl_status_place place;
	struct kwl_status_item item;
	unsigned current;
	int usable;

	/* Only with a focus. */
	current = kwl_status_focus_number();
	if (current == 0U)
		return;
	status_focus_at(current, &place, &item);

	/* A slider turns with Left and Right alone, and what cannot be undone is Space's alone. */
	if (place.kind == KWL_STATUS_PLACE_HEAD_SLIDER || (item.flags & KWL_STATUS_ITEM_SLIDER) != 0U)
		return;
	if ((item.flags & KWL_STATUS_ITEM_DANGER) != 0U && key != STATUS_KEY_SPACE)
		return;

	/* A control that cannot be used does nothing. */
	usable = kwl_status_place_usable(server, &place);
	if (usable)
		kwl_status_act(server, &place, &item, place.rect.width / 2);
}
