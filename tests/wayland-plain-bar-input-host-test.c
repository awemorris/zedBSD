/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the plain look's bar taking presses (the input part of
 * userland/desktop/wayland/plain-bar.c, reached through plain-shell.c): which
 * press the bar takes and what it does with it, the release it consumes, App
 * Home bringing the bar over a fullscreen window, and where a button, a
 * motion and a key go between the bar, the open popups, App Home and the
 * clients.
 *
 * The compositor's other parts are stubbed: the applications' list, the
 * output, the text's width, App Home's state and the calls a press ends in
 * (the window brought forward, the status panel asked, App Home toggled or
 * dismissed), which record what they are given and in which order.  The expected values are worked out from the rules of
 * plain-bar-layout.h (width 1280, a clock text 100 wide, no status, three
 * applications: the launcher is [0, 46), the clock's pill is [1140, 1272),
 * the icons' slots are [58, 92), [92, 126), [126, 160)), not from the
 * code's output.  The tap of Super that toggles App Home is in seat.c, which
 * this test does not link.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/wayland -Iapps/keiland/include -no-pie -Wl,--unresolved-symbols=ignore-all \
 *    -fsanitize=address,undefined tests/wayland-plain-bar-input-host-test.c \
 *    -o <out> -pthread -lm && <out>
 */

#include "userland/desktop/wayland/plain-bar-layout.c"
#include "userland/desktop/wayland/plain-bar.c"
#include "userland/desktop/wayland/plain-shell.c"

#include <stdio.h>
#include <stdlib.h>

/* The windows the stubbed list has: application 0 has two, 1 and 2 one each. */
#define WINDOWS		4U

/* The windows' objects and the one a stub says is on top. */
static struct kwl_object windows[WINDOWS];
static struct kwl_object *top_window;

/* How many applications the stubbed list has, and how wide the stubbed output is (the layout's rooms follow them). */
static unsigned app_count;
static uint32_t output_width = 1280U;

/* The fullscreen window the stubbed cover finds, if any. */
static struct kwl_object cover_object;
static struct kwl_object *cover;

/* What the stubs were asked: the window brought forward. */
static struct kwl_object *switched;
static unsigned switches;

/* App Home's stubbed state (what kwl_home_progress gives and kwl_home_toggle flips) and what was asked of it. */
static float home_open_amount;
static unsigned toggles;
static unsigned dismisses;
static char toggle_via[32];

/* The order the calls came in: each call takes the next number, and these keep the last one's. */
static unsigned order;
static unsigned dismiss_order;
static unsigned switch_order;

/* The popups' stubbed state: whether the status panel is open, whether the pairing's question shows, and the stub that takes the event. */
static unsigned status_open;
static unsigned ask_open;
static const char *taker;

/* The calls the popups' and Home's stubs heard, in order (names with a space after each). */
static char call_log[512];

/* App Home's button stub: how often it was called, with what, and what it gives. */
static unsigned home_buttons;
static uint32_t home_button_value;
static uint32_t home_button_state;
static int home_button_result;
static unsigned popup_dismisses;
static unsigned popup_dismiss_order;

/* The status modules' tick: whether it makes the frame dirty, and the band's damage and the register's reports it ended in. */
static unsigned tick_dirties;
static unsigned damages;
static int32_t damage_top;
static int32_t damage_right;
static int32_t damage_bottom;
static unsigned threads_reports;

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void check(int condition, const char *name);
static void check_int(long long got, long long want, const char *name);
static void make_server(struct kwl_server *server);
static void press_at(struct kwl_server *server, int32_t x, int32_t y, int *taken);
static void case_guards(struct kwl_server *server);
static void case_clock(struct kwl_server *server);
static void case_apps(struct kwl_server *server);
static void case_more(struct kwl_server *server);
static void case_strip(struct kwl_server *server);
static void case_release(struct kwl_server *server);
static void case_launcher(struct kwl_server *server);
static void case_home_dismiss(struct kwl_server *server);
static void case_home_cover(struct kwl_server *server);
static void case_route_status(struct kwl_server *server);
static void case_tick(struct kwl_server *server);
static void case_route_popups(struct kwl_server *server);
static void case_route_home(struct kwl_server *server);
static void case_motion(struct kwl_server *server);
static void case_key(struct kwl_server *server);
static void reset_route(struct kwl_server *server);
static int shell_press(struct kwl_server *server, int32_t x, int32_t y);

/* The presses' log is not under test: the option alone decides a frame's line. */
int
kwl_log_frames(
	struct kwl_server *server)
{
	return server->log_frames != 0U;
}

int
main(void)
{
	struct kwl_server *server;

	/* The server is large: one zeroed record. */
	server = calloc(1U, sizeof(*server));
	if (server == NULL)
		return 1;
	make_server(server);

	case_guards(server);
	case_clock(server);
	case_apps(server);
	case_more(server);
	case_strip(server);
	case_release(server);
	case_launcher(server);
	case_home_dismiss(server);
	case_home_cover(server);
	case_route_status(server);
	case_tick(server);
	case_route_popups(server);
	case_route_home(server);
	case_motion(server);
	case_key(server);

	free(server);
	printf("plain-bar input host test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;

	printf("PASS\n");
	return 0;
}

/*
 * Records one check.
 */
static void
check(
	int condition,
	const char *name)
{
	checks++;
	if (condition)
		return;

	failures++;
	printf("FAIL: %s\n", name);
}

/*
 * Records the check that a number is the wanted one.
 */
static void
check_int(
	long long got,
	long long want,
	const char *name)
{
	checks++;
	if (got == want)
		return;

	failures++;
	printf("FAIL: %s: got %lld, wanted %lld\n", name, got, want);
}

/* Stub: the cover the glass look's bar rule finds. */
struct kwl_object *
kwl_glass_bar_cover(
	struct kwl_server *server)
{
	(void)server;
	return cover;
}

/* Stub: the anchor is output_width by 720 at the plane's origin. */
int
kwl_output_rect(
	struct kwl_server *server,
	unsigned slot,
	struct kwl_plane_rect *rect)
{
	(void)server;
	(void)slot;
	rect->x = 0;
	rect->y = 0;
	rect->width = output_width;
	rect->height = 720U;
	return 1;
}

/* Stub: a clock text 100 wide. */
int32_t
glass_text_width(
	struct kwl_server *server,
	enum glass_size size,
	const char *text)
{
	(void)server;
	(void)size;
	(void)text;
	return 100;
}

/* Stub: no input method indicator and no media. */
int32_t
kwl_ime_indicator_width(
	struct kwl_server *server)
{
	(void)server;
	return 0;
}

int32_t
kwl_media_width(void)
{
	return 0;
}

unsigned
kwl_shell_battery_plugged(
	const struct kwl_server *server)
{
	(void)server;
	return 0U;
}

/* Stub: any text. */
void
kwl_language_date(
	const struct tm *local,
	int style,
	char *text,
	size_t size)
{
	(void)local;
	(void)style;
	(void)size;
	text[0] = 'x';
	text[1] = '\0';
}

/* Stub: the window on top, and no sheet. */
struct kwl_object *
kwl_top_window(
	struct kwl_server *server)
{
	(void)server;
	return top_window;
}

struct kwl_object *
kwl_sheet_parent(
	const struct kwl_object *surface)
{
	(void)surface;
	return NULL;
}

/*
 * Stub: three applications (as many as app_count says, at most) over four
 * windows.  Application 0 has windows 0 (map order 10) and 1 (map order 30),
 * most recently raised first (so windows[0] is the window of 30); 1 has
 * window 2 (map order 20); 2 has window 3 (map order 5).
 */
int
kwl_apps_view_collect(
	struct kwl_server *server,
	struct apps_view *view)
{
	unsigned app;

	(void)server;
	memset(view, 0, sizeof(*view));
	if (app_count == 0U)
		return 0;
	view->apps.count = app_count;
	for (app = 0U; app < app_count; app++)
		snprintf(view->apps.apps[app].key, sizeof(view->apps.apps[app].key), "app%u", app);
	view->apps.apps[0].windows[0] = 1U;
	view->apps.apps[0].windows[1] = 0U;
	view->apps.apps[0].window_count = 2U;
	view->apps.apps[0].map_order = 30U;
	if (app_count > 1U) {
		view->apps.apps[1].windows[0] = 2U;
		view->apps.apps[1].window_count = 1U;
		view->apps.apps[1].map_order = 20U;
	}
	if (app_count > 2U) {
		view->apps.apps[2].windows[0] = 3U;
		view->apps.apps[2].window_count = 1U;
		view->apps.apps[2].map_order = 5U;
	}
	view->surfaces[0] = &windows[0];
	view->surfaces[1] = &windows[1];
	view->surfaces[2] = &windows[2];
	view->surfaces[3] = &windows[3];
	view->window_count = WINDOWS;
	return 1;
}

/* Stub: records the window brought forward. */
void
kwl_glass_switch_to(
	struct kwl_server *server,
	struct kwl_object *surface,
	const char *via)
{
	(void)server;
	(void)via;
	switched = surface;
	switches++;
	switch_order = ++order;
}

/* Stub: App Home is open by the amount home_open_amount says. */
float
kwl_home_progress(
	struct kwl_server *server)
{
	(void)server;
	return home_open_amount;
}

/* Stub: opens Home, or closes it when it is open; records the reason. */
void
kwl_home_toggle(
	struct kwl_server *server,
	const char *via)
{
	snprintf(toggle_via, sizeof(toggle_via), "%s", via);
	toggles++;
	if (home_open_amount > 0.0f)
		home_open_amount = 0.0f;
	else
		home_open_amount = 1.0f;
	server->home_to = home_open_amount;
}

/* Stub: records the closing and its place in the order; Home is closed after it. */
void
kwl_home_dismiss(
	struct kwl_server *server,
	const char *via)
{
	(void)via;
	dismisses++;
	dismiss_order = ++order;
	home_open_amount = 0.0f;
	server->home_to = 0.0f;
}

/* Stub: App Home's own tick. */
void
kwl_home_tick(
	struct kwl_server *server)
{
	(void)server;
}

/* Stub: the damage of App Home's clock. */
void
kwl_home_clock_damage(
	struct kwl_server *server)
{
	(void)server;
}

/* Records that a stub was called. */
static void
note(
	const char *name)
{
	size_t length;

	length = strlen(call_log);
	snprintf(call_log + length, sizeof(call_log) - length, "%s ", name);
}

/* Tells whether the named stub takes the event: it is the one that was chosen. */
static int
takes(
	const char *name)
{
	if (taker != NULL && strcmp(taker, name) == 0)
		return 1;
	return 0;
}

/* Stubs: the status popups, whether they are open (only the panel and the question are made to be), and their buttons, motions and keys. */
int
kwl_status_panel_is_open(void)
{
	return (int)status_open;
}

int
kwl_volume_is_open(void)
{
	return 0;
}

int
kwl_network_is_open(void)
{
	return 0;
}

int
kwl_bluetooth_is_open(void)
{
	return 0;
}

int
kwl_cloud_is_open(void)
{
	return 0;
}

int
kwl_power_menu_is_open(void)
{
	return 0;
}

int
kwl_bluetooth_ask_showing(void)
{
	return (int)ask_open;
}

int
kwl_bluetooth_ask_button(struct kwl_server *server, uint32_t button, uint32_t state)
{
	(void)server;
	(void)button;
	(void)state;
	note("ask");
	return takes("ask");
}

int
kwl_status_panel_button(struct kwl_server *server, uint32_t button, uint32_t state)
{
	(void)server;
	(void)button;
	note(state != 0U ? "status" : "status-release");
	return takes("status");
}

int
kwl_volume_button(struct kwl_server *server, uint32_t button, uint32_t state)
{
	(void)server;
	(void)button;
	(void)state;
	note("volume");
	return takes("volume");
}

int
kwl_network_button(struct kwl_server *server, uint32_t button, uint32_t state)
{
	(void)server;
	(void)button;
	(void)state;
	note("network");
	return takes("network");
}

int
kwl_bluetooth_button(struct kwl_server *server, uint32_t button, uint32_t state)
{
	(void)server;
	(void)button;
	(void)state;
	note("bluetooth");
	return takes("bluetooth");
}

int
kwl_cloud_button(struct kwl_server *server, uint32_t button, uint32_t state)
{
	(void)server;
	(void)button;
	(void)state;
	note("cloud");
	return takes("cloud");
}

int
kwl_power_menu_button(struct kwl_server *server, uint32_t button, uint32_t state)
{
	(void)server;
	(void)button;
	(void)state;
	note("power");
	return takes("power");
}

int
kwl_bluetooth_ask_motion(struct kwl_server *server)
{
	(void)server;
	note("ask");
	return takes("ask");
}

int
kwl_status_panel_motion(struct kwl_server *server)
{
	(void)server;
	note("status");
	return takes("status");
}

int
kwl_network_motion(struct kwl_server *server)
{
	(void)server;
	note("network");
	return takes("network");
}

int
kwl_bluetooth_motion(struct kwl_server *server)
{
	(void)server;
	note("bluetooth");
	return takes("bluetooth");
}

int
kwl_cloud_motion(struct kwl_server *server)
{
	(void)server;
	note("cloud");
	return takes("cloud");
}

int
kwl_volume_motion(struct kwl_server *server)
{
	(void)server;
	note("volume");
	return takes("volume");
}

int
kwl_home_motion(struct kwl_server *server)
{
	(void)server;
	note("home");
	return takes("home");
}

int
kwl_bar_popups_take_esc_release(uint32_t key, uint32_t state)
{
	(void)key;
	(void)state;
	note("esc");
	return takes("esc");
}

int
kwl_bluetooth_ask_key(struct kwl_server *server, uint32_t key, uint32_t state)
{
	(void)server;
	(void)key;
	(void)state;
	note("ask");
	return takes("ask");
}

int
kwl_status_panel_key(struct kwl_server *server, uint32_t key, uint32_t state)
{
	(void)server;
	(void)key;
	(void)state;
	note("status");
	return takes("status");
}

int
kwl_volume_key(struct kwl_server *server, uint32_t key, uint32_t state)
{
	(void)server;
	(void)key;
	(void)state;
	note("volume");
	return takes("volume");
}

int
kwl_network_key(struct kwl_server *server, uint32_t key, uint32_t state)
{
	(void)server;
	(void)key;
	(void)state;
	note("network");
	return takes("network");
}

int
kwl_bluetooth_key(struct kwl_server *server, uint32_t key, uint32_t state)
{
	(void)server;
	(void)key;
	(void)state;
	note("bluetooth");
	return takes("bluetooth");
}

int
kwl_cloud_key(struct kwl_server *server, uint32_t key, uint32_t state)
{
	(void)server;
	(void)key;
	(void)state;
	note("cloud");
	return takes("cloud");
}

int
kwl_power_menu_key(struct kwl_server *server, uint32_t key, uint32_t state)
{
	(void)server;
	(void)key;
	(void)state;
	note("power");
	return takes("power");
}

int
kwl_ime_home_key(struct kwl_server *server, uint32_t time, uint32_t key, uint32_t state)
{
	(void)server;
	(void)time;
	(void)key;
	(void)state;
	note("ime");
	return takes("ime");
}

int
kwl_home_key(struct kwl_server *server, uint32_t key, uint32_t state)
{
	(void)server;
	(void)key;
	(void)state;
	note("homekey");
	return takes("homekey");
}

/* Stub: a controller is not there. */
int
kwl_bluetooth_bar_width(void)
{
	return 0;
}

int
kwl_online_bar_width(struct kwl_server *server)
{
	(void)server;
	return 0;
}

/* Stub: the clock the recording mark's tick is given. */
uint64_t
kwl_milliseconds(void)
{
	return 0U;
}

/* Stub: nothing is recorded. */
int
kwl_recording_bar_width(void)
{
	return 0;
}

void
kwl_recording_bar_tick(struct kwl_server *server, uint64_t now)
{
	(void)server;
	(void)now;
}

int
kwl_record_mark_width(void)
{
	return 0;
}

void
kwl_record_mark_draw(struct kwl_server *server, struct kwl_list *command, unsigned slot, int32_t x, int32_t top, const float *ink)
{
	(void)server;
	(void)command;
	(void)slot;
	(void)x;
	(void)top;
	(void)ink;
}

/* Stub: where the status pill is is not asked of the drawing, which this test does not run. */
void
kwl_status_panel_place(struct kwl_server *server, unsigned slot, int32_t x, int32_t top, int32_t width, int32_t right)
{
	(void)server;
	(void)slot;
	(void)x;
	(void)top;
	(void)width;
	(void)right;
}

/* Stubs: the status modules' ticks; the volume's makes the frame dirty when tick_dirties says. */
void
kwl_network_tick(struct kwl_server *server)
{
	(void)server;
}

void
kwl_bluetooth_bar_tick(struct kwl_server *server)
{
	(void)server;
}

void
kwl_cloud_bar_tick(struct kwl_server *server)
{
	(void)server;
}

void
kwl_online_bar_tick(struct kwl_server *server)
{
	(void)server;
}

void
kwl_power_menu_tick(struct kwl_server *server)
{
	(void)server;
}

void
kwl_volume_tick(struct kwl_server *server)
{
	if (tick_dirties)
		server->dirty = 1U;
}

/* Stub: the daemons' register. */
void
kwl_threads_report(void)
{
	threads_reports++;
}

/* Stub: records the band's damage. */
void
kwl_damage_rect(struct kwl_server *server, int32_t left, int32_t top, int32_t right, int32_t bottom)
{
	(void)server;
	(void)left;
	damages++;
	damage_top = top;
	damage_right = right;
	damage_bottom = bottom;
}

/* Stub: records that the open popups were closed, and its place in the order. */
void
kwl_bar_popups_dismiss(struct kwl_server *server, unsigned keep, const char *via)
{
	(void)server;
	(void)keep;
	(void)via;
	popup_dismisses++;
	popup_dismiss_order = ++order;
	note("dismiss");
}

/* Stub: App Home's button; records what it was given and says what home_button_result says. */
int
kwl_home_button(struct kwl_server *server, uint32_t button, uint32_t state)
{
	(void)server;
	home_buttons++;
	home_button_value = button;
	home_button_state = state;
	note("homebutton");
	return home_button_result;
}

/*
 * Sets the server up as a window-mode session in the plain look with the bar
 * kept and ready, the pointer on the anchor.
 */
static void
make_server(
	struct kwl_server *server)
{
	unsigned index;

	server->glass = 0;
	server->windowed = 1;
	server->compose = (struct kwl_compose *)(uintptr_t)&windows[0];
	server->plain_bar.enabled = 1U;
	server->plain_bar.ready = 1U;
	server->pointer_output = KWL_PLANE_ANCHOR;
	server->power.percent = -1;
	for (index = 0U; index < WINDOWS; index++) {
		windows[index].kind = KWL_SURFACE;
		windows[index].id = 100U + index;
	}
	windows[0].map_order = 10U;
	windows[1].map_order = 30U;
	windows[2].map_order = 20U;
	windows[3].map_order = 5U;
	cover_object.id = 77U;
	app_count = 3U;
	top_window = NULL;
	cover = NULL;
}

/*
 * Puts the pointer at a place and presses the left button there.
 */
static void
press_at(
	struct kwl_server *server,
	int32_t x,
	int32_t y,
	int *taken)
{
	server->pointer_x = x;
	server->pointer_y = y;
	switched = NULL;
	switches = 0U;
	toggles = 0U;
	dismisses = 0U;
	toggle_via[0] = '\0';
	call_log[0] = '\0';
	*taken = kwl_plain_shell_button(server, KWL_BUTTON_LEFT, 1U);
}

/*
 * A press the bar does not take: a release, a press below the bar, on
 * another output, with the bar not kept, with the compose closed, while
 * locked.
 */
static void
case_guards(
	struct kwl_server *server)
{
	int taken;

	/* A release is not a press. */
	server->pointer_x = 1200;
	server->pointer_y = 10;
	taken = kwl_plain_shell_button(server, KWL_BUTTON_LEFT, 0U);
	check_int(taken, 0, "guard: a release is not taken as a press");
	check_int(server->plain_bar.pressed, 0, "guard: a release marks no press");

	/* Under the bar (y = 44 is the first row below). */
	press_at(server, 1200, 44, &taken);
	check_int(taken, 0, "guard: below the bar");
	check_int(server->plain_bar.pressed, 0, "guard: below the bar marks no press");
	check(strstr(call_log, "status") == NULL, "guard: below the bar asks no status panel");

	/* A head's bar is not this bar. */
	server->pointer_output = KWL_PLANE_ANCHOR + 1U;
	press_at(server, 1200, 10, &taken);
	check_int(taken, 0, "guard: on a head");
	server->pointer_output = KWL_PLANE_ANCHOR;

	/* The band not kept (no bar option). */
	server->plain_bar.enabled = 0U;
	press_at(server, 1200, 10, &taken);
	check_int(taken, 0, "guard: bar not kept");
	server->plain_bar.enabled = 1U;

	/* Resources not ready. */
	server->plain_bar.ready = 0U;
	press_at(server, 1200, 10, &taken);
	check_int(taken, 0, "guard: resources not ready");
	server->plain_bar.ready = 1U;

	/* Locked. */
	server->locked = 1;
	press_at(server, 1200, 10, &taken);
	check_int(taken, 0, "guard: locked");
	server->locked = 0;

	/* Nothing of these did anything. */
	check_int(switches, 0, "guard: nothing was brought forward");
}

/*
 * The clock's pill is the status panel's, as the status pill is: every
 * pixel of it asks the panel's button, and not the pixel after.
 */
static void
case_clock(
	struct kwl_server *server)
{
	int taken;

	press_at(server, 1140, 0, &taken);
	check_int(taken, 1, "clock: left edge is taken");
	check(strcmp(call_log, "status ") == 0, "clock: left edge asks the status panel");
	check_int(server->plain_bar.pressed, 1, "clock: the press is marked");
	check_int(server->plain_bar.press_button, KWL_BUTTON_LEFT, "clock: the button is kept");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);

	press_at(server, 1271, 43, &taken);
	check_int(taken, 1, "clock: the last pixel is taken");
	check(strcmp(call_log, "status ") == 0, "clock: the last pixel asks the status panel");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);

	/* Right of the pill is the strip: taken, nothing is asked. */
	press_at(server, 1272, 10, &taken);
	check_int(taken, 1, "clock: just right of the pill the strip takes it");
	check(strcmp(call_log, "") == 0, "clock: just right of the pill asks nothing");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);

	/* A right button on the clock is the bar's and does nothing. */
	server->pointer_x = 1200;
	server->pointer_y = 10;
	call_log[0] = '\0';
	taken = kwl_plain_shell_button(server, 0x111U, 1U);
	check_int(taken, 1, "clock: a right button is taken");
	check(strcmp(call_log, "") == 0, "clock: a right button asks nothing");
	check_int(server->plain_bar.press_button, 0x111U, "clock: its button is kept");
	check(kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U) == 0, "clock: the left release is not the right press's");
	check(kwl_plain_bar_release(server, 0x111U, 0U) == 1, "clock: the right release is");
}

