/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The window of browser: a window of libkeiland's application (kl_app; its
 * own xdg-shell toplevel and seat before), whose surface the drawing thread
 * draws on with its own Vulkan (KL_PRESENT_NONE).  The application waits for
 * the compositor; the view's wake, called from the view's threads, and the
 * drawing thread's post an event to the application (kl_app_post), which ends
 * the wait.
 *
 * The application queues the window's input; this file turns it into the
 * shell_event values the main loop reads: the pointer's moves (the last of a
 * run of moves stands for them all), buttons, wheel and leaving, the keys
 * pressed, repeated and let go (a held key repeats within kl_app_dispatch,
 * after a release read with it), and the keyboard's focus coming and going.
 * The desktop's appearance and language changing are noted for the main loop
 * (shell_app_news).  The fingers and a touch pad's scrolling are queued for
 * touch.c, and what is done with the titlebar's controls goes to the titlebar
 * (titlebar.c).
 */

#include "shell/internal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * How the distance of a scroll that is not a wheel's (a touch pad's, or a
 * continuous one) is scaled: libkeiland gives 4 pixels for each of the
 * compositor's scroll units, the browser scrolls 3.
 */
#define WINDOW_SCROLL_UNIT	4.0
#define WINDOW_SCROLL_SCALE	3

/*
 * How a wheel's distance is scaled: libkeiland gives 60 pixels a notch on
 * every backend (the compositor's 15 units of 4 pixels, or a notch of the
 * usual 3 lines), and the page scrolls 100 pixels a notch (other browsers'
 * 100/3 pixels a line).
 */
#define WINDOW_WHEEL_NOTCH	60.0
#define WINDOW_WHEEL_PIXELS	100.0

static void window_event(struct shell_window *window, const struct kl_window_event *input);
static void window_button(struct shell_window *window, const struct kl_window_event *input);
static void window_axis(struct shell_window *window, const struct kl_window_event *input);
static int window_wheel_pixels(double *rest, double distance, int wheel);
static void window_key(struct shell_window *window, const struct kl_window_event *input);
static void window_focus(struct shell_window *window, const struct kl_window_event *input);
static void window_text(struct shell_window *window, int type, const struct kl_window_event *input);
static struct shell_event *window_push(struct shell_window *window, int type);
static void window_open(struct shell_window *window, const struct kl_window_event *input);
static void window_push_motion(struct shell_window *window);
static void window_drag(struct shell_window *window, const struct kl_window_event *input, int type);
static void window_pad_push(struct shell_window *window, unsigned type, const struct kl_window_event *input);
static void window_touch_push(struct shell_window *window, unsigned type, const struct kl_window_event *input);
static uint32_t window_modifiers(unsigned modifiers);

/*
 * Connects to the compositor: the application the windows will be made on
 * (it knows the program's data directory too).
 *
 * Returns 0, or -1 with errno set.
 */
int
shell_app_open(
	struct kl_app **app,
	const char *display)
{
	struct kl_app_options app_options;

	/* The application: the connection to the compositor. */
	memset(&app_options, 0, sizeof(app_options));
	app_options.display = display;
	app_options.application = SHELL_APPLICATION_ID;
	*app = kl_app_open(&app_options);
	if (*app == NULL)
		return -1;

	/* Succeeded: the application is open. */
	return 0;
}

/*
 * Makes a toplevel window of the application: a size with a title, shown
 * with a way (KL_PRESENT_NONE for the presenter's own Vulkan,
 * KL_PRESENT_SHM for the CPU presenter).  The window borrows the
 * application, whose events the program's dispatch hands to the windows
 * (the first configure too).
 *
 * Returns 0 once the window is made, or -1 with errno set.
 */
