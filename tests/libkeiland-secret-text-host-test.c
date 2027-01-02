/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of what libkeiland's text input says around a secret field:
 * the real text-input.c and the widgets' record of the field with the focus
 * (ui.c), with the text input protocol's requests written down.  Every move
 * between an ordinary field, a secret field, nothing, and the window's focus
 * coming and going is compared with the requests the text input should send.
 * From an enable to its commit the content type is there; a secret field
 * sends no surrounding text, even if the application passes one; and a move
 * from a secret field to nothing does not commit the ordinary content type.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/libkeiland/ui -Iapps/keiland/include -no-pie \
 *    -Wl,--unresolved-symbols=ignore-all \
 *    tests/libkeiland-secret-text-host-test.c \
 *    userland/desktop/libkeiland/ui/text-input.c userland/desktop/libkeiland/ui/chrome-none.c -o <out> -lm && <out>
 *
 * (Symbols of libraries that are not linked are never reached by the cases.)
 */

#include "userland/desktop/libkeiland/ui/ui.c"
#include "userland/desktop/libkeiland/ui/window.h"

#include <wayland/text-input-unstable-v3-client-protocol.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The kinds of the frame's focused widget. */
#define FRAME_NOTHING		0
#define FRAME_ORDINARY		1
#define FRAME_SECRET		2

/* The requests sent since the last check, each a word. */
static char test_log[1024];

/* The window's widgets and the window itself, and the text input's events. */
static struct kl_ui test_ui;
static struct kl_window test_window;
static const struct zwp_text_input_v3_listener *test_listener;
static void *test_listener_data;
static struct wl_surface *test_surface;

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

/* Adds a word to the log. */
static void
note(
	const char *word)
{
	size_t length;

	length = strlen(test_log);
	snprintf(test_log + length, sizeof(test_log) - length, "%s%s", length != 0U ? " " : "", word);
}

/* The text input protocol's requests, written down. */
void
zwp_text_input_v3_enable(struct zwp_text_input_v3 *input)
{
	(void)input;
	note("enable");
}

void
zwp_text_input_v3_disable(struct zwp_text_input_v3 *input)
{
	(void)input;
	note("disable");
}

void
zwp_text_input_v3_commit(struct zwp_text_input_v3 *input)
{
	(void)input;
	note("commit");
}

void
zwp_text_input_v3_set_surrounding_text(struct zwp_text_input_v3 *input, const char *text, int32_t cursor, int32_t anchor)
{
	char word[64];

	(void)input;
	(void)cursor;
	(void)anchor;
	snprintf(word, sizeof(word), "text(%s)", text);
	note(word);
}

void
zwp_text_input_v3_set_content_type(struct zwp_text_input_v3 *input, uint32_t hint, uint32_t purpose)
{
	char word[64];

	(void)input;
	snprintf(word, sizeof(word), "type(%u,%u)", hint, purpose);
	note(word);
}

void
zwp_text_input_v3_set_cursor_rectangle(struct zwp_text_input_v3 *input, int32_t x, int32_t y, int32_t width, int32_t height)
{
	char word[64];

	(void)input;
	(void)y;
	(void)width;
	(void)height;
	snprintf(word, sizeof(word), "caret(%d)", x);
	note(word);
}

struct zwp_text_input_v3 *
zwp_text_input_manager_v3_get_text_input(struct zwp_text_input_manager_v3 *manager, struct wl_seat *seat)
{
	(void)manager;
	(void)seat;
	return (struct zwp_text_input_v3 *)&test_window;
}

int
zwp_text_input_v3_add_listener(struct zwp_text_input_v3 *input, const struct zwp_text_input_v3_listener *listener, void *data)
{
	(void)input;
	test_listener = listener;
	test_listener_data = data;
	return 0;
}

/* The window's units are its pixels here. */
void
keiui_window_units_rect(const struct kl_window *window, int32_t *x, int32_t *y, int32_t *width, int32_t *height)
{
	(void)window;
	(void)x;
	(void)y;
	(void)width;
	(void)height;
}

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

/* Compares the requests sent with the expected ones, and starts the log again. */
static void
sent(
	const char *expected,
	const char *what)
{
	int same;

	same = strcmp(test_log, expected);
	check(same == 0, what);
	if (same != 0)
		fprintf(stderr, "  sent     \"%s\"\n  expected \"%s\"\n", test_log, expected);
	test_log[0] = '\0';
}

