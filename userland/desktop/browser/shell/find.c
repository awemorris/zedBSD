/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The bar that looks for words in the page: at the window's top right, below
 * the row of tabs, a field, which place is marked of how many, Aa (compare
 * the letters as typed), the arrows to the one before and the next, and the
 * x.  Each tab keeps its own (struct shell_find_page); the window has one
 * (struct shell_find) with the widgets' input and the picture.
 *
 * The input and the view's callbacks only remember what was asked; the view
 * is called by the round of the window's loop (shell_find_round), once for
 * what has happened since the last one.  The bar is drawn with libkeiland's
 * canvas, text and widgets into memory of its own, which the drawing thread
 * copies over the page's frame (shell_render_bar).  Everything here is the
 * window's thread's.  The words looked for are never written to the log.
 *
 * The words shown are English keys of libkeiland's translations (domain
 * "browser"), read in the desktop's language.
 */

#include "shell/internal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The bar's height, its width where the window has it, the room at its edges and its controls' height, in units. */
#define FIND_HEIGHT		48
#define FIND_WIDTH		440
#define FIND_PAD		8
#define FIND_CONTROL		32

/* The widths of its parts and the room between them, and the field's least width (parts give way below it). */
#define FIND_BUTTON		32
#define FIND_CASE_WIDTH		36
#define FIND_COUNT_WIDTH	96
#define FIND_COUNT_PAD		8
#define FIND_GAP		4
#define FIND_CLOSE_GAP		8
#define FIND_FIELD_MIN		80
#define FIND_ICON		16

/* The parts beside the field and the x: everything, or less as the window narrows. */
#define FIND_PARTS_NONE		0
#define FIND_PARTS_ARROWS	1
#define FIND_PARTS_CASE		2
#define FIND_PARTS_ALL		3

/* How many steps one round takes at most. */
#define FIND_STEPS_MAX		64

/* The widgets' ids. */
#define FIND_FIELD		1U
#define FIND_CASE		2U
#define FIND_PREVIOUS		3U
#define FIND_NEXT		4U
#define FIND_CLOSE		5U

/* The evdev keys the bar takes for itself. */
#define FIND_KEY_F		33U
#define FIND_KEY_G		34U
#define FIND_KEY_F3		61U

/* What the empty field says, in English, which is the translations' key. */
#define FIND_PLACEHOLDER	"Find in page"

/* Where the bar's parts stand, in units; a width of 0 leaves one out. */
struct find_places {
	struct kl_rect field;
	struct kl_rect count;
	struct kl_rect match_case;
	struct kl_rect previous;
	struct kl_rect next;
	struct kl_rect close;
};

static void find_show(struct shell_find *find, int keyboard);
static void find_take_keyboard(struct shell_find *find);
static int find_make_ui(struct shell_find *find);
static void find_keep_focus(struct shell_find *find);
static int find_key(struct shell_find *find, const struct shell_event *event);
static int find_text(struct shell_find *find, const struct shell_event *event);
static int find_button(struct shell_find *find, const struct shell_event *event, int held, uint64_t now_ms);
static int find_motion(struct shell_find *find, const struct shell_event *event, int held);
static void find_point(struct shell_find *find, int x, int y);
static void find_hide(struct shell_find *find, struct shell_render *render);
static void find_draw(struct shell_find *find, struct kl_text *text, struct shell_render *render, uint64_t now_ms);
static void find_layout(struct find_places *places, int width);
static void find_place(struct find_places *places, int width, int parts);
static void find_draw_count(struct shell_find *find, struct kl_canvas *canvas, struct kl_text *text,
    const struct kl_theme *theme, const struct kl_rect *rect);

/*
 * Makes the bar that of a tab (page, the front tab's; NULL for none): it
 * gives up the keyboard, what waits for the round is dropped, and the next
 * round draws the tab's bar, or takes the picture off.
 */
void
shell_find_select(
	struct shell_find *find,
	struct shell_find_page *page)
{
	/* The keyboard goes with the tab before. */
	shell_find_let_go(find);
	find->page = page;

	/* Nothing asked of the tab before is carried to this one, nor its presses. */
	find->words = 0;
	find->steps = 0;
	find->shut = 0;
	find->pointed = 0;
	find->pressed = 0;
	find->finger_down = 0;
	find->stale = 1;
}

