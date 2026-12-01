/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What DisplaySink draws besides the PC's picture: the waiting screen (the
 * device's name, the verification code and where the PC can find the device),
 * the question whether to allow the PC that answered, the connecting and error
 * screens, the state band along the bottom edge and the notice over the PC's
 * picture.
 *
 * Every screen is one card in the middle of the window, inside a margin of
 * 5 % so that a television that cuts off the edge of the picture still shows
 * it whole.  The band along the bottom edge carries the state in a colour:
 * it tells the user at a glance, and a test reads it from a screenshot.  Sizes
 * are written in logical units (96 to the inch) and made pixels with the
 * window's scale.  Text is drawn only when the fonts opened; without them the
 * card, the buttons and the band still show.
 */

#include "apps/displaysink-tv-android/jni/displaysink.h"

#include <android/log.h>

#include <stdio.h>
#include <string.h>

/* The colours, 0xRRGGBB: the ground, the card, its border, the text, the quiet text, the accent. */
#define SCREEN_BACKGROUND	0x181C20U
#define SCREEN_CARD		0x222830U
#define SCREEN_BORDER		0x36404EU
#define SCREEN_TEXT		0xECF2F8U
#define SCREEN_MUTED		0x9AA7B8U
#define SCREEN_ACCENT		0x58A6FFU

/* The colours of the state band, 0xRRGGBB. */
#define SCREEN_BAND_STARTING	0x36404EU
#define SCREEN_BAND_WAIT	0x58A6FFU
#define SCREEN_BAND_CONFIRM	0xD29922U
#define SCREEN_BAND_CONNECTING	0x9AA7B8U
#define SCREEN_BAND_ERROR	0xF85149U

/* The notice over the picture: its box's colour, 0xRRGGBB. */
#define SCREEN_NOTICE		0x202428U

/* The fonts of the program's data, under the folder kl_data_directory names. */
#define SCREEN_FONT_PRIMARY	"fonts/keiland.ttf"
#define SCREEN_FONT_BOLD	"fonts/keiland-bold.ttf"
#define SCREEN_FONT_FALLBACK	"fonts/keiland-fallback.ttf"

/* The longest path of a font, with the NUL. */
#define SCREEN_PATH_MAX		512U

/* The most lines a card has. */
#define SCREEN_LINES		8U

/* The card: its widest size, the room inside it at its edge, and its corner, in logical units. */
#define SCREEN_CARD_WIDTH	640
#define SCREEN_CARD_PADDING	32
#define SCREEN_CARD_RADIUS	12

/* The margin kept clear around the card, in percent of the window's size, and the line where a question's card must end, in percent of its height. */
#define SCREEN_MARGIN_PERCENT	5
#define SCREEN_CONFIRM_PERCENT	66

/* The sizes of the texts, in logical units. */
#define SCREEN_SIZE_TITLE	28
#define SCREEN_SIZE_BODY	16
#define SCREEN_SIZE_CODE	36
#define SCREEN_SIZE_HINT	14
#define SCREEN_SIZE_BUTTON	18

/* A button: its size and its corner in logical units, and where its middle is, in percent of the window's size. */
#define SCREEN_BUTTON_WIDTH	160
#define SCREEN_BUTTON_HEIGHT	48
#define SCREEN_BUTTON_RADIUS	8
#define SCREEN_BUTTON_ALLOW_X	40
#define SCREEN_BUTTON_DENY_X	60
#define SCREEN_BUTTON_Y		75

/* The state band's thickness: the larger of this part of the window's height (in percent) and this many logical units. */
#define SCREEN_BAND_PERCENT	1
#define SCREEN_BAND_MIN		4

/* The notice over the picture: how far its bottom is from the window's, in percent, and its room at its edge, in logical units. */
#define SCREEN_NOTICE_BOTTOM	8
#define SCREEN_NOTICE_PADDING	16

/*
 * One line of a card: its text, its size in logical units, whether it is bold,
 * its colour and the room above it in logical units.
 */
