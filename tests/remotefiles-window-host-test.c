/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Works the window of Remote Files on the host: the window's own source with
 * the compositor's side, the desktop's settings and the daemon's client stood
 * in for.  Checks its start and end, the frames and the wait, the panels'
 * widths changed by the mouse, a finger and the keys and kept for the next
 * start, and what reaches the daemon from a key.
 *
 *   remotefiles-window-host-test OUTDIR FONT FALLBACK
 */

#include "userland/desktop/remotefiles/window.c"

#include "tests/remotefiles-client-fake.h"

#include <assert.h>

#define KEY_TAB		15U

unsigned kl_appearance_get(const struct kl_appearance *appearance);

/* The settings kept from one start to the next. */
struct setting {
	char key[64];
	int value;
};

/* What the stand-ins are told to do and what they saw. */
static struct {
	/* The instance and the application. */
	int handed_over;		/* another copy runs */
	int no_desktop;
	int requests;			/* later starts waiting to be taken */
	unsigned apps_opened;
	unsigned apps_closed;
	unsigned instances_closed;
	unsigned clients_closed_first;	/* the client was closed before the application */
	unsigned activated;
	unsigned dispatches;
	int timeout;
	int close_on_dispatch;
	struct kl_app_event events[8];
	unsigned event_count;

	/* The window. */
	unsigned scale;
	int see_through;
	int glass_error;
	int present_error;
	int pace;
	unsigned presented;
	uint32_t width;
	uint32_t height;
	size_t panels;
	struct kl_glass_panel panel[WINDOW_PANELS];
	unsigned cursor;

	/* What was launched. */
	unsigned launched;
	char launch_path[1024];

	/* The settings. */
	struct setting settings[4];
	unsigned setting_count;
} seen;

static char app_storage;
static char instance_storage;
static char window_storage;
static char settings_storage;
static const char *font;
static const char *fallback;
static struct rf_window *w;
static uint64_t now = 1000000U;
static int failures;

unsigned
kl_appearance_get(const struct kl_appearance *appearance)
{
	(void)appearance;
	return KL_APPEARANCE_LIGHT;
}

uint64_t
kl_clock_us(void)
{
	now += 20000U;
	return now;
}

int
kl_instance_open(const char *name, const char *request, struct kl_instance **instance)
{
	assert(strcmp(name, "remotefiles") == 0 && strcmp(request, "show") == 0);
	*instance = NULL;
	if (!seen.handed_over)
		*instance = (struct kl_instance *)&instance_storage;
	return 0;
}

int
kl_instance_bind(struct kl_instance *instance, struct kl_app *app)
{
	(void)instance;
	(void)app;
	return 0;
}

int
kl_instance_take(struct kl_instance *instance, char *request, size_t request_size, char *token, size_t token_size)
{
	(void)instance;
	if (seen.requests == 0)
		return 0;
	seen.requests--;
	(void)snprintf(request, request_size, "show");
	(void)snprintf(token, token_size, "token");
	return 1;
}

void
kl_instance_close(struct kl_instance *instance)
{
	if (instance != NULL)
		seen.instances_closed++;
}

struct kl_app *
kl_app_open(const struct kl_app_options *options)
{
	assert(strcmp(options->application, "remotefiles") == 0);
	if (seen.no_desktop)
		return NULL;
	seen.apps_opened++;
	return (struct kl_app *)&app_storage;
}

void
kl_app_close(struct kl_app *app)
{
	(void)app;
	seen.apps_closed++;
	if (fake_client.closed != 0U)
		seen.clients_closed_first++;
}

int
kl_app_dispatch(struct kl_app *app, int timeout_ms)
{
	(void)app;
	seen.dispatches++;
	seen.timeout = timeout_ms;
	assert(seen.dispatches < 100U);
	if (seen.close_on_dispatch != 0 && seen.dispatches >= (unsigned)seen.close_on_dispatch) {
		struct kl_app_event *event;

		event = &seen.events[0];
		memset(event, 0, sizeof(*event));
		event->kind = KL_APP_WINDOW;
		event->window = (struct kl_window *)&window_storage;
		event->input.kind = KL_WINDOW_CLOSE;
		seen.event_count = 1U;
	}
	return 0;
}

