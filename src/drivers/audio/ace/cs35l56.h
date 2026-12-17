/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CS35L56 speaker amplifier reached through the codec's SPI master:
 * identification, reset, firmware, playback and protection monitoring.
 *
 * Every function except cs35l56_bind and the shutdown helper is called with
 * amp_mutex held, which the two amplifiers share, so their firmware downloads
 * run one after the other.  A transfer takes spi_mutex for its duration, and
 * a reset keeps it for the whole reset.
 */

#ifndef ACE_CS35L56_H
#define ACE_CS35L56_H

#include <stdint.h>

#include <drivers/kapi/lock.h>

#include "ace-fw.h"
#include "ace-io.h"
#include "cs35l56-cal.h"
#include "cs42l43.h"

/*
 * The states of one amplifier.
 *
 * ABSENT: not identified.  IDENTIFIED: the identity was read.  STARTING: it is
 * being reset.  FW: the firmware is being applied.  READY: usable.  PLAYING:
 * playing.  ROM_ONLY: no firmware file was available, so it cannot be used
 * for the speaker.  FAILED: a step failed.  SUSPENDED: powered down for
 * suspend.
 */
enum cs35l56_state {
	CS35L56_ABSENT,
	CS35L56_IDENTIFIED,
	CS35L56_STARTING,
	CS35L56_FW,
	CS35L56_READY,
	CS35L56_PLAYING,
	CS35L56_ROM_ONLY,
	CS35L56_FAILED,
	CS35L56_SUSPENDED
};

/*
 * How the firmware of an amplifier is brought up.
 *
 * NONE: no firmware is needed or available.  PATCH: the firmware is missing
 * and is downloaded.  REINIT: a firmware is running and only the tuning is
 * written again.
 */
enum cs35l56_fw_kind {
	CS35L56_FW_NONE,
	CS35L56_FW_PATCH,
	CS35L56_FW_REINIT
};

/*
 * One speaker amplifier.
 *
 * One instance stands for one amplifier on the codec's SPI bus; it is
 * initialised by cs35l56_bind and lives as long as the controller.  index is
 * 0 for the left amplifier and 1 for the right, cs is its chip select, and
 * amp_mutex is the lock the two amplifiers share.
 */
struct cs35l56 {
	/* fields: begin */
	struct cs42l43 *codec;
	/*
	 * The control bus the amplifier's frames go over, and the context its
	 * hooks take.  Bound to a codec, the bus is the codec's SPI master and
	 * the context is the codec; bound through the control bus of another
	 * driver, codec is NULL.
	 */
	const struct ace_ctrl_bus *ctrl;
	void *ctrl_ctx;
	unsigned index;
	unsigned cs;
	struct mutex *amp_mutex;
	enum cs35l56_state state;

	/*
	 * The addresses of the firmware status words of the silicon revision
	 * found by identification: the boot state and the power state.
	 * They are 0 until the amplifier was identified.
	 */
	uint32_t halo_state_reg;
	uint32_t pm_state_reg;

	/* How start decided the firmware is brought up; used by fw_apply. */
	enum cs35l56_fw_kind fw_kind;

	/* The interrupt masks start wrote, written again after a reset. */
	uint32_t irq_mask_1;
	uint32_t irq_mask_8;

	/* The playback level in quarter decibels, never above 0. */
	int volume;
	/* fields: end */
};

/*
 * What identification read from an amplifier.
 *
 * One instance is filled by cs35l56_identify or cs35l56_probe_reset: the
 * device id, the revision, the one-time-programmable id, the secured flag,
 * the firmware version and whether the firmware is missing.
 */
struct cs35l56_identity {
	/* fields: begin */
	unsigned reserved;
	uint32_t devid;		/* the device id, low 24 bits */
	uint32_t revid;		/* the revision, low byte */
	uint32_t otpid;		/* the one-time-programmable id */
	unsigned secured;	/* nonzero when a bus of the amplifier is restricted */
	uint32_t fw_ver;	/* the firmware version word: major, minor, patch */
	unsigned fw_missing;	/* nonzero when no firmware is loaded */
	unsigned b2_table;	/* nonzero when the later revision's status words are used */
	/* fields: end */
};

