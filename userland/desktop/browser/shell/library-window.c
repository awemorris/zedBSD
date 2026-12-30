/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The library's window: its kl_window and frames (on glass where the
 * compositor has it), its input and its view (library-view.c), which shows
 * the history read by the library's thread.  The history is read when the
 * window opens, when the program asks, when the window gets the keyboard a
 * while after the last read, and after a removal.  A menu of the rows and
 * the clipboard are the window's; a removal is asked of the library's thread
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

/* The window's size at 100 %, the wait between moving frames, and how old a read may be when the keyboard comes. */
#define LIBRARY_WINDOW_WIDTH	760U
#define LIBRARY_WINDOW_HEIGHT	560U
#define LIBRARY_MOVING_MS	10
#define LIBRARY_STALE_MS	1000

/* The keys that close the window and end the program with Control. */
#define LIBRARY_KEY_Q		16U
#define LIBRARY_KEY_W		17U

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
	int view_made;
	int answered;			/* A load has answered. */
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
static void window_keys(struct shell_library_window *w);
static void window_glass(struct shell_library_window *w);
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
	w->library = library;

	/* The view, the text it is written with and the widgets' input. */
	error = library_view_init(&w->view);
	if (error != 0) {
		free(w);
		return error;
	}
	w->view_made = 1;
	error = window_text_open(w, fonts);
	if (error != 0) {
		shell_library_window_close(w);
		return error;
	}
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
		shell_library_window_close(w);
		return error;
	}
	(void)kl_window_follow_scale(w->window);
	w->scale = kl_window_scale(w->window);
	if (w->scale == 0U)
		w->scale = KL_SCALE_BASE;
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

	/* A window not fully opened lacks some parts. */
	if (w->view_made)
		library_view_release(&w->view);
	if (w->ui != NULL)
		kl_ui_destroy(w->ui);
	if (w->canvas_made)
		kl_canvas_release(&w->canvas);
	free(w->pixels);
	if (w->window != NULL)
		kl_window_close(w->window);
	if (w->text_open)
		kl_text_close(&w->text);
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
 * Asks the library's thread to read the history again.
 */
void
shell_library_window_reload(
	struct shell_library_window *w)
{
	struct history_list none;
	int error;

