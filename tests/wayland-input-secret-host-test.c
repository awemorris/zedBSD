/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check that typing a secret leaves no line in the compositor's
 * log: the real touch.c, the key path of seat.c, the lock screen's key and
 * keypad handling (greeter.c) and the predicates (input-secret.c,
 * secret-log.c), with the rest of the compositor faked.  Fingers, keys and
 * keypad presses on the login screen, the lock screen and under a system
 * dialog, and in a password or passphrase field, with and without
 * --log-frames, must add not one byte to the log, and neither may letting
 * go of what was pressed then, after the secret ended.  The same holds for
 * the keys and the on-screen keyboard's places while the focused surface has
 * its text input turned off, as a password field of an application does, and
 * the events counted then are not counted.  On the desktop, in an ordinary
 * field, the same presses are logged.
 *
 * It also checks that a character typed with Super held reaches no field on
 * the login screen and the lock screen (Super+L leaves no "l" there), while
 * the other modifiers type as before.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/wayland -Iapps/keiland/include -no-pie \
 *    -Wl,--unresolved-symbols=ignore-all \
 *    -Wl,--wrap=kwl_seat_button_shell -Wl,--wrap=kwl_seat_button \
 *    -Wl,--wrap=kwl_seat_button_deliver -Wl,--wrap=kwl_seat_motion_shell \
 *    -Wl,--wrap=kwl_seat_motion -Wl,--wrap=kwl_seat_motion_deliver \
 *    -Wl,--wrap=kwl_seat_pointer_update -Wl,--wrap=kwl_seat_frame \
 *    tests/wayland-input-secret-host-test.c \
 *    userland/desktop/wayland/seat.c \
 *    userland/desktop/wayland/input-secret.c \
 *    userland/desktop/wayland/secret-log.c \
 *    userland/desktop/wayland/lock-keypad.c userland/desktop/wayland/edge.c \
 *    userland/desktop/libkeiland/motion.c \
 *    userland/desktop/wayland/typed-character.c \
 *    userland/desktop/wayland/lock-key.c \
 *    userland/desktop/wayland/lock-swipe.c \
 *    userland/desktop/wayland/client-units.c -o <out> -lm && <out>
 */

#include "userland/desktop/wayland/touch.c"
#include "userland/desktop/wayland/greeter.c"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* The server under test. */
static struct kwl_server test_server;

/* Whether the faked system dialog shows, and the faked password and passphrase fields. */
static int test_dialog;
static int test_field;
static int test_passphrase;

/* Whether the rest of a security key's PIN is kept from the window. */
static int test_draining;

/* Whether the faked dialogs let a key pass on to the seat's own handling, and the locks asked of the manager. */
static int test_through;
static unsigned test_lock_asks;

/* Whether the focused surface has an enabled text input, and where the faked on-screen keyboard begins (0: closed). */
static int test_enabled = 1;
static int32_t test_keys_top;

/* The presses of the light keys (224 and 225) that reached the displays' handler. */
static unsigned test_light_presses;

/* A window that hears events. */
static struct kwl_client test_client;

/* The log taken instead of the standard output. */
static FILE *test_log;

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

/* The fakes of the compositor's other parts. */
int
kl_backend_input_absinfo(int descriptor, uint32_t axis, struct input_absinfo *info)
{
	(void)descriptor;
	memset(info, 0, sizeof(*info));
	info->maximum = axis == ABS_MT_POSITION_X ? 1279 : axis == ABS_MT_POSITION_Y ? 799 : 15;
	return 0;
}

int
kl_backend_input_id(int descriptor, struct input_id *id)
{
	(void)descriptor;
	memset(id, 0, sizeof(*id));
	return 0;
}

