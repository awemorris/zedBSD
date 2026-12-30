/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the loader's text screen: the grid it lays on a screen, the
 * drawing of one row with its cursor and its part of the mark, and the mark's
 * table against the layers of userland/desktop/artwork/mark.c.
 *
 * The expected values are written out here or worked out from the form of the
 * screen, not taken from the code under test.  With a directory as its one
 * argument the test also writes pictures of two screens there as PPM files.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bootloader/common/boot-mark.h"
#include "bootloader/common/gallant-font.h"
#include "bootloader/common/text-screen.h"
#include "userland/desktop/artwork/mark.h"

/* The colours of the screen. */
#define BACKGROUND	0xffffffU
#define INK		0x10141cU

/* The pixels kept around a row's picture to see that nothing is written past it. */
#define GUARD		64U

/* The value of the guard pixels. */
#define GUARD_VALUE	0x5a5a5a5aU

/* The widest and tallest picture of one row: 80 columns at twice the size. */
#define ROW_WIDTH	(80U * 12U * 2U)
#define ROW_HEIGHT	(22U * 2U)

/* How far a colour of the mark's table may be from the composite of its layers. */
#define MARK_NEAR	3

/* A screen size and the grid it must have. */
struct grid_case {
	uint32_t width;
	uint32_t height;
	unsigned scale;
	unsigned columns;
	unsigned rows;
	int left;
	int top;
};

/* One row's picture with its guard rows around it. */
struct picture {
	uint32_t memory[GUARD + ROW_WIDTH * ROW_HEIGHT + GUARD];
	struct zbl_canvas canvas;
};

/* The failures of the run. */
static unsigned failures;

static const struct grid_case grids[] = {
	{ 640U, 480U, 1U, 53U, 21U, 2, 9 },
	{ 1366U, 768U, 1U, 80U, 34U, 203, 10 },
	{ 1920U, 1080U, 1U, 80U, 34U, 480, 166 },
	{ 1920U, 1200U, 1U, 80U, 34U, 480, 226 },
	{ 2560U, 1440U, 2U, 80U, 32U, 320, 16 },
	{ 2880U, 1800U, 2U, 80U, 34U, 480, 152 },
	{ 3840U, 2160U, 2U, 80U, 34U, 960, 332 }
};

/* The rows of the character A, the leftmost pixel first. */
static const char *const glyph_capital_a[22] = {
	"............",
	"............",
	".....**.....",
	".....**.....",
	"....*.**....",
	"....*.**....",
	"....*..*....",
	"...*...**...",
	"...*...**...",
	"...*....*...",
	"..********..",
	"..*.....**..",
	"..*......*..",
	".*.......**.",
	".*.......**.",
	"***.....****",
	"............",
	"............",
	"............",
	"............",
	"............",
	"............"
};

/* The rows of the character g. */
static const char *const glyph_small_g[22] = {
	"............",
	"............",
	"............",
	"............",
	"............",
	"............",
	"...*****..*.",
	"..**...****.",
	".**.....**..",
	".**.....**..",
	".**.....**..",
	"..**...**...",
	"..******....",
	".**.........",
	".*********..",
	"..*********.",
	"..*......**.",
	".*........*.",
	".*........*.",
	".*********..",
	"..*******...",
	"............"
};

/* The pictures the checks draw into. */
static struct picture first_picture;
static struct picture second_picture;

/* Records one result. */
static void
check(
	int good,
	const char *what)
{
	if (!good) {
		failures++;
		printf("FAIL: %s\n", what);
	}
}

