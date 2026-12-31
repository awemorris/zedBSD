/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the HAL's early console of arm64 and riscv64 on a framebuffer
 * in memory.
 *
 * Built once for each architecture (TEST_ARM64 or TEST_RISCV64) with the real
 * console, drawing, command line and font sources; only the processor's
 * instructions are replaced.  Each scene runs in its own process:
 *
 *   quiet           kmsg=quiet leaves every pixel black, a scroll included,
 *                   and the serial line carries every byte.
 *   loud LINE       a command line that does not ask for quiet draws the text.
 *   reveal          after a quiet start the stop's reveal shows the lines so
 *                   far, later characters follow, a second reveal does nothing.
 *   handed          once the kernel's console is published the reveal paints
 *                   nothing.
 *   look W H ORDER  the text of a screen of that size and pixel order (rgbx or
 *                   bgrx) is the same, pixel by pixel, as the shared text
 *                   drawing paints it.
 *   early N         N lines written before the screen is attached appear on
 *                   it, the last ones and the cursor kept.
 *   watch           (arm64) the stall report's cells are white on blue, down
 *                   to the last row of the grid.
 *
 * The expected screens are painted here from a model of the grid kept by the
 * test, never from the console's own copy.  Every scene also checks that
 * every pixel the console changed was written through to the display.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <hal/hal.h>
#include <kern/boot.h>

#include "drivers/generic/text-draw.h"

#if defined(TEST_ARM64)
#include "bsp.h"
#include "defs.h"
#include "framebuffer.h"
#include "font.h"
#else
#include "bootinfo.h"
#include "cons.h"
#include "fbcons.h"
#include "font.h"
#include "loader.h"
#endif

/* The screen of the scenes that do not give a size, and the largest one. */
#define DEFAULT_WIDTH	1280U
#define DEFAULT_HEIGHT	800U
#define MOST_PIXELS	(2560U * 1440U)

/* The grid of the model, and the rows before a screen is attached. */
#define GRID_COLUMNS	DRV_TEXT_COLUMNS
#define EARLY_ROWS	24U
#define EARLY_SCROLL	8U

/* The lines written by a scene: more than any grid holds, so that it scrolls. */
#define SCENE_LINES	40U

/* The bits of a pixel that carry its colour; the top byte is alpha. */
#define COLOR_BITS	0x00ffffffU

/* The architecture whose console draws as the shared text drawing does. */
#if defined(TEST_ARM64)
#define NEW_LOOK	1
#define ALPHA_BITS	0xff000000U
#else
#define NEW_LOOK	0
#define ALPHA_BITS	0U
#endif

/* The kernel's console, not published until a scene sets it. */
void (*kernel_putc)(int c);

/*
 * The screen the console paints, what the display has seen of it (only what
 * was written through), and the screen the test paints as expected.
 */
static uint32_t *screen;
static uint32_t *shown;
static uint32_t *expected;

/* The screen's size and pixel order of the scene, and its number of pixels. */
static unsigned screen_width = DEFAULT_WIDTH;
static unsigned screen_height = DEFAULT_HEIGHT;
static unsigned screen_pixels;
static int screen_rgbx;

/* The test's own model of the grid, its size, its scroll and its cursor. */
static char model[DRV_TEXT_ROWS][GRID_COLUMNS];
static unsigned model_rows = EARLY_ROWS;
static unsigned model_scroll = EARLY_SCROLL;
static unsigned model_row;
static unsigned model_column;

/* The bytes handed to the serial line, and the bytes written. */
static unsigned serial_bytes;
static unsigned written_bytes;

/* The command line a scene starts with. */
static char command_line[512];

static int failures;

static void start(const char *line);
static void attach(void);
static void setup(const char *line);
static void take_grid(void);
static void put(const char *text);
static void reveal(void);
static void show(uintptr_t first, size_t length);
static void reference_new(void);
static void model_put(int character);
static void reference_paint(void);
static unsigned lit(const uint32_t *pixels);
static void check(int condition, const char *what);
static void check_screen(const char *what);
static void write_lines(void);
static void scene_quiet(void);
static void scene_loud(const char *line);
static void scene_reveal(void);
static void scene_handed(void);
static void scene_look(void);
static void scene_early(unsigned lines);
#if defined(TEST_ARM64)
static void scene_watch(void);
#endif
static void dummy_console(int c);

