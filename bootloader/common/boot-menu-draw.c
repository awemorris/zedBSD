/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Drawing the whole screen of the loader menu into a picture in memory.
 *
 * The screen is a panel in the middle of a white picture.  From its top: the
 * title, the line under it, the rows (or the command line), the warning, the
 * settings line, the note and the guide to the keys.  The rows take what the
 * others leave.  When that is too little for four rows, the settings line
 * shrinks and then goes, and after it the warning shrinks to one line.  The
 * rows scroll so that the selected one is in the middle; the position is not
 * kept but found again from the selection at every drawing.
 *
 * All the arithmetic is in integers, the drawing changes nothing of the menu,
 * and nothing here calls the firmware or a C library.
 */

#include "bootloader/common/boot-menu-draw.h"

/* The colours of the screen. */
#define COLOR_GROUND		0xffffffU
#define COLOR_INK		0x1f2835U
#define COLOR_SOFT		0x5d6a80U
#define COLOR_WARNING		0x7a4b00U
#define COLOR_WARNING_GROUND	0xfff2d4U
#define COLOR_LINE_GROUND	0xeef1f5U
#define COLOR_RULE		0xd3d9e1U
#define COLOR_CURSOR		0x2f6fb7U

/* The colours of a row: selected, unusable, and both. */
#define COLOR_SELECTED_GROUND	0x2f6fb7U
#define COLOR_SELECTED_NAME	0xffffffU
#define COLOR_SELECTED_DETAIL	0xe3eefbU
#define COLOR_OFF_NAME		0x868c95U
#define COLOR_OFF_DETAIL	0x8f96a1U
#define COLOR_BOTH_GROUND	0xd3e1f1U
#define COLOR_BOTH_NAME		0x5b6778U
#define COLOR_BOTH_DETAIL	0x6f7a89U

/* The smallest size of any text. */
#define TEXT_SMALLEST		16

/* The base width is never less than this. */
#define BASE_WIDTH_SMALLEST	1185U

/* The greatest screen side the arithmetic takes. */
#define SCREEN_SIDE_MOST	65535U

/* The most bytes of a line that are measured to find where it breaks. */
#define TEXT_MEASURED		1024U

/* The most lines of each block of the screen. */
#define SUB_LINES		2U
#define WARNING_LINES		3U
#define LINE_LINES		4U
#define NOTE_LINES		2U
#define KEY_LINES		2

/* How many items the rows keep room for. */
#define ROWS_KEPT		4

/* The most groups of the key guide. */
#define KEY_GROUPS		5U

/* The sizes of one screen in pixels, all found from its width and height. */
struct draw_sizes {
	/* The panel's inside. */
	int left;
	int width;
	int top;
	int bottom;

	/* The text sizes and line heights of the parts. */
	int title;
	int title_height;
	int sub;
	int sub_height;
	int warning;
	int warning_height;
	int line;
	int line_height;
	int note;
	int note_height;
	int key;
	int key_height;
	int row;
	int row_height;
	int detail;
	int group;
	int group_height;
	int mono;
	int mono_height;

	/* The margins and paddings of the parts. */
	int sub_above;
	int sub_below;
	int above;
	int box_side;
	int box_radius;
	int warning_edge;
	int line_edge;
	int rule;
	int rule_space;
	int key_space;
	int key_between;
	int arrow;
	int arrow_space;

	/* The rows. */
	int item_height;
	int row_side;
	int row_edge;
	int row_radius;
	int row_space;
	int group_left;
	int group_above;
	int group_below;
	int gap;
	int mark;
	int mark_line;
	int mark_radius;
	int mark_dot;
	int bar_space;
	int bar_width;
	int bar_height;
	int cursor_width;
	int cursor_height;
};

/* A text broken into lines: which face, how large, how wide and how many lines at most. */
struct draw_block {
	const struct zbl_font *font;
	const char *text;
	size_t length;
	int pixels;
	int height;
	int width;
	int by_word;
	unsigned most;
};

/* The part of a text that fits a width, with "..." before or after it when the rest is left out. */
struct draw_cut {
	const char *text;
	size_t length;
	int dots_before;
	int dots_after;
	int width;
};

/* One group of the key guide: a key's name, NULL for the two arrows, and what it does. */
struct draw_key {
	const char *name;
	const char *label;
	int name_width;
	int left;
	int row;
};

/* How the screen is laid out: the lines each block got, and where the rows are. */
struct draw_layout {
	unsigned sub_lines;
	unsigned warning_lines;
	unsigned line_lines;
	unsigned note_lines;
	unsigned key_count;
	int key_lines;
	int rows_top;
	int rows_height;
};

/* What the rows of the screen measure together, and where the selected one is. */
struct draw_rows {
	int total;
	int selected_top;
	int selected_height;
};

