/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The kernel's character-output face of the display device.
 *
 * This holds one table and forwards to it. The table is published once
 * during the display driver's bring-up and read on every console write,
 * so it is stored and loaded atomically rather than under a lock: taking
 * a lock here would put one on the path of every character.
 */

#include <uapi/errno.h>
#include <stddef.h>

#include "kern/text-display.h"
#include "kern/klog.h"
#include <kern/lock.h>
#include <kern/waitq.h>
#include "tty-column.h"

/* The published backend is immutable and outlives every atomic reader. */
static const struct kern_text_ops *text_ops;

/*
 * This unsigned counter changes after completed text mutations and backend replacement.
 * Equality is a redraw hint between observations, not a globally unique lifetime token.
 */
static uint32_t text_generation;

/*
 * The UTF-8 character of the terminal output that kern_text_draw() is drawing
 * on a backend with a line of its own, whose font is ASCII only.  Only the
 * bytes of one writer at a time come through: the terminal draws under its
 * output lock or its show mutex.  All zero means no character is pending.
 * The column counts for the differences between two bytes only.
 */
static struct tty_column text_character;

/*
 * 1 once a character of the HAL was skipped on the screen because its CPU
 * was inside the backend; never cleared.  Stored with a release, read with
 * an acquire.
 */
static int text_try_dropped;

/*
 * 1 once a stop draws the HAL's characters through the backend's fatal form;
 * never cleared.  Stored with a release, read with an acquire.
 */
static int text_fatal_draw;

/*
 * Serializes the console's leave, end and restart against each other.
 *
 * The board's end and restart change the display mappings and the drawing
 * state, so only one of them runs at a time, and the answer to "may the
 * console come back" is read in the same step that decides it.  It is
 * initialized by the first registration, before the table is published; a
 * caller that sees the table sees the mutex.
 */
static struct mutex text_end_lock;

/* Whether text_end_lock was initialized (the first registration did it). */
static int text_end_lock_ready;

/*
 * Whether kern_text_end() was called: the console then never draws on the
 * display again, and kern_text_restart() refuses.  Protected by
 * text_end_lock.
 */
static int text_end_final;

/*
 * The display core's function that gives the display back to the console,
 * or NULL until the display core registers it.  Stored once with a release
 * and read with an acquire.
 */
static int (*text_give_back)(void);

/* Notification links retire under this lock before their caller-owned storage disappears. */
static struct spinlock text_observer_lock = {
	{ 0U }, LOCK_RANK_CONSOLE_TEXT, "text observers", 0U, 0U
};

/* Only active snapshot consumers subscribe, so graphics ownership need not wake them. */
static struct kern_text_observer *text_observers;

static const struct kern_text_ops *ops(void);
static void text_changed(void);
static int text_ranges_check(const struct kern_text_range *ranges, unsigned count);
static int text_end_common(const struct kern_text_range *ranges, unsigned count, int final);

/*
 * Publishes one board's character output.
 */
void
kern_text_register(
	const struct kern_text_ops *ops)
{
	/*
	 * The mutex that serializes leave, end and restart exists before any
	 * reader can see a table.  The first registration runs on the boot CPU.
	 */
	if (!text_end_lock_ready) {
		(void)mutex_init(&text_end_lock, LOCK_RANK_DEVICE, "text end");
		__atomic_store_n(&text_end_lock_ready, 1, __ATOMIC_RELEASE);
	}

	/* Releases the completed table to every reader. */
	__atomic_store_n(&text_ops, ops, __ATOMIC_RELEASE);

	/* Snapshot consumers must repaint even when the replacement backend kept the same text. */
	text_changed();

	/* Succeeded: readers can observe the new immutable backend and its redraw generation. */
	return;
}

/*
 * Reports whether a board has published character output.
 */
int
kern_text_ready(
	void)
{
	/* Reports the published table's presence. */
	return __atomic_load_n(&text_ops, __ATOMIC_ACQUIRE) != NULL;
}

/*
 * Reports the grid size in character cells.
 */
void
kern_text_get_size(
	unsigned *columns,
	unsigned *rows)
{
	const struct kern_text_ops *table;

	/* Reports an empty grid when no display is published. */
	table = ops();
	if (table == NULL) {
		if (columns != NULL)
			*columns = 0;
		if (rows != NULL)
			*rows = 0;
		return;
	}
	table->get_size(columns, rows);
}

