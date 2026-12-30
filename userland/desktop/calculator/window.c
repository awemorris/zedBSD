/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The calculator's window: its kl_window and frames (on glass where the
 * compositor has it), and its input.  A finger or the mouse on a key belongs
 * to the keypad; every other one belongs to the widgets, which scroll the
 * expression and put the caret where it is pressed.  A long press or the
 * right button on the upper card opens the context menu.  What is typed, the
 * expression and the answers never go to a log.
 */

#include "window.h"

#include "input.h"
#include "menu.h"
#include "paste.h"
#include "view.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The window's size at 100 % and its title. */
#define WINDOW_WIDTH		360U
#define WINDOW_HEIGHT		540U
#define WINDOW_TITLE		"Calculator"

/* The wait between moving frames, and until a finger's press is a long one. */
#define WINDOW_MOVING_MS	10
#define WINDOW_PRESS_US		600000U

/* The cards' glass panels. */
#define WINDOW_PANELS		2U

/* The most bytes a paste is read as; a text that fills the room is not read. */
#define WINDOW_PASTE_ROOM	4097U

/* The setting that keeps the angle's unit: 0 for degrees, 1 for radians. */
#define WINDOW_ANGLE_KEY	"calculator.angle"

/* The evdev codes of the letters of the shortcuts, for a compositor without the System Menu. */
#define WINDOW_KEY_Q		16U
#define WINDOW_KEY_Z		44U
#define WINDOW_KEY_C		46U
#define WINDOW_KEY_V		47U

/* The room of an expression with its answer. */
#define WINDOW_COPY_ROOM	(CALC_EXPRESSION_ROOM + CALC_ANSWER_ROOM + 4U)

/*
 * The window: its kl_window, widgets, view and calculator, the frame's pixels
 * and their size, and whether a frame is due.
 */
struct calc_window {
	struct kl_window *window;
	struct kl_ui *ui;
	struct kl_canvas canvas;
	int canvas_made;
	struct kl_style style;
	struct calc_view view;
	int view_made;
	struct calc_engine engine;
	uint32_t *pixels;
	uint32_t width;
	uint32_t height;
	uint32_t logical_width;
	uint32_t logical_height;
	unsigned scale;
	int pointer_held;		/* The mouse's press went to the widgets. */
	uint64_t press_due_us;		/* When a finger still down is a long press; 0 for none. */
	int dirty;
	int moving;
	int resized;
	int present_busy;		/* The last frame was not shown: the compositor read every buffer. */
	int glass_decided;
	int ended;
	char copy[WINDOW_COPY_ROOM];
	char paste[WINDOW_PASTE_ROOM];
};

static void window_destroy(struct calc_window *w);
static void window_motion(struct calc_window *w, const struct kl_window_event *event);
static void window_button(struct calc_app *app, const struct kl_window_event *event);
static void window_touch(struct calc_app *app, const struct kl_window_event *event);
static void window_axis(struct calc_window *w, const struct kl_window_event *event);
static void window_key(struct calc_app *app, const struct kl_window_event *event);
static void window_control_key(struct calc_app *app, const struct kl_window_event *event);
static int window_focus_key(struct calc_window *w, const struct kl_window_event *event);
static int window_edit_key(struct calc_window *w, const struct kl_window_event *event);
static void window_action(struct calc_app *app, uint32_t action);
static void window_press_key(struct calc_window *w, enum calc_key key);
static void window_set_unit(struct calc_app *app, enum number_angle unit);
static void window_copy_answer(struct calc_window *w);
static void window_copy_expression(struct calc_window *w);
static void window_paste(struct calc_window *w);
static void window_message(struct calc_window *w, const char *words);
static int window_keypad_holds(const struct calc_keypad *keypad, int32_t id);
static void window_resize(struct calc_window *w);
static void window_frame(struct calc_window *w, uint64_t now_us);
static void window_glass(struct calc_window *w);
static void window_present(struct calc_window *w);
static void window_long_presses(struct calc_window *w);
static void window_context(struct calc_window *w, int x, int y);
static int window_sooner(int wait, int other);
static double window_units(unsigned scale, double pixels);
static int window_pixel(int units, unsigned scale);

/*
 * Opens the window, with an empty calculator in the unit last chosen.
 */