int
shell_window_open(
	struct shell_window *window,
	struct kl_app *app,
	uint32_t width,
	uint32_t height,
	const char *title,
	unsigned present)
{
	struct kl_window_options options;

	/* The application is the program's, which the window borrows. */
	window->app = app;

	/* Its window, the size asked for until the compositor gives one. */
	memset(&options, 0, sizeof(options));
	options.title = title;
	options.width = width;
	options.height = height;
	options.present = present;
	window->kui = kl_app_window_create(window->app, &options);
	if (window->kui == NULL)
		return -1;

	/*
	 * The window is drawn at the system's scale from now on (the size, the
	 * input's places and the frames are in pixels; a system whose windows
	 * are at 100 % or follow the dpi already keeps it so).
	 */
	(void)kl_window_follow_scale(window->kui);

	/*
	 * A page's own drag may hold only types of its own, so the window
	 * hears a drag of any type; the drags no page takes are refused (a
	 * system without drops refuses every drag).
	 */
	(void)kl_window_accept_drops(window->kui, KL_DROP_ANY | KL_DROP_TEXT | KL_DROP_URIS);

	/* The window's size as the first configure left it, and its scale. */
	kl_window_size(window->kui, &window->width, &window->height);
	window->scale = kl_window_scale(window->kui);

	/* Succeeded: the window can be drawn into. */
	window->resized = 0;
	return 0;
}

/* Returns whether input of the window waits for the main loop (nothing is waited for then). */
int
shell_window_pending(
	const struct shell_window *window)
{
	return window->event_count != 0U || window->touch_count != 0U;
}

/*
 * Waits up to a timeout (milliseconds, -1 for ever; a held key's repeat
 * waits less) for the compositor's events and the view's wake, and takes
 * what happened: the window's input is given to the window it is for (found
 * with the program's function) for shell_window_take and the titlebar's for
 * the titlebar (a wake needs nothing more: the main loop runs the views
 * after each dispatch), and what concerns the whole program is noted in the
 * news.
 *
 * Returns 0, or -1 when the connection is broken.
 */
int
shell_app_dispatch(
	struct kl_app *app,
	int timeout,
	shell_window_find find,
	shell_window_other other,
	void *context,
	struct shell_latency *latency,
	struct shell_app_news *news)
{
	struct shell_window *window;
	struct kl_app_event event;
	int status;
	int taken;

	/* The compositor and the view's wake, together. */
	status = kl_app_dispatch(app, timeout);
	if (status != 0)
		return -1;

	/* What happened, in its order: the windows' input (the view's wakes carry nothing). */
	for (;;) {
		taken = kl_app_take(app, &event);
		if (taken == 0)
			break;

		/* The window's input; a window that is gone has none. */
		if (event.kind == KL_APP_WINDOW) {
			window = find(context, event.window);
			if (window != NULL)
				window_event(window, &event.input);
			else if (event.input.kind == KL_WINDOW_POST && event.input.code == SHELL_POST_OPEN)
				free(event.input.data);
			else if (other != NULL)
				other(context, event.window, &event.input);
		}

		/* The desktop's appearance changed: the main loop gives the views their scheme. */
		if (event.kind == KL_APP_THEME)
			news->themed = 1;

		/* The desktop's language changed: the main loop words the shell's question in it. */
		if (event.kind == KL_APP_LANGUAGE) {
			(void)snprintf(news->language, sizeof(news->language), "%s", event.language);
			news->languaged = 1;
		}

		/* The diagnostic clock's tick, timed as it is taken. */
		if (event.kind == KL_APP_POST && event.code == SHELL_POST_TICK && latency != NULL)
			shell_latency_take(latency);

		/* What was posted for a window that is closed: a start's URLs are freed, an acknowledgement is dropped. */
		if (event.kind == KL_APP_POST && event.code == SHELL_POST_OPEN)
			free(event.data);
	}

	/* Succeeded: the events so far have run. */
	return 0;
}

/*
 * Takes the oldest queued input; zero when there is none.
 */
int
shell_window_take(
	struct shell_window *window,
	struct shell_event *event)
{
	/* An empty queue. */
	if (window->event_count == 0U)
		return 0;

	/* The oldest input, and the queue moves on. */
	*event = window->events[window->event_first];
	window->event_first = (window->event_first + 1U) % SHELL_WINDOW_EVENTS;
	window->event_count--;