static void sizes_make(uint32_t width, uint32_t height, struct draw_sizes *sizes);
static int sizes_text(uint32_t width, uint32_t height, unsigned hundredths, const struct zbl_font *font);
static int sizes_line(int pixels, int percent);
static size_t text_length(const char *text);
static size_t text_start_of(const char *text, size_t at, size_t length);
static size_t text_next_of(const char *text, size_t at, size_t length);
static size_t text_fit(const struct zbl_font *font, int pixels, const char *text, size_t length, int width);
static size_t text_fit_end(const struct zbl_font *font, int pixels, const char *text, size_t length, int width);
static size_t text_wrap(const struct draw_block *block, const char *text, size_t length, size_t *shown);
static unsigned block_count(const struct draw_block *block);
static void block_draw(struct zbl_canvas *canvas, const struct draw_block *block, unsigned lines, int left, int top, uint32_t color);
static int text_baseline(const struct zbl_font *font, int pixels, int top, int height);
static void cut_make(const struct zbl_font *font, int pixels, const char *text, size_t length, int width, int at_start, struct draw_cut *cut);
static void cut_draw(struct zbl_canvas *canvas, const struct zbl_font *font, int pixels, int left, int baseline, uint32_t color, const struct draw_cut *cut);
static unsigned keys_make(const struct zbl_menu_page *page, const struct draw_sizes *sizes, struct draw_key *keys, int *lines);
static void keys_draw(struct zbl_canvas *canvas, const struct draw_sizes *sizes, const struct draw_key *keys, unsigned count, int top);
static int row_height(const struct draw_sizes *sizes, enum zbl_menu_row_kind kind);
static void rows_measure(const struct zbl_menu *menu, const struct zbl_menu_page *page, const struct draw_sizes *sizes, struct draw_rows *rows);
static void rows_allocate(const struct draw_sizes *sizes, const struct draw_block *title, const struct draw_rows *rows, int console, struct draw_layout *layout);
static void rows_draw(const struct zbl_menu *menu, const struct zbl_menu_page *page, const struct draw_sizes *sizes, const struct draw_rows *rows, const struct draw_layout *layout, struct zbl_canvas *canvas);
static void row_draw(struct zbl_canvas *canvas, const struct draw_sizes *sizes, const struct zbl_menu_row *row, int top, int selected);
static void item_draw(struct zbl_canvas *canvas, const struct draw_sizes *sizes, const struct zbl_menu_row *row, int top, int selected);
static void mark_draw(struct zbl_canvas *canvas, const struct draw_sizes *sizes, enum zbl_menu_mark mark, int left, int top, uint32_t color);
static void console_draw(const struct zbl_menu *menu, const struct zbl_menu_page *page, const struct draw_sizes *sizes, const struct draw_layout *layout, struct zbl_canvas *canvas);
static void bottom_draw(struct zbl_canvas *canvas, const struct draw_sizes *sizes, const struct draw_layout *layout, const struct draw_block *warning, const struct draw_block *line, const struct draw_block *note, const struct draw_key *keys);
static void block_make(struct draw_block *block, const struct zbl_font *font, int pixels, int height, const char *text, int width, int by_word, unsigned most);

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
	if (width > SCREEN_SIDE_MOST)
		width = SCREEN_SIDE_MOST;
	if (height > SCREEN_SIDE_MOST)
		height = SCREEN_SIDE_MOST;

	/* A wide screen is measured by its height, a tall one by its width. */
	base = width;
	tall = height * 16U / 9U;
	if (tall < base)
		base = tall;
	if (base < BASE_WIDTH_SMALLEST)
		base = BASE_WIDTH_SMALLEST;

	/* The share, rounded. */
	return (int)((base * hundredths + 5000U) / 10000U);
}

/*
 * Draws the menu's whole screen.
 *
 * The picture is at least 640x400.  The menu is only asked for its page and
 * rows and is not changed.
 */
void
zbl_menu_draw(
	const struct zbl_menu *menu,
	struct zbl_canvas *canvas)
{
	struct zbl_menu_page page;
	struct draw_sizes sizes;
	struct draw_block title;
	struct draw_block sub;
	struct draw_block warning;
	struct draw_block line;
	struct draw_block note;
	struct draw_key keys[KEY_GROUPS];
	struct draw_rows rows;
	struct draw_layout layout;
	struct draw_cut cut;
	int baseline;
	int top;

	/* Clears the picture and finds its sizes. */
	zbl_canvas_clip(canvas, 0, 0, (int)canvas->width, (int)canvas->height);
	zbl_canvas_fill(canvas, 0, 0, (int)canvas->width, (int)canvas->height, COLOR_GROUND);
	sizes_make(canvas->width, canvas->height, &sizes);

	/* Takes the words of the screen. */
	zbl_menu_page(menu, &page);
	block_make(&title, &zbl_font_regular, sizes.title, sizes.title_height, page.title, sizes.width, 1, 1U);
	block_make(&sub, &zbl_font_regular, sizes.sub, sizes.sub_height, page.sub, sizes.width, 1, SUB_LINES);
	block_make(&warning, &zbl_font_regular, sizes.warning, sizes.warning_height, page.warning, sizes.width - 2 * sizes.box_side, 1, WARNING_LINES);
	block_make(&line, &zbl_font_mono, sizes.line, sizes.line_height, page.line, sizes.width - 2 * sizes.box_side, 0, LINE_LINES);
	block_make(&note, &zbl_font_regular, sizes.note, sizes.note_height, page.note, sizes.width, 1, NOTE_LINES);

	/* Counts the lines each block wants. */
	layout.sub_lines = block_count(&sub);
	layout.warning_lines = block_count(&warning);
	layout.line_lines = block_count(&line);
	layout.note_lines = block_count(&note);
	layout.key_count = keys_make(&page, &sizes, keys, &layout.key_lines);

	/* Gives the rows their room. */
	rows.total = 0;
	rows.selected_top = 0;
	rows.selected_height = 0;
	if (!page.console)
		rows_measure(menu, &page, &sizes, &rows);
	rows_allocate(&sizes, &title, &rows, page.console, &layout);

	/* Draws the title, cut to the panel. */
	top = sizes.top;
	if (title.length != 0U) {
		cut_make(title.font, title.pixels, title.text, title.length, title.width, 0, &cut);
		baseline = text_baseline(title.font, title.pixels, top, title.height);
		cut_draw(canvas, title.font, title.pixels, sizes.left, baseline, COLOR_INK, &cut);
		top += title.height;
	}

	/* Draws the line under it. */
	if (layout.sub_lines != 0U) {
		top += sizes.sub_above;
		block_draw(canvas, &sub, layout.sub_lines, sizes.left, top, COLOR_SOFT);
	}

	/* Draws the rows, or the command line in their place. */
	if (page.console)
		console_draw(menu, &page, &sizes, &layout, canvas);
	else
		rows_draw(menu, &page, &sizes, &rows, &layout, canvas);

	/* Draws what stands below them. */
	bottom_draw(canvas, &sizes, &layout, &warning, &line, &note, keys);
}

/* Works out every size of a screen from its width and height. */
static void
sizes_make(
	uint32_t width,
	uint32_t height,
	struct draw_sizes *sizes)
{
	int panel_width;
	int panel_left;
	int panel_top;
	int panel_height;
	int room;
	int side;
	int above;
	int below;

