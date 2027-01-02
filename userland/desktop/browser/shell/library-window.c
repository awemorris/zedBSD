/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The library's window: its kl_window and frames (on glass where the
 * compositor has it), its input and its view (library-view.c), which shows
 * the history read by the library's thread and the program's bookmarks.  The
 * history and the bookmarks are read when the window opens, when the program
 * asks, when the window gets the keyboard a while after the last read, and
 * after a removal.  A menu of the rows, the clipboard and the left panel's
 * width (panes.h) are the window's; a removal is asked of the library's thread
 * here, and what the person chose is given to the program, which opens pages
 * in a browser window and forgets the closed tabs removed.
 */

#include "shell/internal.h"
#include "shell/library-view.h"
#include "shell/library.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The window's size at 100 %, the wait between moving frames, and how old a read may be when the keyboard comes. */
#define LIBRARY_WINDOW_WIDTH	760U
#define LIBRARY_WINDOW_HEIGHT	560U
#define LIBRARY_MOVING_MS	10
#define LIBRARY_STALE_MS	1000

/* The keys that close the window and end the program with Control. */
#define LIBRARY_KEY_Q		16U
#define LIBRARY_KEY_W		17U

/* The room of the date in the name of an imported folder. */
#define LIBRARY_DATE_ROOM	16U

/* The name the pane widths are kept under. */
#define LIBRARY_APP		"browser"

/* The longest path of a font. */
#define LIBRARY_PATH_MAX	1100U

/*
 * The window: its kl_window, widgets and view, the text it writes with, the
 * frame's pixels and their size, and whether a frame is due.
 */
struct shell_library_window {
	struct kl_window *window;
	struct kl_ui *ui;
	struct kl_text text;
	int text_open;
	struct kl_canvas canvas;
	int canvas_made;
	struct kl_style style;
	struct library_view view;
	struct shell_library *library;
	struct kl_app *app;		/* the program's, whose display a file chooser opens on */
	struct kl_file_chooser *chooser;	/* the chooser of a file of bookmarks open now, or NULL */
	int chooser_saving;		/* it chooses where to write, not what to read */
	int view_made;
	int answered;			/* A load has answered. */
	uint32_t ticket;		/* The number its changes of the bookmarks are asked with. */
	int64_t loaded_ms;		/* When the last load was asked. */
	uint32_t *pixels;
	uint32_t width;
	uint32_t height;
	uint32_t logical_width;
	uint32_t logical_height;
	unsigned scale;
	unsigned buttons_held;
	char *middle_url;		/* A page a middle button asked behind. */
	char *given_url;		/* The one given out at the last round. */
	unsigned menu_item;		/* What the rows' menu chose (LIBRARY_MENU_*), for the next round, or 0. */
	int closing;
	int quitting;
	int dirty;
	int lit_changed;		/* Only the widget under the pointer changed. */
	int moving;
	int resized;
	int present_busy;		/* The last frame was not shown: the compositor read every buffer. */
	int glass_decided;
};

static int window_text_open(struct shell_library_window *w, const struct browser_fonts *fonts);
static void window_key(struct shell_library_window *w, const struct kl_window_event *event);
static void window_button(struct shell_library_window *w, const struct kl_window_event *event);
static void window_focus(struct shell_library_window *w, const struct kl_window_event *event);
static void window_resize(struct shell_library_window *w);
static void window_frame(struct shell_library_window *w, uint64_t now_us, struct library_act *act);
static void window_act(struct shell_library_window *w, struct library_act *act);
static void window_menu(struct shell_library_window *w, int x, int y);
static void window_choose(struct shell_library_window *w, int saving);
static void window_chosen(void *data, struct kl_file_chooser *chooser, unsigned result, const char *path, size_t filter);
static void window_import(struct shell_library_window *w, const char *path);
static void window_keys(struct shell_library_window *w);
static void window_glass(struct shell_library_window *w);
static void window_panes(struct shell_library_window *w, unsigned flags);
static void window_pane_tick(struct shell_library_window *w);
static void window_pane_keep(struct shell_library_window *w, uint64_t now_us, int all);
static int window_wait_frame(const struct shell_library_window *w);
static void window_present(struct shell_library_window *w, const struct kl_rect *parts, unsigned count);
static double window_units(unsigned scale, double pixels);
static int window_pixel(int units, unsigned scale);

/*
 * Makes the window and asks for the history.
 */