/* Draws one row into a fresh picture of the layout's size. */
static void
draw(
	struct picture *picture,
	const struct zbl_text_layout *layout,
	const char *text,
	size_t length,
	int cursor,
	int mark_row)
{
	uint32_t width;
	uint32_t height;
	size_t index;

	/* The guard everywhere, then a picture of exactly the row's size past the first guard. */
	for (index = 0U; index < sizeof(picture->memory) / sizeof(picture->memory[0]); index++)
		picture->memory[index] = GUARD_VALUE;
	width = layout->columns * 12U * layout->scale;
	height = 22U * layout->scale;
	zbl_canvas_init(&picture->canvas, picture->memory + GUARD, width, height, width);
	zbl_text_row_draw(&picture->canvas, layout, text, length, cursor, mark_row);

	/* Nothing before the picture and nothing after it was written. */
	for (index = 0U; index < GUARD; index++) {
		check(picture->memory[index] == GUARD_VALUE, "a pixel before the row's picture was written");
		check(picture->memory[GUARD + (size_t)width * height + index] == GUARD_VALUE, "a pixel after the row's picture was written");
	}
}

/* Reports the pixel at x, y of a drawn picture. */
static uint32_t
point(
	const struct picture *picture,
	unsigned x,
	unsigned y)
{
	return picture->canvas.pixels[(size_t)y * picture->canvas.stride + x];
}

/* Reports whether two drawn pictures of one size hold the same pixels. */
static int
same(
	const struct picture *first,
	const struct picture *second)
{
	size_t bytes;

	bytes = (size_t)first->canvas.width * first->canvas.height * sizeof(uint32_t);
	return first->canvas.width == second->canvas.width &&
	    first->canvas.height == second->canvas.height &&
	    memcmp(first->canvas.pixels, second->canvas.pixels, bytes) == 0;
}

/* The grid of every screen size. */
static void
check_grids(
	void)
{
	struct zbl_text_layout layout;
	const struct grid_case *grid;
	char what[128];
	size_t index;

	for (index = 0U; index < sizeof(grids) / sizeof(grids[0]); index++) {
		grid = &grids[index];
		zbl_text_layout_make(&layout, grid->width, grid->height);
		snprintf(what, sizeof(what), "grid %ux%u: got s=%u %ux%u at %d,%d", (unsigned)grid->width, (unsigned)grid->height,
		    layout.scale, layout.columns, layout.rows, layout.left, layout.top);
		check(layout.scale == grid->scale && layout.columns == grid->columns && layout.rows == grid->rows &&
		    layout.left == grid->left && layout.top == grid->top, what);
	}
}

/* Reports whether the first cell of a picture at once the size shows the rows. */
static int
cell_shows(
	const struct picture *picture,
	const char *const *rows)
{
	unsigned x;
	unsigned y;
	uint32_t wanted;

	for (y = 0U; y < 22U; y++) {
		for (x = 0U; x < 12U; x++) {
			wanted = rows[y][x] == '*' ? INK : BACKGROUND;
			if (point(picture, x, y) != wanted)
				return 0;
		}
	}
	return 1;
}

/* The characters: two written out, and the ones the font does not hold. */
static void
check_characters(
	void)
{
	static const char unknown[] = { 0x01, 0x1f, 0x7f, (char)0x80, (char)0xff, 0x00, '\n' };
	struct zbl_text_layout layout;
	size_t index;

	zbl_text_layout_make(&layout, 1366U, 768U);
	draw(&first_picture, &layout, "A", 1U, ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK);
	check(cell_shows(&first_picture, glyph_capital_a), "A is not drawn as written out");
	draw(&first_picture, &layout, "g", 1U, ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK);
	check(cell_shows(&first_picture, glyph_small_g), "g is not drawn as written out");

	/* Every byte outside 0x20 to 0x7e is a question mark. */
	draw(&second_picture, &layout, "?", 1U, ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK);
	for (index = 0U; index < sizeof(unknown); index++) {
		draw(&first_picture, &layout, &unknown[index], 1U, ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK);
		check(same(&first_picture, &second_picture), "a byte the font does not hold is not a question mark");
	}

	/* The first and the last of the font are themselves. */
	draw(&first_picture, &layout, "~", 1U, ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK);
	check(!same(&first_picture, &second_picture), "~ is drawn as a question mark");
}

