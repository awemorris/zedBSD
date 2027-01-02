/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The control panel of the status pill (WS192, the 2026-10-09 user
 * request): a press or a tap anywhere on the pill at the right of a bar
 * opens a glass panel under it, at the top right of that output, whose rows
 * are large enough for a finger -- at the top what is being recorded while
 * the recording mark shows (recording-bar.c), then the Wi-Fi switch,
 * Bluetooth's switch, the sound's mute button and slider, the input method's
 * language and the battery.  On a tablet the pill's small icons were hard to hit one by one
 * (the user's report), so every press on the pill opens this panel (the
 * user's decision); the network's and Bluetooth's own menus open from the
 * panel's rows (their "›").
 *
 * A press on the pill again, a press outside the panel (which goes no
 * further) or Esc closes it.  The mouse and a finger reach it the same way:
 * a finger on the bar is followed as the pointer (touch.c, ROUTE_SHELL).
 *
 * The panel reads and acts through the bar's own widgets (network.c,
 * bluetooth-bar.c, volume.c, input-method.c); it keeps no state of theirs.
 * The bars tell it where the pill is as they draw it (draw_status in
 * shell.c), one place for each output.
 */

#include "glass.h"
#include "ime.h"
#include "menu.h"
#include "notify-view.h"
#include "record.h"
#include "status-page.h"
#include "userland/desktop/paths.h"
#include <keiland/keiland.h>

#include <stdio.h>
#include <string.h>

/* The evdev code of Esc. */
#define STATUS_KEY_ESC		1U

/* The panel's width, the margins around it, its padding, the gap between its rows and its corners. */
#define STATUS_WIDTH		360
#define STATUS_MARGIN		8
#define STATUS_DROP		6
#define STATUS_PADDING		16
#define STATUS_GAP		8
#define STATUS_RADIUS		20.0f

/* A row's height, the sound's (a title line over its controls), the battery's, a recording's, and a row's corners. */
#define STATUS_ROW_HEIGHT	56
#define STATUS_SOUND_HEIGHT	96
#define STATUS_BATTERY_HEIGHT	44
#define STATUS_RECORDING_HEIGHT	44
#define STATUS_ROW_RADIUS	12.0f

/* The switch: its size, its knob, and the room for the "›" right of it. */
#define STATUS_SWITCH_WIDTH	52
#define STATUS_SWITCH_HEIGHT	32
#define STATUS_KNOB		26
#define STATUS_MORE_WIDTH	36

/* The sound's mute button, the slider's track and knob, and the title line over them. */
#define STATUS_MUTE_WIDTH	44
#define STATUS_MUTE_HEIGHT	38
#define STATUS_TRACK_HEIGHT	8
#define STATUS_SLIDER_KNOB	28
#define STATUS_TITLE_LINE	36

/* The most rows: the two recordings, Wi-Fi, Bluetooth, Cloud Storage, sound, input method, battery, screen recording, notifications and Settings. */
#define STATUS_ROWS_MAX		11U

/* What a row is. */
enum status_row_kind {
	STATUS_ROW_WIFI,
	STATUS_ROW_BLUETOOTH,
	STATUS_ROW_CLOUD,
	STATUS_ROW_SOUND,
	STATUS_ROW_INPUT,
	STATUS_ROW_BATTERY,
	STATUS_ROW_NOTIFICATIONS,
	STATUS_ROW_SETTINGS,
	STATUS_ROW_MICROPHONE,
	STATUS_ROW_RECORDED,
	STATUS_ROW_RECORD
};

/*
 * One row of the open panel: its kind and its place in the plane.  The rows
 * are laid out when the panel opens and again when what shows changes
 * (Bluetooth's controller coming or going), never while a press is held.
 */
struct status_row {
	enum status_row_kind kind;
	int32_t x;
	int32_t y;
	int32_t width;
	int32_t height;
};

/*
 * The panel's view: whether it is open and on which output's bar, its
 * place and its rows, whether the sound's slider is being dragged, and the
 * pill's place on each output's bar (its left, its bar's top, its width,
 * and the right edge the panel lines up with, the clock pill's), filled as
 * the bars draw it.  Only the event loop's thread touches it.
 */
struct status_view {
	unsigned open;
	unsigned output;
	int32_t x;
	int32_t y;
	int32_t width;
	int32_t height;
	struct status_row rows[STATUS_ROWS_MAX];
	unsigned row_count;
	unsigned dragging;
	unsigned layout_key;
	struct kwl_plane_places islands;
	int32_t island_width[KWL_PLANE_SLOTS];
	int32_t island_right[KWL_PLANE_SLOTS];
};

/*
 * The one view of the panel.  It starts closed, placed on no output (all
 * zero), and lives as long as the compositor.
 */
static struct status_view status_view;

/* Set when Esc press closed a bar popup so the matching release is dropped. */
static unsigned status_esc_suppressed;

static void status_open(struct kwl_server *server, unsigned slot);
static void status_close(struct kwl_server *server, const char *via);
static void status_layout(struct kwl_server *server);
static unsigned status_shows(struct kwl_server *server);
static void status_add_row(enum status_row_kind kind, int32_t *top, int32_t height);
static int status_in_island(unsigned slot, int32_t x, int32_t y);
static int status_in_panel(int32_t x, int32_t y);
static const struct status_row *status_row_at(int32_t x, int32_t y);
static void status_act(struct kwl_server *server, const struct status_row *row, int32_t x, int32_t y);
static void status_switch_place(const struct status_row *row, int32_t *x, int32_t *y);
static void status_mute_place(const struct status_row *row, int32_t *x, int32_t *y);
static void status_slider_place(const struct status_row *row, int32_t *left, int32_t *width, int32_t *middle);
static unsigned status_slider_value(const struct status_row *row, int32_t x);
static const struct status_row *status_sound_row(void);
static void status_log_layout(void);
static void status_draw_row(struct kwl_server *server, struct kwl_list *command, const struct status_row *row);
static void status_draw_switch_row(struct kwl_server *server, struct kwl_list *command, const struct status_row *row, const char *name, const char *state, unsigned on, unsigned usable, unsigned alert);
static int32_t status_switch_row_limit(const struct status_row *row);
static void status_draw_sound(struct kwl_server *server, struct kwl_list *command, const struct status_row *row);
static void status_draw_switch(struct kwl_server *server, struct kwl_list *command, int32_t x, int32_t y, unsigned on, float fade);

/*
 * Records where a bar's status pill is, as the bar draws it: its left, its
 * bar's top and its width, and the right edge the panel lines up with.
 */
