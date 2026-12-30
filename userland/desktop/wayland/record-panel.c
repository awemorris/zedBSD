/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The screen recording's panel and count.  Shift+Super+R or the status
 * panel opens a small panel at the bottom centre of the display that has the
 * bar: the system's sound, the microphone (off every time), the display's own
 * size on a large one, and Cancel and Start.  Start keeps the choice and
 * begins the recording (record.c), and a count of three shows at the centre
 * until the first picture is taken; Esc or the key again gives it up.
 *
 * The panel shows over fullscreen windows too.  It is closed by Cancel, Esc,
 * a press outside it, another popup, a change of the display, the lock screen
 * or a system dialog.  While it is open it takes every key pressed and every
 * button; while the count shows only Esc is its own.
 */

#include "record.h"
#include "compose.h"
#include "glass.h"

#include <keiland/keiland.h>

#include "userland/desktop/wayland/backend/keiland-backend.h"

#include <stdio.h>
#include <string.h>

/* The panel's size and its place above the bottom edge. */
#define PANEL_WIDTH		380
#define PANEL_WIDTH_MOST	480
#define PANEL_RADIUS		12.0f
#define PANEL_PADDING		16
#define PANEL_TITLE		44
#define PANEL_ROW		44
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

/* The keys of the panel (evdev). */
#define PANEL_KEY_ESC		1U
#define PANEL_KEY_ENTER		28U
#define PANEL_KEY_KP_ENTER	96U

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
 * shown_reachable are what was last drawn.
 */
struct record_panel {
	unsigned open;
	unsigned sound;
	unsigned microphone;
	unsigned full;
	int shown_available;
	unsigned shown_reachable;
	uint32_t taken_keys[PANEL_KEYS / 32U];
	uint32_t taken_buttons;
};

/* Where the panel's parts are, as they are now. */
struct panel_layout {
	struct kwl_plane_rect output;
	int32_t x;
	int32_t y;
	int32_t width;
	int32_t height;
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

static struct record_panel panel_view;

static void panel_layout(struct kwl_server *server, struct panel_layout *layout);
static void panel_full_text(struct kwl_server *server, char *text, size_t size);
static void panel_start(struct kwl_server *server);
static enum panel_row panel_row_at(const struct panel_layout *layout, int32_t x, int32_t y);
static int panel_bar_at(struct kwl_server *server);
static void panel_draw_open(struct kwl_server *server, struct kwl_list *command);
static void panel_draw_count(struct kwl_server *server, struct kwl_list *command, unsigned count);
static void panel_draw_row(struct kwl_server *server, struct kwl_list *command, const struct panel_layout *layout, int32_t top, const char *name, unsigned on, float fade);
static void panel_draw_switch(struct kwl_server *server, struct kwl_list *command, int32_t right, int32_t middle, unsigned on, float fade);

/* Opens the panel, with the choice of the last time and the microphone off. */
void
kwl_record_panel_open(
	struct kwl_server *server,
	const char *via)
{
	int number;
	int error;

	/* Only when nothing is recorded, and never on the login or lock screen. */
	if (panel_view.open || server->greeter || server->locked)
		return;
	if (kwl_record_phase() != KWL_RECORD_IDLE)
		return;

	/* Only one bar popup at a time. */
	kwl_bar_popups_dismiss(server, KWL_BAR_POPUP_RECORD, "other");

	/* The sound and the size as last started with; the microphone is chosen each time. */
	panel_view.open = 1U;
	panel_view.sound = 1U;
	panel_view.microphone = 0U;
	panel_view.full = 0U;
	error = kwl_settings_number(server, "recording.sound", &number);
	if (error == 0)
		panel_view.sound = number != 0;
	error = kwl_settings_number(server, "recording.full", &number);
	if (error == 0)
		panel_view.full = number != 0;

	/* Whether this machine can encode is asked while the panel shows. */
	kwl_record_probe(server);
	server->dirty = 1;
	printf("KWL RECORD panel open via=%s\n", via);
}

/* Closes the panel; nothing is kept of a choice not started with. */
void
kwl_record_panel_dismiss(
	struct kwl_server *server,
	const char *via)
{
	if (!panel_view.open)
		return;
	panel_view.open = 0U;
	server->dirty = 1;
	printf("KWL RECORD panel closed via=%s\n", via);
}

/* Tells whether the panel is open. */
int
kwl_record_panel_is_open(void)
{
	return panel_view.open != 0U;
}

/* Gives the output the panel is on, or KWL_PLANE_SLOTS when it is closed. */
unsigned
kwl_record_panel_open_output(void)
{
	if (!panel_view.open)
		return KWL_PLANE_SLOTS;
	return KWL_PLANE_ANCHOR;
}

/* Tells whether the panel or the count is on the screen, so that the frames are to be composed. */
int
kwl_record_panel_showing(void)
{
	return panel_view.open || kwl_record_count() != 0U;
}

/* Gives the place on the desktop the panel or the count covers.  Returns 0 when neither shows. */
int
kwl_record_panel_box(
	struct kwl_server *server,
	struct kwl_overlay_box *box)
{
	struct panel_layout layout;
	struct kwl_plane_rect output;
	unsigned count;

