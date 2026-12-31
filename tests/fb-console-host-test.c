/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the text console of the boards without a display driver.
 *
 * The real src/drivers/generic/fb-text.c and boot-fb.c are included, over a
 * framebuffer in RAM in the pixel forms the boards give (BGRX, RGBX, XRGB,
 * BGRX with an opaque byte, and one-byte indices into the PowerMac's colour
 * table), with rows longer than the width.  They are linked with the real
 * drawing module and fonts; the rest of the kernel is stubs.
 *
 * The screen a scene expects is built by the test from its own model of the
 * characters written, drawn pixel by pixel on white paper (black for a quiet
 * console), and from the grid sizes and colours the test states.
 *
 * The scenes "kept" and "other" put a screen there before the console starts,
 * as an early console leaves it, and give the console its record of it.
 *
 * Each scene runs in its own process: fb-console-host-test SCENE ...; the
 * scene "look" writes a picture of the screen as a PPM file.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/drivers/generic/boot-fb.c"
#include "src/drivers/generic/fb-text.c"

/* The colours stated: the paper, the characters, the red characters, and a quiet screen. */
#define PAPER		0x00ffffffU
#define INK		0x0010141cU
#define RED		0x00a3211aU
#define BLACK		0x00000000U

/* The screen's physical address the board gives, and its spare pixels after a row. */
#define PHYSICAL	0x40000000ULL
#define SPARE		8U

/* A pixel form of a screen. */
enum form {
	FORM_BGRX,
	FORM_RGBX,
	FORM_XRGB,
	FORM_OPAQUE,
	FORM_INDEXED
};

/* The model of the grid: the cells, the cursor, and the colours' picture. */
struct model {
	unsigned columns;
	unsigned rows;
	unsigned row;
	unsigned column;
	uint16_t cells[DRV_TEXT_ROWS * DRV_TEXT_COLUMNS];
};

/* The framebuffer and its form. */
static uint8_t *screen_memory;
static size_t screen_bytes;
static unsigned screen_width;
static unsigned screen_height;
static unsigned screen_pitch;
static enum form screen_form;

/* The colour table of the indexed form, and the table of the ops the console registers. */
static uint32_t mac_table[256];
static const struct kern_text_ops *ops_registered;

/* What the stubs give and saw. */
static int quiet_boot;
static struct drv_early_text *early_record;
static unsigned early_reads;

/* What a scene does to the mapped screen before the console starts; NULL for nothing. */
static void (*before_console)(void);

/* The wrong field of the record a scene gives, or NULL. */
static const char *console_other;

/*
 * The early console's record a scene gives, the model of the screen it
 * describes, and the screen's bytes as the early console left them.
 */
static struct drv_early_text record;
static struct model early_model;
static uint8_t *early_picture;
static void (*published_console)(int);
static unsigned serial_bytes;
static unsigned failures;

/* Counts a failed check. */
static void
expect(
	int condition,
	const char *what)
{
	if (condition)
		return;
	failures++;
	printf("FAIL %s\n", what);
}

/*
 * The PowerMac's system colour table: a cube of six levels, red slowest and
 * from 0xff down, then ramps of ten levels of red, green, blue and grey, and
 * black.
 */
static void
mac_table_fill(
	void)
{
	static const uint8_t levels[10] = {
		0xee, 0xdd, 0xbb, 0xaa, 0x88, 0x77, 0x55, 0x44, 0x22, 0x11
	};
	unsigned index;
	unsigned ramp;
	uint32_t level;

	for (index = 0; index < 256U; index++) {
		if (index < 215U) {
			mac_table[index] = ((5U - index / 36U) * 0x33U) << 16 |
			    ((5U - (index / 6U) % 6U) * 0x33U) << 8 |
			    (5U - index % 6U) * 0x33U;
			continue;
		}
		ramp = (index - 215U) / 10U;
		level = levels[(index - 215U) % 10U];
		if (index >= 255U)
			mac_table[index] = 0U;
		else if (ramp == 0U)
			mac_table[index] = level << 16;
		else if (ramp == 1U)
			mac_table[index] = level << 8;
		else if (ramp == 2U)
			mac_table[index] = level;
		else
			mac_table[index] = level << 16 | level << 8 | level;
	}
}