/*
 * What start found out about the firmware.
 *
 * One instance is filled by cs35l56_start for the caller, which uses it to
 * choose the firmware files.
 */
struct cs35l56_fw_state {
	/* fields: begin */
	unsigned reserved;
	/* Nonzero when start succeeded and the other fields are valid. */
	unsigned valid;
	/* Nonzero when no firmware was loaded after the reset: the patch path. */
	unsigned fw_missing;
	/* Nonzero when the amplifier is secured. */
	unsigned secured;
	/* The silicon revision byte, for example 0xB0. */
	uint32_t revid;
	/* The version word of the firmware that runs after the reset. */
	uint32_t fw_ver;
	/* The 12 one-time-programmable bytes the unique identifier is built from. */
	uint8_t otp[12];
	/* fields: end */
};

/*
 * Binds the amplifier to its codec and chip select.
 *
 * Input: amp, codec and amp_mutex are not NULL; index is 0 or 1; cs is the
 * chip select.
 * Output: the amplifier is initialised and the state is ABSENT.
 * Precondition: called once from attach, without any lock.
 * Errors: none.
 * Spec: none.
 * Untrusted input: not applicable.
 * Locks: none; called without any lock.
 */
void
cs35l56_bind(
	struct cs35l56 *amp,
	struct cs42l43 *codec,
	unsigned index,
	unsigned cs,
	struct mutex *amp_mutex);

/*
 * Reads the identity of the amplifier without changing it.
 *
 * Input: amp is bound; identity is not NULL.
 * Output: on success identity holds the values and the state is IDENTIFIED.
 * Precondition: the codec's SPI master is set up.
 * Errors: ENODEV when the device id is not a supported part, ETIMEDOUT when
 * the amplifier does not finish waking or booting, and the errors of a SPI
 * transfer.
 * Spec: the amplifier's register map.
 * Untrusted input: values are only decoded.
 * Locks: amp_mutex held by the caller; takes spi_mutex.
 */
int
cs35l56_identify(
	struct cs35l56 *amp,
	struct cs35l56_identity *identity);

/*
 * Resets the amplifier and reads its identity again, to learn what its
 * firmware state is after a reset.
 *
 * Input: amp is bound and identified; after is not NULL.
 * Output: on success the amplifier was reset without any other SPI traffic
 * in between and after holds the values read after the reset.
 * Precondition: the amplifier is not playing.
 * Errors: as cs35l56_identify, and ETIMEDOUT when the reset does not
 * complete.
 * Spec: the amplifier's reset procedure.
 * Untrusted input: values are only decoded.
 * Locks: amp_mutex held by the caller; takes spi_mutex.
 */
int
cs35l56_probe_reset(
	struct cs35l56 *amp,
	struct cs35l56_identity *after);

/*
 * Starts the amplifier: identifies, resets and configures it, and decides
 * the firmware path.
 *
 * Input: amp is bound; fw_state is not NULL; cancel may be NULL.
 * Output: on success the amplifier is configured for the serial port and
 * fw_state tells how its firmware is to be brought up.
 * Precondition: the codec's SPI master is set up.
 * Errors: as cs35l56_probe_reset, and ECANCELED on a stop request (checked
 * at least every 100 ms).
 * Spec: the amplifier's start-up procedure.
 * Untrusted input: values are only decoded.
 * Locks: amp_mutex held by the caller; takes spi_mutex.
 */
int
cs35l56_start(
	struct cs35l56 *amp,
	struct cs35l56_fw_state *fw_state,
	const struct ace_cancel *cancel);

/*
 * Applies the firmware files to the amplifier.
 *
 * Input: amp has been started; wmfw is the program image or NULL; bin is the
 * tuning image or NULL; cal is the calibration record or NULL; cancel may be
 * NULL.
 * Output: on success the firmware runs with its tuning and calibration, and
 * the state is READY.  With no usable file the state is ROM_ONLY.
 * Precondition: the files stay valid during the call.
 * Errors: EINVAL for a malformed file, ETIMEDOUT when the amplifier does not
 * come back, ECANCELED on a stop request (checked between transfers of at
 * most 1 KiB), and the errors of a SPI transfer.
 * Spec: the amplifier's firmware load procedure.
 * Untrusted input: the files are checked by the parsers before use.
 * Locks: amp_mutex held by the caller; takes spi_mutex for each transfer.
 */
