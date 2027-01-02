/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The editing of a box of the title bar the layer for a plain Wayland
 * compositor draws (apps/libkeiland/linux/chrome-edit.c), with the library's
 * text input (text-input.c) and stand-ins for the widgets, the window's
 * queue and the compositor: which keys the field takes and which stay the
 * program's, that the program's requests of the text input are kept and
 * given back, that the keyboard moved to the bar and back does not end the
 * editing, the order of the end, a composed text in place of the selection,
 * where the caret is told, and a composed text given up with a done that
 * carries none.
 */

#include "apps/libkeiland/linux/chrome-private.h"

#include <wayland/text-input-unstable-v3-client-protocol.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The box's control ID, its text and the bar's height over the window. */
#define TEST_BOX		5U
#define TEST_URL		"file:///a.html"

/* The evdev codes pressed (linux/input-event-codes.h). */
#define TEST_KEY_ESC		1U
#define TEST_KEY_APOSTROPHE	40U
#define TEST_KEY_TAB		15U
#define TEST_KEY_W		17U
#define TEST_KEY_T		20U
#define TEST_KEY_ENTER		28U
#define TEST_KEY_A		30U
#define TEST_KEY_X		45U
#define TEST_KEY_C		46U
#define TEST_KEY_V		47U
#define TEST_KEY_B		48U
#define TEST_KEY_F5		63U
#define TEST_KEY_LEFT		105U

static void check(const char *what, int condition);
static void setup(const char *text);
static void frame(void);
static int press(uint32_t code, unsigned modifiers);
static int release(uint32_t code);
static int focus(int pressed);
static void done(uint32_t serial);
static void test_take(void);
static void test_kept(void);
static void test_focus(void);
static void test_end(void);
static void test_composing(void);
static void test_done(void);
static void test_long(void);
static void test_keymap(void);
static void test_again(void);
static int press_text(uint32_t code, const char *text);

/* The failures counted. */
static int failures;

/* The window and its bar, and the stand-ins for the widgets, the title bar and the text input. */
static struct kl_window window;
static struct keiui_chrome chrome;
static int fake_ui;
static int fake_titlebar;
static int fake_manager;
static int fake_seat;
static int fake_input;

/* The text input's listener, as the library registered it. */
static const struct zwp_text_input_v3_listener *listener;

/* The widget with the keyboard (0: none), and what the field stand-in saw and does at its next call. */
static uint32_t ui_focus;
static char field_seen[KL_FIELD_MAX];
static unsigned field_result;
static const char *field_typed;

/* The composed text the widgets hold (NULL: none). */
static const char *ui_preedit;

/* The keys given to the widgets, and the composed texts given to them outside a frame. */
static unsigned given_keys;
static uint32_t given_last;

/* Whether the window has a keymap, and the last text given to the widgets to commit. */
static int keymapped;
static char given_text[KL_WINDOW_TEXT_MAX];

/* The title bar's listener: how often and what it heard, and the state at the end. */
static unsigned changed_count;
static char changed_text[KL_FIELD_MAX];
static unsigned done_count;
static unsigned done_how;
static char done_text[KL_FIELD_MAX];
static int done_editing;
static int done_wanted;

/* What reached the compositor: enables, disables, cursor rectangles (the last one) and the last surrounding text. */
static unsigned sent_enable;
static unsigned sent_disable;
static unsigned sent_cursor_count;
static int32_t sent_cursor[4];
static char sent_surrounding[KL_TEXT_SURROUNDING_MAX];

/* The inputs queued for the program. */
static struct kl_window_event queued;
static unsigned queued_count;

/* The style the field is drawn with (unused by the stand-in). */
static struct kl_style style;