int
shell_library_window_open(
	struct shell_library_window **made,
	struct kl_app *app,
	struct shell_library *library,
	const struct browser_fonts *fonts,
	unsigned present)
{
	struct shell_library_window *w;
	struct kl_window_options options;
	int error;

	/* Nothing until it is all made. */
	*made = NULL;
	w = calloc(1U, sizeof(*w));
	if (w == NULL)
		return ENOMEM;

	/* Keeps what the window needs. */
	w->library = library;
	w->app = app;
	w->ticket = shell_library_ticket(library);

	/* The view, the text it is written with and the widgets' input. */
	error = library_view_init(&w->view);
	if (error != 0) {
		free(w);
		return error;
	}

	/* The text engine. */
	w->view_made = 1;
	error = window_text_open(w, fonts);
	if (error != 0) {
		shell_library_window_close(w);
		return error;
	}

	/* The widgets. */
	w->ui = kl_ui_create();
	if (w->ui == NULL) {
		shell_library_window_close(w);
		return ENOMEM;
	}

	/* The window, drawn at the compositor's scale and paced by it. */
	memset(&options, 0, sizeof(options));
	options.title = kl_tr("Library");
	options.width = LIBRARY_WINDOW_WIDTH;
	options.height = LIBRARY_WINDOW_HEIGHT;
	options.present = present;
	errno = 0;
	w->window = kl_app_window_create(app, &options);
	if (w->window == NULL) {
		error = EIO;
		if (errno != 0)
			error = errno;

		/* A window that cannot be made closes what was. */
		shell_library_window_close(w);
		return error;
	}

	/* Follows the display's scale. */
	(void)kl_window_follow_scale(w->window);
	w->scale = kl_window_scale(w->window);
	if (w->scale == 0U)
		w->scale = KL_SCALE_BASE;

	/* Gives the widgets the scale and paces their motion. */
	kl_ui_set_scale(w->ui, w->scale);
	(void)kl_window_set_pacing(w->window, KL_PACING_MOTION | KL_PACING_FRAME, 0U);

	/* The style and the first frame's pixels. */
	w->style.text = &w->text;
	w->style.theme = kl_theme_default();
	window_resize(w);
	if (w->pixels == NULL) {
		shell_library_window_close(w);
		return ENOMEM;
	}

	/* The left panel as wide as the person left it. */
	pn_keep_load(&w->view.panes, LIBRARY_APP);

	/* The history is read; the frames show "Loading..." until it comes. */
	shell_library_window_reload(w);

	/* Succeeded: the window is drawn next. */
	*made = w;
	return 0;
}

/*
 * Closes the window and frees what it read.
 */
void
shell_library_window_close(
	struct shell_library_window *w)
{
	/* Nothing open. */
	if (w == NULL)
		return;

	/* A chooser of this window goes with it, unanswered. */
	if (w->chooser != NULL)
		kl_file_chooser_destroy(w->chooser);

	/* A window not fully opened lacks some parts; a width not written yet is written. */
	if (w->view_made) {
		window_pane_keep(w, kl_clock_us(), 1);
		library_view_release(&w->view);
	}

	/* Frees the widgets. */
	if (w->ui != NULL)
		kl_ui_destroy(w->ui);

	/* The canvas, then its pixels. */
	if (w->canvas_made)
		kl_canvas_release(&w->canvas);

	/* The pixels and the window. */
	free(w->pixels);
	if (w->window != NULL)
		kl_window_close(w->window);

	/* The text engine. */
	if (w->text_open)
		kl_text_close(&w->text);

	/* The URLs kept, then the window. */
	free(w->middle_url);
	free(w->given_url);
	free(w);
}

/*
 * Gives the kl_window of the window.
 */
struct kl_window *
shell_library_window_kui(
	const struct shell_library_window *w)
{
	/* The one the dispatch names. */
	return w->window;
}

/*
 * Asks the library's thread to read the history and the bookmarks again.
 */
void
shell_library_window_reload(
	struct shell_library_window *w)
{
	struct history_list none;
	int error;

	/* The bookmarks, whose answer the program gives the window; one that cannot be asked for says why. */
	error = shell_library_bookmarks(w->library);
	if (error != 0) {
		w->view.bookmarks_error = error;
		w->dirty = 1;
	}

	/* Asked; until a first load answers, the window says it is reading. */
	w->loaded_ms = shell_library_now();
	error = shell_library_load(w->library);
	if (error == 0) {
		if (!w->answered)
			w->view.loading = 1;

		/* The window is drawn again. */
		w->dirty = 1;
		return;
	}

	/* A history that cannot be asked for shows why there is none. */
	memset(&none, 0, sizeof(none));
	w->answered = 1;
	library_view_take(&w->view, &none, error, w->loaded_ms);
	w->dirty = 1;
}

/*
 * Takes the program's bookmarks and why they could not be read.
 */
void
shell_library_window_bookmarks(
	struct shell_library_window *w,
	const struct bookmark_list *bookmarks,
	int error)
{
	/* The view shows them in place of the old ones. */
	w->view.bookmarks_error = error;
	library_view_bookmarks(&w->view, bookmarks);
	w->dirty = 1;
}

/*
 * Shows the history or the bookmarks; bookmarks already shown keep their
 * folder.
 */
