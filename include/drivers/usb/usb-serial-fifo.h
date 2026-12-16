/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The queue of received bytes of a USB serial port, between the chip
 * driver that parses the bulk IN transfers and the terminal that reads
 * them, and the decision of whether one more IN transfer may be put on
 * the bus.
 *
 * It touches no device and no kernel state, so the same file is compiled
 * into a host test.  The caller holds the lock that guards the FIFO.
 *
 * Conventions: the C of the kernel (ANSI C with the reserved extensions);
 * no function reports an error, every input decides an answer; no
 * arithmetic overflows, whatever the arguments.
 */

#ifndef KERN_DRIVERS_USB_SERIAL_FIFO_H
#define KERN_DRIVERS_USB_SERIAL_FIFO_H

#include <stdint.h>

#include <drivers/kapi/tty.h>

/*
 * The entries a FIFO holds.  4096 entries hold 8 IN transfers of 512
 * bytes, so two transfers on the bus always fit while the terminal reads.
 */
#define DRV_USB_SERIAL_FIFO_ENTRIES	4096U

/*
 * The received bytes of one port, each with the error the chip reported
 * for it, waiting for the terminal.
 *
 * One lives in each port, guarded by the port's lock.  An entry is the
 * byte in bits 0-7 and the enum tty_line_error in bits 8-10.  All zero is
 * not a valid FIFO: drv_usb_serial_fifo_init() makes it empty.
 */
struct drv_usb_serial_fifo {
	/* The entries; those from tail on, used of them, wrapping at the end. */
	uint16_t entry[DRV_USB_SERIAL_FIFO_ENTRIES];

	/* Where the next entry goes, 0 to DRV_USB_SERIAL_FIFO_ENTRIES - 1. */
	unsigned head;

	/* Where the oldest entry is, 0 to DRV_USB_SERIAL_FIFO_ENTRIES - 1. */
	unsigned tail;

	/* The entries held, 0 to DRV_USB_SERIAL_FIFO_ENTRIES. */
	unsigned used;
};

/*
 * Makes a FIFO empty.
 *
 * Input: fifo, not NULL; its contents may be anything.
 * Output: *fifo empty (head, tail and used 0).
 * Precondition: none.
 * Errors: none.
 * Untrusted input: none.
 */
void
drv_usb_serial_fifo_init(
	struct drv_usb_serial_fifo *fifo);

/*
 * Reports how many entries a FIFO holds.
 *
 * Input: fifo, an initialized FIFO; not NULL.
 * Output: used, 0 to DRV_USB_SERIAL_FIFO_ENTRIES.
 * Precondition: fifo was made by drv_usb_serial_fifo_init() and changed
 * only by these functions.
 * Errors: none.
 * Untrusted input: none.
 */
unsigned
drv_usb_serial_fifo_used(
	const struct drv_usb_serial_fifo *fifo);

/*
 * Reports how many more entries a FIFO holds.
 *
 * Input: fifo, an initialized FIFO; not NULL.
 * Output: DRV_USB_SERIAL_FIFO_ENTRIES - used.
 * Precondition: as for drv_usb_serial_fifo_used().
 * Errors: none.
 * Untrusted input: none.
 */
unsigned
drv_usb_serial_fifo_room(
	const struct drv_usb_serial_fifo *fifo);

/*
 * Appends received bytes, each with the one error, as many as there is
 * room for.
 *
 * Input: fifo, an initialized FIFO; bytes, count bytes (NULL only when
 * count is 0); count, any number; error, what the chip reported for
 * every one of them.  An error outside enum tty_line_error is stored as
 * TTY_LINE_ERROR_NONE.
 * Output: the number appended, min(count, room); those are the first
 * bytes of bytes.  The rest are not taken (the caller counts them as
 * dropped).
 * Precondition: as for drv_usb_serial_fifo_used().
 * Errors: none; a full FIFO takes 0.
 * Untrusted input: the bytes and the error come from the device; any
 * value is valid.  Nothing outside bytes[0 .. count - 1] and the FIFO is
 * touched.
 */
unsigned
drv_usb_serial_fifo_put(
	struct drv_usb_serial_fifo *fifo,
	const uint8_t *bytes,
	unsigned count,
	enum tty_line_error error);

/*
 * Copies the run of oldest entries that share one error, without removing
 * them.
 *
 * The run starts at the oldest entry and ends before the first entry with
 * another error, after capacity entries, or at the newest entry,
 * whichever comes first.
 *
 * Input: fifo, an initialized FIFO; bytes, room for capacity bytes (NULL
 * only when capacity is 0); capacity, any number; error, where the run's
 * error goes; not NULL.
 * Output: the run's length; its bytes in bytes, oldest first, and its
 * error in *error.  0 when the FIFO is empty or capacity is 0; *error is
 * then TTY_LINE_ERROR_NONE.  The FIFO is not changed.
 * Precondition: as for drv_usb_serial_fifo_used().
 * Errors: none.
 * Untrusted input: none; the entries were checked when they were put.
 */
unsigned
drv_usb_serial_fifo_peek(
	const struct drv_usb_serial_fifo *fifo,
	uint8_t *bytes,
	unsigned capacity,
	enum tty_line_error *error);

/*
 * Removes the oldest entries.
 *
 * Input: fifo, an initialized FIFO; count, any number.
 * Output: the oldest min(count, used) entries are gone.
 * Precondition: as for drv_usb_serial_fifo_used().
 * Errors: none.
 * Untrusted input: none.
 */
void
drv_usb_serial_fifo_drop(
	struct drv_usb_serial_fifo *fifo,
	unsigned count);

/*
 * Discards every entry of a FIFO.
 *
 * Input: fifo, an initialized FIFO; not NULL.
 * Output: *fifo empty.
 * Precondition: as for drv_usb_serial_fifo_used().
 * Errors: none.
 * Untrusted input: none.
 */
void
drv_usb_serial_fifo_clear(
	struct drv_usb_serial_fifo *fifo);

/*
 * Tells whether one more IN transfer may be put on the bus.
 *
 * It may when the room holds every byte of the transfers already on the
 * bus and of the new one: (armed + 1) * transfer_size bytes or more,
 * computed without overflow (a product above the FIFO's size never fits).
 *
 * Input: fifo, an initialized FIFO; armed, the IN transfers on the bus
 * now; transfer_size, the bytes of one IN transfer.
 * Output: 1 when it may, 0 when it may not.  A transfer_size of 0 may
 * always be put.
 * Precondition: as for drv_usb_serial_fifo_used().
 * Errors: none.
 * Untrusted input: none; any armed and transfer_size are valid.
 */
int
drv_usb_serial_fifo_may_arm(
	const struct drv_usb_serial_fifo *fifo,
	unsigned armed,
	unsigned transfer_size);

#endif
