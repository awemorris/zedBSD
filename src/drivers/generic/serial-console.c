/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A teletype console for a board whose console is a serial line.
 *
 * Terminal output goes to the board's UART driver exactly as the terminal's
 * output processing left it (line_write), and a character of the kernel's
 * own gets a carriage return before a newline on the way.
 *
 * Each character the console writes goes to the board's UART driver once
 * the board has given its send function to
 * drv_serial_console_set_output(), and that function is also the kernel's
 * own character path from then on.  Until then, and on a board that gives
 * none, it goes to kern_console_early_putc(), which the platform sends to
 * the firmware's console (the same serial line) and, on a board that has
 * one, to a framebuffer it draws text on.  A positioned write has no
 * teletype meaning and is dropped; the grid only answers the size and
 * cursor queries programs make.
 *
 * Input arrives from a UART driver, one byte at a time in interrupt
 * context, with the error the line reported for it, and is fed to the
 * console's line discipline as it came: the terminal's own settings, not
 * this file, decide what a carriage return or a delete means.
 */

#include <stddef.h>
#include <stdint.h>

#include <drivers/generic/serial-console.h>

#include <drivers/kapi/platform.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/text-display.h>
#include <drivers/kapi/tty.h>

/* The grid a serial terminal is assumed to have. */
#define SERIAL_CONSOLE_COLUMNS	80U
#define SERIAL_CONSOLE_ROWS	24U

/* Marks a parameter the text operations' signatures carry but a teletype does not need. */
#define UNUSED_PARAMETER(parameter)	((void)(parameter))

/*
 * The board's send function for one character, or NULL while the console
 * still writes through the hardware layer.
 *
 * It is set once by drv_serial_console_set_output() with a release store
 * and read by every character the console writes with an acquire load;
 * it is never cleared.
 */
static void (*serial_output)(int character);

static void console_get_size(unsigned *columns, unsigned *rows);
static void console_putc(int character);
static void console_putc_fatal(int character);
static void console_write(unsigned row, unsigned column, uint8_t attribute, const char *utf8);
static void console_clear(void);
static int console_set_cursor(unsigned row, unsigned column);
static void console_get_cursor(unsigned *row, unsigned *column, int *visible);
static void console_show_cursor(int visible);
static int console_line_write(const char *bytes, size_t length);
static void console_nothing(void);

/*
 * The console's text operations, registered once at start-up and never
 * changed.  Everything but a character goes nowhere, because the console is
 * a teletype; suspending and resuming have nothing to stop.
 */
static const struct kern_text_ops serial_console_ops = {
	.get_size = console_get_size,
	.putc = console_putc,
	.write = console_write,
	.clear = console_clear,
	.set_cursor = console_set_cursor,
	.get_cursor = console_get_cursor,
	.show_cursor = console_show_cursor,
	.update_cursor = console_nothing,
	.suspend = console_nothing,
	.resume = console_nothing,
	.putc_fatal = console_putc_fatal,
	.line_write = console_line_write
};

/*
 * Publishes the console output.
 */
void
drv_serial_console_init(
	void)
{
	/* Makes the teletype the console's text output. */
	kern_text_register(&serial_console_ops);
}

/*
 * Sends the console's characters with write from now on, and takes the
 * kernel's characters over from the hardware layer.
 */
void
drv_serial_console_set_output(
	void (*write)(int character))
{
	void (*current_output)(int character);
	void (*published)(int character);

	/* Refuses a missing send function. */
	if (write == NULL)
		return;

	/* Keeps the first send function: a second call changes nothing. */
	current_output = __atomic_load_n(&serial_output, __ATOMIC_ACQUIRE);
	if (current_output != NULL)
		return;

	/* The console's characters go to the board's UART driver from now on. */
	__atomic_store_n(&serial_output, write, __ATOMIC_RELEASE);

	/*
	 * Takes the kernel's characters over from the hardware layer, unless
	 * another console has them: they reach the same send function through
	 * the console's text operations.
	 */
	published = kern_log_console_current();
	if (published == NULL)
		kern_log_console_publish(kern_text_kernel_putc, kern_text_kernel_putc_try);
}

/*
 * Reports the console's text operations without publishing them.
 */
const struct kern_text_ops *
drv_serial_console_ops(
	void)
{
	/* The same table drv_serial_console_init() publishes. */
	return &serial_console_ops;
}

