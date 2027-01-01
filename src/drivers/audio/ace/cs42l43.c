/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CS42L43 codec of the Intel ACE audio driver.
 */

#include <stddef.h>

#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <uapi/errno.h>

#include "ace-regs.h"
#include "cs42l43-regs.h"
#include "cs42l43-regs-in.h"
#include "cs42l43-regs-spk.h"
#include "cs42l43.h"

/* The most register writes one table holds. */
#define CS42L43_SEQ_MAX			16U

/* The widest divider the PLL reference field holds. */
#define CS42L43_PLL_MAX_DIV		3U

/* How many patch words are written between two looks for a stop request. */
#define CS42L43_PATCH_CANCEL_WORDS	64U

/*
 * One setting of the PLL: the reference it needs after the divider, the
 * multiplier, the mode and the calibration ratio.
 */
struct cs42l43_pll_row {
	unsigned frequency;
	uint32_t fdiv_frac;
	uint32_t mode;
	uint32_t cal_ratio;
};

/*
 * The PLL settings for the references of 2.4, 3 and 3.072 MHz.
 *
 * Value(s) referenced: Linux 7.1 sound/soc/codecs/cs42l43.c
 * (cs42l43_pll_configs).
 */
static const struct cs42l43_pll_row cs42l43_pll_rows[] = {
	{ 2400000U, 0x50000000U, 0x1U, 0xA4U },
	{ 3000000U, 0x40000000U, 0x1U, 0x83U },
	{ 3072000U, 0x40000000U, 0x3U, 0x80U }
};

/* Forward declarations of the static functions. */
static unsigned cs42l43_firmware_rev(uint32_t word);
static unsigned cs42l43_bios_rev(uint32_t word);
static int cs42l43_identify(struct cs42l43 *codec, struct cs42l43_identity *identity);
static int cs42l43_update(struct cs42l43 *codec, uint32_t address, uint32_t mask, uint32_t value);
static int cs42l43_poll(struct cs42l43 *codec, uint32_t address, uint32_t mask, uint32_t value, unsigned step_ms, unsigned timeout_ms, const struct ace_cancel *cancel);
static void cs42l43_forget_references(struct cs42l43 *codec);
static int cs42l43_clock_error(int error);
static unsigned cs42l43_highest_bit(unsigned value);
static int cs42l43_pll_choose(const struct cs42l43 *codec, unsigned *divider, const struct cs42l43_pll_row **row);
static int cs42l43_pll_start(struct cs42l43 *codec, const struct ace_cancel *cancel);
static int cs42l43_pll_stop(struct cs42l43 *codec);
static int cs42l43_hp_volume_write(struct cs42l43 *codec, uint32_t left, uint32_t right, unsigned silent);
static int cs42l43_hp_start(struct cs42l43 *codec, const struct ace_cancel *cancel);
static int cs42l43_hp_stop(struct cs42l43 *codec, const struct ace_cancel *cancel);
static int cs42l43_asp_start(struct cs42l43 *codec);
static int cs42l43_asp_stop(struct cs42l43 *codec);
static int cs42l43_spk_volume_write(struct cs42l43 *codec, uint32_t volume);
static int cs42l43_spk_start(struct cs42l43 *codec, const struct ace_cancel *cancel);
static int cs42l43_spk_stop(struct cs42l43 *codec, const struct ace_cancel *cancel);
static int cs42l43_asp_sources_write(struct cs42l43 *codec, unsigned silent, uint32_t left, uint32_t right);
static int cs42l43_hs_bias_start(struct cs42l43 *codec, int type_detect);
static int cs42l43_hs_bias_stop(struct cs42l43 *codec);
static int cs42l43_jack_config(struct cs42l43 *codec);
static int cs42l43_jack_clear(struct cs42l43 *codec);
static int cs42l43_jack_present(struct cs42l43 *codec, int *present);
static int cs42l43_jack_clock_hold(struct cs42l43 *codec);
static void cs42l43_jack_clock_release(struct cs42l43 *codec);
static int cs42l43_jack_type(struct cs42l43 *codec, enum cs42l43_jack *jack);
static int cs42l43_patch_check(const struct ace_fw_image *patch, uint32_t *load_address);
static int cs42l43_patch_load(struct cs42l43 *codec, const struct ace_fw_image *patch, const struct ace_cancel *cancel);
static int cs42l43_soft_reset(struct cs42l43 *codec, const struct ace_cancel *cancel);
static int cs42l43_observe(struct cs42l43 *codec, struct cs42l43_boot_state *state);
static int cs42l43_boot_release(struct cs42l43 *codec, unsigned shadow, const struct ace_cancel *cancel);
static int cs42l43_boot_disable(struct cs42l43 *codec, const struct ace_cancel *cancel);
static int cs42l43_boot_request(struct cs42l43 *codec, const struct ace_cancel *cancel);
static int cs42l43_register_patch(struct cs42l43 *codec);
static int cs42l43_boot_run(struct cs42l43 *codec, const struct ace_fw_image *patch, const struct ace_cancel *cancel);

/*
 * Binds the codec to a bus and a device number.
 */
void
cs42l43_bind(
	struct cs42l43 *codec,
	struct sdw_bus *bus,
	unsigned dev_num)
{
	int first;

	/* A codec that was never bound has no locks yet. */
	first = codec->bus == NULL;
	codec->bus = bus;
	codec->dev_num = dev_num;

	/* The locks are made once; a new device number keeps them. */
	if (first) {
		(void)mutex_init(&codec->codec_mutex, LOCK_RANK_DEVICE, "codec_mutex");
		(void)mutex_init(&codec->spi_mutex, LOCK_RANK_DEVICE, "spi_mutex");
	}

	/* The clock is not running and nothing is identified. */
	codec->state = CS42L43_NONE;
	codec->pll_refs = 0;
	codec->jack_pll = 0;
	codec->hp_on = 0;
	codec->muted = 0;
	codec->user_muted = 0;
	codec->volume_left = CS42L43_HPPATHVOL_MUTE & CS42L43_HPPATHVOL_STEP_MASK;
	codec->volume_right = CS42L43_HPPATHVOL_MUTE & CS42L43_HPPATHVOL_STEP_MASK;
	codec->out = CS42L43_OUT_NONE;
	codec->asp_on = 0;
	codec->spk_on = 0;
	codec->speaker_left = CS42L43_VOLUME_LOWEST_CODE;
	codec->speaker_right = CS42L43_VOLUME_LOWEST_CODE;
	codec->hs_bias = 0;
}

/*
 * Reads the codec's identity without changing it.
 */
int
cs42l43_probe(
	struct cs42l43 *codec,
	struct cs42l43_identity *identity)
{
	int error;

	/* Refuses a missing argument or a codec that is not bound. */
	if (codec == NULL || identity == NULL || codec->bus == NULL)
		return EINVAL;

	/* The identity is read and the state is set under the codec's lock. */
	mutex_lock(&codec->codec_mutex);

	error = cs42l43_identify(codec, identity);

	mutex_unlock(&codec->codec_mutex);

	/* Reports why the codec could not be identified. */
	if (error != 0)
		return error;

	/* Succeeded: the identity is known. */
	return 0;
}

/*
 * Boots the codec: decides from the processor state, loads the patch when it
 * is needed, resets the codec, applies the register patch and starts the
 * clock domain.
 */
int
cs42l43_boot(
	struct cs42l43 *codec,
	const struct ace_fw_image *patch,
	const struct ace_cancel *cancel)
{
	int error;

	/* Refuses a missing argument or a codec that is not bound. */
	if (codec == NULL || codec->bus == NULL)
		return EINVAL;

	/* The whole boot runs under the codec's lock. */
	mutex_lock(&codec->codec_mutex);

	/* Only a codec whose identity was read can be booted. */
	if (codec->state != CS42L43_IDENTIFIED) {
		mutex_unlock(&codec->codec_mutex);

		return EINVAL;
	}

	/* The boot decides from the processor and resets the codec when it must. */
	codec->state = CS42L43_BOOTING;
	error = cs42l43_boot_run(codec, patch, cancel);

	/* A boot that reached its end leaves the codec usable. */
	if (error == 0) {
		codec->state = CS42L43_READY;
		mutex_unlock(&codec->codec_mutex);

		return 0;
	}

	/* A stop request leaves the codec to be enumerated again. */
	if (error == ECANCELED) {
		codec->state = CS42L43_NONE;
		mutex_unlock(&codec->codec_mutex);

		return error;
	}

	/* A missing patch, a locked or too old processor can be tried again. */
	if (error == ENOENT || error == EPERM || error == ENOTSUP || error == EINVAL) {
		codec->state = CS42L43_IDENTIFIED;
		mutex_unlock(&codec->codec_mutex);

		return error;
	}

	/* Every other failure leaves the codec unusable. */
	codec->state = CS42L43_FAILED;
	kern_logf("cs42l43: boot failed: %d\n", error);
	mutex_unlock(&codec->codec_mutex);

	return error;
}

/*
 * Takes a reference on the codec's clock, starting it when it was off.
 */
int
cs42l43_pll_get(
	struct cs42l43 *codec,
	const struct ace_cancel *cancel)
{
	int error;

	/* Refuses a codec that is not bound. */
	if (codec == NULL || codec->bus == NULL)
		return EINVAL;

	mutex_lock(&codec->codec_mutex);

	/* A codec that is not usable has no clock to start. */
	if (codec->state != CS42L43_READY) {
		mutex_unlock(&codec->codec_mutex);

		return EIO;
	}

	/* The first holder starts the clock. */
	if (codec->pll_refs == 0U) {
		error = cs42l43_pll_start(codec, cancel);
		if (error != 0) {
			mutex_unlock(&codec->codec_mutex);

			return cs42l43_clock_error(error);
		}
	}

	/* The count rises only once the clock is running. */
	codec->pll_refs++;
	mutex_unlock(&codec->codec_mutex);

	/* Succeeded: the clock runs. */
	return 0;
}

/*
 * Drops a reference on the codec's clock, stopping it at the last one.
 */
void
cs42l43_pll_put(
	struct cs42l43 *codec)
{
	int error;

	/* Ignores a codec that is not bound. */
	if (codec == NULL || codec->bus == NULL)
		return;

	mutex_lock(&codec->codec_mutex);