/* The colour the indexed screen shows for one asked: four bits a component, then the first nearest entry. */
static uint32_t
mac_shown(
	uint32_t color)
{
	uint32_t wanted;
	uint32_t best_distance;
	uint32_t distance;
	unsigned best;
	unsigned index;
	int red;
	int green;
	int blue;

	wanted = (((color >> 20) & 15U) * 0x11U) << 16 |
	    (((color >> 12) & 15U) * 0x11U) << 8 |
	    ((color >> 4) & 15U) * 0x11U;
	best = 0U;
	best_distance = 0xffffffffU;
	for (index = 0; index < 256U; index++) {
		red = (int)((wanted >> 16) & 255U) - (int)((mac_table[index] >> 16) & 255U);
		green = (int)((wanted >> 8) & 255U) - (int)((mac_table[index] >> 8) & 255U);
		blue = (int)(wanted & 255U) - (int)(mac_table[index] & 255U);
		distance = (uint32_t)(red * red + green * green + blue * blue);
		if (distance < best_distance) {
			best_distance = distance;
			best = index;
		}
	}
	return mac_table[best];
}

/* The colour a pixel of the screen shows, as 0xRRGGBB. */
static uint32_t
screen_pixel(
	unsigned x,
	unsigned y)
{
	const uint8_t *byte;

	if (screen_form == FORM_INDEXED)
		return mac_table[screen_memory[(size_t)y * screen_pitch + x]];
	byte = screen_memory + (size_t)y * screen_pitch + (size_t)x * 4U;
	if (screen_form == FORM_RGBX)
		return (uint32_t)byte[0] << 16 | (uint32_t)byte[1] << 8 | byte[2];
	if (screen_form == FORM_XRGB)
		return (uint32_t)byte[1] << 16 | (uint32_t)byte[2] << 8 | byte[3];
	return (uint32_t)byte[2] << 16 | (uint32_t)byte[1] << 8 | byte[0];
}

/* Maps a screen of the size and form, dirtied, and starts the console on it as a board does. */
static void
console_start(
	unsigned width,
	unsigned height,
	enum form form,
	int quiet)
{
	static const struct drv_fb_text_board board = { NULL, NULL };
	struct kern_boot_framebuffer screen;
	unsigned bytes;
	int error;

	bytes = form == FORM_INDEXED ? 1U : 4U;
	screen_width = width;
	screen_height = height;
	screen_form = form;
	screen_pitch = (width + SPARE) * bytes;
	screen_bytes = (size_t)screen_pitch * height;
	screen_memory = malloc(screen_bytes);
	memset(screen_memory, 0x5a, screen_bytes);
	quiet_boot = quiet;

	screen.physical_base = PHYSICAL;
	screen.size = screen_bytes;
	screen.width = width;
	screen.height = height;
	screen.pitch = screen_pitch;
	screen.format = form == FORM_RGBX ? KERN_BOOT_FRAMEBUFFER_RGBX8888 :
	    form == FORM_XRGB ? KERN_BOOT_FRAMEBUFFER_XRGB8888 : KERN_BOOT_FRAMEBUFFER_BGRX8888;
	mac_table_fill();
	if (form == FORM_INDEXED)
		error = drv_boot_fb_init_indexed(&screen, mac_table, 256U);
	else
		error = drv_boot_fb_init(&screen, form == FORM_OPAQUE ? 0xff000000U : 0U);
	expect(error == 0, "the screen is mapped");
	if (before_console != NULL)
		before_console();
	drv_fb_text_init(&board);
	expect(ops_registered != NULL && ops_registered->reveal != NULL, "the console registers its reveal");
}

/* A blank model of the grid the console reports. */
static void
model_start(
	struct model *model)
{
	unsigned index;

	ops_registered->get_size(&model->columns, &model->rows);
	model->row = 0U;
	model->column = 0U;
	for (index = 0; index < DRV_TEXT_ROWS * DRV_TEXT_COLUMNS; index++)
		model->cells[index] = 0x0720U;
}

/* Moves the model down a line, scrolling at the bottom. */
static void
model_newline(
	struct model *model)
{
	unsigned index;

