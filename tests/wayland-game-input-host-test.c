/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of a fullscreen game's input while App Home or Wiseview
 * covers it (userland/desktop/wayland/game-mode.c and seat.c): what the game
 * holds is let go first (the button released, the fingers cancelled, the
 * keyboard and the pointer left), the arrow comes back, nothing reaches the
 * game while it is covered, and one tick after the cover has gone gives the
 * keyboard back.  A window that is no game keeps its input.
 *
 * The real seat (seat.c) and game mode (game-mode.c), with the rest of the
 * compositor faked; every event a client is sent is recorded as its object
 * and opcode.
 *
 *   sh tests/wayland-game-input-host-test.sh
 */

#include "userland/desktop/wayland/kwl.h"
#include "userland/desktop/wayland/edge.h"
#include "userland/desktop/wayland/game-mode.h"
#include "userland/desktop/wayland/touch.h"

#include <stdio.h>
#include <string.h>

/* The IDs of the game's surface, keyboard and pointer. */
#define TEST_SURFACE	7U
#define TEST_KEYBOARD	8U
#define TEST_POINTER	9U

/* A content type of a game and of a video (wp_content_type_v1). */
#define TEST_CONTENT_GAME	3U
#define TEST_CONTENT_VIDEO	2U

/* The key pressed (evdev's W). */
#define TEST_KEY	17U

/* The server, the client, its surface, keyboard and pointer, and what is on top. */
static struct kwl_server test_server;
static struct kwl_client test_client;
static struct kwl_object test_window;
static struct kwl_object test_keyboard;
static struct kwl_object test_pointer;
static struct kwl_object *test_top;

/* What covers the desktop, and what the client has been sent since the last check. */
static unsigned test_covers;
static char test_heard[4096];

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

static void test_start(uint32_t content);
static void test_hold(void);
static void test_cover(void);
static void test_check(int passed, const char *what);
static void test_expect(const char *heard, const char *what);
static void case_mode(void);
static void case_covered(void);
static void case_gone(void);
static void case_not_game(void);

/* The fakes of the compositor's other parts. */
struct kwl_object *kwl_top_window(struct kwl_server *server) { (void)server; return test_top; }
struct kwl_object *kwl_desktop_front(struct kwl_server *server, struct kwl_object *top) { (void)server; return top; }
unsigned kwl_glass_covers(struct kwl_server *server) { (void)server; return test_covers; }
struct kwl_object *kwl_popup_focus(struct kwl_server *server, struct kwl_object *target) { (void)server; return target; }
struct kwl_object *kwl_subsurface_at(struct kwl_object *surface, int32_t x, int32_t y) { (void)surface; (void)x; (void)y; return NULL; }
int kwl_system_dialog_showing(void) { return 0; }
void kwl_data_focus(struct kwl_server *server, struct kwl_object *target) { (void)server; (void)target; }
void kwl_primary_focus(struct kwl_server *server, struct kwl_object *target) { (void)server; (void)target; }
void kwl_ime_focus(struct kwl_server *server, struct kwl_object *previous) { (void)server; (void)previous; }
void kwl_ime_modifiers(struct kwl_server *server) { (void)server; }
int kwl_input_secret(struct kwl_server *server) { (void)server; return 0; }
int kwl_input_key_hidden(struct kwl_server *server, uint32_t key) { (void)server; (void)key; return 1; }
void kwl_key_ask_pressed(struct kwl_object *surface) { (void)surface; }
int kwl_ping_send(struct kwl_client *client) { (void)client; return 0; }
uint64_t kwl_milliseconds(void) { return 1000U; }

/* Records one event as its object and opcode. */
int
kwl_emit(
	struct kwl_client *client,
	uint32_t object,
	uint32_t opcode,
	const void *payload,
	size_t size)
{
	size_t used;

	(void)client;
	(void)payload;
	(void)size;
	used = strlen(test_heard);
	snprintf(test_heard + used, sizeof(test_heard) - used, "%u.%u ", object, opcode);
	return 0;
}