	/* A put without a get changes nothing, so the count never goes below 0. */
	if (codec->pll_refs == 0U) {
		kern_logf("cs42l43: clock put without a reference\n");
		mutex_unlock(&codec->codec_mutex);

		return;
	}

	/* The count falls whatever the registers say. */
	codec->pll_refs--;

	/* The last holder stops the clock, as far as the codec answers. */
	if (codec->pll_refs == 0U) {
		error = cs42l43_pll_stop(codec);
		if (error != 0)
			kern_logf("cs42l43: clock stop failed: %d\n", error);
	}

	mutex_unlock(&codec->codec_mutex);
}

/*
 * Selects the output and the input of the codec.
 */
int
cs42l43_route_set(
	struct cs42l43 *codec,
	enum cs42l43_out out,
	enum cs42l43_in in,
	const struct ace_cancel *cancel)
{
	struct sdw_seq_step steps[CS42L43_SEQ_MAX];
	unsigned count;
	int error;

	/* Refuses a codec that is not bound. */
	if (codec == NULL || codec->bus == NULL)
		return EINVAL;

	/* The table for the route is built first, so a bad value writes nothing. */
	count = 0;
	error = cs42l43_seq_route(out, in, steps, CS42L43_SEQ_MAX, &count);
	if (error != 0)
		return error;

	mutex_lock(&codec->codec_mutex);

	/* A codec that is not usable cannot be routed. */
	if (codec->state != CS42L43_READY) {
		mutex_unlock(&codec->codec_mutex);

		return EIO;
	}

	/* The amplifier stops before the mixers that feed it are silenced. */
	if ((out == CS42L43_OUT_NONE || out == CS42L43_OUT_SPEAKER) && codec->hp_on != 0U) {
		error = cs42l43_hp_stop(codec, cancel);
		if (error != 0) {
			mutex_unlock(&codec->codec_mutex);

			return error;
		}
	}

	/* The tweeter amplifiers stop before the serial port that feeds them. */
	if ((out == CS42L43_OUT_NONE || out == CS42L43_OUT_HEADPHONE) && codec->spk_on != 0U) {
		error = cs42l43_spk_stop(codec, cancel);
		if (error != 0) {
			mutex_unlock(&codec->codec_mutex);

			return error;
		}
	}

	/* The serial port stops before the transmit inputs that feed it are changed. */
	if ((out == CS42L43_OUT_NONE || out == CS42L43_OUT_HEADPHONE) && codec->asp_on != 0U) {
		error = cs42l43_asp_stop(codec);
		if (error != 0) {
			mutex_unlock(&codec->codec_mutex);

			return error;
		}
	}

	/* The mixers are written back to back. */
	error = sdw_bus_write_seq(codec->bus, codec->dev_num, steps, count);
	if (error != 0) {
		mutex_unlock(&codec->codec_mutex);

		return error;
	}

	/* The registers hold the selection from here. */
	codec->out = out;

	/* Which PDM input the built-in microphone is read from is worth a line. */
	if (in == CS42L43_IN_INTERNAL_MIC)
		kern_logf_debug(KERN_LOG_CLASS_AUDIO, "cs42l43: internal mic on pdm %u\n", CS42L43_DMIC_PDM);

	/* The speaker gets its levels first, and the serial port starts after them. */
	if (out == CS42L43_OUT_SPEAKER || out == CS42L43_OUT_BOTH) {
		error = cs42l43_asp_sources_write(codec, codec->muted != 0U || codec->user_muted != 0U,
						  codec->speaker_left, codec->speaker_right);
		if (error != 0) {
			mutex_unlock(&codec->codec_mutex);

			return error;
		}

		if (codec->asp_on == 0U) {
			error = cs42l43_asp_start(codec);
			if (error != 0) {
				mutex_unlock(&codec->codec_mutex);

				return error;
			}
		}

		/* The tweeter amplifiers start once the serial port runs. */
		if (codec->spk_on == 0U) {
			error = cs42l43_spk_start(codec, cancel);
			if (error != 0) {
				mutex_unlock(&codec->codec_mutex);

				return error;
			}
		}
	}

	/* The headphone gets its volume first, and the amplifier starts last. */
	if (out == CS42L43_OUT_HEADPHONE || out == CS42L43_OUT_BOTH) {
		error = cs42l43_hp_volume_write(codec, codec->volume_left, codec->volume_right,
						codec->muted != 0U || codec->user_muted != 0U);
		if (error != 0) {
			mutex_unlock(&codec->codec_mutex);

			return error;
		}

		if (codec->hp_on == 0U) {
			error = cs42l43_hp_start(codec, cancel);
			if (error != 0) {
				mutex_unlock(&codec->codec_mutex);

				return error;
			}
		}
	}

	mutex_unlock(&codec->codec_mutex);

	/* Succeeded: the route is selected. */
	return 0;
}

/*
 * Mutes or unmutes the outputs.
 */
int
cs42l43_mute(
	struct cs42l43 *codec,
	int mute)
{
	unsigned silent;
	int error;

	/* Refuses a codec that is not bound. */
	if (codec == NULL || codec->bus == NULL)
		return EINVAL;

	mutex_lock(&codec->codec_mutex);

	/* A codec that is not usable has nothing to mute. */
	if (codec->state != CS42L43_READY) {
		mutex_unlock(&codec->codec_mutex);

		return EIO;
	}

	/* The outputs follow either mute: the system's or the user's. */
	silent = 0;
	if (mute != 0 || codec->user_muted != 0U)
		silent = 1;

	/* The headphone's volume register takes the mute, unless only the speaker is routed. */
	if (codec->out != CS42L43_OUT_SPEAKER) {
		error = cs42l43_hp_volume_write(codec, codec->volume_left, codec->volume_right, silent);
		if (error != 0) {
			mutex_unlock(&codec->codec_mutex);

			return error;
		}
	}

	/* The speaker is muted by taking nothing into the serial port. */
	if (codec->out == CS42L43_OUT_SPEAKER || codec->out == CS42L43_OUT_BOTH) {
		error = cs42l43_asp_sources_write(codec, silent, codec->speaker_left, codec->speaker_right);
		if (error != 0) {
			mutex_unlock(&codec->codec_mutex);

			return error;
		}
	}

	/* The mute is remembered once the registers hold it. */
	codec->muted = 0;
	if (mute != 0)
		codec->muted = 1;

	mutex_unlock(&codec->codec_mutex);

	/* Succeeded: the outputs follow the mute. */
	return 0;
}

/*
 * Sets the volume of the current output.
 */
int
cs42l43_volume_set(
	struct cs42l43 *codec,
	const struct audio_volume *volume)
{
	uint32_t left;
	uint32_t right;
	uint32_t speaker_left;
	uint32_t speaker_right;
	unsigned silent;
	int error;

	/* Refuses a codec that is not bound or a missing volume. */
	if (codec == NULL || codec->bus == NULL || volume == NULL)
		return EINVAL;

	/* The levels are converted first, so a value out of range writes nothing. */
	if (volume->muted > 1U)
		return EINVAL;

	error = cs42l43_volume_code(CS42L43_OUT_HEADPHONE, volume->left, &left);
	if (error != 0)
		return error;

	error = cs42l43_volume_code(CS42L43_OUT_HEADPHONE, volume->right, &right);
	if (error != 0)
		return error;

	error = cs42l43_volume_code(CS42L43_OUT_SPEAKER, volume->left, &speaker_left);
	if (error != 0)
		return error;

	error = cs42l43_volume_code(CS42L43_OUT_SPEAKER, volume->right, &speaker_right);
	if (error != 0)
		return error;

	mutex_lock(&codec->codec_mutex);

	/* A codec that is not usable has no volume to set. */
	if (codec->state != CS42L43_READY) {
		mutex_unlock(&codec->codec_mutex);

		return EIO;
	}

	/* The outputs follow either mute: the system's or the user's. */
	silent = 0;
	if (codec->muted != 0U || volume->muted != 0U)
		silent = 1;

	/* The headphone's level is a register of the codec, unless only the speaker is routed. */
	if (codec->out != CS42L43_OUT_SPEAKER) {
		error = cs42l43_hp_volume_write(codec, left, right, silent);
		if (error != 0) {
			mutex_unlock(&codec->codec_mutex);

			return error;
		}
	}

	/*
	 * The speaker's level is not a register of the codec: it is only
	 * remembered for the amplifiers.  A channel at the lowest step is
	 * silenced in the serial port.
	 */
	if (codec->out == CS42L43_OUT_SPEAKER || codec->out == CS42L43_OUT_BOTH) {
		error = cs42l43_asp_sources_write(codec, silent, speaker_left, speaker_right);
		if (error != 0) {
			mutex_unlock(&codec->codec_mutex);

			return error;
		}
	}

	/* The levels are remembered once the registers hold them. */
	codec->volume_left = left;
	codec->volume_right = right;
	codec->speaker_left = speaker_left;
	codec->speaker_right = speaker_right;
	codec->user_muted = volume->muted;

	mutex_unlock(&codec->codec_mutex);

	/* Succeeded: the volume is set. */
	return 0;
}

/*
 * Serves the interrupt of the codec.
 *
 * Procedure referenced: Linux 7.1 drivers/mfd/cs42l43.c (the interrupt
 * controller that reads the 16 status registers from CS42L43_DECIM_INT) and
 * Linux 7.1 drivers/mfd/cs42l43-sdw.c (cs42l43_sdw_interrupt).
 */
int
cs42l43_alert_service(
	struct cs42l43 *codec,
	struct cs42l43_events *events)
{
	uint32_t status[CS42L43_INT_COUNT];
	uint32_t word;
	uint8_t general;
	unsigned index;
	int error;

	/* Refuses a missing argument or a codec that is not bound. */
	if (codec == NULL || codec->bus == NULL || events == NULL)
		return EINVAL;

	mutex_lock(&codec->codec_mutex);

	/* A codec that is not usable has nothing to serve. */
	if (codec->state != CS42L43_READY) {
		mutex_unlock(&codec->codec_mutex);

		return EIO;
	}

	/* Reading a status register clears it, so each is read once. */
	for (index = 0; index < CS42L43_INT_COUNT; index++) {
		error = sdw_bus_read32(codec->bus, codec->dev_num,
				       CS42L43_REG_INT_FIRST + index * CS42L43_INT_STRIDE, &status[index]);
		if (error != 0) {
			mutex_unlock(&codec->codec_mutex);

			return error;
		}
	}