	model->column = 0U;
	if (model->row + 1U < model->rows) {
		model->row++;
		return;
	}
	for (index = 0; index < (model->rows - 1U) * model->columns; index++)
		model->cells[index] = model->cells[index + model->columns];
	for (; index < model->rows * model->columns; index++)
		model->cells[index] = 0x0720U;
}

/* Writes a string at the cursor of the console and of the model, as the kernel's characters. */
static void
type(
	struct model *model,
	const char *text,
	void (*putc)(int character))
{
	unsigned index;

	for (; *text != '\0'; text++) {
		putc((unsigned char)*text);
		if (*text == '\n') {
			model_newline(model);
			continue;
		}
		index = model->row * model->columns + model->column;
		model->cells[index] = (uint16_t)((model->cells[index] & 0xff00U) | (uint8_t)*text);
		if (model->column + 1U >= model->columns)
			model_newline(model);
		else
			model->column++;
	}
}

/* Writes a string at a cell with an attribute, on the console and the model. */
static void
place(
	struct model *model,
	unsigned row,
	unsigned column,
	uint8_t attribute,
	const char *text)
{
	ops_registered->write(row, column, attribute, text);
	for (; *text != '\0' && column < model->columns; text++, column++)
		model->cells[row * model->columns + column] = (uint16_t)((uint16_t)attribute << 8 | (uint8_t)*text);
}

/*
 * The colour of one pixel of the model on white paper, the grid where the
 * layout stated puts it and the cursor drawn at the model's.
 */
static uint32_t
model_pixel(
	const struct model *model,
	const struct drv_text_layout *layout,
	unsigned x,
	unsigned y)
{
	uint32_t letter;
	uint32_t behind;
	uint16_t cell;
	uint16_t bits;
	unsigned row;
	unsigned column;

	if (x < layout->left || y < layout->top ||
	    x >= layout->left + model->columns * layout->cell_width ||
	    y >= layout->top + model->rows * layout->cell_height)
		return PAPER;
	row = (y - layout->top) / layout->cell_height;
	column = (x - layout->left) / layout->cell_width;
	cell = model->cells[row * model->columns + column];
	drv_text_colors((uint8_t)(cell >> 8), row == model->row && column == model->column,
	    &letter, &behind);
	bits = drv_text_glyph_line(layout, cell & 0xffU,
	    (y - layout->top) % layout->cell_height / layout->scale);
	if (bits & (0x8000U >> ((x - layout->left) % layout->cell_width / layout->scale)))
		return letter;
	return behind;
}

/* Checks every pixel of the screen against the model. */
static void
screen_is_model(
	const struct model *model,
	const char *what)
{
	struct drv_text_layout layout;
	uint32_t wanted;
	unsigned x;
	unsigned y;
	unsigned differ;

	drv_text_layout_make(&layout, screen_width, screen_height);
	differ = 0U;
	for (y = 0; y < screen_height; y++) {
		for (x = 0; x < screen_width; x++) {
			wanted = model_pixel(model, &layout, x, y);
			if (screen_form == FORM_INDEXED)
				wanted = mac_shown(wanted);
			if (screen_pixel(x, y) != wanted)
				differ++;
		}
	}
	if (differ != 0U)
		printf("  %u pixels differ\n", differ);
	expect(differ == 0U, what);
}

/* Checks that every pixel of the screen has one colour. */
static void
screen_is_one(
	uint32_t color,
	const char *what)
{
	unsigned x;
	unsigned y;
	unsigned differ;

	if (screen_form == FORM_INDEXED)
		color = mac_shown(color);
	differ = 0U;
	for (y = 0; y < screen_height; y++) {
		for (x = 0; x < screen_width; x++) {
			if (screen_pixel(x, y) != color)
				differ++;
		}
	}
	if (differ != 0U)
		printf("  %u pixels differ\n", differ);
	expect(differ == 0U, what);
}

