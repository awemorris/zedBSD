/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests of libkeiland's field, text area and button with the keys of a
 * window that has the compositor's keymap: a text widget types the text the
 * key carries, and the editing keys and the buttons see the key as before.
 * The stand-ins are those of ui-kana-caret-host-test.c, which is compiled in
 * with its main renamed.
 *
 *   sh tests/keiland-keymap-field-host-test.sh
 */

#define main kana_main
#include "ui-kana-caret-host-test.c"
#undef main

/* The evdev keys the tests press: US letters and marks, and two keys a Japanese keyboard adds. */
#define KEY_TAB_CODE		15U
#define KEY_E_CODE		18U
#define KEY_BRACKET_CODE	26U
#define KEY_A_CODE		30U
#define KEY_APOSTROPHE_CODE	40U
#define KEY_X_CODE		45U
#define KEY_B_CODE		48U
#define KEY_RO_CODE		89U
#define KEY_YEN_CODE		124U

/* The button's id. */
#define TEST_BUTTON		9U

static struct kl_rect second_rect = { 10, 220, 400, 32 };
static struct kl_rect button_rect = { 10, 260, 120, 32 };

/* What the last frame's field and button reported. */
static unsigned last_changes;
static int last_pressed;

/* Gives a key's press to the widgets as the window's input. */
static void
press(uint32_t code, unsigned modifiers, const char *text)
{
	struct kl_window_event event;

	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_KEY;
	event.code = code;
	event.pressed = 1;
	event.modifiers = modifiers;
	snprintf(event.text, sizeof(event.text), "%s", text);
	(void)kl_ui_window_input(ui, &event);
}

/* Draws both fields, the area and the button once. */
static void
frame(void)
{
	kl_canvas_clear(&canvas);
	now_us += 16000U;
	kl_ui_begin(ui, now_us);
	last_changes = kl_field(ui, &style, 1U, &field_rect, &field, NULL);
	(void)kl_field(ui, &style, 2U, &second_rect, &other_field, NULL);
	(void)kl_text_area(ui, &style, 5U, &area_rect, &area, NULL);
	last_pressed = kl_button(ui, &style, TEST_BUTTON, &button_rect, "Go", 0U);
	(void)kl_ui_end(ui, now_us);
	kl_ui_window_text(ui, &window);
}

/* Empties the widgets, gives one the keyboard and settles its frame. */
static void
start(uint32_t id, const char *text)
{
	struct kl_event event;

	kl_field_set(&field, text);
	kl_field_set(&other_field, "");
	kl_text_area_set(&area, "");
	kl_ui_set_focus(ui, id, 0U);
	frame();
	frame();
	while (kl_ui_take(ui, &event))
		;
}

/* Whether a key of a code was left to the application. */
static int
application_got(uint32_t code)
{
	struct kl_event event;
	int got;

	got = 0;
	while (kl_ui_take(ui, &event)) {
		if (event.kind == KL_EVENT_KEY && event.code == code)
			got = 1;
	}
	return got;
}

static void
test_typing(void)
{
	/* The keymap's mark, which the US layout has elsewhere. */
	start(1U, "");
	press(KEY_APOSTROPHE_CODE, 0U, ":");
	frame();
	check(strcmp(field.text, ":") == 0, "mapped: a ':' goes in");

	/* Keys the US table does not have. */
	start(1U, "");
	press(KEY_RO_CODE, 0U, "\\");
	press(KEY_YEN_CODE, KL_MOD_SHIFT, "|");
	frame();
	check(strcmp(field.text, "\\|") == 0, "mapped: keys the US layout lacks go in");

	/* A dead key types nothing and is not the application's; the character it composes goes in. */
	start(1U, "");
	press(KEY_BRACKET_CODE, 0U, "");
	frame();
	check(field.length == 0U, "mapped: a dead key types nothing");
	check(!application_got(KEY_BRACKET_CODE), "mapped: a dead key is not the application's");
	press(KEY_E_CODE, 0U, "\xc3\xa9");
	frame();
	check(strcmp(field.text, "\xc3\xa9") == 0, "mapped: the composed character goes in");

	/* Keys and a text of an input method, in the order they came. */
	start(1U, "");
	press(KEY_A_CODE, 0U, "a");
	press(KEY_APOSTROPHE_CODE, 0U, ":");
	{
		struct kl_window_event event;

		memset(&event, 0, sizeof(event));
		event.kind = KL_WINDOW_TEXT_COMMIT;
		snprintf(event.text, sizeof(event.text), "%s", "\xe6\x97\xa5");
		(void)kl_ui_window_input(ui, &event);
	}
	press(KEY_RO_CODE, 0U, "\\");
	press(KEY_B_CODE, 0U, "b");
	frame();
	check(strcmp(field.text, "a:\xe6\x97\xa5\\b") == 0, "mapped: the order is kept");

	/* A command's key types nothing: Alt's stays the application's. */
	start(1U, "ab");
	press(KEY_X_CODE, KL_MOD_ALT, "x");
	frame();
	check(strcmp(field.text, "ab") == 0, "mapped: Alt types nothing");
	check(application_got(KEY_X_CODE), "mapped: Alt is the application's");

	/* A selection is replaced, as a key of the US layout does. */
	start(1U, "abc");
	press(KEY_A_CODE, KL_MOD_CTRL, "\x01");
	press(KEY_APOSTROPHE_CODE, KL_MOD_SHIFT, "*");
	frame();
	check(strcmp(field.text, "*") == 0, "mapped: the selection is replaced");
}