int
cs35l56_fw_apply(
	struct cs35l56 *amp,
	const struct ace_fw_image *wmfw,
	const struct ace_fw_image *bin,
	const struct cs35l56_cal_entry *cal,
	const struct ace_cancel *cancel);

/*
 * Starts playback.
 *
 * Input: amp is READY.
 * Output: on success the amplifier plays and the state is PLAYING.
 * Precondition: none.
 * Errors: ETIMEDOUT when the amplifier does not reach the playing power
 * state within 50 ms, and the errors of a SPI transfer.
 * Spec: the amplifier's register map.
 * Untrusted input: not applicable.
 * Locks: amp_mutex held by the caller; takes spi_mutex.
 */
int
cs35l56_play(
	struct cs35l56 *amp);

/*
 * Pauses playback.
 *
 * Input: amp is PLAYING or READY.
 * Output: on success the amplifier is paused and the state is READY.
 * Precondition: none.
 * Errors: ETIMEDOUT when the amplifier does not acknowledge, and the errors
 * of a SPI transfer.
 * Spec: the amplifier's register map.
 * Untrusted input: not applicable.
 * Locks: amp_mutex held by the caller; takes spi_mutex.
 */
int
cs35l56_pause(
	struct cs35l56 *amp);

/*
 * Sets the playback level of the amplifier.
 *
 * Input: amp is bound; quarter_db is the level in quarter decibels.
 * Output: the level is remembered, limited to 0 dB and to -100 dB, and
 * written when the amplifier is READY or PLAYING; play writes it again.
 * Precondition: none.
 * Errors: the errors of a SPI transfer.
 * Spec: the amplifier's register map.
 * Untrusted input: any value is limited.
 * Locks: amp_mutex held by the caller; takes spi_mutex.
 */
int
cs35l56_volume_set(
	struct cs35l56 *amp,
	int quarter_db);

/*
 * Checks the amplifier for a protection event.
 *
 * Input: amp is bound; events is not NULL.
 * Output: on success *events holds the protection bits that are set.
 * Precondition: none.
 * Errors: the errors of a SPI transfer.
 * Spec: the amplifier's register map.
 * Untrusted input: the value is only returned.
 * Locks: amp_mutex held by the caller; takes spi_mutex.
 */
int
cs35l56_check(
	struct cs35l56 *amp,
	uint32_t *events);

/*
 * Prepares the amplifier for suspend.
 *
 * Input: amp is bound.
 * Output: on success the amplifier is paused, has reached a low power state
 * and the state is SUSPENDED.
 * Precondition: none.
 * Errors: ETIMEDOUT when it does not reach the low power state within
 * 300 ms, and the errors of a SPI transfer.  The state is SUSPENDED even on
 * error.
 * Spec: the amplifier's register map.
 * Untrusted input: not applicable.
 * Locks: amp_mutex held by the caller; takes spi_mutex.
 */
int
cs35l56_suspend(
	struct cs35l56 *amp);

/*
 * Pauses the amplifier for a reboot or power-off without waiting for locks.
 *
 * Input: amp is bound.
 * Output: when the SPI bus could be taken without waiting, the amplifier is
 * paused and the bus is released.
 * Precondition: the caller has taken amp_mutex without waiting.
 * Errors: EBUSY when the SPI bus is busy; nothing is written then.
 * Spec: the amplifier's register map.
 * Untrusted input: not applicable.
 * Locks: amp_mutex held by the caller; takes spi_mutex without waiting.
 */
int
cs35l56_shutdown(
	struct cs35l56 *amp);

/*
 * Decides how the firmware is to be brought up from what start found.
 *
 * Input: fw_state is not NULL.
 * Output: returns PATCH when the firmware is missing, REINIT when a firmware
 * runs, and NONE when the state is unusable or no firmware applies.
 * Precondition: none.
 * Errors: none.
 * Spec: the amplifier's firmware load procedure.
 * Untrusted input: not applicable.
 * Locks: none; the function is pure.
 */
enum cs35l56_fw_kind
cs35l56_fw_path(
	const struct cs35l56_fw_state *fw_state);

#endif