/*
 * Writes one character at the cursor.
 */
void
kern_text_putc(
	int character)
{
	const struct kern_text_ops *table;

	/* Discards output until a display is published. */
	table = ops();
	if (table != NULL) {
		table->putc(character);

		/* Publishes the appended character and updated cursor to snapshot consumers. */
		text_changed();
	}

	/* Succeeded: the available backend completed its text operation. */
	return;
}

/*
 * Sends terminal output on the console's serial line as it is, and reports
 * whether the line is the whole console.
 */
int
kern_text_line_write(
	const char *bytes,
	size_t length)
{
	const struct kern_text_ops *table;
	int line_only;

	/* A console with no display, or a backend without a line of its own, draws everything itself. */
	table = ops();
	if (table == NULL || table->line_write == NULL)
		return 0;

	/* The backend sends the bytes and says whether there is a screen left to draw. */
	line_only = table->line_write(bytes, length);

	/* Reports whether the line is the whole console. */
	return line_only;
}

/*
 * Draws one byte of terminal output, leaving the serial line to
 * kern_text_line_write().
 *
 * A backend with a line of its own draws an ASCII font only, so a character
 * of more than one byte shows as a '?' for each column it takes, which keeps
 * the cursor where the line editing of the terminal counts it.  A backend
 * without one takes every byte, since it may decode them itself.
 */
void
kern_text_draw(
	int character)
{
	const struct kern_text_ops *table;
	unsigned before;
	uint8_t byte;

	/* Discards output until a display is published. */
	table = ops();
	if (table == NULL)
		return;

	/* A backend without a line of its own draws with the ordinary character path. */
	byte = (uint8_t)character;
	if (table->draw == NULL) {
		table->putc(character);
	} else if (byte < 0x80U) {
		/* A character that this byte cuts short shows as one replacement. */
		if (text_character.remaining != 0U)
			table->draw('?');

		tty_column_advance(&text_character, byte);
		table->draw(character);
	} else {
		/* The columns the byte adds, which are none until a character is whole. */
		before = text_character.column;
		tty_column_advance(&text_character, byte);
		while (before != text_character.column) {
			table->draw('?');
			before++;
		}
	}

	/* Publishes the drawn character to snapshot consumers. */
	text_changed();
}

/*
 * Draws one character of the kernel's own on the console.
 *
 * This is the routine the log draws with (kern_log_console_publish()): it
 * only draws.  The log records the characters the HAL prints before it calls
 * this, and keeps them off the screen while it is quiet.
 */
void
kern_text_kernel_putc(
	int character)
{
	/* The character on the console. */
	kern_text_putc(character);
}

/*
 * Draws one character the HAL printed on the console.
 *
 * This is the routine the log draws the HAL's characters with
 * (kern_log_console_publish()).  The HAL prints from an NMI or from a fault
 * that came in while this CPU was inside the console, so a backend that has
 * putc_try draws through it: no lock this CPU holds is taken again, and no
 * observer is woken (the next record of the kernel brings the screen up to
 * date).  A backend without it is drawn through putc.
 */
void
kern_text_kernel_putc_try(
	int character)
{
	const struct kern_text_ops *table;
	int drawn;

	/* Discards output until a display is published. */
	table = ops();
	if (table == NULL)
		return;

	/* A stop that drew the console through the fatal form draws the HAL's characters the same way. */
	if (__atomic_load_n(&text_fatal_draw, __ATOMIC_ACQUIRE) != 0 && table->putc_fatal != NULL) {
		table->putc_fatal(character);
		return;
	}

	/* A backend without the try form draws as the log's own records do. */
	if (table->putc_try == NULL) {
		kern_text_putc(character);
		return;
	}

	/* Publishes the drawn character to snapshot consumers without waking them. */
	drawn = table->putc_try(character);
	if (drawn)
		__atomic_add_fetch(&text_generation, 1U, __ATOMIC_RELEASE);

	/* A skipped character is remembered, so that a stop draws the log's last lines again. */
	if (!drawn)
		__atomic_store_n(&text_try_dropped, 1, __ATOMIC_RELEASE);
}

