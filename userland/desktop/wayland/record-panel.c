/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The screen recording's panel and count.  Shift+Super+R or the status
 * panel opens a small panel at the bottom centre of the display that has the
 * bar: the screen, a window or an area, the system's sound, the microphone (off
 * every time), the full size for a large picture, and Cancel and Start.  Start
 * keeps the choice and begins the recording (record.c), and a count of three
 * shows at the centre until the first picture is taken; Esc or the key again
 * gives it up.
 *
 * For an area the display is covered and the rectangle left bright, with its
 * marks and its size: a press outside the panel moves or draws the rectangle
 * (record-area.c), and the arrows move it.  The cover stays for the count,
 * which shows at the rectangle's middle, and while the area is recorded a red
 * frame stays just outside it, so none of them is in the recording.
 *
 * For a window the display is dimmed around the window under the pointer,
 * with a frame in the accent; a press chooses it, and the panel names it.
 * Its count shows at the window's middle, with nothing dimmed.
 *
 * The panel shows over fullscreen windows too.  It is closed by Cancel, Esc,
 * a press outside it (but for an area or a window), another popup, a change of
 * the display, the lock screen or a system dialog.  While it is open it takes
 * every key pressed and every button; while the count shows only Esc is its
 * own.  Over a covered display no press reaches what is under the cover.
 */

#include "record.h"
#include "record-area.h"
#include "record-window.h"
#include "compose.h"
#include "extras.h"
#include "glass.h"
#include "toplevel.h"

#include <keiland/keiland.h>

#include "userland/desktop/recorder/record-wire.h"
#include "userland/desktop/wayland/backend/keiland-backend.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The panel's size and its place above the bottom edge. */
#define PANEL_WIDTH		380
#define PANEL_WIDTH_MOST	480
#define PANEL_RADIUS		12.0f
#define PANEL_PADDING		16
#define PANEL_TITLE		44
#define PANEL_ROW		44
#define PANEL_WINDOW_ROW	28
#define PANEL_REASON		28
#define PANEL_BUTTONS		60
#define PANEL_BOTTOM		32
#define PANEL_MARGIN		8

/* The buttons of Cancel and Start. */
#define BUTTON_HEIGHT		36
#define BUTTON_WIDTH		96
#define BUTTON_RADIUS		10.0f
#define BUTTON_GAP		8

/* The count's circle. */
#define COUNT_SIDE		120

/* The longer side above which the display's own size is offered apart from the recorder's usual size. */
#define RECORD_SHRUNK_SIDE	1920U

/* An area's cover, its frame, its marks and how near a press takes one, in units of the screen. */
#define AREA_COVER		0.45f
#define AREA_OUTLINE		2.0f
#define AREA_MARK		12.0f
#define AREA_REACH		22

/* The area's size under it, and the gap to its side. */
#define AREA_LABEL_HEIGHT	26.0f
#define AREA_LABEL_GAP		8.0f

/* The red frame around a recorded area: the gap to it and its width, in pixels of the picture. */
#define AREA_FRAME_GAP		2
#define AREA_FRAME_WIDTH	2

/* A chosen window's cover, and its frame's width in units of the screen. */
#define WINDOW_COVER		0.30f
#define WINDOW_OUTLINE		3.0f

/* How far an arrow moves the area, and with Shift (the area stays on even pixels). */
#define AREA_STEP		2
#define AREA_STEP_FAR		10

/* The keys of the panel (evdev), and the Shift bit of the server's modifiers. */
#define PANEL_KEY_ESC		1U
#define PANEL_KEY_ENTER		28U
#define PANEL_KEY_KP_ENTER	96U
#define PANEL_KEY_UP		103U
#define PANEL_KEY_LEFT		105U
#define PANEL_KEY_RIGHT		106U
#define PANEL_KEY_DOWN		108U
#define PANEL_MODIFIER_SHIFT	0x01U

/* The keys and buttons whose releases are remembered. */
#define PANEL_KEYS		256U
#define PANEL_BUTTON_CODES	32U

/* The rows that are switched. */
enum panel_row {
	PANEL_ROW_SOUND = 0,
	PANEL_ROW_MICROPHONE,
	PANEL_ROW_FULL,
	PANEL_ROW_NONE
};

/*
 * The panel.  taken_keys and taken_buttons remember the presses it took, so
 * that their releases are its own too, open or not; shown_available and
 * shown_reachable are what was last drawn, and hovered the window under the
 * pointer while a window is chosen (only compared).
 */
struct record_panel {
	unsigned open;
	unsigned range;
	unsigned sound;
	unsigned microphone;
	unsigned full;
	int shown_available;
	unsigned shown_reachable;
	const struct kwl_object *hovered;
	uint32_t taken_keys[PANEL_KEYS / 32U];
	uint32_t taken_buttons;
};

/*
 * Where the panel's parts are, as they are now; area is 1 while a part of the
 * display is chosen, window 1 while a window is, with the one chosen.
 */
struct panel_layout {
	struct kwl_plane_rect output;
	uint32_t pixels_width;
	uint32_t pixels_height;
	unsigned area;
	unsigned window;
	struct kwl_object *chosen;
	int32_t x;
	int32_t y;
	int32_t width;
	int32_t height;
	int32_t range_top;
	int32_t range_width;
	int32_t screen_x;
	int32_t window_x;
	int32_t area_x;
	int32_t window_top;
	int32_t rows_top;
	int32_t buttons_top;
	int32_t cancel_x;
	int32_t cancel_width;
	int32_t start_x;
	int32_t start_width;
	unsigned full_shown;
	unsigned reachable;
	unsigned can_start;
	const char *reason;
};

/*
 * The session's one panel, on the main thread only.  All zero is closed with
 * no press taken; its choice is set anew at each opening, and the presses it
 * took are kept after it closes until their releases come.
 */
static struct record_panel panel_view;

/* The area of the display to record, kept from one opening to the next. */
static struct record_area panel_area;

static void panel_layout(struct kwl_server *server, struct panel_layout *layout);
static void panel_full_text(struct kwl_server *server, char *text, size_t size);
static void panel_start(struct kwl_server *server);
static enum panel_row panel_row_at(const struct panel_layout *layout, int32_t x, int32_t y);
static int panel_bar_at(struct kwl_server *server);
static void panel_draw_open(struct kwl_server *server, struct kwl_list *command);
static void panel_draw_count(struct kwl_server *server, struct kwl_list *command, unsigned count, int32_t centre, int32_t middle);
static void panel_draw_range(struct kwl_server *server, struct kwl_list *command, const struct panel_layout *layout);
static void panel_draw_cover(struct kwl_server *server, struct kwl_list *command, const VkRect2D *area);
static void panel_draw_marks(struct kwl_server *server, struct kwl_list *command, const VkRect2D *area);
static void panel_draw_size(struct kwl_server *server, struct kwl_list *command, const VkRect2D *area);
static void panel_draw_frame(struct kwl_server *server, struct kwl_list *command, const VkRect2D *area);
static int panel_area_place(struct kwl_server *server, const VkRect2D *area, struct kwl_plane_rect *output, float *edges);
static void panel_area_rect(VkRect2D *area);
static void panel_area_press(struct kwl_server *server, const struct panel_layout *layout);
static uint32_t panel_area_motion(struct kwl_server *server);
static uint32_t panel_area_cursor(enum record_area_part part);
static void panel_area_key(struct kwl_server *server, uint32_t key);
static void panel_range_press(struct kwl_server *server, const struct panel_layout *layout);
static void panel_window_begin(struct kwl_server *server);
static struct kwl_object *panel_window_under(struct kwl_server *server, const struct panel_layout *layout);
static void panel_draw_window_cover(struct kwl_server *server, struct kwl_list *command);
static void panel_count_place(struct kwl_server *server, int32_t *centre, int32_t *middle);
static void panel_draw_row(struct kwl_server *server, struct kwl_list *command, const struct panel_layout *layout, int32_t top, const char *name, unsigned on, float fade);
static void panel_draw_switch(struct kwl_server *server, struct kwl_list *command, int32_t right, int32_t middle, unsigned on, float fade);

/*
 * Opens the panel, with the choice of the last time and the microphone off.
 */
