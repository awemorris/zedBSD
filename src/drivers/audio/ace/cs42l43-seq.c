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

#include "cs42l43-regs.h"
#include "cs42l43-seq.h"

/* The number of the percentages above 0 the volume table covers. */
#define CS42L43_VOLUME_PERCENT_MAX	100U

/* The register code of 0 dB; a step below it is added as a two's complement. */
#define CS42L43_VOLUME_ZERO_DB		0x200U

/*
 * The register patch that follows every reset, in the order to write it and
 * ending with the mark that tells a later boot the codec was not reset.
 *
 * Value(s) referenced: Linux 7.1 drivers/mfd/cs42l43.c (cs42l43_reva_patch).
 */
static const struct sdw_seq_step cs42l43_patch_table[] = {
	{ CS42L43_REG_UNLOCK, CS42L43_UNLOCK_KEY1, 0 },
	{ CS42L43_REG_UNLOCK, CS42L43_UNLOCK_KEY2, 0 },
	{ CS42L43_REG_PATCH_10084, 0x00000000U, 0 },
	{ CS42L43_REG_PATCH_1741C, CS42L43_PATCH_1741C_VALUE, 0 },
	{ CS42L43_REG_PATCH_1718C, CS42L43_PATCH_1718C_VALUE, 0 },
	{ CS42L43_REG_UNLOCK, 0x00000000U, 0 },
	{ CS42L43_REG_CCM_BLK_CLK_CONTROL, CS42L43_CCM_BLK_CLK_VALUE, 0 },
	{ CS42L43_REG_HPPATHVOL, CS42L43_HPPATHVOL_MUTE, 0 },
	{ CS42L43_REG_OSC_DIV_SEL, CS42L43_OSC_DIV2_EN, 0 },
	{ CS42L43_REG_DACCNFG2, CS42L43_DACCNFG2_VALUE, 0 },
	{ CS42L43_REG_MIC_DETECT_CONTROL, CS42L43_MIC_DETECT_VALUE, 0 },
	{ CS42L43_REG_RELID, CS42L43_RELID_MARK, 0 }
};

/*
 * The headphone route: the mixer core on, then the left and right amplifier
 * mixers each taking one channel of the playback port at 0 dB.
 *
 * Procedure referenced: Linux 7.1 sound/soc/codecs/cs42l43.c (the mixer
 * controls of the headphone path and cs42l43_mixer_values).
 */
static const struct sdw_seq_step cs42l43_headphone_table[] = {
	{ CS42L43_REG_BLOCK_EN6, 0x00000001U, 0 },
	{ CS42L43_REG_AMP3MIX_INPUT1, CS42L43_MIXER_VOL_0DB | CS42L43_MIXER_SRC_DP5RX1, 0 },
	{ CS42L43_REG_AMP4MIX_INPUT1, CS42L43_MIXER_VOL_0DB | CS42L43_MIXER_SRC_DP5RX2, 0 }
};

/*
 * The speaker route: the mixer core on, the headphone mixers listening to
 * nothing, and the two transmit inputs of the serial port taking the playback
 * port's two channels.
 *
 * Procedure referenced: Linux 7.1 sound/soc/codecs/cs42l43.c (the transmit
 * input controls of the serial port and cs42l43_mixer_values).
 */
static const struct sdw_seq_step cs42l43_speaker_table[] = {
	{ CS42L43_REG_BLOCK_EN6, 0x00000001U, 0 },
	{ CS42L43_REG_AMP3MIX_INPUT1, CS42L43_MIXER_VOL_0DB, 0 },
	{ CS42L43_REG_AMP4MIX_INPUT1, CS42L43_MIXER_VOL_0DB, 0 },
	{ CS42L43_REG_ASPTX1_INPUT, CS42L43_SPEAKER_SRC_LEFT, 0 },
	{ CS42L43_REG_ASPTX2_INPUT, CS42L43_SPEAKER_SRC_RIGHT, 0 }
};