/*
 * The view asks for the bar (browser_view's find_ask, or the menu): step 0
 * is Ctrl+F, which brings it out with the keyboard and all its words
 * selected; 1 and -1 are F3 and Ctrl+G (with Shift), which step when the bar
 * is out, and bring it out without the keyboard when it is closed and keeps
 * words to look for.
 */
void
shell_find_ask(
	struct shell_find *find,
	int step)
{
	struct shell_find_page *page;

	/* A window with no tab has no bar. */
	page = find->page;
	if (page == NULL)
		return;

	/* Ctrl+F, or nothing to look for yet: out, with the keyboard. */
	if (step == 0 || page->field.length == 0U) {
		find_show(find, 1);
		return;
	}

	/* Closed with words: out again where the person is, searching them, without the keyboard. */
	if (!page->open) {
		find_show(find, 0);
		return;
	}

	/* Out: the step is taken by the round. */
	find->steps += step;
	find->stale = 1;
}

/*
 * Keeps what the view's search told of a tab's page (browser_view's
 * find_told), and draws it again when the front tab's changed.  What comes
 * after the bar was closed is dropped.
 */
void
shell_find_told(
	struct shell_find *find,
	struct shell_find_page *page,
	const struct browser_find *found)
{
	int same;

	/* A closed bar hears nothing. */
	if (!page->open)
		return;

	/* The same as before changes nothing on the screen. */
	same = page->told && page->found.count == found->count && page->found.current == found->current &&
	    page->found.done == found->done && page->found.capped == found->capped;
	page->found = *found;
	page->told = 1;
	if (same)
		return;

	/* Told in the log, without the words. */
	printf("ZBROWSER FIND told count=%u current=%u done=%d capped=%d\n", found->count, found->current, found->done, found->capped);
	fflush(stdout);
	if (page == find->page)
		find->stale = 1;
}

/* Draws the bar again at the next round: the theme or the language changed. */
void
shell_find_redraw(
	struct shell_find *find)
{
	find->stale = 1;
}

/* Gives the keyboard up, if the bar has it: the page, or the location field, takes it. */
void
shell_find_let_go(
	struct shell_find *find)
{
	if (!find->focused)
		return;

	/* The field's focus goes, and with it a text being composed. */
	kl_ui_clear_focus(find->ui);
	find->focused = 0;
	find->composing = 0;
	find->stale = 1;
}

/* Tells whether a place of the window (x, y) is on the bar as shown. */
int
shell_find_at(
	const struct shell_find *find,
	int x,
	int y)
{
	int left;

	if (!find->shown)
		return 0;

	/* The bar stands at the window's right, from the row of tabs down. */
	left = (int)find->window_width - find->pixel_width;
	if (x < left)
		return 0;
	if (y < (int)find->top || y >= (int)find->top + find->pixel_height)
		return 0;

	/* Succeeded: on it. */
	return 1;
}

/*
 * Takes one input of the window: the keys and the input method's text while
 * the bar has the keyboard, and the pointer on it.  held is whether a button
 * pressed on the page is held (its drag and release are the page's).
 *
 * Returns 1 when the input was the bar's (the page must not see it).
 */
int
shell_find_input(
	struct shell_find *find,
	const struct shell_event *event,
	int held,
	uint64_t now_ms)
{
	int taken;

	/* A key pressed in the bar, released or repeating after the bar gave the keyboard up, is not the page's. */
	if (event->type == SHELL_EVENT_KEY && !find->focused) {
		if (find->held_key == 0U || event->key != find->held_key)
			return 0;
		if (event->pressed && !event->repeat)
			return 0;
		if (!event->pressed)
			find->held_key = 0U;
		return 1;
	}

	/* A bar that is not out takes nothing more. */
	if (find->page == NULL || !find->page->open || find->ui == NULL)
		return 0;

	/* Each kind of input. */
	taken = 0;
	switch (event->type) {
	case SHELL_EVENT_KEY:
		taken = find_key(find, event);
		break;
	case SHELL_EVENT_TEXT_COMMIT:
	case SHELL_EVENT_TEXT_PREEDIT:
	case SHELL_EVENT_TEXT_DELETE:
		taken = find_text(find, event);
		break;
	case SHELL_EVENT_MOTION:
		taken = find_motion(find, event, held);
		break;
	case SHELL_EVENT_BUTTON:
		taken = find_button(find, event, held, now_ms);
		break;
	case SHELL_EVENT_LEAVE:
		/* The pointer left the window: the page hears it too. */
		(void)kl_ui_pointer_leave(find->ui);
		find->pointed = 0;
		find->stale = 1;
		break;
	case SHELL_EVENT_SCROLL:
		/* The wheel over the bar moves nothing. */
		taken = shell_find_at(find, event->x, event->y);
		break;
	default:
		break;
	}

	/* Succeeded: whether the bar took it. */
	return taken;
}