void
kwl_record_panel_open(
	struct kwl_server *server,
	const char *via)
{
	unsigned phase;
	int number;
	int error;

	/* Only when nothing is recorded, and never on the login or lock screen. */
	if (panel_view.open ||
	    server->greeter ||
	    server->locked)
		return;

	/* A recording that is there has no panel. */
	phase = kwl_record_phase();
	if (phase != KWL_RECORD_IDLE)
		return;

	/* Only one bar popup at a time. */
	kwl_bar_popups_dismiss(server, KWL_BAR_POPUP_RECORD, "other");

	/* The range, the sound and the size as last started with; the microphone is chosen each time. */
	panel_view.open = 1U;
	panel_view.range = KWL_RECORD_SCREEN;
	panel_view.sound = 1U;
	panel_view.microphone = 0U;
	panel_view.full = 0U;
	panel_view.hovered = NULL;
	kwl_record_window_keep(NULL);
	error = kwl_settings_number(server, "recording.range", &number);
	if (error == 0 && number == (int)KWL_RECORD_AREA)
		panel_view.range = KWL_RECORD_AREA;

	/* A window likewise. */
	if (error == 0 && number == (int)KWL_RECORD_WINDOW)
		panel_view.range = KWL_RECORD_WINDOW;

	/* An area starts from its first rectangle. */
	if (panel_view.range == KWL_RECORD_AREA && server->compose != NULL)
		record_area_begin(&panel_area, server->compose->target_width, server->compose->target_height);

	/* A window starts from the one to be recorded. */
	if (panel_view.range == KWL_RECORD_WINDOW)
		panel_window_begin(server);

	/* The system's sound, as chosen last. */
	error = kwl_settings_number(server, "recording.sound", &number);
	if (error == 0) {
		panel_view.sound = 0U;
		if (number != 0)
			panel_view.sound = 1U;
	}

	/* The full size, as chosen last. */
	error = kwl_settings_number(server, "recording.full", &number);
	if (error == 0) {
		panel_view.full = 0U;
		if (number != 0)
			panel_view.full = 1U;
	}

	/* Whether this machine can encode is asked while the panel shows. */
	kwl_record_probe(server);
	server->dirty = 1;
	printf("KWL RECORD panel open via=%s\n", via);
}

/*
 * Closes the panel; nothing is kept of a choice not started with.
 */
void
kwl_record_panel_dismiss(
	struct kwl_server *server,
	const char *via)
{
	if (!panel_view.open)
		return;

	/* Closed; the presses taken keep their releases. */
	panel_view.open = 0U;

	/* A press on the area ends with the panel, and its cursor with it; so does the window chosen. */
	record_area_release(&panel_area);
	kwl_record_window_keep(NULL);
	kwl_cursor_frame(server, 0U);
	server->dirty = 1;
	printf("KWL RECORD panel closed via=%s\n", via);
}

/*
 * Tells whether the panel is open.
 */
int
kwl_record_panel_is_open(void)
{
	/* Closed. */
	if (panel_view.open == 0U)
		return 0;

	/* Succeeded: open. */
	return 1;
}

/*
 * Gives the output the panel is on, or KWL_PLANE_SLOTS when it is closed.
 */
unsigned
kwl_record_panel_open_output(void)
{
	if (!panel_view.open)
		return KWL_PLANE_SLOTS;

	/* Succeeded: the panel is on the display the planes are anchored to. */
	return KWL_PLANE_ANCHOR;
}

/*
 * Tells whether the pointer and the touches stay over the cover: while the
 * panel of an area or a window is open, and during an area's count.
 */
int
kwl_record_panel_covers(void)
{
	VkRect2D area;
	unsigned phase;
	int recorded;

	/* Open: for an area or a window. */
	if (panel_view.open) {
		if (panel_view.range == KWL_RECORD_AREA || panel_view.range == KWL_RECORD_WINDOW)
			return 1;

		/* The screen's panel covers nothing. */
		return 0;
	}

	/* The count of an area. */
	phase = kwl_record_phase();
	if (phase != KWL_RECORD_COUNTING)
		return 0;

	/* Succeeded: whether what is counted is an area. */
	recorded = kwl_record_area(&area);
	return recorded;
}

/*
 * Tells whether the panel or the count is on the screen, so that the frames
 * are to be composed.
 */
int
kwl_record_panel_showing(void)
{
	unsigned count;

	/* The open panel. */
	if (panel_view.open)
		return 1;

	/* Nothing counts either. */
	count = kwl_record_count();
	if (count == 0U)
		return 0;

	/* Succeeded: the count shows. */
	return 1;
}

/*
 * Gives the place on the desktop the panel, the count or the cover takes.
 * Returns 0 when none shows.
 */
int
kwl_record_panel_box(
	struct kwl_server *server,
	struct kwl_overlay_box *box)
{
	struct panel_layout layout;
	struct kwl_plane_rect output;
	unsigned count;
	int32_t centre;
	int32_t middle;
	int covers;

	/* No box until there is something to cover. */
	memset(box, 0, sizeof(*box));

	/* The cover of an area or a window takes the whole display. */
	count = kwl_record_count();
	covers = kwl_record_panel_covers();
	if (covers &&
	    (panel_view.open ||
	     count != 0U)) {
		(void)kwl_output_rect(server, KWL_PLANE_ANCHOR, &output);
		kwl_overlay_box_add_shadowed(box, output.x, output.y, output.width, output.height, 0, 0);
		return 1;
	}

	/* The panel and its shadow. */
	if (panel_view.open) {
		panel_layout(server, &layout);
		kwl_overlay_box_add_shadowed(box, layout.x, layout.y, (uint32_t)layout.width, (uint32_t)layout.height, 6, 40);
		return 1;
	}

	/* The count's circle. */
	if (count == 0U)
		return 0;

	/* The circle at the display's middle, with its shadow. */
	panel_count_place(server, &centre, &middle);
	kwl_overlay_box_add_shadowed(box, centre - COUNT_SIDE / 2, middle - COUNT_SIDE / 2, COUNT_SIDE, COUNT_SIDE, 0, 0);

	/* Succeeded: the count's place. */
	return 1;
}

/*
 * Tells whether the other displays' passes draw something of the panel's too:
 * the cover of a window being chosen, or a window's count, since the window
 * may be on any of them.
 */
int
kwl_record_panel_spreads(void)
{
	struct kwl_object *window;
	unsigned count;

	/* A window being chosen. */
	if (panel_view.open && panel_view.range == KWL_RECORD_WINDOW)
		return 1;

	/* Succeeded: whether a window's count shows. */
	count = kwl_record_count();
	window = kwl_record_window_shown();
	if (count == 0U || window == NULL)
		return 0;

	/* Succeeded: a window's count shows. */
	return 1;
}

/*
 * Draws the panel, the count, or an area's cover and frame on the display that
 * has the bar; a window's cover and count also on the other displays
 * (kwl_record_panel_spreads).
 */
void
kwl_record_panel_draw(
	struct kwl_server *server,
	struct kwl_list *command)
{
	struct kwl_plane_rect output;
	VkRect2D area;
	float edges[4];
	unsigned count;
	unsigned phase;
	int32_t centre;
	int32_t middle;
	int anchor;
	int spreads;
	int recorded;
	int placed;
	int choosing;

	/* Not on the login or lock screen. */
	if (server->greeter || server->locked)
		return;

	/* What there is to draw: a count, the open panel, the chosen window. */
	count = kwl_record_count();
	phase = kwl_record_phase();
	recorded = kwl_record_area(&area);
	choosing = 0;
	if (panel_view.open && panel_view.range == KWL_RECORD_WINDOW)
		choosing = 1;

	/* Nothing of it shows. */
	if (!panel_view.open &&
	    count == 0U &&
	    !recorded)
		return;

	/* Only on that display, but for a window's cover and count. */
	anchor = 0;
	if (server->view_output == KWL_PLANE_ANCHOR)
		anchor = 1;

	/* A window's count or an area may spread over the displays. */
	spreads = kwl_record_panel_spreads();
	if (!anchor && !spreads)
		return;

	/* Over the windows and the popups, in the colours the appearance maps. */
	server->layer_on = 0U;
	server->cover_count = 0U;
	server->draw_section = KWL_SECTION_OTHER;
	server->keep_colours = 0U;

	/* The open panel, over the cover of the area or the window being chosen. */
	if (panel_view.open) {
		if (panel_view.range == KWL_RECORD_AREA && server->compose != NULL) {
			panel_area_rect(&area);
			panel_draw_cover(server, command, &area);
			panel_draw_marks(server, command, &area);
			panel_draw_size(server, command, &area);
		}

		/* The windows that can be chosen are covered lightly. */
		if (choosing)
			panel_draw_window_cover(server, command);

		/* The panel itself is on the anchor display only. */
		if (anchor)
			panel_draw_open(server, command);

		/* Succeeded: the open panel is drawn. */
		return;
	}

	/* While an area is recorded, only the frame around it. */
	if (recorded && phase == KWL_RECORD_RUNNING) {
		panel_draw_frame(server, command, &area);
		return;
	}

	/* The count of an area: at its middle, over its cover. */
	if (recorded) {
		panel_draw_cover(server, command, &area);
		placed = panel_area_place(server, &area, &output, edges);
		if (placed && count != 0U)
			panel_draw_count(server, command, count, (int32_t)((edges[0] + edges[2]) / 2.0f), (int32_t)((edges[1] + edges[3]) / 2.0f));

		/* Succeeded: the area's count is drawn. */
		return;
	}