/* A text longer than the row is cut at the columns. */
static void
check_cut(
	void)
{
	struct zbl_text_layout layout;
	char text[100];

	zbl_text_layout_make(&layout, 640U, 480U);
	memset(text, 'W', sizeof(text));
	draw(&first_picture, &layout, text, sizeof(text), ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK);
	draw(&second_picture, &layout, text, 53U, ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK);
	check(same(&first_picture, &second_picture), "a long text is not cut at the columns");

	/* The last column holds its character. */
	draw(&second_picture, &layout, text, 52U, ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK);
	check(!same(&first_picture, &second_picture), "the last column is not drawn");
}

/* The cursor: a filled cell with its character in the background's colour. */
static void
check_cursor(
	void)
{
	static const int outside[] = { -1, -2, -100, 80, 81, 1000 };
	struct zbl_text_layout layout;
	unsigned x;
	unsigned y;
	size_t index;
	int good;

	zbl_text_layout_make(&layout, 1366U, 768U);

	/* A cursor past the text: the whole cell in the ink, the rest as without it. */
	draw(&first_picture, &layout, "ok ", 3U, 3, ZBL_TEXT_NO_MARK);
	draw(&second_picture, &layout, "ok ", 3U, ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK);
	good = 1;
	for (y = 0U; y < 22U; y++) {
		for (x = 0U; x < first_picture.canvas.width; x++) {
			if (x >= 36U && x < 48U)
				good = good && point(&first_picture, x, y) == INK;
			else
				good = good && point(&first_picture, x, y) == point(&second_picture, x, y);
		}
	}
	check(good, "the cursor's cell is not filled, or another cell changed");

	/* A cursor on a character: the character in the background's colour on the ink. */
	draw(&first_picture, &layout, "Ag", 2U, 0, ZBL_TEXT_NO_MARK);
	good = 1;
	for (y = 0U; y < 22U; y++) {
		for (x = 0U; x < 12U; x++)
			good = good && point(&first_picture, x, y) == (glyph_capital_a[y][x] == '*' ? BACKGROUND : INK);
		for (x = 12U; x < 24U; x++)
			good = good && point(&first_picture, x, y) == (glyph_small_g[y][x - 12U] == '*' ? INK : BACKGROUND);
	}
	check(good, "the character under the cursor is not in the background's colour");

	/* The last column takes the cursor. */
	draw(&first_picture, &layout, "", 0U, 79, ZBL_TEXT_NO_MARK);
	check(point(&first_picture, 79U * 12U, 0U) == INK && point(&first_picture, 959U, 21U) == INK &&
	    point(&first_picture, 79U * 12U - 1U, 0U) == BACKGROUND, "no cursor in the last column");

	/* Outside the columns there is none. */
	draw(&second_picture, &layout, "ok", 2U, ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK);
	for (index = 0U; index < sizeof(outside) / sizeof(outside[0]); index++) {
		draw(&first_picture, &layout, "ok", 2U, outside[index], ZBL_TEXT_NO_MARK);
		check(same(&first_picture, &second_picture), "a cursor outside the columns is shown");
	}
}

/*
 * The mark's rows: each of the five rows around the banner holds its part,
 * the mark's top being 5 pixels (times the scale) above the banner's first
 * row, and the five together hold every line of it once.
 */