int
kl_app_take(struct kl_app *app, struct kl_app_event *event)
{
	(void)app;
	if (seen.event_count == 0U)
		return 0;
	*event = seen.events[0];
	seen.event_count--;
	memmove(&seen.events[0], &seen.events[1], seen.event_count * sizeof(seen.events[0]));
	return 1;
}

int
kl_app_post(struct kl_app *app, uint32_t code, void *data)
{
	(void)app;
	(void)code;
	(void)data;
	return 0;
}

const char *
kl_app_language(const struct kl_app *app)
{
	(void)app;
	return "en";
}

int
kl_launch(struct kl_app *app, const struct kl_launch_options *options)
{
	(void)app;
	assert(strcmp(options->argv[0], "/usr/bin/files") == 0);
	seen.launched++;
	(void)snprintf(seen.launch_path, sizeof(seen.launch_path), "%s", options->argv[1]);
	return 0;
}

struct kl_window *
kl_app_window_create(struct kl_app *app, const struct kl_window_options *options)
{
	(void)app;
	assert(strcmp(options->application, "remotefiles") == 0);
	assert(strcmp(options->title, "Remote Files") == 0);
	assert(options->width == 860U && options->height == 560U && options->present == KL_PRESENT_VULKAN);
	return (struct kl_window *)&window_storage;
}

void
kl_window_close(struct kl_window *window)
{
	(void)window;
}

int
kl_window_follow_scale(struct kl_window *window)
{
	(void)window;
	return 0;
}

unsigned
kl_window_scale(const struct kl_window *window)
{
	(void)window;
	return seen.scale;
}

int
kl_window_set_pacing(struct kl_window *window, unsigned flags, unsigned max_fps)
{
	(void)window;
	(void)flags;
	(void)max_fps;
	return 0;
}

int
kl_window_frame_wait(const struct kl_window *window, uint64_t now_us)
{
	(void)window;
	(void)now_us;
	return seen.pace;
}

int
kl_window_present_resize(struct kl_window *window, uint32_t *width, uint32_t *height)
{
	(void)window;
	*width = seen.width;
	*height = seen.height;
	return 0;
}

int
kl_window_see_through(const struct kl_window *window)
{
	(void)window;
	return seen.see_through;
}

int
kl_window_set_glass(struct kl_window *window, const struct kl_glass_panel *panels, size_t count)
{
	(void)window;
	if (seen.glass_error != 0)
		return seen.glass_error;
	assert(count <= WINDOW_PANELS);
	seen.panels = count;
	memcpy(seen.panel, panels, count * sizeof(panels[0]));
	return 0;
}

int
kl_window_present_parts(struct kl_window *window, const uint32_t *pixels, size_t stride, const struct kl_rect *parts, unsigned count)
{
	(void)window;
	(void)pixels;
	(void)stride;
	(void)parts;
	(void)count;
	seen.presented++;
	return seen.present_error;
}

int
kl_window_set_cursor(struct kl_window *window, unsigned shape)
{
	(void)window;
	seen.cursor = shape;
	return 0;
}

void
kl_window_set_title(struct kl_window *window, const char *title)
{
	(void)window;
	(void)title;
}

struct wl_display *
kl_window_display(const struct kl_window *window)
{
	(void)window;
	return NULL;
}

struct wl_surface *
kl_window_surface(const struct kl_window *window)
{
	(void)window;
	return NULL;
}

int
kl_activate(struct wl_display *display, struct wl_surface *surface, const char *token)
{
	(void)display;
	(void)surface;
	assert(strcmp(token, "token") == 0);
	seen.activated++;
	return 0;
}

int
kl_ui_window_input(struct kl_ui *ui, const struct kl_window_event *event)
{
	if (event->kind == KL_WINDOW_KEY)
		(void)kl_ui_key(ui, event->code, event->pressed, event->modifiers);
	if (event->kind == KL_WINDOW_BUTTON)
		(void)kl_ui_pointer_button(ui, event->pressed, event->arrival_us);
	return 1;
}

void
kl_ui_window_text(struct kl_ui *ui, struct kl_window *window)
{
	(void)ui;
	(void)window;
}

struct kl_settings *
kl_settings_open(struct wl_display *display, const char *app)
{
	(void)display;
	assert(strcmp(app, "remotefiles") == 0);
	return (struct kl_settings *)&settings_storage;
}