	/* The count of a window at its middle, or of the screen at the display's. */
	if (count == 0U)
		return;

	/* The count's circle. */
	panel_count_place(server, &centre, &middle);
	panel_draw_count(server, command, count, centre, middle);
}

/*
 * Takes a pointer button.  While the panel is open every press is its own
 * but one on the bar, which closes it and goes on to the bar.  Returns 1
 * when the button was taken.
 */
int
kwl_record_panel_button(
	struct kwl_server *server,
	uint32_t button,
	uint32_t state)
{
	struct panel_layout layout;
	struct kwl_object *window;
	enum panel_row row;
	uint32_t bit;
	int covers;
	int inside;
	int bar;

	/* The button's bit; other buttons have none. */
	bit = 0U;
	if (button >= KWL_BUTTON_LEFT && button - KWL_BUTTON_LEFT < PANEL_BUTTON_CODES)
		bit = 1U << (button - KWL_BUTTON_LEFT);

	/* The release of a press the panel took is its own; another release goes on. */
	if (state == 0U) {
		if ((panel_view.taken_buttons & bit) == 0U)
			return 0;

		/* The release of a press the panel took is the panel's. */
		panel_view.taken_buttons &= ~bit;

		/* The left button's release ends a press on the area. */
		if (button == KWL_BUTTON_LEFT && panel_area.holding != 0U) {
			record_area_release(&panel_area);
			server->dirty = 1;
		}

		/* Succeeded: the release is taken. */
		return 1;
	}

	/* Closed: a press during the count of an area is eaten, as nothing under the cover hears it. */
	if (!panel_view.open) {
		covers = kwl_record_panel_covers();
		if (!covers)
			return 0;

		/* The press is taken, and its release with it. */
		panel_view.taken_buttons |= bit;
		return 1;
	}

	/*
	 * A press outside the panel moves or draws the area being chosen, or
	 * chooses the window under it; else it closes the panel, and on the bar
	 * goes on to what is there.
	 */
	panel_layout(server, &layout);
	inside = 0;
	if (server->pointer_x >= layout.x &&
	    server->pointer_x < layout.x + layout.width &&
	    server->pointer_y >= layout.y &&
	    server->pointer_y < layout.y + layout.height)
		inside = 1;
	if (!inside && layout.area) {
		panel_view.taken_buttons |= bit;
		if (button == KWL_BUTTON_LEFT && server->pointer_output == KWL_PLANE_ANCHOR)
			panel_area_press(server, &layout);

		/* Succeeded: the press on the area is taken. */
		return 1;
	}

	/* A press outside the panel chooses a window. */
	if (!inside && layout.window) {
		panel_view.taken_buttons |= bit;
		window = panel_window_under(server, &layout);
		if (button != KWL_BUTTON_LEFT || window == NULL)
			return 1;

		/* The window under the pointer is the one to record. */
		kwl_record_window_keep(window);
		server->dirty = 1;
		printf("KWL RECORD window chosen\n");
		return 1;
	}

	/* A press outside closes the panel. */
	if (!inside) {
		kwl_record_panel_dismiss(server, "outside");

		/* On the bar, the press goes on to what is there. */
		bar = panel_bar_at(server);
		if (bar)
			return 0;

		/* The press is taken with its release. */
		panel_view.taken_buttons |= bit;
		return 1;
	}

	/* A press on the panel is the panel's. */
	panel_view.taken_buttons |= bit;
	if (button != KWL_BUTTON_LEFT)
		return 1;

	/* The row of the range: the screen, a window or an area. */
	if (server->pointer_y >= layout.range_top && server->pointer_y < layout.rows_top) {
		panel_range_press(server, &layout);
		return 1;
	}

	/* A press anywhere on a row switches it; the sound's rows need the sound service. */
	row = panel_row_at(&layout, server->pointer_x, server->pointer_y);
	switch (row) {
	case PANEL_ROW_SOUND:
		if (layout.reachable) {
			panel_view.sound = !panel_view.sound;
			server->dirty = 1;
		}

		/* Succeeded: the row took the press. */
		return 1;
	case PANEL_ROW_MICROPHONE:
		if (layout.reachable) {
			panel_view.microphone = !panel_view.microphone;
			server->dirty = 1;
		}

		/* Succeeded: the row took the press. */
		return 1;
	case PANEL_ROW_FULL:
		panel_view.full = !panel_view.full;
		server->dirty = 1;
		return 1;
	default:
		break;
	}

	/* The two buttons. */
	if (server->pointer_y < layout.buttons_top + (PANEL_BUTTONS - BUTTON_HEIGHT) / 2 ||
	    server->pointer_y >= layout.buttons_top + (PANEL_BUTTONS + BUTTON_HEIGHT) / 2)
		return 1;
	if (server->pointer_x >= layout.cancel_x && server->pointer_x < layout.cancel_x + layout.cancel_width) {
		kwl_record_panel_dismiss(server, "cancel");
		return 1;
	}

	/* The Start button. */
	if (server->pointer_x >= layout.start_x &&
	    server->pointer_x < layout.start_x + layout.start_width &&
	    layout.can_start)
		panel_start(server);

	/* Succeeded: the press was the panel's. */
	return 1;
}

/*
 * Takes the pointer's motion while the panel is open or an area's count shows:
 * nothing under it hears it, and the cursor tells what a press would do; a
 * window chosen from follows the pointer.  Returns 1 when taken.
 */
int
kwl_record_panel_motion(
	struct kwl_server *server)
{
	struct panel_layout layout;
	const struct kwl_object *under;
	uint32_t cursor;
	int covers;

	/* Only while the panel or a cover takes the pointer. */
	covers = kwl_record_panel_covers();
	if (!panel_view.open && !covers)
		return 0;

	/* An arrow, but over the area being chosen. */
	cursor = 0U;
	if (panel_view.open && panel_view.range == KWL_RECORD_AREA)
		cursor = panel_area_motion(server);

	/* The pointer's shape for what is under it. */
	kwl_cursor_frame(server, cursor);

	/* The frame goes to the window under the pointer. */
	if (panel_view.open && panel_view.range == KWL_RECORD_WINDOW) {
		panel_layout(server, &layout);
		under = panel_window_under(server, &layout);
		if (under != panel_view.hovered)
			server->dirty = 1;

		/* The window under the pointer is marked. */
		panel_view.hovered = under;
	}

	/* Succeeded: the motion was the panel's. */
	return 1;
}

/*
 * Takes a key.  While the panel is open every press is its own: Esc closes
 * it and Enter starts.  While the count shows, Esc gives the count up.
 * Returns 1 when the key was taken, its release too.
 */
int
kwl_record_panel_key(
	struct kwl_server *server,
	uint32_t key,
	uint32_t state)
{
	struct panel_layout layout;
	uint32_t bit;
	unsigned word;
	unsigned phase;

	/* Keys beyond the table are not the panel's. */
	if (key >= PANEL_KEYS)
		return 0;

	/* The key's bit in the table of those taken. */
	word = key / 32U;
	bit = 1U << (key % 32U);

	/* The release of a press it took; a key held before goes on. */
	if (state == 0U) {
		if ((panel_view.taken_keys[word] & bit) == 0U)
			return 0;

		/* Succeeded: the release is taken with its press. */
		panel_view.taken_keys[word] &= ~bit;
		return 1;
	}

	/* Closed: only the Esc that gives a count up. */
	if (!panel_view.open) {
		if (key != PANEL_KEY_ESC)
			return 0;

		/* Only a count is given up by it. */
		phase = kwl_record_phase();
		if (phase != KWL_RECORD_COUNTING)
			return 0;

		/* Its release is taken too. */
		panel_view.taken_keys[word] |= bit;
		kwl_record_cancel(server, "key");
		return 1;
	}

	/* Open: Esc closes it, Enter starts, the arrows move an area. */
	panel_view.taken_keys[word] |= bit;
	if (panel_view.range == KWL_RECORD_AREA)
		panel_area_key(server, key);

	/* Escape closes the panel. */
	if (key == PANEL_KEY_ESC) {
		kwl_record_panel_dismiss(server, "key");
		return 1;
	}

	/* Enter starts, as the button does. */
	if (key == PANEL_KEY_ENTER || key == PANEL_KEY_KP_ENTER) {
		panel_layout(server, &layout);
		if (layout.can_start)
			panel_start(server);
	}

	/* Succeeded: the key was the panel's. */
	return 1;
}

/*
 * Closes the panel when a dialog or the lock came over it, and draws it again
 * when what it shows changed.
 */
void
kwl_record_panel_tick(
	struct kwl_server *server)
{
	struct kl_backend_audio_state audio;
	int showing;
	int available;

