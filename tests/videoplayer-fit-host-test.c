/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks where Video Player puts a picture and its bar of controls, with
 * vp_fit(), vp_stage_height() and vp_double_click() cut out of main.c and
 * libkeiland's canvas.
 *
 * In a window the bar stands along the bottom edge: the picture's room ends
 * on the very row where the canvas starts drawing the bar, and the picture
 * never goes past it, at every scale and window height tried.  In full
 * screen the picture has the whole window.  A double click on the bar while
 * it shows is not the picture's.
 *
 *     videoplayer-fit-host-test
 *
 * Ends with "videoplayer-fit-host-test: PASS" or "... FAIL".
 */

#include "userland/desktop/videoplayer/videoplayer.h"

#include <keiland/keiland.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The cut-out functions of main.c, declared as main.c declares them. */
struct vp_player;
static double vp_units(unsigned scale, double pixels);
static void vp_logical_size(struct vp_player *player);
static int vp_bar_docked(struct vp_player *player);
static uint32_t vp_bar_top(struct vp_player *player);
static uint32_t vp_stage_height(struct vp_player *player);
static int vp_bar_visible(struct vp_player *player, uint64_t now_us);
static int vp_fit(struct vp_player *player, struct app_frame *picture, int *x, int *y, int *width, int *height);
static int vp_double_click(struct vp_player *player, const struct kl_window_event *event, uint64_t now);

#include "vp-fit.inc"

/* The largest window drawn to find the bar's row. */
#define TEST_MAX_WIDTH	1920
#define TEST_MAX_HEIGHT	1300

/* A picture's shape, which app_frame_size() and app_frame_aspect() tell. */
struct shape {
	int width;
	int height;
};

/* Whether the test's window is in full screen, the picture shown, and the checks that failed. */
static int test_fullscreen;
static struct shape test_shape;
static int test_failures;

/* The canvas's pixels. */
static uint32_t test_pixels[TEST_MAX_WIDTH * TEST_MAX_HEIGHT];

static void expect(int good, const char *name, unsigned width, unsigned height, unsigned scale);
static void player_make(struct vp_player *player, unsigned width, unsigned height, unsigned scale);
static uint32_t drawn_bar_row(struct vp_player *player);
static void check_window(unsigned width, unsigned height, unsigned scale);
static void check_full_screen(unsigned width, unsigned height, unsigned scale);
static void check_low_window(void);
static int press(struct vp_player *player, double x, double y, uint64_t now);
static void check_double_click(void);

/* Runs every case. */
int
main(void)
{
	static const unsigned scales[] = { 96U, 120U, 144U, 192U };
	static const struct shape shapes[] = { { 1920, 1080 }, { 640, 480 }, { 1080, 1920 } };
	static const unsigned sizes[][2] = { { 960U, 596U }, { 1280U, 720U }, { 1920U, 1136U } };
	static struct vp_player player;
	size_t scale;
	size_t shape;
	size_t size;
	unsigned height;
	int x;
	int y;
	int width;
	int tall;
	int fitted;

	/* Each window, scale and shape, in a window and in full screen. */
	for (size = 0; size < sizeof(sizes) / sizeof(sizes[0]); size++) {
		for (scale = 0; scale < sizeof(scales) / sizeof(scales[0]); scale++) {
			for (shape = 0; shape < sizeof(shapes) / sizeof(shapes[0]); shape++) {
				test_shape = shapes[shape];
				check_window(sizes[size][0], sizes[size][1], scales[scale]);
				check_full_screen(sizes[size][0], sizes[size][1], scales[scale]);
			}
		}
	}

	/* Every window height from 300 to 1300 at the scales whose bar falls between pixels. */
	test_shape = shapes[0];
	for (height = 300U; height <= TEST_MAX_HEIGHT; height++) {
		check_window(640U, height, 120U);
		check_window(640U, height, 144U);
	}

	/* The window the player opens: a 16:9 picture is 960x540 above the bar. */
	test_fullscreen = 0;
	test_shape = shapes[0];
	player_make(&player, 960U, 596U, 96U);
	fitted = vp_fit(&player, NULL, &x, &y, &width, &tall);
	expect(fitted && x == 0 && y == 0 && width == 960 && tall == 540, "the opening window holds 960x540", 960U, 596U, 96U);
	expect(vp_stage_height(&player) == 540U, "the opening window's room is 540", 960U, 596U, 96U);

	/* A 16:9 picture fills a 16:9 screen. */
	test_fullscreen = 1;
	player_make(&player, 1920U, 1080U, 96U);
	fitted = vp_fit(&player, NULL, &x, &y, &width, &tall);
	expect(fitted && x == 0 && y == 0 && width == 1920 && tall == 1080, "full screen is filled", 1920U, 1080U, 96U);

	/* A window lower than the bar, and double clicks. */
	check_low_window();
	check_double_click();
	kl_canvas_release(&player.canvas);

	/* The result. */
	if (test_failures != 0) {
		printf("videoplayer-fit-host-test: FAIL (%d)\n", test_failures);
		return 1;
	}

	/* Succeeded: every case. */
	printf("videoplayer-fit-host-test: PASS\n");
	return 0;
}

