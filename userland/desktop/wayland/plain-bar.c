/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The plain look's system bar (see plain-bar.h): the drawing, the minute's
 * tick, and the compose's hand-over.  The pure rules (where each part is) are
 * in plain-bar-layout.c; the resources (the glyph atlas and the application
 * tiles) are the glass code's, made in their text-only form.
 */

#include "kwl.h"
#include "apps-bar.h"
#include "desktop.h"
#include "glass.h"
#include "ime.h"
#include "language.h"
#include "media.h"
#include "plain-bar.h"
#include "plain-bar-layout.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

/* The longest clock text (a short date and time). */
#define PLAIN_CLOCK_SIZE	64

/* Forward declarations. */
static void plain_bar_inputs(struct kwl_server *server, const char *clock, unsigned apps, struct kwl_plain_bar_inputs *inputs);
static void plain_bar_measure(struct kwl_server *server, struct apps_view *view, struct kwl_plain_bar_layout *layout, struct kwl_plane_rect *output, char *clock, size_t size);
static void plain_bar_press_app(struct kwl_server *server, const struct apps_view *view, const struct kwl_plain_bar_layout *layout, int slot);
static void plain_bar_strip_colours(const struct kwl_server *server, float *strip, float *hairline);
static void plain_bar_draw_apps(struct kwl_server *server, struct kwl_list *command, const struct kwl_plain_bar_layout *layout, const struct apps_view *view, const struct glass_bar_colours *colours);
static void plain_bar_log(struct kwl_server *server, const struct kwl_plain_bar_layout *layout);

/*
 * Gives the height that windows keep clear of at the top of the output.
 *
 * It is the bar's height while the plain look keeps the band, whatever the
 * resources, the GPU, a fullscreen window or the window mode are doing.
 */
int32_t
kwl_plain_bar_top(
	const struct kwl_server *server)
{
	/* The glass look has its own bar. */
	if (server->glass)
		return 0;

	/* The band is not kept. */
	if (!server->plain_bar.enabled)
		return 0;

	/* The band is the bar's height. */
	return KWL_PLAIN_BAR_HEIGHT;
}

/*
 * Tells whether the bar is drawn in this frame.
 *
 * It first brings the hidden state up to date with a fullscreen window
 * that covers the bar, and logs the change.
 */
int
kwl_plain_bar_shown(
	struct kwl_server *server)
{
	struct kwl_object *cover;
	int32_t top;

	/* Without the band there is nothing to show, and the glass look's state is not touched. */
	top = kwl_plain_bar_top(server);
	if (top == 0)
		return 0;

	/* The fullscreen window the bar keeps away from, if any; App Home brings the bar over it. */
	cover = NULL;
	if (!kwl_plain_home_shown(server))
		cover = kwl_glass_bar_cover(server);

	/* A fullscreen window took the bar away. */
	if (cover != NULL && !server->plain_bar.hidden) {
		server->plain_bar.hidden = 1U;
		server->bar_hidden = 1U;
		printf("KWL PLAIN bar hidden fullscreen=%u\n", cover->id);
	}

	/* The bar comes back. */
	if (cover == NULL && server->plain_bar.hidden) {
		server->plain_bar.hidden = 0U;
		server->bar_hidden = 0U;
		printf("KWL PLAIN bar back\n");
	}

	/* Not drawn until the resources are ready. */
	if (!server->plain_bar.ready)
		return 0;

	/* Not drawn without an open compose, or outside the window mode. */
	if (server->compose == NULL)
		return 0;
	if (!server->windowed)
		return 0;

	/* The login screen, the lock screen and a screen that is off have their own faces. */
	if (server->greeter)
		return 0;
	if (server->locked)
		return 0;
	if (server->screen_off)
		return 0;

	/* A fullscreen window keeps the bar away. */
	if (server->plain_bar.hidden)
		return 0;

	/* Succeeded: the bar is drawn. */
	return 1;
}