	/* Nothing to check while it is closed. */
	if (!panel_view.open)
		return;

	/* A system dialog, the power dialog or the lock take the screen. */
	showing = kwl_power_dialog_showing(server);
	if (!showing)
		showing = kwl_system_dialog_showing();

	/* What would cover the panel or keep it from recording closes it. */
	if (showing ||
	    server->greeter ||
	    server->locked) {
		kwl_record_panel_dismiss(server, "dialog");
		return;
	}

	/* The answer about the encoder, or the sound service coming and going. */
	available = kwl_record_available(server);
	kwl_volume_audio_state(&audio);
	if (available != panel_view.shown_available || audio.reachable != panel_view.shown_reachable)
		server->dirty = 1;

	/* Kept to be compared at the next check. */
	panel_view.shown_available = available;
	panel_view.shown_reachable = audio.reachable;
}

/* Keeps the choice, closes the panel and begins the recording. */
static void
panel_start(
	struct kwl_server *server)
{
	struct panel_layout layout;
	struct kwl_record_choice choice;
	const char *range;

	/* A press on the area in hand ends where it is. */
	record_area_release(&panel_area);
	panel_layout(server, &layout);

	/* The range, the sound and the size are remembered; the microphone is not. */
	range = "0";
	if (layout.area)
		range = "1";

	/* A window, as the range to keep. */
	if (layout.window)
		range = "2";

	/* Keeps the choices for the next opening. */
	(void)kwl_settings_put(server, "recording.range", range);
	(void)kwl_settings_put(server, "recording.sound", panel_view.sound ? "1" : "0");
	(void)kwl_settings_put(server, "recording.full", panel_view.full ? "1" : "0");

	/* The choice as the recording takes it. */
	memset(&choice, 0, sizeof(choice));
	choice.range = KWL_RECORD_SCREEN;
	if (layout.area) {
		choice.range = KWL_RECORD_AREA;
		panel_area_rect(&choice.area);
	}

	/* A window: the one chosen. */
	if (layout.window) {
		choice.range = KWL_RECORD_WINDOW;
		choice.window = layout.chosen;
	}

	/* The sound and the size only as far as they can be had. */
	if (panel_view.sound && layout.reachable)
		choice.sound = 1U;

	/* The microphone likewise. */
	if (panel_view.microphone && layout.reachable)
		choice.microphone = 1U;

	/* The full size only where its row was offered. */
	if (panel_view.full && layout.full_shown)
		choice.full = 1U;

	/* Begins it, the panel closed first. */
	kwl_record_panel_dismiss(server, "start");
	(void)kwl_record_begin(server, &choice);
}

/* Lays the panel out: its size from what it says, its place at the bottom centre of the display with the bar. */
static void
panel_layout(
	struct kwl_server *server,
	struct panel_layout *layout)
{
	struct kl_backend_audio_state audio;
	struct kwl_compose *compose;
	VkExtent2D extent;
	char text[96];
	uint32_t longest;
	int32_t most;
	int32_t wanted;
	int32_t full;
	int available;
	int readback;
	int picture;

	/* Nothing of it until what follows says so. */
	memset(layout, 0, sizeof(*layout));
	(void)kwl_output_rect(server, KWL_PLANE_ANCHOR, &layout->output);
	compose = server->compose;

	/* Whether the sound can be recorded, and the display's own size offered. */
	kwl_volume_audio_state(&audio);
	layout->reachable = audio.reachable;
	longest = 0U;
	readback = 0;
	if (compose != NULL) {
		layout->pixels_width = compose->target_width;
		layout->pixels_height = compose->target_height;
		if (panel_view.range == KWL_RECORD_AREA)
			layout->area = 1U;

		/* A window is a range of its own. */
		if (panel_view.range == KWL_RECORD_WINDOW)
			layout->window = 1U;

		/* A display whose picture cannot be read back records nothing. */
		if (compose->readback != 0U)
			readback = 1;
	}

	/* The longer side of what would be recorded. */
	longest = layout->pixels_width;
	if (layout->pixels_height > longest)
		longest = layout->pixels_height;

	/* An area's own longer side decides for it, or the window's picture's. */
	if (layout->area) {
		longest = panel_area.width;
		if (panel_area.height > longest)
			longest = panel_area.height;
	}

	/* The chosen window, and whether its picture can be had. */
	picture = ENOENT;
	memset(&extent, 0, sizeof(extent));
	if (layout->window) {
		layout->chosen = kwl_record_window_shown();
		if (layout->chosen != NULL)
			picture = kwl_record_window_ready(server, layout->chosen, &extent);

		/* The longer side of the window's picture. */
		longest = extent.width;
		if (extent.height > longest)
			longest = extent.height;
	}

	/* Only a long side is offered in full size. */
	if (longest > RECORD_SHRUNK_SIDE)
		layout->full_shown = 1U;

	/* Why nothing can start; while the machine is asked, Start waits without a reason. */
	available = kwl_record_available(server);
	if (!readback) {
		layout->reason = kl_tr("This display cannot be captured.");
	} else if (available == 0) {
		layout->reason = kl_tr("Screen recording is not available on this device yet.");
	} else if (picture == ERANGE) {
		layout->reason = kl_tr("This window is too small to record.");
	} else if (picture == E2BIG) {
		layout->reason = kl_tr("This window is too large to record.");
	}

	/* Start needs a picture to read and a recorder. */
	if (readback && available == 1)
		layout->can_start = 1U;

	/* A window is to be chosen first, and large enough. */
	if (layout->window && picture != 0)
		layout->can_start = 0U;

	/* The buttons as wide as their words. */
	layout->cancel_width = glass_text_width(server, SIZE_BAR, kl_tr("Cancel")) + 32;
	if (layout->cancel_width < BUTTON_WIDTH)
		layout->cancel_width = BUTTON_WIDTH;

	/* The Start button, as wide as its word. */
	layout->start_width = glass_text_width(server, SIZE_BAR, kl_trc("record", "Start")) + 32;
	if (layout->start_width < BUTTON_WIDTH)
		layout->start_width = BUTTON_WIDTH;

	/* The width holds the longest line, within its bounds and the display. */
	layout->width = PANEL_WIDTH;
	wanted = 0;
	if (layout->reason != NULL)
		wanted = glass_text_width(server, SIZE_BAR, layout->reason) + 2 * PANEL_PADDING;

	/* The full size's row has its own text. */
	if (layout->full_shown) {
		panel_full_text(server, text, sizeof(text));
		full = glass_text_width(server, SIZE_BAR, text) + 36 + 3 * PANEL_PADDING;
		if (full > wanted)
			wanted = full;
	}

	/* Widened for what does not fit. */
	if (wanted > layout->width)
		layout->width = wanted;

	/* But never beyond the widest. */
	if (layout->width > PANEL_WIDTH_MOST)
		layout->width = PANEL_WIDTH_MOST;

	/* Nor past the display's sides. */
	most = (int32_t)layout->output.width - 2 * PANEL_MARGIN;
	if (layout->width > most)
		layout->width = most;

	/* The title, the range, the rows, the reason and the buttons. */
	layout->height = PANEL_TITLE + 3 * PANEL_ROW + PANEL_BUTTONS;
	if (layout->chosen != NULL)
		layout->height += PANEL_WINDOW_ROW;

	/* The full size's row. */
	if (layout->full_shown)
		layout->height += PANEL_ROW;

	/* The line that says why it cannot start. */
	if (layout->reason != NULL)
		layout->height += PANEL_REASON;

	/* At the bottom centre. */
	layout->x = layout->output.x + ((int32_t)layout->output.width - layout->width) / 2;
	layout->y = layout->output.y + (int32_t)layout->output.height - PANEL_BOTTOM - layout->height;
	if (layout->y < layout->output.y + PANEL_MARGIN)
		layout->y = layout->output.y + PANEL_MARGIN;

	/* The rows' places, from the top down. */
	layout->range_top = layout->y + PANEL_TITLE;
	layout->range_width = (layout->width - 2 * PANEL_PADDING - 2 * BUTTON_GAP) / 3;
	layout->screen_x = layout->x + PANEL_PADDING;
	layout->window_x = layout->screen_x + layout->range_width + BUTTON_GAP;
	layout->area_x = layout->window_x + layout->range_width + BUTTON_GAP;
	layout->window_top = layout->range_top + PANEL_ROW;
	layout->rows_top = layout->window_top;
	if (layout->chosen != NULL)
		layout->rows_top += PANEL_WINDOW_ROW;

	/* The buttons at the foot. */
	layout->buttons_top = layout->y + layout->height - PANEL_BUTTONS;
	layout->start_x = layout->x + layout->width - PANEL_PADDING - layout->start_width;
	layout->cancel_x = layout->start_x - BUTTON_GAP - layout->cancel_width;
}