	/* Succeeded: one input taken. */
	return 1;
}

/*
 * Takes the input method's texts out of the queued inputs, which were for a
 * field the window no longer shows; the other inputs keep their order.
 */
void
shell_window_drop_text(
	struct shell_window *window)
{
	const struct shell_event *event;
	unsigned kept;
	unsigned index;
	unsigned from;
	unsigned to;

	/* Each input, moved up over the texts taken out before it. */
	kept = 0U;
	for (index = 0U; index < window->event_count; index++) {
		/* A text is left out, with what it holds. */
		from = (window->event_first + index) % SHELL_WINDOW_EVENTS;
		event = &window->events[from];
		if (event->type == SHELL_EVENT_TEXT_COMMIT || event->type == SHELL_EVENT_TEXT_PREEDIT || event->type == SHELL_EVENT_TEXT_DELETE) {
			free(event->data);
			continue;
		}

		/* Another input moves to its new place. */
		to = (window->event_first + kept) % SHELL_WINDOW_EVENTS;
		if (to != from)
			window->events[to] = *event;

		/* Kept. */
		kept++;
	}

	/* The queue holds the inputs kept. */
	window->event_count = kept;
}

/*
 * Changes the title the compositor shows.
 */
void
shell_window_title(
	struct shell_window *window,
	const char *title)
{
	/* The request, sent with the next dispatch. */
	kl_window_set_title(window->kui, title);
}

/*
 * Closes the window and keeps the application, which a window of another
 * way (shell_window_open) can be made on.  What the window had queued is
 * gone with it.
 */
void
shell_window_drop(
	struct shell_window *window)
{
	/* The window. */
	if (window->kui != NULL)
		kl_window_close(window->kui);
	window->kui = NULL;

	/* What it queued, its size and the titlebar and the menu that heard it. */
	window->width = 0U;
	window->height = 0U;
	window->resized = 0;
	window->closed = 0;
	window->close_wanted = 0;
	window->modifiers = 0U;
	window->titlebar = NULL;
	window->menu = NULL;
	window->event_first = 0U;
	window->event_count = 0U;
	window->touch_count = 0U;
}

/* Disconnects from the compositor, once no window of the application is left. */
void
shell_app_close(
	struct kl_app *app)
{
	/* The application and its connection. */
	if (app != NULL)
		kl_app_close(app);
}

/*
 * Returns a monotonic time in milliseconds.
 */
uint64_t
shell_clock(void)
{
	/* libkeiland's clock, in milliseconds. */
	return kl_clock_us() / 1000U;
}