/*
 * Reports whether a character of the HAL was ever skipped on the screen.
 */
int
kern_text_try_dropped(
	void)
{
	/* Set by the first skipped character and never cleared. */
	return __atomic_load_n(&text_try_dropped, __ATOMIC_ACQUIRE) != 0;
}

/*
 * Makes the HAL's characters go through the backend's fatal form from now on.
 */
void
kern_text_fatal_draw_begin(
	void)
{
	/* Set by the CPU that owns a stop and never cleared. */
	__atomic_store_n(&text_fatal_draw, 1, __ATOMIC_RELEASE);
}

/*
 * Shows a console kept off the screen and lets the whole log be written on
 * it again.
 */
void
kern_text_reveal(
	void)
{
	/* Ends a hold of the log, so that what comes next is on the screen. */
	(void)kern_log_hold_console(0);

	/* Shows the screen. */
	kern_text_reveal_screen();
}

/*
 * Shows a console kept off the screen, and makes the log loud again.  A hold
 * of the log (kern_log_hold_console()) stays.
 */
void
kern_text_reveal_screen(
	void)
{
	const struct kern_text_ops *table;

	/* A quiet log is drawn again. */
	kern_log_set_quiet(0);

	/* The backend draws what it kept. */
	table = ops();
	if (table != NULL && table->reveal != NULL) {
		table->reveal();
		text_changed();
	}
}

/*
 * Shows the console for a fatal stop, even over a graphics mode.
 *
 * A board without the fatal form falls back to the ordinary reveal, which
 * draws only over a quiet boot.
 */
void
kern_text_reveal_fatal(
	void)
{
	const struct kern_text_ops *table;

	/* Every kernel message goes to the console again; letting go of the hold waits for nothing. */
	(void)kern_log_hold_console(0);
	kern_log_set_quiet(0);

	/* The backend takes the screen back and draws what it kept. */
	table = ops();
	if (table == NULL)
		return;

	/* The fatal form when the backend has one, else the quiet-boot form. */
	if (table->reveal_fatal != NULL) {
		table->reveal_fatal();
	} else if (table->reveal != NULL) {
		table->reveal();
	}
}

/*
 * Writes one character of a panic report through the backend's own fatal
 * form: no observer is told and nothing waits, because the other
 * processors may be stopped holding any lock.  A backend without the form,
 * or no backend, draws nothing.
 */
void
kern_text_putc_fatal(
	int character)
{
	const struct kern_text_ops *table;

	/* The backend's fatal form, when it has one. */
	table = ops();
	if (table != NULL && table->putc_fatal != NULL)
		table->putc_fatal(character);
}

/*
 * Shows that a quiet boot goes on: the log took a record nobody sees.
 * A display without the operation shows nothing.
 */
void
kern_text_progress(
	void)
{
	const struct kern_text_ops *table;

	/* The backend's sign of progress, when it has one. */
	table = ops();
	if (table != NULL && table->progress != NULL)
		table->progress(0);
}

/*
 * Ends the quiet boot's sign of progress: a display was taken for graphics
 * (the greeter or a session), so nothing is drawn under it any more.
 */
void
kern_text_progress_end(
	void)
{
	const struct kern_text_ops *table;

	/* The backend stops showing progress, when it shows any. */
	table = ops();
	if (table != NULL && table->progress != NULL)
		table->progress(1);
}

/*
 * Writes a terminated string at one cell with one attribute.
 */
void
kern_text_write(
	unsigned row,
	unsigned column,
	uint8_t attribute,
	const char *utf8)
{
	const struct kern_text_ops *table;

	/* Discards output until a display is published. */
	table = ops();
	if (table != NULL) {
		table->write(row, column, attribute, utf8);

		/* Publishes the replaced text span to snapshot consumers. */
		text_changed();
	}

	/* Succeeded: the available backend completed its text operation. */
	return;
}

/*
 * Blanks the grid and homes the cursor.
 */
void
kern_text_clear(
	void)
{
	const struct kern_text_ops *table;

	/* Does nothing without a display. */
	table = ops();
	if (table != NULL) {
		table->clear();

		/* Publishes the cleared retained grid to snapshot consumers. */
		text_changed();
	}

	/* Succeeded: the available backend completed its text operation. */
	return;
}