/* Writes the row of the full size, with the pixels of the screen, the area or the window. */
static void
panel_full_text(
	struct kwl_server *server,
	char *text,
	size_t size)
{
	struct kwl_object *window;
	VkExtent2D extent;
	uint32_t pixels_width;
	uint32_t pixels_height;
	char width[16];
	char height[16];
	int error;

	/* The layout asks only when the display is drawn. */
	pixels_width = server->compose->target_width;
	pixels_height = server->compose->target_height;
	if (panel_view.range == KWL_RECORD_AREA) {
		pixels_width = panel_area.width;
		pixels_height = panel_area.height;
	}

	/* A window has its own picture's size. */
	window = kwl_record_window_shown();
	if (panel_view.range == KWL_RECORD_WINDOW && window != NULL) {
		error = kwl_record_window_ready(server, window, &extent);
		if (error == 0) {
			pixels_width = extent.width;
			pixels_height = extent.height;
		}
	}

	/* Succeeded: the text of the full size's row. */
	(void)snprintf(width, sizeof(width), "%u", pixels_width);
	(void)snprintf(height, sizeof(height), "%u", pixels_height);
	(void)kl_tr_format(text, size, kl_tr("Full resolution ({1} × {2})"), width, height, (const char *)NULL);
}

/* Tells which switched row a place is on. */
static enum panel_row
panel_row_at(
	const struct panel_layout *layout,
	int32_t x,
	int32_t y)
{
	int32_t index;

	/* Outside the panel's rows. */
	if (x < layout->x ||
	    x >= layout->x + layout->width ||
	    y < layout->rows_top)
		return PANEL_ROW_NONE;
	index = (y - layout->rows_top) / PANEL_ROW;
	if (index == 0)
		return PANEL_ROW_SOUND;

	/* The second row. */
	if (index == 1)
		return PANEL_ROW_MICROPHONE;

	/* The full size's row, only where it is offered. */
	if (index == 2 && layout->full_shown)
		return PANEL_ROW_FULL;

	/* Succeeded: between or past the rows. */
	return PANEL_ROW_NONE;
}

/* Tells whether the pointer is on a bar that shows. */
static int
panel_bar_at(
	struct kwl_server *server)
{
	struct kwl_plane_rect output;
	int fullscreen;
	int shown;

	/* A pointer on no display. */
	if (server->pointer_output >= KWL_PLANE_SLOTS)
		return 0;

	/* The display the pointer is on. */
	(void)kwl_output_rect(server, server->pointer_output, &output);

	/* The glass look's bar is hidden under a fullscreen window. */
	if (server->glass) {
		fullscreen = kwl_glass_fullscreen_input(server);
		if (fullscreen || server->pointer_y >= output.y + KWL_GLASS_BAR)
			return 0;

		/* Succeeded: on it. */
		return 1;
	}

	/* The plain look's. */
	shown = kwl_plain_bar_shown(server);
	if (!shown || server->pointer_y >= output.y + KWL_PLAIN_BAR_HEIGHT)
		return 0;

	/* Succeeded: on it. */
	return 1;
}

/* Draws the open panel: its glass, the title, the switched rows, the reason and the buttons. */
static void
panel_draw_open(
	struct kwl_server *server,
	struct kwl_list *command)
{
	static const float dark[4] = { 0.12f, 0.16f, 0.24f, 1.0f };
	static const float soft[4] = { 0.34f, 0.38f, 0.46f, 1.0f };
	static const float grey[4] = { 0.62f, 0.66f, 0.72f, 0.35f };
	static const float white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	struct panel_layout layout;
	struct glass_shape shape;
	const char *name;
	char text[96];
	float fill[4];
	float pale[4];
	float fade;
	unsigned kept;
	int32_t left;
	int32_t inner;
	int32_t top;
	int32_t button_top;

	/* The places of everything in it. */
	panel_layout(server, &layout);

	/* The shadow. */
	glass_shape_init(&shape, (float)layout.x, (float)layout.y + 6.0f, (float)layout.width, (float)layout.height);
	shape.quad[0] -= 40.0f;
	shape.quad[1] -= 40.0f;
	shape.quad[2] += 80.0f;
	shape.quad[3] += 80.0f;
	shape.mode = MODE_SHADOW;
	shape.radius = PANEL_RADIUS;
	shape.soft = 18.0f;
	shape.color[0] = 0.10f;
	shape.color[1] = 0.18f;
	shape.color[2] = 0.35f;
	shape.color[3] = 0.24f;
	glass_shape_draw(server, command, &shape);

	/* The glass, as white as the volume's popup. */
	glass_shape_init(&shape, (float)layout.x, (float)layout.y, (float)layout.width, (float)layout.height);
	shape.mode = MODE_GLASS;
	shape.radius = PANEL_RADIUS;
	shape.color[0] = 1.0f;
	shape.color[1] = 1.0f;
	shape.color[2] = 1.0f;
	shape.color[3] = 0.86f;
	shape.edge = 0.85f;
	glass_shape_draw(server, command, &shape);

	/* The title. */
	left = layout.x + PANEL_PADDING;
	inner = layout.width - 2 * PANEL_PADDING;
	glass_draw_text(server, command, SIZE_TITLE, left, layout.y + 28, kl_tr("Screen Recording"), inner, dark);

	/* The screen, a window or an area. */
	panel_draw_range(server, command, &layout);

	/* The window chosen, by its title. */
	if (layout.chosen != NULL) {
		name = layout.chosen->title;
		if (name[0] == '\0')
			name = kl_tr("Window");

		/* The chosen window's name. */
		glass_draw_text(server, command, SIZE_BAR, left, layout.window_top + 19, name, inner, soft);
	}

	/* The rows; the sound's are pale without the sound service. */
	fade = 1.0f;
	if (!layout.reachable)
		fade = 0.35f;

	/* The three rows, the sound's faded without sound. */
	top = layout.rows_top;
	panel_draw_row(server, command, &layout, top, kl_tr("System sound"), panel_view.sound, fade);
	top += PANEL_ROW;
	panel_draw_row(server, command, &layout, top, kl_tr("Microphone"), panel_view.microphone, fade);
	top += PANEL_ROW;
	if (layout.full_shown) {
		panel_full_text(server, text, sizeof(text));
		panel_draw_row(server, command, &layout, top, text, panel_view.full, 1.0f);
		top += PANEL_ROW;
	}

	/* Why nothing can start. */
	if (layout.reason != NULL)
		glass_draw_text(server, command, SIZE_BAR, left, top + 18, layout.reason, inner, soft);

	/* Cancel in grey, Start in the accent, pale while nothing can start. */
	button_top = layout.buttons_top + (PANEL_BUTTONS - BUTTON_HEIGHT) / 2;
	glass_draw_solid(server, command, (float)layout.cancel_x, (float)button_top, (float)layout.cancel_width, (float)BUTTON_HEIGHT, BUTTON_RADIUS, grey);
	glass_draw_text_centred(server, command, SIZE_BAR, layout.cancel_x + layout.cancel_width / 2, button_top + 23, kl_tr("Cancel"), layout.cancel_width, dark);
	fade = 1.0f;
	if (!layout.can_start)
		fade = 0.35f;

	/* The Start button, faded when it cannot start. */
	kwl_accent_colour(server, server->dark, KWL_ACCENT_FILL, fade, fill);
	memcpy(pale, white, sizeof(pale));
	pale[3] = fade;
	kept = kwl_accent_as_is(server);
	glass_draw_solid(server, command, (float)layout.start_x, (float)button_top, (float)layout.start_width, (float)BUTTON_HEIGHT, BUTTON_RADIUS, fill);
	glass_draw_text_centred(server, command, SIZE_BAR, layout.start_x + layout.start_width / 2, button_top + 23, kl_trc("record", "Start"), layout.start_width, pale);
	kwl_accent_done(server, kept);
}

/* Draws one switched row: its name at the left and its switch at the right. */
static void
panel_draw_row(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct panel_layout *layout,
	int32_t top,
	const char *name,
	unsigned on,
	float fade)
{
	static const float dark[4] = { 0.12f, 0.16f, 0.24f, 1.0f };
	float colour[4];

	/* The dark of the text, faded as the row is. */
	memcpy(colour, dark, sizeof(colour));
	colour[3] = fade;
	glass_draw_text(server, command, SIZE_BAR, layout->x + PANEL_PADDING, top + PANEL_ROW / 2 + 5, name,
	    layout->width - 3 * PANEL_PADDING - 36, colour);
	panel_draw_switch(server, command, layout->x + layout->width - PANEL_PADDING, top + PANEL_ROW / 2, on, fade);
}

