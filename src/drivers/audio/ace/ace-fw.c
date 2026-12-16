/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The firmware file access of the Intel ACE audio driver.
 */

#include <stddef.h>

#include <uapi/errno.h>

#include "ace-fw.h"

/*
 * Waits until the root file system is mounted.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_fw_wait_root(
	const struct ace_cancel *cancel,
	unsigned timeout_ms)
{
	(void)cancel;
	(void)timeout_ms;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Reads a firmware file into memory.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_fw_load(
	const char *path,
	size_t max_bytes,
	struct ace_fw_image *image)
{
	(void)path;
	(void)max_bytes;
	(void)image;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Frees a loaded firmware file.
 *
 * The function has no implementation yet and does nothing.
 */
void
ace_fw_free(
	struct ace_fw_image *image)
{
	(void)image;
}

/*
 * Builds the list of file names an amplifier tries, in the order it tries
 * them.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_fw_cs35l56_names(
	const struct cs35l56_fw_key *key,
	char names[][ACE_FW_NAME_MAX],
	unsigned max,
	unsigned *count)
{
	(void)key;
	(void)names;
	(void)max;
	(void)count;

	/* Reports that the operation is not available. */
	return ENOSYS;
}