static void
test_editing(void)
{
	/* The arrows, BackSpace and Delete. */
	start(1U, "abc");
	press(KL_KEY_LEFT, 0U, "");
	press(KL_KEY_BACKSPACE, 0U, "\b");
	frame();
	check(strcmp(field.text, "ac") == 0 && field.caret == 1U, "mapped: Left and BackSpace");
	press(KL_KEY_DELETE, 0U, "\x7f");
	frame();
	check(strcmp(field.text, "a") == 0, "mapped: Delete");

	/* Ctrl+A selects all. */
	start(1U, "abc");
	press(KEY_A_CODE, KL_MOD_CTRL, "\x01");
	frame();
	check(field.anchor == 0U && field.caret == 3U && strcmp(field.text, "abc") == 0, "mapped: Ctrl+A");

	/* Enter submits and Esc cancels. */
	press(KL_KEY_ENTER, 0U, "\r");
	frame();
	check((last_changes & KL_FIELD_SUBMITTED) != 0U && strcmp(field.text, "abc") == 0, "mapped: Enter");
	press(KL_KEY_ESC, 0U, "\x1b");
	frame();
	check((last_changes & KL_FIELD_CANCELLED) != 0U, "mapped: Esc");
}

static void
test_other_widgets(void)
{
	/* A text area types the keymap's text, and Enter breaks its line. */
	start(5U, "");
	press(KEY_APOSTROPHE_CODE, 0U, ":");
	press(KL_KEY_ENTER, 0U, "\r");
	press(KEY_RO_CODE, 0U, "\\");
	frame();
	check(strcmp(area.text, ":\n\\") == 0, "mapped: the text area");

	/* A button with the keyboard is pressed by Space. */
	start(TEST_BUTTON, "");
	press(KL_KEY_SPACE, 0U, " ");
	frame();
	check(last_pressed == 1, "mapped: Space presses the button");

	/* Tab moving the focus while a text is composed keeps that text. */
	start(1U, "");
	compose("\xe3\x81\x8b", 3, 3);
	frame();
	press(KEY_TAB_CODE, 0U, "\t");
	frame();
	frame();
	check(strcmp(field.text, "\xe3\x81\x8b") == 0, "mapped: Tab keeps the composed text");
	check(kl_ui_has_focus(ui, 2U, 0U), "mapped: Tab moves the focus");
}

static void
test_unmapped(void)
{
	/* Without a keymap the US layout's character goes in, whatever the key carries. */
	test_keymapped = 0;
	start(1U, "");
	press(KEY_APOSTROPHE_CODE, 0U, ":");
	press(KEY_RO_CODE, 0U, "\\");
	frame();
	check(strcmp(field.text, "'") == 0, "unmapped: the US layout");
}

int
main(void)
{
	if (kl_text_open(&font, "userland/desktop/fonts/mahora/Mahora-Regular.ttf", "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf") != 0)
		return 2;
	if (kl_canvas_init(&canvas, pixels, CANVAS_WIDTH, CANVAS_WIDTH, CANVAS_HEIGHT) != 0)
		return 2;
	style.canvas = &canvas;
	style.text = &font;
	style.theme = kl_theme_default();
	ui = kl_ui_create();
	if (ui == NULL)
		return 2;

	/* The widgets' window, whose keys carry the keymap's text. */
	test_keymapped = 1;
	test_typing();
	test_editing();
	test_other_widgets();
	test_unmapped();

	printf("keiland-keymap-field-host-test: %d checks, %d failed\n", test_passed + test_failed, test_failed);
	if (test_failed != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