/* Both outputs: the headphone mixers take the playback port as well. */
static const struct sdw_seq_step cs42l43_both_table[] = {
	{ CS42L43_REG_BLOCK_EN6, 0x00000001U, 0 },
	{ CS42L43_REG_AMP3MIX_INPUT1, CS42L43_MIXER_VOL_0DB | CS42L43_MIXER_SRC_DP5RX1, 0 },
	{ CS42L43_REG_AMP4MIX_INPUT1, CS42L43_MIXER_VOL_0DB | CS42L43_MIXER_SRC_DP5RX2, 0 },
	{ CS42L43_REG_ASPTX1_INPUT, CS42L43_SPEAKER_SRC_LEFT, 0 },
	{ CS42L43_REG_ASPTX2_INPUT, CS42L43_SPEAKER_SRC_RIGHT, 0 }
};

/*
 * The serial port toward the speaker amplifiers, set up while it is off and
 * then turned on: the frame clock first, then the bit clock, then the two
 * transmit channels.
 *
 * Value(s) referenced: Linux 7.1 sound/soc/codecs/cs42l43.c
 * (cs42l43_asp_set_fmt and cs42l43_asp_hw_params for a provider in I2S
 * format with 4 slots of 16 bits at 48 kHz, and the power sequence of the
 * FSYNC, BCLK and ASPTX widgets) and Linux 7.1 sound/soc/sdw_utils/
 * soc_sdw_bridge_cs35l56.c (the format and the slots).
 */
static const struct sdw_seq_step cs42l43_asp_table[] = {
	{ CS42L43_REG_ASP_CTRL, CS42L43_ASP_CTRL_I2S, 0 },
	{ CS42L43_REG_ASP_DATA_CTRL, CS42L43_ASP_DATA_CTRL_VALUE, 0 },
	{ CS42L43_REG_ASP_CLK_CONFIG2, CS42L43_ASP_PROVIDER, 0 },
	{ CS42L43_REG_ASP_FSYNC_CTRL3, CS42L43_ASP_FSYNC_INVERT, 0 },
	{ CS42L43_REG_ASP_CLK_CONFIG1, CS42L43_ASP_CLK_CONFIG1_VALUE, 0 },
	{ CS42L43_REG_ASP_FSYNC_CTRL1, CS42L43_ASP_FRAME_BCLKS, 0 },
	{ CS42L43_REG_ASP_FSYNC_CTRL4, CS42L43_ASP_FRAME_BCLKS << CS42L43_ASP_BCLKS_SHIFT, 0 },
	{ CS42L43_REG_ASP_TX_CH1_CTRL, CS42L43_ASP_TX_CH1_VALUE, 0 },
	{ CS42L43_REG_ASP_TX_CH2_CTRL, CS42L43_ASP_TX_CH2_VALUE, 0 },
	{ CS42L43_REG_ASP_CTRL, CS42L43_ASP_CTRL_I2S | CS42L43_ASP_FSYNC_EN, 0 },
	{ CS42L43_REG_ASP_CTRL, CS42L43_ASP_CTRL_I2S | CS42L43_ASP_FSYNC_EN | CS42L43_ASP_BCLK_EN, 0 },
	{ CS42L43_REG_ASP_TX_EN, CS42L43_ASP_TX_BOTH, 0 }
};

/*
 * No output: both amplifier mixers listen to nothing and the mixer core is
 * off.
 */
static const struct sdw_seq_step cs42l43_silent_table[] = {
	{ CS42L43_REG_AMP3MIX_INPUT1, CS42L43_MIXER_VOL_0DB, 0 },
	{ CS42L43_REG_AMP4MIX_INPUT1, CS42L43_MIXER_VOL_0DB, 0 },
	{ CS42L43_REG_BLOCK_EN6, 0x00000000U, 0 }
};

/*
 * The level of each percent from 0 to 100 in half decibels, 100 times the
 * common logarithm of the percentage over 100 rounded to the nearest step,
 * with 0 percent at the lowest step the register has.
 */
static const short cs42l43_volume_steps[CS42L43_VOLUME_PERCENT_MAX + 1U] = {
	-229, -200, -170, -152, -140, -130, -122, -115, -110, -105,
	-100, -96, -92, -89, -85, -82, -80, -77, -74, -72,
	-70, -68, -66, -64, -62, -60, -59, -57, -55, -54,
	-52, -51, -49, -48, -47, -46, -44, -43, -42, -41,
	-40, -39, -38, -37, -36, -35, -34, -33, -32, -31,
	-30, -29, -28, -28, -27, -26, -25, -24, -24, -23,
	-22, -21, -21, -20, -19, -19, -18, -17, -17, -16,
	-15, -15, -14, -14, -13, -12, -12, -11, -11, -10,
	-10, -9, -9, -8, -8, -7, -7, -6, -6, -5,
	-5, -4, -4, -3, -3, -2, -2, -1, -1, 0,
	0
};

