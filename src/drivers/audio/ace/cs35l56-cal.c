/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CS35L56 calibration parser of the Intel ACE audio driver.
 */

#include <stddef.h>

#include <uapi/errno.h>

#include "cs35l56-cal.h"

/*
 * Parses a calibration variable.
 *
 * The function has no implementation yet and does nothing.
 */
int
cs35l56_cal_parse(
	const uint8_t *var,
	size_t len,
	struct cs35l56_cal_table *table)
{
	(void)var;
	(void)len;
	(void)table;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Finds the record of an amplifier.
 *
 * The function has no implementation yet and does nothing.
 */
int
cs35l56_cal_find(
	const struct cs35l56_cal_table *table,
	uint64_t uid,
	struct cs35l56_cal_entry *entry)
{
	(void)table;
	(void)uid;
	(void)entry;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Builds an amplifier's unique identifier from its one-time-programmable
 * bytes.
 *
 * The function has no implementation yet and does nothing.
 */
int
cs35l56_uid_build(
	const uint8_t otp[12],
	uint64_t *uid)
{
	(void)otp;
	(void)uid;

	/* Reports that the operation is not available. */
	return ENOSYS;
}
