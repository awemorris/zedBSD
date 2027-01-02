/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The canvas of Image Viewer: the viewer's own words and cards, drawn over
 * the image (which the presenter draws beneath it) only when they change.
 * The canvas is clear wherever the image or the window's glass should show.
 *
 * It holds the empty window (the mark, what to do, the Open button), the card
 * of an image that cannot be shown, the chip at the bottom (the image's name,
 * its place in the folder, its size and the zoom), a message (the file
 * chooser is libkeiland's window of its own).  A file that takes long to open
 * is said to be opening, in the middle of an empty window or where the chip
 * stands.
 */

#include "imageview.h"

#include <keiland/keiland.h>

#include "../artwork/mark.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* The colours (0xAARRGGBB, not premultiplied); the grounds move with the desktop's. */
#define DRAW_TITLE		kl_theme_choose(0xff334155U, 0xffe2e8f0U)
#define DRAW_HINT		kl_theme_choose(0xff64748bU, kl_theme_default()->text_secondary)
#define DRAW_CARD		kl_theme_follow(0xf2ffffffU, 0xf2262b34U)
#define DRAW_SHADOW		0x22000000U
#define DRAW_CHIP		kl_theme_follow(0xd9ffffffU, 0xd92c313bU)
#define DRAW_CHIP_DARK		0xb3202530U
#define DRAW_CHIP_TEXT		kl_theme_choose(0xff334155U, 0xffe2e8f0U)
#define DRAW_CHIP_TEXT_DARK	0xffffffffU
#define DRAW_BUTTON		(kl_theme_default()->accent)
#define DRAW_BUTTON_TEXT	(kl_theme_default()->accent_ink)
#define DRAW_MESSAGE		kl_theme_follow(0xf0ffffffU, 0xf0262b34U)
#define DRAW_MESSAGE_TEXT	kl_theme_choose(0xff334155U, 0xffe2e8f0U)
#define DRAW_WARNING		0xffe0a526U

/* The text sizes, in pixels. */
#define DRAW_TEXT		15U
#define DRAW_TEXT_SMALL		13U
#define DRAW_TEXT_LARGE		22U

/* The chip's height, and how far it stands above the bottom of the area. */
#define DRAW_CHIP_HEIGHT	36
#define DRAW_CHIP_LIFT		14

/* The mark's size on the empty window, and the largest the kept layers go. */
#define DRAW_MARK		96U
#define DRAW_MARK_MAX		128U

static void draw_empty(struct iv_app *app, struct iv_canvas *canvas, struct kl_canvas *kl);
static void draw_failed(struct iv_app *app, struct iv_canvas *canvas, struct kl_canvas *kl);
static void draw_chip(struct iv_app *app, struct iv_canvas *canvas, struct kl_canvas *kl);
static void draw_message(struct iv_app *app, struct iv_canvas *canvas, struct kl_canvas *kl);
static void draw_mark(struct iv_canvas *canvas, int x, int y, unsigned pixels);
static void draw_centred(struct iv_app *app, struct iv_canvas *canvas, struct kl_canvas *kl, int baseline, const char *text, unsigned pixels, uint32_t color);
static int draw_text_width(struct iv_app *app, const char *text, unsigned pixels);
static void draw_text(struct iv_app *app, struct kl_canvas *kl, int x, int baseline, const char *text, unsigned pixels, uint32_t color);
static uint32_t draw_fade(uint32_t color, double opacity);

/*
 * Draws the canvas of words and cards.
 */
void
iv_draw(
	struct iv_app *app,
	struct iv_canvas *canvas)
{
	struct kl_canvas kl;
	struct kl_canvas *kl_target;
	struct iv_quad quad;
	struct iv_level source;
	int kl_error;

	/* Clear, so that the image and the glass show. */
	iv_canvas_fill(canvas, 0, 0, canvas->width, canvas->height, 0x00000000U);
	app->chip_width = 0;
	app->chip_height = 0;

	/* Large originals are sampled at the same zoom, rotation and mip level as the GPU path. */
	if (app->cpu_image && app->has_image) {
		iv_app_quad(app, &quad);
		if (quad.visible && quad.level < app->current->level_count) {
			source = app->current->levels[quad.level];
			if (app->current->frame_count > 0U) {
				source.pixels =
				    app->current->frames[app->frame];
			}

			/* Paint the source under the normal chip and status overlays. */
			iv_canvas_image(canvas, &source, &quad);
		}
	}

	/* Wraps the canvas pixels for text drawing once per frame. */
	kl_target = NULL;
	kl_error = kl_canvas_init(&kl, canvas->pixels, canvas->stride, canvas->width, canvas->height);
	if (kl_error == 0)
		kl_target = &kl;

	/* The empty window (while a file is opened, only that it is opening), or the card of an image that cannot be shown. */
	if (!app->has_image) {
		if (app->load.use != IV_LOAD_OPEN)
			draw_empty(app, canvas, kl_target);
		else if (app->load.slow)
			draw_centred(app, canvas, kl_target, canvas->height / 2 + 12, kl_tr("Opening\xe2\x80\xa6"), DRAW_TEXT_LARGE, DRAW_TITLE);
	} else if (app->current != NULL && app->current->error != 0) {
		draw_failed(app, canvas, kl_target);
	}

	/* The chip while it is shown. */
	if (app->has_image)
		draw_chip(app, canvas, kl_target);

	/* The message, when there is one. */
	if (app->message[0] != '\0')
		draw_message(app, canvas, kl_target);

	/* Releases the text canvas wrapper when initialized. */
	if (kl_target != NULL)
		kl_canvas_release(kl_target);

	/* The canvas matches the viewer until its words or cards change again. */
	app->ui_dirty = 0;
}

/* Draws the empty window: the mark, what to do, and the Open button. */
static void
draw_empty(
	struct iv_app *app,
	struct iv_canvas *canvas,
	struct kl_canvas *kl)
{
	const char *label;
	int label_width;
	int x;
	int y;
	int width;
	int height;

	/* The mark above the middle. */
	draw_mark(canvas, (canvas->width - (int)DRAW_MARK) / 2, canvas->height / 2 - (int)DRAW_MARK - 24, DRAW_MARK);

	/* What the window is for, and what to do. */
	draw_centred(app, canvas, kl, canvas->height / 2 + 12, kl_tr("Open an image"), DRAW_TEXT_LARGE, DRAW_TITLE);
	draw_centred(app, canvas, kl, canvas->height / 2 + 40, kl_tr("PNG, JPEG and GIF images"), DRAW_TEXT, DRAW_HINT);

	/* The Open button. */
	iv_app_open_button(app, &x, &y, &width, &height);
	iv_canvas_round(canvas, x, y, width, height, height / 2, DRAW_BUTTON);
	label = kl_tr("Open\xe2\x80\xa6");
	label_width = draw_text_width(app, label, DRAW_TEXT);
	draw_text(app, kl, x + (width - label_width) / 2, y + height / 2 + 5, label, DRAW_TEXT, DRAW_BUTTON_TEXT);
}

/* Draws the card of an image that cannot be shown: what went wrong, why, and which file. */
static void
draw_failed(
	struct iv_app *app,
	struct iv_canvas *canvas,
	struct kl_canvas *kl)
{
	const char *heading;
	const char *reason;
	const char *name;
	int heading_width;
	int reason_width;
	int width;
	int height;
	int x;
	int y;

	/* What went wrong and why, in the desktop's language. */
	heading = kl_tr("Can't show this image");
	reason = kl_tr(app->current->reason);
	heading_width = draw_text_width(app, heading, DRAW_TEXT_LARGE - 4U);
	reason_width = draw_text_width(app, reason, DRAW_TEXT);

	/* A card in the middle of the area, wide enough for the words. */
	width = 420;
	if (heading_width + 84 > width)
		width = heading_width + 84;
	if (reason_width + 84 > width)
		width = reason_width + 84;
	if (width > app->area_width - 32)
		width = app->area_width - 32;
	height = 132;
	x = app->area_x + (app->area_width - width) / 2;
	y = app->area_y + (app->area_height - height) / 2;
	iv_canvas_round(canvas, x + 1, y + 3, width, height, 16, DRAW_SHADOW);
	iv_canvas_round(canvas, x, y, width, height, 16, DRAW_CARD);

	/* A warning mark, what went wrong and why. */
	iv_canvas_round(canvas, x + 24, y + 26, 22, 22, 11, DRAW_WARNING);
	draw_text(app, kl, x + 34, y + 43, "!", DRAW_TEXT, 0xffffffffU);
	draw_text(app, kl, x + 60, y + 43, heading, DRAW_TEXT_LARGE - 4U, DRAW_TITLE);
	draw_text(app, kl, x + 60, y + 72, reason, DRAW_TEXT, DRAW_HINT);

	/* The file's name: the part of the path after its last slash. */
	name = strrchr(app->current->path, '/');
	if (name == NULL)
		name = app->current->path;
	else
		name++;

	/* The name under the reason. */
	draw_text(app, kl, x + 60, y + 100, name, DRAW_TEXT_SMALL, DRAW_HINT);
}

/* Draws the chip at the bottom of the area: the image's name, its place, its size and the zoom, fading at its end, or that an image is opening. */
static void
draw_chip(
	struct iv_app *app,
	struct iv_canvas *canvas,
	struct kl_canvas *kl)
{
	char line[IV_NAME_MAX + 96];
	const char *name;
	double opacity;
	uint32_t fill;
	uint32_t ink;
	int loading;
	int width;
	int zoom;
	int x;
	int y;

	/* An image that takes long to come, opened or gone to, is said here, whatever the chip's time. */
	loading = 0;
	if (app->load.use == IV_LOAD_OPEN && app->load.slow)
		loading = 1;
	if (app->wanting && app->wanted_slow)
		loading = 1;

	/* Not shown, or gone. */
	opacity = iv_app_chip_opacity(app);
	if (loading)
		opacity = 1.0;
	if (opacity <= 0.0 || app->current == NULL)
		return;

	/* The file's name. */
	name = strrchr(app->current->path, '/');
	if (name == NULL)
		name = app->current->path;
	else
		name++;

	/* The line: the name, the place in the folder, the size and the zoom (an image that cannot be shown has only its name and place). */
	zoom = (int)floor(app->scale * 100.0 + 0.5);
	if (loading) {
		snprintf(line, sizeof(line), "%s", kl_tr("Opening\xe2\x80\xa6"));
	} else if (app->current->error != 0) {
		snprintf(line, sizeof(line), "%s  \xc2\xb7  %lu / %lu", name, (unsigned long)app->folder.index + 1UL, (unsigned long)app->folder.count);
	} else {
		snprintf(line,
			 sizeof(line),
			 "%s  \xc2\xb7  %lu / %lu  \xc2\xb7  %d \xc3\x97 %d  \xc2\xb7  %d%%",
			 name,
			 (unsigned long)app->folder.index + 1UL,
			 (unsigned long)app->folder.count,
			 app->current->file_width,
			 app->current->file_height,
			 zoom);
	}

	/* A pill as wide as the line, within the area, at its bottom. */
	width = draw_text_width(app, line, DRAW_TEXT_SMALL) + 36;
	if (width > app->area_width - 16)
		width = app->area_width - 16;
	x = app->area_x + (app->area_width - width) / 2;
	y = app->area_y + app->area_height - DRAW_CHIP_HEIGHT - DRAW_CHIP_LIFT;

	/* Light on the glass, dark over the full screen's black. */
	fill = DRAW_CHIP;
	ink = DRAW_CHIP_TEXT;
	if (app->fullscreen) {
		fill = DRAW_CHIP_DARK;
		ink = DRAW_CHIP_TEXT_DARK;
	}

	/* The pill and its line, fading together. */
	fill = draw_fade(fill, opacity);
	ink = draw_fade(ink, opacity);
	iv_canvas_round(canvas, x, y, width, DRAW_CHIP_HEIGHT, DRAW_CHIP_HEIGHT / 2, fill);
	draw_text(app, kl, x + 18, y + 23, line, DRAW_TEXT_SMALL, ink);

	/* Where it is, for the glass under it. */
	app->chip_x = x;
	app->chip_y = y;
	app->chip_width = width;
	app->chip_height = DRAW_CHIP_HEIGHT;
}

/* Draws the message in a card at the top of the area. */
static void
draw_message(
	struct iv_app *app,
	struct iv_canvas *canvas,
	struct kl_canvas *kl)
{
	int width;
	int height;
	int x;
	int y;

	/* A card as wide as the text, within the window. */
	width = draw_text_width(app, app->message, DRAW_TEXT) + 32;
	if (width > canvas->width - 32)
		width = canvas->width - 32;
	height = 40;
	x = (canvas->width - width) / 2;
	y = app->area_y + 16;
	iv_canvas_round(canvas, x + 1, y + 2, width, height, 12, DRAW_SHADOW);
	iv_canvas_round(canvas, x, y, width, height, 12, DRAW_MESSAGE);
	draw_text(app, kl, x + 16, y + 26, app->message, DRAW_TEXT, DRAW_MESSAGE_TEXT);
}

/*
 * Draws the mark in a square of a size at (x, y): its seven layers
 * (userland/desktop/artwork/mark.c), each in its colour of the glass look,
 * as the file manager draws it.  The layers are rendered once for a size
 * and kept.
 */
static void
draw_mark(
	struct iv_canvas *canvas,
	int x,
	int y,
	unsigned pixels)
{
	/*
	 * The layers at the size last drawn (zero before the first); a new
	 * size renders them again.  They live for the program's life.
	 */
	static uint8_t layers[KL_MARK_LAYERS][DRAW_MARK_MAX * DRAW_MARK_MAX];
	static unsigned layers_pixels;
	unsigned layer;

	/* A mark larger than the kept layers is drawn at their largest. */
	if (pixels > DRAW_MARK_MAX)
		pixels = DRAW_MARK_MAX;

	/* A mark of no size draws nothing. */
	if (pixels == 0U)
		return;

	/* The layers at this size. */
	if (layers_pixels != pixels) {
		/* Each layer's coverage at the size. */
		for (layer = 0; layer < KL_MARK_LAYERS; layer++)
			kl_mark_raster(layer, pixels, layers[layer], pixels);

		/* The size the layers are now of. */
		layers_pixels = pixels;
	}

	/* Each layer in its colour. */
	for (layer = 0; layer < KL_MARK_LAYERS; layer++)
		iv_canvas_mask(canvas, x, y, layers[layer], (int)pixels, (int)pixels, kl_mark_colour(KL_MARK_LOOK_GLASS, layer));
}

/* Draws a line of text centred across the canvas. */
static void
draw_centred(
	struct iv_app *app,
	struct iv_canvas *canvas,
	struct kl_canvas *kl,
	int baseline,
	const char *text,
	unsigned pixels,
	uint32_t color)
{
	int width;

	/* Its width decides where it starts. */
	width = draw_text_width(app, text, pixels);
	draw_text(app, kl, (canvas->width - width) / 2, baseline, text, pixels, color);
}

/* Reports how wide a UTF-8 string is in the viewer's font at a pixel size. */
static int
draw_text_width(
	struct iv_app *app,
	const char *text,
	unsigned pixels)
{
	int width;

	/* Nothing to measure without a font. */
	if (app->text == NULL)
		return 0;

	/* Measures the full UTF-8 string with the regular face. */
	width = kl_text_width(app->text, text, strlen(text), pixels, 0);

	/* Reports the measured width in pixels. */
	return width;
}

/* Draws a UTF-8 string onto the frame's text canvas. */
static void
draw_text(
	struct iv_app *app,
	struct kl_canvas *kl,
	int x,
	int baseline,
	const char *text,
	unsigned pixels,
	uint32_t color)
{
	/* Nothing to draw without a font or a canvas wrapper. */
	if (app->text == NULL || kl == NULL)
		return;

	/* Draws the string in the regular face using the given ARGB colour. */
	(void)kl_text_draw(app->text, kl, x, baseline, text, strlen(text), pixels, 0, color);
}

/* Makes a colour as much more transparent as an opacity (0 to 1) says. */
static uint32_t
draw_fade(
	uint32_t color,
	double opacity)
{
	uint32_t alpha;

	/* The colour's alpha scaled. */
	alpha = (uint32_t)((double)(color >> 24) * opacity + 0.5);

	/* Reports the colour with its new alpha. */
	return (alpha << 24) | (color & 0x00ffffffU);
}
