/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the calculator's window itself (calculator/window.c): its
 * events, frames, menus, clipboard and settings, and its history (the pane,
 * the card over the keys, the rows, Up and Down, the question, the titlebar's
 * button and the file), with the compositor's side stood in for and the clock
 * moved by hand.
 *
 *   calculator-window-host-test FONT FALLBACK DATA
 */

#include "userland/desktop/calculator/window.c"

#include <keiland/keiland_appearance.h>

/* The most bytes the test's clipboard holds, over the window's room. */
#define TEST_CLIP_ROOM		8192

/* The most menu entries kept. */
#define TEST_MENU_ROOM		32

/* What the stand-ins saw and answer. */
static struct {
	struct kl_window_options options;
	unsigned created;
	unsigned closed;
	unsigned presented;
	unsigned resizes;
	unsigned glass_calls;
	size_t panels;
	unsigned scale;
	int see_through;
	int glass_error;
	int present_error;
	int frame_wait;
	int menu_error;
	int popup_error;
	size_t menu_count;
	unsigned menu_sends;
	unsigned popups;
	size_t popup_count;
	int popup_x;
	int popup_y;
	unsigned states[CALC_ACTIONS];
	unsigned state_sends;
	char copied[TEST_CLIP_ROOM];
	unsigned copies;
	char clipboard[TEST_CLIP_ROOM];
	size_t clipboard_length;
	int angle;
	unsigned angle_sets;
	int shown;
	int kept;
	int pane_width;
	int scientific;
	uint32_t width;
	uint32_t height;
	int controls_error;
	size_t controls;
	uint32_t control_action;
	unsigned cursor;
} seen;

static const char *data_root;

static char window_storage;
static char own_storage;
static struct calc_app app;
static uint64_t now = 1000000U;
static int failures;

struct kl_window *
kl_app_window_create(struct kl_app *kl, const struct kl_window_options *options)
{
	(void)kl;
	seen.created++;
	seen.options = *options;
	return (struct kl_window *)&window_storage;
}

void
kl_window_close(struct kl_window *window)
{
	(void)window;
	seen.closed++;
}

int
kl_window_follow_scale(struct kl_window *window)
{
	(void)window;
	return 0;
}

unsigned
kl_window_scale(const struct kl_window *window)
{
	(void)window;
	return seen.scale;
}

int
kl_window_set_pacing(struct kl_window *window, unsigned flags, unsigned max_fps)
{
	(void)window;
	(void)flags;
	(void)max_fps;
	return 0;
}

int
kl_window_frame_wait(const struct kl_window *window, uint64_t now_us)
{
	(void)window;
	(void)now_us;
	return seen.frame_wait;
}

int
kl_window_present_resize(struct kl_window *window, uint32_t *width, uint32_t *height)
{
	(void)window;
	seen.resizes++;
	*width = seen.options.width;
	*height = seen.options.height;
	if (seen.width != 0U) {
		*width = seen.width;
		*height = seen.height;
	}

	/* At a scale other than none, the size is in that scale's pixels. */
	if (seen.scale != 0U) {
		*width = *width * seen.scale / KL_SCALE_BASE;
		*height = *height * seen.scale / KL_SCALE_BASE;
	}

	/* Succeeded: the size given. */
	return 0;
}

int
kl_window_see_through(const struct kl_window *window)
{
	(void)window;
	return seen.see_through;
}

int
kl_window_set_glass(struct kl_window *window, const struct kl_glass_panel *panels, size_t count)
{
	(void)window;
	(void)panels;
	seen.glass_calls++;
	seen.panels = count;
	return seen.glass_error;
}

int
kl_window_present_parts(struct kl_window *window, const uint32_t *pixels, size_t stride, const struct kl_rect *parts, unsigned count)
{
	(void)window;
	(void)pixels;
	(void)stride;
	(void)parts;
	(void)count;
	if (seen.present_error != 0)
		return seen.present_error;

	/* Counts the frame shown. */
	seen.presented++;
	return 0;
}

int
kl_window_set_menu(struct kl_window *window, const struct kl_menu_entry *entries, size_t count)
{
	(void)window;
	(void)entries;
	if (count != 0U) {
		seen.menu_sends++;
		seen.menu_count = count;
	}

	/* What the test has the compositor answer. */
	return seen.menu_error;
}

int
kl_window_popup_menu(struct kl_window *window, const struct kl_menu_entry *entries, size_t count, int x, int y)
{
	(void)window;
	(void)entries;
	seen.popups++;
	seen.popup_count = count;
	seen.popup_x = x;
	seen.popup_y = y;
	return seen.popup_error;
}

int
kl_window_set_action_state(struct kl_window *window, uint32_t action, unsigned state)
{
	(void)window;
	if (action < CALC_ACTIONS)
		seen.states[action] = state;

	/* Counts the telling. */
	seen.state_sends++;
	return 0;
}

void
kl_window_copy(struct kl_window *window, const char *text, size_t length)
{
	(void)window;
	if (length >= sizeof(seen.copied))
		length = sizeof(seen.copied) - 1U;

	/* Keeps what was copied. */
	memcpy(seen.copied, text, length);
	seen.copied[length] = '\0';
	seen.copies++;
}

size_t
kl_window_paste(struct kl_window *window, char *text, size_t size)
{
	size_t length;

	/* The test's clipboard, cut to the room. */
	(void)window;
	length = seen.clipboard_length;
	if (length > size)
		length = size;

	/* Copied as it is. */
	memcpy(text, seen.clipboard, length);
	return length;
}

/* The library's own passes a key on the same way; its file needs the Wayland protocols. */
int
kl_ui_window_input(struct kl_ui *ui, const struct kl_window_event *event)
{
	if (event->kind == KL_WINDOW_KEY)
		(void)kl_ui_key(ui, event->code, event->pressed, event->modifiers);

	/* The key is given to the widgets, and nothing taken. */
	return 0;
}

void
kl_window_set_title(struct kl_window *window, const char *title)
{
	(void)window;
	(void)title;
}

int
kl_window_set_controls(struct kl_window *window, const struct kl_control_entry *entries, size_t count)
{
	(void)window;
	if (count != 0U) {
		seen.controls = count;
		seen.control_action = entries[count - 1U].action;
	}

	/* What the test has the compositor answer. */
	return seen.controls_error;
}

