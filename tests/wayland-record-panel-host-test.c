/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the screen recording's panel and count
 * (userland/desktop/wayland/record-panel.c) with the recording, the drawing
 * and the desktop played by the test: where the panel and its parts are,
 * what it remembers, what a start asks for, the keys and buttons it takes,
 * when it closes, the count drawn, an area's cover, rectangle, cursor and
 * frame, and a window's cover, frame and choice.  A character of the test's
 * font is seven pixels wide.
 */

#include "record.h"
#include "record-window.h"
#include "compose.h"
#include "extras.h"
#include "glass.h"
#include "toplevel.h"

#include <keiland/keiland.h>

#include "userland/desktop/wayland/backend/keiland-backend.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The evdev keys the test presses. */
#define TEST_KEY_ESC		1U
#define TEST_KEY_A		30U
#define TEST_KEY_ENTER		28U
#define TEST_KEY_SHIFT		42U
#define TEST_KEY_KP_ENTER	96U
#define TEST_KEY_RIGHT		106U
#define TEST_KEY_DOWN		108U

/* The most texts one frame keeps. */
#define TEST_TEXTS		16U

/* The most filled rectangles one frame keeps. */
#define TEST_SOLIDS		64U

/* The checks made and failed. */
static unsigned checks;
static unsigned failed;

/* The desktop and the output. */
static struct kwl_server *server;
static struct kwl_compose *compose;

/* The recording, played. */
static unsigned phase;
static unsigned count_number;
static int available;
static unsigned probes;
static unsigned begins;
static unsigned cancels;
static struct kwl_record_choice begun;
static int area_recorded;
static VkRect2D recorded_area;
static uint32_t cursor;

/* The settings, the sound service, the dialogs and the bar, played. */
static int stored_sound;
static int stored_full;
static int stored_range;
static unsigned stores;
static unsigned sound_reachable;
static int dialog_showing;
static int fullscreen;
static int plain_bar;
static unsigned other_dismissals;

/* The window that may be chosen, played: where it is, its picture's size, what is kept, and what was put away. */
static struct kwl_object *window;
static struct kwl_object *kept_window;
static VkRect2D window_rect;
static VkExtent2D window_extent;
static int window_answer;
static unsigned home_dismissals;
static unsigned wiseview_closes;

/* What the last drawing drew. */
static char texts[TEST_TEXTS][96];
static int32_t text_x[TEST_TEXTS];
static int32_t text_y[TEST_TEXTS];
static unsigned text_count;
static unsigned solid_count;
static float circle[4];
static float solids[TEST_SOLIDS][4];

static void expect(int true_, const char *what);
static void reset(uint32_t width, uint32_t height);
static int press(int32_t x, int32_t y);
static int key(uint32_t code);
static void draw(void);
static int drawn(const char *text);
static void check_open(void);
static void check_choice(void);
static void check_outside(void);
static void check_keys(void);
static void check_refusals(void);
static void check_closing(void);
static void check_count(void);
static void check_area(void);
static void check_area_count(void);
static void check_area_running(void);
static void check_area_scaled(void);
static void check_window(void);
static void check_window_count(void);
static int solid(float x, float y, float width, float height);
static void motion(int32_t x, int32_t y);
static void choose_area(int32_t x, int32_t y);

/* Runs every check; 0 when all passed. */
int
main(void)
{
	server = calloc(1U, sizeof(*server));
	compose = calloc(1U, sizeof(*compose));
	window = calloc(1U, sizeof(*window));
	if (server == NULL || compose == NULL || window == NULL)
		return 1;
	(void)snprintf(window->title, sizeof(window->title), "A page of notes");
	server->compose = compose;
	server->glass = 1U;

	check_open();
	check_choice();
	check_outside();
	check_keys();
	check_refusals();
	check_closing();
	check_count();
	check_area();
	check_area_count();
	check_area_running();
	check_area_scaled();
	check_window();
	check_window_count();

	printf("wayland-record-panel-host-test: %s (%u checks, %u failed)\n", failed == 0U ? "PASS" : "FAIL", checks, failed);
	free(window);
	free(compose);
	free(server);
	return failed == 0U ? 0 : 1;
}

/* Counts one check and names a failed one. */
static void
expect(
	int true_,
	const char *what)
{
	checks++;
	if (!true_) {
		failed++;
		printf("FAIL %s\n", what);
	}
}

/* A desktop of the given size with nothing recorded and the panel closed. */
static void
reset(
	uint32_t width,
	uint32_t height)
{
	kwl_record_panel_dismiss(server, "test");
	server->width = width;
	server->height = height;
	server->greeter = 0U;
	server->locked = 0U;
	server->view_output = KWL_PLANE_ANCHOR;
	server->pointer_output = KWL_PLANE_ANCHOR;
	compose->target_width = width;
	compose->target_height = height;
	compose->readback = 1U;
	phase = KWL_RECORD_IDLE;
	count_number = 0U;
	available = 1;
	probes = 0U;
	begins = 0U;
	cancels = 0U;
	memset(&begun, 0, sizeof(begun));
	stored_sound = -1;
	stored_full = -1;
	stored_range = -1;
	area_recorded = 0;
	cursor = 0U;
	server->modifiers = 0U;
	stores = 0U;
	sound_reachable = 1U;
	dialog_showing = 0;
	fullscreen = 0;
	plain_bar = 0;
	other_dismissals = 0U;
	kept_window = NULL;
	window_rect.offset.x = 100;
	window_rect.offset.y = 100;
	window_rect.extent.width = 400U;
	window_rect.extent.height = 300U;
	window_extent = window_rect.extent;
	window_answer = 0;
	home_dismissals = 0U;
	wiseview_closes = 0U;
}

