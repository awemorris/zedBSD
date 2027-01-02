/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests of what the keys type as libkeiland tells and draws it: the
 * window's mode (kl_window_text_mode) and the empty composed text a change
 * queues, the block caret of the field and the text area in kana input, and
 * the input mode's wrapper (input-mode.c).  The compositor's input mode is
 * given by the window's callback (keiui_text_mode_told); the protocols are
 * stood in for.  The expected places are worked out from the text's widths.
 *
 *   sh tests/ui-kana-caret-host-test.sh
 */

#include "window.h"
#include "internal.h"

#include <wayland/text-input-unstable-v3-client-protocol.h>
#include "userland/desktop/libwayland/keiland-input-mode-v1-client-protocol.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CANVAS_WIDTH	640
#define CANVAS_HEIGHT	320

static int test_passed;
static int test_failed;

static void test_field_composed(void);

static struct kl_window window;
static struct kl_canvas canvas;
static struct kl_text font;
static struct kl_style style;
static struct kl_ui *ui;
static uint64_t now_us = 1000000U;
static uint32_t pixels[CANVAS_WIDTH * CANVAS_HEIGHT];
static uint32_t direct_pixels[CANVAS_WIDTH * CANVAS_HEIGHT];

static struct kl_field field;
static struct kl_field other_field;
static struct kl_field secret_field;
static struct kl_field plain_field;
static struct kl_text_area area;
static struct kl_rect field_rect = { 10, 10, 400, 32 };
static struct kl_rect area_rect = { 10, 60, 400, 120 };

/* The input mode protocol's stand-ins: whether the compositor has it, and the listener given. */
static int mode_offered;
static const struct kl_input_mode_v1_listener *mode_listener;
static void *mode_listener_data;
static int mode_destroyed;

/* Whether the window has the compositor's keymap (keiui_window_keymapped). */
static int test_keymapped;

/* The window's listener of its text input, as keiui_text_input_start gives it. */
static const struct zwp_text_input_v3_listener *text_listener;
static void *text_listener_data;

/* The text input's requests, which nothing here reads. */
void
zwp_text_input_v3_destroy(struct zwp_text_input_v3 *input)
{
	(void)input;
}

int
zwp_text_input_v3_add_listener(struct zwp_text_input_v3 *input, const struct zwp_text_input_v3_listener *given, void *data)
{
	(void)input;
	text_listener = given;
	text_listener_data = data;
	return 0;
}

void
zwp_text_input_v3_enable(struct zwp_text_input_v3 *input)
{
	(void)input;
}

void
zwp_text_input_v3_disable(struct zwp_text_input_v3 *input)
{
	(void)input;
}

void
zwp_text_input_v3_set_surrounding_text(struct zwp_text_input_v3 *input, const char *text, int32_t cursor, int32_t anchor)
{
	(void)input;
	(void)text;
	(void)cursor;
	(void)anchor;
}

void
zwp_text_input_v3_set_content_type(struct zwp_text_input_v3 *input, uint32_t hint, uint32_t purpose)
{
	(void)input;
	(void)hint;
	(void)purpose;
}

void
zwp_text_input_v3_set_cursor_rectangle(struct zwp_text_input_v3 *input, int32_t x, int32_t y, int32_t width, int32_t height)
{
	(void)input;
	(void)x;
	(void)y;
	(void)width;
	(void)height;
}

void
zwp_text_input_v3_commit(struct zwp_text_input_v3 *input)
{
	(void)input;
}

void
zwp_text_input_manager_v3_destroy(struct zwp_text_input_manager_v3 *manager)
{
	(void)manager;
}

struct zwp_text_input_v3 *
zwp_text_input_manager_v3_get_text_input(struct zwp_text_input_manager_v3 *manager, struct wl_seat *seat)
{
	(void)manager;
	(void)seat;
	return (struct zwp_text_input_v3 *)&window;
}

const struct wl_interface zwp_text_input_manager_v3_interface;
const struct wl_interface kl_input_mode_manager_v1_interface;

/* The search for the input mode's global: found when mode_offered. */
int
keiui_global_find(struct keiui_global_search *search, struct wl_display *display, const char *interface)
{
	(void)display;
	(void)interface;
	memset(search, 0, sizeof(*search));
	search->name = mode_offered ? 1U : 0U;
	return 0;
}

