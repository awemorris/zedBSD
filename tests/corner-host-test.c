/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the top corners' gesture while App Home shows
 * (userland/desktop/wayland/corner.c).
 *
 * It checks that, while App Home shows, is opening or is closing, a press,
 * the motion and the release in either corner are not the gesture's (they go
 * on to Home), so that nothing is closed, started or toggled by them; that
 * with Home closed the top-left corner's drag along the diagonal still
 * brings the browser (the target's name is what Home's dismissal is told) and
 * the top-right corner's Notes, and the top-left corner's tap still toggles
 * Home once;
 * and that the touch which follows a touchpad's tap at once (the tap's drag
 * that begins at the corner the tap opened Home from) is not taken either;
 * and that over a fullscreen game neither corner's press is the gesture's.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/wayland -no-pie -Wl,--unresolved-symbols=ignore-all \
 *    tests/corner-host-test.c userland/desktop/wayland/game-mode.c \
 *    -o <out> && <out>
 */

#include "userland/desktop/wayland/corner.c"

#include <assert.h>
#include <stdlib.h>

/* The simulated App Home: how far it shows, where it goes, and what was done to it. */
static float stub_progress;
static float stub_home_to;
static unsigned stub_dismiss;
static char stub_dismiss_via[32];
static unsigned stub_toggle;
static unsigned stub_spawn;
static unsigned stub_open_menu;

/* The compositor's clock, in milliseconds. */
static uint64_t stub_clock;

/* The corners' places on a 1920 by 1080 output. */
#define SCREEN_WIDTH	1920
#define LEFT_X		4
#define RIGHT_X		(SCREEN_WIDTH - 4)
#define CORNER_Y	4

/* Every program the gesture may start is found. */
int
access(const char *path, int mode)
{
	(void)path;
	(void)mode;
	return 0;
}

float
kwl_home_progress(struct kwl_server *server)
{
	(void)server;
	return stub_progress;
}

void
kwl_home_dismiss(struct kwl_server *server, const char *via)
{
	(void)server;
	stub_dismiss++;
	snprintf(stub_dismiss_via, sizeof(stub_dismiss_via), "%s", via);
	stub_progress = 0.0f;
	stub_home_to = 0.0f;
}

void
kwl_home_toggle(struct kwl_server *server, const char *via)
{
	(void)server;
	(void)via;
	stub_toggle++;

	/* A tap opens App Home from closed: it is opening at once. */
	stub_home_to = 1.0f;
	server->home_to = stub_home_to;
}

int
kwl_glass_bar_control_at(struct kwl_server *server, int32_t x, int32_t y)
{
	(void)server;
	(void)x;
	(void)y;
	return 0;
}

int
kwl_network_is_open(void)
{
	return stub_open_menu;
}

int
kwl_cloud_is_open(void)
{
	return 0;
}

int
kwl_bluetooth_is_open(void)
{
	return 0;
}

int
kwl_power_menu_is_open(void)
{
	return 0;
}

int
kwl_status_panel_is_open(void)
{
	return 0;
}

int
kwl_menu_is_open(void)
{
	return 0;
}

uint64_t
kwl_milliseconds(void)
{
	return stub_clock;
}

int
kwl_spawn(struct kwl_server *server, const char *command, kwl_spawn_fn done, void *context)
{
	(void)server;
	(void)command;
	(void)done;
	(void)context;
	stub_spawn++;
	return 0;
}

void
kwl_timer_init(struct kwl_timer *timer, const char *name, void (*fire)(void *context, struct kwl_timer *timer))
{
	(void)name;
	timer->fire = fire;
}

void
kwl_timer_set(struct kwl_server *server, struct kwl_timer *timer, uint64_t when)
{
	(void)server;
	(void)timer;
	(void)when;
}

void
kwl_timer_wake_at(struct kwl_server *server, struct kwl_timer *timer, const char *name, uint64_t when)
{
	(void)server;
	(void)timer;
	(void)name;
	(void)when;
}

void
kwl_glass_raise(struct kwl_server *server, struct kwl_object *surface)
{
	(void)server;
	(void)surface;
}

int
kwl_window_enter_fullscreen(struct kwl_object *surface)
{
	(void)surface;
	return 0;
}

/* The drawing of the hint is not what is checked here. */
void
glass_shape_init(struct glass_shape *shape, float x, float y, float width, float height)
{
	(void)shape;
	(void)x;
	(void)y;
	(void)width;
	(void)height;
}

void
glass_shape_draw(struct kwl_server *server, struct kwl_list *command, const struct glass_shape *shape)
{
	(void)server;
	(void)command;
	(void)shape;
}