	memset(box, 0, sizeof(*box));

	/* The panel and its shadow. */
	if (panel_view.open) {
		panel_layout(server, &layout);
		kwl_overlay_box_add_shadowed(box, layout.x, layout.y, (uint32_t)layout.width, (uint32_t)layout.height, 6, 40);
		return 1;
	}

	/* The count's circle. */
	count = kwl_record_count();
	if (count == 0U)
		return 0;
	(void)kwl_output_rect(server, KWL_PLANE_ANCHOR, &output);
	kwl_overlay_box_add_shadowed(box, output.x + (int32_t)output.width / 2 - COUNT_SIDE / 2,
	    output.y + (int32_t)output.height / 2 - COUNT_SIDE / 2, COUNT_SIDE, COUNT_SIDE, 0, 0);

	/* Succeeded: the count's place. */
	return 1;
}

/* Draws the panel or the count on the display that has the bar. */
void
kwl_record_panel_draw(
	struct kwl_server *server,
	struct kwl_list *command)
{
	unsigned count;

	/* Only on that display, and not on the login or lock screen. */
	if (server->view_output != KWL_PLANE_ANCHOR || server->greeter || server->locked)
		return;
	count = kwl_record_count();
	if (!panel_view.open && count == 0U)
		return;

	/* Over the windows and the popups, in the colours the appearance maps. */
	server->layer_on = 0U;
	server->cover_count = 0U;
	server->draw_section = KWL_SECTION_OTHER;
	server->keep_colours = 0U;

	if (panel_view.open) {
		panel_draw_open(server, command);
	} else {
		panel_draw_count(server, command, count);
	}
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
	enum panel_row row;
	uint32_t bit;

	bit = 0U;
	if (button >= KWL_BUTTON_LEFT && button - KWL_BUTTON_LEFT < PANEL_BUTTON_CODES)
		bit = 1U << (button - KWL_BUTTON_LEFT);

	/* The release of a press the panel took is its own; another release goes on. */
	if (state == 0U) {
		if ((panel_view.taken_buttons & bit) == 0U)
			return 0;
		panel_view.taken_buttons &= ~bit;
		return 1;
	}
	if (!panel_view.open)
		return 0;

	/* A press outside closes it; on the bar it goes on to what is there. */
	panel_layout(server, &layout);
	if (server->pointer_x < layout.x || server->pointer_x >= layout.x + layout.width ||
	    server->pointer_y < layout.y || server->pointer_y >= layout.y + layout.height) {
		kwl_record_panel_dismiss(server, "outside");
		if (panel_bar_at(server))
			return 0;
		panel_view.taken_buttons |= bit;
		return 1;
	}
	panel_view.taken_buttons |= bit;
	if (button != KWL_BUTTON_LEFT)
		return 1;

	/* A press anywhere on a row switches it; the sound's rows need the sound service. */
	row = panel_row_at(&layout, server->pointer_x, server->pointer_y);
	switch (row) {
	case PANEL_ROW_SOUND:
		if (layout.reachable) {
			panel_view.sound = !panel_view.sound;
			server->dirty = 1;
		}
		return 1;
	case PANEL_ROW_MICROPHONE:
		if (layout.reachable) {
			panel_view.microphone = !panel_view.microphone;
			server->dirty = 1;
		}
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
	if (server->pointer_x >= layout.start_x && server->pointer_x < layout.start_x + layout.start_width && layout.can_start)
		panel_start(server);

	/* Succeeded: the press was the panel's. */
	return 1;
}

/* Takes the pointer's motion while the panel is open: nothing under it hears it.  Returns 1 when taken. */
int
kwl_record_panel_motion(
	struct kwl_server *server)
{
	(void)server;
	return panel_view.open != 0U;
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

	if (key >= PANEL_KEYS)
		return 0;
	word = key / 32U;
	bit = 1U << (key % 32U);