void *
keiui_global_bind(struct keiui_global_search *search, const struct wl_interface *type, uint32_t version)
{
	(void)type;
	(void)version;
	if (search->name == 0U)
		return NULL;
	return &mode_offered;
}

void
keiui_global_end(struct keiui_global_search *search)
{
	(void)search;
}

void
kl_input_mode_manager_v1_destroy(struct kl_input_mode_manager_v1 *object)
{
	(void)object;
}

struct kl_input_mode_v1 *
kl_input_mode_manager_v1_get_mode(struct kl_input_mode_manager_v1 *object, struct zwp_text_input_v3 *text_input)
{
	(void)object;
	(void)text_input;
	return (struct kl_input_mode_v1 *)&mode_listener;
}

int
kl_input_mode_v1_add_listener(struct kl_input_mode_v1 *object, const struct kl_input_mode_v1_listener *listener, void *data)
{
	(void)object;
	mode_listener = listener;
	mode_listener_data = data;
	return 0;
}

void
kl_input_mode_v1_destroy(struct kl_input_mode_v1 *object)
{
	(void)object;
	mode_destroyed++;
}

/* The window's calls the widgets are given. */
void
kl_window_copy(struct kl_window *w, const char *text, size_t length)
{
	(void)w;
	(void)text;
	(void)length;
}

size_t
kl_window_paste(struct kl_window *w, char *text, size_t size)
{
	(void)w;
	(void)text;
	(void)size;
	return 0;
}

int
kl_window_can_paste(const struct kl_window *w)
{
	(void)w;
	return 0;
}

void
kl_window_keyboard_inset(const struct kl_window *w, int *right, int *bottom)
{
	(void)w;
	*right = 0;
	*bottom = 0;
}

void
keiui_window_units_rect(const struct kl_window *w, int32_t *x, int32_t *y, int32_t *width, int32_t *height)
{
	(void)w;
	(void)x;
	(void)y;
	(void)width;
	(void)height;
}

/* The window's queue of inputs, as the window keeps it. */
struct kl_window_event *
keiui_window_push(struct kl_window *w, unsigned kind)
{
	struct kl_window_event *event;

	if (w->event_count == KEIUI_WINDOW_EVENTS)
		return NULL;
	event = &w->events[(w->event_first + w->event_count) % KEIUI_WINDOW_EVENTS];
	memset(event, 0, sizeof(*event));
	event->kind = kind;
	w->event_count++;
	return event;
}

/* Whether the keys carry the keymap's text. */
int
keiui_window_keymapped(const struct kl_window *w)
{
	(void)w;
	return test_keymapped;
}

/* The pieces of the other files linked, which these tests never reach. */
void *
wl_registry_bind(struct wl_registry *registry, uint32_t name, const struct wl_interface *interface, uint32_t version)
{
	(void)registry;
	(void)name;
	(void)interface;
	(void)version;
	return NULL;
}

struct kl_edit *
kl_edit_create(struct wl_display *display, struct xdg_toplevel *toplevel, kl_edit_fn callback, void *data)
{
	(void)display;
	(void)toplevel;
	(void)callback;
	(void)data;
	return NULL;
}

void
kl_edit_set_state(struct kl_edit *edit, uint32_t operations, uint32_t state)
{
	(void)edit;
	(void)operations;
	(void)state;
}

void
kl_edit_destroy(struct kl_edit *edit)
{
	(void)edit;
}

unsigned
kl_appearance_get(const struct kl_appearance *appearance)
{
	(void)appearance;
	return KL_APPEARANCE_LIGHT;
}

static void
check(int ok, const char *name)
{
	if (ok)
		test_passed++;
	else
		test_failed++;
	printf("%s %s\n", ok ? "ok" : "FAIL", name);
}

/* Takes every queued input; counts the empty composed texts (a hidden cursor), and fails on any other. */
static int
drain(void)
{
	struct kl_window_event *event;
	int count;

	count = 0;
	while (window.event_count > 0U) {
		event = &window.events[window.event_first % KEIUI_WINDOW_EVENTS];
		if (event->kind == KL_WINDOW_TEXT_PREEDIT && event->text[0] == '\0' && event->begin == -1 && event->end == -1)
			count++;
		else
			count += 100;
		window.event_first = (window.event_first + 1U) % KEIUI_WINDOW_EVENTS;
		window.event_count--;
	}
	return count;
}