int kwl_system_dialog_showing(void) { return test_dialog; }
int kwl_text_input_secret(struct kwl_server *server) { (void)server; return test_field; }
int kwl_network_secret(void) { return test_passphrase; }
int kwl_system_dialog_holds(struct kwl_server *server) { return (test_dialog || test_draining) && !server->locked; }
int kwl_key_view_draining(struct kwl_server *server) { (void)server; return test_draining; }
int kwl_key_ask_showing(void) { return 0; }
int kwl_record_panel_covers(void) { return 0; }
int kwl_key_ask_holds(struct kwl_server *server) { return test_draining && !server->locked; }
int kwl_key_ask_key(struct kwl_server *server, uint32_t key, uint32_t state) { (void)key; (void)state; return test_draining && !server->locked; }
int kwl_key_ask_button(struct kwl_server *server, uint32_t button, uint32_t state) { (void)button; (void)state; return test_draining && !server->locked; }
int kwl_key_ask_motion(struct kwl_server *server) { (void)server; return 0; }
void kwl_key_ask_pressed(struct kwl_object *surface) { (void)surface; }
int kwl_admin_ask_holds(struct kwl_server *server) { return test_dialog && !server->locked; }
int kwl_admin_ask_showing(void) { return test_dialog; }
/* The key is taken once it has been logged, so that the rest of the seat stays faked, unless a case lets it pass. */
int kwl_admin_ask_key(struct kwl_server *server, uint32_t key, uint32_t state) { (void)server; (void)key; (void)state; return !test_through; }
int kwl_confirm_ask_key(struct kwl_server *server, uint32_t key, uint32_t state) { (void)server; (void)key; (void)state; return 0; }
int kl_backend_session_lock_state(struct kl_backend *backend, unsigned locked) { (void)backend; test_lock_asks += locked; return 0; }
int kwl_volume_media_key(struct kwl_server *server, uint32_t key, uint32_t state) { (void)server; (void)key; (void)state; return 0; }
int kwl_displays_key(struct kwl_server *server, uint32_t key, uint32_t state) { (void)server; if (key != 224U && key != 225U) return 0; if (state == 1U) test_light_presses++; return 1; }
void kwl_titlebar_key_released(uint32_t key) { (void)key; }
void kwl_menu_key_released(uint32_t key) { (void)key; }
void kwl_data_drag_cancel(struct kwl_server *server) { (void)server; }
int kwl_keyboard_key_typed(struct kwl_server *server, uint32_t key, uint32_t state) { (void)server; (void)key; (void)state; return 0; }
int kwl_super_tap_key(struct kwl_super_tap *tap, uint32_t key, uint32_t state, uint32_t others, uint64_t now_ms) { (void)tap; (void)key; (void)state; (void)others; (void)now_ms; return 0; }
void kwl_super_tap_cancel(struct kwl_super_tap *tap) { (void)tap; }
int kwl_sleep_keys_held_now(struct kwl_server *server) { (void)server; return 0; }
void kwl_client_fail(struct kwl_client *client) { (void)client; }
uint64_t kwl_log_us(void) { return 1U; }
void kwl_damage_pointer(struct kwl_server *server, int32_t x, int32_t y) { (void)server; (void)x; (void)y; }
void kwl_data_drag_motion(struct kwl_server *server, uint32_t time) { (void)server; (void)time; }
void kwl_data_drag_release(struct kwl_server *server) { (void)server; }
struct kwl_object *kwl_desktop_at(struct kwl_server *server, int32_t x, int32_t y) { (void)server; (void)x; (void)y; return NULL; }
struct kwl_object *kwl_glass_body_at(struct kwl_server *server, int32_t x, int32_t y) { (void)server; (void)x; (void)y; return NULL; }
struct kwl_object *kwl_glass_title_at(struct kwl_server *server, int32_t x, int32_t y) { (void)server; (void)x; (void)y; return NULL; }
int kwl_keyboard_at(int32_t x, int32_t y) { (void)x; return test_keys_top != 0 && y >= test_keys_top; }
int kwl_text_input_enabled(struct kwl_server *server) { (void)server; return test_enabled; }
int kwl_keyboard_showing(void) { return test_keys_top != 0; }
int kwl_emit(struct kwl_client *client, uint32_t object, uint32_t opcode, const void *payload, size_t size) { (void)client; (void)object; (void)opcode; (void)payload; (void)size; return 0; }
unsigned kwl_glass_covers(struct kwl_server *server) { (void)server; return 0U; }
int kwl_keyboard_touch_down(struct kwl_server *server, uint32_t contact, int32_t x, int32_t y, uint32_t time) { (void)server; (void)contact; (void)x; (void)y; (void)time; return 0; }
int kwl_keyboard_touch_motion(struct kwl_server *server, uint32_t contact, int32_t x, int32_t y, uint32_t time) { (void)server; (void)contact; (void)x; (void)y; (void)time; return 0; }
int kwl_keyboard_touch_up(struct kwl_server *server, uint32_t contact, int32_t x, int32_t y, uint32_t time) { (void)server; (void)contact; (void)x; (void)y; (void)time; return 0; }
void kwl_keyboard_touch_cancel(struct kwl_server *server, uint32_t contact) { (void)server; (void)contact; }
void kwl_output_absolute(struct kwl_server *server, unsigned slot, unsigned direct, const struct kwl_cursor_axis *a, const struct kwl_cursor_axis *d, int32_t *x, int32_t *y) { (void)server; (void)slot; (void)direct; *x = a->value * 256; *y = d->value * 256; }
void kwl_pointer_absolute(struct kwl_server *server) { (void)server; }
void kwl_pointer_warp_to(struct kwl_server *server, int32_t x, int32_t y) { server->pointer_x = x; server->pointer_y = y; }
struct kwl_object *kwl_subsurface_at(struct kwl_object *surface, int32_t x, int32_t y) { (void)x; (void)y; return surface; }
void kwl_surface_size(const struct kwl_object *surface, uint32_t *width, uint32_t *height) { (void)surface; *width = 0U; *height = 0U; }
void kwl_timer_wake_at(struct kwl_server *server, struct kwl_timer *timer, const char *name, uint64_t at_ms) { (void)server; (void)timer; (void)name; (void)at_ms; }