static void
check_mark_rows(
	uint32_t screen_width,
	uint32_t screen_height)
{
	static const int without[] = { -100, -2, 4, 5, 100 };
	struct zbl_text_layout layout;
	const struct zbl_boot_mark *mark;
	unsigned seen[152];
	unsigned x;
	unsigned y;
	uint32_t wanted;
	int mark_row;
	int line;
	int good;
	size_t index;

	zbl_text_layout_make(&layout, screen_width, screen_height);
	mark = &zbl_boot_marks[layout.scale - 1U];
	memset(seen, 0, sizeof(seen));
	for (mark_row = -1; mark_row <= 3; mark_row++) {
		draw(&first_picture, &layout, "", 0U, ZBL_TEXT_NO_CURSOR, mark_row);
		good = 1;
		for (y = 0U; y < 22U * layout.scale; y++) {
			line = mark_row * (int)(22U * layout.scale) + (int)y + (int)(5U * layout.scale);
			if (line >= 0 && line < (int)mark->size)
				seen[line]++;
			for (x = 0U; x < first_picture.canvas.width; x++) {
				wanted = BACKGROUND;
				if (x < mark->size && line >= 0 && line < (int)mark->size)
					wanted = mark->colors[mark->pixels[(unsigned)line * mark->size + x]];
				good = good && point(&first_picture, x, y) == wanted;
			}
		}
		check(good, "a row does not hold its part of the mark");
	}

	/* Every line of the mark came once. */
	good = 1;
	for (index = 0U; index < mark->size; index++)
		good = good && seen[index] == 1U;
	check(good, "the five rows do not hold every line of the mark once");

	/* Any other row holds none. */
	draw(&second_picture, &layout, "", 0U, ZBL_TEXT_NO_CURSOR, ZBL_TEXT_NO_MARK);
	for (index = 0U; index < sizeof(without) / sizeof(without[0]); index++) {
		draw(&first_picture, &layout, "", 0U, ZBL_TEXT_NO_CURSOR, without[index]);
		check(same(&first_picture, &second_picture), "a row outside -1 to 3 holds a part of the mark");
	}
	for (x = 0U; x < second_picture.canvas.width; x++)
		check(point(&second_picture, x, 0U) == BACKGROUND, "a row without the mark is not the background");

	/* The text is drawn over the mark. */
	draw(&first_picture, &layout, "A", 1U, ZBL_TEXT_NO_CURSOR, 0);
	draw(&second_picture, &layout, "", 0U, ZBL_TEXT_NO_CURSOR, 0);
	good = 1;
	for (y = 0U; y < 22U * layout.scale; y++) {
		for (x = 0U; x < mark->size; x++) {
			if (x < 12U * layout.scale && glyph_capital_a[y / layout.scale][x / layout.scale] == '*')
				good = good && point(&first_picture, x, y) == INK;
			else
				good = good && point(&first_picture, x, y) == point(&second_picture, x, y);
		}
	}
	check(good, "the text is not drawn over the mark");
}

/* The mark's table against the composite of the seven layers over white. */
static void
check_mark_colors(
	unsigned which,
	unsigned size)
{
	static uint8_t coverage[152 * 152];
	static double composite[152 * 152][3];
	const struct zbl_boot_mark *mark;
	uint32_t colour;
	uint32_t shown;
	double alpha;
	unsigned layer;
	unsigned index;
	unsigned part;
	int wanted;
	int got;
	int good;

	mark = &zbl_boot_marks[which];
	check(mark->size == size, "the mark is not of its size");
	if (mark->size != size)
		return;
	check(mark->colors[0] == BACKGROUND, "the mark's first colour is not white");

	for (index = 0U; index < size * size; index++) {
		for (part = 0U; part < 3U; part++)
			composite[index][part] = 255.0;
	}
	for (layer = 0U; layer < KL_MARK_LAYERS; layer++) {
		colour = kl_mark_colour(KL_MARK_LOOK_BAR, layer);
		kl_mark_raster(layer, size, coverage, size);
		for (index = 0U; index < size * size; index++) {
			alpha = coverage[index] / 255.0 * (colour >> 24) / 255.0;
			for (part = 0U; part < 3U; part++)
				composite[index][part] = composite[index][part] * (1.0 - alpha) + ((colour >> (16U - 8U * part)) & 255U) * alpha;
		}
	}

	good = 1;
	for (index = 0U; index < size * size; index++) {
		shown = mark->colors[mark->pixels[index]];
		for (part = 0U; part < 3U; part++) {
			wanted = (int)(composite[index][part] + 0.5);
			got = (int)((shown >> (16U - 8U * part)) & 255U);
			good = good && got - wanted <= MARK_NEAR && wanted - got <= MARK_NEAR;
		}
	}
	check(good, "a point of the mark is farther than 3 from its layers over white");
}

