/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Parsing of the calibration data an amplifier's firmware can use, and the
 * construction of an amplifier's unique identifier.
 *
 * The module is pure.  Only the layout of the variable is decoded here; where
 * the variable comes from is the caller's affair.
 */

#ifndef CS35L56_CAL_H
#define CS35L56_CAL_H

#include <stddef.h>
#include <stdint.h>

/*
 * One calibration record.
 *
 * One instance stands for the calibration of one amplifier, selected by its
 * unique identifier; it is copied out of the table by cs35l56_cal_find.
 */
struct cs35l56_cal_entry {
	/* fields: begin */
	unsigned reserved;
	/* fields: end */
};

/*
 * The parsed calibration variable.
 *
 * One instance stands for one decoded variable; it refers to the buffer it
 * was parsed from, which must outlive it.
 */
struct cs35l56_cal_table {
	/* fields: begin */
	unsigned reserved;
	/* fields: end */
};

/*
 * Parses a calibration variable.
 *
 * Input: var points to len bytes; table is not NULL.
 * Output: on success table describes the records.
 * Precondition: none.
 * Errors: EOVERFLOW when the record count exceeds 128 or the records do not
 * fit in len, EINVAL when the header is truncated or a size is 0.
 * Spec: the variable layout of the vendor's amplifier library.
 * Untrusted input: the variable comes from firmware; every count is checked
 * against len in 64 bits before it is used.
 * Locks: none; the function is pure.
 */
int
cs35l56_cal_parse(
	const uint8_t *var,
	size_t len,
	struct cs35l56_cal_table *table);

/*
 * Finds the record of an amplifier.
 *
 * Input: table was parsed; uid is the amplifier's unique identifier; entry is
 * not NULL.
 * Output: on success entry is a copy of the record whose identifier is uid and
 * whose time stamp is not empty.
 * Precondition: none.
 * Errors: ENOENT when no usable record has the identifier.
 * Spec: as for cs35l56_cal_parse.
 * Untrusted input: not applicable.
 * Locks: none; the function is pure.
 */
int
cs35l56_cal_find(
	const struct cs35l56_cal_table *table,
	uint64_t uid,
	struct cs35l56_cal_entry *entry);

/*
 * Builds an amplifier's unique identifier from its one-time-programmable
 * bytes.
 *
 * Input: otp is 12 bytes; uid is not NULL.
 * Output: on success *uid is the 64-bit identifier.
 * Precondition: none.
 * Errors: EINVAL for a NULL argument.
 * Spec: the amplifier's register map.
 * Untrusted input: any 12 bytes give an identifier.
 * Locks: none; the function is pure.
 */
int
cs35l56_uid_build(
	const uint8_t otp[12],
	uint64_t *uid);

#endif
