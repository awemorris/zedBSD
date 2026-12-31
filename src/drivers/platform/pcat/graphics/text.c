/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The PC/AT text console layer.
 *
 * /dev/graphics owns the display, so character output lives here beside the
 * graphics backend rather than in the HAL. This layer owns the cell array,
 * the cursor and scrolling; /dev/console owns the terminal discipline above
 * it.  On a framebuffer the screen looks as the loader's text screen does,
 * a grid of characters in the middle of a white screen
 * (drivers/generic/text-draw.h), and goes on from the hardware layer's early
 * console; without a framebuffer the VGA text memory holds the cells.
 */

#include <uapi/errno.h>
#include <drivers/kapi/device-io.h>
#include <drivers/kapi/text-display.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/lock.h>
#include <drivers/kapi/pmem.h>
#include <drivers/kapi/clock.h>
#include <drivers/kapi/thread.h>
#include <drivers/kapi/atomic.h>
#include <drivers/kapi/cpu.h>
#include <drivers/kapi/platform.h>
#include <drivers/kapi/sched-priority.h>
#include <stddef.h>
#include <stdint.h>

#include "drivers/generic/text-draw.h"
#include "backend.h"
#include "early-screen.h"
#include "splash.h"
#include "text.h"
#include "../serial-mirror.h"

#ifdef KERN_TEST_TEXT_END_SECONDS
#include <drivers/kapi/platform.h>
#endif

/*
 * How often the splash's spinner is looked at while no line comes, and how
 * many times at most (two minutes; milliseconds).  The spinner keeps its
 * own time and draws only when a step has passed, so a look much shorter
 * than its step only keeps the turns even.
 */
#define TEXT_SPLASH_TICK_MS	25U
#define TEXT_SPLASH_TICKS_MAX	4800U

/* How many times a fatal stop tries text_lock before it draws without it. */
#define TEXT_FATAL_LOCK_SPINS	50000000U

/*
 * How many times a character the HAL printed tries text_lock, held by
 * another CPU, before it is left off the screen: a tenth of what a fatal
 * stop tries, which is tens of milliseconds, so that a redraw or a scroll
 * of the screen that another CPU is in the middle of does not cost the HAL
 * its text.
 */
#define TEXT_TRY_LOCK_SPINS	5000000U

/* What text_try_lock() reports when this CPU holds text_lock itself. */
#define TEXT_TRY_SELF		(-1)

/* The legacy aperture, and text memory's offset and geometry inside it. */
#define TEXT_VGA_APERTURE	0x000a0000U
#define TEXT_VGA_APERTURE_SIZE	0x00020000U
#define TEXT_VGA_OFFSET		0x00018000U
#define TEXT_VGA_COLUMNS	80U
#define TEXT_VGA_ROWS		25U
#define TEXT_VGA_CELL_WIDTH	8U
#define TEXT_VGA_CELL_HEIGHT	16U
#define TEXT_VGA_CRTC_INDEX	0x03d4U
#define TEXT_VGA_CRTC_DATA	0x03d5U
#define TEXT_VGA_CURSOR_HIGH	0x0eU
#define TEXT_VGA_CURSOR_LOW	0x0fU
#define TEXT_VGA_CURSOR_START	0x0aU
#define TEXT_VGA_CURSOR_END	0x0bU
#define TEXT_VGA_CURSOR_OFF	0x20U

/* Where the characters actually land. */
enum text_surface {
	TEXT_SURFACE_NONE,
	TEXT_SURFACE_FRAMEBUFFER,
	TEXT_SURFACE_VGA_TEXT
};

/* One VGA text cell: character in the low byte, attribute in the high byte. */
static uint16_t text_cells[DRV_TEXT_ROWS * DRV_TEXT_COLUMNS];

/*
 * The scratch the early console's cells are copied into before they are
 * written to text_cells, so that a copy that fails leaves the grid alone.
 * It is too large for a kernel stack.  Used only by drv_pcat_text_init(),
 * under text_lock, on the boot CPU, once.
 */
static struct pcat_early_screen_copy text_early_copy;

static struct spinlock text_lock;

/*
 * Where the grid stands on the screen and the memory it is drawn into (no
 * pixels for text memory, or while the framebuffer is not mapped); the
 * columns and rows of the grid.
 */
static struct drv_text_layout text_layout;
static struct drv_text_surface text_target;
static unsigned text_columns;
static unsigned text_rows;
static unsigned text_cursor_row;
static unsigned text_cursor_column;
static int text_cursor_visible = 1;
static int text_ready;
static enum text_surface text_surface;
static volatile uint16_t *text_vram;

/*
 * A quiet console (the boot parameter kmsg=quiet): the cells
 * are kept but not drawn, so the boot logo stays on the screen, until the
 * console is revealed (a reader on it, a diagnostic that bypasses the log).
 * Protected by text_lock.
 */
static int text_hidden;

/*
 * Whether the console was hidden when it was suspended: one revealed while
 * it could not draw has to be drawn when it goes on.  Protected by text_lock.
 */
static int text_hidden_at_suspend;

/*
 * Whether the splash's spinner has ended for good (a display was taken
 * for graphics): it is not drawn again, by a log record or by its ticker.
 * Protected by text_lock.
 */
static int text_splash_ended;

/*
 * Whether the console has left the display (a GPU flipped its first image
 * there): nothing is drawn on the surface, by a write, a resume, a reveal
 * or a fatal stop, while the cells keep following the characters.  Set by
 * the end and cleared by a restart (the display core gave the display back),
 * under text_lock and read atomically, also by a fatal stop that draws
 * without the lock.
 */
static int text_ended;

/*
 * Whether a panic report has found text_lock held too long, so its
 * characters are written without trying the lock again.  Written only
 * by the stopping CPU with interrupts disabled.
 */
static int text_fatal_lockless;

/*
 * Whether a character the HAL printed found text_lock kept by another CPU
 * for too long: the characters after it are left off the screen, apart from
 * the end of a line, which tries again.  Read and written atomically.
 */
static int text_try_skip;

#ifdef KERN_TEST_TEXT_END_SECONDS
/*
 * The console's own end, KERN_TEST_TEXT_END_SECONDS after the layer is up:
 * what kern_text_end() returned (text_end_test_result), and 1 once it has
 * returned (text_end_test_done).  Written once, by the thread that asks.
 * Nothing in the kernel reads them; they are volatile so that both stores
 * and both symbols stay in the image for a debugger.
 */
static volatile int text_end_test_result;
static volatile int text_end_test_done;

/* Whether the thread that ends the console was started; written by the layer's set-up only. */
static int text_end_test_started;
#endif

