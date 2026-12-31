/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The arm64 early console.
 *
 * This exists so the HAL and the early part of kernel start-up have
 * somewhere to print. It is output only, and it writes to both the UART
 * and the framebuffer: the serial line is what a developer watches, and
 * the framebuffer is what a display shows, so a message that matters
 * before the kernel has a console device goes to both. Once the kernel
 * publishes a console through kernel_putc, every character goes there
 * instead and this code stops touching either.
 *
 * The console keeps a grid of text cells and paints it as the loader's text
 * screen and the kernel's console look: dark characters on a white screen.
 * The kernel's console takes the grid and the screen over from a copy of
 * them (drivers/generic/early-text.h).
 *
 * Input is not handled here. The UART's receive side belongs to a
 * driver, which turns its bytes into input events like any other
 * keyboard.
 *
 * The serial line is used only when the build asks for it
 * (the board's serial-console option, which defines ARM64_SERIAL_CONSOLE);
 * otherwise the UART is never set up or written.
 */

#include <hal/hal.h>
#include "drivers/generic/early-text.h"
#include "drivers/generic/text-draw.h"
#include "bsp.h"
#include "watch.h"
#include "framebuffer.h"
#include "uart.h"

/* The rows of the grid before a framebuffer is attached: the fewest a screen gives. */
#define CONS_EARLY_ROWS	24U

/* The rows the grid moves up at once when the cursor leaves it. */
#define CONS_SCROLL_ROWS	8U

/* The white of the screen and the black a quiet start keeps it, 0xRRGGBB. */
#define CONS_PAPER	0xffffffU
#define CONS_QUIET	0x000000U

/*
 * Whether the serial line carries the console.  The build defines
 * ARM64_SERIAL_CONSOLE for either board's serial-console option.
 */
#ifdef ARM64_SERIAL_CONSOLE
#define CONS_SERIAL	1
#else
#define CONS_SERIAL	0
#endif

/* Light grey on black, the default text attribute. */
#define CONS_ATTRIBUTE	0x07U

/*
 * One text cell of the console as it should look: a character and its
 * colour attribute.  The shadow grid keeps every cell, so the screen can
 * be repainted after scrolling.
 */
struct cell {
	uint8_t character;
	uint8_t attribute;
};

/*
 * The text of the whole screen.  Written only under the output lock;
 * blank cells from prekern_bsp_cons_init() on.
 */
static struct cell shadow[DRV_TEXT_ROWS][DRV_TEXT_COLUMNS];

/*
 * The rows of the grid in use: CONS_EARLY_ROWS until a framebuffer is
 * attached, then the rows its screen holds.  Changed only under the output
 * lock.
 */
static unsigned cons_rows;

/* Where the next character goes; changed only under the output lock. */
static unsigned cursor_row;
static unsigned cursor_column;

/*
 * The output lock: nonzero while one CPU renders.  Taken with interrupts
 * off, so output from an interrupt cannot interleave with a character
 * half drawn.
 */
static volatile unsigned output_lock;

/*
 * Whether nothing is painted: a quiet start keeps the screen black until the
 * kernel's console takes it, or until a stop has to be read on it.  The
 * serial line, the grid and the cursor go on all the same.  Set when a
 * framebuffer is attached and cleared by a stop's reveal; changed only under
 * the output lock.
 */
static bool cons_hidden;

/*
 * The copy of the screen the kernel's console goes on from.  Filled under
 * the output lock by arm64_cons_early_text(), and read by the caller after
 * that.
 */
static struct drv_early_text early_text;

static bool output_enter(void);
static void output_leave(bool interrupts_enabled);
static void draw_locked(unsigned row, unsigned column);
static void update_cursor_locked(void);
static void draw_all_locked(void);
static void fill_early_text_locked(const struct drv_text_layout *layout);
static void clear_row_locked(unsigned row);
static void clear_locked(void);
static void scroll_locked(void);
static void newline_locked(void);
static void putc_locked(int character);

/*
 * Writes one character to the early console, or to the kernel console
 * once the kernel has published one.
 */
void
hal_putc(
	int character)
{
	void (*kernel_output)(int c);
	bool interrupts_enabled;

	/* Keeps the character for a stall report, which shows the log's last lines. */
	arm64_watch_note_char(character);

	/* Delegates to the kernel console after the handover. */
	kernel_output = __atomic_load_n(&kernel_putc, __ATOMIC_ACQUIRE);
	if (kernel_output != NULL) {
		kernel_output(character);
		return;
	}

	/* Serializes character rendering with all console output. */
	interrupts_enabled = output_enter();

	/* Renders the character while no other output can interleave. */
	putc_locked(character);

	/* Lets the other output proceed. */
	output_leave(interrupts_enabled);
}

/*
 * Prepares the early console.
 *
 * This runs before kernel_entry(), so it may not allocate or block.
 */
void
prekern_bsp_cons_init(
	void)
{
	/* Brings up the serial line the HAL prints to, when the build uses it. */
	if (CONS_SERIAL)
		arm64_uart_init();

	/* Starts from a known grid and cursor position. */
	output_lock = 0;
	cursor_row = 0;
	cursor_column = 0;
	cons_rows = CONS_EARLY_ROWS;
	clear_locked();
}

/*
 * Leaves the UART receive interrupt masked for its driver.
 *
 * The early console does not read the serial line. It stays masked
 * until the input driver registers, so a byte that arrives during
 * start-up cannot raise an interrupt nobody handles.
 */
void
prekern_bsp_cons_irq_init(
	void)
{
	const struct arm64_fdt_info *info;

	/* Finds the UART's interrupt in the device tree's record. */
	info = arm64_boot_info();

	/* Keeps the line quiet until its driver claims it. */
	if (info != NULL && info->uart_irq != 0)
		hal_irq_mask((int)info->uart_irq);
}

/*
 * Takes the framebuffer the board found into the console: the grid takes the
 * screen's rows, and the screen turns white with the lines so far on it.  A
 * quiet start paints it black instead and keeps every later character off it.
 */
void
arm64_cons_attach_screen(
	void)
{
	const struct drv_text_layout *layout;
	bool interrupts_enabled;
	bool quiet;

	/* Reads the screen's grid and whether the start was asked to be quiet. */
	layout = arm64_framebuffer_layout();
	quiet = arm64_boot_parameter_given("kmsg=quiet");

	/* Takes the screen and paints it once as one step. */
	interrupts_enabled = output_enter();

	if (layout != NULL)
		cons_rows = layout->rows;
	cons_hidden = quiet;
	if (quiet) {
		arm64_framebuffer_clear(CONS_QUIET);
	} else {
		arm64_framebuffer_clear(CONS_PAPER);
		draw_all_locked();
	}

	output_leave(interrupts_enabled);
}

/*
 * Shows what a quiet start kept off the screen, so that a stop can be read
 * there.  Once the kernel has published its console, that console shows the
 * stop itself and nothing is painted here.
 */
void
arm64_cons_reveal_fatal(
	void)
{
	void (*kernel_output)(int c);
	bool interrupts_enabled;

	/* The kernel's console owns the screen once it is published. */
	kernel_output = __atomic_load_n(&kernel_putc, __ATOMIC_ACQUIRE);
	if (kernel_output != NULL)
		return;

	/* Paints the whole grid once, and every character from now on. */
	interrupts_enabled = output_enter();

	if (cons_hidden) {
		cons_hidden = false;
		arm64_framebuffer_clear(CONS_PAPER);
		draw_all_locked();
	}

	output_leave(interrupts_enabled);
}

/*
 * Copies what the screen shows for the kernel's console to go on from.
 * Returns NULL without a framebuffer, while a quiet start keeps the screen
 * black, and once the framebuffer was given up.
 */
const struct drv_early_text *
arm64_cons_early_text(
	void)
{
	const struct drv_text_layout *layout;
	const struct drv_early_text *taken;
	bool interrupts_enabled;
	int ready;

	/* Copies the grid as it stands, with no character half drawn. */
	interrupts_enabled = output_enter();

	taken = NULL;
	ready = arm64_framebuffer_ready();
	layout = arm64_framebuffer_layout();
	if (ready && layout != NULL && !cons_hidden) {
		fill_early_text_locked(layout);
		taken = &early_text;
	}

	output_leave(interrupts_enabled);

	/* Succeeded: the copy, or NULL when there is nothing to go on from. */
	return taken;
}

/*
 * Gives the framebuffer up to the kernel's console, which took the early
 * console's window of it over and removes it.  The kernel prints through
 * its own console by then, so nothing here paints again; the view goes
 * under the output lock all the same, so that a character that began
 * before the hand-over finishes before the window goes.
 */
void
arm64_cons_framebuffer_release(
	void)
{
	bool interrupts_enabled;

	/* Waits for a character being painted, then keeps the next ones off the framebuffer. */
	interrupts_enabled = output_enter();

	/* Detaches the early console from the framebuffer. */
	arm64_framebuffer_forget();

	/* Lets the other output proceed. */
	output_leave(interrupts_enabled);
}

/* Acquires the output lock with interrupts disabled. */
static bool
output_enter(
	void)
{
	bool interrupts_enabled;
	unsigned previous;
	unsigned tries;

	/* Keeps rendering atomic against interrupt-context output. */
	interrupts_enabled = hal_irq_disable();

	/* Spins until this CPU owns the output lock, now and then looking for its own stall. */
	tries = 0;
	for (;;) {
		previous = __atomic_exchange_n(&output_lock, 1U, __ATOMIC_ACQUIRE);
		if (previous == 0U)
			break;

		/* Lets the other hardware thread run while the owner renders. */
		__asm__ volatile("yield" : : : "memory");

		/* Now and then checks whether this CPU itself has stalled. */
		tries++;
		if ((tries % ARM64_WATCH_SPIN_INTERVAL) == 0)
			arm64_watch_self_check();
	}

	/* Succeeded: the interrupt state the release has to restore. */
	return interrupts_enabled;
}

/* Releases the output lock and restores the caller's interrupt state. */
static void
output_leave(
	bool interrupts_enabled)
{
	/* Publishes every pending cell write before releasing. */
	__atomic_store_n(&output_lock, 0U, __ATOMIC_RELEASE);

	/* Restores interrupts only when they were previously enabled. */
	if (interrupts_enabled)
		hal_irq_enable();
}

/* Paints one stored cell onto the framebuffer. */
static void
draw_locked(
	unsigned row,
	unsigned column)
{
	const struct cell *c;

	/* A quiet start paints nothing. */
	if (cons_hidden)
		return;

	/* A cell outside the grid has nothing to paint. */
	if (row >= cons_rows || column >= DRV_TEXT_COLUMNS)
		return;

	/* Paints the cell's character in its attribute. */
	c = &shadow[row][column];
	arm64_framebuffer_cell(row, column, c->character, c->attribute, 0);
}

/* Draws the cursor at the tracked position. */
static void
update_cursor_locked(
	void)
{
	const struct cell *c;

	/* A quiet start paints nothing. */
	if (cons_hidden)
		return;

	/* Draws the cell the next character goes to with its colours swapped. */
	c = &shadow[cursor_row][cursor_column];
	arm64_framebuffer_cell(cursor_row, cursor_column, c->character, c->attribute, 1);
}

/* Paints every cell of the grid and the cursor. */
static void
draw_all_locked(
	void)
{
	unsigned row;
	unsigned column;

	/* Paints each row, left to right. */
	for (row = 0; row < cons_rows; row++) {
		for (column = 0; column < DRV_TEXT_COLUMNS; column++)
			draw_locked(row, column);
	}

	/* Puts the cursor back on its cell. */
	update_cursor_locked();
}

/* Writes the grid, the cursor and the place of the grid into the copy for the kernel's console. */
static void
fill_early_text_locked(
	const struct drv_text_layout *layout)
{
	uint32_t width;
	uint32_t height;
	const struct cell *c;
	unsigned row;
	unsigned column;

	/* The screen and the grid's place on it. */
	arm64_framebuffer_size(&width, &height);
	early_text.version = DRV_EARLY_TEXT_VERSION;
	early_text.width = width;
	early_text.height = height;
	early_text.columns = layout->columns;
	early_text.rows = layout->rows;
	early_text.cell_width = layout->cell_width;
	early_text.cell_height = layout->cell_height;
	early_text.left = layout->left;
	early_text.top = layout->top;
	early_text.cursor_row = cursor_row;
	early_text.cursor_column = cursor_column;

	/* The cells, row after row of the screen's columns. */
	for (row = 0; row < layout->rows; row++) {
		for (column = 0; column < layout->columns; column++) {
			c = &shadow[row][column];
			early_text.cells[row * layout->columns + column] = (uint16_t)(((uint16_t)c->attribute << 8) | c->character);
		}
	}
}

/* Fills one row with blanks. */
static void
clear_row_locked(
	unsigned row)
{
	unsigned column;

	/* Rejects a row outside the grid. */
	if (row >= DRV_TEXT_ROWS)
		return;

	/* Blanks every cell of the row, painting those on the screen. */
	for (column = 0; column < DRV_TEXT_COLUMNS; column++) {
		shadow[row][column].character = ' ';
		shadow[row][column].attribute = CONS_ATTRIBUTE;
		draw_locked(row, column);
	}
}

/* Clears the grid and homes the cursor. */
static void
clear_locked(
	void)
{
	unsigned row;

	/* Blanks every row, the ones no screen shows yet as well. */
	for (row = 0; row < DRV_TEXT_ROWS; row++)
		clear_row_locked(row);

	/* Returns the cursor to the top-left cell. */
	cursor_row = 0;
	cursor_column = 0;
	update_cursor_locked();
}

/*
 * Moves the grid up so that the cursor, just below it, is inside again, and
 * paints the whole grid: nothing that stays where it was is trusted, since a
 * stall report may have painted over the screen.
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

	/* Shifts the stored rows up. */
	for (row = lines; row < cons_rows; row++) {
		for (column = 0; column < DRV_TEXT_COLUMNS; column++)
			shadow[row - lines][column] = shadow[row][column];
	}

	/* Blanks the rows exposed at the bottom. */
	for (row = cons_rows - lines; row < cons_rows; row++) {
		for (column = 0; column < DRV_TEXT_COLUMNS; column++) {
			shadow[row][column].character = ' ';
			shadow[row][column].attribute = CONS_ATTRIBUTE;
		}
	}

	cursor_row -= lines;
	draw_all_locked();
}