/* Presses and releases the left button at a place; gives what the press answered. */
static int
press(
	int32_t x,
	int32_t y)
{
	int taken;
	int released;

	server->pointer_x = x;
	server->pointer_y = y;
	taken = kwl_record_panel_button(server, KWL_BUTTON_LEFT, 1U);
	released = kwl_record_panel_button(server, KWL_BUTTON_LEFT, 0U);
	expect(taken == released, "a release goes where its press went");
	return taken;
}

/* Presses and releases a key; gives what the press answered. */
static int
key(
	uint32_t code)
{
	int taken;
	int released;

	taken = kwl_record_panel_key(server, code, 1U);
	released = kwl_record_panel_key(server, code, 0U);
	expect(taken == released, "a key's release goes where its press went");
	return taken;
}

/* Draws a frame, keeping what it drew. */
static void
draw(void)
{
	text_count = 0U;
	solid_count = 0U;
	memset(circle, 0, sizeof(circle));
	memset(solids, 0, sizeof(solids));
	kwl_record_panel_draw(server, NULL);
}

/* Tells whether the last frame drew a text. */
static int
drawn(
	const char *text)
{
	unsigned index;

	for (index = 0U; index < text_count; index++) {
		if (strcmp(texts[index], text) == 0)
			return 1;
	}
	return 0;
}

/*
 * The panel opens at the bottom centre, 32 pixels up, 380 wide: the title 44,
 * the range's row 44, two rows of 44 and the buttons 60 make 236 on a
 * 1280x800 display.
 */
static void
check_open(void)
{
	struct kwl_overlay_box box;

	reset(1280U, 800U);
	expect(!kwl_record_panel_is_open() && !kwl_record_panel_showing(), "closed at first");
	expect(kwl_record_panel_open_output() == KWL_PLANE_SLOTS, "on no output");
	kwl_record_panel_open(server, "test");
	expect(kwl_record_panel_is_open() && kwl_record_panel_showing(), "open");
	expect(kwl_record_panel_open_output() == KWL_PLANE_ANCHOR, "on the display with the bar");
	expect(probes == 1U && other_dismissals == 1U, "the encoder is asked and the other popups close");
	draw();
	expect(drawn("Screen Recording") && drawn("Screen") && drawn("Window") && drawn("Area") && drawn("System sound") && drawn("Microphone") && drawn("Cancel") && drawn("Start"),
	    "its words");
	expect(!drawn("Full resolution (1280 × 800)"), "no full row on a small display");
	expect(text_y[0] == 800 - 32 - 236 + 28, "the title at the top of a 236 panel");
	expect(kwl_record_panel_box(server, &box) == 1, "a box");

	/* Not on the lock screen, nor while something is recorded. */
	reset(1280U, 800U);
	server->locked = 1U;
	kwl_record_panel_open(server, "test");
	expect(!kwl_record_panel_is_open(), "not on the lock screen");
	server->locked = 0U;
	phase = KWL_RECORD_SAVING;
	kwl_record_panel_open(server, "test");
	expect(!kwl_record_panel_is_open(), "not while a file is saved");

	/* A large display offers its own size, in a 280 panel. */
	reset(2880U, 1800U);
	kwl_record_panel_open(server, "test");
	draw();
	expect(drawn("Full resolution (2880 × 1800)"), "the full row with the pixels");
	expect(text_y[0] == 1800 - 32 - 280 + 28, "a 280 panel");
}

/*
 * On 1280x800 the panel is x 450..829, y 532..767: the range's row y
 * 576..619, the sound row y 620..663, the microphone's 664..707, the buttons'
 * middle y 738; Start ends at x 813 and Cancel is left of it.
 */
static void
check_choice(void)
{
	/* The first time: the system sound on, the microphone off. */
	reset(1280U, 800U);
	kwl_record_panel_open(server, "test");
	expect(press(766, 738) == 1, "Start is the panel's");
	expect(begins == 1U && begun.sound == 1U && begun.microphone == 0U && begun.full == 0U, "the first choice");
	expect(!kwl_record_panel_is_open() && stored_sound == 1 && stored_full == 0, "closed and remembered");

	/* The rows switch anywhere on them. */
	kwl_record_panel_open(server, "test");
	expect(press(470, 640) == 1 && press(800, 686) == 1, "the rows are the panel's");
	(void)press(766, 738);
	expect(begins == 2U && begun.sound == 0U && begun.microphone == 1U && stored_sound == 0, "both switched");

	/* The sound off is remembered; the microphone is off every time. */
	kwl_record_panel_open(server, "test");
	(void)press(766, 738);
	expect(begins == 3U && begun.sound == 0U && begun.microphone == 0U, "remembered but the microphone");

	/* Cancel closes without keeping anything. */
	kwl_record_panel_open(server, "test");
	(void)press(470, 640);
	expect(press(662, 738) == 1 && !kwl_record_panel_is_open() && begins == 3U && stored_sound == 0, "cancel keeps nothing");

	/* The display's own size: the third row, remembered. */
	reset(2880U, 1800U);
	kwl_record_panel_open(server, "test");
	(void)press(1440, 1800 - 32 - 280 + 44 + 44 + 88 + 22);
	(void)press(1440 + 380 / 2 - 48 - 16, 1800 - 32 - 30);
	expect(begins == 1U && begun.full == 1U && stored_full == 1, "the full size");

	/* A small display never asks for it, though it was chosen before. */
	reset(1280U, 800U);
	stored_full = 1;
	kwl_record_panel_open(server, "test");
	(void)press(766, 738);
	expect(begins == 1U && begun.full == 0U, "no full size without its row");

	/* Without the sound service the sound's rows do not switch, and nothing of sound is asked. */
	reset(1280U, 800U);
	sound_reachable = 0U;
	kwl_record_panel_open(server, "test");
	(void)press(470, 686);
	(void)press(766, 738);
	expect(begins == 1U && begun.sound == 0U && begun.microphone == 0U && stored_sound == 1, "recording without sound");
}

