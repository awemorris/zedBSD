/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text console over the boot framebuffer and a board's serial line.
 *
 * The console keeps a grid of character cells and draws it through the boot
 * framebuffer driver, which also offers the screen to /dev/graphics.  The
 * screen looks as the loader's text screen (drivers/generic/text-draw.h):
 * at most 80 columns by 34 rows of the Gallant characters, or of the VGA
 * ones where 80 Gallant columns do not fit, dark letters in the middle of a
 * white screen.  Where the HAL's early console drew the same grid on the
 * screen, the console takes its cells and cursor over and goes on without
 * painting the screen again (drivers/generic/early-text.h).  Each character
 * the console or the kernel writes goes to the grid, and to the board's
 * serial line when that is the console; the kernel's own characters reach it
 * through kernel_putc, which the console publishes once it can show a
 * character, so the hardware layer stops touching the display and the serial
 * line.  Terminal output reaches the serial line as it is (line_write) and is
 * then drawn on the grid alone (draw), while a character of the kernel's own
 * gets a carriage return before a newline on the line.  While /dev/graphics
 * or a display driver owns the screen nothing is drawn and the characters
 * reach only the serial line; when the screen is given back the grid is drawn
 * again over a cleared screen.
 * A quiet boot (kmsg=quiet) leaves the screen black and only keeps the
 * cells, until the console is revealed (a reader on it, a fatal stop).
 * Once a GPU shows its own image the console leaves the screen until the
 * display core restarts it (text_restart) on the boot framebuffer, which
 * /dev/graphics does not follow back.
 */

#include <stddef.h>
#include <stdint.h>

#include <drivers/generic/boot-fb.h>
#include <drivers/generic/fb-text.h>
#include "drivers/generic/early-text.h"
#include "drivers/generic/text-draw.h"

#include <drivers/kapi/atomic.h>
#include <drivers/kapi/clock.h>
#include <drivers/kapi/graphics-backend.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/lock.h>
#include <drivers/kapi/platform.h>
#include <drivers/kapi/text-display.h>
#include <drivers/kapi/thread.h>
#include <drivers/kapi/cpu.h>
#include <drivers/kapi/sched-priority.h>
#include <uapi/errno.h>

/* The grid a serial terminal is assumed to have when there is no screen. */
#define TEXT_SERIAL_COLUMNS	80U
#define TEXT_SERIAL_ROWS	24U

/* The color of a quiet console's screen. */
#define TEXT_QUIET_COLOR	0x000000U

/* A blank cell in the default attribute: the attribute in the high byte, the character in the low. */
#define TEXT_CELL_BLANK		((uint16_t)((KERN_TEXT_ATTRIB_NORMAL << 8) | ' '))

/* A drawn cell's mark for the cursor, beside its cell word. */
#define TEXT_DRAWN_CURSOR	0x10000U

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

static void text_get_size(unsigned *columns, unsigned *rows);
static void text_putc(int character);
static void text_write(unsigned row, unsigned column, uint8_t attribute, const char *utf8);
static void text_clear(void);
static int text_set_cursor(unsigned row, unsigned column);
static void text_get_cursor(unsigned *row, unsigned *column, int *visible);
static void text_show_cursor(int visible);
static void text_update_cursor(void);
static void text_suspend(void);
static void text_resume(void);
static void text_reveal_fatal(void);
static void text_putc_fatal(int character);
static int text_try_lock(int character);
static int text_putc_try(int character);
static int text_end(const struct kern_text_range *ranges, unsigned count);
static int text_restart(const struct kern_boot_framebuffer *surface);
static int text_line_write(const char *bytes, size_t length);
static void text_draw(int character);
static void text_reveal(void);

/*
 * The console's text operations, registered once at start-up and never
 * changed.
 */
static const struct kern_text_ops fb_text_ops = {
	.get_size = text_get_size,
	.putc = text_putc,
	.write = text_write,
	.clear = text_clear,
	.set_cursor = text_set_cursor,
	.get_cursor = text_get_cursor,
	.show_cursor = text_show_cursor,
	.update_cursor = text_update_cursor,
	.suspend = text_suspend,
	.resume = text_resume,
	.reveal = text_reveal,
	.reveal_fatal = text_reveal_fatal,
	.putc_fatal = text_putc_fatal,
	.putc_try = text_putc_try,
	.end = text_end,
	.restart = text_restart,
	.line_write = text_line_write,
	.draw = text_draw
};

/*
 * Serializes every change of the grid, every drawing of it, and every
 * character sent to the serial line, against interrupt handlers and other
 * processors.  Initialized once by drv_fb_text_init() before the
 * operations are registered.
 */
static struct spinlock text_lock;

/*
 * What the board adds: its serial line and its fatal reveal.  Set once by
 * drv_fb_text_init() before the operations are registered; NULL before.
 */
static const struct drv_fb_text_board *text_board;

/*
 * Whether the console publishes kernel_putc, so the hardware layer's early
 * console no longer writes: set once with a release by the start-up or the
 * end, read with an acquire.  Before it is set a character goes to the
 * early console.
 */
static int text_published;

/*
 * Whether a panic report has found text_lock held too long, so its
 * characters are written without trying the lock again.  Written only
 * by the stopping processor with interrupts disabled.
 */
static int text_fatal_lockless;