/*
 * An icon brings its application's window forward: a one-window
 * application's only window, a two-window application's most recent (map
 * order 30) while none is on top, and its lowest (map order 10) while one
 * is.
 */
static void
case_apps(
	struct kwl_server *server)
{
	int taken;

	/* Slot 1 (x 92..125): one window, brought forward though it is on top already. */
	top_window = &windows[2];
	press_at(server, 92, 10, &taken);
	check_int(taken, 1, "app: slot 1 is taken");
	check(switched == &windows[2], "app: slot 1's only window");
	check_int(switches, 1, "app: slot 1 once");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);

	/* Slot 0 (x 58..91): two windows, none on top: the most recent (map order 30). */
	top_window = &windows[2];
	press_at(server, 58, 10, &taken);
	check(switched == &windows[1], "app: slot 0, none on top: the most recent window");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);

	/* Slot 0 with its most recent window on top: its lowest (map order 10). */
	top_window = &windows[1];
	press_at(server, 91, 43, &taken);
	check(switched == &windows[0], "app: slot 0, one on top: the lowest window");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);

	/* And again with the lowest on top: it walks to the lowest still (the pick's rule). */
	top_window = &windows[0];
	press_at(server, 70, 10, &taken);
	check(switched == &windows[0], "app: slot 0, the lowest on top: it stays");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);

	/* Slot 2 (x 126..159) is the third application. */
	press_at(server, 126, 10, &taken);
	check(switched == &windows[3], "app: slot 2's window");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);

	/* After the last icon (x 160) is the strip. */
	press_at(server, 160, 10, &taken);
	check_int(taken, 1, "app: after the last slot the strip takes it");
	check_int(switches, 0, "app: after the last slot brings nothing forward");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);
}