void
kwl_status_panel_place(
	struct kwl_server *server,
	unsigned slot,
	int32_t x,
	int32_t top,
	int32_t width,
	int32_t right)
{
	/* Outside the outputs' slots there is no bar to remember. */
	if (slot >= KWL_PLANE_SLOTS)
		return;

	/* The pill's left and its bar's top, then its width and the edge to line up with. */
	kwl_plane_place(&status_view.islands, slot, x, top);
	status_view.island_width[slot] = width;
	status_view.island_right[slot] = right;

	/* An open panel follows what shows in it (a controller that came or went). */
	if (status_view.open && slot == status_view.output && !status_view.dragging)
		status_layout(server);
}

/*
 * Draws the open panel on the output whose bar opened it: its shadow, its
 * glass and its rows.
 */
void
kwl_status_panel_draw(
	struct kwl_server *server,
	struct kwl_list *command)
{
	struct glass_shape shape;
	unsigned index;

	/* Only an open panel, on its output. */
	if (!status_view.open)
		return;
	if (status_view.output != server->view_output)
		return;

	/* The shadow, as the bar's other popups cast it. */
	glass_shape_init(&shape, (float)status_view.x, (float)status_view.y + 6.0f, (float)status_view.width, (float)status_view.height);
	shape.quad[0] -= 40.0f;
	shape.quad[1] -= 40.0f;
	shape.quad[2] += 80.0f;
	shape.quad[3] += 80.0f;
	shape.mode = MODE_SHADOW;
	shape.radius = STATUS_RADIUS;
	shape.soft = 18.0f;
	shape.color[0] = 0.10f;
	shape.color[1] = 0.18f;
	shape.color[2] = 0.35f;
	shape.color[3] = 0.24f;
	glass_shape_draw(server, command, &shape);

	/* The glass, as white as the volume's popup and the network's menu. */
	glass_shape_init(&shape, (float)status_view.x, (float)status_view.y, (float)status_view.width, (float)status_view.height);
	shape.mode = MODE_GLASS;
	shape.radius = STATUS_RADIUS;
	shape.color[0] = 1.0f;
	shape.color[1] = 1.0f;
	shape.color[2] = 1.0f;
	shape.color[3] = 0.86f;
	shape.edge = 0.85f;
	glass_shape_draw(server, command, &shape);

	/* Each row. */
	for (index = 0U; index < status_view.row_count; index++)
		status_draw_row(server, command, &status_view.rows[index]);
}

/*
 * Handles a pointer button: with the panel closed a left press on a status
 * pill opens it; while it is open a press on the pill closes it, a press
 * outside closes it and goes no further, and a press on a row acts on it.
 * A press with Alt held is left to the pill's own icons (the network's
 * details, ws099-p032).  Returns 1 when the button was the panel's.
 */
int
kwl_status_panel_button(
	struct kwl_server *server,
	uint32_t button,
	uint32_t state)
{
	const struct status_row *row;
	int inside;
	int other;
	int alt;

	/* With the panel closed, only a left press on a pill. */
	if (!status_view.open) {
		/* A release, or another button, goes on. */
		if (state == 0U || button != KWL_BUTTON_LEFT)
			return 0;

		/* A press off the pill of the bar the pointer is on goes on. */
		inside = status_in_island(server->pointer_output, server->pointer_x, server->pointer_y);
		if (!inside)
			return 0;

		/* Whether a popup opened from the pill is currently up. */
		other = kwl_network_is_open() || kwl_bluetooth_is_open() || kwl_volume_is_open() || kwl_power_menu_is_open() || kwl_cloud_is_open();

		/* Alt+click on the pill dismisses any open popup; otherwise it goes to network details. */
		alt = kwl_input_alt_held(server);
		if (alt) {
			if (other) {
				kwl_bar_popups_dismiss(server, KWL_BAR_POPUP_NONE, "island");
				return 1;
			}
			return 0;
		}

		/* A popup opened from the pill is up: clicking anywhere on the pill closes it without opening another. */
		if (other) {
			kwl_bar_popups_dismiss(server, KWL_BAR_POPUP_NONE, "island");
			return 1;
		}

		/* The panel opens under that pill. */
		status_open(server, server->pointer_output);
		return 1;
	}

	/* A release ends a drag of the slider, with its sound; every release is the panel's. */
	if (state == 0U) {
		row = status_sound_row();
		if (status_view.dragging && row != NULL)
			kwl_volume_panel_slide(server, status_slider_value(row, server->pointer_x), 1U);
		status_view.dragging = 0U;
		return 1;
	}

	/* A press on a pill, on any output's bar, closes it. */
	inside = status_in_island(server->pointer_output, server->pointer_x, server->pointer_y);
	if (inside) {
		status_close(server, "island");
		return 1;
	}

	/* A press outside the panel closes it and goes no further. */
	inside = status_in_panel(server->pointer_x, server->pointer_y);
	if (!inside) {
		status_close(server, "outside");
		return 1;
	}

	/* A left press on a row acts on it. */
	row = status_row_at(server->pointer_x, server->pointer_y);
	if (row != NULL && button == KWL_BUTTON_LEFT)
		status_act(server, row, server->pointer_x, server->pointer_y);

	/* Succeeded: the press was the panel's. */
	return 1;
}

/*
 * Follows the pointer while the panel is open: a drag of the sound's slider
 * sets the volume.  Returns 1 when the motion was the panel's.
 */
int
kwl_status_panel_motion(
	struct kwl_server *server)
{
	const struct status_row *row;

	/* A closed panel does not follow the pointer. */
	if (!status_view.open)
		return 0;

	/* A drag sets the volume under the pointer, without its sound until it ends. */
	row = status_sound_row();
	if (status_view.dragging && row != NULL)
		kwl_volume_panel_slide(server, status_slider_value(row, server->pointer_x), 0U);

	/* Succeeded: the motion was the panel's. */
	return 1;
}

/*
 * Handles a key while the panel is open: Esc closes it, and the others are
 * the panel's too.  Returns 1 when the key was the panel's.
 */
int
kwl_status_panel_key(
	struct kwl_server *server,
	uint32_t key,
	uint32_t state)
{
	/* A closed panel takes no key. */
	if (!status_view.open)
		return 0;

	/* Esc, pressed, closes it and suppresses its matching release. */
	if (key == STATUS_KEY_ESC && state != 0U) {
		status_close(server, "key");
		kwl_bar_popups_esc_suppress();
	}

	/* Succeeded: the key was the panel's. */
	return 1;
}

/*
 * Gives the place on the desktop the status panel and its shadow cover.
 * Returns 0 when it is closed.
 */
int
kwl_status_panel_box(
	struct kwl_server *server,
	struct kwl_overlay_box *box)
{
	(void)server;
	memset(box, 0, sizeof(*box));
	if (!status_view.open)
		return 0;
	kwl_overlay_box_add_shadowed(box, status_view.x, status_view.y, (uint32_t)status_view.width, (uint32_t)status_view.height, 6, 40);

	/* Succeeded: the panel's place. */
	return 1;
}

/*
 * Tells whether the panel is open (the look is not still while it is, and
 * a press anywhere is its).
 */