/*
 * Whether a character the HAL printed found text_lock kept by another
 * processor for too long: the characters after it are left off the screen,
 * apart from the end of a line, which tries again.  Read and written
 * atomically.
 */
static int text_try_skip;

/*
 * The grid as it should look: one word per cell, the attribute in the high
 * byte and the character in the low, row after row of text_columns.
 * Changed only under text_lock.
 */
static uint16_t text_cells[DRV_TEXT_ROWS * DRV_TEXT_COLUMNS];

/*
 * What each cell of the screen shows now: its cell word, with
 * TEXT_DRAWN_CURSOR when the cursor is drawn on it.  A cell is drawn only
 * when it differs from what it should show, so a scroll draws only the
 * cells that changed.  Changed only under text_lock.
 */
static uint32_t text_drawn[DRV_TEXT_ROWS * DRV_TEXT_COLUMNS];

/*
 * The grid's size, and where it stands on the screen and with which
 * characters.  Set once by drv_fb_text_init() before the operations are
 * registered; zero without a screen.
 */
static unsigned text_columns;
static unsigned text_rows;
static struct drv_text_layout text_layout;

/* The cursor, and whether it is shown.  Changed only under text_lock. */
static unsigned text_cursor_row;
static unsigned text_cursor_column;
static int text_cursor_visible;

/*
 * Whether the console has a grid on the screen.  Set once by
 * drv_fb_text_init() before the operations are registered.
 */
static int text_surface;

/*
 * Whether the grid is drawn: cleared while /dev/graphics or a display
 * driver owns the screen, and while the console is off it.  Changed only
 * under text_lock (and by a fatal stop that cannot take it).
 */
static int text_drawing;

/*
 * Whether the console is quiet (kmsg=quiet): the screen is black and the
 * cells are kept but not drawn, until the console is revealed.  Set by
 * drv_fb_text_init(), cleared under text_lock by a reveal (and by a fatal
 * stop that cannot take it).
 */
static int text_hidden;

/*
 * Whether the console has left the screen (a GPU shows its own image
 * there): nothing is drawn, by a write, a resume or a fatal stop, while
 * the cells keep following the characters, until the display core's
 * restart draws on the screen again.  Set under text_lock by the end and
 * cleared under it by the restart, each with a release, and read with an
 * acquire, also by a fatal stop that draws without the lock.
 */
static int text_ended;

#ifdef KERN_TEST_TEXT_SUSPEND_SECONDS
/*
 * The test build's stand-in for a graphics owner: how long it keeps the
 * screen, the color it fills it with, and the mark it writes on it so a
 * reading of the screen tells the owner's image from the console's.
 */
#define TEXT_TEST_OWNER_SECONDS	30U
#define TEXT_TEST_OWNER_COLOR	0x0000aaU
#define TEXT_TEST_OWNER_MARK	"GRAPHICS OWNER"

/*
 * Whether the test owner's thread was started; written by the console's
 * start-up only.
 */
static int text_test_started;
#endif

static int early_text_fits(const struct drv_early_text *early, unsigned width, unsigned height);
static void early_text_take_locked(const struct drv_early_text *early);
static int cells_live_locked(void);
static void line_putc(int character);
static void putc_locked(int character);
static void screen_putc_locked(int character);
static void newline_locked(void);
static void scroll_locked(void);
static void draw_cell_locked(unsigned row, unsigned column);
static void draw_all_locked(void);
static void repaint_locked(void);
static void cursor_move_locked(unsigned row, unsigned column);
#ifdef KERN_TEST_TEXT_SUSPEND_SECONDS
static void text_test_start(void);
static void text_test_owner(void *argument);
#endif

/*
 * Publishes the console.
 */
void
drv_fb_text_init(
	const struct drv_fb_text_board *board)
{
	const struct drv_early_text *early;
	void (*published)(int);
	unsigned long irq;
	unsigned width;
	unsigned height;
	unsigned index;
	int ready;
	int kept;

	/* Readies the lock before any writer can reach the console. */
	spin_init(&text_lock, LOCK_RANK_CONSOLE_TEXT, "framebuffer text console");
	text_board = board;

	/* Lays the grid on the screen; without one the console is the serial line alone. */
	width = 0;
	height = 0;
	ready = drv_boot_fb_ready();
	if (ready) {
		drv_boot_fb_get_size(&width, &height);
		ready = drv_text_layout_make(&text_layout, width, height);
		if (ready) {
			text_columns = text_layout.columns;
			text_rows = text_layout.rows;
			text_surface = 1;
		}
	}

	/* A quiet boot keeps the kernel's screen black until the console is revealed. */
	text_hidden = kern_log_quiet();

	/*
	 * A loud boot goes on from what the early console shows, when it drew
	 * the same grid on the same screen.  The record is read before the
	 * console's lock is taken: the HAL takes its own lock to copy it.
	 */
	early = NULL;
	if (text_surface && !text_hidden)
		early = kern_boot_handoff("early.text");
	kept = 0;
	if (early != NULL)
		kept = early_text_fits(early, width, height);

	/* Starts from a blank grid at the top of a cleared screen, or from the early console's. */
	irq = spin_lock_irqsave(&text_lock);

	for (index = 0; index < DRV_TEXT_ROWS * DRV_TEXT_COLUMNS; index++)
		text_cells[index] = TEXT_CELL_BLANK;
	text_cursor_row = 0;
	text_cursor_column = 0;
	text_cursor_visible = 1;
	if (text_surface) {
		text_drawing = 1;
		if (kept) {
			early_text_take_locked(early);
		} else {
			repaint_locked();
		}
	}

	spin_unlock_irqrestore(&text_lock, irq);

	/* Makes the grid the console's text output. */
	kern_text_register(&fb_text_ops);

#ifdef KERN_TEST_TEXT_SUSPEND_SECONDS
	/* The test build's graphics owner takes the screen and gives it back after the configured wait. */
	text_test_start();
#endif

	/* Without a screen or a serial line the hardware layer keeps the kernel's characters. */
	if (!text_surface && (board == NULL || board->serial_write == NULL))
		return;

	/* Takes the kernel's characters over from the hardware layer, unless another path has them. */
	published = kern_log_console_current();
	if (published == NULL) {
		__atomic_store_n(&text_published, 1, __ATOMIC_RELEASE);
		kern_log_console_publish(kern_text_kernel_putc, kern_text_kernel_putc_try);
	}

	/*
	 * Says what became of the early console's screen, now that the line is
	 * drawn by this console and not on the screen behind its back.
	 */
	if (kept) {
		kern_logf("console: the early console's screen is kept (cursor at row %u)\n", early->cursor_row);
	} else if (early != NULL) {
		kern_logf("console: the early console's screen is not kept: another grid\n");
	}
}

