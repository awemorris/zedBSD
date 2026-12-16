/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The SoundWire bandwidth assignment of the Intel ACE audio driver.
 */

#include <stddef.h>

#include <uapi/errno.h>

#include "sdw-alloc.h"

/*
 * Builds the fixed layout of the playback and the recording stream.
 *
 * The function has no implementation yet and does nothing.
 */
int
sdw_alloc_fixed(
	const struct sdw_bus_shape *shape,
	unsigned speaker_port,
	struct sdw_dp_layout *play,
	struct sdw_dp_layout *capture)
{
	(void)shape;
	(void)speaker_port;
	(void)play;
	(void)capture;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Checks that a set of port layouts fits in the frame.
 *
 * The function has no implementation yet and does nothing.
 */
int
sdw_alloc_check(
	const struct sdw_bus_shape *shape,
	const struct sdw_dp_layout *ports,
	unsigned count)
{
	(void)shape;
	(void)ports;
	(void)count;

	/* Reports that the operation is not available. */
	return ENOSYS;
}