int
kwl_status_panel_is_open(
	void)
{
	/* Open or not. */
	return (int)status_view.open;
}

/*
 * Dismisses the status panel when open.
 */
void
kwl_status_panel_dismiss(
	struct kwl_server *server,
	const char *via)
{
	if (!status_view.open)
		return;
	status_close(server, via);
}

/*
 * Returns the output slot the status panel is open on, or KWL_PLANE_SLOTS.
 */
unsigned
kwl_status_panel_open_output(
	void)
{
	if (!status_view.open)
		return KWL_PLANE_SLOTS;
	return status_view.output;
}

/* Opens the status panel on the named output slot. */
void
kwl_status_panel_open(
	struct kwl_server *server,
	unsigned slot)
{
	status_open(server, slot);
}

/*
 * Takes the popup to a page.  There is no frame that opens pages yet, so
 * this does nothing.
 */
void
kwl_status_panel_go(
	struct kwl_server *server,
	enum kwl_status_page page)
{
	(void)server;
	(void)page;
}

/*
 * Dismisses every open bar popup except the one named by keep.
 */
void
kwl_bar_popups_dismiss(
	struct kwl_server *server,
	unsigned keep,
	const char *via)
{
	if (keep != KWL_BAR_POPUP_STATUS)
		kwl_status_panel_dismiss(server, via);
	if (keep != KWL_BAR_POPUP_VOLUME)
		kwl_volume_dismiss(server, via);
	if (keep != KWL_BAR_POPUP_NETWORK)
		kwl_network_dismiss(server, via);
	if (keep != KWL_BAR_POPUP_BLUETOOTH)
		kwl_bluetooth_dismiss(server, via);
	if (keep != KWL_BAR_POPUP_ARRANGE)
		kwl_arrange_menu_dismiss(server, via);
	if (keep != KWL_BAR_POPUP_NOTIFY_LOG)
		kwl_notify_log_dismiss(server, via);
	if (keep != KWL_BAR_POPUP_POWER)
		kwl_power_menu_dismiss(server, via);
	if (keep != KWL_BAR_POPUP_CLOUD)
		kwl_cloud_dismiss(server, via);

	/* The recording's panel. */
	if (keep != KWL_BAR_POPUP_RECORD)
		kwl_record_panel_dismiss(server, via);
}

/*
 * Tells which of the bar's popups are open: bit 1 << kind for each kind of
 * enum kwl_bar_popup.
 */
unsigned
kwl_bar_popups_open(
	void)
{
	unsigned open;
	unsigned output;

	/* The status panel and the menus its rows open. */
	open = 0U;
	if (kwl_status_panel_is_open())
		open |= 1U << KWL_BAR_POPUP_STATUS;
	if (kwl_volume_is_open())
		open |= 1U << KWL_BAR_POPUP_VOLUME;
	if (kwl_network_is_open())
		open |= 1U << KWL_BAR_POPUP_NETWORK;
	if (kwl_bluetooth_is_open())
		open |= 1U << KWL_BAR_POPUP_BLUETOOTH;
	if (kwl_power_menu_is_open())
		open |= 1U << KWL_BAR_POPUP_POWER;
	if (kwl_cloud_is_open())
		open |= 1U << KWL_BAR_POPUP_CLOUD;
	if (kwl_record_panel_is_open())
		open |= 1U << KWL_BAR_POPUP_RECORD;
	if (kwl_notify_log_showing())
		open |= 1U << KWL_BAR_POPUP_NOTIFY_LOG;

	/* The arrangement menu, on any output. */
	output = kwl_arrange_menu_open_output();
	if (output != KWL_PLANE_SLOTS)
		open |= 1U << KWL_BAR_POPUP_ARRANGE;

	/* Succeeded: what is open. */
	return open;
}

/*
 * Dismisses any bar popup anchored to output slot.
 */
void
kwl_bar_popups_dismiss_output(
	struct kwl_server *server,
	unsigned slot,
	const char *via)
{
	unsigned record_output;

	if (slot >= KWL_PLANE_SLOTS)
		return;
	if (kwl_status_panel_open_output() == slot)
		kwl_status_panel_dismiss(server, via);
	if (kwl_volume_open_output() == slot)
		kwl_volume_dismiss(server, via);
	if (kwl_network_open_output() == slot)
		kwl_network_dismiss(server, via);
	if (kwl_bluetooth_open_output() == slot)
		kwl_bluetooth_dismiss(server, via);
	if (kwl_arrange_menu_open_output() == slot)
		kwl_arrange_menu_dismiss(server, via);
	if (kwl_power_menu_open_output() == slot)
		kwl_power_menu_dismiss(server, via);
	if (kwl_cloud_open_output() == slot)
		kwl_cloud_dismiss(server, via);

	/* The recording's panel. */
	record_output = kwl_record_panel_open_output();
	if (record_output == slot)
		kwl_record_panel_dismiss(server, via);
}

/*
 * Closes any open pill popup when a press lands on another part of the bar,
 * returning 0 so the press reaches that widget.
 */
int
kwl_bar_popups_bar_press(
	struct kwl_server *server,
	uint32_t button,
	uint32_t state)
{
	unsigned open;
	int32_t left;
	int32_t top;
	int placed;

	(void)button;
	if (state == 0U)
		return 0;

	/* Only while one is open that is not the arrangement menu or the notifications' log, which have their own presses. */
	open = kwl_bar_popups_open();
	open &= ~(1U << KWL_BAR_POPUP_ARRANGE | 1U << KWL_BAR_POPUP_NOTIFY_LOG);
	if (open == 0U)
		return 0;
	if (server->pointer_output >= KWL_PLANE_SLOTS)
		return 0;
	placed = kwl_plane_placed(&status_view.islands, server->pointer_output, &left, &top);
	if (!placed)
		return 0;
	if (server->pointer_y < top || server->pointer_y >= top + KWL_GLASS_BAR)
		return 0;
	if (status_in_island(server->pointer_output, server->pointer_x, server->pointer_y))
		return 0;

	kwl_bar_popups_dismiss(server, KWL_BAR_POPUP_NONE, "bar");
	return 0;
}

/*
 * Records that an Esc press closed a bar popup so its release is dropped.
 */
void
kwl_bar_popups_esc_suppress(
	void)
{
	status_esc_suppressed = 1U;
}

/*
 * Consumes the Esc release matching an Esc press that closed a popup.
 */
int
kwl_bar_popups_take_esc_release(
	uint32_t key,
	uint32_t state)
{
	if (!status_esc_suppressed)
		return 0;
	if (key == STATUS_KEY_ESC && state == 0U) {
		status_esc_suppressed = 0U;
		return 1;
	}
	if (key == STATUS_KEY_ESC && state != 0U)
		status_esc_suppressed = 0U;
	return 0;
}

