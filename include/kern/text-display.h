/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The kernel's character-output face of the display device.
 *
 * /dev/graphics owns the display on every board, including the ability to
 * put characters on it. What that means in hardware differs: a linear
 * framebuffer draws glyphs as pixels, VGA text memory takes a cell word,
 * and the PC-98 keeps characters and attributes in two separate planes.
 * /dev/console needs none of that. It calls through this table, so it
 * stays one platform-independent multiplexer over the display and evdev.
 *
 * The board's display driver registers one table during its own bring-up.
 * Until it does, kern_text_ready() reports zero and every call here is a
 * no-op, which is the correct behaviour on a board with no display.
 */

#ifndef KERN_TEXT_DISPLAY_H
#define KERN_TEXT_DISPLAY_H

#include <stddef.h>
#include <stdint.h>
#include <kern/platform.h>

struct spinlock;
struct wait_queue;

/*
 * A caller-owned notification link for retained text changes.
 *
 * The condition lock and wait queue remain live until unobserve returns.
 * The lock is a leaf above LOCK_RANK_CONSOLE_TEXT and below the scheduler.
 * Register and unregister without holding that lock. Notifications take it
 * with interrupts disabled and only wake the queue, never call a driver.
 */
struct kern_text_observer {
	struct kern_text_observer *next;
	struct spinlock *lock;
	struct wait_queue *queue;
};

/*
 * The default text attribute on every board: light grey on black, or dark
 * characters on white where a framebuffer console draws on white paper.
 */
#define KERN_TEXT_ATTRIB_NORMAL	0x07U

/*
 * One caller-owned RAM destination for a retained text-grid snapshot.
 *
 * Null pixels with zero bytes queries geometry. Successful rendering writes
 * tightly packed BGRA8888 pixels with zero alpha; stride is reported in bytes.
 * The image is the console's whole screen, margins included, at the size its
 * characters are drawn at once.
 * The destination remains caller-owned and no framebuffer MMIO is read.
 */
struct kern_text_snapshot {
	uint32_t *pixels;
	size_t bytes;
	unsigned width;
	unsigned height;
	unsigned stride;
	/* The pixel row just below the last row of text; 0 when the board does not say (the whole height). */
	unsigned text_bottom;
};

/*
 * One range of processor physical addresses a display driver decodes, which
 * it may give to others once the console has left the display.
 */
struct kern_text_range {
	uint64_t physical;
	uint64_t bytes;
};

#ifndef KERN_HEADER_DRIVER_ONLY
/* Kernel-internal; drivers do not see these. */
/* The most ranges one call to kern_text_end() takes. */
#define KERN_TEXT_END_RANGES	4U
#endif

/*
 * Reports whether [physical, physical + bytes) meets one of the count
 * ranges.  Every range and the one asked about are non-empty and do not
 * wrap; kern_text_end() refuses a list that breaks this.
 */
static inline int
kern_text_range_overlaps(
	const struct kern_text_range *ranges,
	unsigned count,
	uint64_t physical,
	uint64_t bytes)
{
	unsigned index;

	/* Each range against the one asked about. */
	for (index = 0U; index < count; index++) {
		/* Two half-open ranges meet when each begins before the other ends. */
		if (physical < ranges[index].physical + ranges[index].bytes &&
		    ranges[index].physical < physical + bytes)
			return 1;
	}

	/* None meets it. */
	return 0;
}

/*
 * One board's character output.
 *
 * Every entry before snapshot is required. The display driver holds the cell state; this
 * table is only the way in.
 */
struct kern_text_ops {
	/* Reports the grid size in character cells. */
	void (*get_size)(unsigned *columns, unsigned *rows);

	/* Writes one character at the cursor, scrolling as needed. */
	void (*putc)(int character);

	/* Writes a terminated string at one cell with one attribute. */
	void (*write)(unsigned row, unsigned column, uint8_t attribute,
		      const char *utf8);

	/* Blanks the grid and homes the cursor. */
	void (*clear)(void);

	/* Moves the cursor; returns zero when the position is outside. */
	int (*set_cursor)(unsigned row, unsigned column);

	/* Reports the cursor position and whether it is shown. */
	void (*get_cursor)(unsigned *row, unsigned *column, int *visible);

	/* Shows or hides the cursor. */
	void (*show_cursor)(int visible);