void
shell_library_window_place(
	struct shell_library_window *w,
	int bookmarks)
{
	/* From the history to the bookmarks' root. */
	if (bookmarks && w->view.place == LIBRARY_PLACE_HISTORY)
		library_view_go(&w->view, BOOKMARK_ROOT);

	/* From a folder to the history. */
	if (!bookmarks && w->view.place != LIBRARY_PLACE_HISTORY)
		library_view_go(&w->view, LIBRARY_PLACE_HISTORY);

	/* The view is drawn again. */
	w->dirty = 1;
}

/*
 * Takes the history a load read, the end of a removal or the answer of a change
 * of the bookmarks the window asked.
 */
void
shell_library_window_answer(
	struct shell_library_window *w,
	struct shell_library_answer *answer)
{
	int mine;

	/* A file of bookmarks this window asked to be written. */
	if (answer->kind == SHELL_LIBRARY_EXPORTED) {
		mine = shell_library_answers(answer, w->ticket);
		if (!mine)
			return;

		/* The export's end is said. */
		library_view_exported(&w->view, answer->error);
		w->dirty = 1;
		return;
	}

	/* A change this window asked; another's (or a closed window's) is none of its. */
	if (answer->kind == SHELL_LIBRARY_BOOKMARKS) {
		mine = shell_library_answers(answer, w->ticket);
		if (!mine)
			return;

		/* An import and a change are said apart. */
		if (answer->import)
			library_view_imported(&w->view, answer->outcome, answer->imported);
		else
			library_view_answer(&w->view, answer->error, answer->made);

		/* What was said is drawn. */
		w->dirty = 1;

		/* One removed by another browser: what there is now is read. */
		if (answer->error == ENOENT && !answer->import)
			shell_library_window_reload(w);

		/* The answer is done with. */
		return;
	}

	/* A removal that changed the file is followed by reading it again. */
	if (answer->kind == SHELL_LIBRARY_ERASED) {
		library_view_erased(&w->view, answer->error);
		w->dirty = 1;
		if (answer->error == 0)
			shell_library_window_reload(w);

		/* The answer is done with. */
		return;
	}

	/* The view keeps the list; the day is told from now. */
	w->answered = 1;
	library_view_take(&w->view, &answer->list, answer->error, shell_library_now());
	w->dirty = 1;
}

/*
 * Takes one input of the window; what it asks for is carried out at the next
 * round.
 */
void
shell_library_window_event(
	struct shell_library_window *w,
	const struct kl_window_event *event)
{
	unsigned flags;
	int redraw;

	/* The gap beside the left panel is dragged first; its input goes no further. */
	flags = pn_input(&w->view.panes, w->ui, event, w->scale);
	window_panes(w, flags);
	if ((flags & PN_TOOK) != 0U)
		return;

	/* Any input but a motion may change what is shown. */
	if (event->kind != KL_WINDOW_MOTION)
		w->dirty = 1;

	/* Takes the event by its kind. */
	switch (event->kind) {
	case KL_WINDOW_MOTION:
		/* A drag draws everything; another widget under the pointer only its part. */
		redraw = kl_ui_pointer_motion(w->ui, window_units(w->scale, event->x), window_units(w->scale, event->y));
		if (w->buttons_held != 0U)
			w->dirty = 1;
		else if (redraw)
			w->lit_changed = 1;

		break;
	case KL_WINDOW_BUTTON:
		window_button(w, event);
		break;
	case KL_WINDOW_KEY:
		window_key(w, event);
		break;
	case KL_WINDOW_FOCUS:
		window_focus(w, event);
		break;
	case KL_WINDOW_TOUCH_DOWN:
		library_view_quiet(&w->view);
		w->view.control = (event->modifiers & KL_MOD_CTRL) != 0U;
		(void)kl_ui_window_input(w->ui, event);
		break;
	case KL_WINDOW_ACTION:
		/* The rows' menu chose: carried out at the next round. */
		w->menu_item = event->code;
		break;
	case KL_WINDOW_RESIZE:
		w->resized = 1;
		break;
	case KL_WINDOW_SCALE:
		/* The widgets and the canvas at the new scale. */
		w->scale = kl_window_scale(w->window);
		if (w->scale == 0U)
			w->scale = KL_SCALE_BASE;

		/* Lays the view out again at the new scale. */
		kl_ui_set_scale(w->ui, w->scale);
		w->resized = 1;
		break;
	case KL_WINDOW_CLOSE:
		/* The program closes it at the next round, not inside its own input. */
		w->closing = 1;
		break;
	default:
		(void)kl_ui_window_input(w->ui, event);
		break;
	}
}

/*
 * Draws the window when it changed and gives out what the person chose.
 */
int
shell_library_window_round(
	struct shell_library_window *w,
	struct library_act *act)
{
	uint64_t now;
	int pace;