void
kl_settings_close(struct kl_settings *settings)
{
	(void)settings;
}

int
kl_settings_get_int(const struct kl_settings *settings, const char *key, int fallback_value)
{
	unsigned index;

	(void)settings;
	for (index = 0U; index < seen.setting_count; index++) {
		if (strcmp(seen.settings[index].key, key) == 0)
			return seen.settings[index].value;
	}
	return fallback_value;
}

int
kl_settings_set_int(struct kl_settings *settings, const char *key, int value, uint32_t *serial)
{
	unsigned index;

	(void)settings;
	(void)serial;
	for (index = 0U; index < seen.setting_count; index++) {
		if (strcmp(seen.settings[index].key, key) == 0)
			break;
	}
	assert(index < 4U);
	if (index == seen.setting_count)
		seen.setting_count++;
	(void)snprintf(seen.settings[index].key, sizeof(seen.settings[index].key), "%s", key);
	seen.settings[index].value = value;
	return 0;
}

int
kl_settings_reset(struct kl_settings *settings, const char *key, uint32_t *serial)
{
	return kl_settings_set_int(settings, key, 0, serial);
}

/* Records a check that did not hold. */
static void
check(int ok, const char *what)
{
	if (ok)
		return;
	printf("FAIL: %s\n", what);
	failures++;
}

/* One turn of the window's loop without the wait, a few times. */
static void
settle(void)
{
	int round;

	for (round = 0; round < 4; round++) {
		window_step(w);
		window_draw(w);
	}
}

/* The wait the loop would ask for now. */
static int
waits(void)
{
	return window_wait(w, kl_clock_us());
}

/* Gives the window one input, then turns. */
static void
input(const struct kl_window_event *event)
{
	struct kl_app_event app_event;

	memset(&app_event, 0, sizeof(app_event));
	app_event.kind = KL_APP_WINDOW;
	app_event.window = (struct kl_window *)&window_storage;
	app_event.input = *event;
	app_event.input.arrival_us = kl_clock_us();
	window_event(w, &app_event);
	settle();
}

static void
keyed(uint32_t code, int pressed, int repeated)
{
	struct kl_window_event event;

	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_KEY;
	event.code = code;
	event.pressed = pressed;
	event.repeated = repeated;
	input(&event);
}

static void
press(uint32_t code)
{
	keyed(code, 1, 0);
	keyed(code, 0, 0);
}

static void
pointer(unsigned kind, double x, double y, int pressed)
{
	struct kl_window_event event;

	memset(&event, 0, sizeof(event));
	event.kind = kind;
	event.x = x;
	event.y = y;
	if (kind == KL_WINDOW_BUTTON)
		event.code = KL_BUTTON_LEFT;
	event.pressed = pressed;
	event.id = 1;
	input(&event);
}

/* The list panel's width as laid out. */
static int
list_width(void)
{
	return pn_width(rf_view_panes(w->view), 0U);
}

/* Starts a window as a new start of the program would, with the fonts read. */
static void
start(void)
{
	int status;
	int started;

	w = calloc(1U, sizeof(*w));
	assert(w != NULL);
	status = 0;
	started = window_start(w, &status);
	assert(started == 1);
	assert(kl_text_open(&w->text, font, fallback) == 0);
	w->dirty = 1;
	settle();
}

static void
stop(void)
{
	window_end(w);
	free(w);
	w = NULL;
}

/* A fresh fake desktop, the settings kept. */
static void
desktop_reset(void)
{
	struct setting kept[4];
	unsigned count;

	memcpy(kept, seen.settings, sizeof(kept));
	count = seen.setting_count;
	memset(&seen, 0, sizeof(seen));
	memcpy(seen.settings, kept, sizeof(kept));
	seen.setting_count = count;
	seen.width = 860U;
	seen.height = 560U;
	seen.scale = KL_SCALE_BASE;
}

