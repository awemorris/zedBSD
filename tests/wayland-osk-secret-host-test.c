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
 * Then what a secret field does to the keyboard itself: the field's purpose
 * (a hidden one is a password's), the faces that follow it, the kana face
 * and the candidates', history and emoji tabs it takes away, the input
 * method's language left as it is, the number face's width button taken
 * away, the window bar's own field, and the
 * network menu's passphrase: typed while the input method composes, its
 * keys reach the menu alone, and nothing reaches the window under it.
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
#include <stdlib.h>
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

/* The faked window bar field's surface and network passphrase field, and the choices of the input method's language. */
static struct kwl_object *test_titlebar;
static int test_passphrase;
static unsigned test_ime_choices;
static int test_ime_on;

/* What reached the menu's keys, the input method, the window under it (commits and keys) and its edits. */
static unsigned test_network_keys;
static unsigned test_ime_grabs;
static unsigned test_app_events;
static unsigned test_app_keys;
static unsigned test_edits;
static int test_ime_language = -1;

/* The log taken instead of the standard output. */
static FILE *test_log;

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

/* The fakes of the compositor's other parts that the presses reach. */
int kwl_system_dialog_showing(void) { return test_dialog; }
int kwl_network_secret(void) { return test_passphrase; }
int kwl_key_view_draining(struct kwl_server *server) { (void)server; return 0; }
void kwl_key_ask_pressed(struct kwl_object *surface) { (void)surface; }
struct kwl_object *kwl_titlebar_field_surface(struct kwl_server *server) { (void)server; return test_titlebar; }
int kwl_ime_choose(struct kwl_server *server, int on) { (void)server; test_ime_choices++; test_ime_on = on; return 0; }
unsigned kwl_clipboard_history_count(struct kwl_server *server) { (void)server; return 0U; }
int kwl_network_key(struct kwl_server *server, uint32_t key, uint32_t state) { (void)server; (void)key; (void)state; if (!test_passphrase) return 0; test_network_keys++; return 1; }
int kwl_edit_action(struct kwl_server *server, unsigned action) { (void)server; (void)action; test_edits++; return 0; }
uint64_t kwl_milliseconds(void) { return 1000U; }
void kwl_seat_modifiers(struct kwl_server *server) { (void)server; }
void kwl_seat_key_deliver(struct kwl_server *server, uint32_t time, uint32_t key, uint32_t state) { (void)server; (void)time; (void)key; (void)state; test_app_keys++; }
int kwl_ime_key_early(struct kwl_server *server, uint32_t time, uint32_t key, uint32_t state) { (void)server; (void)time; (void)key; (void)state; return 0; }
int kwl_ime_key_grab(struct kwl_server *server, uint32_t time, uint32_t key, uint32_t state, int repeat) { (void)server; (void)time; (void)key; (void)state; (void)repeat; if (test_ime_language != 1) return 0; test_ime_grabs++; return 1; }
int kwl_ime_on(struct kwl_server *server) { (void)server; return test_ime_language; }
int kwl_ime_predict(struct kwl_server *server, uint32_t serial, const char *reading) { (void)server; (void)serial; (void)reading; return 0; }
int kwl_emit(struct kwl_client *client, uint32_t object, uint32_t opcode, const void *payload, size_t size) { (void)client; (void)object; (void)opcode; (void)payload; (void)size; test_app_events++; return 0; }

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

/* Asks for the typed texts in the log, or not. */
static void
texts_asked(
	int asked)
{
	if (asked) {
		(void)setenv("KL_LOG_TEXT", "1", 1);
	} else {
		(void)unsetenv("KL_LOG_TEXT");
	}
}

/* A password field and a system dialog: nothing at all is written, with the typed texts asked for too. */
static void
case_secret(void)
{
	char what[128];
	unsigned frames;
	unsigned dialog;
	int asked;
	long before;

	for (asked = 0; asked < 2; asked++) {
		texts_asked(asked);
		for (dialog = 0U; dialog < 2U; dialog++) {
			for (frames = 0U; frames < 2U; frames++) {
				test_dialog = dialog != 0U;
				test_field.purpose = dialog != 0U ? 0U : INPUT_PURPOSE_PASSWORD;
				test_server.log_frames = frames;
				before = log_size();
				type_both();
				snprintf(what, sizeof(what), "%s, log_frames=%u, asked=%d: no byte logged", dialog != 0U ? "system dialog" : "password field", frames, asked);
				check(log_size() == before, what);
				if (log_size() != before)
					fprintf(stderr, "%s", log_since(before));
			}
		}
	}

	texts_asked(0);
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
	texts_asked(1);
	before = log_size();
	tap(x, y, 0U);
	check(strstr(log_since(before), "label=q") != NULL, "the next ordinary press is named");
	texts_asked(0);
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

/* Tells whether every text= of the log says a length, "<N>", and no character. */
static int
texts_by_length(
	const char *log)
{
	const char *at;

	for (at = strstr(log, "text="); at != NULL; at = strstr(at + 1, "text=")) {
		if (at[5] != '<')
			return 0;
	}
	return 1;
}

/*
 * An ordinary field: the lines stay; times only with --log-frames; places,
 * characters and which keys only when the typed texts are asked for too.
 */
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
	check(strstr(log, " ms=") == NULL, "without the option: no time");

	test_server.log_frames = 1U;
	before = log_size();
	type_both();
	log = log_since(before);
	check(strstr(log, " x=") == NULL, "with the option alone: no place");
	check(strstr(log, "KWL OSK panel-press key=1") != NULL, "with the option alone: the press is said");
	check(strstr(log, " ms=") != NULL, "with the option: the time");
	check(strstr(log, "label=") == NULL, "with the option alone: no label");
	check(texts_by_length(log), "with the option alone: a text by its length alone");
	check(strstr(log, "row=") == NULL, "with the option alone: no key's place in the grid");
	check(strstr(log, "code=") == NULL, "with the option alone: no key code");

	texts_asked(1);
	before = log_size();
	type_both();
	log = log_since(before);
	texts_asked(0);
	check(strstr(log, "label=q") != NULL, "asked for: the label");
	check(strstr(log, "text=") != NULL, "asked for: the character");
	check(strstr(log, "row=") != NULL, "asked for: the key's place in the grid");
	check(strstr(log, "KWL OSK panel-press x=") != NULL, "asked for: the place");
}

/* Puts the focused field in a kind of content and lets the keyboard follow it. */
static void
field_becomes(
	uint32_t purpose,
	uint32_t hint)
{
	test_field.purpose = purpose;
	test_field.hint = hint;
	keyboard_follow_field(&test_server);
}

/* Presses the face key of the flick panel and lets it go. */
static void
press_face_key(void)
{
	const struct kwl_flick_key *key;
	unsigned row;
	unsigned column;

	for (row = 0U; row < KWL_FLICK_ROWS; row++) {
		for (column = 0U; column < KWL_FLICK_COLUMNS; column++) {
			key = kwl_flick_key(keyboard.face, row, column);
			if (key == NULL || key->action != KWL_FLICK_FACE)
				continue;

			keyboard.key_row = row;
			keyboard.key_column = column;
			keyboard.key_active = 1;
			keyboard_key_release(&test_server);
			return;
		}
	}

	check(0, "the face key is on the panel");
}

/* The tool of a kind. */
static unsigned
tool_of(
	int kind)
{
	unsigned index;

	for (index = 0U; index < sizeof(keyboard_tools) / sizeof(keyboard_tools[0]); index++) {
		if ((int)keyboard_tools[index].kind == kind)
			return index;
	}

	check(0, "the tool is in the table");
	return 0U;
}

/* Taps a tab. */
static void
tap_tab(
	int kind)
{
	keyboard.tool = tool_of(kind);
	keyboard.tool_active = 1;
	keyboard_tool_release(&test_server);
}

/* The purpose the keyboard is told, and the faces that follow. */
static void
case_purpose(void)
{
	open_panel(PANEL_FLICK);
	keyboard.field_purpose = 0U;
	keyboard.field_kind = KWL_FIELD_TEXT;
	keyboard.flick_chosen = KWL_FLICK_KANA;
	keyboard.face = KWL_FLICK_KANA;

	test_field.purpose = INPUT_PURPOSE_PASSWORD;
	check(kwl_text_input_purpose(&test_server) == INPUT_PURPOSE_PASSWORD, "a password field's purpose");
	check(kwl_text_input_current(&test_server) == NULL, "a password field is not the input method's");
	test_field.purpose = INPUT_PURPOSE_PIN;
	check(kwl_text_input_purpose(&test_server) == INPUT_PURPOSE_PIN, "a PIN field's purpose");
	test_field.purpose = 0U;
	test_field.hint = INPUT_HINT_HIDDEN_TEXT;
	check(kwl_text_input_purpose(&test_server) == INPUT_PURPOSE_PASSWORD, "a hidden field is a password's");
	test_field.hint = INPUT_HINT_SENSITIVE_DATA;
	test_field.purpose = INPUT_PURPOSE_PIN;
	check(kwl_text_input_purpose(&test_server) == INPUT_PURPOSE_PIN, "a sensitive PIN stays a PIN");
	test_field.hint = 0U;
	test_field.purpose = 5U;
	check(kwl_text_input_purpose(&test_server) == 5U, "an ordinary field's purpose");
	test_server.locked = 1U;
	check(kwl_text_input_purpose(&test_server) == 0U, "the lock screen has no field");
	test_server.locked = 0U;
	test_field.enabled = 0U;
	check(kwl_text_input_purpose(&test_server) == 0U, "no enabled field");
	test_field.enabled = 1U;

	field_becomes(INPUT_PURPOSE_PASSWORD, 0U);
	check(keyboard.field_kind == KWL_FIELD_PASSWORD && keyboard.face == KWL_FLICK_ALPHA, "a password opens the alpha face");
	check(keyboard.qface == KWL_QWERTY_LETTERS, "a password opens the letters");
	field_becomes(INPUT_PURPOSE_PIN, 0U);
	check(keyboard.field_kind == KWL_FIELD_PIN && keyboard.face == KWL_FLICK_NUMBER, "a PIN opens the number face");
	check(keyboard.qface == KWL_QWERTY_NUMBER, "a PIN opens the digits");
	field_becomes(0U, 0U);
	check(keyboard.field_kind == KWL_FIELD_TEXT && keyboard.face == KWL_FLICK_KANA, "an ordinary field has the user's face back");
}

/* A secret field has no kana face and no candidates', history or emoji tabs. */
static void
case_secret_tools(void)
{
	unsigned turn;
	int hidden;

	open_panel(PANEL_FLICK);
	keyboard.tools_face = KEYBOARD_FACE_HISTORY;
	keyboard.history_active = 1;
	keyboard.emoji_active = 1;
	keyboard.candidate_active = 1;
	field_becomes(INPUT_PURPOSE_PASSWORD, 0U);
	check(keyboard.tools_face == KEYBOARD_FACE_EDIT, "the history face gives way to the edit tools");
	check(!keyboard.history_active && !keyboard.emoji_active && !keyboard.candidate_active, "what was held there is let go");

	hidden = 0;
	for (turn = 0U; turn < 6U; turn++) {
		press_face_key();
		if (keyboard.face == KWL_FLICK_KANA)
			hidden = 1;
	}
	check(!hidden, "the face key passes over the kana face");

	check(!keyboard_tool_enabled(&test_server, tool_of(TOOL_TAB_CANDIDATES), 0U, -1), "candidates faint");
	check(!keyboard_tool_enabled(&test_server, tool_of(TOOL_TAB_HISTORY), 0U, -1), "history faint");
	check(!keyboard_tool_enabled(&test_server, tool_of(TOOL_TAB_EMOJI), 0U, -1), "emoji faint");
	check(keyboard_tool_enabled(&test_server, tool_of(TOOL_TAB_EDIT), 0U, -1), "the edit tab stays");
	check(keyboard_tool_enabled(&test_server, tool_of(TOOL_PASTE), 1U << KWL_EDIT_PASTE, 0), "paste stays");
	tap_tab(TOOL_TAB_HISTORY);
	tap_tab(TOOL_TAB_EMOJI);
	tap_tab(TOOL_TAB_CANDIDATES);
	check(keyboard.tools_face == KEYBOARD_FACE_EDIT, "a faint tab does nothing");

	field_becomes(0U, 0U);
	check(keyboard_tool_enabled(&test_server, tool_of(TOOL_TAB_HISTORY), 0U, -1), "history back in an ordinary field");
}

/* The input method's language is not chosen for a secret field. */
static void
case_secret_language(void)
{
	open_panel(PANEL_FLICK);
	field_becomes(0U, 0U);
	keyboard.face = KWL_FLICK_KANA;
	test_ime_choices = 0U;
	field_becomes(INPUT_PURPOSE_PASSWORD, 0U);
	press_face_key();
	press_face_key();
	field_becomes(INPUT_PURPOSE_PIN, 0U);
	check(test_ime_choices == 0U, "no language chosen in a secret field");
	field_becomes(0U, 0U);
	check(keyboard.face == KWL_FLICK_KANA, "the user's face back after the secret field");
	check(test_ime_choices == 1U && test_ime_on == 1, "its language chosen once");

	/* A face that is the same after the secret field chooses its language too. */
	keyboard.face = KWL_FLICK_ALPHA;
	keyboard.field_kind = KWL_FIELD_PASSWORD;
	keyboard.field_purpose = INPUT_PURPOSE_PASSWORD;
	keyboard.flick_chosen = KWL_FLICK_ALPHA;
	test_ime_choices = 0U;
	field_becomes(0U, 0U);
	check(keyboard.face == KWL_FLICK_ALPHA && test_ime_choices == 1U && test_ime_on == 0, "the same face's language is chosen once");

	/* A flick panel opened in a secret field chooses nothing either. */
	field_becomes(INPUT_PURPOSE_PASSWORD, 0U);
	test_ime_choices = 0U;
	keyboard_face_ime(&test_server);
	check(test_ime_choices == 0U, "opening in a secret field chooses nothing");
	field_becomes(0U, 0U);
}

/* Clicks the place of the number face's band button (full width or half), on the panel. */
static void
click_width_button(void)
{
	int32_t rect[4];

	keyboard_band_button_rect(rect);
	test_server.pointer_x = rect[0] + rect[2] / 2;
	test_server.pointer_y = rect[1] + rect[3] / 2;
	(void)keyboard_panel_button(&test_server, KWL_BUTTON_LEFT, 1U);
	(void)keyboard_panel_button(&test_server, KWL_BUTTON_LEFT, 0U);
}

/* The number face's band button changes the language in an ordinary field, and is not there in a secret one. */
static void
case_secret_width(void)
{
	test_ime_language = 1;
	open_panel(PANEL_FLICK);
	field_becomes(0U, 0U);
	keyboard.face = KWL_FLICK_NUMBER;
	test_ime_choices = 0U;
	click_width_button();
	check(test_ime_choices == 1U && test_ime_on == 0, "the band button turns the input method off");
	check(keyboard_width_shown(), "the band button is there in an ordinary field");

	/* A password field, a PIN's and the network menu's passphrase. */
	field_becomes(INPUT_PURPOSE_PASSWORD, 0U);
	keyboard.face = KWL_FLICK_NUMBER;
	test_ime_choices = 0U;
	click_width_button();
	check(!keyboard_width_shown() && test_ime_choices == 0U, "no band button in a password field");
	field_becomes(INPUT_PURPOSE_PIN, 0U);
	keyboard.face = KWL_FLICK_NUMBER;
	click_width_button();
	check(!keyboard_width_shown() && test_ime_choices == 0U, "no band button in a PIN's field");
	field_becomes(0U, 0U);
	test_passphrase = 1;
	keyboard_follow_field(&test_server);
	keyboard.face = KWL_FLICK_NUMBER;
	click_width_button();
	check(!keyboard_width_shown() && test_ime_choices == 0U, "no band button over the passphrase");
	test_passphrase = 0;
	keyboard_follow_field(&test_server);
	check(keyboard.open == PANEL_FLICK, "the panel stays open");
	test_ime_language = -1;
}

/* The window bar's own field and the network menu's passphrase. */
static void
case_compositor_fields(void)
{
	open_panel(PANEL_FLICK);
	field_becomes(0U, 0U);
	test_titlebar = &test_window;
	field_becomes(INPUT_PURPOSE_PASSWORD, 0U);
	check(keyboard.field_kind == KWL_FIELD_TEXT, "the window bar's field keeps the ordinary faces");
	test_titlebar = NULL;
	keyboard_follow_field(&test_server);
	check(keyboard.field_kind == KWL_FIELD_PASSWORD, "the password field has its faces after the bar's field");
	field_becomes(0U, 0U);

	keyboard.face = KWL_FLICK_KANA;
	keyboard.tools_face = KEYBOARD_FACE_HISTORY;
	test_passphrase = 1;
	keyboard_follow_field(&test_server);
	check(keyboard.field_kind == KWL_FIELD_PASSWORD && keyboard.face == KWL_FLICK_ALPHA, "the passphrase field is a password's");
	check(keyboard.tools_face == KEYBOARD_FACE_EDIT, "no history over the passphrase");
	check(!keyboard_tool_enabled(&test_server, tool_of(TOOL_TAB_HISTORY), 0U, -1), "history faint over the passphrase");
	test_passphrase = 0;
	keyboard_follow_field(&test_server);
	check(keyboard.field_kind == KWL_FIELD_TEXT && keyboard.face == KWL_FLICK_KANA, "the faces come back when the field is gone");
}

/* Forgets what reached the menu and the window under it. */
static void
reached_clear(void)
{
	test_network_keys = 0U;
	test_ime_grabs = 0U;
	test_app_events = 0U;
	test_app_keys = 0U;
	test_edits = 0U;
}

/* The network menu's passphrase while the window under it takes Japanese: its keys are the menu's alone. */
static void
case_passphrase_typing(void)
{
	int32_t x;
	int32_t y;

	test_server.glass = 1U;
	test_ime_language = 1;

	/* Without the menu the number face's digit goes to the window in full width. */
	open_panel(PANEL_FLICK);
	field_becomes(0U, 0U);
	keyboard.face = KWL_FLICK_NUMBER;
	reached_clear();
	keyboard_flick_type(&test_server, "5");
	check(test_app_events > 0U && test_network_keys == 0U, "an ordinary field takes the full width digit");

	/* Over the passphrase field the digit is a key of the menu's, and a symbol without a key goes nowhere. */
	test_passphrase = 1;
	keyboard_follow_field(&test_server);
	keyboard.face = KWL_FLICK_NUMBER;
	reached_clear();
	keyboard_flick_type(&test_server, "5");
	check(test_network_keys == 2U, "the digit reaches the menu as a key");
	check(test_app_events == 0U && test_app_keys == 0U, "no digit reaches the window");
	reached_clear();
	keyboard_send(&test_server, "￥");
	check(test_app_events == 0U && test_app_keys == 0U, "no symbol reaches the window");

	/* The QWERTY panel's letter is the menu's too, never the input method's. */
	open_panel(PANEL_QWERTY);
	qwerty_place("a", &x, &y);
	reached_clear();
	tap(x, y, 0U);
	check(test_network_keys == 2U && test_ime_grabs == 0U, "the letter reaches the menu, not the input method");
	check(test_app_events == 0U && test_app_keys == 0U, "no letter reaches the window");

	/* The edit tools are not the window's while the menu's field is open. */
	reached_clear();
	keyboard_tool_edit(&test_server, KWL_EDIT_PASTE);
	check(test_edits == 0U, "no paste into the window");

	/* The menu gone, the window has its edits back. */
	test_passphrase = 0;
	keyboard_follow_field(&test_server);
	keyboard_tool_edit(&test_server, KWL_EDIT_PASTE);
	check(test_edits == 1U, "the edit tools reach the window again");

	test_ime_language = -1;
	test_server.glass = 0U;
}

/* The panel's tools act for the desktop alone. */
static void
case_desktop_only(void)
{
	int32_t rect[4];
	unsigned index;
	unsigned before;
	int taken;

	/* The open panel, and its Paste. */
	test_field.enabled = 0U;
	keyboard.open = PANEL_FLICK;
	keyboard.pressing = 0;
	keyboard.touch_owner = 0U;
	keyboard.tools_face = KEYBOARD_FACE_EDIT;
	keyboard_place(&test_server, PANEL_FLICK, keyboard.panel);
	for (index = 0; index + 1U < sizeof(keyboard_tools) / sizeof(keyboard_tools[0]); index++) {
		if (keyboard_tools[index].kind == TOOL_PASTE)
			break;
	}
	keyboard_tool_rect(&test_server, index, rect);

	/* On the desktop a finger on it edits. */
	before = test_edits;
	taken = kwl_keyboard_touch_down(&test_server, 1U, rect[0] + rect[2] / 2, rect[1] + rect[3] / 2, 0U);
	(void)kwl_keyboard_touch_up(&test_server, 1U, rect[0] + rect[2] / 2, rect[1] + rect[3] / 2, 0U);
	check(taken && test_edits == before + 1U, "desktop: the tool edits");

	/* Elsewhere the panel takes nothing. */
	test_server.locked = 1U;
	before = test_edits;
	taken = kwl_keyboard_touch_down(&test_server, 1U, rect[0] + rect[2] / 2, rect[1] + rect[3] / 2, 0U);
	(void)kwl_keyboard_touch_up(&test_server, 1U, rect[0] + rect[2] / 2, rect[1] + rect[3] / 2, 0U);
	check(!taken && test_edits == before, "elsewhere: the panel takes nothing");
	test_server.locked = 0U;
	test_field.enabled = 1U;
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

	/* The runner's environment asks for nothing; the cases that need the texts ask. */
	texts_asked(0);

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
	case_purpose();
	case_secret_tools();
	case_secret_language();
	case_secret_width();
	case_compositor_fields();
	case_passphrase_typing();
	case_desktop_only();

	fprintf(stderr, "osk-secret host test: %u checks, %u failures\n", test_checks, test_failures);
	return test_failures == 0U ? 0 : 1;
}