/* A press outside closes the panel and is eaten, but on the bar it goes on. */
static void
check_outside(void)
{
	reset(1280U, 800U);
	kwl_record_panel_open(server, "test");
	expect(press(100, 300) == 1 && !kwl_record_panel_is_open() && begins == 0U, "a press outside closes and is eaten");

	kwl_record_panel_open(server, "test");
	expect(press(100, 10) == 0 && !kwl_record_panel_is_open(), "a press on the bar closes and goes on");

	/* Under a fullscreen window there is no bar. */
	fullscreen = 1;
	kwl_record_panel_open(server, "test");
	expect(press(100, 10) == 1 && !kwl_record_panel_is_open(), "no bar over a fullscreen window");

	/* The plain look's bar. */
	reset(1280U, 800U);
	server->glass = 0U;
	plain_bar = 1;
	kwl_record_panel_open(server, "test");
	expect(press(100, 30) == 0 && !kwl_record_panel_is_open(), "the plain look's bar");
	server->glass = 1U;

	/* A release of a button pressed before goes on; a press on the panel with another button is eaten. */
	reset(1280U, 800U);
	kwl_record_panel_open(server, "test");
	expect(kwl_record_panel_button(server, KWL_BUTTON_LEFT + 1U, 0U) == 0, "another's release goes on");
	server->pointer_x = 766;
	server->pointer_y = 738;
	expect(kwl_record_panel_button(server, KWL_BUTTON_LEFT + 1U, 1U) == 1 && begins == 0U, "another button starts nothing");
	expect(kwl_record_panel_motion(server) == 1, "the motion is the panel's");
	kwl_record_panel_dismiss(server, "test");
	expect(kwl_record_panel_button(server, KWL_BUTTON_LEFT + 1U, 0U) == 1, "its release is still the panel's");
	expect(kwl_record_panel_motion(server) == 0, "a closed panel takes no motion");
}

/* Every key pressed is the open panel's; Esc closes, Enter starts.  Closed, only Esc gives a count up. */
static void
check_keys(void)
{
	reset(1280U, 800U);
	expect(key(TEST_KEY_ESC) == 0 && key(TEST_KEY_A) == 0, "nothing while nothing shows");

	/* A key held before the panel opened keeps its release. */
	(void)kwl_record_panel_key(server, TEST_KEY_SHIFT, 1U);
	kwl_record_panel_open(server, "test");
	expect(kwl_record_panel_key(server, TEST_KEY_SHIFT, 0U) == 0, "a key held before goes on");
	expect(key(TEST_KEY_A) == 1 && kwl_record_panel_is_open(), "other keys are the panel's");
	expect(key(TEST_KEY_ESC) == 1 && !kwl_record_panel_is_open() && begins == 0U, "Esc closes it");

	kwl_record_panel_open(server, "test");
	expect(key(TEST_KEY_ENTER) == 1 && begins == 1U && !kwl_record_panel_is_open(), "Enter starts");
	kwl_record_panel_open(server, "test");
	expect(key(TEST_KEY_KP_ENTER) == 1 && begins == 2U, "the keypad's too");

	/* While the count shows, Esc gives it up and the other keys go on. */
	phase = KWL_RECORD_COUNTING;
	count_number = 3U;
	expect(key(TEST_KEY_A) == 0 && key(TEST_KEY_ENTER) == 0 && cancels == 0U, "other keys go on");
	expect(key(TEST_KEY_ESC) == 1 && cancels == 1U, "Esc gives the count up");
	phase = KWL_RECORD_RUNNING;
	count_number = 0U;
	expect(key(TEST_KEY_ESC) == 0 && cancels == 1U, "not a running recording");
}

/* Start waits for the machine's answer, and says why nothing can start. */
static void
check_refusals(void)
{
	/* Still asked: no reason, and nothing starts. */
	reset(1280U, 800U);
	available = -1;
	kwl_record_panel_open(server, "test");
	draw();
	expect(!drawn("Screen recording is not available on this device yet."), "no reason while asked");
	(void)press(766, 738);
	(void)key(TEST_KEY_ENTER);
	expect(begins == 0U && kwl_record_panel_is_open(), "nothing starts while asked");

	/* No encoder: the reason in a row of its own, the panel as wide as it needs (53 characters). */
	available = 0;
	draw();
	expect(drawn("Screen recording is not available on this device yet."), "the reason");
	expect(text_y[0] == 800 - 32 - 264 + 28, "a row for the reason");
	(void)key(TEST_KEY_ENTER);
	expect(begins == 0U, "nothing starts without an encoder");

	/* A display whose frames cannot be copied. */
	available = 1;
	compose->readback = 0U;
	draw();
	expect(drawn("This display cannot be captured."), "the display's reason");
	(void)key(TEST_KEY_ENTER);
	expect(begins == 0U && kwl_record_panel_is_open(), "nothing starts");

	/* The answer draws again. */
	reset(1280U, 800U);
	available = -1;
	kwl_record_panel_open(server, "test");
	kwl_record_panel_tick(server);
	server->dirty = 0U;
	available = 1;
	kwl_record_panel_tick(server);
	expect(server->dirty != 0U, "the answer is drawn");
}

