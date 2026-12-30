/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The hint of the start, a line of text over a thin bar that fills, and the
 * unit every size of the menu is measured in.
 *
 * The hint is drawn into a small picture that covers only its own rectangle of
 * the screen, so the loader needs no picture of the whole screen for it.  It
 * uses neither the menu nor the rows of the menu, so it can be linked before
 * the menu is.
 */

#include "bootloader/common/boot-menu-draw.h"

/* The words of the hint. */
#define HINT_WORDS		"Press any key for the start menu"

/* The base width is never less than this. */
#define HINT_BASE_SMALLEST	1185U

/* The greatest screen side the arithmetic takes. */
#define HINT_SIDE_MOST		65535U

/* The smallest size of the hint's text. */
#define HINT_TEXT_SMALLEST	16

/* The room left and right of what is drawn, for the edges of the letters. */
#define HINT_EDGE		2

/* The colours of the hint over a black screen and over the picture. */
#define HINT_INK		0xedf1f6U
#define HINT_BAR		0x2b323dU
#define HINT_FILL		0x7fb2eaU
#define HINT_PICTURE_INK	0x2f394cU
#define HINT_PICTURE_BAR	0xd3d5d9U
#define HINT_PICTURE_FILL	0x2f6fb7U

/* Where the text and the bar of the hint stand on a screen, in its pixels. */
struct hint_layout {
	int pixels;
	int text_left;
	int text_top;
	int text_width;
	int line_height;
	int bar_left;
	int bar_top;
	int bar_width;
	int bar_height;
	int left;
	int right;
};

static void hint_layout_make(uint32_t width, uint32_t height, struct hint_layout *layout);
static size_t hint_length(void);

/*
 * Gives the pixels of a share of the base width.
 *
 * The share is in hundredths of a hundredth, so that 100 is one hundredth of
 * the base width.  The base width is the smaller of the width and the height
 * times 16 / 9, and at least 1,185.
 */
int
zbl_menu_pixels(
	uint32_t width,
	uint32_t height,
	unsigned hundredths)
{
	uint32_t base;
	uint32_t tall;

	/* Holds the sides so that the products stay in 32 bits. */
	if (width > HINT_SIDE_MOST)
		width = HINT_SIDE_MOST;
	if (height > HINT_SIDE_MOST)
		height = HINT_SIDE_MOST;

	/* A wide screen is measured by its height, a tall one by its width. */
	base = width;
	tall = height * 16U / 9U;
	if (tall < base)
		base = tall;
	if (base < HINT_BASE_SMALLEST)
		base = HINT_BASE_SMALLEST;

	/* The share, rounded. */
	return (int)((base * hundredths + 5000U) / 10000U);
}

/*
 * Finds the rectangle of a screen the start hint takes.
 */
void
zbl_menu_hint_box(
	uint32_t width,
	uint32_t height,
	struct zbl_menu_box *box)
{
	struct hint_layout layout;

	/* The box runs from the top of the text to the bottom of the bar. */
	hint_layout_make(width, height, &layout);
	box->left = layout.left;
	box->top = layout.text_top;
	box->width = layout.right - layout.left;
	box->height = layout.bar_top + layout.bar_height - layout.text_top;
}

/*
 * Draws the start hint into a picture of exactly the rectangle that
 * zbl_menu_hint_box() gives, over what the picture holds.
 *
 * The bar is filled from the left by done / whole.
 */
