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
 * expression and put the caret where it is pressed, and the history's rows.
 * The history stands in a pane at the right of a wide window, whose edge can
 * be dragged, and over the keys of a narrow one; it is saved a second after a
 * calculation and when the window closes.  While the question before clearing
 * it shows, the input is the question's alone.  A long press or the right
 * button on the upper card or a row of the history opens a context menu.
 * What is typed, the expressions and the answers never go to a log.
 */

#include "window.h"

#include "history.h"
#include "input.h"
#include "menu.h"
#include "names.h"
#include "paste.h"
#include "view.h"

#include "userland/desktop/panes/panes.h"

#include <sys/stat.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The window's size at 100 %. */
#define WINDOW_WIDTH		360U
#define WINDOW_WIDTH_SCIENTIFIC	720U
#define WINDOW_HEIGHT		540U

/* The wait between moving frames, and until a finger's press is a long one. */
#define WINDOW_MOVING_MS	10
#define WINDOW_PRESS_US		600000U

/* The cards' glass panels. */
#define WINDOW_PANELS		3U

/* The most bytes a paste is read as; a text that fills the room is not read. */
#define WINDOW_PASTE_ROOM	4097U

/* The setting that keeps the angle's unit: 0 for degrees, 1 for radians. */
#define WINDOW_ANGLE_KEY	"calculator.angle"
#define WINDOW_MODE_KEY		"calculator.scientific"

/* The program's name, and the settings that keep whether the history shows and is kept. */
#define WINDOW_APP		"calculator"
#define WINDOW_SHOWN_KEY	"calculator.history-shown"
#define WINDOW_KEPT_KEY		"calculator.history-kept"

/* The narrowest window with the history in a pane, the pane's usual width, and the least left beside it. */
#define WINDOW_WIDE		640
#define WINDOW_PANE_NORMAL	260
#define WINDOW_MAIN_LEAST	300

/* The id of the pane's edge among the widgets. */
#define WINDOW_ID_PANE		30U

/* How long after a change the history is saved, and after a failure tried again. */
#define WINDOW_SAVE_US		1000000U
#define WINDOW_RETRY_US		60000000U

/* The last parts of the history's folder that are made when missing: .local, share, keiland and the program's. */
#define WINDOW_FOLDER_LEVELS	4

/* The evdev codes of the letters of the shortcuts, for a compositor without the System Menu. */
#define WINDOW_KEY_Q		16U
#define WINDOW_KEY_Z		44U
#define WINDOW_KEY_C		46U
#define WINDOW_KEY_V		47U
#define WINDOW_KEY_H		35U
#define WINDOW_KEY_1		2U
#define WINDOW_KEY_2		3U

/* The room of an expression with its answer. */
#define WINDOW_COPY_ROOM	(CALC_EXPRESSION_ROOM + CALC_ANSWER_ROOM + 4U)

/*
 * The history's pane, at the right.  It never changes.
 */
static const struct pn_spec window_pane = {"calculator.pane.history", PN_RIGHT, 180, 420};

