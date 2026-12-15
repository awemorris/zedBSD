/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The common part of the USB serial adapter drivers: the transfers, the
 * worker thread, the queue of received bytes, and the terminal of each
 * port.
 */

#include <drivers/usb/usb-serial.h>
#include <drivers/usb/usb-serial-fifo.h>
#include <drivers/usb/usb.h>

#include <kern/atomic.h>
#include <kern/clock.h>
#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/kmem.h>
#include <kern/lock.h>
#include <kern/sched.h>
#include <kern/thread.h>
#include <kern/tty.h>
#include <uapi/errno.h>

/*
 * Makes an interface's UART a terminal.
 *
 * Not implemented yet.
 */
int
drv_usb_serial_attach(
	struct drv_usb_interface *interface,
	const struct drv_usb_serial_config *config,
	struct drv_usb_serial_port **result)
{
	(void)interface;
	(void)config;
	(void)result;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Takes the terminal away, stops the port and frees it.
 *
 * Not implemented yet.
 */
int
drv_usb_serial_detach(
	struct drv_usb_serial_port *port)
{
	(void)port;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Reports the chip driver's state given at the attach.
 *
 * Not implemented yet.
 */
void *
drv_usb_serial_chip_data(
	const struct drv_usb_serial_port *port)
{
	(void)port;

	/* Not implemented yet. */
	return NULL;
}

/*
 * Reports the USB device of a port.
 *
 * Not implemented yet.
 */
struct drv_usb_device *
drv_usb_serial_device(
	const struct drv_usb_serial_port *port)
{
	(void)port;

	/* Not implemented yet. */
	return NULL;
}

/*
 * Reports the number of the interface a port was attached to.
 *
 * Not implemented yet.
 */
unsigned
drv_usb_serial_interface_number(
	const struct drv_usb_serial_port *port)
{
	(void)port;

	/* Not implemented yet. */
	return 0;
}

/*
 * Queues received bytes for the terminal.
 *
 * Not implemented yet.
 */
void
drv_usb_serial_input(
	struct drv_usb_serial_port *port,
	const uint8_t *bytes,
	size_t count,
	enum tty_line_error error)
{
	(void)port;
	(void)bytes;
	(void)count;
	(void)error;

	/* Not implemented yet. */
}

/*
 * Reports the modem lines the chip reads.
 *
 * Not implemented yet.
 */
void
drv_usb_serial_status(
	struct drv_usb_serial_port *port,
	unsigned lines)
{
	(void)port;
	(void)lines;

	/* Not implemented yet. */
}

/*
 * Sleeps at least the given time.
 *
 * Not implemented yet.
 */
void
drv_usb_serial_sleep(
	unsigned milliseconds)
{
	(void)milliseconds;

	/* Not implemented yet. */
}

/*
 * Does one round of the worker's work.
 *
 * Not implemented yet.
 */
int
drv_usb_serial_service(
	struct drv_usb_serial_port *port)
{
	(void)port;

	/* Not implemented yet. */
	return 0;
}