/*
 * Takes one touch input: the first finger on the bar presses, moves and
 * lifts as the pointer's primary button does; a finger put down elsewhere
 * gives the keyboard back to the page.
 *
 * Returns 1 when the input was the bar's, 0 when the fingers' round goes on
 * with it (a finger the compositor takes ends the page's fingers too).
 */
int
shell_find_touch(
	struct shell_find *find,
	const struct shell_touch_event *event,
	uint64_t now_ms)
{
	struct shell_event input;
	int inside;

	/* The pointer's event at the finger's place. */
	memset(&input, 0, sizeof(input));
	input.x = (int)event->x;
	input.y = (int)event->y;
	input.button = SHELL_BUTTON_LEFT;

	/* Each kind of touch. */
	switch (event->type) {
	case SHELL_TOUCH_DOWN:
		/* A finger elsewhere leaves the keyboard to the page. */
		inside = shell_find_at(find, input.x, input.y);
		if (!inside) {
			shell_find_let_go(find);
			return 0;
		}

		/* Only the first finger presses. */
		if (find->finger_down)
			return 0;
		find->finger_down = 1;
		find->finger = event->id;
		input.type = SHELL_EVENT_MOTION;
		(void)shell_find_input(find, &input, 0, now_ms);
		input.type = SHELL_EVENT_BUTTON;
		input.pressed = 1;
		(void)shell_find_input(find, &input, 0, now_ms);
		return 1;
	case SHELL_TOUCH_MOTION:
		if (!find->finger_down || event->id != find->finger)
			return 0;
		input.type = SHELL_EVENT_MOTION;
		(void)shell_find_input(find, &input, 0, now_ms);
		return 1;
	case SHELL_TOUCH_UP:
		if (!find->finger_down || event->id != find->finger)
			return 0;
		find->finger_down = 0;

		/* A lift off the bar ends the press with no click. */
		inside = shell_find_at(find, input.x, input.y);
		if (!inside) {
			(void)kl_ui_pointer_cancel(find->ui);
			find->pressed = 0;
			find->stale = 1;
			return 1;
		}
		input.type = SHELL_EVENT_BUTTON;
		(void)shell_find_input(find, &input, 0, now_ms);
		return 1;
	case SHELL_TOUCH_CANCEL:
		/* The compositor took the fingers: nothing is clicked. */
		if (!find->finger_down)
			return 0;
		find->finger_down = 0;
		(void)kl_ui_pointer_cancel(find->ui);
		find->pressed = 0;
		find->stale = 1;
		return 0;
	default:
		break;
	}

	/* Not the bar's. */
	return 0;
}

/*
 * Carries out what has happened since the last round, on the view shown: the
 * bar drawn again when it changed (or taken off), the words searched, the
 * steps taken and the closing.  text is what it is written with (NULL: no
 * font), width, scale and top the window's.
 *
 * Returns in how many milliseconds to look again (-1: no need).
 */