uint64_t
kwl_milliseconds(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}

/* The seat's delivery behind the panel's fingers: the shell takes every press. */
int __wrap_kwl_seat_button_shell(struct kwl_server *server, uint32_t time, uint32_t button, uint32_t state);
void __wrap_kwl_seat_button(struct kwl_server *server, uint32_t time, uint32_t button, uint32_t state);
void __wrap_kwl_seat_button_deliver(struct kwl_server *server, uint32_t time, uint32_t button, uint32_t state);
int __wrap_kwl_seat_motion_shell(struct kwl_server *server, uint32_t time);
void __wrap_kwl_seat_motion(struct kwl_server *server, uint32_t time);
void __wrap_kwl_seat_motion_deliver(struct kwl_server *server, uint32_t time);
void __wrap_kwl_seat_pointer_update(struct kwl_server *server);
void __wrap_kwl_seat_frame(struct kwl_server *server);

int
__wrap_kwl_seat_button_shell(
	struct kwl_server *server,
	uint32_t time,
	uint32_t button,
	uint32_t state)
{
	(void)time;
	(void)button;
	if (state != 0U)
		server->buttons_down |= 1U;
	else
		server->buttons_down &= ~1U;
	return 1;
}

void __wrap_kwl_seat_button(struct kwl_server *server, uint32_t time, uint32_t button, uint32_t state) { (void)server; (void)time; (void)button; (void)state; }
void __wrap_kwl_seat_button_deliver(struct kwl_server *server, uint32_t time, uint32_t button, uint32_t state) { (void)server; (void)time; (void)button; (void)state; }
int __wrap_kwl_seat_motion_shell(struct kwl_server *server, uint32_t time) { (void)server; (void)time; return 1; }
void __wrap_kwl_seat_motion(struct kwl_server *server, uint32_t time) { (void)server; (void)time; }
void __wrap_kwl_seat_motion_deliver(struct kwl_server *server, uint32_t time) { (void)server; (void)time; }
void __wrap_kwl_seat_pointer_update(struct kwl_server *server) { (void)server; }
void __wrap_kwl_seat_frame(struct kwl_server *server) { (void)server; }

/* Counts a check, and says which failed. */
static void
check(
	int passed,
	const char *what)
{
	test_checks++;
	if (!passed) {
		test_failures++;
		fprintf(stderr, "FAIL %s\n", what);
	}
}

/* The bytes written to the log so far. */
static long
log_size(void)
{
	struct stat status;

	fflush(stdout);
	fstat(fileno(test_log), &status);
	return (long)status.st_size;
}