/*
 * Reports whether the early console's record describes the grid this console
 * laid on the screen, so that its cells can be taken over as they stand.
 */
static int
early_text_fits(
	const struct drv_early_text *early,
	unsigned width,
	unsigned height)
{
	/* Another form of the record is not read. */
	if (early->version != DRV_EARLY_TEXT_VERSION)
		return 0;

	/* The screen, the grid and the characters' size must be the same. */
	if (early->width != width)
		return 0;
	if (early->height != height)
		return 0;
	if (early->columns != text_layout.columns)
		return 0;
	if (early->rows != text_layout.rows)
		return 0;
	if (early->cell_width != text_layout.cell_width)
		return 0;
	if (early->cell_height != text_layout.cell_height)
		return 0;
	if (early->left != text_layout.left)
		return 0;
	if (early->top != text_layout.top)
		return 0;

	/* And the cursor must stand on the grid. */
	if (early->cursor_row >= text_layout.rows)
		return 0;
	if (early->cursor_column >= text_layout.columns)
		return 0;

	/* Succeeded: the screen shows this console's grid. */
	return 1;
}

/*
 * Takes the early console's cells and cursor as they are on the screen, so
 * that nothing is painted: each cell is marked as drawn, the cursor's cell
 * with the cursor on it.
 */
static void
early_text_take_locked(
	const struct drv_early_text *early)
{
	unsigned index;

	/* Every cell of the grid stands on the screen as the record says. */
	for (index = 0; index < text_rows * text_columns; index++) {
		text_cells[index] = early->cells[index];
		text_drawn[index] = early->cells[index];
	}

	/* The cursor goes on from the early console's place, drawn there already. */
	text_cursor_row = early->cursor_row;
	text_cursor_column = early->cursor_column;
	index = text_cursor_row * text_columns + text_cursor_column;
	text_drawn[index] |= TEXT_DRAWN_CURSOR;
}

/* Reports the grid, or the assumed terminal's without a screen. */
static void
text_get_size(
	unsigned *columns,
	unsigned *rows)
{
	/* Reports the width when the caller asked for it. */
	if (columns != NULL) {
		*columns = TEXT_SERIAL_COLUMNS;
		if (text_surface)
			*columns = text_columns;
	}

	/* Reports the height when the caller asked for it. */
	if (rows != NULL) {
		*rows = TEXT_SERIAL_ROWS;
		if (text_surface)
			*rows = text_rows;
	}
}

/* Writes one character to the serial line and the grid. */
static void
text_putc(
	int character)
{
	unsigned long irq;
	int published;

	/* Before the console takes the kernel's characters over, the hardware layer shows them. */
	published = __atomic_load_n(&text_published, __ATOMIC_ACQUIRE);
	if (!published) {
		/*
		 * Not reached from a panic report, which calls this only after
		 * the routine is published.  A caller that gets here goes through
		 * the hardware layer's early console, whose lock may wait without
		 * a limit.
		 */
		kern_console_early_putc(character);
		return;
	}

	/* Writes the serial line and the grid as one step. */
	irq = spin_lock_irqsave(&text_lock);

	putc_locked(character);

	spin_unlock_irqrestore(&text_lock, irq);
}

/*
 * Sends terminal output on the serial line as it is, and reports 0: the
 * grid still has to be drawn.  Before the console takes the kernel's
 * characters over it sends nothing, because text_draw() then hands each
 * character to the hardware layer's console, which has the line itself.
 */