struct screen_line {
	char text[DS_TEXT_MAX];
	unsigned size;
	int bold;
	kl_color color;
	unsigned gap;
};

/* The paths of the fonts, which kl_text_companions keeps and so must last as long as fonts are opened. */
static char screen_primary_path[SCREEN_PATH_MAX];
static char screen_bold_path[SCREEN_PATH_MAX];
static char screen_fallback_path[SCREEN_PATH_MAX];

static unsigned screen_scale(const struct ds *ds);
static int screen_px(unsigned scale, int logical);
static void screen_button_rect(const struct ds *ds, int which, struct kl_rect *rect);
static unsigned screen_content(struct ds *ds, struct screen_line *lines);
static void screen_line_set(struct screen_line *line, const char *text, unsigned size, int bold, kl_color color, unsigned gap);
static void screen_draw_card(struct ds *ds, struct kl_canvas *canvas);
static void screen_draw_line(struct ds *ds, struct kl_canvas *canvas, const struct screen_line *line, unsigned scale, int x, int y, int width);
static int screen_card_height(const struct screen_line *lines, unsigned count, unsigned scale);
static void screen_draw_button(struct ds *ds, struct kl_canvas *canvas, int which);
static void screen_draw_band(struct ds *ds, struct kl_canvas *canvas);
static void screen_text_centered(struct ds *ds, struct kl_canvas *canvas, const char *text, unsigned pixels, int bold, int left, int width, int top, int height, kl_color color);
static const char *screen_device_name(const struct ds *ds, char *buffer, size_t size);
static void screen_code(const struct ds *ds, char *buffer, size_t size);

/*
 * Opens the fonts from the program's data folder.
 *
 * Bold text needs the bold face named before the font is opened: libkeiland
 * names it itself only when it draws its own title bar, which the full screen
 * never does.  A font that does not open leaves the screens without text.
 */
void
screen_init(
	struct ds *ds)
{
	char directory[SCREEN_PATH_MAX];
	int error;

	/* No fonts until they open. */
	ds->have_text = 0;

	/* Where the program's data was unpacked. */
	error = kl_data_directory(directory, sizeof(directory));
	if (error != 0) {
		__android_log_print(ANDROID_LOG_WARN, DS_LOG_TAG, "the data folder is not known (%d)", error);
		return;
	}

	/* The paths of the three faces. */
	snprintf(screen_primary_path, sizeof(screen_primary_path), "%s/%s", directory, SCREEN_FONT_PRIMARY);
	snprintf(screen_bold_path, sizeof(screen_bold_path), "%s/%s", directory, SCREEN_FONT_BOLD);
	snprintf(screen_fallback_path, sizeof(screen_fallback_path), "%s/%s", directory, SCREEN_FONT_FALLBACK);

	/* The bold face the fonts opened from now on take as the main font's. */
	kl_text_companions(screen_bold_path, NULL);

	/* The main font, with the fallback for the names and signs it lacks. */
	error = kl_text_open(&ds->text, screen_primary_path, screen_fallback_path);
	if (error != 0) {
		__android_log_print(ANDROID_LOG_WARN, DS_LOG_TAG, "the font did not open (%d)", error);
		return;
	}

	/* The text can be measured and drawn. */
	ds->have_text = 1;
}

/*
 * Draws the screen of the state (waiting, asking, connecting, failing) into the
 * window-sized picture, ready to be shown.
 */
void
screen_draw(
	struct ds *ds)
{
	struct kl_canvas canvas;
	struct kl_rect whole;
	int error;

	/* A picture to draw in. */
	if (ds->pixels == NULL || ds->width == 0U || ds->height == 0U)
		return;

	/* The canvas over the picture. */
	error = kl_canvas_init(&canvas, ds->pixels, ds->width, (int)ds->width, (int)ds->height);
	if (error != 0)
		return;

	/* The ground. */
	whole.x = 0;
	whole.y = 0;
	whole.width = (int)ds->width;
	whole.height = (int)ds->height;
	kl_canvas_fill(&canvas, &whole, KL_RGB(SCREEN_BACKGROUND));

