/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the swipes from the edges between App Home, Wiseview and
 * the desktop: from the desktop each opens its screen, and on either screen
 * (opening, open or closing) the swipe to the other does not open it: a
 * finger's and the mouse's do nothing, nor does their release reach anything
 * once what covered the desktop has gone, and the touch pad's closes the
 * screen it began on with its usual fade.  Two fingers too quick for the
 * pad's edges scroll instead, which each screen takes as from anywhere on
 * the pad.  A tap at those edges, a drag
 * across them and the swipes that close a screen do what they did.
 *
 * Over a fullscreen window the swipe up from the bottom edge takes the
 * window back to a window, and what is no swipe there (a click, a drag
 * across, the right button) reaches the window once.  So does a press in a
 * bottom corner that is no swipe of the on-screen keyboard, also while the
 * other corner's panel is open; on the open panel it is the panel's key.
 * A docked or floating window hears it too, where no other edge's swipe is.
 *
 * Over a fullscreen game (a window whose content type is a game's) no edge
 * and no corner is the shell's: the window hears the press at once and what
 * follows, nothing opens and it stays fullscreen; App Home still opens.
 *
 * The real shell (shell.c), App Home (home.c), on-screen keyboard
 * (keyboard.c) and rules (edge.c), with the
 * rest of the compositor faked; there is no window but in the fullscreen
 * and the corners' cases, so a button the shell leaves is seen as one not taken.
 *
 *   sh tests/wayland-edge-screens-host-test.sh
 */

#include "userland/desktop/wayland/kwl.h"
#include "userland/desktop/wayland/edge.h"
#include "userland/desktop/wayland/game-mode.h"
#include "userland/desktop/wayland/glass.h"
#include "userland/desktop/wayland/plane.h"
#include "userland/desktop/wayland/touchpad.h"

#include <stdio.h>
#include <string.h>

/* The output's size, and the middle of its width. */
#define TEST_WIDTH	1536
#define TEST_HEIGHT	864
#define TEST_MIDDLE	768

/* Longer than any of the shell's animations, in milliseconds. */
#define TEST_SETTLED	2000U

/* A content type of a game (wp_content_type_v1). */
#define TEST_CONTENT_GAME	3U

/* How far a game's press is moved, in as many steps. */
#define TEST_GAME_STEPS		10

/* What covers the desktop at the start of a case. */
enum test_screen {
	TEST_DESKTOP,
	TEST_HOME,
	TEST_HOME_OPENING,
	TEST_HOME_CLOSING,
	TEST_WISEVIEW,
	TEST_WISEVIEW_OPENING,
	TEST_WISEVIEW_CLOSING
};

/* The names of the screens, for a failure's line. */
static const char *const test_screens[] = {
	"desktop", "home", "home opening", "home closing",
	"wiseview", "wiseview opening", "wiseview closing"
};

/* The server, the clock, and what the timer set last fires. */
static struct kwl_server test_server;
static uint64_t test_now;

/* The fullscreen window on top in the cases that have one, its client, and another window; no window is on top at rest. */
static struct kwl_client test_client;
static struct kwl_object test_window;
static struct kwl_object test_other;
static struct kwl_object *test_top;

/*
 * What the window heard since the case began: the left button's presses and
 * releases, the right's, the motions, where the last press and the last
 * event were, the fingers given back and how, how often a window left
 * fullscreen, the keys pressed on the on-screen keyboard, and the resizes of a
 * window begun and ended.
 */
static struct {
	unsigned resizes;
	unsigned resizes_ended;
	unsigned key_count;
	uint32_t keys[8];
	unsigned presses;
	unsigned releases;
	unsigned right;
	unsigned motions;
	unsigned frames;
	unsigned fingers;
	unsigned taps;
	unsigned left;
	int32_t press_x;
	int32_t press_y;
} test_heard;

/* Whether the shell took the last button given to it by test_seat_button. */
static int test_shell_took;

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

static void test_start(enum test_screen screen);
static void test_pad(uint32_t gesture);
static int test_press(int32_t x, int32_t y, enum kwl_contact_source source);
static void test_move(int32_t x, int32_t y, enum kwl_contact_source source);
static int test_release(enum kwl_contact_source source);
static void test_swipe(int32_t x, int32_t from, int32_t to, enum kwl_contact_source source);
static void test_pass(unsigned milliseconds);
static int test_home_open(void);
static int test_wiseview_open(void);
static void test_stays(enum test_screen screen, const char *what);
static void test_check(int passed, const char *what, enum test_screen screen);
static void case_rule(void);
static void case_desktop(void);
static void case_on_home(void);
static void case_on_wiseview(void);
static void case_held_past(void);
static void case_pad_closes(void);
static void case_pad_held(void);
static void case_pad_quick(void);
static void case_kept(void);
static void case_fullscreen_click(void);
static void case_fullscreen_swipe(void);
static void case_fullscreen_drag(void);
static void case_fullscreen_changed(void);
static void case_fullscreen_not(void);
static void case_game(void);
static void test_game(void);
static void case_corner_click(void);
static void case_corner_drag(void);
static void case_corner_changed(void);
static void case_corner_swipe(void);
static void case_corner_panel(void);
static void case_corner_window(void);
static void test_windowed(int docked);
static void test_fullscreen(void);
static void test_seat_button(uint32_t button, uint32_t state, enum kwl_contact_source source);
static void test_seat_motion(int32_t x, int32_t y, enum kwl_contact_source source);
static void test_seat_press(int32_t x, int32_t y, enum kwl_contact_source source);

/* A part of the compositor that takes no button, for it shows nothing. */
#define TEST_TAKES_NOTHING(name) \
	int name(struct kwl_server *server, uint32_t what, uint32_t state) { (void)server; (void)what; (void)state; return 0; }

TEST_TAKES_NOTHING(kwl_apps_bar_button)
TEST_TAKES_NOTHING(kwl_arrange_bar_press)
TEST_TAKES_NOTHING(kwl_arrange_button)
TEST_TAKES_NOTHING(kwl_bar_popups_bar_press)
TEST_TAKES_NOTHING(kwl_bluetooth_ask_button)
TEST_TAKES_NOTHING(kwl_bluetooth_button)
TEST_TAKES_NOTHING(kwl_cloud_button)
TEST_TAKES_NOTHING(kwl_corner_button)
TEST_TAKES_NOTHING(kwl_media_button)
TEST_TAKES_NOTHING(kwl_ime_indicator_button)
TEST_TAKES_NOTHING(kwl_menu_button)
TEST_TAKES_NOTHING(kwl_network_button)
TEST_TAKES_NOTHING(kwl_notify_popup_button)
TEST_TAKES_NOTHING(kwl_online_bar_button)
TEST_TAKES_NOTHING(kwl_power_dialog_button)
TEST_TAKES_NOTHING(kwl_power_menu_button)
TEST_TAKES_NOTHING(kwl_status_panel_button)
TEST_TAKES_NOTHING(kwl_switch_button)
TEST_TAKES_NOTHING(kwl_titlebar_button)
TEST_TAKES_NOTHING(kwl_volume_button)

/* A part that follows no motion. */
#define TEST_FOLLOWS_NOTHING(name) \
	int name(struct kwl_server *server) { (void)server; return 0; }

TEST_FOLLOWS_NOTHING(kwl_apps_bar_motion)
TEST_FOLLOWS_NOTHING(kwl_arrange_motion)
TEST_FOLLOWS_NOTHING(kwl_arrange_move_end)
TEST_FOLLOWS_NOTHING(kwl_bluetooth_ask_motion)
TEST_FOLLOWS_NOTHING(kwl_bluetooth_motion)
TEST_FOLLOWS_NOTHING(kwl_cloud_motion)
TEST_FOLLOWS_NOTHING(kwl_corner_motion)
TEST_FOLLOWS_NOTHING(kwl_cursor_plane_takes)
TEST_FOLLOWS_NOTHING(kwl_desktop_press)
TEST_FOLLOWS_NOTHING(kwl_hover_damage)
TEST_FOLLOWS_NOTHING(kwl_input_secret)
TEST_FOLLOWS_NOTHING(kwl_menu_motion)
TEST_FOLLOWS_NOTHING(kwl_network_motion)
TEST_FOLLOWS_NOTHING(kwl_power_dialog_motion)
TEST_FOLLOWS_NOTHING(kwl_power_dialog_showing)
TEST_FOLLOWS_NOTHING(kwl_power_menu_motion)
TEST_FOLLOWS_NOTHING(kwl_status_panel_motion)
TEST_FOLLOWS_NOTHING(kwl_switch_on)
TEST_FOLLOWS_NOTHING(kwl_titlebar_motion)
TEST_FOLLOWS_NOTHING(kwl_volume_motion)

/* Nor is anything of the bar's open or shown. */
int kwl_bluetooth_ask_showing(void) { return 0; }
int kwl_bluetooth_bar_width(void) { return 0; }
int kwl_bluetooth_is_open(void) { return 0; }
int kwl_cloud_is_open(void) { return 0; }
int kwl_corner_showing(void) { return 0; }
int kwl_menu_is_open(void) { return 0; }
int kwl_network_is_open(void) { return 0; }
int kwl_notify_popup_showing(void) { return 0; }
int kwl_online_bar_width(struct kwl_server *server) { (void)server; return 0; }
int kwl_power_menu_is_open(void) { return 0; }
int kwl_record_mark_width(void) { return 0; }
int kwl_record_panel_is_open(void) { return 0; }
int kwl_recording_bar_width(void) { return 0; }
int kwl_status_panel_is_open(void) { return 0; }
int kwl_switch_pad_swipe(struct kwl_server *server, unsigned direction) { (void)server; (void)direction; return 0; }
int kwl_volume_is_open(void) { return 0; }
int32_t kwl_media_width(void) { return 0; }
int32_t glass_text_width(struct kwl_server *server, enum glass_size size, const char *text) { (void)server; (void)size; (void)text; return 0; }

/* The fakes of the other parts the paths reach. */
void kwl_arrange_end_all(struct kwl_server *server, unsigned slot, const char *why) { (void)server; (void)slot; (void)why; }
struct kwl_object *kwl_sheet_parent(const struct kwl_object *surface) { (void)surface; return NULL; }
struct kwl_object *kwl_output_top_window(struct kwl_server *server, unsigned slot) { (void)server; (void)slot; return NULL; }
struct kwl_object *kwl_top_window(struct kwl_server *server) { (void)server; return test_top; }
int kwl_io_file_submit(struct kwl_server *server, struct kwl_lane_job *job, const struct kwl_lane_ops *ops, uint64_t key) { (void)server; (void)job; (void)ops; (void)key; return 12; }
int kwl_title_tap_release(struct kwl_title_tap *tap, int32_t x, int32_t y, const void **window) { (void)tap; (void)x; (void)y; (void)window; return 0; }
unsigned kwl_output_at(struct kwl_server *server, int32_t x, int32_t y) { (void)server; (void)x; (void)y; return KWL_PLANE_ANCHOR; }
void kwl_cursor_frame(struct kwl_server *server, uint32_t edges) { (void)server; (void)edges; }
void kwl_desktop_unfocus(struct kwl_server *server) { (void)server; }
void kwl_half_follow(struct kwl_server *server) { (void)server; }
void kwl_ime_field_changed(struct kwl_server *server) { (void)server; }
void kwl_bar_popups_dismiss(struct kwl_server *server, unsigned except, const char *via) { (void)server; (void)except; (void)via; }
void kwl_language_date(const struct tm *local, int form, char *out, size_t size) { (void)local; (void)form; (void)size; out[0] = '\0'; }
void kwl_timer_init(struct kwl_timer *timer, const char *name, void (*fire)(void *context, struct kwl_timer *timer)) { (void)name; timer->fire = fire; }
void kwl_timer_set(struct kwl_server *server, struct kwl_timer *timer, uint64_t when) { (void)server; (void)timer; (void)when; }
void kwl_transition_request(struct kwl_server *server, const char *name) { (void)server; (void)name; }
uint64_t kwl_milliseconds(void) { return test_now; }

/* What the on-screen keyboard's panel asks as it opens and closes: nothing is typed or written, and no field is there. */
struct kwl_hand_ink;
int kwl_arrange_glide(struct kwl_server *server, const struct kwl_object *surface, int32_t rect[4]) { (void)server; (void)surface; (void)rect; return 0; }
int kwl_arrange_move_start(struct kwl_server *server, struct kwl_object *surface, int32_t x, int32_t y) { (void)server; (void)surface; (void)x; (void)y; return 0; }
int kwl_decoration_server(const struct kwl_object *surface) { (void)surface; return 1; }
int kwl_desktop_is(const struct kwl_object *surface) { (void)surface; return 0; }
struct kwl_object *kwl_sheet_of(const struct kwl_object *parent) { (void)parent; return NULL; }
int kwl_window_send_configure(struct kwl_object *surface) { (void)surface; return 0; }
void kwl_surface_size(const struct kwl_object *surface, uint32_t *width, uint32_t *height) { *width = surface->window_width; *height = surface->window_height; }
int kwl_ime_choose(struct kwl_server *server, int on) { (void)server; (void)on; return 0; }
int kwl_ime_key_early(struct kwl_server *server, uint32_t time, uint32_t key, uint32_t state) { (void)server; (void)time; (void)key; (void)state; return 0; }
int kwl_ime_key_grab(struct kwl_server *server, uint32_t time, uint32_t key, uint32_t state, int repeat) { (void)server; (void)time; (void)key; (void)state; (void)repeat; return 0; }
int kwl_network_key(struct kwl_server *server, uint32_t key, uint32_t state) { (void)server; (void)key; (void)state; return 0; }
void kwl_key_ask_pressed(struct kwl_object *surface) { (void)surface; }
int kwl_input_unknown(struct kwl_server *server) { (void)server; return 0; }
int kwl_log_frames(struct kwl_server *server) { (void)server; return 0; }
unsigned kwl_clipboard_history_count(struct kwl_server *server) { (void)server; return 0U; }
void kwl_hand_clear(struct kwl_hand_ink *ink) { (void)ink; }
void kwl_keyboard_inset_notify(struct kwl_server *server, const int32_t *panel) { (void)server; (void)panel; }
struct kwl_text_input *kwl_text_input_current(struct kwl_server *server) { (void)server; return NULL; }

void kwl_seat_frame(struct kwl_server *server) { (void)server; test_heard.frames++; }

/* A window's frame starts a resize, which the seat's release ends. */
int
kwl_toplevel_resize_start(
	struct kwl_server *server,
	struct kwl_object *surface,
	uint32_t edges)
{
	(void)edges;
	server->resize = surface;
	test_heard.resizes++;
	return 0;
}

/* A button given to the compositor again, as the seat does. */
int
kwl_seat_button_shell(
	struct kwl_server *server,
	uint32_t time,
	uint32_t button,
	uint32_t state)
{
	int taken;

	(void)time;
	server->buttons_down &= ~1U;
	if (state != 0U)
		server->buttons_down |= 1U;

	/* A resize takes the release that ends it. */
	if (state == 0U && server->resize != NULL) {
		server->resize = NULL;
		test_heard.resizes_ended++;
		return 1;
	}

	/* The shell. */
	taken = kwl_glass_button(server, button, state);
	return taken;
}

/* A key of the on-screen keyboard reaches the window: its press is kept. */
void
kwl_seat_key_deliver(
	struct kwl_server *server,
	uint32_t time,
	uint32_t key,
	uint32_t state)
{
	(void)server;
	(void)time;
	if (state == 0U || test_heard.key_count >= 8U)
		return;
	test_heard.keys[test_heard.key_count] = key;
	test_heard.key_count++;
}

/* The seat's delivery to the window under the pointer: counted. */
void
kwl_seat_button_deliver(
	struct kwl_server *server,
	uint32_t time,
	uint32_t button,
	uint32_t state)
{
	(void)time;
	if (button != KWL_BUTTON_LEFT) {
		test_heard.right++;
		return;
	}

	/* The left button's release. */
	if (state == 0U) {
		test_heard.releases++;
		return;
	}

	/* Its press, where the pointer is said to be. */
	test_heard.presses++;
	test_heard.press_x = server->pointer_x;
	test_heard.press_y = server->pointer_y;
}

/* A finger given to the window where it touched. */
int
kwl_touch_shell_handback(
	struct kwl_server *server,
	int32_t x,
	int32_t y,
	uint32_t time,
	int lifted)
{
	(void)server;
	(void)time;
	test_heard.fingers++;
	if (lifted)
		test_heard.taps++;
	test_heard.press_x = x;
	test_heard.press_y = y;
	return 1;
}

/* The window leaves fullscreen. */
int
kwl_window_leave_fullscreen(
	struct kwl_object *surface)
{
	surface->fullscreen = 0;
	test_heard.left++;
	return 0;
}

/* The one output is the whole space. */
int
kwl_output_rect(
	struct kwl_server *server,
	unsigned slot,
	struct kwl_plane_rect *rect)
{
	(void)slot;
	rect->x = 0;
	rect->y = 0;
	rect->width = server->width;
	rect->height = server->height;
	return 1;
}

/* Runs the checks; exits 0 when all hold. */
int
main(
	void)
{
	/* The rule alone, then the shell with it. */
	case_rule();
	case_desktop();
	case_on_home();
	case_on_wiseview();
	case_held_past();
	case_pad_closes();
	case_pad_held();
	case_pad_quick();
	case_kept();
	case_fullscreen_click();
	case_fullscreen_swipe();
	case_fullscreen_drag();
	case_fullscreen_changed();
	case_fullscreen_not();
	case_game();
	case_corner_click();
	case_corner_drag();
	case_corner_changed();
	case_corner_swipe();
	case_corner_panel();
	case_corner_window();

	/* Succeeded when none failed. */
	fprintf(stderr, "edge-screens host test: %u checks, %u failures\n", test_checks, test_failures);
	return test_failures == 0U ? 0 : 1;
}

/* The rule: only the swipe from one screen to the other is dead. */
static void
case_rule(
	void)
{
	unsigned both;

	both = KWL_EDGE_COVER_HOME | KWL_EDGE_COVER_WISEVIEW;
	test_check(!kwl_edge_swipe_dead(KWL_EDGE_TOP_BAND, 0U), "the top edge lives", TEST_DESKTOP);
	test_check(!kwl_edge_swipe_dead(KWL_EDGE_BOTTOM_STRIP, 0U), "the bottom edge lives", TEST_DESKTOP);
	test_check(kwl_edge_swipe_dead(KWL_EDGE_TOP_BAND, KWL_EDGE_COVER_HOME), "the top edge is dead", TEST_HOME);
	test_check(!kwl_edge_swipe_dead(KWL_EDGE_BOTTOM_STRIP, KWL_EDGE_COVER_HOME), "the bottom edge is Home's", TEST_HOME);
	test_check(kwl_edge_swipe_dead(KWL_EDGE_BOTTOM_STRIP, KWL_EDGE_COVER_WISEVIEW), "the bottom edge is dead", TEST_WISEVIEW);
	test_check(!kwl_edge_swipe_dead(KWL_EDGE_TOP_BAND, KWL_EDGE_COVER_WISEVIEW), "the top edge is Wiseview's", TEST_WISEVIEW);
	test_check(kwl_edge_swipe_dead(KWL_EDGE_TOP_BAND, both) && kwl_edge_swipe_dead(KWL_EDGE_BOTTOM_STRIP, both), "both are dead over both", TEST_HOME);
}

/* From the desktop each edge opens its screen, by the pad, a finger and the mouse. */
static void
case_desktop(
	void)
{
	test_start(TEST_DESKTOP);
	test_pad(KWL_TOUCHPAD_GESTURE_BOTTOM2);
	test_check(test_home_open() && !test_wiseview_open(), "the pad's bottom edge opens Home", TEST_DESKTOP);

	test_start(TEST_DESKTOP);
	test_pad(KWL_TOUCHPAD_GESTURE_TOP2);
	test_check(test_wiseview_open() && !test_home_open(), "the pad's top edge opens Wiseview", TEST_DESKTOP);

	test_start(TEST_DESKTOP);
	test_pad(KWL_TOUCHPAD_GESTURE_UP3);
	test_check(test_wiseview_open(), "three fingers up open Wiseview", TEST_DESKTOP);

	test_start(TEST_DESKTOP);
	test_swipe(TEST_MIDDLE, TEST_HEIGHT - 5, 300, KWL_CONTACT_TOUCH);
	test_check(test_home_open() && !test_wiseview_open(), "a finger from the bottom edge opens Home", TEST_DESKTOP);

	test_start(TEST_DESKTOP);
	test_swipe(TEST_MIDDLE, TEST_HEIGHT - 5, 300, KWL_CONTACT_POINTER);
	test_check(test_home_open(), "the mouse from the bottom edge opens Home", TEST_DESKTOP);

	test_start(TEST_DESKTOP);
	test_swipe(TEST_MIDDLE, 5, 400, KWL_CONTACT_TOUCH);
	test_check(test_wiseview_open() && !test_home_open(), "a finger from the top edge opens Wiseview", TEST_DESKTOP);
}

/* On App Home a finger's swipe from the top edge does nothing, wherever in its width and depth the finger lands. */
static void
case_on_home(
	void)
{
	static const enum test_screen screens[] = { TEST_HOME, TEST_HOME_OPENING, TEST_HOME_CLOSING };
	static const int32_t places[] = { 10, 60, TEST_MIDDLE, TEST_WIDTH - 5 };
	unsigned index;
	unsigned place;

	for (index = 0U; index < 3U; index++) {
		test_start(screens[index]);
		test_pad(KWL_TOUCHPAD_GESTURE_UP3);
		test_stays(screens[index], "three fingers up");

		for (place = 0U; place < 4U; place++) {
			test_start(screens[index]);
			test_swipe(places[place], 2, 500, KWL_CONTACT_TOUCH);
			test_stays(screens[index], "a finger from the top edge");

			test_start(screens[index]);
			test_swipe(places[place], 55, 500, KWL_CONTACT_TOUCH);
			test_stays(screens[index], "a finger landing below the edge");
		}
	}
}

/* On Wiseview a finger's and the mouse's swipe from the bottom edge does nothing. */
static void
case_on_wiseview(
	void)
{
	static const enum test_screen screens[] = { TEST_WISEVIEW, TEST_WISEVIEW_OPENING, TEST_WISEVIEW_CLOSING };
	unsigned index;

	for (index = 0U; index < 3U; index++) {
		test_start(screens[index]);
		test_swipe(TEST_MIDDLE, TEST_HEIGHT - 3, 200, KWL_CONTACT_TOUCH);
		test_stays(screens[index], "a finger from the bottom edge");

		test_start(screens[index]);
		test_swipe(TEST_MIDDLE, TEST_HEIGHT - 50, 200, KWL_CONTACT_TOUCH);
		test_stays(screens[index], "a finger landing above the edge");

		test_start(screens[index]);
		test_swipe(TEST_MIDDLE, TEST_HEIGHT - 3, 200, KWL_CONTACT_POINTER);
		test_stays(screens[index], "the mouse from the bottom edge");
	}
}

/* A swipe that began while a screen was closing opens nothing after it has gone, and its motion and release stay the shell's. */
static void
case_held_past(
	void)
{
	int taken;

	/* The finger from the top edge, Home gone before it moves. */
	test_start(TEST_HOME_CLOSING);
	(void)test_press(TEST_MIDDLE, 2, KWL_CONTACT_TOUCH);
	test_now += TEST_SETTLED;
	kwl_home_tick(&test_server);
	test_check(!test_home_open(), "Home has closed", TEST_HOME_CLOSING);
	test_move(TEST_MIDDLE, 100, KWL_CONTACT_TOUCH);
	test_move(TEST_MIDDLE, 400, KWL_CONTACT_TOUCH);
	taken = test_release(KWL_CONTACT_TOUCH);
	test_check(taken && !test_wiseview_open() && !test_home_open(), "the finger held past Home opens nothing", TEST_HOME_CLOSING);

	/* The mouse from the bottom edge, Wiseview gone before it is let go. */
	test_start(TEST_WISEVIEW_CLOSING);
	(void)test_press(TEST_MIDDLE, TEST_HEIGHT - 3, KWL_CONTACT_POINTER);
	test_server.wiseview = 0.0f;
	test_server.wiseview_moving = 0;
	test_move(TEST_MIDDLE, 500, KWL_CONTACT_POINTER);
	taken = test_release(KWL_CONTACT_POINTER);
	test_check(taken && !test_wiseview_open() && !test_home_open(), "the mouse held past Wiseview opens nothing", TEST_WISEVIEW_CLOSING);

	/* A pad's swipe begun on Home goes on when Home has gone: its later phases do nothing. */
	test_start(TEST_HOME);
	kwl_glass_gesture(&test_server, KWL_TOUCHPAD_GESTURE_TOP2, KWL_TOUCHPAD_PHASE_BEGIN, 3000, 0);
	test_server.home = 0.0f;
	test_server.home_to = 0.0f;
	kwl_glass_gesture(&test_server, KWL_TOUCHPAD_GESTURE_TOP2, KWL_TOUCHPAD_PHASE_UPDATE, 40000, 0);
	kwl_glass_gesture(&test_server, KWL_TOUCHPAD_GESTURE_TOP2, KWL_TOUCHPAD_PHASE_END, 40000, 900);
	test_check(!test_wiseview_open(), "the pad's swipe past Home opens nothing", TEST_HOME);
}

/* The touch pad's swipe closes the screen it begins on, by its animation from where it is; the rest of the swipe starts nothing. */
static void
case_pad_closes(
	void)
{
	static const uint32_t ends[] = { KWL_TOUCHPAD_PHASE_END, KWL_TOUCHPAD_PHASE_CANCEL };
	uint64_t started;
	float before;
	unsigned index;

	for (index = 0U; index < 2U; index++) {
		/* App Home, open. */
		test_start(TEST_HOME);
		kwl_glass_gesture(&test_server, KWL_TOUCHPAD_GESTURE_TOP2, KWL_TOUCHPAD_PHASE_BEGIN, 3000, 0);
		test_check(test_server.home_moving && test_server.home_from == 1.0f && test_server.home_to == 0.0f,
			   "the pad's top edge starts Home's fade", TEST_HOME);
		test_pass(80U);
		kwl_glass_gesture(&test_server, KWL_TOUCHPAD_GESTURE_TOP2, KWL_TOUCHPAD_PHASE_UPDATE, 20000, 0);
		before = kwl_home_progress(&test_server);
		test_check(before > 0.0f && before < 1.0f && test_server.home_from == 1.0f, "Home is part of its way", TEST_HOME);
		kwl_glass_gesture(&test_server, KWL_TOUCHPAD_GESTURE_TOP2, ends[index], 40000, 900);
		test_check(kwl_home_progress(&test_server) == before, "the swipe's end leaves the fade alone", TEST_HOME);
		test_pass(TEST_SETTLED);
		test_check(kwl_glass_covers(&test_server) == 0U && !test_server.wiseview_pad && !test_server.home_pad,
			   "Home has gone and Wiseview has not come", TEST_HOME);

		/* The next swipe is a new one: from the desktop it opens Wiseview. */
		test_pad(KWL_TOUCHPAD_GESTURE_TOP2);
		test_check(test_wiseview_open() && !test_home_open(), "the next one opens Wiseview", TEST_HOME);

		/* Wiseview, open. */
		test_start(TEST_WISEVIEW);
		kwl_glass_gesture(&test_server, KWL_TOUCHPAD_GESTURE_BOTTOM2, KWL_TOUCHPAD_PHASE_BEGIN, 3000, 0);
		test_check(test_server.wiseview_moving && test_server.wiseview_from == 1.0f && test_server.wiseview_to == 0.0f,
			   "the pad's bottom edge starts Wiseview's fade", TEST_WISEVIEW);
		started = test_server.wiseview_start_ms;
		test_pass(80U);
		kwl_glass_gesture(&test_server, KWL_TOUCHPAD_GESTURE_BOTTOM2, KWL_TOUCHPAD_PHASE_UPDATE, 20000, 0);
		kwl_glass_gesture(&test_server, KWL_TOUCHPAD_GESTURE_BOTTOM2, ends[index], 40000, 900);
		test_check(test_server.wiseview_moving && test_server.wiseview_from == 1.0f && test_server.wiseview_start_ms == started,
			   "the swipe's end leaves the fade alone", TEST_WISEVIEW);
		test_pass(TEST_SETTLED);
		test_check(kwl_glass_covers(&test_server) == 0U && !test_server.wiseview_pad && !test_server.home_pad,
			   "Wiseview has gone and Home has not come", TEST_WISEVIEW);

		/* The next one opens App Home. */
		test_pad(KWL_TOUCHPAD_GESTURE_BOTTOM2);
		test_check(test_home_open() && !test_wiseview_open(), "the next one opens Home", TEST_WISEVIEW);
	}

	/* On its way open, a screen turns back from where it is. */
	test_start(TEST_HOME_OPENING);
	before = kwl_home_progress(&test_server);
	test_pad(KWL_TOUCHPAD_GESTURE_TOP2);
	test_check(before > 0.0f && before < 1.0f && test_server.home_from == before && test_server.home_to == 0.0f && !test_wiseview_open(),
		   "the pad's top edge turns Home back", TEST_HOME_OPENING);
	test_start(TEST_WISEVIEW_OPENING);
	test_pad(KWL_TOUCHPAD_GESTURE_BOTTOM2);
	test_check(test_server.wiseview_from > 0.0f && test_server.wiseview_from < 1.0f && test_server.wiseview_to == 0.0f && !test_home_open(),
		   "the pad's bottom edge turns Wiseview back", TEST_WISEVIEW_OPENING);

	/* On its way closed, it goes on as it is; so does Home when the swipe down begins below the edge. */
	test_start(TEST_HOME_CLOSING);
	test_pad(KWL_TOUCHPAD_GESTURE_TOP2);
	test_stays(TEST_HOME_CLOSING, "the pad's top edge");
	test_start(TEST_HOME_CLOSING);
	test_pad(KWL_TOUCHPAD_GESTURE_DOWN2);
	test_stays(TEST_HOME_CLOSING, "the pad's swipe down");
	test_start(TEST_WISEVIEW_CLOSING);
	test_pad(KWL_TOUCHPAD_GESTURE_BOTTOM2);
	test_stays(TEST_WISEVIEW_CLOSING, "the pad's bottom edge");
}

/* While a finger or a button holds a screen, the touch pad's swipe leaves it, and what holds it ends as ever. */
static void
case_pad_held(
	void)
{
	/* A finger that turns App Home's pages. */
	test_start(TEST_HOME);
	(void)test_press(TEST_MIDDLE, 300, KWL_CONTACT_TOUCH);
	test_move(TEST_MIDDLE - 40, 302, KWL_CONTACT_TOUCH);
	test_pad(KWL_TOUCHPAD_GESTURE_TOP2);
	test_check(test_home_open() && test_server.home_page_dragging && !test_wiseview_open(), "a page's drag keeps Home", TEST_HOME);
	(void)test_release(KWL_CONTACT_TOUCH);
	test_check(test_home_open() && !test_server.home_page_press, "and ends as ever", TEST_HOME);

	/* A press the edge holds on Wiseview: its release is still a tap's. */
	test_start(TEST_WISEVIEW);
	(void)test_press(TEST_MIDDLE, TEST_HEIGHT - 3, KWL_CONTACT_TOUCH);
	test_pad(KWL_TOUCHPAD_GESTURE_BOTTOM2);
	test_check(test_wiseview_open() && test_server.edge_dead && !test_home_open(), "a held press keeps Wiseview", TEST_WISEVIEW);
	(void)test_release(KWL_CONTACT_TOUCH);
	test_check(!test_wiseview_open() && !test_server.edge_dead, "and its tap closes it", TEST_WISEVIEW);

	/* A finger that is pulling Wiseview open. */
	test_start(TEST_DESKTOP);
	(void)test_press(TEST_MIDDLE, 5, KWL_CONTACT_TOUCH);
	test_move(TEST_MIDDLE, 200, KWL_CONTACT_TOUCH);
	test_pad(KWL_TOUCHPAD_GESTURE_BOTTOM2);
	test_check(test_server.wiseview_gesture && !test_home_open(), "a finger's pull keeps Wiseview", TEST_WISEVIEW_OPENING);
	test_move(TEST_MIDDLE, 500, KWL_CONTACT_TOUCH);
	(void)test_release(KWL_CONTACT_TOUCH);
	test_check(test_wiseview_open(), "and opens it", TEST_WISEVIEW_OPENING);
}

/* Two fingers too quick for the edges' swipes scroll: up from the bottom edge it leaves either screen open, down from the top edge it chooses on Wiseview. */
static void
case_pad_quick(
	void)
{
	int taken;

	/* Up 20 mm on App Home: its pages', as the wheel. */
	test_start(TEST_HOME);
	taken = kwl_glass_pad_scroll(&test_server, 8, 0, 1);
	test_check(!taken, "the shell leaves the scroll to Home", TEST_HOME);
	taken = kwl_home_axis(&test_server, 8, 0);
	test_check(taken && test_home_open() && !test_wiseview_open(), "a quick swipe up keeps Home", TEST_HOME);

	/* Up 20 mm on Wiseview does nothing. */
	test_start(TEST_WISEVIEW);
	taken = kwl_glass_pad_scroll(&test_server, 8, 0, 1);
	kwl_glass_gesture(&test_server, KWL_TOUCHPAD_GESTURE_SWIPE2, KWL_TOUCHPAD_PHASE_END, 0, 0);
	test_check(taken, "Wiseview takes the scroll", TEST_WISEVIEW);
	test_stays(TEST_WISEVIEW, "a quick swipe up");

	/* Down 20 mm on Wiseview chooses, as the slow swipe from the top edge. */
	test_start(TEST_WISEVIEW);
	taken = kwl_glass_pad_scroll(&test_server, -8, 0, 1);
	kwl_glass_gesture(&test_server, KWL_TOUCHPAD_GESTURE_SWIPE2, KWL_TOUCHPAD_PHASE_END, 0, 0);
	test_check(taken && !test_wiseview_open() && !test_home_open(), "a quick swipe down chooses on Wiseview", TEST_WISEVIEW);
}

/* What the edges and the closing swipes did besides stays. */
static void
case_kept(
	void)
{
	/* The pad's swipe down and a drag down from the middle close Home. */
	test_start(TEST_HOME);
	test_pad(KWL_TOUCHPAD_GESTURE_DOWN2);
	test_check(!test_home_open(), "the pad's swipe down closes Home", TEST_HOME);
	test_start(TEST_HOME);
	test_swipe(TEST_MIDDLE, 300, 600, KWL_CONTACT_TOUCH);
	test_check(!test_home_open() && !test_wiseview_open(), "a drag down closes Home", TEST_HOME);

	/* A tap on the launcher, held as the edge's until it lifts, closes Home. */
	test_start(TEST_HOME);
	(void)test_press(10, 10, KWL_CONTACT_TOUCH);
	(void)test_release(KWL_CONTACT_TOUCH);
	test_check(!test_home_open(), "a tap on the launcher closes Home", TEST_HOME);

	/* A drag across from the top edge is Home's. */
	test_start(TEST_HOME);
	(void)test_press(TEST_MIDDLE, 20, KWL_CONTACT_TOUCH);
	test_move(TEST_MIDDLE - 40, 22, KWL_CONTACT_TOUCH);
	test_check(test_server.home_page_press && test_server.home_page_dragging, "a drag across turns Home's pages", TEST_HOME);
	(void)test_release(KWL_CONTACT_TOUCH);
	test_check(test_home_open(), "and leaves it open", TEST_HOME);

	/* A tap at the bottom edge closes Wiseview, for a finger and the mouse, as one beside the tiles. */
	test_start(TEST_WISEVIEW);
	(void)test_press(TEST_MIDDLE, TEST_HEIGHT - 3, KWL_CONTACT_TOUCH);
	(void)test_release(KWL_CONTACT_TOUCH);
	test_check(!test_wiseview_open() && !test_home_open(), "a tap at the bottom edge closes Wiseview", TEST_WISEVIEW);
	test_start(TEST_WISEVIEW);
	(void)test_press(TEST_MIDDLE, 400, KWL_CONTACT_POINTER);
	(void)test_release(KWL_CONTACT_POINTER);
	test_check(!test_wiseview_open(), "a click beside the tiles closes Wiseview", TEST_WISEVIEW);
	test_start(TEST_WISEVIEW);
	test_pad(KWL_TOUCHPAD_GESTURE_TOP2);
	test_check(!test_wiseview_open(), "the pad's top edge still chooses on Wiseview", TEST_WISEVIEW);
}

/* A press in the fullscreen window's bottom edge let go without a swipe is one click of the window, at the point of the press. */
static void
case_fullscreen_click(
	void)
{
	/* The mouse's, held still. */
	test_fullscreen();
	test_seat_press(TEST_MIDDLE, TEST_HEIGHT - 5, KWL_CONTACT_POINTER);
	test_check(test_heard.presses == 0U, "the press waits", TEST_DESKTOP);
	test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_POINTER);
	test_check(test_heard.presses == 1U && test_heard.releases == 1U && test_heard.left == 0U, "a click reaches the window once", TEST_DESKTOP);
	test_check(test_heard.press_x == TEST_MIDDLE && test_heard.press_y == TEST_HEIGHT - 5, "where it was pressed", TEST_DESKTOP);

	/* The mouse's, trembling: the pointer is back where it is afterwards. */
	test_fullscreen();
	test_seat_press(TEST_MIDDLE, TEST_HEIGHT - 5, KWL_CONTACT_POINTER);
	test_seat_motion(TEST_MIDDLE + 6, TEST_HEIGHT - 11, KWL_CONTACT_POINTER);
	test_check(test_heard.motions == 0U, "a little motion waits", TEST_DESKTOP);
	test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_POINTER);
	test_check(test_heard.presses == 1U && test_heard.releases == 1U, "a trembling click reaches the window once", TEST_DESKTOP);
	test_check(test_heard.press_x == TEST_MIDDLE && test_heard.press_y == TEST_HEIGHT - 5, "where it was pressed", TEST_DESKTOP);
	test_check(test_server.pointer_x == TEST_MIDDLE + 6 && test_server.pointer_y == TEST_HEIGHT - 11, "and the pointer stays", TEST_DESKTOP);

	/* What follows is the window's again. */
	test_seat_motion(TEST_MIDDLE, 100, KWL_CONTACT_POINTER);
	test_seat_press(TEST_MIDDLE, 100, KWL_CONTACT_POINTER);
	test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_POINTER);
	test_check(test_heard.motions == 1U && test_heard.presses == 2U && test_heard.releases == 2U, "a click above goes on as before", TEST_DESKTOP);

	/* A finger's tap, given by the finger's own events. */
	test_fullscreen();
	test_seat_press(TEST_MIDDLE, TEST_HEIGHT - 5, KWL_CONTACT_TOUCH);
	test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_TOUCH);
	test_check(test_heard.fingers == 1U && test_heard.taps == 1U && test_heard.presses == 0U, "a tap reaches the window once", TEST_DESKTOP);
	test_check(test_heard.press_x == TEST_MIDDLE && test_heard.press_y == TEST_HEIGHT - 5, "where it touched", TEST_DESKTOP);

	/* The right button never waited. */
	test_fullscreen();
	test_server.pointer_x = TEST_MIDDLE;
	test_server.pointer_y = TEST_HEIGHT - 5;
	test_seat_button(KWL_BUTTON_LEFT + 1U, 1U, KWL_CONTACT_POINTER);
	test_seat_button(KWL_BUTTON_LEFT + 1U, 0U, KWL_CONTACT_POINTER);
	test_check(test_heard.right == 2U && test_heard.presses == 0U, "the right button is the window's at once", TEST_DESKTOP);
}

