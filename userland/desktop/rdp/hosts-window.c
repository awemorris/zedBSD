/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The window of the saved connections: its kl_window and frames (on glass
 * where the compositor has it), its input, and what its view asks for: a
 * connection window, or the file of the connections written with one of them
 * changed.
 *
 * The file is read again just before it is written, so that only the one
 * connection the user changed differs from what another program left there.
 * A file that cannot be read, or that holds more connections than the list
 * keeps, is never written; connections are still made.  The password goes
 * from its field to the connection window and is erased here.
 */

#include "app.h"
#include "hosts-view.h"

#include <crypto/crypto.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The window's size at 100 %, its title, and the wait between moving frames. */
#define HOSTS_WINDOW_WIDTH	940U
#define HOSTS_WINDOW_HEIGHT	620U
#define HOSTS_WINDOW_TITLE	"Remote Desktop"
#define HOSTS_MOVING_MS		10

/* The remote desktop's size of a connection that has none of its own (the command line's default). */
#define HOSTS_REMOTE_WIDTH	1280U
#define HOSTS_REMOTE_HEIGHT	720U

/* The key N, which starts a new connection with Ctrl. */
#define HOSTS_KEY_N		49U

/* The glass panels of the view. */
#define HOSTS_PANELS		2U

/*
 * The window: its kl_window, widgets and view, the frame's pixels and their
 * size, and whether a frame is due.
 */
struct rdp_hosts_window {
	struct rdp_app *app;
	struct kl_window *window;
	struct kl_ui *ui;
	struct kl_canvas canvas;
	int canvas_made;
	struct kl_style style;
	struct hosts_view view;
	uint32_t *pixels;
	uint32_t width;
	uint32_t height;
	uint32_t logical_width;
	uint32_t logical_height;
	unsigned scale;
	unsigned buttons_held;
	int dirty;
	int lit_changed;			/* Only the widget under the pointer changed. */
	int moving;
	int resized;
	int present_busy;			/* The last frame was not shown: the compositor read every buffer. */
	int glass_decided;
};

static void hosts_destroy(struct rdp_hosts_window *w);
static void hosts_key(struct rdp_hosts_window *w, const struct kl_window_event *event);
static void hosts_resize(struct rdp_hosts_window *w);
static enum hosts_action hosts_frame(struct rdp_hosts_window *w, uint64_t now_us);
static void hosts_glass(struct rdp_hosts_window *w);
static void hosts_present(struct rdp_hosts_window *w, const struct kl_rect *parts, unsigned count);
static void hosts_act(struct rdp_hosts_window *w, enum hosts_action action);
static void hosts_connect(struct rdp_hosts_window *w);
static int hosts_save(struct rdp_hosts_window *w);
static void hosts_delete(struct rdp_hosts_window *w);
static void hosts_read_report(struct rdp_hosts_window *w, int error, const struct rdp_host_list *list);
static void hosts_report(struct rdp_hosts_window *w, const char *words, int error);
static long hosts_find(const struct rdp_host_list *list, const struct rdp_host_entry *entry);
static double hosts_units(unsigned scale, double pixels);
static int hosts_pixel(int units, unsigned scale);

/*
 * Opens the window of the saved connections, or leaves the one already open.
 * Returns 0 or an errno value.
 */
int
rdp_hosts_window_open(
	struct rdp_app *app)
{
	struct rdp_hosts_window *w;
	struct kl_window_options options;
	struct rdp_host_list list;
	int read_error;
	int error;

	/* One at a time. */
	if (app->hosts != NULL)
		return 0;

	/* The window's record. */
	w = (struct rdp_hosts_window *)calloc(1U, sizeof(*w));
	if (w == NULL)
		return ENOMEM;

	/* Keeps the program it belongs to. */
	w->app = app;

	/* The saved connections; a file that cannot be read shows as none. */
	read_error = rdp_store_hosts_load(app->folder, &list);
	if (read_error != 0)
		memset(&list, 0, sizeof(list));

	/* The view shows that list. */
	error = hosts_view_init(&w->view, &list);
	if (error != 0) {
		free(w);
		return error;
	}

