/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CS42L43 register tables of the Intel ACE audio driver.
 */

#include <stddef.h>

#include <uapi/errno.h>

#include "cs42l43-seq.h"

/*
 * Builds the table of register writes that patches the codec after reset.
 *
 * The function has no implementation yet and does nothing.
 */
int
cs42l43_seq_patch(
	struct sdw_seq_step *steps,
	unsigned max,
	unsigned *count)
{
	(void)steps;
	(void)max;
	(void)count;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Builds the table of register writes that selects an output and an input.
 *
 * The function has no implementation yet and does nothing.
 */
int
cs42l43_seq_route(
	enum cs42l43_out out,
	enum cs42l43_in in,
	struct sdw_seq_step *steps,
	unsigned max,
	unsigned *count)
{
	(void)out;
	(void)in;
	(void)steps;
	(void)max;
	(void)count;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Builds the table of register writes that sets up the serial port toward
 * the speaker amplifiers.
 *
 * The function has no implementation yet and does nothing.
 */
int
cs42l43_seq_asp(
	struct sdw_seq_step *steps,
	unsigned max,
	unsigned *count)
{
	(void)steps;
	(void)max;
	(void)count;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Builds the table of register writes that sets up jack detection and
 * unmasks its interrupts.
 *
 * The function has no implementation yet and does nothing.
 */
int
cs42l43_seq_jack_init(
	struct sdw_seq_step *steps,
	unsigned max,
	unsigned *count)
{
	(void)steps;
	(void)max;
	(void)count;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Decides the next step of the boot procedure.
 *
 * The function has no implementation yet and does nothing.
 */
int
cs42l43_boot_decide(
	const struct cs42l43_boot_state *state,
	struct cs42l43_boot_step *step)
{
	(void)state;
	(void)step;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Converts a percentage to the register code of an output's volume.
 *
 * The function has no implementation yet and does nothing.
 */
int
cs42l43_volume_code(
	enum cs42l43_out out,
	unsigned percent,
	uint32_t *code)
{
	(void)out;
	(void)percent;
	(void)code;

	/* Reports that the operation is not available. */
	return ENOSYS;
}