/* The swipe up takes the window back, and the window hears nothing of it, nor of one given up. */
static void
case_fullscreen_swipe(
	void)
{
	static const enum kwl_contact_source sources[] = { KWL_CONTACT_POINTER, KWL_CONTACT_TOUCH };
	unsigned index;
	int32_t up;

	for (index = 0U; index < 2U; index++) {
		/* Far enough up, a little askew. */
		test_fullscreen();
		test_seat_press(TEST_MIDDLE, TEST_HEIGHT - 5, sources[index]);
		for (up = 4; up <= 100; up += 4)
			test_seat_motion(TEST_MIDDLE + up / 4, TEST_HEIGHT - 5 - up, sources[index]);
		test_check(test_heard.left == 1U, "the swipe up leaves fullscreen", TEST_DESKTOP);
		test_seat_button(KWL_BUTTON_LEFT, 0U, sources[index]);
		test_check(test_heard.left == 1U && test_heard.presses == 0U && test_heard.releases == 0U &&
			   test_heard.motions == 0U && test_heard.fingers == 0U, "and the window hears nothing of it", TEST_DESKTOP);

		/* Half of the way and back. */
		test_fullscreen();
		test_seat_press(TEST_MIDDLE, TEST_HEIGHT - 5, sources[index]);
		test_seat_motion(TEST_MIDDLE, TEST_HEIGHT - 45, sources[index]);
		test_seat_motion(TEST_MIDDLE, TEST_HEIGHT - 5, sources[index]);
		test_seat_button(KWL_BUTTON_LEFT, 0U, sources[index]);
		test_check(test_heard.left == 0U && test_heard.presses == 0U && test_heard.releases == 0U &&
			   test_heard.fingers == 0U, "a swipe given up does nothing", TEST_DESKTOP);
	}
}