	/* Says why when the file cannot be written. */
	hosts_read_report(w, read_error, &list);

	/* The widgets' input. */
	w->ui = kl_ui_create();
	if (w->ui == NULL) {
		hosts_destroy(w);
		return ENOMEM;
	}

	/* The window, drawn at the compositor's scale and paced by it. */
	memset(&options, 0, sizeof(options));
	options.application = "rdp";
	options.title = HOSTS_WINDOW_TITLE;
	options.width = HOSTS_WINDOW_WIDTH;
	options.height = HOSTS_WINDOW_HEIGHT;
	options.present = KL_PRESENT_VULKAN;
	errno = 0;
	w->window = kl_app_window_create(app->app, &options);
	if (w->window == NULL) {
		error = errno != 0 ? errno : EIO;
		hosts_destroy(w);
		return error;
	}

	/* The window follows the scale the compositor gives it. */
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
	hosts_resize(w);
	if (w->pixels == NULL) {
		hosts_destroy(w);
		return ENOMEM;
	}

	/* Succeeded: the window is drawn next. */
	app->hosts = w;
	return 0;
}

/*
 * Returns the window of the saved connections when window is it, else NULL.
 */
struct rdp_hosts_window *
rdp_hosts_window_of(
	struct rdp_app *app,
	const struct kl_window *window)
{
	/* The one window, when it is open. */
	if (app->hosts == NULL || app->hosts->window != window)
		return NULL;

	/* Succeeded: it is the one. */
	return app->hosts;
}

/*
 * Takes one input of the window; what it asks for is carried out when the
 * next frame is drawn.  A close with nothing to ask frees the window here.
 */
void
rdp_hosts_window_event(
	struct rdp_hosts_window *w,
	const struct kl_window_event *event)
{
	double x;
	double y;
	int redraw;

	/* Any input but a motion may change what is shown. */
	if (event->kind != KL_WINDOW_MOTION)
		w->dirty = 1;

	/* Each kind of input. */
	switch (event->kind) {
	case KL_WINDOW_MOTION:
		/* A drag draws everything; another widget under the pointer only its part. */
		x = hosts_units(w->scale, event->x);
		y = hosts_units(w->scale, event->y);
		redraw = kl_ui_pointer_motion(w->ui, x, y);
		if (w->buttons_held != 0U)
			w->dirty = 1;
		else if (redraw)
			w->lit_changed = 1;

		/* The motion is taken. */
		break;
	case KL_WINDOW_BUTTON:
		/* The buttons held, for the motions of a drag. */
		if (event->pressed)
			w->buttons_held++;
		else if (w->buttons_held != 0U)
			w->buttons_held--;

		/* The widgets take the press or release. */
		(void)kl_ui_window_input(w->ui, event);
		break;
	case KL_WINDOW_KEY:
		hosts_key(w, event);
		break;
	case KL_WINDOW_RESIZE:
		w->resized = 1;
		break;
	case KL_WINDOW_SCALE:
		/* The widgets and the canvas at the new scale. */
		w->scale = kl_window_scale(w->window);
		if (w->scale == 0U)
			w->scale = KL_SCALE_BASE;

		/* The widgets take the new scale. */
		kl_ui_set_scale(w->ui, w->scale);
		w->resized = 1;
		break;
	case KL_WINDOW_CLOSE:
		/*
		 * Changes are asked about first; without any the window goes at
		 * once, not waiting for a frame the compositor may not want.
		 */
		hosts_view_close(&w->view);
		if (w->view.closing)
			rdp_hosts_window_close(w->app);

		/* The window is gone or waits for the answer. */
		break;
	default:
		(void)kl_ui_window_input(w->ui, event);
		break;
	}
}

/*
 * Draws the window when it changed, and does what its view was told; the
 * window may close.
 */
void
rdp_hosts_window_draw(
	struct rdp_app *app)
{
	struct rdp_hosts_window *w;
	enum hosts_action action;
	uint64_t now;
	int pace;

	/* No window to draw. */
	w = app->hosts;
	if (w == NULL)
		return;

	/* A new size first. */
	if (w->resized) {
		w->resized = 0;
		hosts_resize(w);
	}