/* Turns one input of the window into the shell's. */
static void
window_event(
	struct shell_window *window,
	const struct kl_window_event *input)
{
	/* Every input carries the modifiers held. */
	window->modifiers = window_modifiers(input->modifiers);

	/* What it is. */
	switch (input->kind) {
	case KL_WINDOW_MOTION:
		/* The place the buttons are pressed at, and the move. */
		window->pointer_x = (int)input->x;
		window->pointer_y = (int)input->y;
		window_push_motion(window);
		break;
	case KL_WINDOW_LEAVE:
		(void)window_push(window, SHELL_EVENT_LEAVE);
		break;
	case KL_WINDOW_BUTTON:
		window_button(window, input);
		break;
	case KL_WINDOW_AXIS:
		window_axis(window, input);
		break;
	case KL_WINDOW_AXIS_STOP:
		/* The touch pad's fingers lift: the page flies on. */
		window_pad_push(window, SHELL_TOUCH_PAD_STOP, input);
		break;
	case KL_WINDOW_KEY:
		window_key(window, input);
		break;
	case KL_WINDOW_DROP_ENTER:
		window_drag(window, input, SHELL_EVENT_DRAG_ENTER);
		break;
	case KL_WINDOW_DROP_MOTION:
		window_drag(window, input, SHELL_EVENT_DRAG_MOTION);
		break;
	case KL_WINDOW_DROP_LEAVE:
		window_drag(window, input, SHELL_EVENT_DRAG_LEAVE);
		break;
	case KL_WINDOW_DROP:
		window_drag(window, input, SHELL_EVENT_DRAG_DROP);
		break;
	case KL_WINDOW_DRAG_DONE:
		window_drag(window, input, SHELL_EVENT_DRAG_DONE);
		break;
	case KL_WINDOW_FOCUS:
		window_focus(window, input);
		break;
	case KL_WINDOW_SUSPENDED:
		/* The shell reads whether it is out of sight from the window; a full queue drops the word of the change. */
		(void)window_push(window, SHELL_EVENT_SUSPENDED);
		break;
	case KL_WINDOW_TEXT_COMMIT:
		window_text(window, SHELL_EVENT_TEXT_COMMIT, input);
		break;
	case KL_WINDOW_TEXT_PREEDIT:
		window_text(window, SHELL_EVENT_TEXT_PREEDIT, input);
		break;
	case KL_WINDOW_TEXT_DELETE:
		window_text(window, SHELL_EVENT_TEXT_DELETE, input);
		break;
	case KL_WINDOW_TOUCH_DOWN:
		window_touch_push(window, SHELL_TOUCH_DOWN, input);
		break;
	case KL_WINDOW_TOUCH_MOTION:
		window_touch_push(window, SHELL_TOUCH_MOTION, input);
		break;
	case KL_WINDOW_TOUCH_UP:
		window_touch_push(window, SHELL_TOUCH_UP, input);
		break;
	case KL_WINDOW_TOUCH_CANCEL:
		window_touch_push(window, SHELL_TOUCH_CANCEL, input);
		break;
	case KL_WINDOW_RESIZE:
		/* The size the compositor gave, drawn at from the next frame. */
		kl_window_size(window->kui, &window->width, &window->height);
		window->resized = 1;
		break;
	case KL_WINDOW_SCALE:
		/* The scale the window is drawn at changed: its screen's size in CSS pixels changes with it. */
		window->scale = input->code;
		window->resized = 1;
		break;
	case KL_WINDOW_CLOSE:
		/* The main loop takes the window down, asking first when it was the last and downloads still go. */
		window->closed = 1;
		window->close_wanted = 1;
		break;
	case KL_WINDOW_POST:
		/* The URLs a later start of the program handed over, for the main loop (a full queue drops them). */
		if (input->code == SHELL_POST_OPEN)
			window_open(window, input);

		/* The drawing thread's configure, acknowledged at once (it waits to present the first frame of its size). */
		if (input->code == SHELL_POST_ACK && window->render != NULL)
			shell_render_ack(window->render);
		break;
	case KL_WINDOW_PASTE:
		/* A paste a read of the view's asked for is over: the view is answered. */
		if (window->clipboard != NULL)
			shell_clipboard_paste(window->clipboard, window->kui, input->id, (int)input->code);
		break;
	case KL_WINDOW_VIDEO_CAPS:
		/* What the compositor can show under the window changed: the view is told. */
		if (window->video != NULL)
			shell_video_caps(window->video);
		break;
	case KL_WINDOW_ACTION:
	case KL_WINDOW_CONTROL_TEXT:
	case KL_WINDOW_CONTROL_DONE:
		/* What was chosen in the menu, for the main loop (menu.c): the menu's own actions are above the titlebar's. */
		if (input->kind == KL_WINDOW_ACTION && input->code >= SHELL_MENU_ACTION) {
			if (window->menu != NULL)
				shell_menu_post(window->menu, input);
			break;
		}

		/* A titlebar's control, an item of the menu that shares its action, or the location field's text and its end, for the main loop (titlebar.c). */
		if (window->titlebar != NULL)
			shell_titlebar_post(window->titlebar, input);
		break;
	default:
		break;
	}
}