static int
text_line_write(
	const char *bytes,
	size_t length)
{
	unsigned long irq;
	size_t index;
	int published;

	/* The hardware layer's console shows the characters until then. */
	published = __atomic_load_n(&text_published, __ATOMIC_ACQUIRE);
	if (!published)
		return 0;

	/* A board without a serial line has nowhere to send them. */
	if (text_board == NULL || text_board->serial_write == NULL)
		return 0;

	/* Sends each byte under the lock, as the other writers of the line do. */
	for (index = 0; index < length; index++) {
		irq = spin_lock_irqsave(&text_lock);

		text_board->serial_write((unsigned char)bytes[index]);

		spin_unlock_irqrestore(&text_lock, irq);
	}

	/* Succeeded: the line has the bytes, and the screen is drawn by text_draw(). */
	return 0;
}

/* Draws one character of terminal output on the grid, leaving the serial line to text_line_write(). */
static void
text_draw(
	int character)
{
	unsigned long irq;
	int published;

	/* Before the console takes the kernel's characters over, the hardware layer shows them. */
	published = __atomic_load_n(&text_published, __ATOMIC_ACQUIRE);
	if (!published) {
		kern_console_early_putc(character);
		return;
	}

	/* Draws the character on the grid. */
	irq = spin_lock_irqsave(&text_lock);

	screen_putc_locked(character);

	spin_unlock_irqrestore(&text_lock, irq);
}

/*
 * Writes a terminated string at a fixed cell with a fixed attribute.
 *
 * The string does not wrap and is clipped at the end of the row; the
 * serial line, a teletype, does not get it.
 */
static void
text_write(
	unsigned row,
	unsigned column,
	uint8_t attribute,
	const char *utf8)
{
	unsigned long irq;
	unsigned index;
	int live;

	/* Ignores an absent string. */
	if (utf8 == NULL)
		return;

	/* Stores and draws each byte until the row or the string ends. */
	irq = spin_lock_irqsave(&text_lock);

	live = cells_live_locked();
	if (live && row < text_rows) {
		for (index = column; index < text_columns && *utf8 != '\0'; index++) {
			text_cells[row * text_columns + index] = (uint16_t)(((uint16_t)attribute << 8) | (uint8_t)*utf8);
			draw_cell_locked(row, index);
			utf8++;
		}
	}

	spin_unlock_irqrestore(&text_lock, irq);
}

/* Blanks the grid and homes the cursor. */
static void
text_clear(
	void)
{
	unsigned long irq;
	unsigned index;
	int live;

	/* Empties every cell with the default attribute and draws what changed. */
	irq = spin_lock_irqsave(&text_lock);

	live = cells_live_locked();
	if (live) {
		for (index = 0; index < text_rows * text_columns; index++)
			text_cells[index] = TEXT_CELL_BLANK;
		text_cursor_row = 0;
		text_cursor_column = 0;
		draw_all_locked();
	}

	spin_unlock_irqrestore(&text_lock, irq);
}

/* Moves the cursor; refuses a position outside the grid. */
static int
text_set_cursor(
	unsigned row,
	unsigned column)
{
	unsigned long irq;
	unsigned rows;
	unsigned columns;
	int live;

	/* Reads the grid's size. */
	text_get_size(&columns, &rows);

	/* Refuses a row below the grid. */
	if (row >= rows)
		return 0;

	/* Refuses a column right of the grid. */
	if (column >= columns)
		return 0;

	/* Moves the cursor of a grid that follows the characters; a teletype has none to move. */
	irq = spin_lock_irqsave(&text_lock);

	live = cells_live_locked();
	if (live)
		cursor_move_locked(row, column);

	spin_unlock_irqrestore(&text_lock, irq);

	/* Succeeded: the position is inside the grid. */
	return 1;
}

/* Reports the cursor, the home position for a teletype. */
static void
text_get_cursor(
	unsigned *row,
	unsigned *column,
	int *visible)
{
	unsigned long irq;

	/* Reads a consistent cursor. */
	irq = spin_lock_irqsave(&text_lock);

	if (row != NULL)
		*row = text_cursor_row;
	if (column != NULL)
		*column = text_cursor_column;
	if (visible != NULL)
		*visible = text_cursor_visible;

	spin_unlock_irqrestore(&text_lock, irq);
}

/* Shows or hides the cursor. */
static void
text_show_cursor(
	int visible)
{
	unsigned long irq;

	/* Draws the cursor's cell in its new state. */
	irq = spin_lock_irqsave(&text_lock);

	text_cursor_visible = 0;
	if (visible)
		text_cursor_visible = 1;
	draw_cell_locked(text_cursor_row, text_cursor_column);

	spin_unlock_irqrestore(&text_lock, irq);
}

/* Draws the cursor's cell after a stream of writes. */
static void
text_update_cursor(
	void)
{
	unsigned long irq;

	/* Draws the cell when it does not show the cursor yet. */
	irq = spin_lock_irqsave(&text_lock);

	draw_cell_locked(text_cursor_row, text_cursor_column);

	spin_unlock_irqrestore(&text_lock, irq);
}

/* Stops drawing the grid while /dev/graphics or a display driver owns the screen. */
static void
text_suspend(
	void)
{
	unsigned long irq;

	/* Nothing is drawn from now on; the serial line goes on. */
	irq = spin_lock_irqsave(&text_lock);

	text_drawing = 0;

	spin_unlock_irqrestore(&text_lock, irq);
}