	/* The card and, for the question, its two buttons. */
	screen_draw_card(ds, &canvas);
	if (ds->state == DS_CONFIRM) {
		screen_draw_button(ds, &canvas, 1);
		screen_draw_button(ds, &canvas, 2);
	}

	/* The band that says the state by its colour. */
	screen_draw_band(ds, &canvas);

	/* Lets go of the canvas; the caller shows the picture. */
	kl_canvas_release(&canvas);
}

/*
 * Draws a short notice over the PC's picture, in the middle near the bottom.
 */
void
screen_overlay(
	struct ds *ds,
	const char *text)
{
	struct kl_canvas canvas;
	unsigned scale;
	unsigned pixels;
	int padding;
	int text_width;
	int box_width;
	int box_height;
	int box_x;
	int box_y;
	int error;

	/* A picture, a font and a text to draw. */
	if (ds->pixels == NULL || ds->width == 0U || ds->height == 0U)
		return;
	if (!ds->have_text || text == NULL || text[0] == '\0')
		return;

	/* The canvas over the picture. */
	error = kl_canvas_init(&canvas, ds->pixels, ds->width, (int)ds->width, (int)ds->height);
	if (error != 0)
		return;

	/* The box: as wide as the text with room at its sides, centred, its bottom a little above the window's. */
	scale = screen_scale(ds);
	pixels = (unsigned)screen_px(scale, SCREEN_SIZE_BODY);
	padding = screen_px(scale, SCREEN_NOTICE_PADDING);
	text_width = kl_text_width(&ds->text, text, strlen(text), pixels, 0);
	box_width = text_width + 2 * padding;
	if (box_width > (int)ds->width)
		box_width = (int)ds->width;
	box_height = (int)pixels * 8 / 5 + padding;
	box_x = ((int)ds->width - box_width) / 2;
	box_y = (int)ds->height - (int)ds->height * SCREEN_NOTICE_BOTTOM / 100 - box_height;

	/* The box and the text in it. */
	kl_canvas_round(&canvas, (float)box_x, (float)box_y, (float)box_width, (float)box_height, (float)screen_px(scale, SCREEN_BUTTON_RADIUS), KL_RGB(SCREEN_NOTICE));
	screen_text_centered(ds, &canvas, text, pixels, 0, box_x + padding / 2, box_width - padding, box_y, box_height, KL_RGB(SCREEN_TEXT));

	/* Lets go of the canvas. */
	kl_canvas_release(&canvas);
}

/*
 * Tells which button of the question a place in the window is on: 1 for Allow,
 * 2 for Deny, 0 for neither.
 */
int
screen_confirm_hit(
	const struct ds *ds,
	int x,
	int y)
{
	struct kl_rect rect;
	int which;

	/* Each button, in the same boxes they are drawn in. */
	for (which = 1;
	     which <= 2;
	     which++) {
		screen_button_rect(ds, which, &rect);
		if (x < rect.x || x >= rect.x + rect.width)
			continue;
		if (y < rect.y || y >= rect.y + rect.height)
			continue;

		/* The place is on this button. */
		return which;
	}

	/* On no button. */
	return 0;
}

/* Reports the window's scale in 96ths, 96 (100 %) when it does not tell. */
static unsigned
screen_scale(
	const struct ds *ds)
{
	unsigned scale;

	/* The window's own scale. */
	scale = kl_window_scale(ds->window);
	if (scale == 0U)
		return KL_SCALE_BASE;

	/* The scale to draw at. */
	return scale;
}

/* Turns a length in logical units into pixels at a scale (rounded; a length is never lost to nothing). */
static int
screen_px(
	unsigned scale,
	int logical)
{
	int pixels;

	/* Rounds to the nearest pixel. */
	pixels = (int)(((unsigned)logical * scale + KL_SCALE_BASE / 2U) / KL_SCALE_BASE);
	if (pixels == 0 && logical > 0)
		return 1;

	/* The length in pixels. */
	return pixels;
}