/*
 * The "+N" slot.  At width 386 with a clock text 100 wide the clock's pill is
 * [246, 378), the status pill (network and volume) [152, 236), the icons'
 * room [58, 136) (the pill's left less 16): two slots (78 / 34 is 2.3), so one
 * icon ([58, 92)) and "+2" in slot 1 ([92, 126)), for applications 1 and 2.  The one whose latest
 * window is the older (application 2, map order 5 against 20) is brought
 * forward, with its window 3.
 */
static void
case_more(
	struct kwl_server *server)
{
	int taken;

	output_width = 386U;
	app_count = 3U;

	/* The "+N" slot's first and last pixels. */
	press_at(server, 92, 10, &taken);
	check_int(taken, 1, "more: the slot is taken");
	check(switched == &windows[3], "more: the oldest hidden application's window");
	check_int(switches, 1, "more: one window forward");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);
	press_at(server, 125, 40, &taken);
	check(switched == &windows[3], "more: the slot's last pixel");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);

	/* The one icon shown is still application 0's. */
	top_window = &windows[2];
	press_at(server, 58, 10, &taken);
	check(switched == &windows[1], "more: the icon before the slot");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);

	/* Past the slot is the strip. */
	press_at(server, 126, 10, &taken);
	check_int(taken, 1, "more: past the slot the strip takes it");
	check_int(switches, 0, "more: past the slot brings nothing forward");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);

	output_width = 1280U;
}