int
kl_window_set_cursor(struct kl_window *window, unsigned cursor)
{
	(void)window;
	seen.cursor = cursor;
	return 0;
}

int
kl_app_storage_directory(const struct kl_app *kl, char *buffer, size_t size)
{
	(void)kl;
	(void)snprintf(buffer, size, "%s/.local/share/keiland/calculator", data_root);
	return 0;
}

struct kl_settings *
kl_settings_open(struct wl_display *display, const char *application)
{
	(void)display;
	(void)application;
	return (struct kl_settings *)&own_storage;
}

void
kl_settings_close(struct kl_settings *settings)
{
	(void)settings;
}

int
kl_settings_reset(struct kl_settings *settings, const char *key, uint32_t *request)
{
	int order;

	/* The test keeps one store of settings. */
	(void)settings;
	(void)request;

	/* Only the pane's width is forgotten. */
	order = strcmp(key, "calculator.pane.history");
	if (order == 0)
		seen.pane_width = 0;

	/* Succeeded. */
	return 0;
}

int
kl_settings_get_int(const struct kl_settings *settings, const char *key, int fallback)
{
	int order;

	/* The test keeps one store of settings. */
	(void)settings;

	/* The angle's unit. */
	order = strcmp(key, "calculator.angle");
	if (order == 0)
		return seen.angle;

	/* Whether the history shows. */
	order = strcmp(key, "calculator.history-shown");
	if (order == 0)
		return seen.shown;

	/* Whether it is kept. */
	order = strcmp(key, "calculator.history-kept");
	if (order == 0)
		return seen.kept;

	/* The pane's width. */
	order = strcmp(key, "calculator.pane.history");
	if (order == 0)
		return seen.pane_width;

	/* The mode. */
	order = strcmp(key, "calculator.scientific");
	if (order == 0)
		return seen.scientific;

	/* Succeeded: another key has what the caller offers. */
	return fallback;
}

int
kl_settings_set_int(struct kl_settings *settings, const char *key, int value, uint32_t *request)
{
	int order;

	/* The test keeps one store of settings. */
	(void)settings;
	(void)request;

	/* The angle's unit, whose writes are counted. */
	order = strcmp(key, "calculator.angle");
	if (order == 0) {
		seen.angle = value;
		seen.angle_sets++;
	}

	/* Whether the history shows. */
	order = strcmp(key, "calculator.history-shown");
	if (order == 0)
		seen.shown = value;

	/* Whether it is kept. */
	order = strcmp(key, "calculator.history-kept");
	if (order == 0)
		seen.kept = value;

	/* The pane's width. */
	order = strcmp(key, "calculator.pane.history");
	if (order == 0)
		seen.pane_width = value;

	/* The mode. */
	order = strcmp(key, "calculator.scientific");
	if (order == 0)
		seen.scientific = value;

	/* Succeeded. */
	return 0;
}

uint64_t
kl_clock_us(void)
{
	return now;
}

unsigned
kl_appearance_get(const struct kl_appearance *appearance)
{
	(void)appearance;
	return KL_APPEARANCE_LIGHT;
}

/* Records a check that did not hold. */
static void
check(int ok, const char *what)
{
	if (ok)
		return;

	/* Says which failed, and counts it. */
	printf("FAIL: %s\n", what);
	failures++;
}

/* Gives the window one input and lets the loop draw, as the program does. */
static void
send(struct kl_window_event *event)
{
	event->time_us = now;
	event->arrival_us = now;
	calc_window_event(&app, event);
	calc_window_draw(&app);
}

/* Moves the clock and draws. */
static void
pass_ms(unsigned ms)
{
	now += (uint64_t)ms * 1000U;
	calc_window_draw(&app);
}

/* Draws until the window waits for ever, moving the clock as told. */
static void
settle(void)
{
	int wait;
	int i;

	/* Draws until the window waits for nothing. */
	for (i = 0; i < 2000; i++) {
		calc_window_draw(&app);
		wait = calc_window_wait(&app);
		if (wait < 0)
			return;

		/* The clock moves on by the wait, or by a moment. */
		now += (uint64_t)(wait > 0 ? wait : 1) * 1000U;
	}

	/* It did not come to rest. */
	check(0, "the window never settles");
}

/* The place, in pixels, of a key's middle. */
static void
key_place(enum calc_key key, double *x, double *y)
{
	const struct calc_layout *layout;
	unsigned scale;
	int i;

	/* The layout of the window, at its scale. */
	layout = &app.window->view.layout;
	scale = app.window->scale;
	for (i = 0; i < layout->key_count; i++) {
		if (layout->keys[i].key != key)
			continue;

		/* The key's middle, in pixels. */
		*x = (layout->keys[i].rect.x + layout->keys[i].rect.width / 2.0) * scale / KL_SCALE_BASE;
		*y = (layout->keys[i].rect.y + layout->keys[i].rect.height / 2.0) * scale / KL_SCALE_BASE;
		return;
	}

	/* The layout has no such key. */
	*x = 0.0;
	*y = 0.0;
	check(0, "a key is missing from the layout");
}

/* A finger's event of a kind at a place in pixels. */
static void
touch_at(unsigned kind, int32_t id, double x, double y)
{
	struct kl_window_event event;

	/* One touch event. */
	memset(&event, 0, sizeof(event));
	event.kind = kind;
	event.id = id;
	event.x = x;
	event.y = y;
	send(&event);
}

/* A finger's event of a kind on a key. */
static void
touch_key(unsigned kind, int32_t id, enum calc_key key)
{
	double x;
	double y;

	/* At the key's middle. */
	key_place(key, &x, &y);
	touch_at(kind, id, x, y);
}

/* One finger taps a key. */
static void
tap(enum calc_key key)
{
	touch_key(KL_WINDOW_TOUCH_DOWN, 1, key);
	now += 50000U;
	touch_key(KL_WINDOW_TOUCH_UP, 1, key);
	now += 500000U;
}