	/* Nothing chosen yet, and the URL given out before is done with. */
	memset(act, 0, sizeof(*act));
	free(w->given_url);
	w->given_url = NULL;

	/* The person closed it. */
	if (w->closing)
		return 1;

	/* A page the middle button asked behind, the window drawn at a later round. */
	if (w->middle_url != NULL) {
		w->given_url = w->middle_url;
		w->middle_url = NULL;
		act->kind = LIBRARY_ACT_OPEN_BEHIND;
		act->url = w->given_url;
		return 0;
	}

	/* What the rows' menu chose. */
	if (w->menu_item != 0U) {
		library_view_menu(&w->view, w->menu_item, act);
		w->menu_item = 0U;
		window_act(w, act);
		w->dirty = 1;
		return 0;
	}

	/* The gap's waiting marks and keys, and the pointer's shape. */
	window_pane_tick(w);

	/* A new size first. */
	if (w->resized) {
		w->resized = 0;
		window_resize(w);
	}

	/* Nothing changed, or nothing to draw into. */
	if (!w->dirty && !w->moving && !w->lit_changed)
		return 0;

	/* A window with no frame has nothing to draw into. */
	if (w->pixels == NULL)
		return 0;

	/* A frame once the compositor took the last one. */
	now = kl_clock_us();
	pace = kl_window_frame_wait(w->window, now);
	if (pace != 0)
		return 0;

	/* The frame, and what was chosen in it. */
	window_frame(w, now, act);
	window_act(w, act);

	/* Succeeded: drawn, and still open. */
	return 0;
}

/*
 * Tells how long the program may wait for input for the window's sake (ms),
 * or -1 for until it comes.
 */
int
shell_library_window_wait(
	const struct shell_library_window *w)
{
	int frame;
	int pane;

	/* The next frame's time, or a waiting width's or mark's if that is sooner. */
	frame = window_wait_frame(w);
	pane = pn_wait(&w->view.panes, kl_clock_us());
	if (pane < 0)
		return frame;

	/* The pane's wait when it is the shorter. */
	if (frame < 0 || pane < frame)
		return pane;

	/* Succeeded: the frame's time. */
	return frame;
}

/*
 * Draws the window again with the theme and words as they now are.
 */
void
shell_library_window_mark(
	struct shell_library_window *w)
{
	/* The title in the language now, and a new frame. */
	kl_window_set_title(w->window, kl_tr("Library"));
	w->style.theme = kl_theme_default();
	w->dirty = 1;
}

/*
 * Tells whether the person asked the program to end, once.
 */
int
shell_library_window_quit(
	struct shell_library_window *w)
{
	int quitting;

	/* Taken as it is told. */
	quitting = w->quitting;
	w->quitting = 0;
	return quitting;
}

/* How long until the next frame is due (ms), or -1. */
static int
window_wait_frame(
	const struct shell_library_window *w)
{
	int pace;

	/* What waits for the next round at once. */
	if (w->resized || w->closing || w->quitting || w->middle_url != NULL || w->menu_item != 0U)
		return 0;

	/* Nothing to draw. */
	if (w->pixels == NULL)
		return -1;

	/* Nothing changed. */
	if (!w->dirty && !w->moving && !w->lit_changed)
		return -1;

	/* The compositor's answer first. */
	pace = kl_window_frame_wait(w->window, kl_clock_us());
	if (pace != 0)
		return pace;

	/* A frame due now, unless the compositor had no buffer for the last one. */
	if (!w->present_busy && (w->dirty || w->lit_changed))
		return 0;

	/* Succeeded: a moving frame's time. */
	return LIBRARY_MOVING_MS;
}

/* Opens the text the view is written with: the pages' sans and fallback, or the bundled data's. */
static int
window_text_open(
	struct shell_library_window *w,
	const struct browser_fonts *fonts)
{
	char directory[1024];
	char primary[LIBRARY_PATH_MAX];
	char fallback[LIBRARY_PATH_MAX];
	const char *sans;
	const char *other;
	int error;

	/* The fonts given, else the data directory's. */
	sans = NULL;
	other = NULL;
	if (fonts != NULL) {
		sans = fonts->sans;
		other = fonts->fallback;
	}

	/* The desktop's fonts, when the browser gave none. */
	if (sans == NULL) {
		error = kl_data_directory(directory, sizeof(directory));
		if (error != 0)
			return error;

		/* Names the fonts in the data directory. */
		(void)snprintf(primary, sizeof(primary), "%s/fonts/keiland.ttf", directory);
		(void)snprintf(fallback, sizeof(fallback), "%s/fonts/keiland-fallback.ttf", directory);
		sans = primary;
		if (other == NULL)
			other = fallback;
	}

	/* The text. */
	error = kl_text_open(&w->text, sans, other);
	if (error != 0)
		return error;

	/* The text engine is open. */
	w->text_open = 1;

	/* Succeeded: the view can be written. */
	return 0;
}