/* Works out the box of a button (1 Allow, 2 Deny): fixed in size and place, in pixels of the window. */
static void
screen_button_rect(
	const struct ds *ds,
	int which,
	struct kl_rect *rect)
{
	unsigned scale;
	int middle_x;
	int middle_y;
	int percent;

	/* The size, from the window's scale. */
	scale = screen_scale(ds);
	rect->width = screen_px(scale, SCREEN_BUTTON_WIDTH);
	rect->height = screen_px(scale, SCREEN_BUTTON_HEIGHT);

	/* Allow is left of the middle and Deny right of it, both at the same height. */
	percent = SCREEN_BUTTON_ALLOW_X;
	if (which == 2)
		percent = SCREEN_BUTTON_DENY_X;
	middle_x = (int)ds->width * percent / 100;
	middle_y = (int)ds->height * SCREEN_BUTTON_Y / 100;

	/* The box around the middle. */
	rect->x = middle_x - rect->width / 2;
	rect->y = middle_y - rect->height / 2;
}

/* Fills the lines of the card the state shows and returns how many there are. */
static unsigned
screen_content(
	struct ds *ds,
	struct screen_line *lines)
{
	char name[DS_NAME_MAX + 16U];
	char code[16];
	char addresses[DS_ADDRESS_MAX];
	char text[DS_TEXT_MAX];
	unsigned count;

	/* The pieces most screens share. */
	screen_code(ds, code, sizeof(code));
	count = 0U;

	/* The question whether to allow the PC that answered. */
	if (ds->state == DS_CONFIRM) {
		screen_line_set(&lines[count++], "Allow this PC?", SCREEN_SIZE_TITLE, 1, KL_RGB(SCREEN_TEXT), 0U);
		snprintf(text, sizeof(text), "%s wants to show its screen here.", ds->sender);
		screen_line_set(&lines[count++], text, SCREEN_SIZE_BODY, 0, KL_RGB(SCREEN_MUTED), 12U);
		screen_line_set(&lines[count++], "Check that the PC shows this code:", SCREEN_SIZE_BODY, 0, KL_RGB(SCREEN_MUTED), 12U);
		screen_line_set(&lines[count++], code, SCREEN_SIZE_CODE, 1, KL_RGB(SCREEN_ACCENT), 4U);
		screen_line_set(&lines[count++], "OK / Enter: allow   Back: deny", SCREEN_SIZE_HINT, 0, KL_RGB(SCREEN_MUTED), 12U);
		snprintf(text, sizeof(text), "Denied in %u s", ds->confirm_seconds);
		screen_line_set(&lines[count++], text, SCREEN_SIZE_HINT, 0, KL_RGB(SCREEN_MUTED), 4U);

		/* The lines of the question. */
		return count;
	}

	/* The connection is being made. */
	if (ds->state == DS_CONNECTING) {
		screen_line_set(&lines[count++], "DisplaySink", SCREEN_SIZE_TITLE, 1, KL_RGB(SCREEN_TEXT), 0U);
		snprintf(text, sizeof(text), "Connecting to %s...", ds->sender);
		screen_line_set(&lines[count++], text, SCREEN_SIZE_BODY, 0, KL_RGB(SCREEN_MUTED), 12U);
		screen_line_set(&lines[count++], "Back: cancel", SCREEN_SIZE_HINT, 0, KL_RGB(SCREEN_MUTED), 16U);

		/* The lines of the connecting screen. */
		return count;
	}

	/* A failure, for a few seconds. */
	if (ds->state == DS_ERROR) {
		screen_line_set(&lines[count++], "DisplaySink", SCREEN_SIZE_TITLE, 1, KL_RGB(SCREEN_TEXT), 0U);
		screen_line_set(&lines[count++], ds->error_text, SCREEN_SIZE_BODY, 0, KL_RGB(SCREEN_TEXT), 12U);
		screen_line_set(&lines[count++], "Waiting again in a few seconds.", SCREEN_SIZE_HINT, 0, KL_RGB(SCREEN_MUTED), 16U);

		/* The lines of the error screen. */
		return count;
	}

