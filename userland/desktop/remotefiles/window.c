/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The window of Remote Files (window.h): its application, window and frames
 * (on glass where the compositor has it), its input, the client of the
 * daemon (client.h), and what the view asks for (act.h).
 *
 * One thread does everything.  The client's thread only posts an event to the
 * application, which wakes the loop; each turn takes what the daemon said,
 * then draws what changed.  A second start of the program hands over to the
 * window that runs, which shows the server that waits for the user and comes
 * to the front.
 */

#include "userland/desktop/remotefiles/window.h"

#include "userland/desktop/panes/panes.h"
#include "userland/desktop/paths.h"
#include "userland/desktop/remotefiles/act.h"
#include "userland/desktop/remotefiles/client.h"
#include "userland/desktop/remotefiles/view.h"

#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>

/* The program's name, to the desktop, its settings and its words. */
#define WINDOW_NAME		"remotefiles"

/* The window's size at 100 %, and the wait between moving frames. */
#define WINDOW_WIDTH		860U
#define WINDOW_HEIGHT		560U
#define WINDOW_MOVING_MS	10

/* The glass panels of the view. */
#define WINDOW_PANELS		2U

/* The key N, which with Ctrl starts a new server and is taken once for a press. */
#define WINDOW_KEY_N		49U

/* The code of the event the client's thread posts. */
#define WINDOW_POST_CLIENT	1U

/*
 * The window: the application and its window, the frames' pixels, the view,
 * what it asked for, the client of the daemon, and whether a frame is due.
 */
struct rf_window {
	struct kl_app *app;
	struct kl_instance *instance;
	struct kl_window *window;
	struct kl_ui *ui;
	struct kl_canvas canvas;
	int canvas_made;
	struct kl_style style;
	struct kl_text text;
	struct rf_view *view;
	struct rf_act *act;
	struct rf_client *client;
	uint32_t *pixels;
	uint32_t width;
	uint32_t height;
	uint32_t logical_width;
	uint32_t logical_height;
	unsigned scale;
	unsigned buttons_held;
	int dirty;
	int lit_changed;		/* Only the widget under the pointer changed. */
	int moving;
	int resized;
	int present_busy;		/* The last frame was not shown: the compositor read every buffer. */
	int glass_decided;
	int closing;			/* The window may go. */
	int first_choice_due;		/* The server shown first is chosen again once the daemon's list is in. */
	int64_t wake_ms;		/* When the client wants its next step, INT64_MAX for no time. */
};

static int window_start(struct rf_window *w, int *status);
static int window_open(struct rf_window *w);
static int window_run(struct rf_window *w);
static void window_end(struct rf_window *w);
static void window_notify(void *context);
static void window_step(struct rf_window *w);
static void window_event(struct rf_window *w, const struct kl_app_event *event);
static void window_handed_over(struct rf_window *w);
static void window_language(struct rf_window *w, const char *language);
static void window_input(struct rf_window *w, const struct kl_window_event *event);
static void window_key(struct rf_window *w, const struct kl_window_event *event);
static void window_draw(struct rf_window *w);
static void window_frame(struct rf_window *w, uint64_t now_us);
static void window_keys(struct rf_window *w, uint64_t now_us);
static void window_agreed(struct rf_window *w);
static void window_do(struct rf_window *w, const struct rf_view_wish *wish);
static void window_pane_flags(struct rf_window *w, unsigned flags);
static void window_resize(struct rf_window *w);
static void window_glass(struct rf_window *w);
static void window_present(struct rf_window *w, const struct kl_rect *parts, unsigned count);
static int window_wait(const struct rf_window *w, uint64_t now_us);
static int window_wait_least(int first, int second);
static int64_t window_now_ms(void);
static double window_units(unsigned scale, double pixels);
static int window_pixel(int units, unsigned scale);

/*
 * Runs the window until it closes.  Returns the exit status, or -1 when there
 * is no desktop to show a window on.
 */
