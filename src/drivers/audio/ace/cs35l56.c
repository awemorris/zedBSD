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
 * address and the padding and receives the value.
 *
 * Procedure referenced: Linux 7.1 sound/soc/codecs/cs35l56-shared.c
 * (cs35l56_hw_init, cs35l56_issue_wake_event, cs35l56_wait_for_firmware_boot,
 * cs35l56_read_prot_status, cs35l56_spi_system_reset, cs35l56_regmap_spi) and
 * include/sound/cs35l56.h (cs35l56_spi_payload).
 */

#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <uapi/errno.h>

#include "ace-internal.h"
#include "cs35l56-regs.h"
#include "cs35l56.h"

/*
 * The bytes of an SPI frame: the address, the padding and the value.
 */
#define AMP_FRAME_ADDRESS_BYTES	4U
#define AMP_FRAME_PAD_BYTES	2U
#define AMP_FRAME_VALUE_BYTES	4U
#define AMP_FRAME_HEADER_BYTES	(AMP_FRAME_ADDRESS_BYTES + AMP_FRAME_PAD_BYTES)
#define AMP_FRAME_WRITE_BYTES	(AMP_FRAME_HEADER_BYTES + AMP_FRAME_VALUE_BYTES)

/* The top bit of the address of a frame marks a read. */
#define AMP_FRAME_READ_FLAG	0x80000000U

/* The conditions a poll waits for. */
enum amp_poll_kind {
	AMP_POLL_BOOT_DONE,
	AMP_POLL_MAILBOX_ANSWER
};

/* Forward declarations of the static functions. */
static int amp_read_locked(struct cs35l56 *amp, uint32_t address, uint32_t *value);
static int amp_write_locked(struct cs35l56 *amp, uint32_t address, uint32_t value);
static int amp_read(struct cs35l56 *amp, uint32_t address, uint32_t *value);
static int amp_poll(struct cs35l56 *amp, uint32_t address, enum amp_poll_kind kind);
static int amp_poll_matches(enum amp_poll_kind kind, uint32_t value);
static void amp_wake(struct cs35l56 *amp);
static void amp_select_table(struct cs35l56 *amp, uint32_t revid, struct cs35l56_identity *identity);
static int amp_read_tail(struct cs35l56 *amp, struct cs35l56_identity *identity);
static void amp_pause_us(struct cs35l56 *amp, unsigned microseconds);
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
	/* Remembers where the amplifier is and which lock guards it. */
	amp->codec = codec;
	amp->index = index;
	amp->cs = cs;
	amp->amp_mutex = amp_mutex;

	/* Nothing is known of the silicon yet. */
	amp->state = CS35L56_ABSENT;
	amp->halo_state_reg = 0;
	amp->pm_state_reg = 0;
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
	if (amp == NULL || identity == NULL || amp->codec == NULL || amp->amp_mutex == NULL)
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
	error = amp_poll(amp, amp->halo_state_reg, AMP_POLL_BOOT_DONE);
	if (error != 0) {
		kern_logf("cs35l56: amp %u firmware boot not done: %d\n", amp->index, error);

		return error;
	}

	/* Reads the device id, the secured flag, the OTP id and the firmware state. */
	error = amp_read_tail(amp, identity);
	if (error != 0)
		return error;

	/* Reports what was found, before any reset. */
	kern_logf("cs35l56: amp %u cs %s devid %#x rev %#x otp %#x secured %s fw %#x missing %u\n",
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
	if (amp == NULL || after == NULL || amp->codec == NULL || amp->amp_mutex == NULL)
		return EINVAL;

	/* The caller keeps the amplifiers one at a time. */
	ACE_ASSERT_HELD(amp->amp_mutex);

	/* The status words are known only after identification. */
	if (amp->halo_state_reg == 0U)
		return EINVAL;

	/*
	 * The two writes of the reset follow each other on the bus with no
	 * other transfer between them, since the amplifier does not answer
	 * another one while it resets.  The bus stays taken across the waits.
	 */
	cs42l43_spi_lock(amp->codec);

	error = amp_write_locked(amp, CS35L56_REG_MBOX_1, CS35L56_MBOX_CMD_SYSTEM_RESET);
	if (error == 0)
		amp_pause_us(amp, CS35L56_RESET_SETTLE_US);

	/* The second write marks the end of the reset. */
	if (error == 0)
		error = amp_write_locked(amp, CS35L56_REG_MBOX_1_RAW, CS35L56_MBOX_CMD_PING);

	if (error == 0)
		amp_pause_us(amp, CS35L56_RESET_SETTLE_US);

	cs42l43_spi_unlock(amp->codec);

	/* Reports a frame the master could not send. */
	if (error != 0)
		return error;

	/* The mailbox answers once the amplifier has restarted. */
	error = amp_poll(amp, CS35L56_REG_MBOX_2, AMP_POLL_MAILBOX_ANSWER);
	if (error != 0) {
		kern_logf("cs35l56: amp %u reset did not complete: %d\n", amp->index, error);

		return error;
	}

	/* Only then is the firmware's boot state worth reading. */
	error = amp_poll(amp, amp->halo_state_reg, AMP_POLL_BOOT_DONE);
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
	kern_logf("cs35l56: amp %u after reset fw %#x missing %u secured %s state %s\n",
		  amp->index, (unsigned)after->fw_ver, after->fw_missing,
		  after->secured != 0U ? "yes" : "no", amp_state_name(amp->state));

	/* Succeeded: after holds the identity after the reset. */
	return 0;
}