	/* Waiting for a PC (and the moment before the window's size is known, which looks the same but for the code). */
	screen_line_set(&lines[count++], "DisplaySink", SCREEN_SIZE_TITLE, 1, KL_RGB(SCREEN_TEXT), 0U);
	screen_line_set(&lines[count++], "Waiting for a PC on this network", SCREEN_SIZE_BODY, 0, KL_RGB(SCREEN_MUTED), 12U);
	snprintf(text, sizeof(text), "Device: %s", screen_device_name(ds, name, sizeof(name)));
	screen_line_set(&lines[count++], text, SCREEN_SIZE_BODY, 0, KL_RGB(SCREEN_MUTED), 4U);
	screen_line_set(&lines[count++], "Verification code", SCREEN_SIZE_HINT, 0, KL_RGB(SCREEN_MUTED), 12U);
	screen_line_set(&lines[count++], code, SCREEN_SIZE_CODE, 1, KL_RGB(SCREEN_ACCENT), 2U);

	/* Where the PC can find the device: this device's own addresses. */
	addresses[0] = '\0';
	if (ds->sink != NULL)
		netdisp_sink_addresses(ds->sink, addresses, sizeof(addresses));
	if (addresses[0] == '\0') {
		snprintf(text, sizeof(text), "No network address");
	} else {
		snprintf(text, sizeof(text), "Address: %s", addresses);
	}
	screen_line_set(&lines[count++], text, SCREEN_SIZE_HINT, 0, KL_RGB(SCREEN_MUTED), 12U);
	screen_line_set(&lines[count++], "Back: exit", SCREEN_SIZE_HINT, 0, KL_RGB(SCREEN_MUTED), 12U);
	screen_line_set(&lines[count++], "On the PC, choose this device in DisplaySink (PC mode) or zedBSD Settings > Display.", SCREEN_SIZE_HINT, 0, KL_RGB(SCREEN_MUTED), 2U);

	/* The lines of the waiting screen. */
	return count;
}

/* Sets one line of a card. */
static void
screen_line_set(
	struct screen_line *line,
	const char *text,
	unsigned size,
	int bold,
	kl_color color,
	unsigned gap)
{
	/* The text, cut to the room the line has. */
	snprintf(line->text, sizeof(line->text), "%s", text);

	/* How it is drawn. */
	line->size = size;
	line->bold = bold;
	line->color = color;
	line->gap = gap;
}

/* Draws the card of the state: its box, its border and its lines. */
static void
screen_draw_card(
	struct ds *ds,
	struct kl_canvas *canvas)
{
	struct screen_line lines[SCREEN_LINES];
	unsigned scale;
	unsigned count;
	unsigned index;
	int padding;
	int card_width;
	int card_height;
	int card_x;
	int card_y;
	int margin;
	int line_y;
	int limit;
	int room;

	/* What the card says, and the room it has: inside the window's margin, and for the question above the buttons. */
	count = screen_content(ds, lines);
	scale = screen_scale(ds);
	margin = (int)ds->height * SCREEN_MARGIN_PERCENT / 100;
	limit = (int)ds->height - margin;
	if (ds->state == DS_CONFIRM)
		limit = (int)ds->height * SCREEN_CONFIRM_PERCENT / 100;
	room = limit - margin;

	/* A window short for its scale (a phone held sideways) draws the card smaller instead of over the buttons. */
	card_height = screen_card_height(lines, count, scale);
	if (card_height > room) {
		scale = scale * (unsigned)room / (unsigned)card_height;
		if (scale < 1U)
			scale = 1U;
		card_height = screen_card_height(lines, count, scale);
	}
	padding = screen_px(scale, SCREEN_CARD_PADDING);

	/* The card's width, within the window's margin. */
	card_width = screen_px(scale, SCREEN_CARD_WIDTH);
	limit = (int)ds->width * (100 - 2 * SCREEN_MARGIN_PERCENT) / 100;
	if (card_width > limit)
		card_width = limit;