/* A mouse's button at a place in pixels. */
static void
button_at(uint32_t code, int pressed, double x, double y)
{
	struct kl_window_event event;

	/* A button at a place. */
	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_BUTTON;
	event.code = code;
	event.pressed = pressed;
	event.x = x;
	event.y = y;
	send(&event);
}

/* The mouse moves to a place in pixels. */
static void
motion_at(double x, double y)
{
	struct kl_window_event event;

	/* The pointer's move. */
	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_MOTION;
	event.x = x;
	event.y = y;
	send(&event);
}

/* A key pressed and released, with modifiers and the text it types. */
static void
key(uint32_t code, unsigned modifiers, const char *text)
{
	struct kl_window_event event;

	/* A key pressed. */
	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_KEY;
	event.code = code;
	event.modifiers = modifiers;
	event.pressed = 1;
	(void)snprintf(event.text, sizeof(event.text), "%s", text);
	send(&event);
	event.pressed = 0;
	send(&event);
}

/* Types a string one character at a time. */
static void
type_text(const char *text)
{
	char one[2];
	size_t i;

	/* One key for each character. */
	one[1] = '\0';
	for (i = 0U; text[i] != '\0'; i++) {
		one[0] = text[i];
		key(0U, 0U, one);
	}
}

/* An action of the System Menu. */
static void
action(uint32_t code)
{
	struct kl_window_event event;

	/* A menu's action. */
	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_ACTION;
	event.code = code;
	send(&event);
}

/* The focus goes or comes. */
static void
focus(int has)
{
	struct kl_window_event event;

	/* The keyboard's focus. */
	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_FOCUS;
	event.pressed = has;
	send(&event);
}

/* The expression as Copy Expression gives it, or "" when there is none. */
static const char *
expression(void)
{
	if (app.window->engine.expression.count == 0)
		return "";

	/* The expression as Copy Expression gives it. */
	action(CALC_ACTION_COPY_EXPRESSION);
	return seen.copied;
}

/* Checks the expression. */
static void
expect(const char *text, const char *what)
{
	const char *got;
	int order;

	/* The expression now. */
	got = expression();
	order = strcmp(got, text);
	if (order != 0) {
		printf("FAIL: %s: the expression is \"%s\", not \"%s\"\n", what, got, text);
		failures++;
	}
}

/* Puts a text in the clipboard. */
static void
clipboard(const char *text)
{
	seen.clipboard_length = strlen(text);
	memcpy(seen.clipboard, text, seen.clipboard_length);
}

/* The words shown over the display, or "". */
static const char *
message(void)
{
	if (app.window->view.message == NULL)
		return "";

	/* Succeeded: the message shown. */
	return app.window->view.message;
}

/* Opens the window at a scale. */
static void
open_window(unsigned scale)
{
	memset(seen.states, 0, sizeof(seen.states));
	seen.scale = scale;
	check(calc_window_open(&app) == 0, "the window opens");
	focus(1);
	settle();
}

/* Closes it. */
static void
close_window(void)
{
	unsigned closed;

	/* The kl_window is closed once. */
	closed = seen.closed;
	calc_window_close(&app);
	check(seen.closed == closed + 1U, "closing closes the kl_window");
	check(app.window == NULL, "closing forgets the window");
}

/* The window's options, menus and first states. */
static void
test_open(void)
{
	open_window(KL_SCALE_BASE);
	check(strcmp(seen.options.application, "calculator") == 0, "application id");
	check(strcmp(seen.options.title, "Calculator") == 0, "title");
	check(seen.options.width == 360U && seen.options.height == 540U, "size 360x540");
	check(seen.menu_count == 22U, "the menus are sent");
	check(seen.controls == 3U && seen.control_action == CALC_ACTION_HISTORY, "the titlebar's buttons");
	check(seen.states[CALC_ACTION_BASIC] == KL_ACTION_CHECKED, "Basic checked at first");
	check(seen.states[CALC_ACTION_SCIENTIFIC] == 0U, "Scientific unchecked at first");
	check(seen.states[CALC_ACTION_HISTORY] == 0U, "history hidden at first");
	check(seen.states[CALC_ACTION_KEEP_HISTORY] == KL_ACTION_CHECKED, "history kept at first");
	check(seen.states[CALC_ACTION_UNDO] == KL_ACTION_DISABLED, "undo disabled at first");
	check(seen.states[CALC_ACTION_REDO] == KL_ACTION_DISABLED, "redo disabled at first");
	check(seen.states[CALC_ACTION_COPY] == KL_ACTION_DISABLED, "copy disabled at first");
	check(seen.states[CALC_ACTION_CLEAR] == KL_ACTION_DISABLED, "clear disabled at first");
	check(seen.states[CALC_ACTION_DEGREES] == KL_ACTION_CHECKED, "degrees checked at first");
	check(seen.states[CALC_ACTION_RADIANS] == 0U, "radians unchecked at first");
	check(seen.presented > 0U, "a frame is shown");
}

/* Fingers, the mouse, cancel and the keyboard leaving. */
static void
test_contacts(void)
{
	double x;
	double y;
	double other_x;
	double other_y;

	/* Two fingers on 7 and 8 at once. */
	touch_key(KL_WINDOW_TOUCH_DOWN, 1, CALC_KEY_7);
	touch_key(KL_WINDOW_TOUCH_DOWN, 2, CALC_KEY_8);
	touch_key(KL_WINDOW_TOUCH_UP, 1, CALC_KEY_7);
	touch_key(KL_WINDOW_TOUCH_UP, 2, CALC_KEY_8);
	expect("78", "two fingers");
	check(seen.states[CALC_ACTION_CLEAR] == 0U, "clear enabled with an expression");
	check(seen.states[CALC_ACTION_UNDO] == 0U, "undo enabled after entry");
	tap(CALC_KEY_CLEAR);
	expect("", "clear key");

	/* The mouse: a press and release on a key, and one dragged off. */
	key_place(CALC_KEY_5, &x, &y);
	button_at(KL_BUTTON_LEFT, 1, x, y);
	button_at(KL_BUTTON_LEFT, 0, x, y);
	expect("5", "mouse click");
	key_place(CALC_KEY_6, &other_x, &other_y);
	button_at(KL_BUTTON_LEFT, 1, x, y);
	motion_at(other_x, other_y);
	button_at(KL_BUTTON_LEFT, 0, other_x, other_y);
	expect("5", "mouse dragged off its key");

	/* A cancelled touch and a lost keyboard enter nothing. */
	touch_key(KL_WINDOW_TOUCH_DOWN, 1, CALC_KEY_1);
	touch_key(KL_WINDOW_TOUCH_CANCEL, 1, CALC_KEY_1);
	touch_key(KL_WINDOW_TOUCH_UP, 1, CALC_KEY_1);
	expect("5", "cancelled touch");
	touch_key(KL_WINDOW_TOUCH_DOWN, 1, CALC_KEY_2);
	focus(0);
	touch_key(KL_WINDOW_TOUCH_UP, 1, CALC_KEY_2);
	focus(1);
	expect("5", "keyboard lost with a finger down");
	action(CALC_ACTION_CLEAR);
}