/* Draws the grid again, over a cleared screen, once the screen is given back. */
static void
text_resume(
	void)
{
	unsigned long irq;
	int ended;

	/* Gives the screen back to the grid and repaints all of it, unless the console has left it. */
	irq = spin_lock_irqsave(&text_lock);

	ended = __atomic_load_n(&text_ended, __ATOMIC_ACQUIRE);
	if (!ended && text_surface) {
		text_drawing = 1;
		repaint_locked();
	}

	spin_unlock_irqrestore(&text_lock, irq);
}

/* Shows a quiet console: the screen is painted and the kept cells and the cursor are drawn. */
static void
text_reveal(
	void)
{
	unsigned long irq;

	/* A console already shown is left as it is; one off the screen is drawn when it is given back. */
	irq = spin_lock_irqsave(&text_lock);

	if (text_hidden) {
		text_hidden = 0;
		repaint_locked();
	}

	spin_unlock_irqrestore(&text_lock, irq);
}

/*
 * Takes text_lock for a fatal stop, for a bounded time only.
 *
 * *locked is 1 when the lock was taken (the caller gives it back) and 0
 * when it was not: this processor already holds it (it stopped inside a
 * console write, the characters then go without it and the lockless flag
 * stays clear), or another processor held it for TEXT_FATAL_LOCK_SPINS
 * tries, or that was found before.  The last case sets text_fatal_lockless,
 * so no later call waits again.  spin_trylock() traps on recursion, so the
 * owner is checked first, with an acquire load of owner_valid before
 * owner_cpu as spin_trylock() does.  Interrupts are already disabled.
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
		/* This processor stopped inside a console write: going without the lock is all that is left. */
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

	/* Another processor keeps the lock: this and every later character goes without it. */
	text_fatal_lockless = 1;
}

/*
 * Shows the console for a fatal stop, even over a graphics owner.
 *
 * The stop may begin while this processor holds text_lock, and
 * spin_trylock() traps on that recursion, so the owner is checked first
 * and the screen is then drawn without the lock: nothing else runs on
 * this processor again.  Interrupts are already disabled.
 */
static void
text_reveal_fatal(
	void)
{
	int locked;
	int ended;

	/* Nothing is shown once the console has left the screen: it is the GPU's, and the serial line has it all. */
	ended = __atomic_load_n(&text_ended, __ATOMIC_ACQUIRE);
	if (ended)
		return;

	/* The board puts the boot screen back on the display first. */
	if (text_board != NULL && text_board->reveal_fatal != NULL)
		text_board->reveal_fatal();

	/* Nothing to draw without a screen. */
	if (!text_surface)
		return;

	/* Takes text_lock unless this processor holds it already or another holds it too long. */
	fatal_lock_try(&locked);

	/* Takes the screen back and draws the grid over a cleared screen, a quiet console's too. */
	text_drawing = 1;
	text_hidden = 0;
	repaint_locked();

	/* Gives the lock back when it was taken. */
	if (locked)
		spin_unlock(&text_lock);
}

/*
 * Writes one character of a panic report to the serial line and the grid.
 *
 * Other processors may be stopped holding text_lock, so the lock is tried
 * for a bounded time only, as text_reveal_fatal() does; when it cannot be
 * taken the character is written without it, and so are all the later ones,
 * so that no character waits again.  No observer is woken.  Interrupts are
 * already disabled.
 */
static void
text_putc_fatal(
	int character)
{
	int locked;
	int published;

	/* Before the console takes the kernel's characters over, the hardware layer shows them. */
	published = __atomic_load_n(&text_published, __ATOMIC_ACQUIRE);
	if (!published) {
		kern_console_early_putc(character);
		return;
	}

	/* Takes text_lock unless this processor holds it already, another holds it too long, or that was found before. */
	fatal_lock_try(&locked);

	putc_locked(character);

	/* Gives the lock back when it was taken. */
	if (locked)
		spin_unlock(&text_lock);
}

/*
 * Takes text_lock for a character the HAL printed, for a bounded time.
 *
 * Reports 1 with the lock taken, TEXT_TRY_SELF when this processor holds it (an
 * NMI or a fault came in inside a console write, and taking it again would
 * trap), or 0 when another processor held it for TEXT_TRY_LOCK_SPINS tries.  The
 * last case makes the characters that follow, up to the end of the line,
 * skip the lock too, whichever processor prints them: the mark is one for the
 * whole driver, so one processor's time-out costs the other processors' lines too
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
		/* This processor is inside a console write: the character is left off the screen. */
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

	/* Another processor keeps the lock: the rest of the line is left off the screen. */
	__atomic_store_n(&text_try_skip, 1, __ATOMIC_RELAXED);
	return 0;
}

/*
 * Writes one character the HAL printed to the serial line and the grid, when
 * the lock allows.
 *
 * The HAL prints from an NMI or a fault too, which may have come in while
 * this processor was inside a console write: text_lock is then not taken
 * again, and another processor's hold is waited for a bounded time only.
 * A character that is not written here is in the log, and goes to the
 * serial line too when this processor was the one inside the console.  No
 * observer is woken.  Interrupts are already disabled.
 */
