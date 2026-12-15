/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A memory-mapped 16550-compatible UART.
 *
 * The firmware has already set the line up (its speed and framing).  The
 * driver takes what the line receives, by interrupt, for whoever started
 * it, with the error each byte carried; sends bytes by polling for a
 * kernel that writes the console itself; and, once registered as the
 * console's line, reads and changes the line's speed, framing and modem
 * lines for the terminal.
 */

#ifndef KERN_DRIVERS_SERIAL_NS16550_H
#define KERN_DRIVERS_SERIAL_NS16550_H

#include <stdbool.h>
#include <stdint.h>

#include <drivers/kapi/tty.h>

struct drv_fdt;

/* Receives one byte the line delivered; called in interrupt context. */
typedef void (*drv_ns16550_receive_t)(uint8_t byte, enum tty_line_error error);

/*
 * One UART the device tree describes.
 *
 * The caller owns it and keeps it for the life of the system once input is
 * started or bytes are sent, because the interrupt handler and the senders
 * read it.  drv_ns16550_probe() and drv_ns16550_probe_console() fill every
 * field but receive and input_started, which drv_ns16550_start_input()
 * sets once; irq is 0 for a console UART the tree gives no interrupt.
 * output_lock is nonzero while one processor sends a byte or reaches the
 * line's registers.  node is the UART's device tree node, clock_hz the
 * clock its divisor divides (0 when unknown), fallback_baud the speed
 * reported while the speed cannot be read, and baud the speed the line
 * last had when it was read or set (0 before).
 */
struct drv_ns16550 {
	uint64_t physical;
	uintptr_t base;
	unsigned reg_shift;
	unsigned io_width;
	int irq;
	bool busy_detect;
	drv_ns16550_receive_t receive;
	bool input_started;
	unsigned output_lock;
	uint32_t node;
	uint32_t clock_hz;
	uint32_t fallback_baud;
	uint32_t baud;
};

/*
 * Finds the first present UART the tree describes and maps its registers.
 *
 * Returns 0, ENOENT when the tree has no such UART, or another errno.
 */
int drv_ns16550_probe(const struct drv_fdt *fdt, struct drv_ns16550 *port);

/*
 * Finds the UART the tree's /chosen/stdout-path names (a path, or an alias
 * of /aliases, with any options after a colon) and maps its registers.
 *
 * Returns 0, ENOENT when the tree names no console or names one that is
 * not present or not a UART the driver knows, or another errno.
 */
int drv_ns16550_probe_console(const struct drv_fdt *fdt, struct drv_ns16550 *port);

/*
 * Starts taking received bytes by interrupt and handing them to receive.
 *
 * Bytes the line held before the start are dropped.  Starting twice is
 * refused with EBUSY.  Returns 0 or an errno.
 */
int drv_ns16550_start_input(struct drv_ns16550 *port, drv_ns16550_receive_t receive);

/*
 * Sends one byte, waiting a bounded time for the transmitter.
 *
 * Never sleeps; callable with interrupts disabled, from an interrupt and
 * on a fatal stop.  A byte the transmitter does not take in time is
 * dropped.
 */
void drv_ns16550_putc_polled(struct drv_ns16550 *port, uint8_t byte);

/*
 * The line operations of a console UART, for tty_console_set_line() with
 * the port as the line.
 */
extern const struct tty_line_ops drv_ns16550_line_ops;

/*
 * Gives a port its input clock (0 when unknown) and the speed to report
 * while the speed cannot be read.  Called before the port is registered
 * as the console's line.
 */
void
drv_ns16550_line_init(
	struct drv_ns16550 *port,
	uint32_t clock_hz,
	uint32_t fallback_baud);

#endif