int
calc_window_open(
	struct calc_app *app)
{
	struct calc_window *w;
	struct kl_window_options options;
	const char *language;
	int radians;
	int error;

	w = (struct calc_window *)calloc(1U, sizeof(*w));
	if (w == NULL)
		return ENOMEM;

	/* The view and the calculator. */
	error = calc_view_init(&w->view);
	if (error != 0) {
		free(w);
		return error;
	}
	w->view_made = 1;
	language = kl_tr_language();
	w->view.locale = calc_locale_of(language);
	calc_engine_init(&w->engine);
	radians = 0;
	if (app->own != NULL)
		radians = kl_settings_get_int(app->own, WINDOW_ANGLE_KEY, 0);
	if (radians == 1)
		calc_engine_set_unit(&w->engine, NUMBER_RADIANS);

	/* The widgets' input. */
	w->ui = kl_ui_create();
	if (w->ui == NULL) {
		window_destroy(w);
		return ENOMEM;
	}

	/* The window, drawn at the compositor's scale and paced by it. */
	memset(&options, 0, sizeof(options));
	options.application = "calculator";
	options.title = WINDOW_TITLE;
	options.width = WINDOW_WIDTH;
	options.height = WINDOW_HEIGHT;
	options.present = KL_PRESENT_VULKAN;
	errno = 0;
	w->window = kl_app_window_create(app->app, &options);
	if (w->window == NULL) {
		error = errno != 0 ? errno : EIO;
		window_destroy(w);
		return error;
	}
	(void)kl_window_follow_scale(w->window);
	w->scale = kl_window_scale(w->window);
	if (w->scale == 0U)
		w->scale = KL_SCALE_BASE;
	kl_ui_set_scale(w->ui, w->scale);
	(void)kl_window_set_pacing(w->window, KL_PACING_MOTION | KL_PACING_FRAME, 0U);

	/* The style and the first frame's pixels. */
	w->style.text = &app->text;
	w->style.theme = kl_theme_default();
	window_resize(w);
	if (w->pixels == NULL) {
		window_destroy(w);
		return ENOMEM;
	}

	/* The menus; without them the keys do the same. */
	error = calc_menu_send(w->window);
	if (error != 0)
		fprintf(stderr, "calculator: the menu could not be made: %s\n", strerror(error));
	calc_menu_states(w->window, &w->engine);

	/* Succeeded: the window is drawn next. */
	app->window = w;
	return 0;
}

/*
 * Closes the window and lets go of what it holds.
 */
void
calc_window_close(
	struct calc_app *app)
{
	if (app->window == NULL)
		return;
	window_destroy(app->window);
	app->window = NULL;
}

/*
 * Takes one input of the window.
 */
void
calc_window_event(
	struct calc_app *app,
	const struct kl_window_event *event)
{
	struct calc_window *w;
	unsigned scale;

	w = app->window;
	if (w == NULL)
		return;

	/* Any input but a motion may change what is shown. */
	if (event->kind != KL_WINDOW_MOTION)
		w->dirty = 1;

	switch (event->kind) {
	case KL_WINDOW_MOTION:
		window_motion(w, event);
		break;
	case KL_WINDOW_BUTTON:
		window_button(app, event);
		break;
	case KL_WINDOW_LEAVE:
		w->view.keypad.hover = CALC_KEY_NONE;
		(void)kl_ui_pointer_leave(w->ui);
		break;
	case KL_WINDOW_FOCUS:
		w->view.active = event->pressed;
		if (event->pressed == 0) {
			calc_keypad_cancel(&w->view.keypad);
			w->press_due_us = 0U;
		}
		break;
	case KL_WINDOW_TOUCH_DOWN:
	case KL_WINDOW_TOUCH_MOTION:
	case KL_WINDOW_TOUCH_UP:
	case KL_WINDOW_TOUCH_CANCEL:
		window_touch(app, event);
		break;
	case KL_WINDOW_AXIS:
	case KL_WINDOW_AXIS_STOP:
		window_axis(w, event);
		break;
	case KL_WINDOW_KEY:
		window_key(app, event);
		break;
	case KL_WINDOW_ACTION:
		window_action(app, event->code);
		break;
	case KL_WINDOW_RESIZE:
		w->resized = 1;
		break;
	case KL_WINDOW_SCALE:
		/* The widgets and the canvas at the new scale. */
		scale = kl_window_scale(w->window);
		if (scale == 0U)
			scale = KL_SCALE_BASE;
		w->scale = scale;
		kl_ui_set_scale(w->ui, scale);
		w->resized = 1;
		break;
	case KL_WINDOW_CLOSE:
		w->ended = 1;
		break;
	default:
		break;
	}

	calc_menu_states(w->window, &w->engine);
}