static int
text_putc_try(
	int character)
{
	int locked;
	int published;

	/* Before the console takes the kernel's characters over, the hardware layer shows them. */
	published = __atomic_load_n(&text_published, __ATOMIC_ACQUIRE);
	if (!published)
		return 0;

	/*
	 * This processor is inside a console write: the character goes to the
	 * serial line without the lock, as a panic report's does, and is left
	 * off the grid.
	 */
	locked = text_try_lock(character);
	if (locked == TEXT_TRY_SELF) {
		line_putc(character);
		return 0;
	}

	/* Leaves the character out when another processor keeps text_lock. */
	if (!locked)
		return 0;

	putc_locked(character);
	spin_unlock(&text_lock);

	/* Succeeded: the character is written. */
	return 1;
}

/*
 * Ends the console's use of the screen: the grid is not drawn until a
 * restart (it still follows the characters, which still reach the serial
 * line), the kernel's characters are taken over from the hardware layer's
 * early console if they were not yet, and /dev/graphics and the boot
 * framebuffer give the screen and their mappings up.  Returns the first
 * error they return, or EBUSY when another character path, which may draw
 * anywhere on the screen, was published and the caller gives memory back;
 * ENOTSUP, changing nothing, without a screen or a serial line.  Thread
 * context, no lock held.
 */
static int
text_end(
	const struct kern_text_range *ranges,
	unsigned count)
{
	void (*published)(int);
	unsigned long irq;
	int foreign;
	int graphics_error;
	int framebuffer_error;

	/*
	 * Without a screen or a serial line the hardware layer's early console
	 * is the only path the characters have: nothing changes.
	 */
	if (!text_surface && (text_board == NULL || text_board->serial_write == NULL))
		return ENOTSUP;

	/* Stops drawing, apart from any writer: once this section is left none draws until a restart. */
	irq = spin_lock_irqsave(&text_lock);

	__atomic_store_n(&text_ended, 1, __ATOMIC_RELEASE);
	text_drawing = 0;

	spin_unlock_irqrestore(&text_lock, irq);

	/* The kernel's characters come here, not to the hardware layer's early console, from now on. */
	foreign = 0;
	published = kern_log_console_current();
	if (published == NULL) {
		__atomic_store_n(&text_published, 1, __ATOMIC_RELEASE);
		kern_log_console_publish(kern_text_kernel_putc, kern_text_kernel_putc_try);
	} else if (published != kern_text_kernel_putc) {
		foreign = 1;
	}

	/* /dev/graphics drops its mode, refuses every request, and has its backend give its mapping up. */
	graphics_error = 0;
#if CONFIG_DRIVER_GRAPHICS_DEVICE
	graphics_error = drv_graphics_device_end(ranges, count);
#endif

	/* The framebuffer's own mapping goes, whichever backend /dev/graphics chose. */
	framebuffer_error = drv_boot_fb_end(ranges, count);

	/* Reports what /dev/graphics left in the ranges first. */
	if (graphics_error != 0)
		return graphics_error;

	/* Then what the framebuffer left in them. */
	if (framebuffer_error != 0)
		return framebuffer_error;

	/* Another character path may still draw somewhere on the screen: any memory the caller gives may be under it. */
	if (foreign && count != 0U)
		return EBUSY;

	/* Succeeded: nothing of the console draws the screen or keeps memory in the ranges. */
	return 0;
}

/*
 * Draws the console on the screen again, after the display core gave the
 * boot framebuffer back.
 *
 * The framebuffer is mapped again first, outside the lock, and only for the
 * screen the console drew on.  The lock then covers the switch to drawing:
 * the whole screen is painted and the cells and the cursor are drawn, as a
 * resume does.  Returns 0, also for a console that never left;
 * ENOTSUP, changing nothing, for a console with no screen; or what the
 * framebuffer returns (ESTALE for another screen, the error of a mapping
 * that failed), in which case the console stays off the screen.  Thread
 * context; it may sleep.
 */
static int
text_restart(
	const struct kern_boot_framebuffer *surface)
{
	unsigned long irq;
	int ended;
	int error;

	/* A console of the serial line alone has no screen to come back to. */
	if (!text_surface)
		return ENOTSUP;

	/* A console that has not left draws already. */
	ended = __atomic_load_n(&text_ended, __ATOMIC_ACQUIRE);
	if (!ended)
		return 0;

	/* The framebuffer maps the screen again, if it is the one the console drew on. */
	error = drv_boot_fb_restart(surface);
	if (error != 0)
		return error;

	/*
	 * The mapping is published before the console counts as drawing again,
	 * so a fatal stop that sees the console drawing finds the mapping.
	 */
	irq = spin_lock_irqsave(&text_lock);

	__atomic_store_n(&text_ended, 0, __ATOMIC_RELEASE);
	text_drawing = 1;
	repaint_locked();

	spin_unlock_irqrestore(&text_lock, irq);

	/* Succeeded: the console draws on the screen again. */
	return 0;
}

/*
 * Reports whether a write changes the cells: the grid is drawn, or the
 * console left the screen and its cells keep following the characters.
 * While /dev/graphics or a display driver owns the screen the characters
 * are dropped, not kept for later.  The caller holds text_lock.
 */
static int
cells_live_locked(
	void)
{
	int ended;

	/* A console without a screen has no cells. */
	if (!text_surface)
		return 0;

	/* A drawn grid takes every write. */
	if (text_drawing)
		return 1;

	/* An ended console keeps its cells. */
	ended = __atomic_load_n(&text_ended, __ATOMIC_ACQUIRE);
	if (ended)
		return 1;

	/* A suspended console ignores writes. */
	return 0;
}