int
main(
	int argc,
	char **argv)
{
	/* The screens are filled with a colour no scene leaves behind. */
	screen = aligned_alloc(4096, MOST_PIXELS * 4U);
	shown = aligned_alloc(4096, MOST_PIXELS * 4U);
	expected = aligned_alloc(4096, MOST_PIXELS * 4U);
	if (screen == NULL || shown == NULL || expected == NULL)
		return 2;
	memset(screen, 0x55, MOST_PIXELS * 4U);
	memset(shown, 0x55, MOST_PIXELS * 4U);
	memset(model, ' ', sizeof(model));
	if (!NEW_LOOK) {
		model_rows = 25U;
		model_scroll = 1U;
	}

	/* The look scene's size and order; the others take the default. */
	if (argc >= 5 && strcmp(argv[1], "look") == 0) {
		screen_width = (unsigned)atoi(argv[2]);
		screen_height = (unsigned)atoi(argv[3]);
		screen_rgbx = strcmp(argv[4], "rgbx") == 0;
	}
	screen_pixels = screen_width * screen_height;

	/* Runs the one scene asked for. */
	if (argc >= 2 && strcmp(argv[1], "quiet") == 0) {
		scene_quiet();
	} else if (argc >= 3 && strcmp(argv[1], "loud") == 0) {
		scene_loud(argv[2]);
	} else if (argc >= 2 && strcmp(argv[1], "reveal") == 0) {
		scene_reveal();
	} else if (argc >= 2 && strcmp(argv[1], "handed") == 0) {
		scene_handed();
	} else if (argc >= 5 && strcmp(argv[1], "look") == 0) {
		scene_look();
	} else if (argc >= 3 && strcmp(argv[1], "early") == 0) {
		scene_early((unsigned)atoi(argv[2]));
#if defined(TEST_ARM64)
	} else if (argc >= 2 && strcmp(argv[1], "watch") == 0) {
		scene_watch();
#endif
	} else {
		fprintf(stderr, "usage: %s quiet|loud LINE|reveal|handed|look W H rgbx|bgrx|early N|watch\n", argv[0]);
		return 2;
	}
	check(memcmp(screen, shown, screen_pixels * 4U) == 0, "every changed pixel is written through");

	/* The scene's verdict. */
	if (failures != 0)
		return 1;
	return 0;
}

/* Stubs of the processor and of what else the sources call. */
bool
hal_irq_disable(
	void)
{
	return false;
}

void
hal_irq_enable(
	void)
{
}

void *
hal_memset(
	void *destination,
	int value,
	size_t size)
{
	return memset(destination, value, size);
}

void *
hal_memcpy(
	void *destination,
	const void *source,
	size_t size)
{
	return memcpy(destination, source, size);
}

int
hal_printf(
	const char *format,
	...)
{
	(void)format;
	return 0;
}

#if defined(TEST_ARM64)

void
hal_irq_mask(
	int irq)
{
	(void)irq;
}

void
hal_dcache_clean_range(
	uintptr_t start,
	size_t size)
{
	show(start, size);
}

void
arm64_watch_self_check(
	void)
{
}

void
arm64_watch_note_char(
	int character)
{
	(void)character;
}

void
arm64_uart_init(
	void)
{
}

void
arm64_uart_putc(
	int character)
{
	(void)character;
	serial_bytes++;
}

/* Starts the console on a command line. */
static void
start(
	const char *line)
{
	struct arm64_fdt_info info;
	uintptr_t tree;

	/* The line, placed where the boot record says the device tree is. */
	snprintf(command_line, sizeof(command_line), "%s", line);
	memset(&info, 0, sizeof(info));
	tree = (uintptr_t)command_line - 1U - ARM64_DIRECT_BASE;
	info.bootargs_offset = 1U;
	info.bootargs_length = (uint32_t)strlen(line) + 1U;

	/* The console and the command line. */
	prekern_bsp_cons_init();
	arm64_boot_set_info(&info, tree);
}