/*
 * Enters a held key again when it is time, and draws the window when it
 * changed.
 */
void
calc_window_draw(
	struct calc_app *app)
{
	struct calc_window *w;
	enum calc_key key;
	uint64_t now;
	int waiting;
	int pace;

	w = app->window;
	if (w == NULL || w->ended != 0)
		return;
	now = kl_clock_us();

	/* A held Backspace, a long press due, and a message's end. */
	key = calc_keypad_repeat(&w->view.keypad, now);
	if (key != CALC_KEY_NONE) {
		window_press_key(w, key);
		calc_menu_states(w->window, &w->engine);
		w->dirty = 1;
	}
	if (w->press_due_us != 0U && now >= w->press_due_us) {
		w->press_due_us = 0U;
		w->dirty = 1;
	}
	waiting = calc_view_wait(&w->view, now);
	if (waiting == 0)
		w->dirty = 1;

	/* A new size first. */
	if (w->resized != 0) {
		w->resized = 0;
		window_resize(w);
	}
	if (w->pixels == NULL || (w->dirty == 0 && w->moving == 0))
		return;

	/* A frame once the compositor took the last one. */
	pace = kl_window_frame_wait(w->window, now);
	if (pace != 0)
		return;
	window_frame(w, now);
}

/*
 * Tells how long the program may wait for input (ms), or -1 for until it
 * comes.
 */
int
calc_window_wait(
	const struct calc_app *app)
{
	const struct calc_window *w;
	uint64_t now;
	uint64_t left;
	int wait;
	int other;
	int pace;

	w = app->window;
	if (w == NULL || w->pixels == NULL)
		return -1;
	if (w->resized != 0)
		return 0;
	now = kl_clock_us();
	wait = -1;

	/* A frame due: after the compositor's answer, at once, or when it moves on. */
	if (w->dirty != 0 || w->moving != 0) {
		pace = kl_window_frame_wait(w->window, now);
		if (pace != 0)
			wait = pace;
		else if (w->present_busy == 0 && w->dirty != 0)
			return 0;
		else
			wait = WINDOW_MOVING_MS;
	}

	/* The message's end, a held key, and a long press; an end already due waits for the frame that draws it. */
	other = calc_view_wait(&w->view, now);
	if (other == 0 && w->dirty != 0)
		other = -1;
	wait = window_sooner(wait, other);
	other = calc_keypad_wait(&w->view.keypad, now);
	wait = window_sooner(wait, other);
	if (w->press_due_us != 0U) {
		left = 0U;
		if (w->press_due_us > now)
			left = (w->press_due_us - now + 999U) / 1000U;
		wait = window_sooner(wait, (int)left);
	}

	/* Succeeded: the soonest, or -1. */
	return wait;
}

/*
 * Draws everything again, with the words and signs of a new language when
 * words is set.
 */
void
calc_window_mark(
	struct calc_app *app,
	int words)
{
	struct calc_window *w;
	const char *language;
	int error;

	w = app->window;
	if (w == NULL)
		return;
	w->dirty = 1;
	if (words == 0)
		return;

	/* The point and the group mark of the language, and its menus. */
	language = kl_tr_language();
	w->view.locale = calc_locale_of(language);
	error = calc_menu_send(w->window);
	if (error != 0)
		fprintf(stderr, "calculator: the menu could not be made: %s\n", strerror(error));
	calc_menu_states(w->window, &w->engine);
}

/*
 * Tells whether the window was asked to close.
 */
int
calc_window_ended(
	const struct calc_app *app)
{
	if (app->window == NULL)
		return 1;

	/* Succeeded: what the input asked. */
	return app->window->ended;
}