	/* The panel: 52 shares wide, in the middle, a margin above and below. */
	panel_width = zbl_menu_pixels(width, height, 5200U);
	room = (int)width - zbl_menu_pixels(width, height, 200U);
	if (panel_width > room)
		panel_width = room;
	panel_top = zbl_menu_pixels(width, height, 400U);
	if (panel_top > (int)height / 14)
		panel_top = (int)height / 14;
	panel_left = ((int)width - panel_width) / 2;
	panel_height = (int)height - 2 * panel_top;

	/* Its inside, after the padding. */
	side = zbl_menu_pixels(width, height, 220U);
	above = zbl_menu_pixels(width, height, 200U);
	below = zbl_menu_pixels(width, height, 130U);
	sizes->left = panel_left + side;
	sizes->width = panel_width - 2 * side;
	sizes->top = panel_top + above;
	sizes->bottom = panel_top + panel_height - below;

	/* The text of the parts and the heights of their lines. */
	sizes->title = sizes_text(width, height, 200U, &zbl_font_regular);
	sizes->title_height = sizes_line(sizes->title, 130);
	sizes->sub = sizes_text(width, height, 110U, &zbl_font_regular);
	sizes->sub_height = sizes_line(sizes->sub, 150);
	sizes->warning = sizes_text(width, height, 110U, &zbl_font_regular);
	sizes->warning_height = sizes_line(sizes->warning, 145);
	sizes->line = sizes_text(width, height, 98U, &zbl_font_mono);
	sizes->line_height = sizes_line(sizes->line, 150);
	sizes->note = sizes_text(width, height, 100U, &zbl_font_regular);
	sizes->note_height = sizes_line(sizes->note, 140);
	sizes->key = sizes_text(width, height, 100U, &zbl_font_regular);
	sizes->key_height = sizes_line(sizes->key, 140);
	sizes->row = sizes_text(width, height, 135U, &zbl_font_regular);
	sizes->row_height = sizes_line(sizes->row, 140);
	sizes->detail = sizes_text(width, height, 105U, &zbl_font_regular);
	sizes->group = sizes_text(width, height, 100U, &zbl_font_regular);
	sizes->group_height = sizes_line(sizes->group, 140);
	sizes->mono = sizes_text(width, height, 110U, &zbl_font_mono);
	sizes->mono_height = sizes_line(sizes->mono, 155);

	/* The margins and paddings of the parts. */
	sizes->sub_above = zbl_menu_pixels(width, height, 30U);
	sizes->sub_below = zbl_menu_pixels(width, height, 100U);
	sizes->above = zbl_menu_pixels(width, height, 70U);
	sizes->box_side = zbl_menu_pixels(width, height, 90U);
	sizes->box_radius = zbl_menu_pixels(width, height, 50U);
	sizes->warning_edge = zbl_menu_pixels(width, height, 50U);
	sizes->line_edge = zbl_menu_pixels(width, height, 60U);
	sizes->rule = zbl_menu_pixels(width, height, 8U);
	if (sizes->rule < 1)
		sizes->rule = 1;
	sizes->rule_space = zbl_menu_pixels(width, height, 80U);
	sizes->key_space = zbl_menu_pixels(width, height, 30U);
	sizes->key_between = zbl_menu_pixels(width, height, 160U);
	sizes->arrow = sizes->key * 3 / 4;
	sizes->arrow_space = sizes->key / 8 + 1;

	/* The rows. */
	sizes->row_side = zbl_menu_pixels(width, height, 90U);
	sizes->row_edge = zbl_menu_pixels(width, height, 42U);
	sizes->row_radius = zbl_menu_pixels(width, height, 60U);
	sizes->row_space = zbl_menu_pixels(width, height, 90U);
	sizes->item_height = sizes->row_height + 2 * sizes->row_edge;
	sizes->group_left = zbl_menu_pixels(width, height, 90U);
	sizes->group_above = zbl_menu_pixels(width, height, 80U);
	sizes->group_below = zbl_menu_pixels(width, height, 30U);
	sizes->gap = zbl_menu_pixels(width, height, 90U);
	sizes->mark = zbl_menu_pixels(width, height, 130U);
	sizes->mark_line = zbl_menu_pixels(width, height, 13U);
	if (sizes->mark_line < 1)
		sizes->mark_line = 1;
	sizes->mark_radius = zbl_menu_pixels(width, height, 30U);
	sizes->mark_dot = zbl_menu_pixels(width, height, 60U);
	sizes->bar_space = zbl_menu_pixels(width, height, 15U);
	sizes->bar_width = zbl_menu_pixels(width, height, 12U);
	if (sizes->bar_width < 1)
		sizes->bar_width = 1;
	sizes->bar_height = zbl_menu_pixels(width, height, 130U);
	sizes->cursor_width = zbl_menu_pixels(width, height, 62U);
	sizes->cursor_height = zbl_menu_pixels(width, height, 120U);
}

/* A text size: the share, at least readable and no larger than the face's em. */
static int
sizes_text(
	uint32_t width,
	uint32_t height,
	unsigned hundredths,
	const struct zbl_font *font)
{
	int pixels;

	/* Holds the share between the smallest text and the face. */
	pixels = zbl_menu_pixels(width, height, hundredths);
	if (pixels < TEXT_SMALLEST)
		pixels = TEXT_SMALLEST;
	if (pixels > (int)font->em)
		pixels = (int)font->em;

	/* The size drawn. */
	return pixels;
}

/* The height of a line of text: a percentage of its size, rounded. */
static int
sizes_line(
	int pixels,
	int percent)
{
	return (pixels * percent + 50) / 100;
}

/* The number of bytes of a text. */
static size_t
text_length(
	const char *text)
{
	size_t length;

	/* Counts to the NUL. */
	length = 0U;
	while (text[length] != '\0')
		length++;

	/* The bytes before it. */
	return length;
}