/* A drag across is the window's from its press on. */
static void
case_fullscreen_drag(
	void)
{
	/* The mouse's: the press where it was, then the motions and the release. */
	test_fullscreen();
	test_seat_press(TEST_MIDDLE, TEST_HEIGHT - 5, KWL_CONTACT_POINTER);
	test_seat_motion(TEST_MIDDLE + 20, TEST_HEIGHT - 7, KWL_CONTACT_POINTER);
	test_check(test_heard.presses == 1U && test_heard.motions == 1U && test_heard.releases == 0U, "a drag across reaches the window", TEST_DESKTOP);
	test_check(test_heard.press_x == TEST_MIDDLE && test_heard.press_y == TEST_HEIGHT - 5, "from where it was pressed", TEST_DESKTOP);
	test_seat_motion(TEST_MIDDLE + 60, TEST_HEIGHT - 200, KWL_CONTACT_POINTER);
	test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_POINTER);
	test_check(test_heard.presses == 1U && test_heard.motions == 2U && test_heard.releases == 1U && test_heard.left == 0U, "and stays its, also going up", TEST_DESKTOP);

	/* A finger's: given while it is down. */
	test_fullscreen();
	test_seat_press(TEST_MIDDLE, TEST_HEIGHT - 5, KWL_CONTACT_TOUCH);
	test_seat_motion(TEST_MIDDLE - 20, TEST_HEIGHT - 5, KWL_CONTACT_TOUCH);
	test_check(test_heard.fingers == 1U && test_heard.taps == 0U && test_heard.presses == 0U, "a finger's drag across is given", TEST_DESKTOP);
}