/* Advances the cursor to the start of the next line. */
static void
newline_locked(
	void)
{
	/* Returns to the first column of the following row. */
	cursor_column = 0;
	cursor_row++;

	/* Scrolls instead of leaving the last row. */
	if (cursor_row >= cons_rows)
		scroll_locked();
}

/* Renders one character at the cursor. */
static void
putc_locked(
	int character)
{
	uint8_t stored;

	/* The serial line, when the build uses it, carries every byte, control characters too. */
	if (CONS_SERIAL)
		arm64_uart_putc(character);

	/* Removes the cursor before the cell under it changes. */
	draw_locked(cursor_row, cursor_column);

	/* Acts on a control character instead of storing it in a cell. */
	if (character == '\n') {
		/* A new line moves to the start of the next row. */
		newline_locked();
		update_cursor_locked();
		return;
	} else if (character == '\r') {
		/* A carriage return moves to the start of the row. */
		cursor_column = 0;
		update_cursor_locked();
		return;
	} else if (character == '\b') {
		/* Steps back and erases within the current row only. */
		if (cursor_column > 0)
			cursor_column--;
		shadow[cursor_row][cursor_column].character = ' ';
		draw_locked(cursor_row, cursor_column);
		update_cursor_locked();
		return;
	} else if (character == '\t') {
		/* Advances to the next eight-column stop. */
		cursor_column = (cursor_column + 8U) & ~7U;

		/* Wraps when the stop leaves the row. */
		if (cursor_column >= DRV_TEXT_COLUMNS)
			newline_locked();
		update_cursor_locked();
		return;
	}

	/* Wraps before writing past the end of the row. */
	if (cursor_column >= DRV_TEXT_COLUMNS)
		newline_locked();

	/* Keeps a printable character, and substitutes anything else. */
	stored = '?';
	if (character >= 0x20 && character < 0x7f)
		stored = (uint8_t)character;

	/* Stores and paints the cell, then moves past it. */
	shadow[cursor_row][cursor_column].character = stored;
	shadow[cursor_row][cursor_column].attribute = CONS_ATTRIBUTE;
	draw_locked(cursor_row, cursor_column);
	cursor_column++;

	/* Wraps to the next line at the end of the row. */
	if (cursor_column >= DRV_TEXT_COLUMNS)
		newline_locked();
	update_cursor_locked();
}