/* The touch screens' fingers cancelled. */
void
kwl_touch_clients_cancel(
	const char *reason)
{
	size_t used;

	(void)reason;
	used = strlen(test_heard);
	snprintf(test_heard + used, sizeof(test_heard) - used, "touch-cancel ");
}

/* Runs the checks; exits 0 when all hold. */
int
main(
	void)
{
	case_mode();
	case_covered();
	case_gone();
	case_not_game();

	/* Succeeded when none failed. */
	fprintf(stderr, "game-input host test: %u checks, %u failures\n", test_checks, test_failures);
	return test_failures == 0U ? 0 : 1;
}

/* Only a fullscreen game's window on top is the game mode's, and not on the login or lock screen. */
static void
case_mode(
	void)
{
	struct kwl_object *window;

	test_start(TEST_CONTENT_GAME);
	window = kwl_game_mode_window(&test_server);
	test_check(window == &test_window && kwl_game_mode_on(&test_server), "a fullscreen game is the game mode's");
	test_check(kwl_game_mode_edges_off(&test_server) && !kwl_game_mode_covered(&test_server), "its edges are off and nothing covers it");

	/* A cover keeps the mode and gives the edges back to what covers it. */
	test_covers = KWL_EDGE_COVER_HOME;
	test_check(!kwl_game_mode_edges_off(&test_server) && kwl_game_mode_covered(&test_server), "App Home covers it");
	test_covers = 0U;
	(void)kwl_game_mode_covered(&test_server);

	/* A window that is not fullscreen, one of another content, and no window. */
	test_window.fullscreen = 0;
	test_check(!kwl_game_mode_on(&test_server), "a window that is not fullscreen is not");
	test_window.fullscreen = 1;
	test_window.content_type = TEST_CONTENT_VIDEO;
	test_check(!kwl_game_mode_on(&test_server), "nor a video");
	test_window.content_type = TEST_CONTENT_GAME;
	test_top = NULL;
	test_check(!kwl_game_mode_on(&test_server), "nor no window");
	test_top = &test_window;

	/* The login and the lock screen have the input, not the game. */
	test_server.greeter = 1U;
	test_check(!kwl_game_mode_on(&test_server), "not on the login screen");
	test_server.greeter = 0U;
	test_server.locked = 1U;
	test_check(!kwl_game_mode_on(&test_server), "not while locked");
}

/* A covered game hears what it holds let go, once, then nothing, and the keyboard again after the cover has gone. */
static void
case_covered(
	void)
{
	test_start(TEST_CONTENT_GAME);
	test_hold();
	test_cover();

	/* The button released, the fingers cancelled, the keyboard left, the pointer left: once. */
	test_expect("9.3 9.5 touch-cancel 8.2 9.1 9.5 ", "the game lets go what it holds");
	test_check(test_server.focus == NULL && test_server.cursor_hidden == 0U, "the arrow is back and nothing has the keyboard");
	kwl_seat_focus(&test_server);
	kwl_game_mode_tick(&test_server);
	test_expect("", "and no more");

	/* Nothing reaches it while it is covered. */
	kwl_seat_key_deliver(&test_server, 1U, TEST_KEY, 0U);
	kwl_seat_modifiers(&test_server);
	kwl_seat_button_deliver(&test_server, 1U, KWL_BUTTON_LEFT, 0U);
	kwl_seat_button_deliver(&test_server, 1U, KWL_BUTTON_LEFT, 1U);
	kwl_seat_frame(&test_server);
	test_expect("", "a covered game hears no key, modifier or button");

	/* One tick after the cover has gone: the keyboard and the pointer come back, and keys go to it again. */
	test_covers = 0U;
	kwl_game_mode_tick(&test_server);
	test_expect("8.1 8.4 9.0 9.5 ", "the game gets the keyboard and the pointer back");
	test_check(test_server.focus == &test_window, "it has the focus again");
	kwl_game_mode_tick(&test_server);
	kwl_seat_key_deliver(&test_server, 1U, TEST_KEY, 1U);
	test_expect("8.3 ", "and the next key, once");
}