int
rf_window_main(void)
{
	struct rf_window *w;
	struct rlimit limit;
	int started;
	int status;

	/* A password typed here leaves no core, and a closed socket is an error. */
	limit.rlim_cur = 0;
	limit.rlim_max = 0;
	(void)setrlimit(RLIMIT_CORE, &limit);
	(void)signal(SIGPIPE, SIG_IGN);

	/* The window's state is large, as it holds the text's faces. */
	w = calloc(1U, sizeof(*w));
	if (w == NULL) {
		fprintf(stderr, "remotefiles: %s\n", strerror(ENOMEM));
		return 1;
	}

	/* Opens it, then runs it; a start handed over ends at once. */
	status = 0;
	started = window_start(w, &status);
	if (started)
		status = window_run(w);
	window_end(w);
	free(w);

	/* Succeeded, or not as the status says. */
	return status;
}

/*
 * Makes this the window that runs, or hands over to the one that does.
 * Returns 1 when the loop is to run, else 0 with *status set.
 */
static int
window_start(
	struct rf_window *w,
	int *status)
{
	struct kl_app_options options;
	int error;

	/* A window that runs takes this start; without the socket this one runs on its own. */
	error = kl_instance_open(WINDOW_NAME, "show", &w->instance);
	if (error == 0 && w->instance == NULL) {
		*status = 0;
		return 0;
	}
	if (error != 0)
		w->instance = NULL;

	/* The desktop; without one the command answers. */
	memset(&options, 0, sizeof(options));
	options.application = WINDOW_NAME;
	w->app = kl_app_open(&options);
	if (w->app == NULL) {
		*status = -1;
		return 0;
	}

	/* The later starts come as the application's events. */
	if (w->instance != NULL) {
		error = kl_instance_bind(w->instance, w->app);
		if (error != 0)
			fprintf(stderr, "remotefiles: a second start cannot be heard: %s\n", strerror(error));
	}

	/* The window and all it shows. */
	error = window_open(w);
	if (error != 0) {
		fprintf(stderr, "remotefiles: the window could not be opened: %s\n", strerror(error));
		*status = 1;
		return 0;
	}

	/* Succeeded: the loop runs. */
	return 1;
}

/* Opens the words, the fonts, the view, the client and the window.  0 or an errno value. */
static int
window_open(
	struct rf_window *w)
{
	struct kl_window_options options;
	int error;

	/* The words in the display language. */
	(void)kl_tr_open(WINDOW_NAME, kl_app_language(w->app));

	/* The fonts; without them the view shows no words. */
	error = kl_text_open(&w->text, KEILAND_DATADIR "/fonts/keiland.ttf", KEILAND_DATADIR "/fonts/keiland-fallback.ttf");
	if (error != 0)
		fprintf(stderr, "remotefiles: the fonts could not be read\n");

	/* The view, what it asks for, and the client of the daemon. */
	error = rf_view_open(&w->view);
	if (error != 0)
		return error;
	error = rf_act_open(w->app, &w->act);
	if (error != 0)
		return error;
	error = rf_client_open(WINDOW_NAME, "", window_notify, w->app, &w->client);
	if (error != 0)
		return error;

	/* The widgets' input. */
	w->ui = kl_ui_create();
	if (w->ui == NULL)
		return ENOMEM;

	/* The window, drawn at the compositor's scale and paced by it. */
	memset(&options, 0, sizeof(options));
	options.application = WINDOW_NAME;
	options.title = kl_tr("Remote Files");
	options.width = WINDOW_WIDTH;
	options.height = WINDOW_HEIGHT;
	options.present = KL_PRESENT_VULKAN;
	errno = 0;
	w->window = kl_app_window_create(w->app, &options);
	if (w->window == NULL) {
		if (errno != 0)
			return errno;
		return EIO;
	}
	(void)kl_window_follow_scale(w->window);
	w->scale = kl_window_scale(w->window);
	if (w->scale == 0U)
		w->scale = KL_SCALE_BASE;
	kl_ui_set_scale(w->ui, w->scale);
	(void)kl_window_set_pacing(w->window, KL_PACING_MOTION | KL_PACING_FRAME, 0U);

