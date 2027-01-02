/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the keys that open App Home and the system indicator's
 * popup: the real key path and wheel path of seat.c with the real tracking
 * of a Super pressed alone (super-tap.c), and the rest of the compositor
 * faked.
 *
 * The left Super tapped alone toggles App Home, the right one the popup;
 * neither does anything on the lock screen or the login screen, nor does the
 * right one under the cover of a recording's area or open a popup while a
 * window is dragged.  Super+A does what the right Super does, and neither its
 * press nor its release reaches the shell or a client.  The open popup takes
 * the wheel before App Home.
 */

#include "userland/desktop/wayland/seat.c"

#include <stdlib.h>

/* The evdev codes of the keys sent. */
#define TEST_KEY_A	30U
#define TEST_KEY_B	48U

/* The compositor, and a window that can be dragged. */
static struct kwl_server test_server;
static struct kwl_object test_window;

/* What the fakes saw and what they answer. */
static unsigned test_home_toggles;
static unsigned test_home_dismisses;
static unsigned test_status_toggles;
static unsigned test_status_open;
static int test_status_page;
static unsigned test_shell_keys;
static unsigned test_home_axes;
static unsigned test_status_axes;
static int test_covers;
static int test_axis_taken;
static uint64_t test_now = 1000U;

/* The checks made and failed. */
static unsigned test_checks;
static unsigned test_failures;

/* The fakes that the checks read. */
uint64_t kwl_milliseconds(void) { return test_now; }
void kwl_home_toggle(struct kwl_server *server, const char *via) { (void)server; (void)via; test_home_toggles++; }
void kwl_home_dismiss(struct kwl_server *server, const char *via) { (void)server; (void)via; test_home_dismisses++; }
int kwl_status_panel_is_open(void) { return (int)test_status_open; }
int kwl_record_panel_covers(void) { return test_covers; }
int32_t kwl_plain_bar_top(const struct kwl_server *server) { (void)server; return 1; }

/* The popup's toggle, which also opens and closes the faked popup. */
void
kwl_status_panel_toggle(
	struct kwl_server *server,
	enum kwl_status_page page,
	const char *via)
{
	(void)server;
	(void)via;
	test_status_toggles++;
	test_status_page = (int)page;
	test_status_open = !test_status_open;
}

/* The popup's wheel. */
int
kwl_status_panel_axis(
	struct kwl_server *server,
	int32_t vertical,
	int32_t horizontal,
	int32_t vertical_fixed,
	int32_t horizontal_fixed,
	uint32_t source)
{
	(void)server;
	(void)vertical;
	(void)horizontal;
	(void)vertical_fixed;
	(void)horizontal_fixed;
	(void)source;
	test_status_axes++;
	return test_axis_taken;
}

/* The shell's own keys, which see every key the desktop has not taken. */
int
kwl_glass_key(
	struct kwl_server *server,
	uint32_t key,
	uint32_t state)
{
	(void)server;
	(void)key;
	(void)state;
	test_shell_keys++;
	return 1;
}

/* The plain look's open popups and App Home: the same for the checks. */
int
kwl_plain_shell_key(
	struct kwl_server *server,
	uint32_t time,
	uint32_t key,
	uint32_t state)
{
	(void)server;
	(void)time;
	(void)key;
	(void)state;
	test_shell_keys++;
	return 1;
}

/* The wheel after the popup's: App Home's, which takes it. */
int
kwl_home_axis(
	struct kwl_server *server,
	int32_t vertical,
	int32_t horizontal)
{
	(void)server;
	(void)vertical;
	(void)horizontal;
	test_home_axes++;
	return 1;
}