/*
 * Moves the cursor.
 */
int
kern_text_set_cursor(
	unsigned row,
	unsigned column)
{
	const struct kern_text_ops *table;
	int placement;

	/* Reports failure without a display. */
	table = ops();
	if (table == NULL)
		return 0;

	/* Retains the backend's cursor convention while notifying snapshot consumers. */
	placement = table->set_cursor(row, column);
	text_changed();

	/* Succeeded: reports the backend's placement answer. */
	return placement;
}

/*
 * Reports the cursor position and whether it is shown.
 */
void
kern_text_get_cursor(
	unsigned *row,
	unsigned *column,
	int *visible)
{
	const struct kern_text_ops *table;

	/* Reports a hidden home cursor without a display. */
	table = ops();
	if (table == NULL) {
		if (row != NULL)
			*row = 0;
		if (column != NULL)
			*column = 0;
		if (visible != NULL)
			*visible = 0;
		return;
	}
	table->get_cursor(row, column, visible);
}

/*
 * Shows or hides the cursor.
 */
void
kern_text_show_cursor(
	int visible)
{
	const struct kern_text_ops *table;

	/* Does nothing without a display. */
	table = ops();
	if (table != NULL) {
		table->show_cursor(visible);

		/* Publishes the changed cursor visibility to snapshot consumers. */
		text_changed();
	}

	/* Succeeded: the available backend completed its text operation. */
	return;
}

/*
 * Repaints the cursor after a stream of writes.
 */
void
kern_text_update_cursor(
	void)
{
	const struct kern_text_ops *table;

	/* Does nothing without a display. */
	table = ops();
	if (table != NULL) {
		table->update_cursor();

		/* Publishes the completed cursor repaint to snapshot consumers. */
		text_changed();
	}

	/* Succeeded: the available backend completed its text operation. */
	return;
}

/*
 * Stops output while a graphics mode owns the screen.
 */
void
kern_text_suspend(
	void)
{
	const struct kern_text_ops *table;

	/* Does nothing without a display. */
	table = ops();
	if (table != NULL) {
		table->suspend();

		/* Publishes the backend's suspended rendering state to snapshot consumers. */
		text_changed();
	}

	/* Succeeded: the available backend completed its text operation. */
	return;
}

/*
 * Restarts output and repaints the retained screen.
 */
void
kern_text_resume(
	void)
{
	const struct kern_text_ops *table;

	/* Does nothing without a display. */
	table = ops();
	if (table != NULL) {
		table->resume();

		/* Publishes the resumed retained text to snapshot consumers. */
		text_changed();
	}

	/* Succeeded: the available backend completed its text operation. */
	return;
}

/*
 * Ends the console's use of the display for good.
 *
 * The board stops its console as kern_text_leave() asks, and the console
 * refuses to come back from now on, so a driver that gives the display
 * memory away can rely on it.
 */
int
kern_text_end(
	const struct kern_text_range *ranges,
	unsigned count)
{
	int error;

	/* The board stops, and the end is final. */
	error = text_end_common(ranges, count, 1);
	if (error != 0)
		return error;

	/* Succeeded: nothing of the console draws on the display or keeps memory in the ranges. */
	return 0;
}

/*
 * Moves the console off the display, so that it may come back.
 */
int
kern_text_leave(
	const struct kern_text_range *ranges,
	unsigned count)
{
	int error;

	/* The board stops, and the display core may restart it. */
	error = text_end_common(ranges, count, 0);
	if (error != 0)
		return error;

	/* Succeeded: nothing of the console draws on the display or keeps memory in the ranges. */
	return 0;
}

/*
 * Draws the console on the display again.
 */
int
kern_text_restart(
	const struct kern_boot_framebuffer *surface)
{
	const struct kern_text_ops *table;
	int error;

	/* A board that publishes no console has nothing to restart. */
	table = ops();
	if (table == NULL)
		return ENOTSUP;

	/* A restart needs the screen to come back to. */
	if (surface == NULL)
		return EINVAL;

	/* The decision and the board's restart are one step. */
	mutex_lock(&text_end_lock);

	/* An end that was final, or a board whose surface cannot come back, changes nothing. */
	if (text_end_final != 0 || table->restart == NULL) {
		mutex_unlock(&text_end_lock);
		return ENOTSUP;
	}

	/* The board maps the surface again and draws what it kept. */
	error = table->restart(surface);

	mutex_unlock(&text_end_lock);

	/* A console that came back has new retained-text state for snapshot consumers. */
	if (error == 0)
		text_changed();

	/* Reports why the console did not come back. */
	if (error != 0)
		return error;

	/* Succeeded: the console draws on the display again, or never left it. */
	return 0;
}