static int
width_of(const char *text, size_t bytes)
{
	return kl_text_width(&font, text, bytes, 14U, 0);
}

/* Draws the widgets once: 1 the field, 2 the other field, 3 the secret one, 4 the plain one, 5 the area. */
static void
draw(int what, const char *placeholder)
{
	kl_canvas_clear(&canvas);
	now_us += 16000U;
	kl_ui_begin(ui, now_us);
	if (what == 1)
		(void)kl_field(ui, &style, 1U, &field_rect, &field, placeholder);
	else if (what == 2)
		(void)kl_field(ui, &style, 2U, &field_rect, &other_field, placeholder);
	else if (what == 3)
		(void)kl_field(ui, &style, 3U, &field_rect, &secret_field, placeholder);
	else if (what == 4)
		(void)kl_field(ui, &style, 4U, &field_rect, &plain_field, placeholder);
	else
		(void)kl_text_area(ui, &style, 5U, &area_rect, &area, placeholder);
	(void)kl_ui_end(ui, now_us);
	kl_ui_window_text(ui, &window);
}

/* Gives a widget the keyboard and settles its frame. */
static void
focus(int what, const char *placeholder)
{
	kl_ui_set_focus(ui, (uint32_t)what, 0U);
	draw(what, placeholder);
	draw(what, placeholder);
}

/* Gives the composed text to the widgets. */
static void
compose(const char *text, int32_t begin, int32_t end)
{
	struct kl_window_event event;

	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_TEXT_PREEDIT;
	snprintf(event.text, sizeof(event.text), "%s", text);
	event.begin = begin;
	event.end = end;
	(void)kl_ui_window_input(ui, &event);
}

/* Counts the pixels of a colour in a rectangle. */
static int
count_colour(uint32_t colour, int x0, int y0, int x1, int y1)
{
	int count;
	int x;
	int y;

	count = 0;
	for (y = y0; y < y1; y++) {
		for (x = x0; x < x1; x++) {
			if (pixels[y * CANVAS_WIDTH + x] == colour)
				count++;
		}
	}
	return count;
}

/* Whether the block stands at x, width wide, from top down height, in the accent with its corners aside. */
static int
block_at(int x, int top, int width, int height)
{
	int column;
	uint32_t accent;

	accent = style.theme->accent;

	/* The block's first and last rows, its corners aside, are the caret's colour only. */
	for (column = x + 2; column < x + width - 2; column++) {
		if (pixels[top * CANVAS_WIDTH + column] != accent)
			return 0;
		if (pixels[(top + height - 1) * CANVAS_WIDTH + column] != accent)
			return 0;
	}

	/* Nothing of it outside: the columns beside it are not the caret's colour. */
	if (pixels[top * CANVAS_WIDTH + x - 1] == accent || pixels[top * CANVAS_WIDTH + x + width] == accent)
		return 0;

	return 1;
}

/* The accent's pixels inside the field's edge: the caret's. */
static int
field_accent(void)
{
	return count_colour(style.theme->accent, field_rect.x + 4, field_rect.y + 4, field_rect.x + field_rect.width - 4, field_rect.y + field_rect.height - 4);
}