	/* The card's place: the middle of the window, higher for the question so that the buttons below it stay clear. */
	card_x = ((int)ds->width - card_width) / 2;
	card_y = ((int)ds->height - card_height) / 2;
	if (ds->state == DS_CONFIRM) {
		limit = (int)ds->height * SCREEN_CONFIRM_PERCENT / 100;
		if (card_y + card_height > limit)
			card_y = limit - card_height;
	}
	if (card_y < margin)
		card_y = margin;

	/* The box and its border. */
	kl_canvas_round(canvas, (float)card_x, (float)card_y, (float)card_width, (float)card_height, (float)screen_px(scale, SCREEN_CARD_RADIUS), KL_RGB(SCREEN_CARD));
	kl_canvas_round_border(canvas, (float)card_x, (float)card_y, (float)card_width, (float)card_height, (float)screen_px(scale, SCREEN_CARD_RADIUS), (float)screen_px(scale, 1), KL_RGB(SCREEN_BORDER));

	/* The lines, one under another. */
	line_y = card_y + padding;
	for (index = 0U;
	     index < count;
	     index++) {
		line_y += screen_px(scale, (int)lines[index].gap);
		screen_draw_line(ds, canvas, &lines[index], scale, card_x + padding, line_y, card_width - 2 * padding);
		line_y += screen_px(scale, (int)lines[index].size) * 8 / 5;
	}
}

/* Works out how tall a card of these lines is at a scale: the room at its top and bottom, and each line with the room above it. */
static int
screen_card_height(
	const struct screen_line *lines,
	unsigned count,
	unsigned scale)
{
	unsigned index;
	int height;

	/* The room at the top and the bottom. */
	height = 2 * screen_px(scale, SCREEN_CARD_PADDING);

	/* Each line's height (a line is 1.6 times its text's size) and the gap above it. */
	for (index = 0U;
	     index < count;
	     index++) {
		height += screen_px(scale, (int)lines[index].gap);
		height += screen_px(scale, (int)lines[index].size) * 8 / 5;
	}

	/* The card's height. */
	return height;
}

/* Draws one line of a card in the room that begins at x, centred when it fits and cut at the room's end when it does not. */
static void
screen_draw_line(
	struct ds *ds,
	struct kl_canvas *canvas,
	const struct screen_line *line,
	unsigned scale,
	int x,
	int y,
	int width)
{
	unsigned pixels;
	int line_height;
	int baseline;
	int text_width;
	int left;

	/* Without fonts the card stays empty. */
	if (!ds->have_text)
		return;

	/* The size of the text in pixels, and where its baseline is in the line's height. */
	pixels = (unsigned)screen_px(scale, (int)line->size);
	line_height = (int)pixels * 8 / 5;
	baseline = kl_text_center(pixels, y, line_height);

	/* Centred when the text fits, else from the room's start with the cut end marked. */
	text_width = kl_text_width(&ds->text, line->text, strlen(line->text), pixels, line->bold);
	left = x;
	if (text_width < width)
		left = x + (width - text_width) / 2;
	(void)kl_text_draw_fit(&ds->text, canvas, left, baseline, line->text, pixels, line->bold, width, line->color);
}

/* Draws a button of the question (1 Allow: a filled one, 2 Deny: an outlined one). */
static void
screen_draw_button(
	struct ds *ds,
	struct kl_canvas *canvas,
	int which)
{
	struct kl_rect rect;
	unsigned scale;
	unsigned pixels;
	kl_color text_color;
	const char *label;

	/* The box. */
	scale = screen_scale(ds);
	screen_button_rect(ds, which, &rect);

	/* Allow is the answer the screen suggests, so it is filled; Deny is only outlined. */
	if (which == 1) {
		label = "Allow";
		text_color = KL_RGB(SCREEN_BACKGROUND);
		kl_canvas_round(canvas, (float)rect.x, (float)rect.y, (float)rect.width, (float)rect.height, (float)screen_px(scale, SCREEN_BUTTON_RADIUS), KL_RGB(SCREEN_ACCENT));
	} else {
		label = "Deny";
		text_color = KL_RGB(SCREEN_TEXT);
		kl_canvas_round_border(canvas, (float)rect.x, (float)rect.y, (float)rect.width, (float)rect.height, (float)screen_px(scale, SCREEN_BUTTON_RADIUS), (float)screen_px(scale, 2), KL_RGB(SCREEN_MUTED));
	}

	/* The word in the middle of the box. */
	pixels = (unsigned)screen_px(scale, SCREEN_SIZE_BUTTON);
	screen_text_centered(ds, canvas, label, pixels, 1, rect.x, rect.width, rect.y, rect.height, text_color);
}