/*
 * The strip and the status take a press and do nothing.
 */
static void
case_strip(
	struct kwl_server *server)
{
	int taken;

	press_at(server, 700, 20, &taken);
	check_int(taken, 1, "strip: taken");
	check_int(server->plain_bar.pressed, 1, "strip: marked");
	check_int(switches, 0, "strip: brings nothing forward");
	check(strcmp(call_log, "") == 0, "strip: asks nothing");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);

	/* The strip acts on neither App Home nor a window. */
	check_int(toggles + dismisses, 0, "strip: leaves App Home alone");

	/* Below the bar the press is not the bar's, with the bar hidden too. */
	server->plain_bar.hidden = 1U;
	cover = &cover_object;
	press_at(server, 700, 300, &taken);
	check_int(taken, 0, "strip: outside the bar is not taken");
	cover = NULL;
	server->plain_bar.hidden = 0U;
}

/*
 * The release: consumed once, only for the button the bar took, and only
 * after the bar took a press.
 */
static void
case_release(
	struct kwl_server *server)
{
	int taken;

	check_int(kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U), 0, "release: no press yet");

	press_at(server, 700, 20, &taken);
	check_int(kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 1U), 0, "release: a press is not a release");
	check_int(kwl_plain_bar_release(server, 0x111U, 0U), 0, "release: another button's");
	check_int(server->plain_bar.pressed, 1, "release: still pressed");
	check_int(kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U), 1, "release: the press's");
	check_int(server->plain_bar.pressed, 0, "release: over");
	check_int(kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U), 0, "release: once");

	/* A second press overwrites the first press's button. */
	server->pointer_x = 700;
	server->pointer_y = 20;
	(void)kwl_plain_shell_button(server, 0x111U, 1U);
	(void)kwl_plain_shell_button(server, KWL_BUTTON_LEFT, 1U);
	check_int(server->plain_bar.press_button, KWL_BUTTON_LEFT, "release: a later press's button wins");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);
}