static void draw_cell_locked(unsigned row, unsigned column, int cursor);
static void redraw_locked(void);
static void paint_locked(void);
static void scroll_locked(void);
static void putc_locked(int character);
static void screen_putc_locked(int character);
static int text_line_write(const char *bytes, size_t length);
static void text_draw(int character);
static void text_putc_fatal(int character);
static int text_try_lock(int character);
static int text_putc_try(int character);
static int vga_text_attach_locked(void);
static void vga_cursor_locked(void);
static void text_splash_ticker(void *argument);
static void text_splash_ticker_start(void);
static int cells_live_locked(void);
#ifdef KERN_TEST_TEXT_END_SECONDS
static void text_end_test_start(void);
static void text_end_test(void *argument);
#endif

/*
 * Renders retained text cells into an independent RAM image without reading display memory.
 *
 * The image is the whole screen, its margins white, at half its size when the
 * characters are drawn at twice their size; a quiet console's image is black.
 * Only the image is drawn into, under the text lock.
 */
int
drv_pcat_text_snapshot(
	struct kern_text_snapshot *snapshot)
{
	struct drv_text_surface surface;
	struct drv_text_layout layout;
	uint32_t letter;
	uint32_t paper;
	unsigned long irq;
	size_t required;
	unsigned scale;
	unsigned row;
	unsigned index;

	/* Rejects an absent request before acquiring the renderer's state lock. */
	if (snapshot == NULL)
		return EINVAL;

	/* Geometry and retained cells belong to the same locked text-grid snapshot. */
	irq = spin_lock_irqsave(&text_lock);

	/* A machine with no attached grid cannot provide useful snapshot geometry. */
	if (text_surface == TEXT_SURFACE_NONE ||
	    text_columns == 0U ||
	    text_rows == 0U) {
		spin_unlock_irqrestore(&text_lock, irq);
		return ENODEV;
	}

	/* The screen's size bounds these products; the grid's rows end at text_bottom. */
	scale = text_layout.scale;
	snapshot->width = text_target.width / scale;
	snapshot->height = text_target.height / scale;
	snapshot->stride = snapshot->width * sizeof(uint32_t);
	snapshot->text_bottom = text_layout.top / scale + text_rows * (text_layout.cell_height / scale);
	required = (size_t)snapshot->stride * snapshot->height;

	/* Geometry queries never touch a pixel destination. */
	if (snapshot->pixels == NULL) {
		spin_unlock_irqrestore(&text_lock, irq);
		if (snapshot->bytes != 0U)
			return EINVAL;
		return 0;
	}

	/* Refuses partial destinations before painting any cell or cursor pixel. */
	if (snapshot->bytes < required) {
		spin_unlock_irqrestore(&text_lock, irq);
		return ENOSPC;
	}

	/* The image as a surface of its own, tightly packed BGRA8888. */
	surface.pixels = snapshot->pixels;
	surface.width = snapshot->width;
	surface.height = snapshot->height;
	surface.stride = snapshot->width;
	surface.count = (uint64_t)snapshot->width * snapshot->height;
	surface.rgbx = 0;

	/*
	 * A quiet console shows none of its text: its image is
	 * black, so a display given back to the console between two graphical
	 * owners (the greeter and the session) stays dark until it is revealed.
	 */
	if (text_hidden) {
		drv_text_fill(&surface, 0U, 0U, surface.width, surface.height, 0U);
		spin_unlock_irqrestore(&text_lock, irq);
		return 0;
	}

	/* The grid at the image's size. */
	layout = text_layout;
	layout.scale = 1U;
	layout.cell_width /= scale;
	layout.cell_height /= scale;
	layout.left /= scale;
	layout.top /= scale;

	/* White paper, the rows of cells, and the cursor. */
	drv_text_colors(DRV_PCAT_TEXT_ATTRIB_NORMAL, 0, &letter, &paper);
	drv_text_fill(&surface, 0U, 0U, surface.width, surface.height, paper);
	for (row = 0; row < text_rows; row++)
		drv_text_draw(&surface, &layout, row, 0U, &text_cells[row * text_columns], text_columns, 0);
	if (text_cursor_row < text_rows && text_cursor_column < text_columns) {
		index = text_cursor_row * text_columns + text_cursor_column;
		drv_text_draw(&surface, &layout, text_cursor_row, text_cursor_column, &text_cells[index], 1U, text_cursor_visible);
	}

	spin_unlock_irqrestore(&text_lock, irq);

	/* Succeeded: the independent snapshot contains all retained cells and the current cursor. */
	return 0;
}

/*
 * Draws one cell, optionally with the cursor inversion applied.
 */
static void
draw_cell_locked(
	unsigned row,
	unsigned column,
	int cursor)
{
	uint16_t *cell;

	/* Rejects a cell outside the live geometry. */
	if (!text_ready || row >= text_rows || column >= text_columns)
		return;

	/* A quiet console keeps its cells off the screen. */
	if (text_hidden)
		return;

	cell = &text_cells[row * text_columns + column];

	/*
	 * Text memory takes the cell word as it stands. The cursor is the
	 * CRTC's own, so this surface never inverts a cell to show it.
	 */
	if (text_surface == TEXT_SURFACE_VGA_TEXT) {
		text_vram[row * text_columns + column] = *cell;
		return;
	}

	drv_text_draw(&text_target, &text_layout, row, column, cell, 1U, cursor);
}

/*
 * Redraws every cell of the screen.
 */
static void
redraw_locked(
	void)
{
	unsigned row;
	unsigned column;

	/* Nothing is drawn while the console is off the screen. */
	if (!text_ready || text_hidden)
		return;

	/* Text memory takes the cells one by one. */
	if (text_surface == TEXT_SURFACE_VGA_TEXT) {
		for (row = 0; row < text_rows; row++) {
			for (column = 0; column < text_columns; column++)
				draw_cell_locked(row, column, 0);
		}
		return;
	}

	/* A framebuffer takes each row of cells at once. */
	for (row = 0; row < text_rows; row++)
		drv_text_draw(&text_target, &text_layout, row, 0U, &text_cells[row * text_columns], text_columns, 0);
}

/*
 * Paints the whole framebuffer with the paper, the margins around the grid
 * too, then draws the cells and the cursor.  What cannot be drawn is left.
 */
static void
paint_locked(
	void)
{
	uint32_t letter;
	uint32_t paper;

	/* The paper under the grid and around it. */
	if (text_ready && !text_hidden && text_surface == TEXT_SURFACE_FRAMEBUFFER) {
		drv_text_colors(DRV_PCAT_TEXT_ATTRIB_NORMAL, 0, &letter, &paper);
		drv_text_fill(&text_target, 0U, 0U, text_target.width, text_target.height, paper);
	}

	redraw_locked();
	draw_cell_locked(text_cursor_row, text_cursor_column, text_cursor_visible);
	vga_cursor_locked();

	/* Pushes the write-combined stores out to the display. */
	kern_io_write_barrier();
}

