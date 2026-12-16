/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The controller control of the Intel ACE audio driver.
 */

#include <stddef.h>

#include <uapi/errno.h>

#include "ace-ctrl.h"

/*
 * Resets the controller and clears every pending status.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_ctrl_reset(
	const struct drv_ace_io *io,
	struct drv_pci_device *pci)
{
	(void)io;
	(void)pci;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Switches the power of one sublink of a link.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_ctrl_link_power(
	const struct drv_ace_io *io,
	uint32_t link_offset,
	unsigned sublink,
	int on)
{
	(void)io;
	(void)link_offset;
	(void)sublink;
	(void)on;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Sets or clears the ownership bit of a stream tag on a link.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_ctrl_losidv_set(
	const struct drv_ace_io *io,
	uint32_t link_offset,
	unsigned tag,
	int on)
{
	(void)io;
	(void)link_offset;
	(void)tag;
	(void)on;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Enables or disables the controller and global interrupt bits.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_ctrl_irq_enable(
	const struct drv_ace_io *io,
	int on)
{
	(void)io;
	(void)on;

	/* Reports that the operation is not available. */
	return ENOSYS;
}