/* Opens the panel under the pill of an output's bar, kept on that output. */
static void
status_open(
	struct kwl_server *server,
	unsigned slot)
{
	unsigned value;
	unsigned muted;
	int sound;

	/* Only one bar popup at a time. */
	kwl_bar_popups_dismiss(server, KWL_BAR_POPUP_STATUS, "other");

	/* Open on that output, nothing held. */
	status_view.open = 1U;
	status_view.output = slot;
	status_view.dragging = 0U;
	status_view.layout_key = 0U;
	status_layout(server);
	server->dirty = 1;

	/* Where it opened and whether its sound's controls act (none without a sound device), for the tests. */
	kwl_volume_panel_state(&value, &muted, &sound);
	printf("KWL STATUS panel open output=%u x=%d y=%d width=%d height=%d sound=%d\n", slot, status_view.x, status_view.y, status_view.width, status_view.height, sound);
	status_log_layout();
}

/* Closes the panel, a drag of the slider ending with its volume. */
static void
status_close(
	struct kwl_server *server,
	const char *via)
{
	const struct status_row *row;

	/* A drag in progress ends with its sound. */
	row = status_sound_row();
	if (status_view.dragging && row != NULL)
		kwl_volume_panel_slide(server, status_slider_value(row, server->pointer_x), 1U);

	/* Closed. */
	status_view.dragging = 0U;
	status_view.open = 0U;
	server->dirty = 1;
	printf("KWL STATUS panel close via=%s\n", via);
}

/*
 * Lays the panel out on its output: its right edge at the clock pill's,
 * under the bar, as wide as STATUS_WIDTH or the output allows, and the rows
 * that show from the top.  A change of what shows is logged again.
 */
static void
status_layout(
	struct kwl_server *server)
{
	struct kwl_plane_rect output;
	unsigned shows;
	int32_t island_x;
	int32_t top;
	int32_t right;
	int placed;

	/* The output, and the pill on its bar. */
	(void)kwl_output_rect(server, status_view.output, &output);
	placed = kwl_plane_placed(&status_view.islands, status_view.output, &island_x, &top);
	if (!placed) {
		island_x = output.x + (int32_t)output.width - STATUS_WIDTH - STATUS_MARGIN;
		top = output.y;
	}

	/* The width: as designed, or what the output leaves. */
	status_view.width = STATUS_WIDTH;
	if (status_view.width > (int32_t)output.width - 2 * STATUS_MARGIN)
		status_view.width = (int32_t)output.width - 2 * STATUS_MARGIN;

	/* The right edge lines up with the clock pill's, within the output. */
	right = output.x + (int32_t)output.width - STATUS_MARGIN;
	if (placed && status_view.island_right[status_view.output] > 0 && status_view.island_right[status_view.output] < right)
		right = status_view.island_right[status_view.output];
	status_view.x = right - status_view.width;
	if (status_view.x < output.x + STATUS_MARGIN)
		status_view.x = output.x + STATUS_MARGIN;
	status_view.y = top + KWL_GLASS_BAR + STATUS_DROP;

	/* The rows that show, from the top. */
	shows = status_shows(server);
	status_view.row_count = 0U;
	top = status_view.y + STATUS_PADDING;
	if ((shows & 32U) != 0U)
		status_add_row(STATUS_ROW_MICROPHONE, &top, STATUS_RECORDING_HEIGHT);
	if ((shows & 64U) != 0U)
		status_add_row(STATUS_ROW_RECORDED, &top, STATUS_RECORDING_HEIGHT);
	status_add_row(STATUS_ROW_WIFI, &top, STATUS_ROW_HEIGHT);
	if ((shows & 1U) != 0U)
		status_add_row(STATUS_ROW_BLUETOOTH, &top, STATUS_ROW_HEIGHT);
	if ((shows & 8U) != 0U)
		status_add_row(STATUS_ROW_CLOUD, &top, STATUS_ROW_HEIGHT);
	status_add_row(STATUS_ROW_SOUND, &top, STATUS_SOUND_HEIGHT);
	if ((shows & 2U) != 0U)
		status_add_row(STATUS_ROW_INPUT, &top, STATUS_ROW_HEIGHT);
	if ((shows & 4U) != 0U)
		status_add_row(STATUS_ROW_BATTERY, &top, STATUS_BATTERY_HEIGHT);

	/* The screen recording, the notifications and Settings. */
	status_add_row(STATUS_ROW_RECORD, &top, STATUS_ROW_HEIGHT);
	status_add_row(STATUS_ROW_NOTIFICATIONS, &top, STATUS_ROW_HEIGHT);
	status_add_row(STATUS_ROW_SETTINGS, &top, STATUS_ROW_HEIGHT);
	status_view.height = top - STATUS_GAP + STATUS_PADDING - status_view.y;

	/* What shows changed: the rows are logged again for the tests. */
	if (status_view.layout_key != (shows | 16U)) {
		if (status_view.layout_key != 0U)
			status_log_layout();
		status_view.layout_key = shows | 16U;
	}
}

/*
 * Tells which optional rows show, as bits: Bluetooth (1) while the bar has
 * its icon, the input method (2) while the bar has its language, the battery
 * (4) on a machine that has one, Cloud Storage (8), and the microphone (32)
 * and the sound (64) while their recording marks show.
 */
static unsigned
status_shows(
	struct kwl_server *server)
{
	unsigned shows;
	unsigned recording;
	int width;

	/* Bluetooth, while there is a controller. */
	shows = 0U;
	width = kwl_bluetooth_bar_width();
	if (width > 0)
		shows |= 1U;

	/* The input method, while it has told its language. */
	width = (int)kwl_ime_indicator_width(server);
	if (width > 0)
		shows |= 2U;

	/* The battery, on a machine with one. */
	if (server->power.percent >= 0)
		shows |= 4U;

	/* Cloud storage, while configured, installed and unlocked. */
	width = kwl_online_bar_width(server);
	if (width > 0)
		shows |= 8U;

	/* What is being recorded, while the bar's mark shows it. */
	recording = kwl_recording_bar_state();
	if ((recording & KWL_RECORDING_MICROPHONE) != 0U)
		shows |= 32U;
	if ((recording & KWL_RECORDING_SOUND) != 0U)
		shows |= 64U;

	/* Succeeded: the rows that show. */
	return shows;
}

/* Adds a row of a height at a top, the next top after it and the gap. */
static void
status_add_row(
	enum status_row_kind kind,
	int32_t *top,
	int32_t height)
{
	struct status_row *row;

	/* No room. */
	if (status_view.row_count >= STATUS_ROWS_MAX)
		return;

	/* The row across the panel inside its padding. */
	row = &status_view.rows[status_view.row_count++];
	row->kind = kind;
	row->x = status_view.x + STATUS_PADDING;
	row->y = *top;
	row->width = status_view.width - 2 * STATUS_PADDING;
	row->height = height;

	/* The next row's top. */
	*top += height + STATUS_GAP;
}

