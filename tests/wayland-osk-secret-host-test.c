/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of what the on-screen keyboard writes to the log: the real
 * keyboard.c, its layout, the text inputs' judgment of a secret field
 * (text-input.c) and the predicates (input-secret.c, secret-log.c), with the
 * rest of the compositor faked.  Keys of both panels pressed in a password
 * field or under a system dialog, with and without --log-frames, add not one
 * byte, nor does letting go of a key pressed then after the field turned
 * ordinary.  Neither do they in a password field as applications make one,
 * with its text input turned off.  In an ordinary field the lines stay, and name the characters,
 * the labels and the places only with --log-frames.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/wayland -Iapps/keiland/include -no-pie \
 *    -Wl,--unresolved-symbols=ignore-all \
 *    tests/wayland-osk-secret-host-test.c \
 *    userland/desktop/wayland/keyboard-layout.c \
 *    userland/desktop/wayland/input-secret.c \
 *    userland/desktop/wayland/secret-log.c -o <out> -lm && <out>
 */

#include "userland/desktop/wayland/keyboard.c"
#include "userland/desktop/wayland/text-input.c"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The server, the focused window, and its field. */
static struct kwl_server test_server;
static struct kwl_client test_client;
static struct kwl_object test_window;
static struct kwl_object test_field_object;
static struct kwl_text_input test_field;

/* Whether the faked system dialog shows. */
static int test_dialog;

/* The log taken instead of the standard output. */
static FILE *test_log;

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

/* The fakes of the compositor's other parts that the presses reach. */
int kwl_system_dialog_showing(void) { return test_dialog; }
int kwl_network_secret(void) { return 0; }
int kwl_network_key(struct kwl_server *server, uint32_t key, uint32_t state) { (void)server; (void)key; (void)state; return 0; }
uint64_t kwl_milliseconds(void) { return 1000U; }
void kwl_seat_modifiers(struct kwl_server *server) { (void)server; }
void kwl_seat_key_deliver(struct kwl_server *server, uint32_t time, uint32_t key, uint32_t state) { (void)server; (void)time; (void)key; (void)state; }
int kwl_ime_key_early(struct kwl_server *server, uint32_t time, uint32_t key, uint32_t state) { (void)server; (void)time; (void)key; (void)state; return 0; }
int kwl_ime_key_grab(struct kwl_server *server, uint32_t time, uint32_t key, uint32_t state, int repeat) { (void)server; (void)time; (void)key; (void)state; (void)repeat; return 0; }
int kwl_ime_on(struct kwl_server *server) { (void)server; return -1; }
int kwl_ime_predict(struct kwl_server *server, uint32_t serial, const char *reading) { (void)server; (void)serial; (void)reading; return 0; }
int kwl_emit(struct kwl_client *client, uint32_t object, uint32_t opcode, const void *payload, size_t size) { (void)client; (void)object; (void)opcode; (void)payload; (void)size; return 0; }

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

/* The log since an offset, as a string. */
static const char *
log_since(
	long since)
{
	static char buffer[65536];
	ssize_t got;

	fflush(stdout);
	got = pread(fileno(test_log), buffer, sizeof(buffer) - 1U, (off_t)since);
	if (got < 0)
		got = 0;
	buffer[got] = '\0';
	return buffer;
}

/* The middle of the QWERTY panel's key that types a text. */
static void
qwerty_place(
	const char *text,
	int32_t *x,
	int32_t *y)
{
	const struct kwl_qwerty_key *keys;
	int32_t rect[4];
	unsigned count;
	unsigned row;
	unsigned index;

	for (row = 0U; row < KWL_QWERTY_ROWS; row++) {
		keys = kwl_qwerty_row(keyboard.qface, row, &count);
		for (index = 0U; index < count; index++) {
			if (keys[index].text == NULL || strcmp(keys[index].text, text) != 0)
				continue;

			/* Its rectangle's middle. */
			keyboard_qwerty_rect(&test_server, row, index, rect);
			*x = rect[0] + rect[2] / 2;
			*y = rect[1] + rect[3] / 2;
			return;
		}
	}

	check(0, "the key is on the panel");
}

/* Opens a panel where it shows. */
static void
open_panel(
	enum keyboard_kind kind)
{
	keyboard.open = kind;
	keyboard.face = KWL_FLICK_KANA;
	keyboard_place(&test_server, kind, keyboard.panel);
}

/* A finger's press at a place, and its release, with an optional turn of the field between. */
static void
tap(
	int32_t x,
	int32_t y,
	unsigned turn_ordinary)
{
	(void)kwl_keyboard_touch_down(&test_server, 1U, x, y, 10U);
	if (turn_ordinary)
		test_field.purpose = 0U;
	(void)kwl_keyboard_touch_up(&test_server, 1U, x, y, 20U);
}

/* Presses a letter of the QWERTY panel and a kana of the flick panel. */
static void
type_both(void)
{
	int32_t rect[4];
	int32_t x;
	int32_t y;

	open_panel(PANEL_QWERTY);
	qwerty_place("q", &x, &y);
	tap(x, y, 0U);

	open_panel(PANEL_FLICK);
	keyboard_key_rect(&test_server, 0U, 1U, rect);
	tap(rect[0] + rect[2] / 2, rect[1] + rect[3] / 2, 0U);
}

