/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef KERN_KERN_KLOG_H
#define KERN_KERN_KLOG_H

#include <stddef.h>
#include <stdint.h>

void
kern_log_write(
	const char *bytes,
	size_t length);

void
kern_logf(
	const char *format,
	...)
__attribute__((format(printf, 1, 2)));

/* Reports whether the log is quiet (the boot parameter kmsg=quiet). */
int
kern_log_quiet(void);

/*
 * The routine that draws one character of the kernel's console, and the
 * calls that publish it.
 *
 * The HAL prints its own text a character at a time through kernel_putc, which
 * is published together with the routine and always records into the ring
 * (and draws unless the log is quiet).  The routine itself only draws, so the
 * kernel can write to the console without recording a second time.  It is
 * called from interrupt context and from a fatal stop, so it must not sleep
 * and must take only interrupt-safe locks.
 *
 * The characters the HAL prints may also come from an NMI, or from a fault
 * that came in while this CPU was inside the console, so they are drawn by a
 * second routine of the console that never waits for a lock this CPU holds
 * (a console without one is drawn by its first routine, as before).
 */
typedef void (*kern_log_console_fn)(int character);

/*
 * Publishes the routine that draws the kernel's console, and makes the HAL
 * print through the log from now on.  Ignores a missing routine.
 *
 * draw_hal draws the characters the HAL prints (see above), or is NULL when
 * the console draws them with draw.
 */
void
kern_log_console_publish(
	kern_log_console_fn draw,
	kern_log_console_fn draw_hal);

/*
 * Reports the published routine, or NULL while the HAL's early console is
 * the only console.
 */
kern_log_console_fn
kern_log_console_current(void);

#ifndef KERN_HEADER_DRIVER_ONLY
/* The log's own calls, which only the kernel uses. */

void
kern_log_init(void);

size_t
kern_log_snapshot(
	char *buffer,
	size_t capacity,
	uint64_t *dropped);

size_t
kern_log_capacity(void);

/*
 * The quiet log (the boot parameter kmsg=quiet): records go to
 * the ring (dmesg) and the platform debug port, not to the console.
 */
void
kern_log_set_quiet(
	int quiet);

/*
 * Keeps the text of a fatal stop in the ring only: no console is
 * written, and the ring's lock is taken only when this CPU does not already
 * hold it and another CPU gives it up within a bound.  Called with
 * interrupts disabled on the way to a stop.
 */
void
kern_log_record_fatal(
	const char *text);

/*
 * Draws the last lines of the ring again on the way to a stop, for a
 * console that was quiet until the stop showed it: what the HAL printed
 * meanwhile reached the ring and the debug console only.
 *
 * put: draws one character; NULL draws nothing.  lines: at most this many
 * lines, counted back from the end of the ring (a last line without its
 * newline counts as one); 0 draws nothing.  bytes: at most this many bytes
 * are drawn; when the lines are longer, the oldest of them are cut and the
 * first one drawn may start in its middle.
 *
 * The ring's lock is taken as kern_log_record_fatal() takes it: not when
 * this CPU holds it already, and only for a bounded time when another CPU
 * holds it; past the bound the ring is read without the lock.  With the
 * lock, the HAL's complete lines that wait for the ring are moved into it
 * first; without it, they are drawn after the ring's lines from where they
 * wait, and left there.  Called with interrupts disabled; allocates
 * nothing, records nothing and removes nothing from the ring.  Returns the
 * number of bytes drawn.
 */
size_t
kern_log_replay_fatal(
	kern_log_console_fn put,
	unsigned lines,
	size_t bytes);

/*
 * Appends one record to the ring only, without waiting for a CPU that
 * holds it: tried within a bound, and dropped (EBUSY) when the ring stays
 * taken or this CPU holds it already.  The consoles are not written.
 * For reports written where waiting could stop the reporting CPU too.
 */
int
kern_log_write_unblocked(
	const char *bytes,
	size_t length);

/*
 * Draws one character on the kernel's console without recording it: with
 * the published routine, or with the HAL's early console before one is
 * published.  For text the kernel records on its own, or that is not the
 * kernel's to record.
 */
void
kern_log_console_putc(
	int character);

/*
 * Takes one character that the HAL prints (the published kernel_putc).
 *
 * The character is put into a line of its CPU, which reaches the ring when
 * it is complete; it is drawn too, unless the log is quiet.  The log takes
 * no lock and waits for none, and the drawing is the console's routine for
 * the HAL's characters, which does not wait for a lock this CPU holds, so
 * it can run in any context the HAL prints in, also an NMI.
 */
void
kern_log_hal_putc(
	int character);

/*
 * Logs one step of the boot with the milliseconds since the kernel's clock
 * started ("boot: at N ms: STEP"), so that dmesg shows where a boot spends
 * its time, also when the log is quiet.
 */
void
kern_log_boot_step(
	const char *step);
#endif

#endif