/* A pointer button is pressed or let go, at the pointer's place. */
static void
window_button(
	struct shell_window *window,
	const struct kl_window_event *input)
{
	struct shell_event *event;

	/* The pointer's place. */
	window->pointer_x = (int)input->x;
	window->pointer_y = (int)input->y;

	/* The input; a full queue drops it. */
	event = window_push(window, SHELL_EVENT_BUTTON);
	if (event == NULL)
		return;

	/* The button and whether it went down. */
	event->button = input->code;
	event->pressed = 0;
	if (input->pressed)
		event->pressed = 1;
}

/* The wheel turns, or a touch pad's fingers scroll: scrolling in pixels, down or right. */
static void
window_axis(
	struct shell_window *window,
	const struct kl_window_event *input)
{
	struct shell_event *event;
	int pixels;
	int wheel;

	/* A touch pad's fingers scroll as fingers do, with libkeiland's scroller, unrounded, both ways (a move of no distance is their rest). */
	if (input->axis_source == KL_AXIS_SOURCE_FINGER) {
		window_pad_push(window, SHELL_TOUCH_PAD, input);
		return;
	}

	/* The vertical distance as a wheel's, scaled to the page's pixels (a wheel's notch is 100); what is less than a pixel is kept for the next turn (a turn the other way drops it). */
	wheel = input->axis_source == KL_AXIS_SOURCE_WHEEL;
	if (input->dy != 0.0) {
		pixels = window_wheel_pixels(&window->scroll_rest, input->dy, wheel);
		if (pixels != 0) {
			event = window_push(window, SHELL_EVENT_SCROLL);
			if (event == NULL)
				return;
			event->scroll = pixels;
		}
	}

	/* And the horizontal one. */
	if (input->dx != 0.0) {
		pixels = window_wheel_pixels(&window->scroll_rest_x, input->dx, wheel);
		if (pixels != 0) {
			event = window_push(window, SHELL_EVENT_SCROLL);
			if (event == NULL)
				return;
			event->scroll_x = pixels;
		}
	}
}

/*
 * Takes a scroll's distance (a wheel's, or another source's) into the page's
 * pixels with what the turns before it left over (rest, in the page's
 * pixels), and gives the whole pixels: the fraction stays in rest, and a turn
 * the other way drops what was left.
 */
static int
window_wheel_pixels(
	double *rest,
	double distance,
	int wheel)
{
	double total;
	double scaled;
	int pixels;

	/* A turn the other way starts again. */
	if ((*rest > 0.0 && distance < 0.0) || (*rest < 0.0 && distance > 0.0))
		*rest = 0.0;

	/* The whole pixels; the fraction is kept. */
	scaled = distance / WINDOW_SCROLL_UNIT * (double)WINDOW_SCROLL_SCALE;
	if (wheel)
		scaled = distance * WINDOW_WHEEL_PIXELS / WINDOW_WHEEL_NOTCH;
	total = *rest + scaled;
	pixels = (int)total;
	*rest = total - (double)pixels;
	return pixels;
}

/*
 * Queues a turn of the wheel at a place as the window's input (the script of
 * input uses it, to go the way a person's wheel goes): distances in the page's
 * pixels.
 */
void
shell_window_wheel(
	struct shell_window *window,
	int x,
	int y,
	int dx,
	int dy)
{
	struct shell_event *event;

	/* The vertical turn. */
	if (dy != 0) {
		event = window_push(window, SHELL_EVENT_SCROLL);
		if (event == NULL)
			return;
		event->x = x;
		event->y = y;
		event->scroll = dy;
	}

	/* The horizontal one. */
	if (dx != 0) {
		event = window_push(window, SHELL_EVENT_SCROLL);
		if (event == NULL)
			return;
		event->x = x;
		event->y = y;
		event->scroll_x = dx;
	}
}

/* A key is pressed, repeated or let go. */
static void
window_key(
	struct shell_window *window,
	const struct kl_window_event *input)
{
	struct shell_event *event;

	/* The input; a full queue drops it. */
	event = window_push(window, SHELL_EVENT_KEY);
	if (event == NULL)
		return;

	/* The key, the character it types when the backend says (a press only), whether it went down, and whether it is a held key's repeat. */
	event->key = input->code;
	if (input->pressed) {
		memcpy(event->text, input->text, sizeof(event->text));
		event->text[sizeof(event->text) - 1U] = '\0';
	}
	event->pressed = 0;
	if (input->pressed)
		event->pressed = 1;
	event->repeat = 0;
	if (input->repeated)
		event->repeat = 1;
}