	/* Nothing changed, or nothing to draw into. */
	if (!w->dirty && !w->moving && !w->lit_changed)
		return;

	/* There is nothing to draw into. */
	if (w->pixels == NULL)
		return;

	/* A frame once the compositor took the last one. */
	now = kl_clock_us();
	pace = kl_window_frame_wait(w->window, now);
	if (pace != 0)
		return;

	/* The frame, and what was chosen in it. */
	action = hosts_frame(w, now);
	hosts_act(w, action);
}

/*
 * Tells how long the program may wait for input for this window's sake (ms),
 * or -1 for until it comes.
 */
int
rdp_hosts_window_wait(
	const struct rdp_app *app)
{
	const struct rdp_hosts_window *w;
	uint64_t now;
	int pace;

	/* No window, or nothing to draw. */
	w = app->hosts;
	if (w == NULL || w->pixels == NULL)
		return -1;

	/* A new size is taken at once. */
	if (w->resized)
		return 0;

	/* Nothing is due. */
	if (!w->dirty && !w->moving && !w->lit_changed)
		return -1;

	/* The compositor's answer first. */
	now = kl_clock_us();
	pace = kl_window_frame_wait(w->window, now);
	if (pace != 0)
		return pace;

	/* A frame due now, unless the compositor had no buffer for the last one. */
	if (!w->present_busy && (w->dirty || w->lit_changed))
		return 0;

	/* Succeeded: a moving frame's time. */
	return HOSTS_MOVING_MS;
}

/*
 * Marks the window to be drawn again (the theme or the language changed).
 */
void
rdp_hosts_window_mark(
	struct rdp_app *app)
{
	/* Drawn at the next turn of the loop. */
	if (app->hosts != NULL)
		app->hosts->dirty = 1;
}

/*
 * Erases the password before the program ends without closing its windows.
 */
void
rdp_hosts_window_abandon(
	struct rdp_app *app)
{
	/* The only place this window keeps one. */
	if (app->hosts != NULL)
		hosts_view_wipe_password(&app->hosts->view);
}

/*
 * Closes the window of the saved connections, erasing its password.
 */
void
rdp_hosts_window_close(
	struct rdp_app *app)
{
	/* Nothing open. */
	if (app->hosts == NULL)
		return;

	/* Frees the window and its parts. */
	hosts_destroy(app->hosts);
	app->hosts = NULL;
}

/* Frees what the window holds, and its record. */
static void
hosts_destroy(
	struct rdp_hosts_window *w)
{
	/* The view erases its password; a window not fully opened lacks some parts. */
	hosts_view_release(&w->view);
	if (w->ui != NULL)
		kl_ui_destroy(w->ui);

	/* The canvas, when one was made. */
	if (w->canvas_made)
		kl_canvas_release(&w->canvas);

	/* The frame's pixels and the window. */
	free(w->pixels);
	if (w->window != NULL)
		kl_window_close(w->window);

	/* Then the record. */
	free(w);
}

/* A key: Ctrl+N, or the widgets'. */
static void
hosts_key(
	struct rdp_hosts_window *w,
	const struct kl_window_event *event)
{
	/* Ctrl+N starts a new connection, once for one press. */
	if (event->pressed && (event->modifiers & KL_MOD_CTRL) != 0U && event->code == HOSTS_KEY_N) {
		if (!event->repeated)
			hosts_view_new(&w->view);

		/* The Ctrl+N is used up. */
		return;
	}

	/* A held key answers no question, and a held Enter connects only once. */
	if (event->pressed && event->repeated) {
		if (w->view.asking != HOSTS_ASKING_NONE)
			return;

		/* A held Enter connects only once. */
		if (event->code == KL_KEY_ENTER || event->code == KL_KEY_KPENTER)
			return;
	}

	/* Every other key is the widgets'. */
	(void)kl_ui_window_input(w->ui, event);
}