/* Forward declarations of the static functions. */
static int cs42l43_seq_copy(struct sdw_seq_step *steps, unsigned max, unsigned *count, const struct sdw_seq_step *table, unsigned size);

/*
 * Builds the table of register writes that patches the codec after reset.
 */
int
cs42l43_seq_patch(
	struct sdw_seq_step *steps,
	unsigned max,
	unsigned *count)
{
	int error;

	/* Refuses a missing argument. */
	if (steps == NULL || count == NULL)
		return EINVAL;

	/* The table is a fixed list of the vendor's values. */
	error = cs42l43_seq_copy(steps, max, count, cs42l43_patch_table,
				 (unsigned)(sizeof(cs42l43_patch_table) / sizeof(cs42l43_patch_table[0])));
	if (error != 0)
		return error;

	/* Succeeded: the register patch is in the array. */
	return 0;
}

/*
 * Builds the table of register writes that selects an output and an input.
 */
int
cs42l43_seq_route(
	enum cs42l43_out out,
	enum cs42l43_in in,
	struct sdw_seq_step *steps,
	unsigned max,
	unsigned *count)
{
	int error;

	/* Refuses a missing argument. */
	if (steps == NULL || count == NULL)
		return EINVAL;

	/* Refuses a value outside the enumerations. */
	if (out != CS42L43_OUT_NONE && out != CS42L43_OUT_HEADPHONE &&
	    out != CS42L43_OUT_SPEAKER && out != CS42L43_OUT_BOTH)
		return EINVAL;

	if (in != CS42L43_IN_NONE && in != CS42L43_IN_INTERNAL_MIC &&
	    in != CS42L43_IN_HEADSET_MIC)
		return EINVAL;

	/* The inputs belong to a later stage. */
	if (in != CS42L43_IN_NONE)
		return ENOSYS;

	/* The speaker route puts the playback port on the serial port's transmit inputs. */
	if (out == CS42L43_OUT_SPEAKER) {
		error = cs42l43_seq_copy(steps, max, count, cs42l43_speaker_table,
					 (unsigned)(sizeof(cs42l43_speaker_table) / sizeof(cs42l43_speaker_table[0])));
		if (error != 0)
			return error;

		/* Succeeded: the speaker route is in the array. */
		return 0;
	}

	/* Both outputs take the playback port on the amplifier mixers and on the serial port. */
	if (out == CS42L43_OUT_BOTH) {
		error = cs42l43_seq_copy(steps, max, count, cs42l43_both_table,
					 (unsigned)(sizeof(cs42l43_both_table) / sizeof(cs42l43_both_table[0])));
		if (error != 0)
			return error;

		/* Succeeded: the route to both outputs is in the array. */
		return 0;
	}

	/* The headphone route puts the playback port on the amplifier mixers. */
	if (out == CS42L43_OUT_HEADPHONE) {
		error = cs42l43_seq_copy(steps, max, count, cs42l43_headphone_table,
					 (unsigned)(sizeof(cs42l43_headphone_table) / sizeof(cs42l43_headphone_table[0])));
		if (error != 0)
			return error;

		/* Succeeded: the headphone route is in the array. */
		return 0;
	}

	/* No output silences the mixers. */
	error = cs42l43_seq_copy(steps, max, count, cs42l43_silent_table,
				 (unsigned)(sizeof(cs42l43_silent_table) / sizeof(cs42l43_silent_table[0])));
	if (error != 0)
		return error;

	/* Succeeded: the silent route is in the array. */
	return 0;
}

/*
 * Builds the table of register writes that sets up the serial port toward
 * the speaker amplifiers.
 */
