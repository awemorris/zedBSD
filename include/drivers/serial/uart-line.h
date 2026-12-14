/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The arithmetic the UART drivers share for the console's line: naming a
 * speed, the divisors of each UART, and how long a transmitter takes to
 * empty.  It touches no hardware, so the same file is compiled into a
 * host test.
 */

#ifndef KERN_DRIVERS_SERIAL_UART_LINE_H
#define KERN_DRIVERS_SERIAL_UART_LINE_H

#include <stdint.h>

/* How far a divisor's speed may be from the speed asked for, in percent. */
#define DRV_UART_BAUD_TOLERANCE_PERCENT	3U

/* The speed reported when neither the hardware nor the tree gives one. */
#define DRV_UART_BAUD_DEFAULT	115200U

/*
 * Names a speed: returns the speed of <termios.h> within the tolerance of
 * actual, or 0 when none is.
 */
uint32_t
drv_uart_named_baud(
	uint64_t actual);

/*
 * Returns how long, in milliseconds and at least 1, a transmitter holding
 * depth characters takes to send them and two more at baud.
 */
unsigned
drv_uart_drain_milliseconds(
	uint32_t baud,
	unsigned depth);

/*
 * Returns the 16550 divisor latch value for baud from clock_hz, or 0 when
 * no value gives a speed within the tolerance.
 */
uint32_t
drv_uart_16550_divisor(
	uint32_t clock_hz,
	uint32_t baud);

/* Returns the speed a 16550 divisor latch value gives, 0 for divisor 0. */
uint64_t
drv_uart_16550_baud(
	uint32_t clock_hz,
	uint32_t divisor);

/*
 * Returns the PL011 divisor, the integer part shifted left by six with the
 * fraction in the low six bits, for baud from clock_hz, or 0 when no value
 * gives a speed within the tolerance.
 */
uint32_t
drv_uart_pl011_divisor(
	uint32_t clock_hz,
	uint32_t baud);

/* Returns the speed a PL011 divisor gives, 0 for divisor 0. */
uint64_t
drv_uart_pl011_baud(
	uint32_t clock_hz,
	uint32_t divisor);

/*
 * Finds the Cadence UART's baud rate generator value (1 to 65535) and
 * divider (4 to 255) for baud from clock_hz, the pair whose speed is
 * nearest, the smaller divider on a tie.  Returns 0, or ERANGE when no
 * pair gives a speed within the tolerance.
 */
int
drv_uart_cdns_divisors(
	uint32_t clock_hz,
	uint32_t baud,
	uint32_t *generator,
	uint32_t *divider);

/* Returns the speed a Cadence generator value and divider give, 0 for 0. */
uint64_t
drv_uart_cdns_baud(
	uint32_t clock_hz,
	uint32_t generator,
	uint32_t divider);

#endif