/* The panel stays over a fullscreen window, and closes for a dialog or the lock. */
static void
check_closing(void)
{
	reset(1280U, 800U);
	kwl_record_panel_open(server, "test");
	fullscreen = 1;
	kwl_record_panel_tick(server);
	draw();
	expect(kwl_record_panel_is_open() && drawn("Screen Recording"), "open over a fullscreen window");

	/* Not on another output. */
	server->view_output = KWL_PLANE_ANCHOR + 1U;
	draw();
	expect(text_count == 0U, "drawn only on its display");
	server->view_output = KWL_PLANE_ANCHOR;

	dialog_showing = 1;
	kwl_record_panel_tick(server);
	expect(!kwl_record_panel_is_open(), "a dialog closes it");

	dialog_showing = 0;
	kwl_record_panel_open(server, "test");
	server->locked = 1U;
	draw();
	expect(text_count == 0U, "nothing on the lock screen");
	kwl_record_panel_tick(server);
	expect(!kwl_record_panel_is_open(), "the lock closes it");
}

/* The count: a 120 circle at the centre with the number. */
static void
check_count(void)
{
	struct kwl_overlay_box box;

	reset(1280U, 800U);
	phase = KWL_RECORD_COUNTING;
	count_number = 3U;
	expect(kwl_record_panel_showing() != 0, "the count is shown");
	draw();
	expect(solid_count == 1U && circle[0] == 580.0f && circle[1] == 340.0f && circle[2] == 120.0f && circle[3] == 120.0f,
	    "a circle at the centre");
	expect(text_count == 1U && strcmp(texts[0], "3") == 0 && text_x[0] == 640, "the number at the centre");
	expect(kwl_record_panel_box(server, &box) == 1, "a box");

	count_number = 0U;
	draw();
	expect(solid_count == 0U && text_count == 0U && !kwl_record_panel_showing(), "nothing once the count is over");
	expect(kwl_record_panel_box(server, &box) == 0, "no box");
}

/*
 * An area on a 1280x800 display: the range's buttons are 110 wide from x 466,
 * 584 and 702, at y 580..615.  The first area is 60% of each side in the middle,
 * 256,160 768x480, under a cover, with its frame, marks and size.
 */
static void
check_area(void)
{
	struct kwl_overlay_box box;

	reset(1280U, 800U);
	kwl_record_panel_open(server, "test");
	expect(!kwl_record_panel_covers(), "the screen has no cover");
	expect(press(750, 598) == 1 && kwl_record_panel_is_open(), "the Area button");
	expect(kwl_record_panel_covers(), "an area covers the display");
	draw();
	expect(solid(0.0f, 0.0f, 1280.0f, 160.0f) && solid(0.0f, 640.0f, 1280.0f, 160.0f) &&
	    solid(0.0f, 160.0f, 256.0f, 480.0f) && solid(1024.0f, 160.0f, 256.0f, 480.0f), "the cover around the middle");
	expect(solid(254.0f, 158.0f, 772.0f, 2.0f) && solid(254.0f, 640.0f, 772.0f, 2.0f), "the white frame outside it");
	expect(solid(250.0f, 154.0f, 12.0f, 12.0f) && solid(634.0f, 634.0f, 12.0f, 12.0f), "the marks");
	expect(drawn("768 × 480"), "the size under it");

	/* The cursor tells what a press would do. */
	motion(100, 100);
	expect(cursor == KWL_CURSOR_OWN_CROSS, "a cross outside");
	motion(640, 400);
	expect(cursor == KWL_CURSOR_OWN_MOVE, "a move inside");
	motion(256, 160);
	expect(cursor == (KWL_EDGE_TOP | KWL_EDGE_LEFT), "a corner's resize");
	motion(256, 400);
	expect(cursor == KWL_EDGE_LEFT, "a side's resize");
	motion(640, 738);
	expect(cursor == 0U, "an arrow over the panel");

	/* A press on the bar draws rather than closes; on another display it is only eaten. */
	expect(press(100, 10) == 1 && kwl_record_panel_is_open(), "a press on the bar stays the panel's");
	server->pointer_output = KWL_PLANE_ANCHOR + 1U;
	expect(press(100, 300) == 1 && kwl_record_panel_is_open(), "a press on another display is eaten");
	server->pointer_output = KWL_PLANE_ANCHOR;

	/* A press outside draws a new rectangle. */
	choose_area(100, 100);
	draw();
	expect(drawn("300 × 200") && solid(400.0f, 100.0f, 880.0f, 200.0f), "the new rectangle");

	/* The arrows move it: by two pixels, by ten with Shift. */
	expect(key(TEST_KEY_RIGHT) == 1, "an arrow is the panel's");
	server->modifiers = 1U;
	expect(key(TEST_KEY_DOWN) == 1, "with Shift too");
	server->modifiers = 0U;
	(void)press(766, 738);
	expect(begins == 1U && begun.range == KWL_RECORD_AREA && begun.area.offset.x == 102 &&
	    begun.area.offset.y == 110 && begun.area.extent.width == 300U && begun.area.extent.height == 200U,
	    "the start takes the area");
	expect(stored_range == 1 && begun.full == 0U, "the range is remembered");

	/* It opens as an area again. */
	kwl_record_panel_open(server, "test");
	expect(kwl_record_panel_covers(), "an area again");
	expect(kwl_record_panel_box(server, &box) == 1, "a box");
	expect(key(TEST_KEY_ESC) == 1 && !kwl_record_panel_covers() && cursor == 0U, "Esc takes the cover away");
	/* The Screen button leaves the area and keeps the screen. */
	stored_range = 1;
	kwl_record_panel_open(server, "test");
	(void)press(500, 598);
	expect(!kwl_record_panel_covers(), "the Screen button");
	(void)press(766, 738);
	expect(begins == 2U && begun.range == KWL_RECORD_SCREEN && stored_range == 0, "a screen recording");
}