/*
 * Registers the display core's give-back function, the first one only.
 */
void
kern_text_set_return(
	int (*give_back)(void))
{
	int (*expected)(void);

	/* Only the first registration counts. */
	expected = NULL;
	(void)__atomic_compare_exchange_n(&text_give_back, &expected, give_back, 0,
					  __ATOMIC_RELEASE, __ATOMIC_RELAXED);

	/* Succeeded: the display core can be asked to give the display back. */
	return;
}

/*
 * Asks the display core to give the display back to the console now.
 */
int
kern_text_return(
	void)
{
	int (*give_back)(void);
	int error;

	/* Pairs with the release of the registration. */
	give_back = __atomic_load_n(&text_give_back, __ATOMIC_ACQUIRE);
	if (give_back == NULL)
		return ENOTSUP;

	/* The display core decides whether the display can be given back. */
	error = give_back();

	/* Reports why the display was not given back. */
	if (error != 0)
		return error;

	/* Succeeded: the console draws on the display. */
	return 0;
}

/*
 * Renders the published backend's retained cells into caller-owned ordinary RAM.
 */
int
kern_text_snapshot(
	struct kern_text_snapshot *snapshot)
{
	const struct kern_text_ops *table;
	int error;

	/* An absent request cannot receive geometry or pixels. */
	if (snapshot == NULL)
		return EINVAL;

	/* Backends without retained-cell rendering keep their existing text behavior. */
	table = ops();
	if (table == NULL)
		return ENOTSUP;

	/* The optional tail callback allows legacy platform tables to remain unchanged. */
	if (table->snapshot == NULL)
		return ENOTSUP;

	/* Only the renderer reads its retained character state and owns its text lock. */
	error = table->snapshot(snapshot);
	if (error != 0)
		return error;

	/* Succeeded: the caller owns either exact geometry or a complete independent image. */
	return 0;
}

/*
 * Observes completed text mutations without entering any display or console lock.
 */
uint32_t
kern_text_generation(
	void)
{
	uint32_t generation;

	/* Acquire ordering observes retained text writes which preceded this redraw hint. */
	generation = __atomic_load_n(&text_generation, __ATOMIC_ACQUIRE);

	/* Succeeded: the caller may compare this generation with its last displayed snapshot. */
	return generation;
}

/*
 * Publishes a caller-owned wake destination without transferring its lifetime.
 */
int
kern_text_observe(
	struct kern_text_observer *observer,
	struct spinlock *lock,
	struct wait_queue *queue)
{
	struct kern_text_observer *entry;
	unsigned long irq;

	/* A notification must own a complete condition lock and queue pair. */
	if (observer == NULL ||
	    lock == NULL ||
	    queue == NULL)
		return EINVAL;

	/* Reject reverse lock ordering before an interrupt can encounter the destination. */
	if (lock->rank <= LOCK_RANK_CONSOLE_TEXT || lock->rank >= LOCK_RANK_SCHEDULER)
		return EINVAL;

	/* The registry lock serializes duplicate registration with mutation and removal. */
	irq = spin_lock_irqsave(&text_observer_lock);

	/* An already linked object cannot be repurposed while notifications reference it. */
	for (entry = text_observers; entry != NULL; entry = entry->next) {
		/* Each caller-owned link may occur in the registry at most once. */
		if (entry == observer) {
			spin_unlock_irqrestore(&text_observer_lock, irq);
			return EBUSY;
		}
	}

	/* Publish the complete destination before releasing the registry lock. */
	observer->lock = lock;
	observer->queue = queue;
	observer->next = text_observers;
	text_observers = observer;

	spin_unlock_irqrestore(&text_observer_lock, irq);

	/* Succeeded: subsequent text changes notify this destination until removal. */
	return 0;
}