/* Draws the band along the bottom edge in the colour of the state. */
static void
screen_draw_band(
	struct ds *ds,
	struct kl_canvas *canvas)
{
	struct kl_rect band;
	unsigned scale;
	uint32_t color;
	int thickness;

	/* The colour that says the state. */
	color = SCREEN_BAND_STARTING;
	if (ds->state == DS_WAIT)
		color = SCREEN_BAND_WAIT;
	else if (ds->state == DS_CONFIRM)
		color = SCREEN_BAND_CONFIRM;
	else if (ds->state == DS_CONNECTING)
		color = SCREEN_BAND_CONNECTING;
	else if (ds->state == DS_ERROR)
		color = SCREEN_BAND_ERROR;

	/* The thickness: a hundredth of the height, but never thinner than the minimum. */
	scale = screen_scale(ds);
	thickness = (int)ds->height * SCREEN_BAND_PERCENT / 100;
	if (thickness < screen_px(scale, SCREEN_BAND_MIN))
		thickness = screen_px(scale, SCREEN_BAND_MIN);

	/* The band, full width. */
	band.x = 0;
	band.y = (int)ds->height - thickness;
	band.width = (int)ds->width;
	band.height = thickness;
	kl_canvas_fill(canvas, &band, KL_RGB(color));
}

/* Draws a text in the middle of a box (cut at the box's width). */
static void
screen_text_centered(
	struct ds *ds,
	struct kl_canvas *canvas,
	const char *text,
	unsigned pixels,
	int bold,
	int left,
	int width,
	int top,
	int height,
	kl_color color)
{
	int text_width;
	int x;
	int baseline;

	/* Without fonts there is no text. */
	if (!ds->have_text)
		return;

	/* The text's place: its middle at the box's middle. */
	text_width = kl_text_width(&ds->text, text, strlen(text), pixels, bold);
	x = left;
	if (text_width < width)
		x = left + (width - text_width) / 2;
	baseline = kl_text_center(pixels, top, height);
	(void)kl_text_draw_fit(&ds->text, canvas, x, baseline, text, pixels, bold, width, color);
}

/* Writes the name the PC will see for the device: the advertisement's when there is one, else the one Java gave, else the plain name. */
static const char *
screen_device_name(
	const struct ds *ds,
	char *buffer,
	size_t size)
{
	struct netdisp_adv adv;

	/* The advertisement's name is the PC's view, already made safe. */
	if (ds->sink != NULL) {
		netdisp_sink_adv(ds->sink, &adv);
		snprintf(buffer, size, "%s", adv.device_name);
		return buffer;
	}

	/* The name Java gave, or the plain one while nothing is known. */
	if (ds->name[0] != '\0')
		snprintf(buffer, size, "%s", ds->name);
	else
		snprintf(buffer, size, "DisplaySink");

	/* The name to show. */
	return buffer;
}

/* Writes the verification code the user compares with the PC's ("..." while there is no key yet). */
static void
screen_code(
	const struct ds *ds,
	char *buffer,
	size_t size)
{
	/* No sink, no key, no code. */
	if (ds->sink == NULL) {
		snprintf(buffer, size, "...");
		return;
	}

	/* The code of the key the advertisement carries. */
	netdisp_sink_fingerprint(ds->sink, buffer);
}