/* Draws a frame with a widget of a kind focused (its caret at ten times its id), and lets the window follow it. */
static void
frame_text(
	uint32_t id,
	int kind,
	const char *text,
	size_t cursor,
	size_t anchor)
{
	struct kl_rect caret;

	test_ui.focus.valid = kind != FRAME_NOTHING;
	test_ui.focus.id = id;
	test_ui.text_drawing = UI_TEXT_NONE;
	test_ui.surrounding_drawing = 0;
	caret.x = (int)id * 10;
	caret.y = 1;
	caret.width = 2;
	caret.height = 3;
	if (kind == FRAME_ORDINARY)
		keiui_ui_text_caret(&test_ui, &caret, 0, text, cursor, anchor);
	if (kind == FRAME_SECRET)
		keiui_ui_text_caret(&test_ui, &caret, 1, text, cursor, anchor);
	test_ui.text_shown = test_ui.text_drawing;
	test_ui.text_shown_caret = test_ui.text_drawing_caret;
	test_ui.surrounding_shown = 0;
	if (test_ui.text_drawing == UI_TEXT_ORDINARY)
		test_ui.surrounding_shown = test_ui.surrounding_drawing;
	if (test_ui.surrounding_shown) {
		memcpy(test_ui.surrounding_shown_text, test_ui.surrounding_drawing_text, sizeof(test_ui.surrounding_shown_text));
		test_ui.surrounding_shown_cursor = test_ui.surrounding_drawing_cursor;
		test_ui.surrounding_shown_anchor = test_ui.surrounding_drawing_anchor;
	}
	kl_ui_window_text(&test_ui, &test_window);
}

/* Draws a frame without surrounding text from the widget. */
static void
frame(
	uint32_t id,
	int kind)
{
	frame_text(id, kind, NULL, 0U, 0U);
}

/* The widgets tell an ordinary field from a secret one. */
static void
case_widgets(void)
{
	struct kl_rect caret;
	const char *surrounding;
	size_t cursor;
	size_t anchor;

	frame_text(1U, FRAME_SECRET, "hunter2", 7U, 7U);
	check(!kl_ui_text_wanted(&test_ui, &caret), "a secret field wants no ordinary text");
	check(kl_ui_text_secret(&test_ui, &caret) && caret.x == 10, "a secret field is told, with its caret");
	surrounding = keiui_ui_surrounding(&test_ui, &cursor, &anchor);
	check(surrounding == NULL && test_ui.surrounding_drawing == 0, "a secret field keeps no surrounding text");
	frame_text(2U, FRAME_ORDINARY, "hello", 5U, 2U);
	check(kl_ui_text_wanted(&test_ui, &caret) && caret.x == 20, "an ordinary field wants text");
	check(!kl_ui_text_secret(&test_ui, &caret), "an ordinary field is no secret");
	surrounding = keiui_ui_surrounding(&test_ui, &cursor, &anchor);
	check(surrounding != NULL && strcmp(surrounding, "hello") == 0 && cursor == 5U && anchor == 2U, "an ordinary field keeps its surrounding text");
	frame(3U, FRAME_NOTHING);
	check(!kl_ui_text_secret(&test_ui, NULL), "nothing focused is no secret");
	test_log[0] = '\0';
}

