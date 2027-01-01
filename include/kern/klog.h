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

/*
 * The classes of diagnostic records.
 *
 * A diagnostic record tells how a driver or the kernel went about its
 * work: the progress of a bring-up, what it read of the hardware, a dump,
 * one event of many at run time.  It is kept in the ring (dmesg) and
 * written to the platform debug port as every record is, and is drawn on
 * the console only when the boot parameter kmsg.debug= names its class.
 * What a person at the machine needs without asking for it -- an error, a
 * warning, a device or a feature given up, an answer to a parameter the
 * administrator set, the short summary of a device -- is logged with
 * kern_logf() instead.
 *
 * The classes and their names are the rows of klog-classes.def.  kmsg.debug=
 * takes the name of each class, and also gpu (the classes of the GPU
 * drivers: i915, xe, nvrtx, amdrdna, videocore, powervr, mali, ghci and
 * venus), all (every class) and off (no class).
 */
enum kern_log_class {
	/* One constant for each class row of the table, in its order. */
#define KERN_LOG_CLASS_ROW(key, name, menu) KERN_LOG_CLASS_##key,
#include "klog-classes.def"

	/* The number of classes; names no class. */
	KERN_LOG_CLASS_COUNT
};

/*
 * Formats one diagnostic record of a class and logs it.
 *
 * log_class: the record's class.  A value that names no class
 * (KERN_LOG_CLASS_COUNT or more) is logged as a class that is never drawn.
 * format: as kern_logf(); NULL logs nothing.
 *
 * The record is rendered and cut as kern_logf() does (at most 511 bytes),
 * appended to the ring and written to the debug port.  It is drawn on the
 * console only when kmsg.debug= names its class and the log is not quiet.
 * It may be called wherever kern_logf() may.
 */
void
kern_logf_debug(
	enum kern_log_class log_class,
	const char *format,
	...)
__attribute__((format(printf, 2, 3)));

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
 * Holds the log off a loud console (nonzero), or lets it draw there again
 * (zero).  While held, a record of the kernel, a diagnostic whose class
 * kmsg.debug= does not name and the HAL's characters (unless the class hal
 * is named) go to the ring only; with every class named (kmsg=console) the
 * hold has no effect.  Apart from the quiet log: neither changes the other.
 * A HAL whose stops never reach kernel_fatal_handler() keeps its characters
 * on the console, because nothing would draw them again.
 *
 * Reports 1 when no record that started before the hold is being drawn any
 * more, and 0 when one still may be (this CPU holds the consoles, or another
 * CPU kept them past the bound); the hold is in force either way.  Letting go
 * waits for nothing and reports 1.  Takes no lock, and holding waits, so a
 * path of a stop only lets go.
 */
int
kern_log_hold_console(
	int hold);

/* Reports whether the hold was asked for (not whether it has an effect). */
int
kern_log_console_held(void);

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
 * its time, also when the log is quiet.  The record is a diagnostic of the
 * class boot: it is drawn on the console only with kmsg.debug=boot or all.
 */
void
kern_log_boot_step(
	const char *step);

/*
 * Takes the classes kmsg.debug= names, from the loader's line before it
 * is parsed.
 *
 * value: the text after "kmsg.debug=", up to the end of the token;
 * length: its bytes.  It need not be terminated.  NULL or a length of 0
 * names no class.  Names are separated by commas; i915, xe, nvrtx,
 * amdrdna, videocore, powervr, mali, ghci, venus, boot, hal, ucsi, platform,
 * storage, usb, net, input, acpi, audio, power, gpu, all and off are known.
 * A name the log does not know is left out, and one record
 * "kmsg: kmsg.debug= names no class NAME; it is ignored\n" is logged for
 * it, NAME cut at 15 bytes.  Bytes that are not names or commas need no
 * refusal here: the parse of the boot parameters refuses them later and
 * the boot stops.  Never reads past length.
 *
 * Called on the boot CPU before another CPU starts and before a driver
 * logs.  A later call replaces the classes and the count of unknown names
 * (the host tests call it more than once).
 *
 * all: nonzero adds every class to what value names (the boot parameter
 * kmsg=console asks for it).
 */
void
kern_log_debug_configure(
	const char *value,
	size_t length,
	int all);

/*
 * Reports how many names the last kern_log_debug_configure() did not know,
 * and the first of them (cut at 15 bytes, terminated) through first, which
 * may be NULL.  The storage stays valid until the next configure.
 */
unsigned
kern_log_debug_unknown(
	const char **first);

/*
 * Reports whether a record or a character of the HAL has been kept off a
 * loud console since the log started (a class kmsg.debug= does not name, or
 * one the hold kept back).  A panic draws the ring's last lines again when it
 * has, so what came just before the stop is on the screen.  Safe on the
 * fatal path: it only loads a flag.
 */
int
kern_log_debug_hidden(void);

/*
 * Logs what drawing the console has cost since the log started, as one
 * diagnostic record of the boot class (the text is given with the boot
 * parameter kmsg.debug= in docs/specs/kernel-boot-parameters.md).
 *
 * step: the point of the boot, written into the record; NULL is written
 * as "-".  The counts are read while this CPU holds the consoles (the
 * record lock of kern_log_write()), or without it when it cannot be taken
 * within its bound.  May be called wherever kern_logf() may (i915 reaches
 * it with a spin lock held and interrupts off).
 */
void
kern_log_console_report(
	const char *step);
#endif

#endif
