/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The file chooser (ws090-p006; libkeiland's of ws092-p003 moved here):
 * the Open and Save As window every application shares.
 *
 * The chooser is a toplevel window of its own on the application's
 * connection (a kl_window made by keiui_window_open_shared), drawn with
 * the widgets on the CPU into wl_shm buffers.  Where the compositor has glass
 * the window is glass (ws090-p016): one frosted panel under the whole
 * window, the desktop's wallpaper showing blurred through it, and the
 * sidebar's and the content's cards on it as in Files, both light veils;
 * elsewhere it keeps Files' opaque pale ground and white content card
 * (ws090-p014).  A sheet's panel reaches above its top, so that compositor,
 * which cuts it at the parent's title bar, leaves its upper corners
 * square.  Its objects live on the
 * application's default queue, so the chooser's input, configures and
 * frames run while the application dispatches that queue; the application
 * needs no timer for it.  The window wakes the chooser after the events that queued its
 * input, its configures and the buffers the compositor gives back; the
 * chooser draws only when something it shows changed (an input that
 * changes it, a new size or scale, the model) and at most once a frame:
 * each frame shown asks for a frame callback, and the next waits for it.
 * It keeps asking for frames while the list glides or a finger is down.
 * A buffer given back, or a pointer's motion that lights no other widget,
 * draws nothing, so an idle chooser leaves the compositor idle.
 *
 * The answer is told through the listener from a wl_display.sync callback
 * after the window is gone, so that the application may destroy the
 * chooser from its callback without destroying an object whose event is
 * being dispatched.
 */

#include "chooser.h"
#include "window.h"

#include "userland/desktop/paths.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The corner radius of the window's panel (the compositor's windows') and of the two cards on it. */
#define CHOOSER_GLASS_RADIUS	14
#define CHOOSER_CARD_RADIUS	16

/* The window's panel and the two cards. */
#define CHOOSER_PANELS		3U

/* The fonts used unless the application names others. */
#define CHOOSER_FONT		KEILAND_DATADIR "/fonts/keiland.ttf"
#define CHOOSER_FALLBACK_FONT	KEILAND_DATADIR "/fonts/keiland-fallback.ttf"

/*
 * One file chooser: the model, the text, the window and its input, the
 * frame being drawn, and who is told the answer.  It lives from
 * kl_file_chooser_open to kl_file_chooser_destroy; the window goes when
 * the answer is known.
 */
struct kl_file_chooser {
	struct keiui_chooser model;
	struct kl_text text;
	int text_open;

	/* The application's connection, the window (NULL once gone) and the input of its frames. */
	struct wl_display *display;
	struct kl_window *window;
	struct kl_ui *ui;
	/* Its titlebar in the sheet mode, hung under the parent's title bar (ws090-p014; NULL for a window of its own). */
	struct kl_titlebar *sheet;
	/* the compositor's glass under the window (ws090-p016; NULL when opaque), and the panels it was last given. */
	struct kl_glass *glass;
	struct kl_glass_panel panels[CHOOSER_PANELS];
	size_t panel_count;

	/*
	 * The frame: its pixels and size, the scale it is drawn at (the
	 * window's, which follows the compositor's) and its size in the
	 * canvas's units, the canvas over them, the style, the frame asked
	 * for and when, and whether another is due.
	 */
	uint32_t *pixels;
	uint32_t width;
	uint32_t height;
	unsigned scale;
	int units_width;
	int units_height;
	struct kl_canvas canvas;
	int canvas_made;
	struct kl_style style;
	struct wl_callback *frame;
	uint64_t frame_asked_us;
	int dirty;

	/* The pointer's buttons held over the window, while which each motion draws (a held widget may follow it). */
	unsigned buttons_held;

	/* The answer's delivery, and who hears it. */
	struct wl_callback *telling;
	const struct kl_file_chooser_listener *listener;
	void *data;

	/* A media chooser's system object until its list comes (NULL after), and the request (ws157-p014). */
	struct kl_system *media;
	uint32_t media_request;
};

static void chooser_woken(void *data);
static int chooser_resized(const struct kl_file_chooser *chooser);
static void chooser_media_begin(struct kl_file_chooser *chooser);
static void chooser_media_poll(struct kl_file_chooser *chooser);
static void chooser_media_end(struct kl_file_chooser *chooser);
static void chooser_sheet(struct kl_file_chooser *chooser);
static void chooser_glass(struct kl_file_chooser *chooser);
static void chooser_glass_panels(struct kl_file_chooser *chooser);
static void chooser_event(struct kl_file_chooser *chooser, const struct kl_window_event *event);
static void chooser_draw(struct kl_file_chooser *chooser);
static int chooser_canvas(struct kl_file_chooser *chooser);
static void chooser_answered(struct kl_file_chooser *chooser);
static void chooser_window_gone(struct kl_file_chooser *chooser);
static void chooser_frame_done(void *data, struct wl_callback *callback, uint32_t time);
static void chooser_tell_done(void *data, struct wl_callback *callback, uint32_t time);

/* The frame asked for is due. */
static const struct wl_callback_listener chooser_frame_listener = {
	chooser_frame_done
};

/* The answer can be told. */
static const struct wl_callback_listener chooser_tell_listener = {
	chooser_tell_done
};

/*
 * Opens a file chooser over an application's window.
 */
struct kl_file_chooser *
kl_file_chooser_open(
	struct wl_display *display,
	struct xdg_toplevel *parent,
	const struct kl_file_chooser_options *options,
	const struct kl_file_chooser_listener *listener,
	void *data)
{
	struct kl_window_options window_options;
	struct kl_file_chooser *chooser;
	const char *font;
	const char *fallback;
	int error;

	/* A display and someone to tell the answer. */
	if (display == NULL || listener == NULL || listener->done == NULL) {
		errno = EINVAL;
		return NULL;
	}

	/* The record. */
	chooser = calloc(1, sizeof(*chooser));
	if (chooser == NULL) {
		errno = ENOMEM;
		return NULL;
	}

	/* The connection and who hears the answer. */
	chooser->display = display;
	chooser->listener = listener;
	chooser->data = data;

	/* The model, which checks the options and lists the first folder. */
	error = keiui_chooser_init(&chooser->model, options);
	if (error != 0) {
		kl_file_chooser_destroy(chooser);
		errno = error;
		return NULL;
	}

	/* A media selector asks for only metadata through the compositor; the window shows "Loading…" until it comes. */
	if (chooser->model.mode == KL_FILE_CHOOSER_MEDIA)
		chooser_media_begin(chooser);

	/* The fonts, the application's or the system's. */
	font = CHOOSER_FONT;
	if (options->font != NULL)
		font = options->font;
	fallback = CHOOSER_FALLBACK_FONT;
	if (options->fallback_font != NULL)
		fallback = options->fallback_font;
	error = kl_text_open(&chooser->text, font, fallback);
	if (error != 0) {
		kl_file_chooser_destroy(chooser);
		errno = error;
		return NULL;
	}

	/* Opened. */
	chooser->text_open = 1;

	/* The input of the frames. */
	chooser->ui = kl_ui_create();
	if (chooser->ui == NULL) {
		kl_file_chooser_destroy(chooser);
		errno = ENOMEM;
		return NULL;
	}

	/* The window on the application's connection; its first configure arrives with the application's next dispatch. */
	memset(&window_options, 0, sizeof(window_options));
	window_options.title = chooser->model.title;
	window_options.application = options->application;
	window_options.width = KEIUI_CHOOSER_WIDTH;
	window_options.height = KEIUI_CHOOSER_HEIGHT;
	window_options.present = KL_PRESENT_SHM;
	chooser->window = keiui_window_open_shared(display, parent, &window_options, KEIUI_CHOOSER_MIN_WIDTH, KEIUI_CHOOSER_MIN_HEIGHT);
	if (chooser->window == NULL) {
		error = errno;
		kl_file_chooser_destroy(chooser);
		errno = error;
		return NULL;
	}

	/* It wakes the chooser for its input; the first frame is due once it is configured. */
	keiui_window_set_notify(chooser->window, chooser_woken, chooser);
	chooser->dirty = 1;

	/* Over a parent it is a sheet under the parent's title bar, where the compositor has sheets; otherwise a window of its own (ws090-p014). */
	if (parent != NULL)
		chooser_sheet(chooser);

	/* The style: on glass where the compositor has it (ws090-p016), else opaque, the theme's pale ground and white card (ws090-p014). */
	chooser->style.text = &chooser->text;
	chooser->style.theme = kl_theme_default();
	chooser_glass(chooser);

	/* Succeeded: the chooser shows itself once configured. */
	(void)wl_display_flush(display);
	return chooser;
}

/*
 * Closes a chooser; one still open closes without telling.
 */
void
kl_file_chooser_destroy(
	struct kl_file_chooser *chooser)
{
	/* No chooser, nothing to close. */
	if (chooser == NULL)
		return;

	/* The media list not waited for any more, the window, and the answer not told any more. */
	chooser_media_end(chooser);
	chooser_window_gone(chooser);
	if (chooser->telling != NULL)
		wl_callback_destroy(chooser->telling);

	/* The input, the frame, the fonts and the model. */
	kl_ui_destroy(chooser->ui);
	if (chooser->canvas_made)
		kl_canvas_release(&chooser->canvas);
	free(chooser->pixels);
	if (chooser->text_open)
		kl_text_close(&chooser->text);
	keiui_chooser_fini(&chooser->model);
	free(chooser);
}

/*
 * Reports the number of files chosen: 0 when cancelled or not answered
 * yet, 1 for a single path answered.
 */
size_t
kl_file_chooser_count(
	const struct kl_file_chooser *chooser)
{
	/* Nothing is chosen until a path is answered. */
	if (chooser == NULL ||
	    !chooser->model.answered ||
	    chooser->model.result != KL_FILE_CHOOSER_CHOSEN)
		return 0;

	/* One path, not listed apart. */
	if (chooser->model.answer_count == 0U)
		return 1;

	/* Succeeded: the files marked. */
	return chooser->model.answer_count;
}

/*
 * Reports one of the files chosen by its place from 0, or NULL past the
 * last.
 */
const char *
kl_file_chooser_path(
	const struct kl_file_chooser *chooser,
	size_t index)
{
	size_t count;

	/* Only a place that there is. */
	count = kl_file_chooser_count(chooser);
	if (index >= count)
		return NULL;

	/* The file of the list, when the answer is one. */
	if (chooser->model.answers != NULL)
		return chooser->model.answers[index];

	/* Succeeded: the one path answered. */
	return chooser->model.answer;
}

/*
 * The modal file-open dialog of the Windows build.  There is no modal
 * dialog here: a chooser is a window on the application's connection that
 * answers through a listener, so this function answers ENOTSUP and leaves
 * the path alone.  An application opens kl_file_chooser_open instead.
 */
int
kl_file_open_dialog(
	struct kl_window *owner,
	char *path,
	size_t size)
{
	(void)owner;
	(void)path;
	(void)size;

	/* Not supported here: use the chooser window. */
	return ENOTSUP;
}

/*
 * The window's input is queued, its configure came or a buffer came back:
 * carries out the input and draws when something changed and the
 * compositor took the frame shown last.
 */
static void
chooser_woken(
	void *data)
{
	struct kl_file_chooser *chooser;
	struct kl_window_event event;
	uint64_t now_us;
	int resized;
	int taken;

	/* Each input queued. */
	chooser = data;
	for (;;) {
		taken = kl_window_take(chooser->window, &event);
		if (!taken)
			break;
		chooser_event(chooser, &event);
	}

	/* The close button ends it without a path. */
	if (chooser->model.answered) {
		chooser_answered(chooser);
		return;
	}

	/* A configure that changed the size or the scale is drawn. */
	resized = chooser_resized(chooser);
	if (resized)
		chooser->dirty = 1;

	/* Nothing changed (a buffer came back): nothing to draw. */
	if (!chooser->dirty)
		return;

	/* A frame asked for draws then, unless the compositor has not answered for long. */
	if (chooser->frame != NULL) {
		now_us = kl_clock_us();
		if (now_us - chooser->frame_asked_us < KEIUI_PACE_WATCHDOG_US)
			return;
		wl_callback_destroy(chooser->frame);
		chooser->frame = NULL;
	}

	/* A frame now. */
	chooser_draw(chooser);
}

/* Tells whether the window's size or scale is not the one the last frame was drawn at (or none was drawn). */
static int
chooser_resized(
	const struct kl_file_chooser *chooser)
{
	unsigned scale;

	/* Nothing to draw before the first configure. */
	if (chooser->window == NULL || !chooser->window->configured)
		return 0;

	/* No frame yet. */
	if (!chooser->canvas_made)
		return 1;

	/* Another size in pixels. */
	if (chooser->window->pixel_width != chooser->width)
		return 1;
	if (chooser->window->pixel_height != chooser->height)
		return 1;

	/* Another scale. */
	scale = kl_window_scale(chooser->window);
	if (scale != chooser->scale)
		return 1;

	/* Reports the frame's size and scale unchanged. */
	return 0;
}

/* Gives one input of the window to the widgets. */
static void
chooser_event(
	struct kl_file_chooser *chooser,
	const struct kl_window_event *event)
{
	int changed;
	int taken;

	/*
	 * A pointer's motion, or its leaving, draws only when it lights or
	 * darkens a widget, or while a button is held (a held widget may follow
	 * it).  Leaving ends the buttons held: their releases go elsewhere.
	 */
	if (event->kind == KL_WINDOW_MOTION || event->kind == KL_WINDOW_LEAVE) {
		changed = keiui_ui_window_pointer(chooser->ui, event);
		if (changed || chooser->buttons_held != 0U)
			chooser->dirty = 1;
		if (event->kind == KL_WINDOW_LEAVE)
			chooser->buttons_held = 0U;
		return;
	}

	/* The buttons held, for the motions while one is. */
	if (event->kind == KL_WINDOW_BUTTON) {
		if (event->pressed) {
			chooser->buttons_held++;
		} else if (chooser->buttons_held != 0U) {
			chooser->buttons_held--;
		}
	}

	/* The modifiers held at the last key or button pressed, which the list's clicks and arrows are read with. */
	if (event->kind == KL_WINDOW_BUTTON || event->kind == KL_WINDOW_KEY) {
		if (event->pressed)
			chooser->model.modifiers = event->modifiers;
	}

	/* Any other input may change the window. */
	chooser->dirty = 1;

	/* The widgets' input, the text an input method sends among it (ws090-p022). */
	taken = kl_ui_window_input(chooser->ui, event);
	if (taken)
		return;

	/* The close button ends it without a path. */
	if (event->kind == KL_WINDOW_CLOSE)
		keiui_chooser_cancel(&chooser->model);
}

/* Draws a frame when one is due and shows it, asking for the next while something moves. */
static void
chooser_draw(
	struct kl_file_chooser *chooser)
{
	uint32_t width;
	uint32_t height;
	unsigned scale;
	int asked;
	int again;
	int status;

	/* Nothing before the first configure, and nothing once the window is gone. */
	if (chooser->window == NULL || !chooser->window->configured)
		return;

	/* The frame's size in pixels and its scale: the window's (a new canvas when either changed). */
	(void)kl_window_present_resize(chooser->window, &width, &height);
	scale = kl_window_scale(chooser->window);
	if (width != chooser->width ||
	    height != chooser->height ||
	    scale != chooser->scale ||
	    !chooser->canvas_made) {
		chooser->width = width;
		chooser->height = height;
		chooser->scale = scale;
		status = chooser_canvas(chooser);
		if (status != 0)
			return;
	}

	/* The frame and its input, laid out in the canvas's units. */
	chooser_media_poll(chooser);
	again = keiui_chooser_frame(&chooser->model, chooser->ui, &chooser->style, chooser->units_width, chooser->units_height, kl_clock_us());
	if (chooser->model.media_loading)
		again = 1;
	chooser->dirty = again;

	/* The text input while a field (the place, Save As's name) has the keyboard. */
	kl_ui_window_text(chooser->ui, chooser->window);

	/* An answer closes the window. */
	if (chooser->model.answered) {
		chooser_answered(chooser);
		return;
	}

	/*
	 * The frame callback asked for with the frame shown: the next frame
	 * waits for it, so that the chooser draws at most once a frame of the
	 * compositor's, and is drawn then while something moves.
	 */
	asked = 0;
	if (chooser->frame == NULL) {
		chooser->frame = wl_surface_frame(kl_window_surface(chooser->window));
		if (chooser->frame != NULL) {
			(void)wl_callback_add_listener(chooser->frame, &chooser_frame_listener, chooser);
			chooser->frame_asked_us = kl_clock_us();
			asked = 1;
		}
	}

	/* The glass panels for the frame's size, then the frame shown (a buffer the compositor still reads: drawn again when it comes back). */
	chooser_glass_panels(chooser);
	status = kl_window_present(chooser->window, chooser->pixels, (size_t)chooser->width);
	if (status != 0) {
		/*
		 * A frame not shown (both buffers still read) is drawn again when a
		 * buffer comes back.  The callback asked for with it went with no
		 * commit and would never come, and the wake-up draws only while none
		 * is awaited, so it goes.
		 */
		chooser->dirty = 1;
		if (asked) {
			wl_callback_destroy(chooser->frame);
			chooser->frame = NULL;
		}
	}
	(void)wl_display_flush(chooser->display);
}

/* Makes the frame's memory and canvas at its size; nonzero when memory runs out. */
static int
chooser_canvas(
	struct kl_file_chooser *chooser)
{
	struct kl_rect whole;
	struct kl_rect units;
	uint32_t *pixels;
	size_t count;
	int status;

	/* The frame's memory. */
	count = (size_t)chooser->width * (size_t)chooser->height;
	pixels = malloc(count * sizeof(pixels[0]));
	if (pixels == NULL)
		return -1;

	/* The canvas over it, in place of the old one. */
	if (chooser->canvas_made)
		kl_canvas_release(&chooser->canvas);
	chooser->canvas_made = 0;
	free(chooser->pixels);
	chooser->pixels = pixels;
	status = kl_canvas_init(&chooser->canvas, chooser->pixels, (size_t)chooser->width, (int)chooser->width, (int)chooser->height);
	if (status != 0)
		return -1;
	chooser->canvas_made = 1;
	chooser->style.canvas = &chooser->canvas;

	/* Drawn at the window's scale, the input taken at it, and the frame's size in the canvas's units. */
	kl_canvas_set_scale(&chooser->canvas, chooser->scale);
	kl_ui_set_scale(chooser->ui, chooser->scale);
	whole.x = 0;
	whole.y = 0;
	whole.width = (int)chooser->width;
	whole.height = (int)chooser->height;
	kl_canvas_logical(&chooser->canvas, &whole, &units);
	chooser->units_width = units.width;
	chooser->units_height = units.height;

	/* Succeeded. */
	return 0;
}

/* The answer is known: the window goes, and the answer is told after a roundtrip. */
static void
chooser_answered(
	struct kl_file_chooser *chooser)
{
	/* Once. */
	if (chooser->telling != NULL || chooser->window == NULL)
		return;

	/* The window, then a sync whose answer tells. */
	chooser_window_gone(chooser);
	chooser->telling = wl_display_sync(chooser->display);
	if (chooser->telling != NULL)
		(void)wl_callback_add_listener(chooser->telling, &chooser_tell_listener, chooser);
	(void)wl_display_flush(chooser->display);
}

/* Takes the window away (the answer is known, or the chooser is destroyed). */
static void
chooser_window_gone(
	struct kl_file_chooser *chooser)
{
	/* The frame asked for. */
	if (chooser->frame != NULL) {
		wl_callback_destroy(chooser->frame);
		chooser->frame = NULL;
	}

	/* The sheet's titlebar before its window. */
	if (chooser->sheet != NULL) {
		kl_titlebar_destroy(chooser->sheet);
		chooser->sheet = NULL;
	}

	/* The glass before its window, and the panels it had. */
	kl_glass_destroy(chooser->glass);
	chooser->glass = NULL;
	chooser->panel_count = 0;

	/* The window, with its own shell (the compositor lets a binding go alone, BUG-112). */
	kl_window_close(chooser->window);
	chooser->window = NULL;
}

/* The frame asked for is due: draws when something changed or moves. */
static void
chooser_frame_done(
	void *data,
	struct wl_callback *callback,
	uint32_t time)
{
	struct kl_file_chooser *chooser;

	/* The callback is used up. */
	(void)time;
	chooser = data;
	wl_callback_destroy(callback);
	chooser->frame = NULL;

	/* The next frame when one is due. */
	if (chooser->dirty)
		chooser_draw(chooser);
}

/* Tells the answer; the application may destroy the chooser from its callback. */
static void
chooser_tell_done(
	void *data,
	struct wl_callback *callback,
	uint32_t time)
{
	struct kl_file_chooser *chooser;

	/* The callback is used up. */
	(void)time;
	chooser = data;
	wl_callback_destroy(callback);
	chooser->telling = NULL;

	/* The answer, last: nothing of the chooser is touched after it. */
	chooser->listener->done(chooser->data, chooser, chooser->model.result, chooser->model.answer, chooser->model.filter);
}

/*
 * Asks the compositor to hang the chooser under its parent's title bar: its
 * titlebar in the sheet mode (KL_VERSION 20).  A compositor without
 * sheets leaves it a window of its own.
 */
static void
chooser_sheet(
	struct kl_file_chooser *chooser)
{
	int error;

	/* The window's titlebar presentation. */
	chooser->sheet = kl_titlebar_create(chooser->display, chooser->window->toplevel, NULL, NULL);
	if (chooser->sheet == NULL)
		return;

	/* The sheet mode, in one transaction. */
	error = kl_titlebar_begin(chooser->sheet);
	if (error == 0)
		error = kl_titlebar_set_mode(chooser->sheet, KL_TITLEBAR_SHEET);
	if (error == 0)
		error = kl_titlebar_commit(chooser->sheet);

	/* Refused: a window of its own, as before. */
	if (error != 0) {
		kl_titlebar_destroy(chooser->sheet);
		chooser->sheet = NULL;
	}
}

/*
 * Gives the window the compositor's glass when it can have it (a see-through
 * frame and a compositor with glass): the style draws on glass then;
 * otherwise the window stays opaque.
 */
static void
chooser_glass(
	struct kl_file_chooser *chooser)
{
	int see_through;

	/* Opaque unless the glass is made. */
	chooser->style.glass = 0;

	/* A frame the compositor does not blend cannot show the glass. */
	see_through = kl_window_see_through(chooser->window);
	if (!see_through)
		return;

	/* The glass, with no panels until the first frame. */
	chooser->glass = kl_glass_create(chooser->display, kl_window_surface(chooser->window));
	if (chooser->glass == NULL)
		return;

	/* Succeeded: the frames leave the ground clear for it. */
	chooser->style.glass = 1;
}

/*
 * Sets the glass panels for the frame's size before it is shown, when
 * they changed: the window's panel and the two cards on it.
 */
static void
chooser_glass_panels(
	struct kl_file_chooser *chooser)
{
	struct kl_glass_panel panels[CHOOSER_PANELS];
	struct kl_rect cards[2];
	size_t count;
	size_t index;
	int same;
	int error;

	/* A window without glass has no panels. */
	if (chooser->glass == NULL)
		return;

	/*
	 * The window's panel, in the canvas's units (the compositor's logical
	 * ones); a sheet's reaches a radius above its top, so that its upper
	 * corners are square under the title bar.
	 */
	memset(panels, 0, sizeof(panels));
	panels[0].x = 0;
	panels[0].y = 0;
	panels[0].width = (int32_t)chooser->units_width;
	panels[0].height = (int32_t)chooser->units_height;
	panels[0].radius = CHOOSER_GLASS_RADIUS;
	panels[0].kind = KL_GLASS_CARD;
	if (chooser->sheet != NULL) {
		panels[0].y = -CHOOSER_GLASS_RADIUS;
		panels[0].height += CHOOSER_GLASS_RADIUS;
	}

	/* The two cards on it, where the view draws them. */
	count = 1U + keiui_chooser_panels(chooser->units_width, chooser->units_height, cards, 2U);
	for (index = 1U; index < count; index++) {
		panels[index].x = cards[index - 1U].x;
		panels[index].y = cards[index - 1U].y;
		panels[index].width = cards[index - 1U].width;
		panels[index].height = cards[index - 1U].height;
		panels[index].radius = CHOOSER_CARD_RADIUS;
		panels[index].kind = KL_GLASS_CARD;
	}

	/* Nothing to send when the compositor has these. */
	if (count == chooser->panel_count) {
		same = memcmp(panels, chooser->panels, sizeof(panels[0]) * count);
		if (same == 0)
			return;
	}

	/* Sent with the frame; a refused list leaves the old panels. */
	error = kl_glass_set_panels(chooser->glass, panels, count);
	if (error != 0)
		return;

	/* Remembered, to send again only what changes. */
	memcpy(chooser->panels, panels, sizeof(panels[0]) * count);
	chooser->panel_count = count;
}

/*
 * Asks for the media library's metadata through a system object of its
 * own on the application's connection, without waiting (ws157-p014); a
 * library that cannot be asked shows as unavailable (never other files).
 */
static void
chooser_media_begin(
	struct kl_file_chooser *chooser)
{
	int error;

	/* Loading until the answer comes. */
	chooser->model.media_loading = 1;

	/* The compositor's system extension. */
	chooser->media = kl_system_open(chooser->display);
	if (chooser->media == NULL) {
		chooser->model.media_loading = 0;
		chooser->model.media_unavailable = 1;
		return;
	}

	/* The snapshot asked for. */
	error = kl_system_media_list_begin(chooser->media, &chooser->media_request);
	if (error != 0) {
		chooser_media_end(chooser);
		chooser->model.media_loading = 0;
		chooser->model.media_unavailable = 1;
	}
}

/* Takes the media list's answer when it came: the entries listed, or the library shown unavailable. */
static void
chooser_media_poll(
	struct kl_file_chooser *chooser)
{
	uint32_t request;
	unsigned changed;
	int descriptor;
	int status;
	int error;
	int taken;

	/* Nothing asked for any more. */
	if (chooser->media == NULL)
		return;

	/* The compositor's answers; a compositor gone sends none. */
	changed = 0U;
	status = kl_system_dispatch(chooser->media, &changed);
	if (status != 0) {
		chooser_media_end(chooser);
		chooser->model.media_loading = 0;
		chooser->model.media_unavailable = 1;
		return;
	}

	/* The list's answer, any other dropped. */
	for (;;) {
		taken = kl_system_media_take(chooser->media, &request, &error, &descriptor);
		if (!taken)
			return;
		if (request != chooser->media_request) {
			if (descriptor >= 0)
				(void)close(descriptor);
			continue;
		}

		/* The entries. */
		if (error == 0) {
			error = keiui_chooser_media(&chooser->model, descriptor);
			(void)close(descriptor);
		}

		/* Listed, or unavailable; the system object is no longer needed. */
		chooser->media_request = 0U;
		chooser_media_end(chooser);
		chooser->model.media_loading = 0;
		if (error != 0)
			chooser->model.media_unavailable = 1;
		return;
	}
}

/* Gives up the media list's request (its answer is dropped) and closes the system object. */
static void
chooser_media_end(
	struct kl_file_chooser *chooser)
{
	/* Nothing open. */
	if (chooser->media == NULL)
		return;

	/* The request, then the object. */
	if (chooser->media_request != 0U)
		kl_system_media_cancel(chooser->media, chooser->media_request);
	kl_system_close(chooser->media);
	chooser->media = NULL;
	chooser->media_request = 0U;
}