/* The window's mode and what a change queues. */
static void
test_mode(void)
{
	/* The text input off: nothing to tell, whatever was told. */
	window.text_entered = 0;
	keiui_text_mode_told(&window, KL_TEXT_MODE_KANA);
	check(kl_window_text_mode(&window) == KL_TEXT_MODE_DIRECT && drain() == 0, "mode: off is direct, nothing queued");

	/* On again with the value kept: one empty composed text. */
	window.text_entered = 1;
	kl_window_text_input(&window, 0);
	kl_window_text_input(&window, 1);
	check(kl_window_text_mode(&window) == KL_TEXT_MODE_KANA && drain() == 1, "mode: enabled gives the kept value, one input");

	/* Off and on without a new value: once more on the way on. */
	kl_window_text_input(&window, 0);
	check(kl_window_text_mode(&window) == KL_TEXT_MODE_DIRECT && drain() == 0, "mode: disabled is direct");
	kl_window_text_input(&window, 1);
	check(kl_window_text_mode(&window) == KL_TEXT_MODE_KANA && drain() == 1, "mode: enabled again, one input");

	/* The same value again, then a change. */
	keiui_text_mode_told(&window, KL_TEXT_MODE_KANA);
	check(drain() == 0, "mode: the same value queues nothing");
	keiui_text_mode_told(&window, KL_TEXT_MODE_COMPOSE);
	check(kl_window_text_mode(&window) == KL_TEXT_MODE_COMPOSE && drain() == 1, "mode: compose, one input");
	keiui_text_mode_told(&window, 7U);
	check(kl_window_text_mode(&window) == KL_TEXT_MODE_DIRECT && drain() == 1, "mode: an unknown value is direct");

	/* While composing the value changes without an input; the composed text's end draws. */
	window.text_preedit_shown = 1;
	keiui_text_mode_told(&window, KL_TEXT_MODE_KANA);
	check(kl_window_text_mode(&window) == KL_TEXT_MODE_KANA && drain() == 0, "mode: composing queues nothing");

	/* The text input off while composing: the next change is told again. */
	kl_window_text_input(&window, 0);
	kl_window_text_input(&window, 1);
	check(window.text_preedit_shown == 0 && drain() == 1, "mode: after a composed text went with the text input off");

	/* A window that has none. */
	check(kl_window_text_mode(NULL) == KL_TEXT_MODE_DIRECT, "mode: no window");
	keiui_text_mode_told(&window, KL_TEXT_MODE_DIRECT);
	(void)drain();
	kl_window_text_input(&window, 0);
}

/*
 * The keyboard leaving the window, and a composed text on its way once the
 * text input is off, through the listener the window gives its text input.
 */
static void
test_listener(void)
{
	struct zwp_text_input_v3 *input;
	struct wl_surface *surface;

	window.surface = (struct wl_surface *)&window;
	window.seat = (struct wl_seat *)&window;
	window.text_manager = (struct zwp_text_input_manager_v3 *)&window;
	keiui_text_input_start(&window);
	check(text_listener != NULL, "listener: given");
	if (text_listener == NULL)
		return;
	input = window.text_input;
	surface = window.surface;

	/* A window in kana loses the keyboard: DIRECT, and one empty composed text. */
	text_listener->enter(text_listener_data, input, surface);
	kl_window_text_input(&window, 1);
	keiui_text_mode_told(&window, KL_TEXT_MODE_KANA);
	(void)drain();
	text_listener->leave(text_listener_data, input, surface);
	check(kl_window_text_mode(&window) == KL_TEXT_MODE_DIRECT && drain() == 1, "leave: a window in kana draws again");

	/* The program turned to direct input in another window, then this one is back: the draw above stands. */
	keiui_text_mode_told(&window, KL_TEXT_MODE_DIRECT);
	text_listener->enter(text_listener_data, input, surface);
	check(kl_window_text_mode(&window) == KL_TEXT_MODE_DIRECT && drain() == 0, "leave: back in direct input, nothing more");

	/* A window that typed directly leaves quietly. */
	text_listener->leave(text_listener_data, input, surface);
	check(drain() == 0, "leave: direct input leaves quietly");

	/* A composed text on its way when the text input is turned off is dropped, and the next change is told. */
	text_listener->enter(text_listener_data, input, surface);
	keiui_text_mode_told(&window, KL_TEXT_MODE_KANA);
	(void)drain();
	kl_window_text_input(&window, 0);
	text_listener->preedit_string(text_listener_data, input, "はれ", 6, 6);
	text_listener->done(text_listener_data, input, 1U);
	check(drain() == 0 && window.text_preedit_shown == 0, "done: none composed once the text input is off");
	kl_window_text_input(&window, 1);
	check(drain() == 1, "done: enabled again, the mode drawn again");

	/* As the window was. */
	kl_window_text_input(&window, 0);
	keiui_text_mode_told(&window, KL_TEXT_MODE_DIRECT);
	(void)drain();
}