/* Tells whether the log since an offset holds a text. */
static int
log_holds(
	long since,
	const char *text)
{
	static char buffer[65536];
	ssize_t got;

	fflush(stdout);
	got = pread(fileno(test_log), buffer, sizeof(buffer) - 1U, (off_t)since);
	if (got < 0)
		got = 0;
	buffer[got] = '\0';
	return strstr(buffer, text) != NULL;
}

/* Shows what was logged since an offset, after a check failed. */
static void
log_show(
	long since)
{
	char buffer[1024];
	ssize_t got;

	got = pread(fileno(test_log), buffer, sizeof(buffer) - 1U, (off_t)since);
	if (got < 0)
		got = 0;
	buffer[got] = '\0';
	fprintf(stderr, "%s", buffer);
}

/* One evdev event of a finger. */
static void
event(
	struct kwl_input_device *input,
	uint16_t code,
	int32_t value)
{
	struct input_event *added;

	added = &input->frame[input->frame_count++];
	memset(added, 0, sizeof(*added));
	added->type = EV_ABS;
	added->code = code;
	added->value = value;
}

/* Ends a frame of the panel. */
static void
frame(
	struct kwl_input_device *input,
	uint32_t time)
{
	input->frame_time_us = (uint64_t)time * 1000U;
	kwl_touch_frame(&test_server, input, time);
	input->frame_count = 0;
}

/* A finger touches. */
static void
finger_down(
	struct kwl_input_device *input,
	int slot,
	int id,
	int x,
	int y)
{
	event(input, ABS_MT_SLOT, slot);
	event(input, ABS_MT_TRACKING_ID, id);
	event(input, ABS_MT_POSITION_X, x);
	event(input, ABS_MT_POSITION_Y, y);
}

/* A finger lifts. */
static void
finger_up(
	struct kwl_input_device *input,
	int slot)
{
	event(input, ABS_MT_SLOT, slot);
	event(input, ABS_MT_TRACKING_ID, -1);
}

/* Two fingers, the second before the first lifts, one moving. */
static void
two_fingers(
	struct kwl_input_device *input,
	uint32_t time)
{
	finger_down(input, 0, (int)time, 530, 540);
	frame(input, time);
	finger_down(input, 1, (int)time + 1, 640, 586);
	frame(input, time + 30U);
	event(input, ABS_MT_SLOT, 0);
	event(input, ABS_MT_POSITION_X, 600);
	frame(input, time + 60U);
	finger_up(input, 0);
	frame(input, time + 90U);
	finger_up(input, 1);
	frame(input, time + 120U);
}

/* Presses the keypad's keys through the lock screen's own handling: digits, the faces and Backspace. */
static void
keypad_presses(void)
{
	struct greeter_layout layout;
	unsigned step;
	unsigned index;
	static const enum kwl_keypad_action wanted[] = {
		KWL_KEYPAD_CHARACTER, KWL_KEYPAD_LETTERS, KWL_KEYPAD_SHIFT,
		KWL_KEYPAD_CHARACTER, KWL_KEYPAD_SYMBOLS, KWL_KEYPAD_CHARACTER,
		KWL_KEYPAD_BACKSPACE, KWL_KEYPAD_DIGITS, KWL_KEYPAD_CHARACTER
	};

	kwl_keypad_reset(&greeter_keypad, 0U);
	for (step = 0U; step < sizeof(wanted) / sizeof(wanted[0]); step++) {
		memset(&layout, 0, sizeof(layout));
		layout.key_count = kwl_keypad_layout(&greeter_keypad, 0, 0, 400, layout.keys, KWL_KEYPAD_KEYS);
		for (index = 0U; index < layout.key_count; index++) {
			if (layout.keys[index].action == wanted[step])
				break;
		}

		/* The face must have the key. */
		check(index < layout.key_count, "keypad face has the key");
		greeter_keypad_press(&test_server, &layout, index);
	}
}

/* Everything a user types while a secret is asked for. */
static void
type_secret(
	struct kwl_input_device *input,
	uint32_t time,
	int screen)
{
	two_fingers(input, time);
	kwl_seat_key(&test_server, time, 2U, 1U);
	kwl_seat_key(&test_server, time, 2U, 2U);
	kwl_seat_key(&test_server, time, 2U, 0U);

	/* The login and lock screens take the characters, too. */
	if (screen) {
		greeter_password_length = 0U;
		keypad_presses();
		check(greeter_password_length > 0U, "keypad typed characters");
		(void)kwl_greeter_key(&test_server, 30U, 1U);
		(void)kwl_greeter_key(&test_server, 14U, 1U);
	}
}