/* The count of an area keeps the cover and holds the pointer: the number at the middle of 102,110 300x200. */
static void
check_area_count(void)
{
	struct kwl_overlay_box box;

	reset(1280U, 800U);
	phase = KWL_RECORD_COUNTING;
	count_number = 2U;
	area_recorded = 1;
	recorded_area.offset.x = 102;
	recorded_area.offset.y = 110;
	recorded_area.extent.width = 300U;
	recorded_area.extent.height = 200U;
	expect(kwl_record_panel_covers() && kwl_record_panel_showing(), "covered while counting");
	draw();
	expect(solid(0.0f, 0.0f, 1280.0f, 110.0f) && solid(192.0f, 150.0f, 120.0f, 120.0f), "the cover and the circle");
	expect(text_count == 1U && text_x[0] == 252 && text_y[0] == 232, "the number at the area's middle");
	expect(press(600, 500) == 1, "a press is eaten");
	server->pointer_x = 600;
	server->pointer_y = 500;
	expect(kwl_record_panel_motion(server) == 1 && cursor == 0U, "the motion is held");
	expect(kwl_record_panel_box(server, &box) == 1, "a box");
	expect(key(TEST_KEY_ESC) == 1 && cancels == 1U, "Esc gives it up");
}

/* While an area is recorded, only the red frame outside it, and nothing where the area is at the edge. */
static void
check_area_running(void)
{
	reset(1280U, 800U);
	phase = KWL_RECORD_RUNNING;
	area_recorded = 1;
	recorded_area.offset.x = 100;
	recorded_area.offset.y = 100;
	recorded_area.extent.width = 300U;
	recorded_area.extent.height = 200U;
	expect(!kwl_record_panel_covers() && !kwl_record_panel_showing(), "nothing covered");
	draw();
	expect(solid_count == 4U && text_count == 0U, "the frame alone");
	expect(solid(96.0f, 96.0f, 308.0f, 2.0f) && solid(96.0f, 302.0f, 308.0f, 2.0f) &&
	    solid(96.0f, 96.0f, 2.0f, 208.0f) && solid(402.0f, 96.0f, 2.0f, 208.0f), "two pixels outside it");
	expect(press(200, 200) == 0 && key(TEST_KEY_RIGHT) == 0, "the input goes on");

	/* An area across the top of the display: the frame's bottom only. */
	recorded_area.offset.x = 0;
	recorded_area.offset.y = 0;
	recorded_area.extent.width = 1280U;
	recorded_area.extent.height = 400U;
	draw();
	expect(solid_count == 1U && solid(-4.0f, 402.0f, 1288.0f, 2.0f), "no frame at the edges");
}

/* On a display of twice the pixels the pointer's place is doubled, and a large area offers its full size. */
static void
check_area_scaled(void)
{
	reset(1280U, 800U);
	compose->target_width = 2560U;
	compose->target_height = 1600U;
	stored_range = 1;
	kwl_record_panel_open(server, "test");
	choose_area(10, 10);

	/* A drag of the corner from 310,210 to 1210,700: 20,20 to 2420,1400 in pixels. */
	server->pointer_x = 310;
	server->pointer_y = 210;
	(void)kwl_record_panel_button(server, KWL_BUTTON_LEFT, 1U);
	motion(1210, 700);
	(void)kwl_record_panel_button(server, KWL_BUTTON_LEFT, 0U);
	draw();
	expect(drawn("Full resolution (2400 × 1380)") && drawn("1920 × 1104"), "the full row and the size sent");
	(void)key(TEST_KEY_ENTER);
	expect(begins == 1U && begun.area.offset.x == 20 && begun.area.offset.y == 20 &&
	    begun.area.extent.width == 2400U && begun.area.extent.height == 1380U, "the pixels of the area");
}

/*
 * A window on a 1280x800 display, at 100,100 400x300: the display dimmed
 * around the one under the pointer, a press choosing it, its title in a row of
 * 28 that makes the panel 264 (its top at y 504), and the start taking it.
 */