/*
 * Starts the amplifier: identifies, resets and configures it, and decides
 * the firmware path.
 *
 * The function has no implementation yet and does nothing.
 */
int
cs35l56_start(
	struct cs35l56 *amp,
	struct cs35l56_fw_state *fw_state,
	const struct ace_cancel *cancel)
{
	(void)amp;
	(void)fw_state;
	(void)cancel;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Applies the firmware files to the amplifier.
 *
 * The function has no implementation yet and does nothing.
 */
int
cs35l56_fw_apply(
	struct cs35l56 *amp,
	const struct ace_fw_image *wmfw,
	const struct ace_fw_image *bin,
	const struct cs35l56_cal_entry *cal,
	const struct ace_cancel *cancel)
{
	(void)amp;
	(void)wmfw;
	(void)bin;
	(void)cal;
	(void)cancel;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Starts playback.
 *
 * The function has no implementation yet and does nothing.
 */
int
cs35l56_play(
	struct cs35l56 *amp)
{
	(void)amp;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Pauses playback.
 *
 * The function has no implementation yet and does nothing.
 */
int
cs35l56_pause(
	struct cs35l56 *amp)
{
	(void)amp;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Checks the amplifier for a protection event.
 *
 * The function has no implementation yet and does nothing.
 */
int
cs35l56_check(
	struct cs35l56 *amp,
	uint32_t *events)
{
	(void)amp;
	(void)events;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Prepares the amplifier for suspend.
 *
 * The function has no implementation yet and does nothing.
 */
int
cs35l56_suspend(
	struct cs35l56 *amp)
{
	(void)amp;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Pauses the amplifier for a reboot or power-off without waiting for locks.
 *
 * The function has no implementation yet and does nothing.
 */
int
cs35l56_shutdown(
	struct cs35l56 *amp)
{
	(void)amp;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Decides how the firmware is to be brought up from what start found.
 *
 * The function has no implementation yet and does nothing.
 */
enum cs35l56_fw_kind
cs35l56_fw_path(
	const struct cs35l56_fw_state *fw_state)
{
	(void)fw_state;

	/* Reports that the operation is not available. */
	return (enum cs35l56_fw_kind)0;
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
	error = cs42l43_spi_transfer(amp->codec, amp->cs, tx, sizeof(tx), rx, sizeof(rx));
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
	error = cs42l43_spi_transfer(amp->codec, amp->cs, tx, sizeof(tx), NULL, 0);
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
	cs42l43_spi_lock(amp->codec);

	error = amp_read_locked(amp, address, value);

	cs42l43_spi_unlock(amp->codec);

	/* Reports a frame the master could not send. */
	if (error != 0)
		return error;

	/* Succeeded: *value holds the register. */
	return 0;
}

/*
 * Tells whether a polled value is the one waited for.
 *
 * A boot is done when the state is 2 or more and below 0xFFFF, an unreadable
 * bus reading as all ones.  The mailbox has answered when it holds neither 0
 * nor all ones.
 */
static int
amp_poll_matches(
	enum amp_poll_kind kind,
	uint32_t value)
{
	/* The firmware's state word. */
	if (kind == AMP_POLL_BOOT_DONE) {
		if (value >= CS35L56_HALO_STATE_BOOT_DONE && value < CS35L56_HALO_STATE_LIMIT)
			return 1;

		return 0;
	}

	/* The mailbox word. */
	if (value != 0U && value != 0xFFFFFFFFU)
		return 1;

	return 0;
}

/*
 * Waits until a register of the amplifier has the value a boot leaves.
 *
 * The register is read first and the clock looked at after, with one more
 * read once the time is up, because a sleep can step over the end of the
 * time while the condition came true.
 */
static int
amp_poll(
	struct cs35l56 *amp,
	uint32_t address,
	enum amp_poll_kind kind)
{
	const struct drv_ace_io *io;
	uint64_t started;
	uint32_t value;
	int expired;
	int matches;
	int error;

	/* The time is measured with the bus's clock. */
	io = amp->codec->bus->io;
	started = io->now_us(io->context);
	expired = 0;

	/* Reads until the value is right or the time is up. */
	for (;;) {
		error = amp_read(amp, address, &value);
		if (error != 0)
			return error;

		/* Succeeded: the boot is over. */
		matches = amp_poll_matches(kind, value);
		if (matches != 0)
			return 0;

		/* The last look after the time ran out found nothing. */
		if (expired != 0)
			return ETIMEDOUT;

		/* The time is up: one more look, without waiting. */
		if (io->now_us(io->context) - started >= CS35L56_BOOT_TIMEOUT_US) {
			expired = 1;

			continue;
		}

		amp_pause_us(amp, CS35L56_BOOT_POLL_US);
	}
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
	if (revision != CS35L56_REVID_B2) {
		kern_logf("cs35l56: amp %u rev %#x treated as b2\n", amp->index, (unsigned)revision);
	}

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
	io = amp->codec->bus->io;
	io->sleep_us(io->context, microseconds);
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
	/* Names the states the probe can leave an amplifier in. */
	switch (state) {
	case CS35L56_ABSENT:
		return "absent";
	case CS35L56_IDENTIFIED:
		return "identified";
	default:
		return "other";
	}
}