/* The opaque byte is set in every pixel the console drew, and the spare pixels are untouched. */
static void
screen_edges(
	const char *what)
{
	unsigned x;
	unsigned y;
	size_t at;
	unsigned bytes;

	bytes = screen_form == FORM_INDEXED ? 1U : 4U;
	for (y = 0; y < screen_height; y++) {
		for (at = (size_t)screen_width * bytes; at < screen_pitch; at++) {
			if (screen_memory[(size_t)y * screen_pitch + at] != 0x5a) {
				expect(0, what);
				return;
			}
		}
		for (x = 0; x < screen_width && screen_form == FORM_OPAQUE; x++) {
			if (screen_memory[(size_t)y * screen_pitch + x * 4U + 3U] != 0xff) {
				expect(0, what);
				return;
			}
		}
	}
}

/* A boot's text with colours, a reversed cell and a wrapped line. */
static void
content(
	struct model *model)
{
	char line[100];

	type(model, "\nzedBSD 1.0.0\nhal: starting\nboot: the platform's devices are attached\n",
	    ops_registered->putc);
	memset(line, 'w', sizeof(line) - 1U);
	line[sizeof(line) - 1U] = '\0';
	type(model, line, ops_registered->putc);
	type(model, "\nlogin: ", ops_registered->putc);
	place(model, 0U, 0U, 0x07U, "plain");
	place(model, 0U, 6U, 0x04U, "RED");
	place(model, 0U, 10U, 0x02U, "green");
	place(model, 0U, 16U, 0x01U, "blue");
	place(model, 0U, 21U, 0x0eU, "bright");
	place(model, 0U, 28U, 0x70U, "reverse");
}

/* The grids stated for the screen sizes. */
struct grid {
	unsigned width;
	unsigned height;
	unsigned columns;
	unsigned rows;
	unsigned left;
	unsigned top;
	unsigned cell_width;
	unsigned cell_height;
};

static const struct grid grids[] = {
	{ 1920, 1080, 80, 34, 480, 166, 12, 22 },
	{ 1280, 720, 80, 32, 160, 8, 12, 22 },
	{ 2560, 1440, 80, 32, 320, 16, 24, 44 },
	{ 1024, 768, 80, 34, 32, 10, 12, 22 },
	{ 800, 480, 80, 30, 80, 0, 8, 16 },
	{ 640, 480, 80, 30, 0, 0, 8, 16 },
	{ 320, 200, 40, 12, 0, 4, 8, 16 },
};

/* The stated grid: its size reported, and the cursor's block where its corner says. */
static void
grid_check(
	void)
{
	const struct grid *grid;
	unsigned columns;
	unsigned rows;
	unsigned index;

	for (index = 0; index < sizeof(grids) / sizeof(grids[0]); index++) {
		grid = &grids[index];
		if (grid->width != screen_width || grid->height != screen_height)
			continue;
		ops_registered->get_size(&columns, &rows);
		expect(columns == grid->columns && rows == grid->rows, "the grid has the stated columns and rows");
		expect(screen_pixel(grid->left, grid->top) == (screen_form == FORM_INDEXED ? mac_shown(INK) : INK) &&
		    screen_pixel(grid->left + grid->cell_width - 1U, grid->top + grid->cell_height - 1U) ==
		    (screen_form == FORM_INDEXED ? mac_shown(INK) : INK),
		    "the cursor's block fills the first cell");
		if (grid->left > 0U)
			expect(screen_pixel(grid->left - 1U, grid->top) == PAPER, "paper left of the grid");
		if (grid->top > 0U)
			expect(screen_pixel(grid->left, grid->top - 1U) == PAPER, "paper above the grid");
		return;
	}
	expect(0, "the size has a stated grid");
}

/* Writes the screen as a PPM file. */
static void
screen_save(
	const char *path)
{
	FILE *file;
	uint32_t color;
	unsigned x;
	unsigned y;

	file = fopen(path, "wb");
	if (file == NULL) {
		expect(0, "the picture is written");
		return;
	}
	fprintf(file, "P6\n%u %u\n255\n", screen_width, screen_height);
	for (y = 0; y < screen_height; y++) {
		for (x = 0; x < screen_width; x++) {
			color = screen_pixel(x, y);
			fputc((int)(color >> 16), file);
			fputc((int)((color >> 8) & 255U), file);
			fputc((int)(color & 255U), file);
		}
	}
	fclose(file);
}