	/* The style, the panels' widths the user chose, and the first frame's pixels. */
	w->style.text = &w->text;
	w->style.theme = kl_theme_default();
	pn_keep_load(rf_view_panes(w->view), WINDOW_NAME);
	window_resize(w);
	if (w->pixels == NULL)
		return ENOMEM;

	/* The server shown first, chosen again once the daemon tells where each stands. */
	rf_view_show_waiting(w->view, w->client);
	w->first_choice_due = 1;
	w->wake_ms = INT64_MAX;
	w->dirty = 1;

	/* Succeeded: the window is drawn next. */
	return 0;
}

/* Runs the loop until the window closes; returns the exit status. */
static int
window_run(
	struct rf_window *w)
{
	struct kl_app_event event;
	uint64_t now;
	int timeout;
	int taken;
	int error;

	/* Each turn: what the daemon said, a frame when something changed, then the input. */
	for (;;) {
		window_step(w);
		window_draw(w);
		if (w->closing)
			return 0;

		/* Waits for the desktop, the daemon or the time something is due. */
		now = kl_clock_us();
		timeout = window_wait(w, now);
		error = kl_app_dispatch(w->app, timeout);
		if (error != 0)
			return 1;

		/* The window's input and the application's events. */
		for (;;) {
			taken = kl_app_take(w->app, &event);
			if (!taken)
				break;
			window_event(w, &event);
		}
	}
}

/* Saves the panels' widths and lets go of everything, the client before the application its thread posts to. */
static void
window_end(
	struct rf_window *w)
{
	/* The widths the user chose. */
	if (w->view != NULL)
		(void)pn_keep_save(rf_view_panes(w->view), WINDOW_NAME, kl_clock_us(), 1);

	/* The view wipes its secrets. */
	rf_view_close(w->view);
	rf_act_close(w->act);
	rf_client_close(w->client);

	/* The window and its drawing. */
	if (w->window != NULL)
		kl_window_close(w->window);
	if (w->ui != NULL)
		kl_ui_destroy(w->ui);
	if (w->canvas_made)
		kl_canvas_release(&w->canvas);
	free(w->pixels);
	kl_text_close(&w->text);
	kl_instance_close(w->instance);
	if (w->app != NULL)
		kl_app_close(w->app);
}

/* Called from the client's thread: wakes the loop. */
static void
window_notify(
	void *context)
{
	struct kl_app *app;

	/* The loop steps the client when it wakes. */
	app = (struct kl_app *)context;
	(void)kl_app_post(app, WINDOW_POST_CLIENT, NULL);
}

/* Takes what the daemon said and moves on what is timed. */
static void
window_step(
	struct rf_window *w)
{
	struct pn_panes *panes;
	enum rf_client_state state;
	uint64_t now_us;
	int64_t now_ms;
	int64_t wake;
	unsigned changed;
	unsigned flags;
	unsigned cursor;
	int left;

	/* The client, and when it wants its next step. */
	now_ms = window_now_ms();
	wake = INT64_MAX;
	changed = rf_client_step(w->client, now_ms, &wake);
	w->wake_ms = wake;
	if (changed != 0U)
		w->dirty = 1;
	rf_act_step(w->act, w->view, w->client, changed);

	/* The daemon's first list tells which server waits for the user. */
	state = rf_client_state(w->client);
	if (w->first_choice_due && state == RF_CLIENT_READY && (changed & RF_CLIENT_CHANGED_SERVERS) != 0U) {
		w->first_choice_due = 0;
		rf_view_show_waiting(w->view, w->client);
		w->dirty = 1;
	}

	/* The panels' timers, and the pointer's shape over their gap. */
	panes = rf_view_panes(w->view);
	now_us = kl_clock_us();
	flags = pn_tick(panes, w->ui, now_us);
	window_pane_flags(w, flags);
	cursor = pn_cursor(panes);
	(void)kl_window_set_cursor(w->window, cursor);
	(void)pn_keep_save(panes, WINDOW_NAME, now_us, 0);

	/* A close that waited for the form's answer. */
	left = rf_view_left(w->view);
	if (left)
		w->closing = 1;
}