int
cs42l43_seq_asp(
	struct sdw_seq_step *steps,
	unsigned max,
	unsigned *count)
{
	int error;

	/* Refuses a missing argument. */
	if (steps == NULL || count == NULL)
		return EINVAL;

	/* The table is a fixed list of the vendor's values. */
	error = cs42l43_seq_copy(steps, max, count, cs42l43_asp_table,
				 (unsigned)(sizeof(cs42l43_asp_table) / sizeof(cs42l43_asp_table[0])));
	if (error != 0)
		return error;

	/* Succeeded: the serial port's set-up is in the array. */
	return 0;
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
 */
int
cs42l43_boot_decide(
	const struct cs42l43_boot_state *state,
	struct cs42l43_boot_step *step)
{
	unsigned patched;
	unsigned shadow;
	unsigned can_disable;

	/* Refuses a missing argument. */
	if (state == NULL || step == NULL)
		return EINVAL;

	/* A revision that differs from the ROM's means the processor was patched. */
	patched = 0;
	if (state->mcu_rev != CS42L43_MCU_ROM_REV)
		patched = 1;
	if (state->bios_rev != CS42L43_MCU_ROM_BIOS_REV)
		patched = 1;

	/* The shadow image is the first firmware or BIOS that needs the shadow registers. */
	shadow = 0;
	if (state->mcu_rev >= CS42L43_MCU_SHADOW_REV)
		shadow = 1;
	if (state->bios_rev >= CS42L43_BIOS_SHADOW_REV)
		shadow = 1;

	/* An unpatched processor behind the hardware lock cannot be used at all. */
	if (patched == 0U && state->hw_lock != 0U)
		return EPERM;

	/* The step starts as nothing more to do. */
	step->action = CS42L43_BOOT_ACTION_DONE;
	step->shadow = shadow;

	/* The last stage is the finished boot. */
	if (state->status == CS42L43_BOOT_STAGE4)
		return 0;

	/* The second stage waits for the patch, or for the host to release it. */
	if (state->status == CS42L43_BOOT_STAGE2) {
		step->action = CS42L43_BOOT_ACTION_RELEASE;
		if (patched == 0U)
			step->action = CS42L43_BOOT_ACTION_LOAD_PATCH;

		/* Succeeded: the second stage's next step is decided. */
		return 0;
	}

	/* The third stage hands the processor over, or asks it for a patch again. */
	if (state->status == CS42L43_BOOT_STAGE3) {
		if (patched == 0U) {
			step->action = CS42L43_BOOT_ACTION_REQUEST;

			/* Succeeded: an unpatched processor goes back for its patch. */
			return 0;
		}

		/* A firmware that is too old cannot be handed over. */
		can_disable = 0;
		if (state->mcu_rev >= CS42L43_MCU_SUPPORTED_REV)
			can_disable = 1;
		if (state->bios_rev >= CS42L43_MCU_SUPPORTED_BIOS_REV)
			can_disable = 1;
		if (can_disable == 0U)
			return ENOTSUP;

		/* Succeeded: the host takes the processor over. */
		step->action = CS42L43_BOOT_ACTION_DISABLE;

		return 0;
	}

	/* Any other status is not one the processor reports. */
	return EIO;
}

/*
 * Converts a percentage to the register code of an output's volume.
 */
int
cs42l43_volume_code(
	enum cs42l43_out out,
	unsigned percent,
	uint32_t *code)
{
	int step;

	/* Refuses a missing argument or an out-of-range percentage. */
	if (code == NULL || percent > CS42L43_VOLUME_PERCENT_MAX)
		return EINVAL;

	/* Only the two outputs have a volume. */
	if (out != CS42L43_OUT_HEADPHONE && out != CS42L43_OUT_SPEAKER)
		return EINVAL;

	/* The code is the step as a 9-bit two's complement around 0 dB. */
	step = (int)cs42l43_volume_steps[percent];

	/* The speaker never goes above 0 dB. */
	if (out == CS42L43_OUT_SPEAKER && step > 0)
		step = 0;
	*code = (uint32_t)((int)CS42L43_VOLUME_ZERO_DB + step) & CS42L43_HPPATHVOL_STEP_MASK;

	/* Succeeded: the code is set. */
	return 0;
}

/*
 * Copies a table of steps to the caller's array and reports how many.
 */
static int
cs42l43_seq_copy(
	struct sdw_seq_step *steps,
	unsigned max,
	unsigned *count,
	const struct sdw_seq_step *table,
	unsigned size)
{
	unsigned index;

	/* Refuses an array that is too small before writing any of it. */
	if (max < size)
		return ENOMEM;

	/* Copies the steps in order. */
	for (index = 0; index < size; index++)
		steps[index] = table[index];

	/* Succeeded: the table is in place. */
	*count = size;

	return 0;
}