/* Tells whether a point is on the status pill of an output's bar (the whole height of the bar, for a finger). */
static int
status_in_island(
	unsigned slot,
	int32_t x,
	int32_t y)
{
	int32_t left;
	int32_t top;
	int placed;

	/* The pill as last drawn on that output's bar. */
	if (slot >= KWL_PLANE_SLOTS)
		return 0;
	placed = kwl_plane_placed(&status_view.islands, slot, &left, &top);
	if (!placed)
		return 0;

	/* Within its width and the bar's height. */
	if (x < left || x >= left + status_view.island_width[slot])
		return 0;
	if (y < top || y >= top + KWL_GLASS_BAR)
		return 0;

	/* Succeeded: on the pill. */
	return 1;
}

/* Tells whether a point is on the open panel. */
static int
status_in_panel(
	int32_t x,
	int32_t y)
{
	/* Left and right of it. */
	if (x < status_view.x || x >= status_view.x + status_view.width)
		return 0;

	/* Above and below it. */
	if (y < status_view.y || y >= status_view.y + status_view.height)
		return 0;

	/* Succeeded: on the panel. */
	return 1;
}

/* Finds the row under a point, or NULL in the gaps and the padding. */
static const struct status_row *
status_row_at(
	int32_t x,
	int32_t y)
{
	const struct status_row *row;
	unsigned index;

	/* Each row. */
	for (index = 0U; index < status_view.row_count; index++) {
		row = &status_view.rows[index];
		if (x < row->x || x >= row->x + row->width)
			continue;
		if (y < row->y || y >= row->y + row->height)
			continue;
		return row;
	}

	/* No row there. */
	return NULL;
}

/*
 * Acts on a press on a row: a switch turns its radio on or off, the rest of
 * Wi-Fi's or Bluetooth's row opens its menu (the panel closes), the mute
 * button switches mute, the slider sets the volume and starts a drag, the
 * input method's row asks for the next language, the screen recording's row
 * opens its panel or ends the recording, and the notifications' row opens
 * their log.
 */
static void
status_act(
	struct kwl_server *server,
	const struct status_row *row,
	int32_t x,
	int32_t y)
{
	unsigned value;
	unsigned muted;
	int32_t switch_x;
	int32_t switch_y;
	int32_t mute_x;
	int32_t mute_y;
	int sound;
	unsigned phase;

	/* Each kind. */
	switch (row->kind) {
	case STATUS_ROW_WIFI:
	case STATUS_ROW_BLUETOOTH:
	case STATUS_ROW_CLOUD:
		/* The switch, a little larger than drawn for a finger. */
		status_switch_place(row, &switch_x, &switch_y);
		if (x >= switch_x - 8 &&
		    x < switch_x + STATUS_SWITCH_WIDTH + 8 &&
		    y >= row->y &&
		    y < row->y + row->height) {
			if (row->kind == STATUS_ROW_WIFI) {
				printf("KWL STATUS act name=wifi\n");
				kwl_network_panel_switch(server);
			} else if (row->kind == STATUS_ROW_BLUETOOTH) {
				printf("KWL STATUS act name=bluetooth\n");
				kwl_bluetooth_panel_switch(server);
			} else {
				printf("KWL STATUS act name=cloud\n");
				kwl_online_bar_panel_switch(server);
			}

			/* The panel shows the switch's new position at once. */
			server->dirty = 1;
			break;
		}

		/* The rest of the row opens the radio's own menu on this output; the panel goes. */
		status_close(server, "item");
		if (row->kind == STATUS_ROW_WIFI) {
			printf("KWL STATUS act name=wifi-more\n");
			kwl_network_panel_open(server, status_view.output);
		} else if (row->kind == STATUS_ROW_BLUETOOTH) {
			printf("KWL STATUS act name=bluetooth-more\n");
			kwl_bluetooth_panel_open(server, status_view.output);
		} else {
			printf("KWL STATUS act name=cloud-more\n");
			kwl_online_bar_panel_open(server, status_view.output);
		}

		break;
	case STATUS_ROW_SOUND:
		kwl_volume_panel_state(&value, &muted, &sound);
		if (sound) {
			/* The mute button switches mute. */
			status_mute_place(row, &mute_x, &mute_y);
			if (x >= mute_x &&
			    x < mute_x + STATUS_MUTE_WIDTH &&
			    y >= mute_y &&
			    y < mute_y + STATUS_MUTE_HEIGHT) {
				printf("KWL STATUS act name=mute\n");
				kwl_volume_panel_mute(server);
				break;
			}

			/* The controls' line right of it is the slider: the volume under the finger, then a drag. */
			if (x >= mute_x + STATUS_MUTE_WIDTH && y >= mute_y - 6) {
				status_view.dragging = 1U;
				printf("KWL STATUS act name=volume\n");
				kwl_volume_panel_slide(server, status_slider_value(row, x), 0U);
				break;
			}
		}

		/* Clicking anywhere else in the Sound row closes the panel and opens the 2nd-level volume menu. */
		status_close(server, "item");
		printf("KWL STATUS act name=sound-more\n");
		kwl_volume_panel_open(server, status_view.output);
		break;
	case STATUS_ROW_INPUT:
		/* The next language, as the bar's chip asks. */
		printf("KWL STATUS act name=input\n");
		kwl_ime_panel_next(server);
		break;
	case STATUS_ROW_BATTERY:
		status_close(server, "item");
		printf("KWL STATUS act name=battery-more\n");
		kwl_power_menu_open(server, status_view.output);
		break;
	case STATUS_ROW_RECORD:
		/* The screen recording: its panel, or the end of the one that runs; nothing while a file is saved. */
		phase = kwl_record_phase();
		if (phase == KWL_RECORD_SAVING)
			break;

		/* The panel goes, then it starts or stops. */
		status_close(server, "item");
		printf("KWL STATUS act name=record\n");
		kwl_record_toggle(server, "status");
		break;
	case STATUS_ROW_NOTIFICATIONS:
		/* The log of the notifications, which the keyboard opens with Super+N. */
		status_close(server, "item");
		printf("KWL STATUS act name=notifications\n");
		kwl_notify_log_show(server);
		break;
	case STATUS_ROW_SETTINGS: {
		struct kwl_client *client;
		struct kwl_object *surface;
		struct kwl_object *found;

		status_close(server, "settings");
		printf("KWL STATUS act name=settings\n");

		found = NULL;
		for (client = server->clients; client != NULL; client = client->next) {
			if (client->fatal)
				continue;
			for (surface = client->objects; surface != NULL; surface = surface->next) {
				if (surface->kind != KWL_SURFACE ||
				    surface->dead ||
				    !surface->mapped ||
				    surface->role == NULL ||
				    surface->role->top == NULL)
					continue;
				if (strcmp(surface->app_id, "settings") != 0)
					continue;
				if (found == NULL || surface->map_order > found->map_order)
					found = surface;
			}
		}
		if (found != NULL) {
			found->minimized = 0;
			found->desktop = server->desktop;
			kwl_glass_raise(server, found);
			server->dirty = 1;
		} else {
			(void)kwl_spawn(server, KEILAND_BINDIR "/settings", NULL, NULL);
		}
		break;
	}
	default:
		break;
	}
}