/* Typing, "=", and the two copies. */
static void
test_keys_and_copy(void)
{
	seen.copies = 0U;
	action(CALC_ACTION_COPY);
	check(seen.copies == 0U, "nothing to copy when empty");
	check(strcmp(message(), "Nothing to copy") == 0, "nothing to copy message");

	/* The answer so far is copied. */
	type_text("12+3");
	action(CALC_ACTION_COPY);
	check(strcmp(seen.copied, "15") == 0, "copy of the answer so far");
	key(KL_KEY_ENTER, 0U, "\r");
	key(46U, KL_MOD_CTRL, "\003");
	check(strcmp(seen.copied, "15") == 0, "Ctrl+C after Enter");
	key(46U, KL_MOD_CTRL | KL_MOD_SHIFT, "\003");
	check(strcmp(seen.copied, "12 + 3 = 15") == 0, "Ctrl+Shift+C after Enter");

	/* Ctrl+Z and Ctrl+Shift+Z take the last entry back and put it back. */
	key(44U, KL_MOD_CTRL, "\032");
	expect("12 + ", "Ctrl+Z");
	check(seen.states[CALC_ACTION_REDO] == 0U, "redo enabled after undo");
	key(44U, KL_MOD_CTRL | KL_MOD_SHIFT, "\032");
	expect("12 + 3", "Ctrl+Shift+Z");

	/* Editing keys. */
	key(KL_KEY_ESC, 0U, "\033");
	expect("", "Escape clears");
	type_text("4567");
	key(KL_KEY_BACKSPACE, 0U, "\b");
	expect("456", "Backspace");
	key(KL_KEY_HOME, 0U, "");
	key(KL_KEY_DELETE, 0U, "\177");
	expect("56", "Home and Delete");
	key(KL_KEY_END, 0U, "");
	key(KL_KEY_LEFT, 0U, "");
	type_text("1");
	expect("516", "End, Left and a digit");
	key(KL_KEY_ESC, 0U, "\033");

	/* Numpad Enter, and a held Enter that does not repeat. */
	type_text("2*3");
	key(KL_KEY_KPENTER, 0U, "\r");
	check(app.window->engine.answered != 0, "numpad Enter is \"=\"");
	key(KL_KEY_ESC, 0U, "\033");
}

/* Paste: good, bad, empty and too long. */
static void
test_paste(void)
{
	static char big[5000];

	/* A sum pasted with the keys. */
	clipboard("7*6");
	key(47U, KL_MOD_CTRL, "\026");
	expect("7 \303\227 6", "Ctrl+V of 7*6");
	action(CALC_ACTION_CLEAR);

	/* A text that is no calculation. */
	settle();
	clipboard("abc");
	action(CALC_ACTION_PASTE);
	check(strcmp(message(), "Not a calculation") == 0, "not a calculation message");
	expect("", "bad paste changes nothing");

	/* An empty clipboard. */
	settle();
	clipboard("");
	action(CALC_ACTION_PASTE);
	check(strcmp(message(), "Nothing to paste") == 0, "empty paste message");

	/* A text too long to be one. */
	settle();
	memset(big, '1', sizeof(big));
	memcpy(seen.clipboard, big, sizeof(big));
	seen.clipboard_length = sizeof(big);
	action(CALC_ACTION_PASTE);
	check(strcmp(message(), "Nothing to paste") == 0, "too long a paste is not read");
	expect("", "too long a paste changes nothing");

	/* The message goes by itself, and the window then waits for ever. */
	check(calc_window_wait(&app) >= 0, "the message is waited for");
	pass_ms(2100U);
	check(strcmp(message(), "") == 0, "the message goes");
	settle();
	check(calc_window_wait(&app) == -1, "no wake without anything to do");
}

/* Tab, the arrows, Enter, Space and the two meanings of Escape. */
static void
test_focus(void)
{
	/* Tab puts the focus on the first key (C), Down to 7, Right to 8. */
	key(KL_KEY_TAB, 0U, "\t");
	check(app.window->view.keypad.focus == CALC_KEY_CLEAR, "Tab focuses the first key");
	key(KL_KEY_DOWN, 0U, "");
	check(app.window->view.keypad.focus == CALC_KEY_7, "Down moves to 7");
	key(KL_KEY_ENTER, 0U, "\r");
	expect("7", "Enter presses the focused key");
	key(KL_KEY_RIGHT, 0U, "");
	key(KL_KEY_SPACE, 0U, " ");
	expect("78", "Space presses the focused key");
	key(KL_KEY_LEFT, 0U, "");
	key(KL_KEY_UP, 0U, "");
	check(app.window->view.keypad.focus == CALC_KEY_CLEAR, "Left and Up move back");

	/* Escape with the focus only takes it away. */
	key(KL_KEY_ESC, 0U, "\033");
	check(app.window->view.keypad.focus == CALC_KEY_NONE, "Escape takes the focus");
	expect("78", "Escape with the focus keeps the expression");
	key(KL_KEY_ESC, 0U, "\033");
	expect("", "Escape without the focus clears");

	/* A character typed takes the focus away and is entered; Shift+Tab takes it away. */
	key(KL_KEY_TAB, 0U, "\t");
	type_text("9");
	check(app.window->view.keypad.focus == CALC_KEY_NONE, "typing takes the focus");
	expect("9", "and enters the character");
	key(KL_KEY_TAB, 0U, "\t");
	key(KL_KEY_TAB, KL_MOD_SHIFT, "\t");
	check(app.window->view.keypad.focus == CALC_KEY_NONE, "Shift+Tab takes the focus");
	action(CALC_ACTION_CLEAR);
}