static void
check_window(void)
{
	/* Kept from the last time: Home and Wiseview put away, all dim, nothing to start. */
	reset(1280U, 800U);
	stored_range = 2;
	kwl_record_panel_open(server, "test");
	expect(kwl_record_panel_covers() && home_dismissals == 1U && wiseview_closes == 1U, "a window covers, Home put away");
	motion(900, 100);
	draw();
	expect(solid(0.0f, 0.0f, 1280.0f, 800.0f) && drawn("Screen Recording"), "all dim without a window");
	(void)press(766, 738);
	(void)key(TEST_KEY_ENTER);
	expect(begins == 0U && kwl_record_panel_is_open(), "no start without a window");

	/* The window under the pointer is framed. */
	server->dirty = 0U;
	motion(200, 200);
	expect(server->dirty != 0U && cursor == 0U, "the frame follows, with an arrow");
	draw();
	expect(solid(0.0f, 0.0f, 1280.0f, 100.0f) && solid(0.0f, 400.0f, 1280.0f, 400.0f) &&
	    solid(0.0f, 100.0f, 100.0f, 300.0f) && solid(500.0f, 100.0f, 780.0f, 300.0f), "the cover around it");
	expect(solid(97.0f, 97.0f, 406.0f, 3.0f) && solid(97.0f, 400.0f, 406.0f, 3.0f) &&
	    solid(97.0f, 100.0f, 3.0f, 300.0f) && solid(500.0f, 100.0f, 3.0f, 300.0f), "the frame outside it");
	expect(!drawn("A page of notes"), "no title before it is chosen");

	/* A press chooses it; its title shows, and the frame stays wherever the pointer goes. */
	expect(press(200, 200) == 1 && kept_window == window && kwl_record_panel_is_open() && begins == 0U, "a press chooses");
	motion(900, 100);
	draw();
	expect(drawn("A page of notes") && solid(97.0f, 97.0f, 406.0f, 3.0f), "the chosen one stays framed");
	expect(text_y[0] == 800 - 32 - 264 + 28, "a row for the title");

	/* A press off every window keeps the choice. */
	expect(press(900, 100) == 1 && kept_window == window && kwl_record_panel_is_open(), "nothing else chosen");

	/* The start takes the window, and the panel lets go of it. */
	(void)press(766, 738);
	expect(begins == 1U && begun.range == KWL_RECORD_WINDOW && begun.window == window && stored_range == 2, "the window is taken");
	expect(!kwl_record_panel_is_open() && kept_window == NULL, "closed");

	/* A window on the bar's band is not chosen through the bar; another button chooses nothing. */
	kwl_record_panel_open(server, "test");
	window_rect.offset.y = 0;
	expect(press(200, 10) == 1 && kept_window == NULL && kwl_record_panel_is_open(), "not through the bar");
	server->pointer_x = 200;
	server->pointer_y = 200;
	expect(kwl_record_panel_button(server, KWL_BUTTON_LEFT + 1U, 1U) == 1 && kept_window == NULL, "only the left button");
	(void)kwl_record_panel_button(server, KWL_BUTTON_LEFT + 1U, 0U);
	window_rect.offset.y = 100;

	/* Too small: the reason, and no start. */
	(void)press(200, 200);
	window_answer = ERANGE;
	draw();
	expect(drawn("This window is too small to record."), "the reason");
	(void)key(TEST_KEY_ENTER);
	expect(begins == 1U && kwl_record_panel_is_open(), "too small to start");

	/* Too large: the reason, and no start. */
	window_answer = E2BIG;
	draw();
	expect(drawn("This window is too large to record."), "the reason for a large one");
	(void)key(TEST_KEY_ENTER);
	expect(begins == 1U && kwl_record_panel_is_open(), "too large to start");

	/* A large window offers its own size. */
	window_answer = 0;
	window_extent.width = 2400U;
	window_extent.height = 1380U;
	draw();
	expect(drawn("Full resolution (2400 × 1380)"), "the window's pixels");
	window_extent = window_rect.extent;

	/* A window gone leaves no choice. */
	kept_window = NULL;
	draw();
	expect(!drawn("A page of notes"), "no title once gone");
	(void)key(TEST_KEY_ENTER);
	expect(begins == 1U, "nothing to start");

	/* Another display is dimmed too, without the panel. */
	expect(kwl_record_panel_spreads(), "a window's choice is on every display");
	server->view_output = KWL_PLANE_ANCHOR + 1U;
	draw();
	expect(solid_count > 0U && text_count == 0U, "the cover on the other display");
	expect(solid(97.0f, 97.0f, 406.0f, 3.0f), "and the frame around the window");
	server->view_output = KWL_PLANE_ANCHOR;

	/* The Screen and Area buttons leave the choice; the Window button asks anew. */
	(void)press(200, 200);
	(void)press(500, 598 - 28);
	expect(kept_window == NULL && !kwl_record_panel_covers(), "the Screen button");
	(void)press(620, 598);
	expect(kwl_record_panel_covers() && home_dismissals == 3U, "the Window button");
	(void)press(200, 200);
	(void)press(750, 598 - 28);
	expect(kept_window == NULL && kwl_record_panel_covers(), "the Area button");

	/* Esc closes and lets go. */
	(void)press(620, 598);
	(void)press(200, 200);
	(void)key(TEST_KEY_ESC);
	expect(!kwl_record_panel_is_open() && kept_window == NULL, "Esc");
}