/* A game that went away while covered is not named again. */
static void
case_gone(
	void)
{
	test_start(TEST_CONTENT_GAME);
	test_hold();
	test_cover();
	test_heard[0] = '\0';

	test_top = NULL;
	test_covers = 0U;
	kwl_game_mode_tick(&test_server);
	test_check(test_server.front_surface == NULL && test_server.focus == NULL, "the gone game is not in front");
	test_expect("", "nor hears anything");
}

/* A window that is no game keeps the keyboard and the pointer under a cover, as before. */
static void
case_not_game(
	void)
{
	test_start(0U);
	test_hold();
	test_cover();
	test_expect("", "a window that is no game lets nothing go");
	test_check(test_server.focus == &test_window && test_server.cursor_hidden == 1U, "it keeps the focus and its cursor");
	kwl_game_mode_tick(&test_server);
	test_expect("", "and the tick does nothing");
}

/* A client with a fullscreen window of a content on top, a keyboard and a pointer. */
static void
test_start(
	uint32_t content)
{
	memset(&test_server, 0, sizeof(test_server));
	memset(&test_client, 0, sizeof(test_client));
	memset(&test_window, 0, sizeof(test_window));
	memset(&test_keyboard, 0, sizeof(test_keyboard));
	memset(&test_pointer, 0, sizeof(test_pointer));
	test_server.glass = 1U;
	test_server.windowed = 1U;
	test_client.server = &test_server;
	test_client.objects = &test_window;

	/* The objects of the client: the surface, its keyboard, its pointer. */
	test_window.client = &test_client;
	test_window.next = &test_keyboard;
	test_window.id = TEST_SURFACE;
	test_window.kind = KWL_SURFACE;
	test_window.fullscreen = 1;
	test_window.content_type = content;
	test_keyboard.client = &test_client;
	test_keyboard.next = &test_pointer;
	test_keyboard.id = TEST_KEYBOARD;
	test_keyboard.kind = KWL_KEYBOARD;
	test_keyboard.version = 5U;
	test_pointer.client = &test_client;
	test_pointer.id = TEST_POINTER;
	test_pointer.kind = KWL_POINTER;
	test_pointer.version = 5U;

	/* The window on top, nothing over it. */
	test_top = &test_window;
	test_server.front_surface = &test_window;
	test_covers = 0U;
	test_heard[0] = '\0';
}

/* The window has the focus, a key and the left button held, and its cursor hidden. */
static void
test_hold(
	void)
{
	kwl_seat_focus(&test_server);
	kwl_seat_key_deliver(&test_server, 1U, TEST_KEY, 1U);
	kwl_seat_button_deliver(&test_server, 1U, KWL_BUTTON_LEFT, 1U);
	test_server.cursor_client = &test_client;
	test_server.cursor_hidden = 1U;
	test_heard[0] = '\0';
}

/* App Home comes over it, and the next pass looks at the focus twice. */
static void
test_cover(
	void)
{
	test_covers = KWL_EDGE_COVER_HOME;
	kwl_seat_focus(&test_server);
	kwl_seat_focus(&test_server);
}

/* Counts a check, and says which failed. */
static void
test_check(
	int passed,
	const char *what)
{
	test_checks++;
	if (!passed) {
		test_failures++;
		fprintf(stderr, "FAIL %s\n", what);
	}
}

/* Checks what has been sent since the last look, and forgets it. */
static void
test_expect(
	const char *heard,
	const char *what)
{
	int same;

	same = strcmp(test_heard, heard) == 0;
	if (!same)
		fprintf(stderr, "heard \"%s\", expected \"%s\"\n", test_heard, heard);
	test_check(same, what);
	test_heard[0] = '\0';
}
