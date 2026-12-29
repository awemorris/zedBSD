/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CS42L43 audio codec: identification, boot, clock, routes, volume,
 * jack detection and the service of its interrupts, all through the
 * SoundWire bus.
 *
 * Every public function except cs42l43_bind takes the codec lock
 * (codec_mutex) inside and must be called without it.  The codec's internal
 * SPI master is a separate module that does not take the codec lock.
 */

#ifndef CS42L43_H
#define CS42L43_H

#include <stdint.h>

#include <drivers/kapi/lock.h>
#include <uapi/audio.h>

#include "ace-fw.h"
#include "ace-io.h"
#include "cs42l43-seq.h"
#include "sdw-bus.h"

/*
 * The states of the codec.
 *
 * NONE: not enumerated.  IDENTIFIED: the identity was read.  BOOTING: the
 * boot procedure runs.  BOOTING_RESET: the codec is resetting itself and
 * disappearing from the bus is expected.  READY: usable.  LOST: it
 * disappeared unexpectedly.  FAILED: boot failed.
 */
enum cs42l43_state {
	CS42L43_NONE,
	CS42L43_IDENTIFIED,
	CS42L43_BOOTING,
	CS42L43_BOOTING_RESET,
	CS42L43_READY,
	CS42L43_LOST,
	CS42L43_FAILED
};

/*
 * The codec.
 *
 * One instance stands for the codec on the bus.  It is initialised by
 * cs42l43_bind and lives as long as the controller.  codec_mutex guards the
 * state and the clock reference counts; spi_mutex guards the internal SPI
 * master and each transfer on it.  pll_refs counts the holders of the clock
 * (the playback and recording streams and the jack detection); jack_pll is
 * nonzero when jack detection holds one of them.
 */
struct cs42l43 {
	/* fields: begin */
	struct sdw_bus *bus;
	unsigned dev_num;
	struct mutex codec_mutex;
	struct mutex spi_mutex;
	enum cs42l43_state state;
	unsigned pll_refs;
	unsigned jack_pll;
	unsigned hp_on;		/* nonzero while the headphone amplifier is enabled */
	unsigned muted;		/* nonzero while cs42l43_mute holds the outputs silent */
	unsigned user_muted;	/* the mute the mixer's volume asked for */
	uint32_t volume_left;	/* the headphone volume step of the left channel */
	uint32_t volume_right;	/* the headphone volume step of the right channel */
	enum cs42l43_out out;	/* the output the last route selected */
	unsigned asp_on;	/* nonzero while the serial port toward the speaker amplifiers runs */
	unsigned spk_on;	/* nonzero while the codec's amplifiers for the tweeters are enabled */
	uint32_t speaker_left;	/* the speaker level of the left channel, in the volume step code */
	uint32_t speaker_right;	/* the speaker level of the right channel, in the volume step code */
	unsigned hs_bias;	/* nonzero while the headset microphone's bias may be on */

	/*
	 * The value of the pin control register while the first amplifier's
	 * chip select is idle (guarded by spi_mutex).  A transfer asserts the
	 * select by clearing the level bit of this value and writing it, so
	 * it needs no read of the register.
	 */
	uint32_t spi_gpio;

	/*
	 * The chip selects, one bit each, that were asserted and not yet
	 * released (guarded by spi_mutex).  A transfer whose release failed
	 * leaves its bit set, and the next transfer releases that select
	 * before it asserts its own.
	 */
	unsigned spi_held;
	/* fields: end */
};

/*
 * The identity of the codec as read from it.
 *
 * One instance is filled by cs42l43_probe for logging and for the boot
 * decision.
 */
struct cs42l43_identity {
	/* fields: begin */
	unsigned reserved;
	uint32_t devid;		/* the device id register */
	uint32_t revid;		/* the revision register */
	uint32_t otp;		/* the one-time-programmable revision */
	unsigned mcu_rev;	/* the processor firmware revision, 0xMmss */
	unsigned bios_rev;	/* the BIOS revision, 0xMmss */
	unsigned patched;	/* nonzero when either revision differs from the ROM's */
	unsigned shadow;	/* nonzero when the shadow registers are required */
	unsigned hw_lock;	/* nonzero when the processor is hardware locked */
	/* fields: end */
};