	/* The general status bit is a register of one byte and clears when it is written back. */
	error = sdw_bus_read8(codec->bus, codec->dev_num, CS42L43_REG_GEN_INT_STAT_1, &general);
	if (error == 0)
		error = sdw_bus_write8(codec->bus, codec->dev_num, CS42L43_REG_GEN_INT_STAT_1, CS42L43_GEN_INT_BIT);

	mutex_unlock(&codec->codec_mutex);

	/* Reports why the status could not be acknowledged. */
	if (error != 0)
		return error;

	/* The events are the headset bits of the one register that holds them. */
	word = status[CS42L43_INT_MSM_INDEX];
	events->tip_plug = 0;
	events->tip_unplug = 0;
	events->detect_done = 0;
	if ((word & CS42L43_MSM_TIP_PLUG) != 0U)
		events->tip_plug = 1;
	if ((word & CS42L43_MSM_TIP_UNPLUG) != 0U)
		events->tip_unplug = 1;
	if ((word & CS42L43_MSM_HSDET_DONE) != 0U)
		events->detect_done = 1;

	/* Succeeded: the events are described. */
	return 0;
}

/*
 * Reads what is plugged into the jack.
 */
int
cs42l43_jack_state(
	struct cs42l43 *codec,
	enum cs42l43_jack *jack)
{
	enum cs42l43_jack found;
	int present;
	int error;

	/* Refuses a missing argument or a codec that is not bound. */
	if (codec == NULL || codec->bus == NULL || jack == NULL)
		return EINVAL;

	mutex_lock(&codec->codec_mutex);

	/* A codec that is not usable has no jack to read. */
	if (codec->state != CS42L43_READY) {
		mutex_unlock(&codec->codec_mutex);

		return EIO;
	}

	/* The tip contact says whether anything is plugged in. */
	error = cs42l43_jack_present(codec, &present);
	if (error != 0) {
		mutex_unlock(&codec->codec_mutex);

		return error;
	}

	/* An empty jack is put back to rest. */
	if (present == 0) {
		error = cs42l43_jack_clear(codec);
		mutex_unlock(&codec->codec_mutex);
		if (error != 0)
			return error;

		/* Succeeded: nothing is plugged in. */
		*jack = CS42L43_PLUG_NONE;

		return 0;
	}

	/* The type detect runs with the clock held. */
	error = cs42l43_jack_clock_hold(codec);
	if (error != 0) {
		mutex_unlock(&codec->codec_mutex);

		return error;
	}

	found = CS42L43_PLUG_NONE;
	error = cs42l43_jack_type(codec, &found);
	cs42l43_jack_clock_release(codec);
	mutex_unlock(&codec->codec_mutex);

	/* Reports why the type could not be detected. */
	if (error != 0)
		return error;

	/* Succeeded: the plug is known. */
	*jack = found;

	return 0;
}

/*
 * Reads the codec's reset-indicator register.
 */
int
cs42l43_relid(
	struct cs42l43 *codec,
	uint32_t *relid)
{
	uint32_t word;
	int error;

	/* Refuses a missing argument or a codec that is not bound. */
	if (codec == NULL || codec->bus == NULL || relid == NULL)
		return EINVAL;

	mutex_lock(&codec->codec_mutex);

	error = sdw_bus_read32(codec->bus, codec->dev_num, CS42L43_REG_RELID, &word);

	mutex_unlock(&codec->codec_mutex);

	/* Reports why the register could not be read. */
	if (error != 0)
		return error;

	/* Succeeded: the register's value is returned. */
	*relid = word;

	return 0;
}

/*
 * Powers the codec down: stops the clock and the jack bias.
 */
void
cs42l43_power_off(
	struct cs42l43 *codec)
{
	int error;

	if (codec == NULL || codec->bus == NULL)
		return;

	mutex_lock(&codec->codec_mutex);

	/* A codec that answers has its amplifier and clock stopped, as far as it can. */
	if (codec->state == CS42L43_READY) {
		if (codec->hp_on != 0U) {
			error = sdw_bus_write32(codec->bus, codec->dev_num, CS42L43_REG_BLOCK_EN8, 0);
			if (error != 0)
				kern_logf("cs42l43: amplifier stop failed: %d\n", error);
		}

		if (codec->spk_on != 0U) {
			error = cs42l43_spk_stop(codec, NULL);
			if (error != 0)
				kern_logf("cs42l43: tweeter amplifier stop failed: %d\n", error);
		}

		if (codec->asp_on != 0U) {
			error = cs42l43_asp_stop(codec);
			if (error != 0)
				kern_logf("cs42l43: serial port stop failed: %d\n", error);
		}

		if (codec->hs_bias != 0U) {
			error = cs42l43_hs_bias_stop(codec);
			if (error != 0)
				kern_logf("cs42l43: headset bias stop failed: %d\n", error);
		}

		if (codec->pll_refs != 0U || codec->jack_pll != 0U) {
			error = cs42l43_pll_stop(codec);
			if (error != 0)
				kern_logf("cs42l43: clock stop failed: %d\n", error);
		}
	}

	/* Nothing holds the clock any more. */
	codec->hp_on = 0;
	codec->asp_on = 0;
	codec->spk_on = 0;
	codec->hs_bias = 0;
	codec->out = CS42L43_OUT_NONE;
	codec->pll_refs = 0;
	codec->jack_pll = 0;
	codec->state = CS42L43_NONE;
	mutex_unlock(&codec->codec_mutex);
}

/*
 * Packs the processor firmware revision of the revision word as 0xMmss:
 * major, minor and subminor.
 */
static unsigned
cs42l43_firmware_rev(
	uint32_t word)
{
	uint32_t major;
	uint32_t minor;
	uint32_t subminor;
	unsigned packed;

	major = word & CS42L43_FW_MAJOR_MASK;
	minor = word & CS42L43_FW_MINOR_MASK;
	subminor = word & CS42L43_FW_SUBMINOR_MASK;

	/* Major goes to bits 15:12, minor to 11:8 and subminor to 7:0. */
	packed = (unsigned)((major << 12) | (minor << 4) | (subminor >> 8));

	/* Succeeded: the packed revision. */
	return packed;
}

/*
 * Packs the BIOS revision of the revision word the same way.
 */
static unsigned
cs42l43_bios_rev(
	uint32_t word)
{
	uint32_t major;
	uint32_t minor;
	uint32_t subminor;
	unsigned packed;

	major = word & CS42L43_BIOS_MAJOR_MASK;
	minor = word & CS42L43_BIOS_MINOR_MASK;
	subminor = word & CS42L43_BIOS_SUBMINOR_MASK;

	/* The three fields sit 16 bits higher, so shift them down together. */
	packed = (unsigned)(((major << 12) | (minor << 4) | (subminor >> 8)) >> 16);

	/* Succeeded: the packed revision. */
	return packed;
}

/*
 * Reads the identification registers and logs what they say.  The caller
 * holds codec_mutex.
 */
static int
cs42l43_identify(
	struct cs42l43 *codec,
	struct cs42l43_identity *identity)
{
	struct cs42l43_identity found;
	uint32_t word;
	const char *mcu;
	int error;

	/* The hardware requires this before any read while the clock is off. */
	error = sdw_bus_write32(codec->bus, codec->dev_num, CS42L43_REG_OSC_DIV_SEL, CS42L43_OSC_DIV2_EN);
	if (error != 0)
		return error;

	/* Reads the device id. */
	memset(&found, 0, sizeof(found));
	error = sdw_bus_read32(codec->bus, codec->dev_num, CS42L43_REG_DEVID, &word);
	if (error != 0)
		return error;

	found.devid = word;

	/* The B variant needs a different driver. */
	if (word == CS42L43B_DEVID_VALUE) {
		kern_logf("cs42l43: variant B (devid %#x) is not supported\n", (unsigned)word);

		return ENOTSUP;
	}

	/* Every other part but the supported one is not a CS42L43. */
	if (word != CS42L43_DEVID_VALUE) {
		kern_logf("cs42l43: unrecognised devid %#x\n", (unsigned)word);

		return ENODEV;
	}

	/* The revisions are for the log only. */
	error = sdw_bus_read32(codec->bus, codec->dev_num, CS42L43_REG_REVID, &found.revid);
	if (error != 0)
		return error;

	error = sdw_bus_read32(codec->bus, codec->dev_num, CS42L43_REG_OTP_REVISION_ID, &found.otp);
	if (error != 0)
		return error;

	/* The processor's firmware and BIOS revisions decide what the processor runs. */
	error = sdw_bus_read32(codec->bus, codec->dev_num, CS42L43_REG_MCU_SW_REV, &word);
	if (error != 0)
		return error;

	found.mcu_rev = cs42l43_firmware_rev(word);
	found.bios_rev = cs42l43_bios_rev(word);

	/* A revision that differs from the ROM's means the processor was patched. */
	found.patched = 0;
	if (found.mcu_rev != CS42L43_MCU_ROM_REV)
		found.patched = 1;
	if (found.bios_rev != CS42L43_MCU_ROM_BIOS_REV)
		found.patched = 1;

	/* The shadow image is the first firmware or BIOS that needs the register shadow. */
	found.shadow = 0;
	if (found.mcu_rev >= CS42L43_MCU_SHADOW_REV)
		found.shadow = 1;
	if (found.bios_rev >= CS42L43_BIOS_SHADOW_REV)
		found.shadow = 1;

	/* The hardware lock decides whether an unpatched part can be used. */
	error = sdw_bus_read32(codec->bus, codec->dev_num, CS42L43_REG_BOOT_CONTROL, &word);
	if (error != 0)
		return error;

	found.hw_lock = 0;
	if ((word & CS42L43_BOOT_CONTROL_HW_LOCK) != 0U)
		found.hw_lock = 1;

	/* Names the processor's state for the log: shadow implies patched. */
	mcu = "rom";
	if (found.patched != 0U)
		mcu = "patched";
	if (found.shadow != 0U)
		mcu = "shadow";

	kern_logf_debug(KERN_LOG_CLASS_AUDIO, "cs42l43: devid %#x rev %#x mcu %s fw %#x bios %#x lock %s\n",
		  (unsigned)found.devid, (unsigned)found.revid, mcu,
		  found.mcu_rev, found.bios_rev,
		  found.hw_lock != 0U ? "yes" : "no");