/* The keyboard's focus comes or goes; without it no modifier is held. */
static void
window_focus(
	struct shell_window *window,
	const struct kl_window_event *input)
{
	struct shell_event *event;

	/* Leaving forgets the modifiers. */
	if (!input->pressed)
		window->modifiers = 0U;

	/* The input; a full queue drops it. */
	event = window_push(window, SHELL_EVENT_FOCUS);
	if (event == NULL)
		return;

	/* Whether it came. */
	event->pressed = 0;
	if (input->pressed)
		event->pressed = 1;
}

/* Queues an input method's text, its composing or its deletion for the page. */
static void
window_text(
	struct shell_window *window,
	int type,
	const struct kl_window_event *input)
{
	struct shell_event *event;
	const char *composed;

	/* The input; a full queue drops it. */
	event = window_push(window, type);
	if (event == NULL)
		return;

	/* A composed text longer than the input's is kept whole aside (without memory it stays cut). */
	if (type == SHELL_EVENT_TEXT_PREEDIT) {
		composed = kl_window_preedit_text(window->kui, input);
		if (composed != NULL && strcmp(composed, input->text) != 0)
			event->data = strdup(composed);
	}

	/* The text with its cursor, and the bytes to delete. */
	memcpy(event->text, input->text, sizeof(event->text));
	event->text[sizeof(event->text) - 1U] = '\0';
	event->begin = input->begin;
	event->end = input->end;
	event->before = input->before;
	event->after = input->after;
}

/* Queues a new input of a kind with the modifiers held; NULL when the queue is full. */
static struct shell_event *
window_push(
	struct shell_window *window,
	int type)
{
	struct shell_event *event;
	unsigned slot;

	/* A full queue drops the input (the user is far ahead of the program). */
	if (window->event_count == SHELL_WINDOW_EVENTS)
		return NULL;

	/* The slot after the last one queued. */
	slot = (window->event_first + window->event_count) % SHELL_WINDOW_EVENTS;
	window->event_count++;

	/* The input, with what every input carries: the modifiers and the pointer's place. */
	event = &window->events[slot];
	memset(event, 0, sizeof(*event));
	event->type = type;
	event->modifiers = window->modifiers;
	event->x = window->pointer_x;
	event->y = window->pointer_y;

	/* Reports the queued input for its details. */
	return event;
}

/* Queues the URLs a later start handed over; a full queue drops them with their list. */
static void
window_open(
	struct shell_window *window,
	const struct kl_window_event *input)
{
	struct shell_event *event;

	/* The input; a full queue drops it. */
	event = window_push(window, SHELL_EVENT_OPEN);
	if (event == NULL) {
		free(input->data);
		return;
	}

	/* The list, now the event's. */
	event->data = input->data;
}

/*
 * Queues a move of the pointer to its place now; a move queued last is
 * moved instead (only the latest place of a run of moves matters).
 */
static void
window_push_motion(
	struct shell_window *window)
{
	struct shell_event *last;
	unsigned slot;

	/* The input queued last, when it is a move, takes the new place. */
	if (window->event_count != 0U) {
		slot = (window->event_first + window->event_count - 1U) % SHELL_WINDOW_EVENTS;
		last = &window->events[slot];
		if (last->type == SHELL_EVENT_MOTION) {
			last->x = window->pointer_x;
			last->y = window->pointer_y;
			last->modifiers = window->modifiers;
			return;
		}
	}

	/* Otherwise a new move; a full queue drops it. */
	(void)window_push(window, SHELL_EVENT_MOTION);
}

/*
 * Queues what a drag does over the window, or the end of the window's own
 * drag; a move queued last takes the new place.
 */