/*
 * Tells whether App Home shows in this frame on the plain look.
 *
 * The same ground as the bar's own (the band kept, the resources ready, the
 * compose open, the window mode, no login, lock or dark screen), without
 * the bar's fullscreen state, which Home itself decides.
 */
int
kwl_plain_home_shown(
	struct kwl_server *server)
{
	float progress;

	/* Without the band the plain look has no Home, and the glass look has its own. */
	if (kwl_plain_bar_top(server) == 0)
		return 0;

	/* Not drawn until the resources are ready. */
	if (!server->plain_bar.ready)
		return 0;

	/* Not drawn without an open compose, or outside the window mode. */
	if (server->compose == NULL)
		return 0;
	if (!server->windowed)
		return 0;

	/* The login screen, the lock screen and a screen that is off have their own faces. */
	if (server->greeter)
		return 0;
	if (server->locked)
		return 0;
	if (server->screen_off)
		return 0;

	/* App Home, opening, open or closing. */
	progress = kwl_home_progress(server);
	if (progress > 0.0f || server->home_to > 0.0f)
		return 1;

	/* Closed. */
	return 0;
}

/*
 * Draws the bar over the windows and their popups.
 *
 * The strip, the launcher and the applications' icons on the left and the
 * status and the clock in one pill on the right, all solid and all inside the
 * band.
 */
void
kwl_plain_bar_draw(
	struct kwl_server *server,
	struct kwl_list *command)
{
	struct apps_view view;
	struct kwl_plain_bar_layout layout;
	struct glass_bar_colours colours;
	struct kwl_plane_rect output;
	char clock[PLAIN_CLOCK_SIZE];
	float strip[4];
	float hairline[4];
	int32_t island_x;
	int32_t island_right;
	unsigned flags;
	int shown;

	/* Nothing while the bar is not shown. */
	shown = kwl_plain_bar_shown(server);
	if (!shown)
		return;

	/* The windows drawn from here are the bar's: no layer, no cover, no colour mapping. */
	server->layer_on = 0U;
	server->cover_count = 0U;
	server->draw_section = KWL_SECTION_BAR;
	server->keep_colours = 1U;

	/* Where each part is. */
	plain_bar_measure(server, &view, &layout, &output, clock, sizeof(clock));
	plain_bar_log(server, &layout);

	/* The colours: the glass bar's ink and fill, and the strip's own opaque ground. */
	kwl_glass_bar_colours(server, &colours);
	plain_bar_strip_colours(server, strip, hairline);

	/* The strip and its hairline along the band's foot. */
	glass_draw_solid(server, command, 0.0f, 0.0f, (float)layout.width, (float)KWL_PLAIN_BAR_HEIGHT, 0.0f, strip);
	glass_draw_solid(server, command, 0.0f, (float)(KWL_PLAIN_BAR_HEIGHT - 1), (float)layout.width, 1.0f, 0.0f, hairline);

	/* The launcher: App Home's mark and the line after it, over a ground while Home shows. */
	if (layout.launcher_shown) {
		if (kwl_plain_home_shown(server))
			glass_draw_solid(server, command, 4.0f, 5.0f, 38.0f, 34.0f, 17.0f, colours.fill);
		glass_draw_mark(server, command, KWL_PLAIN_LAUNCHER_X, KWL_PLAIN_LAUNCHER_Y, KWL_PLAIN_LAUNCHER_SIZE, GLASS_MARK_BAR, 1.0f);
		glass_draw_solid(server, command, (float)KWL_PLAIN_LINE_X, (float)KWL_PLAIN_LINE_TOP, 1.0f, (float)KWL_PLAIN_LINE_LENGTH, 0.0f, colours.line);
	}

	/* The applications' icons. */
	plain_bar_draw_apps(server, command, &layout, &view, &colours);