	/* Succeeded: the codec is identified. */
	codec->state = CS42L43_IDENTIFIED;
	*identity = found;

	return 0;
}

/*
 * Reads a register, replaces the bits of a mask with the given value and
 * writes it back.  The caller holds codec_mutex.
 */
static int
cs42l43_update(
	struct cs42l43 *codec,
	uint32_t address,
	uint32_t mask,
	uint32_t value)
{
	uint32_t word;
	int error;

	/* Reads the register as it is. */
	error = sdw_bus_read32(codec->bus, codec->dev_num, address, &word);
	if (error != 0)
		return error;

	/* Replaces only the bits of the mask. */
	word = (word & ~mask) | (value & mask);

	/* Writes the new value back. */
	error = sdw_bus_write32(codec->bus, codec->dev_num, address, word);
	if (error != 0)
		return error;

	/* Succeeded: the bits are set. */
	return 0;
}

/*
 * Polls a register until its masked value matches, looking for a stop
 * request between the reads.  The caller holds codec_mutex.
 */
static int
cs42l43_poll(
	struct cs42l43 *codec,
	uint32_t address,
	uint32_t mask,
	uint32_t value,
	unsigned step_ms,
	unsigned timeout_ms,
	const struct ace_cancel *cancel)
{
	const struct drv_ace_io *io;
	uint64_t deadline;
	uint64_t now;
	uint32_t word;
	int error;

	/* The deadline counts from the first read. */
	io = codec->bus->io;
	now = io->now_us(io->context);
	deadline = now + (uint64_t)timeout_ms * 1000U;

	for (;;) {
		/* Reads the register. */
		error = sdw_bus_read32(codec->bus, codec->dev_num, address, &word);
		if (error != 0)
			return error;

		/* Stops waiting once the bits match. */
		if ((word & mask) == value)
			return 0;

		/* A read after the deadline was the last chance. */
		now = io->now_us(io->context);
		if (now >= deadline)
			return ETIMEDOUT;

		/* Waits one step, ending early on a stop request. */
		error = ace_io_sleep_cancel(io, cancel, step_ms);
		if (error != 0)
			return error;
	}
}

/*
 * Forgets the clock references because the codec chip was reset and its
 * clock stopped.  The caller holds codec_mutex.
 */
static void
cs42l43_forget_references(
	struct cs42l43 *codec)
{
	/* A reference that was still held is worth a line. */
	if (codec->pll_refs != 0U || codec->jack_pll != 0U)
		kern_logf("cs42l43: reset with clock references %u jack %u\n",
			  codec->pll_refs, codec->jack_pll);

	/* The reset stopped the clock and the amplifier. */
	codec->pll_refs = 0;
	codec->jack_pll = 0;
	codec->hp_on = 0;
	codec->asp_on = 0;
	codec->spk_on = 0;
	codec->hs_bias = 0;
	codec->out = CS42L43_OUT_NONE;
}

/*
 * Reduces an error of a clock start to the ones the caller documents.
 */
static int
cs42l43_clock_error(
	int error)
{
	/* A timeout and a stop request are reported as they are. */
	if (error == ETIMEDOUT || error == ECANCELED)
		return error;

	/* Every other failure is an I/O error for the caller. */
	return EIO;
}

/*
 * Returns the position of the highest set bit, counting from 1, or 0 for 0.
 */
static unsigned
cs42l43_highest_bit(
	unsigned value)
{
	unsigned position;

	/* Counts how many shifts empty the value. */
	position = 0;
	while (value != 0U) {
		position++;
		value >>= 1;
	}

	/* Succeeded: the position. */
	return position;
}

/*
 * Chooses the divider and the row of the PLL table for the SoundWire clock.
 */
static int
cs42l43_pll_choose(
	const struct cs42l43 *codec,
	unsigned *divider,
	const struct cs42l43_pll_row **row)
{
	unsigned frequency;
	unsigned shift;
	unsigned index;
	unsigned last;

	/* The clock the codec sees is half the manager's double-rate clock. */
	frequency = codec->bus->shape.clock_hz / 2U;

	/* The divider brings the clock below the last row's frequency. */
	last = (unsigned)(sizeof(cs42l43_pll_rows) / sizeof(cs42l43_pll_rows[0])) - 1U;
	shift = cs42l43_highest_bit(frequency);
	if (shift < cs42l43_highest_bit(cs42l43_pll_rows[last].frequency))
		return EINVAL;

	shift -= cs42l43_highest_bit(cs42l43_pll_rows[last].frequency);

	/* The divider field is two bits wide. */
	if (shift > CS42L43_PLL_MAX_DIV)
		return EINVAL;

	frequency >>= shift;

	/* The divided clock must be the reference of one of the rows. */
	for (index = 0; index <= last; index++) {
		if (cs42l43_pll_rows[index].frequency == frequency) {
			*divider = shift;
			*row = &cs42l43_pll_rows[index];

			/* Succeeded: the row is chosen. */
			return 0;
		}
	}

	/* No row fits this clock. */
	kern_logf("cs42l43: no clock setting for %u Hz\n", codec->bus->shape.clock_hz / 2U);

	return EINVAL;
}

/*
 * Starts the clock from the SoundWire clock, stopping it again when a step
 * fails.  The caller holds codec_mutex.
 */
static int
cs42l43_pll_start(
	struct cs42l43 *codec,
	const struct ace_cancel *cancel)
{
	static const struct sdw_seq_step switch_seq[] = {
		{ CS42L43_REG_OSC_DIV_SEL, 0x00000000U, 0 },
		{ CS42L43_REG_MCLK_SRC_SEL, CS42L43_MCLK_SRC_PLL, CS42L43_PLL_SWITCH_DELAY_US }
	};
	const struct cs42l43_pll_row *row;
	uint32_t word;
	unsigned divider;
	int error;
	int stop_error;

	/* Chooses the setting first, so an unsupported clock writes nothing. */
	divider = 0;
	row = NULL;
	error = cs42l43_pll_choose(codec, &divider, &row);
	if (error != 0)
		return error;

	/* The reference is the SoundWire clock after the divider. */
	error = cs42l43_update(codec, CS42L43_REG_PLL_CONTROL,
			       CS42L43_PLL_REFCLK_DIV_MASK | CS42L43_PLL_REFCLK_SRC_MASK,
			       (divider << CS42L43_PLL_REFCLK_DIV_SHIFT) | CS42L43_PLL_SOURCE_SOUNDWIRE);

	/* The multiplier, the mode and the calibration follow the row. */
	if (error == 0)
		error = sdw_bus_write32(codec->bus, codec->dev_num, CS42L43_REG_PLL_FDIV_FRAC, row->fdiv_frac);

	if (error == 0)
		error = cs42l43_update(codec, CS42L43_REG_PLL_CTRL, CS42L43_PLL_MODE_MASK,
				       row->mode << CS42L43_PLL_MODE_SHIFT);

	if (error == 0)
		error = cs42l43_update(codec, CS42L43_REG_PLL_CAL_RATIO, CS42L43_PLL_CAL_RATIO_MASK, row->cal_ratio);

	/* The reference clock is enabled before the PLL. */
	if (error == 0)
		error = cs42l43_update(codec, CS42L43_REG_PLL_CONTROL, CS42L43_PLL_REFCLK_EN, CS42L43_PLL_REFCLK_EN);

	/* A lock reported by an earlier start is cleared by reading it. */
	if (error == 0)
		error = sdw_bus_read32(codec->bus, codec->dev_num, CS42L43_REG_PLL_INT, &word);

	/* The PLL is enabled and its lock waited for. */
	if (error == 0)
		error = cs42l43_update(codec, CS42L43_REG_PLL_CTRL, CS42L43_PLL_EN, CS42L43_PLL_EN);

	if (error == 0)
		error = cs42l43_poll(codec, CS42L43_REG_PLL_INT_SHADOW, CS42L43_PLL_READY, CS42L43_PLL_READY,
				     CS42L43_PLL_POLL_MS, CS42L43_PLL_TIMEOUT_MS, cancel);

	/* The oscillator divider and the clock source change in one uninterrupted run. */
	if (error == 0)
		error = sdw_bus_write_seq(codec->bus, codec->dev_num, switch_seq,
					  (unsigned)(sizeof(switch_seq) / sizeof(switch_seq[0])));

	/* A start that failed leaves nothing half started. */
	if (error != 0) {
		stop_error = cs42l43_pll_stop(codec);
		if (stop_error != 0)
			kern_logf("cs42l43: clock stop after a failed start: %d\n", stop_error);

		return error;
	}

	/* Succeeded: the clock runs from the PLL. */
	return 0;
}

/*
 * Stops the clock: the source goes back to the oscillator in one
 * uninterrupted run, then the PLL and its reference are disabled.  Every step
 * is tried and the first failure is reported.  The caller holds codec_mutex.
 */
static int
cs42l43_pll_stop(
	struct cs42l43 *codec)
{
	static const struct sdw_seq_step switch_seq[] = {
		{ CS42L43_REG_MCLK_SRC_SEL, 0x00000000U, CS42L43_PLL_SWITCH_DELAY_US },
		{ CS42L43_REG_OSC_DIV_SEL, CS42L43_OSC_DIV2_EN, 0 }
	};
	int first;
	int error;

	/* The source goes back to the oscillator first. */
	first = sdw_bus_write_seq(codec->bus, codec->dev_num, switch_seq,
				  (unsigned)(sizeof(switch_seq) / sizeof(switch_seq[0])));

	/* The PLL is disabled whether or not that worked. */
	error = cs42l43_update(codec, CS42L43_REG_PLL_CTRL, CS42L43_PLL_EN, 0);
	if (first == 0)
		first = error;

	/* So is its reference clock. */
	error = cs42l43_update(codec, CS42L43_REG_PLL_CONTROL, CS42L43_PLL_REFCLK_EN, 0);
	if (first == 0)
		first = error;

	/* Reports the first step that failed, or success. */
	return first;
}

/*
 * Writes the headphone volume: the two channels' steps, or the lowest step
 * on both when silent.  The caller holds codec_mutex.
 */