/* A key: Control with W closes, with Q ends the program, and every other is the widgets'. */
static void
window_key(
	struct shell_library_window *w,
	const struct kl_window_event *event)
{
	unsigned others;

	/* Whether Control is held, which a double click reads. */
	w->view.control = (event->modifiers & KL_MOD_CTRL) != 0U;
	if (event->pressed)
		library_view_quiet(&w->view);

	/* The window's own keys, once for one press. */
	others = event->modifiers & (KL_MOD_ALT | KL_MOD_SUPER);
	if (event->pressed && (event->modifiers & KL_MOD_CTRL) != 0U && others == 0U &&
	    (event->code == LIBRARY_KEY_W || event->code == LIBRARY_KEY_Q)) {
		if (event->repeated)
			return;

		/* Ctrl+W closes the window, Ctrl+Q the program. */
		if (event->code == LIBRARY_KEY_W)
			w->closing = 1;
		else
			w->quitting = 1;

		/* The key is taken. */
		return;
	}

	/* A held Enter opens only once. */
	if (event->pressed && event->repeated && (event->code == KL_KEY_ENTER || event->code == KL_KEY_KPENTER))
		return;

	/* Every other key is the widgets'. */
	(void)kl_ui_window_input(w->ui, event);
}

/* A button: a middle press on a page opens it behind, the right one asks for a row's menu, the others are the widgets'. */
static void
window_button(
	struct shell_library_window *w,
	const struct kl_window_event *event)
{
	const char *url;
	long row;
	int x;
	int y;

	/* Whether Control is held, which a double click reads. */
	w->view.control = (event->modifiers & KL_MOD_CTRL) != 0U;

	/* The buttons held, for the motions of a drag. */
	if (event->pressed) {
		library_view_quiet(&w->view);
		w->buttons_held++;
	} else if (w->buttons_held != 0U) {
		w->buttons_held--;
	}

	/* The right button's press asks for the menu of the row under it. */
	if (event->code == KL_BUTTON_RIGHT) {
		if (!event->pressed)
			return;

		/* The menu is the row's under the point. */
		x = (int)window_units(w->scale, event->x);
		y = (int)window_units(w->scale, event->y);
		library_view_context(&w->view, x, y);
		return;
	}

	/* A middle button's press asks for the page under it, behind. */
	if (event->code != KL_BUTTON_MIDDLE) {
		(void)kl_ui_window_input(w->ui, event);
		return;
	}

	/* A release says nothing. */
	if (!event->pressed)
		return;

	/* Finds the row and its page. */
	x = (int)window_units(w->scale, event->x);
	y = (int)window_units(w->scale, event->y);
	row = library_view_row_at(&w->view, &w->style, (int)w->logical_width, (int)w->logical_height, x, y);
	url = library_view_row_url(&w->view, row);
	if (url == NULL)
		return;

	/* Keeps the page to open behind. */
	free(w->middle_url);
	w->middle_url = strdup(url);
}

/* The keyboard came: a read a while old is made again. */
static void
window_focus(
	struct shell_library_window *w,
	const struct kl_window_event *event)
{
	int64_t now;

	/* The widgets hear of it too. */
	(void)kl_ui_window_input(w->ui, event);
	if (!event->pressed)
		return;

	/* Only when the last read is old. */
	now = shell_library_now();
	if (now - w->loaded_ms <= LIBRARY_STALE_MS)
		return;

	/* Reads again what was read too long ago. */
	shell_library_window_reload(w);
}

/* Takes the window's size: the presenter's pixels and the canvas on them. */
static void
window_resize(
	struct shell_library_window *w)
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
	if (!w->glass_decided) {
		w->glass_decided = 1;
		see_through = kl_window_see_through(w->window);
		if (see_through)
			w->style.glass = 1;
	}

	/* A frame's pixels and the canvas on them, in place of the old ones. */
	if (w->canvas_made)
		kl_canvas_release(&w->canvas);

	/* The old canvas and pixels go. */
	w->canvas_made = 0;
	free(w->pixels);
	w->pixels = NULL;
	pixels = malloc((size_t)w->width * (size_t)w->height * sizeof(*pixels));
	if (pixels == NULL)
		return;

	/* Puts a canvas on the new pixels. */
	error = kl_canvas_init(&w->canvas, pixels, (size_t)w->width, (int)w->width, (int)w->height);
	if (error != 0) {
		free(pixels);
		return;
	}

	/* The view draws there from now on. */
	w->pixels = pixels;
	w->canvas_made = 1;
	w->style.canvas = &w->canvas;
	kl_canvas_set_scale(&w->canvas, w->scale);

	/* The canvas's size in units, which the view lays out in. */
	pixels_rect.x = 0;
	pixels_rect.y = 0;
	pixels_rect.width = (int)w->width;
	pixels_rect.height = (int)w->height;
	kl_canvas_logical(&w->canvas, &pixels_rect, &units);
	w->logical_width = (uint32_t)units.width;
	w->logical_height = (uint32_t)units.height;
	w->dirty = 1;
}