/* Frees what the window holds, and its record. */
static void
window_destroy(
	struct calc_window *w)
{
	/* A window not fully opened lacks some parts. */
	if (w->window != NULL)
		(void)kl_window_set_menu(w->window, NULL, 0U);
	if (w->view_made != 0)
		calc_view_release(&w->view);
	if (w->ui != NULL)
		kl_ui_destroy(w->ui);
	if (w->canvas_made != 0)
		kl_canvas_release(&w->canvas);
	free(w->pixels);
	if (w->window != NULL)
		kl_window_close(w->window);
	free(w);
}

/* The pointer moved: over the keys, or for the widgets. */
static void
window_motion(
	struct calc_window *w,
	const struct kl_window_event *event)
{
	double x;
	double y;
	int changed;
	int held;

	x = window_units(w->scale, event->x);
	y = window_units(w->scale, event->y);
	changed = calc_keypad_motion(&w->view.keypad, &w->view.layout, CALC_CONTACT_MOUSE, x, y);
	if (changed != 0)
		w->dirty = 1;

	/* A key held by the mouse is the keypad's alone. */
	held = window_keypad_holds(&w->view.keypad, CALC_CONTACT_MOUSE);
	if (held != 0)
		return;
	changed = kl_ui_pointer_motion(w->ui, x, y);
	if (changed != 0 || w->pointer_held != 0)
		w->dirty = 1;
}

/* A mouse button: the left one presses keys or widgets, the right one opens the menu. */
static void
window_button(
	struct calc_app *app,
	const struct kl_window_event *event)
{
	struct calc_window *w;
	enum calc_key key;
	double x;
	double y;
	int took;
	int held;

	w = app->window;
	x = window_units(w->scale, event->x);
	y = window_units(w->scale, event->y);
	if (event->code == KL_BUTTON_RIGHT) {
		if (event->pressed != 0)
			window_context(w, (int)event->x, (int)event->y);
		return;
	}
	if (event->code != KL_BUTTON_LEFT)
		return;

	/* A press goes to the keypad first. */
	if (event->pressed != 0) {
		(void)kl_ui_pointer_motion(w->ui, x, y);
		took = calc_keypad_down(&w->view.keypad, &w->view.layout, CALC_CONTACT_MOUSE, x, y, event->arrival_us);
		if (took != 0)
			return;
		(void)kl_ui_pointer_button(w->ui, 1, event->arrival_us);
		w->pointer_held = 1;
		return;
	}

	/* A release goes where its press went. */
	held = window_keypad_holds(&w->view.keypad, CALC_CONTACT_MOUSE);
	if (held != 0) {
		key = calc_keypad_up(&w->view.keypad, &w->view.layout, CALC_CONTACT_MOUSE, x, y, &took);
		window_press_key(w, key);
		return;
	}
	if (w->pointer_held != 0) {
		(void)kl_ui_pointer_button(w->ui, 0, event->arrival_us);
		w->pointer_held = 0;
	}
}

/* A finger: on a key the keypad's for as long as it is down, else the widgets'. */
static void
window_touch(
	struct calc_app *app,
	const struct kl_window_event *event)
{
	struct calc_window *w;
	enum calc_key key;
	double x;
	double y;
	int took;
	int held;

	w = app->window;
	x = window_units(w->scale, event->x);
	y = window_units(w->scale, event->y);
	if (event->kind == KL_WINDOW_TOUCH_CANCEL) {
		calc_keypad_cancel(&w->view.keypad);
		(void)kl_ui_touch_cancel(w->ui, event->arrival_us);
		w->press_due_us = 0U;
		return;
	}
	if (event->kind == KL_WINDOW_TOUCH_DOWN) {
		took = calc_keypad_down(&w->view.keypad, &w->view.layout, event->id, x, y, event->arrival_us);
		if (took != 0)
			return;
		(void)kl_ui_touch_down(w->ui, event->id, event->time_us, event->arrival_us, x, y);
		w->press_due_us = kl_clock_us() + WINDOW_PRESS_US;
		return;
	}

	/* The rest of the finger's life goes where its press went. */
	held = window_keypad_holds(&w->view.keypad, event->id);
	if (event->kind == KL_WINDOW_TOUCH_MOTION) {
		if (held != 0)
			(void)calc_keypad_motion(&w->view.keypad, &w->view.layout, event->id, x, y);
		else
			(void)kl_ui_touch_motion(w->ui, event->id, event->time_us, event->arrival_us, x, y);
		return;
	}
	if (held != 0) {
		key = calc_keypad_up(&w->view.keypad, &w->view.layout, event->id, x, y, &took);
		window_press_key(w, key);
		return;
	}
	w->press_due_us = 0U;
	(void)kl_ui_touch_up(w->ui, event->id, event->time_us, event->arrival_us);
}