/*
 * Moves every row up by one and clears the last row.
 *
 * Only the cells whose character or attribute changed are drawn: the screen
 * shows the cells as they stood before the shift (every writer that leaves
 * it otherwise, a graphics mode, a suspension, a quiet console, repaints the
 * whole grid when it returns), so a cell equal to the one above it already
 * shows the right pixels.  A cursor image never survives to this point (the
 * writer erases it before a control character, and an ordinary character is
 * drawn over it), but the cell the cursor stands on is drawn anyway.
 */
static void
scroll_locked(
	void)
{
	const struct drv_text_surface *surface;
	unsigned row;
	unsigned column;
	uint16_t blank;
	uint16_t value;

	/* The new row is plain paper, whatever colours the rows above have. */
	blank = (uint16_t)((DRV_PCAT_TEXT_ATTRIB_NORMAL << 8) | (uint16_t)' ');

	if (text_surface == TEXT_SURFACE_VGA_TEXT) {
		/* Shifts the stored rows up by one, drawing the cells that changed. */
		for (row = 1; row < text_rows; row++) {
			for (column = 0; column < text_columns; column++) {
				value = text_cells[row * text_columns + column];
				if (text_cells[(row - 1U) * text_columns + column] == value)
					continue;
				text_cells[(row - 1U) * text_columns + column] = value;
				draw_cell_locked(row - 1U, column, 0);
			}
		}

		/* Empties the last row, drawing the cells that were not blank already. */
		for (column = 0; column < text_columns; column++) {
			if (text_cells[(text_rows - 1U) * text_columns + column] == blank)
				continue;
			text_cells[(text_rows - 1U) * text_columns + column] = blank;
			draw_cell_locked(text_rows - 1U, column, 0);
		}
	} else {
		/* Only the cells move while nothing can be drawn. */
		surface = NULL;
		if (text_ready && !text_hidden)
			surface = &text_target;
		drv_text_scroll(surface, &text_layout, text_cells, blank, 1U);
	}

	/* The cell under the cursor is drawn without the cursor's image whatever it held. */
	draw_cell_locked(text_cursor_row, text_cursor_column, 0);

	/* Pushes the write-combined stores of the shift out to the display. */
	kern_io_write_barrier();
}

/*
 * Writes one character on the serial line and at the cursor, advancing and
 * scrolling as needed.
 */
static void
putc_locked(
	int character)
{
	/*
	 * The mirror runs before the readiness test: a host reading the serial
	 * line should see the same stream whether or not a framebuffer was
	 * published, and it does not touch the cell array.
	 */
	drv_pcat_serial_mirror(character);

	/* Draws the character, and keeps the cells following it. */
	screen_putc_locked(character);
}

/*
 * Writes one character at the cursor of the grid, advancing and scrolling
 * as needed.
 */
static void
screen_putc_locked(
	int character)
{
	unsigned index;
	unsigned row;
	unsigned column;

	/* Ignores output before the framebuffer is published (an ended console keeps its cells). */
	if (!cells_live_locked())
		return;

	/* A line nobody sees on a quiet boot turns the splash's spinner. */
	if (text_hidden && character == '\n')
		drv_pcat_splash_step();

	/*
	 * A control character moves the cursor without redrawing its cell,
	 * so the inverted cursor image is erased here first.
	 */
	if (character == '\n' || character == '\r' ||
	    character == '\b' || character == '\t')
		draw_cell_locked(text_cursor_row, text_cursor_column, 0);

	/* Handles the line and carriage controls. */
	if (character == '\n') {
		text_cursor_column = 0;
		text_cursor_row++;
	} else if (character == '\r') {
		text_cursor_column = 0;
	} else if (character == '\b') {
		/* Steps back one cell without erasing. */
		if (text_cursor_column > 0)
			text_cursor_column--;
	} else if (character == '\t') {
		/* Advances to the next eight-column stop. */
		text_cursor_column = (text_cursor_column + 8U) & ~7U;
	} else {
		/* Stores and paints one ordinary character. */
		row = text_cursor_row;
		column = text_cursor_column;

		/* Keeps the cell inside the array: a fatal stop writes here without the lock, beside a writer that may move the cursor. */
		if (row >= text_rows)
			row = text_rows - 1U;
		if (column >= text_columns)
			column = text_columns - 1U;
		index = row * text_columns + column;
		text_cells[index] = (uint16_t)((text_cells[index] & 0xff00U) |
		    (uint16_t)(character & 0xff));
		draw_cell_locked(row, column, 0);
		text_cursor_column++;
	}

	/* Wraps at the end of the row. */
	if (text_cursor_column >= text_columns) {
		text_cursor_column = 0;
		text_cursor_row++;
	}

	/* Scrolls when the cursor leaves the last row. */
	if (text_cursor_row >= text_rows) {
		text_cursor_row = text_rows - 1U;
		scroll_locked();
	}
}

/* The character output this board publishes to /dev/console. */
static const struct kern_text_ops pcat_text_ops = {
	.get_size = drv_pcat_text_get_size,
	.putc = drv_pcat_text_putc,
	.write = drv_pcat_text_write,
	.clear = drv_pcat_text_clear,
	.set_cursor = drv_pcat_text_set_cursor,
	.get_cursor = drv_pcat_text_get_cursor,
	.show_cursor = drv_pcat_text_show_cursor,
	.update_cursor = drv_pcat_text_update_cursor,
	.suspend = drv_pcat_text_suspend,
	.resume = drv_pcat_text_resume,
	.snapshot = drv_pcat_text_snapshot,
	.reveal = drv_pcat_text_reveal,
	.reveal_fatal = drv_pcat_text_reveal_fatal,
	.putc_fatal = text_putc_fatal,
	.putc_try = text_putc_try,
	.progress = drv_pcat_text_progress,
	.end = drv_pcat_text_end,
	.restart = drv_pcat_text_restart,
	.line_write = text_line_write,
	.draw = text_draw
};

/*
 * Establishes the text grid over the linear framebuffer.
 */