	/* The release of a press it took; a key held before goes on. */
	if (state == 0U) {
		if ((panel_view.taken_keys[word] & bit) == 0U)
			return 0;
		panel_view.taken_keys[word] &= ~bit;
		return 1;
	}

	/* Closed: only the Esc that gives a count up. */
	if (!panel_view.open) {
		if (key != PANEL_KEY_ESC || kwl_record_phase() != KWL_RECORD_COUNTING)
			return 0;
		panel_view.taken_keys[word] |= bit;
		kwl_record_cancel(server, "key");
		return 1;
	}

	/* Open: Esc closes it, Enter starts. */
	panel_view.taken_keys[word] |= bit;
	if (key == PANEL_KEY_ESC) {
		kwl_record_panel_dismiss(server, "key");
		return 1;
	}
	if (key == PANEL_KEY_ENTER || key == PANEL_KEY_KP_ENTER) {
		panel_layout(server, &layout);
		if (layout.can_start)
			panel_start(server);
	}

	/* Succeeded: the key was the panel's. */
	return 1;
}

/* Closes the panel when a dialog or the lock came over it, and draws it again when what it shows changed. */
void
kwl_record_panel_tick(
	struct kwl_server *server)
{
	struct kl_backend_audio_state audio;
	int showing;
	int available;

	if (!panel_view.open)
		return;

	/* A system dialog, the power dialog or the lock take the screen. */
	showing = kwl_power_dialog_showing(server);
	if (!showing)
		showing = kwl_system_dialog_showing();
	if (showing || server->greeter || server->locked) {
		kwl_record_panel_dismiss(server, "dialog");
		return;
	}

	/* The answer about the encoder, or the sound service coming and going. */
	available = kwl_record_available(server);
	kwl_volume_audio_state(&audio);
	if (available != panel_view.shown_available || audio.reachable != panel_view.shown_reachable)
		server->dirty = 1;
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

	panel_layout(server, &layout);

	/* The sound and the size are remembered; the microphone is not. */
	(void)kwl_settings_put(server, "recording.sound", panel_view.sound ? "1" : "0");
	(void)kwl_settings_put(server, "recording.full", panel_view.full ? "1" : "0");
	choice.sound = panel_view.sound && layout.reachable;
	choice.microphone = panel_view.microphone && layout.reachable;
	choice.full = panel_view.full && layout.full_shown;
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
	char text[96];
	uint32_t longest;
	int32_t most;
	int32_t wanted;
	int available;
	int readback;

	memset(layout, 0, sizeof(*layout));
	(void)kwl_output_rect(server, KWL_PLANE_ANCHOR, &layout->output);
	compose = server->compose;

	/* Whether the sound can be recorded, and the display's own size offered. */
	kwl_volume_audio_state(&audio);
	layout->reachable = audio.reachable;
	longest = 0U;
	readback = 0;
	if (compose != NULL) {
		longest = compose->target_width;
		if (compose->target_height > longest)
			longest = compose->target_height;
		readback = compose->readback != 0U;
	}
	layout->full_shown = longest > RECORD_SHRUNK_SIDE;

	/* Why nothing can start; while the machine is asked, Start waits without a reason. */
	available = kwl_record_available(server);
	if (!readback) {
		layout->reason = kl_tr("This display cannot be captured.");
	} else if (available == 0) {
		layout->reason = kl_tr("Screen recording is not available on this device yet.");
	}
	layout->can_start = readback && available == 1;

	/* The buttons as wide as their words. */
	layout->cancel_width = glass_text_width(server, SIZE_BAR, kl_tr("Cancel")) + 32;
	if (layout->cancel_width < BUTTON_WIDTH)
		layout->cancel_width = BUTTON_WIDTH;
	layout->start_width = glass_text_width(server, SIZE_BAR, kl_trc("record", "Start")) + 32;
	if (layout->start_width < BUTTON_WIDTH)
		layout->start_width = BUTTON_WIDTH;

	/* The width holds the longest line, within its bounds and the display. */
	layout->width = PANEL_WIDTH;
	wanted = 0;
	if (layout->reason != NULL)
		wanted = glass_text_width(server, SIZE_BAR, layout->reason) + 2 * PANEL_PADDING;
	if (layout->full_shown) {
		panel_full_text(server, text, sizeof(text));
		if (glass_text_width(server, SIZE_BAR, text) + 36 + 3 * PANEL_PADDING > wanted)
			wanted = glass_text_width(server, SIZE_BAR, text) + 36 + 3 * PANEL_PADDING;
	}
	if (wanted > layout->width)
		layout->width = wanted;
	if (layout->width > PANEL_WIDTH_MOST)
		layout->width = PANEL_WIDTH_MOST;
	most = (int32_t)layout->output.width - 2 * PANEL_MARGIN;
	if (layout->width > most)
		layout->width = most;