/* Moves a position back to the start of the character it is in. */
static size_t
text_start_of(
	const char *text,
	size_t at,
	size_t length)
{
	/* A continuation byte belongs to a character that starts before it. */
	while (at > 0U && at < length && ((unsigned char)text[at] & 0xc0U) == 0x80U)
		at--;

	return at;
}

/* Moves a position on to the start of the next character. */
static size_t
text_next_of(
	const char *text,
	size_t at,
	size_t length)
{
	/* A continuation byte belongs to a character that started before. */
	while (at < length && ((unsigned char)text[at] & 0xc0U) == 0x80U)
		at++;

	return at;
}

/* How many bytes from the start of a text fit in a width, never cutting a character. */
static size_t
text_fit(
	const struct zbl_font *font,
	int pixels,
	const char *text,
	size_t length,
	int width)
{
	size_t low;
	size_t high;
	size_t middle;
	size_t end;
	int measured;

	/* A line never needs more than the first part of a long text. */
	if (length > TEXT_MEASURED)
		length = text_start_of(text, TEXT_MEASURED, length);

	/* Halves the range: what fits below, what does not above. */
	low = 0U;
	high = length;
	while (low < high) {
		middle = low + (high - low + 1U) / 2U;
		end = text_start_of(text, middle, length);
		measured = zbl_text_width(font, pixels, text, end);
		if (measured <= width)
			low = middle;
		else
			high = middle - 1U;
	}

	/* The end of the last character that fits. */
	return text_start_of(text, low, length);
}

/* Where the longest end of a text that fits in a width starts. */
static size_t
text_fit_end(
	const struct zbl_font *font,
	int pixels,
	const char *text,
	size_t length,
	int width)
{
	size_t low;
	size_t high;
	size_t middle;
	size_t start;
	int measured;

	/* Halves the range: what does not fit below, what does above. */
	low = 0U;
	high = length;
	while (low < high) {
		middle = low + (high - low) / 2U;
		start = text_next_of(text, middle, length);
		measured = zbl_text_width(font, pixels, text + start, length - start);
		if (measured <= width)
			high = middle;
		else
			low = middle + 1U;
	}

	/* The start of the first character from there. */
	return text_next_of(text, low, length);
}

/*
 * Takes one line of a block from a text: how many bytes it uses up, and how
 * many of them it shows.
 *
 * A word-wrapped text breaks at a blank; a single word too wide for the line,
 * and a character-wrapped text, break between characters.
 */
static size_t
text_wrap(
	const struct draw_block *block,
	const char *text,
	size_t length,
	size_t *shown)
{
	size_t fit;
	size_t blank;
	size_t used;
	uint32_t character;

	/* All of it fits on the line. */
	fit = text_fit(block->font, block->pixels, text, length, block->width);
	if (fit >= length) {
		*shown = length;
		return length;
	}

	/* Breaks at the last blank that leaves a word on the line. */
	if (block->by_word) {
		blank = fit;
		while (blank > 0U && text[blank] != ' ')
			blank--;

		/* The blanks at the break are used up and not shown. */
		if (blank != 0U) {
			used = blank;
			while (used < length && text[used] == ' ')
				used++;
			while (blank > 0U && text[blank - 1U] == ' ')
				blank--;
			*shown = blank;
			return used;
		}
	}

	/* A line too narrow for one character still takes one. */
	if (fit == 0U)
		fit = zbl_font_decode(text, length, &character);
	*shown = fit;

	/* Reports the characters taken. */
	return fit;
}

/* How many lines a block's text takes, up to the most the block may. */
static unsigned
block_count(
	const struct draw_block *block)
{
	size_t offset;
	size_t shown;
	unsigned lines;

	/* Takes line after line until the text or the room ends. */
	offset = 0U;
	lines = 0U;
	while (offset < block->length && lines < block->most) {
		offset += text_wrap(block, block->text + offset, block->length - offset, &shown);
		lines++;
	}

	/* The lines taken. */
	return lines;
}

/* Draws the first lines of a block; the last ends in "..." when text is left over. */
static void
block_draw(
	struct zbl_canvas *canvas,
	const struct draw_block *block,
	unsigned lines,
	int left,
	int top,
	uint32_t color)
{
	struct draw_cut cut;
	size_t offset;
	size_t used;
	size_t shown;
	unsigned line;
	int baseline;

	/* Draws line by line where the text goes. */
	offset = 0U;
	for (line = 0U; line < lines; line++) {
		used = text_wrap(block, block->text + offset, block->length - offset, &shown);
		cut.text = block->text + offset;
		cut.length = shown;
		cut.dots_before = 0;
		cut.dots_after = 0;

		/* The last line the block has room for takes the rest, cut with "...". */
		if (line + 1U == lines && offset + used < block->length)
			cut_make(block->font, block->pixels, block->text + offset, block->length - offset, block->width, 0, &cut);

		/* Draws the line in the middle of its height. */
		baseline = text_baseline(block->font, block->pixels, top + (int)line * block->height, block->height);
		cut_draw(canvas, block->font, block->pixels, left, baseline, color, &cut);
		offset += used;
	}
}

/* The baseline that puts a face's text in the middle of a height. */
static int
text_baseline(
	const struct zbl_font *font,
	int pixels,
	int top,
	int height)
{
	int ascent;
	int descent;

	/* The face's measures at the size drawn; the descent is negative in the face. */
	ascent = (font->ascent * pixels + font->em / 2) / font->em;
	descent = (-font->descent * pixels + font->em / 2) / font->em;

	/* Half of what the text leaves above it, then the ascent. */
	return top + (height - ascent - descent) / 2 + ascent;
}

/* Finds the part of a text that fits in a width, at its start or at its end. */
static void
cut_make(
	const struct zbl_font *font,
	int pixels,
	const char *text,
	size_t length,
	int width,
	int at_start,
	struct draw_cut *cut)
{
	size_t kept;
	size_t start;
	int dots;
	int measured;