/* The count of a window: at its middle, nothing dimmed, the input going on; nothing drawn while it records. */
static void
check_window_count(void)
{
	reset(1280U, 800U);
	phase = KWL_RECORD_COUNTING;
	count_number = 2U;
	kept_window = window;
	expect(!kwl_record_panel_covers() && kwl_record_panel_showing(), "no cover while counting");
	draw();
	expect(solid_count == 1U && solid(240.0f, 190.0f, 120.0f, 120.0f), "the circle at its middle");
	expect(text_count == 1U && text_x[0] == 300 && text_y[0] == 272, "the number");
	expect(press(200, 200) == 0, "the press goes on");

	/* A window may be on another display, whose pass draws the number there. */
	expect(kwl_record_panel_spreads(), "a window's count is on every display");
	server->view_output = KWL_PLANE_ANCHOR + 1U;
	draw();
	expect(solid(240.0f, 190.0f, 120.0f, 120.0f) && text_count == 1U, "the number on the other display");
	server->view_output = KWL_PLANE_ANCHOR;
	kept_window = NULL;
	expect(!kwl_record_panel_spreads(), "a screen's count stays on its display");
	kept_window = window;

	phase = KWL_RECORD_RUNNING;
	count_number = 0U;
	draw();
	expect(solid_count == 0U && text_count == 0U, "nothing drawn while it records");
	expect(!kwl_record_panel_spreads(), "nothing on the other displays");
}

/* Tells whether the last frame filled a rectangle. */
static int
solid(
	float x,
	float y,
	float width,
	float height)
{
	unsigned index;

	for (index = 0U; index < solid_count && index < TEST_SOLIDS; index++) {
		if (solids[index][0] == x && solids[index][1] == y && solids[index][2] == width && solids[index][3] == height)
			return 1;
	}
	return 0;
}

/* Moves the pointer to a place. */
static void
motion(
	int32_t x,
	int32_t y)
{
	server->pointer_x = x;
	server->pointer_y = y;
	(void)kwl_record_panel_motion(server);
}

/* Draws a new rectangle of 300 by 200 units from a place outside the old one and the panel. */
static void
choose_area(
	int32_t x,
	int32_t y)
{
	server->pointer_x = x;
	server->pointer_y = y;
	(void)kwl_record_panel_button(server, KWL_BUTTON_LEFT, 1U);
	motion(x + 300, y + 200);
	(void)kwl_record_panel_button(server, KWL_BUTTON_LEFT, 0U);
}

/* The recording, played. */
int
kwl_record_area(
	VkRect2D *area)
{
	if (!area_recorded)
		return 0;
	*area = recorded_area;
	return 1;
}

unsigned
kwl_record_phase(void)
{
	return phase;
}

unsigned
kwl_record_count(void)
{
	return count_number;
}

int
kwl_record_available(
	struct kwl_server *desktop)
{
	(void)desktop;
	return available;
}

void
kwl_record_probe(
	struct kwl_server *desktop)
{
	(void)desktop;
	probes++;
}

int
kwl_record_begin(
	struct kwl_server *desktop,
	const struct kwl_record_choice *choice)
{
	(void)desktop;
	begins++;
	begun = *choice;
	return 0;
}

void
kwl_record_cancel(
	struct kwl_server *desktop,
	const char *why)
{
	(void)desktop;
	(void)why;
	cancels++;
}

/* The window chosen, played. */
void
kwl_record_window_keep(
	struct kwl_object *chosen)
{
	kept_window = chosen;
}

struct kwl_object *
kwl_record_window_shown(void)
{
	return kept_window;
}

struct kwl_object *
kwl_record_window_at(
	struct kwl_server *desktop,
	int32_t x,
	int32_t y)
{
	(void)desktop;
	if (x < window_rect.offset.x || y < window_rect.offset.y ||
	    x >= window_rect.offset.x + (int32_t)window_rect.extent.width ||
	    y >= window_rect.offset.y + (int32_t)window_rect.extent.height)
		return NULL;
	return window;
}

int
kwl_record_window_rect(
	struct kwl_server *desktop,
	struct kwl_object *chosen,
	VkRect2D *rect)
{
	(void)desktop;
	(void)chosen;
	*rect = window_rect;
	return 0;
}

int
kwl_record_window_ready(
	struct kwl_server *desktop,
	struct kwl_object *chosen,
	VkExtent2D *extent)
{
	(void)desktop;
	(void)chosen;
	*extent = window_extent;
	return window_answer;
}

void
kwl_home_dismiss(
	struct kwl_server *desktop,
	const char *via)
{
	(void)desktop;
	(void)via;
	home_dismissals++;
}

void
kwl_glass_close_wiseview(
	struct kwl_server *desktop)
{
	(void)desktop;
	wiseview_closes++;
}

/* The desktop around the panel, played. */
void
kwl_bar_popups_dismiss(
	struct kwl_server *desktop,
	unsigned keep,
	const char *via)
{
	(void)desktop;
	(void)via;
	expect(keep == KWL_BAR_POPUP_RECORD, "only the other popups close");
	other_dismissals++;
}

int
kwl_settings_number(
	struct kwl_server *desktop,
	const char *name,
	int *number)
{
	(void)desktop;
	if (strcmp(name, "recording.sound") == 0 && stored_sound >= 0) {
		*number = stored_sound;
		return 0;
	}
	if (strcmp(name, "recording.full") == 0 && stored_full >= 0) {
		*number = stored_full;
		return 0;
	}
	if (strcmp(name, "recording.range") == 0 && stored_range >= 0) {
		*number = stored_range;
		return 0;
	}
	return ENOENT;
}

int
kwl_settings_put(
	struct kwl_server *desktop,
	const char *name,
	const char *value)
{
	(void)desktop;
	stores++;
	if (strcmp(name, "recording.sound") == 0)
		stored_sound = strcmp(value, "1") == 0;
	else if (strcmp(name, "recording.full") == 0)
		stored_full = strcmp(value, "1") == 0;
	else if (strcmp(name, "recording.range") == 0)
		stored_range = atoi(value);
	else
		expect(0, "only the panel's keys are kept");
	return 0;
}