void
drv_pcat_text_init(
	void)
{
	struct pcat_early_screen_target target;
	enum pcat_early_screen_result result;
	struct drv_text_layout layout;
	volatile uint32_t *pixels;
	const char *early_reason;
	uint64_t physical;
	unsigned width;
	unsigned height;
	unsigned stride;
	int rgbx;
	int laid;
	unsigned index;
	unsigned row;
	unsigned column;
	unsigned long irq;
	int early_kept;

	/* Publishes the lock before any writer can reach this layer. */
	spin_init(&text_lock, LOCK_RANK_CONSOLE_TEXT, "pcat text console");

	/*
	 * Prefers the linear framebuffer, where characters are drawn as
	 * pixels and can share the screen with graphics. Without one the
	 * machine is old enough that text memory is the only surface.
	 */
	early_reason = "absent";
	early_kept = 0;
	row = 0;
	column = 0;
	laid = 0;
	if (drv_pcat_graphics_backend_get_framebuffer(&pixels, &width,
						      &height, &stride,
						      &rgbx))
		laid = drv_text_layout_make(&layout, width, height);
	if (laid) {
		irq = spin_lock_irqsave(&text_lock);
		text_surface = TEXT_SURFACE_FRAMEBUFFER;

		/* The loader's grid on the framebuffer, where the early console drew. */
		text_layout = layout;
		text_columns = layout.columns;
		text_rows = layout.rows;
		text_target.pixels = pixels;
		text_target.width = width;
		text_target.height = height;
		text_target.stride = stride;
		text_target.count = (uint64_t)stride * height;
		text_target.rgbx = rgbx;
	} else {
		irq = spin_lock_irqsave(&text_lock);

		/* Gives up when text memory cannot be reached either. */
		if (!vga_text_attach_locked()) {
			spin_unlock_irqrestore(&text_lock, irq);
			return;
		}
	}

	/* Starts from an empty screen with the default attribute. */
	for (index = 0; index < text_rows * text_columns; index++)
		text_cells[index] = (uint16_t)(0x0700U | (uint16_t)' ');
	text_cursor_row = 0;
	text_cursor_column = 0;
	text_cursor_visible = 1;
	text_ready = 1;

	/*
	 * A quiet boot leaves the screen (the boot logo) as it is, and the
	 * splash's spinner is drawn through this layer's mapping from now on.
	 */
	text_hidden = kern_log_quiet();
	if (text_hidden && text_surface == TEXT_SURFACE_FRAMEBUFFER)
		drv_pcat_splash_retarget(text_target.pixels);

	/*
	 * A loud boot goes on from what the early console drew: its cells and
	 * its cursor come over, and the screen is not drawn again.  Any other
	 * case, a VGA text surface included, keeps the empty grid.
	 */
	if (text_surface != TEXT_SURFACE_FRAMEBUFFER) {
		early_reason = NULL;
	} else if (text_hidden) {
		early_reason = "quiet";
	} else if (drv_pcat_graphics_backend_get_physical(&physical) == 0) {
		early_reason = "absent";
	} else {
		target.physical = physical;
		target.width = text_target.width;
		target.height = text_target.height;
		target.stride = text_target.stride;
		target.rgbx = text_target.rgbx;
		target.origin_x = text_layout.left;
		target.origin_y = text_layout.top;
		target.cell_width = text_layout.cell_width;
		target.cell_height = text_layout.cell_height;
		target.columns = text_columns;
		target.rows = text_rows;
		target.cells = text_cells;
		result = drv_pcat_early_screen_take(
		    kern_boot_handoff("pcat.early-screen"),
		    &target,
		    &text_early_copy,
		    &row,
		    &column);
		if (result == PCAT_EARLY_SCREEN_KEPT) {
			text_cursor_row = row;
			text_cursor_column = column;
			early_kept = 1;
		} else {
			early_reason = drv_pcat_early_screen_result_name(result);
		}
	}

	/* Paints the screen and the empty grid unless the early console's screen was kept. */
	if (early_kept) {
		vga_cursor_locked();
	} else {
		paint_locked();
	}
	spin_unlock_irqrestore(&text_lock, irq);

	/* Says, outside the lock, what became of the early console's screen. */
	if (early_kept) {
		kern_logf("graphics: the early console's screen is kept (cursor at row %u)\n", row);
	} else if (early_reason != NULL) {
		kern_logf("graphics: the early console's screen is not kept: %s\n", early_reason);
	}

	/* Publishes this board's character output to the kernel. */
	kern_text_register(&pcat_text_ops);

	/* On a quiet boot the splash's spinner also turns by itself, so a long wait does not look stopped. */
	if (text_hidden)
		text_splash_ticker_start();

#ifdef KERN_TEST_TEXT_END_SECONDS
	/* The console ends itself after the configured wait. */
	text_end_test_start();
#endif
}

/*
 * Attaches the VGA text-memory surface.
 *
 * Returns 0 when the aperture cannot be mapped, which leaves the layer
 * unavailable and the early console in charge of the screen.
 */
static int
vga_text_attach_locked(
	void)
{
	void *aperture;

	/* Maps the uncached legacy aperture that holds text memory. */
	if (kern_device_map(TEXT_VGA_APERTURE, TEXT_VGA_APERTURE_SIZE,
			    KERN_DEVICE_UNCACHED, &aperture) != 0)
		return 0;

	/* Publishes the text-memory window and its fixed geometry. */
	text_vram = (volatile uint16_t *)((volatile uint8_t *)aperture +
	    TEXT_VGA_OFFSET);
	text_surface = TEXT_SURFACE_VGA_TEXT;
	text_columns = TEXT_VGA_COLUMNS;
	text_rows = TEXT_VGA_ROWS;

	/* The text memory's 8x16 cells, for a snapshot of them; no pixels to draw on. */
	text_layout.gallant = 0;
	text_layout.scale = 1U;
	text_layout.columns = TEXT_VGA_COLUMNS;
	text_layout.rows = TEXT_VGA_ROWS;
	text_layout.cell_width = TEXT_VGA_CELL_WIDTH;
	text_layout.cell_height = TEXT_VGA_CELL_HEIGHT;
	text_layout.left = 0U;
	text_layout.top = 0U;
	text_target.pixels = NULL;
	text_target.width = TEXT_VGA_COLUMNS * TEXT_VGA_CELL_WIDTH;
	text_target.height = TEXT_VGA_ROWS * TEXT_VGA_CELL_HEIGHT;
	text_target.stride = text_target.width;
	text_target.count = 0U;
	text_target.rgbx = 0;

	/* Reports an attached surface. */
	return 1;
}

/*
 * Moves the CRTC cursor to the tracked cell, or hides it.
 *
 * This does nothing on the framebuffer surface, where the cursor is a
 * drawn inversion of the cell rather than a hardware feature.
 */
static void
vga_cursor_locked(
	void)
{
	unsigned offset;

	/* Leaves the hardware alone unless text memory is the surface (and shown). */
	if (text_surface != TEXT_SURFACE_VGA_TEXT || !text_ready || text_hidden)
		return;

	/* Disables the cursor scan lines while it is hidden. */
	if (!text_cursor_visible) {
		kern_io_out8(TEXT_VGA_CRTC_INDEX, TEXT_VGA_CURSOR_START);
		kern_io_out8(TEXT_VGA_CRTC_DATA, TEXT_VGA_CURSOR_OFF);
		return;
	}

	/* Restores an underline cursor on the last two scan lines. */
	kern_io_out8(TEXT_VGA_CRTC_INDEX, TEXT_VGA_CURSOR_START);
	kern_io_out8(TEXT_VGA_CRTC_DATA, 14U);
	kern_io_out8(TEXT_VGA_CRTC_INDEX, TEXT_VGA_CURSOR_END);
	kern_io_out8(TEXT_VGA_CRTC_DATA, 15U);

	/* Writes the linear cell offset to the cursor registers. */
	offset = text_cursor_row * text_columns + text_cursor_column;
	kern_io_out8(TEXT_VGA_CRTC_INDEX, TEXT_VGA_CURSOR_HIGH);
	kern_io_out8(TEXT_VGA_CRTC_DATA, (uint8_t)(offset >> 8));
	kern_io_out8(TEXT_VGA_CRTC_INDEX, TEXT_VGA_CURSOR_LOW);
	kern_io_out8(TEXT_VGA_CRTC_DATA, (uint8_t)(offset & 0xffU));
}

