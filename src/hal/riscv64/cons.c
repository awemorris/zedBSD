/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The riscv64 early text console.
 *
 * The HAL and the early kernel print through hal_putc(), which writes each
 * character to the firmware's console and here.  The console keeps a grid
 * of text cells from the first character on, so that the lines
 * printed before a board's screen is attached appear on it once it is;
 * from then on each change is drawn as it is made and written through to
 * the display.  The kernel's console takes the grid and the screen over
 * from a copy of them (drivers/generic/early-text.h); once the kernel
 * publishes its own console, hal_putc() no longer comes here.
 */

#include <hal/hal.h>
#include "drivers/generic/early-text.h"
#include "drivers/generic/text-draw.h"
#include "bootinfo.h"
#include "spin.h"
#include "cons.h"
#include "fbcons.h"

/* Light grey on black, the default text attribute. */
#define CONS_ATTRIBUTE	0x07U

/* The rows of the grid before a screen is attached: the fewest a screen gives. */
#define CONS_EARLY_ROWS	24U

/* The rows the grid moves up at once when the cursor leaves it. */
#define CONS_SCROLL_ROWS	8U

/* The white of the screen and the black a quiet start keeps it, 0xRRGGBB. */
#define CONS_PAPER	0xffffffU
#define CONS_QUIET	0x000000U

/*
 * One text cell as the console keeps it.
 */
struct cons_cell {
	uint8_t character;
	uint8_t attribute;
};

/*
 * The grid as it should look.  Kept under cons_lock; a zero character is a
 * cell never written, drawn as a blank.
 */
static struct cons_cell cons_grid[DRV_TEXT_ROWS][DRV_TEXT_COLUMNS];

/*
 * The rows of the grid in use: CONS_EARLY_ROWS until a screen is attached,
 * then the rows that screen holds.  Kept under cons_lock.
 */
static unsigned cons_rows = CONS_EARLY_ROWS;

/* The cursor's row in cons_grid, kept under cons_lock. */
static unsigned cons_row;

/* The cursor's column in cons_grid, kept under cons_lock. */
static unsigned cons_column;

/* Guards the grid, the cursor and the drawing; zero when free. */
static volatile unsigned cons_lock;

/*
 * Whether nothing is painted: a quiet start keeps the screen black until the
 * kernel's console takes it, or until a stop has to be read on it.  The grid
 * and the cursor go on all the same.  Set when a screen is attached and
 * cleared by a stop's reveal; changed only under cons_lock.
 */
static bool cons_hidden;

/*
 * The copy of the screen the kernel's console goes on from.  Filled under
 * cons_lock by riscv64_cons_early_text(), and read by the caller after
 * that.
 */
static struct drv_early_text early_text;

static void fill_early_text_locked(const struct drv_text_layout *layout);
static void paint_cell_locked(unsigned row, unsigned column);
static void draw_cell_locked(unsigned row, unsigned column);
static void draw_all_locked(void);
static void newline_locked(void);
static void scroll_locked(void);
static void putc_locked(int character);

/*
 * Writes one character to the console.
 */
void
riscv64_cons_putc(
	int character)
{
	bool enabled;

	/* Changes the grid and draws it as one step against other harts and handlers. */
	enabled = riscv64_spin_lock(&cons_lock);

	putc_locked(character);

	riscv64_spin_unlock(&cons_lock, enabled);
}

/*
 * Takes the screen just attached: the grid takes its rows and the screen
 * turns white with the lines printed before it on it.  A quiet start paints
 * it black instead and keeps every later character off it.
 */
void
riscv64_cons_redraw(
	void)
{
	const struct drv_text_layout *layout;
	bool enabled;
	bool quiet;

	/* Reads the screen's grid and whether the start was asked to be quiet. */
	layout = riscv64_fbcons_layout();
	quiet = riscv64_boot_parameter_given("kmsg=quiet");

	/* Takes the screen and paints it once as one step. */
	enabled = riscv64_spin_lock(&cons_lock);

	if (layout != NULL)
		cons_rows = layout->rows;
	cons_hidden = quiet;
	if (quiet) {
		riscv64_fbcons_clear(CONS_QUIET);
	} else {
		riscv64_fbcons_clear(CONS_PAPER);
		draw_all_locked();
	}

	riscv64_spin_unlock(&cons_lock, enabled);
}

/*
 * Shows what a quiet start kept off the screen, so that a stop can be read
 * there.  Once the kernel has published its console, that console shows the
 * stop itself and nothing is painted here.
 */