/* A held Backspace repeats. */
static void
test_held_delete(void)
{
	int count;
	int i;

	/* A Backspace held over nine digits. */
	type_text("123456789");
	settle();
	touch_key(KL_WINDOW_TOUCH_DOWN, 1, CALC_KEY_DELETE);
	check(calc_window_wait(&app) <= 400, "the repeat is waited for");
	pass_ms(399U);
	check(app.window->engine.expression.count == 9, "no repeat before 400 ms");
	pass_ms(1U);
	count = app.window->engine.expression.count;
	check(count == 8, "a first repeat at 400 ms");
	for (i = 0; i < 3; i++)
		pass_ms(60U);

	/* Two more repeats. */
	check(app.window->engine.expression.count == 5, "a repeat every 60 ms");
	touch_key(KL_WINDOW_TOUCH_UP, 1, CALC_KEY_DELETE);
	check(app.window->engine.expression.count == 5, "the release after repeats enters nothing");
	settle();
	check(calc_window_wait(&app) == -1, "no wake after the release");
	action(CALC_ACTION_CLEAR);
}

/* The context menu: a long press on the upper card, and the right button. */
static void
test_context(void)
{
	const struct kl_rect *card;
	double x;
	double expression_y;
	double answer_y;
	double key_x;
	double key_y;

	/* An expression with its answer, to press on. */
	type_text("8+1");
	settle();
	card = &app.window->view.layout.display;
	x = card->x + card->width / 2;
	expression_y = card->y + card->height - 74;
	answer_y = card->y + card->height - 30;

	/* A finger held on the expression. */
	seen.popups = 0U;
	touch_at(KL_WINDOW_TOUCH_DOWN, 3, x, expression_y);
	check(calc_window_wait(&app) <= 600, "the long press is waited for");
	pass_ms(600U);
	pass_ms(20U);
	check(seen.popups == 1U && seen.popup_count == 3U, "long press on the expression");
	check(seen.popup_x == (int)x && seen.popup_y == (int)expression_y, "the menu is at the finger");
	touch_at(KL_WINDOW_TOUCH_UP, 3, x, expression_y);
	settle();
	check(seen.popups == 1U, "the lift opens no second menu");

	/* A finger held on the answer. */
	touch_at(KL_WINDOW_TOUCH_DOWN, 3, x, answer_y);
	pass_ms(600U);
	pass_ms(20U);
	check(seen.popups == 2U, "long press on the answer");
	touch_at(KL_WINDOW_TOUCH_UP, 3, x, answer_y);
	settle();

	/* The right button on the card opens it; on the keys it does not. */
	button_at(KL_BUTTON_RIGHT, 1, x, expression_y);
	button_at(KL_BUTTON_RIGHT, 0, x, expression_y);
	check(seen.popups == 3U, "right button on the display");
	key_place(CALC_KEY_5, &key_x, &key_y);
	button_at(KL_BUTTON_RIGHT, 1, key_x, key_y);
	button_at(KL_BUTTON_RIGHT, 0, key_x, key_y);
	check(seen.popups == 3U, "no menu on the keys");

	/* A compositor without menus is no error. */
	seen.popup_error = ENOTSUP;
	button_at(KL_BUTTON_RIGHT, 1, x, expression_y);
	seen.popup_error = 0;
	expect("8 + 1", "the context menu changes nothing");
	action(CALC_ACTION_CLEAR);
}

/* The angle's unit, its settings, the language and the theme. */
static void
test_unit_and_words(void)
{
	unsigned presented;
	unsigned sends;

	/* Radians by the menu. */
	action(CALC_ACTION_RADIANS);
	check(app.window->engine.unit == NUMBER_RADIANS, "radians");
	check(seen.angle == 1 && seen.angle_sets == 1U, "radians are saved");
	check(seen.states[CALC_ACTION_RADIANS] == KL_ACTION_CHECKED, "radians checked");
	check(seen.states[CALC_ACTION_DEGREES] == 0U, "degrees unchecked");
	close_window();

	/* They come back at the next start. */
	open_window(KL_SCALE_BASE);
	check(app.window->engine.unit == NUMBER_RADIANS, "radians kept at the next start");
	check(seen.states[CALC_ACTION_RADIANS] == KL_ACTION_CHECKED, "radians checked again");
	action(CALC_ACTION_DEGREES);
	check(seen.angle == 0, "degrees are saved");

	/* A new language sends the menus and draws again; a new theme draws again. */
	settle();
	sends = seen.menu_sends;
	presented = seen.presented;
	calc_window_mark(&app, 1);
	calc_window_draw(&app);
	check(seen.menu_sends == sends + 1U, "the menus again in the new language");
	check(seen.presented == presented + 1U, "drawn again in the new language");
	settle();
	presented = seen.presented;
	calc_window_mark(&app, 0);
	calc_window_draw(&app);
	check(seen.presented == presented + 1U, "drawn again in the new theme");
}

/* Frames the compositor cannot take yet, or has resized. */
static void
test_present(void)
{
	unsigned presented;
	unsigned resizes;

	/* A frame that cannot be shown yet. */
	settle();
	seen.present_error = EBUSY;
	presented = seen.presented;
	type_text("1");
	check(seen.presented == presented, "a busy frame is not shown");
	check(calc_window_wait(&app) == 10, "a busy frame is tried again soon");
	seen.present_error = 0;
	pass_ms(10U);
	check(seen.presented == presented + 1U, "and shown when it can be");

	/* A new size is taken first. */
	settle();
	seen.present_error = EAGAIN;
	type_text("2");
	check(calc_window_wait(&app) == 0, "a resized presenter is taken at once");
	seen.present_error = 0;
	resizes = seen.resizes;
	calc_window_draw(&app);
	check(seen.resizes == resizes + 1U, "the new size is taken");

	/* A frame the pace holds back is not drawn, and a message's end does not spin meanwhile. */
	settle();
	action(CALC_ACTION_PASTE);
	seen.clipboard_length = 0U;
	action(CALC_ACTION_PASTE);
	seen.frame_wait = -1;
	now += 3000000U;
	calc_window_draw(&app);
	check(calc_window_wait(&app) == -1, "no spin while the frame waits");
	seen.frame_wait = 0;
	settle();
	action(CALC_ACTION_CLEAR);
}