	/* Repaints the cursor after a stream of writes. */
	void (*update_cursor)(void);

	/* Stops and restarts output while a graphics mode owns the screen. */
	void (*suspend)(void);
	void (*resume)(void);

	/* Optionally renders retained text into an independent caller-owned RAM image. */
	int (*snapshot)(struct kern_text_snapshot *snapshot);

	/*
	 * Optionally shows a console that has been kept off the screen (a quiet
	 * boot): the screen is cleared and the retained text drawn.
	 */
	void (*reveal)(void);

	/*
	 * Optionally shows the console for a fatal stop: like reveal,
	 * but also over a graphics mode that suspended the text, and without
	 * waiting on a lock this CPU may already hold.  Interrupts are disabled.
	 */
	void (*reveal_fatal)(void);

	/*
	 * Optionally shows that a quiet boot goes on: a record went to the log
	 * only (end 0: the boot splash's spinner turns), or the
	 * boot's screen is over (end 1: a display was taken for graphics, and
	 * the splash stops for good).
	 */
	void (*progress)(int end);

	/*
	 * Optionally ends the console's use of the display.  After it
	 * returns 0 or EBUSY nothing of the console (its text, a quiet boot's
	 * splash, a graphics mode the board's /dev/graphics entered, the
	 * reveal of a fatal stop, the hardware layer's early console) draws
	 * on the display again, and every mapping of the display memory made
	 * for the console or handed over by the hardware layer that can be
	 * removed is removed; the console's characters still reach its other
	 * outputs (a serial line, the log), and its cells keep following them.
	 * Returns 0 when nothing left (a mapping that could not be removed, a
	 * writer that could not be stopped) lies in one of the count ranges
	 * (none with count 0); EBUSY when something left does; the error of a
	 * removal that failed for a mapping in the ranges; or ENOTSUP, changing
	 * nothing, when the board cannot stop drawing.  A later call returns
	 * the first result, judged again against its own ranges.  Called in
	 * thread context with none of the board's own locks held; it may
	 * sleep.  The kernel may hold the display core's console mutex and the
	 * text layer's own mutex across the call.
	 */
	int (*end)(const struct kern_text_range *ranges, unsigned count);

	/*
	 * Optionally draws on the display again after end() returned, on the
	 * surface surface (the screen a display driver reports as the one it
	 * scans out now).  It acts only when the face the console drew on
	 * before it left (kern_text_surface_same()) is that surface: it maps
	 * the surface again, paints all of it (the paper's colour, or black
	 * for a quiet console), draws the cells and the cursor it kept (a
	 * quiet console draws none), and draws on it
	 * from then on.  A console that has not left changes nothing and
	 * returns 0.
	 *
	 * Returns 0; ENOTSUP, changing nothing, when this board's surface
	 * cannot come back; ESTALE, changing nothing, when the surface is not
	 * the face the console left; or the error of a mapping that failed
	 * (the console stays off the display).  Called in thread context with
	 * the display core's console mutex and the text layer's mutex held and
	 * none of the board's own locks; it may sleep.
	 */
	int (*restart)(const struct kern_boot_framebuffer *surface);

	/*
	 * Writes one character of a panic report, optional.  Called with
	 * interrupts disabled on the panicking CPU while the other CPUs may
	 * be stopped holding any lock: it tries the backend's lock for a
	 * bounded time (as reveal_fatal does), writes without it when it
	 * cannot take it, and from then on writes without trying.  It wakes
	 * no observer, allocates nothing and does not sleep.  A backend
	 * without it shows nothing of the report on its screen.
	 */
	void (*putc_fatal)(int character);

	/*
	 * Draws one character the HAL printed, optional.  Called with
	 * interrupts disabled from any context, also an NMI or a fault that
	 * came in while this CPU was inside the backend: it never waits for a
	 * lock this CPU holds, waits for another CPU's for a bounded time
	 * only, and wakes no observer.  Returns 1 when drawn, 0 when skipped
	 * (the log keeps it).  A backend without it is drawn through putc, as
	 * before.
	 */
	int (*putc_try)(int character);