/* Counts a check that failed, naming the first few. */
static void
expect(
	int good,
	const char *name,
	unsigned width,
	unsigned height,
	unsigned scale)
{
	if (good)
		return;
	test_failures++;
	if (test_failures <= 10)
		printf("FAIL %s at %ux%u scale %u\n", name, width, height, scale);
}

/* Makes a player of a window of that size and scale, paused. */
static void
player_make(
	struct vp_player *player,
	unsigned width,
	unsigned height,
	unsigned scale)
{
	int status;

	/* The canvas of the case before goes with its record. */
	kl_canvas_release(&player->canvas);
	memset(player, 0, sizeof(*player));
	player->width = width;
	player->height = height;
	player->scale = scale;
	player->media.state = VP_PAUSED;
	status = kl_canvas_init(&player->canvas, test_pixels, (size_t)width, (int)width, (int)height);
	if (status != 0)
		exit(2);
	kl_canvas_set_scale(&player->canvas, scale);
	vp_logical_size(player);
}

/* Gives the first pixel row the canvas paints of the bar's rectangle (the window's height when none). */
static uint32_t
drawn_bar_row(
	struct vp_player *player)
{
	struct kl_rect bar;
	uint32_t row;

	memset(test_pixels, 0, (size_t)player->width * player->height * sizeof(test_pixels[0]));
	bar.x = 0;
	bar.y = (int)player->logical_height - VP_BAR_HEIGHT;
	bar.width = (int)player->logical_width;
	bar.height = VP_BAR_HEIGHT;
	kl_canvas_fill(&player->canvas, &bar, KL_RGB(0xffffff));
	for (row = 0U; row < player->height; row++) {
		if (test_pixels[(size_t)row * player->width] != 0U)
			return row;
	}
	return player->height;
}

/* A window: the room ends on the bar's first row, and the picture stays in it, as large as it fits, in the middle. */
static void
check_window(
	unsigned width,
	unsigned height,
	unsigned scale)
{
	static struct vp_player player;
	uint32_t bar;
	uint32_t room;
	uint32_t band;
	int x;
	int y;
	int wide;
	int tall;
	int fitted;

	test_fullscreen = 0;
	player_make(&player, width, height, scale);
	bar = drawn_bar_row(&player);
	room = vp_stage_height(&player);
	band = vp_bar_top(&player);
	expect(room == bar, "the room ends on the bar's first row", width, height, scale);
	expect(band <= bar && bar - band <= 1U, "the band starts at the bar or a row above", width, height, scale);

	fitted = vp_fit(&player, NULL, &x, &y, &wide, &tall);
	expect(fitted, "the picture shows", width, height, scale);
	if (!fitted)
		return;
	expect((uint32_t)(y + tall) <= bar, "the picture ends above the bar", width, height, scale);
	expect(x >= 0 && y >= 0 && x + wide <= (int)width, "the picture is in the window", width, height, scale);
	expect(wide == (int)width || tall == (int)room, "the picture is as large as the room takes", width, height, scale);
	expect(x == ((int)width - wide) / 2 && y == ((int)room - tall) / 2, "the picture is in the middle of the room", width, height, scale);
}

/* Full screen: the picture has the whole window. */
static void
check_full_screen(
	unsigned width,
	unsigned height,
	unsigned scale)
{
	static struct vp_player player;
	int x;
	int y;
	int wide;
	int tall;
	int fitted;

	test_fullscreen = 1;
	player_make(&player, width, height, scale);
	expect(vp_stage_height(&player) == height, "full screen's room is the window", width, height, scale);

	fitted = vp_fit(&player, NULL, &x, &y, &wide, &tall);
	expect(fitted, "the picture shows in full screen", width, height, scale);
	if (!fitted)
		return;
	expect(wide == (int)width || tall == (int)height, "the picture is as large as the screen takes", width, height, scale);
	expect(x == ((int)width - wide) / 2 && y == ((int)height - tall) / 2, "the picture is in the middle of the screen", width, height, scale);
}