/* Draws a switch, its right side at right and its middle at middle, as the volume popup's mute. */
static void
panel_draw_switch(
	struct kwl_server *server,
	struct kwl_list *command,
	int32_t right,
	int32_t middle,
	unsigned on,
	float fade)
{
	float pill[4] = { 0.62f, 0.66f, 0.72f, 1.0f };
	float white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	unsigned kept;
	int32_t x;

	/* The pill: the accent the user chose when on, drawn as it is with its knob. */
	kept = server->keep_colours;
	if (on) {
		kwl_accent_colour(server, server->dark, KWL_ACCENT_FILL, 1.0f, pill);
		kept = kwl_accent_as_is(server);
	}

	/* Faded when it cannot be used, and drawn. */
	pill[3] *= fade;
	white[3] *= fade;
	x = right - 36;
	glass_draw_solid(server, command, (float)x, (float)(middle - 10), 36.0f, 20.0f, 10.0f, pill);

	/* The knob, right when on. */
	if (on) {
		glass_draw_solid(server, command, (float)(x + 18), (float)(middle - 8), 16.0f, 16.0f, 8.0f, white);
	} else {
		glass_draw_solid(server, command, (float)(x + 2), (float)(middle - 8), 16.0f, 16.0f, 8.0f, white);
	}

	/* Succeeded: the row is drawn. */
	kwl_accent_done(server, kept);
}

/* Draws the count: a dark circle around a point with the number in white. */
static void
panel_draw_count(
	struct kwl_server *server,
	struct kwl_list *command,
	unsigned count,
	int32_t centre,
	int32_t middle)
{
	static const float black[4] = { 0.0f, 0.0f, 0.0f, 0.60f };
	static const float white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	char digit[4];
	unsigned kept;

	/* The number in the circle. */
	(void)snprintf(digit, sizeof(digit), "%u", count);

	/* The same black and white in either appearance. */
	kept = kwl_accent_as_is(server);
	glass_draw_solid(server, command, (float)(centre - COUNT_SIDE / 2), (float)(middle - COUNT_SIDE / 2), (float)COUNT_SIDE, (float)COUNT_SIDE, (float)(COUNT_SIDE / 2), black);
	glass_draw_text_centred(server, command, SIZE_CLOCK, centre, middle + 22, digit, COUNT_SIDE, white);
	kwl_accent_done(server, kept);
}

/* Draws the three buttons of the range, the chosen one in the accent. */
static void
panel_draw_range(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct panel_layout *layout)
{
	static const float dark[4] = { 0.12f, 0.16f, 0.24f, 1.0f };
	static const float grey[4] = { 0.62f, 0.66f, 0.72f, 0.35f };
	static const float white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	const char *names[3];
	int32_t places[3];
	float fill[4];
	unsigned kept;
	unsigned chosen;
	unsigned index;
	int32_t top;

	/* The three ranges' names. */
	names[0] = kl_trc("record", "Screen");
	names[1] = kl_trc("record", "Window");
	names[2] = kl_trc("record", "Area");
	places[0] = layout->screen_x;
	places[1] = layout->window_x;
	places[2] = layout->area_x;
	top = layout->range_top + (PANEL_ROW - BUTTON_HEIGHT) / 2;
	chosen = 0U;
	if (panel_view.range == KWL_RECORD_WINDOW)
		chosen = 1U;

	/* An area is the third. */
	if (panel_view.range == KWL_RECORD_AREA)
		chosen = 2U;

	/* Each button: the chosen one as the accent is, the others in grey. */
	for (index = 0U; index < 3U; index++) {
		if (index != chosen) {
			glass_draw_solid(server, command, (float)places[index], (float)top, (float)layout->range_width, (float)BUTTON_HEIGHT, BUTTON_RADIUS, grey);
			glass_draw_text_centred(server, command, SIZE_BAR, places[index] + layout->range_width / 2, top + 23, names[index], layout->range_width, dark);
			continue;
		}

		/* The chosen one stands out in the accent. */
		kwl_accent_colour(server, server->dark, KWL_ACCENT_FILL, 1.0f, fill);
		kept = kwl_accent_as_is(server);
		glass_draw_solid(server, command, (float)places[index], (float)top, (float)layout->range_width, (float)BUTTON_HEIGHT, BUTTON_RADIUS, fill);
		glass_draw_text_centred(server, command, SIZE_BAR, places[index] + layout->range_width / 2, top + 23, names[index], layout->range_width, white);
		kwl_accent_done(server, kept);
	}
}

/*
 * Gives an area's sides (left, top, right, bottom) on the screen, with the
 * display that has the bar.  Returns 0 without a drawn display.
 */
static int
panel_area_place(
	struct kwl_server *server,
	const VkRect2D *area,
	struct kwl_plane_rect *output,
	float *edges)
{
	struct kwl_compose *compose;
	float across;
	float down;

	/* A display without a compose pass has no picture to cover. */
	compose = server->compose;
	if (compose == NULL ||
	    compose->target_width == 0U ||
	    compose->target_height == 0U)
		return 0;
	(void)kwl_output_rect(server, KWL_PLANE_ANCHOR, output);

	/* Units of the screen for one pixel of the picture. */
	across = (float)output->width / (float)compose->target_width;
	down = (float)output->height / (float)compose->target_height;
	edges[0] = (float)output->x + (float)area->offset.x * across;
	edges[1] = (float)output->y + (float)area->offset.y * down;
	edges[2] = (float)output->x + (float)(area->offset.x + (int32_t)area->extent.width) * across;
	edges[3] = (float)output->y + (float)(area->offset.y + (int32_t)area->extent.height) * down;

	/* Succeeded: the sides. */
	return 1;
}

/* Gives the area being chosen as a rectangle of pixels. */
static void
panel_area_rect(
	VkRect2D *area)
{
	area->offset.x = panel_area.x;
	area->offset.y = panel_area.y;
	area->extent.width = panel_area.width;
	area->extent.height = panel_area.height;
}

/* Darkens the display around an area and draws a white frame just outside it. */
static void
panel_draw_cover(
	struct kwl_server *server,
	struct kwl_list *command,
	const VkRect2D *area)
{
	static const float cover[4] = { 0.0f, 0.0f, 0.0f, AREA_COVER };
	static const float white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	struct kwl_plane_rect output;
	float edges[4];
	float left;
	float top;
	float right;
	float bottom;
	unsigned kept;
	int placed;

	/* Nothing to cover when the area is not on a display. */
	placed = panel_area_place(server, area, &output, edges);
	if (!placed)
		return;

	/* The display's own rectangle. */
	left = (float)output.x;
	top = (float)output.y;
	right = left + (float)output.width;
	bottom = top + (float)output.height;

	/* The four parts around the rectangle, where it leaves any. */
	kept = kwl_accent_as_is(server);
	if (edges[1] > top)
		glass_draw_solid(server, command, left, top, right - left, edges[1] - top, 0.0f, cover);

	/* Below the area. */
	if (bottom > edges[3])
		glass_draw_solid(server, command, left, edges[3], right - left, bottom - edges[3], 0.0f, cover);

	/* Left of it. */
	if (edges[0] > left)
		glass_draw_solid(server, command, left, edges[1], edges[0] - left, edges[3] - edges[1], 0.0f, cover);

	/* Right of it. */
	if (right > edges[2])
		glass_draw_solid(server, command, edges[2], edges[1], right - edges[2], edges[3] - edges[1], 0.0f, cover);

	/* The white frame. */
	glass_draw_solid(server, command, edges[0] - AREA_OUTLINE, edges[1] - AREA_OUTLINE, edges[2] - edges[0] + 2.0f * AREA_OUTLINE, AREA_OUTLINE, 0.0f, white);
	glass_draw_solid(server, command, edges[0] - AREA_OUTLINE, edges[3], edges[2] - edges[0] + 2.0f * AREA_OUTLINE, AREA_OUTLINE, 0.0f, white);
	glass_draw_solid(server, command, edges[0] - AREA_OUTLINE, edges[1], AREA_OUTLINE, edges[3] - edges[1], 0.0f, white);
	glass_draw_solid(server, command, edges[2], edges[1], AREA_OUTLINE, edges[3] - edges[1], 0.0f, white);
	kwl_accent_done(server, kept);
}