/* A new size and scale, and the glass refused. */
static void
test_scale_and_glass(void)
{
	struct kl_window_event event;
	unsigned presented;
	unsigned calls;

	/* A window at 150 percent. */
	close_window();
	open_window(144U);
	check(app.window->width == 540U && app.window->height == 810U, "pixels at 150 percent");
	tap(CALC_KEY_4);
	expect("4", "a key pressed at 150 percent");
	action(CALC_ACTION_CLEAR);

	/* Then the scale goes back. */
	memset(&event, 0, sizeof(event));
	seen.scale = KL_SCALE_BASE;
	event.kind = KL_WINDOW_SCALE;
	send(&event);
	check(app.window->width == 360U, "the scale changes");
	close_window();

	/* Glass the compositor takes, then refuses. */
	seen.see_through = 1;
	open_window(KL_SCALE_BASE);
	check(seen.glass_calls > 0U && seen.panels == 2U, "two glass panels");
	close_window();
	seen.glass_error = ENOTSUP;
	calls = seen.glass_calls;
	open_window(KL_SCALE_BASE);
	check(seen.glass_calls == calls + 1U, "a refused glass is asked once");
	check(app.window->style.glass == 0, "and the window is opaque");
	presented = seen.presented;
	type_text("1");
	check(seen.presented > presented, "still drawn");
	check(seen.glass_calls == calls + 1U, "not asked again");
	seen.glass_error = 0;
	seen.see_through = 0;
}

/* The window asked to close, and a menu the compositor lacks. */
static void
test_close(void)
{
	struct kl_window_event event;

	/* Not asked to close yet. */
	check(!calc_window_ended(&app), "not ended");
	key(16U, KL_MOD_CTRL, "\021");
	check(calc_window_ended(&app), "Ctrl+Q ends");
	close_window();

	/* A compositor without the System Menu. */
	seen.menu_error = ENOTSUP;
	open_window(KL_SCALE_BASE);
	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_CLOSE;
	send(&event);
	check(calc_window_ended(&app), "closing ends");
	check(calc_window_wait(&app) == -1 || calc_window_ended(&app), "ended");
	close_window();
	seen.menu_error = 0;
}

/* The history's file as written: how many calculations, or -1 without a file. */
static int
file_entries(void)
{
	char path[1024];
	char line[9000];
	FILE *file;
	const char *read;
	int count;

	/* The history's file under the test's home. */
	(void)snprintf(path, sizeof(path), "%s/.local/share/keiland/calculator/history", data_root);
	file = fopen(path, "r");
	if (file == NULL)
		return -1;

	/* The file's first line is not a calculation. */
	count = -1;
	read = fgets(line, sizeof(line), file);
	while (read != NULL) {
		count++;
		read = fgets(line, sizeof(line), file);
	}

	/* The file is done with. */
	(void)fclose(file);
	return count;
}

/* The place, in pixels, of a row of the history in the card (all made today). */
static void
row_place(int row, double *x, double *y)
{
	const struct kl_rect *card;

	/* A row's middle, under the card's title and the day. */
	card = &app.window->view.layout.history;
	*x = card->x + card->width / 2;
	*y = card->y + 44 + 28 + 52 * row + 26;
}

/* Clicks a place with the left button. */
static void
click_at(double x, double y)
{
	motion_at(x, y);
	button_at(KL_BUTTON_LEFT, 1, x, y);
	now += 30000U;
	button_at(KL_BUTTON_LEFT, 0, x, y);
}

/* Clicks a row of the history, long after any other click. */
static void
click_row(int row)
{
	double x;
	double y;

	/* Long after any other click. */
	now += 1000000U;
	row_place(row, &x, &y);
	click_at(x, y);
}

/* A new size of the window. */
static void
resize_to(uint32_t width, uint32_t height)
{
	struct kl_window_event event;

	/* The size that the next configure gives. */
	seen.width = width;
	seen.height = height;
	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_RESIZE;
	send(&event);
	settle();
}

/* The pane, the calculations kept, the rows pressed and saved. */
/* A finger the pane's edge takes from a key. */
static void
pane_takes_key(void)
{
	const struct kl_rect *rect;
	double x;
	double y;
	int width;

	/* A finger on the edge of a key by the gap, then moved sideways, drags the pane and enters nothing. */
	action(CALC_ACTION_CLEAR);
	rect = &app.window->view.layout.keys[7].rect;
	x = rect->x + rect->width - 1;
	y = rect->y + rect->height / 2;
	width = app.window->view.layout.history.width;
	touch_at(KL_WINDOW_TOUCH_DOWN, 1, x, y);
	check(app.window->view.keypad.contacts[0].used == 1, "the key is held");
	touch_at(KL_WINDOW_TOUCH_MOTION, 1, x - 30, y);
	check(app.window->view.keypad.contacts[0].used == 0, "the pane lets the key go");
	settle();
	check(app.window->view.layout.history.width > width, "and the pane follows the finger");
	touch_at(KL_WINDOW_TOUCH_MOTION, 1, x, y);
	touch_at(KL_WINDOW_TOUCH_UP, 1, x, y);
	settle();
	check(app.window->view.layout.history.width == width, "the pane back at its width");
	expect("", "a dragged key enters nothing");
}

