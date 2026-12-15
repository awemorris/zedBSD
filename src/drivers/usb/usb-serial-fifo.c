/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The queue of received bytes of a USB serial port, and the decision of
 * whether one more IN transfer may be put on the bus.
 */

#include <drivers/usb/usb-serial-fifo.h>

/*
 * Makes a FIFO empty.
 *
 * Not implemented yet.
 */
void
drv_usb_serial_fifo_init(
	struct drv_usb_serial_fifo *fifo)
{
	(void)fifo;

	/* Not implemented yet. */
}

/*
 * Reports how many entries a FIFO holds.
 *
 * Not implemented yet.
 */
unsigned
drv_usb_serial_fifo_used(
	const struct drv_usb_serial_fifo *fifo)
{
	(void)fifo;

	/* Not implemented yet. */
	return 0;
}

/*
 * Reports how many more entries a FIFO holds.
 *
 * Not implemented yet.
 */
unsigned
drv_usb_serial_fifo_room(
	const struct drv_usb_serial_fifo *fifo)
{
	(void)fifo;

	/* Not implemented yet. */
	return 0;
}

/*
 * Appends received bytes with one error.
 *
 * Not implemented yet.
 */
unsigned
drv_usb_serial_fifo_put(
	struct drv_usb_serial_fifo *fifo,
	const uint8_t *bytes,
	unsigned count,
	enum tty_line_error error)
{
	(void)fifo;
	(void)bytes;
	(void)count;
	(void)error;

	/* Not implemented yet. */
	return 0;
}

/*
 * Copies the oldest run of entries that share one error.
 *
 * Not implemented yet.
 */
unsigned
drv_usb_serial_fifo_peek(
	const struct drv_usb_serial_fifo *fifo,
	uint8_t *bytes,
	unsigned capacity,
	enum tty_line_error *error)
{
	(void)fifo;
	(void)bytes;
	(void)capacity;
	(void)error;

	/* Not implemented yet. */
	return 0;
}

/*
 * Removes the oldest entries.
 *
 * Not implemented yet.
 */
void
drv_usb_serial_fifo_drop(
	struct drv_usb_serial_fifo *fifo,
	unsigned count)
{
	(void)fifo;
	(void)count;

	/* Not implemented yet. */
}

/*
 * Discards every entry of a FIFO.
 *
 * Not implemented yet.
 */
void
drv_usb_serial_fifo_clear(
	struct drv_usb_serial_fifo *fifo)
{
	(void)fifo;

	/* Not implemented yet. */
}

/*
 * Tells whether one more IN transfer may be put on the bus.
 *
 * Not implemented yet.
 */
int
drv_usb_serial_fifo_may_arm(
	const struct drv_usb_serial_fifo *fifo,
	unsigned armed,
	unsigned transfer_size)
{
	(void)fifo;
	(void)armed;
	(void)transfer_size;

	/* Not implemented yet. */
	return 0;
}