/* Takes the window's size: the presenter's pixels and the canvas on them. */
static void
hosts_resize(
	struct rdp_hosts_window *w)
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

	/* The old pixels are gone. */
	w->canvas_made = 0;
	free(w->pixels);
	w->pixels = NULL;
	pixels = (uint32_t *)malloc((size_t)w->width * (size_t)w->height * sizeof(*pixels));
	if (pixels == NULL)
		return;

	/* A canvas that cannot be made leaves nothing to draw into. */
	error = kl_canvas_init(&w->canvas, pixels, (size_t)w->width, (int)w->width, (int)w->height);
	if (error != 0) {
		free(pixels);
		return;
	}

	/* The pixels and the canvas are the window's now. */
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

/* Draws and shows one frame; returns what was chosen in it. */
static enum hosts_action
hosts_frame(
	struct rdp_hosts_window *w,
	uint64_t now_us)
{
	struct kl_rect parts[KL_FRAME_PARTS_MAX];
	struct kl_event event;
	enum hosts_action action;
	enum hosts_action chosen;
	unsigned count;
	unsigned index;
	int need;
	int taken;

	/* Only the widget under the pointer changed: drawn within the parts the widgets tell. */
	count = 0U;
	if (!w->dirty && !w->moving && w->lit_changed && w->view.asking == HOSTS_ASKING_NONE) {
		need = kl_ui_take_frame(w->ui, parts, KL_FRAME_PARTS_MAX, &count);
		if (need == KL_FRAME_NONE) {
			w->lit_changed = 0;
			return HOSTS_ACTION_NONE;
		}

		/* Too much changed for parts. */
		if (need == KL_FRAME_WHOLE)
			count = 0U;
	}

	/* The motion is served by this frame. */
	w->lit_changed = 0;
	w->dirty = 0;

	/* The whole view, or each part in turn with the rest keeping the last frame's pixels. */
	action = HOSTS_ACTION_NONE;
	if (count == 0U)
		action = hosts_view_draw(&w->view, w->ui, &w->style, (int)w->logical_width, (int)w->logical_height, now_us);

	/* Each part in turn. */
	for (index = 0U; index < count; index++) {
		kl_canvas_clip_push(&w->canvas, &parts[index]);
		chosen = hosts_view_draw(&w->view, w->ui, &w->style, (int)w->logical_width, (int)w->logical_height, now_us);
		kl_canvas_clip_pop(&w->canvas);
		if (chosen != HOSTS_ACTION_NONE)
			action = chosen;
	}

	/* What the frame asks next. */
	w->moving = w->view.moving;
	if (w->view.redraw)
		w->dirty = 1;

	/* The text input for the field with the keyboard, the glass, and the frame shown. */
	kl_ui_window_text(w->ui, w->window);
	hosts_glass(w);
	hosts_present(w, parts, count);

	/* The keys no widget took mean nothing here. */
	for (;;) {
		taken = kl_ui_take(w->ui, &event);
		if (!taken)
			break;
	}

	/* Succeeded: what was chosen. */
	return action;
}

/* Sets the frame's glass under the panels; a compositor without it leaves the window opaque from the next frame. */
static void
hosts_glass(
	struct rdp_hosts_window *w)
{
	struct kl_glass_panel panels[HOSTS_PANELS];
	size_t count;
	size_t index;
	int error;

	/* An opaque window has none. */
	if (!w->style.glass)
		return;

	/* The view's panels, in pixels. */
	count = hosts_view_panels((int)w->logical_width, (int)w->logical_height, panels, HOSTS_PANELS);
	for (index = 0U; index < count; index++) {
		panels[index].x = hosts_pixel(panels[index].x, w->scale);
		panels[index].y = hosts_pixel(panels[index].y, w->scale);
		panels[index].width = hosts_pixel(panels[index].width, w->scale);
		panels[index].height = hosts_pixel(panels[index].height, w->scale);
		panels[index].radius = hosts_pixel(panels[index].radius, w->scale);
	}

	/* A compositor that refuses the glass leaves the window opaque. */
	error = kl_window_set_glass(w->window, panels, count);
	if (error != 0) {
		w->style.glass = 0;
		w->dirty = 1;
	}
}

/* Shows the frame, by its parts alone when it was drawn so. */
static void
hosts_present(
	struct rdp_hosts_window *w,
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

	/* Whether no buffer was free. */
	w->present_busy = 0;
	if (error == EBUSY)
		w->present_busy = 1;

	/* The frame is drawn again when one is. */
	if (w->present_busy)
		w->dirty = 1;
}