/* The start, the grid, the colours and a scroll of one screen and form. */
static void
scene_look(
	unsigned width,
	unsigned height,
	enum form form,
	const char *picture)
{
	struct model model;
	char line[32];
	unsigned index;
	unsigned x;
	unsigned y;
	unsigned red;

	console_start(width, height, form, 0);
	grid_check();
	model_start(&model);
	screen_is_model(&model, "a start on white paper");
	content(&model);
	screen_is_model(&model, "the boot's text, colours and cursor");
	screen_edges("the spare pixels and the opaque byte");
	red = 0U;
	for (y = 0; y < height; y++) {
		for (x = 0; x < width; x++) {
			if (screen_pixel(x, y) == (form == FORM_INDEXED ? mac_shown(RED) : RED))
				red++;
		}
	}
	expect(red != 0U, "red letters in the red of the design");
	if (picture != NULL)
		screen_save(picture);

	for (index = 0; index < 90U; index++) {
		snprintf(line, sizeof(line), "line %u\n", index);
		type(&model, line, ops_registered->putc);
	}
	screen_is_model(&model, "the screen after scrolling");
	ops_registered->suspend();
	ops_registered->resume();
	screen_is_model(&model, "a resume draws the same screen");
}

/* A quiet boot: black, the cells kept, shown by a reader's reveal. */
static void
scene_quiet(
	unsigned width,
	unsigned height,
	enum form form)
{
	struct model model;

	console_start(width, height, form, 1);
	model_start(&model);
	screen_is_one(BLACK, "a quiet start is black");
	content(&model);
	screen_is_one(BLACK, "what is written stays off a quiet screen");
	ops_registered->update_cursor();
	ops_registered->show_cursor(1);
	screen_is_one(BLACK, "no cursor on a quiet screen");
	ops_registered->suspend();
	ops_registered->resume();
	screen_is_one(BLACK, "a resume keeps a quiet screen black");
	ops_registered->end(NULL, 0U);
	expect(ops_registered->restart(&(struct kern_boot_framebuffer){ PHYSICAL, screen_bytes, width, height,
	    screen_pitch, KERN_BOOT_FRAMEBUFFER_BGRX8888 }) == 0, "a restart");
	screen_is_one(BLACK, "a restart keeps a quiet screen black");
	ops_registered->reveal();
	screen_is_model(&model, "the reveal shows everything kept");
	type(&model, "after the reveal\n", ops_registered->putc);
	screen_is_model(&model, "and what follows is drawn");
}

/* A fatal stop on a quiet or a loud console, with the lock free, held by this CPU or by another. */
static void
scene_fatal(
	int quiet,
	const char *holder)
{
	struct model model;

	console_start(1280, 720, FORM_BGRX, quiet);
	model_start(&model);
	content(&model);
	if (strcmp(holder, "self") == 0) {
		text_lock.held.value = 1U;
		text_lock.owner_valid = 1U;
		text_lock.owner_cpu = 0U;
	} else if (strcmp(holder, "other") == 0) {
		text_lock.held.value = 1U;
		text_lock.owner_valid = 1U;
		text_lock.owner_cpu = 1U;
	}
	ops_registered->reveal_fatal();
	screen_is_model(&model, "a fatal stop draws the whole screen");
	type(&model, "\nfatal: test panic\n", ops_registered->putc_fatal);
	screen_is_model(&model, "the panic's text is drawn");
}

/* Each of the 256 attributes on the indexed screen keeps its letters apart from their ground. */
static void
scene_contrast(
	void)
{
	uint32_t letter;
	uint32_t behind;
	unsigned attribute;
	unsigned same;

	mac_table_fill();
	same = 0U;
	for (attribute = 0; attribute < 256U; attribute++) {
		drv_text_colors((uint8_t)attribute, 0, &letter, &behind);
		if (mac_shown(letter) == mac_shown(behind))
			same++;
	}
	expect(same == 0U, "no attribute shows letters in their ground's colour");
}

/*
 * Leaves on the mapped screen what an early console draws, a BGRX screen with
 * a few lines on white paper and the cursor after them, and makes its record
 * of it.
 */
