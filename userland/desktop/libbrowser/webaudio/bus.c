/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The signal buses of Web Audio and how their channels are mixed (node.h).
 */

#include "webaudio/node.h"

#include <errno.h>

/* The calls are not written yet. */
int
webaudio_bus_set(
	struct webaudio_bus *bus,
	uint32_t channels)
{
	(void)bus;
	(void)channels;
	return ENOTSUP;
}

void
webaudio_bus_silence(
	struct webaudio_bus *bus)
{
	(void)bus;
}

void
webaudio_bus_add(
	struct webaudio_bus *to,
	const struct webaudio_bus *from,
	enum webaudio_interpretation how)
{
	(void)to;
	(void)from;
	(void)how;
}

void
webaudio_bus_release(
	struct webaudio_bus *bus)
{
	(void)bus;
}