	/* A text that fits is shown whole. */
	cut->text = text;
	cut->length = length;
	cut->dots_before = 0;
	cut->dots_after = 0;
	cut->width = zbl_text_width(font, pixels, text, length);
	if (cut->width <= width)
		return;

	/* A width with no room for the dots shows nothing. */
	dots = zbl_text_width(font, pixels, "...", 3U);
	if (dots > width) {
		cut->length = 0U;
		cut->width = 0;
		return;
	}

	/* The end of the text is kept, the dots before it. */
	if (at_start) {
		start = text_fit_end(font, pixels, text, length, width - dots);
		cut->text = text + start;
		cut->length = length - start;
		cut->dots_before = 1;
		measured = zbl_text_width(font, pixels, cut->text, cut->length);
		cut->width = dots + measured;
		return;
	}

	/* The start of the text is kept, the dots after it. */
	kept = text_fit(font, pixels, text, length, width - dots);
	while (kept > 0U && text[kept - 1U] == ' ')
		kept--;
	cut->length = kept;
	cut->dots_after = 1;
	measured = zbl_text_width(font, pixels, text, kept);
	cut->width = measured + dots;
}

/* Draws a cut text with its dots. */
static void
cut_draw(
	struct zbl_canvas *canvas,
	const struct zbl_font *font,
	int pixels,
	int left,
	int baseline,
	uint32_t color,
	const struct draw_cut *cut)
{
	/* The dots that stand for the start. */
	if (cut->dots_before)
		left = zbl_text_draw(canvas, font, pixels, left, baseline, color, "...", 3U);

	/* The text kept. */
	if (cut->length != 0U)
		left = zbl_text_draw(canvas, font, pixels, left, baseline, color, cut->text, cut->length);

	/* The dots that stand for the end. */
	if (cut->dots_after)
		zbl_text_draw(canvas, font, pixels, left, baseline, color, "...", 3U);
}

/*
 * Lists the groups of the key guide for a page and places them in at most two
 * lines; a group goes to the next line whole.
 */
static unsigned
keys_make(
	const struct zbl_menu_page *page,
	const struct draw_sizes *sizes,
	struct draw_key *keys,
	int *lines)
{
	unsigned count;
	unsigned index;
	int name_length;
	int label_length;
	int width;
	int across;
	int row;

	/* The command line has its own keys. */
	count = 0U;
	if (page->console) {
		keys[count].name = "Enter";
		keys[count].label = "run";
		count++;
		keys[count].name = "Esc";
		keys[count].label = "back to the menu";
		count++;
	} else {
		keys[count].name = NULL;
		keys[count].label = "move";
		count++;
		keys[count].name = "Enter";
		keys[count].label = page->enter;
		count++;
		if (page->space[0] != '\0') {
			keys[count].name = "Space";
			keys[count].label = page->space;
			count++;
		}
		if (page->narrows) {
			keys[count].name = "A-Z";
			keys[count].label = "narrow";
			count++;
		}
		keys[count].name = "Esc";
		keys[count].label = "back";
		count++;
	}

	/* Places each group after the one before, on a new line when it does not fit. */
	across = 0;
	row = 0;
	for (index = 0U; index < count; index++) {
		keys[index].name_width = 2 * sizes->arrow + sizes->arrow_space;
		if (keys[index].name != NULL) {
			name_length = (int)text_length(keys[index].name);
			keys[index].name_width = zbl_text_width(&zbl_font_bold, sizes->key, keys[index].name, (size_t)name_length);
		}
		label_length = (int)text_length(keys[index].label);
		width = keys[index].name_width + sizes->key_space;
		width += zbl_text_width(&zbl_font_regular, sizes->key, keys[index].label, (size_t)label_length);
		if (across != 0 && across + width > sizes->width) {
			row++;
			across = 0;
		}
		keys[index].left = across;
		keys[index].row = row;
		across += width + sizes->key_between;
	}

	/* The guide is at most two lines; groups past them are left out. */
	*lines = row + 1;
	if (*lines > KEY_LINES)
		*lines = KEY_LINES;

	/* The groups listed. */
	return count;
}

/* Draws the key guide's groups from a top. */
static void
keys_draw(
	struct zbl_canvas *canvas,
	const struct draw_sizes *sizes,
	const struct draw_key *keys,
	unsigned count,
	int top)
{
	const struct draw_key *key;
	size_t length;
	unsigned index;
	int left;
	int line_top;
	int baseline;
	int arrow_top;

	/* Draws each group on its line. */
	for (index = 0U; index < count; index++) {
		key = &keys[index];
		if (key->row >= KEY_LINES)
			continue;
		left = sizes->left + key->left;
		line_top = top + key->row * sizes->key_height;
		baseline = text_baseline(&zbl_font_regular, sizes->key, line_top, sizes->key_height);

		/* The name of the key, or the up and down arrows. */
		if (key->name == NULL) {
			arrow_top = line_top + (sizes->key_height - sizes->arrow) / 2;
			zbl_canvas_arrow(canvas, left, arrow_top, sizes->arrow, ZBL_CANVAS_UP, COLOR_INK);
			zbl_canvas_arrow(canvas, left + sizes->arrow + sizes->arrow_space, arrow_top, sizes->arrow, ZBL_CANVAS_DOWN, COLOR_INK);
		} else {
			length = text_length(key->name);
			zbl_text_draw(canvas, &zbl_font_bold, sizes->key, left, baseline, COLOR_INK, key->name, length);
		}

		/* What the key does. */
		length = text_length(key->label);
		zbl_text_draw(canvas, &zbl_font_regular, sizes->key, left + key->name_width + sizes->key_space, baseline, COLOR_SOFT, key->label, length);
	}
}

/* The height a row of a kind takes. */
static int
row_height(
	const struct draw_sizes *sizes,
	enum zbl_menu_row_kind kind)
{
	/* Items and the typed row are as tall as each other. */
	switch (kind) {
	case ZBL_MENU_ROW_ITEM:
	case ZBL_MENU_ROW_TYPED:
		return sizes->item_height;
	case ZBL_MENU_ROW_GAP:
		return sizes->gap;
	default:
		break;
	}

