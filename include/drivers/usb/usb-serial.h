/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The common part of the USB serial adapter drivers.
 *
 * A chip driver (PL2303, FTDI) binds to an interface, works out the chip
 * and its endpoints, and hands the interface's UART to this part.  This
 * part owns the port from then on: the transfers (bulk IN, bulk OUT,
 * interrupt IN), one worker thread, the queue of received bytes, and the
 * terminal /dev/ttyU<N> it registers with the terminal layer.  The chip
 * driver keeps what only the chip knows: the control transfers that set
 * the line, the modem lines and the break, and the parsing of what the
 * chip sends.
 *
 * Receiving is flow controlled: an IN transfer is put on the bus only
 * while the queue of received bytes has room for it, so a slow reader
 * holds the chip back instead of losing bytes.
 *
 * Conventions of the USB serial headers: a function that can fail returns
 * 0 or an error number of <uapi/errno.h>: EINVAL for an argument out of
 * its range, ENOTSUP for what the chip cannot do, ENOMEM when memory runs
 * out, EBUSY for a resource that is still in use, EIO when the device
 * does not answer, ENODEV for a device that is not one the driver
 * serves.  On an error nothing the caller passed is written unless the
 * function says so.  No arithmetic overflows: products are taken in a
 * type wide enough, and a value from the device is checked before it is
 * used as a size or an index.  The C is that of the kernel (ANSI C with
 * the reserved extensions).
 */

#ifndef KERN_DRIVERS_USB_SERIAL_H
#define KERN_DRIVERS_USB_SERIAL_H

#include <stddef.h>
#include <stdint.h>

#include <drivers/usb/usb.h>
#include <drivers/kapi/tty.h>

/*
 * One UART of a USB serial adapter.
 *
 * usb-serial allocates it in drv_usb_serial_attach() and frees it in a
 * successful drv_usb_serial_detach(); the chip driver only holds the
 * pointer in between.
 */
struct drv_usb_serial_port;

/* The bytes of one bulk IN transfer, at most. */
#define DRV_USB_SERIAL_IN_MAX		512U

/* The bulk IN transfers kept on the bus at once, when the host controller can queue them. */
#define DRV_USB_SERIAL_IN_QUEUE		2U

/* The bytes of one bulk OUT transfer, at most. */
#define DRV_USB_SERIAL_OUT_MAX		1024U

/* The bytes of one interrupt IN transfer, at most. */
#define DRV_USB_SERIAL_INTERRUPT_MAX	16U

/* A control transfer's time limit, in milliseconds. */
#define DRV_USB_SERIAL_CONTROL_MS	1000U

/* The longest drain, in milliseconds: the wait for the OUT transfer and the chip's own. */
#define DRV_USB_SERIAL_DRAIN_MS		2000U

/* The failed transfers of one pipe in a row before the pipe is given up. */
#define DRV_USB_SERIAL_ERRORS_MAX	8U

/*
 * What a chip driver does for usb-serial.
 *
 * The chip driver owns the table; usb-serial keeps the pointer from
 * drv_usb_serial_attach() to drv_usb_serial_detach().  open, close,
 * set_line, set_modem, set_break and drain are called from process
 * context with the terminal's per-port mutex held, one at a time, and may
 * sleep and use control transfers.  input and interrupt are called by
 * the port's worker thread with no lock held; they parse and hand on
 * (drv_usb_serial_input(), drv_usb_serial_status()) and never do a
 * control transfer or sleep.  A sleeping operation and a parsing one may
 * run at the same time: state that both touch is the chip driver's to
 * guard.
 */
struct drv_usb_serial_chip {
	/*
	 * Readies the chip on the first open and applies every item of
	 * settings, reporting in actual what the chip took; as tty_port_ops'
	 * open.  Returns 0, or EIO when the chip does not answer.  Not NULL.
	 */
	int (*open)(struct drv_usb_serial_port *port, const struct tty_line_settings *settings, struct tty_line_settings *actual);

	/*
	 * Quiets the chip after the last close.  Not called for a device that
	 * is gone.  Not NULL.
	 */
	void (*close)(struct drv_usb_serial_port *port);