static void
test_history_pane(void)
{
	static char history_root[1100];
	struct calc_history *history;
	double x;
	double y;
	double seven_x;
	double seven_y;

	/* A folder of its own, without the calculations made before. */
	(void)snprintf(history_root, sizeof(history_root), "%s/history-tests", data_root);
	check(mkdir(history_root, 0700) == 0, "a folder for the history");
	data_root = history_root;
	seen.shown = 0;
	seen.kept = 1;
	open_window(KL_SCALE_BASE);
	history = &app.window->history;
	check(history->count == 0, "no history at first");

	/* Ctrl+H shows it over the keys of the narrow window, and remembers. */
	key_place(CALC_KEY_7, &seven_x, &seven_y);
	key(35U, KL_MOD_CTRL, "\010");
	check(seen.shown == 1 && app.window->view.layout.key_count == 0, "over the keys");
	check(seen.states[CALC_ACTION_HISTORY] == KL_ACTION_CHECKED, "history checked");
	touch_at(KL_WINDOW_TOUCH_DOWN, 1, seven_x, seven_y);
	touch_at(KL_WINDOW_TOUCH_UP, 1, seven_x, seven_y);
	expect("", "no key under the history");
	key(KL_KEY_ESC, 0U, "\033");
	check(seen.shown == 0 && app.window->view.layout.key_count == 20, "Esc closes it");

	/* A calculation goes into the history, and into the file a second later. */
	type_text("2+3=");
	check(history->count == 1, "a calculation kept");
	check(file_entries() == -1, "not written at once");
	check(calc_window_wait(&app) <= 1000, "the save is waited for");
	pass_ms(1001U);
	check(file_entries() == 1, "written after a second");
	settle();
	check(calc_window_wait(&app) == -1, "no wake with nothing to do");
	type_text("4*5");
	key(KL_KEY_ENTER, 0U, "\r");
	check(history->count == 2, "Enter keeps one");

	/* The pane in a wide window. */
	resize_to(720U, 540U);
	action(CALC_ACTION_HISTORY);
	check(app.window->view.layout.history.width == 260 && app.window->view.layout.key_count == 20, "a pane of 260");
	pane_takes_key();

	/* A press puts the answer in; a second at once takes the whole calculation back. */
	action(CALC_ACTION_CLEAR);
	type_text("1+");
	click_row(1);
	expect("1 + 5", "a row's answer inserted");
	row_place(1, &x, &y);
	now += 100000U;
	click_at(x, y);
	expect("2 + 3", "a second press recalls");
	action(CALC_ACTION_UNDO);
	expect("1 + ", "undo goes back to before the first press");

	/* Up and Down. */
	action(CALC_ACTION_CLEAR);
	type_text("9");
	key(KL_KEY_UP, 0U, "");
	expect("4 \303\227 5", "Up shows the newest");
	key(KL_KEY_UP, 0U, "");
	expect("2 + 3", "Up again the older");
	key(KL_KEY_UP, 0U, "");
	expect("2 + 3", "no older one");
	key(KL_KEY_DOWN, 0U, "");
	expect("4 \303\227 5", "Down the newer");
	key(KL_KEY_DOWN, 0U, "");
	expect("9", "Down past the newest: what was typed");
	key(KL_KEY_DOWN, 0U, "");
	expect("9", "Down with no place");
	key(KL_KEY_UP, 0U, "");
	type_text("1");
	key(KL_KEY_UP, 0U, "");
	expect("4 \303\227 5", "an edit forgets the place");
	key(KL_KEY_DOWN, 0U, "");
	expect("4 \303\227 51", "and what was typed is the edited one");
	action(CALC_ACTION_CLEAR);
}

/* The rows' context menu, the question, and keeping or not. */
static void
test_history_menu(void)
{
	struct calc_history *history;
	const struct kl_rect *card;
	double x;
	double y;

	/* The window's history. */
	history = &app.window->history;

	/* The right button on the second row, and a finger held on it. */
	row_place(1, &x, &y);
	seen.popups = 0U;
	button_at(KL_BUTTON_RIGHT, 1, x, y);
	button_at(KL_BUTTON_RIGHT, 0, x, y);
	check(seen.popups == 1U && seen.popup_count == 5U, "right button on a row");
	touch_at(KL_WINDOW_TOUCH_DOWN, 3, x, y);
	pass_ms(600U);
	pass_ms(20U);
	check(seen.popups == 2U && seen.popup_count == 5U, "long press on a row");
	touch_at(KL_WINDOW_TOUCH_UP, 3, x, y);
	settle();
	expect("", "a long press inserts nothing");
	action(CALC_ACTION_ROW_COPY);
	check(strcmp(seen.copied, "5") == 0, "a row's answer copied");
	action(CALC_ACTION_ROW_COPY_EXPRESSION);
	check(strcmp(seen.copied, "2 + 3 = 5") == 0, "a row's calculation copied");
	action(CALC_ACTION_ROW_INSERT);
	expect("5", "a row inserted from its menu");
	action(CALC_ACTION_CLEAR);
	action(CALC_ACTION_ROW_DELETE);
	check(history->count == 1, "a row deleted");
	pass_ms(1001U);
	check(file_entries() == 1, "the deletion written");
	settle();

	/* The question: the keys do not reach the calculator, Esc keeps. */
	action(CALC_ACTION_CLEAR_HISTORY);
	check(app.window->view.confirming != 0, "asked");
	settle();
	type_text("7");
	tap(CALC_KEY_8);
	expect("", "nothing entered under the question");
	key(KL_KEY_ESC, 0U, "\033");
	check(app.window->view.confirming == 0 && history->count == 1, "Esc keeps the history");

	/* Enter takes the main button: all removed and written at once. */
	action(CALC_ACTION_CLEAR_HISTORY);
	settle();
	key(KL_KEY_ENTER, 0U, "\r");
	check(history->count == 0, "cleared");
	check(file_entries() == 0, "written at once");
	check(seen.states[CALC_ACTION_CLEAR_HISTORY] == KL_ACTION_DISABLED, "nothing to clear");
	action(CALC_ACTION_CLEAR_HISTORY);
	check(app.window->view.confirming == 0, "no question with nothing");

	/* Not kept: the file is emptied and nothing is written; kept again: written from memory. */
	action(CALC_ACTION_CLEAR);
	type_text("6+1=");
	pass_ms(1001U);
	check(file_entries() == 1, "kept before");
	action(CALC_ACTION_KEEP_HISTORY);
	check(seen.kept == 0 && file_entries() == 0, "not kept: the file emptied");
	action(CALC_ACTION_CLEAR);
	type_text("8+1=");
	settle();
	check(history->count == 2 && file_entries() == 0, "not kept: held, not written");
	action(CALC_ACTION_KEEP_HISTORY);
	check(seen.kept == 1, "kept again");
	pass_ms(1001U);
	check(file_entries() == 2, "written from memory");
	settle();

	/* The pane's edge dragged: the new width is kept. */
	card = &app.window->view.layout.history;
	x = card->x - 5;
	y = card->y + card->height / 2;
	motion_at(x, y);
	check(seen.cursor == KL_CURSOR_RESIZE_WIDTH, "the edge's pointer");
	button_at(KL_BUTTON_LEFT, 1, x, y);
	now += 100000U;
	motion_at(x - 40, y);
	now += 100000U;
	button_at(KL_BUTTON_LEFT, 0, x - 40, y);
	settle();
	check(app.window->view.layout.history.width == 300, "the pane widened");
	check(seen.pane_width == 300, "its width kept");
	close_window();

	/* The window opens again with the pane, its width and the calculations. */
	open_window(KL_SCALE_BASE);
	history = &app.window->history;
	check(app.window->view.layout.history.width == 300 && history->count == 2, "read at the next start");
	action(CALC_ACTION_CLEAR);
	type_text("5+5=");
	check(file_entries() == 2, "a save waits");
	close_window();
	check(file_entries() == 3, "written at closing");

	/* A narrow window's close button, and a titlebar the compositor lacks. */
	seen.controls_error = ENOTSUP;
	seen.width = 360U;
	seen.height = 540U;
	open_window(KL_SCALE_BASE);
	card = &app.window->view.layout.history;
	x = card->x + card->width - 12 - app.window->style.theme->control_height / 2;
	now += 1000000U;
	click_at(x, card->y + 22);
	check(seen.shown == 0 && app.window->view.layout.key_count == 20, "the close button");
	close_window();
	seen.controls_error = 0;
	seen.width = 0U;
	seen.height = 0U;
}