/* The wheel and a touch pad scroll the expression. */
static void
window_axis(
	struct calc_window *w,
	const struct kl_window_event *event)
{
	struct kl_window_event units;

	units = *event;
	units.x = window_units(w->scale, event->x);
	units.y = window_units(w->scale, event->y);
	units.dx = window_units(w->scale, event->dx);
	units.dy = window_units(w->scale, event->dy);
	(void)kl_ui_axis(w->ui, &units);
}

/* A key pressed: a shortcut, the keypad's focus, an edit, or what it types. */
static void
window_key(
	struct calc_app *app,
	const struct kl_window_event *event)
{
	struct calc_window *w;
	struct calc_keypad *keypad;
	int handled;
	unsigned char first;

	/* Releases mean nothing, and a held Enter or Escape acts once. */
	if (event->pressed == 0)
		return;
	if (event->repeated != 0 &&
	    (event->code == KL_KEY_ENTER || event->code == KL_KEY_KPENTER || event->code == KL_KEY_ESC))
		return;

	w = app->window;
	if ((event->modifiers & KL_MOD_CTRL) != 0U) {
		window_control_key(app, event);
		return;
	}
	if ((event->modifiers & (KL_MOD_ALT | KL_MOD_SUPER)) != 0U)
		return;

	/* Tab puts the focus on the keys, Shift+Tab takes it away. */
	keypad = &w->view.keypad;
	if (event->code == KL_KEY_TAB) {
		if ((event->modifiers & KL_MOD_SHIFT) != 0U)
			keypad->focus = CALC_KEY_NONE;
		else
			calc_keypad_focus_move(keypad, &w->view.layout, 0, 0);
		return;
	}
	if (keypad->focus != CALC_KEY_NONE) {
		handled = window_focus_key(w, event);
		if (handled != 0)
			return;
	}
	handled = window_edit_key(w, event);
	if (handled != 0)
		return;

	/* A character typed takes the focus off the keys. */
	first = (unsigned char)event->text[0];
	if (first < 0x20U || first == 0x7fU)
		return;
	keypad->focus = CALC_KEY_NONE;
	(void)calc_input_text(&w->engine, event->text);
}

/* The shortcuts, for a compositor without the System Menu. */
static void
window_control_key(
	struct calc_app *app,
	const struct kl_window_event *event)
{
	unsigned shift;

	shift = event->modifiers & KL_MOD_SHIFT;
	switch (event->code) {
	case WINDOW_KEY_C:
		if (shift != 0U)
			window_action(app, CALC_ACTION_COPY_EXPRESSION);
		else
			window_action(app, CALC_ACTION_COPY);
		break;
	case WINDOW_KEY_V:
		window_action(app, CALC_ACTION_PASTE);
		break;
	case WINDOW_KEY_Z:
		if (shift != 0U)
			window_action(app, CALC_ACTION_REDO);
		else
			window_action(app, CALC_ACTION_UNDO);
		break;
	case WINDOW_KEY_Q:
		window_action(app, CALC_ACTION_QUIT);
		break;
	default:
		break;
	}
}

/* With the focus on a key: the arrows move it, Enter and Space press it, Escape takes it away. */
static int
window_focus_key(
	struct calc_window *w,
	const struct kl_window_event *event)
{
	struct calc_keypad *keypad;

	keypad = &w->view.keypad;
	switch (event->code) {
	case KL_KEY_LEFT:
		calc_keypad_focus_move(keypad, &w->view.layout, -1, 0);
		return 1;
	case KL_KEY_RIGHT:
		calc_keypad_focus_move(keypad, &w->view.layout, 1, 0);
		return 1;
	case KL_KEY_UP:
		calc_keypad_focus_move(keypad, &w->view.layout, 0, -1);
		return 1;
	case KL_KEY_DOWN:
		calc_keypad_focus_move(keypad, &w->view.layout, 0, 1);
		return 1;
	case KL_KEY_ENTER:
	case KL_KEY_KPENTER:
	case KL_KEY_SPACE:
		window_press_key(w, keypad->focus);
		return 1;
	case KL_KEY_ESC:
		keypad->focus = CALC_KEY_NONE;
		return 1;
	default:
		break;
	}

	/* Succeeded: the key is not the focus's. */
	return 0;
}

