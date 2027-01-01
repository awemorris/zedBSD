/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The common part of the host checks of the game mode
 * (userland/desktop/wayland/scanout.c, scanout-rules.c, viewport.c): a
 * compositor with one display and a fullscreen game, and the parts of the
 * compositor the game mode asks.  A test includes it once.
 */

#ifndef WAYLAND_SCANOUT_HOST_H
#define WAYLAND_SCANOUT_HOST_H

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

/* Whether a menu of the compositor is open. */
static int menu_open;

static void scene_start(void);
static void check(int condition, const char *scene, const char *name);
static void pass(const char *scene, unsigned enters);

/* Sets a game that fills the only display, whose chain fits the display's, at 100 %. */
static void
scene_start(
	void)
{
	/* The display, of 1920 by 1080 pixels. */
	server.compose = &compose;
	server.width = 1920U;
	server.height = 1080U;
	server.pixel_width = 1920U;
	server.pixel_height = 1080U;
	server.scale120 = KWL_SCALE_ONE;
	server.pointer_output = KWL_PLANE_ANCHOR;
	compose.lendable = 1U;
	compose.output_open = 1U;
	compose.mode_width = 1920U;
	compose.mode_height = 1080U;
	compose.display_mode = KWL_DISPLAYS_EXTENDED;

	/* The window, its image of the display's pixels and its chain. */
	window.kind = KWL_SURFACE;
	window.fullscreen = 1U;
	window.content_type = KWL_SCANOUT_CONTENT_GAME;
	window.current = &image;
	window.game_object = &game;
	image.gpu_width = 1920U;
	image.gpu_height = 1080U;
	game.game_count = 3U;
	game.game_width = 1920U;
	game.game_height = 1080U;
	game.game_format = (uint32_t)VK_FORMAT_B8G8R8A8_UNORM;
	game.game_usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
	scanout_started = 1U;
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

/* The image's size, as it was imported. */
void
kwl_buffer_size(
	const struct kwl_object *buffer,
	uint32_t *width,
	uint32_t *height)
{
	*width = buffer->gpu_width;
	*height = buffer->gpu_height;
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

/* A wait's timer is readied. */
void
kwl_timer_init(
	struct kwl_timer *timer,
	const char *name,
	kwl_timer_fire_fn *fire)
{
	(void)name;
	timer->fire = fire;
}

/* A wait's timer never fires here. */
void
kwl_timer_set(
	struct kwl_server *owner,
	struct kwl_timer *timer,
	uint64_t at_ms)
{
	(void)owner;
	(void)timer;
	(void)at_ms;
}

/* No change of the display runs, and nothing but a menu the check opens is drawn over the window. */
int kwl_display_busy(struct kwl_server *owner) { (void)owner; return 0; }
int kwl_shot_waiting(void) { return 0; }
int kwl_screenshot_waiting(void) { return 0; }
int kwl_record_wants_frames(void) { return 0; }
int kwl_glass_overlay(struct kwl_server *owner) { (void)owner; return 0; }
int kwl_menu_is_open(void) { return menu_open; }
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

#endif