/* The field's block caret. */
static void
test_field(void)
{
	static const char text[] = "本日はあいにくの雨";
	static const char combining[] = "e\xcc\x81z";
	static char long_text[512];
	int x;
	int width;
	int accent_bar;
	int i;

	/* "本日は" before the caret: the block is over あ. */
	kl_field_set(&field, text);
	field.caret = strlen("本日は");
	field.anchor = field.caret;
	focus(1, NULL);
	memcpy(direct_pixels, pixels, sizeof(pixels));
	x = field_rect.x + 12 + width_of(text, strlen("本日は"));
	width = width_of(text, strlen("本日はあ")) - width_of(text, strlen("本日は"));
	check(pixels[(field_rect.y + 16) * CANVAS_WIDTH + x + width / 2] != style.theme->accent || width < 4, "field: direct keeps the bar");
	accent_bar = field_accent();

	keiui_text_mode_told(&window, KL_TEXT_MODE_KANA);
	(void)drain();
	draw(1, NULL);
	check(block_at(x, field_rect.y + 8, width, field_rect.height - 16), "field: the block over the next character");
	check(count_colour(style.theme->panel, x, field_rect.y + 8, x + width, field_rect.y + field_rect.height - 8) > 0, "field: the character reversed in the block");
	check(field_accent() > accent_bar * 2, "field: much more of the caret's colour than the bar");

	/* Back to direct: the very pixels of before. */
	keiui_text_mode_told(&window, KL_TEXT_MODE_DIRECT);
	draw(1, NULL);
	check(memcmp(direct_pixels, pixels, sizeof(pixels)) == 0, "field: direct again is as before");

	/* Another language composing keeps the bar. */
	keiui_text_mode_told(&window, KL_TEXT_MODE_COMPOSE);
	draw(1, NULL);
	check(memcmp(direct_pixels, pixels, sizeof(pixels)) == 0, "field: compose keeps the bar");
	keiui_text_mode_told(&window, KL_TEXT_MODE_KANA);
	(void)drain();

	/* At the end, and in an empty field with and without a placeholder: one full-width character (14 px). */
	field.caret = field.length;
	field.anchor = field.caret;
	draw(1, NULL);
	x = field_rect.x + 12 + width_of(text, strlen(text));
	check(block_at(x, field_rect.y + 8, 14, field_rect.height - 16), "field: 1 em at the end");
	kl_field_set(&field, "");
	draw(1, NULL);
	check(block_at(field_rect.x + 12, field_rect.y + 8, 14, field_rect.height - 16), "field: 1 em in an empty field");
	draw(1, "search");
	check(block_at(field_rect.x + 12, field_rect.y + 8, 14, field_rect.height - 16), "field: 1 em over the placeholder");
	check(count_colour(style.theme->panel, field_rect.x + 12, field_rect.y + 8, field_rect.x + 26, field_rect.y + field_rect.height - 8) > 0, "field: the placeholder reversed in the block");

	/* A combining mark's place has no width: the bar stays. */
	kl_field_set(&field, combining);
	field.caret = 1U;
	field.anchor = 1U;
	draw(1, NULL);
	check(field_accent() > 0 && field_accent() < 40, "field: a combining mark keeps the bar");

	/* A selection, a composed text, a secret and a plain field: the direct frame's pixels. */
	kl_field_set(&field, text);
	field.caret = strlen("本日は");
	field.anchor = 0U;
	draw(1, NULL);
	memcpy(direct_pixels, pixels, sizeof(pixels));
	keiui_text_mode_told(&window, KL_TEXT_MODE_DIRECT);
	draw(1, NULL);
	check(memcmp(direct_pixels, pixels, sizeof(pixels)) == 0, "field: a selection is as direct");
	keiui_text_mode_told(&window, KL_TEXT_MODE_KANA);
	(void)drain();

	field.anchor = field.caret;
	test_field_composed();

	/* Moving from the kana field to a secret one and to a plain one: the first frame has no block. */
	draw(1, NULL);
	kl_field_set(&secret_field, "himitsu");
	secret_field.secret = 1;
	kl_ui_set_focus(ui, 3U, 0U);
	draw(3, NULL);
	memcpy(direct_pixels, pixels, sizeof(pixels));
	keiui_text_mode_told(&window, KL_TEXT_MODE_DIRECT);
	draw(3, NULL);
	draw(3, NULL);
	check(memcmp(direct_pixels, pixels, sizeof(pixels)) == 0, "field: a secret field's first frame is as direct");
	keiui_text_mode_told(&window, KL_TEXT_MODE_KANA);
	(void)drain();
	kl_field_set(&field, text);
	focus(1, NULL);
	(void)drain();
	kl_field_set(&plain_field, "plain");
	plain_field.plain = 1;
	kl_ui_set_focus(ui, 4U, 0U);
	draw(4, NULL);
	memcpy(direct_pixels, pixels, sizeof(pixels));
	keiui_text_mode_told(&window, KL_TEXT_MODE_DIRECT);
	draw(4, NULL);
	draw(4, NULL);
	check(memcmp(direct_pixels, pixels, sizeof(pixels)) == 0, "field: a plain field's first frame is as direct");
	keiui_text_mode_told(&window, KL_TEXT_MODE_KANA);
	(void)drain();

	/* A value longer than the field, the caret at its end: the block stays within the right margin. */
	long_text[0] = '\0';
	for (i = 0; i < 40; i++)
		strcat(long_text, "雨");
	kl_field_set(&field, long_text);
	focus(1, NULL);
	check(count_colour(style.theme->accent, field_rect.x + field_rect.width - 5, field_rect.y + 4, field_rect.x + field_rect.width - 4, field_rect.y + field_rect.height - 4) == 0,
	    "field: the block of a long value is inside the margin");
	check(block_at(field_rect.x + field_rect.width - 6 - 14, field_rect.y + 8, 14, field_rect.height - 16), "field: the block of a long value's end");
}