/*
 * Sends one character of the kernel's own on the board's serial line, with
 * a carriage return before a newline; nothing without a line.
 */
static void
line_putc(
	int character)
{
	/* A console whose line is not the console has nothing to send to. */
	if (text_board == NULL || text_board->serial_write == NULL)
		return;

	/* A terminal needs the carriage return to start the next line at its left. */
	if (character == '\n')
		text_board->serial_write('\r');

	/* The serial line, a teletype, carries every byte, control characters too. */
	text_board->serial_write(character);
}

/* Writes one character to the serial line and at the cursor. */
static void
putc_locked(
	int character)
{
	/* The line first, then the screen. */
	line_putc(character);
	screen_putc_locked(character);
}

/* Writes one character at the cursor of the grid. */
static void
screen_putc_locked(
	int character)
{
	unsigned index;
	unsigned row;
	unsigned column;
	uint8_t stored;
	int live;

	/* Nothing without cells that follow the characters. */
	live = cells_live_locked();
	if (!live)
		return;

	/* Handles the line and column control characters. */
	if (character == '\n') {
		/* A new line moves to the start of the next row. */
		newline_locked();
		return;
	} else if (character == '\r') {
		/* A carriage return moves to the start of the row. */
		cursor_move_locked(text_cursor_row, 0);
		return;
	} else if (character == '\b') {
		/* Steps back one cell without erasing. */
		if (text_cursor_column > 0)
			cursor_move_locked(text_cursor_row, text_cursor_column - 1U);
		return;
	} else if (character == '\t') {
		/* Advances to the next eight-column stop, wrapping past the row's end. */
		index = (text_cursor_column + 8U) & ~7U;
		if (index >= text_columns) {
			newline_locked();
			return;
		}

		/* Moves to the stop. */
		cursor_move_locked(text_cursor_row, index);
		return;
	}

	/* Keeps a printable character, and substitutes anything else. */
	stored = '?';
	if (character >= 0x20 && character < 0x7f)
		stored = (uint8_t)character;

	/* Stores the character in the cell's attribute and draws it. */
	row = text_cursor_row;
	column = text_cursor_column;

	/* Keeps the cell inside the array: a fatal stop writes here without the lock, beside a writer that may move the cursor. */
	if (row >= text_rows)
		row = text_rows - 1U;
	if (column >= text_columns)
		column = text_columns - 1U;
	index = row * text_columns + column;
	text_cells[index] = (uint16_t)((text_cells[index] & 0xff00U) | stored);
	draw_cell_locked(row, column);

	/* Moves past the cell, to the next row at the end of this one. */
	if (text_cursor_column + 1U >= text_columns) {
		newline_locked();
		return;
	}

	/* Moves onto the next cell of the row. */
	cursor_move_locked(text_cursor_row, text_cursor_column + 1U);
}

/* Moves the cursor to the start of the next line, scrolling at the bottom. */
static void
newline_locked(
	void)
{
	/* Moves down when there is a row below. */
	if (text_cursor_row + 1U < text_rows) {
		cursor_move_locked(text_cursor_row + 1U, 0);
		return;
	}

	/* Scrolls the grid, then draws the cursor at the start of the bottom row. */
	scroll_locked();
	cursor_move_locked(text_cursor_row, 0);
}

/* Moves every row up by one and blanks the bottom one. */
static void
scroll_locked(
	void)
{
	unsigned row;
	unsigned column;

	/* Shifts the stored rows up by one. */
	for (row = 1; row < text_rows; row++) {
		for (column = 0; column < text_columns; column++)
			text_cells[(row - 1U) * text_columns + column] = text_cells[row * text_columns + column];
	}

	/* Empties the bottom row. */
	for (column = 0; column < text_columns; column++)
		text_cells[(text_rows - 1U) * text_columns + column] = TEXT_CELL_BLANK;

	/* Draws the cells the shift changed. */
	draw_all_locked();
}

/*
 * Draws one cell when it differs from what the screen shows: the character in
 * the attribute's colors, exchanged under a shown cursor.
 */
static void
draw_cell_locked(
	unsigned row,
	unsigned column)
{
	unsigned index;
	uint32_t wanted;
	uint32_t letter;
	uint32_t behind;
	uint16_t cell;
	uint8_t attribute;
	uint8_t character;
	int cursor;

	/* Nothing is drawn while the grid is not on the screen or is quiet, nor off the grid. */
	if (!text_drawing || text_hidden || row >= text_rows || column >= text_columns)
		return;

	/* What the cell should show: its word, and the cursor's mark on the cursor's cell. */
	index = row * text_columns + column;
	cell = text_cells[index];
	wanted = cell;
	if (text_cursor_visible && row == text_cursor_row && column == text_cursor_column)
		wanted |= TEXT_DRAWN_CURSOR;

	/* An unchanged cell is left as it is. */
	if (text_drawn[index] == wanted)
		return;

	/* The cursor exchanges the cell's colors. */
	attribute = (uint8_t)(cell >> 8);
	cursor = 0;
	if ((wanted & TEXT_DRAWN_CURSOR) != 0)
		cursor = 1;
	drv_text_colors(attribute, cursor, &letter, &behind);

	/* Draws the character in its cell. */
	character = (uint8_t)cell;
	drv_boot_fb_glyph(&text_layout,
			  text_layout.left + column * text_layout.cell_width,
			  text_layout.top + row * text_layout.cell_height,
			  character,
			  letter,
			  behind);

	/* Records what the cell shows now. */
	text_drawn[index] = wanted;
}