/* A window that is not the one pressed any more hears nothing. */
static void
case_fullscreen_changed(
	void)
{
	/* The window left fullscreen by itself. */
	test_fullscreen();
	test_seat_press(TEST_MIDDLE, TEST_HEIGHT - 5, KWL_CONTACT_POINTER);
	test_window.fullscreen = 0;
	test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_POINTER);
	test_check(test_heard.presses == 0U && test_heard.releases == 0U, "a window that left fullscreen hears no click", TEST_DESKTOP);

	/* Another fullscreen window came on top, also when the pointer moves across. */
	test_fullscreen();
	test_seat_press(TEST_MIDDLE, TEST_HEIGHT - 5, KWL_CONTACT_POINTER);
	test_other = test_window;
	test_top = &test_other;
	test_seat_motion(TEST_MIDDLE + 40, TEST_HEIGHT - 5, KWL_CONTACT_POINTER);
	test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_POINTER);
	test_check(test_heard.presses == 0U && test_heard.releases == 0U && test_heard.motions == 0U, "another window hears no click", TEST_DESKTOP);

	/* The release went to something else (a dialog): the next motion presses nothing. */
	test_fullscreen();
	test_seat_press(TEST_MIDDLE, TEST_HEIGHT - 5, KWL_CONTACT_POINTER);
	test_server.buttons_down = 0U;
	test_seat_motion(TEST_MIDDLE + 40, TEST_HEIGHT - 5, KWL_CONTACT_POINTER);
	test_check(test_heard.presses == 0U && test_heard.motions == 1U, "a press whose release went elsewhere is gone", TEST_DESKTOP);
}