static void
early_screen_leave(
	void)
{
	static const char text[2][24] = { "hal: framebuffer ready", "hal: starting the kern" };
	struct drv_text_layout layout;
	uint32_t pixel;
	unsigned x;
	unsigned y;
	unsigned index;
	unsigned line;

	drv_text_layout_make(&layout, screen_width, screen_height);
	early_model.columns = layout.columns;
	early_model.rows = layout.rows;
	for (index = 0; index < DRV_TEXT_ROWS * DRV_TEXT_COLUMNS; index++)
		early_model.cells[index] = 0x0720U;
	for (line = 0; line < 2U; line++) {
		for (index = 0; index < sizeof(text[0]) && text[line][index] != '\0'; index++)
			early_model.cells[line * layout.columns + index] = (uint16_t)(0x0700U | (uint8_t)text[line][index]);
	}
	early_model.row = 2U;
	early_model.column = 5U;

	for (y = 0; y < screen_height; y++) {
		for (x = 0; x < screen_width; x++) {
			pixel = model_pixel(&early_model, &layout, x, y);
			memcpy(screen_memory + (size_t)y * screen_pitch + (size_t)x * 4U, &pixel, 4);
		}
	}

	/* The bytes as they stand before the console starts. */
	early_picture = malloc(screen_bytes);
	memcpy(early_picture, screen_memory, screen_bytes);

	record.version = DRV_EARLY_TEXT_VERSION;
	record.width = screen_width;
	record.height = screen_height;
	record.columns = layout.columns;
	record.rows = layout.rows;
	record.cell_width = layout.cell_width;
	record.cell_height = layout.cell_height;
	record.left = layout.left;
	record.top = layout.top;
	record.cursor_row = early_model.row;
	record.cursor_column = early_model.column;
	memcpy(record.cells, early_model.cells, sizeof(record.cells));

	/* One field of another grid, when the scene asks for one. */
	if (console_other == NULL)
		return;
	if (strcmp(console_other, "version") == 0)
		record.version++;
	if (strcmp(console_other, "width") == 0)
		record.width++;
	if (strcmp(console_other, "rows") == 0)
		record.rows--;
	if (strcmp(console_other, "left") == 0)
		record.left++;
	if (strcmp(console_other, "cell") == 0)
		record.cell_height++;
	if (strcmp(console_other, "cursor") == 0)
		record.cursor_row = record.rows;
}

/*
 * The console goes on from the early console's screen: not one pixel changes
 * at the start, and the next characters follow its cursor.
 */
static void
scene_kept(
	unsigned width,
	unsigned height)
{
	before_console = early_screen_leave;
	early_record = &record;
	console_start(width, height, FORM_BGRX, 0);
	expect(early_reads == 1U, "the record is read");
	expect(memcmp(early_picture, screen_memory, screen_bytes) == 0, "no pixel changes at the start");
	screen_is_model(&early_model, "the early console's screen stays");
	type(&early_model, "\nthen the kernel\n\nlogin: ", ops_registered->putc);
	screen_is_model(&early_model, "the next characters follow the early cursor");
}

/*
 * A record of another grid or none at all, or a quiet boot: the console
 * paints its own empty grid, or keeps the screen black without reading.
 */
static void
scene_other(
	const char *which)
{
	struct model model;
	int quiet;

	quiet = strcmp(which, "quiet") == 0;
	early_record = &record;
	if (strcmp(which, "none") == 0)
		early_record = NULL;
	before_console = early_screen_leave;
	console_other = which;
	console_start(1280, 720, FORM_BGRX, quiet);
	if (quiet) {
		screen_is_one(BLACK, "a quiet start is black");
		expect(early_reads == 0U, "a quiet start reads no record");
		return;
	}
	model_start(&model);
	screen_is_model(&model, "the screen is painted again, empty");
}

/* Reads a screen form's name. */
static enum form
form_of(
	const char *name)
{
	if (strcmp(name, "rgbx") == 0)
		return FORM_RGBX;
	if (strcmp(name, "xrgb") == 0)
		return FORM_XRGB;
	if (strcmp(name, "opaque") == 0)
		return FORM_OPAQUE;
	if (strcmp(name, "indexed") == 0)
		return FORM_INDEXED;
	return FORM_BGRX;
}