/* The rest of the compositor the two paths reach: none of it takes anything. */
int kwl_input_unknown(struct kwl_server *server) { (void)server; return 0; }
int kwl_input_key_hidden(struct kwl_server *server, uint32_t key) { (void)server; (void)key; return 0; }
void kwl_secret_key(struct kwl_secret_keys *keys, uint32_t key, uint32_t state, int secret) { (void)keys; (void)key; (void)state; (void)secret; }
void kwl_titlebar_key_released(uint32_t key) { (void)key; }
void kwl_menu_key_released(uint32_t key) { (void)key; }
int kwl_volume_media_key(struct kwl_server *server, uint32_t key, uint32_t state) { (void)server; (void)key; (void)state; return 0; }
int kwl_displays_key(struct kwl_server *server, uint32_t key, uint32_t state) { (void)server; (void)key; (void)state; return 0; }
int kwl_admin_ask_key(struct kwl_server *server, uint32_t key, uint32_t state) { (void)server; (void)key; (void)state; return 0; }
int kwl_key_ask_key(struct kwl_server *server, uint32_t key, uint32_t state) { (void)server; (void)key; (void)state; return 0; }
int kwl_confirm_ask_key(struct kwl_server *server, uint32_t key, uint32_t state) { (void)server; (void)key; (void)state; return 0; }
int kwl_keyboard_key_typed(struct kwl_server *server, uint32_t key, uint32_t state) { (void)server; (void)key; (void)state; return 0; }
int kwl_greeter_key(struct kwl_server *server, uint32_t key, uint32_t state) { (void)server; (void)key; (void)state; return 1; }
void kwl_greeter_wheel(struct kwl_server *server, int32_t vertical) { (void)server; (void)vertical; }
int kwl_lock(struct kwl_server *server, const char *why) { (void)server; (void)why; return 1; }
int kwl_record_panel_key(struct kwl_server *server, uint32_t key, uint32_t state) { (void)server; (void)key; (void)state; return 0; }
int kwl_ime_key_early(struct kwl_server *server, uint32_t time, uint32_t key, uint32_t state) { (void)server; (void)time; (void)key; (void)state; return 0; }
int kwl_bar_popups_take_esc_release(uint32_t key, uint32_t state) { (void)key; (void)state; return 0; }
int kwl_ime_home_key(struct kwl_server *server, uint32_t time, uint32_t key, uint32_t state) { (void)server; (void)time; (void)key; (void)state; return 0; }
int kwl_home_key(struct kwl_server *server, uint32_t key, uint32_t state) { (void)server; (void)key; (void)state; return 0; }
int kwl_network_key(struct kwl_server *server, uint32_t key, uint32_t state) { (void)server; (void)key; (void)state; return 0; }
int kwl_bluetooth_key(struct kwl_server *server, uint32_t key, uint32_t state) { (void)server; (void)key; (void)state; return 0; }
int kwl_cloud_key(struct kwl_server *server, uint32_t key, uint32_t state) { (void)server; (void)key; (void)state; return 0; }
int kwl_power_menu_key(struct kwl_server *server, uint32_t key, uint32_t state) { (void)server; (void)key; (void)state; return 0; }
int kwl_arrange_key(struct kwl_server *server, uint32_t key, uint32_t state) { (void)server; (void)key; (void)state; return 0; }
int kwl_menu_grab_key(struct kwl_server *server, uint32_t key, uint32_t state) { (void)server; (void)key; (void)state; return 0; }
int kwl_ime_field_key(struct kwl_server *server, uint32_t time, uint32_t key, uint32_t state) { (void)server; (void)time; (void)key; (void)state; return 0; }
int kwl_titlebar_key(struct kwl_server *server, uint32_t key, uint32_t state) { (void)server; (void)key; (void)state; return 0; }
int kwl_system_dialog_holds(struct kwl_server *server) { (void)server; return 0; }

/* Says a check that failed. */
static void
check(
	int passed,
	const char *what)
{
	test_checks++;
	if (!passed) {
		test_failures++;
		fprintf(stderr, "FAIL: %s\n", what);
	}
}

/* Starts a case on the desktop of the Glass look, with nothing counted. */
static void
reset(void)
{
	memset(&test_server, 0, sizeof(test_server));
	test_server.glass = 1;
	test_home_toggles = 0U;
	test_home_dismisses = 0U;
	test_status_toggles = 0U;
	test_status_open = 0U;
	test_status_page = -1;
	test_shell_keys = 0U;
	test_home_axes = 0U;
	test_status_axes = 0U;
	test_covers = 0;
	test_axis_taken = 0;
}

/* Presses or lets go a key, a little later than the last. */
static void
key(
	uint32_t code,
	uint32_t state)
{
	test_now += 10U;
	kwl_seat_key(&test_server, (uint32_t)test_now, code, state);
}

/* Taps a key: a press and its release. */
static void
tap(
	uint32_t code)
{
	key(code, 1U);
	key(code, 0U);
}