/* One event of the application. */
static void
window_event(
	struct rf_window *w,
	const struct kl_app_event *event)
{
	/* Each kind; the client's posts are taken by the step. */
	switch (event->kind) {
	case KL_APP_WINDOW:
		if (event->window == w->window)
			window_input(w, &event->input);
		break;
	case KL_APP_INSTANCE:
		window_handed_over(w);
		break;
	case KL_APP_THEME:
		w->dirty = 1;
		break;
	case KL_APP_LANGUAGE:
		window_language(w, event->language);
		break;
	default:
		break;
	}
}

/* Takes the later starts: the server that waits for the user, and the window to the front. */
static void
window_handed_over(
	struct rf_window *w)
{
	char request[KL_INSTANCE_REQUEST_MAX];
	char token[KL_ACTIVATION_TOKEN_MAX];
	int taken;

	/* Each start that handed over. */
	for (;;) {
		taken = kl_instance_take(w->instance, request, sizeof(request), token, sizeof(token));
		if (taken == 0)
			break;
		rf_view_show_waiting(w->view, w->client);

		/* The window to the front, when the start had a token. */
		if (token[0] != '\0')
			(void)kl_activate(kl_window_display(w->window), kl_window_surface(w->window), token);
		w->dirty = 1;
	}
}

/* Takes the new language's words. */
static void
window_language(
	struct rf_window *w,
	const char *language)
{
	/* The catalog, the title and a new frame. */
	(void)kl_tr_open(WINDOW_NAME, language);
	kl_window_set_title(w->window, kl_tr("Remote Files"));
	w->dirty = 1;
}

/* One input of the window: the panels' gap first, then the widgets. */
static void
window_input(
	struct rf_window *w,
	const struct kl_window_event *event)
{
	struct pn_panes *panes;
	unsigned flags;
	int redraw;
	int may;

	/* A press, a key or a touch of the user's ends the first choice's wait. */
	if (event->kind == KL_WINDOW_BUTTON ||
	    event->kind == KL_WINDOW_KEY ||
	    event->kind == KL_WINDOW_TOUCH_DOWN)
		w->first_choice_due = 0;

	/* The gap between the panels takes its drags. */
	panes = rf_view_panes(w->view);
	flags = pn_input(panes, w->ui, event, w->scale);
	window_pane_flags(w, flags);
	if ((flags & PN_TOOK) != 0U)
		return;

	/* Any input but a motion or the pointer's leaving may change what is shown. */
	if (event->kind != KL_WINDOW_MOTION && event->kind != KL_WINDOW_LEAVE)
		w->dirty = 1;

	/* Each kind of input. */
	switch (event->kind) {
	case KL_WINDOW_MOTION:
		/* A drag draws everything; another widget under the pointer only its part. */
		redraw = kl_ui_pointer_motion(w->ui, window_units(w->scale, event->x), window_units(w->scale, event->y));
		if (w->buttons_held != 0U)
			w->dirty = 1;
		else if (redraw)
			w->lit_changed = 1;
		break;
	case KL_WINDOW_LEAVE:
		redraw = kl_ui_pointer_leave(w->ui);
		if (redraw)
			w->lit_changed = 1;
		break;
	case KL_WINDOW_BUTTON:
		/* The buttons held, for the motions of a drag. */
		if (event->pressed)
			w->buttons_held++;
		else if (w->buttons_held != 0U)
			w->buttons_held--;
		(void)kl_ui_window_input(w->ui, event);
		break;
	case KL_WINDOW_KEY:
		window_key(w, event);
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
		/* A form with changes is asked about first; the connections stay. */
		may = rf_view_leave(w->view);
		if (may)
			w->closing = 1;
		break;
	default:
		(void)kl_ui_window_input(w->ui, event);
		break;
	}
}