/* The program's ways in: no desktop, another copy, and a run that is closed. */
static void
test_main(void)
{
	desktop_reset();
	fake_reset();
	seen.no_desktop = 1;
	check(rf_window_main() == -1, "no desktop: the command answers");
	check(fake_client.opened == 0U, "and no client is made");
	check(seen.instances_closed == 1U, "the instance is let go");

	desktop_reset();
	fake_reset();
	seen.handed_over = 1;
	check(rf_window_main() == 0, "another copy runs");
	check(seen.apps_opened == 0U, "and no window is made");

	desktop_reset();
	fake_reset();
	seen.close_on_dispatch = 3;
	check(rf_window_main() == 0, "a close ends the program");
	check(seen.timeout == -1, "a window with nothing to do waits for ever");
	check(fake_client.opened == 1U && fake_client.closed == 1U, "the client is opened and closed");
	check(seen.apps_closed == 1U && seen.clients_closed_first == 1U, "the client goes before the application");
	check(seen.presented > 0U, "a frame was shown");
}

/* Frames, the wait, the glass and the panels in pixels. */
static void
test_frames(void)
{
	unsigned before;

	desktop_reset();
	fake_reset();
	(void)fake_server("00000000000000a1", "alpha", "off", "");
	seen.see_through = 1;
	start();
	check(seen.presented > 0U, "shown");
	check(waits() == -1, "nothing is waited for");
	check(seen.panels == 2U && seen.panel[0].x == 0 && seen.panel[0].y == 0 && seen.panel[0].width == 260 && seen.panel[0].height == 560, "the list's glass");
	check(seen.panel[1].x == 268 && seen.panel[1].width == 592, "the details' glass");

	/* The client's next step bounds the wait. */
	fake_client.wake_ms = window_now_ms() + 5000;
	settle();
	check(waits() > 4000 && waits() <= 5000, "the client's time");
	fake_client.wake_ms = INT64_MAX;
	settle();

	/* The compositor's pace holds a frame back and bounds the wait. */
	before = seen.presented;
	seen.pace = 7;
	w->dirty = 1;
	window_draw(w);
	check(seen.presented == before && waits() == 7, "paced");
	seen.pace = -1;
	check(waits() == -1, "an answer to come is waited for");
	seen.pace = 0;
	check(waits() == 0, "then drawn at once");

	/* A frame not shown is tried again after a moment, a new size at once. */
	seen.present_error = EBUSY;
	window_draw(w);
	check(seen.presented == before + 1U && waits() == WINDOW_MOVING_MS, "busy");
	seen.present_error = EAGAIN;
	window_draw(w);
	check(waits() == 0, "a new size");
	seen.present_error = 0;
	settle();
	check(waits() == -1, "drawn");

	/* A compositor without glass. */
	seen.glass_error = ENOTSUP;
	w->dirty = 1;
	settle();
	check(w->style.glass == 0, "the window turns opaque");
	stop();

	/* At 150 percent the glass is in pixels. */
	desktop_reset();
	fake_reset();
	seen.see_through = 1;
	seen.scale = 144U;
	seen.width = 1290U;
	seen.height = 840U;
	start();
	check(seen.panel[0].x == 0 && seen.panel[0].width == 390 && seen.panel[0].radius == 24, "the glass at 150 percent");
	stop();
}

/* The panels' widths by the mouse, a finger and the keys, and at the next start. */
static void
test_widths(void)
{
	int tabs;
	int focused;
	int round;

	seen.setting_count = 0U;
	desktop_reset();
	fake_reset();
	(void)fake_server("00000000000000a1", "alpha", "off", "");
	start();
	check(list_width() == 260, "the usual width");

	/* The mouse drags the gap. */
	pointer(KL_WINDOW_MOTION, 266.0, 300.0, 0);
	check(seen.cursor == KL_CURSOR_RESIZE_WIDTH, "the pointer over the gap");
	pointer(KL_WINDOW_BUTTON, 266.0, 300.0, 1);
	pointer(KL_WINDOW_MOTION, 306.0, 300.0, 0);
	pointer(KL_WINDOW_BUTTON, 306.0, 300.0, 0);
	check(list_width() == 300, "dragged by the mouse");
	now += 1000000U;
	settle();
	stop();

	desktop_reset();
	start();
	check(list_width() == 300, "kept at the next start");

	/* A finger drags it back. */
	pointer(KL_WINDOW_TOUCH_DOWN, 306.0, 300.0, 1);
	pointer(KL_WINDOW_TOUCH_MOTION, 286.0, 300.0, 1);
	pointer(KL_WINDOW_TOUCH_MOTION, 266.0, 300.0, 1);
	pointer(KL_WINDOW_TOUCH_UP, 266.0, 300.0, 0);
	check(list_width() == 260, "dragged by a finger");
	now += 1000000U;
	settle();
	stop();

	desktop_reset();
	start();
	check(list_width() == 260, "the finger's width is kept");

	/* Tab reaches the gap and the arrows move it. */
	focused = 0;
	for (tabs = 0; tabs < 12; tabs++) {
		press(KEY_TAB);
		focused = kl_ui_has_focus(w->ui, 150U, 0U);
		if (focused)
			break;
	}
	check(focused, "Tab reaches the gap");
	press(KL_KEY_RIGHT);
	check(list_width() > 260, "the right arrow widens");

	/* The save waits a moment, then the window is idle again. */
	check(waits() >= 0 && waits() <= 500, "a save is due");
	now += 1000000U;
	for (round = 0; round < 3; round++)
		settle();
	check(waits() == -1, "idle once saved");
	check(seen.setting_count == 1U && seen.settings[0].value == list_width(), "saved");
	stop();

	desktop_reset();
	start();
	check(list_width() == seen.settings[0].value, "the keys' width is kept");
	stop();
}