/* Checks what the two Supers do alone, and where they do nothing. */
static void
test_supers(void)
{
	/* The left one is App Home's. */
	reset();
	tap(KWL_SUPER_TAP_LEFT);
	check(test_home_toggles == 1U && test_status_toggles == 0U, "the left Super toggles App Home alone");

	/* The right one is the popup's: App Home goes first, and the controls come. */
	reset();
	tap(KWL_SUPER_TAP_RIGHT);
	check(test_status_toggles == 1U && test_home_toggles == 0U, "the right Super toggles the popup alone");
	check(test_status_page == (int)KWL_STATUS_CONTROLS && test_home_dismisses == 1U, "the popup comes on its controls with App Home gone");

	/* With another key it is no tap. */
	reset();
	key(KWL_SUPER_TAP_RIGHT, 1U);
	tap(TEST_KEY_B);
	key(KWL_SUPER_TAP_RIGHT, 0U);
	check(test_status_toggles == 0U && test_home_toggles == 0U, "the right Super with another key toggles nothing");

	/* Nothing on the lock screen or the login screen. */
	reset();
	test_server.locked = 1;
	tap(KWL_SUPER_TAP_RIGHT);
	check(test_status_toggles == 0U, "the right Super does nothing on the lock screen");
	reset();
	test_server.greeter = 1;
	tap(KWL_SUPER_TAP_RIGHT);
	check(test_status_toggles == 0U, "the right Super does nothing on the login screen");

	/* Under the cover of a recording's area the right one does nothing; the left one is as before. */
	reset();
	test_covers = 1;
	tap(KWL_SUPER_TAP_RIGHT);
	check(test_status_toggles == 0U && test_home_dismisses == 0U, "the right Super does nothing under a recording's cover");
	tap(KWL_SUPER_TAP_LEFT);
	check(test_home_toggles == 1U, "the left Super is as before under a recording's cover");

	/* A dragged window keeps a closed popup closed; an open one still closes. */
	reset();
	test_server.drag = &test_window;
	tap(KWL_SUPER_TAP_RIGHT);
	check(test_status_toggles == 0U, "no popup opens while a window is dragged");
	test_status_open = 1U;
	tap(KWL_SUPER_TAP_RIGHT);
	check(test_status_toggles == 1U && test_status_open == 0U, "an open popup closes while a window is dragged");

	/* The plain look with its bar up does the same. */
	reset();
	test_server.glass = 0;
	test_server.plain_bar.ready = 1;
	tap(KWL_SUPER_TAP_RIGHT);
	check(test_status_toggles == 1U && test_home_toggles == 0U, "the plain look's right Super toggles the popup");
}

/* Checks Super+A. */
static void
test_super_a(void)
{
	/* Its press toggles, and neither it nor its release goes on. */
	reset();
	test_server.modifiers = SEAT_MODIFIER_SUPER;
	key(TEST_KEY_A, 1U);
	check(test_status_toggles == 1U && test_status_page == (int)KWL_STATUS_CONTROLS, "Super+A toggles the popup");
	test_server.modifiers = 0U;
	key(TEST_KEY_A, 0U);
	check(test_shell_keys == 0U, "neither Super+A's press nor its release goes on");

	/* Held down, it toggles once, and nothing of it goes on when Super is let go first. */
	reset();
	test_server.modifiers = SEAT_MODIFIER_SUPER;
	key(TEST_KEY_A, 1U);
	key(TEST_KEY_A, 2U);
	key(TEST_KEY_A, 2U);
	test_server.modifiers = 0U;
	key(TEST_KEY_A, 2U);
	key(TEST_KEY_A, 0U);
	check(test_status_toggles == 1U && test_shell_keys == 0U, "a held Super+A toggles the popup once");

	/* A plain A goes on, its release too. */
	tap(TEST_KEY_A);
	check(test_shell_keys == 2U && test_status_toggles == 1U, "a plain A goes on");

	/* A release taken by nobody does not eat the next A's. */
	reset();
	test_server.modifiers = SEAT_MODIFIER_SUPER;
	key(TEST_KEY_A, 1U);
	test_server.modifiers = 0U;
	tap(TEST_KEY_A);
	check(test_shell_keys == 2U, "an A pressed again keeps its release");

	/* The lock screen and the login screen have no Super+A. */
	reset();
	test_server.modifiers = SEAT_MODIFIER_SUPER;
	test_server.locked = 1;
	tap(TEST_KEY_A);
	test_server.locked = 0;
	test_server.greeter = 1;
	tap(TEST_KEY_A);
	check(test_status_toggles == 0U, "Super+A does nothing on the lock and login screens");

	/* Under a recording's cover it does nothing either. */
	reset();
	test_covers = 1;
	test_server.modifiers = SEAT_MODIFIER_SUPER;
	tap(TEST_KEY_A);
	check(test_status_toggles == 0U, "Super+A does nothing under a recording's cover");
}

/* Checks that the popup takes the wheel before App Home. */
static void
test_wheel(void)
{
	/* Taken: nothing after it hears it. */
	reset();
	test_axis_taken = 1;
	kwl_seat_axis(&test_server, 1U, 1, 0);
	check(test_status_axes == 1U && test_home_axes == 0U, "the popup takes the wheel first");

	/* Not taken: it goes on. */
	reset();
	kwl_seat_axis(&test_server, 1U, 1, 0);
	check(test_status_axes == 1U && test_home_axes == 1U, "a wheel the popup leaves goes on");
}

/* Runs the checks. */
int
main(void)
{
	test_supers();
	test_super_a();
	test_wheel();

	/* The result. */
	if (test_failures != 0U) {
		printf("super-key host test: %u checks, %u failures\n", test_checks, test_failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}