/* Draws every cell that differs from what the screen shows. */
static void
draw_all_locked(
	void)
{
	unsigned row;
	unsigned column;

	/* Each row, left to right. */
	for (row = 0; row < text_rows; row++) {
		for (column = 0; column < text_columns; column++)
			draw_cell_locked(row, column);
	}
}

/*
 * Clears the whole screen and draws the grid on it, unless the grid is not
 * on the screen; a quiet console's screen is only made black.
 */
static void
repaint_locked(
	void)
{
	uint32_t letter;
	uint32_t paper;
	unsigned width;
	unsigned height;
	unsigned index;

	/* Leaves a screen someone else owns alone. */
	if (!text_drawing)
		return;

	/* A quiet console shows none of its cells. */
	drv_boot_fb_get_size(&width, &height);
	if (text_hidden) {
		drv_boot_fb_fill(0, 0, width, height, TEXT_QUIET_COLOR);
		return;
	}

	/* The paper of a blank cell under the grid and around it. */
	drv_text_colors(KERN_TEXT_ATTRIB_NORMAL, 0, &letter, &paper);
	drv_boot_fb_fill(0, 0, width, height, paper);

	/* Every cell now shows a blank without the cursor. */
	for (index = 0; index < text_rows * text_columns; index++)
		text_drawn[index] = TEXT_CELL_BLANK;

	/* Draws the cells that are not blank, and the cursor. */
	draw_all_locked();
}

/* Moves the cursor, drawing the cell it leaves and the cell it reaches. */
static void
cursor_move_locked(
	unsigned row,
	unsigned column)
{
	unsigned old_row;
	unsigned old_column;

	/* The cell the cursor leaves loses its mark, then the new one gains it. */
	old_row = text_cursor_row;
	old_column = text_cursor_column;
	text_cursor_row = row;
	text_cursor_column = column;
	draw_cell_locked(old_row, old_column);
	draw_cell_locked(row, column);
}

#ifdef KERN_TEST_TEXT_SUSPEND_SECONDS
/* Starts, once a boot, the thread that stands in for a graphics owner. */
static void
text_test_start(
	void)
{
	struct thread *thread;
	int error;

	/* Only the first start-up of the console starts it. */
	if (text_test_started || !text_surface)
		return;
	text_test_started = 1;

	/* The thread, at the default priority. */
	error = kthread_create(text_test_owner, NULL, SCHED_PRIORITY_DEFAULT, &thread);
	if (error != 0)
		return;

	/* Lets it run. */
	thread_start(thread);
}

/*
 * Waits KERN_TEST_TEXT_SUSPEND_SECONDS, then takes the screen as a
 * graphics owner does (the console suspended, the screen filled and
 * marked), keeps it TEXT_TEST_OWNER_SECONDS, and gives it back.
 */
static void
text_test_owner(
	void *argument)
{
	const char *mark;
	unsigned width;
	unsigned height;
	unsigned column;
	uint64_t deadline;
	uint64_t now;
	uint64_t wait_ticks;

	(void)argument;

	/* Works out when the wait ends. */
	now = clock_ticks();
	wait_ticks = kern_ms_to_ticks((uint64_t)KERN_TEST_TEXT_SUSPEND_SECONDS * 1000U);
	deadline = now + wait_ticks;

	/* Waits, whole even if the sleep comes back early. */
	for (;;) {
		now = clock_ticks();
		if (now >= deadline)
			break;

		kern_thread_sleep_until(deadline);
	}

	/* Takes the screen: the console stops drawing, then the owner's image goes on. */
	kern_logf("text: the test owner takes the screen\n");
	kern_text_suspend();
	drv_boot_fb_get_size(&width, &height);
	drv_boot_fb_fill(0, 0, width, height, TEXT_TEST_OWNER_COLOR);

	/* Marks the image on the grid's tenth row, as text a reading of the screen finds. */
	mark = TEXT_TEST_OWNER_MARK;
	for (column = 0; mark[column] != '\0'; column++) {
		drv_boot_fb_glyph(&text_layout,
				  text_layout.left + (column + 8U) * text_layout.cell_width,
				  text_layout.top + 10U * text_layout.cell_height,
				  (unsigned)(uint8_t)mark[column],
				  0xffffffU,
				  TEXT_TEST_OWNER_COLOR);
	}

	/* Keeps the screen for the owner's time, a line going to the log meanwhile. */
	now = clock_ticks();
	wait_ticks = kern_ms_to_ticks((uint64_t)TEXT_TEST_OWNER_SECONDS * 1000U);
	deadline = now + wait_ticks;
	for (;;) {
		now = clock_ticks();
		if (now >= deadline)
			break;

		kern_thread_sleep_until(deadline);
	}

	/* Tells the log the owner is done. */
	kern_logf("text: the test owner gives the screen back\n");

	/* Gives the screen back: the console draws its grid again. */
	kern_text_resume();
}
#endif
