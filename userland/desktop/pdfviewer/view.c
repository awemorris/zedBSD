/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The view of PDF Viewer: how the pages are laid out, where the view is,
 * and what the keys, the pointer and the actions do to them.
 *
 * In the scroll mode the pages stand in one column, a gap apart, at one
 * scale (the widest page fits the width, or the tallest page fits the
 * window, or the user's zoom); the wheel, a drag and the keys move the
 * view along it.  In the page mode one page is shown at its own fitting
 * scale; a sideways drag moves it with the pointer and, let go far enough
 * or fast enough, turns to the next or the previous page, which slides in
 * (a swipe); the keys and the wheel turn pages too.
 *
 * The sidebar of page thumbnails takes the left of the window while it is
 * shown; a click on a thumbnail shows its page, the wheel and a drag scroll
 * the column, and the column follows the page in view.  An encrypted document
 * the empty password does not open shows the password card, which takes every
 * key and click until the document opens or the card is cancelled.
 *
 * A document is read by a worker (worker.h): opening one only starts it, the
 * document shown staying until pv_app_tick has the new one's answer, and the
 * pages drawn are collected there too.  Nothing here waits for either.
 *
 * Find and the selection (find.c): Ctrl+F gives the titlebar's find field the
 * keyboard, F3 and Shift+F3 show the next and the previous place found, a
 * press on a page's words selects instead of dragging the view, Ctrl+C copies
 * the selection, Esc lets both go.
 *
 * The touch screen's gestures (touch.c) use the places below
 * (pv_app_place_at, pv_app_show_place) to keep the point under two fingers
 * while they zoom, and end a swipe as the pointer's release does.
 *
 * Nothing here draws or speaks Wayland; draw.c draws what this lays out,
 * and main.c feeds it the window's input.
 */

#include "viewer.h"

#include "worker.h"

#include <keiland/keiland.h>

#include "userland/desktop/typed-log.h"

#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The zoom steps and bounds, in pixels per point. */
#define VIEW_ZOOM_STEP		1.25
#define VIEW_ZOOM_MIN		0.1
#define VIEW_ZOOM_MAX		6.0

/* How far a key or a wheel notch scrolls, in pixels. */
#define VIEW_KEY_STEP		48.0

/* How far the pointer moves before a press is a drag, in pixels. */
#define VIEW_DRAG_START		6

/* The share of the width, and the speed (pixels a millisecond), that let go of a swipe turn the page. */
#define VIEW_SWIPE_SHARE	0.18
#define VIEW_SWIPE_SPEED	0.6

/* How long a page turn slides, and how long the page indicator stays, in milliseconds. */
#define VIEW_TURN_MS		220U
#define VIEW_INDICATOR_MS	1400U

/*
 * How long the window's size must stay still before the pages are drawn again
 * at their new scale, in milliseconds (while the window is resized
 * the pages' rasters are stretched).
 */
#define VIEW_RESIZE_SETTLE_MS	200U

/* The wheel's travel that turns a page in the page mode, in pixels. */
#define VIEW_WHEEL_TURN		90.0

/* The size of the Open button of a window without a document. */
#define VIEW_OPEN_WIDTH		112
#define VIEW_OPEN_HEIGHT	34

/* The longest a message stays by default, in milliseconds. */
#define VIEW_MESSAGE_MS		6000U

/* How many codes the key tables cover (up to the space bar). */
#define VIEW_KEY_TABLE_SIZE	58U

/* How many thumbnails past the sidebar's view are drawn ahead. */
#define VIEW_THUMBNAIL_AHEAD	2U

/* The longest the program's end waits for the workers' threads, in milliseconds. */
#define VIEW_WORKERS_MS		500U

/*
 * The character each key types without shift, by evdev code; 0 for a key
 * that types none.  The US layout, as the compositor sends no keymap.
 */
static const char view_plain_keys[VIEW_KEY_TABLE_SIZE] = {
	0, 0, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', 0, 0,
	'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', 0, 0,
	'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`', 0, '\\',
	'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/', 0, '*', 0, ' '
};

/* The character each key types with shift, by evdev code. */
static const char view_shifted_keys[VIEW_KEY_TABLE_SIZE] = {
	0, 0, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', 0, 0,
	'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', 0, 0,
	'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~', 0, '|',
	'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?', 0, '*', 0, ' '
};

static size_t current_page(const struct pv_app *app);
static int toggle_key(const struct pv_event *event);
static void clamp_view(struct pv_app *app);
static void show_page(struct pv_app *app, size_t index);
static void start_turn(struct pv_app *app, int direction);
static void zoom_by(struct pv_app *app, double factor);
static void keep_anchor(struct pv_app *app, size_t page, double fraction);
static void handle_key(struct pv_app *app, const struct pv_event *event);
static void handle_button(struct pv_app *app, const struct pv_event *event);
static void handle_motion(struct pv_app *app, const struct pv_event *event);
static int ask_held_image(struct pv_app *app);
static int ask_view_needs(struct pv_app *app);
static void keep_image(struct pv_app *app, struct pv_answer *answer);
static void drop_drag_pixels(struct pv_app *app);
static void handle_axis(struct pv_app *app, const struct pv_event *event);
static void open_chooser(struct pv_app *app);
static const char *reason_of(int error);
static double page_mode_top(const struct pv_app *app);
static int begin_open(struct pv_app *app, const char *path, const char *password);
static void finish_open(struct pv_app *app, struct pv_answer *answer);
static void refuse_open(struct pv_app *app, const char *path, int error);
static void take_answers(struct pv_app *app);
static void relayout(struct pv_app *app);
static void show_contents(struct pv_app *app);
static int sidebar_takes(const struct pv_app *app, const struct pv_event *event, int sidebar);
static void sidebar_event(struct pv_app *app, const struct pv_event *event);
static int thumbnail_at(const struct pv_app *app, int y, size_t *index);
static void clamp_sidebar(struct pv_app *app);
static double thumbnail_largest(const struct pv_app *app);
static void reveal_thumbnail(struct pv_app *app, size_t index);
static void ask_password(struct pv_app *app, const char *path, int wrong);
static void password_event(struct pv_app *app, const struct pv_event *event);
static void password_key(struct pv_app *app, const struct pv_event *event);
static void submit_password(struct pv_app *app);
static void cancel_password(struct pv_app *app);
static void forget_password(struct pv_app *app);
static char key_character(uint32_t key, uint32_t modifiers);

/*
 * Starts the viewer with no document, at a window size.
 */
void
pv_app_init(
	struct pv_app *app,
	struct kl_text *text,
	int width,
	int height)
{
	/* Nothing open, the scroll mode fitting the width. */
	memset(app, 0, sizeof(*app));
	app->text = text;
	app->mode = PV_MODE_SCROLL;
	app->fit = PV_FIT_WIDTH;
	app->zoom = 1.0;
	app->window_width = width;
	app->width = width;
	app->height = height;
	app->now = pv_clock();
	app->find_page = (size_t)-1;
	app->dirty = 1;
}

/*
 * Frees the document.
 */
void
pv_app_release(
	struct pv_app *app)
{
	/* Closes what is open or being opened, forgets a password being typed, and words copied and an image's pixels that were not taken. */
	pv_app_close_document(app);
	pv_worker_close(app->opening);
	app->opening = NULL;
	forget_password(app);
	free(app->copy_text);
	app->copy_text = NULL;
	drop_drag_pixels(app);

	/* Gives the workers' threads a moment to end their helpers. */
	pv_workers_wait(VIEW_WORKERS_MS);
}

/*
 * Opens a PDF file in place of the one shown, which stays until the new one
 * has opened (pv_app_tick); a file that cannot be opened leaves a message
 * and the document shown before, and an encrypted one the empty password
 * does not open shows the password card.
 *
 * Returns 0 once the opening has started, or an errno value.
 */
int
pv_app_open(
	struct pv_app *app,
	const char *path)
{
	int error;

	/* Starts opening it without a password. */
	error = begin_open(app, path, NULL);
	if (error != 0)
		return error;

	/* Succeeded: the answer will show the document. */
	return 0;
}

/*
 * Closes the document shown, if any.
 */
void
pv_app_close_document(
	struct pv_app *app)
{
	/* Nothing to close without a document. */
	if (!app->has_document)
		return;

	/* Closes it and forgets the view. */
	pv_document_close(&app->document);
	app->has_document = 0;
	app->page = 0;
	app->scroll_x = 0.0;
	app->scroll_y = 0.0;
	app->swipe = 0.0;
	app->turning = 0;
	app->pressed = 0;
	app->dragging = 0;
	drop_drag_pixels(app);
	app->thumbnail_pressed = 0;
	app->thumbnail_dragging = 0;
	app->thumbnail_scroll = 0.0;
	pv_contents_end(app);
	app->contents = 0;
	app->contents_scroll = 0.0;
	app->sidebar_pull = 0.0;
	app->dirty = 1;

	/* Nothing selected or found (the pages' words went with them), no page asked for and no print asked. */
	pv_find_clear(app);
	pv_page_bar_close(app);
	app->ask_print = 0;

	/* The places were counted on its pages: those of the next document are counted anew. */
	app->find_counted = 0;
	app->find_total = 0;
	app->find_count_next = 0;

	/* The pages take the whole window again: the sidebar needs a document. */
	app->width = app->window_width;
}

/*
 * Takes a new window size, keeping the page in view.  The pages are not drawn
 * again for it at once: until the size has stayed still for
 * VIEW_RESIZE_SETTLE_MS (pv_app_tick), the frame shows their rasters
 * stretched to the new scale.
 */
void
pv_app_resize(
	struct pv_app *app,
	int width,
	int height)
{
	size_t page;

	/* Remembers the page before the layout changes. */
	page = current_page(app);

	/* The new size, the pages beside the sidebar when it is shown, and the same page at its top. */
	app->window_width = width;
	app->height = height;
	app->width = width - pv_app_sidebar_width(app);
	if (app->mode == PV_MODE_SCROLL && app->has_document)
		app->scroll_y = pv_app_page_top(app, page) - PV_MARGIN;
	clamp_view(app);
	clamp_sidebar(app);
	app->dirty = 1;

	/* The resize goes on from now: the rasters wait until it settles. */
	app->resizing = 1;
	app->resized_at = app->now;
}

/*
 * Handles one input from the window: the password card takes every one
 * while it is shown, the sidebar the pointer's in it, and the pages the
 * rest in their own coordinates (right of the sidebar).
 */
void
pv_app_event(
	struct pv_app *app,
	const struct pv_event *event)
{
	struct pv_event local;
	int sidebar;
	int taken;
	int shown;

	/*
	 * Each key pressed or repeated is logged for the tests, except on the
	 * password card, whose keys make the password.  A key's code tells
	 * what was typed, so it is written only when asked for.
	 */
	if (event->type == PV_EVENT_KEY && event->pressed && !app->asking_password) {
		shown = typed_log_shown();
		if (shown)
			pv_log("KEY key=%u modifiers=%u repeat=%d", event->key, event->modifiers, event->repeat);
		else
			pv_log("KEY modifiers=%u repeat=%d", event->modifiers, event->repeat);
	}

	/*
	 * A key held repeats only where more of the same makes sense (moving,
	 * zooming); a key that opens, closes, toggles or confirms does not,
	 * since a late release would do it again.
	 */
	if (event->type == PV_EVENT_KEY && event->repeat) {
		taken = toggle_key(event);
		if (taken)
			return;
	}

	/* The password card is in front of everything. */
	if (app->asking_password) {
		password_event(app, event);
		return;
	}

	/* The sidebar's pointer inputs. */
	sidebar = pv_app_sidebar_width(app);
	taken = sidebar_takes(app, event, sidebar);
	if (taken) {
		sidebar_event(app, event);
		return;
	}

	/* The pages' inputs, with the pointer where it is over them. */
	local = *event;
	local.x -= sidebar;

	/* Handles it by its kind (the selection takes the button and the motion first). */
	switch (local.type) {
	case PV_EVENT_KEY:
		if (local.pressed)
			handle_key(app, &local);
		break;
	case PV_EVENT_BUTTON:
		taken = pv_select_button(app, &local);
		if (!taken)
			handle_button(app, &local);
		break;
	case PV_EVENT_MOTION:
		taken = pv_select_motion(app, &local);
		if (!taken)
			handle_motion(app, &local);
		break;
	case PV_EVENT_AXIS:
		handle_axis(app, &local);
		break;
	case PV_EVENT_LEAVE:
		break;
	case PV_EVENT_ACTION:
		pv_app_action(app, (enum pv_action)local.action);
		break;
	}
}

/*
 * Carries out an action of the menus, the titlebar or the keys.
 */
void
pv_app_action(
	struct pv_app *app,
	enum pv_action action)
{
	size_t page;
	unsigned quarters;

	/* The page the view is on, which most actions keep. */
	page = current_page(app);
	pv_log("ACTION %d page=%lu", (int)action, (unsigned long)page);

	/* Carries out the action. */
	switch (action) {
	case PV_ACTION_OPEN:
		open_chooser(app);
		break;
	case PV_ACTION_CLOSE:
		/* Closes the document, or the window when none is open. */
		if (app->has_document)
			pv_app_close_document(app);
		else
			app->want_close = 1;
		break;
	case PV_ACTION_QUIT:
		app->want_close = 1;
		break;
	case PV_ACTION_ANNOTATE:
		if (app->has_document)
			app->want_annotate = 1;
		break;
	case PV_ACTION_PRINT:
		if (app->has_document)
			app->want_print = 1;
		break;
	case PV_ACTION_MODE_SCROLL:
		app->mode = PV_MODE_SCROLL;
		if (app->fit == PV_FIT_PAGE)
			app->fit = PV_FIT_WIDTH;
		app->swipe = 0.0;
		app->turning = 0;
		show_page(app, page);
		break;
	case PV_ACTION_MODE_PAGE:
		app->mode = PV_MODE_PAGE;
		if (app->fit == PV_FIT_WIDTH)
			app->fit = PV_FIT_PAGE;
		show_page(app, page);
		break;
	case PV_ACTION_FIT_WIDTH:
		app->fit = PV_FIT_WIDTH;
		show_page(app, page);
		break;
	case PV_ACTION_FIT_PAGE:
		app->fit = PV_FIT_PAGE;
		show_page(app, page);
		break;
	case PV_ACTION_ZOOM_IN:
		zoom_by(app, VIEW_ZOOM_STEP);
		break;
	case PV_ACTION_ZOOM_OUT:
		zoom_by(app, 1.0 / VIEW_ZOOM_STEP);
		break;
	case PV_ACTION_ZOOM_RESET:
		/* The mode's own fit. */
		app->fit = PV_FIT_WIDTH;
		if (app->mode == PV_MODE_PAGE)
			app->fit = PV_FIT_PAGE;
		show_page(app, page);
		break;
	case PV_ACTION_PREVIOUS:
		/* The page mode turns; the scroll mode scrolls to the page before. */
		if (app->mode == PV_MODE_PAGE)
			start_turn(app, -1);
		else if (page > 0)
			show_page(app, page - 1);
		break;
	case PV_ACTION_NEXT:
		/* The page mode turns; the scroll mode scrolls to the page after. */
		if (app->mode == PV_MODE_PAGE)
			start_turn(app, 1);
		else
			show_page(app, page + 1);
		break;
	case PV_ACTION_FIRST:
		show_page(app, 0);
		break;
	case PV_ACTION_LAST:
		if (app->has_document)
			show_page(app, app->document.count - 1);
		break;
	case PV_ACTION_THUMBNAILS:
		/* The sidebar comes or goes; the pages are laid out again around the same page, which it then shows. */
		app->thumbnails = !app->thumbnails;
		app->sidebar_asked = 0;
		app->thumbnail_followed = (size_t)-1;
		relayout(app);
		pv_log("THUMBNAILS shown=%d sidebar=%d", app->thumbnails, pv_app_sidebar_width(app));
		break;
	case PV_ACTION_CONTENTS:
		show_contents(app);
		break;
	case PV_ACTION_FIND:
		/* The titlebar's find field takes the keyboard (main.c). */
		app->want_find_focus = 1;
		break;
	case PV_ACTION_ROTATE_RIGHT:
	case PV_ACTION_ROTATE_LEFT:
		/* Every page a quarter turn; the page in view stays at its top, and a fit is chosen anew. */
		if (!app->has_document)
			break;
		quarters = 1U;
		if (action == PV_ACTION_ROTATE_LEFT)
			quarters = 3U;
		pv_document_turn(&app->document, quarters);
		app->scroll_x = 0.0;
		app->swipe = 0.0;
		app->turning = 0;
		app->thumbnail_followed = (size_t)-1;
		show_page(app, page);
		pv_log("ROTATE turns=%u", app->document.turns);
		break;
	case PV_ACTION_GO_TO_PAGE:
		/* The panel inside the window asks the page's number, with the titlebar too. */
		pv_page_bar_open(app);
		break;
	case PV_ACTION_FIND_NEXT:
		pv_find_next(app, 1);
		break;
	case PV_ACTION_FIND_PREVIOUS:
		pv_find_next(app, -1);
		break;
	case PV_ACTION_COPY:
		pv_select_copy(app, 1);
		break;
	case PV_ACTION_SELECT_ALL:
		pv_select_all(app);
		break;
	case PV_ACTION_NONE:
		break;
	}

	/* After any action the page indicator shows, and the frame is drawn again. */
	app->indicator_until = app->now + VIEW_INDICATOR_MS;
	app->dirty = 1;
}

/*
 * Moves time on: the page turn slides, and the indicator and the message
 * go when their time is up.  What is in view and still missing is asked for,
 * and then Find counts on.
 *
 * Returns how many milliseconds until something is due (-1 for nothing).
 */
int
pv_app_tick(
	struct pv_app *app,
	uint64_t now)
{
	double progress;
	double eased;
	size_t page;
	int sidebar;
	int counting;
	int holding;
	int due;

	/* The time of the frame. */
	app->now = now;
	due = -1;

	/* The answers that have come: a document opened, and the pages drawn. */
	take_answers(app);

	/* Slides the page turn, easing out, and ends it on the new page. */
	if (app->turning) {
		progress = (double)(now - app->turn_start) / (double)VIEW_TURN_MS;
		if (progress >= 1.0) {
			app->turning = 0;
			app->swipe = 0.0;
			if (app->turn_direction > 0)
				app->page++;
			if (app->turn_direction < 0)
				app->page--;
			app->scroll_y = 0.0;
			app->scroll_x = 0.0;
			clamp_view(app);
			pv_log("PAGE shown=%lu", (unsigned long)app->page);
		} else {
			eased = 1.0 - (1.0 - progress) * (1.0 - progress) * (1.0 - progress);
			app->swipe = app->turn_from + (app->turn_to - app->turn_from) * eased;
			due = 16;
		}

		/* The frame moves with the turn. */
		app->dirty = 1;
	}

	/* A resize settled: the pages are drawn again at their new scale. */
	if (app->resizing && now >= app->resized_at + VIEW_RESIZE_SETTLE_MS) {
		app->resizing = 0;
		app->dirty = 1;
		pv_log("RESIZE settled width=%d height=%d", app->window_width, app->height);
	}

	/* Until then, its settling is due. */
	if (app->resizing) {
		if (due < 0 || (int)(app->resized_at + VIEW_RESIZE_SETTLE_MS - now) < due)
			due = (int)(app->resized_at + VIEW_RESIZE_SETTLE_MS - now);
	}

	/* The indicator goes when its time is up. */
	if (app->indicator_until != 0 && now >= app->indicator_until) {
		app->indicator_until = 0;
		app->dirty = 1;
	}

	/* Until then, the indicator's end is due. */
	if (app->indicator_until != 0) {
		if (due < 0 || (int)(app->indicator_until - now) < due)
			due = (int)(app->indicator_until - now);
	}

	/* The sidebar follows the page in view, once each time the page changes. */
	sidebar = pv_app_sidebar_width(app);
	if (app->has_document && sidebar > 0) {
		page = current_page(app);
		if (page != app->thumbnail_followed) {
			app->thumbnail_followed = page;
			reveal_thumbnail(app, page);
		}
	}

	/* So does the message. */
	if (app->message[0] != '\0' &&
	    app->message_until != 0 &&
	    now >= app->message_until) {
		app->message[0] = '\0';
		app->dirty = 1;
	}

	/* Until then, the message's end is due. */
	if (app->message[0] != '\0' && app->message_until != 0) {
		if (due < 0 || (int)(app->message_until - now) < due)
			due = (int)(app->message_until - now);
	}

	/* A press held still asks for the image under it, before the count below asks for words. */
	holding = ask_held_image(app);
	if (holding >= 0 && (due < 0 || holding < due))
		due = holding;

	/*
	 * What is in view is asked for before the count, which would else keep
	 * the worker busy; its answer wakes the program.  Not while a frame is
	 * to be drawn: its drawing asks for the pages' pixels first.
	 */
	if (!app->dirty)
		(void)ask_view_needs(app);

	/* The places of Find are counted a few pages a tick. */
	counting = pv_find_tick(app);
	if (counting >= 0 && (due < 0 || counting < due))
		due = counting;

	/* Reports the wait. */
	return due;
}

/*
 * Asks for one thing the view will likely need next, while nothing else is
 * to be done: first what is in view and still missing (ask_view_needs), then
 * the pages after and before the page in view (and the second after in the
 * scroll mode).  The answer wakes the program.
 */
void
pv_app_prefetch(
	struct pv_app *app)
{
	const struct pv_page *shown;
	size_t candidates[3];
	size_t count;
	size_t index;
	size_t page;
	double scale;
	int asked;
	int error;

	/* Nothing while there is no document, or while the view moves (by the pointer or by touch) or the window is resized. */
	if (!app->has_document ||
	    app->turning ||
	    app->pressed ||
	    app->touching ||
	    app->zooming ||
	    app->resizing)
		return;

	/* What is in view comes first. */
	asked = ask_view_needs(app);
	if (asked)
		return;

	/* The pages to have ready: after, then before, the page in view. */
	page = current_page(app);
	count = 0;
	if (page + 1 < app->document.count) {
		candidates[count] = page + 1;
		count++;
	}

	/* The page before. */
	if (page > 0) {
		candidates[count] = page - 1;
		count++;
	}

	/* In the scroll mode, the second after. */
	if (app->mode == PV_MODE_SCROLL && page + 2 < app->document.count) {
		candidates[count] = page + 2;
		count++;
	}

	/* Asks for the first one without a raster at its scale; one the cache has no room for, or that cannot be drawn, is passed. */
	for (index = 0; index < count; index++) {
		scale = pv_app_scale(app, candidates[index]);
		error = pv_document_raster(&app->document, candidates[index], scale, 1, &shown);
		if (error == EAGAIN)
			return;
	}
}

/*
 * Reports the page the view is on (0 without a document).
 */
size_t
pv_app_current_page(
	const struct pv_app *app)
{
	size_t page;

	/* The page mode's page, or the scroll mode's across the middle. */
	page = current_page(app);

	/* Reports the page. */
	return page;
}

/*
 * Reports the scale a page is shown at, in pixels per point.
 */
double
pv_app_scale(
	const struct pv_app *app,
	size_t index)
{
	const struct pv_page *page;
	double width;
	double height;
	double room_width;
	double room_height;
	double scale;

	/* The user's zoom. */
	if (app->fit == PV_FIT_CUSTOM || !app->has_document)
		return app->zoom;

	/* The page fitted: the scroll mode fits the widest and tallest page, the page mode each page. */
	width = app->document.widest;
	height = app->document.tallest;
	if (app->mode == PV_MODE_PAGE && index < app->document.count) {
		page = &app->document.pages[index];
		width = page->width;
		height = page->height;
	}

	/* The room inside the margins, at least 16 pixels each way. */
	room_width = (double)app->width - 2.0 * PV_MARGIN;
	room_height = (double)app->height - 2.0 * PV_MARGIN;
	if (room_width < 16.0)
		room_width = 16.0;
	if (room_height < 16.0)
		room_height = 16.0;

	/* To the width, or to the whole page. */
	scale = room_width / width;
	if (app->fit == PV_FIT_PAGE && room_height / height < scale)
		scale = room_height / height;

	/* Keeps the scale within the zoom's bounds. */
	if (scale < VIEW_ZOOM_MIN)
		scale = VIEW_ZOOM_MIN;
	if (scale > VIEW_ZOOM_MAX)
		scale = VIEW_ZOOM_MAX;

	/* Reports the scale. */
	return scale;
}

/*
 * Reports how far the page mode's neighbour stands from the page shown,
 * centre to centre, in pixels: half of each page's width and two gaps.
 */
double
pv_app_neighbour_distance(
	const struct pv_app *app,
	size_t neighbour)
{
	double shown;
	double other;

	/* The two pages' widths at their scales. */
	shown = app->document.pages[app->page].width * pv_app_scale(app, app->page);
	other = app->document.pages[neighbour].width * pv_app_scale(app, neighbour);

	/* Reports the distance between their centres. */
	return (shown + other) / 2.0 + 2.0 * PV_GAP;
}

/*
 * Reports where a page's top is in the laid-out document, in pixels (the
 * scroll mode's column; the page mode's page is its only page).
 */
double
pv_app_page_top(
	const struct pv_app *app,
	size_t index)
{
	double top;
	double scale;
	size_t page;

	/* The page mode's one page. */
	if (app->mode == PV_MODE_PAGE) {
		top = page_mode_top(app);
		return top;
	}

	/* The pages above it, a gap apart, under the margin. */
	scale = pv_app_scale(app, 0);
	top = PV_MARGIN;
	for (page = 0; page < index && page < app->document.count; page++)
		top += app->document.pages[page].height * scale + PV_GAP;

	/* Reports the top. */
	return top;
}

/*
 * Reports the height of the laid-out document, in pixels.
 */
double
pv_app_content_height(
	const struct pv_app *app)
{
	double height;

	/* Nothing without a document. */
	if (!app->has_document)
		return 0.0;

	/* The page mode's page, with its margins. */
	if (app->mode == PV_MODE_PAGE) {
		height = app->document.pages[app->page].height * pv_app_scale(app, app->page) + 2.0 * PV_MARGIN;
		return height;
	}

	/* The column: the last page's bottom and the margin. */
	height = pv_app_page_top(app, app->document.count - 1);
	height += app->document.pages[app->document.count - 1].height * pv_app_scale(app, 0) + PV_MARGIN;

	/* Reports the height. */
	return height;
}

/*
 * Reports the width of the laid-out document, in pixels.
 */
double
pv_app_content_width(
	const struct pv_app *app)
{
	double width;

	/* Nothing without a document. */
	if (!app->has_document)
		return 0.0;

	/* The page mode's page, or the scroll mode's widest page, with the margins. */
	width = app->document.widest * pv_app_scale(app, 0);
	if (app->mode == PV_MODE_PAGE)
		width = app->document.pages[app->page].width * pv_app_scale(app, app->page);

	/* Reports the width. */
	return width + 2.0 * PV_MARGIN;
}

/*
 * Shows a message of something that went wrong over the view for a while
 * (0: until replaced), in red.
 */
void
pv_app_message(
	struct pv_app *app,
	const char *message,
	uint64_t duration)
{
	/* Keeps the text, in the desktop's language, and when it goes. */
	snprintf(app->message, sizeof(app->message), "%s", kl_tr(message));
	app->message_until = 0;
	if (duration != 0)
		app->message_until = app->now + duration;
	app->dirty = 1;
	app->message_plain = 0;
	pv_log("MESSAGE %s", message);
}

/* Shows a message of how something went, as pv_app_message, in the ordinary text's colour. */
void
pv_app_tell(
	struct pv_app *app,
	const char *message,
	uint64_t duration)
{
	/* The same card, its words plain. */
	pv_app_message(app, message, duration);
	app->message_plain = 1;
}

/* Places the button that opens a file on a window without a document. */
void
pv_app_open_button(
	const struct pv_app *app,
	int *x,
	int *y,
	int *width,
	int *height)
{
	/* Under the words, in the middle. */
	*width = VIEW_OPEN_WIDTH;
	*height = VIEW_OPEN_HEIGHT;
	*x = (app->width - VIEW_OPEN_WIDTH) / 2;
	*y = app->height / 2 + 44;
}

/*
 * Takes the file chooser's answer: the path chosen opens in place of the
 * document shown; NULL or an empty path says the chooser was cancelled.
 */
void
pv_app_chosen(
	struct pv_app *app,
	const char *path)
{
	/* The viewer no longer waits for the chooser. */
	app->choosing = 0;
	app->dirty = 1;

	/* Cancelled: the document shown stays. */
	if (path == NULL || path[0] == '\0') {
		pv_log("CHOOSER cancelled");
		return;
	}

	/* A file chosen is opened. */
	pv_log("CHOOSER chose path=%s", path);
	(void)pv_app_open(app, path);
}

/*
 * Reports the width of the sidebar of thumbnails: 0 unless it is asked
 * for, a document is open and the window leaves room for the pages.
 */
int
pv_app_sidebar_width(
	const struct pv_app *app)
{
	/* Not asked for, or nothing to show. */
	if (!app->thumbnails)
		return 0;
	if (!app->has_document)
		return 0;

	/* A window too narrow keeps its width for the pages. */
	if (app->window_width < PV_SIDEBAR_WIDTH + PV_SIDEBAR_ROOM)
		return 0;

	/* Reports the sidebar's width. */
	return PV_SIDEBAR_WIDTH;
}

/*
 * Asks main.c for the pages' context menu at a place over the pages.  It
 * does not open without a document, over the password card or the file
 * chooser, or while the pointer selects, drags or turns the pages.
 */
void
pv_app_ask_context(
	struct pv_app *app,
	int x,
	int y)
{
	/* Nothing to offer a menu for, or a card or the chooser in front. */
	if (!app->has_document || app->asking_password || app->choosing)
		return;

	/* The pointer is busy with the pages. */
	if (app->selecting || app->text_drag_armed || app->pressed || app->turning)
		return;

	/* The place in the window: right of the sidebar. */
	app->want_context = 1;
	app->context_x = x + pv_app_sidebar_width(app);
	app->context_y = y;
}

/*
 * Reports the pages whose slots meet the sidebar's view, the first and the
 * last (last < first for a document without pages).
 */
void
pv_thumbnail_range(
	const struct pv_app *app,
	size_t *first,
	size_t *last)
{
	double top;
	double bottom;

	/* Nothing without pages. */
	*first = 1;
	*last = 0;
	if (!app->has_document || app->document.count == 0)
		return;

	/* The slots across the view's top and its bottom, within the document. */
	top = app->thumbnail_scroll + app->sidebar_pull - PV_THUMBNAIL_TOP;
	bottom = top + (double)(app->height - pv_contents_switch_height(app));
	if (top < 0.0)
		top = 0.0;
	*first = (size_t)(top / PV_THUMBNAIL_SLOT);
	*last = (size_t)(bottom / PV_THUMBNAIL_SLOT);
	if (*last >= app->document.count)
		*last = app->document.count - 1;
	if (*first > *last)
		*first = *last;
}

/*
 * Places a page's thumbnail in the window: the page's shape fitted in the
 * sidebar's box, centred across and standing on the box's bottom, the
 * box in the page's slot.
 */
void
pv_thumbnail_place(
	const struct pv_app *app,
	size_t index,
	int *x,
	int *y,
	int *width,
	int *height)
{
	const struct pv_page *page;
	double scale;
	double tall_scale;
	double slot_top;

	/* The page fitted in the box, as document.c draws its thumbnail. */
	page = &app->document.pages[index];
	scale = (double)PV_THUMBNAIL_WIDTH / page->width;
	tall_scale = (double)PV_THUMBNAIL_HEIGHT / page->height;
	if (tall_scale < scale)
		scale = tall_scale;
	*width = (int)ceil(page->width * scale - 1e-6);
	*height = (int)ceil(page->height * scale - 1e-6);

	/* The box in the slot, under the slot's top space; the thumbnail centred across it, on its bottom. */
	slot_top = pv_contents_switch_height(app) + PV_THUMBNAIL_TOP + (double)index * PV_THUMBNAIL_SLOT - (app->thumbnail_scroll + app->sidebar_pull);
	*x = (PV_SIDEBAR_WIDTH - *width) / 2;
	*y = (int)floor(slot_top) + 8 + (PV_THUMBNAIL_HEIGHT - *height);
}

/*
 * Places the password card in the middle of the window, or of the part of it
 * the on-screen keyboard leaves.
 */
void
pv_password_layout(
	const struct pv_app *app,
	int *x,
	int *y,
	int *width,
	int *height)
{
	int shown_width;
	int shown_height;

	/* The part of the window the on-screen keyboard leaves (all of it without the keyboard). */
	shown_width = app->window_width - app->keyboard_right;
	shown_height = app->height - app->keyboard_bottom;
	if (shown_width < PV_PASSWORD_WIDTH / 2)
		shown_width = app->window_width;
	if (shown_height < PV_PASSWORD_HEIGHT)
		shown_height = app->height;

	/* The card's size, within that part less a margin. */
	*width = PV_PASSWORD_WIDTH;
	if (*width > shown_width - 24)
		*width = shown_width - 24;
	*height = PV_PASSWORD_HEIGHT;

	/* In its middle. */
	*x = (shown_width - *width) / 2;
	*y = (shown_height - *height) / 2;
}

/*
 * Gives the scroll of the column the sidebar shows: the table of contents'
 * or the thumbnails'.
 */
double *
pv_sidebar_scroll(
	struct pv_app *app)
{
	int contents;

	/* The column shown. */
	contents = pv_contents_shown(app);
	if (contents)
		return &app->contents_scroll;
	return &app->thumbnail_scroll;
}

/*
 * Gives the furthest the column the sidebar shows scrolls.
 */
double
pv_sidebar_largest(
	const struct pv_app *app)
{
	int contents;

	/* The column shown. */
	contents = pv_contents_shown(app);
	if (contents)
		return pv_contents_largest(app);
	return thumbnail_largest(app);
}

/*
 * Keeps the view within the laid-out document after it was moved from
 * outside (touch.c), and draws the frame again.
 */
void
pv_app_clamp(
	struct pv_app *app)
{
	/* Within the document, drawn again. */
	clamp_view(app);
	app->dirty = 1;
}

/*
 * Sets the user's zoom (within its bounds), without moving the view; the
 * caller places the view afterwards.
 */
void
pv_app_zoom_to(
	struct pv_app *app,
	double scale)
{
	/* Within the zoom's bounds. */
	if (scale < VIEW_ZOOM_MIN)
		scale = VIEW_ZOOM_MIN;
	if (scale > VIEW_ZOOM_MAX)
		scale = VIEW_ZOOM_MAX;

	/* The user's zoom from now on. */
	app->zoom = scale;
	app->fit = PV_FIT_CUSTOM;
	app->dirty = 1;
}

/*
 * Reports where a page's left edge is in the view, in pixels (the frame
 * draws it there, give or take the rounding to whole pixels): centred
 * when the pages fit across, otherwise moved by scroll_x.
 */
double
pv_app_page_left(
	const struct pv_app *app,
	size_t index)
{
	double width;
	double content_width;
	double left;

	/* The page's width, and the laid-out document's. */
	width = app->document.pages[index].width * pv_app_scale(app, index);
	content_width = pv_app_content_width(app);

	/* Centred across, or from the left of the view when the pages are wider. */
	left = ((double)app->width - width) / 2.0;
	if (app->mode == PV_MODE_SCROLL &&
	    content_width > (double)app->width)
		left = PV_MARGIN + (content_width - 2.0 * PV_MARGIN - width) / 2.0 - app->scroll_x;
	if (app->mode == PV_MODE_PAGE &&
	    width + 2.0 * PV_MARGIN > (double)app->width)
		left = PV_MARGIN - app->scroll_x;

	/* Reports the edge. */
	return left;
}

/*
 * Finds the place in the document under a point of the view (pixels from
 * the view's top left): the page whose slot holds it (the page mode's
 * page), and the point on that page in points.  Without a document the
 * place is page 0 at 0, 0.
 */
void
pv_app_place_at(
	const struct pv_app *app,
	double x,
	double y,
	struct pv_place *place)
{
	double down;
	double bottom;
	double scale;
	double top;
	double left;
	size_t page;

	/* Nothing to find without a document. */
	place->page = 0;
	place->x = 0.0;
	place->y = 0.0;
	if (!app->has_document)
		return;

	/* The page mode's page, or the scroll mode's page whose bottom (with its gap) is below the point. */
	page = app->page;
	if (app->mode == PV_MODE_SCROLL) {
		down = app->scroll_y + y;
		scale = pv_app_scale(app, 0);
		bottom = PV_MARGIN;
		for (page = 0; page + 1 < app->document.count; page++) {
			bottom += app->document.pages[page].height * scale + PV_GAP;
			if (bottom > down)
				break;
		}
	}

	/* The point on that page, in points. */
	scale = pv_app_scale(app, page);
	top = pv_app_page_top(app, page);
	left = pv_app_page_left(app, page);
	place->page = page;
	place->x = (x - left) / scale;
	place->y = (app->scroll_y + y - top) / scale;
}

/*
 * Moves the view so that a place in the document is under a point of the
 * view (as far as the document's ends allow; across, only when the pages
 * are wider than the view).
 */
void
pv_app_show_place(
	struct pv_app *app,
	const struct pv_place *place,
	double x,
	double y)
{
	double scale;
	double top;
	double left;
	double width;
	double content_width;

	/* Only a page the document has. */
	if (!app->has_document ||
	    place->page >= app->document.count)
		return;

	/* The page's scale, top and width in the layout now. */
	scale = pv_app_scale(app, place->page);
	top = pv_app_page_top(app, place->page);
	width = app->document.pages[place->page].width * scale;
	content_width = pv_app_content_width(app);

	/* Down: the place's height on the page under the point. */
	app->scroll_y = top + place->y * scale - y;

	/* Across: the page's left edge where the place lands under the point, when the pages scroll across. */
	left = x - place->x * scale;
	app->scroll_x = 0.0;
	if (app->mode == PV_MODE_SCROLL &&
	    content_width > (double)app->width)
		app->scroll_x = PV_MARGIN + (content_width - 2.0 * PV_MARGIN - width) / 2.0 - left;
	if (app->mode == PV_MODE_PAGE &&
	    width + 2.0 * PV_MARGIN > (double)app->width)
		app->scroll_x = PV_MARGIN - left;

	/* Within the document, drawn again. */
	clamp_view(app);
	app->dirty = 1;
}

/*
 * Shows a page (the page of a place found): its top in the scroll mode, the
 * page itself in the page mode.
 */
void
pv_app_go_to(
	struct pv_app *app,
	size_t index)
{
	/* The view's own way of showing a page. */
	show_page(app, index);
}

/*
 * Ends a sideways drag of the page mode's page: let go far enough (a share
 * of the width) or fast enough (velocity, pixels a millisecond, as the
 * page moved), it turns to the neighbour it moved toward; otherwise, or
 * when it may not turn (the touch was cancelled), it slides back.
 */
void
pv_app_swipe_end(
	struct pv_app *app,
	double velocity,
	int may_turn)
{
	double share;
	int direction;

	/* How far the page moved, as a share of the width. */
	share = app->swipe / (double)app->width;

	/* The direction it turns, if any. */
	direction = 0;
	if (may_turn) {
		if (share < -VIEW_SWIPE_SHARE ||
		    velocity < -VIEW_SWIPE_SPEED)
			direction = 1;
		if (share > VIEW_SWIPE_SHARE ||
		    velocity > VIEW_SWIPE_SPEED)
			direction = -1;
	}

	/* Turns, or slides back. */
	pv_log("SWIPE offset=%.0f velocity=%.2f direction=%d", app->swipe, velocity, direction);
	start_turn(app, direction);
}

/*
 * Writes a log line on standard error: PDFVIEWER and the message.  The
 * tests wait for these lines.
 */
void
pv_log(
	const char *format,
	...)
{
	va_list arguments;

	/* The prefix, the message and the end of the line, at once. */
	fputs("PDFVIEWER ", stderr);
	va_start(arguments, format);
	vfprintf(stderr, format, arguments);
	va_end(arguments);
	fputc('\n', stderr);
	fflush(stderr);
}

/*
 * Reports a monotonic time in milliseconds (0 when the clock cannot be read).
 */
uint64_t
pv_clock(void)
{
	struct timespec now;
	int status;

	/* The monotonic clock. */
	status = clock_gettime(CLOCK_MONOTONIC, &now);
	if (status != 0)
		return 0U;

	/* Reports it in milliseconds. */
	return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}

/* Finds the page the view is on: the page mode's page, or the one across the middle of the scroll mode's view. */
static size_t
current_page(
	const struct pv_app *app)
{
	double middle;
	double bottom;
	double scale;
	size_t page;

	/* No document is on page 0. */
	if (!app->has_document)
		return 0;

	/* The page mode's page. */
	if (app->mode == PV_MODE_PAGE)
		return app->page;

	/* The first page whose bottom (with its gap) is below the middle of the view. */
	middle = app->scroll_y + (double)app->height / 2.0;
	scale = pv_app_scale(app, 0);
	bottom = PV_MARGIN;
	for (page = 0; page < app->document.count; page++) {
		bottom += app->document.pages[page].height * scale + PV_GAP;
		if (bottom > middle)
			return page;
	}

	/* Below the last page. */
	return app->document.count - 1;
}

/* Keeps the view within the laid-out document. */
static void
clamp_view(
	struct pv_app *app)
{
	double largest;

	/* The page mode's page stays within the document. */
	if (app->has_document && app->page >= app->document.count)
		app->page = app->document.count - 1;

	/* The top of the view. */
	largest = pv_app_content_height(app) - (double)app->height;
	if (largest < 0.0)
		largest = 0.0;
	if (app->scroll_y > largest)
		app->scroll_y = largest;
	if (app->scroll_y < 0.0)
		app->scroll_y = 0.0;

	/* The left of the view. */
	largest = pv_app_content_width(app) - (double)app->width;
	if (largest < 0.0)
		largest = 0.0;
	if (app->scroll_x > largest)
		app->scroll_x = largest;
	if (app->scroll_x < 0.0)
		app->scroll_x = 0.0;
}

/* Shows a page: the scroll mode scrolls it to the top, the page mode shows it alone. */
static void
show_page(
	struct pv_app *app,
	size_t index)
{
	size_t current;

	/* Only a page the document has. */
	if (!app->has_document)
		return;
	if (index >= app->document.count)
		index = app->document.count - 1;

	/* Another page than the one shown: the turn's time starts (main.c logs when its frame is shown). */
	current = pv_app_current_page(app);
	if (index != current && app->turn_at == 0U)
		app->turn_at = pv_clock();

	/* Scrolls or switches to it. */
	if (app->mode == PV_MODE_SCROLL) {
		app->scroll_y = pv_app_page_top(app, index) - PV_MARGIN;
	} else {
		app->page = index;
		app->scroll_y = 0.0;
		app->swipe = 0.0;
		app->turning = 0;
	}

	/* The view stays within the document, and the indicator shows. */
	clamp_view(app);
	app->indicator_until = app->now + VIEW_INDICATOR_MS;
	app->dirty = 1;
	pv_log("PAGE shown=%lu", (unsigned long)index);
}

/*
 * Starts turning the page mode's page: +1 slides the next page in from the
 * right, -1 the previous one from the left, and 0 slides a dragged page
 * back; a turn past the first or the last page slides back.
 */
static void
start_turn(
	struct pv_app *app,
	int direction)
{
	double distance;

	/* Nothing turns without a document. */
	if (!app->has_document)
		return;

	/* A turn past either end slides back. */
	if (direction < 0 && app->page == 0)
		direction = 0;
	if (direction > 0 && app->page + 1 >= app->document.count)
		direction = 0;

	/* Slides from where the page is to where its neighbour stands, or back to rest. */
	distance = 0.0;
	if (direction > 0)
		distance = pv_app_neighbour_distance(app, app->page + 1);
	if (direction < 0)
		distance = pv_app_neighbour_distance(app, app->page - 1);
	app->turning = 1;
	if (direction != 0 && app->turn_at == 0U)
		app->turn_at = pv_clock();
	app->turn_from = app->swipe;
	app->turn_to = -(double)direction * distance;
	app->turn_direction = direction;
	app->turn_start = app->now;
	app->indicator_until = app->now + VIEW_INDICATOR_MS;
	app->dirty = 1;
	pv_log("TURN direction=%d from=%.0f", direction, app->turn_from);
}

/* Zooms by a factor, keeping the point in the middle of the view where it is. */
static void
zoom_by(
	struct pv_app *app,
	double factor)
{
	double scale;
	double middle;
	double top;
	double fraction;
	size_t page;

	/* Nothing to zoom without a document. */
	if (!app->has_document)
		return;

	/* Where the middle of the view is: which page, and how far down it. */
	page = current_page(app);
	scale = pv_app_scale(app, page);
	middle = app->scroll_y + (double)app->height / 2.0;
	top = pv_app_page_top(app, page);
	fraction = (middle - top) / (app->document.pages[page].height * scale);

	/* The new zoom, within its bounds. */
	scale *= factor;
	if (scale < VIEW_ZOOM_MIN)
		scale = VIEW_ZOOM_MIN;
	if (scale > VIEW_ZOOM_MAX)
		scale = VIEW_ZOOM_MAX;
	app->zoom = scale;
	app->fit = PV_FIT_CUSTOM;

	/* The same point in the middle again. */
	keep_anchor(app, page, fraction);
	pv_log("ZOOM scale=%.3f", scale);
}

/* Tells whether a key opens, closes, toggles or confirms something, so that its repeat is ignored. */
static int
toggle_key(
	const struct pv_event *event)
{
	/* With Control: open, close, quit, annotate, and the zoom's reset. */
	if ((event->modifiers & PV_MOD_CTRL) != 0) {
		switch (event->key) {
		case PV_KEY_O:
		case PV_KEY_W:
		case PV_KEY_Q:
		case PV_KEY_E:
		case PV_KEY_0:
		case PV_KEY_F:
		case PV_KEY_G:
		case PV_KEY_R:
		case PV_KEY_C:
			return 1;
		default:
			return 0;
		}
	}

	/* Alone: the thumbnails, the ends of the document, and the confirming and cancelling keys. */
	switch (event->key) {
	case PV_KEY_F9:
	case PV_KEY_HOME:
	case PV_KEY_END:
	case PV_KEY_ENTER:
	case PV_KEY_KP_ENTER:
	case PV_KEY_ESCAPE:
		return 1;
	default:
		break;
	}

	/* The rest may repeat. */
	return 0;
}

/* Scrolls so that a place (a share of a page's height) is in the middle of the view. */
static void
keep_anchor(
	struct pv_app *app,
	size_t page,
	double fraction)
{
	double scale;
	double top;
	double width;

	/* The page's top and scale in the new layout. */
	scale = pv_app_scale(app, page);
	top = pv_app_page_top(app, page);

	/* The place in the middle, and the view centred across. */
	app->scroll_y = top + fraction * app->document.pages[page].height * scale - (double)app->height / 2.0;
	width = pv_app_content_width(app);
	app->scroll_x = (width - (double)app->width) / 2.0;
	clamp_view(app);
	app->dirty = 1;
}

/* Handles a key press. */
static void
handle_key(
	struct pv_app *app,
	const struct pv_event *event)
{
	double page_height;
	double content_width;
	double content_height;
	int fits_across;
	int fits_down;

	/* The shortcuts with Control (the menus choose them first when the compositor has menus). */
	if ((event->modifiers & PV_MOD_CTRL) != 0) {
		switch (event->key) {
		case PV_KEY_O:
			pv_app_action(app, PV_ACTION_OPEN);
			break;
		case PV_KEY_W:
			pv_app_action(app, PV_ACTION_CLOSE);
			break;
		case PV_KEY_Q:
			pv_app_action(app, PV_ACTION_QUIT);
			break;
		case PV_KEY_E:
			pv_app_action(app, PV_ACTION_ANNOTATE);
			break;
		case PV_KEY_EQUAL:
		case PV_KEY_KP_PLUS:
			pv_app_action(app, PV_ACTION_ZOOM_IN);
			break;
		case PV_KEY_MINUS:
		case PV_KEY_KP_MINUS:
			pv_app_action(app, PV_ACTION_ZOOM_OUT);
			break;
		case PV_KEY_0:
			pv_app_action(app, PV_ACTION_ZOOM_RESET);
			break;
		case PV_KEY_F:
			pv_app_action(app, PV_ACTION_FIND);
			break;
		case PV_KEY_G:
			pv_app_action(app, PV_ACTION_GO_TO_PAGE);
			break;
		case PV_KEY_R:
			/* Right, or left with Shift. */
			if ((event->modifiers & PV_MOD_SHIFT) != 0)
				pv_app_action(app, PV_ACTION_ROTATE_LEFT);
			else
				pv_app_action(app, PV_ACTION_ROTATE_RIGHT);
			break;
		case PV_KEY_C:
			pv_app_action(app, PV_ACTION_COPY);
			break;
		case PV_KEY_A:
			pv_app_action(app, PV_ACTION_SELECT_ALL);
			break;
		default:
			break;
		}

		/* Control with any other key does nothing more. */
		return;
	}

	/*
	 * Whether the pages fit across and down: the arrows turn pages where
	 * there is nothing to scroll.
	 */
	fits_across = 0;
	content_width = pv_app_content_width(app);
	if (content_width <= (double)app->width)
		fits_across = 1;
	fits_down = 0;
	content_height = pv_app_content_height(app);
	if (content_height <= (double)app->height)
		fits_down = 1;

	/* The movement keys, by the mode. */
	page_height = (double)app->height - VIEW_KEY_STEP;
	switch (event->key) {
	case PV_KEY_PAGE_UP:
		/* The page mode turns back; the scroll mode scrolls up a screen. */
		if (app->mode == PV_MODE_PAGE)
			pv_app_action(app, PV_ACTION_PREVIOUS);
		else
			app->scroll_y -= page_height;
		break;
	case PV_KEY_PAGE_DOWN:
	case PV_KEY_SPACE:
		/* The page mode turns on; the scroll mode scrolls a screen, up with Shift. */
		if (app->mode == PV_MODE_PAGE)
			pv_app_action(app, PV_ACTION_NEXT);
		else if ((event->modifiers & PV_MOD_SHIFT) != 0)
			app->scroll_y -= page_height;
		else
			app->scroll_y += page_height;
		break;
	case PV_KEY_LEFT:
		/* Turns back, or scrolls left over pages wider than the window. */
		if (app->mode == PV_MODE_PAGE || fits_across)
			pv_app_action(app, PV_ACTION_PREVIOUS);
		else
			app->scroll_x -= VIEW_KEY_STEP;
		break;
	case PV_KEY_RIGHT:
		/* Turns on, or scrolls right over pages wider than the window. */
		if (app->mode == PV_MODE_PAGE || fits_across)
			pv_app_action(app, PV_ACTION_NEXT);
		else
			app->scroll_x += VIEW_KEY_STEP;
		break;
	case PV_KEY_UP:
		/* The page mode's page that fits turns back; anything else scrolls up. */
		if (app->mode == PV_MODE_PAGE && fits_down)
			pv_app_action(app, PV_ACTION_PREVIOUS);
		else
			app->scroll_y -= VIEW_KEY_STEP;
		break;
	case PV_KEY_DOWN:
		/* The page mode's page that fits turns on; anything else scrolls down. */
		if (app->mode == PV_MODE_PAGE && fits_down)
			pv_app_action(app, PV_ACTION_NEXT);
		else
			app->scroll_y += VIEW_KEY_STEP;
		break;
	case PV_KEY_HOME:
		pv_app_action(app, PV_ACTION_FIRST);
		break;
	case PV_KEY_END:
		pv_app_action(app, PV_ACTION_LAST);
		break;
	case PV_KEY_ENTER:
	case PV_KEY_KP_ENTER:
		/* Presses the Open button of a window without a document. */
		if (!app->has_document)
			pv_app_action(app, PV_ACTION_OPEN);
		break;
	case PV_KEY_F9:
		pv_app_action(app, PV_ACTION_THUMBNAILS);
		break;
	case PV_KEY_F3:
		/* The next place found, the one before with Shift. */
		if ((event->modifiers & PV_MOD_SHIFT) != 0)
			pv_app_action(app, PV_ACTION_FIND_PREVIOUS);
		else
			pv_app_action(app, PV_ACTION_FIND_NEXT);
		break;
	case PV_KEY_ESCAPE:
		/* The selection and the places found let go, and the find field inside the window closes. */
		if (app->bar_open && app->bar_page) {
			/* A page's panel closes alone, the marks kept. */
			pv_page_bar_close(app);
			break;
		}
		pv_find_clear(app);
		pv_find_bar_close(app);
		break;
	default:
		return;
	}

	/* The view stays within the document and is drawn again. */
	clamp_view(app);
	app->indicator_until = app->now + VIEW_INDICATOR_MS;
	app->dirty = 1;
}

/* Handles a pointer button: a press starts a drag or a swipe, a release ends it. */
static void
handle_button(
	struct pv_app *app,
	const struct pv_event *event)
{
	int x;
	int y;
	int width;
	int height;

	/*
	 * A right press asks for the context menu.  Its release is the menu's
	 * and may not come, so it starts no press of the pages.
	 */
	if (event->button == PV_BUTTON_RIGHT) {
		if (event->pressed)
			pv_app_ask_context(app, event->x, event->y);
		return;
	}

	/* Only the left button. */
	if (event->button != PV_BUTTON_LEFT)
		return;

	/* Without a document only the Open button acts. */
	if (!app->has_document) {
		pv_app_open_button(app, &x, &y, &width, &height);
		if (event->pressed && event->x >= x && event->x < x + width && event->y >= y && event->y < y + height)
			pv_app_action(app, PV_ACTION_OPEN);
		return;
	}

	/* A press starts a drag from where the view is. */
	if (event->pressed) {
		app->pressed = 1;
		app->dragging = 0;
		app->press_x = event->x;
		app->press_y = event->y;
		app->last_x = event->x;
		app->last_y = event->y;
		app->last_time = event->time;
		app->velocity_x = 0.0;
		app->press_scroll_x = app->scroll_x;
		app->press_scroll_y = app->scroll_y;

		/* The press is timed by the view's clock, and the image under it is to be asked anew. */
		app->press_now = app->now;
		app->press_mark++;
		app->image_asked = 0;
		drop_drag_pixels(app);
		return;
	}

	/* A release ends the press; a sideways drag of the page mode turns or slides back. */
	if (!app->pressed)
		return;
	app->pressed = 0;
	drop_drag_pixels(app);
	if (app->mode == PV_MODE_PAGE && app->dragging == 1)
		pv_app_swipe_end(app, app->velocity_x, 1);

	/* No drag goes on after a release. */
	app->dragging = 0;
}

/*
 * Handles the pointer's motion: a drag scrolls (the scroll mode, or the
 * page mode's page along its height), a sideways drag of the page mode
 * moves the page with the pointer.
 */
static void
handle_motion(
	struct pv_app *app,
	const struct pv_event *event)
{
	int moved_x;
	int moved_y;
	int distance_x;
	int distance_y;
	uint64_t elapsed;

	/* Only a press drags. */
	if (!app->pressed || app->turning)
		return;
	moved_x = event->x - app->press_x;
	moved_y = event->y - app->press_y;

	/* The drag starts once the pointer has moved far enough; the page mode chooses sideways or along. */
	distance_x = moved_x;
	if (distance_x < 0)
		distance_x = -distance_x;
	distance_y = moved_y;
	if (distance_y < 0)
		distance_y = -distance_y;
	if (app->dragging == 0) {
		if (distance_x < VIEW_DRAG_START && distance_y < VIEW_DRAG_START)
			return;

		/* A press held still on an image, whose pixels have come, drags the image out of the window, not the view. */
		if (app->drag_pixels != NULL) {
			app->pressed = 0;
			app->drag_request = PV_DRAG_IMAGE;
			pv_log("DND image page=%lu size=%dx%d", (unsigned long)app->drag_page, app->drag_width, app->drag_height);
			return;
		}

		/* The view's drag. */
		app->dragging = 2;
		if (app->mode == PV_MODE_PAGE && distance_x >= distance_y)
			app->dragging = 1;
	}

	/* The speed across, for the swipe's release, smoothed over the last moves. */
	elapsed = event->time - app->last_time;
	if (elapsed > 0) {
		app->velocity_x = app->velocity_x * 0.4 + 0.6 * (double)(event->x - app->last_x) / (double)elapsed;
	}

	/* The pointer's last place and time. */
	app->last_x = event->x;
	app->last_y = event->y;
	app->last_time = event->time;

	/* A swipe follows the pointer across, resisting past the first and the last page. */
	if (app->dragging == 1) {
		app->swipe = (double)moved_x;
		if (app->page == 0 && app->swipe > 0.0)
			app->swipe /= 3.0;
		if (app->page + 1 >= app->document.count && app->swipe < 0.0)
			app->swipe /= 3.0;
		app->dirty = 1;
		return;
	}

	/* A drag moves the view with the pointer. */
	app->scroll_x = app->press_scroll_x - (double)moved_x;
	app->scroll_y = app->press_scroll_y - (double)moved_y;
	clamp_view(app);
	app->indicator_until = app->now + VIEW_INDICATOR_MS;
	app->dirty = 1;
}

/* Handles the wheel: Control zooms, the scroll mode scrolls, the page mode scrolls a tall page or turns. */
static void
handle_axis(
	struct pv_app *app,
	const struct pv_event *event)
{
	double largest;

	/* Control and the wheel zoom. */
	if ((event->modifiers & PV_MOD_CTRL) != 0) {
		if (event->scroll < 0)
			pv_app_action(app, PV_ACTION_ZOOM_IN);
		if (event->scroll > 0)
			pv_app_action(app, PV_ACTION_ZOOM_OUT);
		return;
	}

	/* The page mode turns at the page's ends. */
	if (app->mode == PV_MODE_PAGE && !app->turning) {
		largest = pv_app_content_height(app) - (double)app->height;
		if (largest < 0.0)
			largest = 0.0;
		if ((event->scroll > 0 &&
		     app->scroll_y >= largest) ||
		    (event->scroll < 0 &&
		     app->scroll_y <= 0.0)) {
			app->wheel += (double)event->scroll;
			if (app->wheel >= VIEW_WHEEL_TURN) {
				app->wheel = 0.0;
				pv_app_action(app, PV_ACTION_NEXT);
			} else if (app->wheel <= -VIEW_WHEEL_TURN) {
				app->wheel = 0.0;
				pv_app_action(app, PV_ACTION_PREVIOUS);
			}

			/* The wheel turned the page, or gathered toward a turn, and scrolls nothing. */
			return;
		}
	}

	/* Scrolls the view. */
	app->wheel = 0.0;
	app->scroll_y += (double)event->scroll;
	clamp_view(app);
	app->indicator_until = app->now + VIEW_INDICATOR_MS;
	app->dirty = 1;
}

/*
 * Asks for the file chooser (libkeiland's, which the window shows: main.c) at
 * the open document's folder, or the home folder.
 */
static void
open_chooser(
	struct pv_app *app)
{
	char folder[PV_PATH_MAX];
	const char *home;
	char *slash;

	/* The document's folder, the home folder, or the root. */
	folder[0] = '\0';
	if (app->has_document) {
		snprintf(folder, sizeof(folder), "%s", app->document.path);
		slash = strrchr(folder, '/');
		if (slash != NULL && slash != folder)
			*slash = '\0';
		if (slash == NULL)
			snprintf(folder, sizeof(folder), ".");
	}

	/* Without a document, the home folder, or the root. */
	if (folder[0] == '\0') {
		home = getenv("HOME");
		if (home == NULL || home[0] == '\0')
			home = "/";
		snprintf(folder, sizeof(folder), "%s", home);
	}

	/* The viewer waits for the chooser's answer (pv_app_chosen); the chooser starts in that folder. */
	snprintf(app->chooser_folder, sizeof(app->chooser_folder), "%s", folder);
	app->choosing = 1;
	app->dirty = 1;
	pv_log("CHOOSER open folder=%s", app->chooser_folder);
}

/* Says in words why a file could not be opened. */
static const char *
reason_of(
	int error)
{
	const char *words;

	/* The reasons the reader and the system give. */
	if (error == ENOTSUP)
		return "it uses PDF features this version does not read yet";
	if (error == PDF_EFORMAT)
		return "the file is damaged or is not a PDF";
	if (error == ENOENT)
		return "there is no such file";
	if (error == EACCES)
		return "permission denied";
	if (error == ENOMEM)
		return "not enough memory";
	if (error == EFBIG)
		return "the file is too large";
	if (error == EINVAL)
		return "the document has no pages";
	if (error == ECHILD)
		return "the PDF reader could not be started";

	/* Anything else, by the system's words. */
	words = strerror(error);
	return words;
}

/*
 * Starts opening a document with a password (NULL: none) in a worker of its
 * own, in place of one still being opened; the document shown stays until
 * finish_open has the new one.  A worker that cannot be started leaves a
 * message.
 *
 * Returns 0, or an errno value.
 */
static int
begin_open(
	struct pv_app *app,
	const char *path,
	const char *password)
{
	int error;

	/* An opening still under way is given up. */
	pv_worker_close(app->opening);
	app->opening = NULL;

	/* Keeps what the answer will be about. */
	snprintf(app->opening_path, sizeof(app->opening_path), "%s", path);
	app->opening_tried = 0;
	if (password != NULL)
		app->opening_tried = 1;

	/* Starts the worker, which opens the document on its own thread. */
	error = pv_worker_start(path, password, app->wake, app->wake_context, &app->opening);
	if (error != 0) {
		refuse_open(app, path, error);
		return error;
	}

	/* Succeeded: its first answer says how the opening went. */
	return 0;
}

/*
 * Takes the answer of the document being opened: it takes the place of the
 * one shown, or an encrypted one the password does not open shows the
 * password card (saying so when a password was tried), or a message says why
 * not.
 */
static void
finish_open(
	struct pv_app *app,
	struct pv_answer *answer)
{
	struct pv_document opened;
	struct pv_worker *worker;
	int error;

	/* The worker is no longer the opening one: it goes to the document, or goes. */
	worker = app->opening;
	app->opening = NULL;

	/* An encrypted document needs a (another) password: the card asks for it. */
	error = answer->error;
	if (error != 0 && answer->locked) {
		pv_log("OPEN failed path=%s error=%d", app->opening_path, error);
		pv_worker_close(worker);
		ask_password(app, app->opening_path, app->opening_tried);
		return;
	}

	/* Makes the document of what the worker read, the one shown staying until then. */
	if (error == 0)
		error = pv_document_adopt(&opened, app->opening_path, worker, answer);

	/* Anything else is told in words, over the card when a password was tried. */
	if (error != 0) {
		pv_worker_close(worker);
		if (app->opening_tried)
			app->asking_password = 0;
		refuse_open(app, app->opening_path, error);
		return;
	}

	/* The document shown before goes, and the new one takes its place. */
	pv_app_close_document(app);
	app->document = opened;

	/* Starts at its first page, fitting the mode, the sidebar at its top. */
	app->has_document = 1;
	app->opened = 1;
	app->page = 0;
	app->scroll_x = 0.0;
	app->scroll_y = 0.0;
	app->swipe = 0.0;
	app->turning = 0;
	app->fit = PV_FIT_WIDTH;
	if (app->mode == PV_MODE_PAGE)
		app->fit = PV_FIT_PAGE;
	app->message[0] = '\0';
	app->indicator_until = app->now + VIEW_INDICATOR_MS;
	app->thumbnail_scroll = 0.0;
	app->thumbnail_followed = 0;
	app->contents = 0;
	app->contents_scroll = 0.0;
	app->sidebar_pull = 0.0;
	pv_contents_start(app);
	app->width = app->window_width - pv_app_sidebar_width(app);
	clamp_view(app);
	app->dirty = 1;

	/* The password card, if one was shown, is done with. */
	forget_password(app);
	app->asking_password = 0;
	app->password_wrong = 0;

	/* Succeeded: the document is shown. */
	pv_log("OPEN path=%s pages=%lu", app->opening_path, (unsigned long)app->document.count);
	if (app->opening_tried)
		pv_log("PASSWORD accepted path=%s", app->opening_path);
}

/* Says why a document could not be opened, in a message and in the log. */
static void
refuse_open(
	struct pv_app *app,
	const char *path,
	int error)
{
	char message[sizeof(app->message)];
	const char *name;
	const char *reason;

	/* The file's name without its folder. */
	name = strrchr(path, '/');
	if (name == NULL) {
		name = path;
	} else {
		name++;
	}

	/* Told in words, and logged for the tests. */
	reason = reason_of(error);
	(void)kl_tr_format(message, sizeof(message), kl_tr("Cannot open {1}: {2}."), name, kl_tr(reason), (const char *)NULL);
	pv_app_message(app, message, VIEW_MESSAGE_MS * 2U);
	pv_log("OPEN failed path=%s error=%d", path, error);
}

/*
 * Takes the answers that have come: that of a document being opened, then the
 * drawings and words of the one shown, which ask for a new frame when they are
 * in view.
 */
static void
take_answers(
	struct pv_app *app)
{
	struct pv_answer answer;
	const struct pv_page *page;
	int taken;

	/* The document being opened. */
	if (app->opening != NULL) {
		taken = pv_worker_take(app->opening, &answer);
		if (taken != 0) {
			finish_open(app, &answer);
			pv_answer_release(&answer);
		}
	}

	/* What the document shown has been answered. */
	while (app->has_document) {
		taken = pv_document_collect(&app->document, &answer);
		if (taken == 0)
			break;

		/* An answer that is no drawing and no words is an image, which the press that asked may keep. */
		if (taken == 2) {
			if (answer.ask.kind == PV_ASK_IMAGE)
				keep_image(app, &answer);
			pv_answer_release(&answer);

			/* A page in view that found the worker busy is asked for again by a new frame. */
			if (app->document.wanted)
				app->dirty = 1;
			continue;
		}

		/* A frame shows a thumbnail, a page in view, or asks again for one still wanted. */
		page = &app->document.pages[answer.ask.page];
		if (answer.ask.thumbnail ||
		    app->document.wanted ||
		    page->used > app->document.frame)
			app->dirty = 1;
	}
}

/* Lays the pages out again beside the sidebar (or without it), keeping the page in view. */
static void
relayout(
	struct pv_app *app)
{
	size_t page;

	/* The page in view before the width changes. */
	page = current_page(app);

	/* The pages' width, and the same page at the top of the scroll mode's view. */
	app->width = app->window_width - pv_app_sidebar_width(app);
	if (app->mode == PV_MODE_SCROLL && app->has_document)
		app->scroll_y = pv_app_page_top(app, page) - PV_MARGIN;
	clamp_view(app);
	clamp_sidebar(app);
	app->dirty = 1;
}

/* Shows the table of contents in the sidebar, opening it if need be; asked again while shown, the thumbnails. */
static void
show_contents(
	struct pv_app *app)
{
	int switch_height;
	int sidebar;

	/* Only a document with a table of contents. */
	switch_height = pv_contents_switch_height(app);
	if (switch_height == 0)
		return;
	app->sidebar_asked = 0;

	/* The other column when the contents are shown, else the contents, the sidebar open. */
	app->sidebar_pull = 0.0;
	sidebar = pv_app_sidebar_width(app);
	if (sidebar > 0 && app->contents) {
		app->contents = 0;
	} else {
		app->contents = 1;
		if (!app->thumbnails) {
			app->thumbnails = 1;
			app->thumbnail_followed = (size_t)-1;
			relayout(app);
		}
	}

	clamp_sidebar(app);
	app->dirty = 1;
	pv_log("CONTENTS shown=%d", app->contents);
}

/*
 * Tells whether a pointer input is the sidebar's: a press on it (not while
 * the pages are dragged), the moves and the release of that press, and the
 * wheel over it.
 */
static int
sidebar_takes(
	const struct pv_app *app,
	const struct pv_event *event,
	int sidebar)
{
	/* No sidebar takes nothing. */
	if (sidebar == 0)
		return 0;

	/* A press the sidebar took keeps its moves and its release. */
	if (app->thumbnail_pressed) {
		if (event->type == PV_EVENT_BUTTON)
			return 1;
		if (event->type == PV_EVENT_MOTION)
			return 1;
	}

	/* A drag of the pages keeps the pointer even over the sidebar. */
	if (app->pressed)
		return 0;

	/* A press or the wheel over the sidebar. */
	if (event->x >= sidebar)
		return 0;
	if (event->type == PV_EVENT_BUTTON && event->pressed)
		return 1;
	if (event->type == PV_EVENT_AXIS)
		return 1;

	/* Anything else goes to the pages. */
	return 0;
}

/*
 * Handles the sidebar's pointer input: a press and a release in place
 * chooses the switch's column, the contents' row or the thumbnail under it,
 * a press moved along drags the column, and the wheel scrolls it.
 */
static void
sidebar_event(
	struct pv_app *app,
	const struct pv_event *event)
{
	size_t index;
	size_t row;
	double *scroll;
	int arrow;
	int moved;
	int found;
	int contents;
	int switch_height;

	/* The column the sidebar shows. */
	contents = pv_contents_shown(app);
	scroll = &app->thumbnail_scroll;
	if (contents)
		scroll = &app->contents_scroll;

	/* Handles it by its kind. */
	switch (event->type) {
	case PV_EVENT_BUTTON:
		/* Only the left button. */
		if (event->button != PV_BUTTON_LEFT)
			return;

		/* A press starts in place. */
		if (event->pressed) {
			app->thumbnail_pressed = 1;
			app->thumbnail_dragging = 0;
			app->thumbnail_press_y = event->y;
			app->thumbnail_press_scroll = *scroll;
			return;
		}

		/* A release ends the press; one that did not drag chooses the thumbnail under it. */
		app->thumbnail_pressed = 0;
		if (app->thumbnail_dragging) {
			app->thumbnail_dragging = 0;
			return;
		}

		/* The switch over the columns chooses one by its half. */
		switch_height = pv_contents_switch_height(app);
		if (event->y < switch_height) {
			app->contents = event->x >= PV_SIDEBAR_WIDTH / 2;
			app->sidebar_pull = 0.0;
			clamp_sidebar(app);
			app->dirty = 1;
			pv_log("CONTENTS shown=%d", app->contents);
			return;
		}

		/* The contents' row under the release. */
		if (contents) {
			found = pv_contents_row_at(app, event->y, &row, &arrow, event->x);
			if (found)
				pv_contents_choose(app, row, arrow);
			return;
		}

		/* The thumbnail under the release, when there is one, shows its page. */
		found = thumbnail_at(app, event->y, &index);
		if (!found)
			return;
		pv_log("THUMBNAIL chose page=%lu", (unsigned long)index);
		show_page(app, index);
		break;
	case PV_EVENT_MOTION:
		/* The column moves with the pointer once it has moved far enough. */
		moved = event->y - app->thumbnail_press_y;
		if (!app->thumbnail_dragging) {
			if (moved < VIEW_DRAG_START && moved > -VIEW_DRAG_START)
				return;
			app->thumbnail_dragging = 1;
		}

		/* The column follows the pointer. */
		*scroll = app->thumbnail_press_scroll - (double)moved;
		clamp_sidebar(app);
		app->dirty = 1;
		break;
	case PV_EVENT_AXIS:
		/* The wheel scrolls the column. */
		*scroll += (double)event->scroll;
		clamp_sidebar(app);
		app->dirty = 1;
		break;
	case PV_EVENT_KEY:
	case PV_EVENT_LEAVE:
	case PV_EVENT_ACTION:
		break;
	}
}

/* Finds the page whose slot is at a height of the sidebar; 0 when none is. */
static int
thumbnail_at(
	const struct pv_app *app,
	int y,
	size_t *index)
{
	double place;

	/* The place in the column, under the switch and the space above the first slot. */
	place = (double)(y - pv_contents_switch_height(app)) + app->thumbnail_scroll + app->sidebar_pull - PV_THUMBNAIL_TOP;
	if (place < 0.0)
		return 0;

	/* The slot there, when the document has that page. */
	*index = (size_t)(place / PV_THUMBNAIL_SLOT);
	if (*index >= app->document.count)
		return 0;

	/* Found: the page of the slot. */
	return 1;
}

/* Keeps the sidebar's view within its column of thumbnails. */
static void
clamp_sidebar(
	struct pv_app *app)
{
	double largest;

	/* The view's top within the column. */
	largest = thumbnail_largest(app);
	if (app->thumbnail_scroll > largest)
		app->thumbnail_scroll = largest;
	if (app->thumbnail_scroll < 0.0)
		app->thumbnail_scroll = 0.0;

	/* The contents' column too. */
	pv_contents_clamp(app);
}

/* Gives the furthest the column of thumbnails scrolls. */
static double
thumbnail_largest(
	const struct pv_app *app)
{
	double largest;

	/* The column's height, with the space above and below, less the view's below the switch. */
	largest = 2.0 * PV_THUMBNAIL_TOP + (double)app->document.count * PV_THUMBNAIL_SLOT - (double)(app->height - pv_contents_switch_height(app));
	if (!app->has_document)
		largest = 0.0;
	if (largest < 0.0)
		largest = 0.0;
	return largest;
}

/* Scrolls the sidebar the least that shows a page's whole slot. */
static void
reveal_thumbnail(
	struct pv_app *app,
	size_t index)
{
	double top;
	double bottom;
	double view;

	/* The slot's top and bottom in the column, with the space around it. */
	top = (double)index * PV_THUMBNAIL_SLOT;
	bottom = top + PV_THUMBNAIL_SLOT + 2.0 * PV_THUMBNAIL_TOP;

	/* Up to its top, or down to its bottom, in the view below the switch. */
	view = (double)(app->height - pv_contents_switch_height(app));
	if (top < app->thumbnail_scroll)
		app->thumbnail_scroll = top;
	if (bottom > app->thumbnail_scroll + view)
		app->thumbnail_scroll = bottom - view;
	clamp_sidebar(app);
	app->dirty = 1;
}

/* Shows the password card for a document, empty, saying whether a password was just refused. */
static void
ask_password(
	struct pv_app *app,
	const char *path,
	int wrong)
{
	/* The document it is for, nothing typed. */
	snprintf(app->password_path, sizeof(app->password_path), "%s", path);
	forget_password(app);
	app->asking_password = 1;
	app->password_wrong = wrong;
	app->choosing = 0;
	app->dirty = 1;

	/*
	 * The find field inside the window takes the keys before the card
	 * does, so it closes: what is typed is the password, never a search.
	 */
	pv_find_bar_close(app);

	/* A Find asked for just before is dropped too, so that no field takes the keys. */
	app->want_find_focus = 0;

	/* The log the tests read; never the password. */
	pv_log("PASSWORD asked path=%s wrong=%d", path, wrong);
}

/*
 * Handles an input while the password card is shown: the keys type, a
 * click on Open tries the password and one on Cancel closes the card.
 */
static void
password_event(
	struct pv_app *app,
	const struct pv_event *event)
{
	int x;
	int y;
	int width;
	int height;
	int open_x;
	int cancel_x;
	int buttons_y;

	/* A key pressed. */
	if (event->type == PV_EVENT_KEY) {
		if (event->pressed)
			password_key(app, event);
		return;
	}

	/* Only a press of the left button is a click. */
	if (event->type != PV_EVENT_BUTTON)
		return;
	if (event->button != PV_BUTTON_LEFT || !event->pressed)
		return;

	/* Where the buttons are: Open in the card's bottom right corner, Cancel before it. */
	pv_password_layout(app, &x, &y, &width, &height);
	open_x = x + width - PV_PASSWORD_BUTTON_INSET - PV_PASSWORD_BUTTON_WIDTH;
	cancel_x = open_x - 12 - PV_PASSWORD_BUTTON_WIDTH;
	buttons_y = y + height - PV_PASSWORD_BUTTON_INSET - PV_PASSWORD_BUTTON_HEIGHT;

	/* A click outside the buttons' row does nothing. */
	if (event->y < buttons_y || event->y >= buttons_y + PV_PASSWORD_BUTTON_HEIGHT)
		return;

	/* Open tries the password. */
	if (event->x >= open_x && event->x < open_x + PV_PASSWORD_BUTTON_WIDTH) {
		submit_password(app);
		return;
	}

	/* Cancel closes the card. */
	if (event->x >= cancel_x && event->x < cancel_x + PV_PASSWORD_BUTTON_WIDTH)
		cancel_password(app);
}

/* Handles a key on the password card: Enter tries, Escape cancels, Backspace erases, and the rest type. */
static void
password_key(
	struct pv_app *app,
	const struct pv_event *event)
{
	char character;

	/* Handles the keys that are commands. */
	switch (event->key) {
	case PV_KEY_ENTER:
	case PV_KEY_KP_ENTER:
		submit_password(app);
		return;
	case PV_KEY_ESCAPE:
		cancel_password(app);
		return;
	case PV_KEY_BACKSPACE:
		/* The last character goes, when there is one. */
		if (app->password_length == 0)
			return;
		app->password_length--;
		app->password[app->password_length] = '\0';
		app->dirty = 1;
		return;
	default:
		break;
	}

	/* A key that types a character adds it, within the longest password. */
	character = key_character(event->key, event->modifiers);
	if (character == 0)
		return;
	if (app->password_length >= PV_PASSWORD_MAX)
		return;
	app->password[app->password_length] = character;
	app->password_length++;
	app->password[app->password_length] = '\0';
	app->password_wrong = 0;
	app->dirty = 1;
}

/* Tries to open the card's document with the password typed; a refused one asks again. */
static void
submit_password(
	struct pv_app *app)
{
	char path[PV_PATH_MAX];
	char password[PV_PASSWORD_MAX + 1];

	/* A try still under way is waited for. */
	if (app->opening != NULL)
		return;

	/* The document and the password, taken from the card, which stays until the answer. */
	snprintf(path, sizeof(path), "%s", app->password_path);
	memcpy(password, app->password, sizeof(password));
	forget_password(app);
	app->dirty = 1;
	pv_log("PASSWORD try path=%s", path);

	/* Starts opening it with the password; a refusal shows the card again, saying so. */
	(void)begin_open(app, path, password);
	explicit_bzero(password, sizeof(password));
}

/* Closes the password card without opening its document. */
static void
cancel_password(
	struct pv_app *app)
{
	/* A try under way is given up. */
	pv_worker_close(app->opening);
	app->opening = NULL;

	/* Nothing typed is kept. */
	forget_password(app);
	app->asking_password = 0;
	app->password_wrong = 0;
	app->dirty = 1;
	pv_log("PASSWORD cancelled path=%s", app->password_path);
}

/* Clears the password typed so far from memory. */
static void
forget_password(
	struct pv_app *app)
{
	/* Every byte of the buffer, not only the typed ones. */
	memset(app->password, 0, sizeof(app->password));
	app->password_length = 0;
}

/*
 * Reports the ASCII character a key types with the modifiers held (the US
 * layout), or 0 for a key that types none or a command key.
 */
static char
key_character(
	uint32_t key,
	uint32_t modifiers)
{
	/* A command key types nothing. */
	if ((modifiers & (PV_MOD_CTRL | PV_MOD_ALT | PV_MOD_SUPER)) != 0U)
		return 0;

	/* Keys past the tables type nothing. */
	if (key >= VIEW_KEY_TABLE_SIZE)
		return 0;

	/* The shifted character. */
	if ((modifiers & PV_MOD_SHIFT) != 0U)
		return view_shifted_keys[key];

	/* The plain character. */
	return view_plain_keys[key];
}

/* Reports the page mode's page top: centred when it is shorter than the window. */
static double
page_mode_top(
	const struct pv_app *app)
{
	double height;
	double top;

	/* The page's height at its scale. */
	if (!app->has_document)
		return PV_MARGIN;
	height = app->document.pages[app->page].height * pv_app_scale(app, app->page);

	/* Centred in the window, or under the margin when taller. */
	top = ((double)app->height - height) / 2.0;
	if (top < PV_MARGIN)
		top = PV_MARGIN;

	/* Reports the top. */
	return top;
}

/*
 * Asks the worker for the image under a press held still PV_DRAG_HOLD_MS; a
 * busy worker is asked again on the next tick, which its answer brings.
 * Returns how many milliseconds until the press has been held that long
 * (-1: nothing to wait for).
 */
static int
ask_held_image(
	struct pv_app *app)
{
	struct pv_place place;
	struct pv_ask ask;
	uint64_t held_at;
	int error;

	/* Only a press still in place, whose image has not been asked for. */
	if (!app->pressed || app->dragging != 0 || app->image_asked)
		return -1;

	/* Not held long enough yet: that time is due. */
	held_at = app->press_now + PV_DRAG_HOLD_MS;
	if (app->now < held_at)
		return (int)(held_at - app->now);

	/* The page and the point pressed, as the reader knows the page, before the turns. */
	pv_app_place_at(app, (double)app->press_x, (double)app->press_y, &place);
	pv_document_unturn_point(&app->document, place.page, &place.x, &place.y);

	/* The question, marked with this press. */
	memset(&ask, 0, sizeof(ask));
	ask.kind = PV_ASK_IMAGE;
	ask.page = place.page;
	ask.x = place.x;
	ask.y = place.y;
	ask.mark = app->press_mark;
	error = pv_worker_ask(app->document.worker, &ask);

	/* A busy worker is asked again; anything else is the one question of this press. */
	if (error != EBUSY)
		app->image_asked = 1;

	/* Nothing more to wait for: the answer wakes the program. */
	return -1;
}

/*
 * Asks the worker for one thing the view shows and does not have yet: first
 * the words of a page in view, then a thumbnail of the sidebar's view (or just
 * past it).  Nothing is asked while there is no document, or while the view
 * moves or the window is resized.
 *
 * Returns 1 when a question is on its way (put now or before, or a page's
 * pixels waited for), 0 when everything in view is there or nothing is asked
 * now.
 */
static int
ask_view_needs(
	struct pv_app *app)
{
	const struct pv_page *shown;
	const struct pdf_page_text *text;
	size_t index;
	size_t first;
	size_t last;
	int sidebar;
	int contents;
	int busy;
	int error;

	/* Nothing while there is no document, or while the view moves (by the pointer or by touch) or the window is resized. */
	if (!app->has_document ||
	    app->turning ||
	    app->pressed ||
	    app->touching ||
	    app->zooming ||
	    app->resizing)
		return 0;

	/* A page in view still waiting comes first. */
	if (app->document.wanted)
		return 1;

	/* A question on its way comes first too. */
	busy = pv_worker_busy(app->document.worker);
	if (busy)
		return 1;

	/* The words of the pages in view, from the current one on, so that a press on them selects: one at a time. */
	for (index = current_page(app); index < app->document.count; index++) {
		shown = &app->document.pages[index];
		if (shown->used <= app->document.frame)
			break;
		if (shown->text_read)
			continue;
		error = pv_document_text(&app->document, index, &text);
		if (error == EAGAIN)
			return 1;
	}

	/* The sidebar's thumbnails in view and just past it, one at a time (not while it shows the contents). */
	sidebar = pv_app_sidebar_width(app);
	contents = pv_contents_shown(app);
	if (sidebar > 0 && !contents && !app->thumbnail_pressed) {
		pv_thumbnail_range(app, &first, &last);
		last += VIEW_THUMBNAIL_AHEAD;
		if (last >= app->document.count)
			last = app->document.count - 1;
		for (index = first; index <= last; index++) {
			pv_document_thumbnail(&app->document, index);
			busy = pv_worker_busy(app->document.worker);
			if (busy)
				return 1;
		}
	}

	/* Everything in view is there. */
	return 0;
}

/* Keeps an image's pixels for the press that asked, while it is still held in place. */
static void
keep_image(
	struct pv_app *app,
	struct pv_answer *answer)
{
	/* No image was at the point. */
	if (!answer->found)
		return;

	/* The image of a press let go, moved on or followed by another is dropped. */
	if (answer->ask.mark != app->press_mark ||
	    !app->pressed ||
	    app->dragging != 0)
		return;

	/* The pixels are the view's from here on. */
	app->drag_page = answer->ask.page;
	app->drag_pixels = answer->pixels;
	app->drag_width = answer->width;
	app->drag_height = answer->height;
	answer->pixels = NULL;
}

/* Frees the pixels of an image that is not to be dragged any more. */
static void
drop_drag_pixels(
	struct pv_app *app)
{
	/* No pixels are left behind for a later press. */
	free(app->drag_pixels);
	app->drag_pixels = NULL;
}
