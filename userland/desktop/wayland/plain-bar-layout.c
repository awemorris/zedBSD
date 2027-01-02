/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pure rules of the plain look's system bar (see plain-bar-layout.h).
 */

#include "plain-bar-layout.h"

#include <stddef.h>

/* The offset of the first icon from the status pill's slots, for the input method's indicator. */
#define PLAIN_IME_OFFSET	4

/* The offset of the recording mark, media, Bluetooth, signal and volume icons inside their slots. */
#define PLAIN_ICON_OFFSET	7

/* The offset of the battery icon inside its slot. */
#define PLAIN_BATTERY_OFFSET	4

/* The most slots the recording mark takes: the microphone's and the sound's. */
#define PLAIN_RECORDING_SLOTS	2U

static int32_t plain_to_int32(int64_t value);
static int64_t plain_flag(unsigned flag);
static void plain_layout_clock(int64_t width, int64_t text_width, struct kwl_plain_bar_layout *out, int64_t *right);
static void plain_layout_status(const struct kwl_plain_bar_inputs *in, int64_t right, struct kwl_plain_bar_layout *out);
static void plain_layout_apps(const struct kwl_plain_bar_inputs *in, int64_t width, struct kwl_plain_bar_layout *out);
static int plain_pick_least(const uint64_t *orders, unsigned count);

/*
 * Lays the bar out: the clock's pill at the right edge, the status pill to
 * its left, the applications' icons from the left.
 *
 * See the header for the rules.
 */
void
kwl_plain_bar_layout(
	const struct kwl_plain_bar_inputs *in,
	struct kwl_plain_bar_layout *out)
{
	int64_t width;
	int64_t text_width;
	int64_t right;

	/* Starts from nothing shown, so that every part not laid out stays 0. */
	out->width = 0;
	out->launcher_shown = 0;
	out->clock_shown = 0;
	out->clock_pill_x = 0;
	out->clock_pill_width = 0;
	out->clock_x = 0;
	out->status_shown = 0;
	out->status_x = 0;
	out->status_width = 0;
	out->record_x = 0;
	out->recording_x = 0;
	out->ime_x = 0;
	out->media_x = 0;
	out->online_x = 0;
	out->bluetooth_x = 0;
	out->signal_x = 0;
	out->volume_x = 0;
	out->battery_x = 0;
	out->apps_left = KWL_PLAIN_APPS_LEFT;
	out->apps_right = KWL_PLAIN_APPS_LEFT;
	out->apps_shown = 0;
	out->apps_hidden = 0;

	/* Takes the measured sizes, a negative one as 0. */
	width = in->width;
	if (width < 0)
		width = 0;
	text_width = in->clock_text_width;
	if (text_width < 0)
		text_width = 0;
	out->width = (int32_t)width;

	/* The launcher is drawn where it has room. */
	if (width >= KWL_PLAIN_LAUNCHER_END)
		out->launcher_shown = 1U;

	/* Places the clock's pill at the right edge. */
	plain_layout_clock(width, text_width, out, &right);

	/* Places the status pill to the left of it, and the icons in it. */
	plain_layout_status(in, right, out);

	/* Fills the room that is left on the left with the applications' icons. */
	plain_layout_apps(in, width, out);
}

/*
 * Tells which part of the bar a point falls on.
 *
 * See the header for the order.
 */