/* A password field and a system dialog: nothing at all is written. */
static void
case_secret(void)
{
	char what[96];
	unsigned frames;
	unsigned dialog;
	long before;

	for (dialog = 0U; dialog < 2U; dialog++) {
		for (frames = 0U; frames < 2U; frames++) {
			test_dialog = dialog != 0U;
			test_field.purpose = dialog != 0U ? 0U : INPUT_PURPOSE_PASSWORD;
			test_server.log_frames = frames;
			before = log_size();
			type_both();
			snprintf(what, sizeof(what), "%s, log_frames=%u: no byte logged", dialog != 0U ? "system dialog" : "password field", frames);
			check(log_size() == before, what);
			if (log_size() != before)
				fprintf(stderr, "%s", log_since(before));
		}
	}

	test_dialog = 0;
	test_field.purpose = 0U;
}

/* A key pressed in a password field and let go after the field turned ordinary. */
static void
case_let_go_after(void)
{
	int32_t x;
	int32_t y;
	long before;

	test_server.log_frames = 1U;
	test_field.purpose = INPUT_PURPOSE_PASSWORD;
	open_panel(PANEL_QWERTY);
	qwerty_place("q", &x, &y);
	before = log_size();
	tap(x, y, 1U);
	check(log_size() == before, "the release after the password field adds nothing");
	if (log_size() != before)
		fprintf(stderr, "%s", log_since(before));

	/* The next press in the ordinary field is said again. */
	before = log_size();
	tap(x, y, 0U);
	check(strstr(log_since(before), "label=q") != NULL, "the next ordinary press is named");
}

/*
 * A password field of an application: its text input is off, so nothing
 * tells what the keys go into.
 */
static void
case_field_off(void)
{
	char what[96];
	unsigned frames;
	int32_t x;
	int32_t y;
	long before;

	test_field.enabled = 0U;
	for (frames = 0U; frames < 2U; frames++) {
		test_server.log_frames = frames;
		before = log_size();
		type_both();
		snprintf(what, sizeof(what), "text input off, log_frames=%u: no byte logged", frames);
		check(log_size() == before, what);
		if (log_size() != before)
			fprintf(stderr, "%s", log_since(before));
	}

	/* A key pressed then and let go once the field takes text. */
	open_panel(PANEL_QWERTY);
	qwerty_place("q", &x, &y);
	before = log_size();
	(void)kwl_keyboard_touch_down(&test_server, 1U, x, y, 30U);
	test_field.enabled = 1U;
	(void)kwl_keyboard_touch_up(&test_server, 1U, x, y, 40U);
	check(log_size() == before, "the release after the field turned on adds nothing");
	if (log_size() != before)
		fprintf(stderr, "%s", log_since(before));
}

/* An ordinary field: the lines stay; characters, labels and places only with --log-frames. */
static void
case_ordinary(void)
{
	const char *log;
	long before;

	test_server.log_frames = 0U;
	before = log_size();
	type_both();
	log = log_since(before);
	check(strstr(log, "KWL OSK panel-press key=1") != NULL, "without the option: the press is said");
	check(strstr(log, "KWL OSK touch down id=1 taken=1") != NULL, "without the option: the finger is said");
	check(strstr(log, "KWL OSK qkey face=") != NULL, "without the option: the QWERTY key is said");
	check(strstr(log, "KWL OSK key face=") != NULL, "without the option: the flick key is said");
	check(strstr(log, " x=") == NULL, "without the option: no place");
	check(strstr(log, "label=") == NULL, "without the option: no label");
	check(strstr(log, "text=") == NULL, "without the option: no character");
	check(strstr(log, "row=") == NULL, "without the option: no key's place in the grid");
	check(strstr(log, "code=") == NULL, "without the option: no key code");

	test_server.log_frames = 1U;
	before = log_size();
	type_both();
	log = log_since(before);
	check(strstr(log, "KWL OSK panel-press x=") != NULL, "with the option: the place");
	check(strstr(log, "label=q") != NULL, "with the option: the label");
	check(strstr(log, "text=") != NULL, "with the option: the character");
}

int
main(void)
{
	/* The log goes to a file whose size is watched. */
	test_log = tmpfile();
	if (test_log == NULL || dup2(fileno(test_log), STDOUT_FILENO) < 0) {
		fprintf(stderr, "cannot take the log\n");
		return 1;
	}

	/* A screen, a focused window and its field. */
	test_server.width = 1280U;
	test_server.height = 800U;
	test_server.focus = &test_window;
	test_window.client = &test_client;
	test_field_object.client = &test_client;
	test_field.object = &test_field_object;
	test_field.surface = &test_window;
	test_field.enabled = 1U;
	text_inputs = &test_field;

	/* The cases. */
	case_secret();
	case_let_go_after();
	case_field_off();
	case_ordinary();

	fprintf(stderr, "osk-secret host test: %u checks, %u failures\n", test_checks, test_failures);
	return test_failures == 0U ? 0 : 1;
}