void
zbl_menu_hint_draw(
	struct zbl_canvas *canvas,
	uint32_t width,
	uint32_t height,
	int on_picture,
	unsigned done,
	unsigned whole)
{
	struct hint_layout layout;
	uint32_t ink;
	uint32_t bar;
	uint32_t fill;
	size_t length;
	int baseline;
	int ascent;
	int descent;
	int bar_left;
	int bar_top;
	int filled;
	int clip_left;
	int clip_top;
	int clip_right;
	int clip_bottom;

	/* The colours for the screen behind. */
	ink = HINT_INK;
	bar = HINT_BAR;
	fill = HINT_FILL;
	if (on_picture) {
		ink = HINT_PICTURE_INK;
		bar = HINT_PICTURE_BAR;
		fill = HINT_PICTURE_FILL;
	}

	/* Places the text in the middle of its line and the bar at the bottom. */
	hint_layout_make(width, height, &layout);
	ascent = (zbl_font_regular.ascent * layout.pixels + zbl_font_regular.em / 2) / zbl_font_regular.em;
	descent = (-zbl_font_regular.descent * layout.pixels + zbl_font_regular.em / 2) / zbl_font_regular.em;
	baseline = (layout.line_height - ascent - descent) / 2 + ascent;
	length = hint_length();
	zbl_text_draw(canvas, &zbl_font_regular, layout.pixels, layout.text_left - layout.left, baseline, ink, HINT_WORDS, length);

	/* Draws the whole bar with its ends rounded. */
	bar_left = layout.bar_left - layout.left;
	bar_top = layout.bar_top - layout.text_top;
	zbl_canvas_round(canvas, bar_left, bar_top, layout.bar_width, layout.bar_height, layout.bar_height / 2, bar);

	/* Holds the share done to the whole, small enough for a 32-bit product. */
	if (done > whole)
		done = whole;
	while (whole > 0xffffU) {
		whole >>= 1;
		done >>= 1;
	}

	/* The filled width of the bar. */
	filled = 0;
	if (whole != 0U)
		filled = (int)((unsigned)layout.bar_width * done / whole);
	if (filled == 0)
		return;

	/* Draws the same shape in the fill's colour, cut at the filled width. */
	clip_left = canvas->clip_left;
	clip_top = canvas->clip_top;
	clip_right = canvas->clip_right;
	clip_bottom = canvas->clip_bottom;
	zbl_canvas_clip(canvas, bar_left, bar_top, bar_left + filled, bar_top + layout.bar_height);
	zbl_canvas_round(canvas, bar_left, bar_top, layout.bar_width, layout.bar_height, layout.bar_height / 2, fill);
	zbl_canvas_clip(canvas, clip_left, clip_top, clip_right, clip_bottom);
}

/* Works out where the text and the bar of the hint stand on a screen. */
static void
hint_layout_make(
	uint32_t width,
	uint32_t height,
	struct hint_layout *layout)
{
	size_t length;
	int em;
	int below;
	int between;
	int right;

	/* The text, at least readable and no larger than the face. */
	em = (int)zbl_font_regular.em;
	layout->pixels = zbl_menu_pixels(width, height, 115U);
	if (layout->pixels < HINT_TEXT_SMALLEST)
		layout->pixels = HINT_TEXT_SMALLEST;
	if (layout->pixels > em)
		layout->pixels = em;
	length = hint_length();
	layout->text_width = zbl_text_width(&zbl_font_regular, layout->pixels, HINT_WORDS, length);
	layout->line_height = (layout->pixels * 14 + 5) / 10;

	/* The bar, five shares above the bottom of the screen, in the middle. */
	layout->bar_width = zbl_menu_pixels(width, height, 1200U);
	layout->bar_height = zbl_menu_pixels(width, height, 28U);
	if (layout->bar_height < 2)
		layout->bar_height = 2;
	below = zbl_menu_pixels(width, height, 500U);
	layout->bar_top = (int)height - below - layout->bar_height;
	layout->bar_left = ((int)width - layout->bar_width) / 2;

	/* The text one share above the bar, in the middle. */
	between = zbl_menu_pixels(width, height, 100U);
	layout->text_top = layout->bar_top - between - layout->line_height;
	layout->text_left = ((int)width - layout->text_width) / 2;

	/* The sides of what is drawn, with a little room for the edges of the letters. */
	layout->left = layout->bar_left;
	if (layout->text_left - HINT_EDGE < layout->left)
		layout->left = layout->text_left - HINT_EDGE;
	layout->right = layout->bar_left + layout->bar_width;
	right = layout->text_left + layout->text_width + HINT_EDGE;
	if (right > layout->right)
		layout->right = right;
}

/* The number of bytes of the hint's words. */
static size_t
hint_length(void)
{
	/* The words without their NUL. */
	return sizeof(HINT_WORDS) - 1U;
}