/* A key, to the widgets; a held one opens, connects, removes and leaves nothing again. */
static void
window_key(
	struct rf_window *w,
	const struct kl_window_event *event)
{
	/* One press does these once. */
	if (event->pressed && event->repeated) {
		if (event->code == KL_KEY_ENTER ||
		    event->code == KL_KEY_KPENTER ||
		    event->code == KL_KEY_DELETE ||
		    event->code == KL_KEY_ESC)
			return;
		if (event->code == WINDOW_KEY_N && (event->modifiers & KL_MOD_CTRL) != 0U)
			return;
	}

	/* Every other key is the widgets'; those none takes come after the frame. */
	(void)kl_ui_window_input(w->ui, event);
}

/* Draws the window when something changed, once the compositor took the last frame. */
static void
window_draw(
	struct rf_window *w)
{
	uint64_t now;
	int pace;

	/* A window that goes draws no more. */
	if (w->closing)
		return;

	/* A new size first. */
	if (w->resized) {
		w->resized = 0;
		window_resize(w);
	}

	/* Nothing changed, or nothing to draw into. */
	if (!w->dirty && !w->moving && !w->lit_changed)
		return;
	if (w->pixels == NULL)
		return;

	/* A frame once the compositor took the last one. */
	now = kl_clock_us();
	pace = kl_window_frame_wait(w->window, now);
	if (pace != 0)
		return;
	window_frame(w, now);
}

/* Draws and shows one frame, then carries out what was chosen in it. */
static void
window_frame(
	struct rf_window *w,
	uint64_t now_us)
{
	struct kl_rect parts[KL_FRAME_PARTS_MAX];
	struct rf_draw draw;
	struct rf_view_wish wish;
	struct rf_view_wish chosen;
	uint64_t ended_us;
	unsigned count;
	unsigned index;
	int whole;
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

	/* The whole view, or each part in turn with the rest keeping the last frame's pixels. */
	memset(&draw, 0, sizeof(draw));
	draw.ui = w->ui;
	draw.style = &w->style;
	draw.now_us = now_us;
	draw.card = rf_view_card(w->view);
	memset(&chosen, 0, sizeof(chosen));
	if (count == 0U) {
		rf_view_draw(w->view, &draw, w->client, (int)w->logical_width, (int)w->logical_height, &chosen);
	}
	for (index = 0U; index < count; index++) {
		kl_canvas_clip_push(&w->canvas, &parts[index]);
		rf_view_draw(w->view, &draw, w->client, (int)w->logical_width, (int)w->logical_height, &wish);
		kl_canvas_clip_pop(&w->canvas);
		if (wish.action != RF_VIEW_NOTHING)
			chosen = wish;
	}
	w->moving = draw.again;

	/* The text input for the field with the keyboard, the glass, and the frame shown. */
	kl_ui_window_text(w->ui, w->window);
	window_glass(w);
	window_present(w, parts, count);

	/* The panels learn how long the frame took. */
	whole = 0;
	if (count == 0U)
		whole = 1;
	ended_us = kl_clock_us();
	pn_drawn(rf_view_panes(w->view), now_us, ended_us, whole);

	/* What was chosen, the keys no widget took, and what was agreed to. */
	window_do(w, &chosen);
	window_keys(w, now_us);
	window_agreed(w);
}

/* Gives the keys no widget took to the panels' gap, then to the view. */
static void
window_keys(
	struct rf_window *w,
	uint64_t now_us)
{
	struct kl_event event;
	struct rf_view_wish wish;
	unsigned flags;
	int taken;
	int took;

	/* Each event no widget took. */
	for (;;) {
		taken = kl_ui_take(w->ui, &event);
		if (!taken)
			break;
		if (event.kind != KL_EVENT_KEY)
			continue;

		/* The focused gap's arrows move it. */
		flags = pn_key(rf_view_panes(w->view), w->ui, &event, now_us);
		window_pane_flags(w, flags);
		if ((flags & PN_TOOK) != 0U)
			continue;

		/* The view's keys. */
		took = rf_view_key(w->view, w->client, &event, &wish);
		if (!took)
			continue;
		w->dirty = 1;
		window_do(w, &wish);
	}
}

/* Carries out what the user agreed to in a question. */
static void
window_agreed(
	struct rf_window *w)
{
	enum rf_view_asking asked;
	char id[RF_SERVER_ID_SIZE];
	int agreed;