enum kwl_plain_hit
kwl_plain_bar_hit(
	const struct kwl_plain_bar_layout *layout,
	int32_t x,
	int32_t y,
	int *slot)
{
	int64_t from;
	int64_t to;
	int64_t index;
	int64_t slots;

	/* A point above or below the bar is not on it. */
	if (y < 0)
		return KWL_PLAIN_HIT_NONE;
	if (y >= KWL_PLAIN_BAR_HEIGHT)
		return KWL_PLAIN_HIT_NONE;

	/* The launcher, the line after it included. */
	if (layout->launcher_shown != 0U && x >= 0 && x < KWL_PLAIN_LAUNCHER_END)
		return KWL_PLAIN_HIT_LAUNCHER;

	/* The clock's pill. */
	if (layout->clock_shown != 0) {
		from = layout->clock_pill_x;
		to = from + layout->clock_pill_width;
		if (x >= from && x < to)
			return KWL_PLAIN_HIT_CLOCK;
	}

	/* The status pill; with the clock shown it reaches the clock's pill, as the two are drawn as one. */
	if (layout->status_shown != 0) {
		from = layout->status_x;
		to = from + layout->status_width;
		if (layout->clock_shown != 0)
			to = layout->clock_pill_x;
		if (x >= from && x < to)
			return KWL_PLAIN_HIT_STATUS;
	}

	/* An application's slot, or the "+N" slot after the last one. */
	slots = layout->apps_shown;
	if (layout->apps_hidden != 0)
		slots++;
	from = layout->apps_left;
	if (x >= from) {
		index = ((int64_t)x - from) / KWL_PLAIN_ICON;
		if (index < slots) {
			if (index == (int64_t)layout->apps_shown)
				return KWL_PLAIN_HIT_MORE;
			if (slot != NULL)
				*slot = (int)index;
			return KWL_PLAIN_HIT_APP;
		}
	}

	/* The bar, on nothing that acts. */
	return KWL_PLAIN_HIT_STRIP;
}

/*
 * Tells where a pointer button goes.
 *
 * See the header for the order.
 */
enum kwl_plain_route
kwl_plain_route(
	unsigned press,
	unsigned popup_open,
	unsigned home_shown,
	unsigned home_held,
	enum kwl_plain_hit hit)
{
	/* An open popup takes every button; a press on a bar part closes it first.  The status pill and the clock are the popups' own. */
	if (popup_open != 0U) {
		if (press != 0U && (hit == KWL_PLAIN_HIT_LAUNCHER || hit == KWL_PLAIN_HIT_APP || hit == KWL_PLAIN_HIT_MORE))
			return KWL_PLAIN_ROUTE_DISMISS_BAR;
		return KWL_PLAIN_ROUTE_POPUPS;
	}

	/* A press App Home started is released to it. */
	if (home_held != 0U)
		return KWL_PLAIN_ROUTE_HOME;

	/* A press on the bar is the bar's. */
	if (press != 0U && hit != KWL_PLAIN_HIT_NONE)
		return KWL_PLAIN_ROUTE_BAR;

	/* Below the bar, App Home takes the presses and the releases while it shows. */
	if (home_shown != 0U)
		return KWL_PLAIN_ROUTE_HOME;

	return KWL_PLAIN_ROUTE_CLIENT;
}

/*
 * Picks which window of an application a click on its icon brings to the
 * front.
 *
 * See the header for the rules.
 */
int
kwl_plain_pick_window(
	const uint64_t *map_orders,
	unsigned count,
	int top)
{
	unsigned index;
	unsigned picked;

	/* An application with no window has nothing to bring forward. */
	if (count == 0U)
		return -1;

	/* Starts from the first window and looks for a better one. */
	picked = 0U;

	/* The topmost window is the application's own: goes round to the earliest mapped one. */
	if (top >= 0 && (unsigned)top < count) {
		for (index = 1U; index < count; index++) {
			if (map_orders[index] < map_orders[picked])
				picked = index;
		}
		return (int)picked;
	}

	/* Otherwise the window that was in front last, the latest mapped one. */
	for (index = 1U; index < count; index++) {
		if (map_orders[index] > map_orders[picked])
			picked = index;
	}
	return (int)picked;
}

/*
 * Picks which application the "+N" slot brings forward.
 *
 * See the header for the rule.
 */
int
kwl_plain_pick_more(
	const uint64_t *top_orders,
	unsigned count)
{
	return plain_pick_least(top_orders, count);
}

/*
 * Puts a new window below the bar.
 *
 * See the header for the rule.
 */