/*
 * Reports whether the text layer can draw.
 */
int
drv_pcat_text_ready(
	void)
{
	/* Reports the published state. */
	return text_ready;
}

/*
 * Reports the text grid size in character cells.
 */
void
drv_pcat_text_get_size(
	unsigned *columns,
	unsigned *rows)
{
	/* Publishes the live geometry. */
	if (columns != NULL)
		*columns = text_columns;
	if (rows != NULL)
		*rows = text_rows;
}

/*
 * Writes one character at the cursor and advances it.
 */
void
drv_pcat_text_putc(
	int character)
{
	unsigned long irq;

	/* Serializes the write with every other text operation. */
	irq = spin_lock_irqsave(&text_lock);
	putc_locked(character);

	/* A finished line shows the cursor again and is pushed out of the write-combining buffers. */
	if (character == '\n') {
		draw_cell_locked(text_cursor_row, text_cursor_column, text_cursor_visible);
		vga_cursor_locked();
		kern_io_write_barrier();
	}

	spin_unlock_irqrestore(&text_lock, irq);
}

/*
 * Sends terminal output on the serial port as it is, and reports 0: the
 * screen still has to be drawn.
 */
static int
text_line_write(
	const char *bytes,
	size_t length)
{
	unsigned long irq;
	size_t index;

	/* Sends each byte under the lock, which also keeps the mirror's last byte. */
	for (index = 0; index < length; index++) {
		irq = spin_lock_irqsave(&text_lock);

		drv_pcat_serial_mirror_as_is((unsigned char)bytes[index]);

		spin_unlock_irqrestore(&text_lock, irq);
	}

	/* Succeeded: the port has the bytes, and the screen is drawn by text_draw(). */
	return 0;
}

/* Draws one character of terminal output, leaving the serial port to text_line_write(). */
static void
text_draw(
	int character)
{
	unsigned long irq;

	/* Serializes the drawing with every other text operation. */
	irq = spin_lock_irqsave(&text_lock);

	screen_putc_locked(character);

	/* A finished line is pushed out of the write-combining buffers. */
	if (character == '\n')
		kern_io_write_barrier();

	spin_unlock_irqrestore(&text_lock, irq);
}

/*
 * Writes a terminated string at a fixed cell with a fixed attribute.
 *
 * The string does not wrap and is clipped at the end of the row.
 */
void
drv_pcat_text_write(
	unsigned row,
	unsigned column,
	uint8_t attribute,
	const char *utf8)
{
	unsigned index;
	unsigned long irq;

	/* Ignores an absent string or a cell outside the grid. */
	if (utf8 == NULL)
		return;
	irq = spin_lock_irqsave(&text_lock);
	if (cells_live_locked() && row < text_rows) {
		/* Stores and paints each byte until the row ends. */
		for (index = column;
		     index < text_columns && *utf8 != '\0';
		     index++, utf8++) {
			text_cells[row * text_columns + index] =
			    (uint16_t)(((uint16_t)attribute << 8) |
			    (uint16_t)(*utf8 & 0xff));
			draw_cell_locked(row, index, 0);
		}
		kern_io_write_barrier();
	}
	spin_unlock_irqrestore(&text_lock, irq);
}

/*
 * Clears the screen and homes the cursor.
 */
void
drv_pcat_text_clear(
	void)
{
	unsigned index;
	unsigned long irq;

	irq = spin_lock_irqsave(&text_lock);

	/* Empties every cell with the default attribute. */
	if (cells_live_locked()) {
		for (index = 0; index < text_rows * text_columns; index++) {
			text_cells[index] =
			    (uint16_t)(0x0700U | (uint16_t)' ');
		}
		text_cursor_row = 0;
		text_cursor_column = 0;
		redraw_locked();
	}
	spin_unlock_irqrestore(&text_lock, irq);
}

/*
 * Sets the cursor position.
 */
int
drv_pcat_text_set_cursor(
	unsigned row,
	unsigned column)
{
	unsigned long irq;
	int error;

	irq = spin_lock_irqsave(&text_lock);

	/* Rejects a position outside the live grid. */
	if (!cells_live_locked() || row >= text_rows || column >= text_columns) {
		error = -1;
	} else {
		/* Repaints the cell the cursor is leaving. */
		draw_cell_locked(text_cursor_row, text_cursor_column, 0);
		text_cursor_row = row;
		text_cursor_column = column;
		draw_cell_locked(row, column, text_cursor_visible);
		error = 0;
	}
	spin_unlock_irqrestore(&text_lock, irq);

	/* Reports the placement result. */
	return error;
}

/*
 * Reports the cursor position and whether it is visible.
 */
void
drv_pcat_text_get_cursor(
	unsigned *row,
	unsigned *column,
	int *visible)
{
	unsigned long irq;

	/* Captures a consistent cursor snapshot. */
	irq = spin_lock_irqsave(&text_lock);
	if (row != NULL)
		*row = text_cursor_row;
	if (column != NULL)
		*column = text_cursor_column;
	if (visible != NULL)
		*visible = text_cursor_visible;
	spin_unlock_irqrestore(&text_lock, irq);
}

/*
 * Shows or hides the cursor.
 */
void
drv_pcat_text_show_cursor(
	int visible)
{
	unsigned long irq;

	/* Repaints the cursor cell in its new state. */
	irq = spin_lock_irqsave(&text_lock);
	text_cursor_visible = visible != 0;
	draw_cell_locked(text_cursor_row, text_cursor_column,
			 text_cursor_visible);
	spin_unlock_irqrestore(&text_lock, irq);
}

/*
 * Repaints the cursor cell after a stream of writes.
 */
void
drv_pcat_text_update_cursor(
	void)
{
	unsigned long irq;

	/* Paints the cursor at its current position. */
	irq = spin_lock_irqsave(&text_lock);
	draw_cell_locked(text_cursor_row, text_cursor_column,
			 text_cursor_visible);
	vga_cursor_locked();
	kern_io_write_barrier();
	spin_unlock_irqrestore(&text_lock, irq);
}

/*
 * Stops text rendering while a graphics mode owns the framebuffer.
 */
void
drv_pcat_text_suspend(
	void)
{
	unsigned long irq;

	/* Hides the hardware cursor before the screen changes hands. */
	irq = spin_lock_irqsave(&text_lock);
	if (text_surface == TEXT_SURFACE_VGA_TEXT && text_ready) {
		kern_io_out8(TEXT_VGA_CRTC_INDEX, TEXT_VGA_CURSOR_START);
		kern_io_out8(TEXT_VGA_CRTC_DATA, TEXT_VGA_CURSOR_OFF);
	}

	/* Holds the cell array but stops painting. */
	text_ready = 0;
	text_hidden_at_suspend = text_hidden;
	spin_unlock_irqrestore(&text_lock, irq);
}

