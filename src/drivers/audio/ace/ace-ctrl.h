/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Controller-level hardware control: reset, status clearing, link power,
 * stream-to-link ownership bits and the controller interrupt enables.
 *
 * Every write to a register that interrupt context also changes goes through
 * the shared-update operation of the hardware port.
 */

#ifndef ACE_CTRL_H
#define ACE_CTRL_H

#include <stdint.h>

#include "ace-io.h"

struct drv_pci_device;

/*
 * Resets the controller and clears every pending status.
 *
 * Input: io is not NULL; pci is the function the controller lives in and is
 * not NULL.
 * Output: on success the controller is out of reset, the PCI traffic-class
 * select is 0, clock gating is restored after the reset, wake-up is
 * disabled, and the codec, stream and global status bits are cleared.  On
 * error the controller is left in reset.
 * Precondition: memory space and bus mastering are enabled on pci.
 * Errors: ETIMEDOUT when the reset bit does not toggle within 100 ms, EINVAL
 * for a NULL argument.
 * Spec: High Definition Audio Specification 1.0a, global control register.
 * Untrusted input: register content is arbitrary; every wait has a deadline.
 * Locks: ctl_mutex may be held; no spinlock held.
 */
int
ace_ctrl_reset(
	const struct drv_ace_io *io,
	struct drv_pci_device *pci);

/*
 * Switches the power of one sublink of a link.
 *
 * Input: io is not NULL; link_offset is the offset of the link's register
 * block; sublink is the sublink number; on is nonzero to power up.
 * Output: on success the sublink's power-ready bit follows the request.
 * Precondition: the link block lies inside the register window.
 * Errors: ETIMEDOUT when the power-ready bit does not follow within about
 * 1 ms, EINVAL for a bad argument.
 * Spec: none; vendor specific layout.
 * Untrusted input: the loop is bounded.
 * Locks: ctl_mutex may be held; takes irq_lock inside the shared update of
 * the link control register.
 */
int
ace_ctrl_link_power(
	const struct drv_ace_io *io,
	uint32_t link_offset,
	unsigned sublink,
	int on);

/*
 * Sets or clears the ownership bit of a stream tag on a link.
 *
 * Input: io is not NULL; link_offset is the link's register block; tag is the
 * stream tag, 1 to 15; on is nonzero to set the bit.
 * Output: on success the 16-bit link stream identifier register has the bit
 * for tag in the requested state.
 * Precondition: the link is powered.
 * Errors: EINVAL for a bad tag or argument.
 * Spec: none; vendor specific layout.
 * Untrusted input: tag is range checked before it is used as a shift.
 * Locks: ctl_mutex may be held.
 */
int
ace_ctrl_losidv_set(
	const struct drv_ace_io *io,
	uint32_t link_offset,
	unsigned tag,
	int on);

/*
 * Enables or disables the controller and global interrupt bits.
 *
 * Input: io is not NULL; on is nonzero to enable.
 * Output: the controller-interrupt and global-interrupt enable bits of the
 * interrupt control register follow on; the stream bits are untouched.
 * Precondition: none.
 * Errors: EINVAL when io is NULL.
 * Spec: High Definition Audio Specification 1.0a, interrupt control.
 * Untrusted input: not applicable.
 * Locks: ctl_mutex may be held; takes irq_lock inside the shared update.
 */
int
ace_ctrl_irq_enable(
	const struct drv_ace_io *io,
	int on);

#endif