/* The first choice, the keys that reach the daemon and the later starts. */
static void
test_requests(void)
{
	struct rf_client_server *server;
	struct kl_app_event event;

	/* The daemon's list comes after the window: the one that asks is shown. */
	seen.setting_count = 0U;
	desktop_reset();
	fake_reset();
	fake_client.state = RF_CLIENT_STARTING;
	start();
	(void)fake_server("00000000000000a1", "alpha", "off", "");
	(void)fake_server("00000000000000b1", "beta", "question", "");
	fake_client.state = RF_CLIENT_READY;
	fake_client.changed = RF_CLIENT_CHANGED_STATE | RF_CLIENT_CHANGED_SERVERS;
	settle();
	press(KL_KEY_ENTER);
	check(fake_asked("connect 00000000000000b1 0") == 1, "Enter connects the one that asked");

	/* A held Enter does it once. */
	keyed(KL_KEY_ENTER, 1, 0);
	keyed(KL_KEY_ENTER, 1, 1);
	keyed(KL_KEY_ENTER, 1, 1);
	keyed(KL_KEY_ENTER, 0, 0);
	check(fake_asked("connect 00000000000000b1 0") == 2, "a held Enter connects once");
	stop();

	/* A connected one is opened in Files. */
	desktop_reset();
	fake_reset();
	server = fake_server("00000000000000a1", "alpha", "connected", "");
	(void)snprintf(server->now.path, sizeof(server->now.path), "/home/user/Servers/alpha");
	start();
	press(KL_KEY_ENTER);
	check(seen.launched == 1U && strcmp(seen.launch_path, "/home/user/Servers/alpha") == 0, "Files opens its folder");

	/* A later start shows the one that waits and brings the window forward. */
	(void)fake_server("00000000000000c1", "gamma", "failed", "refused");
	seen.requests = 1;
	memset(&event, 0, sizeof(event));
	event.kind = KL_APP_INSTANCE;
	window_event(w, &event);
	settle();
	check(seen.activated == 1U, "the window comes to the front");
	press(KL_KEY_ENTER);
	check(fake_asked("connect 00000000000000c1 0") == 1, "with the failed one shown");

	/* The language and the appearance draw again. */
	memset(&event, 0, sizeof(event));
	event.kind = KL_APP_LANGUAGE;
	(void)snprintf(event.language, sizeof(event.language), "ja");
	window_event(w, &event);
	check(w->dirty, "a new language");
	settle();
	event.kind = KL_APP_THEME;
	window_event(w, &event);
	check(w->dirty, "a new appearance");
	settle();
	stop();
}

int
main(int argc, char **argv)
{
	if (argc != 4) {
		fprintf(stderr, "usage: remotefiles-window-host-test OUTDIR FONT FALLBACK\n");
		return 2;
	}
	font = argv[2];
	fallback = argv[3];

	test_main();
	test_frames();
	test_widths();
	test_requests();

	kl_tr_close();
	if (failures != 0) {
		printf("remotefiles-window: FAIL (%d)\n", failures);
		return 1;
	}
	printf("remotefiles-window: PASS\n");
	return 0;
}