/*
 * Restores text rendering and repaints the retained screen, the margins too.
 */
void
drv_pcat_text_resume(
	void)
{
	unsigned long irq;

	/* Resumes only when a surface is still attached and the console has not left it. */
	irq = spin_lock_irqsave(&text_lock);
	if (!text_ended && text_surface != TEXT_SURFACE_NONE && text_columns != 0 &&
	    text_rows != 0) {
		text_ready = 1;
		paint_locked();
	}
	spin_unlock_irqrestore(&text_lock, irq);
}

/*
 * Draws again after a suspend during which nothing else drew on the screen
 * (only its mapping changed): the screen already shows the cells, so nothing
 * is painted, unless the console was revealed while it could not draw.
 */
void
drv_pcat_text_continue(
	void)
{
	unsigned long irq;

	/* On the same conditions as a resume. */
	irq = spin_lock_irqsave(&text_lock);
	if (!text_ended && text_surface != TEXT_SURFACE_NONE && text_columns != 0 &&
	    text_rows != 0) {
		text_ready = 1;
		if (text_hidden != text_hidden_at_suspend) {
			paint_locked();
		} else {
			vga_cursor_locked();
			kern_io_write_barrier();
		}
	}
	spin_unlock_irqrestore(&text_lock, irq);
}

/*
 * Turns the splash's spinner while the console is kept off the screen: a
 * log record went nowhere else; or stops it for good, a
 * display having been taken for graphics.
 */
void
drv_pcat_text_progress(
	int end)
{
	unsigned long irq;

	/* Serializes the spinner with the other console writers. */
	irq = spin_lock_irqsave(&text_lock);

	/* The end: nothing more is drawn over what was the splash. */
	if (end) {
		text_splash_ended = 1;
		drv_pcat_splash_stop();
	}

	/* The next frame, only over the splash (a console that is shown has none) and while the surface can be drawn to. */
	if (text_hidden && !text_splash_ended && text_ready)
		drv_pcat_splash_step();

	/* Lets the other console writers draw again. */
	spin_unlock_irqrestore(&text_lock, irq);

	/* Succeeded: the spinner shows the step. */
	return;
}

/*
 * Shows a quiet console: the screen is painted white (the boot logo goes) and
 * the retained cells and the cursor are drawn.
 */
void
drv_pcat_text_reveal(
	void)
{
	unsigned long irq;

	/* Paints over the logo and draws the retained text, once. */
	irq = spin_lock_irqsave(&text_lock);

	/* A console already shown is left as it is. */
	if (text_hidden) {
		text_hidden = 0;

		/* The splash goes with the painting, and its spinner stops. */
		drv_pcat_splash_stop();

		/* The whole screen, while the surface is drawn to. */
		paint_locked();
	}

	/* Lets the other console writers draw again. */
	spin_unlock_irqrestore(&text_lock, irq);
}

/*
 * Takes text_lock for a fatal stop, for a bounded time only.
 *
 * *locked is 1 when the lock was taken (the caller gives it back) and 0
 * when it was not: this CPU already holds it (it stopped inside a console
 * write, the characters then go without it and the lockless flag stays
 * clear), or another CPU held it for TEXT_FATAL_LOCK_SPINS tries, or that
 * was found before.  The last case sets text_fatal_lockless, so no later
 * call waits again.  spin_trylock() traps on recursion, so the owner is
 * checked first, with an acquire load of owner_valid before owner_cpu as
 * spin_trylock() does.  Interrupts are already disabled.
 */
static void
fatal_lock_try(
	int *locked)
{
	unsigned spins;
	unsigned cpu;
	unsigned held;
	unsigned owner_valid;

	/* A lock found stuck before is not tried again. */
	*locked = 0;
	if (text_fatal_lockless)
		return;

	/* Tries for a bounded time. */
	cpu = kern_cpu_current();
	for (spins = 0; spins < TEXT_FATAL_LOCK_SPINS; spins++) {
		/* This CPU stopped inside a console write: going without the lock is all that is left. */
		held = atomic_load_acquire(&text_lock.held);
		if (held != 0) {
			owner_valid = atomic_raw_load_acquire(&text_lock.owner_valid);
			if (owner_valid && text_lock.owner_cpu == cpu)
				return;
		}

		/* Takes the lock when it is free. */
		if (spin_trylock(&text_lock)) {
			*locked = 1;
			return;
		}
	}

	/* Another CPU keeps the lock: this and every later character goes without it. */
	text_fatal_lockless = 1;
}

/*
 * Shows the console for a fatal stop.
 *
 * A graphics mode suspended the text (text_ready 0) and draws over the same
 * framebuffer, so the ordinary reveal draws nothing there and a panic looked
 * like a freeze.  Here the retained cells are drawn back whatever owned the
 * screen.  The stop may begin while this CPU holds text_lock, and
 * spin_trylock() traps on that recursion, so the owner is checked first and
 * the screen is then drawn without the lock: nothing else runs on this CPU
 * again.  Interrupts are already disabled.
 */
void
drv_pcat_text_reveal_fatal(
	void)
{
	int locked;

	/* Takes text_lock unless this CPU holds it already or another holds it too long. */
	fatal_lock_try(&locked);

	/* The splash goes, and the console is shown from now on. */
	text_hidden = 0;
	drv_pcat_splash_stop();

	/* A console that left the display draws nothing there; the stop goes to the serial line and the log. */
	if (__atomic_load_n(&text_ended, __ATOMIC_ACQUIRE) != 0) {
		/* Gives the lock back when it was taken. */
		if (locked)
			spin_unlock(&text_lock);
		return;
	}

	/* A surface that is still attached is drawn to again, whoever suspended it. */
	if (text_surface != TEXT_SURFACE_NONE && text_columns != 0 &&
	    text_rows != 0)
		text_ready = 1;

	/*
	 * The whole framebuffer white, so the graphics under the text go, then
	 * the cells and the cursor; whatever the screen showed, nothing of it is
	 * taken to be the cells.  The painting pushes the write-combined stores
	 * to the display before the stop goes on.
	 */
	paint_locked();

	/* Gives the lock back when it was taken. */
	if (locked)
		spin_unlock(&text_lock);

	/* Succeeded: the retained text is on the screen. */
	return;
}

/*
 * Writes one character of a panic report at the cursor.
 *
 * Other CPUs may be stopped holding text_lock, so the lock is tried for a
 * bounded time only, as drv_pcat_text_reveal_fatal() does; when it cannot
 * be taken the character is written without it, and so are all the later
 * ones, so that no character waits again.  No observer is woken.  Interrupts
 * are already disabled.
 */