/* The keys that act on the expression itself.  Returns 1 when the key was one. */
static int
window_edit_key(
	struct calc_window *w,
	const struct kl_window_event *event)
{
	int caret;

	caret = w->engine.expression.caret;
	switch (event->code) {
	case KL_KEY_ENTER:
	case KL_KEY_KPENTER:
		(void)calc_input_text(&w->engine, "=");
		return 1;
	case KL_KEY_BACKSPACE:
		window_press_key(w, CALC_KEY_DELETE);
		return 1;
	case KL_KEY_DELETE:
		(void)calc_engine_delete_after(&w->engine);
		return 1;
	case KL_KEY_ESC:
		window_press_key(w, CALC_KEY_CLEAR);
		return 1;
	case KL_KEY_LEFT:
		(void)calc_engine_set_caret(&w->engine, caret - 1);
		return 1;
	case KL_KEY_RIGHT:
		(void)calc_engine_set_caret(&w->engine, caret + 1);
		return 1;
	case KL_KEY_HOME:
		(void)calc_engine_set_caret(&w->engine, 0);
		return 1;
	case KL_KEY_END:
		(void)calc_engine_set_caret(&w->engine, w->engine.expression.count);
		return 1;
	default:
		break;
	}

	/* Succeeded: the key types, or nothing. */
	return 0;
}

/* Does what a menu item or a shortcut chose. */
static void
window_action(
	struct calc_app *app,
	uint32_t action)
{
	struct calc_window *w;

	w = app->window;
	switch (action) {
	case CALC_ACTION_QUIT:
		w->ended = 1;
		break;
	case CALC_ACTION_UNDO:
		(void)calc_engine_undo(&w->engine);
		break;
	case CALC_ACTION_REDO:
		(void)calc_engine_redo(&w->engine);
		break;
	case CALC_ACTION_COPY:
		window_copy_answer(w);
		break;
	case CALC_ACTION_COPY_EXPRESSION:
		window_copy_expression(w);
		break;
	case CALC_ACTION_PASTE:
		window_paste(w);
		break;
	case CALC_ACTION_CLEAR:
		(void)calc_engine_clear(&w->engine);
		break;
	case CALC_ACTION_DEGREES:
		window_set_unit(app, NUMBER_DEGREES);
		break;
	case CALC_ACTION_RADIANS:
		window_set_unit(app, NUMBER_RADIANS);
		break;
	default:
		break;
	}
}

/* Enters a key of the keypad. */
static void
window_press_key(
	struct calc_window *w,
	enum calc_key key)
{
	if (key == CALC_KEY_NONE)
		return;
	(void)calc_input_key(&w->engine, key);
}

/* Counts angles in a unit, and keeps the choice for the next time. */
static void
window_set_unit(
	struct calc_app *app,
	enum number_angle unit)
{
	struct calc_window *w;
	int radians;
	int error;

	w = app->window;
	calc_engine_set_unit(&w->engine, unit);
	if (app->own == NULL)
		return;
	radians = 0;
	if (unit == NUMBER_RADIANS)
		radians = 1;
	error = kl_settings_set_int(app->own, WINDOW_ANGLE_KEY, radians, NULL);
	if (error != 0)
		fprintf(stderr, "calculator: the angle's unit could not be saved: %s\n", strerror(error));
}

/* Copies the answer, or the answer so far. */
static void
window_copy_answer(
	struct calc_window *w)
{
	const struct number *number;
	size_t length;

	number = NULL;
	if (w->engine.answered != 0)
		number = &w->engine.answer;
	else if (w->engine.has_live != 0)
		number = &w->engine.live;
	if (number == NULL) {
		window_message(w, "Nothing to copy");
		return;
	}

	length = calc_format_answer(number, w->view.locale, CALC_FORM_COPY, CALC_SHOWN_DIGITS, w->copy, sizeof(w->copy));
	kl_window_copy(w->window, w->copy, length);
}