	/* A group line, with its margins. */
	return sizes->group_above + sizes->group_height + sizes->group_below;
}

/* Adds up the heights of all the rows and finds the selected one. */
static void
rows_measure(
	const struct zbl_menu *menu,
	const struct zbl_menu_page *page,
	const struct draw_sizes *sizes,
	struct draw_rows *rows)
{
	struct zbl_menu_row row;
	size_t index;
	int height;

	/* Words each row for its kind, which sets its height. */
	for (index = 0U; index < page->rows; index++) {
		zbl_menu_row(menu, index, &row);
		height = row_height(sizes, row.kind);
		if (index == page->selected) {
			rows->selected_top = rows->total;
			rows->selected_height = height;
		}
		rows->total += height;
	}
}

/*
 * Gives the rows what the other parts leave.
 *
 * When that is less than four items (or all the rows), the settings line
 * loses lines and then goes, and then the warning shrinks to one line.
 */
static void
rows_allocate(
	const struct draw_sizes *sizes,
	const struct draw_block *title,
	const struct draw_rows *rows,
	int console,
	struct draw_layout *layout)
{
	int above;
	int below;
	int keys;
	int need;
	int height;

	/* What stands above the rows. */
	above = 0;
	if (title->length != 0U)
		above += title->height;
	if (layout->sub_lines != 0U)
		above += sizes->sub_above + (int)layout->sub_lines * sizes->sub_height + sizes->sub_below;
	layout->rows_top = sizes->top + above;

	/* The key guide is always there. */
	keys = 2 * sizes->rule_space + sizes->rule + layout->key_lines * sizes->key_height;

	/* The room the rows keep: four items, or all of them when they are fewer. */
	need = ROWS_KEPT * sizes->item_height;
	if (!console && rows->total < need)
		need = rows->total;

	/* Takes lines from the other parts while the rows have less than that. */
	for (;;) {
		below = keys;
		if (layout->warning_lines != 0U)
			below += sizes->above + 2 * sizes->warning_edge + (int)layout->warning_lines * sizes->warning_height;
		if (layout->line_lines != 0U)
			below += sizes->above + 2 * sizes->line_edge + (int)layout->line_lines * sizes->line_height;
		if (layout->note_lines != 0U)
			below += sizes->above + (int)layout->note_lines * sizes->note_height;
		height = sizes->bottom - layout->rows_top - below;
		if (height >= need)
			break;

		/* The settings line first, then the warning. */
		if (layout->line_lines != 0U) {
			layout->line_lines--;
		} else if (layout->warning_lines > 1U) {
			layout->warning_lines = 1U;
		} else {
			break;
		}
	}

	/* What is left, if anything is. */
	if (height < 0)
		height = 0;
	layout->rows_height = height;
}

/* Draws the rows that show, scrolled so that the selected one is in the middle. */
static void
rows_draw(
	const struct zbl_menu *menu,
	const struct zbl_menu_page *page,
	const struct draw_sizes *sizes,
	const struct draw_rows *rows,
	const struct draw_layout *layout,
	struct zbl_canvas *canvas)
{
	struct zbl_menu_row row;
	size_t index;
	int bottom;
	int offset;
	int top;
	int height;
	int selected;

	/* Scrolls only when the rows do not fit, and stops at both ends. */
	offset = 0;
	if (rows->total > layout->rows_height && rows->selected_height != 0) {
		offset = rows->selected_top + rows->selected_height / 2 - layout->rows_height / 2;
		if (offset > rows->total - layout->rows_height)
			offset = rows->total - layout->rows_height;
		if (offset < 0)
			offset = 0;
	}

	/* The rows stay inside their frame; one at an edge is cut by it. */
	bottom = layout->rows_top + layout->rows_height;
	zbl_canvas_clip(canvas, sizes->left, layout->rows_top, sizes->left + sizes->width, bottom);

	/* Draws each row that reaches into the frame. */
	top = layout->rows_top - offset;
	for (index = 0U; index < page->rows && top < bottom; index++) {
		zbl_menu_row(menu, index, &row);
		height = row_height(sizes, row.kind);
		if (top + height > layout->rows_top) {
			selected = 0;
			if (index == page->selected)
				selected = 1;
			row_draw(canvas, sizes, &row, top, selected);
		}
		top += height;
	}

	/* Draws on the whole picture again. */
	zbl_canvas_clip(canvas, 0, 0, (int)canvas->width, (int)canvas->height);
}

/* Draws one row by its kind. */
static void
row_draw(
	struct zbl_canvas *canvas,
	const struct draw_sizes *sizes,
	const struct zbl_menu_row *row,
	int top,
	int selected)
{
	struct draw_cut cut;
	size_t length;
	int baseline;

	/* A gap is empty space. */
	if (row->kind == ZBL_MENU_ROW_GAP)
		return;

	/* Items and the typed row can be selected. */
	if (row->kind == ZBL_MENU_ROW_ITEM || row->kind == ZBL_MENU_ROW_TYPED) {
		item_draw(canvas, sizes, row, top, selected);
		return;
	}

	/* A group line names what follows. */
	length = text_length(row->name);
	cut_make(&zbl_font_regular, sizes->group, row->name, length, sizes->width - sizes->group_left, 0, &cut);
	baseline = text_baseline(&zbl_font_regular, sizes->group, top + sizes->group_above, sizes->group_height);
	cut_draw(canvas, &zbl_font_regular, sizes->group, sizes->left + sizes->group_left, baseline, COLOR_SOFT, &cut);
}

/*
 * Draws an item or the typed row: the mark, the name and the text at the
 * right.
 *
 * When the name and the right text do not both fit, the right one gets half of
 * the row, and more when the name is short; the one that does not fit ends in
 * "...", except the typed row, which keeps its end.
 */