/* Gives the console the screen. */
static void
attach(
	void)
{
	int error;

	/* The framebuffer, with alpha bits, and the console's use of it. */
	error = arm64_framebuffer_adopt((uint64_t)((uintptr_t)screen - ARM64_DIRECT_BASE), screen_pixels * 4U, screen_width, screen_height, screen_width * 4U, (uint32_t)screen_rgbx, ALPHA_BITS);
	check(error == 0, "the framebuffer is taken");
	arm64_cons_attach_screen();
}

/* Writes a text to the console. */
static void
put(
	const char *text)
{
	for (; *text != '\0'; text++) {
		written_bytes++;
		model_put(*text);
		hal_putc(*text);
	}
}

/* Reveals the console as a stop does. */
static void
reveal(
	void)
{
	arm64_cons_reveal_fatal();
}

/* Paints the model as the console of this architecture paints its grid. */
static void
reference_paint(
	void)
{
	reference_new();
}

#else

/* The board's names and the loader's handoff are not part of these scenes. */
void *
riscv64_board_handoff(
	const char *name)
{
	(void)name;
	return NULL;
}

int
riscv64_loader_take(
	const struct zbl6_riscv64_handoff *handoff,
	const struct riscv64_fdt_info *info,
	struct riscv64_loader_extras *extras)
{
	(void)handoff;
	(void)info;
	(void)extras;
	return RISCV64_LOADER_OK;
}

/* Starts the console on a command line. */
static void
start(
	const char *line)
{
	/* The command line, as the boot record keeps it. */
	snprintf(command_line, sizeof(command_line), "%s", line);
	riscv64_boot_set_command_line(command_line, sizeof(command_line));
}

/* Writes a drawn range through, as a board whose display misses the caches does. */
static void
flush_range(
	uintptr_t first,
	size_t length)
{
	show(first, length);
}

/* Gives the console the screen, as a board does. */
static void
attach(
	void)
{
	struct riscv64_fbcons_screen description;
	int error;

	memset(&description, 0, sizeof(description));
	description.address = (uintptr_t)screen;
	description.width = screen_width;
	description.height = screen_height;
	description.pitch = screen_width * 4U;
	description.format = KERN_BOOT_FRAMEBUFFER_BGRX8888;
	if (screen_rgbx)
		description.format = KERN_BOOT_FRAMEBUFFER_RGBX8888;
	description.flush = flush_range;
	error = riscv64_fbcons_attach(&description);
	check(error == HAL_OK, "the screen is attached");
}

/* Writes a text to the console. */
static void
put(
	const char *text)
{
	for (; *text != '\0'; text++) {
		written_bytes++;
		serial_bytes++;
		model_put(*text);
		riscv64_cons_putc(*text);
	}
}

/* Reveals the console as a stop does. */
static void
reveal(
	void)
{
	riscv64_cons_reveal_fatal();
}

/* Paints the model as the console of this architecture paints its grid. */
static void
reference_paint(
	void)
{
	const uint8_t *glyph;
	uint32_t value;
	unsigned row;
	unsigned column;
	unsigned line;
	unsigned bit;
	unsigned left;
	unsigned top;

	/* The 80x25 grid of 8x16 characters in the middle of a black screen, light grey. */
	memset(expected, 0, screen_pixels * 4U);
	left = (screen_width - 640U) / 2U;
	top = (screen_height - 400U) / 2U;
	for (row = 0; row < model_rows; row++) {
		for (column = 0; column < GRID_COLUMNS; column++) {
			glyph = &riscv64_font8x16[(uint8_t)model[row][column] * 16U];
			for (line = 0; line < 16U; line++) {
				for (bit = 0; bit < 8U; bit++) {
					value = 0;
					if ((glyph[line] & (0x80U >> bit)) != 0)
						value = 0xaaaaaaU;
					if (row == model_row && column == model_column && line >= 14U)
						value = 0xffffffU;
					expected[(size_t)(top + row * 16U + line) * screen_width + left + column * 8U + bit] = value;
				}
			}
		}
	}
}

#endif

/* Starts the console on a command line and gives it the screen. */
static void
setup(
	const char *line)
{
	start(line);
	attach();
	take_grid();
}

/* Takes into the model the grid the screen gives once it is attached. */
static void
take_grid(
	void)
{
	struct drv_text_layout layout;

	/* The old look keeps its 25 rows. */
	if (!NEW_LOOK)
		return;
	drv_text_layout_make(&layout, screen_width, screen_height);
	model_rows = layout.rows;
}