	/* The title, the rows, the reason and the buttons. */
	layout->height = PANEL_TITLE + 2 * PANEL_ROW + PANEL_BUTTONS;
	if (layout->full_shown)
		layout->height += PANEL_ROW;
	if (layout->reason != NULL)
		layout->height += PANEL_REASON;

	/* At the bottom centre. */
	layout->x = layout->output.x + ((int32_t)layout->output.width - layout->width) / 2;
	layout->y = layout->output.y + (int32_t)layout->output.height - PANEL_BOTTOM - layout->height;
	if (layout->y < layout->output.y + PANEL_MARGIN)
		layout->y = layout->output.y + PANEL_MARGIN;
	layout->rows_top = layout->y + PANEL_TITLE;
	layout->buttons_top = layout->y + layout->height - PANEL_BUTTONS;
	layout->start_x = layout->x + layout->width - PANEL_PADDING - layout->start_width;
	layout->cancel_x = layout->start_x - BUTTON_GAP - layout->cancel_width;
}

/* Writes the row of the display's own size, with its pixels. */
static void
panel_full_text(
	struct kwl_server *server,
	char *text,
	size_t size)
{
	char width[16];
	char height[16];

	/* The layout asks only when the display is drawn. */
	(void)snprintf(width, sizeof(width), "%u", server->compose->target_width);
	(void)snprintf(height, sizeof(height), "%u", server->compose->target_height);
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

	if (x < layout->x || x >= layout->x + layout->width || y < layout->rows_top)
		return PANEL_ROW_NONE;
	index = (y - layout->rows_top) / PANEL_ROW;
	if (index == 0)
		return PANEL_ROW_SOUND;
	if (index == 1)
		return PANEL_ROW_MICROPHONE;
	if (index == 2 && layout->full_shown)
		return PANEL_ROW_FULL;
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

	if (server->pointer_output >= KWL_PLANE_SLOTS)
		return 0;
	(void)kwl_output_rect(server, server->pointer_output, &output);

	/* The glass look's bar is hidden under a fullscreen window. */
	if (server->glass) {
		fullscreen = kwl_glass_fullscreen_input(server);
		return !fullscreen && server->pointer_y < output.y + KWL_GLASS_BAR;
	}

	/* The plain look's. */
	shown = kwl_plain_bar_shown(server);
	return shown && server->pointer_y < output.y + KWL_PLAIN_BAR_HEIGHT;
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
	char text[96];
	float fill[4];
	float pale[4];
	float fade;
	unsigned kept;
	int32_t left;
	int32_t inner;
	int32_t top;
	int32_t button_top;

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
	glass_draw_text(server, command, SIZE_TITLE, left, layout.y + 28, kl_tr("Record the Screen"), inner, dark);

	/* The rows; the sound's are pale without the sound service. */
	fade = 1.0f;
	if (!layout.reachable)
		fade = 0.35f;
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
	kwl_accent_done(server, kept);
}

/* Draws the count: a dark circle at the centre of the display with the number in white. */
static void
panel_draw_count(
	struct kwl_server *server,
	struct kwl_list *command,
	unsigned count)
{
	static const float black[4] = { 0.0f, 0.0f, 0.0f, 0.60f };
	static const float white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	struct kwl_plane_rect output;
	char digit[4];
	unsigned kept;
	int32_t centre;
	int32_t middle;

	(void)kwl_output_rect(server, KWL_PLANE_ANCHOR, &output);
	centre = output.x + (int32_t)output.width / 2;
	middle = output.y + (int32_t)output.height / 2;
	(void)snprintf(digit, sizeof(digit), "%u", count);

	/* The same black and white in either appearance. */
	kept = kwl_accent_as_is(server);
	glass_draw_solid(server, command, (float)(centre - COUNT_SIDE / 2), (float)(middle - COUNT_SIDE / 2), (float)COUNT_SIDE, (float)COUNT_SIDE, (float)(COUNT_SIDE / 2), black);
	glass_draw_text_centred(server, command, SIZE_CLOCK, centre, middle + 22, digit, COUNT_SIDE, white);
	kwl_accent_done(server, kept);
}