int
shell_find_round(
	struct shell_find *find,
	struct browser_view *view,
	struct kl_text *text,
	struct shell_render *render,
	uint32_t width,
	unsigned scale,
	uint32_t top,
	uint64_t now_ms)
{
	struct shell_find_page *page;
	unsigned flags;
	int backward;
	int count;
	int error;
	int step;

	/* With no font the bar cannot come out, which is told once. */
	page = find->page;
	if (page != NULL && page->open && text == NULL) {
		if (!find->font_told) {
			find->font_told = 1;
			printf("ZBROWSER ERROR find-font\n");
			fflush(stdout);
		}
		page->open = 0;
		shell_find_let_go(find);
	}

	/* No bar: the picture, if any, is taken off. */
	if (page == NULL || !page->open || find->ui == NULL) {
		find_hide(find, render);
		return -1;
	}

	/* The window's width, scale or row of tabs changed: drawn again. */
	if (scale == 0U)
		scale = KL_SCALE_BASE;
	if (width != find->window_width || scale != find->scale || top != find->top) {
		find->window_width = width;
		find->scale = scale;
		find->top = top;
		find->stale = 1;
	}
	kl_ui_set_scale(find->ui, scale);

	/* Drawn, which also tells what the input since the last drawing did. */
	if (find->stale || find->moving) {
		find->stale = 0;
		find_draw(find, text, render, now_ms);
	}

	/* The words changed: searched once. */
	if (find->words) {
		find->words = 0;
		if (page->field.length == 0U)
			page->told = 0;
		find->stale = 1;
		flags = page->match_case ? BROWSER_FIND_MATCH_CASE : 0U;
		error = browser_view_find(view, page->field.text, flags);
		if (error != 0) {
			printf("ZBROWSER ERROR find error=%d\n", error);
			fflush(stdout);
		}
	}

	/* The steps asked for. */
	count = find->steps;
	find->steps = 0;
	backward = 0;
	if (count < 0) {
		backward = 1;
		count = -count;
	}
	if (count > FIND_STEPS_MAX)
		count = FIND_STEPS_MAX;
	for (step = 0; step < count; step++)
		(void)browser_view_find_next(view, backward);

	/* Closed: the place marked is selected, and the page has the keyboard. */
	if (find->shut) {
		find->shut = 0;
		(void)browser_view_find_select(view);
		page->open = 0;
		shell_find_let_go(find);
		find_hide(find, render);
		return -1;
	}

	/* Succeeded: again at once when something changed, soon while the widgets move. */
	if (find->stale)
		return 0;
	if (find->moving)
		return 16;
	return -1;
}

/* Turns the window's text input on for the field while the bar has the keyboard (off otherwise), telling where its caret is. */
void
shell_find_caret(
	struct shell_find *find,
	struct kl_window *window)
{
	struct kl_rect caret;
	int wanted;
	int right;
	int bottom;
	int x;
	int y;

	if (find->ui == NULL)
		return;

	/* The widgets ask for the text input and the clipboard. */
	kl_ui_window_text(find->ui, window);
	if (!find->focused)
		return;
	wanted = kl_ui_text_wanted(find->ui, &caret);
	if (!wanted)
		return;

	/* The caret is told in the bar's units: said again in the window's pixels. */
	x = caret.x * (int)find->scale / 96;
	y = caret.y * (int)find->scale / 96;
	right = ((caret.x + caret.width) * (int)find->scale + 95) / 96;
	bottom = ((caret.y + caret.height) * (int)find->scale + 95) / 96;
	x += (int)find->window_width - find->pixel_width;
	right += (int)find->window_width - find->pixel_width;
	y += (int)find->top;
	bottom += (int)find->top;
	kl_window_text_cursor(window, x, y, right - x, bottom - y);
}

/* Releases what the bar holds. */
void
shell_find_close(
	struct shell_find *find)
{
	if (find->ui != NULL)
		kl_ui_destroy(find->ui);
	free(find->pixels);
	memset(find, 0, sizeof(*find));
}

/* Brings the bar out (with the keyboard or not), searching the words it keeps when it was closed. */
static void
find_show(
	struct shell_find *find,
	int keyboard)
{
	struct shell_find_page *page;
	int error;

	/* A bar that cannot be made is not shown. */
	error = find_make_ui(find);
	if (error != 0)
		return;

	/* Opening it forgets what was told before, and searches the words it has. */
	page = find->page;
	if (!page->open) {
		page->open = 1;
		page->told = 0;
		if (page->field.length != 0U)
			find->words = 1;
	}
	if (keyboard)
		find_take_keyboard(find);
	find->stale = 1;

	/* Told in the log. */
	printf("ZBROWSER FIND shown keyboard=%d\n", keyboard);
	fflush(stdout);
}

/* Gives the field the keyboard with all its words selected. */
static void
find_take_keyboard(
	struct shell_find *find)
{
	struct shell_find_page *page;

	page = find->page;
	page->field.anchor = 0U;
	page->field.caret = page->field.length;
	kl_ui_set_focus(find->ui, FIND_FIELD, 0U);
	find->focused = 1;
	find->stale = 1;
}