int32_t
glass_text_width(struct kwl_server *server, enum glass_size size, const char *text)
{
	(void)server;
	(void)size;
	(void)text;
	return 0;
}

void
glass_draw_text(struct kwl_server *server, struct kwl_list *command, enum glass_size size, int32_t x, int32_t baseline, const char *text, int32_t limit, const float *color)
{
	(void)server;
	(void)command;
	(void)size;
	(void)x;
	(void)baseline;
	(void)text;
	(void)limit;
	(void)color;
}

/* The window on top: none, but in the game's case. */
static struct kwl_object stub_game;
static struct kwl_object *stub_top;

struct kwl_object *
kwl_top_window(struct kwl_server *server)
{
	(void)server;
	return stub_top;
}

/* Nothing covers the desktop. */
unsigned
kwl_glass_covers(struct kwl_server *server)
{
	(void)server;
	return 0U;
}

static struct kwl_server server;

/* Puts App Home in a state and clears what was counted. */
static void
home_state(float progress, float to)
{
	stub_progress = progress;
	stub_home_to = to;
	server.home_to = to;
	stub_dismiss = 0;
	stub_dismiss_via[0] = '\0';
	stub_toggle = 0;
	stub_spawn = 0;
	memset(&corner, 0, sizeof(corner));
}

/* Moves the pointer, the way the input handlers do before telling the gesture. */
static void
point(int32_t x, int32_t y, uint32_t time, enum kwl_contact_source source)
{
	server.pointer_x = x;
	server.pointer_y = y;
	server.input_time = time;
	server.shell_source = source;
}

/*
 * A left button's press at (x, y), the pointer moved in frames to
 * (to_x, to_y) over elapsed milliseconds, and the release there.  Returns
 * the number of the calls the gesture took.
 */
static unsigned
drag(int32_t x, int32_t y, int32_t to_x, int32_t to_y, uint32_t frames, uint32_t elapsed, enum kwl_contact_source source)
{
	unsigned taken;
	uint32_t index;
	uint32_t time;
	int32_t px;
	int32_t py;
	int result;

	taken = 0;
	time = 1000U;
	server.buttons_down = 1U;

	/* The press. */
	point(x, y, time, source);
	result = kwl_corner_button(&server, KWL_BUTTON_LEFT, 1U);
	taken += (unsigned)(result != 0);

	/* The motion. */
	for (index = 1U; index <= frames; index++) {
		px = x + (to_x - x) * (int32_t)index / (int32_t)frames;
		py = y + (to_y - y) * (int32_t)index / (int32_t)frames;
		time = 1000U + elapsed * index / frames;
		point(px, py, time, source);
		stub_clock = time;
		result = kwl_corner_motion(&server);
		taken += (unsigned)(result != 0);
	}

	/* The release. */
	point(to_x, to_y, 1000U + elapsed, source);
	server.buttons_down = 0U;
	result = kwl_corner_button(&server, KWL_BUTTON_LEFT, 0U);
	taken += (unsigned)(result != 0);
	return taken;
}