	/* The one pill behind the status and the clock: from the status's left (the clock's without a status) to the clock's right (the status's without a clock). */
	if (layout.status_shown || layout.clock_shown) {
		/* Its left edge: the status's, or the clock's without a status. */
		island_x = layout.clock_pill_x;
		if (layout.status_shown)
			island_x = layout.status_x;

		/* Its right edge: the clock's, or the status's without a clock. */
		island_right = layout.status_x + layout.status_width;
		if (layout.clock_shown)
			island_right = layout.clock_pill_x + layout.clock_pill_width;

		/* The pill itself. */
		glass_draw_solid(server, command, (float)island_x, (float)(KWL_PLAIN_BAR_MIDDLE - KWL_PLAIN_GROUP_HEIGHT / 2), (float)(island_right - island_x), (float)KWL_PLAIN_GROUP_HEIGHT, (float)(KWL_PLAIN_GROUP_HEIGHT / 2), colours.fill);

		/* Where the pill is, which a press opens the control panel from, and the island a press on the bar's other parts closes the panel by (status-panel.c). */
		kwl_status_panel_place(server, KWL_PLANE_ANCHOR, island_x, 0, island_right - island_x, island_right);
	}

	/* The status icons in the pill. */
	if (layout.status_shown) {
		flags = KWL_STATUS_ICON_ALL;
		kwl_shell_status_icons(server, command, 0, layout.recording_x, layout.ime_x, layout.media_x, layout.online_x, layout.bluetooth_x, layout.signal_x, layout.volume_x, layout.battery_x, flags, colours.ink);
		kwl_record_mark_draw(server, command, KWL_PLANE_ANCHOR, layout.record_x, 0, colours.ink);
	}

	/* The clock's text. */
	if (layout.clock_shown)
		glass_draw_text(server, command, SIZE_BAR, layout.clock_x, KWL_PLAIN_BASELINE, clock, 400, colours.ink);

	/* The colours are the windows' again. */
	server->keep_colours = 0U;
	server->draw_section = KWL_SECTION_OTHER;
}

/*
 * Takes the release of a press the bar took.
 *
 * It is asked before anything else looks at the buttons, so that a press
 * the lock screen, a dialog or a drag takes after the bar's does not leave
 * the bar waiting for a release.
 */
int
kwl_plain_bar_release(
	struct kwl_server *server,
	uint32_t button,
	uint32_t state)
{
	struct kwl_plain_bar *bar;

	/* Only a release of the button the bar took, after the bar took one. */
	bar = &server->plain_bar;
	if (state != 0U)
		return 0;
	if (!bar->pressed)
		return 0;
	if (button != bar->press_button)
		return 0;

	/* Succeeded: the press is over, and the release is the bar's. */
	bar->pressed = 0U;
	return 1;
}

/*
 * Tells where the pointer is on the bar now.
 *
 * What lies under the pointer comes from the layout of the same inputs the
 * drawing used, so that the icon pressed is the icon seen.
 */
enum kwl_plain_hit
kwl_plain_bar_hit_now(
	struct kwl_server *server,
	int *slot)
{
	struct apps_view view;
	struct kwl_plain_bar_layout layout;
	struct kwl_plane_rect output;
	char clock[PLAIN_CLOCK_SIZE];
	int32_t x;
	int32_t y;

	/* The anchor's bar alone. */
	if (server->pointer_output != KWL_PLANE_ANCHOR)
		return KWL_PLAIN_HIT_NONE;

	/* Where the pointer is on the bar. */
	plain_bar_measure(server, &view, &layout, &output, clock, sizeof(clock));
	x = server->pointer_x - (int32_t)output.x;
	y = server->pointer_y - (int32_t)output.y;
	return kwl_plain_bar_hit(&layout, x, y, slot);
}

/*
 * Acts on a press that fell on the bar.
 */