/* The secret screens, with and without --log-frames: nothing may be written. */
static void
case_secret_screens(
	struct kwl_input_device *input)
{
	static const char *const names[] = { "login", "lock", "system dialog", "password field", "passphrase field", "key PIN's rest" };
	char what[96];
	unsigned screen;
	unsigned frames;
	long before;

	for (screen = 0U; screen < 6U; screen++) {
		for (frames = 0U; frames < 2U; frames++) {
			test_server.greeter = screen == 0U;
			test_server.locked = screen == 1U;
			test_dialog = screen == 2U;
			test_field = screen == 3U;
			test_passphrase = screen == 4U;
			test_draining = screen == 5U;
			test_server.log_frames = frames;
			greeter_lock_card = screen == 1U;
			greeter_waiting = 0U;
			greeter_starting = 0U;

			before = log_size();
			type_secret(input, 1000U * (screen * 2U + frames + 1U), screen < 2U);
			snprintf(what, sizeof(what), "%s, log_frames=%u: no byte logged", names[screen], frames);
			check(log_size() == before, what);
			if (log_size() != before)
				log_show(before);
		}
	}

	/* Nothing on the screen. */
	test_server.greeter = 0U;
	test_server.locked = 0U;
	test_dialog = 0;
	test_field = 0;
	test_passphrase = 0;
	test_draining = 0;
}

/* What was pressed while locked and let go after the unlock stays out of the log. */
static void
case_let_go_after_unlock(
	struct kwl_input_device *input)
{
	long before;

	test_server.log_frames = 1U;
	test_server.locked = 1U;
	greeter_lock_card = 1U;
	before = log_size();
	kwl_seat_key(&test_server, 9000U, 28U, 1U);
	finger_down(input, 0, 90, 530, 540);
	frame(input, 9010U);

	/* The screen opens with the key and the finger still down. */
	test_server.locked = 0U;
	kwl_seat_key(&test_server, 9020U, 28U, 0U);
	event(input, ABS_MT_SLOT, 0);
	event(input, ABS_MT_POSITION_X, 700);
	frame(input, 9030U);
	finger_up(input, 0);
	frame(input, 9040U);
	check(log_size() == before, "the key and the finger let go after the unlock add no byte");
	if (log_size() != before)
		log_show(before);

	/* The next ordinary press is logged again, without its key's code. */
	(void)unsetenv("KL_LOG_TEXT");
	before = log_size();
	kwl_seat_key(&test_server, 9100U, 28U, 1U);
	kwl_seat_key(&test_server, 9110U, 28U, 0U);
	check(log_holds(before, "KWL KEY in state=1"), "an ordinary press is logged");
	check(log_holds(before, "KWL KEY in state=0"), "an ordinary release is logged");
	check(!log_holds(before, "key=28"), "an ordinary key's code is left out");

	/* With the texts asked for, the key is named. */
	(void)setenv("KL_LOG_TEXT", "1", 1);
	before = log_size();
	kwl_seat_key(&test_server, 9120U, 28U, 1U);
	kwl_seat_key(&test_server, 9130U, 28U, 0U);
	(void)unsetenv("KL_LOG_TEXT");
	check(log_holds(before, "KWL KEY in key=28 state=1"), "an asked-for press is named");
	check(log_holds(before, "KWL KEY in key=28 state=0"), "an asked-for release is named");
}

/*
 * A password field of an application turns its text input off: the keys and
 * the fingers on the on-screen keyboard add nothing.
 */
static void
case_field_off(
	struct kwl_input_device *input)
{
	char what[96];
	unsigned frames;
	long before;

	test_enabled = 0;
	test_keys_top = 500;
	for (frames = 0U; frames < 2U; frames++) {
		test_server.log_frames = frames;
		before = log_size();
		kwl_seat_key(&test_server, 10000U + frames, 2U, 1U);
		kwl_seat_key(&test_server, 10000U + frames, 2U, 2U);
		kwl_seat_key(&test_server, 10000U + frames, 2U, 0U);
		two_fingers(input, 10500U + frames * 500U);
		snprintf(what, sizeof(what), "text input off, log_frames=%u: no byte logged", frames);
		check(log_size() == before, what);
		if (log_size() != before)
			log_show(before);
	}

