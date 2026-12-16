/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The SoundWire block control of the Intel ACE audio driver.
 */

#include <stddef.h>

#include <uapi/errno.h>

#include "ace-sdwshim.h"

/*
 * Starts a SoundWire link.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_sdwshim_start(
	const struct drv_ace_io *io,
	const struct ace_sdw_link *link,
	const struct ace_acpi_link *acpi)
{
	(void)io;
	(void)link;
	(void)acpi;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Stops a SoundWire link.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_sdwshim_stop(
	const struct drv_ace_io *io,
	const struct ace_sdw_link *link,
	const struct ace_acpi_link *acpi)
{
	(void)io;
	(void)link;
	(void)acpi;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Maps a stream tag to a data interface of the block, or removes the map.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_sdwshim_pdi_map(
	const struct drv_ace_io *io,
	const struct ace_sdw_link *link,
	unsigned pdi,
	unsigned tag,
	unsigned channels,
	int capture)
{
	(void)io;
	(void)link;
	(void)pdi;
	(void)tag;
	(void)channels;
	(void)capture;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Reads how many data interfaces the block has.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_sdwshim_pdi_caps(
	const struct drv_ace_io *io,
	const struct ace_sdw_link *link,
	struct ace_pdi_caps *caps)
{
	(void)io;
	(void)link;
	(void)caps;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Builds the value of the active-management control register.
 *
 * The function has no implementation yet and does nothing.
 */
uint16_t
ace_sdwshim_actmctl_value(
	const struct ace_acpi_link *acpi)
{
	(void)acpi;

	/* Reports that the operation is not available. */
	return 0;
}