static void
item_draw(
	struct zbl_canvas *canvas,
	const struct draw_sizes *sizes,
	const struct zbl_menu_row *row,
	int top,
	int selected)
{
	struct draw_cut name;
	struct draw_cut detail;
	uint32_t name_color;
	uint32_t detail_color;
	uint32_t ground;
	size_t name_length;
	size_t detail_length;
	int left;
	int end;
	int typed;
	int sides;
	int extra;
	int name_width;
	int detail_width;
	int detail_room;
	int name_room;
	int spare;
	int text_left;
	int text_right;
	int baseline;
	int arrow_top;

	/* The colours of the row's state. */
	ground = COLOR_SELECTED_GROUND;
	name_color = COLOR_INK;
	detail_color = COLOR_SOFT;
	if (selected && row->off) {
		ground = COLOR_BOTH_GROUND;
		name_color = COLOR_BOTH_NAME;
		detail_color = COLOR_BOTH_DETAIL;
	} else if (selected) {
		name_color = COLOR_SELECTED_NAME;
		detail_color = COLOR_SELECTED_DETAIL;
	} else if (row->off) {
		name_color = COLOR_OFF_NAME;
		detail_color = COLOR_OFF_DETAIL;
	}

	/* The selected row stands on its own ground. */
	if (selected)
		zbl_canvas_round(canvas, sizes->left, top, sizes->width, sizes->item_height, sizes->row_radius, ground);

	/* The mark before the name. */
	left = sizes->left + sizes->row_side;
	end = sizes->left + sizes->width - sizes->row_side;
	if (row->mark != ZBL_MENU_MARK_NONE) {
		mark_draw(canvas, sizes, row->mark, left, top + (sizes->item_height - sizes->mark) / 2, name_color);
		left += sizes->mark + sizes->row_space;
	}

	/* How wide the two texts want to be: the typed row's bar belongs to its name. */
	typed = 0;
	extra = 0;
	if (row->kind == ZBL_MENU_ROW_TYPED) {
		typed = 1;
		extra = sizes->bar_space + sizes->bar_width;
	}
	sides = 0;
	if (row->turns)
		sides = 2 * (sizes->arrow + sizes->arrow_space);
	name_length = text_length(row->name);
	detail_length = text_length(row->detail);
	name_width = zbl_text_width(&zbl_font_regular, sizes->row, row->name, name_length) + extra;
	detail_width = 0;
	if (detail_length != 0U || row->turns)
		detail_width = zbl_text_width(&zbl_font_regular, sizes->detail, row->detail, detail_length) + sides;

	/* Shares the row between them. */
	name_room = end - left;
	detail_room = 0;
	if (detail_width != 0) {
		detail_room = detail_width;
		if (name_width + sizes->row_space + detail_width > end - left) {
			detail_room = (sizes->width - 2 * sizes->row_side) / 2;
			spare = end - left - sizes->row_space - name_width;
			if (spare > detail_room)
				detail_room = spare;
			if (detail_room > detail_width)
				detail_room = detail_width;
		}
		name_room = end - left - sizes->row_space - detail_room;
	}

	/* Draws the name. */
	cut_make(&zbl_font_regular, sizes->row, row->name, name_length, name_room - extra, typed, &name);
	baseline = text_baseline(&zbl_font_regular, sizes->row, top, sizes->item_height);
	cut_draw(canvas, &zbl_font_regular, sizes->row, left, baseline, name_color, &name);

	/* The bar where the typing goes. */
	if (typed)
		zbl_canvas_fill(canvas, left + name.width + sizes->bar_space, top + (sizes->item_height - sizes->bar_height) / 2, sizes->bar_width, sizes->bar_height, name_color);

	/* Draws the right text, between the arrows of a row that turns. */
	if (detail_room == 0)
		return;
	cut_make(&zbl_font_regular, sizes->detail, row->detail, detail_length, detail_room - sides, 0, &detail);
	text_right = end;
	if (row->turns)
		text_right = end - sizes->arrow - sizes->arrow_space;
	text_left = text_right - detail.width;
	baseline = text_baseline(&zbl_font_regular, sizes->detail, top, sizes->item_height);
	cut_draw(canvas, &zbl_font_regular, sizes->detail, text_left, baseline, detail_color, &detail);
	if (!row->turns)
		return;

	/* The arrows that the left and right keys stand for. */
	arrow_top = top + (sizes->item_height - sizes->arrow) / 2;
	zbl_canvas_arrow(canvas, text_left - sizes->arrow_space - sizes->arrow, arrow_top, sizes->arrow, ZBL_CANVAS_LEFT, detail_color);
	zbl_canvas_arrow(canvas, end - sizes->arrow, arrow_top, sizes->arrow, ZBL_CANVAS_RIGHT, detail_color);
}

/* Draws the check box or the radio circle before a name. */
static void
mark_draw(
	struct zbl_canvas *canvas,
	const struct draw_sizes *sizes,
	enum zbl_menu_mark mark,
	int left,
	int top,
	uint32_t color)
{
	int size;
	int line;
	int inset;
	int dot;

	/* The side of the square and the thickness of its frame. */
	size = sizes->mark;
	line = sizes->mark_line;
	inset = (size - sizes->mark_dot) / 2;
	dot = sizes->mark_dot;

	/* Each mark is its frame, with the mark inside when it is on. */
	switch (mark) {
	case ZBL_MENU_MARK_CHECK_OFF:
	case ZBL_MENU_MARK_CHECK_ON:
		zbl_canvas_frame(canvas, left, top, size, size, sizes->mark_radius, line, color);
		if (mark == ZBL_MENU_MARK_CHECK_ON)
			zbl_canvas_check(canvas, left + line, top + line, size - 2 * line, color);
		break;
	case ZBL_MENU_MARK_RADIO_OFF:
	case ZBL_MENU_MARK_RADIO_ON:
		zbl_canvas_frame(canvas, left, top, size, size, size / 2, line, color);
		if (mark == ZBL_MENU_MARK_RADIO_ON)
			zbl_canvas_round(canvas, left + inset, top + inset, dot, dot, dot / 2, color);
		break;
	default:
		break;
	}
}

