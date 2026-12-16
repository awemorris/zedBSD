/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The SoundWire data ports of the Intel ACE audio driver.
 */

#include <stddef.h>

#include <uapi/errno.h>

#include "sdw-port.h"

/*
 * Initialises the mirror with the fixed layouts.
 *
 * The function has no implementation yet and does nothing.
 */
int
sdw_port_init(
	struct sdw_ports *ports,
	struct sdw_bus *bus,
	const struct sdw_dp_layout *play,
	const struct sdw_dp_layout *capture)
{
	(void)ports;
	(void)bus;
	(void)play;
	(void)capture;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Prepares the ports of one direction.
 *
 * The function has no implementation yet and does nothing.
 */
int
sdw_port_prepare(
	struct sdw_ports *ports,
	int capture)
{
	(void)ports;
	(void)capture;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Enables the ports of one direction.
 *
 * The function has no implementation yet and does nothing.
 */
int
sdw_port_enable(
	struct sdw_ports *ports,
	int capture)
{
	(void)ports;
	(void)capture;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Disables the ports of one direction, as far as the hardware allows.
 *
 * The function has no implementation yet and does nothing.
 */
int
sdw_port_disable(
	struct sdw_ports *ports,
	int capture)
{
	(void)ports;
	(void)capture;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Releases the ports of one direction, as far as the hardware allows.
 *
 * The function has no implementation yet and does nothing.
 */
int
sdw_port_deprepare(
	struct sdw_ports *ports,
	int capture)
{
	(void)ports;
	(void)capture;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Brings the banks of the manager and the peripheral back into step.
 *
 * The function has no implementation yet and does nothing.
 */
int
sdw_port_realign(
	struct sdw_ports *ports)
{
	(void)ports;

	/* Reports that the operation is not available. */
	return ENOSYS;
}