void
kwl_plain_bar_press(
	struct kwl_server *server,
	uint32_t button,
	enum kwl_plain_hit hit,
	int slot)
{
	struct apps_view view;
	struct kwl_plain_bar_layout layout;
	struct kwl_plane_rect output;
	struct kwl_plain_bar *bar;
	char clock[PLAIN_CLOCK_SIZE];

	/* The bar takes the press, and its release. */
	bar = &server->plain_bar;
	bar->pressed = 1U;
	bar->press_button = button;

	/* The other buttons are the bar's too, and do nothing. */
	if (button != KWL_BUTTON_LEFT)
		return;

	/* The launcher opens App Home, or closes it when it shows. */
	if (hit == KWL_PLAIN_HIT_LAUNCHER) {
		kwl_home_toggle(server, "plain-launcher");
		printf("KWL PLAIN press hit=launcher home=%u\n", kwl_plain_home_shown(server) ? 1U : 0U);
		return;
	}

	/* An application's icon, or the "+N" slot after them; App Home gives way to the window. */
	if (hit == KWL_PLAIN_HIT_APP || hit == KWL_PLAIN_HIT_MORE) {
		plain_bar_measure(server, &view, &layout, &output, clock, sizeof(clock));
		kwl_home_dismiss(server, "plain-bar");
		plain_bar_press_app(server, &view, &layout, hit == KWL_PLAIN_HIT_APP ? slot : -1);
		return;
	}

	/* The status pill opens the status panel (anywhere on it), the clock's part included. */
	if (hit == KWL_PLAIN_HIT_STATUS || hit == KWL_PLAIN_HIT_CLOCK) {
		/* The log says which part of the pill was pressed. */
		if (hit == KWL_PLAIN_HIT_CLOCK)
			printf("KWL PLAIN press hit=clock\n");
		else
			printf("KWL PLAIN press hit=status\n");
		(void)kwl_status_panel_button(server, button, 1U);
		return;
	}

	/* The strip acts on nothing. */
	printf("KWL PLAIN press hit=strip\n");
}

/*
 * Keeps the bar's clock current.
 *
 * A new minute damages the band alone, and App Home's clock too while Home
 * shows.  Each call also runs App Home's tick, which reads the
 * applications' list ahead and ends Home's page turns.
 */
void
kwl_plain_bar_tick(
	struct kwl_server *server)
{
	int logged;

	time_t now;
	int32_t top;
	int shown;
	int clock_on;
	int home;

	/* Without the band nothing waits for the minute. */
	top = kwl_plain_bar_top(server);
	if (top == 0) {
		kwl_clock_follow(server, 0);
		return;
	}

	/* App Home's own tick: the applications' list read ahead, the names' glyphs, a page turn's end. */
	kwl_home_tick(server);

	/* The status icons' tick and the popups' (plain-shell.c). */
	kwl_plain_shell_tick(server);

	/* The plain look does not slide desktops: a slide left over from before the glass look gave way is ended. */
	if (server->desktop_moving)
		server->desktop_moving = 0;

	/* The minute's timer runs while the bar and a lit screen show the clock. */
	shown = kwl_plain_bar_shown(server);
	clock_on = kwl_clock_shown(server);
	if (!clock_on)
		shown = 0;
	kwl_clock_follow(server, shown);

	/* The same minute: nothing changed. */
	now = time(NULL);
	if ((int64_t)now / 60 == server->clock_minute)
		return;
	server->clock_minute = (int64_t)now / 60;

	/* A bar that is not drawn shows its clock fresh when it comes back. */
	if (!shown)
		return;

	/* Only the band is drawn again, and App Home's clock above its first page's icons while Home shows. */
	kwl_damage_rect(server, 0, 0, (int32_t)server->width, KWL_PLAIN_BAR_HEIGHT);
	home = kwl_plain_home_shown(server);
	if (home)
		kwl_home_clock_damage(server);
	logged = kwl_log_frames(server);
	if (logged)
		printf("KWL PLAIN clock damage width=%u height=%d home=%d\n", (unsigned)server->width, KWL_PLAIN_BAR_HEIGHT, home);
}

/*
 * Takes the result of the compose's making of the plain look's resources.
 *
 * Success makes the bar ready.  The first call also puts every window on
 * the desktop shown and brings the minimized ones back, because the plain
 * look draws neither desktops nor minimized windows apart.
 */
