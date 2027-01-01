/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The game mode: while the window on top is fullscreen and its content type
 * (wp_content_type_v1) is a game's, and the login and lock screens are away,
 * the screen's edges and the input are the game's.
 *
 * Its edges and corners have no gesture: a press there, a finger's, the
 * mouse's or a touch pad's, is the game's at once and all that follows it,
 * the on-screen keyboard's open panel and the corners it stands in aside.
 * The Windows key still opens App Home, which is the way out of a game.
 *
 * While App Home or Wiseview covers the game, it is given no input: the
 * button it holds is released, its fingers are cancelled and it hears the
 * keyboard leave (every key and modifier goes up), and the arrow is shown.
 * When the cover has gone it gets the keyboard back.  Its window is left as
 * it was: nothing is told to stop drawing.
 *
 * kwl_game_mode_edges_off is the one place that says whether the edges are
 * the game's; seat.c asks kwl_game_mode_covered as it moves the focus.
 */

#include "desktop.h"
#include "game-mode.h"
#include "scanout-rules.h"

/*
 * Whether kwl_game_mode_covered answered yes the last time it was asked.
 * kwl_game_mode_tick reads it to give the input back once, after the cover
 * has gone; 0 while no game is covered.  Used by the main loop only.
 */
static int game_covered;

/*
 * Gives the game's window while the game mode holds: the window on top,
 * fullscreen and of a game's content type, outside the login and lock
 * screens; NULL otherwise.
 */
struct kwl_object *
kwl_game_mode_window(
	struct kwl_server *server)
{
	struct kwl_object *top;

	/* The login and the lock screen have the screen, whatever is below them. */
	if (server->greeter || server->locked)
		return NULL;

	/* The window on top. */
	top = kwl_top_window(server);
	if (top == NULL)
		return NULL;

	/* A game's is fullscreen. */
	if (!top->fullscreen)
		return NULL;

	/* A video's fullscreen window keeps the edges' gestures. */
	if (top->content_type != KWL_SCANOUT_CONTENT_GAME)
		return NULL;

	/* Succeeded: the game's window. */
	return top;
}

/* Tells whether a game has the screen. */
int
kwl_game_mode_on(
	struct kwl_server *server)
{
	struct kwl_object *window;

	/* The game's window, if there is one. */
	window = kwl_game_mode_window(server);
	if (window == NULL)
		return 0;

	/* Succeeded: the game mode holds. */
	return 1;
}

/* Tells whether the screen's edges and corners are a game's: while it has the screen and nothing covers it. */
int
kwl_game_mode_edges_off(
	struct kwl_server *server)
{
	unsigned covers;
	int on;

	/* Without a game the edges have their gestures. */
	on = kwl_game_mode_on(server);
	if (!on)
		return 0;

	/* App Home and Wiseview keep their own edges, so that a finger closes them. */
	covers = kwl_glass_covers(server);
	if (covers != 0U)
		return 0;

	/* Succeeded: the edges are the game's. */
	return 1;
}

/* Tells whether App Home or Wiseview covers a game, which then gets no input; remembers the answer for kwl_game_mode_tick. */
int
kwl_game_mode_covered(
	struct kwl_server *server)
{
	unsigned covers;
	int on;

	/* Only a game is taken off the input by what covers it. */
	game_covered = 0;
	on = kwl_game_mode_on(server);
	if (!on)
		return 0;

	/* Nothing over it. */
	covers = kwl_glass_covers(server);
	if (covers == 0U)
		return 0;

	/* Succeeded: the game is covered. */
	game_covered = 1;
	return 1;
}

/* Gives the input back once what covered a game has gone, or once the game went away under it. */
void
kwl_game_mode_tick(
	struct kwl_server *server)
{
	struct kwl_object *top;
	int covered;

	/* Only a game that was covered waits for its input. */
	if (!game_covered)
		return;

	/* It is still covered. */
	covered = kwl_game_mode_covered(server);
	if (covered)
		return;

	/* The window in front now gets the keyboard, before this pass's ticks look at the focus; one that went away is not named. */
	top = kwl_top_window(server);
	server->front_surface = kwl_desktop_front(server, top);
	kwl_seat_focus(server);
}