/*
 * The window: its kl_window, widgets, view and calculator, the frame's pixels
 * and their size, whether a frame is due, and the history it shows.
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
	struct kl_settings *own;	/* The program's choices, or NULL. */
	struct pn_panes panes;
	struct calc_history history;
	char folder[CALC_HISTORY_PATH];	/* The history's, "" when it has none. */
	int history_shown;
	int history_kept;
	int scientific;			/* The Scientific keys are shown. */
	int functions;			/* A narrow window shows the functions. */
	uint64_t save_at_us;		/* When the history is saved; 0 while there is nothing to save. */
	int save_told;			/* The failure to save was said. */
	int recall;			/* The calculation Up shows, or -1. */
	struct calc_expression recall_shown;	/* The expression it showed. */
	struct calc_expression recall_start;	/* What was typed before the first Up, and its unit. */
	enum number_angle recall_unit;
	int inserted_row;		/* The row whose press put its answer in, or -1. */
	int menu_row;			/* The row the context menu is about, or -1. */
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
static void window_set_unit(struct calc_window *w, enum number_angle unit);
static void window_set_mode(struct calc_window *w, int scientific);
static void window_keep_focus(struct calc_window *w);
static void window_copy_answer(struct calc_window *w);
static void window_copy_expression(struct calc_window *w);
static void window_paste(struct calc_window *w);
static void window_message(struct calc_window *w, const char *words);
static int window_keypad_holds(const struct calc_keypad *keypad, int32_t id);
static void window_resize(struct calc_window *w);
static void window_frame(struct calc_window *w, uint64_t now_us);
static void window_glass(struct calc_window *w);
static void window_present(struct calc_window *w);
static void window_events(struct calc_window *w, uint64_t now_us);
static void window_context(struct calc_window *w, int x, int y);
static void window_history_start(struct calc_window *w, struct calc_app *app);
static void window_history_folder(struct calc_app *app, char *folder, size_t size);
static int window_make_folder(char *path);
static void window_layout(struct calc_window *w);
static void window_pane_flags(struct calc_window *w, unsigned flags);
static void window_question_event(struct calc_window *w, const struct kl_window_event *event);
static void window_type(struct calc_window *w, const char *text);
static void window_remember(struct calc_window *w);
static void window_show_history(struct calc_window *w, int shown);
static void window_keep_history(struct calc_window *w, int kept);
static void window_keep_setting(struct calc_window *w, const char *key, int value);
static void window_ask_clear(struct calc_window *w);
static void window_answer(struct calc_window *w, int button);
static void window_choices(struct calc_window *w);
static int window_insert(struct calc_window *w, int index);
static void window_recall_entry(struct calc_window *w, int index);
static void window_recall_step(struct calc_window *w, int older);
static void window_copy_row(struct calc_window *w, int expression);
static void window_delete_row(struct calc_window *w);
static void window_note_history(struct calc_window *w, uint64_t now_us);
static void window_save(struct calc_window *w, uint64_t now_us);
static void window_follow(struct calc_window *w);
static void window_states(struct calc_window *w);
static int window_on_card(const struct kl_rect *card, double x, double y);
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

	/* The window's record, all of it zero. */
	w = (struct calc_window *)calloc(1U, sizeof(*w));
	if (w == NULL)
		return ENOMEM;

	/* The view and the calculator. */
	error = calc_view_init(&w->view);
	if (error != 0) {
		free(w);
		return error;
	}

	/* The view is there to release from now on. */
	w->view_made = 1;
	window_history_start(w, app);
	error = pn_init(&w->panes, &window_pane, 1U, WINDOW_MAIN_LEAST, WINDOW_ID_PANE);
	if (error != 0) {
		window_destroy(w);
		return error;
	}

	/* The pane's width of last time. */
	pn_keep_load(&w->panes, WINDOW_APP);
	w->view.panes = &w->panes;

	/* The signs of the display language, and an empty calculator. */
	language = kl_tr_language();
	w->view.locale = calc_locale_of(language);
	calc_engine_init(&w->engine);

	/* The unit of last time. */
	radians = 0;
	if (app->own != NULL)
		radians = kl_settings_get_int(app->own, WINDOW_ANGLE_KEY, 0);

	/* Radians, where those were chosen. */
	if (radians == 1)
		calc_engine_set_unit(&w->engine, NUMBER_RADIANS);

	/* The Scientific keys, where those were shown. */
	if (app->own != NULL)
		w->scientific = kl_settings_get_int(app->own, WINDOW_MODE_KEY, 0);

	/* The widgets' input. */
	w->ui = kl_ui_create();
	if (w->ui == NULL) {
		window_destroy(w);
		return ENOMEM;
	}

	/* The window, drawn at the compositor's scale and paced by it. */
	memset(&options, 0, sizeof(options));
	options.application = "calculator";
	options.title = kl_tr("Calculator");
	options.width = WINDOW_WIDTH;
	if (w->scientific != 0)
		options.width = WINDOW_WIDTH_SCIENTIFIC;

	/* The usual height; the frames are presented with Vulkan. */
	options.height = WINDOW_HEIGHT;
	options.present = KL_PRESENT_VULKAN;
	errno = 0;
	w->window = kl_app_window_create(app->app, &options);
	if (w->window == NULL) {
		error = errno;
		if (error == 0)
			error = EIO;

		/* The window as far as it was made goes. */
		window_destroy(w);
		return error;
	}

	/* The compositor's scale, followed as it changes. */
	(void)kl_window_follow_scale(w->window);
	w->scale = kl_window_scale(w->window);
	if (w->scale == 0U)
		w->scale = KL_SCALE_BASE;

	/* The widgets work at that scale. */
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

	/* The menus and the titlebar's buttons; without them the keys do the same. */
	error = calc_menu_send(w->window);
	if (error != 0)
		fprintf(stderr, "calculator: the menu could not be made: %s\n", strerror(error));

	/* The titlebar's buttons, too. */
	error = calc_menu_titlebar(w->window);
	if (error != 0)
		fprintf(stderr, "calculator: the titlebar could not be made: %s\n", strerror(error));

	/* The menus are told what can be done now. */
	window_states(w);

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
	struct calc_window *w;
	int error;

	/* A window that was not opened has nothing to close. */
	w = app->window;
	if (w == NULL)
		return;

	/* The calculations and the pane's width not saved yet. */
	if (w->history_kept != 0 && w->history.changed != 0) {
		error = calc_history_save(&w->history);
		if (error != 0)
			fprintf(stderr, "calculator: the history could not be saved: %s\n", strerror(error));
	}

	/* The pane's width, at once. */
	error = pn_keep_save(&w->panes, WINDOW_APP, kl_clock_us(), 1);
	if (error != 0)
		fprintf(stderr, "calculator: the pane's width could not be saved: %s\n", strerror(error));

	/* Lets go of everything. */
	window_destroy(w);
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
	unsigned flags;
	int held;

	/* Only an open window takes input. */
	w = app->window;
	if (w == NULL)
		return;

	/* Any input but a motion may change what is shown. */
	if (event->kind != KL_WINDOW_MOTION)
		w->dirty = 1;

	/* The pane's edge takes its drags first; a finger it takes from a key lets the key go. */
	flags = pn_input(&w->panes, w->ui, event, w->scale);
	window_pane_flags(w, flags);
	if ((flags & PN_TOOK) != 0U) {
		held = 0;
		if (event->kind == KL_WINDOW_TOUCH_MOTION)
			held = window_keypad_holds(&w->view.keypad, event->id);

		/* Where the pane takes what held a key, the keys are let go. */
		if (held != 0 || (flags & PN_STOLE) != 0U) {
			calc_keypad_cancel(&w->view.keypad);
			w->press_due_us = 0U;
		}

		/* The pane's input goes no further. */
		return;
	}

	/* The rest goes by its kind. */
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

		/* Everything is laid out again for it. */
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

	/* What the input changed is followed up. */
	window_follow(w);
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
	unsigned cursor;
	unsigned flags;
	int waiting;
	int pace;
	int error;

	/* Only an open window that was not asked to close draws. */
	w = app->window;
	if (w == NULL || w->ended != 0)
		return;

	/* The time of this look. */
	now = kl_clock_us();

	/* A held Backspace, a long press due, and a message's end. */
	key = calc_keypad_repeat(&w->view.keypad, now);
	if (key != CALC_KEY_NONE) {
		window_press_key(w, key);
		window_follow(w);
		w->dirty = 1;
	}

	/* A finger held long enough is a long press, which the next frame finds. */
	if (w->press_due_us != 0U && now >= w->press_due_us) {
		w->press_due_us = 0U;
		w->dirty = 1;
	}

	/* A message whose time is up goes with a new frame. */
	waiting = calc_view_wait(&w->view, now);
	if (waiting == 0)
		w->dirty = 1;

	/* The pane's timers and the pointer's shape over its edge (the same shape again sends nothing). */
	flags = pn_tick(&w->panes, w->ui, now);
	window_pane_flags(w, flags);
	cursor = pn_cursor(&w->panes);
	(void)kl_window_set_cursor(w->window, cursor);

	/* The history and the pane's width, when due. */
	if (w->save_at_us != 0U && now >= w->save_at_us)
		window_save(w, now);

	/* The pane's width, when its own time has come. */
	error = pn_keep_save(&w->panes, WINDOW_APP, now, 0);
	if (error != 0)
		fprintf(stderr, "calculator: the pane's width could not be saved: %s\n", strerror(error));

	/* A new size first. */
	if (w->resized != 0) {
		w->resized = 0;
		window_resize(w);
	}

	/* Nothing to draw, or nothing to draw on. */
	if (w->pixels == NULL ||
	    (w->dirty == 0 && w->moving == 0))
		return;

	/* A frame once the compositor took the last one. */
	pace = kl_window_frame_wait(w->window, now);
	if (pace != 0)
		return;

	/* Draws it. */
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

	/* Without a window to draw there is nothing to wait for. */
	w = app->window;
	if (w == NULL || w->pixels == NULL)
		return -1;

	/* A new size is taken at once. */
	if (w->resized != 0)
		return 0;

	/* The waits are counted from now. */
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

	/* The message's end. */
	wait = window_sooner(wait, other);
	other = calc_keypad_wait(&w->view.keypad, now);
	wait = window_sooner(wait, other);
	if (w->press_due_us != 0U) {
		left = 0U;
		if (w->press_due_us > now)
			left = (w->press_due_us - now + 999U) / 1000U;

		/* The long press. */
		wait = window_sooner(wait, (int)left);
	}

	/* The history's save and the pane's timers. */
	if (w->save_at_us != 0U) {
		left = 0U;
		if (w->save_at_us > now)
			left = (w->save_at_us - now + 999U) / 1000U;

		/* The save. */
		wait = window_sooner(wait, (int)left);
	}

	/* The pane's timers. */
	other = pn_wait(&w->panes, now);
	wait = window_sooner(wait, other);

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

	/* Only an open window is marked. */
	w = app->window;
	if (w == NULL)
		return;

	/* A frame is due. */
	w->dirty = 1;
	if (words == 0)
		return;

	/* The point and the group mark of the language, its title and its menus. */
	language = kl_tr_language();
	w->view.locale = calc_locale_of(language);
	kl_window_set_title(w->window, kl_tr("Calculator"));
	error = calc_menu_send(w->window);
	if (error != 0)
		fprintf(stderr, "calculator: the menu could not be made: %s\n", strerror(error));

	/* The titlebar's buttons in the new words. */
	error = calc_menu_titlebar(w->window);
	if (error != 0)
		fprintf(stderr, "calculator: the titlebar could not be made: %s\n", strerror(error));

	/* The new menus are told their states. */
	window_states(w);
}

