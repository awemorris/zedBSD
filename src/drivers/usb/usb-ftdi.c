/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The FTDI USB serial adapter driver: it binds to the adapter's
 * interface, readies the chip, and hands the UART to the common part of
 * the USB serial drivers.
 */

#include <drivers/usb/usb-ftdi.h>
#include <drivers/usb/usb-serial.h>
#include <drivers/usb/usb-serial-ids.h>
#include <drivers/usb/usb.h>

#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/kmem.h>
#include <kern/lock.h>
#include <kern/tty.h>
#include <uapi/errno.h>

/*
 * Registers the FTDI driver with the USB core.
 *
 * Not implemented yet.
 */
int
drv_usb_ftdi_driver_register(
	void)
{
	/* Not implemented yet. */
	return ENOSYS;
}
