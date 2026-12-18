/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The plain look's input glue: where a pointer button, a motion and a key go
 * while the bar, App Home and the status popups are the compositor's.  The
 * pure rule of where a button goes is kwl_plain_route (plain-bar-layout.c);
 * the bar's own presses are plain-bar.c's; the popups and Home are the glass
 * look's, asked in the order the glass look asks them.
 *
 * Everything here runs on the event loop's thread.
 */

#include "kwl.h"
#include "ime.h"
#include "plain-bar.h"
#include "plain-bar-layout.h"

#include <stdio.h>

/*
 * Tells whether a status popup or the pairing's question is open.
 */
int
kwl_plain_shell_popup_open(void)
{
	/* Any one of them. */
	if (kwl_status_panel_is_open())
		return 1;
	if (kwl_volume_is_open())
		return 1;
	if (kwl_network_is_open())
		return 1;
	if (kwl_bluetooth_is_open())
		return 1;
	if (kwl_power_menu_is_open())
		return 1;
	if (kwl_bluetooth_ask_showing())
		return 1;
	return 0;
}

/*
 * Takes a pointer button for the bar, App Home or the open popups.
 *
 * The caller asks it in the plain look, in window mode, while no popup holds
 * the grab.  Returns 1 when the button was taken, 0 when it goes on to the
 * clients.
 */
int
kwl_plain_shell_button(
	struct kwl_server *server,
	uint32_t button,
	uint32_t state)
{
	enum kwl_plain_route route;
	enum kwl_plain_hit hit;
	unsigned held;
	unsigned open;
	unsigned home;
	int slot;
	int taken;

	/* A plain look without a bar takes nothing. */
	if (!kwl_plain_bar_shown(server))
		return 0;

	/* Where a press is on the bar; a release has no place. */
	slot = -1;
	hit = KWL_PLAIN_HIT_NONE;
	if (state != 0U)
		hit = kwl_plain_bar_hit_now(server, &slot);

	/* Who takes it. */
	open = kwl_plain_shell_popup_open() ? 1U : 0U;
	home = kwl_plain_home_shown(server) ? 1U : 0U;
	held = (server->home_press != 0U || server->home_page_press != 0U) ? 1U : 0U;
	route = kwl_plain_route(state != 0U ? 1U : 0U, open, home, held, hit);

	/* The open popups, in the glass look's order; while open they take every button. */
	if (route == KWL_PLAIN_ROUTE_POPUPS) {
		taken = kwl_bluetooth_ask_button(server, button, state);
		if (taken)
			return 1;
		taken = kwl_status_panel_button(server, button, state);
		if (taken)
			return 1;
		taken = kwl_volume_button(server, button, state);
		if (taken)
			return 1;
		taken = kwl_network_button(server, button, state);
		if (taken)
			return 1;
		taken = kwl_bluetooth_button(server, button, state);
		if (taken)
			return 1;
		taken = kwl_power_menu_button(server, button, state);
		(void)taken;
		return 1;
	}

	/* A press on the bar's own parts closes the open popups first, then is the bar's. */
	if (route == KWL_PLAIN_ROUTE_DISMISS_BAR) {
		kwl_bar_popups_dismiss(server, KWL_BAR_POPUP_NONE, "plain-bar");
		kwl_plain_bar_press(server, button, hit, slot);
		return 1;
	}

	/* The bar. */
	if (route == KWL_PLAIN_ROUTE_BAR) {
		kwl_plain_bar_press(server, button, hit, slot);
		return 1;
	}

	/* App Home takes every button while it shows. */
	if (route == KWL_PLAIN_ROUTE_HOME) {
		taken = kwl_home_button(server, button, state);
		if (taken)
			return 1;
		return home != 0U ? 1 : 0;
	}

	/* Nothing of the compositor's: the client's. */
	return 0;
}

/*
 * Takes a pointer motion for the open popups or App Home.
 *
 * The caller asks it in the plain look, in window mode, while no popup holds
 * the grab, after the glass look's block.  Returns 1 when the motion was
 * taken, 0 when it goes on to the clients.
 */
int
kwl_plain_shell_motion(
	struct kwl_server *server)
{
	int taken;

	/* The open popups light the row under the pointer or follow a drag, in the glass look's order. */
	taken = kwl_bluetooth_ask_motion(server);
	if (taken)
		return 1;
	taken = kwl_status_panel_motion(server);
	if (taken)
		return 1;
	taken = kwl_network_motion(server);
	if (taken)
		return 1;
	taken = kwl_bluetooth_motion(server);
	if (taken)
		return 1;
	taken = kwl_volume_motion(server);
	if (taken)
		return 1;

	/* A press App Home started follows the pointer (a drag, a page turn). */
	if (server->home_press != 0U || server->home_page_press != 0U) {
		taken = kwl_home_motion(server);
		if (taken)
			return 1;
	}

	/* While Home shows the clients hear no motion; the hover is not drawn again. */
	if (kwl_plain_home_shown(server))
		return 1;

	/* Nothing of the compositor's. */
	return 0;
}

/*
 * Takes a key for the open popups or App Home.
 *
 * The caller asks it in the plain look after the glass look's block.
 * Returns 1 when the key was taken, 0 when it goes on to the clients.
 */
int
kwl_plain_shell_key(
	struct kwl_server *server,
	uint32_t time,
	uint32_t key,
	uint32_t state)
{
	int taken;

	/* The release of the Escape that closed a popup. */
	if (kwl_bar_popups_take_esc_release(key, state))
		return 1;

	/* The pairing's question and the open popups. */
	taken = kwl_bluetooth_ask_key(server, key, state);
	if (taken)
		return 1;
	taken = kwl_status_panel_key(server, key, state);
	if (taken)
		return 1;
	taken = kwl_volume_key(server, key, state);
	if (taken)
		return 1;
	taken = kwl_network_key(server, key, state);
	if (taken)
		return 1;
	taken = kwl_bluetooth_key(server, key, state);
	if (taken)
		return 1;
	taken = kwl_power_menu_key(server, key, state);
	if (taken)
		return 1;

	/* App Home takes every key while it shows, its search first to the input method serving it. */
	if (kwl_plain_home_shown(server)) {
		taken = kwl_ime_home_key(server, time, key, state);
		if (taken)
			return 1;
		taken = kwl_home_key(server, key, state);
		(void)taken;
		return 1;
	}

	/* Nothing of the compositor's. */
	return 0;
}

/*
 * Draws the open status popups over the windows.
 */
void
kwl_plain_shell_draw_popups(
	struct kwl_server *server,
	struct kwl_list *command)
{
	(void)server;
	(void)command;
}

/*
 * Keeps the status icons and the popups current from the scheduler's tick.
 */
void
kwl_plain_shell_tick(
	struct kwl_server *server)
{
	(void)server;
}