/* Gives the switch's top left in a row: at the right, left of the "›", in the middle of the row. */
static void
status_switch_place(
	const struct status_row *row,
	int32_t *x,
	int32_t *y)
{
	/* Right, before the room of the "›", centred up and down. */
	*x = row->x + row->width - STATUS_MORE_WIDTH - STATUS_SWITCH_WIDTH;
	*y = row->y + (row->height - STATUS_SWITCH_HEIGHT) / 2;
}

/* Gives the mute button's top left in the sound's row: at the left of the controls' line under the title. */
static void
status_mute_place(
	const struct status_row *row,
	int32_t *x,
	int32_t *y)
{
	/* Inside the row's own padding, under the title line. */
	*x = row->x + 12;
	*y = row->y + STATUS_TITLE_LINE + (row->height - STATUS_TITLE_LINE - STATUS_MUTE_HEIGHT) / 2;
}

/* Gives the slider's track: its left, its width and its middle, right of the mute button. */
static void
status_slider_place(
	const struct status_row *row,
	int32_t *left,
	int32_t *width,
	int32_t *middle)
{
	int32_t mute_x;
	int32_t mute_y;

	/* Right of the mute button to the row's right padding, in the middle of the button's height. */
	status_mute_place(row, &mute_x, &mute_y);
	*left = mute_x + STATUS_MUTE_WIDTH + 16;
	*width = row->x + row->width - 16 - *left;
	*middle = mute_y + STATUS_MUTE_HEIGHT / 2;
}

/* Gives the volume (0 to 100) the slider means at a point across it. */
static unsigned
status_slider_value(
	const struct status_row *row,
	int32_t x)
{
	int32_t left;
	int32_t width;
	int32_t middle;
	int32_t value;

	/* No row, no change from nothing. */
	if (row == NULL)
		return 0U;

	/* The knob's middle travels the track less its own width. */
	status_slider_place(row, &left, &width, &middle);
	if (width <= STATUS_SLIDER_KNOB)
		return 0U;
	value = (x - left - STATUS_SLIDER_KNOB / 2) * 100 / (width - STATUS_SLIDER_KNOB);
	if (value < 0)
		value = 0;
	if (value > 100)
		value = 100;

	/* Succeeded: the volume there. */
	return (unsigned)value;
}

/* Finds the sound's row of the open panel. */
static const struct status_row *
status_sound_row(
	void)
{
	unsigned index;

	/* Each row. */
	for (index = 0U; index < status_view.row_count; index++) {
		if (status_view.rows[index].kind == STATUS_ROW_SOUND)
			return &status_view.rows[index];
	}

	/* None (never, while open). */
	return NULL;
}

/* Logs the rows' and the controls' places, for the tests that press them. */
static void
status_log_layout(
	void)
{
	static const char *const names[] = { "wifi", "bluetooth", "cloud", "sound", "input", "battery", "notifications", "settings", "microphone", "recorded", "record" };
	const struct status_row *row;
	unsigned index;
	int32_t x;
	int32_t y;
	int32_t width;
	int32_t middle;

	/* Each row, and its switch, mute button or slider. */
	for (index = 0U; index < status_view.row_count; index++) {
		row = &status_view.rows[index];
		printf("KWL STATUS item name=%s x=%d y=%d width=%d height=%d\n", names[row->kind], row->x, row->y, row->width, row->height);

		/* A radio's switch. */
		if (row->kind == STATUS_ROW_WIFI || row->kind == STATUS_ROW_BLUETOOTH || row->kind == STATUS_ROW_CLOUD) {
			status_switch_place(row, &x, &y);
			printf("KWL STATUS item name=%s-switch x=%d y=%d width=%d height=%d\n", names[row->kind], x, y, STATUS_SWITCH_WIDTH, STATUS_SWITCH_HEIGHT);
		}

		/* The sound's mute button and slider. */
		if (row->kind == STATUS_ROW_SOUND) {
			status_mute_place(row, &x, &y);
			printf("KWL STATUS item name=mute x=%d y=%d width=%d height=%d\n", x, y, STATUS_MUTE_WIDTH, STATUS_MUTE_HEIGHT);
			status_slider_place(row, &x, &width, &middle);
			printf("KWL STATUS item name=volume x=%d y=%d width=%d height=%d\n", x, middle - STATUS_SLIDER_KNOB / 2, width, STATUS_SLIDER_KNOB);
		}
	}
}