static int
cs42l43_hp_volume_write(
	struct cs42l43 *codec,
	uint32_t left,
	uint32_t right,
	unsigned silent)
{
	uint32_t word;
	int error;

	/* The two steps share one register, the right channel in the upper half. */
	word = (left & CS42L43_HPPATHVOL_STEP_MASK) |
	       ((right & CS42L43_HPPATHVOL_STEP_MASK) << CS42L43_HPPATHVOL_RIGHT_SHIFT);

	/* A silent output sits at the lowest step. */
	if (silent != 0U)
		word = CS42L43_HPPATHVOL_MUTE;

	error = sdw_bus_write32(codec->bus, codec->dev_num, CS42L43_REG_HPPATHVOL, word);
	if (error != 0)
		return error;

	/* Succeeded: the volume is written. */
	return 0;
}

/*
 * Enables the headphone amplifier and waits for it to report that it
 * started.  The caller holds codec_mutex.
 */
static int
cs42l43_hp_start(
	struct cs42l43 *codec,
	const struct ace_cancel *cancel)
{
	uint32_t word;
	int error;
	int stop_error;

	/* Reading the status clears a start-up report left from before. */
	error = sdw_bus_read32(codec->bus, codec->dev_num, CS42L43_REG_MSM_INT, &word);
	if (error != 0)
		return error;

	/* Turns the amplifier on. */
	error = sdw_bus_write32(codec->bus, codec->dev_num, CS42L43_REG_BLOCK_EN8, 0x00000001U);
	if (error != 0)
		return error;

	/* Waits for the start-up to be reported. */
	error = cs42l43_poll(codec, CS42L43_REG_MSM_INT_SHADOW, CS42L43_HP_STARTUP_DONE,
			     CS42L43_HP_STARTUP_DONE, CS42L43_HP_POLL_MS, CS42L43_HP_TIMEOUT_MS, cancel);

	/* A start that did not finish turns the amplifier off again. */
	if (error != 0) {
		stop_error = sdw_bus_write32(codec->bus, codec->dev_num, CS42L43_REG_BLOCK_EN8, 0);
		if (stop_error != 0)
			kern_logf("cs42l43: amplifier stop after a failed start: %d\n", stop_error);

		return error;
	}

	/* Succeeded: the amplifier runs. */
	codec->hp_on = 1;

	return 0;
}

/*
 * Disables the headphone amplifier and waits for it to report that it
 * stopped.  The caller holds codec_mutex.
 */
static int
cs42l43_hp_stop(
	struct cs42l43 *codec,
	const struct ace_cancel *cancel)
{
	uint32_t word;
	int error;

	/* Reading the status clears a shut-down report left from before. */
	error = sdw_bus_read32(codec->bus, codec->dev_num, CS42L43_REG_MSM_INT, &word);
	if (error != 0)
		return error;

	/* Turns the amplifier off. */
	error = sdw_bus_write32(codec->bus, codec->dev_num, CS42L43_REG_BLOCK_EN8, 0);
	if (error != 0)
		return error;

	/* The amplifier is off from now, whatever the report says. */
	codec->hp_on = 0;

	/* Waits for the shut-down to be reported. */
	error = cs42l43_poll(codec, CS42L43_REG_MSM_INT_SHADOW, CS42L43_HP_SHUTDOWN_DONE,
			     CS42L43_HP_SHUTDOWN_DONE, CS42L43_HP_POLL_MS, CS42L43_HP_TIMEOUT_MS, cancel);
	if (error != 0)
		return error;

	/* Succeeded: the amplifier stopped. */
	return 0;
}

/*
 * Sets up the serial port toward the speaker amplifiers and turns it on:
 * the frame clock, then the bit clock, then the transmit channels.  The
 * clock must run.  The caller holds codec_mutex.
 */
static int
cs42l43_asp_start(
	struct cs42l43 *codec)
{
	struct sdw_seq_step steps[CS42L43_SEQ_MAX];
	unsigned count;
	int error;
	int stop_error;

	/* The table holds the set-up and then the three enabling writes. */
	count = 0;
	error = cs42l43_seq_asp(steps, CS42L43_SEQ_MAX, &count);
	if (error != 0)
		return error;

	error = sdw_bus_write_seq(codec->bus, codec->dev_num, steps, count);

	/* A start that did not finish turns the port off again. */
	if (error != 0) {
		stop_error = cs42l43_asp_stop(codec);
		if (stop_error != 0)
			kern_logf("cs42l43: serial port stop after a failed start: %d\n", stop_error);

		return error;
	}

	/* Succeeded: the serial port runs. */
	codec->asp_on = 1;

	return 0;
}

/*
 * Turns the serial port toward the speaker amplifiers off: the receive
 * channels, the transmit channels, then the bit clock, then the frame clock.  The port counts as
 * off afterwards whatever the writes report, and the first error is
 * returned.  The caller holds codec_mutex.
 */
static int
cs42l43_asp_stop(
	struct cs42l43 *codec)
{
	int first;
	int error;

	first = sdw_bus_write32(codec->bus, codec->dev_num, CS42L43_REG_ASP_RX_EN, 0);

	error = sdw_bus_write32(codec->bus, codec->dev_num, CS42L43_REG_ASP_TX_EN, 0);
	if (first == 0)
		first = error;

	error = sdw_bus_write32(codec->bus, codec->dev_num, CS42L43_REG_ASP_CTRL,
				CS42L43_ASP_CTRL_I2S | CS42L43_ASP_FSYNC_EN);
	if (first == 0)
		first = error;

	error = sdw_bus_write32(codec->bus, codec->dev_num, CS42L43_REG_ASP_CTRL, CS42L43_ASP_CTRL_I2S);
	if (first == 0)
		first = error;

	/* The port is off from now, whatever the writes report. */
	codec->asp_on = 0;

	/* Reports the first write that failed, or success. */
	return first;
}

/*
 * Writes the volume of the two interpolators that feed the tweeter
 * amplifiers, then latches it with the update bit of the first.  The caller
 * holds codec_mutex.
 */
static int
cs42l43_spk_volume_write(
	struct cs42l43 *codec,
	uint32_t volume)
{
	int error;

	error = sdw_bus_write32(codec->bus, codec->dev_num, CS42L43_REG_INTP_VOLUME_CTRL2, volume);
	if (error != 0)
		return error;

	error = sdw_bus_write32(codec->bus, codec->dev_num, CS42L43_REG_INTP_VOLUME_CTRL1, volume);
	if (error != 0)
		return error;

	/* The update bit is raised and dropped again. */
	error = sdw_bus_write32(codec->bus, codec->dev_num, CS42L43_REG_INTP_VOLUME_CTRL1,
				volume | CS42L43_INTP_VOLUME_UPDATE);
	if (error != 0)
		return error;

	error = sdw_bus_write32(codec->bus, codec->dev_num, CS42L43_REG_INTP_VOLUME_CTRL1, volume);
	if (error != 0)
		return error;

	/* Succeeded: the volume is latched. */
	return 0;
}

/*
 * Starts the tweeter amplifiers: the mixers take the two receive channels of
 * the serial port, the volume goes to 0 dB, the amplifiers are enabled and
 * the start-up is waited for.  The serial port runs.  The caller holds
 * codec_mutex.
 */
static int
cs42l43_spk_start(
	struct cs42l43 *codec,
	const struct ace_cancel *cancel)
{
	int error;
	int stop_error;

	/* The mixers listen to the receive channels at 0 dB. */
	error = sdw_bus_write32(codec->bus, codec->dev_num, CS42L43_REG_AMP1MIX_INPUT1,
				CS42L43_MIXER_VOL_0DB | CS42L43_MIXER_SRC_ASPRX1);
	if (error != 0)
		return error;

	error = sdw_bus_write32(codec->bus, codec->dev_num, CS42L43_REG_AMP2MIX_INPUT1,
				CS42L43_MIXER_VOL_0DB | CS42L43_MIXER_SRC_ASPRX2);
	if (error != 0)
		return error;

	/* The volume is 0 dB, never muted. */
	error = cs42l43_spk_volume_write(codec, CS42L43_INTP_VOLUME_0DB);
	if (error != 0)
		return error;

	/* Turns the two amplifiers on. */
	error = sdw_bus_write32(codec->bus, codec->dev_num, CS42L43_REG_BLOCK_EN10, CS42L43_BLOCK_EN10_AMPS);

	/* Waits for both start-ups to be reported. */
	if (error == 0)
		error = cs42l43_poll(codec, CS42L43_REG_CLASS_D_AMP_INT_SHADOW, CS42L43_CLASS_D_STARTUP_DONE,
				     CS42L43_CLASS_D_STARTUP_DONE, CS42L43_CLASS_D_POLL_MS,
				     CS42L43_CLASS_D_TIMEOUT_MS, cancel);

	/* A start that did not finish turns the amplifiers off again. */
	if (error != 0) {
		stop_error = sdw_bus_write32(codec->bus, codec->dev_num, CS42L43_REG_BLOCK_EN10, 0);
		if (stop_error != 0)
			kern_logf("cs42l43: tweeter amplifier stop after a failed start: %d\n", stop_error);

		return error;
	}

	/* Succeeded: the tweeter amplifiers run. */
	codec->spk_on = 1;

	return 0;
}

/*
 * Stops the tweeter amplifiers: the volume is muted, the amplifiers are
 * disabled, the shut-down is waited for and the mixers listen to nothing.
 * The amplifiers count as off afterwards whatever the writes report, and the
 * first error is returned.  The caller holds codec_mutex.
 */
static int
cs42l43_spk_stop(
	struct cs42l43 *codec,
	const struct ace_cancel *cancel)
{
	int first;
	int error;

	/* The volume is muted before the amplifiers go off. */
	first = cs42l43_spk_volume_write(codec, CS42L43_INTP_VOLUME_MUTE);

	/* Turns the two amplifiers off. */
	error = sdw_bus_write32(codec->bus, codec->dev_num, CS42L43_REG_BLOCK_EN10, 0);
	if (first == 0)
		first = error;

	/* The amplifiers are off from now, whatever the writes report. */
	codec->spk_on = 0;

	/* Waits for both shut-downs to be reported. */
	error = cs42l43_poll(codec, CS42L43_REG_CLASS_D_AMP_INT_SHADOW, CS42L43_CLASS_D_SHUTDOWN_DONE,
			     CS42L43_CLASS_D_SHUTDOWN_DONE, CS42L43_CLASS_D_POLL_MS,
			     CS42L43_CLASS_D_TIMEOUT_MS, cancel);
	if (first == 0)
		first = error;

	/* The mixers listen to nothing. */
	error = sdw_bus_write32(codec->bus, codec->dev_num, CS42L43_REG_AMP1MIX_INPUT1, CS42L43_MIXER_VOL_0DB);
	if (first == 0)
		first = error;

	error = sdw_bus_write32(codec->bus, codec->dev_num, CS42L43_REG_AMP2MIX_INPUT1, CS42L43_MIXER_VOL_0DB);
	if (first == 0)
		first = error;

	/* Reports the first step that failed, or success. */
	return first;
}