/* The characters at twice the size are those at once the size, each point a 2x2 square. */
static void
check_double(
	void)
{
	static const char text[] = "ok gA~ 0123 Boot device: disk0:3";
	struct zbl_text_layout once;
	struct zbl_text_layout twice;
	unsigned x;
	unsigned y;
	int good;

	zbl_text_layout_make(&once, 1366U, 768U);
	zbl_text_layout_make(&twice, 2560U, 1440U);
	draw(&first_picture, &once, text, sizeof(text) - 1U, 1, ZBL_TEXT_NO_MARK);
	draw(&second_picture, &twice, text, sizeof(text) - 1U, 1, ZBL_TEXT_NO_MARK);
	good = 1;
	for (y = 0U; y < second_picture.canvas.height; y++) {
		for (x = 0U; x < second_picture.canvas.width; x++)
			good = good && point(&second_picture, x, y) == point(&first_picture, x / 2U, y / 2U);
	}
	check(good, "twice the size is not the once-size points doubled");
}

/* One line of a written picture: its row, its column, its words and its cursor. */
struct sheet_line {
	unsigned row;
	unsigned column;
	const char *text;
	int cursor;
};

/* Writes a 1366x768 screen with the banner and the given lines as a PPM file. */
static void
write_sheet(
	const char *directory,
	const char *name,
	const struct sheet_line *lines,
	size_t count)
{
	static uint32_t screen[1366U * 768U];
	struct zbl_text_layout layout;
	char path[1024];
	char text[128];
	FILE *output;
	size_t index;
	unsigned row;
	unsigned x;
	unsigned y;
	size_t length;
	int cursor;
	int mark_row;

	zbl_text_layout_make(&layout, 1366U, 768U);
	for (index = 0U; index < 1366U * 768U; index++)
		screen[index] = BACKGROUND;

	/* Every row: its line when one is given, with the mark's rows counted from the banner's first, row 2. */
	for (row = 0U; row < layout.rows; row++) {
		length = 0U;
		cursor = ZBL_TEXT_NO_CURSOR;
		for (index = 0U; index < count; index++) {
			if (lines[index].row != row)
				continue;
			memset(text, ' ', sizeof(text));
			length = lines[index].column + strlen(lines[index].text);
			memcpy(text + lines[index].column, lines[index].text, strlen(lines[index].text));
			cursor = lines[index].cursor;
		}
		mark_row = (int)row - 2;
		draw(&first_picture, &layout, text, length, cursor, mark_row);
		for (y = 0U; y < 22U; y++) {
			for (x = 0U; x < first_picture.canvas.width; x++)
				screen[((unsigned)layout.top + row * 22U + y) * 1366U + (unsigned)layout.left + x] = point(&first_picture, x, y);
		}
	}

	snprintf(path, sizeof(path), "%s/%s", directory, name);
	output = fopen(path, "wb");
	if (output == NULL) {
		check(0, "a picture cannot be written");
		return;
	}
	fprintf(output, "P6\n1366 768\n255\n");
	for (index = 0U; index < 1366U * 768U; index++) {
		fputc((int)((screen[index] >> 16) & 255U), output);
		fputc((int)((screen[index] >> 8) & 255U), output);
		fputc((int)(screen[index] & 255U), output);
	}
	check(fclose(output) == 0, "a picture cannot be written");
}

