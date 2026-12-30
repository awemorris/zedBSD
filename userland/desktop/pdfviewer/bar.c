/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The find field inside PDF Viewer's window: where the compositor shows no
 * titlebar, Ctrl+F (Edit > Find) opens a panel at the top right of the pages
 * with libkeiland's field in it, drawn by kl_ui over the frame after the
 * viewer's own drawing.  The field is libkeiland's own (an input method
 * composes in it, the on-screen keyboard types in it, and it has its undo and
 * its clipboard).  As its text changes the viewer looks for it; Enter goes to
 * the next place, Shift+Enter to the one before, Esc closes the panel; the
 * place's number ("Match 3 of 17") stands at the field's right.  A press
 * outside the panel leaves the keyboard to the pages; one on the field gives
 * it back.
 *
 * The panel's state and place are the viewer's (find.c); this file is
 * the part that speaks to libkeiland.
 *
 * The same panel asks a page's number (Go to Page, Ctrl+G): the field
 * starts with the page shown, all of it selected, "of N" at its right, and
 * Enter shows the page.  The question before a print (libkeiland's dialog)
 * is drawn here too, over the whole window, and takes every input of it.
 */

#include "window.h"

#include "userland/desktop/paths.h"

#include <stdio.h>
#include <string.h>

/* The fallback font for characters the viewer's font lacks. */
#define BAR_FALLBACK_FONT	KEILAND_DATADIR "/fonts/keiland-fallback.ttf"

/* The field's id among the panel's widgets, and the question's. */
#define BAR_FIELD		1U
#define BAR_DIALOG		2U

/* The buttons of the question before a print: the main one first, the one that cancels last. */
static const char *const bar_print_labels[] = { "Print", "Cancel" };

/* The evdev codes of Enter and the keypad's. */
#define BAR_KEY_ENTER		28U
#define BAR_KEY_KP_ENTER	96U

static int bar_question_input(struct pv_bar *bar, struct pv_app *app, const struct kl_window_event *event);
static int bar_inside(const struct pv_app *app, double x, double y);
static unsigned bar_panel(struct pv_bar *bar, struct pv_app *app, const struct kl_style *style);
static void bar_status(struct pv_app *app, char *out, size_t size);
static void bar_go(struct pv_app *app, const char *text);
static int bar_canvas(struct pv_bar *bar, uint32_t *pixels, size_t stride, int width, int height);

/*
 * Makes the panel's widgets and opens its font (the viewer's, path), once.
 * Returns 0, or ENOMEM; a font that cannot be opened leaves the field
 * without words drawn, as the viewer's own text is.
 */
int
pv_bar_open(
	struct pv_bar *bar,
	const char *path)
{
	int error;

	/* Nothing yet. */
	memset(bar, 0, sizeof(*bar));

	/* The widgets. */
	bar->ui = kl_ui_create();
	if (bar->ui == NULL)
		return ENOMEM;

	/* The font, the viewer's, with the desktop's fallback. */
	error = kl_text_open(&bar->text, path, BAR_FALLBACK_FONT);
	if (error != 0) {
		pv_log("BAR font-missing path=%s error=%d", path, error);
		return 0;
	}

	/* Succeeded: the panel can be shown. */
	bar->text_ready = 1;
	return 0;
}

/*
 * Frees the panel's widgets, its font and its canvas.
 */
void
pv_bar_close(
	struct pv_bar *bar)
{
	/* Each part that was made. */
	if (bar->canvas_ready)
		kl_canvas_release(&bar->canvas);
	if (bar->text_ready)
		kl_text_close(&bar->text);
	if (bar->ui != NULL)
		kl_ui_destroy(bar->ui);
	memset(bar, 0, sizeof(*bar));
}

/*
 * Gives the field the keyboard, with the words looked for last or the number
 * of the page shown (the panel just opened, or asked for again).
 */
void
pv_bar_focus(
	struct pv_bar *bar,
	struct pv_app *app)
{
	char number[24];
	size_t page;

	/* The widgets. */
	if (bar->ui == NULL)
		return;

	/* The page's number, all selected so that typing replaces it; else the words. */
	if (app->bar_page) {
		page = pv_app_current_page(app);
		(void)snprintf(number, sizeof(number), "%lu", (unsigned long)(page + 1U));
		kl_field_set(&bar->field, number);
		bar->field.anchor = 0;
	} else {
		kl_field_set(&bar->field, app->find_query);
	}

	/* The keyboard. */
	kl_ui_set_focus(bar->ui, BAR_FIELD, 0U);
	bar->focused = 1;
	app->dirty = 1;
}

/*
 * Takes one input of the window for the panel while it is open: the keys
 * and the input method's text while the field has the keyboard (Shift+Enter
 * goes back; the rest is the field's), the pointer and the fingers over
 * the panel.  A press elsewhere takes the keyboard from the field and is
 * the viewer's.  Returns 1 when the panel took the input.
 */
int
pv_bar_input(
	struct pv_bar *bar,
	struct pv_app *app,
	const struct kl_window_event *event)
{
	int inside;
	int shift;
	int taken;

	/* A question over the window takes its inputs before the panel. */
	if (app->ask_print && bar->ui != NULL) {
		taken = bar_question_input(bar, app, event);
		return taken;
	}

	/* Only while it is open. */
	if (!app->bar_open || bar->ui == NULL)
		return 0;

	/* The keys and the text while the field has the keyboard. */
	switch (event->kind) {
	case KL_WINDOW_KEY:
		if (!bar->focused)
			return 0;

		/* Control with F or G goes on to the viewer, which turns the panel to what it asks. */
		if ((event->modifiers & KL_MOD_CTRL) != 0U &&
		    (event->code == PV_KEY_F || event->code == PV_KEY_G))
			return 0;

		/* Shift+Enter: the place before (a page's field takes it as Enter). */
		shift = 0;
		if ((event->modifiers & KL_MOD_SHIFT) != 0U && !app->bar_page)
			shift = 1;
		if (event->pressed &&
		    shift &&
		    (event->code == BAR_KEY_ENTER ||
		     event->code == BAR_KEY_KP_ENTER)) {
			pv_find_next(app, -1);
			return 1;
		}

		/* Any other: the field's. */
		(void)kl_ui_window_input(bar->ui, event);
		app->dirty = 1;
		return 1;
	case KL_WINDOW_TEXT_COMMIT:
	case KL_WINDOW_TEXT_PREEDIT:
	case KL_WINDOW_TEXT_DELETE:
		if (!bar->focused)
			return 0;

		/* The input method's text, the field's. */
		(void)kl_ui_window_input(bar->ui, event);
		app->dirty = 1;
		return 1;
	case KL_WINDOW_TOUCH_MOTION:
	case KL_WINDOW_TOUCH_UP:
	case KL_WINDOW_TOUCH_CANCEL:
		if (!bar->touching)
			return 0;
		if (event->kind != KL_WINDOW_TOUCH_CANCEL && event->id != bar->touch_id)
			return 0;

		/* The finger that went down on the panel stays the panel's until it lifts. */
		(void)kl_ui_window_input(bar->ui, event);
		if (event->kind != KL_WINDOW_TOUCH_MOTION)
			bar->touching = 0;
		app->dirty = 1;
		return 1;
	case KL_WINDOW_MOTION:
	case KL_WINDOW_BUTTON:
	case KL_WINDOW_TOUCH_DOWN:
		break;
	default:
		return 0;
	}

	/* The pointer or a finger over the panel: the field's (a press there gives it the keyboard). */
	inside = bar_inside(app, event->x, event->y);
	if (inside) {
		(void)kl_ui_window_input(bar->ui, event);
		if (event->kind == KL_WINDOW_TOUCH_DOWN) {
			bar->touching = 1;
			bar->touch_id = event->id;
		}

		/* A press there gives the field the keyboard. */
		if (event->kind == KL_WINDOW_TOUCH_DOWN || (event->kind == KL_WINDOW_BUTTON && event->pressed)) {
			kl_ui_set_focus(bar->ui, BAR_FIELD, 0U);
			bar->focused = 1;
		}

		/* Drawn again. */
		app->dirty = 1;
		return 1;
	}

	/* A press elsewhere takes the keyboard from the field; the press is the viewer's. */
	if (event->kind == KL_WINDOW_TOUCH_DOWN || (event->kind == KL_WINDOW_BUTTON && event->pressed)) {
		if (bar->focused) {
			kl_ui_clear_focus(bar->ui);
			bar->focused = 0;
			app->dirty = 1;
		}
	}

	/* Not the panel's. */
	return 0;
}

/*
 * Draws the open panel over the frame (pixels, premultiplied, the
 * window's size) and takes what its field reported: words changed are
 * looked for, Enter goes on, Esc closes it.  Then the window's text input
 * follows the field's keyboard (with its caret's place).  Returns 1 when
 * the panel wants the next frame drawn by itself.
 */
int
pv_bar_draw(
	struct pv_bar *bar,
	struct pv_app *app,
	struct kl_window *window,
	uint32_t *pixels,
	size_t stride,
	int width,
	int height,
	uint64_t now_us)
{
	struct kl_style style;
	struct kl_event event;
	struct kl_rect rect;
	const struct kl_theme *theme;
	const char *labels[2];
	unsigned reported;
	unsigned index;
	int answer;
	int again;
	int taken;
	int error;

	/* Closed: the field has no keyboard and asks for no text input. */
	if ((!app->bar_open && !app->ask_print) || bar->ui == NULL || !bar->text_ready) {
		if (bar->ui != NULL && bar->focused) {
			kl_ui_clear_focus(bar->ui);
			bar->focused = 0;
			kl_ui_window_text(bar->ui, window);
		}

		/* Nothing drawn. */
		return 0;
	}

	/* The canvas over the frame. */
	error = bar_canvas(bar, pixels, stride, width, height);
	if (error != 0)
		return 0;

	/* The style: the canvas, the font and the desktop's theme. */
	theme = kl_theme_default();
	memset(&style, 0, sizeof(style));
	style.canvas = &bar->canvas;
	style.text = &bar->text;
	style.theme = theme;
	style.glass = 0;

	/* A frame of the widgets: the panel while it is open, then the question over it. */
	kl_ui_begin(bar->ui, now_us);
	reported = 0U;
	if (app->bar_open)
		reported = bar_panel(bar, app, &style);

	/* The question before a print, over the whole window. */
	answer = -1;
	if (app->ask_print) {
		rect.x = 0;
		rect.y = 0;
		rect.width = width;
		rect.height = height;
		for (index = 0; index < 2U; index++)
			labels[index] = kl_tr(bar_print_labels[index]);
		answer = kl_dialog(bar->ui, &style, BAR_DIALOG, &rect, app->ask_title, app->ask_body, labels, 2);
		bar->focused = 0;
	}
	again = kl_ui_end(bar->ui, now_us);

	/* What no part took is nothing. */
	for (;;) {
		taken = kl_ui_take(bar->ui, &event);
		if (taken == 0)
			break;
	}

	/* The words changed: looked for.  A page's number changed: asked anew. */
	if ((reported & KL_FIELD_CHANGED) != 0U) {
		if (app->bar_page) {
			app->bar_wrong = 0;
			app->dirty = 1;
		} else {
			pv_find_text(app, bar->field.text);
		}
	}

	/* Enter: the page, or the next place, the field keeping the keyboard where the panel stays. */
	if ((reported & KL_FIELD_SUBMITTED) != 0U) {
		if (app->bar_page)
			bar_go(app, bar->field.text);
		else
			pv_find_next(app, 1);
		if (app->bar_open) {
			kl_ui_set_focus(bar->ui, BAR_FIELD, 0U);
			bar->focused = 1;
		}
	}

	/* Esc: the panel closes. */
	if ((reported & KL_FIELD_CANCELLED) != 0U)
		pv_find_bar_close(app);

	/* The question answered: printed, or nothing sent. */
	if (answer >= 0) {
		if (answer == 0)
			app->want_print_now = 1;
		app->ask_print = 0;
		kl_ui_clear_focus(bar->ui);
		app->dirty = 1;
	}

	/* The text input while the field has the keyboard, at its caret. */
	kl_ui_window_text(bar->ui, window);

	/* Whether it moves by itself. */
	return again;
}

/* Tells whether a point of the window is on the open panel. */
static int
bar_inside(
	const struct pv_app *app,
	double x,
	double y)
{
	struct pv_bar_place place;

	/* The panel's rectangle. */
	pv_find_bar_place(app, &place);
	if (x < (double)place.x || x >= (double)(place.x + place.width))
		return 0;
	if (y < (double)place.y || y >= (double)(place.y + place.height))
		return 0;

	/* On it. */
	return 1;
}

/* Draws the panel with its field and what stands at its right, within a frame of the widgets; reports what the field did. */
static unsigned
bar_panel(
	struct pv_bar *bar,
	struct pv_app *app,
	const struct kl_style *style)
{
	struct pv_bar_place place;
	struct kl_rect rect;
	const struct kl_theme *theme;
	const char *placeholder;
	char status[96];
	unsigned reported;
	int baseline;

	/* The panel. */
	theme = style->theme;
	pv_find_bar_place(app, &place);
	kl_canvas_round(&bar->canvas, (float)place.x, (float)place.y, (float)place.width, (float)place.height, theme->card_radius, theme->panel);
	kl_canvas_round_border(&bar->canvas, (float)place.x, (float)place.y, (float)place.width, (float)place.height, theme->card_radius, 1.0f,
			       theme->panel_edge);

	/* The field. */
	rect.x = place.field_x;
	rect.y = place.field_y;
	rect.width = place.field_width;
	rect.height = place.field_height;
	placeholder = kl_tr("Find");
	if (app->bar_page)
		placeholder = kl_tr("Page");
	reported = kl_field(bar->ui, style, BAR_FIELD, &rect, &bar->field, placeholder);

	/* The place's number at its right, or the pages there are for a page's number. */
	bar_status(app, status, sizeof(status));
	if (status[0] != '\0') {
		baseline = kl_text_center(theme->text_small, place.y, place.height);
		(void)kl_text_draw_fit(&bar->text, &bar->canvas, place.status_x, baseline, status, theme->text_small, 0, PV_BAR_STATUS,
				       theme->text_secondary);
	}

	/* What the field did. */
	return reported;
}

/* Gives the question the keys, the text, the pointer and the fingers, which are its own while it shows; 1 when it was one. */
static int
bar_question_input(
	struct pv_bar *bar,
	struct pv_app *app,
	const struct kl_window_event *event)
{
	/* What is not input goes on to the window. */
	switch (event->kind) {
	case KL_WINDOW_KEY:
	case KL_WINDOW_TEXT_COMMIT:
	case KL_WINDOW_TEXT_PREEDIT:
	case KL_WINDOW_TEXT_DELETE:
	case KL_WINDOW_MOTION:
	case KL_WINDOW_LEAVE:
	case KL_WINDOW_BUTTON:
	case KL_WINDOW_AXIS:
	case KL_WINDOW_AXIS_STOP:
	case KL_WINDOW_TOUCH_DOWN:
	case KL_WINDOW_TOUCH_MOTION:
	case KL_WINDOW_TOUCH_UP:
	case KL_WINDOW_TOUCH_CANCEL:
		break;
	default:
		return 0;
	}

	/* The widgets', drawn again. */
	(void)kl_ui_window_input(bar->ui, event);
	app->dirty = 1;
	return 1;
}

/* Writes what stands at the field's right: the pages there are (or what was typed is none), or the place found. */
static void
bar_status(
	struct pv_app *app,
	char *out,
	size_t size)
{
	char count[24];

	/* The words looked for: the place's number. */
	if (!app->bar_page) {
		pv_find_status(app, out, size);
		return;
	}

	/* A page's number. */
	if (app->bar_wrong) {
		(void)snprintf(out, size, "%s", kl_tr("Not a page"));
		return;
	}

	/* The pages there are. */
	(void)snprintf(count, sizeof(count), "%lu", (unsigned long)app->document.count);
	(void)kl_tr_format(out, size, kl_tr("of {1}"), count, (const char *)NULL);
}

/* Shows the page whose number the field holds, and closes the panel; a text that is no number keeps it open. */
static void
bar_go(
	struct pv_app *app,
	const char *text)
{
	size_t index;
	int number;

	/* The page asked for. */
	number = pv_page_number(text, app->document.count, &index);
	if (!number) {
		app->bar_wrong = 1;
		app->dirty = 1;
		return;
	}

	/* Shown, the panel closed. */
	pv_app_go_to(app, index);
	pv_page_bar_close(app);
}

/* Keeps a canvas over the frame's pixels (made again when they change); returns 0 or the failure. */
static int
bar_canvas(
	struct pv_bar *bar,
	uint32_t *pixels,
	size_t stride,
	int width,
	int height)
{
	int error;

	/* The same pixels: the canvas stands. */
	if (bar->canvas_ready && bar->canvas.pixels == pixels && bar->canvas.stride == stride && bar->canvas.width == width &&
	    bar->canvas.height == height)
		return 0;

	/* A new one. */
	if (bar->canvas_ready)
		kl_canvas_release(&bar->canvas);
	bar->canvas_ready = 0;
	error = kl_canvas_init(&bar->canvas, pixels, stride, width, height);
	if (error != 0)
		return error;

	/* Succeeded. */
	bar->canvas_ready = 1;
	return 0;
}