/* The Scientific keys: the mode, the groups of a narrow window, "inv", the unit and the names. */
static void
test_scientific(void)
{
	/* Scientific is chosen in a narrow window, which keeps its size and shows the digits. */
	open_window(KL_SCALE_BASE);
	action(CALC_ACTION_CLEAR);
	type_text("sin");
	expect("", "no names in Basic");
	key(3U, KL_MOD_CTRL, "2");
	check(seen.scientific == 1, "Ctrl+2 keeps the mode");
	check(seen.states[CALC_ACTION_SCIENTIFIC] == KL_ACTION_CHECKED, "Scientific checked");
	check(app.window->view.layout.folded == 1 && app.window->view.layout.key_count == 21, "the digits, folded");

	/* The function key shows the functions; "inv" gives the inverse, and the digits come back. */
	tap(CALC_KEY_FUNCTIONS);
	check(app.window->view.layout.key_count == 25, "the functions");
	tap(CALC_KEY_INVERSE);
	check(app.window->view.inverse == 1, "inv on");
	tap(CALC_KEY_SIN);
	expect("sin\xe2\x81\xbb\xc2\xb9(", "the inverse sine");
	check(app.window->view.inverse == 0 && app.window->view.layout.key_count == 21, "inv off, the digits again");

	/* The unit's key switches; the functions stay. */
	tap(CALC_KEY_FUNCTIONS);
	tap(CALC_KEY_UNIT);
	check(app.window->engine.unit == NUMBER_RADIANS && app.window->view.layout.key_count == 25, "radians");
	tap(CALC_KEY_UNIT);
	check(app.window->engine.unit == NUMBER_DEGREES, "degrees again");

	/* The keyboard on the functions' key moves to the key that comes back. */
	tap(CALC_KEY_DIGITS);
	action(CALC_ACTION_CLEAR);
	key(KL_KEY_TAB, 0U, "\t");
	check(app.window->view.keypad.focus == CALC_KEY_FUNCTIONS, "the focus on the first key");
	key(KL_KEY_ENTER, 0U, "\r");
	check(app.window->view.keypad.focus == CALC_KEY_DIGITS, "the focus stays on the groups' key");
	key(KL_KEY_ENTER, 0U, "\r");
	check(app.window->view.keypad.focus == CALC_KEY_FUNCTIONS, "and back");
	key(KL_KEY_ESC, 0U, "\033");

	/* Names typed, settled before a paste. */
	type_text("cos60");
	expect("cos(60", "a name typed");
	action(CALC_ACTION_CLEAR);
	type_text("pi");
	(void)snprintf(seen.clipboard, sizeof(seen.clipboard), "2");
	seen.clipboard_length = 1U;
	action(CALC_ACTION_PASTE);
	expect("\xcf\x80" "2", "the name made before the paste");

	/* The next window opens wide and shows both groups. */
	close_window();
	open_window(KL_SCALE_BASE);
	check(seen.options.width == 720U && seen.options.height == 540U, "size 720x540");
	resize_to(720U, 540U);
	check(app.window->view.layout.folded == 0 && app.window->view.layout.key_count == 45, "both groups");
	action(CALC_ACTION_BASIC);
	check(seen.scientific == 0 && app.window->view.layout.key_count == 20, "Basic again");
	close_window();
}

int
main(int argc, char **argv)
{
	int error;

	/* The two fonts and the data's directory. */
	if (argc != 4) {
		fprintf(stderr, "usage: calculator-window-host-test FONT FALLBACK DATA\n");
		return 2;
	}

	/* The fonts the window draws with. */
	error = kl_text_open(&app.text, argv[1], argv[2]);
	if (error != 0) {
		printf("FAIL: fonts\n");
		return 2;
	}

	/* The data's directory, the program's settings, and a history that is kept. */
	data_root = argv[3];
	app.own = (struct kl_settings *)&own_storage;
	seen.kept = 1;

	/* Each group of cases. */
	test_open();
	test_contacts();
	test_keys_and_copy();
	test_paste();
	test_focus();
	test_held_delete();
	test_context();
	test_unit_and_words();
	test_present();
	test_scale_and_glass();
	test_close();
	test_history_pane();
	test_history_menu();
	test_scientific();

	/* Reports how many failed. */
	kl_text_close(&app.text);
	if (failures != 0) {
		printf("calculator-window-host-test: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every case held. */
	printf("calculator-window-host-test: PASS\n");
	return 0;
}