void
riscv64_cons_reveal_fatal(
	void)
{
	void (*kernel_output)(int c);
	bool enabled;

	/* The kernel's console owns the screen once it is published. */
	kernel_output = __atomic_load_n(&kernel_putc, __ATOMIC_ACQUIRE);
	if (kernel_output != NULL)
		return;

	/* Paints the whole grid once, and every character from now on. */
	enabled = riscv64_spin_lock(&cons_lock);

	if (cons_hidden) {
		cons_hidden = false;
		riscv64_fbcons_clear(CONS_PAPER);
		draw_all_locked();
	}

	riscv64_spin_unlock(&cons_lock, enabled);
}

/*
 * Copies what the screen shows for the kernel's console to go on from.
 * Returns NULL without a screen, while a quiet start keeps it black, and
 * once the screen was given up.
 */
const struct drv_early_text *
riscv64_cons_early_text(
	void)
{
	const struct drv_text_layout *layout;
	const struct drv_early_text *taken;
	bool enabled;
	int ready;

	/* Copies the grid as it stands, with no character half drawn. */
	enabled = riscv64_spin_lock(&cons_lock);

	taken = NULL;
	ready = riscv64_fbcons_ready();
	layout = riscv64_fbcons_layout();
	if (ready && layout != NULL && !cons_hidden) {
		fill_early_text_locked(layout);
		taken = &early_text;
	}

	riscv64_spin_unlock(&cons_lock, enabled);

	/* Succeeded: the copy, or NULL when there is nothing to go on from. */
	return taken;
}

/*
 * Gives the screen up to the kernel's console, which took the early
 * console's window of it over and removes it.  The kernel prints through
 * its own console by then, so nothing here draws again; the screen goes
 * under the console's lock all the same, so that a character that began
 * before the hand-over finishes before the window goes.
 */
void
riscv64_cons_detach_screen(
	void)
{
	bool enabled;

	/* Waits for a character being drawn, then keeps the next ones off the screen. */
	enabled = riscv64_spin_lock(&cons_lock);

	riscv64_fbcons_detach();

	riscv64_spin_unlock(&cons_lock, enabled);
}

/* Writes the grid, the cursor and the place of the grid into the copy for the kernel's console. */
static void
fill_early_text_locked(
	const struct drv_text_layout *layout)
{
	uint32_t width;
	uint32_t height;
	const struct cons_cell *cell;
	uint16_t word;
	unsigned row;
	unsigned column;

	/* The screen and the grid's place on it. */
	riscv64_fbcons_size(&width, &height);
	early_text.version = DRV_EARLY_TEXT_VERSION;
	early_text.width = width;
	early_text.height = height;
	early_text.columns = layout->columns;
	early_text.rows = layout->rows;
	early_text.cell_width = layout->cell_width;
	early_text.cell_height = layout->cell_height;
	early_text.left = layout->left;
	early_text.top = layout->top;
	early_text.cursor_row = cons_row;
	early_text.cursor_column = cons_column;

	/* The cells, row after row of the screen's columns; one never written is a blank. */
	for (row = 0; row < layout->rows; row++) {
		for (column = 0; column < layout->columns; column++) {
			cell = &cons_grid[row][column];
			word = (uint16_t)((CONS_ATTRIBUTE << 8) | ' ');
			if (cell->character != 0)
				word = (uint16_t)(((uint16_t)cell->attribute << 8) | cell->character);
			early_text.cells[row * layout->columns + column] = word;
		}
	}
}

/* Paints one cell of the grid, a blank for one never written, without writing it through. */
static void
paint_cell_locked(
	unsigned row,
	unsigned column)
{
	const struct cons_cell *cell;
	int character;
	int cursor;
	uint8_t attribute;

	/* A cell never written is a blank in the default colours. */
	cell = &cons_grid[row][column];
	character = cell->character;
	attribute = cell->attribute;
	if (character == 0) {
		character = ' ';
		attribute = CONS_ATTRIBUTE;
	}

	/* Draws the cell, its colours swapped when it is the cursor's. */
	cursor = 0;
	if (row == cons_row && column == cons_column)
		cursor = 1;
	riscv64_fbcons_cell(row, column, character, attribute, cursor);
}

/* Draws one cell of the grid and writes it through to the display. */
static void
draw_cell_locked(
	unsigned row,
	unsigned column)
{
	/* A quiet start paints nothing. */
	if (cons_hidden)
		return;

	/* Paints the cell, then writes its pixel rows through. */
	paint_cell_locked(row, column);
	riscv64_fbcons_flush_cell(row, column);
}