/*
 * Ends a notification lifetime before its owner can retire the condition queue.
 */
void
kern_text_unobserve(
	struct kern_text_observer *observer)
{
	struct kern_text_observer **link;
	unsigned long irq;

	/* A missing subscription owns no notification lifetime. */
	if (observer == NULL)
		return;

	/* Taking the registry lock also waits for any earlier complete wake operation. */
	irq = spin_lock_irqsave(&text_observer_lock);

	/* Unlink by identity so repeated removal never dereferences retired destinations. */
	for (link = &text_observers; *link != NULL; link = &(*link)->next) {
		/* Only this exact link loses its registered wake destination. */
		if (*link == observer) {
			*link = observer->next;
			observer->next = NULL;
			observer->lock = NULL;
			observer->queue = NULL;
			break;
		}
	}

	spin_unlock_irqrestore(&text_observer_lock, irq);

	/* Succeeded: no notification can access the caller-owned link after return. */
	return;
}

/*
 * Judges a list of ranges a board can compare against: at most
 * KERN_TEXT_END_RANGES, present when counted, each non-empty and not
 * wrapping, so that the overlap test holds.
 */
static int
text_ranges_check(
	const struct kern_text_range *ranges,
	unsigned count)
{
	unsigned index;

	/* A list the board can judge: at most KERN_TEXT_END_RANGES, present when counted. */
	if (count > KERN_TEXT_END_RANGES)
		return EINVAL;
	if (count != 0U && ranges == NULL)
		return EINVAL;

	/* Each range non-empty and not wrapping, so that the overlap test holds. */
	for (index = 0U; index < count; index++) {
		/* An empty range says nothing. */
		if (ranges[index].bytes == 0U)
			return EINVAL;

		/* A range past the end of the address space wraps. */
		if (ranges[index].physical + ranges[index].bytes < ranges[index].physical)
			return EINVAL;
	}

	/* Succeeded: every range can be compared. */
	return 0;
}

/*
 * Stops the board's console and judges what is left against the ranges;
 * final says whether the console may never come back.
 */
static int
text_end_common(
	const struct kern_text_range *ranges,
	unsigned count,
	int final)
{
	const struct kern_text_ops *table;
	int error;

	/* Refuses a list the board cannot judge. */
	error = text_ranges_check(ranges, count);
	if (error != 0)
		return error;

	/* A board that publishes no console, or one that cannot stop, changes nothing. */
	table = ops();
	if (table == NULL || table->end == NULL)
		return ENOTSUP;

	/* The decision to end and the board's end are one step against a restart. */
	mutex_lock(&text_end_lock);

	/* A final end shuts the way back before the board lets the display go. */
	if (final != 0)
		text_end_final = 1;

	/* The board stops its console and judges what is left against the ranges. */
	error = table->end(ranges, count);

	mutex_unlock(&text_end_lock);

	/* A console that stopped has new retained-text state for snapshot consumers. */
	if (error == 0 || error == EBUSY)
		text_changed();

	/* Reports a failure the board saw. */
	if (error != 0)
		return error;

	/* Succeeded: nothing of the console draws on the display or keeps memory in the ranges. */
	return 0;
}

/* Reads the published table, or NULL before any board registers. */
static const struct kern_text_ops *
ops(void)
{
	/* Pairs with the release in the register path. */
	return __atomic_load_n(&text_ops, __ATOMIC_ACQUIRE);
}

/* Publishes retained text before waking only the consumers currently displaying it. */
static void
text_changed(
	void)
{
	struct kern_text_observer *observer;
	unsigned long irq;

	/* Text backend locks have already been released before this notification boundary. */
	__atomic_add_fetch(&text_generation, 1U, __ATOMIC_RELEASE);
	irq = spin_lock_irqsave(&text_observer_lock);

	/* Holding the registry excludes removal until every destination wake has finished. */
	for (observer = text_observers; observer != NULL; observer = observer->next) {
		/* The subscriber lock serializes sleep registration with this IRQ-safe notification. */
		spin_lock(observer->lock);

		waitq_wake_all(observer->queue);

		spin_unlock(observer->lock);
	}

	spin_unlock_irqrestore(&text_observer_lock, irq);

	/* Succeeded: each subscribed consumer can observe this text generation. */
	return;
}