/* Copies the expression, with "=" and its answer once it has one. */
static void
window_copy_expression(
	struct calc_window *w)
{
	char answer[CALC_ANSWER_ROOM];
	size_t length;
	size_t answered;

	if (w->engine.expression.count == 0) {
		window_message(w, "Nothing to copy");
		return;
	}
	length = calc_format_copy(&w->engine.expression, w->view.locale, w->copy, sizeof(w->copy));
	if (w->engine.answered != 0) {
		answered = calc_format_answer(&w->engine.answer, w->view.locale, CALC_FORM_COPY, CALC_SHOWN_DIGITS, answer, sizeof(answer));
		memcpy(w->copy + length, " = ", 3U);
		length += 3U;
		memcpy(w->copy + length, answer, answered);
		length += answered;
		w->copy[length] = '\0';
	}
	kl_window_copy(w->window, w->copy, length);
}

/* Reads the clipboard's text into the expression. */
static void
window_paste(
	struct calc_window *w)
{
	size_t length;
	int taken;

	/* Nothing there, or more than a calculation could be. */
	length = kl_window_paste(w->window, w->paste, sizeof(w->paste));
	if (length == 0U || length >= sizeof(w->paste)) {
		window_message(w, "Nothing to paste");
		return;
	}
	taken = calc_engine_paste(&w->engine, w->paste, length, w->view.locale);
	if (taken == 0)
		window_message(w, "Not a calculation");
}

/* Says something over the display. */
static void
window_message(
	struct calc_window *w,
	const char *words)
{
	calc_view_message(&w->view, words, kl_clock_us());
	w->dirty = 1;
}

/* Tells whether a finger, or the mouse, holds a key. */
static int
window_keypad_holds(
	const struct calc_keypad *keypad,
	int32_t id)
{
	int i;

	for (i = 0; i < CALC_CONTACTS_MAX; i++) {
		if (keypad->contacts[i].used != 0 && keypad->contacts[i].id == id)
			return 1;
	}

	/* Succeeded: it holds none. */
	return 0;
}

/* Takes the window's size: the presenter's pixels and the canvas on them. */
static void
window_resize(
	struct calc_window *w)
{
	struct kl_rect pixels_rect;
	struct kl_rect units;
	uint32_t *pixels;
	int see_through;
	int error;

	/* The presenter at the window's size. */
	error = kl_window_present_resize(w->window, &w->width, &w->height);
	if (error != 0 || w->width == 0U || w->height == 0U)
		return;

	/* The compositor's glass, when the frames are blended by their alpha (decided at the first size). */
	if (w->glass_decided == 0) {
		w->glass_decided = 1;
		see_through = kl_window_see_through(w->window);
		if (see_through != 0)
			w->style.glass = 1;
	}

	/* A frame's pixels and the canvas on them, in place of the old ones. */
	if (w->canvas_made != 0)
		kl_canvas_release(&w->canvas);
	w->canvas_made = 0;
	free(w->pixels);
	w->pixels = NULL;
	pixels = (uint32_t *)malloc((size_t)w->width * (size_t)w->height * sizeof(*pixels));
	if (pixels == NULL)
		return;
	error = kl_canvas_init(&w->canvas, pixels, (size_t)w->width, (int)w->width, (int)w->height);
	if (error != 0) {
		free(pixels);
		return;
	}
	w->pixels = pixels;
	w->canvas_made = 1;
	w->style.canvas = &w->canvas;
	kl_canvas_set_scale(&w->canvas, w->scale);

	/* The canvas's size in units, which the view lays out in; laid out now so that input finds the keys. */
	pixels_rect.x = 0;
	pixels_rect.y = 0;
	pixels_rect.width = (int)w->width;
	pixels_rect.height = (int)w->height;
	kl_canvas_logical(&w->canvas, &pixels_rect, &units);
	w->logical_width = (uint32_t)units.width;
	w->logical_height = (uint32_t)units.height;
	calc_view_layout(&w->view, &w->style, units.width, units.height);
	w->dirty = 1;
}