/*
 * The block while a text is composed, the caret before "ã" of the field
 * (æ¬æ¥ã¯ at the caret): it stays the width of the character it covers, before
 * the composed text, inside it and after it, and a segment being converted
 * has no caret.
 */
static void
test_field_composed(void)
{
	static const char text[] = "本日はあいにくの雨";
	static const char narrow[] = "ab";
	int base;
	int x;
	int wide;

	base = field_rect.x + 12 + width_of(text, strlen("本日は"));
	wide = width_of(text, strlen("本日はあ")) - width_of(text, strlen("本日は"));

	/* Kana, nothing composed: the block over the full-width character. */
	draw(1, NULL);
	check(block_at(base, field_rect.y + 8, wide, field_rect.height - 16), "composed: before, a full-width block");

	/* A consonant ("k") at the end of the composed text: the same width, after it, and the composed text's ground before it. */
	compose("k", 1, 1);
	draw(1, NULL);
	x = base + width_of("k", 1U);
	check(block_at(x, field_rect.y + 8, wide, field_rect.height - 16), "composed: k, the same block after it");
	check(count_colour(0xffb6d2f5U, base, field_rect.y + 7, x, field_rect.y + field_rect.height - 7) > 0, "composed: k stands on its ground");

	/* The cursor inside the composed text: the width of the character it covers. */
	compose("aはれ", 1, 1);
	draw(1, NULL);
	x = base + width_of("a", 1U);
	check(block_at(x, field_rect.y + 8, wide, field_rect.height - 16), "composed: inside, the block over the composed character");

	/* A segment being converted: no caret at all, the frame of direct input. */
	compose("はれ", 0, 6);
	draw(1, NULL);
	memcpy(direct_pixels, pixels, sizeof(pixels));
	keiui_text_mode_told(&window, KL_TEXT_MODE_DIRECT);
	draw(1, NULL);
	check(memcmp(direct_pixels, pixels, sizeof(pixels)) == 0, "composed: a segment is as direct");
	keiui_text_mode_told(&window, KL_TEXT_MODE_KANA);
	(void)drain();
	compose("", -1, -1);
	draw(1, NULL);

	/* The next character half-width: its width, before and after "k". */
	kl_field_set(&field, narrow);
	field.caret = 1U;
	field.anchor = 1U;
	draw(1, NULL);
	base = field_rect.x + 12 + width_of(narrow, 1U);
	wide = width_of(narrow, 2U) - width_of(narrow, 1U);
	check(block_at(base, field_rect.y + 8, wide, field_rect.height - 16), "composed: before a half-width character");
	compose("k", 1, 1);
	draw(1, NULL);
	check(block_at(base + width_of("k", 1U), field_rect.y + 8, wide, field_rect.height - 16), "composed: k before a half-width character");
	compose("", -1, -1);

	/* The text's end: one full-width character, before and after "k". */
	kl_field_set(&field, narrow);
	draw(1, NULL);
	base = field_rect.x + 12 + width_of(narrow, 2U);
	check(block_at(base, field_rect.y + 8, 14, field_rect.height - 16), "composed: at the end before k");
	compose("k", 1, 1);
	draw(1, NULL);
	check(block_at(base + width_of("k", 1U), field_rect.y + 8, 14, field_rect.height - 16), "composed: at the end after k");
	compose("", -1, -1);

	/* Empty with a placeholder, composing: the placeholder goes. */
	kl_field_set(&field, "");
	compose("k", 1, 1);
	draw(1, "search");
	check(block_at(field_rect.x + 12 + width_of("k", 1U), field_rect.y + 8, 14, field_rect.height - 16), "composed: empty, 1 em after k");
	check(count_colour(style.theme->text_faint, field_rect.x + 4, field_rect.y + 4, field_rect.x + field_rect.width - 4, field_rect.y + field_rect.height - 4) == 0,
	    "composed: empty, no placeholder");
	compose("", -1, -1);

	/* A text on no ground: the frame of the same text typed, no ground, in kana and in direct input. */
	kl_field_set(&field, "abk");
	draw(1, NULL);
	draw(1, NULL);
	memcpy(direct_pixels, pixels, sizeof(pixels));
	kl_field_set(&field, narrow);
	draw(1, NULL);
	compose("k", 1, -2);
	draw(1, NULL);
	check(count_colour(0xffb6d2f5U, field_rect.x, field_rect.y, field_rect.x + field_rect.width, field_rect.y + field_rect.height) == 0, "bare: no ground");
	check(memcmp(direct_pixels, pixels, sizeof(pixels)) == 0, "bare: as the text typed, the block after it");
	compose("", -1, -1);
	keiui_text_mode_told(&window, KL_TEXT_MODE_DIRECT);
	kl_field_set(&field, "abk");
	draw(1, NULL);
	draw(1, NULL);
	memcpy(direct_pixels, pixels, sizeof(pixels));
	kl_field_set(&field, narrow);
	draw(1, NULL);
	compose("k", 1, -2);
	draw(1, NULL);
	check(memcmp(direct_pixels, pixels, sizeof(pixels)) == 0, "bare: direct input draws the bar as the text typed");
	compose("", -1, -1);
	keiui_text_mode_told(&window, KL_TEXT_MODE_KANA);
	(void)drain();

	/* As the test left the field. */
	kl_field_set(&field, text);
	field.caret = strlen("本日は");
	field.anchor = field.caret;
	draw(1, NULL);
}