	/*
	 * Changes the items named in items to their values in wanted and
	 * reports every item in actual; as tty_port_ops' set.  Returns the
	 * items it changed.  Not NULL.
	 */
	unsigned (*set_line)(struct drv_usb_serial_port *port, const struct tty_line_settings *wanted, unsigned items, struct tty_line_settings *actual);

	/*
	 * Drives DTR and RTS to lines (TTY_MODEM_OUTPUTS bits; the others are
	 * ignored).  Returns 0, or EIO.  Not NULL.
	 */
	int (*set_modem)(struct drv_usb_serial_port *port, unsigned lines);

	/*
	 * Starts a break when on is nonzero and ends it otherwise.  Returns
	 * 0, ENOTSUP or EIO.  NULL: the chip cannot.
	 */
	int (*set_break)(struct drv_usb_serial_port *port, int on);

	/*
	 * Waits, at most milliseconds, until the chip's transmitter has sent
	 * what it holds.  Called once usb-serial's own transfers are done.
	 * Returns 0, or ETIMEDOUT.  NULL: nothing to wait for.
	 */
	int (*drain)(struct drv_usb_serial_port *port, unsigned milliseconds);

	/*
	 * Parses one completed bulk IN transfer of length bytes (0 or more,
	 * at most the config's in_size).  data is the device's and is read
	 * only within length.  Not NULL.
	 */
	void (*input)(struct drv_usb_serial_port *port, const uint8_t *data, size_t length);

	/*
	 * Parses one completed interrupt IN transfer of length bytes (at most
	 * DRV_USB_SERIAL_INTERRUPT_MAX).  NULL without an interrupt endpoint.
	 */
	void (*interrupt)(struct drv_usb_serial_port *port, const uint8_t *data, size_t length);
};

/*
 * What a chip driver gives drv_usb_serial_attach().
 *
 * The structure is copied; the endpoints and the chip's table must stay
 * until the detach.
 */
struct drv_usb_serial_config {
	/* The chip's operations; not NULL. */
	const struct drv_usb_serial_chip *chip;

	/* The chip driver's own state; the chip driver frees it after a successful detach. */
	void *chip_data;

	/* The bulk IN endpoint of the interface being attached; not NULL. */
	struct drv_usb_endpoint *bulk_in;

	/* The bulk OUT endpoint of the interface being attached; not NULL. */
	struct drv_usb_endpoint *bulk_out;

	/*
	 * The interrupt IN endpoint; NULL for none.  It may be of another
	 * interface of the device that the chip driver claimed.
	 */
	struct drv_usb_endpoint *interrupt_in;

	/*
	 * The bytes of one IN transfer: a nonzero multiple of bulk_in's
	 * packet size, at most DRV_USB_SERIAL_IN_MAX.
	 */
	size_t in_size;

	/* The port as tty_port_register() is to describe it. */
	struct tty_port_description description;
};

/*
 * Makes an interface's UART a terminal.
 *
 * It allocates the port, its transfers and its worker thread, and
 * registers /dev/ttyU<N>.  No transfer is submitted before the first
 * open.
 *
 * Input: interface, the interface the chip driver is attaching; config,
 * copied; result, where the port goes.  None may be NULL.
 * Output: 0 and *result on success.  On an error nothing is left (no
 * memory, no thread, no node) and *result is not written.
 * Precondition: process context, from the chip driver's attach, no
 * spinlock held.
 * Errors: EINVAL for a NULL argument, a NULL chip or one without open,
 * close, set_line, set_modem or input, a missing bulk endpoint, an
 * endpoint of the wrong type or direction, or an in_size of 0, above
 * DRV_USB_SERIAL_IN_MAX or not a multiple of bulk_in's packet size;
 * ENOMEM; or the error of tty_port_register() or kthread_create().
 * Untrusted input: the endpoints' descriptors come from the device; their
 * packet sizes are checked as above, a packet size of 0 failing with
 * EINVAL.
 */
int
drv_usb_serial_attach(
	struct drv_usb_interface *interface,
	const struct drv_usb_serial_config *config,
	struct drv_usb_serial_port **result);

