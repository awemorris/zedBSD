/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The register-write tables and the pure decisions of the CS42L43 audio
 * codec: the register patch, the routes, the speaker serial port set-up,
 * the jack detection set-up, the boot decision from the processor state and
 * the conversion of a volume to a register code.
 *
 * The module is pure: it only builds tables and decides, and the codec
 * module issues the writes.
 */

#ifndef CS42L43_SEQ_H
#define CS42L43_SEQ_H

#include <stdint.h>

#include "sdw-cmd.h"

/*
 * The outputs the codec can be routed to.
 *
 * NONE: no output.  HEADPHONE: the 3.5 mm jack.  SPEAKER: the serial port
 * toward the speaker amplifiers.  BOTH: both of them.
 */
enum cs42l43_out {
	CS42L43_OUT_NONE,
	CS42L43_OUT_HEADPHONE,
	CS42L43_OUT_SPEAKER,
	CS42L43_OUT_BOTH
};

/*
 * The inputs the codec can record from.
 *
 * NONE: no input.  INTERNAL_MIC: the built-in digital microphone.
 * HEADSET_MIC: the microphone of an inserted headset.
 */
enum cs42l43_in {
	CS42L43_IN_NONE,
	CS42L43_IN_INTERNAL_MIC,
	CS42L43_IN_HEADSET_MIC
};

/*
 * What is plugged into the jack.
 *
 * UNKNOWN is the state before the first detection after boot or resume.
 */
enum cs42l43_jack {
	CS42L43_PLUG_UNKNOWN,
	CS42L43_PLUG_NONE,
	CS42L43_PLUG_HEADPHONE,
	CS42L43_PLUG_HEADSET
};

/*
 * What the boot procedure found out about the codec's processor.
 *
 * One instance stands for one observation of the boot status, the
 * processor and BIOS versions and the hardware lock, taken before each
 * decision.
 */
struct cs42l43_boot_state {
	/* fields: begin */
	unsigned reserved;
	unsigned status;	/* the boot status register */
	unsigned mcu_rev;	/* the processor firmware revision, 0xMmss */
	unsigned bios_rev;	/* the BIOS revision, 0xMmss */
	unsigned hw_lock;	/* nonzero when the processor is hardware locked */
	/* fields: end */
};

/*
 * What the boot procedure does next.
 *
 * One instance is filled by cs42l43_boot_decide and says whether to wait,
 * load a patch, release the processor, reset the codec or give up.
 */
struct cs42l43_boot_step {
	/* fields: begin */
	unsigned reserved;
	unsigned action;	/* one of the CS42L43_BOOT_ACTION values */
	unsigned shadow;	/* nonzero when the shadow registers are required */
	/* fields: end */
};

/*
 * Builds the table of register writes that patches the codec after reset.
 *
 * Input: steps is an array of max entries; count is not NULL.
 * Output: on success *count steps are written, in the order to issue them.
 * Precondition: none.
 * Errors: ENOMEM when max is too small, EINVAL for a NULL argument.
 * Spec: none; the values are the vendor's.
 * Untrusted input: not applicable.
 * Locks: none; the function is pure.
 */
int
cs42l43_seq_patch(
	struct sdw_seq_step *steps,
	unsigned max,
	unsigned *count);

/*
 * Builds the table of register writes that selects an output and an input.
 *
 * Input: out and in select the route; steps is an array of max entries;
 * count is not NULL.
 * Output: on success *count steps are written.  Selecting NONE for a side
 * silences it.
 * Precondition: none.
 * Errors: ENOMEM when max is too small, EINVAL for a NULL argument or a
 * value outside the enumerations.
 * Spec: none; the values are the vendor's.
 * Untrusted input: enumeration values are checked.
 * Locks: none; the function is pure.
 */
int
cs42l43_seq_route(
	enum cs42l43_out out,
	enum cs42l43_in in,
	struct sdw_seq_step *steps,
	unsigned max,
	unsigned *count);

/*
 * Builds the table of register writes that sets up the serial port toward
 * the speaker amplifiers.
 *
 * Input: steps is an array of max entries; count is not NULL.
 * Output: on success *count steps are written.
 * Precondition: none.
 * Errors: ENOMEM when max is too small, EINVAL for a NULL argument.
 * Spec: none; the values are the vendor's.
 * Untrusted input: not applicable.
 * Locks: none; the function is pure.
 */
int
cs42l43_seq_asp(
	struct sdw_seq_step *steps,
	unsigned max,
	unsigned *count);

/*
 * Builds the table of register writes that sets up jack detection and
 * unmasks its interrupts.
 *
 * Input: steps is an array of max entries; count is not NULL.
 * Output: on success *count steps are written.
 * Precondition: none.
 * Errors: ENOMEM when max is too small, EINVAL for a NULL argument.
 * Spec: none; the values are the vendor's.
 * Untrusted input: not applicable.
 * Locks: none; the function is pure.
 */
int
cs42l43_seq_jack_init(
	struct sdw_seq_step *steps,
	unsigned max,
	unsigned *count);

/*
 * Decides the next step of the boot procedure.
 *
 * Input: state is one observation; step is not NULL.
 * Output: on success step holds the decision.
 * Precondition: none.
 * Errors: EPERM when the processor is unpatched and hardware locked,
 * ENOTSUP when the processor firmware is too old to be released, EIO for
 * an unknown boot status, EINVAL for a NULL argument.
 * Spec: none; the values are the vendor's.
 * Untrusted input: the observation is arbitrary and every value is decoded
 * by mask.
 * Locks: none; the function is pure.
 */
int
cs42l43_boot_decide(
	const struct cs42l43_boot_state *state,
	struct cs42l43_boot_step *step);

/*
 * Converts a percentage to the register code of an output's volume.
 *
 * Input: out is HEADPHONE or SPEAKER; percent is 0 to 100; code is not NULL.
 * Output: on success *code is the register code of the decibel value 50
 * times log10(percent / 100); 0 percent gives the code of the lowest step.
 * For the speaker the level never exceeds 0 dB.
 * Precondition: none.
 * Errors: EINVAL for another output, a percent above 100 or a NULL
 * argument.
 * Spec: none; the curve is the one the HD Audio driver uses.
 * Untrusted input: percent is range checked.
 * Locks: none; the function is pure.
 */
int
cs42l43_volume_code(
	enum cs42l43_out out,
	unsigned percent,
	uint32_t *code);

#endif
