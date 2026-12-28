/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A teletype console: /dev/console's output goes to the board's UART driver
 * (or, before the board gives one, to the hardware layer's console), and
 * what a serial line receives is typed into it.
 */

#ifndef KERN_DRIVERS_GENERIC_SERIAL_CONSOLE_H
#define KERN_DRIVERS_GENERIC_SERIAL_CONSOLE_H

#include <stdint.h>

#include <drivers/kapi/tty.h>

struct kern_text_ops;

/* Publishes the console output; call once, before /dev/console opens. */
void drv_serial_console_init(void);

/*
 * Sends the console's characters with write from now on, and takes the
 * kernel's characters over from the hardware layer by publishing
 * kernel_putc, unless another console already has.
 *
 * write sends one character to the serial line exactly as it is (the
 * console adds the carriage return a newline of the kernel's own needs); it
 * must never sleep and must take only IRQ-safe locks.  A board calls this
 * once, after its UART driver has mapped the port.
 */
void drv_serial_console_set_output(void (*write)(int character));

/*
 * Reports the console's text operations without publishing them.
 *
 * A board that adds operations of its own (showing the console over a
 * display a fatal stop must take back) copies the table into one of its
 * own, sets what it adds and publishes that instead of calling
 * drv_serial_console_init().  The table does not change.
 */
const struct kern_text_ops *drv_serial_console_ops(void);

/*
 * Types one byte the serial line received into the console, with the error
 * the line reported for it (TTY_LINE_ERROR_NONE for none).
 *
 * A UART driver calls it, in interrupt context, for each byte it takes.
 * The byte is not translated: what a carriage return or a delete means is
 * the terminal's setting.
 */
void drv_serial_console_receive(uint8_t byte, enum tty_line_error error);

#endif