/*
 * The launcher: its mark and the line after it ([0, 46)) toggle App Home on
 * the left button and nothing else; the first pixel past the line is the
 * strip.
 */
static void
case_launcher(
	struct kwl_server *server)
{
	int taken;

	home_open_amount = 0.0f;
	server->home_to = 0.0f;

	/* The first pixel opens Home. */
	press_at(server, 0, 0, &taken);
	check_int(taken, 1, "launcher: the first pixel is taken");
	check_int(toggles, 1, "launcher: the first pixel toggles Home");
	check(strcmp(toggle_via, "plain-launcher") == 0, "launcher: the reason is named");
	check_int(kwl_plain_home_shown(server), 1, "launcher: Home shows after it");
	check_int(server->plain_bar.pressed, 1, "launcher: the press is marked");
	check_int(dismisses, 0, "launcher: it does not dismiss");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);

	/* The last pixel closes it again. */
	press_at(server, 45, 43, &taken);
	check_int(taken, 1, "launcher: the last pixel is taken");
	check_int(toggles, 1, "launcher: the last pixel toggles Home");
	check_int(kwl_plain_home_shown(server), 0, "launcher: Home is away after it");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);

	/* The pixel past the line is the strip's. */
	press_at(server, 46, 10, &taken);
	check_int(taken, 1, "launcher: past the line the strip takes it");
	check_int(toggles, 0, "launcher: past the line toggles nothing");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);

	/* A right button is the bar's and toggles nothing. */
	server->pointer_x = 20;
	server->pointer_y = 20;
	toggles = 0U;
	taken = kwl_plain_shell_button(server, 0x111U, 1U);
	check_int(taken, 1, "launcher: a right button is taken");
	check_int(toggles, 0, "launcher: a right button toggles nothing");
	(void)kwl_plain_bar_release(server, 0x111U, 0U);

	/* A bar too narrow for the launcher has none (the layout says so). */
	output_width = 40U;
	press_at(server, 20, 10, &taken);
	check_int(toggles, 0, "launcher: a bar of width 40 has no launcher");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);
	output_width = 1280U;
}

/*
 * While App Home shows, a press on an application's icon or the "+N" slot
 * closes it before the window comes forward; a press on the clock asks the
 * status panel as the status pill does, and that and a press on the strip
 * leave Home open.
 */
static void
case_home_dismiss(
	struct kwl_server *server)
{
	int taken;

	/* An icon. */
	home_open_amount = 1.0f;
	server->home_to = 1.0f;
	top_window = NULL;
	press_at(server, 92, 10, &taken);
	check_int(taken, 1, "dismiss: an icon is taken");
	check_int(dismisses, 1, "dismiss: an icon dismisses Home");
	check_int(switches, 1, "dismiss: an icon brings its window forward");
	check(dismiss_order < switch_order, "dismiss: Home is dismissed before the window comes forward");
	check_int(kwl_plain_home_shown(server), 0, "dismiss: Home is away after an icon");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);

	/* The clock. */
	home_open_amount = 1.0f;
	server->home_to = 1.0f;
	press_at(server, 1200, 10, &taken);
	check_int(dismisses, 0, "dismiss: the clock leaves Home open");
	check(strcmp(call_log, "status ") == 0, "dismiss: the clock asks the status panel");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);

	/* The "+N" slot (width 386: one icon and the slot [92, 126)). */
	output_width = 386U;
	home_open_amount = 1.0f;
	server->home_to = 1.0f;
	press_at(server, 100, 10, &taken);
	check_int(dismisses, 1, "dismiss: the +N slot dismisses Home");
	check_int(switches, 1, "dismiss: the +N slot brings a window forward");
	check(dismiss_order < switch_order, "dismiss: Home is dismissed before the +N window comes forward");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);
	output_width = 1280U;

	/* The strip leaves Home open. */
	home_open_amount = 1.0f;
	server->home_to = 1.0f;
	press_at(server, 700, 20, &taken);
	check_int(taken, 1, "dismiss: the strip is taken");
	check_int(dismisses, 0, "dismiss: the strip leaves Home open");
	check_int(kwl_plain_home_shown(server), 1, "dismiss: Home still shows after the strip");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);

	home_open_amount = 0.0f;
	server->home_to = 0.0f;
}

/*
 * A fullscreen window keeps the bar away, and App Home brings it back over
 * the window until Home closes.
 */
static void
case_home_cover(
	struct kwl_server *server)
{
	int shown;

	home_open_amount = 0.0f;
	server->home_to = 0.0f;

	/* A fullscreen window takes the bar away; the bar is not shown. */
	cover = &cover_object;
	shown = kwl_plain_bar_shown(server);
	check_int(shown, 0, "cover: hidden under a fullscreen window");
	check_int(server->plain_bar.hidden, 1, "cover: hidden is noted");
	check_int(server->bar_hidden, 1, "cover: bar_hidden follows");

	/* A press on the hidden bar's place is not the bar's. */
	server->pointer_x = 1200;
	server->pointer_y = 10;
	check_int(kwl_plain_shell_button(server, KWL_BUTTON_LEFT, 1U), 0, "cover: a press on the hidden bar is not taken");