int
main(void)
{
	/* Each part. */
	test_take();
	test_kept();
	test_focus();
	test_end();
	test_composing();
	test_done();
	test_long();
	test_keymap();
	test_again();

	/* The result. */
	if (failures != 0) {
		printf("keiland-chrome-edit-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("keiland-chrome-edit-host-test: PASS\n");
	return 0;
}

/* Which keys the field takes (no Control or Alt, its commands), which stay the program's, and the releases. */
static void
test_take(void)
{
	int taken;

	/* Nothing edited: the program's. */
	setup(TEST_URL);
	taken = press(TEST_KEY_B, 0U);
	check("b before editing is the program's", taken == 0);

	/* A character is the field's, with its release, and only once. */
	keiui_chrome_edit_begin(&chrome, TEST_BOX);
	taken = press(TEST_KEY_B, 0U);
	check("b is taken", taken == 1 && given_last == TEST_KEY_B);
	taken = release(TEST_KEY_B);
	check("b's release is taken", taken == 1);
	taken = release(TEST_KEY_B);
	check("a second release of b is the program's", taken == 0);

	/* The field's commands. */
	check("Ctrl+C is taken", press(TEST_KEY_C, KL_MOD_CTRL) == 1);
	check("Ctrl+V is taken", press(TEST_KEY_V, KL_MOD_CTRL) == 1);
	check("Ctrl+X is taken", press(TEST_KEY_X, KL_MOD_CTRL) == 1);
	check("Ctrl+A is taken", press(TEST_KEY_A, KL_MOD_CTRL) == 1);

	/* The program's: other Control and Alt keys and F5, with their releases. */
	check("Ctrl+T passes", press(TEST_KEY_T, KL_MOD_CTRL) == 0);
	check("Ctrl+T's release passes", release(TEST_KEY_T) == 0);
	check("Ctrl+W passes", press(TEST_KEY_W, KL_MOD_CTRL) == 0);
	check("Ctrl+Tab passes", press(TEST_KEY_TAB, KL_MOD_CTRL) == 0);
	check("Alt+Left passes", press(TEST_KEY_LEFT, KL_MOD_ALT) == 0);
	check("F5 passes", press(TEST_KEY_F5, 0U) == 0);
	check("F5's release passes", release(TEST_KEY_F5) == 0);

	/* Tab does nothing: taken, not given to the widgets. */
	given_last = 0U;
	taken = press(TEST_KEY_TAB, 0U);
	check("Tab is taken and not given", taken == 1 && given_last == 0U);

	/* Enter ends the editing; its release is still not the program's. */
	taken = press(TEST_KEY_ENTER, 0U);
	check("Enter is taken", taken == 1 && given_last == TEST_KEY_ENTER);
	field_result = KL_FIELD_SUBMITTED;
	frame();
	check("Enter ends the editing", !chrome.editing);
	check("Enter's release is taken after the end", release(TEST_KEY_ENTER) == 1);
}

/* The program's requests of the text input while the field has it are kept, and given back at the end. */
static void
test_kept(void)
{
	/* The box pressed: the field has the text input, with its text, its caret in the bar above the window. */
	setup(TEST_URL);
	keiui_chrome_edit_begin(&chrome, TEST_BOX);
	check("the program's text input is off at the start", !window.text_wanted);
	frame();
	check("on for the field", window.text_wanted && sent_enable == 2U);
	check("the field's text is told", strcmp(sent_surrounding, TEST_URL) == 0);

	/* The caret at 12 in the bar of height 40 is at 28 above the window (logical units). */
	check("the caret is moved up over the window",
	    sent_cursor[0] == 50 && sent_cursor[1] == -28 && sent_cursor[2] == 1 && sent_cursor[3] == 16);

	/* A second frame with the same caret tells none again. */
	sent_cursor_count = 0U;
	frame();
	check("an unchanged caret is not told again", sent_cursor_count == 0U);

	/* The program asks while the field has it: nothing goes out. */
	sent_cursor_count = 0U;
	sent_enable = 0U;
	sent_disable = 0U;
	kl_window_text_input(&window, 0);
	kl_window_text_cursor(&window, 2, 4, 2, 16);
	kl_window_text_context(&window, "new", 3U, 3U, 0U, KL_TEXT_PURPOSE_NORMAL);
	kl_window_text_input(&window, 1);
	check("the program's requests are not sent", sent_cursor_count == 0U && sent_enable == 0U && sent_disable == 0U);
	check("the field's context stays", strcmp(window.text_surrounding, TEST_URL) == 0);

	/* The end gives the program's latest requests back. */
	keiui_chrome_edit_end(&chrome, KL_TEXT_LEFT);
	check("the program's text input is on again", window.text_wanted);
	check("the program's caret is told again", window.text_cursor[0] == 2 && window.text_cursor[1] == 4 &&
	    sent_cursor[0] == 1 && sent_cursor[1] == 2);
	check("the program's text is told again", strcmp(sent_surrounding, "new") == 0);

	/* A program without a text input is left without one. */
	setup(TEST_URL);
	kl_window_text_input(&window, 0);
	keiui_chrome_edit_begin(&chrome, TEST_BOX);
	frame();
	keiui_chrome_edit_end(&chrome, KL_TEXT_LEFT);
	check("no text input stays no text input", !window.text_wanted);
}

/* The keyboard moved from the window to the bar and back keeps the editing; a keyboard gone leaves it. */
static void
test_focus(void)
{
	/* Lost and back before the next update: still edited. */
	setup(TEST_URL);
	keiui_chrome_edit_begin(&chrome, TEST_BOX);
	check("a focus lost is the program's too", focus(0) == 0);
	check("a focus gained is the program's too", focus(1) == 0);
	keiui_chrome_edit_update(&chrome);
	check("the keyboard back keeps the editing", chrome.editing && done_count == 0U);

	/* Lost, and the window has the keyboard again by another surface of its own: still edited. */
	(void)focus(0);
	window.keyboard_ours = 1;
	keiui_chrome_edit_update(&chrome);
	check("the keyboard on the window's own keeps the editing", chrome.editing);

	/* Lost for good: left. */
	window.keyboard_ours = 0;
	(void)focus(0);
	keiui_chrome_edit_update(&chrome);
	check("a keyboard gone leaves the box", !chrome.editing && done_count == 1U && done_how == KL_TEXT_LEFT);
}

/* What the program hears, and that it hears the end after the field is gone. */
static void
test_end(void)
{
	/* A typed text is told as it changes. */
	setup(TEST_URL);
	keiui_chrome_edit_begin(&chrome, TEST_BOX);
	field_typed = "x";
	frame();
	check("a changed text is told", changed_count == 1U && strcmp(changed_text, "x") == 0);

	/* Enter submits the typed text, after the field went and the program's text input came back. */
	(void)press(TEST_KEY_ENTER, 0U);
	field_result = KL_FIELD_SUBMITTED;
	frame();
	check("Enter submits the text", done_count == 1U && done_how == KL_TEXT_SUBMITTED && strcmp(done_text, "x") == 0);
	check("the field is gone at the end", !done_editing && done_wanted);

	/* Esc cancels. */
	setup(TEST_URL);
	keiui_chrome_edit_begin(&chrome, TEST_BOX);
	(void)press(TEST_KEY_ESC, 0U);
	field_result = KL_FIELD_CANCELLED;
	frame();
	check("Esc cancels", done_count == 1U && done_how == KL_TEXT_CANCELLED && !done_editing);

	/* A box dropped (its control goes) tells nothing. */
	setup(TEST_URL);
	keiui_chrome_edit_begin(&chrome, TEST_BOX);
	keiui_chrome_edit_drop(&chrome);
	check("a dropped box tells nothing", !chrome.editing && done_count == 0U && window.text_wanted);
}

/* A composed text shows in place of the selection, which is kept until something is committed. */
static void
test_composing(void)
{
	/* Composed at the start: the field is drawn without the selection, its own text untouched. */
	setup(TEST_URL);
	keiui_chrome_edit_begin(&chrome, TEST_BOX);
	frame();
	ui_preedit = "ni";
	frame();
	check("composing replaces the selection", strcmp(field_seen, "") == 0);
	check("the text is kept while composing", strcmp(chrome.field.text, TEST_URL) == 0 && chrome.field.anchor == 0U);

	/* Given up: the text as it was, still all selected. */
	ui_preedit = NULL;
	frame();
	check("a composing given up leaves the text", strcmp(field_seen, TEST_URL) == 0 && changed_count == 0U);
	check("all is still selected", chrome.field.anchor == 0U && chrome.field.caret == strlen(TEST_URL));

	/* Committed: only what was typed. */
	ui_preedit = "ni";
	field_typed = "z";
	frame();
	check("a commit replaces the text", strcmp(chrome.field.text, "z") == 0 && changed_count == 1U);
}

/* A done without a composed text ends one shown, once; with none shown it queues nothing. */
static void
test_done(void)
{
	/* Nothing shown: nothing queued. */
	setup(TEST_URL);
	queued_count = 0U;
	done(window.text_commits);
	check("a done with nothing shown queues nothing", queued_count == 0U);

	/* A composed text shown. */
	listener->preedit_string(&window, window.text_input, "ni", 0, 2);
	done(window.text_commits);
	check("a composed text is queued", queued_count == 1U && queued.kind == KL_WINDOW_TEXT_PREEDIT &&
	    strcmp(queued.text, "ni") == 0);

	/* A done without one: an empty one, once. */
	queued_count = 0U;
	done(window.text_commits);
	check("a done without one queues an empty one", queued_count == 1U && queued.kind == KL_WINDOW_TEXT_PREEDIT &&
	    queued.text[0] == '\0' && queued.begin == 0 && queued.end == 0);
	queued_count = 0U;
	done(window.text_commits);
	check("and nothing more after it", queued_count == 0U);
}

/* A text longer than the field holds is not cut into it: the field starts empty. */
static void
test_long(void)
{
	static char url[601];

	/* 600 bytes. */
	memset(url, 'a', sizeof(url) - 1U);
	setup(url);
	keiui_chrome_edit_begin(&chrome, TEST_BOX);
	frame();
	check("a long text starts empty", strcmp(field_seen, "") == 0 && changed_count == 0U);

	/* Esc: the program's text is untouched and nothing cut was told. */
	(void)press(TEST_KEY_ESC, 0U);
	field_result = KL_FIELD_CANCELLED;
	frame();
	check("Esc after a long text cancels", done_how == KL_TEXT_CANCELLED && done_text[0] == '\0');
}

/* With a keymap a key types the keymap's text, and a dead key nothing; the editing keys stay keys. */
static void
test_keymap(void)
{
	int taken;

	/* The JIS key that types a colon, which the US layout has as an apostrophe. */
	setup(TEST_URL);
	keymapped = 1;
	keiui_chrome_edit_begin(&chrome, TEST_BOX);
	taken = press_text(TEST_KEY_APOSTROPHE, ":");
	check("a key types the keymap's text", taken == 1 && given_keys == 0U && strcmp(given_text, ":") == 0);

	/* A dead key has no text yet. */
	given_text[0] = '\0';
	taken = press_text(TEST_KEY_APOSTROPHE, "");
	check("a dead key is taken and types nothing", taken == 1 && given_keys == 0U && given_text[0] == '\0');

	/* Tab's control character is no text, and Enter stays a key. */
	taken = press_text(TEST_KEY_TAB, "\t");
	check("Tab types nothing", taken == 1 && given_keys == 0U && given_text[0] == '\0');
	taken = press_text(TEST_KEY_ENTER, "\r");
	check("Enter is given as a key", taken == 1 && given_last == TEST_KEY_ENTER && given_text[0] == '\0');
	keymapped = 0;
}

/* The program asks for the box again with another text (another tab): what was typed is left, and the new text is edited. */
static void
test_again(void)
{
	struct chrome_control *box;

	/* A text typed and not submitted. */
	setup(TEST_URL);
	keiui_chrome_edit_begin(&chrome, TEST_BOX);
	field_typed = "typed";
	frame();

	/* The box's text is the other tab's. */
	box = &chrome.controls[0];
	free(box->text);
	box->text = strdup("other");
	keiui_chrome_edit_begin(&chrome, TEST_BOX);
	check("the typed text is left", done_count == 1U && done_how == KL_TEXT_LEFT && strcmp(done_text, "typed") == 0);
	check("the box is edited anew", chrome.editing && chrome.field.length == 5U && memcmp(chrome.field.text, "other", 5U) == 0);
	check("all of it is selected", chrome.field.anchor == 0U && chrome.field.caret == 5U);
}

/* Counts a failed check. */
static void
check(
	const char *what,
	int condition)
{
	/* Only failures are told. */
	if (condition)
		return;
	failures++;
	printf("FAIL: %s\n", what);
}

/* A window with a bar of one box of a text, and a program with a text input of its own. */
static void
setup(
	const char *text)
{
	struct chrome_control *box;

	/* Nothing from before. */
	free(chrome.controls[0].text);
	memset(&window, 0, sizeof(window));
	memset(&chrome, 0, sizeof(chrome));
	ui_focus = 0U;
	ui_preedit = NULL;
	field_result = 0U;
	field_typed = NULL;
	given_keys = 0U;
	given_last = 0U;
	given_text[0] = '\0';

	/* The bar and its box. */
	window.chrome = &chrome;
	chrome.window = &window;
	chrome.ui = (struct kl_ui *)&fake_ui;
	chrome.titlebar = (struct kl_titlebar *)&fake_titlebar;
	chrome.control_count = 1U;
	box = &chrome.controls[0];
	box->id = TEST_BOX;
	box->enabled = 1;
	box->shown = 1;
	box->place.x = 10;
	box->place.y = 5;
	box->place.width = 300;
	box->place.height = 30;
	box->text = strdup(text);

	/* The program's text input, on the window: on, with a caret and a text. */
	window.text_manager = (struct zwp_text_input_manager_v3 *)&fake_manager;
	window.seat = (struct wl_seat *)&fake_seat;
	keiui_text_input_start(&window);
	window.text_entered = 1;
	kl_window_text_input(&window, 1);
	kl_window_text_cursor(&window, 10, 20, 2, 14);
	kl_window_text_context(&window, "page", 4U, 4U, 0U, KL_TEXT_PURPOSE_NORMAL);

	/* What is counted from here. */
	changed_count = 0U;
	done_count = 0U;
	done_how = 0U;
	done_text[0] = '\0';
	sent_enable = 1U;
	sent_disable = 0U;
	sent_cursor_count = 0U;
}

/* One frame of the bar with the box drawn, and what follows it. */
static void
frame(void)
{
	/* As the bar's paint does before drawing. */
	chrome.edit_drawn = 0;
	chrome.edit_changes = 0U;
	chrome.edit_typed = 0;

	/* The box, then what the frame saw. */
	if (chrome.editing)
		keiui_chrome_edit_field(&chrome, &style, &chrome.controls[0]);
	keiui_chrome_edit_drawn(&chrome);
}

/* A key pressed, as the program takes it out of the queue; 1 when the field took it. */
static int
press(
	uint32_t code,
	unsigned modifiers)
{
	struct kl_window_event event;

	/* The press. */
	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_KEY;
	event.code = code;
	event.pressed = 1;
	event.modifiers = modifiers;
	return keiui_chrome_take(&window, &event);
}

/* A key pressed that carries the keymap's text; 1 when the field took it. */
static int
press_text(
	uint32_t code,
	const char *text)
{
	struct kl_window_event event;

	/* The press with its text. */
	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_KEY;
	event.code = code;
	event.pressed = 1;
	(void)snprintf(event.text, sizeof(event.text), "%s", text);
	return keiui_chrome_take(&window, &event);
}

/* A key let go; 1 when the field took it. */
static int
release(
	uint32_t code)
{
	struct kl_window_event event;

	/* The release. */
	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_KEY;
	event.code = code;
	return keiui_chrome_take(&window, &event);
}

/* The window's keyboard gone (0) or given (1). */
static int
focus(
	int pressed)
{
	struct kl_window_event event;

	/* The change. */
	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_FOCUS;
	event.pressed = pressed;
	return keiui_chrome_take(&window, &event);
}

/* The compositor's done of the events before it. */
static void
done(
	uint32_t serial)
{
	/* As the compositor sends it. */
	listener->done(&window, window.text_input, serial);
}

/*
 * The widgets' stand-ins.
 */

void
kl_ui_set_focus(struct kl_ui *ui, uint32_t id, uint32_t index)
{
	(void)ui;
	(void)index;
	ui_focus = id;
}

void
kl_ui_clear_focus(struct kl_ui *ui)
{
	(void)ui;
	ui_focus = 0U;
}

int
kl_ui_has_focus(const struct kl_ui *ui, uint32_t id, uint32_t index)
{
	(void)ui;
	(void)index;
	return ui_focus == id;
}

void
kl_field_set(struct kl_field *field, const char *text)
{
	/* The text, the caret at its end, nothing selected. */
	snprintf(field->text, sizeof(field->text), "%s", text);
	field->length = strlen(field->text);
	field->caret = field->length;
	field->anchor = field->length;
}

unsigned
kl_field(struct kl_ui *ui, const struct kl_style *field_style, uint32_t id, const struct kl_rect *bounds,
    struct kl_field *field, const char *placeholder)
{
	unsigned result;

	(void)ui;
	(void)field_style;
	(void)id;
	(void)bounds;
	(void)placeholder;

	/* What it was given. */
	snprintf(field_seen, sizeof(field_seen), "%.*s", (int)field->length, field->text);

	/* What the test has it type, once. */
	result = field_result;
	field_result = 0U;
	if (field_typed != NULL) {
		kl_field_set(field, field_typed);
		field_typed = NULL;
		result |= KL_FIELD_CHANGED;
	}
	return result;
}

/* The widgets' events, of which the field's keys are counted (text-input.c's kl_ui_window_input sorts them). */
int
kl_ui_key(struct kl_ui *ui, uint32_t key, int pressed, unsigned modifiers)
{
	(void)ui;
	(void)modifiers;
	if (pressed) {
		given_keys++;
		given_last = key;
	}
	return 1;
}

void
keiui_ui_mark_window_input(struct kl_ui *ui)
{
	(void)ui;
}

void
keiui_ui_select_end(struct kl_ui *ui)
{
	(void)ui;
}

int
kl_ui_pointer_motion(struct kl_ui *ui, double x, double y)
{
	(void)ui;
	(void)x;
	(void)y;
	return 1;
}

int
kl_ui_pointer_leave(struct kl_ui *ui)
{
	(void)ui;
	return 1;
}

int
kl_ui_pointer_button(struct kl_ui *ui, int pressed, uint64_t time_us)
{
	(void)ui;
	(void)pressed;
	(void)time_us;
	return 1;
}

int
kl_ui_axis(struct kl_ui *ui, const struct kl_window_event *event)
{
	(void)ui;
	(void)event;
	return 1;
}

int
kl_ui_touch_down(struct kl_ui *ui, int32_t id, uint64_t time_us, uint64_t arrival_us, double x, double y)
{
	(void)ui;
	(void)id;
	(void)time_us;
	(void)arrival_us;
	(void)x;
	(void)y;
	return 1;
}

int
kl_ui_touch_motion(struct kl_ui *ui, int32_t id, uint64_t time_us, uint64_t arrival_us, double x, double y)
{
	(void)ui;
	(void)id;
	(void)time_us;
	(void)arrival_us;
	(void)x;
	(void)y;
	return 1;
}

int
kl_ui_touch_up(struct kl_ui *ui, int32_t id, uint64_t time_us, uint64_t arrival_us)
{
	(void)ui;
	(void)id;
	(void)time_us;
	(void)arrival_us;
	return 1;
}

int
kl_ui_touch_cancel(struct kl_ui *ui, uint64_t arrival_us)
{
	(void)ui;
	(void)arrival_us;
	return 1;
}

int
keiui_chrome_owns(struct kl_window *owner, const struct wl_surface *surface)
{
	(void)owner;
	(void)surface;
	return 0;
}

int
kl_ui_text(struct kl_ui *ui, const struct kl_window_event *event)
{
	(void)ui;
	if (event->kind == KL_WINDOW_TEXT_COMMIT)
		(void)snprintf(given_text, sizeof(given_text), "%s", event->text);
	return 1;
}

int
kl_ui_text_wanted(const struct kl_ui *ui, struct kl_rect *caret)
{
	(void)ui;
	if (ui_focus == 0U)
		return 0;
	if (caret != NULL) {
		caret->x = 50;
		caret->y = 12;
		caret->width = 1;
		caret->height = 16;
	}
	return 1;
}

int
kl_ui_text_secret(const struct kl_ui *ui, struct kl_rect *caret)
{
	(void)ui;
	(void)caret;
	return 0;
}

const char *
keiui_ui_preedit(struct kl_ui *ui, uint32_t id, uint32_t index, int focused, struct ka_compose_range *range)
{
	(void)ui;
	(void)id;
	(void)index;
	(void)focused;
	(void)range;
	return ui_preedit;
}

int
keiui_ui_text_waiting(const struct kl_ui *ui)
{
	(void)ui;
	return 0;
}

int
keiui_ui_focused(const struct kl_ui *ui, uint32_t *id, uint32_t *index)
{
	(void)ui;
	*id = ui_focus;
	*index = 0U;
	return ui_focus != 0U;
}

const char *
keiui_ui_surrounding(const struct kl_ui *ui, size_t *cursor, size_t *anchor)
{
	(void)ui;
	*cursor = chrome.field.caret;
	*anchor = chrome.field.anchor;
	return chrome.field.text;
}

unsigned
keiui_ui_scale(const struct kl_ui *ui)
{
	(void)ui;
	return KL_SCALE_BASE;
}

void
keiui_ui_set_window(struct kl_ui *ui, struct kl_window *owner, void (*copy)(struct kl_window *, const char *, size_t),
    size_t (*paste)(struct kl_window *, char *, size_t))
{
	(void)ui;
	(void)owner;
	(void)copy;
	(void)paste;
}

void
keiui_ui_set_window_extras(struct kl_ui *ui, int (*can_paste)(const struct kl_window *), void (*inset)(const struct kl_window *, int *, int *),
    const char *(*preedit)(const struct kl_window *, const struct kl_window_event *), unsigned (*mode)(const struct kl_window *))
{
	(void)ui;
	(void)can_paste;
	(void)inset;
	(void)preedit;
	(void)mode;
}

/*
 * The window's and the title bar's stand-ins.  The window is at 200 %.
 */

void
kl_window_copy(struct kl_window *owner, const char *text, size_t length)
{
	(void)owner;
	(void)text;
	(void)length;
}

size_t
kl_window_paste(struct kl_window *owner, char *text, size_t size)
{
	(void)owner;
	(void)text;
	(void)size;
	return 0U;
}

int
kl_window_can_paste(const struct kl_window *owner)
{
	(void)owner;
	return 0;
}

void
kl_window_keyboard_inset(const struct kl_window *owner, int *right, int *bottom)
{
	(void)owner;
	*right = 0;
	*bottom = 0;
}

int
keiui_window_keymapped(const struct kl_window *owner)
{
	(void)owner;
	return keymapped;
}

double
keiui_window_pixels(const struct kl_window *owner, double units)
{
	(void)owner;
	return units * 2.0;
}

void
keiui_window_units_rect(const struct kl_window *owner, int32_t *x, int32_t *y, int32_t *width, int32_t *height)
{
	(void)owner;
	*x /= 2;
	*y /= 2;
	*width /= 2;
	*height /= 2;
}

struct kl_window_event *
keiui_window_push(struct kl_window *owner, unsigned kind)
{
	(void)owner;
	memset(&queued, 0, sizeof(queued));
	queued.kind = kind;
	queued_count++;
	return &queued;
}

uint32_t
keiui_chrome_top(const struct kl_window *owner)
{
	(void)owner;
	return KEIUI_CHROME_HEIGHT;
}

void
keiui_titlebar_text_changed(struct kl_titlebar *titlebar, uint32_t id, const char *text)
{
	(void)titlebar;
	(void)id;
	changed_count++;
	snprintf(changed_text, sizeof(changed_text), "%s", text);
}

void
keiui_titlebar_text_done(struct kl_titlebar *titlebar, uint32_t id, const char *text, unsigned how)
{
	(void)titlebar;
	(void)id;
	done_count++;
	done_how = how;
	snprintf(done_text, sizeof(done_text), "%s", text);
	done_editing = chrome.editing;
	done_wanted = window.text_wanted;
}

/*
 * The compositor's stand-ins.
 */

int
wl_display_flush(struct wl_display *display)
{
	(void)display;
	return 0;
}

struct zwp_text_input_v3 *
zwp_text_input_manager_v3_get_text_input(struct zwp_text_input_manager_v3 *manager, struct wl_seat *seat)
{
	(void)manager;
	(void)seat;
	return (struct zwp_text_input_v3 *)&fake_input;
}

int
zwp_text_input_v3_add_listener(struct zwp_text_input_v3 *input, const struct zwp_text_input_v3_listener *given, void *data)
{
	(void)input;
	(void)data;
	listener = given;
	return 0;
}

void
zwp_text_input_v3_destroy(struct zwp_text_input_v3 *input)
{
	(void)input;
}

void
zwp_text_input_v3_enable(struct zwp_text_input_v3 *input)
{
	(void)input;
	sent_enable++;
}

void
zwp_text_input_v3_disable(struct zwp_text_input_v3 *input)
{
	(void)input;
	sent_disable++;
}

void
zwp_text_input_v3_commit(struct zwp_text_input_v3 *input)
{
	(void)input;
}

void
zwp_text_input_v3_set_cursor_rectangle(struct zwp_text_input_v3 *input, int32_t x, int32_t y, int32_t width, int32_t height)
{
	(void)input;
	sent_cursor_count++;
	sent_cursor[0] = x;
	sent_cursor[1] = y;
	sent_cursor[2] = width;
	sent_cursor[3] = height;
}

void
zwp_text_input_v3_set_surrounding_text(struct zwp_text_input_v3 *input, const char *text, int32_t cursor, int32_t anchor)
{
	(void)input;
	(void)cursor;
	(void)anchor;
	snprintf(sent_surrounding, sizeof(sent_surrounding), "%s", text);
}

void
zwp_text_input_v3_set_content_type(struct zwp_text_input_v3 *input, uint32_t hint, uint32_t purpose)
{
	(void)input;
	(void)hint;
	(void)purpose;
}