void
kwl_plain_bar_opened(
	struct kwl_server *server,
	int error)
{
	struct kwl_client *client;
	struct kwl_object *surface;
	unsigned count;
	int desktop_surface;

	/* Whether the bar may be drawn now. */
	server->plain_bar.ready = 0U;
	if (error == 0)
		server->plain_bar.ready = 1U;
	if (error != 0)
		printf("KWL PLAIN bar unavailable errno=%d\n", error);

	/* The windows are put in order once. */
	if (server->plain_bar.normalized)
		return;
	server->plain_bar.normalized = 1U;

	/* Every window of every desktop goes to the desktop shown, minimized ones brought back. */
	count = 0U;
	for (client = server->clients; client != NULL; client = client->next) {
		if (client->fatal)
			continue;
		for (surface = client->objects; surface != NULL; surface = surface->next) {
			/* Only a window of a role that has a top. */
			if (surface->kind != KWL_SURFACE ||
			    surface->dead ||
			    !surface->mapped ||
			    surface->role == NULL ||
			    surface->role->top == NULL ||
			    surface->cursor_role)
				continue;

			/* The desktop's own icons are no window. */
			desktop_surface = kwl_desktop_is(surface);
			if (desktop_surface)
				continue;

			/* One desktop, none minimized. */
			surface->desktop = server->desktop;
			surface->minimized = 0U;
			count++;
		}
	}
	printf("KWL PLAIN normalize windows=%u\n", count);
}

/* Fills what the layout needs from the server: the status parts that show and the clock text's width. */
static void
plain_bar_inputs(
	struct kwl_server *server,
	const char *clock,
	unsigned apps,
	struct kwl_plain_bar_inputs *inputs)
{
	int32_t ime_width;
	int32_t media_width;

	/* Nothing shows until said. */
	memset(inputs, 0, sizeof(*inputs));

	/* The clock text's width. */
	inputs->clock_text_width = glass_text_width(server, SIZE_BAR, clock);

	/* The screen recording's mark, while it records. */
	inputs->record = kwl_record_mark_width();

	/* The recording marks' slots, while something records. */
	inputs->recording = (unsigned)kwl_recording_bar_width();

	/* The input method's language and the removable media, while they show. */
	ime_width = kwl_ime_indicator_width(server);
	if (ime_width > 0)
		inputs->ime = 1U;
	media_width = kwl_media_width();
	if (media_width > 0)
		inputs->media = 1U;

	/* The network and the volume always, Bluetooth while a controller is there (the glass look's bar shows the same). */
	inputs->network = 1U;
	inputs->volume = 1U;
	if (kwl_online_bar_width(server) > 0)
		inputs->online = 1U;
	if (kwl_bluetooth_bar_width() > 0)
		inputs->bluetooth = 1U;

	/* The battery on a machine that has one, wider while plugged in. */
	if (server->power.percent >= 0) {
		inputs->battery = 1U;
		inputs->plugged = kwl_shell_battery_plugged(server);
	}

	/* The applications that have windows. */
	inputs->apps = apps;
}

/*
 * Gives the strip's opaque colour and its hairline's in the appearance
 * shown.  The dark one is the glass bar's black on the average of its width
 * (0x21262f), which the applications' dark grounds are too.
 */
static void
plain_bar_strip_colours(
	const struct kwl_server *server,
	float *strip,
	float *hairline)
{
	static const float dark_strip[4] = { 0.129f, 0.149f, 0.184f, 1.0f };
	static const float dark_hairline[4] = { 1.0f, 1.0f, 1.0f, 0.09f };
	static const float light_strip[4] = { 0.945f, 0.953f, 0.965f, 1.0f };
	static const float light_hairline[4] = { 0.12f, 0.16f, 0.24f, 0.10f };

	/* The dark appearance's. */
	if (server->dark != 0) {
		memcpy(strip, dark_strip, sizeof(dark_strip));
		memcpy(hairline, dark_hairline, sizeof(dark_hairline));
		return;
	}

	/* The light appearance's. */
	memcpy(strip, light_strip, sizeof(light_strip));
	memcpy(hairline, light_hairline, sizeof(light_hairline));
}