/* Draws one row: a light card under it and what it shows. */
static void
status_draw_row(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct status_row *row)
{
	static const float card[4] = { 1.0f, 1.0f, 1.0f, 0.55f };
	static const float dark[4] = { 0.12f, 0.16f, 0.24f, 1.0f };
	static const float soft[4] = { 0.34f, 0.38f, 0.46f, 1.0f };
	char name[64];
	char state[160];
	char brief[160];
	char percent[48];
	unsigned on;
	unsigned usable;
	unsigned alert;
	size_t length;
	int32_t width;
	int32_t limit;
	unsigned phase;

	/* The card the row's controls stand on. */
	glass_draw_solid(server, command, (float)row->x, (float)row->y, (float)row->width, (float)row->height, STATUS_ROW_RADIUS, card);

	/* What the row shows. */
	switch (row->kind) {
	case STATUS_ROW_WIFI:
		/* The network: Wi-Fi's switch and its state, or the wired connection's state beside a switch that cannot be used. */
		kwl_network_panel_state(&usable, &on, state, sizeof(state));
		(void)snprintf(name, sizeof(name), "%s", kl_tr("Wi-Fi"));
		if (!usable)
			(void)snprintf(name, sizeof(name), "%s", kl_tr("Network"));
		status_draw_switch_row(server, command, row, name, state, on, usable, 0U);
		break;
	case STATUS_ROW_BLUETOOTH:
		/* Bluetooth's switch and its state. */
		kwl_bluetooth_panel_state(&usable, &on, state, sizeof(state));
		status_draw_switch_row(server, command, row, kl_tr("Bluetooth"), state, on, usable, 0U);
		break;
	case STATUS_ROW_CLOUD:
		/* Cloud Storage switch and 1-line status. */
		kwl_online_bar_panel_state(&usable, &on, &alert, state, sizeof(state));

		/* Words too long for the row give way to their shorter form. */
		width = glass_text_width(server, SIZE_BAR, state);
		limit = status_switch_row_limit(row);
		if (width > limit) {
			kwl_online_bar_panel_brief(brief, sizeof(brief));
			if (brief[0] != '\0')
				(void)snprintf(state, sizeof(state), "%s", brief);
		}

		status_draw_switch_row(server, command, row, kl_tr("Cloud Storage"), state, on, usable, alert);
		break;
	case STATUS_ROW_SOUND:
		/* The sound's title, mute button and slider. */
		status_draw_sound(server, command, row);
		break;
	case STATUS_ROW_INPUT:
		/* The input method: its name, the language chosen and what a press does. */
		glass_draw_text(server, command, SIZE_TITLE, row->x + 14, row->y + 24, kl_tr("Input"), row->width - 80, dark);
		glass_draw_text(server, command, SIZE_BAR, row->x + 14, row->y + 44, kl_tr("Tap to switch the language"), row->width - 80, soft);
		state[0] = '\0';
		(void)kwl_ime_panel_label(server, state, sizeof(state));
		width = glass_text_width(server, SIZE_TITLE, state);
		glass_draw_text(server, command, SIZE_TITLE, row->x + row->width - 24 - width, row->y + 36, state, 60, dark);
		break;
	case STATUS_ROW_BATTERY:
		/* The battery's charge, and whether it charges or is plugged in, with a chevron for the power menu. */
		(void)snprintf(percent, sizeof(percent), "%d%%", server->power.percent);
		glass_draw_text(server, command, SIZE_TITLE, row->x + 14, row->y + 28, kl_tr("Battery"), row->width - 120, dark);
		if (server->power.charging != 0U)
			(void)snprintf(percent, sizeof(percent), "%d%% %s", server->power.percent, kl_tr("Charging"));
		else if (server->power.source == KL_BACKEND_POWER_SOURCE_AC)
			(void)snprintf(percent, sizeof(percent), "%d%% %s", server->power.percent, kl_tr("Plugged in"));
		width = glass_text_width(server, SIZE_BAR, percent);
		glass_draw_text(server, command, SIZE_BAR, row->x + row->width - STATUS_MORE_WIDTH - 4 - width, row->y + 28, percent, row->width / 2, soft);
		glass_draw_text(server, command, SIZE_TITLE, row->x + row->width - STATUS_MORE_WIDTH + 12, row->y + row->height / 2 + 8, "\xe2\x80\xba", STATUS_MORE_WIDTH, dark);
		break;
	case STATUS_ROW_NOTIFICATIONS:
		/* The notifications: how many the log keeps, or that there is none. */
		(void)snprintf(state, sizeof(state), "%s", kl_tr("No notifications"));
		length = kwl_notify_log_length();
		if (length > 0U) {
			(void)snprintf(percent, sizeof(percent), "%lu", (unsigned long)length);
			(void)kl_tr_format(state, sizeof(state), kl_trn("{1} notification", "{1} notifications", (unsigned long)length), percent, (const char *)NULL);
		}
		glass_draw_text(server, command, SIZE_TITLE, row->x + 14, row->y + 24, kl_tr("Notifications"), row->width - 48, dark);
		glass_draw_text(server, command, SIZE_BAR, row->x + 14, row->y + 44, state, row->width - 48, soft);
		glass_draw_text(server, command, SIZE_TITLE, row->x + row->width - STATUS_MORE_WIDTH + 12, row->y + row->height / 2 + 8, "\xe2\x80\xba", STATUS_MORE_WIDTH, dark);
		break;
	case STATUS_ROW_SETTINGS:
		glass_draw_text(server, command, SIZE_TITLE, row->x + 14, row->y + row->height / 2 + 6, kl_tr("Settings"), row->width - 48, dark);
		glass_draw_text(server, command, SIZE_TITLE, row->x + row->width - STATUS_MORE_WIDTH + 12, row->y + row->height / 2 + 8, "\xe2\x80\xba", STATUS_MORE_WIDTH, dark);
		break;
	case STATUS_ROW_MICROPHONE:
		/* A microphone's stream runs; the row only says so (a press does nothing). */
		glass_draw_text(server, command, SIZE_TITLE, row->x + 14, row->y + row->height / 2 + 6, kl_tr("The microphone is in use"), row->width - 20, dark);
		break;
	case STATUS_ROW_RECORDED:
		/* The sound being played is recorded; the row only says so, with the room the long line needs. */
		glass_draw_text(server, command, SIZE_TITLE, row->x + 14, row->y + row->height / 2 + 6, kl_tr("The sound of this device is being recorded"), row->width - 20, dark);
		break;
	case STATUS_ROW_RECORD:
		/* The screen recording: what a press does, or that the file is being saved. */
		phase = kwl_record_phase();
		switch (phase) {
		case KWL_RECORD_IDLE:
			glass_draw_text(server, command, SIZE_TITLE, row->x + 14, row->y + row->height / 2 + 6, kl_tr("Screen Recording"), row->width - 48, dark);
			glass_draw_text(server, command, SIZE_TITLE, row->x + row->width - STATUS_MORE_WIDTH + 12, row->y + row->height / 2 + 8, "\xe2\x80\xba", STATUS_MORE_WIDTH, dark);
			break;
		case KWL_RECORD_SAVING:
			glass_draw_text(server, command, SIZE_TITLE, row->x + 14, row->y + row->height / 2 + 6, kl_tr("Saving the recording…"), row->width - 20, soft);
			break;
		default:
			glass_draw_text(server, command, SIZE_TITLE, row->x + 14, row->y + row->height / 2 + 6, kl_tr("Stop Recording"), row->width - 20, dark);
			break;
		}

		/* The recording's row is drawn. */
		break;
	default:
		break;
	}
}

/* Draws a radio's row: its name and state at the left, its switch and the "›" at the right. */
static void
status_draw_switch_row(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct status_row *row,
	const char *name,
	const char *state,
	unsigned on,
	unsigned usable,
	unsigned alert)
{
	static const float dark[4] = { 0.12f, 0.16f, 0.24f, 1.0f };
	static const float soft[4] = { 0.34f, 0.38f, 0.46f, 1.0f };
	static const float warning[4] = { 0.72f, 0.12f, 0.10f, 1.0f };
	const float *state_color;
	int32_t limit;
	int32_t x;
	int32_t y;

	/* The name and the state, short of the switch. */
	limit = status_switch_row_limit(row);
	glass_draw_text(server, command, SIZE_TITLE, row->x + 14, row->y + 24, name, limit, dark);
	state_color = soft;
	if (alert != 0U)
		state_color = warning;
	glass_draw_text(server, command, SIZE_BAR, row->x + 14, row->y + 44, state, limit, state_color);

	/* The switch, faded when the radio cannot be switched. */
	status_switch_place(row, &x, &y);
	if (usable) {
		status_draw_switch(server, command, x, y, on, 1.0f);
	} else {
		status_draw_switch(server, command, x, y, on, 0.35f);
	}

	/* The "›" that opens the radio's own menu. */
	glass_draw_text(server, command, SIZE_TITLE, row->x + row->width - STATUS_MORE_WIDTH + 12, row->y + row->height / 2 + 8, "\xe2\x80\xba", STATUS_MORE_WIDTH, dark);
}

