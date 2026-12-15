/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The receiving side and the polled sending side of an ARM PrimeCell UART
 * (PL011) behind a GIC.
 *
 * The hardware layer has already set the line up.  The driver takes what
 * the line receives, by interrupt, for whoever started it, with the error
 * each byte carried; sends the console's bytes by polling; and, once
 * registered as the console's line, reads and changes the line's speed,
 * framing and modem lines for the terminal.
 */

#ifndef KERN_DRIVERS_SERIAL_PL011_H
#define KERN_DRIVERS_SERIAL_PL011_H

#include <stdbool.h>
#include <stdint.h>

#include <drivers/kapi/tty.h>

struct drv_fdt;

/* Receives one byte the line delivered; called in interrupt context. */
typedef void (*drv_pl011_receive_t)(uint8_t byte, enum tty_line_error error);

/*
 * One UART the device tree describes.
 *
 * The caller owns it and keeps it for the life of the system once input is
 * started or bytes are sent, because the interrupt handler and the senders
 * read it.  drv_pl011_probe() fills every field but receive and
 * input_started, which drv_pl011_start_input() sets once.  output_lock is
 * nonzero while one processor sends a byte or reaches the line's
 * registers; zero is free.  clock_hz is the clock the divisor divides (0
 * when unknown) and fallback_baud the speed reported while the speed
 * cannot be read; drv_pl011_line_init() sets both.
 */
struct drv_pl011 {
	uint64_t physical;
	uintptr_t base;
	int irq;
	drv_pl011_receive_t receive;
	bool input_started;
	unsigned output_lock;
	uint32_t clock_hz;
	uint32_t fallback_baud;
};

/*
 * Finds the first present PL011 the tree describes and maps its registers.
 *
 * Returns 0, ENOENT when the tree has no such UART, or another errno.
 */
int drv_pl011_probe(const struct drv_fdt *fdt, struct drv_pl011 *port);

/*
 * Starts taking received bytes by interrupt and handing them to receive.
 *
 * Bytes the line held before the start are dropped.  Starting twice is
 * refused with EBUSY.  Returns 0 or an errno.
 */
int drv_pl011_start_input(struct drv_pl011 *port, drv_pl011_receive_t receive);

/*
 * Sends one byte by polling, with interrupts off and the other processors
 * kept out for a bounded time; the byte is dropped if the transmitter never
 * frees.  Never sleeps, so it may be used from an interrupt and on a fatal
 * stop.
 */
void drv_pl011_putc_polled(struct drv_pl011 *port, uint8_t byte);

/*
 * The line operations of a console UART, for tty_console_set_line() with
 * the port as the line.
 */
extern const struct tty_line_ops drv_pl011_line_ops;

/*
 * Gives a port its input clock (0 when unknown) and the speed to report
 * while the speed cannot be read.  Called before the port is registered
 * as the console's line.
 */
void
drv_pl011_line_init(
	struct drv_pl011 *port,
	uint32_t clock_hz,
	uint32_t fallback_baud);

/* Names the error the upper bits of a received data register word report. */
enum tty_line_error
drv_pl011_receive_error(
	uint32_t data);

#endif