	/* A key pressed then and let go once a field took the keys. */
	before = log_size();
	kwl_seat_key(&test_server, 11600U, 3U, 1U);
	test_enabled = 1;
	kwl_seat_key(&test_server, 11610U, 3U, 0U);
	check(log_size() == before, "the release after the field turned on adds no byte");
	test_keys_top = 0;
}

/*
 * The frame's lines stop while the keyboard shows and nothing tells that its
 * keys are not a secret's; with the keyboard closed they go on.
 */
static void
case_frame_lines(void)
{
	int written;

	test_server.log_frames = 1U;
	test_enabled = 0;
	test_keys_top = 500;
	written = kwl_log_frames(&test_server);
	check(written == 0, "no frame lines with the keyboard up and no field");

	test_keys_top = 0;
	written = kwl_log_frames(&test_server);
	check(written == 1, "frame lines with the keyboard closed");

	test_keys_top = 500;
	test_enabled = 1;
	written = kwl_log_frames(&test_server);
	check(written == 1, "frame lines with the keyboard up over an ordinary field");
	test_keys_top = 0;
}

/* The events a secret's typing delivers are not counted. */
static void
case_events_counted(void)
{
	uint64_t counted;
	unsigned index;

	test_client.server = &test_server;
	counted = test_server.seat_events;
	test_server.locked = 1U;
	for (index = 0U; index < 7U; index++)
		emit(&test_client, 1U, 0U, NULL, 0U);
	check(test_server.seat_events == counted, "events of a secret are not counted");

	test_server.locked = 0U;
	emit(&test_client, 1U, 0U, NULL, 0U);
	check(test_server.seat_events == counted + 1U, "an ordinary event is counted");
}

/* On the desktop the presses are logged as before. */
static void
case_desktop(
	struct kwl_input_device *input)
{
	long before;

	test_server.log_frames = 0U;
	before = log_size();
	two_fingers(input, 12000U);
	check(log_holds(before, "KWL TOUCH shell contact=0 x=530 y=540"), "desktop touch is placed");
	check(log_holds(before, "KWL TOUCH ignored contact=1 x=640 y=586"), "desktop second finger is placed");
}

/* One press and release with the modifiers held. */
static void
press_with(
	uint32_t modifiers,
	uint32_t key)
{
	test_server.modifiers = modifiers;
	kwl_seat_key(&test_server, 12000U, key, 1U);
	kwl_seat_key(&test_server, 12010U, key, 0U);
	test_server.modifiers = 0U;
}

/*
 * A character typed with Super held is a shortcut: the field of the login
 * screen and of the lock screen does not get it.  The other modifiers type.
 */