/* Makes the widgets' input once; returns 0, or ENOMEM. */
static int
find_make_ui(
	struct shell_find *find)
{
	if (find->ui != NULL)
		return 0;

	/* The widgets' input, whose fingers' selection is off (the bar is too small for its buttons). */
	find->ui = kl_ui_create();
	if (find->ui == NULL) {
		printf("ZBROWSER ERROR find-ui error=%d\n", ENOMEM);
		fflush(stdout);
		return ENOMEM;
	}
	kl_ui_set_text_bar(find->ui, NULL, 0);

	/* Succeeded: made. */
	return 0;
}

/* A press on a part of the bar that takes no keyboard leaves it with the field. */
static void
find_keep_focus(
	struct shell_find *find)
{
	uint32_t id;
	int has;

	for (id = FIND_FIELD; id <= FIND_CLOSE; id++) {
		has = kl_ui_has_focus(find->ui, id, 0U);
		if (has)
			return;
	}
	kl_ui_set_focus(find->ui, FIND_FIELD, 0U);
}

/* Takes a key while the bar has the keyboard: the bar's own, else the widgets'. */
static int
find_key(
	struct shell_find *find,
	const struct shell_event *event)
{
	struct kl_window_event input;
	uint32_t key;
	int step;
	int ctrl;
	int field;

	/* A release ends the key the bar took. */
	key = event->key;
	if (!event->pressed) {
		if (key == find->held_key)
			find->held_key = 0U;
		return 1;
	}

	/* The step's way, and whether Ctrl is held. */
	find->held_key = key;
	step = 1;
	if ((event->modifiers & SHELL_MOD_SHIFT) != 0U)
		step = -1;
	ctrl = (event->modifiers & SHELL_MOD_CTRL) != 0U;
	field = kl_ui_has_focus(find->ui, FIND_FIELD, 0U);

	/* F3, Ctrl+G and Enter in the field step; each press counts, though the field reports them once a frame. */
	if (key == FIND_KEY_F3 || (ctrl && key == FIND_KEY_G)) {
		find->steps += step;
	} else if (ctrl && key == FIND_KEY_F) {
		find_take_keyboard(find);
	} else if ((key == KL_KEY_ENTER || key == KL_KEY_KPENTER) && !find->composing && field) {
		find->steps += step;
	} else {
		/* The widgets take it as the window's key, with the text the compositor's keymap gives it. */
		memset(&input, 0, sizeof(input));
		input.kind = KL_WINDOW_KEY;
		input.code = key;
		input.pressed = 1;
		input.modifiers = event->modifiers;
		memcpy(input.text, event->text, sizeof(input.text));
		input.text[sizeof(input.text) - 1U] = '\0';
		(void)kl_ui_window_input(find->ui, &input);
	}

	/* Succeeded: taken. */
	find->stale = 1;
	return 1;
}

/* Gives the field the input method's text while the bar has the keyboard. */
static int
find_text(
	struct shell_find *find,
	const struct shell_event *event)
{
	struct kl_window_event input;
	size_t length;

	if (!find->focused)
		return 0;

	/* The widgets' input takes the window's events. */
	memset(&input, 0, sizeof(input));
	input.kind = KL_WINDOW_TEXT_DELETE;
	if (event->type == SHELL_EVENT_TEXT_COMMIT)
		input.kind = KL_WINDOW_TEXT_COMMIT;
	if (event->type == SHELL_EVENT_TEXT_PREEDIT)
		input.kind = KL_WINDOW_TEXT_PREEDIT;
	(void)snprintf(input.text, sizeof(input.text), "%s", event->text);
	input.begin = event->begin;
	input.end = event->end;
	input.before = event->before;
	input.after = event->after;

	/* The places in a composed text stay within what is kept of it. */
	length = strlen(input.text);
	if (input.begin > (int32_t)length)
		input.begin = (int32_t)length;
	if (input.end > (int32_t)length)
		input.end = (int32_t)length;

	/* While a text is composed, Enter is the field's. */
	if (event->type == SHELL_EVENT_TEXT_PREEDIT)
		find->composing = input.text[0] != '\0';
	if (event->type == SHELL_EVENT_TEXT_COMMIT)
		find->composing = 0;
	(void)kl_ui_text(find->ui, &input);

	/* Succeeded: the bar's. */
	find->stale = 1;
	return 1;
}

