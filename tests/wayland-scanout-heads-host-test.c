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

#include "userland/desktop/wayland/scanout.c"

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

/* The compositor, its record, and the game's window with its image and its game object. */
static struct kwl_server server;
static struct kwl_compose compose;
static struct kwl_object window;
static struct kwl_object image;
static struct kwl_object game;

/* The changes of the display begun, and the game chains given back. */
static unsigned entries;
static unsigned releases;

static void check(int condition, const char *scene, const char *name);
static void pass(const char *scene, unsigned enters);

int
main(
	void)
{
	static struct kwl_game_chain chain;
	int hidden;
	int direct;

	/* A game that fills the only display, whose chain fits the display's. */
	server.compose = &compose;
	server.width = 1920U;
	server.height = 1080U;
	server.scale120 = KWL_SCALE_ONE;
	server.pointer_output = KWL_PLANE_ANCHOR;
	compose.lendable = 1U;
	compose.output_open = 1U;
	compose.mode_width = 1920U;
	compose.mode_height = 1080U;
	compose.display_mode = KWL_DISPLAYS_EXTENDED;
	window.kind = KWL_SURFACE;
	window.fullscreen = 1U;
	window.content_type = KWL_SCANOUT_CONTENT_GAME;
	window.current = &image;
	window.game_object = &game;
	game.game_count = 3U;
	game.game_width = 1920U;
	game.game_height = 1080U;
	game.game_format = (uint32_t)VK_FORMAT_B8G8R8A8_UNORM;
	game.game_usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
	scanout_started = 1U;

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

/* Counts a check, and says one that failed. */
static void
check(
	int condition,
	const char *scene,
	const char *name)
{
	/* One more check. */
	checks++;
	if (condition)
		return;

	/* It failed. */
	failures++;
	printf("FAIL %s: %s\n", scene, name);
}

/* Runs a pass in window mode, and checks whether it enters the game mode (enters). */
static void
pass(
	const char *scene,
	unsigned enters)
{
	int direct;

	/* The pass, which window mode draws either way. */
	entries = 0U;
	direct = kwl_scanout_pass(&server, &window);
	check(direct == 0, scene, "window mode draws the pass");
	check(entries == enters, scene, enters ? "the game mode is entered" : "the game mode is not entered");

	/* The entry's change is not run here. */
	server.scanout_entering = NULL;
}

/* A change of the display begins (counted, not run). */
int
kwl_display_begin(
	struct kwl_server *owner,
	kwl_display_fn *parked,
	void *context)
{
	(void)owner;
	(void)parked;
	(void)context;
	entries++;
	return 0;
}

/* A game chain is given back (counted). */
void
kwl_display_scanout_close(
	struct kwl_server *owner,
	struct kwl_game_chain *chain,
	kwl_display_fn *then,
	void *context)
{
	(void)owner;
	(void)chain;
	(void)then;
	(void)context;
	releases++;
}

/* The pointer has been still for long. */
uint64_t
kwl_milliseconds(
	void)
{
	return 100000U;
}

/* The window fills the output. */
void
kwl_surface_size(
	const struct kwl_object *surface,
	uint32_t *width,
	uint32_t *height)
{
	(void)surface;
	*width = server.width;
	*height = server.height;
}

/* The window's output. */
unsigned
kwl_window_output(
	struct kwl_object *surface)
{
	return surface->output;
}

/* The game is the window on top, and in front. */
struct kwl_object *
kwl_top_window(
	struct kwl_server *owner)
{
	(void)owner;
	return &window;
}

/* The desktop is not in front of the window. */
struct kwl_object *
kwl_desktop_front(
	struct kwl_server *owner,
	struct kwl_object *top)
{
	(void)owner;
	return top;
}

/* The input's focus is not looked at here. */
void
kwl_seat_focus(
	struct kwl_server *owner)
{
	(void)owner;
}

/* The game object's withdrawal reaches no client here. */
int
kwl_game_send_withdraw(
	struct kwl_object *object,
	uint32_t serial)
{
	(void)object;
	(void)serial;
	return 0;
}

/* No video is on the overlay plane. */
int
kwl_overlay_quiesce(
	struct kwl_server *owner,
	enum kwl_overlay_why why,
	uint64_t now_ms)
{
	(void)owner;
	(void)why;
	(void)now_ms;
	return 1;
}

/* No change of the display runs, and nothing is drawn over the window. */
int kwl_display_busy(struct kwl_server *owner) { (void)owner; return 0; }
int kwl_shot_waiting(void) { return 0; }
int kwl_screenshot_waiting(void) { return 0; }
int kwl_record_wants_frames(void) { return 0; }
int kwl_glass_overlay(struct kwl_server *owner) { (void)owner; return 0; }
int kwl_menu_is_open(void) { return 0; }
int kwl_network_is_open(void) { return 0; }
int kwl_bluetooth_is_open(void) { return 0; }
int kwl_cloud_is_open(void) { return 0; }
int kwl_power_menu_is_open(void) { return 0; }
int kwl_bluetooth_ask_showing(void) { return 0; }
int kwl_volume_is_open(void) { return 0; }
int kwl_status_panel_is_open(void) { return 0; }
int kwl_record_panel_showing(void) { return 0; }
int kwl_power_dialog_showing(struct kwl_server *owner) { (void)owner; return 0; }
int kwl_system_dialog_showing(void) { return 0; }
int32_t kwl_plain_bar_top(const struct kwl_server *owner) { (void)owner; return 0; }