/* A window no higher than the bar has no room and shows no picture. */
static void
check_low_window(void)
{
	static const unsigned scales[] = { 96U, 144U };
	static struct vp_player player;
	size_t scale;
	int x;
	int y;
	int wide;
	int tall;
	int fitted;

	test_fullscreen = 0;
	for (scale = 0; scale < sizeof(scales) / sizeof(scales[0]); scale++) {
		player_make(&player, 640U, 40U, scales[scale]);
		expect(vp_stage_height(&player) == 0U, "a low window has no room", 640U, 40U, scales[scale]);
		expect(vp_bar_top(&player) == 0U, "a low window is all band", 640U, 40U, scales[scale]);
		fitted = vp_fit(&player, NULL, &x, &y, &wide, &tall);
		expect(!fitted, "a low window shows no picture", 640U, 40U, scales[scale]);
	}
}

/* Presses the left button at a place in pixels and tells whether it made a double click. */
static int
press(
	struct vp_player *player,
	double x,
	double y,
	uint64_t now)
{
	struct kl_window_event event;

	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_BUTTON;
	event.code = KL_BUTTON_LEFT;
	event.pressed = 1;
	event.x = x;
	event.y = y;
	return vp_double_click(player, &event, now);
}

/* A double click toggles full screen on the picture, never on the bar while it shows. */
static void
check_double_click(void)
{
	static struct vp_player player;
	int first;
	int second;

	/* In a window: two presses on the picture, then two on the bar. */
	test_fullscreen = 0;
	player_make(&player, 960U, 596U, 96U);
	first = press(&player, 100.0, 100.0, 1000000U);
	second = press(&player, 100.0, 100.0, 1100000U);
	expect(!first && second, "a double click on the picture", 960U, 596U, 96U);
	first = press(&player, 400.0, 560.0, 2000000U);
	second = press(&player, 400.0, 560.0, 2100000U);
	expect(!first && !second, "no double click on a window's bar", 960U, 596U, 96U);

	/* At 150 % the bar's rows are 810 to 893: its upper part is the bar, the row above it the picture. */
	player_make(&player, 960U, 894U, 144U);
	first = press(&player, 400.0, 811.0, 3000000U);
	second = press(&player, 400.0, 811.0, 3100000U);
	expect(!first && !second, "no double click on the bar at 150 %", 960U, 894U, 144U);
	first = press(&player, 400.0, 808.0, 4000000U);
	second = press(&player, 400.0, 808.0, 4100000U);
	expect(!first && second, "a double click just above the bar at 150 %", 960U, 894U, 144U);

	/* In full screen and paused the bar stays, though its time is over: no double click on it. */
	test_fullscreen = 1;
	player_make(&player, 1920U, 1080U, 96U);
	player.media.state = VP_PAUSED;
	player.bar_until = 1000000U;
	first = press(&player, 400.0, 1050.0, 5000000U);
	second = press(&player, 400.0, 1050.0, 5100000U);
	expect(!first && !second, "no double click on a paused full screen's bar", 1920U, 1080U, 96U);

	/* Playing with the bar gone, the same place is the picture's. */
	player.media.state = VP_PLAYING;
	first = press(&player, 400.0, 1050.0, 6000000U);
	second = press(&player, 400.0, 1050.0, 6100000U);
	expect(!first && second, "a double click where the hidden bar was", 1920U, 1080U, 96U);
}

/* The test's window is as the case says. */
int
kl_window_fullscreen(
	const struct kl_window *window)
{
	(void)window;
	return test_fullscreen;
}

/* One thread: no lock to take. */
void
kl_mutex_lock(
	struct kl_mutex *mutex)
{
	(void)mutex;
}

/* One thread: no lock to leave. */
void
kl_mutex_unlock(
	struct kl_mutex *mutex)
{
	(void)mutex;
}

/* The picture's size is the case's shape. */
void
app_frame_size(
	const struct app_frame *frame,
	int *width,
	int *height)
{
	(void)frame;
	*width = test_shape.width;
	*height = test_shape.height;
}

/* Square samples. */
void
app_frame_aspect(
	const struct app_frame *frame,
	int *num,
	int *den)
{
	(void)frame;
	*num = 1;
	*den = 1;
}