static void
text_putc_fatal(
	int character)
{
	int locked;

	/* Takes text_lock unless this CPU holds it already, another holds it too long, or that was found before. */
	fatal_lock_try(&locked);

	putc_locked(character);

	/* Every character is pushed out of the write-combining buffers, as nothing else flushes them here. */
	kern_io_write_barrier();

	/* Gives the lock back when it was taken. */
	if (locked)
		spin_unlock(&text_lock);
}

/*
 * Takes text_lock for a character the HAL printed, for a bounded time.
 *
 * Reports 1 with the lock taken, TEXT_TRY_SELF when this CPU holds it (an
 * NMI or a fault came in inside a console write, and taking it again would
 * trap), or 0 when another CPU held it for TEXT_TRY_LOCK_SPINS tries.  The
 * last case makes the characters that follow, up to the end of the line,
 * skip the lock too, whichever CPU prints them: the mark is one for the
 * whole driver, so one CPU's time-out costs the other CPUs' lines too
 * (the end of a line tries again, and a take clears the mark).  The owner is
 * checked before spin_trylock(), with an acquire load of owner_valid before
 * owner_cpu as spin_trylock() does.  Interrupts are already disabled.
 */
static int
text_try_lock(
	int character)
{
	unsigned spins;
	unsigned cpu;
	unsigned held;
	unsigned owner_valid;
	int skip;

	/* A lock found kept too long is not waited for again before the line ends. */
	skip = __atomic_load_n(&text_try_skip, __ATOMIC_RELAXED);
	if (skip && character != '\n')
		return 0;

	/* Tries for a bounded time. */
	cpu = kern_cpu_current();
	for (spins = 0; spins < TEXT_TRY_LOCK_SPINS; spins++) {
		/* This CPU is inside a console write: the character is left off the screen. */
		held = atomic_load_acquire(&text_lock.held);
		if (held != 0) {
			owner_valid = atomic_raw_load_acquire(&text_lock.owner_valid);
			if (owner_valid && text_lock.owner_cpu == cpu)
				return TEXT_TRY_SELF;
		}

		/* Takes the lock when it is free. */
		if (spin_trylock(&text_lock)) {
			__atomic_store_n(&text_try_skip, 0, __ATOMIC_RELAXED);
			return 1;
		}

		/* Lets the holder's release be seen on the next try. */
		atomic_spin_hint();
	}

	/* Another CPU keeps the lock: the rest of the line is left off the screen. */
	__atomic_store_n(&text_try_skip, 1, __ATOMIC_RELAXED);
	return 0;
}

/*
 * Writes one character the HAL printed at the cursor, when the lock allows.
 *
 * The HAL prints from an NMI or a fault too, which may have come in while
 * this CPU was inside a console write: text_lock is then not taken again,
 * and another CPU's hold is waited for a bounded time only.  A character
 * that is not drawn still goes to the serial line, which needs no lock, and
 * the log has it.  No observer is woken.  Interrupts are already disabled.
 */
static int
text_putc_try(
	int character)
{
	int locked;

	/* Leaves the character off the screen when text_lock cannot be taken. */
	locked = text_try_lock(character);
	if (locked != 1) {
		drv_pcat_serial_mirror(character);
		return 0;
	}

	putc_locked(character);

	/* A finished line is pushed out of the write-combining buffers. */
	if (character == '\n')
		kern_io_write_barrier();
	spin_unlock(&text_lock);

	/* Succeeded: the character is drawn. */
	return 1;
}

/*
 * Ends the console's use of the display: it stops drawing on its
 * surface (and the splash with it), keeps its cells following the
 * characters (which the serial mirror still carries), takes the kernel's
 * character path over from the HAL's early console if it had not yet, and
 * has /dev/graphics and its backend give up the display and their
 * mappings.  Returns what /dev/graphics returns, or EBUSY when a writer
 * this layer cannot stop, or the legacy text memory it keeps, lies in the
 * ranges.  Thread context, no lock held.
 */
int
drv_pcat_text_end(
	const struct kern_text_range *ranges,
	unsigned count)
{
	void (*published)(int);
	unsigned long irq;
	int foreign;
	int error;

	/* Serializes the end with every other text operation. */
	irq = spin_lock_irqsave(&text_lock);

	/* The first end stops the surface; a later one finds it stopped. */
	if (!text_ended) {
		/* Hides the hardware cursor of text memory, as a suspend does. */
		if (text_surface == TEXT_SURFACE_VGA_TEXT && text_ready) {
			kern_io_out8(TEXT_VGA_CRTC_INDEX, TEXT_VGA_CURSOR_START);
			kern_io_out8(TEXT_VGA_CRTC_DATA, TEXT_VGA_CURSOR_OFF);
		}

		/* Nothing draws on the surface from now on; the cells go on (a fatal stop reads the mark unlocked). */
		__atomic_store_n(&text_ended, 1, __ATOMIC_RELEASE);
		text_ready = 0;

		/* The splash and its spinner stop for good. */
		text_splash_ended = 1;
		drv_pcat_splash_stop();
	}

	spin_unlock_irqrestore(&text_lock, irq);

	/* The kernel's characters come here, not to the HAL's early console, from now on. */
	foreign = 0;
	published = kern_log_console_current();
	if (published == NULL) {
		kern_log_console_publish(kern_text_kernel_putc, kern_text_kernel_putc_try);
	} else if (published != kern_text_kernel_putc) {
		foreign = 1;
	}

	/* /dev/graphics and the backend give the display and their mappings up. */
	error = drv_pcat_graphics_end(ranges, count);
	if (error != 0)
		return error;

	/* Another character path may still draw somewhere on the display: any memory the caller gives may be under it. */
	if (foreign && count != 0U)
		return EBUSY;

	/* Text memory's legacy aperture lies in a window that stays mapped. */
	if (text_surface == TEXT_SURFACE_VGA_TEXT &&
	    kern_text_range_overlaps(ranges, count, TEXT_VGA_APERTURE, TEXT_VGA_APERTURE_SIZE))
		return EBUSY;

	/* Succeeded: nothing of the text layer draws on the display or keeps memory in the ranges. */
	return 0;
}

/*
 * Draws the console on the display again, after the display core gave the
 * boot framebuffer back.
 *
 * The surface must be the one the console drew on (the backend compares it).
 * The new mapping is painted whole before anything else draws on it, outside
 * the text lock, because the fill of a whole screen takes long and the lock
 * keeps interrupts off; no writer draws on it while text_ended is set.  The
 * lock then covers only the switch to the mapping and the redraw of the
 * cells.  The paper is white, or black for a quiet console, which draws
 * nothing else (the cells wait for a reveal); the splash and the graphics
 * paths stay ended.  Returns 0 (also for a console that never left), ENOTSUP
 * when this surface cannot come back, or what the backend returns.  Thread
 * context; it may sleep.
 */