/* Without a fullscreen window the bottom edge is App Home's as before. */
static void
case_fullscreen_not(
	void)
{
	test_start(TEST_DESKTOP);
	memset(&test_heard, 0, sizeof(test_heard));
	test_seat_press(TEST_MIDDLE, TEST_HEIGHT - 5, KWL_CONTACT_TOUCH);
	test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_TOUCH);
	test_check(test_heard.fingers == 0U && test_heard.presses == 0U && !test_home_open(), "a tap at the desktop's bottom edge does nothing", TEST_DESKTOP);
	test_swipe(TEST_MIDDLE, TEST_HEIGHT - 5, 300, KWL_CONTACT_TOUCH);
	test_check(test_home_open() && test_heard.fingers == 0U && test_heard.left == 0U, "a swipe there opens Home", TEST_DESKTOP);
}

/* A press from any edge or corner of a game's is the window's at once, as all that follows it; App Home still opens. */
static void
case_game(
	void)
{
	/* Where each press begins and how far it goes, inward. */
	static const int32_t places[8][4] = {
		{ TEST_MIDDLE, TEST_HEIGHT - 5, 0, -300 },
		{ TEST_MIDDLE, 5, 0, 300 },
		{ 1, 400, 300, 0 },
		{ TEST_WIDTH - 1, 400, -300, 0 },
		{ 5, 5, 200, 200 },
		{ TEST_WIDTH - 5, 5, -200, 200 },
		{ 5, TEST_HEIGHT - 5, 200, -200 },
		{ TEST_WIDTH - 5, TEST_HEIGHT - 5, -200, -200 }
	};
	static const enum kwl_contact_source sources[] = { KWL_CONTACT_POINTER, KWL_CONTACT_TOUCH };
	unsigned index;
	unsigned place;
	unsigned presses;
	unsigned releases;
	int32_t step;
	int32_t x;
	int32_t y;

	/* The mouse, then a finger, from each place. */
	for (index = 0U; index < 2U; index++) {
		/* A finger's press and release reach the window by its own touch events, which the seat's delivery does not count. */
		presses = 0U;
		releases = 0U;
		if (sources[index] == KWL_CONTACT_POINTER) {
			presses = 1U;
			releases = 1U;
		}

		for (place = 0U; place < 8U; place++) {
			test_game();
			test_seat_press(places[place][0], places[place][1], sources[index]);
			test_check(!test_shell_took && test_heard.presses == presses, "a game's press at an edge is the window's at once", TEST_DESKTOP);

			/* Each motion inward is the window's. */
			for (step = 1; step <= TEST_GAME_STEPS; step++) {
				x = places[place][0] + places[place][2] * step / TEST_GAME_STEPS;
				y = places[place][1] + places[place][3] * step / TEST_GAME_STEPS;
				test_seat_motion(x, y, sources[index]);
			}
			test_check(test_heard.motions == TEST_GAME_STEPS, "each motion is the window's", TEST_DESKTOP);

			/* The release too, and nothing has opened or left fullscreen. */
			test_seat_button(KWL_BUTTON_LEFT, 0U, sources[index]);
			test_check(!test_shell_took && test_heard.releases == releases, "its release is the window's", TEST_DESKTOP);
			test_check(kwl_glass_covers(&test_server) == 0U && !kwl_keyboard_showing(), "nothing opens", TEST_DESKTOP);
			test_check(test_heard.left == 0U && test_window.fullscreen == 1U, "it stays fullscreen", TEST_DESKTOP);
			test_check(test_heard.fingers == 0U, "nothing is given back", TEST_DESKTOP);
		}
	}

	/* The touch pad's edges do nothing. */
	test_game();
	test_pad(KWL_TOUCHPAD_GESTURE_BOTTOM2);
	test_check(test_heard.left == 0U && kwl_glass_covers(&test_server) == 0U, "the pad's bottom edge does nothing", TEST_DESKTOP);
	test_game();
	test_pad(KWL_TOUCHPAD_GESTURE_TOP2);
	test_check(test_heard.left == 0U && kwl_glass_covers(&test_server) == 0U, "nor its top edge", TEST_DESKTOP);

	/* The Windows key's toggle opens App Home over a game. */
	test_game();
	kwl_home_toggle(&test_server, "super");
	test_pass(TEST_SETTLED);
	test_check(test_home_open(), "the Windows key opens App Home over a game", TEST_DESKTOP);

	/* Another fullscreen window leaves fullscreen as before. */
	test_fullscreen();
	test_pad(KWL_TOUCHPAD_GESTURE_BOTTOM2);
	test_check(test_heard.left == 1U, "a window that is no game leaves fullscreen", TEST_DESKTOP);
}