/* Gives the width the name and the state of a switch row have, short of the switch. */
static int32_t
status_switch_row_limit(
	const struct status_row *row)
{
	/* What the switch, the "›" and the margins leave. */
	return row->width - STATUS_MORE_WIDTH - STATUS_SWITCH_WIDTH - 28;
}

/* Draws the sound's row: the title and the volume over the mute button and the slider. */
static void
status_draw_sound(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct status_row *row)
{
	static const float dark[4] = { 0.12f, 0.16f, 0.24f, 1.0f };
	static const float soft[4] = { 0.34f, 0.38f, 0.46f, 1.0f };
	static const float track[4] = { 0.62f, 0.66f, 0.72f, 0.55f };
	static const float button[4] = { 0.62f, 0.66f, 0.72f, 0.35f };
	static const float white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	static const float edge[4] = { 0.12f, 0.16f, 0.24f, 0.25f };
	char text[48];
	float fill[4];
	float fade;
	unsigned value;
	unsigned muted;
	unsigned kept;
	int32_t mute_x;
	int32_t mute_y;
	int32_t left;
	int32_t width;
	int32_t middle;
	int32_t knob;
	int sound;

	/* The title, and at the right the volume (Muted, or the percent) and "›" to open the full sound menu. */
	kwl_volume_panel_state(&value, &muted, &sound);
	glass_draw_text(server, command, SIZE_TITLE, row->x + 14, row->y + 26, kl_tr("Sound"), row->width / 2, dark);
	(void)snprintf(text, sizeof(text), "%u%%", value);
	if (muted)
		(void)snprintf(text, sizeof(text), "%s", kl_tr("Muted"));
	if (!sound)
		(void)snprintf(text, sizeof(text), "%s", kl_tr("No sound"));
	glass_draw_text(server, command, SIZE_BAR, row->x + row->width - 30 - glass_text_width(server, SIZE_BAR, text), row->y + 26, text, row->width / 2, soft);
	glass_draw_text(server, command, SIZE_TITLE, row->x + row->width - 20, row->y + 27, "\xe2\x80\xba", 16, dark);

	/* The controls are pale and do nothing without sound. */
	fade = 1.0f;
	if (!sound)
		fade = 0.35f;

	/* The mute button: compact speaker icon, filled with the accent while muted. */
	status_mute_place(row, &mute_x, &mute_y);
	kept = server->keep_colours;
	memcpy(fill, button, sizeof(fill));
	if (muted) {
		kwl_accent_colour(server, server->dark, KWL_ACCENT_FILL, fade, fill);
		kept = kwl_accent_as_is(server);
	}

	/* The button, the accent's colours given back, and its speaker icon. */
	glass_draw_solid(server, command, (float)mute_x, (float)mute_y, (float)STATUS_MUTE_WIDTH, (float)STATUS_MUTE_HEIGHT, (float)STATUS_MUTE_HEIGHT / 2.0f, fill);
	kwl_accent_done(server, kept);
	glass_draw_icon(server, command, muted ? GLASS_ICON_VOLUME_MUTED : GLASS_ICON_VOLUME_2, mute_x + (STATUS_MUTE_WIDTH - 20) / 2, mute_y + (STATUS_MUTE_HEIGHT - 20) / 2, 20U, muted ? white : dark);

	/* The slider: the track, its filled part and the knob at the volume (white in the dark appearance too, as a switch's). */
	status_slider_place(row, &left, &width, &middle);
	glass_draw_solid(server, command, (float)left, (float)(middle - STATUS_TRACK_HEIGHT / 2), (float)width, (float)STATUS_TRACK_HEIGHT, (float)STATUS_TRACK_HEIGHT / 2.0f, track);
	knob = left + (int32_t)((unsigned)(width - STATUS_SLIDER_KNOB) * value / 100U);
	kwl_accent_colour(server, server->dark, KWL_ACCENT_FILL, fade, fill);
	kept = kwl_accent_as_is(server);
	glass_draw_solid(server, command, (float)left, (float)(middle - STATUS_TRACK_HEIGHT / 2), (float)(knob - left + STATUS_SLIDER_KNOB / 2), (float)STATUS_TRACK_HEIGHT, (float)STATUS_TRACK_HEIGHT / 2.0f, fill);
	glass_draw_solid(server, command, (float)knob - 1.0f, (float)(middle - STATUS_SLIDER_KNOB / 2) - 1.0f, (float)STATUS_SLIDER_KNOB + 2.0f, (float)STATUS_SLIDER_KNOB + 2.0f, (float)STATUS_SLIDER_KNOB / 2.0f + 1.0f, edge);
	glass_draw_solid(server, command, (float)knob, (float)(middle - STATUS_SLIDER_KNOB / 2), (float)STATUS_SLIDER_KNOB, (float)STATUS_SLIDER_KNOB, (float)STATUS_SLIDER_KNOB / 2.0f, white);
	kwl_accent_done(server, kept);
}

/* Draws a switch with its top left at x, y: on or off, faded when it cannot be used. */
static void
status_draw_switch(
	struct kwl_server *server,
	struct kwl_list *command,
	int32_t x,
	int32_t y,
	unsigned on,
	float fade)
{
	float pill[4] = { 0.62f, 0.66f, 0.72f, 1.0f };
	float white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	int32_t inset;
	unsigned kept;

	/* The pill: the accent the user chose when on, drawn as it is with its knob (ws179-p001). */
	kept = server->keep_colours;
	if (on) {
		kwl_accent_colour(server, server->dark, KWL_ACCENT_FILL, 1.0f, pill);
		kept = kwl_accent_as_is(server);
	}

	/* Faded when it cannot be used, and drawn. */
	pill[3] *= fade;
	white[3] *= fade;
	glass_draw_solid(server, command, (float)x, (float)y, (float)STATUS_SWITCH_WIDTH, (float)STATUS_SWITCH_HEIGHT, (float)STATUS_SWITCH_HEIGHT / 2.0f, pill);

	/* The knob, right when on. */
	inset = (STATUS_SWITCH_HEIGHT - STATUS_KNOB) / 2;
	if (on) {
		glass_draw_solid(server, command, (float)(x + STATUS_SWITCH_WIDTH - inset - STATUS_KNOB), (float)(y + inset), (float)STATUS_KNOB, (float)STATUS_KNOB, (float)STATUS_KNOB / 2.0f, white);
	} else {
		glass_draw_solid(server, command, (float)(x + inset), (float)(y + inset), (float)STATUS_KNOB, (float)STATUS_KNOB, (float)STATUS_KNOB / 2.0f, white);
	}

	/* The accent's colours given back. */
	kwl_accent_done(server, kept);
}