/*
 * Draws the applications' pill, each icon's mark, the line under the
 * application of the window on top, and the "+N" of those without room.
 */
static void
plain_bar_draw_apps(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_plain_bar_layout *layout,
	const struct apps_view *view,
	const struct glass_bar_colours *colours)
{
	const struct kwl_app *app;
	struct kwl_object *surface;
	char text[16];
	unsigned slots;
	unsigned slot;
	int32_t pill_x;
	int32_t pill_width;
	int32_t x;
	int32_t width;
	float alpha;

	/* No icon and no "+N" where there is no room. */
	slots = layout->apps_shown;
	if (layout->apps_hidden > 0U)
		slots++;
	if (slots == 0U)
		return;

	/* One pill behind the icons and the "+N" slot, as the glass bar's. */
	pill_x = layout->apps_left + (KWL_PLAIN_ICON - KWL_PLAIN_MARK) / 2 - KWL_PLAIN_ICON_PAD;
	pill_width = (int32_t)slots * KWL_PLAIN_ICON - (KWL_PLAIN_ICON - KWL_PLAIN_MARK) + 2 * KWL_PLAIN_ICON_PAD;
	glass_draw_solid(server, command, (float)pill_x, (float)(KWL_PLAIN_BAR_MIDDLE - KWL_PLAIN_GROUP_HEIGHT / 2), (float)pill_width, (float)KWL_PLAIN_GROUP_HEIGHT, (float)(KWL_PLAIN_GROUP_HEIGHT / 2), colours->fill);

	/* Each icon: the mark of the application's latest window, faint while all its windows are minimized. */
	for (slot = 0; slot < layout->apps_shown; slot++) {
		app = &view->apps.apps[slot];
		surface = view->surfaces[app->windows[0]];
		x = layout->apps_left + (int32_t)slot * KWL_PLAIN_ICON;
		alpha = 1.0f;
		if (app->minimized)
			alpha = 0.45f;
		kwl_glass_draw_app_mark(server, command, surface, x + (KWL_PLAIN_ICON - KWL_PLAIN_MARK) / 2, KWL_PLAIN_BAR_MIDDLE, KWL_PLAIN_MARK, alpha);

		/* A short line under the application of the window on top. */
		if ((int)slot == view->current)
			glass_draw_solid(server, command, (float)(x + KWL_PLAIN_ICON / 2 - 4), (float)(KWL_PLAIN_BAR_MIDDLE + 14), 8.0f, 2.5f, 1.25f, colours->ink);
	}

	/* The "+N" slot: how many applications have no room, in the middle of the slot. */
	if (layout->apps_hidden > 0U) {
		(void)snprintf(text, sizeof(text), "+%u", layout->apps_hidden);
		width = glass_text_width(server, SIZE_BAR, text);
		x = layout->apps_left + (int32_t)layout->apps_shown * KWL_PLAIN_ICON;
		glass_draw_text(server, command, SIZE_BAR, x + KWL_PLAIN_ICON / 2 - width / 2, KWL_PLAIN_BASELINE, text, KWL_PLAIN_ICON, colours->ink);
	}
}

/* Logs where the bar's parts are when they first show and when one moved (a test reads the line for the places to press). */
static void
plain_bar_log(
	struct kwl_server *server,
	const struct kwl_plain_bar_layout *layout)
{
	struct kwl_plain_bar *bar;

	/* Only a change is logged. */
	bar = &server->plain_bar;
	if (bar->logged[0] == layout->clock_pill_x &&
	    bar->logged[1] == layout->status_x &&
	    bar->logged[2] == layout->status_width &&
	    bar->logged[3] == (int32_t)layout->apps_shown)
		return;

	/* Remembered, and said. */
	bar->logged[0] = layout->clock_pill_x;
	bar->logged[1] = layout->status_x;
	bar->logged[2] = layout->status_width;
	bar->logged[3] = (int32_t)layout->apps_shown;
	printf("KWL PLAIN bar width=%d clock=%d,%d status=%d,%d apps=%d,%d shown=%u hidden=%u launcher=%u\n", layout->width, layout->clock_pill_x, layout->clock_pill_width, layout->status_x, layout->status_width, layout->apps_left, layout->apps_right, layout->apps_shown, layout->apps_hidden, layout->launcher_shown);
}