/* The desktop with a game's fullscreen window on top, which has heard nothing. */
static void
test_game(
	void)
{
	test_fullscreen();
	test_window.content_type = TEST_CONTENT_GAME;
}

/* A press in a bottom corner let go without a swipe is one click of the fullscreen window, at the point of the press. */
static void
case_corner_click(
	void)
{
	static const int32_t places[] = { 5, TEST_WIDTH - 5 };
	unsigned index;

	for (index = 0U; index < 2U; index++) {
		/* The mouse's, trembling: the pointer is back where it is afterwards. */
		test_fullscreen();
		test_seat_press(places[index], TEST_HEIGHT - 9, KWL_CONTACT_POINTER);
		test_seat_motion(places[index] + 2, TEST_HEIGHT - 12, KWL_CONTACT_POINTER);
		test_check(test_heard.presses == 0U && test_heard.motions == 0U, "the corner's press waits", TEST_DESKTOP);
		test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_POINTER);
		test_check(test_heard.presses == 1U && test_heard.releases == 1U && test_heard.left == 0U, "a corner's click reaches the window once", TEST_DESKTOP);
		test_check(test_heard.press_x == places[index] && test_heard.press_y == TEST_HEIGHT - 9, "where it was pressed", TEST_DESKTOP);
		test_check(test_server.pointer_x == places[index] + 2 && test_server.pointer_y == TEST_HEIGHT - 12, "and the pointer stays", TEST_DESKTOP);

		/* The part of the corner above the bottom edge's strip. */
		test_fullscreen();
		test_seat_press(places[index], TEST_HEIGHT - 25, KWL_CONTACT_POINTER);
		test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_POINTER);
		test_check(test_heard.presses == 1U && test_heard.releases == 1U, "so does one above the strip", TEST_DESKTOP);

		/* What follows is the window's again. */
		test_seat_motion(TEST_MIDDLE, 100, KWL_CONTACT_POINTER);
		test_seat_press(TEST_MIDDLE, 100, KWL_CONTACT_POINTER);
		test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_POINTER);
		test_check(test_heard.motions == 1U && test_heard.presses == 2U && test_heard.releases == 2U, "a click above goes on as before", TEST_DESKTOP);

		/* A finger's tap, given by the finger's own events. */
		test_fullscreen();
		test_seat_press(places[index], TEST_HEIGHT - 9, KWL_CONTACT_TOUCH);
		test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_TOUCH);
		test_check(test_heard.fingers == 1U && test_heard.taps == 1U && test_heard.presses == 0U, "a corner's tap reaches the window once", TEST_DESKTOP);
		test_check(test_heard.press_x == places[index] && test_heard.press_y == TEST_HEIGHT - 9, "where it touched", TEST_DESKTOP);

		/* The right button never waited. */
		test_fullscreen();
		test_server.pointer_x = places[index];
		test_server.pointer_y = TEST_HEIGHT - 9;
		test_seat_button(KWL_BUTTON_LEFT + 1U, 1U, KWL_CONTACT_POINTER);
		test_seat_button(KWL_BUTTON_LEFT + 1U, 0U, KWL_CONTACT_POINTER);
		test_check(test_heard.right == 2U && test_heard.presses == 0U, "the right button is the window's at once", TEST_DESKTOP);
	}

	/* Without a fullscreen window nothing is given. */
	test_start(TEST_DESKTOP);
	memset(&test_heard, 0, sizeof(test_heard));
	test_seat_press(5, TEST_HEIGHT - 9, KWL_CONTACT_TOUCH);
	test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_TOUCH);
	test_check(test_heard.fingers == 0U && !test_home_open(), "a tap in the desktop's corner does nothing", TEST_DESKTOP);
}

/* A drag from a corner along either edge, or after a rest, is the window's from its press on. */
static void
case_corner_drag(
	void)
{
	int32_t way;

	/* The mouse's straight up the right edge, as a scroll bar's: the press where it was, then the motions and the release. */
	test_fullscreen();
	test_seat_press(TEST_WIDTH - 5, TEST_HEIGHT - 9, KWL_CONTACT_POINTER);
	test_seat_motion(TEST_WIDTH - 6, TEST_HEIGHT - 20, KWL_CONTACT_POINTER);
	test_check(test_heard.presses == 0U && test_heard.motions == 0U, "a short way up may be the swipe", TEST_DESKTOP);
	test_seat_motion(TEST_WIDTH - 6, TEST_HEIGHT - 60, KWL_CONTACT_POINTER);
	test_check(test_heard.presses == 1U && test_heard.motions == 1U && test_heard.releases == 0U, "a drag up the edge reaches the window", TEST_DESKTOP);
	test_check(test_heard.press_x == TEST_WIDTH - 5 && test_heard.press_y == TEST_HEIGHT - 9, "from where it was pressed", TEST_DESKTOP);
	test_seat_motion(TEST_WIDTH - 300, TEST_HEIGHT - 300, KWL_CONTACT_POINTER);
	test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_POINTER);
	test_check(test_heard.presses == 1U && test_heard.motions == 2U && test_heard.releases == 1U && test_heard.left == 0U, "and stays its, also inwards", TEST_DESKTOP);

	/* A finger's along the bottom edge: given while it is down. */
	test_fullscreen();
	test_seat_press(5, TEST_HEIGHT - 9, KWL_CONTACT_TOUCH);
	for (way = 10; way <= 60; way += 10) {
		if (test_heard.fingers == 0U)
			test_seat_motion(5 + way, TEST_HEIGHT - 9, KWL_CONTACT_TOUCH);
	}
	test_check(test_heard.fingers == 1U && test_heard.taps == 0U && test_heard.presses == 0U, "a finger's drag across is given", TEST_DESKTOP);

	/* A press held too long for the swipe: its next motion is the window's, and a release alone is a click. */
	test_fullscreen();
	test_seat_press(5, TEST_HEIGHT - 9, KWL_CONTACT_POINTER);
	test_server.input_time = 2000U;
	test_seat_motion(7, TEST_HEIGHT - 9, KWL_CONTACT_POINTER);
	test_check(test_heard.presses == 1U && test_heard.motions == 1U, "a press held long is the window's", TEST_DESKTOP);
	test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_POINTER);
	test_check(test_heard.presses == 1U && test_heard.releases == 1U, "and its release", TEST_DESKTOP);
}

/* A window that is not the one pressed in the corner any more hears nothing. */
static void
case_corner_changed(
	void)
{
	/* The window left fullscreen by itself. */
	test_fullscreen();
	test_seat_press(5, TEST_HEIGHT - 9, KWL_CONTACT_POINTER);
	test_window.fullscreen = 0;
	test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_POINTER);
	test_check(test_heard.presses == 0U, "a window that left fullscreen hears no corner's press", TEST_DESKTOP);

	/* It went away, and another came on top. */
	test_fullscreen();
	test_seat_press(5, TEST_HEIGHT - 9, KWL_CONTACT_TOUCH);
	test_top = NULL;
	test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_TOUCH);
	test_check(test_heard.fingers == 0U, "no window hears no corner's press", TEST_DESKTOP);
	test_fullscreen();
	test_seat_press(5, TEST_HEIGHT - 9, KWL_CONTACT_POINTER);
	test_other = test_window;
	test_top = &test_other;
	test_seat_motion(80, TEST_HEIGHT - 9, KWL_CONTACT_POINTER);
	test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_POINTER);
	test_check(test_heard.presses == 0U && test_heard.motions == 0U, "another window hears no corner's press", TEST_DESKTOP);

	/* App Home came over it. */
	test_fullscreen();
	test_seat_press(5, TEST_HEIGHT - 9, KWL_CONTACT_POINTER);
	test_server.home = 1.0f;
	test_server.home_to = 1.0f;
	test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_POINTER);
	test_check(test_heard.presses == 0U && test_heard.releases == 0U, "a window under App Home hears no corner's press", TEST_DESKTOP);
}