/* Draws and shows one frame, and takes what the widgets left. */
static void
window_frame(
	struct calc_window *w,
	uint64_t now_us)
{
	w->dirty = 0;
	calc_view_layout(&w->view, &w->style, (int)w->logical_width, (int)w->logical_height);
	calc_view_draw(&w->view, w->ui, &w->style, &w->engine, now_us);
	w->moving = w->view.moving;
	if (w->view.changed != 0) {
		w->dirty = 1;
		calc_menu_states(w->window, &w->engine);
	}

	/* No text input: the on-screen keyboard and input methods stay away. */
	window_glass(w);
	window_present(w);
	window_long_presses(w);
}

/* Sets the frame's glass under the cards; a compositor without it leaves the window opaque from the next frame. */
static void
window_glass(
	struct calc_window *w)
{
	struct kl_glass_panel panels[WINDOW_PANELS];
	size_t count;
	size_t index;
	int error;

	/* An opaque window has none. */
	if (w->style.glass == 0)
		return;

	/* The view's cards, in pixels. */
	count = calc_view_panels(&w->view, panels, WINDOW_PANELS);
	for (index = 0U; index < count; index++) {
		panels[index].x = window_pixel(panels[index].x, w->scale);
		panels[index].y = window_pixel(panels[index].y, w->scale);
		panels[index].width = window_pixel(panels[index].width, w->scale);
		panels[index].height = window_pixel(panels[index].height, w->scale);
		panels[index].radius = window_pixel(panels[index].radius, w->scale);
	}

	error = kl_window_set_glass(w->window, panels, count);
	if (error != 0) {
		w->style.glass = 0;
		w->dirty = 1;
	}
}

/* Shows the whole frame. */
static void
window_present(
	struct calc_window *w)
{
	int error;

	/* A buffer still read by the compositor is drawn again after its events; a new size is taken first. */
	error = kl_window_present_parts(w->window, w->pixels, (size_t)w->width, NULL, 0U);
	if (error == EAGAIN)
		w->resized = 1;
	w->present_busy = 0;
	if (error == EBUSY) {
		w->present_busy = 1;
		w->dirty = 1;
	}
}

/* A finger held on the expression or the answer opens the context menu. */
static void
window_long_presses(
	struct calc_window *w)
{
	struct kl_event event;
	int taken;
	int x;
	int y;

	for (;;) {
		taken = kl_ui_take(w->ui, &event);
		if (!taken)
			break;
		if (event.kind != KL_EVENT_LONG_PRESS)
			continue;
		if (event.region != CALC_ID_EXPRESSION && event.region != CALC_ID_ANSWER)
			continue;
		x = window_pixel((int)event.x, w->scale);
		y = window_pixel((int)event.y, w->scale);
		window_context(w, x, y);
	}
}

/* Opens the context menu when the place, in pixels, is on the upper card. */
static void
window_context(
	struct calc_window *w,
	int x,
	int y)
{
	const struct kl_rect *card;
	double unit_x;
	double unit_y;
	int error;

	card = &w->view.layout.display;
	unit_x = window_units(w->scale, (double)x);
	unit_y = window_units(w->scale, (double)y);
	if (unit_x < (double)card->x || unit_x >= (double)(card->x + card->width) ||
	    unit_y < (double)card->y || unit_y >= (double)(card->y + card->height))
		return;
	error = calc_menu_popup(w->window, x, y);
	if (error != 0 && error != ENOTSUP)
		fprintf(stderr, "calculator: the menu could not be opened: %s\n", strerror(error));
}

/* The sooner of two waits, where -1 is never. */
static int
window_sooner(
	int wait,
	int other)
{
	if (other < 0)
		return wait;
	if (wait < 0 || other < wait)
		return other;

	/* Succeeded: the first is sooner. */
	return wait;
}

/* Turns a place in pixels into units at the window's scale. */
static double
window_units(
	unsigned scale,
	double pixels)
{
	/* At 100 % the pixels are the units. */
	if (scale == 0U || scale == KL_SCALE_BASE)
		return pixels;

	/* Succeeded: the place in units. */
	return pixels * (double)KL_SCALE_BASE / (double)scale;
}

/* Turns a length in units into pixels at the window's scale. */
static int
window_pixel(
	int units,
	unsigned scale)
{
	/* At 100 % the units are the pixels. */
	if (scale == 0U || scale == KL_SCALE_BASE)
		return units;

	/* Succeeded: rounded to the nearest pixel. */
	return (units * (int)scale + (int)KL_SCALE_BASE / 2) / (int)KL_SCALE_BASE;
}