/* Takes the primary button's press and release on the bar; a press elsewhere gives the keyboard back. */
static int
find_button(
	struct shell_find *find,
	const struct shell_event *event,
	int held,
	uint64_t now_ms)
{
	int inside;
	int changed;

	/* A release ends the bar's own press, wherever it is. */
	inside = shell_find_at(find, event->x, event->y);
	if (!event->pressed) {
		if (event->button == SHELL_BUTTON_LEFT && find->pressed) {
			find_point(find, event->x, event->y);
			changed = kl_ui_pointer_button(find->ui, 0, now_ms * 1000U);
			if (changed)
				find->stale = 1;
			find->pressed = 0;
			find_keep_focus(find);
			return 1;
		}

		/* The end of a press begun on the page is the page's. */
		if (held)
			return 0;
		return inside;
	}

	/* A press on the page's drag is the page's. */
	if (held)
		return 0;
	if (!inside) {
		shell_find_let_go(find);
		return 0;
	}
	if (event->button != SHELL_BUTTON_LEFT)
		return 1;

	/* The primary button on the bar takes the keyboard. */
	find_point(find, event->x, event->y);
	changed = kl_ui_pointer_button(find->ui, 1, now_ms * 1000U);
	if (changed)
		find->stale = 1;
	find->pressed = 1;
	find->focused = 1;
	find_keep_focus(find);
	find->stale = 1;

	/* Succeeded: taken. */
	return 1;
}

/* Takes the pointer's motion over the bar, and tells it when it leaves the bar. */
static int
find_motion(
	struct shell_find *find,
	const struct shell_event *event,
	int held)
{
	int inside;
	int changed;

	/* A drag of the page's passes over the bar. */
	if (held && !find->pressed)
		return 0;

	/* Over the bar, or dragging from it. */
	inside = shell_find_at(find, event->x, event->y);
	if (inside || find->pressed) {
		find_point(find, event->x, event->y);
		find->pointed = 1;
		return 1;
	}

	/* Off it again: nothing stays lit. */
	if (find->pointed) {
		changed = kl_ui_pointer_leave(find->ui);
		if (changed)
			find->stale = 1;
		find->pointed = 0;
		find->stale = 1;
	}

	/* The page's. */
	return 0;
}

/* Tells the widgets where the pointer is, in the bar's units. */
static void
find_point(
	struct shell_find *find,
	int x,
	int y)
{
	double left;
	double unit_x;
	double unit_y;
	int changed;

	left = (double)find->window_width - (double)find->pixel_width;
	unit_x = ((double)x - left) * 96.0 / (double)find->scale;
	unit_y = ((double)y - (double)find->top) * 96.0 / (double)find->scale;
	changed = kl_ui_pointer_motion(find->ui, unit_x, unit_y);
	if (changed)
		find->stale = 1;
}

/* Takes the bar's picture off the frames, if one is on them. */
static void
find_hide(
	struct shell_find *find,
	struct shell_render *render)
{
	if (!find->shown)
		return;
	shell_render_bar(render, NULL, 0U, 0U);
	find->shown = 0;
	find->pointed = 0;
	find->pressed = 0;
	find->moving = 0;
	printf("ZBROWSER FIND hidden\n");
	fflush(stdout);
}