/* Draws the eight marks: at the corners and the middles of the sides. */
static void
panel_draw_marks(
	struct kwl_server *server,
	struct kwl_list *command,
	const VkRect2D *area)
{
	static const float white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	struct kwl_plane_rect output;
	float edges[4];
	float across[3];
	float down[3];
	unsigned column;
	unsigned row;
	unsigned kept;
	int placed;

	/* No marks when the area is not on a display. */
	placed = panel_area_place(server, area, &output, edges);
	if (!placed)
		return;

	/* The corners and the middles of the sides. */
	across[0] = edges[0];
	across[1] = (edges[0] + edges[2]) / 2.0f;
	across[2] = edges[2];
	down[0] = edges[1];
	down[1] = (edges[1] + edges[3]) / 2.0f;
	down[2] = edges[3];

	/* Every place of the grid but the middle. */
	kept = kwl_accent_as_is(server);
	for (row = 0U; row < 3U; row++) {
		for (column = 0U; column < 3U; column++) {
			if (row == 1U && column == 1U)
				continue;

			/* Each mark but the middle one. */
			glass_draw_solid(server, command, across[column] - AREA_MARK / 2.0f, down[row] - AREA_MARK / 2.0f, AREA_MARK, AREA_MARK, 2.0f, white);
		}
	}

	/* Succeeded: the marks are drawn. */
	kwl_accent_done(server, kept);
}

/* Draws the size the recording of an area will have, under it, or inside it where there is no room. */
static void
panel_draw_size(
	struct kwl_server *server,
	struct kwl_list *command,
	const VkRect2D *area)
{
	static const float dark[4] = { 0.0f, 0.0f, 0.0f, 0.70f };
	static const float white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	struct panel_layout layout;
	struct kwl_plane_rect output;
	struct record_size size;
	uint32_t longest;
	char text[48];
	float edges[4];
	float width;
	float x;
	float y;
	unsigned kept;
	int placed;

	/* No size when the area is not on a display. */
	placed = panel_area_place(server, area, &output, edges);
	if (!placed)
		return;

	/* The size sent: shrunk unless the full size is asked. */
	panel_layout(server, &layout);
	longest = RECORD_SHRUNK_SIDE;
	if (panel_view.full && layout.full_shown)
		longest = 0U;

	/* The size the recording would have. */
	record_fit(area->extent.width, area->extent.height, longest, &size);
	(void)snprintf(text, sizeof(text), "%u × %u", size.width, size.height);
	width = (float)glass_text_width(server, SIZE_BAR, text) + 20.0f;

	/* Centred under the rectangle, kept on the display; inside its bottom when there is no room. */
	x = (edges[0] + edges[2] - width) / 2.0f;
	if (x + width > (float)output.x + (float)output.width)
		x = (float)output.x + (float)output.width - width;

	/* Nor past the display's left. */
	if (x < (float)output.x)
		x = (float)output.x;

	/* Below the area, or above it at the display's foot. */
	y = edges[3] + AREA_LABEL_GAP;
	if (y + AREA_LABEL_HEIGHT > (float)output.y + (float)output.height)
		y = edges[3] - AREA_LABEL_GAP - AREA_LABEL_HEIGHT;

	/* The label. */
	kept = kwl_accent_as_is(server);
	glass_draw_solid(server, command, x, y, width, AREA_LABEL_HEIGHT, AREA_LABEL_HEIGHT / 2.0f, dark);
	glass_draw_text_centred(server, command, SIZE_BAR, (int32_t)(x + width / 2.0f), (int32_t)y + 18, text, (int32_t)width, white);
	kwl_accent_done(server, kept);
}

/*
 * Draws the red frame around a recorded area, a gap outside it so that a
 * shrunk picture never mixes it in; not on a side at the display's edge.
 */
static void
panel_draw_frame(
	struct kwl_server *server,
	struct kwl_list *command,
	const VkRect2D *area)
{
	static const float red[4] = { 0.90f, 0.16f, 0.14f, 1.0f };
	struct kwl_plane_rect output;
	float edges[4];
	float gap_across;
	float gap_down;
	float wide_across;
	float wide_down;
	float left;
	float top;
	float right;
	float bottom;
	uint32_t usable_width;
	uint32_t usable_height;
	unsigned kept;
	int placed;

	/* No edges when the area is not on a display. */
	placed = panel_area_place(server, area, &output, edges);
	if (!placed)
		return;

	/* The gap and the frame's width, in units of the screen. */
	gap_across = (float)AREA_FRAME_GAP * (float)output.width / (float)server->compose->target_width;
	gap_down = (float)AREA_FRAME_GAP * (float)output.height / (float)server->compose->target_height;
	wide_across = (float)AREA_FRAME_WIDTH * (float)output.width / (float)server->compose->target_width;
	wide_down = (float)AREA_FRAME_WIDTH * (float)output.height / (float)server->compose->target_height;

	/* The frame's outer sides. */
	left = edges[0] - gap_across - wide_across;
	top = edges[1] - gap_down - wide_down;
	right = edges[2] + gap_across + wide_across;
	bottom = edges[3] + gap_down + wide_down;

	/* Each side the area does not have at the display's edge. */
	usable_width = server->compose->target_width & ~1U;
	usable_height = server->compose->target_height & ~1U;
	kept = kwl_accent_as_is(server);
	if (area->offset.y > 0)
		glass_draw_solid(server, command, left, top, right - left, wide_down, 0.0f, red);

	/* The foot's edge, where it cuts. */
	if ((uint32_t)area->offset.y + area->extent.height < usable_height)
		glass_draw_solid(server, command, left, bottom - wide_down, right - left, wide_down, 0.0f, red);

	/* The left edge. */
	if (area->offset.x > 0)
		glass_draw_solid(server, command, left, top, wide_across, bottom - top, 0.0f, red);

	/* The right edge. */
	if ((uint32_t)area->offset.x + area->extent.width < usable_width)
		glass_draw_solid(server, command, right - wide_across, top, wide_across, bottom - top, 0.0f, red);

	/* Succeeded: the cut edges are marked. */
	kwl_accent_done(server, kept);
}

/* Starts a press on the area being chosen. */
static void
panel_area_press(
	struct kwl_server *server,
	const struct panel_layout *layout)
{
	int32_t x;
	int32_t y;
	int32_t reach;

	/* The pointer and the reach of a mark, in pixels of the picture. */
	x = record_area_pixels(server->pointer_x - layout->output.x, layout->output.width, layout->pixels_width);
	y = record_area_pixels(server->pointer_y - layout->output.y, layout->output.height, layout->pixels_height);
	reach = record_area_pixels(AREA_REACH, layout->output.width, layout->pixels_width);
	record_area_press(&panel_area, x, y, reach);
	server->dirty = 1;
}

/* Follows the pointer over the area being chosen; gives the cursor it shows. */
static uint32_t
panel_area_motion(
	struct kwl_server *server)
{
	struct panel_layout layout;
	enum record_area_part part;
	uint32_t cursor;
	int32_t x;
	int32_t y;
	int32_t reach;

	/* Only an area has a cursor of its own. */
	panel_layout(server, &layout);
	if (!layout.area)
		return 0U;

	/* The pointer in the picture's pixels. */
	x = record_area_pixels(server->pointer_x - layout.output.x, layout.output.width, layout.pixels_width);
	y = record_area_pixels(server->pointer_y - layout.output.y, layout.output.height, layout.pixels_height);

	/* A press in hand follows the pointer. */
	if (panel_area.holding != 0U) {
		record_area_move(&panel_area, x, y);
		server->dirty = 1;
		cursor = panel_area_cursor(panel_area.grabbed);
		return cursor;
	}

	/* Over the panel, an arrow. */
	if (server->pointer_x >= layout.x &&
	    server->pointer_x < layout.x + layout.width &&
	    server->pointer_y >= layout.y &&
	    server->pointer_y < layout.y + layout.height)
		return 0U;
	reach = record_area_pixels(AREA_REACH, layout.output.width, layout.pixels_width);
	part = record_area_at(&panel_area, x, y, reach);

	/* Succeeded: what a press there would do. */
	cursor = panel_area_cursor(part);
	return cursor;
}

/* Gives the cursor of a part of the area: a mark's resizing, the move inside, the cross outside. */
static uint32_t
panel_area_cursor(
	enum record_area_part part)
{
	switch (part) {
	case RECORD_AREA_N:
		return KWL_EDGE_TOP;
	case RECORD_AREA_NE:
		return KWL_EDGE_TOP | KWL_EDGE_RIGHT;
	case RECORD_AREA_E:
		return KWL_EDGE_RIGHT;
	case RECORD_AREA_SE:
		return KWL_EDGE_BOTTOM | KWL_EDGE_RIGHT;
	case RECORD_AREA_S:
		return KWL_EDGE_BOTTOM;
	case RECORD_AREA_SW:
		return KWL_EDGE_BOTTOM | KWL_EDGE_LEFT;
	case RECORD_AREA_W:
		return KWL_EDGE_LEFT;
	case RECORD_AREA_NW:
		return KWL_EDGE_TOP | KWL_EDGE_LEFT;
	case RECORD_AREA_INSIDE:
		return KWL_CURSOR_OWN_MOVE;
	default:
		break;
	}

	/* Succeeded: outside. */
	return KWL_CURSOR_OWN_CROSS;
}