int
drv_pcat_text_restart(
	const struct kern_boot_framebuffer *surface)
{
	struct drv_text_surface target;
	volatile uint32_t *mapped;
	unsigned long irq;
	uint32_t letter;
	uint32_t paper;
	int hidden;
	int error;

	/* Reads what the fill needs, and refuses a surface that is not pixels. */
	irq = spin_lock_irqsave(&text_lock);

	/* A console that has not left draws already. */
	if (!text_ended) {
		spin_unlock_irqrestore(&text_lock, irq);
		return 0;
	}

	/* Text memory has no framebuffer to map again. */
	if (text_surface != TEXT_SURFACE_FRAMEBUFFER || text_columns == 0U || text_rows == 0U) {
		spin_unlock_irqrestore(&text_lock, irq);
		return ENOTSUP;
	}

	target = text_target;
	hidden = text_hidden;

	spin_unlock_irqrestore(&text_lock, irq);

	/* The backend maps the screen again, if it is the one the console drew on. */
	error = drv_pcat_graphics_restart(surface, &mapped);
	if (error != 0)
		return error;

	/* The whole screen in the paper's colour, in the mapping nobody draws on yet. */
	paper = 0U;
	if (!hidden)
		drv_text_colors(DRV_PCAT_TEXT_ATTRIB_NORMAL, 0, &letter, &paper);
	target.pixels = mapped;
	drv_text_fill(&target, 0U, 0U, target.width, target.height, paper);

	/* Switches to the new mapping, then draws the cells again. */
	irq = spin_lock_irqsave(&text_lock);

	/*
	 * The mapping is in place before the mark that lets a fatal stop draw
	 * (it reads the mark first, then the mapping).
	 */
	text_target.pixels = mapped;
	__atomic_store_n(&text_ended, 0, __ATOMIC_RELEASE);
	text_ready = 1;

	/* A console revealed during the fill paints again; else the cells and the cursor, nothing while quiet. */
	if (text_hidden != hidden) {
		paint_locked();
	} else {
		redraw_locked();
		draw_cell_locked(text_cursor_row, text_cursor_column, text_cursor_visible);
		kern_io_write_barrier();
	}

	spin_unlock_irqrestore(&text_lock, irq);

	/* Succeeded: the console draws on the display again. */
	return 0;
}

/* Starts the thread that turns the splash's spinner by itself; without it the spinner turns with the log only. */
static void
text_splash_ticker_start(
	void)
{
	struct thread *thread;
	int error;

	/* The thread, at the default priority. */
	error = kthread_create(text_splash_ticker, NULL, SCHED_PRIORITY_DEFAULT, &thread);
	if (error != 0)
		return;

	/* Lets it run. */
	thread_start(thread);
}

/*
 * Looks at the splash's spinner every TEXT_SPLASH_TICK_MS while the console
 * is kept off the screen, so that it turns while no line comes, until the
 * console is shown, a display is taken for graphics, or
 * TEXT_SPLASH_TICKS_MAX looks have passed (two minutes).
 */
static void
text_splash_ticker(
	void *argument)
{
	unsigned long irq;
	unsigned turns;
	int going;

	/* Each turn after a short sleep. */
	(void)argument;
	for (turns = 0; turns < TEXT_SPLASH_TICKS_MAX; turns++) {
		kern_thread_sleep_until(clock_ticks() + kern_ms_to_ticks(TEXT_SPLASH_TICK_MS));

		/* Serializes the spinner with the other console writers. */
		irq = spin_lock_irqsave(&text_lock);

		/* A spinner still over the splash turns. */
		going = 0;
		if (text_hidden && !text_splash_ended) {
			going = 1;
			if (text_ready)
				drv_pcat_splash_step();
		}

		/* Lets the other console writers draw again. */
		spin_unlock_irqrestore(&text_lock, irq);

		/* The splash is gone: the thread ends. */
		if (!going)
			return;
	}
}

#ifdef KERN_TEST_TEXT_END_SECONDS
/* Starts, once a boot, the thread that ends the console after the configured wait. */
static void
text_end_test_start(
	void)
{
	struct thread *thread;
	int error;

	/* Only the first set-up of the layer starts it. */
	if (text_end_test_started)
		return;
	text_end_test_started = 1;

	/* The thread, at the default priority. */
	error = kthread_create(text_end_test, NULL, SCHED_PRIORITY_DEFAULT, &thread);
	if (error != 0) {
		kern_logf("text: the timed end did not start (%d)\n", error);
		return;
	}

	/* Lets it run. */
	thread_start(thread);
}

/*
 * Waits KERN_TEST_TEXT_END_SECONDS, then ends the console's use of the
 * display once, with the boot framebuffer's range (no range without one),
 * and keeps the result.
 */
static void
text_end_test(
	void *argument)
{
	struct kern_boot_framebuffer framebuffer;
	struct kern_text_range range;
	uint64_t deadline;
	int error;

	(void)argument;

	/* The wait, whole even if the sleep comes back early. */
	deadline = clock_ticks() + kern_ms_to_ticks((uint64_t)KERN_TEST_TEXT_END_SECONDS * 1000U);
	while (clock_ticks() < deadline)
		kern_thread_sleep_until(deadline);

	/* The framebuffer the boot handed over, if there is one. */
	error = kern_boot_framebuffer("pcat.framebuffer", &framebuffer);
	if (error == 0 && framebuffer.size != 0U) {
		/* Ends over the framebuffer's range. */
		range.physical = framebuffer.physical_base;
		range.bytes = framebuffer.size;
		error = kern_text_end(&range, 1U);
	} else {
		/* Ends with no range to judge. */
		error = kern_text_end(NULL, 0U);
	}

	/* The result, then the mark that it is there. */
	text_end_test_result = error;
	__atomic_store_n(&text_end_test_done, 1, __ATOMIC_RELEASE);
	kern_logf("text: the timed end returned %d\n", error);
}
#endif

/*
 * Has the console draw through another mapping of the framebuffer (to for
 * from), and the spinner too, under the console's lock.
 */
void
drv_pcat_text_retarget(
	volatile uint32_t *from,
	volatile uint32_t *to)
{
	unsigned long irq;

	/* Only the mapping the console draws through now changes; with none, nothing is drawn. */
	irq = spin_lock_irqsave(&text_lock);
	if (text_target.pixels == from) {
		text_target.pixels = to;
		drv_pcat_splash_retarget(to);
	}

	/* Other writers see the new mapping. */
	spin_unlock_irqrestore(&text_lock, irq);
}

/*
 * Reports whether a write changes the cells: the surface draws them, or
 * the console left the display and its cells keep following the
 * characters.  The caller holds text_lock.
 */
static int
cells_live_locked(
	void)
{
	/* A drawing surface takes every write. */
	if (text_ready)
		return 1;

	/* An ended console with a grid keeps its cells. */
	if (text_ended && text_surface != TEXT_SURFACE_NONE && text_columns != 0U && text_rows != 0U)
		return 1;

	/* A suspended console, or one without a grid, ignores writes. */
	return 0;
}