/*
 * Writes what each transmit input of the serial port takes: the playback
 * port's channel, or nothing when silent or when the channel's level is the
 * lowest step.  The caller holds codec_mutex.
 */
static int
cs42l43_asp_sources_write(
	struct cs42l43 *codec,
	unsigned silent,
	uint32_t left,
	uint32_t right)
{
	uint32_t source;
	int error;

	/* The left channel. */
	source = CS42L43_SPEAKER_SRC_LEFT;
	if (silent != 0U || left == CS42L43_VOLUME_LOWEST_CODE)
		source = CS42L43_ASPTX_SRC_NONE;

	error = sdw_bus_write32(codec->bus, codec->dev_num, CS42L43_REG_ASPTX1_INPUT, source);
	if (error != 0)
		return error;

	/* The right channel. */
	source = CS42L43_SPEAKER_SRC_RIGHT;
	if (silent != 0U || right == CS42L43_VOLUME_LOWEST_CODE)
		source = CS42L43_ASPTX_SRC_NONE;

	error = sdw_bus_write32(codec->bus, codec->dev_num, CS42L43_REG_ASPTX2_INPUT, source);
	if (error != 0)
		return error;

	/* Succeeded: the transmit inputs follow the levels. */
	return 0;
}

/*
 * Checks the patch file's header and finds where it is to be written.
 * Nothing is written to the codec.
 */
static int
cs42l43_patch_check(
	const struct ace_fw_image *patch,
	uint32_t *load_address)
{
	const uint8_t *data;
	uint32_t format;
	uint32_t address;
	uint64_t end;

	/* A file that is empty or shorter than its header cannot be used. */
	if (patch->data == NULL || patch->size < CS42L43_PATCH_HEADER_SIZE)
		return EINVAL;

	/* Only the one file format is understood. */
	data = patch->data;
	format = (uint32_t)data[0] | ((uint32_t)data[1] << 8);
	if (format != CS42L43_PATCH_FORMAT)
		return EINVAL;

	/* The load address is the last word of the header. */
	address = (uint32_t)data[CS42L43_PATCH_LOAD_ADDR_OFFSET] |
		  ((uint32_t)data[CS42L43_PATCH_LOAD_ADDR_OFFSET + 1U] << 8) |
		  ((uint32_t)data[CS42L43_PATCH_LOAD_ADDR_OFFSET + 2U] << 16) |
		  ((uint32_t)data[CS42L43_PATCH_LOAD_ADDR_OFFSET + 3U] << 24);

	/* Words are written to word addresses. */
	if ((address & 3U) != 0U)
		return EINVAL;

	/* The whole file must fit below the end of the address space. */
	if (patch->size > CS42L43_ADDRESS_LIMIT)
		return EINVAL;

	end = (uint64_t)address + CS42L43_PATCH_WRITE_OFFSET + (uint64_t)(patch->size / 4U) * 4U;
	if (end > CS42L43_ADDRESS_LIMIT)
		return EINVAL;

	/* Succeeded: the header is sound. */
	*load_address = address;

	return 0;
}

/*
 * Loads the patch file into the processor and waits for it to be applied.
 * The caller holds codec_mutex.
 */
static int
cs42l43_patch_load(
	struct cs42l43 *codec,
	const struct ace_fw_image *patch,
	const struct ace_cancel *cancel)
{
	const uint8_t *data;
	uint32_t load_address;
	uint32_t word;
	size_t words;
	size_t index;
	int stopped;
	int error;

	/* The header is checked before anything is written. */
	error = cs42l43_patch_check(patch, &load_address);
	if (error != 0)
		return error;

	/* The processor learns where the patch starts. */
	error = sdw_bus_write32(codec->bus, codec->dev_num, CS42L43_REG_PATCH_START_ADDR, load_address);
	if (error != 0)
		return error;

	/* The file goes in as little-endian words, a trailing partial word left out. */
	data = patch->data;
	words = patch->size / 4U;
	for (index = 0; index < words; index++) {
		/* A stop request is looked for every so many words. */
		if ((index % CS42L43_PATCH_CANCEL_WORDS) == 0U) {
			stopped = ace_cancel_requested(cancel);
			if (stopped != 0)
				return ECANCELED;
		}

		word = (uint32_t)data[index * 4U] |
		       ((uint32_t)data[index * 4U + 1U] << 8) |
		       ((uint32_t)data[index * 4U + 2U] << 16) |
		       ((uint32_t)data[index * 4U + 3U] << 24);
		error = sdw_bus_write32(codec->bus, codec->dev_num,
					load_address + CS42L43_PATCH_WRITE_OFFSET + (uint32_t)(index * 4U), word);
		if (error != 0)
			return error;
	}

	/* The processor is told to apply the patch: the request is raised and lowered. */
	error = sdw_bus_write32(codec->bus, codec->dev_num, CS42L43_REG_MCU_SW_INTERRUPT, CS42L43_MCU_INTERRUPT_PATCH);
	if (error != 0)
		return error;

	error = sdw_bus_write32(codec->bus, codec->dev_num, CS42L43_REG_MCU_SW_INTERRUPT, 0);
	if (error != 0)
		return error;

	/* Waits for the processor to report the patch applied. */
	error = cs42l43_poll(codec, CS42L43_REG_SOFT_INT_SHADOW, CS42L43_SOFT_INT_PATCH_APPLIED,
			     CS42L43_SOFT_INT_PATCH_APPLIED, CS42L43_MCU_POLL_MS,
			     CS42L43_MCU_UPDATE_TIMEOUT_MS, cancel);
	if (error != 0)
		return error;

	/* Succeeded: the patch is applied. */
	return 0;
}

/*
 * Resets the codec and waits for it to leave the bus and to come back.  The
 * caller holds codec_mutex.
 */
static int
cs42l43_soft_reset(
	struct cs42l43 *codec,
	const struct ace_cancel *cancel)
{
	const struct drv_ace_io *io;
	struct sdw_adr expected;
	struct sdw_devid id;
	uint8_t id_bytes[6];
	uint64_t started;
	uint64_t finished;
	unsigned before;
	unsigned after;
	unsigned dev_num;
	unsigned index;
	int error;

	/* Reads who the codec is, so that the same one is waited for. */
	for (index = 0; index < 6U; index++) {
		error = sdw_bus_read8(codec->bus, codec->dev_num, SDW_PR_DEVID_0 + index, &id_bytes[index]);
		if (error != 0)
			return error;
	}

	error = sdw_devid_decode(id_bytes, &id);
	if (error != 0)
		return error;

	memset(&expected, 0, sizeof(expected));
	expected.version = id.version;
	expected.unique = id.unique;
	expected.manufacturer = id.manufacturer;
	expected.part = id.part;
	expected.class_code = id.class_code;

	/* The codec is about to disappear, which is expected from here on. */
	io = codec->bus->io;
	codec->state = CS42L43_BOOTING_RESET;
	before = sdw_bus_generation(codec->bus, codec->dev_num);
	started = io->now_us(io->context);

	/* The reset write is sent without looking at the answer: there is none. */
	sdw_bus_write32_unchecked(codec->bus, codec->dev_num, CS42L43_REG_SFT_RESET, CS42L43_SFT_RESET_VALUE);

	/* Gives the codec time to start resetting. */
	error = ace_io_sleep_cancel(io, cancel, CS42L43_RESET_DELAY_MS);
	if (error != 0)
		return error;

	/* Waits for the codec to leave the bus. */
	error = sdw_bus_wait_status(codec->bus, codec->dev_num, SDW_DEV_ABSENT, CS42L43_DETACH_TIMEOUT_MS, cancel);
	if (error != 0)
		return error;

	/* Waits for it to attach again and gives it its number. */
	dev_num = 0;
	error = sdw_bus_enumerate(codec->bus, &expected, CS42L43_ATTACH_TIMEOUT_MS, cancel, &dev_num);
	if (error != 0)
		return error;

	codec->dev_num = dev_num;
	after = sdw_bus_generation(codec->bus, dev_num);

	/* Reads are not allowed until the oscillator divider is set. */
	error = sdw_bus_write32(codec->bus, dev_num, CS42L43_REG_OSC_DIV_SEL, CS42L43_OSC_DIV2_EN);
	if (error != 0)
		return error;

	/* The reset stopped the clock, so no reference is valid any more. */
	cs42l43_forget_references(codec);
	codec->state = CS42L43_BOOTING;

	finished = io->now_us(io->context);
	kern_logf_debug(KERN_LOG_CLASS_AUDIO,
		"cs42l43: soft reset gen %u -> %u in %u ms\n", before, after,
		(unsigned)((finished - started) / 1000U));

	/* Succeeded: the codec is back. */
	return 0;
}

/*
 * Reads what the boot decision needs to know about the processor.  The
 * caller holds codec_mutex.
 */
static int
cs42l43_observe(
	struct cs42l43 *codec,
	struct cs42l43_boot_state *state)
{
	uint32_t word;
	int error;

	/* Reading the software interrupt status clears the bits left from before. */
	error = sdw_bus_read32(codec->bus, codec->dev_num, CS42L43_REG_SOFT_INT, &word);
	if (error != 0)
		return error;

	/* The boot stage. */
	memset(state, 0, sizeof(*state));
	error = sdw_bus_read32(codec->bus, codec->dev_num, CS42L43_REG_BOOT_STATUS, &word);
	if (error != 0)
		return error;

	state->status = word;

	/* The processor's firmware and BIOS revisions. */
	error = sdw_bus_read32(codec->bus, codec->dev_num, CS42L43_REG_MCU_SW_REV, &word);
	if (error != 0)
		return error;

