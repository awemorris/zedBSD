/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the plain look's bar taking presses (the input part of
 * userland/desktop/wayland/plain-bar.c): which press the bar takes and what
 * it does with it, the release it consumes, and the tap of Super over a
 * fullscreen window.
 *
 * The compositor's other parts are stubbed: the applications' list, the
 * output, the text's width and the two calls a press ends in (the window
 * brought forward and the calendar opened), which record what they are
 * given.  The expected values are worked out from the rules of
 * plain-bar-layout.h (width 1280, a clock text 100 wide, no status, three
 * applications: the launcher is [0, 46), the clock's pill is [1140, 1272),
 * the icons' slots are [58, 92), [92, 126), [126, 160)), not from the
 * code's output.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/wayland -Iuserland/desktop/include -no-pie -Wl,--unresolved-symbols=ignore-all \
 *    -fsanitize=address,undefined tests/wayland-plain-bar-input-host-test.c \
 *    -o <out> -pthread -lm && <out>
 */

#include "userland/desktop/wayland/plain-bar-layout.c"
#include "userland/desktop/wayland/plain-bar.c"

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

/* What the stubs were asked: the window brought forward and the calendar's opening. */
static struct kwl_object *switched;
static unsigned switches;
static unsigned calendar_opens;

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
static void case_super(struct kwl_server *server);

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
	case_super(server);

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
}

/* Stub: records the calendar's opening. */
int
kwl_home_open_app(
	struct kwl_server *server,
	const char *name,
	const char *via,
	int *running)
{
	(void)server;
	(void)via;
	check(strcmp(name, "Calendar") == 0, "the clock opens the Calendar");
	*running = 0;
	calendar_opens++;
	return 0;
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
	calendar_opens = 0U;
	*taken = kwl_plain_bar_button(server, KWL_BUTTON_LEFT, 1U);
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
	taken = kwl_plain_bar_button(server, KWL_BUTTON_LEFT, 0U);
	check_int(taken, 0, "guard: a release is not taken as a press");
	check_int(server->plain_bar.pressed, 0, "guard: a release marks no press");

	/* Under the bar (y = 44 is the first row below). */
	press_at(server, 1200, 44, &taken);
	check_int(taken, 0, "guard: below the bar");
	check_int(server->plain_bar.pressed, 0, "guard: below the bar marks no press");
	check_int(calendar_opens, 0, "guard: below the bar opens nothing");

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
 * The clock's pill opens the Calendar: every pixel of it, and not the pixel
 * before.
 */
static void
case_clock(
	struct kwl_server *server)
{
	int taken;

	press_at(server, 1140, 0, &taken);
	check_int(taken, 1, "clock: left edge is taken");
	check_int(calendar_opens, 1, "clock: left edge opens the calendar");
	check_int(server->plain_bar.pressed, 1, "clock: the press is marked");
	check_int(server->plain_bar.press_button, KWL_BUTTON_LEFT, "clock: the button is kept");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);

	press_at(server, 1271, 43, &taken);
	check_int(taken, 1, "clock: the last pixel is taken");
	check_int(calendar_opens, 1, "clock: the last pixel opens the calendar");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);

	/* Right of the pill is the strip: taken, nothing opens. */
	press_at(server, 1272, 10, &taken);
	check_int(taken, 1, "clock: just right of the pill the strip takes it");
	check_int(calendar_opens, 0, "clock: just right of the pill opens nothing");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);

	/* A right button on the clock is the bar's and does nothing. */
	server->pointer_x = 1200;
	server->pointer_y = 10;
	calendar_opens = 0U;
	taken = kwl_plain_bar_button(server, 0x111U, 1U);
	check_int(taken, 1, "clock: a right button is taken");
	check_int(calendar_opens, 0, "clock: a right button opens nothing");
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
 * The "+N" slot.  At width 292 with a clock text 100 wide the clock's pill is
 * [152, 284), the icons' room [58, 136): two slots (78 / 34 is 2.3), so one
 * icon ([58, 92)) and "+2" in slot 1 ([92, 126)), for applications 1 and 2.  The one whose latest
 * window is the older (application 2, map order 5 against 20) is brought
 * forward, with its window 3.
 */
static void
case_more(
	struct kwl_server *server)
{
	int taken;

	output_width = 292U;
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
	check_int(switches + calendar_opens, 0, "strip: does nothing");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);

	/* A press on the strip while Super's peek shows the bar ends the peek only when it is outside the bar. */
	server->plain_bar.peek = 1U;
	press_at(server, 700, 20, &taken);
	check_int(server->plain_bar.peek, 0, "strip: an acting press ends the peek");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);
	server->plain_bar.peek = 1U;
	server->plain_bar.hidden = 1U;
	cover = &cover_object;
	press_at(server, 700, 300, &taken);
	check_int(taken, 0, "strip: outside the bar is not taken");
	check_int(server->plain_bar.peek, 0, "strip: outside the bar ends the peek");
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
	(void)kwl_plain_bar_button(server, 0x111U, 1U);
	(void)kwl_plain_bar_button(server, KWL_BUTTON_LEFT, 1U);
	check_int(server->plain_bar.press_button, KWL_BUTTON_LEFT, "release: a later press's button wins");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);
}

/*
 * A tap of Super shows the bar over a fullscreen window and puts it away
 * again; without a fullscreen window it does nothing.
 */
static void
case_super(
	struct kwl_server *server)
{
	int shown;

	/* No fullscreen window: nothing to show. */
	kwl_plain_bar_super(server);
	check_int(server->plain_bar.peek, 0, "super: nothing hidden, nothing peeked");

	/* A fullscreen window takes the bar away; the bar is not shown. */
	cover = &cover_object;
	shown = kwl_plain_bar_shown(server);
	check_int(shown, 0, "super: hidden under a fullscreen window");
	check_int(server->plain_bar.hidden, 1, "super: hidden is noted");
	check_int(server->bar_hidden, 1, "super: bar_hidden follows");

	/* A press on the hidden bar's place is not the bar's. */
	server->pointer_x = 1200;
	server->pointer_y = 10;
	check_int(kwl_plain_bar_button(server, KWL_BUTTON_LEFT, 1U), 0, "super: a press on the hidden bar is not taken");

	/* The tap shows it; a press on it works. */
	server->dirty = 0;
	kwl_plain_bar_super(server);
	check_int(server->plain_bar.peek, 1, "super: the tap peeks");
	check_int(server->dirty, 1, "super: the tap redraws");
	shown = kwl_plain_bar_shown(server);
	check_int(shown, 1, "super: the peeked bar is shown");
	check_int(kwl_plain_bar_button(server, KWL_BUTTON_LEFT, 1U), 1, "super: a press on the peeked bar is taken");
	check_int(server->plain_bar.peek, 0, "super: the acting press ends the peek");
	(void)kwl_plain_bar_release(server, KWL_BUTTON_LEFT, 0U);

	/* Tapped twice: shown, then away. */
	kwl_plain_bar_super(server);
	kwl_plain_bar_super(server);
	check_int(server->plain_bar.peek, 0, "super: the second tap puts it away");

	/* The fullscreen window leaves: the bar is back and the peek is over. */
	kwl_plain_bar_super(server);
	cover = NULL;
	shown = kwl_plain_bar_shown(server);
	check_int(shown, 1, "super: back after the fullscreen window leaves");
	check_int(server->plain_bar.peek, 0, "super: the peek ended with the cover");
	check_int(server->bar_hidden, 0, "super: bar_hidden is back");
}