/* Moves the area with an arrow, further with Shift; other keys leave it. */
static void
panel_area_key(
	struct kwl_server *server,
	uint32_t key)
{
	int32_t step;
	int32_t dx;
	int32_t dy;

	/* Moved a step, or finer with Shift. */
	step = AREA_STEP;
	if ((server->modifiers & PANEL_MODIFIER_SHIFT) != 0U)
		step = AREA_STEP_FAR;

	/* The arrow's direction. */
	dx = 0;
	dy = 0;
	switch (key) {
	case PANEL_KEY_UP:
		dy = -step;
		break;
	case PANEL_KEY_DOWN:
		dy = step;
		break;
	case PANEL_KEY_LEFT:
		dx = -step;
		break;
	case PANEL_KEY_RIGHT:
		dx = step;
		break;
	default:
		return;
	}

	/* Succeeded: the area is moved. */
	record_area_nudge(&panel_area, dx, dy);
	server->dirty = 1;
}

/* Switches between the screen, a window and an area with a press on their row. */
static void
panel_range_press(
	struct kwl_server *server,
	const struct panel_layout *layout)
{
	int32_t top;

	/* Only on a button. */
	top = layout->range_top + (PANEL_ROW - BUTTON_HEIGHT) / 2;
	if (server->pointer_y < top || server->pointer_y >= top + BUTTON_HEIGHT)
		return;

	/* The screen. */
	if (server->pointer_x >= layout->screen_x && server->pointer_x < layout->screen_x + layout->range_width) {
		panel_view.range = KWL_RECORD_SCREEN;
		kwl_record_window_keep(NULL);
		server->dirty = 1;
		return;
	}

	/* A window, chosen anew. */
	if (server->pointer_x >= layout->window_x && server->pointer_x < layout->window_x + layout->range_width) {
		if (panel_view.range == KWL_RECORD_WINDOW)
			return;

		/* The window's range, none yet under the pointer. */
		panel_view.range = KWL_RECORD_WINDOW;
		panel_view.hovered = NULL;
		panel_window_begin(server);
		server->dirty = 1;
		return;
	}

	/* An area, where it was before or the middle of the display. */
	if (server->pointer_x < layout->area_x || server->pointer_x >= layout->area_x + layout->range_width)
		return;

	/* A display without a compose pass has no area. */
	if (server->compose == NULL)
		return;

	/* The area's range, the chosen window let go. */
	panel_view.range = KWL_RECORD_AREA;
	kwl_record_window_keep(NULL);
	record_area_begin(&panel_area, server->compose->target_width, server->compose->target_height);
	server->dirty = 1;
}

/* Puts away what stands in the windows' places, so that one can be chosen: App Home and Wiseview. */
static void
panel_window_begin(
	struct kwl_server *server)
{
	kwl_home_dismiss(server, "record");
	kwl_glass_close_wiseview(server);
}

/* Gives the window a press at the pointer would choose: none over the panel or the bar. */
static struct kwl_object *
panel_window_under(
	struct kwl_server *server,
	const struct panel_layout *layout)
{
	struct kwl_object *window;
	int bar;

	/* The panel's own, and the bar's. */
	if (server->pointer_x >= layout->x &&
	    server->pointer_x < layout->x + layout->width &&
	    server->pointer_y >= layout->y &&
	    server->pointer_y < layout->y + layout->height)
		return NULL;
	bar = 0;
	if (server->pointer_output == KWL_PLANE_ANCHOR)
		bar = panel_bar_at(server);

	/* The bar's presses are not a window's. */
	if (bar)
		return NULL;

	/* Succeeded: the window there, or NULL. */
	window = kwl_record_window_at(server, server->pointer_x, server->pointer_y);
	return window;
}

/*
 * Dims the display being drawn around the window chosen, or else the one under
 * the pointer, and frames it in the accent; the whole display without one.
 */
static void
panel_draw_window_cover(
	struct kwl_server *server,
	struct kwl_list *command)
{
	static const float cover[4] = { 0.0f, 0.0f, 0.0f, WINDOW_COVER };
	struct panel_layout layout;
	struct kwl_plane_rect output;
	struct kwl_object *window;
	VkRect2D rect;
	float fill[4];
	float left;
	float top;
	float right;
	float bottom;
	float inner_left;
	float inner_top;
	float inner_right;
	float inner_bottom;
	unsigned kept;
	int error;

	/* The display, and the window on it. */
	(void)kwl_output_rect(server, server->view_output, &output);
	left = (float)output.x;
	top = (float)output.y;
	right = left + (float)output.width;
	bottom = top + (float)output.height;
	window = kwl_record_window_shown();
	if (window == NULL) {
		panel_layout(server, &layout);
		window = panel_window_under(server, &layout);
	}

	/* Whether the window's picture can be had. */
	error = ENOENT;
	if (window != NULL)
		error = kwl_record_window_rect(server, window, &rect);

	/* Without one, all of the display is dim. */
	kept = kwl_accent_as_is(server);
	if (error != 0) {
		glass_draw_solid(server, command, left, top, right - left, bottom - top, 0.0f, cover);
		kwl_accent_done(server, kept);
		return;
	}

	/* The window's sides, kept to the display. */
	inner_left = (float)rect.offset.x;
	inner_top = (float)rect.offset.y;
	inner_right = inner_left + (float)rect.extent.width;
	inner_bottom = inner_top + (float)rect.extent.height;
	if (inner_left < left)
		inner_left = left;

	/* The hole kept within the display, top first. */
	if (inner_top < top)
		inner_top = top;

	/* On the right. */
	if (inner_right > right)
		inner_right = right;

	/* At the foot. */
	if (inner_bottom > bottom)
		inner_bottom = bottom;

	/* Never narrower than nothing. */
	if (inner_right < inner_left)
		inner_right = inner_left;

	/* Nor lower than nothing. */
	if (inner_bottom < inner_top)
		inner_bottom = inner_top;

	/* The four parts around it, where it leaves any. */
	if (inner_top > top)
		glass_draw_solid(server, command, left, top, right - left, inner_top - top, 0.0f, cover);

	/* Below the hole. */
	if (bottom > inner_bottom)
		glass_draw_solid(server, command, left, inner_bottom, right - left, bottom - inner_bottom, 0.0f, cover);

	/* Left of it. */
	if (inner_left > left)
		glass_draw_solid(server, command, left, inner_top, inner_left - left, inner_bottom - inner_top, 0.0f, cover);

	/* Right of it. */
	if (right > inner_right)
		glass_draw_solid(server, command, inner_right, inner_top, right - inner_right, inner_bottom - inner_top, 0.0f, cover);

	/* Succeeded: the rest is covered. */
	kwl_accent_done(server, kept);

	/* The frame just outside the window, in the accent. */
	inner_left = (float)rect.offset.x;
	inner_top = (float)rect.offset.y;
	inner_right = inner_left + (float)rect.extent.width;
	inner_bottom = inner_top + (float)rect.extent.height;
	kwl_accent_colour(server, server->dark, KWL_ACCENT_FILL, 1.0f, fill);
	kept = kwl_accent_as_is(server);
	glass_draw_solid(server, command, inner_left - WINDOW_OUTLINE, inner_top - WINDOW_OUTLINE, inner_right - inner_left + 2.0f * WINDOW_OUTLINE, WINDOW_OUTLINE, 0.0f, fill);
	glass_draw_solid(server, command, inner_left - WINDOW_OUTLINE, inner_bottom, inner_right - inner_left + 2.0f * WINDOW_OUTLINE, WINDOW_OUTLINE, 0.0f, fill);
	glass_draw_solid(server, command, inner_left - WINDOW_OUTLINE, inner_top, WINDOW_OUTLINE, inner_bottom - inner_top, 0.0f, fill);
	glass_draw_solid(server, command, inner_right, inner_top, WINDOW_OUTLINE, inner_bottom - inner_top, 0.0f, fill);
	kwl_accent_done(server, kept);
}

/* Gives where the count shows: the middle of the window recorded, or of the display with the bar. */
static void
panel_count_place(
	struct kwl_server *server,
	int32_t *centre,
	int32_t *middle)
{
	struct kwl_plane_rect output;
	struct kwl_object *window;
	VkRect2D rect;
	int error;

	/* The display's. */
	(void)kwl_output_rect(server, KWL_PLANE_ANCHOR, &output);
	*centre = output.x + (int32_t)output.width / 2;
	*middle = output.y + (int32_t)output.height / 2;

	/* The window's, while there is one with an image. */
	window = kwl_record_window_shown();
	if (window == NULL)
		return;

	/* Nothing where the window is not to be measured. */
	error = kwl_record_window_rect(server, window, &rect);
	if (error != 0)
		return;

	/* Succeeded: the window's middle. */
	*centre = rect.offset.x + (int32_t)rect.extent.width / 2;
	*middle = rect.offset.y + (int32_t)rect.extent.height / 2;
}