/* Copies a written-through range of the screen to what the display sees. */
static void
show(
	uintptr_t first,
	size_t length)
{
	uintptr_t base;

	/* Only ranges of the screen count, and they must lie inside it. */
	base = (uintptr_t)screen;
	if (first < base || first - base + length > (size_t)MOST_PIXELS * 4U)
		return;
	memcpy((uint8_t *)shown + (first - base), (const uint8_t *)screen + (first - base), length);
}

/* Paints the model as the shared text drawing paints it: black on white, the cursor reversed. */
static void
reference_new(
	void)
{
	struct drv_text_surface surface;
	struct drv_text_layout layout;
	uint16_t cells[GRID_COLUMNS];
	uint16_t cursor;
	unsigned row;
	unsigned column;

	/* A white screen with the grid's characters on it. */
	memset(&surface, 0, sizeof(surface));
	surface.pixels = expected;
	surface.width = screen_width;
	surface.height = screen_height;
	surface.stride = screen_width;
	surface.count = screen_pixels;
	surface.rgbx = screen_rgbx;
	drv_text_layout_make(&layout, screen_width, screen_height);
	drv_text_fill(&surface, 0, 0, screen_width, screen_height, 0xffffffU);
	for (row = 0; row < layout.rows; row++) {
		for (column = 0; column < layout.columns; column++)
			cells[column] = (uint16_t)(0x0700U | (uint8_t)model[row][column]);
		drv_text_draw(&surface, &layout, row, 0, cells, layout.columns, 0);
	}

	/* The cursor's cell, its colours swapped. */
	cursor = (uint16_t)(0x0700U | (uint8_t)model[model_row][model_column]);
	drv_text_draw(&surface, &layout, model_row, model_column, &cursor, 1, 1);
}

/* Follows one character in the model: a newline, or a printable character that wraps at the end of a row. */
static void
model_put(
	int character)
{
	if (character == '\n') {
		model_column = 0;
		model_row++;
	} else {
		if (model_column >= GRID_COLUMNS) {
			model_column = 0;
			model_row++;
		}
		if (model_row >= model_rows) {
			memmove(model[0], model[model_scroll], sizeof(model[0]) * (model_rows - model_scroll));
			memset(model[model_rows - model_scroll], ' ', sizeof(model[0]) * model_scroll);
			model_row -= model_scroll;
		}
		model[model_row][model_column] = (char)character;
		model_column++;
		if (model_column >= GRID_COLUMNS) {
			model_column = 0;
			model_row++;
		}
	}

	/* The grid moves up when the cursor leaves it. */
	if (model_row >= model_rows) {
		memmove(model[0], model[model_scroll], sizeof(model[0]) * (model_rows - model_scroll));
		memset(model[model_rows - model_scroll], ' ', sizeof(model[0]) * model_scroll);
		model_row -= model_scroll;
	}
}

/* Counts the pixels whose colour is not black. */
static unsigned
lit(
	const uint32_t *pixels)
{
	unsigned count;
	unsigned index;

	count = 0;
	for (index = 0; index < screen_pixels; index++) {
		if ((pixels[index] & COLOR_BITS) != 0)
			count++;
	}
	return count;
}

/* Records one condition of a scene. */
static void
check(
	int condition,
	const char *what)
{
	if (condition)
		return;
	printf("  failed: %s\n", what);
	failures++;
}

/* Compares the screen with the expected screen of the model, and the alpha bits of every pixel. */
static void
check_screen(
	const char *what)
{
	unsigned index;
	unsigned different;
	unsigned opaque;

	reference_paint();
	different = 0;
	opaque = 0;
	for (index = 0; index < screen_pixels; index++) {
		if ((screen[index] & COLOR_BITS) != (expected[index] & COLOR_BITS))
			different++;
		if ((screen[index] & ALPHA_BITS) != ALPHA_BITS)
			opaque++;
	}
	if (different != 0)
		printf("  %u pixels differ, %u lit, %u expected lit\n", different, lit(screen), lit(expected));
	check(different == 0, what);
	check(opaque == 0, "every pixel is opaque");
}