	/* App Home opens: the bar is over the fullscreen window and takes presses. */
	home_open_amount = 1.0f;
	server->home_to = 1.0f;
	shown = kwl_plain_bar_shown(server);
	check_int(shown, 1, "cover: the bar shows while Home does");
	check_int(server->plain_bar.hidden, 0, "cover: hidden is over while Home shows");
	check_int(server->bar_hidden, 0, "cover: bar_hidden is back while Home shows");
	check_int(kwl_plain_shell_button(server, KWL_BUTTON_LEFT, 1U), 1, "cover: a press on the bar over Home is taken");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);

	/* Home closes: the fullscreen window takes the bar away again. */
	home_open_amount = 0.0f;
	server->home_to = 0.0f;
	shown = kwl_plain_bar_shown(server);
	check_int(shown, 0, "cover: hidden again when Home closes");
	check_int(server->plain_bar.hidden, 1, "cover: hidden is noted again");
	check_int(server->bar_hidden, 1, "cover: bar_hidden follows again");

	/* The fullscreen window leaves: the bar is back. */
	cover = NULL;
	shown = kwl_plain_bar_shown(server);
	check_int(shown, 1, "cover: back after the fullscreen window leaves");
	check_int(server->bar_hidden, 0, "cover: bar_hidden is back");

	/* No Home without the resources, the window mode or a quiet screen. */
	home_open_amount = 1.0f;
	server->home_to = 1.0f;
	server->plain_bar.ready = 0U;
	check_int(kwl_plain_home_shown(server), 0, "cover: no Home before the resources are ready");
	server->plain_bar.ready = 1U;
	server->locked = 1;
	check_int(kwl_plain_home_shown(server), 0, "cover: no Home while locked");
	server->locked = 0;
	server->plain_bar.enabled = 0U;
	check_int(kwl_plain_home_shown(server), 0, "cover: no Home without the band");
	server->plain_bar.enabled = 1U;
	check_int(kwl_plain_home_shown(server), 1, "cover: Home shows with all of them");
	home_open_amount = 0.0f;
	server->home_to = 0.0f;
}

/*
 * Puts the popups, App Home and the call log back to their quiet state.
 */
static void
reset_route(
	struct kwl_server *server)
{
	status_open = 0U;
	ask_open = 0U;
	taker = NULL;
	call_log[0] = '\0';
	home_buttons = 0U;
	home_button_result = 0;
	popup_dismisses = 0U;
	toggles = 0U;
	switches = 0U;
	home_open_amount = 0.0f;
	server->home_to = 0.0f;
	server->home_press = 0U;
	server->home_page_press = 0U;
	server->plain_bar.pressed = 0U;
	server->pointer_output = KWL_PLANE_ANCHOR;
}

/*
 * Presses the left button at a place and gives back what the shell took.
 */
static int
shell_press(
	struct kwl_server *server,
	int32_t x,
	int32_t y)
{
	server->pointer_x = x;
	server->pointer_y = y;
	call_log[0] = '\0';
	return kwl_plain_shell_button(server, KWL_BUTTON_LEFT, 1U);
}

/*
 * The status pill: the network's and the volume's slots always show, and with
 * a battery that is three slots of 34 and two pads of 8 wide, 118, ending 10
 * before the clock's pill at 1140, so [1012, 1130).  A press on it or on the
 * 10 between it and the clock's goes to the status panel and is the bar's
 * (its release is consumed); the pixel before it is the strip.
 */
static void
case_route_status(
	struct kwl_server *server)
{
	int taken;

	reset_route(server);
	server->power.percent = 50;

	taken = shell_press(server, 1012, 20);
	check_int(taken, 1, "status: the pill's first pixel is taken");
	check(strcmp(call_log, "status ") == 0, "status: the panel's button is asked once");
	check_int(server->plain_bar.pressed, 1, "status: the press is the bar's");
	check_int(toggles, 0, "status: Home is left alone");
	check_int(kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U), 1, "status: its release is consumed");

	taken = shell_press(server, 1129, 20);
	check_int(taken, 1, "status: the pill's last pixel is taken");
	check(strcmp(call_log, "status ") == 0, "status: the last pixel asks the panel");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);

	taken = shell_press(server, 1011, 20);
	check_int(taken, 1, "status: the pixel before the pill is the strip's");
	check(strcmp(call_log, "") == 0, "status: the pixel before the pill asks no popup");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);

	taken = shell_press(server, 1130, 20);
	check_int(taken, 1, "status: the gap before the clock is taken");
	check(strcmp(call_log, "status ") == 0, "status: the gap asks the panel");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);

	taken = shell_press(server, 1139, 20);
	check_int(taken, 1, "status: the gap's last pixel is taken");
	check(strcmp(call_log, "status ") == 0, "status: the gap's last pixel asks the panel");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);

	server->power.percent = -1;
}

/*
 * The tick: what the status modules change on their own damages the band
 * alone while no popup and no Home is drawn, and is left a whole frame's
 * dirty otherwise; the daemons' register is told once; a popup does not
 * outlive a bar that is not shown.
 */
static void
case_tick(
	struct kwl_server *server)
{
	reset_route(server);
	server->width = 1280U;
	damages = 0U;
	threads_reports = 0U;
	server->threads_told = 0U;

	/* Nothing changed: no dirty, no damage, and the register is told once. */
	tick_dirties = 0U;
	server->dirty = 0U;
	kwl_plain_shell_tick(server);
	check_int(server->dirty, 0, "tick: a quiet tick leaves nothing dirty");
	check_int(damages, 0, "tick: a quiet tick damages nothing");
	check_int(threads_reports, 1, "tick: the register is told on the first tick");
	kwl_plain_shell_tick(server);
	check_int(threads_reports, 1, "tick: and only once");

	/* A change, nothing drawn under it: the band alone. */
	tick_dirties = 1U;
	server->dirty = 0U;
	kwl_plain_shell_tick(server);
	check_int(server->dirty, 0, "tick: the band's change is not a whole frame's");
	check_int(damages, 1, "tick: the band is damaged once");
	check_int(damage_right, 1280, "tick: the band's width");
	check_int(damage_bottom, KWL_PLAIN_BAR_HEIGHT, "tick: the band's height");
	check_int(damage_top, 0, "tick: from the top");

	/* The frame was already dirty: it stays so, with no band's damage. */
	damages = 0U;
	server->dirty = 1U;
	kwl_plain_shell_tick(server);
	check_int(server->dirty, 1, "tick: an already dirty frame stays dirty");
	check_int(damages, 0, "tick: and takes no band's damage");

	/* A popup is open: the whole frame is drawn again. */
	status_open = 1U;
	server->dirty = 0U;
	kwl_plain_shell_tick(server);
	check_int(server->dirty, 1, "tick: an open popup's change is a whole frame's");
	check_int(damages, 0, "tick: with no band's damage");
	check_int(popup_dismisses, 0, "tick: the popup stays while the bar shows");