	/* Nothing agreed to. */
	agreed = rf_view_agreed(w->view, &asked, id);
	if (!agreed)
		return;
	rf_act_sure(w->act, w->view, w->client, asked, id);
	w->dirty = 1;
}

/* Carries out a choice, after which the window is drawn again. */
static void
window_do(
	struct rf_window *w,
	const struct rf_view_wish *wish)
{
	/* Nothing chosen. */
	if (wish->action == RF_VIEW_NOTHING)
		return;
	rf_act_do(w->act, w->view, w->client, wish, w->window);
	w->dirty = 1;
}

/* Draws what the panels' input or timers asked. */
static void
window_pane_flags(
	struct rf_window *w,
	unsigned flags)
{
	/* The whole window when the widths change, else the part told. */
	if ((flags & PN_WHOLE) != 0U)
		w->dirty = 1;
	if ((flags & PN_PART) != 0U)
		w->lit_changed = 1;
}

/* Takes the window's size: the presenter's pixels and the canvas on them. */
static void
window_resize(
	struct rf_window *w)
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

/* Sets the frame's glass under the cards; a compositor without it leaves the window opaque from the next frame. */
static void
window_glass(
	struct rf_window *w)
{
	struct kl_glass_panel panels[WINDOW_PANELS];
	size_t count;
	size_t index;
	int error;

	/* An opaque window has none. */
	if (!w->style.glass)
		return;

	/* The view's cards, in pixels. */
	count = rf_view_panels(w->view, (int)w->logical_width, (int)w->logical_height, panels, WINDOW_PANELS);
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

/* Shows the frame, by its parts alone when it was drawn so. */
static void
window_present(
	struct rf_window *w,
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
	w->present_busy = 0;
	if (error == EBUSY) {
		w->present_busy = 1;
		w->dirty = 1;
	}
}

/* Tells how long the loop may wait for the desktop (ms), -1 for until something comes. */
static int
window_wait(
	const struct rf_window *w,
	uint64_t now_us)
{
	struct pn_panes *panes;
	int64_t now_ms;
	int64_t left;
	int client;
	int pane;
	int frame;
	int pace;
	int wait;

	/* A new size is taken at once. */
	if (w->resized)
		return 0;

	/* The client's next step. */
	client = -1;
	if (w->wake_ms != INT64_MAX) {
		now_ms = window_now_ms();
		left = w->wake_ms - now_ms;
		if (left < 0)
			left = 0;
		if (left > INT32_MAX)
			left = INT32_MAX;
		client = (int)left;
	}

	/* The panels' delayed save or redraw. */
	panes = rf_view_panes(w->view);
	pane = pn_wait(panes, now_us);

	/* A frame: the compositor's answer first, then at once, or a moving frame's time. */
	frame = -1;
	if (w->pixels != NULL && (w->dirty || w->moving || w->lit_changed)) {
		pace = kl_window_frame_wait(w->window, now_us);
		if (pace != 0) {
			frame = pace;
		} else if (!w->present_busy && (w->dirty || w->lit_changed)) {
			frame = 0;
		} else {
			frame = WINDOW_MOVING_MS;
		}
	}

	/* The soonest of them. */
	wait = window_wait_least(client, pane);
	wait = window_wait_least(wait, frame);

	/* Succeeded: how long to wait. */
	return wait;
}

/* Gives the sooner of two waits, -1 being no time at all. */
static int
window_wait_least(
	int first,
	int second)
{
	/* A wait that never ends gives way to any other. */
	if (first < 0)
		return second;
	if (second < 0)
		return first;
	if (second < first)
		return second;

	/* Succeeded: the first is sooner. */
	return first;
}

/* The monotonic clock in milliseconds. */
static int64_t
window_now_ms(void)
{
	struct timespec now;
	int error;

	/* The time the client counts in. */
	error = clock_gettime(CLOCK_MONOTONIC, &now);
	if (error != 0)
		return 0;

	/* Succeeded: in milliseconds. */
	return (int64_t)now.tv_sec * 1000 + (int64_t)now.tv_nsec / 1000000;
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

	/* Succeeded: the units. */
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