static void
case_super_types_nothing(void)
{
	static const char *const names[] = { "login", "lock" };
	char what[96];
	unsigned screen;

	test_through = 1;
	test_server.log_frames = 0U;
	for (screen = 0U; screen < 2U; screen++) {
		test_server.greeter = screen == 0U;
		test_server.locked = screen == 1U;
		greeter_lock_card = screen == 1U;
		greeter_waiting = 0U;
		greeter_starting = 0U;
		greeter_password_length = 0U;
		greeter_password[0] = '\0';

		/* Super+L, Super+D and Super+Shift+L (0x40 Super, 0x01 Shift). */
		press_with(0x40U, 38U);
		press_with(0x40U, 32U);
		press_with(0x41U, 38U);
		snprintf(what, sizeof(what), "%s: Super and a letter types nothing", names[screen]);
		check(greeter_password_length == 0U, what);

		/* Super let go before the letter: its release types nothing either. */
		test_server.modifiers = 0x40U;
		kwl_seat_key(&test_server, 12100U, 38U, 1U);
		test_server.modifiers = 0U;
		kwl_seat_key(&test_server, 12110U, 38U, 0U);
		snprintf(what, sizeof(what), "%s: a letter let go after Super types nothing", names[screen]);
		check(greeter_password_length == 0U, what);

		/* L alone, with Shift, and with AltGr (0x80) type as before. */
		press_with(0U, 38U);
		press_with(0x01U, 38U);
		press_with(0x80U, 38U);
		snprintf(what, sizeof(what), "%s: a letter alone, with Shift and with AltGr is typed", names[screen]);
		check(greeter_password_length == 3U && strcmp(greeter_password, "lLl") == 0, what);
	}

	/* A lock screen before its card: Super+L brings no card; a letter alone does, and goes into its field. */
	greeter_lock_card = 0U;
	greeter_password_length = 0U;
	greeter_password[0] = '\0';
	press_with(0x40U, 38U);
	check(greeter_lock_card == 0U, "lock before the card: Super+L brings no card");
	check(greeter_password_length == 0U, "lock before the card: Super+L types nothing");
	press_with(0U, 30U);
	check(greeter_lock_card != 0U && strcmp(greeter_password, "a") == 0, "lock before the card: a letter brings it and is typed");

	/* While the session starts, Super+L on the login screen still asks for the lock, once. */
	test_server.locked = 0U;
	test_server.greeter = 1U;
	greeter_starting = 1U;
	greeter_password_length = 0U;
	greeter_password[0] = '\0';
	test_lock_asks = 0U;
	press_with(0x40U, 38U);
	press_with(0x40U, 38U);
	check(test_lock_asks == 1U, "starting: Super+L asks for the lock once");
	check(greeter_password_length == 0U, "starting: Super+L types nothing");

	/* Nothing on the screen. */
	greeter_starting = 0U;
	greeter_lock_card = 0U;
	greeter_password[0] = '\0';
	test_server.greeter = 0U;
	test_through = 0;
}

/*
 * The light keys are taken ahead of the screens and the dialog: on the login
 * screen, on the lock screen before its card and under a system dialog they
 * reach the displays' handler, type nothing, bring no card and count as the
 * person's input.
 */
static void
case_light_keys(void)
{
	static const char *const names[] = { "login", "lock before the card", "system dialog" };
	char what[96];
	unsigned screen;

	test_server.log_frames = 0U;
	for (screen = 0U; screen < 3U; screen++) {
		test_server.greeter = screen == 0U;
		test_server.locked = screen == 1U;
		test_dialog = screen == 2U;

		/* Only the dialog takes keys; elsewhere a key goes on to the screen. */
		test_through = screen != 2U;
		greeter_lock_card = 0U;
		greeter_waiting = 0U;
		greeter_starting = 0U;
		greeter_password_length = 0U;
		greeter_password[0] = '\0';
		test_light_presses = 0U;
		test_server.lock_input_ms = 0U;

		press_with(0U, 224U);
		press_with(0U, 225U);
		snprintf(what, sizeof(what), "%s: the light keys reach the displays", names[screen]);
		check(test_light_presses == 2U, what);
		snprintf(what, sizeof(what), "%s: the light keys are the person's input", names[screen]);
		check(test_server.lock_input_ms != 0U, what);
		snprintf(what, sizeof(what), "%s: the light keys type nothing and bring no card", names[screen]);
		check(greeter_password_length == 0U && greeter_lock_card == 0U, what);
	}

	/* Nothing on the screen. */
	test_server.greeter = 0U;
	test_server.locked = 0U;
	test_dialog = 0;
	test_through = 0;
}

int
main(void)
{
	struct kwl_input_device input;

	/* The log goes to a file whose size is watched. */
	test_log = tmpfile();
	if (test_log == NULL || dup2(fileno(test_log), STDOUT_FILENO) < 0) {
		fprintf(stderr, "cannot take the log\n");
		return 1;
	}

	/* A panel and a screen. */
	memset(&input, 0, sizeof(input));
	input.fd = 3;
	input.touch = 1U;
	input.live = 1U;
	snprintf(input.path, sizeof(input.path), "/dev/input/event3");
	test_server.width = 1280U;
	test_server.height = 800U;
	kwl_touch_add(&input);

	/* The cases. */
	case_secret_screens(&input);
	case_let_go_after_unlock(&input);
	case_field_off(&input);
	case_events_counted();
	case_frame_lines();
	case_desktop(&input);
	case_super_types_nothing();
	case_light_keys();

	fprintf(stderr, "input-secret host test: %u checks, %u failures\n", test_checks, test_failures);
	return test_failures == 0U ? 0 : 1;
}