/* The swipe from a corner opens the keyboard and the window hears nothing of it, nor of one given up; the panel keeps its own corner alone. */
static void
case_corner_swipe(
	void)
{
	int32_t way;

	/* Half of the way and back. */
	test_fullscreen();
	test_seat_press(TEST_WIDTH - 5, TEST_HEIGHT - 9, KWL_CONTACT_POINTER);
	test_seat_motion(TEST_WIDTH - 45, TEST_HEIGHT - 49, KWL_CONTACT_POINTER);
	test_check(kwl_keyboard_showing(), "a swipe from the corner shows", TEST_DESKTOP);
	test_seat_motion(TEST_WIDTH - 5, TEST_HEIGHT - 9, KWL_CONTACT_POINTER);
	test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_POINTER);
	test_check(!kwl_keyboard_showing() && test_heard.presses == 0U && test_heard.releases == 0U && test_heard.motions == 0U, "a corner's swipe given up does nothing", TEST_DESKTOP);

	/* A finger's, far enough, that begins steeper than the diagonal. */
	test_fullscreen();
	test_seat_press(TEST_WIDTH - 5, TEST_HEIGHT - 9, KWL_CONTACT_TOUCH);
	test_seat_motion(TEST_WIDTH - 11, TEST_HEIGHT - 39, KWL_CONTACT_TOUCH);
	for (way = 30; way <= 150; way += 10)
		test_seat_motion(TEST_WIDTH - 5 - way, TEST_HEIGHT - 25 - way, KWL_CONTACT_TOUCH);
	test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_TOUCH);
	test_check(kwl_keyboard_at(TEST_WIDTH - 5, TEST_HEIGHT - 9), "the swipe opens the panel", TEST_DESKTOP);
	test_check(test_heard.fingers == 0U && test_heard.presses == 0U && test_heard.motions == 0U, "and the window hears nothing of it", TEST_DESKTOP);

	/* With that panel open the other corner's click is still the window's. */
	test_seat_press(5, TEST_HEIGHT - 9, KWL_CONTACT_POINTER);
	test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_POINTER);
	test_check(test_heard.presses == 1U && test_heard.releases == 1U, "beside the panel the other corner's click reaches the window", TEST_DESKTOP);

	/* The corner under the panel is not. */
	test_seat_press(TEST_WIDTH - 5, TEST_HEIGHT - 9, KWL_CONTACT_POINTER);
	test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_POINTER);
	test_check(test_heard.presses == 1U && test_heard.releases == 1U, "the panel's own corner is not the window's", TEST_DESKTOP);
}

/* On the open QWERTY panel a press in the corners that is no swipe is the key's under it, and the swipes still change and close the panels. */
static void
case_corner_panel(
	void)
{
	int32_t space_y;

	/* The left corner's swipe changes the panel left open for the QWERTY panel. */
	test_fullscreen();
	test_server.focus = &test_window;
	test_seat_press(5, TEST_HEIGHT - 9, KWL_CONTACT_TOUCH);
	test_seat_motion(155, TEST_HEIGHT - 159, KWL_CONTACT_TOUCH);
	test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_TOUCH);
	test_check(kwl_keyboard_at(5, TEST_HEIGHT - 9) && kwl_keyboard_at(TEST_WIDTH - 5, TEST_HEIGHT - 9), "the QWERTY panel is in both corners", TEST_DESKTOP);
	space_y = TEST_HEIGHT - 20;

	/* The mouse's click and a finger's tap on the right arrow, at the panel's right end. */
	test_seat_press(TEST_WIDTH - 20, space_y, KWL_CONTACT_POINTER);
	test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_POINTER);
	test_check(test_heard.key_count == 1U && test_heard.keys[0] == 106U, "a click in the corner types the panel's key", TEST_DESKTOP);
	test_seat_press(TEST_WIDTH - 20, space_y, KWL_CONTACT_TOUCH);
	test_seat_motion(TEST_WIDTH - 22, space_y - 3, KWL_CONTACT_TOUCH);
	test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_TOUCH);
	test_check(test_heard.key_count == 2U && test_heard.keys[1] == 106U, "so does a finger's tap", TEST_DESKTOP);

	/* Held longer than a swipe takes, and moved across the key. */
	test_seat_press(TEST_WIDTH - 20, space_y, KWL_CONTACT_TOUCH);
	test_server.input_time += 2000U;
	test_seat_motion(TEST_WIDTH - 24, space_y, KWL_CONTACT_TOUCH);
	test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_TOUCH);
	test_check(test_heard.key_count == 3U && test_heard.keys[2] == 106U, "and one held long", TEST_DESKTOP);

	/* Another finger's key pressed meanwhile comes after the corner's, and neither twice. */
	test_seat_press(TEST_WIDTH - 20, space_y, KWL_CONTACT_TOUCH);
	(void)kwl_keyboard_touch_down(&test_server, 3U, TEST_WIDTH - 220, space_y, 0U);
	test_check(test_heard.key_count == 4U && test_heard.keys[3] == 106U, "the corner's key is typed before the next finger's", TEST_DESKTOP);
	test_seat_motion(TEST_WIDTH - 22, space_y, KWL_CONTACT_TOUCH);
	test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_TOUCH);
	test_check(test_heard.key_count == 4U, "and not again when it lifts", TEST_DESKTOP);
	(void)kwl_keyboard_touch_up(&test_server, 3U, TEST_WIDTH - 220, space_y, 0U);
	test_check(test_heard.key_count == 5U && test_heard.keys[4] == 103U, "then the next finger's", TEST_DESKTOP);
	test_check(test_heard.presses == 0U && test_heard.fingers == 0U, "the window hears no press of the panel's", TEST_DESKTOP);

	/* The right corner's swipe over the arrow still changes the panel, and the same swipe again closes it, typing nothing. */
	test_seat_press(TEST_WIDTH - 20, space_y, KWL_CONTACT_TOUCH);
	test_seat_motion(TEST_WIDTH - 170, space_y - 150, KWL_CONTACT_TOUCH);
	test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_TOUCH);
	test_check(!kwl_keyboard_at(5, TEST_HEIGHT - 9) && kwl_keyboard_at(TEST_WIDTH - 5, TEST_HEIGHT - 9), "the right corner's swipe changes the panel", TEST_DESKTOP);
	test_seat_press(TEST_WIDTH - 20, space_y, KWL_CONTACT_TOUCH);
	test_seat_motion(TEST_WIDTH - 170, space_y - 150, KWL_CONTACT_TOUCH);
	test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_TOUCH);
	test_check(!kwl_keyboard_at(TEST_WIDTH - 5, TEST_HEIGHT - 9) && test_heard.key_count == 5U, "the same swipe again closes it", TEST_DESKTOP);
}

/* A press in a corner over a docked or floating window that is no swipe is that window's, but where the other edges' swipes begin. */
static void
case_corner_window(
	void)
{
	/* The mouse's click on the docked window. */
	test_windowed(1);
	test_seat_press(20, TEST_HEIGHT - 12, KWL_CONTACT_POINTER);
	test_check(test_heard.presses == 0U, "the press over a docked window waits", TEST_DESKTOP);
	test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_POINTER);
	test_check(test_heard.presses == 1U && test_heard.releases == 1U, "a corner's click reaches the docked window once", TEST_DESKTOP);
	test_check(test_heard.press_x == 20 && test_heard.press_y == TEST_HEIGHT - 12, "where it was pressed", TEST_DESKTOP);
	test_check(test_server.buttons_down == 0U, "and no button stays held", TEST_DESKTOP);

	/* A drag up along the right side, as a scroll bar's. */
	test_windowed(1);
	test_seat_press(TEST_WIDTH - 20, TEST_HEIGHT - 12, KWL_CONTACT_POINTER);
	test_seat_motion(TEST_WIDTH - 20, TEST_HEIGHT - 60, KWL_CONTACT_POINTER);
	test_seat_motion(TEST_WIDTH - 20, TEST_HEIGHT - 90, KWL_CONTACT_POINTER);
	test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_POINTER);
	test_check(test_heard.presses == 1U && test_heard.motions == 2U && test_heard.releases == 1U, "a drag up reaches the docked window", TEST_DESKTOP);

	/* A finger's tap above the bottom edge's strip; in the strip it stays the edge's. */
	test_windowed(1);
	test_seat_press(20, TEST_HEIGHT - 24, KWL_CONTACT_TOUCH);
	test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_TOUCH);
	test_check(test_heard.fingers == 1U && test_heard.taps == 1U, "a finger's tap reaches the docked window once", TEST_DESKTOP);
	test_windowed(1);
	test_seat_press(20, TEST_HEIGHT - 12, KWL_CONTACT_TOUCH);
	test_seat_motion(20, TEST_HEIGHT - 60, KWL_CONTACT_TOUCH);
	test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_TOUCH);
	test_check(test_heard.fingers == 0U && !test_home_open(), "a finger up from the corner's strip opens nothing", TEST_DESKTOP);

	/* At the side edge the desktops' swipe does not begin. */
	test_windowed(1);
	test_seat_press(10, TEST_HEIGHT - 12, KWL_CONTACT_POINTER);
	test_seat_motion(80, TEST_HEIGHT - 12, KWL_CONTACT_POINTER);
	test_check(test_heard.presses == 0U && !test_server.desktop_press, "a drag from the side edge's corner begins nothing", TEST_DESKTOP);
	test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_POINTER);

	/* A floating window's frame in the corner resizes it, also when the press lets go at once. */
	test_windowed(0);
	test_seat_press(TEST_WIDTH - 20, TEST_HEIGHT - 20, KWL_CONTACT_POINTER);
	test_seat_motion(TEST_WIDTH - 20, TEST_HEIGHT - 80, KWL_CONTACT_POINTER);
	test_check(test_heard.resizes == 1U && test_heard.presses == 0U && test_heard.motions == 0U, "a drag of the frame in the corner resizes", TEST_DESKTOP);
	(void)kwl_seat_button_shell(&test_server, 0U, KWL_BUTTON_LEFT, 0U);
	test_windowed(0);
	test_seat_press(TEST_WIDTH - 20, TEST_HEIGHT - 20, KWL_CONTACT_POINTER);
	test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_POINTER);
	test_check(test_heard.resizes == 1U && test_heard.resizes_ended == 1U && test_heard.releases == 0U, "a click on the frame leaves no resize", TEST_DESKTOP);

	/* The window went away, or App Home came over it. */
	test_windowed(1);
	test_seat_press(20, TEST_HEIGHT - 12, KWL_CONTACT_POINTER);
	test_window.mapped = 0;
	test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_POINTER);
	test_check(test_heard.presses == 0U, "a window that went away hears nothing", TEST_DESKTOP);
	test_windowed(1);
	test_seat_press(20, TEST_HEIGHT - 12, KWL_CONTACT_POINTER);
	test_server.home = 1.0f;
	test_server.home_to = 1.0f;
	test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_POINTER);
	test_check(test_heard.presses == 0U && !test_server.home_page_press, "nor does one under App Home", TEST_DESKTOP);

	/* The swipe still opens the keyboard. */
	test_windowed(1);
	test_seat_press(TEST_WIDTH - 20, TEST_HEIGHT - 24, KWL_CONTACT_POINTER);
	test_seat_motion(TEST_WIDTH - 170, TEST_HEIGHT - 174, KWL_CONTACT_POINTER);
	test_seat_button(KWL_BUTTON_LEFT, 0U, KWL_CONTACT_POINTER);
	test_check(kwl_keyboard_at(TEST_WIDTH - 5, TEST_HEIGHT - 9) && test_heard.presses == 0U && test_heard.motions == 0U, "the swipe over a window opens the panel", TEST_DESKTOP);
}