	state->mcu_rev = cs42l43_firmware_rev(word);
	state->bios_rev = cs42l43_bios_rev(word);

	/* The hardware lock. */
	error = sdw_bus_read32(codec->bus, codec->dev_num, CS42L43_REG_BOOT_CONTROL, &word);
	if (error != 0)
		return error;

	state->hw_lock = 0;
	if ((word & CS42L43_BOOT_CONTROL_HW_LOCK) != 0U)
		state->hw_lock = 1;

	/* Succeeded: the processor's state is known. */
	return 0;
}

/*
 * Releases a patched processor from its second boot stage and waits for the
 * third.  The caller holds codec_mutex.
 */
static int
cs42l43_boot_release(
	struct cs42l43 *codec,
	unsigned shadow,
	const struct ace_cancel *cancel)
{
	uint32_t address;
	int error;

	/* A processor that needs the shadow registers has its request there. */
	address = CS42L43_REG_NEED_CONFIGS;
	if (shadow != 0U)
		address = CS42L43_REG_SHADOW_NEED_CONFIGS;

	/* No configuration is needed, so the processor goes on. */
	error = sdw_bus_write32(codec->bus, codec->dev_num, address, 0);
	if (error != 0)
		return error;

	/* Waits for the third stage. */
	error = cs42l43_poll(codec, CS42L43_REG_BOOT_STATUS, 0xFFFFFFFFU, CS42L43_BOOT_STAGE3,
			     CS42L43_MCU_POLL_MS, CS42L43_MCU_CMD_TIMEOUT_MS, cancel);
	if (error != 0)
		return error;

	/* Succeeded: the processor is in its third stage. */
	return 0;
}

/*
 * Hands the processor over to the host and resets the codec to clear the
 * registers the processor left.  The caller holds codec_mutex.
 */
static int
cs42l43_boot_disable(
	struct cs42l43 *codec,
	const struct ace_cancel *cancel)
{
	int error;

	/* The processor is told to leave the registers to the host. */
	error = sdw_bus_write32(codec->bus, codec->dev_num, CS42L43_REG_MM_MCU_CFG, CS42L43_MM_MCU_CFG_DISABLE);
	if (error != 0)
		return error;

	error = sdw_bus_write32(codec->bus, codec->dev_num, CS42L43_REG_MM_CTRL_SELECTION, CS42L43_MM_CTRL_MCU_SEL);
	if (error != 0)
		return error;

	/* The request is raised and lowered. */
	error = sdw_bus_write32(codec->bus, codec->dev_num, CS42L43_REG_MCU_SW_INTERRUPT, CS42L43_MCU_INTERRUPT_CONTROL);
	if (error != 0)
		return error;

	error = sdw_bus_write32(codec->bus, codec->dev_num, CS42L43_REG_MCU_SW_INTERRUPT, 0);
	if (error != 0)
		return error;

	/* Waits for the processor to report the request applied. */
	error = cs42l43_poll(codec, CS42L43_REG_SOFT_INT_SHADOW, CS42L43_SOFT_INT_CONTROL_APPLIED,
			     CS42L43_SOFT_INT_CONTROL_APPLIED, CS42L43_MCU_POLL_MS,
			     CS42L43_MCU_CMD_TIMEOUT_MS, cancel);
	if (error != 0)
		return error;

	/* The reset clears whatever the processor left behind. */
	error = cs42l43_soft_reset(codec, cancel);
	if (error != 0)
		return error;

	/* Succeeded: the host has the codec. */
	return 0;
}

/*
 * Sends an unpatched processor back to its second boot stage, where a patch
 * can be loaded, by resetting the codec.  The caller holds codec_mutex.
 */
static int
cs42l43_boot_request(
	struct cs42l43 *codec,
	const struct ace_cancel *cancel)
{
	int error;

	/* The processor finds a configuration missing and waits in its second stage. */
	error = sdw_bus_write32(codec->bus, codec->dev_num, CS42L43_REG_FW_NEED_CONFIGS, CS42L43_FW_PATCH_NEED_CFG);
	if (error != 0)
		return error;

	error = sdw_bus_write32(codec->bus, codec->dev_num, CS42L43_REG_FW_HAVE_CONFIGS, 0);
	if (error != 0)
		return error;

	/* The reset starts the processor again. */
	error = cs42l43_soft_reset(codec, cancel);
	if (error != 0)
		return error;

	/* Succeeded: the processor is starting again. */
	return 0;
}

/*
 * Starts the headset microphone's bias and waits for it to ramp up.  The
 * bias of a type detect leaves the automatic sense and clamp off.  The bias
 * counts as on from the first write, so a failure part-way still gets it
 * stopped.  The caller holds codec_mutex.
 *
 * Procedure referenced: Linux 7.1 sound/soc/codecs/cs42l43-jack.c
 * (cs42l43_start_hs_bias).
 */
static int
cs42l43_hs_bias_start(
	struct cs42l43 *codec,
	int type_detect)
{
	int error;

	codec->hs_bias = 1;

	/* The clamp on the bias pin is released. */
	error = cs42l43_update(codec, CS42L43_REG_HS2, CS42L43_HS2_CLAMP_DISABLE, CS42L43_HS2_CLAMP_DISABLE);
	if (error != 0)
		return error;

	/* A bias that stays on is watched by the sense and clamp control. */
	if (type_detect == 0) {
		error = cs42l43_update(codec, CS42L43_REG_AUTOCONTROL, CS42L43_AUTO_SENSE_EN | CS42L43_AUTO_CLAMP_EN,
				       CS42L43_AUTO_SENSE_EN | CS42L43_AUTO_CLAMP_EN);
		if (error != 0)
			return error;
	}

	/* The bias comes on and ramps up. */
	error = cs42l43_update(codec, CS42L43_REG_MIC_DETECT_CTRL1, CS42L43_MIC_BIAS_MASK, CS42L43_MIC_BIAS_ON);
	if (error != 0)
		return error;

	error = ace_io_sleep_cancel(codec->bus->io, NULL, CS42L43_JACK_BIAS_RAMP_MS);
	if (error != 0)
		return error;

	/* Succeeded: the bias runs. */
	return 0;
}

/*
 * Stops the headset microphone's bias.  Every step is tried and the first
 * failure is reported.  The caller holds codec_mutex.
 *
 * Procedure referenced: Linux 7.1 sound/soc/codecs/cs42l43-jack.c
 * (cs42l43_stop_hs_bias).
 */
static int
cs42l43_hs_bias_stop(
	struct cs42l43 *codec)
{
	int first;
	int error;

	/* The bias goes off, the clamp comes back and the automatic control rests. */
	first = cs42l43_update(codec, CS42L43_REG_MIC_DETECT_CTRL1, CS42L43_MIC_BIAS_MASK, CS42L43_MIC_BIAS_OFF);

	error = cs42l43_update(codec, CS42L43_REG_HS2, CS42L43_HS2_CLAMP_DISABLE, 0);
	if (first == 0)
		first = error;

	error = cs42l43_update(codec, CS42L43_REG_AUTOCONTROL, CS42L43_AUTO_SENSE_EN | CS42L43_AUTO_CLAMP_EN, 0);
	if (first == 0)
		first = error;

	/* The bias is off from now, whatever the writes report. */
	codec->hs_bias = 0;

	/* Reports the first write that failed, or success. */
	return first;
}

/*
 * Sets up the jack detection: the detect timing and the automatic control,
 * which are fields of registers that hold more, then the plain writes of the
 * table.  The caller holds codec_mutex.
 *
 * Procedure referenced: Linux 7.1 sound/soc/codecs/cs42l43-jack.c
 * (cs42l43_set_jack).
 */
static int
cs42l43_jack_config(
	struct cs42l43 *codec)
{
	struct sdw_seq_step steps[CS42L43_SEQ_MAX];
	unsigned count;
	int error;

	/* The bias ramp, the detect mode and the detect time. */
	error = cs42l43_update(codec, CS42L43_REG_HS2,
			       CS42L43_HS2_RAMP_MASK | CS42L43_HS2_MODE_MASK | CS42L43_HS2_TIME_MASK,
			       CS42L43_HS2_RAMP_170MS | CS42L43_HS2_MODE_IDLE | CS42L43_HS2_TIME_50MS);
	if (error != 0)
		return error;

	/* The tip pin's detect mode, the button mute and the sense trip. */
	error = cs42l43_update(codec, CS42L43_REG_AUTOCONTROL,
			       CS42L43_AUTO_JACKDET_MASK | CS42L43_AUTO_ADCMUTE_DISABLE | CS42L43_AUTO_TRIP_MASK,
			       CS42L43_AUTO_JACKDET_PULLUP | CS42L43_AUTO_ADCMUTE_DISABLE);
	if (error != 0)
		return error;

	/* The codec's interrupt is let through to the bus. */
	error = sdw_bus_write8(codec->bus, codec->dev_num, CS42L43_REG_GEN_INT_MASK_1, CS42L43_GEN_INT_BIT);
	if (error != 0)
		return error;

	/* The plain writes come as one table. */
	count = 0;
	error = cs42l43_seq_jack_init(steps, CS42L43_SEQ_MAX, &count);
	if (error != 0)
		return error;

	error = sdw_bus_write_seq(codec->bus, codec->dev_num, steps, count);
	if (error != 0)
		return error;

	/* Succeeded: the jack detection is set up. */
	return 0;
}

/*
 * Puts the jack's pins back to rest after a plug left: the bias off and the
 * stereo microphone pins, the converter's wide swing and the detect mode as
 * they are with nothing plugged in.  Every step is tried and the first
 * failure is reported.  The caller holds codec_mutex.
 *
 * Procedure referenced: Linux 7.1 sound/soc/codecs/cs42l43-jack.c
 * (cs42l43_clear_jack).
 */
static int
cs42l43_jack_clear(
	struct cs42l43 *codec)
{
	int first;
	int error;

	first = cs42l43_hs_bias_stop(codec);

	error = cs42l43_update(codec, CS42L43_REG_ADC_B_CTRL1, CS42L43_ADC_WIDESWING, 0);
	if (first == 0)
		first = error;