	/* App Home shows: the same. */
	status_open = 0U;
	home_open_amount = 1.0f;
	server->home_to = 1.0f;
	server->dirty = 0U;
	kwl_plain_shell_tick(server);
	check_int(server->dirty, 1, "tick: Home's frame is whole too");
	check_int(damages, 0, "tick: Home's frame takes no band's damage");
	home_open_amount = 0.0f;
	server->home_to = 0.0f;

	/* A popup open while a fullscreen window took the bar away is closed. */
	tick_dirties = 0U;
	status_open = 1U;
	cover = &cover_object;
	popup_dismisses = 0U;
	server->dirty = 0U;
	kwl_plain_shell_tick(server);
	check_int(popup_dismisses, 1, "tick: a popup does not outlive the bar");
	cover = NULL;
	(void)kwl_plain_bar_shown(server);
	status_open = 0U;
}

/*
 * While a popup is open it takes every button in the glass look's order:
 * the pairing's question, the panel, volume, network, Bluetooth, the power
 * menu; a press on the launcher or an icon closes the popups first and is
 * then the bar's.
 */
static void
case_route_popups(
	struct kwl_server *server)
{
	int taken;

	/* A press on the strip with the panel open goes to each popup in turn. */
	reset_route(server);
	status_open = 1U;
	taken = shell_press(server, 700, 20);
	check_int(taken, 1, "popups: a press on the strip is taken");
	check(strcmp(call_log, "ask status volume network bluetooth cloud power ") == 0, "popups: the order of the glass look");
	check_int(server->plain_bar.pressed, 0, "popups: the bar took no press");
	check_int(popup_dismisses, 0, "popups: nothing was closed");

	/* The first that takes it ends the walk. */
	taker = "volume";
	taken = shell_press(server, 700, 20);
	check_int(taken, 1, "popups: volume takes it");
	check(strcmp(call_log, "ask status volume ") == 0, "popups: the walk ends at the one that took it");

	/* The pairing's question counts as a popup. */
	reset_route(server);
	ask_open = 1U;
	taken = shell_press(server, 700, 20);
	check_int(taken, 1, "popups: the question's press is taken");
	check(strcmp(call_log, "ask status volume network bluetooth cloud power ") == 0, "popups: the question opens the walk");

	/* A press below the bar is the popups' too, and a release. */
	reset_route(server);
	status_open = 1U;
	taken = shell_press(server, 500, 300);
	check_int(taken, 1, "popups: a press below the bar is taken");
	check(strcmp(call_log, "ask status volume network bluetooth cloud power ") == 0, "popups: below the bar the walk is the same");
	call_log[0] = '\0';
	taken = kwl_plain_shell_button(server, KWL_BUTTON_LEFT, 0U);
	check_int(taken, 1, "popups: a release is taken");
	check(strcmp(call_log, "ask status-release volume network bluetooth cloud power ") == 0, "popups: a release walks too");

	/* A press on the status pill is the popups' (they close or move on). */
	server->power.percent = 50;
	taken = shell_press(server, 1100, 20);
	check_int(taken, 1, "popups: the status pill is taken");
	check(strcmp(call_log, "ask status volume network bluetooth cloud power ") == 0, "popups: the status pill is the popups'");
	check_int(server->plain_bar.pressed, 0, "popups: the pill's press is not the bar's");

	/* The gap between it and the clock's is the same. */
	taken = shell_press(server, 1135, 20);
	check_int(taken, 1, "popups: the gap is taken");
	check(strcmp(call_log, "ask status volume network bluetooth cloud power ") == 0, "popups: the gap is the popups'");
	check_int(popup_dismisses, 0, "popups: the gap closes nothing first");
	check_int(server->plain_bar.pressed, 0, "popups: the gap's press is not the bar's");
	server->power.percent = -1;

	/* The launcher: the popups close, then Home toggles. */
	reset_route(server);
	status_open = 1U;
	taken = shell_press(server, 20, 20);
	check_int(taken, 1, "popups: the launcher is taken");
	check(strcmp(call_log, "dismiss ") == 0, "popups: the launcher asks no popup");
	check_int(popup_dismisses, 1, "popups: the launcher closes the popups");
	check_int(toggles, 1, "popups: the launcher then toggles Home");
	check_int(server->plain_bar.pressed, 1, "popups: the launcher's press is the bar's");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);

	/* The clock is the panel's as the status pill is: the open panel takes it (and closes), nothing is closed first. */
	reset_route(server);
	status_open = 1U;
	taker = "status";
	taken = shell_press(server, 1200, 20);
	check_int(taken, 1, "popups: the clock is taken");
	check(strcmp(call_log, "ask status ") == 0, "popups: the clock is the popups'");
	check_int(popup_dismisses, 0, "popups: the clock closes nothing first");
	check_int(server->plain_bar.pressed, 0, "popups: the clock's press is not the bar's");

	/* An icon: the popups close before the window comes forward. */
	reset_route(server);
	status_open = 1U;
	top_window = NULL;
	order = 0U;
	taken = shell_press(server, 92, 20);
	check_int(taken, 1, "popups: an icon is taken");
	check_int(popup_dismisses, 1, "popups: an icon closes the popups");
	check_int(switches, 1, "popups: an icon brings its window forward");
	check(popup_dismiss_order < switch_order, "popups: closed before the window comes forward");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);

	reset_route(server);
}

/*
 * App Home takes the presses below the bar and every release while it shows
 * (the bar's parts stay the bar's), and a release of a press it started
 * even after it is gone; with Home away a press below the bar is the client's.
 */
static void
case_route_home(
	struct kwl_server *server)
{
	int taken;

	/* Home shows: a press below the bar is Home's, whatever Home says. */
	reset_route(server);
	home_open_amount = 1.0f;
	server->home_to = 1.0f;
	home_button_result = 1;
	taken = shell_press(server, 500, 300);
	check_int(taken, 1, "home: a press below the bar is taken");
	check_int(home_buttons, 1, "home: Home's button is asked once");
	check_int(home_button_value, KWL_BUTTON_LEFT, "home: with the button pressed");
	check_int(home_button_state, 1, "home: as a press");
	check(strcmp(call_log, "homebutton ") == 0, "home: and nothing else is asked");

	/* Home not taking it still keeps it from the client while it shows. */
	home_button_result = 0;
	taken = shell_press(server, 500, 300);
	check_int(taken, 1, "home: a press Home did not take is still not the client's");

	/* A release is Home's while it shows. */
	call_log[0] = '\0';
	home_buttons = 0U;
	taken = kwl_plain_shell_button(server, KWL_BUTTON_LEFT, 0U);
	check_int(taken, 1, "home: a release is taken");
	check_int(home_buttons, 1, "home: a release is asked of Home");
	check_int(home_button_state, 0, "home: as a release");