/* The desktop with one window, docked or floating with its frame's corner in the right corner, which has heard nothing. */
static void
test_windowed(
	int docked)
{
	test_fullscreen();
	test_window.fullscreen = 0;
	test_window.mapped = 1;
	test_window.role = &test_other;
	test_other.top = &test_other;
	test_window.output = KWL_PLANE_ANCHOR;
	test_window.maximized = docked;
	test_window.window_width = 400U;
	test_window.window_height = 300U;
	test_window.x = TEST_WIDTH - 26 - 400;
	test_window.y = TEST_HEIGHT - 26 - 300;
	test_client.objects = &test_window;
	test_server.clients = &test_client;
}

/* The desktop with a fullscreen window on top, which has heard nothing. */
static void
test_fullscreen(
	void)
{
	test_start(TEST_DESKTOP);
	memset(&test_client, 0, sizeof(test_client));
	memset(&test_window, 0, sizeof(test_window));
	memset(&test_heard, 0, sizeof(test_heard));
	test_client.server = &test_server;
	test_window.client = &test_client;
	test_window.id = 7U;
	test_window.kind = KWL_SURFACE;
	test_window.fullscreen = 1;
	test_window.current = &test_other;
	test_top = &test_window;
}

/* Gives a button to the shell as the seat does (the edges' part over a fullscreen window), and to the window what the shell leaves. */
static void
test_seat_button(
	uint32_t button,
	uint32_t state,
	enum kwl_contact_source source)
{
	uint32_t bit;
	int taken;

	/* The buttons held. */
	bit = 1U << (button - KWL_BUTTON_LEFT);
	test_server.buttons_down &= ~bit;
	if (state != 0U)
		test_server.buttons_down |= bit;

	/* The shell, then the window. */
	test_server.shell_source = source;
	if (kwl_glass_fullscreen_input(&test_server))
		taken = kwl_glass_edge_button(&test_server, button, state);
	else
		taken = kwl_glass_button(&test_server, button, state);
	test_shell_took = taken;
	test_server.shell_source = KWL_CONTACT_POINTER;
	if (!taken && source == KWL_CONTACT_POINTER)
		kwl_seat_button_deliver(&test_server, 0U, button, state);
}

/* Moves the pointer the same way. */
static void
test_seat_motion(
	int32_t x,
	int32_t y,
	enum kwl_contact_source source)
{
	int taken;

	test_server.pointer_x = x;
	test_server.pointer_y = y;
	test_server.shell_source = source;
	if (kwl_glass_fullscreen_input(&test_server))
		taken = kwl_glass_edge_motion(&test_server);
	else
		taken = kwl_glass_motion(&test_server);
	test_server.shell_source = KWL_CONTACT_POINTER;
	if (!taken)
		test_heard.motions++;
}

/* Presses the left button at a point the same way. */
static void
test_seat_press(
	int32_t x,
	int32_t y,
	enum kwl_contact_source source)
{
	test_server.pointer_x = x;
	test_server.pointer_y = y;
	test_seat_button(KWL_BUTTON_LEFT, 1U, source);
}

/* A server of the glass look without a window, covered as asked; an animation is half of its way. */
static void
test_start(
	enum test_screen screen)
{
	/* Everything at rest. */
	test_top = NULL;
	memset(&test_server, 0, sizeof(test_server));
	test_server.glass = 1;
	test_server.windowed = 1;
	test_server.width = TEST_WIDTH;
	test_server.height = TEST_HEIGHT;
	test_now += 100000U;

	/* App Home open, or on its way. */
	if (screen == TEST_HOME || screen == TEST_HOME_CLOSING)
		test_server.home = 1.0f;
	if (screen == TEST_HOME || screen == TEST_HOME_OPENING)
		test_server.home_to = 1.0f;
	if (screen == TEST_HOME_OPENING || screen == TEST_HOME_CLOSING) {
		test_server.home_from = test_server.home;
		test_server.home_moving = 1;
		test_server.home_start_ms = test_now - 40U;
	}

	/* Wiseview open, or on its way. */
	if (screen == TEST_WISEVIEW || screen == TEST_WISEVIEW_CLOSING)
		test_server.wiseview = 1.0f;
	if (screen == TEST_WISEVIEW_OPENING)
		test_server.wiseview_to = 1.0f;
	if (screen == TEST_WISEVIEW_OPENING || screen == TEST_WISEVIEW_CLOSING) {
		test_server.wiseview_from = test_server.wiseview;
		test_server.wiseview_moving = 1;
		test_server.wiseview_start_ms = test_now - 40U;
	}
}

/* Makes a touch pad's gesture from its beginning to its end, far and quick. */
static void
test_pad(
	uint32_t gesture)
{
	kwl_glass_gesture(&test_server, gesture, KWL_TOUCHPAD_PHASE_BEGIN, 3000, 0);
	kwl_glass_gesture(&test_server, gesture, KWL_TOUCHPAD_PHASE_UPDATE, 20000, 0);
	kwl_glass_gesture(&test_server, gesture, KWL_TOUCHPAD_PHASE_UPDATE, 40000, 0);
	kwl_glass_gesture(&test_server, gesture, KWL_TOUCHPAD_PHASE_END, 40000, 900);
}

/* Lets time pass after a first frame, from which Home's animation counts, to another frame, at which an animation that has ended settles. */
static void
test_pass(
	unsigned milliseconds)
{
	/* The first frame. */
	if (test_server.home_start_pending) {
		test_server.home_start_pending = 0U;
		test_server.home_start_ms = test_now;
	}

	/* The other: Home's own tick, and what the shell's does for Wiseview. */
	test_now += milliseconds;
	kwl_home_tick(&test_server);
	if (test_server.wiseview_moving && test_now - test_server.wiseview_start_ms >= TEST_SETTLED) {
		test_server.wiseview_moving = 0;
		test_server.wiseview = test_server.wiseview_to;
	}
}

/* Presses the left button, a finger's or the mouse's, at a point; reports whether the shell took it. */
static int
test_press(
	int32_t x,
	int32_t y,
	enum kwl_contact_source source)
{
	int taken;

	test_server.pointer_x = x;
	test_server.pointer_y = y;
	test_server.buttons_down |= 1U;
	test_server.shell_source = source;
	taken = kwl_glass_button(&test_server, KWL_BUTTON_LEFT, 1U);
	test_server.shell_source = KWL_CONTACT_POINTER;
	return taken;
}

/* Moves the pointer to a point with what is pressed. */
static void
test_move(
	int32_t x,
	int32_t y,
	enum kwl_contact_source source)
{
	test_server.pointer_x = x;
	test_server.pointer_y = y;
	test_server.shell_source = source;
	(void)kwl_glass_motion(&test_server);
	test_server.shell_source = KWL_CONTACT_POINTER;
}

/* Lets the left button go where the pointer is; reports whether the shell took it. */
static int
test_release(
	enum kwl_contact_source source)
{
	int taken;

	test_server.buttons_down &= ~1U;
	test_server.shell_source = source;
	taken = kwl_glass_button(&test_server, KWL_BUTTON_LEFT, 0U);
	test_server.shell_source = KWL_CONTACT_POINTER;
	return taken;
}

/* Swipes down or up from a height to another, a little askew, as a finger does. */
static void
test_swipe(
	int32_t x,
	int32_t from,
	int32_t to,
	enum kwl_contact_source source)
{
	int32_t step;

	(void)test_press(x, from, source);
	for (step = 1; step <= 20; step++)
		test_move(x + step / 4, from + (to - from) * step / 20, source);
	(void)test_release(source);
}

/* Tells whether App Home is open or going to be. */
static int
test_home_open(
	void)
{
	if (test_server.home_moving)
		return test_server.home_to > 0.0f;
	return test_server.home > 0.0f || test_server.home_dragging;
}

/* Tells whether Wiseview is open, held open or going to be open. */
static int
test_wiseview_open(
	void)
{
	if (test_server.wiseview_gesture)
		return 1;
	if (test_server.wiseview_moving)
		return test_server.wiseview_to > 0.0f;
	return test_server.wiseview > 0.0f;
}

/* Checks that a screen is as test_start left it: neither closed, nor moved, nor the other open. */
static void
test_stays(
	enum test_screen screen,
	const char *what)
{
	struct kwl_server now;

	now = test_server;
	test_start(screen);
	test_check(now.home == test_server.home && now.home_to == test_server.home_to &&
		   now.home_moving == test_server.home_moving && !now.home_dragging &&
		   now.home_from == test_server.home_from && now.wiseview_from == test_server.wiseview_from &&
		   !now.home_rise_press && !now.home_page_press && !now.home_pad &&
		   now.wiseview == test_server.wiseview && now.wiseview_to == test_server.wiseview_to &&
		   now.wiseview_moving == test_server.wiseview_moving && !now.wiseview_gesture &&
		   !now.wiseview_pad && !now.band_press && !now.edge_dead,
		   what, screen);
}

/* Counts a check, and says one that failed. */
static void
test_check(
	int passed,
	const char *what,
	enum test_screen screen)
{
	test_checks++;
	if (passed)
		return;
	test_failures++;
	fprintf(stderr, "FAIL %s (%s)\n", what, test_screens[screen]);
}
