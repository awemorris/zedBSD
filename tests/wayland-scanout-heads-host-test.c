/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the game mode beside other displays
 * (userland/desktop/wayland/scanout.c, scanout-rules.c).
 *
 * The composed frames draw every other display, and entering the game mode
 * closes them.  It checks that a fullscreen game on the only display goes
 * straight to it; that with a display open beside it, extended or mirrored
 * or changing its mode, nothing is entered; that a display whose cable went
 * does not hold the game back; that an entry waits while the displays are
 * being read or their follow is owed; that a display that opens in the game
 * mode ends it; and that the game hides the cursor on its own display only.
 */

#include "tests/wayland-scanout-host.h"

int
main(
	void)
{
	static struct kwl_game_chain chain;
	int hidden;
	int direct;

	/* A game that fills the only display, whose chain fits the display's. */
	scene_start();

	/* The game's display alone: straight, in either mode. */
	pass("one display", 1U);
	compose.display_mode = KWL_DISPLAYS_MIRROR;
	pass("mirror chosen, one display", 1U);

	/* Another display shows the desktop: composed, so that it keeps its picture. */
	compose.heads[1].open = 1U;
	pass("mirror", 0U);
	compose.display_mode = KWL_DISPLAYS_EXTENDED;
	pass("extended", 0U);
	window.content_type = KWL_SCANOUT_CONTENT_VIDEO;
	pass("extended, a video", 0U);
	window.content_type = KWL_SCANOUT_CONTENT_GAME;

	/* One changing its mode comes back; one whose cable went does not. */
	compose.heads[1].lost = 1U;
	compose.heads[1].retiming = 1U;
	pass("a display changing its mode", 0U);
	compose.heads[1].retiming = 0U;
	pass("a display gone", 1U);
	memset(&compose.heads[1], 0, sizeof(compose.heads[1]));

	/* The displays not settled yet: a later pass enters. */
	compose.follow_pending = 1U;
	pass("a follow owed", 0U);
	compose.follow_pending = 0U;
	compose.listing = 1U;
	pass("the displays being read", 0U);
	compose.listing = 0U;
	pass("the displays settled", 1U);

	/* In the game mode: it goes on alone, and ends as another display opens. */
	chain.flight = -1;
	chain.shown = 1U;
	server.scanout = &chain;
	server.scanout_surface = &window;
	compose.output_open = 0U;
	direct = kwl_scanout_pass(&server, &window);
	check(direct == 1 && server.scanout == &chain, "game mode", "it goes on");
	compose.heads[0].open = 1U;
	direct = kwl_scanout_pass(&server, &window);
	check(direct == 0 && server.scanout == NULL && releases == 1U, "game mode, a display opened", "it ends");
	check(server.scanout_reason == KWL_SCANOUT_HEADS, "game mode, a display opened", "the reason");

	/* The game hides the cursor on its own display only. */
	hidden = kwl_scanout_cursor_hidden(&server);
	check(hidden == 1, "the pointer on the game", "no cursor");
	server.pointer_output = 1U;
	hidden = kwl_scanout_cursor_hidden(&server);
	check(hidden == 0, "the pointer on another display", "its cursor shows");
	window.output = 1U;
	hidden = kwl_scanout_cursor_hidden(&server);
	check(hidden == 1, "the game on that display too", "no cursor");

	/* The result. */
	printf("wayland-scanout-heads-host-test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;
	return 0;
}