void
kwl_plain_place(
	int32_t output_width,
	int32_t output_height,
	int32_t top,
	int32_t width,
	int32_t height,
	int32_t step,
	int32_t *x,
	int32_t *y)
{
	int64_t left;
	int64_t above;

	/* Centres the window across the output, then moves it by the step. */
	left = ((int64_t)output_width - (int64_t)width) / 2 + (int64_t)step;

	/* Centres it in what is below the bar's rows, then moves it by the step. */
	above = (int64_t)top + ((int64_t)output_height - (int64_t)top - (int64_t)height) / 2 + (int64_t)step;

	/* Keeps the window from the left of the output. */
	if (left < 0)
		left = 0;

	/* Keeps the window below the bar. */
	if (above < (int64_t)top)
		above = (int64_t)top;

	/* Hands the place back. */
	*x = plain_to_int32(left);
	*y = plain_to_int32(above);
}

/*
 * Keeps a window's y at or below the bar.
 */
int32_t
kwl_plain_clamp_top(
	int32_t top,
	int32_t y)
{
	/* A window above the bar is put at its bottom edge. */
	if (y < top)
		return top;

	return y;
}

/*
 * Brings a 64-bit value into 32 bits, cutting it at the ends.
 */
static int32_t
plain_to_int32(
	int64_t value)
{
	/* Cuts a value too large. */
	if (value > (int64_t)INT32_MAX)
		return INT32_MAX;

	/* Cuts a value too small. */
	if (value < (int64_t)INT32_MIN)
		return INT32_MIN;

	return (int32_t)value;
}

/*
 * Reads a flag as 0 or 1.
 */
static int64_t
plain_flag(
	unsigned flag)
{
	/* Any value other than 0 counts as 1. */
	if (flag != 0U)
		return 1;

	return 0;
}

/*
 * Places the clock's pill (rule 1) and gives the right end of what is left
 * of it.
 */
static void
plain_layout_clock(
	int64_t width,
	int64_t text_width,
	struct kwl_plain_bar_layout *out,
	int64_t *right)
{
	int64_t pill_width;
	int64_t pill_x;

	/* The pill is the text and the room on each side of it, against the right edge. */
	pill_width = text_width + 2 * KWL_PLAIN_CLOCK_PAD;
	pill_x = width - KWL_PLAIN_EDGE - pill_width;

	/* With no text, or no room for the pill before the applications' icons, the clock is not shown and the status pill takes its place at the edge. */
	if (text_width == 0 || pill_x < KWL_PLAIN_APPS_LEFT) {
		*right = width - KWL_PLAIN_EDGE + KWL_PLAIN_PILL_GAP;
		return;
	}

	/* Records where the clock is. */
	out->clock_shown = 1U;
	out->clock_pill_x = plain_to_int32(pill_x);
	out->clock_pill_width = plain_to_int32(pill_width);
	out->clock_x = plain_to_int32(pill_x + KWL_PLAIN_CLOCK_PAD);
	*right = pill_x;
}

/*
 * Places the status pill (rule 2) and the icons in it (rules 3 and 4).
 */
static void
plain_layout_status(
	const struct kwl_plain_bar_inputs *in,
	int64_t right,
	struct kwl_plain_bar_layout *out)
{
	int64_t record;
	int64_t recording;
	int64_t ime;
	int64_t media;
	int64_t online;
	int64_t bluetooth;
	int64_t network;
	int64_t volume;
	int64_t battery;
	int64_t slots;
	int64_t status_width;
	int64_t status_x;
	int64_t place;

	/* Reads the screen recording's mark's width, none when it does not show. */
	record = in->record;
	if (record < 0)
		record = 0;

	/* Reads how many slots the recording mark takes, no more than it can show. */
	recording = in->recording;
	if (in->recording > PLAIN_RECORDING_SLOTS)
		recording = PLAIN_RECORDING_SLOTS;

	/* Reads each icon the status pill may show as 0 or 1. */
	ime = plain_flag(in->ime);
	media = plain_flag(in->media);
	online = plain_flag(in->online);
	bluetooth = plain_flag(in->bluetooth);
	network = plain_flag(in->network);
	volume = plain_flag(in->volume);
	battery = plain_flag(in->battery);

	/* Counts the room the icons take: a slot each, the battery's wider while plugged in. */
	slots = record + KWL_PLAIN_SLOT * (network + volume + recording + ime + media + online + bluetooth);
	if (battery != 0) {
		slots += KWL_PLAIN_SLOT;
		if (in->plugged != 0U)
			slots += KWL_PLAIN_PLUGGED;
	}