/*
 * Takes the terminal away, stops the port and frees it.
 *
 * It withdraws the terminal (tty_port_withdraw()), stops every transfer
 * and the worker, removes the node and frees the port.  The chip's close
 * is not called: the device may be gone.
 *
 * Input: port, a port attached and not yet detached; not NULL.
 * Output: 0, and port is freed.  On EBUSY the port is kept as it was
 * (withdrawn, so no terminal operation comes any more), for the USB core
 * to call the chip driver's detach again.
 * Precondition: process context, from the chip driver's detach, no
 * spinlock held.
 * Errors: EBUSY when a transfer would not end in time.
 * Untrusted input: none.
 */
int
drv_usb_serial_detach(
	struct drv_usb_serial_port *port);

/*
 * Reports the chip driver's state given at the attach.
 *
 * Input: port, an attached port; not NULL.
 * Output: config's chip_data.
 * Precondition: none; any context.
 * Errors: none.
 * Untrusted input: none.
 */
void *
drv_usb_serial_chip_data(
	const struct drv_usb_serial_port *port);

/*
 * Reports the USB device of a port, for the chip's control transfers.
 *
 * Input: port, an attached port; not NULL.
 * Output: the device of the interface given at the attach.
 * Precondition: none; any context.
 * Errors: none.
 * Untrusted input: none.
 */
struct drv_usb_device *
drv_usb_serial_device(
	const struct drv_usb_serial_port *port);

/*
 * Reports the number of the interface a port was attached to.
 *
 * Input: port, an attached port; not NULL.
 * Output: bInterfaceNumber of the interface.
 * Precondition: none; any context.
 * Errors: none.
 * Untrusted input: none.
 */
unsigned
drv_usb_serial_interface_number(
	const struct drv_usb_serial_port *port);

/*
 * Queues received bytes, all with the one error, for the terminal.
 *
 * Input: port, the port whose chip->input is running; bytes, count bytes
 * (NULL only when count is 0); count, any number; error, what the chip
 * reported for them.
 * Output: the bytes that fit are queued; those beyond the queue's room
 * are dropped and counted (the count is logged at the detach).
 * Precondition: called from chip->input only, by the worker thread, with
 * no lock held.
 * Errors: none.
 * Untrusted input: the bytes come from the device; any value is data.
 */
void
drv_usb_serial_input(
	struct drv_usb_serial_port *port,
	const uint8_t *bytes,
	size_t count,
	enum tty_line_error error);

/*
 * Reports the modem lines the chip reads, as the chip reports them now.
 *
 * Input: port, the port whose chip->input or chip->interrupt is running;
 * lines, the TTY_MODEM_INPUTS bits raised (others are ignored).
 * Output: the terminal is told (tty_port_modem_status()).
 * Precondition: called from chip->input or chip->interrupt only, by the
 * worker thread, with no lock held.
 * Errors: none.
 * Untrusted input: lines come from the device; any value is valid.
 */
void
drv_usb_serial_status(
	struct drv_usb_serial_port *port,
	unsigned lines);

/*
 * Sleeps at least the given time, for a chip's drain.
 *
 * Input: milliseconds, any number (0 returns at once).
 * Output: none.
 * Precondition: process context, no spinlock held.
 * Errors: none.
 * Untrusted input: none.
 */
void
drv_usb_serial_sleep(
	unsigned milliseconds);

/*
 * Does one round of the worker's work.
 *
 * In order: the transfers that ended (IN, interrupt, OUT, each retired
 * before its buffer is read), the recovery of a stalled endpoint, the
 * queue of received bytes to the terminal, and the transfers to submit.
 * The worker thread calls it whenever it is woken; the host test calls it
 * in the thread's place.
 *
 * Input: port, an attached port; not NULL.
 * Output: nonzero when work is left for another round at once (received
 * bytes the terminal may still take, or a stall to recover); 0 when the
 * worker may sleep until it is woken.  0 at once once the port is
 * stopping.
 * Precondition: process context, the worker thread (or the host test in
 * its place), no lock held.
 * Errors: none reported; a pipe that keeps failing is given up after
 * DRV_USB_SERIAL_ERRORS_MAX failures in a row and logged once.
 * Untrusted input: the transfers' lengths come from the device; a length
 * above the transfer's buffer is treated as the buffer's size.
 */
int
drv_usb_serial_service(
	struct drv_usb_serial_port *port);

#endif
