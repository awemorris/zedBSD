/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pure rules of the plain look's system bar: where its parts sit (the
 * clock's pill on the right, the status pill to its left, the launcher and
 * the applications' icons from the left), which part a point on it falls on,
 * where a button goes, which window an application's icon brings to the
 * front, and where a new window is put below the bar.  Nothing here touches the compositor's state, Vulkan or
 * the clock, so a host test can run every rule.
 *
 * All lengths are in logical units (the output's size in points).  No
 * specification exists for these rules; the values below are the ones the
 * glass look's bar uses, so that the desktop keeps its place when the glass
 * look falls back to the plain one.
 *
 * Every function takes untrusted sizes (an output of any width, a clock text
 * of any width, any number of applications): none reads or writes outside
 * its arguments, none overflows (the arithmetic is done in 64 bits and the
 * results are brought back into 32 bits), and each ends.
 */

#ifndef KWL_PLAIN_BAR_LAYOUT_H
#define KWL_PLAIN_BAR_LAYOUT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The bar's height: the glass bar's, so the desktop keeps its place when the glass look falls back to plain. */
#define KWL_PLAIN_BAR_HEIGHT	44

/* The bar's middle line. */
#define KWL_PLAIN_BAR_MIDDLE	22

/* From the output's right edge to the clock's pill. */
#define KWL_PLAIN_EDGE		8

/* Inside the clock's pill, on each side of the text. */
#define KWL_PLAIN_CLOCK_PAD	16

/* Between two pills. */
#define KWL_PLAIN_PILL_GAP	10

/* A status icon's slot. */
#define KWL_PLAIN_SLOT		34

/* Inside the status pill, on each side of the slots. */
#define KWL_PLAIN_STATUS_PAD	8

/* A pill's height. */
#define KWL_PLAIN_GROUP_HEIGHT	34

/* How much wider the battery's slot is while the machine is plugged in. */
#define KWL_PLAIN_PLUGGED	10

/* The launcher's mark: its left edge, its side and its top (the middle line less half the side). */
#define KWL_PLAIN_LAUNCHER_X	10
#define KWL_PLAIN_LAUNCHER_SIZE	26
#define KWL_PLAIN_LAUNCHER_Y	9

/* The line after the launcher: its left edge (the mark's right edge and 10), its top (the middle line less 8) and its length. */
#define KWL_PLAIN_LINE_X	46
#define KWL_PLAIN_LINE_TOP	14
#define KWL_PLAIN_LINE_LENGTH	16

/* A press left of this on the bar is the launcher's (the line included). */
#define KWL_PLAIN_LAUNCHER_END	46

/* Where the first application icon's slot starts: 12 after the line. */
#define KWL_PLAIN_APPS_LEFT	58

/* From the last application icon's slot to the next pill. */
#define KWL_PLAIN_APPS_GAP	16

/* An application icon's slot. */
#define KWL_PLAIN_ICON		34

/* An application's mark inside its slot. */
#define KWL_PLAIN_MARK		26

/* Inside the applications' pill, on each side of the icons. */
#define KWL_PLAIN_ICON_PAD	6

/* The clock text's baseline (the middle line and 5). */
#define KWL_PLAIN_BASELINE	27

/*
 * What the bar shows, as measured by the caller.  All lengths are in
 * logical units; a flag is 0 or 1 (any other value counts as 1).
 */
struct kwl_plain_bar_inputs {
	/* The output's width; 0 or less shows nothing. */
	int32_t width;

	/* The clock text's width; 0 or less means there is no text and no clock pill. */
	int32_t clock_text_width;

	/* The width of the screen recording's mark (its dot and time); 0 or less means it does not show. */
	int32_t record;

	/* How many slots the recording mark takes: 0, 1 or 2 (a larger number counts as 2). */
	unsigned recording;

	/* 1 while the input method's indicator shows. */
	unsigned ime;

	/* 1 while removable media show. */
	unsigned media;

	/* 1 while Cloud Storage shows. */
	unsigned online;

	/* 1 while Bluetooth shows. */
	unsigned bluetooth;

	/* 1 while the network icon shows. */
	unsigned network;

	/* 1 while the volume icon shows. */
	unsigned volume;

	/* 1 on a machine with a battery. */
	unsigned battery;

	/* 1 while the machine is plugged in or charging (the battery's slot is wider); ignored without a battery. */
	unsigned plugged;

	/* How many applications have windows. */
	unsigned apps;
};

/*
 * Where the bar's parts are.  A part that is not shown has its shown flag
 * 0 and all its places 0.  Every x is in logical units from the output's
 * left edge.
 */
struct kwl_plain_bar_layout {
	/* The output's width the layout was made for (0 when it was 0 or less). */
	int32_t width;

	/* 1 when the launcher is drawn and takes presses. */
	unsigned launcher_shown;

	/* 1 when the clock's pill is drawn. */
	unsigned clock_shown;

	/* The clock pill's left edge, its width and the text's left edge. */
	int32_t clock_pill_x;
	int32_t clock_pill_width;
	int32_t clock_x;

	/* 1 when the status pill is drawn. */
	unsigned status_shown;

	/* The status pill's left edge and width. */
	int32_t status_x;
	int32_t status_width;

	/* The left edge of each status icon; a part that is not shown still has a place (where it would be), which is 0 while the status pill is not shown. */
	int32_t record_x;
	int32_t recording_x;
	int32_t ime_x;
	int32_t media_x;
	int32_t online_x;
	int32_t bluetooth_x;
	int32_t signal_x;
	int32_t volume_x;
	int32_t battery_x;

	/* The room for the applications' icons: [apps_left, apps_right). */
	int32_t apps_left;
	int32_t apps_right;

	/* How many icons are drawn. */
	unsigned apps_shown;

	/* How many applications have no room; they share the "+N" slot that takes the last slot.  0 when all fit. */
	unsigned apps_hidden;
};

/* What a point on the bar falls on. */
enum kwl_plain_hit {
	/* Not on the bar (y is outside [0, KWL_PLAIN_BAR_HEIGHT)). */
	KWL_PLAIN_HIT_NONE = 0,

	/* On the bar, on nothing that acts. */
	KWL_PLAIN_HIT_STRIP,

	/* On the clock's pill. */
	KWL_PLAIN_HIT_CLOCK,

	/* On the status pill. */
	KWL_PLAIN_HIT_STATUS,

	/* On an application's icon; *slot is its index (0 to apps_shown - 1). */
	KWL_PLAIN_HIT_APP,

	/* On the "+N" slot. */
	KWL_PLAIN_HIT_MORE,

	/* On the launcher (its mark and the line after it). */
	KWL_PLAIN_HIT_LAUNCHER
};

/* Where a pointer button goes on the plain look, in this order of who asks. */
enum kwl_plain_route {
	/* Nothing of the compositor's: the client's. */
	KWL_PLAIN_ROUTE_CLIENT = 0,

	/* The open status popups (each takes every button while open). */
	KWL_PLAIN_ROUTE_POPUPS,

	/* The open popups close, then the bar acts on the press. */
	KWL_PLAIN_ROUTE_DISMISS_BAR,

	/* The bar. */
	KWL_PLAIN_ROUTE_BAR,

	/* App Home. */
	KWL_PLAIN_ROUTE_HOME
};

/*
 * Lays the bar out: the clock's pill at the right edge, the status pill to
 * its left, the launcher and the applications' icons from the left.
 *
 * in and out must not be NULL.  A width or a clock text width below 0 counts
 * as 0.  Any width is accepted (the arithmetic is done in 64 bits and a
 * place is kept inside 32 bits); 0 to 16384 is what is expected.  out is
 * always fully written, and the call always ends.
 *
 * Rules, in order:
 *   0. The launcher: launcher_shown is 1 when width is at least
 *      KWL_PLAIN_LAUNCHER_END, else 0.
 *   1. The clock: clock_pill_width is clock_text_width + 2 * KWL_PLAIN_CLOCK_PAD,
 *      clock_pill_x is width - KWL_PLAIN_EDGE - clock_pill_width and clock_x
 *      is clock_pill_x + KWL_PLAIN_CLOCK_PAD.  With no text, or with
 *      clock_pill_x below KWL_PLAIN_APPS_LEFT (the clock keeps off the
 *      launcher), clock_shown is 0 and every clock
 *      value is 0.  The right end of what is to the left of the status pill
 *      is clock_pill_x when the clock is shown, and
 *      width - KWL_PLAIN_EDGE + KWL_PLAIN_PILL_GAP when not (so the status
 *      pill then ends at width - KWL_PLAIN_EDGE).
 *   2. The status pill: the slots are record (the screen recording's mark's
 *      width, when above 0), KWL_PLAIN_SLOT for each of network,
 *      volume, ime, media, online and bluetooth, KWL_PLAIN_SLOT for each slot
 *      of the recording mark (recording, at most 2), and for the battery
 *      KWL_PLAIN_SLOT plus KWL_PLAIN_PLUGGED while plugged in.  With no slot,
 *      status_shown is 0.  Otherwise status_width is the slots plus
 *      2 * KWL_PLAIN_STATUS_PAD and status_x is the right end of rule 1
 *      minus KWL_PLAIN_PILL_GAP minus status_width.
 *   3. The icons, in the glass bar's order and offsets: from
 *      place = status_x + KWL_PLAIN_STATUS_PAD, record_x is place (record,
 *      when above 0, then advances place), recording_x is place + 7 (the
 *      recording mark then advances place by KWL_PLAIN_SLOT for each of its
 *      slots), ime_x is place + 4 (ime then advances place by
 *      KWL_PLAIN_SLOT), media_x is place + 7 (media
 *      advances), bluetooth_x is place + 7 (bluetooth advances), signal_x is
 *      place + 7 (network advances), volume_x is place + 7 (volume advances)
 *      and battery_x is place + 4.  An icon that is not shown takes no room.
 *   4. With status_x below KWL_PLAIN_APPS_LEFT the status pill does not fit:
 *      status_shown is 0 and every status value is 0, and the layout goes on
 *      as if the status pill had never been wanted.
 *   5. The applications: apps_left is KWL_PLAIN_APPS_LEFT.  apps_right is
 *      status_x - KWL_PLAIN_APPS_GAP when the status pill is shown,
 *      otherwise clock_pill_x - KWL_PLAIN_APPS_GAP when the clock is shown,
 *      otherwise width - KWL_PLAIN_EDGE.  The room is
 *      (apps_right - apps_left) / KWL_PLAIN_ICON slots (0 when apps_right is
 *      not above apps_left).  When all apps fit, apps_shown is apps and
 *      apps_hidden is 0.  Otherwise, with no room, both are 0 (not even the
 *      "+N" slot shows); else apps_shown is room - 1 and apps_hidden is
 *      apps - apps_shown, the "+N" slot taking the last slot.
 */
void kwl_plain_bar_layout(const struct kwl_plain_bar_inputs *in, struct kwl_plain_bar_layout *out);

/*
 * Tells which part of the bar a point falls on.
 *
 * layout must not be NULL and is one kwl_plain_bar_layout made.  Returns
 * KWL_PLAIN_HIT_NONE when y is below 0 or at KWL_PLAIN_BAR_HEIGHT or more
 * (whatever x is).  Otherwise the first that holds, in this order: the
 * launcher (shown, x in [0, KWL_PLAIN_LAUNCHER_END)), the clock (shown, x
 * in [clock_pill_x, clock_pill_x + clock_pill_width)), the
 * status pill (shown, x in [status_x, status_x + status_width), or up to
 * clock_pill_x when the clock is shown too, the two being one pill), an
 * application slot i (i below apps_shown, plus one when apps_hidden is not
 * 0; x in [apps_left + KWL_PLAIN_ICON * i, apps_left + KWL_PLAIN_ICON * (i + 1))),
 * which is KWL_PLAIN_HIT_MORE when i equals apps_shown, and else
 * KWL_PLAIN_HIT_STRIP.
 *
 * slot may be NULL; it is written only for KWL_PLAIN_HIT_APP (the
 * application's index) and is left alone otherwise.
 */
enum kwl_plain_hit kwl_plain_bar_hit(const struct kwl_plain_bar_layout *layout, int32_t x, int32_t y, int *slot);

/*
 * Tells where a pointer button goes, in this order (the first that holds):
 *   1. popup_open: a press on the launcher, an application's icon or the
 *      "+N" slot is KWL_PLAIN_ROUTE_DISMISS_BAR; everything else (the
 *      status pill, the clock, the strip, off the bar, a release) is
 *      KWL_PLAIN_ROUTE_POPUPS.
 *   2. home_held: KWL_PLAIN_ROUTE_HOME (a press App Home started is
 *      released to it).
 *   3. a press with hit other than KWL_PLAIN_HIT_NONE: KWL_PLAIN_ROUTE_BAR.
 *   4. home_shown: KWL_PLAIN_ROUTE_HOME (a press below the bar and every
 *      release).
 *   5. else KWL_PLAIN_ROUTE_CLIENT.
 *
 * press is 1 for a press and 0 for a release (a release the bar took never
 * comes here).  popup_open is 1 while a status popup or the pairing question
 * is open, home_shown while App Home shows, and home_held while a press App
 * Home started has not been released.  hit is where the press is on the bar
 * (KWL_PLAIN_HIT_NONE for a release or off the bar).  Any flag other than 0
 * counts as 1.
 */
enum kwl_plain_route kwl_plain_route(unsigned press, unsigned popup_open, unsigned home_shown, unsigned home_held, enum kwl_plain_hit hit);

/*
 * Picks which window of an application a click on its icon brings to the
 * front.
 *
 * map_orders holds the application's windows' map order (a larger one
 * mapped later), count of them; it may be NULL only when count is 0.  top is
 * the index of the topmost window overall when it is one of the application's
 * windows, else -1.  Returns the index to bring forward, or -1 for count 0.
 * When top is in [0, count) the window with the smallest map order is
 * picked (a click on an application whose window is already in front goes
 * round its windows; with one window that window).  Otherwise (top is -1
 * or out of range) the window with the largest map order is picked (the
 * one in front last).  Equal map orders pick the smaller index.
 */
int kwl_plain_pick_window(const uint64_t *map_orders, unsigned count, int top);

/*
 * Picks which application the "+N" slot brings forward.
 *
 * top_orders holds, for each application without room, the map order of its
 * topmost window, count of them; it may be NULL only when count is 0.
 * Returns the index of the smallest one (the equal ones: the smaller index),
 * or -1 for count 0.
 */
int kwl_plain_pick_more(const uint64_t *top_orders, unsigned count);

/*
 * Puts a new window below the bar: centred in the output below the first
 * top rows, then moved down and right by step.
 *
 * x is (output_width - width) / 2 + step and y is
 * top + (output_height - top - height) / 2 + step, both divided with the
 * quotient truncated towards 0 as C does; x below 0 becomes 0 and y below
 * top becomes top.  With top 0 this is the plain look's own placement.  x
 * and y must not be NULL; both are always written.
 */
void kwl_plain_place(int32_t output_width, int32_t output_height, int32_t top, int32_t width, int32_t height, int32_t step, int32_t *x, int32_t *y);

/*
 * Keeps a window's y at or below the bar.  Returns top when y is below it,
 * and y otherwise.
 */
int32_t kwl_plain_clamp_top(int32_t top, int32_t y);

#ifdef __cplusplus
}
#endif

#endif /* KWL_PLAIN_BAR_LAYOUT_H */
