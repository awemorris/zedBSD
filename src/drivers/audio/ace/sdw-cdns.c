/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The SoundWire manager of the Intel ACE audio driver.
 */

#include <stddef.h>

#include <uapi/errno.h>

#include "sdw-cdns.h"

/*
 * Binds a manager to its register window and to the lock that guards it.
 *
 * The function has no implementation yet and does nothing.
 */
void
sdw_cdns_bind(
	struct sdw_cdns *cdns,
	const struct drv_ace_io *io,
	uint32_t base,
	struct mutex *bus_lock)
{
	(void)cdns;
	(void)io;
	(void)base;
	(void)bus_lock;
}

/*
 * Starts the manager and brings the link out of reset.
 *
 * The function has no implementation yet and does nothing.
 */
int
sdw_cdns_setup(
	struct sdw_cdns *cdns,
	const struct sdw_bus_shape *shape)
{
	(void)cdns;
	(void)shape;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Masks every manager interrupt.
 *
 * The function has no implementation yet and does nothing.
 */
void
sdw_cdns_stop(
	struct sdw_cdns *cdns)
{
	(void)cdns;
}

/*
 * Sends one batch of commands and collects the responses.
 *
 * The function has no implementation yet and does nothing.
 */
int
sdw_cdns_xfer(
	struct sdw_cdns *cdns,
	const uint32_t *words,
	unsigned count,
	uint32_t *responses)
{
	(void)cdns;
	(void)words;
	(void)count;
	(void)responses;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Reads the status of every peripheral.
 *
 * The function has no implementation yet and does nothing.
 */
uint32_t
sdw_cdns_slave_status(
	struct sdw_cdns *cdns)
{
	(void)cdns;

	/* Reports that the operation is not available. */
	return 0;
}

/*
 * Services the manager's interrupt causes.
 *
 * The function has no implementation yet and does nothing.
 */
int
sdw_cdns_service(
	struct sdw_cdns *cdns,
	struct sdw_cdns_events *events)
{
	(void)cdns;
	(void)events;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Configures a manager data interface.
 *
 * The function has no implementation yet and does nothing.
 */
int
sdw_cdns_pdi_config(
	struct sdw_cdns *cdns,
	unsigned pdi,
	unsigned channels,
	int capture)
{
	(void)cdns;
	(void)pdi;
	(void)channels;
	(void)capture;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Writes the transport parameters of a manager data port into one bank.
 *
 * The function has no implementation yet and does nothing.
 */
int
sdw_cdns_port_write(
	struct sdw_cdns *cdns,
	unsigned port,
	const struct sdw_dp_layout *layout,
	unsigned bank)
{
	(void)cdns;
	(void)port;
	(void)layout;
	(void)bank;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Writes the channel enable mask of a manager data port into one bank.
 *
 * The function has no implementation yet and does nothing.
 */
void
sdw_cdns_channel_enable(
	struct sdw_cdns *cdns,
	unsigned port,
	unsigned bank,
	uint8_t channel_mask)
{
	(void)cdns;
	(void)port;
	(void)bank;
	(void)channel_mask;
}

/*
 * Reads which register bank is active.
 *
 * The function has no implementation yet and does nothing.
 */
unsigned
sdw_cdns_active_bank(
	struct sdw_cdns *cdns)
{
	(void)cdns;

	/* Reports that the operation is not available. */
	return 0;
}