int
kwl_output_rect(
	struct kwl_server *desktop,
	unsigned slot,
	struct kwl_plane_rect *rect)
{
	(void)slot;
	rect->x = 0;
	rect->y = 0;
	rect->width = desktop->width;
	rect->height = desktop->height;
	return 0;
}

void
kwl_volume_audio_state(
	struct kl_backend_audio_state *state)
{
	memset(state, 0, sizeof(*state));
	state->reachable = sound_reachable;
}

int
kwl_power_dialog_showing(
	struct kwl_server *desktop)
{
	(void)desktop;
	return dialog_showing;
}

int
kwl_system_dialog_showing(void)
{
	return 0;
}

int
kwl_glass_fullscreen_input(
	struct kwl_server *desktop)
{
	(void)desktop;
	return fullscreen;
}

int
kwl_plain_bar_shown(
	struct kwl_server *desktop)
{
	(void)desktop;
	return plain_bar;
}

void
kwl_overlay_box_add_shadowed(
	struct kwl_overlay_box *box,
	int32_t x,
	int32_t y,
	uint32_t width,
	uint32_t height,
	int32_t drop,
	int32_t margin)
{
	(void)box;
	(void)x;
	(void)y;
	(void)width;
	(void)height;
	(void)drop;
	(void)margin;
}

void
kwl_cursor_frame(
	struct kwl_server *desktop,
	uint32_t edges)
{
	(void)desktop;
	cursor = edges;
}

/* The drawing, kept. */
void
glass_shape_init(
	struct glass_shape *shape,
	float x,
	float y,
	float width,
	float height)
{
	memset(shape, 0, sizeof(*shape));
	shape->quad[0] = x;
	shape->quad[1] = y;
	shape->quad[2] = width;
	shape->quad[3] = height;
}

void
glass_shape_draw(
	struct kwl_server *desktop,
	struct kwl_list *command,
	const struct glass_shape *shape)
{
	(void)desktop;
	(void)command;
	(void)shape;
}

void
glass_draw_solid(
	struct kwl_server *desktop,
	struct kwl_list *command,
	float x,
	float y,
	float width,
	float height,
	float radius,
	const float *color)
{
	(void)desktop;
	(void)command;
	(void)color;
	if (solid_count < TEST_SOLIDS) {
		solids[solid_count][0] = x;
		solids[solid_count][1] = y;
		solids[solid_count][2] = width;
		solids[solid_count][3] = height;
	}
	solid_count++;
	if (radius == 60.0f) {
		circle[0] = x;
		circle[1] = y;
		circle[2] = width;
		circle[3] = height;
	}
}

int32_t
glass_text_width(
	struct kwl_server *desktop,
	enum glass_size size,
	const char *text)
{
	(void)desktop;
	(void)size;
	return (int32_t)strlen(text) * 7;
}

void
glass_draw_text(
	struct kwl_server *desktop,
	struct kwl_list *command,
	enum glass_size size,
	int32_t x,
	int32_t baseline,
	const char *text,
	int32_t limit,
	const float *color)
{
	(void)desktop;
	(void)command;
	(void)size;
	(void)limit;
	(void)color;
	if (text_count >= TEST_TEXTS)
		return;
	(void)snprintf(texts[text_count], sizeof(texts[text_count]), "%s", text);
	text_x[text_count] = x;
	text_y[text_count] = baseline;
	text_count++;
}

void
glass_draw_text_centred(
	struct kwl_server *desktop,
	struct kwl_list *command,
	enum glass_size size,
	int32_t centre,
	int32_t baseline,
	const char *text,
	int32_t limit,
	const float *color)
{
	glass_draw_text(desktop, command, size, centre, baseline, text, limit, color);
}

void
kwl_accent_colour(
	const struct kwl_server *desktop,
	int dark_ground,
	unsigned part,
	float alpha,
	float *out)
{
	(void)desktop;
	(void)dark_ground;
	(void)part;
	out[0] = 0.2f;
	out[1] = 0.4f;
	out[2] = 0.9f;
	out[3] = alpha;
}

unsigned
kwl_accent_as_is(
	struct kwl_server *desktop)
{
	(void)desktop;
	return 0U;
}

void
kwl_accent_done(
	struct kwl_server *desktop,
	unsigned previous)
{
	(void)desktop;
	(void)previous;
}

const char *
kl_tr(
	const char *english)
{
	return english;
}

const char *
kl_trc(
	const char *context,
	const char *english)
{
	(void)context;
	return english;
}

int
kl_tr_format(
	char *out,
	size_t size,
	const char *pattern,
	...)
{
	const char *places[2];
	va_list arguments;
	size_t used;

	va_start(arguments, pattern);
	places[0] = va_arg(arguments, const char *);
	places[1] = va_arg(arguments, const char *);
	va_end(arguments);

	used = 0U;
	while (*pattern != '\0' && used + 1U < size) {
		if (pattern[0] == '{' && (pattern[1] == '1' || pattern[1] == '2') && pattern[2] == '}') {
			used += (size_t)snprintf(out + used, size - used, "%s", places[pattern[1] - '1']);
			pattern += 3;
			continue;
		}
		out[used++] = *pattern++;
	}
	out[used < size ? used : size - 1U] = '\0';
	return 0;
}