	/*
	 * Optionally sends terminal output on the serial line the console
	 * writes to, exactly as it is: length bytes, a NUL among them being a
	 * byte like any other and no carriage return added, because the
	 * terminal's output processing has already applied.  Called in the
	 * context of putc (interrupts disabled, no sleeping).  Returns 1 when
	 * the serial line is the whole console, so nothing is left to draw, or
	 * 0 when there is a screen to draw on (or no serial line); a backend
	 * that sends bytes here and returns 0 must have draw, or they go out
	 * a second time through putc.
	 */
	int (*line_write)(const char *bytes, size_t length);

	/*
	 * Optionally draws one character of terminal output as putc does,
	 * without sending it on the serial line, which line_write already did.
	 * A backend without it is drawn through putc.
	 */
	void (*draw)(int character);
};

/*
 * Publish one board's character output.
 *
 * Called once, from the display driver's bring-up. A second call replaces
 * the first, which is how a board that gains a better display later can
 * hand over.
 */
void kern_text_register(const struct kern_text_ops *ops);

#ifndef KERN_HEADER_DRIVER_ONLY
/* Kernel-internal; drivers do not see these. */
/* Reports whether a board has published character output. */
int kern_text_ready(void);

/* The calls /dev/console makes. Each is a no-op with no display. */
void kern_text_get_size(unsigned *columns, unsigned *rows);
void kern_text_putc(int character);
void kern_text_write(unsigned row, unsigned column, uint8_t attribute,
		     const char *utf8);
void kern_text_clear(void);
int kern_text_set_cursor(unsigned row, unsigned column);
void kern_text_get_cursor(unsigned *row, unsigned *column, int *visible);
void kern_text_show_cursor(int visible);
void kern_text_update_cursor(void);

/*
 * The two halves of terminal output.  kern_text_line_write() sends length
 * bytes on the console's serial line as they are and returns 1 when that is
 * the whole console; 0 (also with no display, or a backend without the
 * operation) means the caller draws the bytes with kern_text_draw(), which
 * draws one character without sending it on the serial line.
 */
int kern_text_line_write(const char *bytes, size_t length);
void kern_text_draw(int character);
#endif
void kern_text_suspend(void);
void kern_text_resume(void);

/*
 * The quiet console: kern_text_reveal_screen shows it and makes the log loud,
 * leaving a hold of the log (kern_log_hold_console()) as it is;
 * kern_text_reveal ends the hold too, and kern_text_reveal_fatal does both
 * for a fatal stop, waiting for nothing.  kern_text_kernel_putc draws one
 * character of the kernel's own (the routine the log draws with, see
 * kern/klog.h), whatever the log is doing.
 */
#ifndef KERN_HEADER_DRIVER_ONLY
/* Kernel-internal; drivers do not see these. */
void kern_text_reveal(void);
void kern_text_reveal_screen(void);
void kern_text_reveal_fatal(void);

/*
 * Writes one character of a panic report through the backend's
 * putc_fatal, and does nothing when the backend has none or no backend
 * is registered.  Never calls the display observers.  For the panic
 * path only.
 */
void kern_text_putc_fatal(int character);

/*
 * Reports whether the HAL's characters were ever skipped on the screen:
 * the backend's putc_try returned 0 for one (this CPU was inside the
 * backend's lock).  Once set it stays set.  For the panic path, which
 * draws the log's last lines again when the screen may have missed some.
 */
int kern_text_try_dropped(void);

/*
 * Makes the HAL's characters that follow (kern_text_kernel_putc_try()) go
 * through the backend's putc_fatal, which waits for no lock a stopped CPU
 * may hold, and draws without it when it stays taken.  Once set it stays
 * set.  For the CPU that owns a stop, called after it showed the console
 * with kern_text_reveal_fatal(); a path that reveals and goes on does not
 * call it.
 */
void kern_text_fatal_draw_begin(void);
#endif
void kern_text_kernel_putc(int character);
void kern_text_kernel_putc_try(int character);
#ifndef KERN_HEADER_DRIVER_ONLY
/* Kernel-internal; drivers do not see these. */
void kern_text_progress(void);
#endif
void kern_text_progress_end(void);

#ifndef KERN_HEADER_DRIVER_ONLY
/* Kernel-internal; drivers do not see these. */
/*
 * The character path the HAL prints through, or NULL until a console draws.
 *
 * A console driver publishes its routine that draws a character with
 * kern_log_console_publish(), which sets this to the log's entry
 * (kern_log_hal_putc()) with a release store; a driver reads
 * kern_log_console_current() to see whether another routine was published
 * first.  Once it is set, the early console hands every character to it.
 * It is called from interrupt context and from a fatal error.
 */
