/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The platform's SoundWire block: starting and stopping a link, mapping a
 * stream tag to a data interface, and reading how many data interfaces
 * exist.
 *
 * The block belongs to the audio controller, not to the SoundWire manager
 * core, so the manager core never includes this header.
 */

#ifndef ACE_SDWSHIM_H
#define ACE_SDWSHIM_H

#include <stdint.h>

#include "ace-acpi.h"
#include "ace-io.h"

/*
 * The place of one SoundWire link inside the controller's register window.
 *
 * One instance stands for the link that carries the codecs; it is filled by
 * the attach code from the multiple-link capability and lives as long as the
 * controller.
 */
struct ace_sdw_link {
	/* fields: begin */
	unsigned reserved;
	uint32_t link_offset;	/* offset of the link's block in the multiple-link capability */
	uint32_t ext_pointer;	/* offset of the SoundWire registers (extended-link pointer) */
	unsigned sublink;	/* the sublink number, 0 to 6 */

	/*
	 * Nonzero for the one link that programs the synchronisation period,
	 * which all the links share.
	 */
	unsigned sync_owner;
	/* fields: end */
};

/*
 * The number of data interfaces the block offers, per direction.
 *
 * One instance is filled by ace_sdwshim_pdi_caps and is read once at attach.
 */
struct ace_pdi_caps {
	/* fields: begin */
	unsigned reserved;
	unsigned input;		/* interfaces for input streams only */
	unsigned output;	/* interfaces for output streams only */
	unsigned bidirectional;	/* interfaces that serve either direction */
	/* fields: end */
};

/*
 * Starts a SoundWire link.
 *
 * Input: io is not NULL; link locates the link; acpi holds the properties
 * read from the firmware tables and is not NULL.
 * Output: on success the link is powered, its clock source and sync period
 * are set, its interrupt is enabled in the link control register, and the
 * active-management control register holds the value from
 * ace_sdwshim_actmctl_value.  On error the link is powered down again.
 * Precondition: the controller is out of reset; the link's extended pointer
 * is the one the design supports.
 * Errors: ETIMEDOUT when the link power-ready bit or the sync-update bit does
 * not settle, ENODEV when the extended pointer is not the supported one,
 * EINVAL for a NULL argument.
 * Spec: none; vendor specific layout.
 * Untrusted input: every wait is bounded.
 * Locks: ctl_mutex may be held; irq_lock is taken inside the shared updates.
 */
int
ace_sdwshim_start(
	const struct drv_ace_io *io,
	const struct ace_sdw_link *link,
	const struct ace_acpi_link *acpi);

/*
 * Stops a SoundWire link.
 *
 * Input: io is not NULL; link and acpi as in ace_sdwshim_start.
 * Output: the link interrupt is disabled and the link is powered down; the
 * power-ready bit is 0 on success.
 * Precondition: the stream maps have been cleared.
 * Errors: ETIMEDOUT when the power-ready bit does not clear, EINVAL for a
 * NULL argument.  The link is powered down even on error.
 * Spec: none.
 * Untrusted input: every wait is bounded.
 * Locks: ctl_mutex may be held; irq_lock is taken inside the shared updates.
 */
int
ace_sdwshim_stop(
	const struct drv_ace_io *io,
	const struct ace_sdw_link *link,
	const struct ace_acpi_link *acpi);

/*
 * Maps a stream tag to a data interface of the block, or removes the map.
 *
 * Input: io is not NULL; link is not NULL; pdi is the data interface number;
 * tag is the stream tag, 1 to 63, or 0 to remove the map; channels is the
 * number of channels, 1 to 16; capture is nonzero for the recording
 * direction.
 * Output: on success the interface's map register holds the lowest and
 * highest channel, the tag and the direction (all zero when tag is 0).
 * Precondition: pdi is an audio interface, not one of the two reserved ones.
 * Errors: EINVAL for a bad tag, channel count or interface number.
 * Spec: none; vendor specific layout.
 * Untrusted input: arguments are range checked before they are shifted into
 * the register value.
 * Locks: ctl_mutex may be held.
 */
int
ace_sdwshim_pdi_map(
	const struct drv_ace_io *io,
	const struct ace_sdw_link *link,
	unsigned pdi,
	unsigned tag,
	unsigned channels,
	int capture);

/*
 * Reads how many data interfaces the block has.
 *
 * Input: io is not NULL; link is not NULL; caps is not NULL.
 * Output: on success caps holds the counts of input, output and
 * bidirectional interfaces.
 * Precondition: the link is started.
 * Errors: EINVAL for a NULL argument.
 * Spec: none; vendor specific layout.
 * Untrusted input: the register content is arbitrary; counts are only
 * stored.
 * Locks: ctl_mutex may be held.
 */
int
ace_sdwshim_pdi_caps(
	const struct drv_ace_io *io,
	const struct ace_sdw_link *link,
	struct ace_pdi_caps *caps);

/*
 * Builds the value of the active-management control register.
 *
 * Input: acpi is not NULL.
 * Output: returns the 16-bit register value with every field replaced: a
 * field the firmware tables provide is taken from them, a field they do not
 * provide takes the platform default (the default of the interrupt-enable
 * field is 1).  For a link that provides only the two interface fields, with
 * the values 3 and 1, the result is 0x003B.
 * Precondition: none.
 * Errors: none; a NULL acpi returns 0.
 * Spec: none; vendor specific layout.
 * Untrusted input: provided field values are masked to their width.
 * Locks: none; the function is pure.
 */
uint16_t
ace_sdwshim_actmctl_value(
	const struct ace_acpi_link *acpi);

#endif