/* Draws and shows one frame; *act is what was chosen in it. */
static void
window_frame(
	struct shell_library_window *w,
	uint64_t now_us,
	struct library_act *act)
{
	struct kl_rect parts[KL_FRAME_PARTS_MAX];
	struct library_act chosen;
	uint64_t ended;
	unsigned count;
	unsigned index;
	int need;
	int whole;

	/* Only the widget under the pointer changed: drawn within the parts the widgets tell. */
	count = 0U;
	if (!w->dirty && !w->moving && w->lit_changed) {
		need = kl_ui_take_frame(w->ui, parts, KL_FRAME_PARTS_MAX, &count);
		if (need == KL_FRAME_NONE) {
			w->lit_changed = 0;
			return;
		}

		/* A whole frame draws every part. */
		if (need == KL_FRAME_WHOLE)
			count = 0U;
	}

	/* The frame about to be drawn takes what was asked. */
	w->lit_changed = 0;
	w->dirty = 0;

	/* The times the card and the day's headings count from are now's. */
	w->view.now_ms = shell_library_now();

	/* The whole view, or each part in turn with the rest keeping the last frame's pixels. */
	if (count == 0U)
		library_view_draw(&w->view, w->ui, &w->style, (int)w->logical_width, (int)w->logical_height, now_us, act);

	/* Draws each part that changed. */
	for (index = 0U; index < count; index++) {
		kl_canvas_clip_push(&w->canvas, &parts[index]);
		library_view_draw(&w->view, w->ui, &w->style, (int)w->logical_width, (int)w->logical_height, now_us, &chosen);
		kl_canvas_clip_pop(&w->canvas);
		if (chosen.kind != LIBRARY_ACT_NONE)
			*act = chosen;
	}

	/* What the view still moves is drawn next. */
	w->moving = w->view.moving;
	if (w->view.redraw)
		w->dirty = 1;

	/* The text input for the field with the keyboard, the glass, and the frame shown. */
	kl_ui_window_text(w->ui, w->window);
	window_glass(w);
	window_present(w, parts, count);

	/* A drag of the gap turns to a guide line when whole frames are slow. */
	ended = kl_clock_us();
	whole = 0;
	if (count == 0U)
		whole = 1;

	/* Tells the panes the frame was drawn. */
	pn_drawn(&w->view.panes, now_us, ended, whole);

	/* The keys no widget took are the view's. */
	window_keys(w);
}

/* Carries out what is the window's of what was chosen, leaving the rest in *act for the program. */
static void
window_act(
	struct shell_library_window *w,
	struct library_act *act)
{
	size_t length;
	int error;

	/* The clipboard and the menu are the window's alone. */
	if (act->kind == LIBRARY_ACT_COPY) {
		length = strlen(act->url);
		kl_window_copy(w->window, act->url, length);
		act->kind = LIBRARY_ACT_NONE;
		return;
	}

	/* A menu is shown here. */
	if (act->kind == LIBRARY_ACT_MENU) {
		window_menu(w, act->x, act->y);
		act->kind = LIBRARY_ACT_NONE;
		return;
	}

	/* A change goes to the library's thread. */
	if (act->kind == LIBRARY_ACT_CHANGE) {
		/* A change the library's thread makes; one it cannot take is said at once. */
		error = shell_library_change(w->library, &act->change, w->ticket);
		if (error != 0)
			library_view_answer(&w->view, error, 0U);

		/* The request is taken. */
		act->kind = LIBRARY_ACT_NONE;
		w->dirty = 1;
		return;
	}

	/* A chooser asks for the file. */
	if (act->kind == LIBRARY_ACT_IMPORT || act->kind == LIBRARY_ACT_EXPORT) {
		/* The file is chosen in a chooser of its own over the window. */
		window_choose(w, act->kind == LIBRARY_ACT_EXPORT);
		act->kind = LIBRARY_ACT_NONE;
		return;
	}

	/* What is left is an erasure. */
	if (act->kind != LIBRARY_ACT_ERASE)
		return;

	/* A removal the library's thread does; one it cannot take is said at once. */
	error = shell_library_erase(w->library, &act->erase);
	if (error == 0)
		return;

	/* An erasure that could not be asked is said. */
	library_view_erased(&w->view, error);
	act->kind = LIBRARY_ACT_NONE;
	w->dirty = 1;
}