/* The text area's block caret. */
static void
test_area(void)
{
	static const char text[] = "本日は\nあいにく";
	int top;
	int x;
	int width;

	/* The caret before い on the second line, the keys typing the characters. */
	keiui_text_mode_told(&window, KL_TEXT_MODE_DIRECT);
	(void)drain();
	kl_text_area_set(&area, text);
	area.caret = strlen("本日は\nあ");
	area.anchor = area.caret;
	focus(5, NULL);
	memcpy(direct_pixels, pixels, sizeof(pixels));

	keiui_text_mode_told(&window, KL_TEXT_MODE_KANA);
	(void)drain();
	draw(5, NULL);
	top = area_rect.y + 8 + 20 + 2;
	x = area_rect.x + 12 + width_of("あ", strlen("あ"));
	width = width_of("あい", strlen("あい")) - width_of("あ", strlen("あ"));
	check(block_at(x, top, width, 16), "area: the block over the next character of the line");

	/* At a line's end one full-width character. */
	area.caret = strlen("本日は");
	area.anchor = area.caret;
	draw(5, NULL);
	x = area_rect.x + 12 + width_of("本日は", strlen("本日は"));
	check(block_at(x, area_rect.y + 8 + 2, 14, 16), "area: 1 em at a line's end");

	/* Composed "k" at the line's end and before い: the same block, after it. */
	compose("k", 1, 1);
	draw(5, NULL);
	check(block_at(x + width_of("k", 1U), area_rect.y + 8 + 2, 14, 16), "area: composed, 1 em at a line's end");
	compose("", -1, -1);
	area.caret = strlen("本日は\nあ");
	area.anchor = area.caret;
	draw(5, NULL);
	compose("k", 1, 1);
	draw(5, NULL);
	x = area_rect.x + 12 + width_of("あ", strlen("あ")) + width_of("k", 1U);
	check(block_at(x, top, width, 16), "area: composed, the same block after k");
	compose("", -1, -1);

	/* A text on no ground: the frame of the same text typed. */
	kl_text_area_set(&area, "abk");
	draw(5, NULL);
	draw(5, NULL);
	memcpy(direct_pixels, pixels, sizeof(pixels));
	kl_text_area_set(&area, "ab");
	draw(5, NULL);
	compose("k", 1, -2);
	draw(5, NULL);
	check(memcmp(direct_pixels, pixels, sizeof(pixels)) == 0, "area: bare as the text typed");
	compose("", -1, -1);
	draw(5, NULL);
	kl_text_area_set(&area, text);
	area.caret = strlen("本日は\nあ");
	area.anchor = area.caret;
	draw(5, NULL);

	/* The frame of direct input before the placeholder's case, kept for the last check. */
	keiui_text_mode_told(&window, KL_TEXT_MODE_DIRECT);
	draw(5, NULL);
	memcpy(direct_pixels, pixels, sizeof(pixels));
	keiui_text_mode_told(&window, KL_TEXT_MODE_KANA);
	(void)drain();

	/* Empty, with a placeholder. */
	kl_text_area_set(&area, "");
	draw(5, "write here");
	check(block_at(area_rect.x + 12, area_rect.y + 8 + 2, 14, 16), "area: 1 em over the placeholder");

	/* Direct again: the frame of before. */
	kl_text_area_set(&area, text);
	area.caret = strlen("本日は\nあ");
	area.anchor = area.caret;
	keiui_text_mode_told(&window, KL_TEXT_MODE_DIRECT);
	draw(5, NULL);
	check(memcmp(direct_pixels, pixels, sizeof(pixels)) == 0, "area: direct again is as before");
}

