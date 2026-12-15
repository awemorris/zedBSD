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

/* The bit where the error starts in an entry; the byte is below it. */
#define FIFO_ERROR_SHIFT	8U

/*
 * Makes a FIFO empty.
 *
 * The entries are left as they are: only those from tail on, used of them,
 * are read.
 */
void
drv_usb_serial_fifo_init(
	struct drv_usb_serial_fifo *fifo)
{
	/* Empties the queue. */
	fifo->head = 0;
	fifo->tail = 0;
	fifo->used = 0;
}

/*
 * Reports how many entries a FIFO holds.
 */
unsigned
drv_usb_serial_fifo_used(
	const struct drv_usb_serial_fifo *fifo)
{
	return fifo->used;
}

/*
 * Reports how many more entries a FIFO holds.
 */
unsigned
drv_usb_serial_fifo_room(
	const struct drv_usb_serial_fifo *fifo)
{
	return DRV_USB_SERIAL_FIFO_ENTRIES - fifo->used;
}

/*
 * Appends received bytes with one error.
 *
 * Only the first bytes that fit are taken; the caller counts the rest as
 * dropped.
 */
unsigned
drv_usb_serial_fifo_put(
	struct drv_usb_serial_fifo *fifo,
	const uint8_t *bytes,
	unsigned count,
	enum tty_line_error error)
{
	unsigned room;
	unsigned taken;
	unsigned index;
	unsigned stored_error;

	/* Takes as many bytes as there is room for. */
	room = DRV_USB_SERIAL_FIFO_ENTRIES - fifo->used;
	taken = count;
	if (taken > room)
		taken = room;

	/* Stores an error the terminal does not know as no error. */
	stored_error = (unsigned)error;
	if (stored_error > (unsigned)TTY_LINE_ERROR_OVERRUN)
		stored_error = (unsigned)TTY_LINE_ERROR_NONE;

	/* Writes each byte with its error at the head, wrapping at the end. */
	for (index = 0; index < taken; index++) {
		fifo->entry[fifo->head] = (uint16_t)((stored_error << FIFO_ERROR_SHIFT) | bytes[index]);
		fifo->head++;
		if (fifo->head == DRV_USB_SERIAL_FIFO_ENTRIES)
			fifo->head = 0;
	}
	fifo->used += taken;

	/* Reports how many were taken. */
	return taken;
}

/*
 * Copies the oldest run of entries that share one error.
 *
 * The run ends where the error changes, so a byte with an error is never
 * delivered together with a byte without one.
 */
unsigned
drv_usb_serial_fifo_peek(
	const struct drv_usb_serial_fifo *fifo,
	uint8_t *bytes,
	unsigned capacity,
	enum tty_line_error *error)
{
	unsigned length;
	unsigned limit;
	unsigned position;
	unsigned run_error;
	unsigned entry_error;
	uint16_t entry;

	/* Reports no error until a run is found. */
	*error = TTY_LINE_ERROR_NONE;

	/* An empty FIFO or no room to copy to has no run. */
	limit = fifo->used;
	if (limit > capacity)
		limit = capacity;
	if (limit == 0)
		return 0;

	/* The run takes the error of the oldest entry. */
	position = fifo->tail;
	run_error = (unsigned)(fifo->entry[position] >> FIFO_ERROR_SHIFT);

	/* Copies entries from the oldest while their error is the run's. */
	length = 0;
	while (length < limit) {
		entry = fifo->entry[position];
		entry_error = (unsigned)(entry >> FIFO_ERROR_SHIFT);
		if (entry_error != run_error)
			break;

		bytes[length] = (uint8_t)(entry & 0xffU);
		length++;
		position++;
		if (position == DRV_USB_SERIAL_FIFO_ENTRIES)
			position = 0;
	}

	/* Reports the run's error and length. */
	*error = (enum tty_line_error)run_error;
	return length;
}

/*
 * Removes the oldest entries.
 *
 * Asking for more than the FIFO holds empties it.
 */
void
drv_usb_serial_fifo_drop(
	struct drv_usb_serial_fifo *fifo,
	unsigned count)
{
	unsigned removed;
	unsigned room_to_end;

	/* Removes at most what is held. */
	removed = count;
	if (removed > fifo->used)
		removed = fifo->used;

	/* Moves the tail forward, wrapping at the end, without overflow. */
	room_to_end = DRV_USB_SERIAL_FIFO_ENTRIES - fifo->tail;
	if (removed >= room_to_end)
		fifo->tail = removed - room_to_end;
	else
		fifo->tail += removed;
	fifo->used -= removed;
}

/*
 * Discards every entry of a FIFO.
 */
void
drv_usb_serial_fifo_clear(
	struct drv_usb_serial_fifo *fifo)
{
	/* Empties the queue. */
	fifo->head = 0;
	fifo->tail = 0;
	fifo->used = 0;
}

/*
 * Tells whether one more IN transfer may be put on the bus.
 *
 * It may when the room holds the bytes of every transfer already on the
 * bus and of the new one, since a transfer that completes cannot be
 * refused.
 */
int
drv_usb_serial_fifo_may_arm(
	const struct drv_usb_serial_fifo *fifo,
	unsigned armed,
	unsigned transfer_size)
{
	unsigned room;
	unsigned transfers_that_fit;

	/* A transfer of no bytes always fits. */
	if (transfer_size == 0)
		return 1;

	/* More transfers than there are bytes of room cannot fit, whatever their size. */
	room = DRV_USB_SERIAL_FIFO_ENTRIES - fifo->used;
	if (armed >= room)
		return 0;

	/* Counts the transfers the room holds, and asks for one more than are armed. */
	transfers_that_fit = room / transfer_size;
	if (transfers_that_fit < armed + 1U)
		return 0;

	/* The new transfer fits beside the armed ones. */
	return 1;
}
