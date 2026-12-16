/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CS35L56 firmware parser of the Intel ACE audio driver.
 */

#include <stddef.h>

#include <uapi/errno.h>

#include "cs35l56-wmfw.h"

/*
 * Visits the regions of a program image.
 *
 * The function has no implementation yet and does nothing.
 */
int
cs35l56_wmfw_parse(
	const uint8_t *file,
	size_t len,
	cs35l56_region_visitor_t visit,
	void *arg)
{
	(void)file;
	(void)len;
	(void)visit;
	(void)arg;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Visits the blocks of a tuning image.
 *
 * The function has no implementation yet and does nothing.
 */
int
cs35l56_bin_parse(
	const uint8_t *file,
	size_t len,
	cs35l56_region_visitor_t visit,
	void *arg)
{
	(void)file;
	(void)len;
	(void)visit;
	(void)arg;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Finds the address of a named control of an algorithm in a program image.
 *
 * The function has no implementation yet and does nothing.
 */
int
cs35l56_wmfw_control_find(
	const uint8_t *file,
	size_t len,
	uint32_t algorithm,
	const char *name,
	uint32_t *address)
{
	(void)file;
	(void)len;
	(void)algorithm;
	(void)name;
	(void)address;

	/* Reports that the operation is not available. */
	return ENOSYS;
}