int
main(
	int argc,
	char **argv)
{
	const char *scene;

	if (argc < 2)
		return 2;
	scene = argv[1];
	if (strcmp(scene, "look") == 0 && argc >= 5) {
		scene_look((unsigned)atoi(argv[2]), (unsigned)atoi(argv[3]), form_of(argv[4]),
		    argc > 5 ? argv[5] : NULL);
	} else if (strcmp(scene, "quiet") == 0 && argc == 5) {
		scene_quiet((unsigned)atoi(argv[2]), (unsigned)atoi(argv[3]), form_of(argv[4]));
	} else if (strcmp(scene, "fatal") == 0 && argc == 4) {
		scene_fatal(strcmp(argv[2], "quiet") == 0, argv[3]);
	} else if (strcmp(scene, "contrast") == 0) {
		scene_contrast();
	} else if (strcmp(scene, "kept") == 0 && argc == 4) {
		scene_kept((unsigned)atoi(argv[2]), (unsigned)atoi(argv[3]));
	} else if (strcmp(scene, "other") == 0 && argc == 3) {
		scene_other(argv[2]);
	} else {
		return 2;
	}
	free(early_picture);
	free(screen_memory);
	return failures != 0U;
}

/* The stubs of the kernel. */

int
kern_device_map(
	uint64_t address,
	size_t size,
	unsigned attributes,
	void **mapping)
{
	(void)attributes;
	if (address != PHYSICAL || size > screen_bytes)
		return EINVAL;
	*mapping = screen_memory;
	return 0;
}

int
kern_device_unmap(
	void *mapping,
	size_t size)
{
	(void)mapping;
	(void)size;
	return 0;
}

void
kern_dcache_clean_range(
	const void *address,
	size_t size)
{
	(void)address;
	(void)size;
}

void
kern_io_barrier(
	void)
{
}

int
drv_graphics_backend_register(
	const struct drv_graphics_backend *backend,
	int priority)
{
	(void)backend;
	(void)priority;
	return 0;
}

int
drv_graphics_device_end(
	const struct kern_text_range *ranges,
	unsigned count)
{
	(void)ranges;
	(void)count;
	return 0;
}

void
kern_text_register(
	const struct kern_text_ops *ops)
{
	ops_registered = ops;
}

int
kern_log_quiet(
	void)
{
	return quiet_boot;
}

void
(*kern_log_console_current(
	void))(int)
{
	return published_console;
}

void
kern_log_console_publish(
	void (*putc)(int),
	void (*putc_try)(int))
{
	(void)putc_try;
	published_console = putc;
}

void
kern_logf(
	const char *format,
	...)
{
	(void)format;
}

void *
kern_boot_handoff(
	const char *name)
{
	if (strcmp(name, "early.text") != 0)
		return NULL;
	early_reads++;
	return early_record;
}

void
kern_console_early_putc(
	int character)
{
	(void)character;
	serial_bytes++;
}

void
kern_text_kernel_putc(
	int character)
{
	(void)character;
}

void
kern_text_kernel_putc_try(
	int character)
{
	(void)character;
}

unsigned
kern_cpu_current(
	void)
{
	return 0U;
}

int
mutex_init(
	struct mutex *mutex,
	enum lock_rank rank,
	const char *name)
{
	(void)mutex;
	(void)rank;
	(void)name;
	return 0;
}

void
mutex_lock(
	struct mutex *mutex)
{
	(void)mutex;
}

void
mutex_unlock(
	struct mutex *mutex)
{
	(void)mutex;
}

void
spin_init(
	struct spinlock *lock,
	enum lock_rank rank,
	const char *name)
{
	(void)rank;
	(void)name;
	memset(lock, 0, sizeof(*lock));
}

int
spin_trylock(
	struct spinlock *lock)
{
	if (lock->held.value != 0U)
		return 0;
	lock->held.value = 1U;
	return 1;
}

void
spin_unlock(
	struct spinlock *lock)
{
	lock->held.value = 0U;
}

unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	if (lock->held.value != 0U) {
		printf("FAIL the lock is taken while held\n");
		exit(1);
	}
	lock->held.value = 1U;
	return 0UL;
}

void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long irq)
{
	(void)irq;
	lock->held.value = 0U;
}
