/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CS35L56 amplifier of the Intel ACE audio driver.
 *
 * The amplifier's control port is the codec's SPI master.  A register access
 * is one SPI frame: a 32-bit big-endian address, whose top bit marks a read,
 * 16 bits of padding and then the 32-bit big-endian value; a read sends the
 * address and the padding and receives the value.  A write of several
 * consecutive words is one frame with the address of the first.
 *
 * Procedure referenced: Linux 7.1 sound/soc/codecs/cs35l56-shared.c
 * (cs35l56_hw_init, cs35l56_issue_wake_event, cs35l56_wait_for_firmware_boot,
 * cs35l56_read_prot_status, cs35l56_spi_system_reset, cs35l56_regmap_spi,
 * cs35l56_mbox_send, cs35l56_firmware_shutdown, cs35l56_set_patch,
 * cs35l56_set_asp_patch, cs35l56_read_silicon_uid,
 * cs35l56_runtime_suspend_common), sound/soc/codecs/cs35l56.c (cs35l56_init,
 * cs35l56_patch, cs35l56_reinit_patch, cs35l56_play_event,
 * cs35l56_asp_dai_set_fmt, cs35l56_asp_dai_set_tdm_slot,
 * cs35l56_asp_dai_hw_params), sound/soc/sdw_utils/soc_sdw_bridge_cs35l56.c
 * (the serial port's slot layout) and include/sound/cs35l56.h
 * (cs35l56_spi_payload).
 */

#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/kmem.h>
#include <uapi/errno.h>

#include "ace-fn.h"
#include "ace-internal.h"
#include "cs35l56-fn.h"
#include "cs42l43-fn.h"
#include "cs35l56-regs.h"
#include "cs35l56-regs-tx.h"
#include "cs35l56-wmfw.h"
#include "cs35l56.h"

/*
 * The bytes of an SPI frame: the address, the padding and the value.
 */
#define AMP_FRAME_ADDRESS_BYTES	4U
#define AMP_FRAME_PAD_BYTES	2U
#define AMP_FRAME_VALUE_BYTES	4U
#define AMP_FRAME_HEADER_BYTES	(AMP_FRAME_ADDRESS_BYTES + AMP_FRAME_PAD_BYTES)
#define AMP_FRAME_WRITE_BYTES	(AMP_FRAME_HEADER_BYTES + AMP_FRAME_VALUE_BYTES)

/* The scratch buffer of a download: one frame header and the most data of a transfer. */
#define AMP_SCRATCH_BYTES	(AMP_FRAME_HEADER_BYTES + CS35L56_TRANSFER_BYTES)

/* The top bit of the address of a frame marks a read. */
#define AMP_FRAME_READ_FLAG	0x80000000U

/* The number of the first transfers of a download whose duration is logged. */
#define AMP_XFER_LOG_COUNT	4U

/* The most unplaced tuning blocks that are logged in one download. */
#define AMP_UNPLACED_LOG_MAX	4U

/* The conditions a poll waits for. */
enum amp_poll_kind {
	AMP_POLL_BOOT_DONE,
	AMP_POLL_MAILBOX_ANSWER,
	AMP_POLL_ZERO,
	AMP_POLL_SHUTDOWN,
	AMP_POLL_PS3
};

/* A register and the value a table writes into it. */
struct amp_register_value {
	uint32_t address;
	uint32_t value;
};

/*
 * What a download of an image needs while the parser walks it: the amplifier,
 * the buffer a transfer is built in, the stop port, the algorithms of the
 * running firmware, and counters.  It lives on the stack of fw_apply.
 */
struct amp_download {
	struct cs35l56 *amp;
	uint8_t *scratch;
	const struct ace_cancel *cancel;
	const struct cs35l56_alg *algs;
	uint32_t alg_count;
	unsigned transfers;
	unsigned unplaced;
};

/*
 * The registers that the firmware may have left at other than their defaults
 * and that a reset leaves alone or sets to others, written after every reset.
 * The rendering levels are not reset by a soft reset, so they are written to
 * the defaults.
 *
 * Value(s) referenced: Linux 7.1 sound/soc/codecs/cs35l56-shared.c
 * (cs35l56_patch, cs35l56_patch_fw).
 */
static const struct amp_register_value amp_patch_table[] = {
	{ CS35L56_REG_SWIRE_DP3_CH1_INPUT, CS35L56_SWIRE_DP3_CH1_DEFAULT },
	{ CS35L56_REG_SWIRE_DP3_CH2_INPUT, CS35L56_SWIRE_DP3_CH2_DEFAULT },
	{ CS35L56_REG_SWIRE_DP3_CH3_INPUT, CS35L56_SWIRE_DP3_CH3_DEFAULT },
	{ CS35L56_REG_SWIRE_DP3_CH4_INPUT, CS35L56_SWIRE_DP3_CH4_DEFAULT },
	{ CS35L56_REG_IRQ1_MASK_18, CS35L56_IRQ1_MASK_18_VALUE },
	{ CS35L56_REG_MAIN_RENDER_USER_MUTE, 0 },
	{ CS35L56_REG_MAIN_RENDER_USER_VOLUME, 0 },
	{ CS35L56_REG_MAIN_POSTURE_NUMBER, 0 }
};

/*
 * The serial port of this wiring: the defaults the firmware may have changed,
 * with the values of the wiring (3.072 MHz bit clock, four 16-bit slots, I2S
 * with both clocks inverted, the receive channels in slots 0 and 1, a 16-bit
 * receive word, and a data output that is high impedance when idle) in place
 * of the defaults they replace.
 *
 * Value(s) referenced: Linux 7.1 sound/soc/codecs/cs35l56-shared.c
 * (cs35l56_asp_patch), sound/soc/codecs/cs35l56.c
 * (cs35l56_asp_dai_set_fmt, cs35l56_asp_dai_set_tdm_slot,
 * cs35l56_asp_dai_hw_params) and include/sound/cs35l56.h (the ASP1 fields).
 */
static const struct amp_register_value amp_asp_table[] = {
	{ CS35L56_REG_ASP1_ENABLES1, 0 },
	{ CS35L56_REG_ASP1_CONTROL1, CS35L56_ASP1_CONTROL1_VALUE },
	{ CS35L56_REG_ASP1_CONTROL2, CS35L56_ASP1_CONTROL2_VALUE },
	{ CS35L56_REG_ASP1_CONTROL3, CS35L56_ASP1_CONTROL3_VALUE },
	{ CS35L56_REG_ASP1_FRAME_CONTROL1, CS35L56_ASP1_FRAME_CONTROL1_VALUE },
	{ CS35L56_REG_ASP1_FRAME_CONTROL5, CS35L56_ASP1_FRAME_CONTROL5_VALUE },
	{ CS35L56_REG_ASP1_DATA_CONTROL1, CS35L56_ASP1_DATA_CONTROL1_VALUE },
	{ CS35L56_REG_ASP1_DATA_CONTROL5, CS35L56_ASP1_DATA_CONTROL5_VALUE },
	{ CS35L56_REG_ASP1TX1_INPUT, 0 },
	{ CS35L56_REG_ASP1TX2_INPUT, 0 },
	{ CS35L56_REG_ASP1TX3_INPUT, 0 },
	{ CS35L56_REG_ASP1TX4_INPUT, 0 }
};

/* Forward declarations of the static functions. */
static int amp_read_locked(struct cs35l56 *amp, uint32_t address, uint32_t *value);
static int amp_write_locked(struct cs35l56 *amp, uint32_t address, uint32_t value);
static int amp_read(struct cs35l56 *amp, uint32_t address, uint32_t *value);
static int amp_write(struct cs35l56 *amp, uint32_t address, uint32_t value);
static int amp_read_block(struct cs35l56 *amp, uint32_t address, uint8_t *data, size_t length);
static int amp_write_block(struct cs35l56 *amp, uint32_t address, const uint8_t *data, size_t length, uint8_t *scratch);
static int amp_poll(struct cs35l56 *amp, uint32_t address, enum amp_poll_kind kind, unsigned poll_us, unsigned timeout_us, const struct ace_cancel *cancel, int bus_held);
static int amp_poll_matches(enum amp_poll_kind kind, uint32_t value);
static int amp_mbox_send(struct cs35l56 *amp, uint32_t command, const struct ace_cancel *cancel, int bus_held);
static int amp_soft_reset(struct cs35l56 *amp, const struct ace_cancel *cancel);
static int amp_after_reset(struct cs35l56 *amp, const struct ace_cancel *cancel);
static int amp_write_irq_masks(struct cs35l56 *amp);
static int amp_write_table(struct cs35l56 *amp, const struct amp_register_value *table, unsigned count);
static int amp_asp_setup(struct cs35l56 *amp);
static uint32_t amp_asp_tx_enable(const struct cs35l56 *amp);
static int amp_read_protection(struct cs35l56 *amp, unsigned *fw_missing, uint32_t *fw_ver);
static int amp_download_write(struct amp_download *download, uint32_t address, const uint8_t *data, size_t length);
static int amp_visit_region(void *arg, uint32_t address, const uint8_t *data, size_t length);
static int amp_visit_block(void *arg, uint32_t type, uint32_t algorithm, uint32_t offset, const uint8_t *data, size_t length);
static int amp_visit_validate_region(void *arg, uint32_t address, const uint8_t *data, size_t length);
static int amp_visit_validate_block(void *arg, uint32_t type, uint32_t algorithm, uint32_t offset, const uint8_t *data, size_t length);
static int amp_read_algs(struct cs35l56 *amp, uint8_t *scratch, struct cs35l56_alg **algs, uint32_t *count, const struct ace_cancel *cancel);
static int amp_fail(struct cs35l56 *amp, int error);
static void amp_log_applied(struct cs35l56 *amp, const char *how, uint64_t started);
static uint32_t amp_volume_word(int quarter_db);
static void amp_select_table(struct cs35l56 *amp, uint32_t revid, struct cs35l56_identity *identity);
static int amp_read_tail(struct cs35l56 *amp, struct cs35l56_identity *identity);
static void amp_wake(struct cs35l56 *amp);
static void amp_pause_us(struct cs35l56 *amp, unsigned microseconds);
static uint64_t amp_now_us(const struct cs35l56 *amp);
static const char *amp_cs_name(const struct cs35l56 *amp);
static const char *amp_state_name(enum cs35l56_state state);

/*
 * Binds the amplifier to its codec and chip select.
 */
void
cs35l56_bind(
	struct cs35l56 *amp,
	struct cs42l43 *codec,
	unsigned index,
	unsigned cs,
	struct mutex *amp_mutex)
{
	/* Remembers where the amplifier is: the codec's own SPI master carries its frames. */
	amp->codec = codec;
	amp->ctrl = &cs42l43_spi_ctrl_bus;
	amp->ctrl_ctx = codec;

	/* Remembers which side it is and which lock guards it. */
	amp->index = index;
	amp->cs = cs;
	amp->amp_mutex = amp_mutex;

	/* Nothing is known of the silicon yet. */
	amp->state = CS35L56_ABSENT;
	amp->halo_state_reg = 0;
	amp->pm_state_reg = 0;
	amp->fw_kind = CS35L56_FW_NONE;
	amp->irq_mask_1 = CS35L56_IRQ1_MASK_ALL;
	amp->irq_mask_8 = CS35L56_IRQ1_MASK_ALL;
	amp->volume = CS35L56_VOLUME_MAX_QUARTER_DB;
}

/*
 * Binds the amplifier to a control bus and a chip select.
 */
void
cs35l56_bind_ctrl(
	struct cs35l56 *amp,
	const struct ace_ctrl_bus *bus,
	unsigned index,
	unsigned cs,
	struct mutex *amp_mutex)
{
	/* Remembers where the amplifier is: the bus's own hooks carry its frames. */
	amp->codec = NULL;
	amp->ctrl = bus;
	amp->ctrl_ctx = bus->context;

	/* Remembers which side it is and which lock guards it. */
	amp->index = index;
	amp->cs = cs;
	amp->amp_mutex = amp_mutex;

	/* Nothing is known of the silicon yet. */
	amp->state = CS35L56_ABSENT;
	amp->halo_state_reg = 0;
	amp->pm_state_reg = 0;
	amp->fw_kind = CS35L56_FW_NONE;
	amp->irq_mask_1 = CS35L56_IRQ1_MASK_ALL;
	amp->irq_mask_8 = CS35L56_IRQ1_MASK_ALL;
	amp->volume = CS35L56_VOLUME_MAX_QUARTER_DB;
}

/*
 * Reads the identity of the amplifier without changing it.
 */
int
cs35l56_identify(
	struct cs35l56 *amp,
	struct cs35l56_identity *identity)
{
	uint32_t revid;
	int error;

	/* Refuses missing arguments and an amplifier that was never bound. */
	if (amp == NULL || identity == NULL || amp->ctrl == NULL || amp->amp_mutex == NULL)
		return EINVAL;

	/* The caller keeps the amplifiers one at a time. */
	ACE_ASSERT_HELD(amp->amp_mutex);

	/* The amplifier may be asleep: two reads wake it and give its port time. */
	amp_wake(amp);

	/* The revision decides where the firmware's status words are. */
	error = amp_read(amp, CS35L56_REG_REVID, &revid);
	if (error != 0)
		return error;

	amp_select_table(amp, revid, identity);

	/* The firmware's boot has to be over before the rest is read. */
	error = amp_poll(amp, amp->halo_state_reg, AMP_POLL_BOOT_DONE,
			 CS35L56_BOOT_POLL_US, CS35L56_BOOT_TIMEOUT_US, NULL, 0);
	if (error != 0) {
		kern_logf("cs35l56: amp %u firmware boot not done: %d\n", amp->index, error);

		return error;
	}

	/* Reads the device id, the secured flag, the OTP id and the firmware state. */
	error = amp_read_tail(amp, identity);
	if (error != 0)
		return error;

	/* Reports what was found, before any reset. */
	kern_logf_debug(KERN_LOG_CLASS_AUDIO, "cs35l56: amp %u cs %s devid %#x rev %#x otp %#x secured %s fw %#x missing %u\n",
		  amp->index, amp_cs_name(amp), (unsigned)identity->devid,
		  (unsigned)identity->revid, (unsigned)identity->otpid,
		  identity->secured != 0U ? "yes" : "no", (unsigned)identity->fw_ver,
		  identity->fw_missing);

	/* Succeeded: the amplifier is identified. */
	amp->state = CS35L56_IDENTIFIED;

	return 0;
}

/*
 * Resets the amplifier and reads its identity again, to learn what its
 * firmware state is after a reset.
 */
int
cs35l56_probe_reset(
	struct cs35l56 *amp,
	struct cs35l56_identity *after)
{
	uint32_t revid;
	int error;

	/* Refuses missing arguments and an amplifier that was never bound. */
	if (amp == NULL || after == NULL || amp->ctrl == NULL || amp->amp_mutex == NULL)
		return EINVAL;

	/* The caller keeps the amplifiers one at a time. */
	ACE_ASSERT_HELD(amp->amp_mutex);

	/* The status words are known only after identification. */
	if (amp->halo_state_reg == 0U)
		return EINVAL;

	/* Resets with no other transfer in between and waits for the mailbox to answer. */
	error = amp_soft_reset(amp, NULL);
	if (error != 0)
		return error;

	/* Only then is the firmware's boot state worth reading. */
	error = amp_poll(amp, amp->halo_state_reg, AMP_POLL_BOOT_DONE,
			 CS35L56_BOOT_POLL_US, CS35L56_BOOT_TIMEOUT_US, NULL, 0);
	if (error != 0) {
		kern_logf("cs35l56: amp %u firmware boot not done after reset: %d\n", amp->index, error);

		return error;
	}

	/* Reads the revision again, so the result describes the same silicon. */
	error = amp_read(amp, CS35L56_REG_REVID, &revid);
	if (error != 0)
		return error;

	after->revid = revid & CS35L56_REVID_MASK;
	after->b2_table = 0;
	if (amp->halo_state_reg == CS35L56_B2_REG_HALO_STATE)
		after->b2_table = 1;

	/* Reads what the firmware says now. */
	error = amp_read_tail(amp, after);
	if (error != 0)
		return error;

	amp->state = CS35L56_IDENTIFIED;

	/* Reports the state after the reset, which is what decides the firmware's path. */
	kern_logf_debug(KERN_LOG_CLASS_AUDIO, "cs35l56: amp %u after reset fw %#x missing %u secured %s state %s\n",
		  amp->index, (unsigned)after->fw_ver, after->fw_missing,
		  after->secured != 0U ? "yes" : "no", amp_state_name(amp->state));

	/* Succeeded: after holds the identity after the reset. */
	return 0;
}

/*
 * Starts the amplifier: identifies, resets and configures it, and decides
 * the firmware path.
 *
 * The identity is read, the interrupt masks and the unique identifier are
 * taken, and the amplifier is reset.  After the reset the registers the reset
 * changed are written again, the serial port is set up, and what the firmware
 * says after the reset decides the path: no firmware means it must be
 * downloaded, a running firmware means only its tuning is written again.
 */
int
cs35l56_start(
	struct cs35l56 *amp,
	struct cs35l56_fw_state *fw_state,
	const struct ace_cancel *cancel)
{
	struct cs35l56_identity identity;
	unsigned fw_missing;
	uint32_t fw_ver;
	uint8_t otp[CS35L56_OTP_BYTES];
	int error;

	/* Refuses missing arguments and an amplifier that was never bound. */
	if (amp == NULL || fw_state == NULL || amp->ctrl == NULL || amp->amp_mutex == NULL)
		return EINVAL;

	/* The caller keeps the amplifiers one at a time. */
	ACE_ASSERT_HELD(amp->amp_mutex);

	memset(fw_state, 0, sizeof(*fw_state));
	amp->fw_kind = CS35L56_FW_NONE;

	/* Reads the identity, which also wakes the amplifier and waits for its boot. */
	error = cs35l56_identify(amp, &identity);
	if (error != 0)
		return amp_fail(amp, error);

	amp->state = CS35L56_STARTING;

	/* A stop request is looked at between the phases. */
	if (ace_cancel_requested(cancel) != 0)
		return ECANCELED;

	/* Masks the interrupts nothing listens to and unmasks the two protection events. */
	amp->irq_mask_1 = CS35L56_IRQ1_MASK_ALL;
	amp->irq_mask_8 = CS35L56_IRQ1_MASK_ALL;
	error = amp_write_irq_masks(amp);
	if (error != 0)
		return amp_fail(amp, error);

	/* Reads the 12 bytes the unique silicon identifier is built from. */
	error = amp_read_block(amp, CS35L56_REG_OTP_MEM_53, otp, sizeof(otp));
	if (error != 0)
		return amp_fail(amp, error);

	/* Resets, waits for the firmware to boot and writes back what the reset changed. */
	error = amp_soft_reset(amp, cancel);
	if (error != 0)
		return amp_fail(amp, error);

	error = amp_after_reset(amp, cancel);
	if (error != 0)
		return amp_fail(amp, error);

	/* Decides the firmware's path from what the firmware says after the reset. */
	error = amp_read_protection(amp, &fw_missing, &fw_ver);
	if (error != 0)
		return amp_fail(amp, error);

	kern_logf_debug(KERN_LOG_CLASS_AUDIO, "cs35l56: amp %u after reset fw %#x missing %u secured %s state %s\n",
		  amp->index, (unsigned)fw_ver, fw_missing,
		  identity.secured != 0U ? "yes" : "no", amp_state_name(amp->state));

	/* Sets the serial port up for this wiring. */
	error = amp_asp_setup(amp);
	if (error != 0)
		return amp_fail(amp, error);

	/* Succeeded: the caller can choose the firmware files from what was found. */
	fw_state->valid = 1;
	fw_state->fw_missing = fw_missing;
	fw_state->secured = identity.secured;
	fw_state->revid = identity.revid;
	fw_state->fw_ver = fw_ver;
	memcpy(fw_state->otp, otp, sizeof(otp));

	amp->fw_kind = cs35l56_fw_path(fw_state);
	amp->state = CS35L56_FW;

	return 0;
}

/*
 * Applies the firmware files to the amplifier.
 *
 * Without firmware the amplifier is shut down, the program image and then the
 * tuning image are written, and it is reset so that it boots the downloaded
 * firmware.  With a running firmware nothing is shut down or reset: the files
 * are written into it.  Either way the firmware is told to read its tuning
 * again.  A file that cannot be used leaves the amplifier with its boot
 * firmware, usable only if that firmware was already running.
 */
int
cs35l56_fw_apply(
	struct cs35l56 *amp,
	const struct ace_fw_image *wmfw,
	const struct ace_fw_image *bin,
	const struct cs35l56_cal_entry *cal,
	const struct ace_cancel *cancel)
{
	struct amp_download download;
	struct cs35l56_alg *algs;
	uint8_t *scratch;
	uint64_t started;
	uint32_t alg_count;
	unsigned fw_missing;
	uint32_t fw_ver;
	uint32_t word;
	int have_wmfw;
	int have_bin;
	int error;

	/* Refuses missing arguments and an amplifier that was never bound. */
	if (amp == NULL || amp->ctrl == NULL || amp->amp_mutex == NULL)
		return EINVAL;

	/* The caller keeps the amplifiers one at a time. */
	ACE_ASSERT_HELD(amp->amp_mutex);

	/* The calibration record is written by the caller of a later step. */
	(void)cal;

	/* The firmware can be applied only after start has decided the path. */
	if (amp->state != CS35L56_FW || amp->fw_kind == CS35L56_FW_NONE)
		return EINVAL;

	started = amp_now_us(amp);
	algs = NULL;
	alg_count = 0;

	/* Tells which files there are. */
	have_wmfw = 0;
	if (wmfw != NULL && wmfw->data != NULL && wmfw->size != 0U)
		have_wmfw = 1;

	have_bin = 0;
	if (bin != NULL && bin->data != NULL && bin->size != 0U)
		have_bin = 1;

	/* Without the program image a missing firmware cannot be downloaded. */
	if (amp->fw_kind == CS35L56_FW_PATCH && have_wmfw == 0) {
		amp->state = CS35L56_ROM_ONLY;
		amp_log_applied(amp, "rom", started);

		return 0;
	}

	/* A running firmware with nothing to write is used as it is. */
	if (have_wmfw == 0 && have_bin == 0) {
		amp->state = CS35L56_READY;
		amp_log_applied(amp, "rom", started);

		return 0;
	}

	/* Checks both files before the amplifier is touched, so a damaged file changes nothing. */
	if (have_wmfw != 0) {
		error = cs35l56_wmfw_parse(wmfw->data, wmfw->size, amp_visit_validate_region, NULL);
		if (error != 0) {
			kern_logf("cs35l56: amp %u program image is damaged: %d\n", amp->index, error);
			amp->state = CS35L56_ROM_ONLY;

			return EINVAL;
		}
	}

	if (have_bin != 0) {
		error = cs35l56_bin_parse(bin->data, bin->size, amp_visit_validate_block, NULL);
		if (error != 0) {
			kern_logf("cs35l56: amp %u tuning image is damaged: %d\n", amp->index, error);
			amp->state = CS35L56_ROM_ONLY;

			return EINVAL;
		}
	}

	/* The buffer a transfer is built in. */
	scratch = kern_calloc(1U, AMP_SCRATCH_BYTES);
	if (scratch == NULL)
		return amp_fail(amp, ENOMEM);

	memset(&download, 0, sizeof(download));
	download.amp = amp;
	download.scratch = scratch;
	download.cancel = cancel;

	/* A firmware that is missing is stopped first, so its memories can be written. */
	if (amp->fw_kind == CS35L56_FW_PATCH) {
		error = amp_mbox_send(amp, CS35L56_MBOX_CMD_SHUTDOWN, cancel, 0);
		if (error != 0)
			goto out;

		error = amp_poll(amp, amp->pm_state_reg, AMP_POLL_SHUTDOWN,
				 CS35L56_STATE_POLL_US, CS35L56_STATE_TIMEOUT_US, cancel, 0);
		if (error != 0) {
			if (error != ECANCELED)
				kern_logf("cs35l56: amp %u did not shut down: %d\n", amp->index, error);

			goto out;
		}
	}

	/* Writes the program image. */
	if (have_wmfw != 0) {
		error = cs35l56_wmfw_parse(wmfw->data, wmfw->size, amp_visit_region, &download);
		if (error != 0)
			goto out;
	}

	/* Writes the tuning image at the addresses the firmware's algorithms have. */
	if (have_bin != 0) {
		error = amp_read_algs(amp, scratch, &algs, &alg_count, cancel);
		if (error != 0)
			goto out;

		download.algs = algs;
		download.alg_count = alg_count;
		error = cs35l56_bin_parse(bin->data, bin->size, amp_visit_block, &download);
		if (error != 0)
			goto out;
	}

	/* A downloaded firmware starts with a reset, after which the registers are written again. */
	if (amp->fw_kind == CS35L56_FW_PATCH) {
		error = amp_soft_reset(amp, cancel);
		if (error != 0)
			goto out;

		error = amp_after_reset(amp, cancel);
		if (error != 0)
			goto out;

		error = amp_asp_setup(amp);
		if (error != 0)
			goto out;

		/* The firmware still reporting itself missing is worth a line; the flag is cleared. */
		error = amp_read_protection(amp, &fw_missing, &fw_ver);
		if (error != 0)
			goto out;

		if (fw_missing != 0U) {
			kern_logf("cs35l56: amp %u firmware still reported missing after download\n",
				  amp->index);

			error = amp_read(amp, CS35L56_REG_PROTECTION_STATUS, &word);
			if (error != 0)
				goto out;

			error = amp_write(amp, CS35L56_REG_PROTECTION_STATUS,
					  word & ~CS35L56_FIRMWARE_MISSING);
			if (error != 0)
				goto out;
		}
	}

	/* Tells the firmware to read its tuning and calibration again. */
	error = amp_mbox_send(amp, CS35L56_MBOX_CMD_AUDIO_REINIT, cancel, 0);
	if (error != 0)
		goto out;

	/* Succeeded: the firmware runs with its tuning. */
	amp->state = CS35L56_READY;
	if (amp->fw_kind == CS35L56_FW_PATCH)
		amp_log_applied(amp, "patch", started);
	else
		amp_log_applied(amp, "reinit", started);

out:
	kern_free(algs);
	kern_free(scratch);

	/* A failure other than a stop request marks the amplifier unusable. */
	if (error != 0)
		return amp_fail(amp, error);

	return 0;
}

/*
 * Starts playback.
 *
 * The level is written first, then the serial port's receive channels and the
 * transmit channel of this amplifier are enabled and the firmware is told to
 * play.  The firmware has started when its power state is 0.
 */
int
cs35l56_play(
	struct cs35l56 *amp)
{
	uint32_t word;
	int error;
	int clear_error;

	/* Refuses an amplifier that was never bound. */
	if (amp == NULL || amp->ctrl == NULL || amp->amp_mutex == NULL)
		return EINVAL;

	/* The caller keeps the amplifiers one at a time. */
	ACE_ASSERT_HELD(amp->amp_mutex);

	/* A playing amplifier keeps playing; only a ready one can start. */
	if (amp->state == CS35L56_PLAYING)
		return 0;

	if (amp->state != CS35L56_READY)
		return EINVAL;

	/* The firmware's rendering stage takes the remembered level. */
	word = amp_volume_word(amp->volume);
	error = amp_write(amp, CS35L56_REG_MAIN_RENDER_USER_VOLUME, word);
	if (error != 0)
		return error;

	/* Enables the two receive channels and the transmit channel and tells the firmware to play, without waiting for the answer. */
	error = amp_write(amp, CS35L56_REG_ASP1_ENABLES1, CS35L56_ASP1_RX_ENABLES | amp_asp_tx_enable(amp));
	if (error != 0)
		return error;

	error = amp_write(amp, CS35L56_REG_MBOX_1, CS35L56_MBOX_CMD_AUDIO_PLAY);
	if (error != 0)
		return error;

	/* The firmware has started when it reports the playing power state. */
	error = amp_poll(amp, CS35L56_REG_TRANSDUCER_ACTUAL_PS, AMP_POLL_ZERO,
			 CS35L56_PS0_POLL_US, CS35L56_PS0_TIMEOUT_US, NULL, 0);
	if (error != 0) {
		kern_logf("cs35l56: amp %u did not reach power state 0: %d\n", amp->index, error);

		/* Takes the serial port back so no data reaches an amplifier that is not playing. */
		clear_error = amp_write(amp, CS35L56_REG_ASP1_ENABLES1, 0);
		(void)clear_error;

		return error;
	}

	/* Succeeded: the amplifier plays. */
	amp->state = CS35L56_PLAYING;

	return 0;
}

/*
 * Pauses playback.
 *
 * The firmware is told to pause and the receive channels are disabled even if
 * it did not answer in time.
 */
int
cs35l56_pause(
	struct cs35l56 *amp)
{
	int error;
	int disable_error;

	/* Refuses an amplifier that was never bound. */
	if (amp == NULL || amp->ctrl == NULL || amp->amp_mutex == NULL)
		return EINVAL;

	/* The caller keeps the amplifiers one at a time. */
	ACE_ASSERT_HELD(amp->amp_mutex);

	/* Only an amplifier that has firmware running can be paused. */
	if (amp->state != CS35L56_PLAYING && amp->state != CS35L56_READY)
		return EINVAL;

	/* Tells the firmware to pause and waits for the mailbox to return to 0. */
	error = amp_mbox_send(amp, CS35L56_MBOX_CMD_AUDIO_PAUSE, NULL, 0);

	/* Takes the receive channels away whether or not the firmware answered. */
	disable_error = amp_write(amp, CS35L56_REG_ASP1_ENABLES1, 0);
	if (error == 0)
		error = disable_error;

	amp->state = CS35L56_READY;

	/* Reports the first failure. */
	if (error != 0)
		return error;

	/* Succeeded: the amplifier is paused. */
	return 0;
}

/*
 * Sets the playback level of the amplifier.
 *
 * The level is limited to 0 dB at the top and to -100 dB at the bottom.
 */
int
cs35l56_volume_set(
	struct cs35l56 *amp,
	int quarter_db)
{
	int error;

	/* Refuses an amplifier that was never bound. */
	if (amp == NULL || amp->ctrl == NULL || amp->amp_mutex == NULL)
		return EINVAL;

	/* The caller keeps the amplifiers one at a time. */
	ACE_ASSERT_HELD(amp->amp_mutex);

	/* Never louder than 0 dB, and never below the amplifier's lowest level. */
	if (quarter_db > CS35L56_VOLUME_MAX_QUARTER_DB)
		quarter_db = CS35L56_VOLUME_MAX_QUARTER_DB;
	if (quarter_db < CS35L56_VOLUME_MIN_QUARTER_DB)
		quarter_db = CS35L56_VOLUME_MIN_QUARTER_DB;

	amp->volume = quarter_db;

	/* An amplifier whose firmware is not running takes the level when it plays. */
	if (amp->state != CS35L56_READY && amp->state != CS35L56_PLAYING)
		return 0;

	/* Writes the level to the firmware's rendering stage. */
	error = amp_write(amp, CS35L56_REG_MAIN_RENDER_USER_VOLUME, amp_volume_word(quarter_db));
	if (error != 0)
		return error;

	/* Succeeded: the level is in effect. */
	return 0;
}

/*
 * Checks the amplifier for a protection event.
 *
 * The two latches are read and the ones that are set are cleared again, so a
 * later check reports only a new event.
 */
int
cs35l56_check(
	struct cs35l56 *amp,
	uint32_t *events)
{
	uint32_t latch;
	uint32_t found;
	int error;

	/* Refuses missing arguments and an amplifier that was never bound. */
	if (amp == NULL || events == NULL || amp->ctrl == NULL || amp->amp_mutex == NULL)
		return EINVAL;

	/* The caller keeps the amplifiers one at a time. */
	ACE_ASSERT_HELD(amp->amp_mutex);

	found = 0;

	/* The amplifier short latch. */
	error = amp_read(amp, CS35L56_REG_IRQ1_EINT_1, &latch);
	if (error != 0)
		return error;

	if ((latch & CS35L56_AMP_SHORT_ERR) != 0U) {
		found |= CS35L56_EVENT_AMP_SHORT;

		/* Writing the bit back clears the latch. */
		error = amp_write(amp, CS35L56_REG_IRQ1_EINT_1, CS35L56_AMP_SHORT_ERR);
		if (error != 0)
			return error;
	}

	/* The over-temperature latch. */
	error = amp_read(amp, CS35L56_REG_IRQ1_EINT_8, &latch);
	if (error != 0)
		return error;

	if ((latch & CS35L56_TEMP_ERR) != 0U) {
		found |= CS35L56_EVENT_OVERTEMP;

		/* Writing the bit back clears the latch. */
		error = amp_write(amp, CS35L56_REG_IRQ1_EINT_8, CS35L56_TEMP_ERR);
		if (error != 0)
			return error;
	}

	/* Succeeded: *events tells what happened since the last check. */
	*events = found;

	return 0;
}

/*
 * Prepares the amplifier for suspend.
 *
 * A playing amplifier is paused.  An amplifier whose firmware runs is then
 * given time to reach its idle power state, and the latch that tells a reboot
 * apart is cleared, so the resume can tell whether the firmware was lost.  An
 * amplifier whose firmware is not running is not touched.
 */
int
cs35l56_suspend(
	struct cs35l56 *amp)
{
	enum cs35l56_state before;
	int error;
	int latch_error;

	/* Refuses an amplifier that was never bound. */
	if (amp == NULL || amp->ctrl == NULL || amp->amp_mutex == NULL)
		return EINVAL;

	/* The caller keeps the amplifiers one at a time. */
	ACE_ASSERT_HELD(amp->amp_mutex);

	before = amp->state;
	error = 0;

	/* Only an amplifier whose firmware runs has anything to settle. */
	if (before == CS35L56_PLAYING || before == CS35L56_READY || before == CS35L56_ROM_ONLY) {
		/* Stops the audio first. */
		if (before == CS35L56_PLAYING)
			error = cs35l56_pause(amp);

		/* The firmware must reach its idle power state before the power goes. */
		latch_error = amp_poll(amp, CS35L56_REG_TRANSDUCER_ACTUAL_PS, AMP_POLL_PS3,
				       CS35L56_PS3_POLL_US, CS35L56_PS3_TIMEOUT_US, NULL, 0);
		if (error == 0)
			error = latch_error;

		/* Clears the boot-done latch, which comes back when the amplifier reboots. */
		latch_error = amp_write(amp, CS35L56_REG_IRQ1_EINT_4, CS35L56_OTP_BOOT_DONE);
		if (error == 0)
			error = latch_error;
	}

	/* The state is SUSPENDED even when something failed. */
	amp->state = CS35L56_SUSPENDED;

	/* Reports the first failure. */
	if (error != 0)
		return error;

	/* Succeeded: the amplifier is ready for the power to go. */
	return 0;
}

/*
 * Pauses the amplifier for a reboot or power-off without waiting for locks.
 *
 * Only a playing amplifier is touched.  The SPI bus is taken without waiting
 * and the answer of the firmware is read with the bus still held.
 */
int
cs35l56_shutdown(
	struct cs35l56 *amp)
{
	int error;
	int disable_error;

	/* Refuses an amplifier that was never bound. */
	if (amp == NULL || amp->ctrl == NULL || amp->amp_mutex == NULL)
		return EINVAL;

	/* The caller took amp_mutex without waiting. */
	ACE_ASSERT_HELD(amp->amp_mutex);

	/* An amplifier that is not playing has nothing to stop. */
	if (amp->state != CS35L56_PLAYING)
		return 0;

	/* A reboot does not wait for a transfer another thread has in flight. */
	error = amp->ctrl->trylock(amp->ctrl_ctx);
	if (error != 0)
		return EBUSY;

	/* Tells the firmware to pause and takes the receive channels away, all on the one hold of the bus. */
	error = amp_mbox_send(amp, CS35L56_MBOX_CMD_AUDIO_PAUSE, NULL, 1);
	disable_error = amp_write_locked(amp, CS35L56_REG_ASP1_ENABLES1, 0);

	amp->ctrl->unlock(amp->ctrl_ctx);

	if (error == 0)
		error = disable_error;

	amp->state = CS35L56_READY;

	/* Reports the first failure. */
	if (error != 0)
		return error;

	/* Succeeded: the amplifier is paused. */
	return 0;
}

/*
 * Decides how the firmware is to be brought up from what start found.
 */
enum cs35l56_fw_kind
cs35l56_fw_path(
	const struct cs35l56_fw_state *fw_state)
{
	/* A state that start did not fill is not one to act on. */
	if (fw_state == NULL || fw_state->valid == 0U)
		return CS35L56_FW_NONE;

	/* No firmware loaded after the reset: it has to be downloaded. */
	if (fw_state->fw_missing != 0U)
		return CS35L56_FW_PATCH;

	/* A firmware runs: only its tuning is written again. */
	return CS35L56_FW_REINIT;
}

/*
 * Reads a register of the amplifier with the SPI bus already taken.
 */
static int
amp_read_locked(
	struct cs35l56 *amp,
	uint32_t address,
	uint32_t *value)
{
	uint8_t tx[AMP_FRAME_HEADER_BYTES];
	uint8_t rx[AMP_FRAME_VALUE_BYTES];
	uint32_t word;
	int error;

	/* The address goes out most significant byte first, with the read flag and the padding. */
	word = address | AMP_FRAME_READ_FLAG;
	tx[0] = (uint8_t)(word >> 24);
	tx[1] = (uint8_t)(word >> 16);
	tx[2] = (uint8_t)(word >> 8);
	tx[3] = (uint8_t)word;
	tx[4] = 0;
	tx[5] = 0;

	/* Sends the address and receives the value in one chip select. */
	error = amp->ctrl->transfer(amp->ctrl_ctx, amp->cs, tx, sizeof(tx), rx, sizeof(rx));
	if (error != 0)
		return error;

	/* The value comes in most significant byte first. */
	word = (uint32_t)rx[0] << 24;
	word |= (uint32_t)rx[1] << 16;
	word |= (uint32_t)rx[2] << 8;
	word |= (uint32_t)rx[3];
	*value = word;

	/* Succeeded: *value holds the register. */
	return 0;
}

/*
 * Writes a register of the amplifier with the SPI bus already taken.
 */
static int
amp_write_locked(
	struct cs35l56 *amp,
	uint32_t address,
	uint32_t value)
{
	uint8_t tx[AMP_FRAME_WRITE_BYTES];
	int error;

	/* The address, the padding and the value go out in one frame, most significant byte first. */
	tx[0] = (uint8_t)(address >> 24);
	tx[1] = (uint8_t)(address >> 16);
	tx[2] = (uint8_t)(address >> 8);
	tx[3] = (uint8_t)address;
	tx[4] = 0;
	tx[5] = 0;
	tx[6] = (uint8_t)(value >> 24);
	tx[7] = (uint8_t)(value >> 16);
	tx[8] = (uint8_t)(value >> 8);
	tx[9] = (uint8_t)value;

	/* Sends the frame. */
	error = amp->ctrl->transfer(amp->ctrl_ctx, amp->cs, tx, sizeof(tx), NULL, 0);
	if (error != 0)
		return error;

	/* Succeeded: the register was written. */
	return 0;
}

/*
 * Reads a register of the amplifier, taking the SPI bus for the one frame.
 */
static int
amp_read(
	struct cs35l56 *amp,
	uint32_t address,
	uint32_t *value)
{
	int error;

	/* The bus is held only while the frame is on it, so the other amplifier's work can interleave. */
	amp->ctrl->lock(amp->ctrl_ctx);

	error = amp_read_locked(amp, address, value);

	amp->ctrl->unlock(amp->ctrl_ctx);

	/* Reports a frame the master could not send. */
	if (error != 0)
		return error;

	/* Succeeded: *value holds the register. */
	return 0;
}

/*
 * Writes a register of the amplifier, taking the SPI bus for the one frame.
 */
static int
amp_write(
	struct cs35l56 *amp,
	uint32_t address,
	uint32_t value)
{
	int error;

	/* The bus is held only while the frame is on it. */
	amp->ctrl->lock(amp->ctrl_ctx);

	error = amp_write_locked(amp, address, value);

	amp->ctrl->unlock(amp->ctrl_ctx);

	/* Reports a frame the master could not send. */
	if (error != 0)
		return error;

	/* Succeeded: the register was written. */
	return 0;
}

/*
 * Reads consecutive words of the amplifier into a buffer, in the order the
 * amplifier sends them, in one frame.
 */
static int
amp_read_block(
	struct cs35l56 *amp,
	uint32_t address,
	uint8_t *data,
	size_t length)
{
	uint8_t tx[AMP_FRAME_HEADER_BYTES];
	uint32_t word;
	int error;

	/* The address goes out with the read flag and the padding. */
	word = address | AMP_FRAME_READ_FLAG;
	tx[0] = (uint8_t)(word >> 24);
	tx[1] = (uint8_t)(word >> 16);
	tx[2] = (uint8_t)(word >> 8);
	tx[3] = (uint8_t)word;
	tx[4] = 0;
	tx[5] = 0;

	/* Sends the address and receives the words in one chip select. */
	amp->ctrl->lock(amp->ctrl_ctx);

	error = amp->ctrl->transfer(amp->ctrl_ctx, amp->cs, tx, sizeof(tx), data, length);

	amp->ctrl->unlock(amp->ctrl_ctx);

	/* Reports a frame the master could not send. */
	if (error != 0)
		return error;

	/* Succeeded: data holds the words. */
	return 0;
}

/*
 * Writes consecutive words to the amplifier in one frame.
 *
 * The frame is built in scratch, which holds a header and the most data of a
 * transfer.
 */
static int
amp_write_block(
	struct cs35l56 *amp,
	uint32_t address,
	const uint8_t *data,
	size_t length,
	uint8_t *scratch)
{
	int error;

	/* The header is the address and the padding, and the data follows as it is. */
	scratch[0] = (uint8_t)(address >> 24);
	scratch[1] = (uint8_t)(address >> 16);
	scratch[2] = (uint8_t)(address >> 8);
	scratch[3] = (uint8_t)address;
	scratch[4] = 0;
	scratch[5] = 0;
	memcpy(scratch + AMP_FRAME_HEADER_BYTES, data, length);

	/* Sends the frame. */
	amp->ctrl->lock(amp->ctrl_ctx);

	error = amp->ctrl->transfer(amp->ctrl_ctx, amp->cs, scratch,
				     AMP_FRAME_HEADER_BYTES + length, NULL, 0);

	amp->ctrl->unlock(amp->ctrl_ctx);

	/* Reports a frame the master could not send. */
	if (error != 0)
		return error;

	/* Succeeded: the words were written. */
	return 0;
}

/*
 * Tells whether a polled value is the one waited for.
 *
 * A boot is done when the state is 2 or more and below 0xFFFF, an unreadable
 * bus reading as all ones.  The mailbox has answered when it holds neither 0
 * nor all ones.  A command has been taken when the mailbox is back to 0, the
 * firmware has shut down when its state is 1, and the transducer idles from
 * power state 3 upwards.
 */
static int
amp_poll_matches(
	enum amp_poll_kind kind,
	uint32_t value)
{
	/* Chooses the condition. */
	switch (kind) {
	case AMP_POLL_BOOT_DONE:
		if (value >= CS35L56_HALO_STATE_BOOT_DONE && value < CS35L56_HALO_STATE_LIMIT)
			return 1;

		return 0;
	case AMP_POLL_MAILBOX_ANSWER:
		if (value != 0U && value != 0xFFFFFFFFU)
			return 1;

		return 0;
	case AMP_POLL_ZERO:
		if (value == 0U)
			return 1;

		return 0;
	case AMP_POLL_SHUTDOWN:
		if (value == CS35L56_HALO_STATE_SHUTDOWN)
			return 1;

		return 0;
	case AMP_POLL_PS3:
		if (value >= CS35L56_PS3)
			return 1;

		return 0;
	default:
		return 0;
	}
}

/*
 * Waits until a register of the amplifier has the value a condition needs.
 *
 * The register is read first and the clock looked at after, with one more
 * read once the time is up, because a sleep can step over the end of the
 * time while the condition came true.  A stop request ends the wait before
 * each sleep.  When bus_held is nonzero the caller holds the SPI bus and the
 * reads do not take it.
 */
static int
amp_poll(
	struct cs35l56 *amp,
	uint32_t address,
	enum amp_poll_kind kind,
	unsigned poll_us,
	unsigned timeout_us,
	const struct ace_cancel *cancel,
	int bus_held)
{
	const struct drv_ace_io *io;
	uint64_t started;
	uint32_t value;
	int expired;
	int matches;
	int error;

	/* The time is measured with the bus's clock. */
	io = amp->ctrl->io(amp->ctrl_ctx);
	started = io->now_us(io->context);
	expired = 0;

	/* Reads until the value is right or the time is up. */
	for (;;) {
		if (bus_held != 0)
			error = amp_read_locked(amp, address, &value);
		else
			error = amp_read(amp, address, &value);

		if (error != 0)
			return error;

		/* Succeeded: the condition holds. */
		matches = amp_poll_matches(kind, value);
		if (matches != 0)
			return 0;

		/* The last look after the time ran out found nothing. */
		if (expired != 0)
			return ETIMEDOUT;

		/* The time is up: one more look, without waiting. */
		if (io->now_us(io->context) - started >= timeout_us) {
			expired = 1;

			continue;
		}

		/* A stop request ends the wait; the step is far shorter than the 100 ms a stop may wait. */
		if (ace_cancel_requested(cancel) != 0)
			return ECANCELED;

		amp_pause_us(amp, poll_us);
	}
}

/*
 * Sends a mailbox command and waits for the firmware to take it.
 *
 * The command is written to the first mailbox word, which the firmware sets
 * back to 0 when it has taken the command.
 */
static int
amp_mbox_send(
	struct cs35l56 *amp,
	uint32_t command,
	const struct ace_cancel *cancel,
	int bus_held)
{
	int error;

	/* Writes the command. */
	if (bus_held != 0)
		error = amp_write_locked(amp, CS35L56_REG_MBOX_1, command);
	else
		error = amp_write(amp, CS35L56_REG_MBOX_1, command);

	if (error != 0)
		return error;

	/* Waits for the mailbox word to return to 0. */
	error = amp_poll(amp, CS35L56_REG_MBOX_1, AMP_POLL_ZERO,
			 CS35L56_MBOX_POLL_US, CS35L56_MBOX_TIMEOUT_US, cancel, bus_held);
	if (error == ETIMEDOUT)
		kern_logf("cs35l56: amp %u mailbox command %#x not taken\n", amp->index, (unsigned)command);

	if (error != 0)
		return error;

	/* Succeeded: the firmware took the command. */
	return 0;
}

/*
 * Resets the amplifier through the mailbox and waits for it to come back.
 *
 * The two writes of the reset follow each other on the bus with no other
 * transfer between them, since the amplifier does not answer another one
 * while it resets.  The bus stays taken across the waits.  The mailbox
 * answers once the amplifier has restarted.
 */
static int
amp_soft_reset(
	struct cs35l56 *amp,
	const struct ace_cancel *cancel)
{
	int error;

	/* The bus is held from the first write to the end of the second wait. */
	amp->ctrl->lock(amp->ctrl_ctx);

	error = amp_write_locked(amp, CS35L56_REG_MBOX_1, CS35L56_MBOX_CMD_SYSTEM_RESET);
	if (error == 0)
		amp_pause_us(amp, CS35L56_RESET_SETTLE_US);

	/* The second write marks the end of the reset. */
	if (error == 0)
		error = amp_write_locked(amp, CS35L56_REG_MBOX_1_RAW, CS35L56_MBOX_CMD_PING);

	if (error == 0)
		amp_pause_us(amp, CS35L56_RESET_SETTLE_US);

	amp->ctrl->unlock(amp->ctrl_ctx);

	/* Reports a frame the master could not send. */
	if (error != 0)
		return error;

	/* The mailbox answers once the amplifier has restarted. */
	error = amp_poll(amp, CS35L56_REG_MBOX_2, AMP_POLL_MAILBOX_ANSWER,
			 CS35L56_BOOT_POLL_US, CS35L56_BOOT_TIMEOUT_US, cancel, 0);
	if (error == ECANCELED)
		return error;

	if (error != 0) {
		kern_logf("cs35l56: amp %u reset did not complete: %d\n", amp->index, error);

		return error;
	}

	/* Succeeded: the amplifier restarted. */
	return 0;
}

/*
 * Brings the amplifier from a reset to the state the driver expects.
 *
 * It waits for the firmware to boot, stops the firmware from hibernating,
 * writes the registers whose defaults the driver wants and the interrupt
 * masks, and sets the serial port's data output to high impedance.
 */
static int
amp_after_reset(
	struct cs35l56 *amp,
	const struct ace_cancel *cancel)
{
	uint32_t word;
	int error;

	/* The firmware's boot state is trusted only after the reset. */
	error = amp_poll(amp, amp->halo_state_reg, AMP_POLL_BOOT_DONE,
			 CS35L56_BOOT_POLL_US, CS35L56_BOOT_TIMEOUT_US, cancel, 0);
	if (error == ECANCELED)
		return error;

	if (error != 0) {
		kern_logf("cs35l56: amp %u firmware boot not done after reset: %d\n", amp->index, error);

		return error;
	}

	/* Keeps the firmware awake; the driver never lets it hibernate. */
	error = amp_mbox_send(amp, CS35L56_MBOX_CMD_PREVENT_AUTO_HIBERNATE, cancel, 0);
	if (error != 0)
		return error;

	/* Writes the registers the reset put back, and the masks again. */
	error = amp_write_table(amp, amp_patch_table, sizeof(amp_patch_table) / sizeof(amp_patch_table[0]));
	if (error != 0)
		return error;

	error = amp_write(amp, CS35L56_REG_IRQ1_MASK_20, CS35L56_IRQ1_MASK_ALL);
	if (error != 0)
		return error;

	error = amp_write(amp, CS35L56_REG_IRQ1_MASK_1, amp->irq_mask_1);
	if (error != 0)
		return error;

	error = amp_write(amp, CS35L56_REG_IRQ1_MASK_8, amp->irq_mask_8);
	if (error != 0)
		return error;

	/* The data output is high impedance whenever it does not send audio. */
	error = amp_read(amp, CS35L56_REG_ASP1_CONTROL3, &word);
	if (error != 0)
		return error;

	error = amp_write(amp, CS35L56_REG_ASP1_CONTROL3, word | CS35L56_ASP1_DOUT_HIZ_MASK);
	if (error != 0)
		return error;

	/* Succeeded: the amplifier is configured after the reset. */
	return 0;
}

/*
 * Writes the interrupt masks: all of the third group masked, and the amplifier
 * short and over-temperature events unmasked.
 *
 * The values written to the other two groups are remembered, so that they can
 * be written again after a reset.
 */
static int
amp_write_irq_masks(
	struct cs35l56 *amp)
{
	uint32_t word;
	int error;

	/* The wake source and the blocked events default to unmasked, so they are masked. */
	error = amp_write(amp, CS35L56_REG_IRQ1_MASK_20, CS35L56_IRQ1_MASK_ALL);
	if (error != 0)
		return error;

	/* Unmasks the amplifier short event. */
	error = amp_read(amp, CS35L56_REG_IRQ1_MASK_1, &word);
	if (error != 0)
		return error;

	amp->irq_mask_1 = word & ~CS35L56_AMP_SHORT_ERR;
	error = amp_write(amp, CS35L56_REG_IRQ1_MASK_1, amp->irq_mask_1);
	if (error != 0)
		return error;

	/* Unmasks the over-temperature event. */
	error = amp_read(amp, CS35L56_REG_IRQ1_MASK_8, &word);
	if (error != 0)
		return error;

	amp->irq_mask_8 = word & ~CS35L56_TEMP_ERR;
	error = amp_write(amp, CS35L56_REG_IRQ1_MASK_8, amp->irq_mask_8);
	if (error != 0)
		return error;

	/* Succeeded: the masks are written. */
	return 0;
}

/*
 * Writes a table of registers in order.
 */
static int
amp_write_table(
	struct cs35l56 *amp,
	const struct amp_register_value *table,
	unsigned count)
{
	unsigned index;
	int error;

	/* One frame per register, in the table's order. */
	for (index = 0;
	     index < count;
	     index++) {
		error = amp_write(amp, table[index].address, table[index].value);
		if (error != 0)
			return error;
	}

	/* Succeeded: every register was written. */
	return 0;
}

/*
 * Sets the serial port up for this wiring: the table of its registers, then
 * the source of the transmit channel this amplifier uses, the first channel
 * for the left amplifier and the second for the right one.  The channel the
 * amplifier does not use keeps no source.
 */
static int
amp_asp_setup(
	struct cs35l56 *amp)
{
	uint32_t address;
	int error;

	error = amp_write_table(amp, amp_asp_table, sizeof(amp_asp_table) / sizeof(amp_asp_table[0]));
	if (error != 0)
		return error;

	/* The left amplifier is the one whose firmware file names the left side. */
	address = CS35L56_REG_ASP1TX1_INPUT;
	if (amp->index != 0U)
		address = CS35L56_REG_ASP1TX2_INPUT;

	error = amp_write(amp, address, CS35L56_INPUT_SRC_DSP1TX1);
	if (error != 0)
		return error;

	/* Succeeded: the serial port is set up. */
	return 0;
}

/*
 * Tells which transmit channel of the serial port this amplifier enables.
 */
static uint32_t
amp_asp_tx_enable(
	const struct cs35l56 *amp)
{
	/* The left amplifier sends on the first channel, the right one on the second. */
	if (amp->index != 0U)
		return CS35L56_ASP1_TX2_ENABLE;

	return CS35L56_ASP1_TX1_ENABLE;
}

/*
 * Reads whether a firmware is loaded and its version.
 */
static int
amp_read_protection(
	struct cs35l56 *amp,
	unsigned *fw_missing,
	uint32_t *fw_ver)
{
	uint32_t word;
	int error;

	/* The first bit of the protection status says no firmware is loaded. */
	error = amp_read(amp, CS35L56_REG_PROTECTION_STATUS, &word);
	if (error != 0)
		return error;

	*fw_missing = 0;
	if ((word & CS35L56_FIRMWARE_MISSING) != 0U)
		*fw_missing = 1;

	/* The version of the firmware that runs. */
	error = amp_read(amp, CS35L56_REG_FW_VER, fw_ver);
	if (error != 0)
		return error;

	/* Succeeded: *fw_missing and *fw_ver are set. */
	return 0;
}

/*
 * Writes bytes into the amplifier's memory in transfers of at most 1 KiB.
 *
 * A stop request is looked at before every transfer.  The duration of the
 * first few transfers is logged.
 */
static int
amp_download_write(
	struct amp_download *download,
	uint32_t address,
	const uint8_t *data,
	size_t length)
{
	uint64_t begun;
	size_t chunk;
	int error;

	/* The device takes whole words at word addresses. */
	if ((address & 3U) != 0U || (length & 3U) != 0U)
		return EINVAL;

	/* Sends the bytes one transfer at a time. */
	while (length != 0U) {
		if (ace_cancel_requested(download->cancel) != 0)
			return ECANCELED;

		chunk = length;
		if (chunk > CS35L56_TRANSFER_BYTES)
			chunk = CS35L56_TRANSFER_BYTES;

		begun = amp_now_us(download->amp);
		error = amp_write_block(download->amp, address, data, chunk, download->scratch);
		if (error != 0)
			return error;

		/* The first transfers tell how long the longest stretch without a stop check is. */
		if (download->transfers < AMP_XFER_LOG_COUNT)
			kern_logf_debug(KERN_LOG_CLASS_AUDIO, "cs35l56: xfer %u bytes in %u us\n", (unsigned)chunk,
				  (unsigned)(amp_now_us(download->amp) - begun));

		download->transfers++;
		address += (uint32_t)chunk;
		data += chunk;
		length -= chunk;
	}

	/* Succeeded: every byte was written. */
	return 0;
}

/*
 * Writes a region of a program image.
 */
static int
amp_visit_region(
	void *arg,
	uint32_t address,
	const uint8_t *data,
	size_t length)
{
	/* The region carries its own address. */
	return amp_download_write(arg, address, data, length);
}

/*
 * Writes a block of a tuning image at the address the firmware's algorithm has.
 *
 * A block of an algorithm the firmware does not have is skipped, with a line
 * in the log for the first few.
 */
static int
amp_visit_block(
	void *arg,
	uint32_t type,
	uint32_t algorithm,
	uint32_t offset,
	const uint8_t *data,
	size_t length)
{
	struct amp_download *download;
	uint32_t address;
	int error;

	download = arg;

	/* Works out where the block belongs in the firmware that runs. */
	error = cs35l56_alg_resolve(download->algs, download->alg_count, type, algorithm,
				    offset, length, &address);
	if (error == ENOENT) {
		/* Logs the first few and goes on with the rest. */
		if (download->unplaced < AMP_UNPLACED_LOG_MAX)
			kern_logf("cs35l56: amp %u no place for tuning type %#x algorithm %#x\n",
				  download->amp->index, (unsigned)type, (unsigned)algorithm);

		download->unplaced++;

		return 0;
	}

	if (error != 0)
		return EINVAL;

	/* Writes the block. */
	return amp_download_write(download, address, data, length);
}

/*
 * Accepts a region of a program image, to check the whole image first.
 */
static int
amp_visit_validate_region(
	void *arg,
	uint32_t address,
	const uint8_t *data,
	size_t length)
{
	(void)arg;
	(void)address;
	(void)data;
	(void)length;

	/* Nothing is written. */
	return 0;
}

/*
 * Accepts a block of a tuning image, to check the whole image first.
 */
static int
amp_visit_validate_block(
	void *arg,
	uint32_t type,
	uint32_t algorithm,
	uint32_t offset,
	const uint8_t *data,
	size_t length)
{
	(void)arg;
	(void)type;
	(void)algorithm;
	(void)offset;
	(void)data;
	(void)length;

	/* Nothing is written. */
	return 0;
}

/*
 * Reads the list of algorithms of the running firmware.
 *
 * The list is at the start of the data memory: a header, then one entry per
 * algorithm, then a terminator word.  *algs is a new array with the firmware's
 * own entry first; the caller frees it.  scratch holds the words as they come
 * from the device.
 */
static int
amp_read_algs(
	struct cs35l56 *amp,
	uint8_t *scratch,
	struct cs35l56_alg **algs,
	uint32_t *count,
	const struct ace_cancel *cancel)
{
	struct cs35l56_alg *list;
	struct cs35l56_alg firmware;
	uint32_t terminator;
	uint32_t address;
	uint32_t done;
	uint32_t number;
	uint32_t batch;
	uint32_t entry;
	int error;

	*algs = NULL;
	*count = 0;

	/* Reads the header, which holds the number of algorithms. */
	error = amp_read_block(amp, CS35L56_ALG_LIST_ADDRESS, scratch, CS35L56_ALG_HEADER_BYTES);
	if (error != 0)
		return error;

	/* Decodes the header: the firmware's own entry and the number of algorithms. */
	error = cs35l56_alg_header_parse(scratch, &firmware, &number);
	if (error != 0) {
		kern_logf("cs35l56: amp %u has no usable algorithm list: %d\n", amp->index, error);

		return error;
	}

	list = kern_calloc(number + 1U, sizeof(*list));
	if (list == NULL)
		return ENOMEM;

	list[0] = firmware;

	/* The word after the last entry is a marker; its absence is worth a line only. */
	address = CS35L56_ALG_LIST_ADDRESS + CS35L56_ALG_HEADER_BYTES + number * CS35L56_ALG_ENTRY_BYTES;
	error = amp_read(amp, address, &terminator);
	if (error != 0) {
		kern_free(list);

		return error;
	}

	if (terminator != CS35L56_ALG_TERMINATOR)
		kern_logf("cs35l56: amp %u algorithm list ends with %#x\n", amp->index, (unsigned)terminator);

	/* Reads the entries as many at a time as one transfer holds. */
	done = 0;
	while (done < number) {
		if (ace_cancel_requested(cancel) != 0) {
			kern_free(list);

			return ECANCELED;
		}

		batch = CS35L56_TRANSFER_BYTES / CS35L56_ALG_ENTRY_BYTES;
		if (batch > number - done)
			batch = number - done;

		address = CS35L56_ALG_LIST_ADDRESS + CS35L56_ALG_HEADER_BYTES + done * CS35L56_ALG_ENTRY_BYTES;
		error = amp_read_block(amp, address, scratch, batch * CS35L56_ALG_ENTRY_BYTES);
		if (error != 0) {
			kern_free(list);

			return error;
		}

		/* Decodes the entries. */
		for (entry = 0;
		     entry < batch;
		     entry++)
			cs35l56_alg_entry_parse(scratch + entry * CS35L56_ALG_ENTRY_BYTES,
						&list[1U + done + entry]);

		done += batch;
	}

	/* Succeeded: the list holds the firmware and its algorithms. */
	*algs = list;
	*count = number + 1U;

	return 0;
}

/*
 * Marks the amplifier failed unless the failure is a stop request.
 *
 * A stop request leaves the state for the caller, which settles it by
 * suspending or by taking the amplifier away.
 */
static int
amp_fail(
	struct cs35l56 *amp,
	int error)
{
	/* A stop request is not a failure of the amplifier. */
	if (error == ECANCELED)
		return error;

	amp->state = CS35L56_FAILED;
	kern_logf("cs35l56: amp %u failed: %d\n", amp->index, error);

	return error;
}

/*
 * Writes the line that tells how the firmware was applied and how long it took.
 */
static void
amp_log_applied(
	struct cs35l56 *amp,
	const char *how,
	uint64_t started)
{
	uint64_t elapsed;

	/* The time is shown in milliseconds. */
	elapsed = (amp_now_us(amp) - started) / 1000U;
	kern_logf_debug(KERN_LOG_CLASS_AUDIO, "cs35l56: amp %u firmware %s in %u ms\n", amp->index, how, (unsigned)elapsed);
}

/*
 * Builds the register word of a level in quarter decibels.
 *
 * The level is a signed 10-bit number in bits 15:6; a level above 0 dB is
 * written as 0 dB.
 */
static uint32_t
amp_volume_word(
	int quarter_db)
{
	uint32_t field;

	/* Never louder than 0 dB. */
	if (quarter_db > CS35L56_VOLUME_MAX_QUARTER_DB)
		quarter_db = CS35L56_VOLUME_MAX_QUARTER_DB;
	if (quarter_db < CS35L56_VOLUME_MIN_QUARTER_DB)
		quarter_db = CS35L56_VOLUME_MIN_QUARTER_DB;

	/* The low 10 bits of the two's complement number. */
	field = (uint32_t)quarter_db & CS35L56_VOLUME_FIELD_MASK;

	return field << CS35L56_VOLUME_SHIFT;
}

/*
 * Wakes the amplifier from its low power state.
 *
 * Two reads of any register wake it; the second must come a moment after the
 * first.  The answers are of no use, since an amplifier that was asleep does
 * not answer the first, and a real fault shows in the reads that follow.
 */
static void
amp_wake(
	struct cs35l56 *amp)
{
	uint32_t ignored;

	/* The first read raises the wake line. */
	(void)amp_read(amp, CS35L56_REG_IRQ1_STATUS, &ignored);

	amp_pause_us(amp, CS35L56_WAKE_HOLD_US);

	/* The second read ends the wake pulse; then the control port gets its time. */
	(void)amp_read(amp, CS35L56_REG_IRQ1_STATUS, &ignored);

	amp_pause_us(amp, CS35L56_CONTROL_PORT_READY_US);
}

/*
 * Chooses the firmware status words of the silicon revision.
 *
 * The B0 revision has its own addresses.  Every other revision uses the later
 * ones, and one that is not a known later revision is logged.
 */
static void
amp_select_table(
	struct cs35l56 *amp,
	uint32_t revid,
	struct cs35l56_identity *identity)
{
	uint32_t revision;

	/* The revision is the low byte of the register. */
	revision = revid & CS35L56_REVID_MASK;
	memset(identity, 0, sizeof(*identity));
	identity->revid = revision;

	/* B0 keeps its own table. */
	if (revision == CS35L56_REVID_B0) {
		amp->halo_state_reg = CS35L56_B0_REG_HALO_STATE;
		amp->pm_state_reg = CS35L56_B0_REG_PM_CUR_STATE;
		identity->b2_table = 0;

		return;
	}

	/* Anything else is handled as the later revision. */
	if (revision != CS35L56_REVID_B2)
		kern_logf("cs35l56: amp %u rev %#x treated as b2\n", amp->index, (unsigned)revision);

	amp->halo_state_reg = CS35L56_B2_REG_HALO_STATE;
	amp->pm_state_reg = CS35L56_B2_REG_PM_CUR_STATE;
	identity->b2_table = 1;
}

/*
 * Reads the device id, the secured flag, the OTP id and the firmware's state.
 *
 * The device id must be one of the supported parts.  A bus of the amplifier
 * being restricted makes it secured, in which case the firmware is loaded by
 * the BIOS and the protection status cannot be trusted to say whether it is
 * there.
 */
static int
amp_read_tail(
	struct cs35l56 *amp,
	struct cs35l56_identity *identity)
{
	uint32_t word;
	int error;

	/* Reads the device id and refuses a part this driver does not serve. */
	error = amp_read(amp, CS35L56_REG_DEVID, &word);
	if (error != 0)
		return error;

	identity->devid = word & CS35L56_DEVID_MASK;
	if (identity->devid != CS35L56_DEVID_35A54 &&
	    identity->devid != CS35L56_DEVID_35A56 &&
	    identity->devid != CS35L56_DEVID_35A57) {
		kern_logf("cs35l56: amp %u unknown devid %#x\n", amp->index, (unsigned)identity->devid);

		return ENODEV;
	}

	/* Any restricted bus makes the amplifier secured. */
	error = amp_read(amp, CS35L56_REG_DSP_RESTRICT_STS1, &word);
	if (error != 0)
		return error;

	identity->secured = 0;
	if ((word & CS35L56_RESTRICTED_MASK) != 0U)
		identity->secured = 1;

	/* Reads the one-time-programmable id. */
	error = amp_read(amp, CS35L56_REG_OTPID, &identity->otpid);
	if (error != 0)
		return error;

	/* Reads whether a firmware is loaded and its version. */
	error = amp_read(amp, CS35L56_REG_PROTECTION_STATUS, &word);
	if (error != 0)
		return error;

	identity->fw_missing = 0;
	if ((word & CS35L56_FIRMWARE_MISSING) != 0U)
		identity->fw_missing = 1;

	error = amp_read(amp, CS35L56_REG_FW_VER, &identity->fw_ver);
	if (error != 0)
		return error;

	/* Succeeded: the identity is complete. */
	return 0;
}

/*
 * Sleeps for a time on the bus's clock.
 */
static void
amp_pause_us(
	struct cs35l56 *amp,
	unsigned microseconds)
{
	const struct drv_ace_io *io;

	/* The bus's clock does the waiting. */
	io = amp->ctrl->io(amp->ctrl_ctx);
	io->sleep_us(io->context, microseconds);
}

/*
 * Reads the bus's clock.
 */
static uint64_t
amp_now_us(
	const struct cs35l56 *amp)
{
	const struct drv_ace_io *io;

	/* The bus's clock keeps the time. */
	io = amp->ctrl->io(amp->ctrl_ctx);

	return io->now_us(io->context);
}

/*
 * Names the kind of chip select of an amplifier for the log.
 */
static const char *
amp_cs_name(
	const struct cs35l56 *amp)
{
	/* The first select is a GPIO and the second is the master's own pin. */
	if (amp->cs == 0U)
		return "gpio";

	return "native";
}

/*
 * Names a state of an amplifier for the log.
 */
static const char *
amp_state_name(
	enum cs35l56_state state)
{
	/* Names the states of an amplifier. */
	switch (state) {
	case CS35L56_ABSENT:
		return "absent";
	case CS35L56_IDENTIFIED:
		return "identified";
	case CS35L56_STARTING:
		return "starting";
	case CS35L56_FW:
		return "fw";
	case CS35L56_READY:
		return "ready";
	case CS35L56_PLAYING:
		return "playing";
	case CS35L56_ROM_ONLY:
		return "rom-only";
	case CS35L56_FAILED:
		return "failed";
	case CS35L56_SUSPENDED:
		return "suspended";
	default:
		return "other";
	}
}