/* Does what the view was told. */
static void
hosts_act(
	struct rdp_hosts_window *w,
	enum hosts_action action)
{
	int closed;

	/* Each choice; the window is drawn again after it, unless it closed. */
	switch (action) {
	case HOSTS_ACTION_CONNECT:
		hosts_connect(w);
		break;
	case HOSTS_ACTION_SAVE:
		closed = hosts_save(w);
		if (closed != 0)
			return;

		/* The connection window is opened. */
		break;
	case HOSTS_ACTION_DELETE:
		hosts_delete(w);
		break;
	case HOSTS_ACTION_CLOSE:
		rdp_hosts_window_close(w->app);
		return;
	case HOSTS_ACTION_NONE:
		return;
	}

	/* The view changed. */
	w->dirty = 1;
}

/* Opens a connection window with the fields' connection, then erases the password here. */
static void
hosts_connect(
	struct rdp_hosts_window *w)
{
	struct rdp_host_entry entry;
	char number[16];
	int error;

	/* The fields, or the line that says what is wrong with them. */
	error = hosts_view_entry(&w->view, &entry);
	if (error != 0) {
		OPENSSL_cleanse(&entry, sizeof(entry));
		return;
	}

	/* A new or unsized connection takes the default size. */
	if (entry.width == 0U)
		entry.width = HOSTS_REMOTE_WIDTH;

	/* The height, likewise. */
	if (entry.height == 0U)
		entry.height = HOSTS_REMOTE_HEIGHT;

	/* The connection window takes its own copy. */
	error = rdp_session_window_open(w->app, &entry);
	OPENSSL_cleanse(&entry, sizeof(entry));
	if (error == EBUSY) {
		(void)snprintf(number, sizeof(number), "%u", RDP_SESSIONS_MAX);
		(void)kl_tr_format(w->view.message, sizeof(w->view.message), kl_tr("Up to {1} connections can be open at once."), number, (const char *)NULL);
		return;
	}

	/* Any other failure is shown in the window. */
	if (error != 0) {
		hosts_report(w, kl_tr("The connection could not be opened: {1}"), error);
		return;
	}

	/* The password is the connection window's now. */
	hosts_view_wipe_password(&w->view);
}

/*
 * Writes the fields' connection into the file, in place of the one shown or at
 * the end.  Returns 1 when the window was closed after saving, else 0.
 */
static int
hosts_save(
	struct rdp_hosts_window *w)
{
	struct rdp_host_list list;
	struct rdp_host_entry entry;
	enum hosts_action action;
	long index;
	int error;

	/* The fields, without the password, which is not saved. */
	error = hosts_view_entry(&w->view, &entry);
	OPENSSL_cleanse(entry.password, sizeof(entry.password));
	if (error != 0)
		return 0;

	/* The file as it is now. */
	error = rdp_store_hosts_load(w->app->folder, &list);
	if (error != 0 || list.dropped != 0U) {
		hosts_read_report(w, error, &list);
		return 0;
	}

	/* The connection shown, as it was read; one no longer there is added again. */
	index = -1;
	if (w->view.selected >= 0)
		index = hosts_find(&list, &w->view.list.entries[w->view.selected]);

	/* A connection not in the file is added at the end. */
	if (index < 0) {
		if (list.count >= RDP_HOSTS_MAX) {
			(void)snprintf(w->view.message, sizeof(w->view.message), "%s", kl_tr("The list of connections is full."));
			return 0;
		}

		/* Takes the next place. */
		index = (long)list.count;
		list.count++;
	}

	/* Puts the fields' connection there. */
	list.entries[index] = entry;

	/* Writes it, and shows what was written. */
	error = rdp_store_hosts_save(w->app->folder, &list);
	if (error != 0) {
		hosts_report(w, kl_tr("The connections could not be saved: {1}"), error);
		return 0;
	}

	/* The view takes the list as written. */
	action = hosts_view_saved(&w->view, &list, index);
	if (action == HOSTS_ACTION_CLOSE) {
		rdp_hosts_window_close(w->app);
		return 1;
	}