/*
 * Types one received byte into the console, with the error the line
 * reported for it.
 *
 * Nothing is translated: whether a carriage return becomes a newline and
 * which byte erases are the terminal's settings.
 */
void
drv_serial_console_receive(
	uint8_t byte,
	enum tty_line_error error)
{
	/* Hands the byte to the console's line discipline. */
	tty_console_input_byte_status(byte, error);
}

/* Reports the assumed terminal grid. */
static void
console_get_size(
	unsigned *columns,
	unsigned *rows)
{
	/* Reports the width when the caller asked for it. */
	if (columns != NULL)
		*columns = SERIAL_CONSOLE_COLUMNS;

	/* Reports the height when the caller asked for it. */
	if (rows != NULL)
		*rows = SERIAL_CONSOLE_ROWS;
}

/*
 * Sends one character of the kernel's own to the board's UART driver, with
 * a carriage return before a newline, or to the hardware layer's console
 * (which adds its own) before it has one.
 */
static void
console_putc(
	int character)
{
	void (*output)(int character);

	/* Finds the board's send function, when it has given one. */
	output = __atomic_load_n(&serial_output, __ATOMIC_ACQUIRE);

	/*
	 * Writes the character through the board's UART driver.  The
	 * hardware layer's console must not be used then: once the kernel's
	 * character path is published it hands every character back to it,
	 * and this function would call itself for ever.
	 */
	if (output != NULL) {
		/* A terminal needs the carriage return to start the next line at its left. */
		if (character == '\n')
			output('\r');

		/* The character itself. */
		output(character);
		return;
	}

	/* Writes the character through the hardware layer's console. */
	kern_console_early_putc(character);
}

/*
 * Sends one character of a panic report to the board's UART driver, or to
 * the hardware layer's console before it has one.
 *
 * The board's send function is the UART driver's polled one: it holds the
 * line's lock for a bounded time only, writes without it when it cannot
 * take it, and waits a bounded time for the transmitter, so it can run with
 * interrupts disabled while another processor is stopped holding the lock.
 * No other lock is taken here, and nothing sleeps or is allocated.
 */
static void
console_putc_fatal(
	int character)
{
	/* The same polled path as every other character. */
	console_putc(character);
}

/*
 * Sends terminal output to the board's UART driver as it is, and reports 1:
 * the line is the whole console.  Before the board gives its send function
 * it reports 0, so that the characters take the ordinary path.
 */
static int
console_line_write(
	const char *bytes,
	size_t length)
{
	void (*output)(int character);
	size_t index;

	/* Finds the board's send function, when it has given one. */
	output = __atomic_load_n(&serial_output, __ATOMIC_ACQUIRE);
	if (output == NULL)
		return 0;

	/* Sends each byte, a NUL and a lone newline included. */
	for (index = 0; index < length; index++)
		output((unsigned char)bytes[index]);

	/* Succeeded: nothing is left to draw. */
	return 1;
}

/* Drops a positioned write, which a teletype cannot place. */
static void
console_write(
	unsigned row,
	unsigned column,
	uint8_t attribute,
	const char *utf8)
{
	UNUSED_PARAMETER(row);
	UNUSED_PARAMETER(column);
	UNUSED_PARAMETER(attribute);
	UNUSED_PARAMETER(utf8);
}

/* Leaves the terminal as it is: the teletype has nothing to blank. */
static void
console_clear(
	void)
{
}

/* Accepts a position inside the grid without moving anything. */
static int
console_set_cursor(
	unsigned row,
	unsigned column)
{
	/* Refuses a row below the grid. */
	if (row >= SERIAL_CONSOLE_ROWS)
		return 0;

	/* Refuses a column right of the grid. */
	if (column >= SERIAL_CONSOLE_COLUMNS)
		return 0;

	/* Succeeded: the position is inside the grid. */
	return 1;
}

/* Reports the home position and a shown cursor. */
static void
console_get_cursor(
	unsigned *row,
	unsigned *column,
	int *visible)
{
	/* Reports the home row when the caller asked for it. */
	if (row != NULL)
		*row = 0;

	/* Reports the home column when the caller asked for it. */
	if (column != NULL)
		*column = 0;

	/* Reports a shown cursor when the caller asked for it. */
	if (visible != NULL)
		*visible = 1;
}

/* Ignores the request: the terminal draws its own cursor. */
static void
console_show_cursor(
	int visible)
{
	UNUSED_PARAMETER(visible);
}

/* Does nothing for an operation a teletype does not have. */
static void
console_nothing(
	void)
{
}
