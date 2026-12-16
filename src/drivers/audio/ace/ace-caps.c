/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The capability parsing of the Intel ACE audio driver.
 */

#include <stddef.h>

#include <uapi/errno.h>

#include "ace-caps.h"

/*
 * Walks the controller's capability list and records where each capability
 * lives.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_caps_walk(
	uint32_t (*read32)(void *context, uint32_t offset),
	void *context,
	uint32_t bar_size,
	struct ace_caps *caps)
{
	(void)read32;
	(void)context;
	(void)bar_size;
	(void)caps;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Lists the links of the multiple-link capability.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_ml_enumerate(
	uint32_t (*read32)(void *context, uint32_t offset),
	void *context,
	uint32_t bar_size,
	uint32_t ml_offset,
	struct ace_ml_link *links,
	unsigned max,
	unsigned *count)
{
	(void)read32;
	(void)context;
	(void)bar_size;
	(void)ml_offset;
	(void)links;
	(void)max;
	(void)count;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Chooses the link that carries SoundWire.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_ml_find_soundwire(
	const struct ace_ml_link *links,
	unsigned count,
	unsigned *index)
{
	(void)links;
	(void)count;
	(void)index;

	/* Reports that the operation is not available. */
	return ENOSYS;
}