/* Draws the bar into its memory, takes what its widgets report, and gives the picture to the drawing thread. */
static void
find_draw(
	struct shell_find *find,
	struct kl_text *text,
	struct shell_render *render,
	uint64_t now_ms)
{
	const struct kl_theme *theme;
	struct shell_find_page *page;
	struct find_places places;
	struct kl_canvas canvas;
	struct kl_style style;
	struct kl_event event;
	struct kl_rect rect;
	struct kl_rect whole;
	uint32_t *pixels;
	unsigned changes;
	unsigned flags;
	size_t count;
	int room;
	int width;
	int clicked;
	int refocus;
	int nothing;
	int taken;
	int error;

	/* The bar's width in units, and its size in pixels. */
	page = find->page;
	room = (int)((uint64_t)find->window_width * 96U / find->scale);
	width = room < FIND_WIDTH ? room : FIND_WIDTH;
	if (width <= 0)
		return;
	find->pixel_width = (int)(((uint64_t)width * find->scale + 95U) / 96U);
	if (find->pixel_width > (int)find->window_width)
		find->pixel_width = (int)find->window_width;
	find->pixel_height = (int)(((uint64_t)FIND_HEIGHT * find->scale + 95U) / 96U);

	/* Memory for it. */
	count = (size_t)find->pixel_width * (size_t)find->pixel_height;
	if (count > find->pixel_count) {
		pixels = realloc(find->pixels, count * sizeof(uint32_t));
		if (pixels == NULL) {
			printf("ZBROWSER ERROR find-draw error=%d\n", ENOMEM);
			fflush(stdout);
			return;
		}
		find->pixels = pixels;
		find->pixel_count = count;
	}

	/* The canvas over it. */
	error = kl_canvas_init(&canvas, find->pixels, (size_t)find->pixel_width, find->pixel_width, find->pixel_height);
	if (error != 0) {
		printf("ZBROWSER ERROR find-draw error=%d\n", error);
		fflush(stdout);
		return;
	}
	kl_canvas_set_scale(&canvas, find->scale);
	theme = kl_theme_default();
	memset(&style, 0, sizeof(style));
	style.canvas = &canvas;
	style.text = text;
	style.theme = theme;

	/* Its ground: opaque (it is copied over the page), with its edge. */
	rect.x = 0;
	rect.y = 0;
	rect.width = find->pixel_width;
	rect.height = find->pixel_height;
	kl_canvas_logical(&canvas, &rect, &whole);
	kl_canvas_fill(&canvas, &whole, theme->panel | 0xff000000U);
	kl_canvas_round_border(&canvas, 0.5f, 0.5f, (float)width - 1.0f, (float)FIND_HEIGHT - 1.0f, 0.0f, 1.0f, theme->panel_edge);

	/* The parts, which tell what the input since the last drawing did. */
	find_layout(&places, width);
	kl_ui_begin(find->ui, now_ms * 1000U);
	refocus = 0;
	changes = 0U;
	if (places.field.width > 0)
		changes = kl_field(find->ui, &style, FIND_FIELD, &places.field, &page->field, kl_tr(FIND_PLACEHOLDER));
	if ((changes & KL_FIELD_CHANGED) != 0U)
		find->words = 1;
	if ((changes & KL_FIELD_SUBMITTED) != 0U) {
		find->steps++;
		refocus = 1;
	}
	if ((changes & KL_FIELD_CANCELLED) != 0U)
		find->shut = 1;
	find_draw_count(find, &canvas, text, theme, &places.count);

	/* Aa: compare the letters as typed. */
	if (places.match_case.width > 0) {
		flags = page->match_case ? KL_BUTTON_PRIMARY : 0U;
		clicked = kl_button(find->ui, &style, FIND_CASE, &places.match_case, "Aa", flags);
		if (clicked) {
			page->match_case = !page->match_case;
			find->words = 1;
			refocus = 1;
		}
	}

	/* The arrows, faded with nothing to step to. */
	if (places.next.width > 0) {
		nothing = page->field.length == 0U || (page->told && page->found.done && page->found.count == 0U);
		flags = KL_BUTTON_QUIET;
		if (nothing)
			flags |= KL_BUTTON_DISABLED;
		clicked = kl_icon_button(find->ui, &style, FIND_PREVIOUS, 0U, &places.previous, KL_ICON_UP, FIND_ICON, flags);
		if (clicked) {
			find->steps--;
			refocus = 1;
		}
		clicked = kl_icon_button(find->ui, &style, FIND_NEXT, 0U, &places.next, KL_ICON_DOWN, FIND_ICON, flags);
		if (clicked) {
			find->steps++;
			refocus = 1;
		}
	}

	/* The x. */
	clicked = kl_icon_button(find->ui, &style, FIND_CLOSE, 0U, &places.close, KL_ICON_CLOSE, FIND_ICON, KL_BUTTON_QUIET);
	if (clicked)
		find->shut = 1;
	find->moving = kl_ui_end(find->ui, now_ms * 1000U);
	kl_canvas_release(&canvas);

	/* Esc with the focus on a button is not the button's: it closes too. */
	for (;;) {
		taken = kl_ui_take(find->ui, &event);
		if (!taken)
			break;
		if (event.kind == KL_EVENT_KEY && event.code == KL_KEY_ESC)
			find->shut = 1;
	}

	/* Enter can follow a button: the field takes the keyboard back. */
	if (refocus && !find->shut) {
		kl_ui_set_focus(find->ui, FIND_FIELD, 0U);
		find->stale = 1;
	}

	/* The picture, to the drawing thread. */
	shell_render_bar(render, find->pixels, (uint32_t)find->pixel_width, (uint32_t)find->pixel_height);
	find->shown = 1;
}