static void
window_drag(
	struct shell_window *window,
	const struct kl_window_event *input,
	int type)
{
	struct shell_event *event;
	unsigned slot;

	/* The drag's place, which the end of a drag has not. */
	if (type != SHELL_EVENT_DRAG_DONE) {
		window->pointer_x = (int)input->x;
		window->pointer_y = (int)input->y;
	}

	/* The move queued last, when it is one too, takes the new place. */
	if (type == SHELL_EVENT_DRAG_MOTION && window->event_count != 0U) {
		slot = (window->event_first + window->event_count - 1U) % SHELL_WINDOW_EVENTS;
		event = &window->events[slot];
		if (event->type == SHELL_EVENT_DRAG_MOTION) {
			event->x = window->pointer_x;
			event->y = window->pointer_y;
			event->modifiers = window->modifiers;
			return;
		}
	}

	/* The input; a full queue drops it. */
	event = window_push(window, type);
	if (event == NULL)
		return;

	/* Whether the drag is the window's own, or whether it was dropped and as what. */
	if (type == SHELL_EVENT_DRAG_ENTER)
		event->pressed = input->pressed;
	if (type == SHELL_EVENT_DRAG_DONE) {
		event->pressed = input->code != 0U;
		event->begin = input->begin;
	}
}

/*
 * Queues a touch pad's scrolling among the touch inputs: a move (x right and y
 * down, as a wheel turns, unrounded) or the fingers' lift, at the compositor's
 * time; a full queue drops it.
 */
static void
window_pad_push(
	struct shell_window *window,
	unsigned type,
	const struct kl_window_event *input)
{
	struct shell_touch_event *event;

	/* A full queue drops the input. */
	if (window->touch_count >= SHELL_WINDOW_TOUCHES)
		return;

	/* The input, after the ones before it: its time and when it was read. */
	event = &window->touches[window->touch_count];
	window->touch_count++;
	memset(event, 0, sizeof(*event));
	event->type = type;
	event->time = (uint32_t)(input->time_us / 1000U);
	event->arrival = input->arrival_us;

	/* A move's distances, as the fingers went (window pixels). */
	if (type == SHELL_TOUCH_PAD) {
		event->x = (float)input->dx;
		event->y = (float)input->dy;
	}
}

/* Queues a touch input with its time and when it was read; a full queue drops it. */
static void
window_touch_push(
	struct shell_window *window,
	unsigned type,
	const struct kl_window_event *input)
{
	struct shell_touch_event *event;

	/* A full queue drops the input (the fingers are far ahead of the program). */
	if (window->touch_count >= SHELL_WINDOW_TOUCHES)
		return;

	/* The input, after the ones before it: the compositor's time in milliseconds (the low 32 bits). */
	event = &window->touches[window->touch_count];
	window->touch_count++;
	memset(event, 0, sizeof(*event));
	event->type = type;
	event->id = input->id;
	event->x = (float)input->x;
	event->y = (float)input->y;
	event->time = (uint32_t)(input->time_us / 1000U);
	event->arrival = input->arrival_us;

	/* A cancel is every finger's, with no place or time. */
	if (type == SHELL_TOUCH_CANCEL) {
		event->id = -1;
		event->x = 0.0f;
		event->y = 0.0f;
		event->time = 0U;
	}
}

/* Turns libkeiland's modifier bits into the shell's. */
static uint32_t
window_modifiers(
	unsigned modifiers)
{
	uint32_t bits;

	/* Shift, Control, Alt and the logo key. */
	bits = 0U;
	if ((modifiers & KL_MOD_SHIFT) != 0U)
		bits |= SHELL_MOD_SHIFT;
	if ((modifiers & KL_MOD_CTRL) != 0U)
		bits |= SHELL_MOD_CTRL;
	if ((modifiers & KL_MOD_ALT) != 0U)
		bits |= SHELL_MOD_ALT;
	if ((modifiers & KL_MOD_SUPER) != 0U)
		bits |= SHELL_MOD_META;

	/* Reports them. */
	return bits;
}