/*
 * Tells whether the window was asked to close.
 */
int
calc_window_ended(
	const struct calc_app *app)
{
	/* A window that is not there has ended. */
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
	if (w->window != NULL) {
		(void)kl_window_set_menu(w->window, NULL, 0U);
		(void)kl_window_set_controls(w->window, NULL, 0U);
	}

	/* The view. */
	if (w->view_made != 0)
		calc_view_release(&w->view);

	/* The widgets. */
	if (w->ui != NULL)
		kl_ui_destroy(w->ui);

	/* The canvas, before the pixels it draws into. */
	if (w->canvas_made != 0)
		kl_canvas_release(&w->canvas);

	/* The pixels. */
	free(w->pixels);

	/* The compositor's window. */
	if (w->window != NULL)
		kl_window_close(w->window);

	/* The record last. */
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

	/* The question takes the input while it shows. */
	if (w->view.confirming != 0) {
		window_question_event(w, event);
		return;
	}

	/* The place in units, for the keys first. */
	x = window_units(w->scale, event->x);
	y = window_units(w->scale, event->y);
	changed = calc_keypad_motion(&w->view.keypad, &w->view.layout, CALC_CONTACT_MOUSE, x, y);
	if (changed != 0)
		w->dirty = 1;

	/* A key held by the mouse is the keypad's alone. */
	held = window_keypad_holds(&w->view.keypad, CALC_CONTACT_MOUSE);
	if (held != 0)
		return;

	/* Else the widgets see it move. */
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

	/* The question takes the input while it shows. */
	w = app->window;
	if (w->view.confirming != 0) {
		window_question_event(w, event);
		return;
	}

	/* The place in units. */
	x = window_units(w->scale, event->x);
	y = window_units(w->scale, event->y);

	/* The right button opens the context menu, on its press. */
	if (event->code == KL_BUTTON_RIGHT) {
		if (event->pressed != 0)
			window_context(w, (int)event->x, (int)event->y);

		/* Its release does nothing. */
		return;
	}

	/* Other buttons do nothing. */
	if (event->code != KL_BUTTON_LEFT)
		return;

	/* A press goes to the keypad first. */
	if (event->pressed != 0) {
		(void)kl_ui_pointer_motion(w->ui, x, y);
		took = calc_keypad_down(&w->view.keypad, &w->view.layout, CALC_CONTACT_MOUSE, x, y, event->arrival_us);
		if (took != 0)
			return;

		/* Else the press is the widgets'. */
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

	/* The release of a press the widgets took. */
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

	/* The question takes the input while it shows. */
	w = app->window;
	if (w->view.confirming != 0) {
		window_question_event(w, event);
		return;
	}

	/* The place in units. */
	x = window_units(w->scale, event->x);
	y = window_units(w->scale, event->y);

	/* A cancelled touch lets go of the keys and the widgets. */
	if (event->kind == KL_WINDOW_TOUCH_CANCEL) {
		calc_keypad_cancel(&w->view.keypad);
		(void)kl_ui_touch_cancel(w->ui, event->arrival_us);
		w->press_due_us = 0U;
		return;
	}

	/* A new finger goes to the keypad first. */
	if (event->kind == KL_WINDOW_TOUCH_DOWN) {
		took = calc_keypad_down(&w->view.keypad, &w->view.layout, event->id, x, y, event->arrival_us);
		if (took != 0)
			return;

		/* Else it is the widgets', and may become a long press. */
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

		/* A motion ends here. */
		return;
	}

	/* A lifted finger that held a key enters it. */
	if (held != 0) {
		key = calc_keypad_up(&w->view.keypad, &w->view.layout, event->id, x, y, &took);
		window_press_key(w, key);
		return;
	}

	/* Else the widgets' finger lifts. */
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

	/* The same event with its places in units. */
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
	int over;
	unsigned char first;

	/* The question takes the keys while it shows. */
	w = app->window;
	if (w->view.confirming != 0) {
		window_question_event(w, event);
		return;
	}

	/* Releases mean nothing. */
	if (event->pressed == 0)
		return;

	/* A held Enter or Escape acts once. */
	if (event->repeated != 0 &&
	    (event->code == KL_KEY_ENTER ||
	     event->code == KL_KEY_KPENTER ||
	     event->code == KL_KEY_ESC))
		return;

	/* Control makes a shortcut. */
	if ((event->modifiers & KL_MOD_CTRL) != 0U) {
		window_control_key(app, event);
		return;
	}

	/* Alt and Super are not the calculator's. */
	if ((event->modifiers & (KL_MOD_ALT | KL_MOD_SUPER)) != 0U)
		return;

	/* Esc closes a history over the keys. */
	over = w->view.wish.history_over;
	if (over != 0 && event->code == KL_KEY_ESC) {
		window_show_history(w, 0);
		return;
	}

	/* Tab puts the focus on the keys, Shift+Tab takes it away. */
	keypad = &w->view.keypad;
	if (event->code == KL_KEY_TAB) {
		if ((event->modifiers & KL_MOD_SHIFT) != 0U)
			keypad->focus = CALC_KEY_NONE;
		else
			calc_keypad_focus_move(keypad, &w->view.layout, 0, 0);

		/* Tab types nothing. */
		return;
	}

	/* With the focus on a key, its keys come first. */
	if (keypad->focus != CALC_KEY_NONE) {
		handled = window_focus_key(w, event);
		if (handled != 0)
			return;
	}

	/* Then the keys that edit the expression. */
	handled = window_edit_key(w, event);
	if (handled != 0)
		return;

	/* A key without a character types nothing. */
	first = (unsigned char)event->text[0];
	if (first < 0x20U || first == 0x7fU)
		return;

	/* A character typed takes the focus off the keys. */
	keypad->focus = CALC_KEY_NONE;
	window_type(w, event->text);
}

/* The shortcuts, for a compositor without the System Menu. */
static void
window_control_key(
	struct calc_app *app,
	const struct kl_window_event *event)
{
	unsigned shift;

	/* Shift turns Copy into Copy Expression, and Undo into Redo. */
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
	case WINDOW_KEY_H:
		window_action(app, CALC_ACTION_HISTORY);
		break;
	case WINDOW_KEY_1:
		window_action(app, CALC_ACTION_BASIC);
		break;
	case WINDOW_KEY_2:
		window_action(app, CALC_ACTION_SCIENTIFIC);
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

	/* The keys the focus takes. */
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

	/* The caret, which the arrows move. */
	caret = w->engine.expression.caret;
	switch (event->code) {
	case KL_KEY_ENTER:
	case KL_KEY_KPENTER:
		window_type(w, "=");
		return 1;
	case KL_KEY_UP:
		window_recall_step(w, 1);
		return 1;
	case KL_KEY_DOWN:
		window_recall_step(w, -1);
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
	int toggled;

	/* The choice acts on the open window. */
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
		window_set_unit(app->window, NUMBER_DEGREES);
		break;
	case CALC_ACTION_RADIANS:
		window_set_unit(app->window, NUMBER_RADIANS);
		break;
	case CALC_ACTION_BASIC:
		window_set_mode(w, 0);
		break;
	case CALC_ACTION_SCIENTIFIC:
		window_set_mode(w, 1);
		break;
	case CALC_ACTION_HISTORY:
		toggled = 0;
		if (w->history_shown == 0)
			toggled = 1;

		/* Shown becomes hidden, and hidden shown. */
		window_show_history(w, toggled);
		break;
	case CALC_ACTION_CLEAR_HISTORY:
		window_ask_clear(w);
		break;
	case CALC_ACTION_KEEP_HISTORY:
		toggled = 0;
		if (w->history_kept == 0)
			toggled = 1;

		/* Kept becomes not kept, and back. */
		window_keep_history(w, toggled);
		break;
	case CALC_ACTION_ROW_COPY:
		window_copy_row(w, 0);
		break;
	case CALC_ACTION_ROW_COPY_EXPRESSION:
		window_copy_row(w, 1);
		break;
	case CALC_ACTION_ROW_INSERT:
		(void)window_insert(w, w->menu_row);
		break;
	case CALC_ACTION_ROW_DELETE:
		window_delete_row(w);
		break;
	default:
		break;
	}
}

/* Enters a key of the keypad, or does what it says about the keys themselves. */
static void
window_press_key(
	struct calc_window *w,
	enum calc_key key)
{
	enum number_angle unit;
	enum calc_did did;

	/* The keys about the keypad itself are done here. */
	switch (key) {
	case CALC_KEY_NONE:
		return;
	case CALC_KEY_INVERSE:
		/* "inv" goes on, or off. */
		if (w->view.inverse == 0)
			w->view.inverse = 1;
		else
			w->view.inverse = 0;

		/* The keys are drawn with their other words. */
		w->dirty = 1;
		return;
	case CALC_KEY_UNIT:
		unit = NUMBER_RADIANS;
		if (w->engine.unit == NUMBER_RADIANS)
			unit = NUMBER_DEGREES;

		/* The unit's key goes over to the other one. */
		window_set_unit(w, unit);
		return;
	case CALC_KEY_FUNCTIONS:
	case CALC_KEY_DIGITS:
		w->functions = 0;
		if (key == CALC_KEY_FUNCTIONS)
			w->functions = 1;

		/* The other group is laid out. */
		window_layout(w);
		w->dirty = 1;
		return;
	default:
		break;
	}

	/* The rest go to the calculator. */
	did = calc_input_key(&w->engine, key, w->view.inverse);
	if (did == CALC_DID_NOTHING)
		return;

	/* A calculation made goes into the history. */
	if (did == CALC_DID_ANSWER)
		window_remember(w);

	/* "inv" is for one entry, and a narrow window goes back to the digits. */
	w->view.inverse = 0;
	if (w->functions != 0 && w->view.layout.folded != 0) {
		w->functions = 0;
		window_layout(w);
	}
}

/* Counts angles in a unit, and keeps the choice for the next time. */
static void
window_set_unit(
	struct calc_window *w,
	enum number_angle unit)
{
	int radians;
	int error;

	/* The engine counts in it, and the next frame says it. */
	calc_engine_set_unit(&w->engine, unit);
	w->dirty = 1;
	if (w->own == NULL)
		return;

	/* Else the choice is kept. */
	radians = 0;
	if (unit == NUMBER_RADIANS)
		radians = 1;

	/* Written to the program's settings. */
	error = kl_settings_set_int(w->own, WINDOW_ANGLE_KEY, radians, NULL);
	if (error != 0)
		fprintf(stderr, "calculator: the angle's unit could not be saved: %s\n", strerror(error));
}

/* Shows the Basic or the Scientific keys, and keeps the choice for the next time; the window keeps its size. */
static void
window_set_mode(
	struct calc_window *w,
	int scientific)
{
	int error;

	/* The keys move: nothing stays held or focused, and "inv" goes off. */
	w->scientific = scientific;
	w->functions = 0;
	w->view.inverse = 0;
	calc_keypad_cancel(&w->view.keypad);
	w->view.keypad.focus = CALC_KEY_NONE;
	w->press_due_us = 0U;
	window_layout(w);
	w->dirty = 1;
	if (w->own == NULL)
		return;

	/* Written to the program's settings. */
	error = kl_settings_set_int(w->own, WINDOW_MODE_KEY, scientific, NULL);
	if (error != 0)
		fprintf(stderr, "calculator: the mode could not be saved: %s\n", strerror(error));
}

/* The keyboard's focus stays on a key shown: the key that changes the groups, else none. */
static void
window_keep_focus(
	struct calc_window *w)
{
	const struct calc_layout *layout;
	struct calc_keypad *keypad;
	enum calc_key other;
	int i;

	/* Without a focus there is nothing to keep. */
	keypad = &w->view.keypad;
	if (keypad->focus == CALC_KEY_NONE)
		return;

	/* Looks for the focused key, and for the one that changes the groups. */
	layout = &w->view.layout;
	other = CALC_KEY_NONE;
	for (i = 0; i < layout->key_count; i++) {
		if (layout->keys[i].key == keypad->focus)
			return;

		/* The key that changes the groups. */
		if (layout->keys[i].key == CALC_KEY_FUNCTIONS || layout->keys[i].key == CALC_KEY_DIGITS)
			other = layout->keys[i].key;
	}

	/* The focused key is not shown: the focus moves to that key, or off. */
	keypad->focus = other;
}

/* Copies the answer, or the answer so far. */
static void
window_copy_answer(
	struct calc_window *w)
{
	const struct number *number;
	size_t length;

	/* The answer, else the answer so far. */
	number = NULL;
	if (w->engine.answered != 0)
		number = &w->engine.answer;
	else if (w->engine.has_live != 0)
		number = &w->engine.live;

	/* Without either there is nothing to copy. */
	if (number == NULL) {
		window_message(w, "Nothing to copy");
		return;
	}

	/* As text another program can read. */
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

	/* An empty expression has nothing to copy. */
	if (w->engine.expression.count == 0) {
		window_message(w, "Nothing to copy");
		return;
	}

	/* The expression as text. */
	length = calc_format_copy(&w->engine.expression, w->view.locale, w->copy, sizeof(w->copy));
	if (w->engine.answered != 0) {
		answered = calc_format_answer(&w->engine.answer, w->view.locale, CALC_FORM_COPY, CALC_SHOWN_DIGITS, answer, sizeof(answer));
		memcpy(w->copy + length, " = ", 3U);
		length += 3U;
		memcpy(w->copy + length, answer, answered);
		length += answered;
		w->copy[length] = '\0';
	}

	/* Onto the clipboard. */
	kl_window_copy(w->window, w->copy, length);
}

/* Reads the clipboard's text into the expression. */
static void
window_paste(
	struct calc_window *w)
{
	size_t length;
	int used;
	int taken;

	/* Nothing there, or more than a calculation could be. */
	length = kl_window_paste(w->window, w->paste, sizeof(w->paste));
	if (length == 0U || length >= sizeof(w->paste)) {
		window_message(w, "Nothing to paste");
		return;
	}

	/* A name being typed is made first, then the text follows it. */
	(void)calc_names_settle(&w->engine, 0, &used);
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

	/* Any contact of that id that holds a key. */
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
	if (error != 0 ||
	    w->width == 0U ||
	    w->height == 0U)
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

	/* Nothing is there until the new ones are made. */
	w->canvas_made = 0;
	free(w->pixels);
	w->pixels = NULL;
	pixels = (uint32_t *)malloc((size_t)w->width * (size_t)w->height * sizeof(*pixels));
	if (pixels == NULL)
		return;

	/* The canvas over the pixels. */
	error = kl_canvas_init(&w->canvas, pixels, (size_t)w->width, (int)w->width, (int)w->height);
	if (error != 0) {
		free(pixels);
		return;
	}

	/* The new pixels are the frame's. */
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
	window_layout(w);
	w->dirty = 1;
}

/* Draws and shows one frame, and takes what the widgets left. */
static void
window_frame(
	struct calc_window *w,
	uint64_t now_us)
{
	uint64_t started;
	uint64_t ended;

	/* The layout and the time of this frame. */
	w->dirty = 0;
	window_layout(w);
	w->view.now = (int64_t)time(NULL);
	started = kl_clock_us();
	calc_view_draw(&w->view, w->ui, &w->style, &w->engine, now_us);
	w->moving = w->view.moving;
	if (w->view.changed != 0)
		w->dirty = 1;

	/* No text input: the on-screen keyboard and input methods stay away. */
	window_glass(w);
	window_present(w);
	ended = kl_clock_us();
	pn_drawn(&w->panes, started, ended, 1);

	/* What was chosen in the history, and what the widgets left. */
	window_choices(w);
	window_events(w, now_us);
	window_follow(w);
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

	/* A compositor that refuses the glass leaves the window opaque. */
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

	/* A busy buffer has the frame drawn again. */
	w->present_busy = 0;
	if (error == EBUSY) {
		w->present_busy = 1;
		w->dirty = 1;
	}
}

/* The events the widgets left: a long press opens a context menu, a key goes to the pane's edge. */
static void
window_events(
	struct calc_window *w,
	uint64_t now_us)
{
	struct kl_event event;
	unsigned flags;
	int taken;
	int x;
	int y;

	/* Each event the widgets left. */
	for (;;) {
		taken = kl_ui_take(w->ui, &event);
		if (taken == 0)
			break;

		/* A key goes to the pane's edge. */
		if (event.kind == KL_EVENT_KEY) {
			flags = pn_key(&w->panes, w->ui, &event, now_us);
			window_pane_flags(w, flags);
			continue;
		}

		/* Else only a long press acts, and not under the question. */
		if (event.kind != KL_EVENT_LONG_PRESS || w->view.confirming != 0)
			continue;

		/* Only one on the expression, the answer or a row. */
		if (event.region != CALC_ID_EXPRESSION &&
		    event.region != CALC_ID_ANSWER &&
		    event.region != CALC_ID_HISTORY_ROW)
			continue;
		x = window_pixel((int)event.x, w->scale);
		y = window_pixel((int)event.y, w->scale);
		window_context(w, x, y);
	}
}

/* Opens the context menu of the place, in pixels: of the upper card, or of a row of the history. */
static void
window_context(
	struct calc_window *w,
	int x,
	int y)
{
	double unit_x;
	double unit_y;
	int inside;
	int row;
	int error;

	/* The place in units. */
	unit_x = window_units(w->scale, (double)x);
	unit_y = window_units(w->scale, (double)y);

	/* The upper card has the expression's menu, a row of the history its own. */
	error = 0;
	inside = window_on_card(&w->view.layout.display, unit_x, unit_y);
	if (inside != 0) {
		error = calc_menu_popup(w->window, x, y);
	} else {
		inside = window_on_card(&w->view.layout.history, unit_x, unit_y);
		if (inside == 0)
			return;

		/* The row under the place. */
		row = calc_history_view_at(&w->view.history_view, &w->view.layout.history, &w->history, w->view.now, unit_y);
		if (row < 0)
			return;

		/* The menu is about that row. */
		w->menu_row = row;
		error = calc_menu_popup_row(w->window, x, y);
	}

	/* A compositor without menus shows none. */
	if (error != 0 && error != ENOTSUP)
		fprintf(stderr, "calculator: the menu could not be opened: %s\n", strerror(error));
}

/* Tells whether a place, in units, is on a card (none has a width of 0). */
static int
window_on_card(
	const struct kl_rect *card,
	double x,
	double y)
{
	/* Between its sides, */
	if (x < (double)card->x || x >= (double)(card->x + card->width))
		return 0;

	/* and between its top and bottom. */
	if (y < (double)card->y || y >= (double)(card->y + card->height))
		return 0;

	/* Succeeded: the place is on it. */
	return 1;
}

/* Reads whether the history shows and is kept, and what its file has. */
static void
window_history_start(
	struct calc_window *w,
	struct calc_app *app)
{
	const char *folder;
	int error;

	/* The choices of last time; without any, not shown, and kept. */
	w->own = app->own;
	w->history_kept = 1;
	if (w->own != NULL) {
		w->history_shown = kl_settings_get_int(w->own, WINDOW_SHOWN_KEY, 0);
		w->history_kept = kl_settings_get_int(w->own, WINDOW_KEPT_KEY, 1);
	}

	/* No calculation is recalled, inserted or under a menu yet. */
	w->recall = -1;
	w->inserted_row = -1;
	w->menu_row = -1;

	/* A history not kept is neither read nor written. */
	window_history_folder(app, w->folder, sizeof(w->folder));
	folder = "";
	if (w->history_kept != 0)
		folder = w->folder;

	/* Reads the file, where a folder was given. */
	error = calc_history_open(&w->history, folder);
	if (error != 0)
		fprintf(stderr, "calculator: the history could not be read: %s\n", strerror(error));

	/* The view shows it. */
	w->view.history = &w->history;
}

/* Gives the folder of the history, made when missing; "" when there is none. */
static void
window_history_folder(
	struct calc_app *app,
	char *folder,
	size_t size)
{
	int error;

	/* The program's own folder. */
	error = kl_app_storage_directory(app->app, folder, size);
	if (error != 0) {
		folder[0] = '\0';
		return;
	}

	/* Makes what of it is missing. */
	error = window_make_folder(folder);
	if (error != 0) {
		fprintf(stderr, "calculator: the history's folder could not be made: %s\n", strerror(error));
		folder[0] = '\0';
	}
}

/* Makes the last parts of a path that are missing, each for its user alone.  Returns 0 or an errno value. */
static int
window_make_folder(
	char *path)
{
	size_t length;
	size_t start;
	size_t i;
	int levels;
	int error;
	int made;
	char held;

	/* Where the last parts begin. */
	length = strlen(path);
	start = length;
	levels = 0;
	while (start > 1U && levels < WINDOW_FOLDER_LEVELS) {
		start--;
		if (path[start] == '/')
			levels++;
	}

	/* Each part in turn, the path cut after it for the moment. */
	for (i = start + 1U; i <= length; i++) {
		if (path[i] != '/' && path[i] != '\0')
			continue;

		/* The path up to here. */
		held = path[i];
		path[i] = '\0';
		made = mkdir(path, 0700);
		error = 0;
		if (made != 0 && errno != EEXIST)
			error = errno;

		/* The path as it was. */
		path[i] = held;
		if (error != 0)
			return error;
	}

	/* Succeeded: the folder is there. */
	return 0;
}

/* Lays the window out: the pane's width, or the history over the keys, then the view. */
static void
window_layout(
	struct calc_window *w)
{
	int normal[1];
	unsigned shown;
	int width;
	int gap;

	/* The pane only when the history shows and the window is wide enough for it. */
	width = (int)w->logical_width;
	gap = calc_view_gap(&w->style);
	shown = 0U;
	if (w->history_shown != 0 && width >= WINDOW_WIDE)
		shown = 1U;

	/* The pane takes its width from the window. */
	normal[0] = WINDOW_PANE_NORMAL;
	pn_layout(&w->panes, width - 2 * gap, gap, normal, shown);

	/* The keys the mode and the group ask for. */
	w->view.wish.scientific = w->scientific;
	w->view.wish.functions = w->functions;

	/* Else the history over the keys, which then take no press. */
	w->view.wish.history_width = pn_width(&w->panes, 0U);
	w->view.wish.history_over = 0;
	if (w->history_shown != 0 && shown == 0U)
		w->view.wish.history_over = 1;

	/* The view in the room left. */
	calc_view_layout(&w->view, &w->style, width, (int)w->logical_height);
	window_keep_focus(w);
}

/* A part or the whole of the window is to be drawn again for the pane. */
static void
window_pane_flags(
	struct calc_window *w,
	unsigned flags)
{
	if ((flags & (PN_PART | PN_WHOLE)) != 0U)
		w->dirty = 1;
}

/* Gives an input to the question's widgets alone. */
static void
window_question_event(
	struct calc_window *w,
	const struct kl_window_event *event)
{
	double x;
	double y;

	/* Keys as they are; places in units. */
	w->dirty = 1;
	if (event->kind == KL_WINDOW_KEY) {
		(void)kl_ui_window_input(w->ui, event);
		return;
	}

	/* Places in units. */
	x = window_units(w->scale, event->x);
	y = window_units(w->scale, event->y);
	switch (event->kind) {
	case KL_WINDOW_MOTION:
		(void)kl_ui_pointer_motion(w->ui, x, y);
		break;
	case KL_WINDOW_BUTTON:
		if (event->code != KL_BUTTON_LEFT)
			break;

		/* The left button is the question's. */
		(void)kl_ui_pointer_motion(w->ui, x, y);
		(void)kl_ui_pointer_button(w->ui, event->pressed, event->arrival_us);
		break;
	case KL_WINDOW_TOUCH_DOWN:
		(void)kl_ui_touch_down(w->ui, event->id, event->time_us, event->arrival_us, x, y);
		break;
	case KL_WINDOW_TOUCH_MOTION:
		(void)kl_ui_touch_motion(w->ui, event->id, event->time_us, event->arrival_us, x, y);
		break;
	case KL_WINDOW_TOUCH_UP:
		(void)kl_ui_touch_up(w->ui, event->id, event->time_us, event->arrival_us);
		break;
	case KL_WINDOW_TOUCH_CANCEL:
		(void)kl_ui_touch_cancel(w->ui, event->arrival_us);
		break;
	default:
		break;
	}
}

/* Enters typed characters, keeping a calculation "=" made. */
static void
window_type(
	struct calc_window *w,
	const char *text)
{
	enum calc_did did;

	/* The engine takes the characters. */
	did = calc_input_text(&w->engine, text, w->scientific);
	if (did == CALC_DID_ANSWER)
		window_remember(w);
}

/* Puts the calculation just made at the top of the history. */
static void
window_remember(
	struct calc_window *w)
{
	calc_history_add(&w->history, (int64_t)time(NULL), w->engine.unit, &w->engine.expression, &w->engine.answer);
	w->recall = -1;
}

/* Shows or hides the history, and keeps the choice. */
static void
window_show_history(
	struct calc_window *w,
	int shown)
{
	w->history_shown = shown;
	window_keep_setting(w, WINDOW_SHOWN_KEY, shown);

	/* A key held or focused may be under the history now. */
	calc_keypad_cancel(&w->view.keypad);
	w->view.keypad.focus = CALC_KEY_NONE;
	w->press_due_us = 0U;
	window_layout(w);
	w->dirty = 1;
}

/* Keeps the history when the window closes, or empties its file and writes no more. */
static void
window_keep_history(
	struct calc_window *w,
	int kept)
{
	int error;

	/* The choice is kept for the next time. */
	w->history_kept = kept;
	window_keep_setting(w, WINDOW_KEPT_KEY, kept);
	if (kept != 0) {
		error = calc_history_keep(&w->history, w->folder);
		w->save_told = 0;
	} else {
		error = calc_history_forget_file(&w->history);
		if (error != 0)
			window_message(w, "The history could not be saved");

		/* From now on nothing is written. */
		error = calc_history_keep(&w->history, "");
		w->save_at_us = 0U;
	}

	/* A failure is logged. */
	if (error != 0)
		fprintf(stderr, "calculator: the history could not be kept: %s\n", strerror(error));

	/* The history's card is drawn again. */
	w->dirty = 1;
}

/* Keeps a choice of the history for the next time. */
static void
window_keep_setting(
	struct calc_window *w,
	const char *key,
	int value)
{
	int error;

	/* Without settings a choice lasts as long as the window. */
	if (w->own == NULL)
		return;

	/* Written to the program's settings. */
	error = kl_settings_set_int(w->own, key, value, NULL);
	if (error != 0)
		fprintf(stderr, "calculator: the history's choice could not be saved: %s\n", strerror(error));
}

/* Asks whether to clear the history, when there is something in it. */
static void
window_ask_clear(
	struct calc_window *w)
{
	if (w->history.count == 0)
		return;

	/* The question shows from the next frame. */
	w->view.confirming = 1;

	/* No key stays held or lit under the question. */
	calc_keypad_cancel(&w->view.keypad);
	w->view.keypad.hover = CALC_KEY_NONE;
	w->press_due_us = 0U;
	w->dirty = 1;
}

/* Takes the question's answer: 0 removes every calculation, and saves at once. */
static void
window_answer(
	struct calc_window *w,
	int button)
{
	w->view.confirming = 0;
	w->dirty = 1;
	if (button != 0)
		return;

	/* Removes them. */
	calc_history_clear(&w->history);
	w->recall = -1;
	w->inserted_row = -1;
	if (w->history_kept != 0)
		window_save(w, kl_clock_us());
}

/* Does what the frame's history and question chose. */
static void
window_choices(
	struct calc_window *w)
{
	int chosen;
	int took;

	/* The question's answer first. */
	if (w->view.answer >= 0)
		window_answer(w, w->view.answer);

	/* Then what was pressed in the history. */
	chosen = w->view.history_view.chosen;
	switch (w->view.choice) {
	case CALC_HISTORY_INSERT:
		w->inserted_row = -1;
		took = window_insert(w, chosen);
		if (took != 0)
			w->inserted_row = chosen;

		break;
	case CALC_HISTORY_RECALL:
		window_recall_entry(w, chosen);
		break;
	case CALC_HISTORY_CLEAR_ASKED:
		window_ask_clear(w);
		break;
	case CALC_HISTORY_CLOSE:
		window_show_history(w, 0);
		break;
	default:
		return;
	}

	/* What was chosen shows in the next frame. */
	w->dirty = 1;
}

/* Puts a calculation's answer in at the caret.  Returns 1 when it went in. */
static int
window_insert(
	struct calc_window *w,
	int index)
{
	int used;
	int took;

	/* Only a calculation there is. */
	if (index < 0 || index >= w->history.count)
		return 0;

	/* A name being typed is made first, then the answer follows it. */
	(void)calc_names_settle(&w->engine, 0, &used);
	took = calc_engine_insert_value(&w->engine, &w->history.entries[index].answer);
	w->dirty = 1;

	/* Succeeded: whether the engine took it. */
	return took;
}

/* Shows a calculation's expression again, taking back the answer the first of two presses put in. */
static void
window_recall_entry(
	struct calc_window *w,
	int index)
{
	const struct calc_history_entry *entry;

	/* Only a calculation there is. */
	if (index < 0 || index >= w->history.count)
		return;

	/* The second press of a pair takes back the answer the first put in. */
	if (w->inserted_row == index)
		(void)calc_engine_undo(&w->engine);

	/* No answer waits to be taken back any more. */
	w->inserted_row = -1;
	entry = &w->history.entries[index];
	calc_engine_recall(&w->engine, &entry->expression, entry->unit);
}

/* Up shows the calculation before (older), Down the one after, and past the newest what was typed. */
static void
window_recall_step(
	struct calc_window *w,
	int older)
{
	const struct calc_history_entry *entry;
	int next;

	/* Older goes up the history, newer down it. */
	if (older > 0) {
		/* The first Up keeps what is typed. */
		next = w->recall + 1;
		if (next >= w->history.count)
			return;

		/* The first Up keeps what is typed. */
		if (w->recall < 0) {
			w->recall_start = w->engine.expression;
			w->recall_unit = w->engine.unit;
		}
	} else {
		if (w->recall < 0)
			return;

		/* Past the newest is what was typed. */
		next = w->recall - 1;
		if (next < 0) {
			w->recall = -1;
			calc_engine_recall(&w->engine, &w->recall_start, w->recall_unit);
			return;
		}
	}

	/* Shows that calculation. */
	entry = &w->history.entries[next];
	calc_engine_recall(&w->engine, &entry->expression, entry->unit);
	w->recall = next;
	w->recall_shown = w->engine.expression;
}

/* Copies the answer of the context menu's calculation, or its expression with the answer. */
static void
window_copy_row(
	struct calc_window *w,
	int expression)
{
	const struct calc_history_entry *entry;
	char answer[CALC_ANSWER_ROOM];
	size_t length;
	size_t answered;

	/* Only a calculation there is. */
	if (w->menu_row < 0 || w->menu_row >= w->history.count)
		return;

	/* Its answer as text. */
	entry = &w->history.entries[w->menu_row];
	answered = calc_format_answer(&entry->answer, w->view.locale, CALC_FORM_COPY, CALC_SHOWN_DIGITS, answer, sizeof(answer));
	if (expression == 0) {
		kl_window_copy(w->window, answer, answered);
		return;
	}

	/* Else the expression, "=" and the answer. */
	length = calc_format_copy(&entry->expression, w->view.locale, w->copy, sizeof(w->copy));
	memcpy(w->copy + length, " = ", 3U);
	length += 3U;
	memcpy(w->copy + length, answer, answered);
	length += answered;
	w->copy[length] = '\0';
	kl_window_copy(w->window, w->copy, length);
}

/* Takes the context menu's calculation away. */
static void
window_delete_row(
	struct calc_window *w)
{
	if (w->menu_row < 0 || w->menu_row >= w->history.count)
		return;

	/* Removes it; the places counted before are forgotten. */
	calc_history_remove(&w->history, w->menu_row);
	w->menu_row = -1;
	w->recall = -1;
	w->inserted_row = -1;
	w->dirty = 1;
}

/* Sets the time to save a kept history that changed. */
static void
window_note_history(
	struct calc_window *w,
	uint64_t now_us)
{
	/* Nothing to write, or a save already set. */
	if (w->history_kept == 0 ||
	    w->history.changed == 0 ||
	    w->save_at_us != 0U)
		return;

	/* A save a moment later. */
	w->save_at_us = now_us + WINDOW_SAVE_US;
}

/* Saves the history; a failure is said once and tried again later. */
static void
window_save(
	struct calc_window *w,
	uint64_t now_us)
{
	int error;

	/* Saves now. */
	w->save_at_us = 0U;
	error = calc_history_save(&w->history);
	if (error == 0) {
		w->save_told = 0;
		w->dirty = 1;
		return;
	}

	/* Every failure is logged, and the first one said. */
	fprintf(stderr, "calculator: the history could not be saved: %s\n", strerror(error));
	w->save_at_us = now_us + WINDOW_RETRY_US;
	if (w->save_told != 0)
		return;

	/* The first failure is said. */
	w->save_told = 1;
	window_message(w, "The history could not be saved");
}

/* After an input: forgets Up's place once the expression is changed, and tells the menus and the save. */
static void
window_follow(
	struct calc_window *w)
{
	int same;

	/* Up's place holds while its expression is unchanged. */
	if (w->recall >= 0) {
		same = calc_expression_same(&w->engine.expression, &w->recall_shown);
		if (same == 0)
			w->recall = -1;
	}

	/* A changed history is to be saved, and the menus told. */
	window_note_history(w, kl_clock_us());
	window_states(w);
}

/* Tells the menus the calculator's and the history's state. */
static void
window_states(
	struct calc_window *w)
{
	struct calc_menu_history history;

	/* What the menus show of the history. */
	history.shown = w->history_shown;
	history.kept = w->history_kept;
	history.empty = 0;
	if (w->history.count == 0)
		history.empty = 1;

	/* Only what changed is sent. */
	calc_menu_states(w->window, &w->engine, &history, w->scientific);
}

/* The sooner of two waits, where -1 is never. */
static int
window_sooner(
	int wait,
	int other)
{
	/* A wait of never changes nothing. */
	if (other < 0)
		return wait;

	/* The other, when it is the only one or the sooner. */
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