/* Places the parts in a bar of a width, leaving out the count, then Aa, then the arrows, while the field is narrow. */
static void
find_layout(
	struct find_places *places,
	int width)
{
	int parts;

	for (parts = FIND_PARTS_ALL; parts > FIND_PARTS_NONE; parts--) {
		find_place(places, width, parts);
		if (places->field.width >= FIND_FIELD_MIN)
			return;
	}
	find_place(places, width, FIND_PARTS_NONE);
}

/* Places the parts from the right, the field taking the rest. */
static void
find_place(
	struct find_places *places,
	int width,
	int parts)
{
	int right;

	memset(places, 0, sizeof(*places));

	/* The x at the right edge. */
	right = width - FIND_PAD;
	places->close.x = right - FIND_BUTTON;
	places->close.width = FIND_BUTTON;
	right -= FIND_BUTTON + FIND_CLOSE_GAP;

	/* The arrows. */
	if (parts >= FIND_PARTS_ARROWS) {
		places->next.x = right - FIND_BUTTON;
		places->next.width = FIND_BUTTON;
		right -= FIND_BUTTON;
		places->previous.x = right - FIND_BUTTON;
		places->previous.width = FIND_BUTTON;
		right -= FIND_BUTTON + FIND_GAP;
	}

	/* Aa. */
	if (parts >= FIND_PARTS_CASE) {
		places->match_case.x = right - FIND_CASE_WIDTH;
		places->match_case.width = FIND_CASE_WIDTH;
		right -= FIND_CASE_WIDTH + FIND_GAP;
	}

	/* The count. */
	if (parts >= FIND_PARTS_ALL) {
		places->count.x = right - FIND_COUNT_WIDTH;
		places->count.width = FIND_COUNT_WIDTH;
		right -= FIND_COUNT_WIDTH;
	}

	/* The field, from the left edge. */
	places->field.x = FIND_PAD;
	places->field.width = right - FIND_PAD;
	if (places->field.width < 0)
		places->field.width = 0;

	/* All stand on the bar's middle line. */
	places->field.y = places->count.y = places->match_case.y = FIND_PAD;
	places->previous.y = places->next.y = places->close.y = FIND_PAD;
	places->field.height = places->count.height = places->match_case.height = FIND_CONTROL;
	places->previous.height = places->next.height = places->close.height = FIND_CONTROL;
}

/* Writes which place is marked of how many, at the right of its room. */
static void
find_draw_count(
	struct shell_find *find,
	struct kl_canvas *canvas,
	struct kl_text *text,
	const struct kl_theme *theme,
	const struct kl_rect *rect)
{
	const struct shell_find_page *page;
	struct kl_text_line line;
	char words[48];
	kl_color color;
	size_t length;
	int width;
	int x;
	int baseline;

	/* Nothing without words, before anything was told, or with no room. */
	page = find->page;
	if (rect->width <= 0 || page->field.length == 0U || !page->told)
		return;

	/* Still looking, nothing, or the place of how many. */
	color = theme->text_secondary;
	if (!page->found.done) {
		(void)snprintf(words, sizeof(words), "%u...", page->found.count);
	} else if (page->found.count == 0U) {
		(void)snprintf(words, sizeof(words), "0 / 0");
		color = theme->bad;
	} else if (page->found.capped) {
		(void)snprintf(words, sizeof(words), "%u / %u+", page->found.current, page->found.count);
	} else {
		(void)snprintf(words, sizeof(words), "%u / %u", page->found.current, page->found.count);
	}

	/* At the right, with a little room, in the middle of the height. */
	length = strlen(words);
	width = kl_text_width(text, words, length, theme->text_small, 0);
	x = rect->x + rect->width - FIND_COUNT_PAD - width;
	if (x < rect->x)
		x = rect->x;
	kl_text_metrics(text, theme->text_small, &line);
	baseline = rect->y + (rect->height - line.height) / 2 + line.ascent;
	(void)kl_text_draw_fit(text, canvas, x, baseline, words, theme->text_small, 0, rect->x + rect->width - x, color);
}