/* The wrapper: what it asks and what it hears. */
static uint32_t heard_mode;

static void
heard(void *data, uint32_t mode)
{
	(void)data;
	heard_mode = mode + 100U;
}

static void
test_wrapper(void)
{
	struct kl_input_mode *mode;
	struct wl_display *display;
	struct zwp_text_input_v3 *input;

	display = (struct wl_display *)&window;
	input = (struct zwp_text_input_v3 *)&window;
	check(kl_input_mode_create(display, NULL, heard, NULL) == NULL && errno == EINVAL, "wrapper: no text input");
	mode_offered = 0;
	check(kl_input_mode_create(display, input, heard, NULL) == NULL && errno == ENOTSUP, "wrapper: a compositor without it");
	mode_offered = 1;
	mode = kl_input_mode_create(display, input, heard, NULL);
	check(mode != NULL && mode_listener != NULL, "wrapper: made");
	if (mode != NULL && mode_listener != NULL) {
		mode_listener->mode(mode_listener_data, NULL, 2U);
		check(heard_mode == 102U, "wrapper: the value goes to the callback");
	}
	kl_input_mode_destroy(mode);
	kl_input_mode_destroy(NULL);
	check(mode_destroyed == 1, "wrapper: destroyed once");
}

int
main(void)
{
	kl_text_companions("userland/desktop/fonts/mahora/Mahora-Bold.ttf", "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf");
	if (kl_text_open(&font, "userland/desktop/fonts/mahora/Mahora-Regular.ttf", "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf") != 0)
		return 2;
	if (kl_canvas_init(&canvas, pixels, CANVAS_WIDTH, CANVAS_WIDTH, CANVAS_HEIGHT) != 0)
		return 2;
	/* The language is Japanese (text.c picks its fonts by it, the words come from the catalogs). */
	if (kl_tr_open_directory("userland/desktop/locale", "none", "ja") != 0)
		return 2;
	style.canvas = &canvas;
	style.text = &font;
	style.theme = kl_theme_default();
	ui = kl_ui_create();
	if (ui == NULL)
		return 2;
	window.text_input = (struct zwp_text_input_v3 *)&window;

	test_mode();
	test_listener();
	window.text_entered = 1;
	test_field();
	test_area();
	test_wrapper();

	printf("ui-kana-caret-host-test: %d checks, %d failed\n", test_passed + test_failed, test_failed);
	if (test_failed != 0)
		return 1;
	printf("ui-kana-caret: PASS\n");
	return 0;
}