/* The first screen while it waits, and the screen of the command line. */
static void
write_sheets(
	const char *directory)
{
	static const struct sheet_line first_screen[] = {
		{ 2U, 8U, "Dell Inc. Latitude 5320 (Intel Core i5), Keyboard Present", ZBL_TEXT_NO_CURSOR },
		{ 3U, 8U, "zedBSD Boot 1.0, 16384 MB memory installed.", ZBL_TEXT_NO_CURSOR },
		{ 4U, 8U, "Ethernet address 0:0:5e:0:53:1a.", ZBL_TEXT_NO_CURSOR },
		{ 7U, 0U, "Boot device: disk0:3  File and args: /boot/vmunix login=graphical", ZBL_TEXT_NO_CURSOR },
		{ 9U, 0U, "Return: command line    Any other key: menu", ZBL_TEXT_NO_CURSOR },
		{ 10U, 0U, "....", 4 }
	};
	static const struct sheet_line command_line[] = {
		{ 2U, 8U, "Dell Inc. Latitude 5320 (Intel Core i5), Keyboard Present", ZBL_TEXT_NO_CURSOR },
		{ 3U, 8U, "zedBSD Boot 1.0, 16384 MB memory installed.", ZBL_TEXT_NO_CURSOR },
		{ 4U, 8U, "Ethernet address 0:0:5e:0:53:1a.", ZBL_TEXT_NO_CURSOR },
		{ 7U, 0U, "Boot device: disk0:3  File and args: /boot/vmunix login=graphical", ZBL_TEXT_NO_CURSOR },
		{ 9U, 0U, "ok show-disks", ZBL_TEXT_NO_CURSOR },
		{ 10U, 0U, "a) /pci@0/pci@1d/nvme@0/disk", ZBL_TEXT_NO_CURSOR },
		{ 11U, 0U, "b) /pci@0/usb@14/storage@d/disk", ZBL_TEXT_NO_CURSOR },
		{ 12U, 0U, "q) NO SELECTION", ZBL_TEXT_NO_CURSOR },
		{ 13U, 0U, "Enter Selection, q to quit: a", ZBL_TEXT_NO_CURSOR },
		{ 14U, 0U, "/pci@0/pci@1d/nvme@0/disk has been selected.", ZBL_TEXT_NO_CURSOR },
		{ 15U, 0U, "Type ^Y ( Control-Y ) to insert it in the command line.", ZBL_TEXT_NO_CURSOR },
		{ 17U, 0U, "ok partitions disk0", ZBL_TEXT_NO_CURSOR },
		{ 18U, 0U, "   disk0:1    512 MB  EFI System   fdd8ab0a-1b55-4ab7-b016-f16ad1f38733", ZBL_TEXT_NO_CURSOR },
		{ 19U, 0U, "   disk0:2     16 GB  zedBSD swap  42f740c1-71b8-443c-9b34-c13d21c30367", ZBL_TEXT_NO_CURSOR },
		{ 20U, 0U, " * disk0:3    222 GB  zedBSD UFS   9a5d327a-15ff-4947-b156-c3f9c9a7965a", ZBL_TEXT_NO_CURSOR },
		{ 22U, 0U, "ok : hello .\" Hello, zedBSD\" cr ;", ZBL_TEXT_NO_CURSOR },
		{ 23U, 0U, "ok hello", ZBL_TEXT_NO_CURSOR },
		{ 24U, 0U, "Hello, zedBSD", ZBL_TEXT_NO_CURSOR },
		{ 25U, 0U, "ok boot disk0:3 kmsg=console", 28 }
	};

	write_sheet(directory, "boot-screen.ppm", first_screen, sizeof(first_screen) / sizeof(first_screen[0]));
	write_sheet(directory, "boot-cli.ppm", command_line, sizeof(command_line) / sizeof(command_line[0]));
}

/* Runs the checks, and writes the pictures when a directory is given. */
int
main(
	int argc,
	char **argv)
{
	check_grids();
	check_characters();
	check_cut();
	check_cursor();
	check_mark_rows(1366U, 768U);
	check_mark_rows(2560U, 1440U);
	check_mark_colors(0U, 76U);
	check_mark_colors(1U, 152U);
	check_double();
	if (argc > 1)
		write_sheets(argv[1]);

	if (failures != 0U) {
		printf("FAIL: %u checks\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}