	/* Asked; until a first load answers, the window says it is reading. */
	w->loaded_ms = shell_library_now();
	error = shell_library_load(w->library);
	if (error == 0) {
		if (!w->answered)
			w->view.loading = 1;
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
 * Takes the history a load read, or the end of a removal.
 */
void
shell_library_window_answer(
	struct shell_library_window *w,
	struct shell_library_answer *answer)
{
	/* A removal that changed the file is followed by reading it again. */
	if (answer->kind == SHELL_LIBRARY_ERASED) {
		library_view_erased(&w->view, answer->error);
		w->dirty = 1;
		if (answer->error == 0)
			shell_library_window_reload(w);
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
	int redraw;

	/* Any input but a motion may change what is shown. */
	if (event->kind != KL_WINDOW_MOTION)
		w->dirty = 1;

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

	/* A new size first. */
	if (w->resized) {
		w->resized = 0;
		window_resize(w);
	}

	/* Nothing changed, or nothing to draw into. */
	if (!w->dirty && !w->moving && !w->lit_changed)
		return 0;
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
	int pace;

	/* What waits for the next round at once. */
	if (w->resized || w->closing || w->quitting || w->middle_url != NULL || w->menu_item != 0U)
		return 0;

	/* Nothing to draw. */
	if (w->pixels == NULL)
		return -1;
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
	if (sans == NULL) {
		error = kl_data_directory(directory, sizeof(directory));
		if (error != 0)
			return error;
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
		if (event->code == LIBRARY_KEY_W)
			w->closing = 1;
		else
			w->quitting = 1;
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
	const struct library_row *entry;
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
	if (!event->pressed)
		return;
	x = (int)window_units(w->scale, event->x);
	y = (int)window_units(w->scale, event->y);
	row = library_view_row_at(&w->view, &w->style, (int)w->logical_width, (int)w->logical_height, x, y);
	if (row < 0)
		return;
	entry = &w->view.rows.rows[row];
	if (entry->heading)
		return;
	free(w->middle_url);
	w->middle_url = strdup(w->view.visits.visits[entry->visit].url);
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
	w->canvas_made = 0;
	free(w->pixels);
	w->pixels = NULL;
	pixels = malloc((size_t)w->width * (size_t)w->height * sizeof(*pixels));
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
	unsigned count;
	unsigned index;
	int need;

	/* Only the widget under the pointer changed: drawn within the parts the widgets tell. */
	count = 0U;
	if (!w->dirty && !w->moving && w->lit_changed) {
		need = kl_ui_take_frame(w->ui, parts, KL_FRAME_PARTS_MAX, &count);
		if (need == KL_FRAME_NONE) {
			w->lit_changed = 0;
			return;
		}
		if (need == KL_FRAME_WHOLE)
			count = 0U;
	}
	w->lit_changed = 0;
	w->dirty = 0;

	/* The times the card and the day's headings count from are now's. */
	w->view.now_ms = shell_library_now();

	/* The whole view, or each part in turn with the rest keeping the last frame's pixels. */
	if (count == 0U)
		library_view_draw(&w->view, w->ui, &w->style, (int)w->logical_width, (int)w->logical_height, now_us, act);
	for (index = 0U; index < count; index++) {
		kl_canvas_clip_push(&w->canvas, &parts[index]);
		library_view_draw(&w->view, w->ui, &w->style, (int)w->logical_width, (int)w->logical_height, now_us, &chosen);
		kl_canvas_clip_pop(&w->canvas);
		if (chosen.kind != LIBRARY_ACT_NONE)
			*act = chosen;
	}
	w->moving = w->view.moving;
	if (w->view.redraw)
		w->dirty = 1;

	/* The text input for the field with the keyboard, the glass, and the frame shown. */
	kl_ui_window_text(w->ui, w->window);
	window_glass(w);
	window_present(w, parts, count);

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
	if (act->kind == LIBRARY_ACT_MENU) {
		window_menu(w, act->x, act->y);
		act->kind = LIBRARY_ACT_NONE;
		return;
	}
	if (act->kind != LIBRARY_ACT_ERASE)
		return;

	/* A removal the library's thread does; one it cannot take is said at once. */
	error = shell_library_erase(w->library, &act->erase);
	if (error == 0)
		return;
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

/* Gives the view the keys no widget took. */
static void
window_keys(
	struct shell_library_window *w)
{
	struct kl_event event;
	int taken;
	int used;

	/* Each, and another frame for the ones the view used. */
	for (;;) {
		taken = kl_ui_take(w->ui, &event);
		if (!taken)
			break;
		used = library_view_key(&w->view, &event);
		if (used)
			w->dirty = 1;
	}
}

/* Sets the frame's glass under the panel; a compositor without it leaves the window opaque from the next frame. */
static void
window_glass(
	struct shell_library_window *w)
{
	struct kl_glass_panel panel;
	size_t count;
	int error;

	/* An opaque window has none. */
	if (!w->style.glass)
		return;

	/* The view's panel, in pixels. */
	count = library_view_panels((int)w->logical_width, (int)w->logical_height, &panel, 1U);
	if (count != 0U) {
		panel.x = window_pixel(panel.x, w->scale);
		panel.y = window_pixel(panel.y, w->scale);
		panel.width = window_pixel(panel.width, w->scale);
		panel.height = window_pixel(panel.height, w->scale);
		panel.radius = window_pixel(panel.radius, w->scale);
	}
	error = kl_window_set_glass(w->window, &panel, count);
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
	w->present_busy = (error == EBUSY);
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
	return (units * (int)scale + (int)KL_SCALE_BASE / 2) / (int)KL_SCALE_BASE;
}
