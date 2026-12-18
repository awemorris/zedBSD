/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The plain look's system bar: the compositor's glue around the pure rules
 * of plain-bar-layout.h.  It keeps the top band of the output (the height of
 * the glass look's bar) for a strip with the applications' icons at the
 * left and the status and the clock at the right, draws it over the windows
 * in the same pass, keeps its minute current and, in the input part, takes
 * the presses that fall on it.
 *
 * Everything here runs on the event loop's thread.  No specification
 * exists; the rules are the ones written in plain-bar-layout.h and below.
 */

#ifndef KWL_PLAIN_BAR_H
#define KWL_PLAIN_BAR_H

#include "plain-bar-layout.h"

#include <stdint.h>

struct kwl_server;
struct kwl_list;

/*
 * The bar's state, kept in the server (the server has one, "plain_bar").
 * Only the event loop reads or writes it.
 */
struct kwl_plain_bar {
	/* 1 when the plain look keeps the bar's band; set once by the options. */
	unsigned enabled;

	/* 1 while the compose has the plain look's text resources; written by the compose's open only (kept across a close). */
	unsigned ready;

	/* 1 between a press the bar took and its release. */
	unsigned pressed;

	/* The button of that press. */
	uint32_t press_button;

	/* 1 while a fullscreen window keeps the bar away (mirrors server->bar_hidden; the change is logged). */
	unsigned hidden;

	/* The last logged clock pill's left edge, status pill's left edge and width, and icons shown. */
	int32_t logged[4];

	/* 1 once the windows were put on one desktop for the plain look. */
	unsigned normalized;
};

/*
 * Gives the height that windows, the desktop's surface and the windows'
 * bounds keep clear of at the top of the output: KWL_PLAIN_BAR_HEIGHT when
 * the look is plain and the bar is enabled, else 0.  It does not depend on
 * the resources, the GPU, a fullscreen window or the window mode, so that
 * losing the GPU does not move any window.
 */
int32_t kwl_plain_bar_top(const struct kwl_server *server);

/*
 * Tells whether the bar is drawn and takes presses in this frame: the band
 * is kept, the resources are ready, the compose is open, the session is in
 * window mode and neither the login screen, the lock screen nor a screen
 * that is off is shown, and either no fullscreen window keeps the bar away
 * or App Home shows (Home brings the bar over a fullscreen window).  It
 * first looks whether a fullscreen window covers the bar and brings
 * server->bar_hidden and its own hidden flag with that (the change is
 * logged).  Returns 1 when shown, else 0.
 */
int kwl_plain_bar_shown(struct kwl_server *server);

/*
 * Draws the bar into the anchor's pass, after the windows and their popups;
 * nothing when it is not shown.  The strip, the applications' icons and the
 * status and the clock pills, all solid.
 */
void kwl_plain_bar_draw(struct kwl_server *server, struct kwl_list *command);

/*
 * Takes the release of a press the bar took (called as soon as the seat
 * has noted the button).  Returns 1 when it was that press's release and is
 * consumed, else 0.
 */
int kwl_plain_bar_release(struct kwl_server *server, uint32_t button, uint32_t state);

/*
 * Tells where the pointer is on the bar now: the hit of plain-bar-layout.h
 * (KWL_PLAIN_HIT_NONE when it is on another output than the anchor's or
 * outside the bar's parts), and for an application's icon its index in
 * *slot (left alone otherwise).  The same layout the drawing used, so that
 * the icon pressed is the icon seen.  Asked while the bar is shown.
 */
enum kwl_plain_hit kwl_plain_bar_hit_now(struct kwl_server *server, int *slot);

/*
 * Acts on a press that fell on the bar (hit and slot are what
 * kwl_plain_bar_hit_now gave): it notes the press for its release, then the
 * launcher opens App Home or closes it, the clock opens the calendar, an
 * application's icon brings one of its windows to the front, the "+N" slot
 * the one of the first application without room, and the status pill opens
 * the status panel.  The clock, an icon and the "+N" slot close App Home
 * first.  Buttons other than the left do nothing, and are the bar's too.
 */
void kwl_plain_bar_press(struct kwl_server *server, uint32_t button, enum kwl_plain_hit hit, int slot);

/*
 * Keeps the bar's clock and its band current from the scheduler's tick: the
 * minute's change damages the band only (and App Home's clock while it
 * shows).  It also runs App Home's tick: the applications' list is read
 * ahead (for the clock's press and for Home) and Home's pages are kept.
 */
void kwl_plain_bar_tick(struct kwl_server *server);

/*
 * Tells the bar how the compose's open went in the plain look (the result
 * of kwl_glass_open_text): 0 makes the bar ready, any other value leaves it
 * not drawn and not taking presses with the band kept.  The first call, and
 * the first after the glass look gave way to the plain one, puts every
 * window on the one desktop and brings the minimized ones back, as the
 * plain look draws them.
 */
void kwl_plain_bar_opened(struct kwl_server *server, int error);

#endif