/* Draws every cell of the grid and writes the grid through once. */
static void
draw_all_locked(
	void)
{
	unsigned row;
	unsigned column;

	/* A quiet start paints and writes through nothing. */
	if (cons_hidden)
		return;

	/* Paints each row, left to right. */
	for (row = 0; row < cons_rows; row++) {
		for (column = 0; column < DRV_TEXT_COLUMNS; column++)
			paint_cell_locked(row, column);
	}

	/* Writes every pixel row of the grid through, each once. */
	riscv64_fbcons_flush_grid();
}

/* Moves the cursor to the start of the next line, scrolling at the bottom. */
static void
newline_locked(
	void)
{
	unsigned old_row;
	unsigned old_column;

	/* The cell the cursor leaves loses its cursor. */
	old_row = cons_row;
	old_column = cons_column;
	cons_column = 0;
	cons_row++;
	if (old_column < DRV_TEXT_COLUMNS)
		draw_cell_locked(old_row, old_column);

	/* Scrolls instead of leaving the last row. */
	if (cons_row >= cons_rows) {
		scroll_locked();
		return;
	}

	/* Shows the cursor at its new place. */
	draw_cell_locked(cons_row, cons_column);
}

/*
 * Moves the grid up so that the cursor, just below it, is inside again,
 * blanks the rows at the bottom and repaints the whole grid.
 */
static void
scroll_locked(
	void)
{
	unsigned lines;
	unsigned row;
	unsigned column;

	/* The rows that go at once, never more than the grid holds. */
	lines = CONS_SCROLL_ROWS;
	if (lines > cons_rows)
		lines = cons_rows;

	/* Shifts the rows up. */
	for (row = lines; row < cons_rows; row++) {
		for (column = 0; column < DRV_TEXT_COLUMNS; column++)
			cons_grid[row - lines][column] = cons_grid[row][column];
	}

	/* Blanks the rows exposed at the bottom. */
	for (row = cons_rows - lines; row < cons_rows; row++) {
		for (column = 0; column < DRV_TEXT_COLUMNS; column++) {
			cons_grid[row][column].character = 0;
			cons_grid[row][column].attribute = 0;
		}
	}

	/* Repaints the moved screen. */
	cons_row -= lines;
	draw_all_locked();
}

/* Puts one character at the cursor. */
static void
putc_locked(
	int character)
{
	unsigned column;

	/* A newline moves to the next line. */
	if (character == '\n') {
		newline_locked();
		return;
	}

	/* A carriage return moves to the line's start. */
	if (character == '\r') {
		column = cons_column;
		cons_column = 0;
		if (column < DRV_TEXT_COLUMNS)
			draw_cell_locked(cons_row, column);
		draw_cell_locked(cons_row, cons_column);
		return;
	}

	/* A backspace steps back and erases within the line. */
	if (character == '\b') {
		column = cons_column;
		if (cons_column > 0)
			cons_column--;
		cons_grid[cons_row][cons_column].character = ' ';
		cons_grid[cons_row][cons_column].attribute = CONS_ATTRIBUTE;
		if (column < DRV_TEXT_COLUMNS)
			draw_cell_locked(cons_row, column);
		draw_cell_locked(cons_row, cons_column);
		return;
	}

	/* A tab moves to the next eight-column stop, wrapping past the row's end. */
	if (character == '\t') {
		/* Takes the cursor off its cell and moves it to the stop. */
		column = cons_column;
		cons_column = (cons_column + 8U) & ~7U;
		if (column < DRV_TEXT_COLUMNS)
			draw_cell_locked(cons_row, column);

		/* A stop past the row's end starts the next line. */
		if (cons_column >= DRV_TEXT_COLUMNS) {
			newline_locked();
			return;
		}

		/* Shows the cursor at the stop. */
		draw_cell_locked(cons_row, cons_column);
		return;
	}

	/* Wraps before writing past the end of the row. */
	if (cons_column >= DRV_TEXT_COLUMNS)
		newline_locked();

	/* Stores a printable character, or a question mark for anything else. */
	cons_grid[cons_row][cons_column].character = '?';
	if (character >= 0x20 && character < 0x7f)
		cons_grid[cons_row][cons_column].character = (uint8_t)character;
	cons_grid[cons_row][cons_column].attribute = CONS_ATTRIBUTE;

	/* Moves the cursor on and draws the written cell and the cursor's. */
	column = cons_column;
	cons_column++;
	draw_cell_locked(cons_row, column);
	if (cons_column < DRV_TEXT_COLUMNS)
		draw_cell_locked(cons_row, cons_column);
}