	/* A press on the bar is the bar's, not Home's. */
	home_buttons = 0U;
	taken = shell_press(server, 700, 20);
	check_int(taken, 1, "home: a press on the strip is taken");
	check_int(home_buttons, 0, "home: the strip is not asked of Home");
	check_int(server->plain_bar.pressed, 1, "home: the strip's press is the bar's");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);

	/* A press Home started is Home's even over the bar. */
	server->home_page_press = 1U;
	home_buttons = 0U;
	taken = shell_press(server, 20, 20);
	check_int(taken, 1, "home: a held press over the launcher is taken");
	check_int(home_buttons, 1, "home: a held press goes to Home");
	check_int(toggles, 0, "home: and does not toggle it");
	server->home_page_press = 0U;

	/* Home away: a press below the bar is the client's, and Home hears nothing. */
	reset_route(server);
	taken = shell_press(server, 500, 300);
	check_int(taken, 0, "home: with Home away a press below the bar is the client's");
	check_int(home_buttons, 0, "home: with Home away it is not asked");
	check(strcmp(call_log, "") == 0, "home: with Home away no popup is asked");
	call_log[0] = '\0';
	taken = kwl_plain_shell_button(server, KWL_BUTTON_LEFT, 0U);
	check_int(taken, 0, "home: with Home away a release is the client's");

	/* A press Home started is released to it after Home is gone, and its answer stands. */
	server->home_press = 1U;
	home_button_result = 0;
	taken = kwl_plain_shell_button(server, KWL_BUTTON_LEFT, 0U);
	check_int(home_buttons, 1, "home: a held press's release is asked of Home");
	check_int(taken, 0, "home: and Home's answer stands");
	home_button_result = 1;
	taken = kwl_plain_shell_button(server, KWL_BUTTON_LEFT, 0U);
	check_int(taken, 1, "home: Home's answer stands when it takes it");

	/* No bar, no shell: a hidden bar takes nothing, Home or not. */
	reset_route(server);
	server->plain_bar.enabled = 0U;
	home_open_amount = 1.0f;
	server->home_to = 1.0f;
	taken = shell_press(server, 500, 300);
	check_int(taken, 0, "home: without the bar the shell takes nothing");
	server->plain_bar.enabled = 1U;
	reset_route(server);
}

/*
 * A motion goes to the open popups in the glass look's order (the pairing's
 * question, the panel, network, Bluetooth, volume), then to Home while a
 * press of its is held; while Home shows the clients hear none.
 */
static void
case_motion(
	struct kwl_server *server)
{
	reset_route(server);

	/* Nothing open, Home away: the client's. */
	check_int(kwl_plain_shell_motion(server), 0, "motion: nothing open, Home away is the client's");
	check(strcmp(call_log, "ask status network bluetooth cloud volume ") == 0, "motion: the popups are asked in the glass look's order");

	/* A popup that takes it ends the walk. */
	call_log[0] = '\0';
	taker = "network";
	check_int(kwl_plain_shell_motion(server), 1, "motion: a popup takes it");
	check(strcmp(call_log, "ask status network ") == 0, "motion: the walk ends there");
	taker = NULL;

	/* Home shows and no press is held: taken, Home is not asked (no redraw for a hover). */
	call_log[0] = '\0';
	home_open_amount = 1.0f;
	server->home_to = 1.0f;
	check_int(kwl_plain_shell_motion(server), 1, "motion: Home shows, the client hears none");
	check(strcmp(call_log, "ask status network bluetooth cloud volume ") == 0, "motion: Home is not asked for a hover");

	/* A press of Home's is held: Home is asked and follows it. */
	call_log[0] = '\0';
	server->home_press = 1U;
	taker = "home";
	check_int(kwl_plain_shell_motion(server), 1, "motion: a held press is followed");
	check(strcmp(call_log, "ask status network bluetooth cloud volume home ") == 0, "motion: Home is asked after the popups");
	taker = NULL;

	/* Held, Home not taking it, still shown: still not the client's. */
	call_log[0] = '\0';
	check_int(kwl_plain_shell_motion(server), 1, "motion: a held press Home leaves is still not the client's");
	server->home_press = 0U;

	/* A page press held with Home gone: Home is asked, and nothing takes it. */
	reset_route(server);
	server->home_page_press = 1U;
	check_int(kwl_plain_shell_motion(server), 0, "motion: a held page press with Home gone is the client's");
	check(strcmp(call_log, "ask status network bluetooth cloud volume home ") == 0, "motion: Home is asked for the held page press");
	reset_route(server);
}

/*
 * A key goes to the popups in the glass look's order (the Escape release,
 * the question, the panel, volume, network, Bluetooth, the power menu), and
 * while Home shows to the input method serving its search and then Home,
 * which takes every key.
 */
static void
case_key(
	struct kwl_server *server)
{
	reset_route(server);

	/* Nothing open, Home away: the client's. */
	check_int(kwl_plain_shell_key(server, 0U, 30U, 1U), 0, "key: nothing open, Home away is the client's");
	check(strcmp(call_log, "esc ask status volume network bluetooth cloud power ") == 0, "key: the order of the glass look");

	/* The Escape release a closed popup left. */
	call_log[0] = '\0';
	taker = "esc";
	check_int(kwl_plain_shell_key(server, 0U, 1U, 0U), 1, "key: the Escape release is taken");
	check(strcmp(call_log, "esc ") == 0, "key: nothing else is asked");

	/* The last popup in the order. */
	call_log[0] = '\0';
	taker = "power";
	check_int(kwl_plain_shell_key(server, 0U, 30U, 1U), 1, "key: the power menu takes it");
	check(strcmp(call_log, "esc ask status volume network bluetooth cloud power ") == 0, "key: the walk reached the power menu");

	/* Home shows: the input method first, then Home, and every key is taken. */
	home_open_amount = 1.0f;
	server->home_to = 1.0f;
	taker = NULL;
	call_log[0] = '\0';
	check_int(kwl_plain_shell_key(server, 0U, 30U, 1U), 1, "key: Home takes every key");
	check(strcmp(call_log, "esc ask status volume network bluetooth cloud power ime homekey ") == 0, "key: the input method then Home");

	/* The input method serving the search takes it before Home. */
	call_log[0] = '\0';
	taker = "ime";
	check_int(kwl_plain_shell_key(server, 0U, 30U, 1U), 1, "key: the input method takes it");
	check(strcmp(call_log, "esc ask status volume network bluetooth cloud power ime ") == 0, "key: Home is not asked after it");

	/* A popup takes a key before Home does. */
	call_log[0] = '\0';
	taker = "status";
	check_int(kwl_plain_shell_key(server, 0U, 30U, 1U), 1, "key: a popup takes it before Home");
	check(strcmp(call_log, "esc ask status ") == 0, "key: Home is not asked");
	reset_route(server);
}