/*
 * The interrupt events one service pass found.
 *
 * One instance is filled by cs42l43_alert_service.
 */
struct cs42l43_events {
	/* fields: begin */
	unsigned reserved;
	unsigned tip_plug;	/* nonzero when the tip contact reported a plug */
	unsigned tip_unplug;	/* nonzero when the tip contact reported an unplug */
	unsigned detect_done;	/* nonzero when the headset type detect reported its end */
	/* fields: end */
};

/*
 * Binds the codec to a bus and a device number.
 *
 * Input: codec and bus are not NULL; dev_num is the device number from
 * enumeration.
 * Output: both mutexes are initialised and the state is NONE.
 * Precondition: called once from attach, or again with the new device
 * number after a re-enumeration, with the worker not running a codec
 * function.
 * Errors: none.
 * Spec: none.
 * Untrusted input: not applicable.
 * Locks: none; called without any lock.
 */
void
cs42l43_bind(
	struct cs42l43 *codec,
	struct sdw_bus *bus,
	unsigned dev_num);

/*
 * Reads the codec's identity without changing it.
 *
 * Input: codec is bound; identity is not NULL.
 * Output: on success identity holds the device id, revision, processor and
 * BIOS versions and the hardware-lock state, and the codec state is
 * IDENTIFIED.
 * Precondition: the peripheral is initialised on the bus.
 * Errors: ENODEV when the device id is not the supported part, ENOTSUP for the
 * variant that is not supported, and the errors of a bus read.
 * Spec: none; the registers are the vendor's.
 * Untrusted input: values are only decoded.
 * Locks: takes codec_mutex then sdw_mutex; the caller may hold ctl_mutex and
 * amp_mutex.
 */
int
cs42l43_probe(
	struct cs42l43 *codec,
	struct cs42l43_identity *identity);

/*
 * Boots the codec: decides from the processor state, loads the patch when it
 * is needed, resets the codec, applies the register patch and starts the
 * clock domain.
 *
 * Input: codec is identified; patch is the patch file contents, or NULL when
 * no patch is available; cancel may be NULL.
 * Output: on success the state is READY.  When the codec chip was reset the
 * clock reference counts are cleared.
 * Precondition: called from the worker; the caller holds no lock.
 * Errors: ENOENT when a patch is needed and patch is NULL, EPERM when the
 * processor is locked, ETIMEDOUT when the codec does not return or a poll
 * does not finish, ECANCELED on a stop request (checked at least every
 * 100 ms), and the errors of a bus access.
 * Spec: none; the procedure is the vendor's.
 * Untrusted input: the patch header is checked before any word is written.
 * Locks: takes codec_mutex then sdw_mutex; the caller may hold ctl_mutex.
 */
int
cs42l43_boot(
	struct cs42l43 *codec,
	const struct ace_fw_image *patch,
	const struct ace_cancel *cancel);

/*
 * Takes a reference on the codec's clock, starting it when it was off.
 *
 * Input: codec is READY; cancel may be NULL (prepare passes NULL).
 * Output: on success the clock runs and the count is one higher.  On error
 * the count is unchanged and a clock that was half started is stopped.
 * Precondition: none.
 * Errors: EIO and ETIMEDOUT for a failed start, ECANCELED on a stop request.
 * Spec: none.
 * Untrusted input: not applicable.
 * Locks: takes codec_mutex then sdw_mutex; the caller may hold ctl_mutex.
 */
int
cs42l43_pll_get(
	struct cs42l43 *codec,
	const struct ace_cancel *cancel);

/*
 * Drops a reference on the codec's clock, stopping it at the last one.
 *
 * Input: codec is bound.
 * Output: the count is one lower even when a register write fails; at 0 the
 * clock is stopped, best effort.  A call at a count of 0 is logged and
 * changes nothing.  It may be called for a lost codec.
 * Precondition: none.
 * Errors: none.
 * Spec: none.
 * Untrusted input: not applicable.
 * Locks: takes codec_mutex then sdw_mutex; the caller may hold ctl_mutex.
 */