int
main(void)
{
	unsigned taken;

	server.width = SCREEN_WIDTH;
	server.height = 1080U;
	stub_clock = 1000U;

	/* (a) App Home open: the top-left corner's press, motion and release are Home's. */
	home_state(1.0f, 1.0f);
	taken = drag(LEFT_X, CORNER_Y, 600, 400, 10U, 200U, KWL_CONTACT_POINTER);
	assert(taken == 0U);
	assert(stub_dismiss == 0U);
	assert(stub_spawn == 0U);
	assert(stub_toggle == 0U);

	/* (b) The top-right corner too. */
	home_state(1.0f, 1.0f);
	taken = drag(RIGHT_X, CORNER_Y, 1300, 400, 10U, 200U, KWL_CONTACT_POINTER);
	assert(taken == 0U);
	assert(stub_dismiss == 0U);
	assert(stub_spawn == 0U);
	assert(stub_toggle == 0U);

	/* (c) App Home opening (not yet shown) and closing (still shown) are Home's too. */
	home_state(0.3f, 1.0f);
	taken = drag(LEFT_X, CORNER_Y, 600, 400, 10U, 200U, KWL_CONTACT_POINTER);
	assert(taken == 0U);
	assert(stub_dismiss == 0U);
	assert(stub_spawn == 0U);
	home_state(0.0f, 1.0f);
	taken = drag(RIGHT_X, CORNER_Y, 1300, 400, 10U, 200U, KWL_CONTACT_POINTER);
	assert(taken == 0U);
	assert(stub_dismiss == 0U);
	assert(stub_spawn == 0U);
	home_state(0.5f, 0.0f);
	taken = drag(LEFT_X, CORNER_Y, 600, 400, 10U, 200U, KWL_CONTACT_POINTER);
	assert(taken == 0U);
	assert(stub_dismiss == 0U);
	assert(stub_spawn == 0U);
	assert(stub_toggle == 0U);

	/* (d) App Home closed: the top-left corner's drag to the bottom right starts the browser (Home has nothing to close). */
	home_state(0.0f, 0.0f);
	taken = drag(LEFT_X, CORNER_Y, 400, 400, 10U, 200U, KWL_CONTACT_POINTER);
	assert(taken == 12U);
	assert(stub_dismiss == 1U);
	assert(strcmp(stub_dismiss_via, "browser") == 0);
	assert(stub_spawn == 1U);
	assert(stub_toggle == 0U);

	/* The top-right corner's drag to the bottom left brings Notes. */
	home_state(0.0f, 0.0f);
	taken = drag(RIGHT_X, CORNER_Y, SCREEN_WIDTH - 400, 400, 10U, 200U, KWL_CONTACT_POINTER);
	assert(taken == 12U);
	assert(strcmp(stub_dismiss_via, "notes") == 0);
	assert(stub_spawn == 1U);

	/* (e) App Home closed: the top-left corner's tap (no movement) toggles Home once. */
	home_state(0.0f, 0.0f);
	taken = drag(LEFT_X, CORNER_Y, LEFT_X, CORNER_Y, 1U, 50U, KWL_CONTACT_POINTER);
	assert(taken == 3U);
	assert(stub_toggle == 1U);
	assert(stub_dismiss == 0U);
	assert(stub_spawn == 0U);

	/*
	 * (f) A touchpad's tap opens Home; the touch that follows 120 ms later
	 * is a tap's drag that begins at the tap's place (the corner) and moves
	 * 25 frames to the bottom right.  Home is opening, so it is not the gesture's.
	 */
	home_state(0.0f, 0.0f);
	taken = drag(LEFT_X, CORNER_Y, LEFT_X, CORNER_Y, 1U, 50U, KWL_CONTACT_POINTER);
	assert(taken == 3U);
	assert(stub_toggle == 1U);
	assert(server.home_to > 0.0f);
	stub_clock += 120U;
	taken = drag(LEFT_X, CORNER_Y, 600, 400, 25U, 300U, KWL_CONTACT_POINTER);
	assert(taken == 0U);
	assert(stub_toggle == 1U);
	assert(stub_dismiss == 0U);
	assert(stub_spawn == 0U);

	/* The same when Home has shown already (the drag after the opening has ended). */
	stub_progress = 1.0f;
	taken = drag(LEFT_X, CORNER_Y, 600, 400, 25U, 300U, KWL_CONTACT_POINTER);
	assert(taken == 0U);
	assert(stub_toggle == 1U);
	assert(stub_dismiss == 0U);
	assert(stub_spawn == 0U);

	/* The touch and the pen follow the same rule. */
	home_state(1.0f, 1.0f);
	taken = drag(LEFT_X, CORNER_Y, 600, 400, 10U, 200U, KWL_CONTACT_TOUCH);
	assert(taken == 0U);
	taken = drag(RIGHT_X, CORNER_Y, 1300, 400, 10U, 200U, KWL_CONTACT_PEN);
	assert(taken == 0U);
	assert(stub_dismiss == 0U);
	assert(stub_spawn == 0U);

	/* (g) A fullscreen game's corners are its window's: a drag and a tap in them are not the gesture's. */
	stub_game.fullscreen = 1U;
	stub_game.content_type = 3U;
	stub_top = &stub_game;
	home_state(0.0f, 0.0f);
	taken = drag(LEFT_X, CORNER_Y, 400, 400, 10U, 200U, KWL_CONTACT_TOUCH);
	assert(taken == 0U);
	taken = drag(RIGHT_X, CORNER_Y, SCREEN_WIDTH - 400, 400, 10U, 200U, KWL_CONTACT_POINTER);
	assert(taken == 0U);
	taken = drag(LEFT_X, CORNER_Y, LEFT_X, CORNER_Y, 1U, 50U, KWL_CONTACT_POINTER);
	assert(taken == 0U);
	assert(stub_toggle == 0U);
	assert(stub_dismiss == 0U);
	assert(stub_spawn == 0U);

	printf("corner-host-test: PASS\n");
	return 0;
}