extern void (*kernel_putc)(int c);
#endif

/*
 * Tells whether two descriptions of a screen are the same screen: the
 * same processor physical address, width, height, pitch and pixel format.
 * The size is not compared, because a driver may count only the bytes of
 * the rows that show.
 */
static inline int
kern_text_surface_same(
	const struct kern_boot_framebuffer *first,
	const struct kern_boot_framebuffer *second)
{
	/* The processor address the screen is at. */
	if (first->physical_base != second->physical_base)
		return 0;

	/* The visible size in pixels. */
	if (first->width != second->width)
		return 0;
	if (first->height != second->height)
		return 0;

	/* How the rows lie and what a pixel is. */
	if (first->pitch != second->pitch)
		return 0;
	if (first->format != second->format)
		return 0;

	/* The same screen. */
	return 1;
}

/*
 * Ends the console's use of the display for good, for a display driver
 * that is about to give the memory behind ranges (the processor physical
 * ranges the driver's device decodes, count of them; count 0, with ranges
 * NULL, gives none) to others and will not give it back for the rest of
 * the boot.  The console stops drawing on the display whether or not it
 * lies in the ranges; its serial output goes on.
 *
 * Returns 0 once nothing of the console draws on the display and nothing
 * left of it can write to or keeps a mapping of memory in the ranges;
 * EBUSY when the console stopped but a mapping or writer it could not
 * remove lies in the ranges; ENOTSUP, changing nothing, when no console is
 * published or the board's console cannot stop; EINVAL, changing nothing,
 * for an oversized list or an empty or wrapping range; or the error of a
 * removal that failed for a mapping in the ranges.  The caller holds none
 * of the display driver's locks; the call may sleep.  After it was
 * called, kern_text_restart() refuses, so the console never draws on the
 * display again.
 */
int kern_text_end(const struct kern_text_range *ranges, unsigned count);

/*
 * Moves the console off the display like kern_text_end(), except that the
 * display core may bring it back with kern_text_restart().  Only the
 * display core calls it, for a display a client took; the arguments and
 * the results are those of kern_text_end().
 */
int kern_text_leave(const struct kern_text_range *ranges, unsigned count);

/*
 * Draws the console on the display again, on surface (the screen the
 * display drivers agreed is the one now shown, see kern_text_ops.restart).
 *
 * Returns 0 once the console draws on it, or at once when it never left;
 * ENOTSUP, changing nothing, when no console is published, the board's
 * console has no restart, or kern_text_end() was called (that call is for
 * good); EINVAL for a missing surface; ESTALE when surface is not the face
 * the console left; or the error of a mapping that failed.  Only the
 * display core calls it.  Thread context; it may sleep.
 */
int kern_text_restart(const struct kern_boot_framebuffer *surface);

/*
 * Registers the display core's function that gives the display back to the
 * console when no client holds it, and asks it to (kern_text_return()).
 * Only the first registration counts.
 *
 * The function returns 0 when the console draws on the display afterwards
 * and an error number when it does not.  It is called in thread context
 * with no lock held.
 */
void kern_text_set_return(int (*give_back)(void));

#ifndef KERN_HEADER_DRIVER_ONLY
/* Kernel-internal; drivers do not see these. */
/*
 * Asks the display core to give the display back to the console now.
 *
 * Returns what the registered function returns, or ENOTSUP when none is
 * registered.  Thread context, no lock held.
 */
int kern_text_return(void);
#endif

/* Renders or queries an optional retained-cell snapshot, without reading display memory. */
int kern_text_snapshot(struct kern_text_snapshot *snapshot);

/* Changes after completed text mutations; consumers compare successive observations. */
uint32_t kern_text_generation(void);

/*
 * Subscribes an initialized caller-owned condition queue to text mutations.
 * Read the generation after registration to include earlier text changes.
 */
int
kern_text_observe(
	struct kern_text_observer *observer,
	struct spinlock *lock,
	struct wait_queue *queue);

/*
 * Removes a subscription and waits for every in-flight wake to finish.
 * Repeated removal is harmless, and the caller may then free the link.
 */
void
kern_text_unobserve(
	struct kern_text_observer *observer);

#endif