/*
 * Gathers what the bar shows now and where each part is: the applications
 * that have windows, the clock's text, and the layout of the output's
 * width.  The drawing and the presses both ask this, so that they agree.
 */
static void
plain_bar_measure(
	struct kwl_server *server,
	struct apps_view *view,
	struct kwl_plain_bar_layout *layout,
	struct kwl_plane_rect *output,
	char *clock,
	size_t size)
{
	struct kwl_plain_bar_inputs inputs;
	struct tm local;
	unsigned apps;
	time_t now;
	int collected;

	/* The anchor's width, and the applications that have windows. */
	(void)kwl_output_rect(server, KWL_PLANE_ANCHOR, output);
	apps = 0U;
	collected = kwl_apps_view_collect(server, view);
	if (collected)
		apps = view->apps.count;

	/* The date and time as the glass look's bar shows them. */
	now = time(NULL);
	memset(&local, 0, sizeof(local));
	(void)localtime_r(&now, &local);
	clock[0] = '\0';
	kwl_language_date(&local, KWL_LANGUAGE_DATE_SHORT, clock, size);

	/* Where each part is. */
	plain_bar_inputs(server, clock, apps, &inputs);
	inputs.width = (int32_t)output->width;
	kwl_plain_bar_layout(&inputs, layout);
}

/*
 * Brings an application's window to the front for a press on its icon (slot
 * is its index), or on the "+N" slot (slot is -1, for the application whose
 * latest window is the oldest of those without room).
 *
 * An application with several windows is walked through: while one of its
 * windows is on top, the press brings its lowest forward.
 */
static void
plain_bar_press_app(
	struct kwl_server *server,
	const struct apps_view *view,
	const struct kwl_plain_bar_layout *layout,
	int slot)
{
	const struct kwl_app *app;
	struct kwl_object *top;
	struct kwl_object *parent;
	struct kwl_object *surface;
	uint64_t orders[KWL_APPS_MAX];
	unsigned count;
	unsigned index;
	int chosen;
	int top_index;

	/* The "+N" slot picks the application of the oldest window among those that have no room. */
	if (slot < 0) {
		count = 0U;
		for (index = layout->apps_shown; index < view->apps.count && count < KWL_APPS_MAX; index++)
			orders[count++] = view->apps.apps[index].map_order;
		chosen = kwl_plain_pick_more(orders, count);
		if (chosen < 0)
			return;
		slot = (int)layout->apps_shown + chosen;
		app = &view->apps.apps[slot];
		surface = view->surfaces[app->windows[0]];
		printf("KWL PLAIN press hit=more slot=%d app=%s windows=%u\n", slot, app->key, app->window_count);
		kwl_glass_switch_to(server, surface, "plain-bar");
		return;
	}

	/* An icon that is not there (the layout and the applications moved apart) takes nothing. */
	if (slot >= (int)view->apps.count)
		return;
	app = &view->apps.apps[slot];
	if (app->window_count == 0U)
		return;

	/* The window on top, if it is one of this application's (a sheet counts as its parent). */
	top = kwl_top_window(server);
	parent = kwl_sheet_parent(top);
	if (parent != NULL)
		top = parent;
	top_index = -1;
	for (index = 0U; index < app->window_count; index++) {
		orders[index] = view->surfaces[app->windows[index]]->map_order;
		if (view->surfaces[app->windows[index]] == top)
			top_index = (int)index;
	}

	/* Which of its windows comes forward. */
	chosen = kwl_plain_pick_window(orders, app->window_count, top_index);
	if (chosen < 0)
		return;
	surface = view->surfaces[app->windows[chosen]];
	printf("KWL PLAIN press hit=app slot=%d app=%s windows=%u\n", slot, app->key, app->window_count);
	kwl_glass_switch_to(server, surface, "plain-bar");
}