/* Shows the menu of the row chosen at a point in units, where the compositor has menus. */
static void
window_menu(
	struct shell_library_window *w,
	int x,
	int y)
{
	struct kl_menu_entry rows[LIBRARY_MENU_ROWS];
	size_t count;
	int error;

	/* The rows of the row chosen. */
	count = library_view_menu_rows(&w->view, rows, LIBRARY_MENU_ROWS);
	if (count == 0U)
		return;

	/* At the point, in the window's pixels. */
	error = kl_window_popup_menu(w->window, rows, count, window_pixel(x, w->scale), window_pixel(y, w->scale));
	if (error != 0 && error != ENOTSUP) {
		printf("ZBROWSER ERROR library-menu error=%d\n", error);
		fflush(stdout);
	}
}

/* Opens the chooser of a file of bookmarks to read or to write, unless one is open. */
static void
window_choose(
	struct shell_library_window *w,
	int saving)
{
	static const struct kl_file_chooser_listener listener = { window_chosen };
	struct kl_file_chooser_options options;
	struct kl_file_filter filters[2];
	int error;

	/* One at a time. */
	if (w->chooser != NULL)
		return;

	/* HTML files first, the form other browsers write. */
	memset(&options, 0, sizeof(options));
	options.application = SHELL_APPLICATION_ID;
	options.mode = KL_FILE_CHOOSER_OPEN;
	options.title = kl_tr("Import Bookmarks");
	if (saving) {
		options.mode = KL_FILE_CHOOSER_SAVE;
		options.title = kl_tr("Export Bookmarks");
		options.name = "bookmarks.html";
	}

	/* The files the chooser shows. */
	filters[0].label = kl_tr("Bookmark files");
	filters[0].extensions = "html htm";
	filters[1].label = kl_tr("All files");
	filters[1].extensions = NULL;
	options.filters = filters;
	options.filter_count = 2U;

	/* Over the Library's window; what cannot be opened is said as a failure. */
	w->chooser_saving = saving;
	w->chooser = kl_file_chooser_open(kl_app_display(w->app), kl_window_toplevel(w->window), &options, &listener, w);
	if (w->chooser != NULL) {
		w->view.choosing = 1;
		return;
	}

	/* A chooser that cannot be opened is said. */
	error = errno;
	printf("ZBROWSER ERROR bookmarks-chooser error=%d\n", error);
	fflush(stdout);
	if (saving)
		library_view_exported(&w->view, error);
	else
		library_view_imported(&w->view, BOOKMARK_IMPORT_FAILED, 0U);

	/* The window is drawn again. */
	w->dirty = 1;
}

/* The chooser answered: the file is given to the library's thread, and the chooser goes. */
static void
window_chosen(
	void *data,
	struct kl_file_chooser *chooser,
	unsigned result,
	const char *path,
	size_t filter)
{
	struct shell_library_window *w;
	int error;

	/* The window the chooser belongs to. */
	(void)filter;
	w = data;
	if (result != KL_FILE_CHOOSER_CHOSEN || path == NULL || path[0] == '\0') {
		w->view.choosing = 0;
	} else if (w->chooser_saving) {
		error = shell_library_export(w->library, path, w->ticket);
		if (error != 0)
			library_view_exported(&w->view, error);
	} else {
		window_import(w, path);
	}

	/* The chooser is done with. */
	kl_file_chooser_destroy(chooser);
	w->chooser = NULL;
	w->dirty = 1;
}

/* Asks to read a file of bookmarks into a folder named after the day. */
static void
window_import(
	struct shell_library_window *w,
	const char *path)
{
	char date[LIBRARY_DATE_ROOM];
	char name[LIBRARY_LABEL_MAX];
	struct tm *local;
	int64_t now_ms;
	time_t seconds;
	int failed;
	int error;

	/* The day here, written as year-month-day. */
	now_ms = shell_library_now();
	seconds = (time_t)(now_ms / 1000);
	local = localtime(&seconds);
	date[0] = '\0';
	if (local != NULL)
		(void)strftime(date, sizeof(date), "%Y-%m-%d", local);

	/* Names the folder the import goes into. */
	failed = kl_tr_format(name, sizeof(name), kl_tr("Imported {1}"), date, (const char *)NULL);
	if (failed != 0)
		(void)snprintf(name, sizeof(name), "Imported %s", date);

	/* The library's thread reads it; one it cannot take is said at once. */
	error = shell_library_import(w->library, path, name, now_ms, w->ticket);
	if (error != 0)
		library_view_imported(&w->view, BOOKMARK_IMPORT_FAILED, 0U);
}

/* Gives the view the keys no widget took. */
static void
window_keys(
	struct shell_library_window *w)
{
	struct kl_event event;
	uint64_t now;
	unsigned flags;
	int taken;
	int used;

