/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CS35L56 calibration parser of the Intel ACE audio driver.
 *
 * Nothing supplies a calibration variable to the driver, so the parser takes
 * no records out of one: every amplifier runs with the calibration its
 * firmware starts with.  The unique identifier is still built from the
 * amplifier's one-time-programmable bytes, so that a source of records can be
 * matched with it.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include "cs35l56-cal.h"

/*
 * The layout of the bytes the amplifier gives back for its silicon record, in
 * the order they come off the bus.
 */
#define CAL_OTP_X		0U
#define CAL_OTP_WAFER		1U
#define CAL_OTP_LOT		4U
#define CAL_OTP_Y		7U
#define CAL_OTP_DVS		11U

/* How far the lot number moves up in the identifier. */
#define CAL_UID_LOT_SHIFT	32U

/*
 * Parses a calibration variable.
 *
 * No record is taken out of the variable: the table is left describing no
 * records, so that finding an amplifier in it reports that there is none.
 */
int
cs35l56_cal_parse(
	const uint8_t *var,
	size_t len,
	struct cs35l56_cal_table *table)
{
	/* Refuses a missing table, and a variable that claims bytes it does not have. */
	if (table == NULL)
		return EINVAL;
	if (var == NULL && len != 0U)
		return EINVAL;

	/* Describes an empty set of records. */
	table->reserved = 0U;

	/* Succeeded: the table holds no record. */
	return 0;
}

/*
 * Finds the record of an amplifier.
 *
 * A table holds no record, so no amplifier has one.
 */
int
cs35l56_cal_find(
	const struct cs35l56_cal_table *table,
	uint64_t uid,
	struct cs35l56_cal_entry *entry)
{
	(void)uid;

	/* Refuses missing arguments. */
	if (table == NULL || entry == NULL)
		return EINVAL;

	/* Reports that the amplifier has no record. */
	return ENOENT;
}

/*
 * Builds an amplifier's unique identifier from its one-time-programmable
 * bytes.
 *
 * Value(s) referenced: Linux 7.1 sound/soc/codecs/cs35l56-shared.c
 * (cs35l56_read_silicon_uid): the lot number, three bytes with the first the
 * most significant, is the upper half; the die position X, Y, the wafer and
 * the voltage-scaling byte, with X the least significant, are the lower half.
 */
int
cs35l56_uid_build(
	const uint8_t otp[12],
	uint64_t *uid)
{
	uint64_t upper;
	uint32_t lower;

	/* Refuses missing arguments. */
	if (otp == NULL || uid == NULL)
		return EINVAL;

	/* The lot number is the upper half, most significant byte first. */
	upper = (uint64_t)otp[CAL_OTP_LOT + 2U];
	upper |= (uint64_t)otp[CAL_OTP_LOT + 1U] << 8;
	upper |= (uint64_t)otp[CAL_OTP_LOT] << 16;

	/* The die position, the wafer and the voltage scaling are the lower half. */
	lower = (uint32_t)otp[CAL_OTP_X];
	lower |= (uint32_t)otp[CAL_OTP_Y] << 8;
	lower |= (uint32_t)otp[CAL_OTP_WAFER] << 16;
	lower |= (uint32_t)otp[CAL_OTP_DVS] << 24;

	*uid = (upper << CAL_UID_LOT_SHIFT) | (uint64_t)lower;

	/* Succeeded: *uid holds the identifier. */
	return 0;
}