/*
 * Draws the command line in the place of the rows: the lines from the bottom
 * up, the typed one last with its cursor.
 *
 * A line that does not fit whole is left out, but the typed line shows its
 * end.
 */
static void
console_draw(
	const struct zbl_menu *menu,
	const struct zbl_menu_page *page,
	const struct draw_sizes *sizes,
	const struct draw_layout *layout,
	struct zbl_canvas *canvas)
{
	struct draw_block block;
	struct draw_cut cut;
	struct zbl_menu_row row;
	size_t offset;
	size_t used;
	size_t shown;
	size_t index;
	int lines;
	int first;
	int fits;
	int line;
	int bottom;
	int top;
	int baseline;
	int typed;
	int cursor_left;
	int cursor_line;

	/* The lines stay inside the rows' frame. */
	bottom = layout->rows_top + layout->rows_height;
	zbl_canvas_clip(canvas, sizes->left, layout->rows_top, sizes->left + sizes->width, bottom);

	/* Takes the rows from the last one up while there is room. */
	top = bottom;
	for (index = page->rows; index > 0U; index--) {
		zbl_menu_row(menu, index - 1U, &row);
		typed = 0;
		if (row.kind == ZBL_MENU_ROW_TYPED)
			typed = 1;
		block_make(&block, &zbl_font_mono, sizes->mono, sizes->mono_height, row.name, sizes->width, 0, 0U);

		/* Counts the lines of the row; an empty one is still a line. */
		lines = 0;
		offset = 0U;
		shown = 0U;
		cursor_left = 0;
		do {
			used = text_wrap(&block, block.text + offset, block.length - offset, &shown);
			cursor_left = zbl_text_width(&zbl_font_mono, sizes->mono, block.text + offset, shown);
			offset += used;
			lines++;
		} while (offset < block.length);

		/* A cursor that does not fit after the text goes on a line of its own. */
		cursor_line = lines - 1;
		if (typed && cursor_left + sizes->cursor_width > sizes->width) {
			cursor_left = 0;
			cursor_line = lines;
			lines++;
		}

		/* A row that does not fit whole is left out, except the typed one. */
		fits = (top - layout->rows_top) / sizes->mono_height;
		first = 0;
		if (lines > fits) {
			if (!typed || fits == 0)
				break;
			first = lines - fits;
		}
		top -= (lines - first) * sizes->mono_height;

		/* Draws the lines from the first one that shows. */
		offset = 0U;
		for (line = 0; line < lines; line++) {
			used = text_wrap(&block, block.text + offset, block.length - offset, &shown);
			if (line >= first) {
				cut.text = block.text + offset;
				cut.length = shown;
				cut.dots_before = 0;
				cut.dots_after = 0;
				baseline = text_baseline(&zbl_font_mono, sizes->mono, top + (line - first) * sizes->mono_height, sizes->mono_height);
				cut_draw(canvas, &zbl_font_mono, sizes->mono, sizes->left, baseline, COLOR_INK, &cut);
			}
			offset += used;
		}

		/* The cursor stands after what was typed. */
		if (typed)
			zbl_canvas_fill(canvas,
					sizes->left + cursor_left,
					top + (cursor_line - first) * sizes->mono_height + (sizes->mono_height - sizes->cursor_height) / 2,
					sizes->cursor_width,
					sizes->cursor_height,
					COLOR_CURSOR);
	}

	/* Draws on the whole picture again. */
	zbl_canvas_clip(canvas, 0, 0, (int)canvas->width, (int)canvas->height);
}

/* Draws the warning, the settings line, the note and the key guide below the rows. */
static void
bottom_draw(
	struct zbl_canvas *canvas,
	const struct draw_sizes *sizes,
	const struct draw_layout *layout,
	const struct draw_block *warning,
	const struct draw_block *line,
	const struct draw_block *note,
	const struct draw_key *keys)
{
	int top;
	int height;

	top = layout->rows_top + layout->rows_height;

	/* The warning on its own ground. */
	if (layout->warning_lines != 0U) {
		top += sizes->above;
		height = 2 * sizes->warning_edge + (int)layout->warning_lines * warning->height;
		zbl_canvas_round(canvas, sizes->left, top, sizes->width, height, sizes->box_radius, COLOR_WARNING_GROUND);
		block_draw(canvas, warning, layout->warning_lines, sizes->left + sizes->box_side, top + sizes->warning_edge, COLOR_WARNING);
		top += height;
	}

	/* The settings line on its own ground. */
	if (layout->line_lines != 0U) {
		top += sizes->above;
		height = 2 * sizes->line_edge + (int)layout->line_lines * line->height;
		zbl_canvas_round(canvas, sizes->left, top, sizes->width, height, sizes->box_radius, COLOR_LINE_GROUND);
		block_draw(canvas, line, layout->line_lines, sizes->left + sizes->box_side, top + sizes->line_edge, COLOR_INK);
		top += height;
	}

	/* The note. */
	if (layout->note_lines != 0U) {
		top += sizes->above;
		block_draw(canvas, note, layout->note_lines, sizes->left, top, COLOR_SOFT);
		top += (int)layout->note_lines * note->height;
	}

	/* A rule, then the key guide. */
	top += sizes->rule_space;
	zbl_canvas_fill(canvas, sizes->left, top, sizes->width, sizes->rule, COLOR_RULE);
	top += sizes->rule + sizes->rule_space;
	keys_draw(canvas, sizes, keys, layout->key_count, top);
}

/* Sets up a block of text; most is 0 for a text whose lines are counted by the caller. */
static void
block_make(
	struct draw_block *block,
	const struct zbl_font *font,
	int pixels,
	int height,
	const char *text,
	int width,
	int by_word,
	unsigned most)
{
	/* A page text that is not there is an empty one. */
	if (text == NULL)
		text = "";

	/* Keeps the block's parts one by one. */
	block->font = font;
	block->text = text;
	block->length = text_length(text);
	block->pixels = pixels;
	block->height = height;
	block->width = width;
	block->by_word = by_word;
	block->most = most;
}