	/* Each, and another frame for the ones the view used. */
	for (;;) {
		taken = kl_ui_take(w->ui, &event);
		if (!taken)
			break;

		/* A key goes to the focused gap first. */
		if (event.kind == KL_EVENT_KEY) {
			now = kl_clock_us();
			flags = pn_key(&w->view.panes, w->ui, &event, now);
			window_panes(w, flags);
			if ((flags & PN_TOOK) != 0U)
				continue;
		}

		/* The view takes the keys nothing else took. */
		used = library_view_key(&w->view, &event);
		if (used)
			w->dirty = 1;
	}
}

/* What the panes made of an input: the whole window drawn again, or the parts they damaged. */
static void
window_panes(
	struct shell_library_window *w,
	unsigned flags)
{
	/* A width that changes moves everything. */
	if ((flags & PN_WHOLE) != 0U) {
		w->dirty = 1;
		return;
	}

	/* A bar or a line only its part. */
	if ((flags & PN_PART) != 0U)
		w->lit_changed = 1;
}

/* Carries out the panes' waiting marks and keys, shows the pointer's shape and writes a width that is due. */
static void
window_pane_tick(
	struct shell_library_window *w)
{
	uint64_t now;
	unsigned flags;
	unsigned cursor;

	/* A keyed reset or a mark whose time came. */
	now = kl_clock_us();
	flags = pn_tick(&w->view.panes, w->ui, now);
	window_panes(w, flags);

	/* The shape over the gap; the same shape again sends nothing. */
	cursor = pn_cursor(&w->view.panes);
	(void)kl_window_set_cursor(w->window, cursor);

	/* A width whose time came is written. */
	window_pane_keep(w, now, 0);
}

/* Writes the pane widths that are due (all of them at the close). */
static void
window_pane_keep(
	struct shell_library_window *w,
	uint64_t now_us,
	int all)
{
	int error;

	/* A width that cannot be kept is this run's alone. */
	error = pn_keep_save(&w->view.panes, LIBRARY_APP, now_us, all);
	if (error != 0) {
		printf("ZBROWSER ERROR library-pane error=%d\n", error);
		fflush(stdout);
	}
}

/* Sets the frame's glass under the panels; a compositor without it leaves the window opaque from the next frame. */
static void
window_glass(
	struct shell_library_window *w)
{
	struct kl_glass_panel panels[LIBRARY_PANELS];
	size_t count;
	size_t i;
	int error;

	/* An opaque window has none. */
	if (!w->style.glass)
		return;

	/* The view's panels, in pixels. */
	count = library_view_panels(&w->view, (int)w->logical_width, (int)w->logical_height, panels, LIBRARY_PANELS);
	for (i = 0U; i < count; i++) {
		panels[i].x = window_pixel(panels[i].x, w->scale);
		panels[i].y = window_pixel(panels[i].y, w->scale);
		panels[i].width = window_pixel(panels[i].width, w->scale);
		panels[i].height = window_pixel(panels[i].height, w->scale);
		panels[i].radius = window_pixel(panels[i].radius, w->scale);
	}

	/* Tells the compositor where the glass is. */
	error = kl_window_set_glass(w->window, panels, count);
	if (error != 0) {
		w->style.glass = 0;
		w->dirty = 1;
	}
}

/* Shows the frame, by its parts alone when it was drawn so. */
static void
window_present(
	struct shell_library_window *w,
	const struct kl_rect *parts,
	unsigned count)
{
	struct kl_rect pixel_parts[KL_FRAME_PARTS_MAX];
	unsigned index;
	int right;
	int bottom;
	int error;

	/* Each part in pixels, rounded outward. */
	for (index = 0U; index < count; index++) {
		pixel_parts[index].x = (parts[index].x * (int)w->scale) / (int)KL_SCALE_BASE;
		pixel_parts[index].y = (parts[index].y * (int)w->scale) / (int)KL_SCALE_BASE;
		right = ((parts[index].x + parts[index].width) * (int)w->scale + (int)KL_SCALE_BASE - 1) / (int)KL_SCALE_BASE;
		bottom = ((parts[index].y + parts[index].height) * (int)w->scale + (int)KL_SCALE_BASE - 1) / (int)KL_SCALE_BASE;
		pixel_parts[index].width = right - pixel_parts[index].x;
		pixel_parts[index].height = bottom - pixel_parts[index].y;
	}

	/* A buffer still read by the compositor is drawn again after its events; a new size is taken first. */
	error = kl_window_present_parts(w->window, w->pixels, (size_t)w->width, pixel_parts, count);
	if (error == EAGAIN)
		w->resized = 1;

	/* A busy window presents again. */
	w->present_busy = 0;
	if (error == EBUSY)
		w->present_busy = 1;

	/* A busy window draws the frame again. */
	if (w->present_busy)
		w->dirty = 1;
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

	/* Succeeded: the pixels in units. */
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

	/* Succeeded: the units in pixels, to the nearest. */
	return (units * (int)scale + (int)KL_SCALE_BASE / 2) / (int)KL_SCALE_BASE;
}