	/* Succeeded: the window remains open with the saved list. */
	return 0;
}

/* Takes the connection shown out of the file. */
static void
hosts_delete(
	struct rdp_hosts_window *w)
{
	struct rdp_host_list list;
	size_t after;
	long index;
	int error;

	/* A new connection is not in the file. */
	if (w->view.selected < 0)
		return;

	/* The file as it is now. */
	error = rdp_store_hosts_load(w->app->folder, &list);
	if (error != 0 || list.dropped != 0U) {
		hosts_read_report(w, error, &list);
		return;
	}

	/* The connection shown, as it was read; one already gone needs no writing. */
	index = hosts_find(&list, &w->view.list.entries[w->view.selected]);
	if (index >= 0) {
		after = (size_t)list.count - (size_t)index - 1U;
		memmove(&list.entries[index], &list.entries[index + 1], after * sizeof(list.entries[0]));
		list.count--;
		error = rdp_store_hosts_save(w->app->folder, &list);
		if (error != 0) {
			hosts_report(w, kl_tr("The connections could not be saved: {1}"), error);
			return;
		}
	}

	/* The view shows what remains. */
	hosts_view_deleted(&w->view, &list);
}

/* When the file cannot be read, or holds more than the list keeps, says so and stops writing it. */
static void
hosts_read_report(
	struct rdp_hosts_window *w,
	int error,
	const struct rdp_host_list *list)
{
	/* A file that could not be read. */
	if (error != 0) {
		w->view.locked = 1;
		hosts_report(w, kl_tr("The connections could not be read: {1}"), error);
		return;
	}

	/* A file with more than the list keeps would lose some when written. */
	if (list->dropped != 0U) {
		w->view.locked = 1;
		(void)snprintf(w->view.message, sizeof(w->view.message), "%s", kl_tr("The list has more connections than this program can keep, so it cannot be changed."));
	}
}

/* Puts words about an error, with its name, on the view's line. */
static void
hosts_report(
	struct rdp_hosts_window *w,
	const char *words,
	int error)
{
	const char *reason;

	/* The error's own words go into the line. */
	reason = strerror(error);
	(void)kl_tr_format(w->view.message, sizeof(w->view.message), words, reason, (const char *)NULL);
	w->dirty = 1;
}

/* Finds the connection of the list that is the same as entry, or -1. */
static long
hosts_find(
	const struct rdp_host_list *list,
	const struct rdp_host_entry *entry)
{
	const struct rdp_host_entry *one;
	unsigned index;
	int differ;

	/* Every saved part but the password, which no file holds. */
	for (index = 0U; index < list->count; index++) {
		one = &list->entries[index];
		differ = strcmp(one->name, entry->name);
		if (differ != 0)
			continue;

		/* The address. */
		differ = strcmp(one->host_name, entry->host_name);
		if (differ != 0)
			continue;

		/* The user. */
		differ = strcmp(one->user, entry->user);
		if (differ != 0)
			continue;

		/* The domain. */
		differ = strcmp(one->domain, entry->domain);
		if (differ != 0)
			continue;

		/* The port and the size. */
		if (one->port == entry->port && one->width == entry->width && one->height == entry->height)
			return (long)index;
	}

	/* Succeeded: none is the same. */
	return -1;
}

/* Turns a place in pixels into units at the window's scale. */
static double
hosts_units(
	unsigned scale,
	double pixels)
{
	/* At 100 % the pixels are the units. */
	if (scale == 0U || scale == KL_SCALE_BASE)
		return pixels;

	/* Scales by the window's scale. */
	return pixels * (double)KL_SCALE_BASE / (double)scale;
}

/* Turns a length in units into pixels at the window's scale. */
static int
hosts_pixel(
	int units,
	unsigned scale)
{
	/* At 100 % the units are the pixels. */
	if (scale == 0U || scale == KL_SCALE_BASE)
		return units;

	/* Scales and rounds to the nearest pixel. */
	return (units * (int)scale + (int)KL_SCALE_BASE / 2) / (int)KL_SCALE_BASE;
}