/* The moves between the fields, one frame each. */
static void
case_moves(void)
{
	frame(0U, FRAME_NOTHING);
	sent("", "nothing to say without a field");

	frame(1U, FRAME_ORDINARY);
	sent("enable type(0,0) caret(0) commit caret(10) commit", "nothing to an ordinary field: its type with the enable");
	frame(2U, FRAME_ORDINARY);
	sent("disable commit enable type(0,0) caret(10) commit caret(20) commit", "ordinary to ordinary resets");

	frame(3U, FRAME_SECRET);
	sent("enable type(192,8) caret(20) commit caret(30) commit", "ordinary to secret: one enable with the type, no disable");
	frame(4U, FRAME_SECRET);
	sent("caret(40) commit", "secret to secret: the caret only");
	frame(4U, FRAME_SECRET);
	sent("", "the same secret field says nothing");

	frame(5U, FRAME_ORDINARY);
	sent("enable type(0,0) caret(40) commit caret(50) commit", "secret to ordinary: enable with the normal type, no disable");

	frame(6U, FRAME_SECRET);
	test_log[0] = '\0';
	frame(6U, FRAME_NOTHING);
	sent("disable commit", "secret to nothing: no commit of the normal type");
	frame(6U, FRAME_NOTHING);
	sent("", "still nothing");

	frame(7U, FRAME_SECRET);
	sent("enable type(192,8) caret(60) commit caret(70) commit", "nothing to secret: the type with the enable");

	test_listener->leave(test_listener_data, NULL, test_surface);
	sent("disable commit", "the window loses the focus");
	test_listener->enter(test_listener_data, NULL, test_surface);
	sent("enable type(192,8) caret(70) commit", "the focus back: the secret type with the enable");

	frame(8U, FRAME_ORDINARY);
	test_log[0] = '\0';
	test_listener->leave(test_listener_data, NULL, test_surface);
	test_log[0] = '\0';
	frame(9U, FRAME_SECRET);
	sent("", "without the focus nothing is sent");
	test_listener->enter(test_listener_data, NULL, test_surface);
	sent("enable type(192,8) caret(90) commit", "the focus back over a secret field");
}

/* A text the application passes is not sent for a secret field. */
static void
case_text(void)
{
	frame(10U, FRAME_ORDINARY);
	test_log[0] = '\0';
	kl_window_text_context(&test_window, "abc", 3U, 3U, 0U, KL_TEXT_PURPOSE_NORMAL);
	sent("text(abc) type(0,0) commit", "an ordinary field's text is sent");
	kl_window_text_context(&test_window, "hunter2", 7U, 7U, 0U, KL_TEXT_PURPOSE_PASSWORD);
	sent("enable type(0,8) caret(100) commit", "a password: enabled again, without the text");
	check(test_window.text_surrounding[0] == '\0', "no text of a secret field is kept");
	kl_window_text_context(&test_window, "hunter2x", 8U, 8U, 0U, KL_TEXT_PURPOSE_PASSWORD);
	sent("", "and no text of it is sent later");
	kl_window_text_context(&test_window, "4711", 4U, 4U, KL_TEXT_HINT_HIDDEN, KL_TEXT_PURPOSE_NORMAL);
	sent("enable type(64,0) caret(100) commit", "a hidden field: no text either");
	kl_window_text_context(&test_window, "9999", 4U, 4U, KL_TEXT_HINT_SENSITIVE, KL_TEXT_PURPOSE_PIN);
	sent("enable type(128,9) caret(100) commit", "a sensitive PIN: no text either");

	/* A widget's surrounding text goes for an ordinary field and never for a secret one. */
	frame_text(11U, FRAME_ORDINARY, "hello", 5U, 5U);
	sent("disable commit enable text(hello) type(0,0) caret(100) commit caret(110) commit", "an ordinary widget sends its surrounding text");
	frame_text(12U, FRAME_SECRET, "hunter2", 7U, 7U);
	sent("enable type(192,8) caret(110) commit caret(120) commit", "moving to a secret widget drops surrounding text");
	check(test_window.text_surrounding[0] == '\0', "a secret widget leaves no surrounding text in the window");
}

int
main(void)
{
	/* A window on its surface, the text input made. */
	test_surface = (struct wl_surface *)&test_ui;
	test_window.surface = test_surface;
	test_window.seat = (struct wl_seat *)&test_window;
	test_window.text_manager = (struct zwp_text_input_manager_v3 *)&test_window;
	test_ui.scale = KL_SCALE_BASE;
	keiui_text_input_start(&test_window);
	check(test_listener != NULL, "the text input is listened to");
	test_listener->enter(test_listener_data, NULL, test_surface);
	test_log[0] = '\0';

	case_widgets();
	frame(0U, FRAME_NOTHING);
	test_log[0] = '\0';
	test_window.text_cursor[0] = 0;
	case_moves();
	case_text();

	fprintf(stderr, "libkeiland secret text host test: %u checks, %u failures\n", test_checks, test_failures);
	return test_failures == 0U ? 0 : 1;
}