	/* With nothing to show there is no pill. */
	if (slots == 0)
		return;

	/* Puts the pill to the left of what is at the right, a gap away. */
	status_width = slots + 2 * KWL_PLAIN_STATUS_PAD;
	status_x = right - KWL_PLAIN_PILL_GAP - status_width;

	/* A pill that does not fit is dropped, and the layout goes on without it. */
	if (status_x < KWL_PLAIN_APPS_LEFT)
		return;

	/* Records the pill. */
	out->status_shown = 1U;
	out->status_x = plain_to_int32(status_x);
	out->status_width = plain_to_int32(status_width);

	/* Places the icons from the left of the pill, in the glass bar's order; one that is not shown takes no room. */
	place = status_x + KWL_PLAIN_STATUS_PAD;
	out->record_x = plain_to_int32(place);
	place += record;
	out->recording_x = plain_to_int32(place + PLAIN_ICON_OFFSET);
	place += KWL_PLAIN_SLOT * recording;
	out->ime_x = plain_to_int32(place + PLAIN_IME_OFFSET);
	if (ime != 0)
		place += KWL_PLAIN_SLOT;
	out->media_x = plain_to_int32(place + PLAIN_ICON_OFFSET);
	if (media != 0)
		place += KWL_PLAIN_SLOT;
	out->online_x = plain_to_int32(place + PLAIN_ICON_OFFSET);
	if (online != 0)
		place += KWL_PLAIN_SLOT;
	out->bluetooth_x = plain_to_int32(place + PLAIN_ICON_OFFSET);
	if (bluetooth != 0)
		place += KWL_PLAIN_SLOT;
	out->signal_x = plain_to_int32(place + PLAIN_ICON_OFFSET);
	if (network != 0)
		place += KWL_PLAIN_SLOT;
	out->volume_x = plain_to_int32(place + PLAIN_ICON_OFFSET);
	if (volume != 0)
		place += KWL_PLAIN_SLOT;
	out->battery_x = plain_to_int32(place + PLAIN_BATTERY_OFFSET);
}

/*
 * Fits the applications' icons in the room on the left (rule 5).
 */
static void
plain_layout_apps(
	const struct kwl_plain_bar_inputs *in,
	int64_t width,
	struct kwl_plain_bar_layout *out)
{
	int64_t apps_right;
	int64_t room;
	unsigned shown;

	/* The room ends before the status pill, else before the clock, else at the right edge's margin. */
	if (out->status_shown != 0U)
		apps_right = (int64_t)out->status_x - KWL_PLAIN_APPS_GAP;
	else if (out->clock_shown != 0U)
		apps_right = (int64_t)out->clock_pill_x - KWL_PLAIN_APPS_GAP;
	else
		apps_right = width - KWL_PLAIN_EDGE;
	out->apps_left = KWL_PLAIN_APPS_LEFT;
	out->apps_right = plain_to_int32(apps_right);

	/* Counts the slots that fit. */
	room = 0;
	if (apps_right > KWL_PLAIN_APPS_LEFT)
		room = (apps_right - KWL_PLAIN_APPS_LEFT) / KWL_PLAIN_ICON;

	/* Every application fits. */
	if ((int64_t)in->apps <= room) {
		out->apps_shown = in->apps;
		out->apps_hidden = 0U;
		return;
	}

	/* None fits, not even the "+N" slot. */
	if (room == 0) {
		out->apps_shown = 0U;
		out->apps_hidden = 0U;
		return;
	}

	/* The last slot is the "+N" slot for the rest. */
	shown = (unsigned)(room - 1);
	out->apps_shown = shown;
	out->apps_hidden = in->apps - shown;
}

/*
 * Finds the index of the smallest value, the smaller index when equal; -1
 * for no value.
 */
static int
plain_pick_least(
	const uint64_t *orders,
	unsigned count)
{
	unsigned index;
	unsigned picked;

	/* Nothing to pick from. */
	if (count == 0U)
		return -1;

	/* Looks for the smallest one from the first. */
	picked = 0U;
	for (index = 1U; index < count; index++) {
		if (orders[index] < orders[picked])
			picked = index;
	}

	return (int)picked;
}