void
cs42l43_pll_put(
	struct cs42l43 *codec);

/*
 * Selects the output and the input of the codec.
 *
 * Input: codec is READY; out and in are values of the enumerations; cancel
 * may be NULL.
 * Output: on success the route registers hold the selection.
 * Precondition: none.
 * Errors: EINVAL for a bad value, ETIMEDOUT for a start-up poll that
 * fails, ECANCELED on a stop request, and the errors of a bus access.
 * Spec: none.
 * Untrusted input: values are checked.
 * Locks: takes codec_mutex then sdw_mutex; the caller may hold ctl_mutex.
 */
int
cs42l43_route_set(
	struct cs42l43 *codec,
	enum cs42l43_out out,
	enum cs42l43_in in,
	const struct ace_cancel *cancel);

/*
 * Mutes or unmutes the outputs.
 *
 * Input: codec is READY; mute is nonzero to mute.
 * Output: on success the outputs follow.
 * Precondition: none.
 * Errors: the errors of a bus access.
 * Spec: none.
 * Untrusted input: not applicable.
 * Locks: takes codec_mutex then sdw_mutex; the caller may hold ctl_mutex.
 */
int
cs42l43_mute(
	struct cs42l43 *codec,
	int mute);

/*
 * Sets the volume of the current output.
 *
 * Input: codec is READY; volume is not NULL; each channel is 0 to 100
 * percent and muted is 0 or 1.
 * Output: on success the registers hold the converted values; for the
 * speaker the level never exceeds 0 dB.
 * Precondition: none.
 * Errors: EINVAL for a value out of range, and the errors of a bus access.
 * Spec: none.
 * Untrusted input: values are range checked.
 * Locks: takes codec_mutex then sdw_mutex; the caller may hold ctl_mutex.
 */
int
cs42l43_volume_set(
	struct cs42l43 *codec,
	const struct audio_volume *volume);

/*
 * Serves the interrupt of the codec.
 *
 * Input: codec is READY; events is not NULL.
 * Output: on success the codec's pending interrupt registers have been read
 * and acknowledged and events describes them.
 * Precondition: the bus lock is not held.
 * Errors: the errors of a bus access.
 * Spec: none.
 * Untrusted input: values are only decoded.
 * Locks: takes codec_mutex then sdw_mutex; the caller holds no sdw_mutex.
 */
int
cs42l43_alert_service(
	struct cs42l43 *codec,
	struct cs42l43_events *events);

/*
 * Reads what is plugged into the jack.
 *
 * Input: codec is READY; jack is not NULL.
 * Output: on success *jack is the detected state.
 * Precondition: jack detection was enabled by the route set-up.
 * Errors: ETIMEDOUT when detection does not finish, and the errors of a bus
 * access.
 * Spec: none.
 * Untrusted input: values are only decoded.
 * Locks: takes codec_mutex then sdw_mutex; the caller may hold ctl_mutex.
 */
int
cs42l43_jack_state(
	struct cs42l43 *codec,
	enum cs42l43_jack *jack);

/*
 * Reads the codec's reset-indicator register.
 *
 * Input: codec is bound; relid is not NULL.
 * Output: on success *relid is the register value, which is 0 when the codec
 * chip was reset since it was last patched.
 * Precondition: the peripheral is initialised on the bus.
 * Errors: the errors of a bus read.
 * Spec: none.
 * Untrusted input: the value is only returned.
 * Locks: takes codec_mutex then sdw_mutex; the caller may hold ctl_mutex.
 */
int
cs42l43_relid(
	struct cs42l43 *codec,
	uint32_t *relid);

/*
 * Powers the codec down: stops the clock and the jack bias.
 *
 * Input: codec is bound.
 * Output: the clock and bias are off, and the clock reference counts and the
 * jack reference are 0, best effort.
 * Precondition: no stream holds a reference.
 * Errors: none; failures are logged.
 * Spec: none.
 * Untrusted input: not applicable.
 * Locks: takes codec_mutex then sdw_mutex; the caller may hold ctl_mutex.
 */
void
cs42l43_power_off(
	struct cs42l43 *codec);

#endif