/* Writes more lines than the grid holds. */
static void
write_lines(
	void)
{
	char text[64];
	unsigned line;

	for (line = 0; line < SCENE_LINES; line++) {
		snprintf(text, sizeof(text), "hal: line %02u of the start\n", line);
		put(text);
	}
}

/* A quiet start paints nothing and the serial line carries every byte. */
static void
scene_quiet(
	void)
{
	setup("login=graphical kmsg=quiet");
	write_lines();
	check(lit(screen) == 0, "a quiet start leaves the screen black");
	check(serial_bytes == written_bytes, "the serial line carries every byte");
}

/* A start that does not ask for quiet draws the text. */
static void
scene_loud(
	const char *line)
{
	setup(line);
	write_lines();
	check_screen("a loud start draws the text");
}

/* The stop's reveal shows the lines so far and every one after it. */
static void
scene_reveal(
	void)
{
	uint32_t *before;

	setup("kmsg=quiet");
	write_lines();
	put("x0=0000000000000001 elr=ffff000040080000\n");
	check(lit(screen) == 0, "black before the reveal");

	reveal();
	check_screen("the reveal shows the lines so far");

	put("fatal: file.c:12: boom\n");
	check_screen("the lines after the reveal are drawn");

	/* A second reveal changes not one pixel. */
	before = malloc(screen_pixels * 4U);
	if (before == NULL)
		exit(2);
	memcpy(before, screen, screen_pixels * 4U);
	reveal();
	check(memcmp(before, screen, screen_pixels * 4U) == 0, "a second reveal changes nothing");
	free(before);
}

/* Once the kernel's console is published, a reveal paints nothing. */
static void
scene_handed(
	void)
{
	setup("kmsg=quiet");
	write_lines();
	kernel_putc = dummy_console;
	reveal();
	check(lit(screen) == 0, "no painting once the kernel's console is published");
}

/* A screen of a given size and order shows the text as the shared drawing paints it. */
static void
scene_look(
	void)
{
	setup("");
	write_lines();
	put("the last line, with no newline");
	check_screen("the screen is the shared drawing's");
}

/* Lines written before the screen is attached appear on it, the last ones kept. */
static void
scene_early(
	unsigned lines)
{
	char text[64];
	unsigned line;

	start("");
	for (line = 0; line < lines; line++) {
		snprintf(text, sizeof(text), "hal: early line %02u\n", line);
		put(text);
	}
	put("cursor here");
	attach();
	take_grid();
	check_screen("the early lines are on the screen");
	put("\nand after\n");
	check_screen("the text goes on");
}

#if defined(TEST_ARM64)
/* The stall report's cells are white letters on blue, and reach the grid's last row. */
static void
scene_watch(
	void)
{
	struct drv_text_layout layout;
	uint32_t blue;
	uint32_t white;
	uint32_t value;
	unsigned blues;
	unsigned whites;
	unsigned others;
	unsigned row;
	unsigned column;
	unsigned x;
	unsigned y;

	setup("");
	drv_text_layout_make(&layout, screen_width, screen_height);

	/* The cells the watch draws, one past the grid as well. */
	for (row = 0; row <= DRV_TEXT_ROWS; row++) {
		for (column = 0; column < DRV_TEXT_COLUMNS; column++)
			arm64_framebuffer_cell(row, column, 'W', 0x10U, 0);
	}

	/* Every pixel of the grid is the blue ground or the white letter. */
	blue = 0x1b4aa6U;
	white = 0xffffffU;
	blues = 0;
	whites = 0;
	others = 0;
	for (y = layout.top; y < layout.top + layout.rows * layout.cell_height; y++) {
		for (x = layout.left; x < layout.left + layout.columns * layout.cell_width; x++) {
			value = screen[(size_t)y * screen_width + x] & COLOR_BITS;
			if (value == blue)
				blues++;
			else if (value == white)
				whites++;
			else
				others++;
		}
	}
	check(others == 0, "only blue and white");
	check(blues > whites && whites > 0, "white letters on blue");

	/* The last row of the grid was painted. */
	value = screen[(size_t)(layout.top + layout.rows * layout.cell_height - 1U) * screen_width + layout.left] & COLOR_BITS;
	check(value == blue, "the last row is painted");
}
#endif

/* The published kernel console of the handed scene. */
static void
dummy_console(
	int c)
{
	(void)c;
}