	error = cs42l43_update(codec, CS42L43_REG_ADC_B_CTRL2, CS42L43_ADC_WIDESWING, 0);
	if (first == 0)
		first = error;

	error = cs42l43_update(codec, CS42L43_REG_STEREO_MIC_CTRL, CS42L43_STEREO_CONFIG_MASK, 0);
	if (first == 0)
		first = error;

	error = cs42l43_update(codec, CS42L43_REG_STEREO_MIC_CLAMP, CS42L43_SMIC_CLAMP_FRC, CS42L43_SMIC_CLAMP_FRC);
	if (first == 0)
		first = error;

	error = cs42l43_update(codec, CS42L43_REG_HS2, CS42L43_HS2_MODE_MASK | CS42L43_HS2_MANUAL_MASK,
			       CS42L43_HS2_MODE_IDLE);
	if (first == 0)
		first = error;

	/* Reports the first write that failed, or success. */
	return first;
}

/*
 * Reads whether the tip contact says a plug is in: both of its debounced
 * bits are set.  The caller holds codec_mutex.
 */
static int
cs42l43_jack_present(
	struct cs42l43 *codec,
	int *present)
{
	uint32_t word;
	int error;

	error = sdw_bus_read32(codec->bus, codec->dev_num, CS42L43_REG_TIP_RING_STATUS, &word);
	if (error != 0)
		return error;

	/* Both the plug and the unplug bit of the tip are set while it is plugged. */
	*present = 0;
	if (((word >> CS42L43_TIP_STATUS_SHIFT) & CS42L43_TIP_STATUS_MASK) == CS42L43_TIP_PRESENT)
		*present = 1;

	/* Succeeded: the tip is read. */
	return 0;
}

/*
 * Takes the clock reference of the jack detection.  The caller holds
 * codec_mutex.
 */
static int
cs42l43_jack_clock_hold(
	struct cs42l43 *codec)
{
	int error;

	/* A reference already held is enough. */
	if (codec->jack_pll != 0U)
		return 0;

	/* The first holder starts the clock. */
	if (codec->pll_refs == 0U) {
		error = cs42l43_pll_start(codec, NULL);
		if (error != 0)
			return cs42l43_clock_error(error);
	}

	/* The count rises only once the clock is running. */
	codec->pll_refs++;
	codec->jack_pll = 1;

	/* Succeeded: the clock runs. */
	return 0;
}

/*
 * Drops the clock reference of the jack detection, stopping the clock at the
 * last one.  The caller holds codec_mutex.
 */
static void
cs42l43_jack_clock_release(
	struct cs42l43 *codec)
{
	int error;

	/* Nothing is held. */
	if (codec->jack_pll == 0U)
		return;

	/* The count falls whatever the registers say. */
	codec->jack_pll = 0;
	if (codec->pll_refs != 0U)
		codec->pll_refs--;

	/* The last holder stops the clock, as far as the codec answers. */
	if (codec->pll_refs == 0U) {
		error = cs42l43_pll_stop(codec);
		if (error != 0)
			kern_logf("cs42l43: clock stop failed: %d\n", error);
	}
}

/*
 * Detects what is plugged in: runs the codec's headset type detect and, for
 * a plug with a microphone, leaves the bias on.  The clock must run and the
 * caller holds codec_mutex.
 *
 * Procedure referenced: Linux 7.1 sound/soc/codecs/cs42l43-jack.c
 * (cs42l43_run_type_detect; the load detect and the buttons are not done).
 */
static int
cs42l43_jack_type(
	struct cs42l43 *codec,
	enum cs42l43_jack *jack)
{
	uint32_t word;
	uint32_t type;
	int present;
	int detect_error;
	int first;
	int error;

	/* Reading the status clears a detect report left from before. */
	error = sdw_bus_read32(codec->bus, codec->dev_num, CS42L43_REG_MSM_INT, &word);
	if (error != 0)
		return error;

	/* The detect runs on a bias without the automatic clamp, in its own mode. */
	detect_error = cs42l43_update(codec, CS42L43_REG_STEREO_MIC_CLAMP, CS42L43_SMIC_CLAMP_FRC_VAL,
				      CS42L43_SMIC_CLAMP_FRC_VAL);
	if (detect_error == 0)
		detect_error = cs42l43_hs_bias_start(codec, 1);

	if (detect_error == 0)
		detect_error = cs42l43_update(codec, CS42L43_REG_HS2, CS42L43_HS2_MODE_MASK, CS42L43_HS2_MODE_DETECT);

	/* Waits for the detect to report its end. */
	if (detect_error == 0)
		detect_error = cs42l43_poll(codec, CS42L43_REG_MSM_INT_SHADOW, CS42L43_MSM_HSDET_DONE,
					    CS42L43_MSM_HSDET_DONE, CS42L43_JACK_POLL_MS,
					    CS42L43_JACK_DETECT_TIMEOUT_MS, NULL);

	/* The mode, the bias and the pins are put back whether or not the detect finished. */
	first = cs42l43_update(codec, CS42L43_REG_HS2, CS42L43_HS2_MODE_MASK, CS42L43_HS2_MODE_IDLE);

	error = cs42l43_hs_bias_stop(codec);
	if (first == 0)
		first = error;

	error = cs42l43_update(codec, CS42L43_REG_STEREO_MIC_CLAMP, CS42L43_SMIC_CLAMP_FRC_VAL, 0);
	if (first == 0)
		first = error;

	if (detect_error != 0)
		return detect_error;

	if (first != 0)
		return first;

	/* The type is read from the status. */
	error = sdw_bus_read32(codec->bus, codec->dev_num, CS42L43_REG_HS_STAT, &word);
	if (error != 0)
		return error;

	type = word & CS42L43_HS_STAT_TYPE_MASK;

	/* A plug that left while it was detected is no plug. */
	error = cs42l43_jack_present(codec, &present);
	if (error != 0)
		return error;

	if (present == 0) {
		error = cs42l43_jack_clear(codec);
		if (error != 0)
			return error;

		/* Succeeded: nothing is plugged in any more. */
		*jack = CS42L43_PLUG_NONE;

		return 0;
	}

	/* A headset in either wiring has a microphone, whose bias stays on. */
	if (type == CS42L43_HS_TYPE_CTIA || type == CS42L43_HS_TYPE_OMTP || type == CS42L43_HS_TYPE_HEADSET) {
		error = cs42l43_hs_bias_start(codec, 0);
		if (error != 0)
			return error;

		*jack = CS42L43_PLUG_HEADSET;
		kern_logf_debug(KERN_LOG_CLASS_AUDIO, "cs42l43: jack headset type %u\n", type);

		return 0;
	}

	/* A plug of three poles is a headphone, and an open circuit is no plug. */
	if (type == CS42L43_HS_TYPE_3POLE) {
		*jack = CS42L43_PLUG_HEADPHONE;
		kern_logf_debug(KERN_LOG_CLASS_AUDIO, "cs42l43: jack headphone type %u\n", type);

		return 0;
	}

	*jack = CS42L43_PLUG_NONE;
	kern_logf_debug(KERN_LOG_CLASS_AUDIO, "cs42l43: jack none type %u\n", type);

	/* Succeeded: the plug is known. */
	return 0;
}

/*
 * Writes the register patch that follows a reset.  The caller holds
 * codec_mutex.
 */
static int
cs42l43_register_patch(
	struct cs42l43 *codec)
{
	struct sdw_seq_step steps[CS42L43_SEQ_MAX];
	unsigned count;
	int error;

	/* The table is built first. */
	count = 0;
	error = cs42l43_seq_patch(steps, CS42L43_SEQ_MAX, &count);
	if (error != 0)
		return error;

	/* The registers are written back to back. */
	error = sdw_bus_write_seq(codec->bus, codec->dev_num, steps, count);
	if (error != 0)
		return error;

	/* Succeeded: the patch is in. */
	return 0;
}

/*
 * Runs the boot procedure: up to a few rounds of looking at the processor
 * and doing what it needs, then the register patch.  The caller holds
 * codec_mutex.
 */
static int
cs42l43_boot_run(
	struct cs42l43 *codec,
	const struct ace_fw_image *patch,
	const struct ace_cancel *cancel)
{
	struct cs42l43_boot_state state;
	struct cs42l43_boot_step step;
	uint32_t relid;
	unsigned attempt;
	int stopped;
	int error;

	/* A reset indicator of 0 shows that the chip was reset since the last patch. */
	error = sdw_bus_read32(codec->bus, codec->dev_num, CS42L43_REG_RELID, &relid);
	if (error != 0)
		return error;

	if (relid == 0U)
		cs42l43_forget_references(codec);

	for (attempt = 0; attempt < CS42L43_MCU_UPDATE_RETRIES; attempt++) {
		/* A stop request ends the boot between two rounds. */
		stopped = ace_cancel_requested(cancel);
		if (stopped != 0)
			return ECANCELED;

		/* Looks at the processor and decides. */
		error = cs42l43_observe(codec, &state);
		if (error != 0)
			return error;

		error = cs42l43_boot_decide(&state, &step);
		if (error != 0)
			return error;

		/* A finished processor takes the register patch and the boot is over. */
		if (step.action == CS42L43_BOOT_ACTION_DONE) {
			error = cs42l43_register_patch(codec);
			if (error != 0)
				return error;

			/* The jack detection is set up and its interrupts are let through. */
			error = cs42l43_jack_config(codec);
			if (error != 0)
				return error;

			/* Succeeded: the codec is booted. */
			return 0;
		}

		/* The patch file is loaded when the processor asks for it. */
		if (step.action == CS42L43_BOOT_ACTION_LOAD_PATCH) {
			if (patch == NULL)
				return ENOENT;

			error = cs42l43_patch_load(codec, patch, cancel);
		} else if (step.action == CS42L43_BOOT_ACTION_RELEASE) {
			error = cs42l43_boot_release(codec, step.shadow, cancel);
		} else if (step.action == CS42L43_BOOT_ACTION_DISABLE) {
			error = cs42l43_boot_disable(codec, cancel);
		} else {
			error = cs42l43_boot_request(codec, cancel);
		}

		if (error != 0)
			return error;
	}

	/* The processor did not reach its last stage in the rounds allowed. */
	kern_logf("cs42l43: boot did not finish in %u rounds\n", CS42L43_MCU_UPDATE_RETRIES);

	return ETIMEDOUT;
}
