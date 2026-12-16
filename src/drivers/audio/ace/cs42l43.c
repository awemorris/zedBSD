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

#include <drivers/kapi/klog.h>
#include <uapi/errno.h>

#include "cs42l43-regs.h"
#include "cs42l43.h"

/* Forward declarations of the static functions. */
static unsigned cs42l43_firmware_rev(uint32_t word);
static unsigned cs42l43_bios_rev(uint32_t word);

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

	major = word & CS42L43_FW_MAJOR_MASK;
	minor = word & CS42L43_FW_MINOR_MASK;
	subminor = word & CS42L43_FW_SUBMINOR_MASK;

	/* Major goes to bits 15:12, minor to 11:8 and subminor to 7:0. */
	return (unsigned)((major << 12) | (minor << 4) | (subminor >> 8));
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

	major = word & CS42L43_BIOS_MAJOR_MASK;
	minor = word & CS42L43_BIOS_MINOR_MASK;
	subminor = word & CS42L43_BIOS_SUBMINOR_MASK;

	/* The three fields sit 16 bits higher, so shift them down together. */
	return (unsigned)(((major << 12) | (minor << 4) | (subminor >> 8)) >> 16);
}

/*
 * Reads the codec's identity without changing it.
 */
int
cs42l43_probe(
	struct cs42l43 *codec,
	struct cs42l43_identity *identity)
{
	struct cs42l43_identity found;
	uint32_t word;
	const char *mcu;
	int error;

	/* Refuses a missing argument or a codec that is not bound. */
	if (codec == NULL || identity == NULL || codec->bus == NULL)
		return EINVAL;

	mutex_lock(&codec->codec_mutex);

	/* The hardware requires this before any read while the clock is off. */
	error = sdw_bus_write32(codec->bus, codec->dev_num,
				CS42L43_REG_OSC_DIV_SEL, CS42L43_OSC_DIV2_EN);
	if (error != 0) {
		mutex_unlock(&codec->codec_mutex);
		return error;
	}

	/* Reads the device id and rejects every part but the supported one. */
	found.reserved = 0;
	error = sdw_bus_read32(codec->bus, codec->dev_num, CS42L43_REG_DEVID,
			       &word);
	if (error != 0) {
		mutex_unlock(&codec->codec_mutex);
		return error;
	}
	found.devid = word;
	if (word == CS42L43B_DEVID_VALUE) {
		kern_logf("cs42l43: variant B (devid %#x) is not supported\n",
			  (unsigned)word);
		mutex_unlock(&codec->codec_mutex);
		return ENOTSUP;
	}
	if (word != CS42L43_DEVID_VALUE) {
		kern_logf("cs42l43: unrecognised devid %#x\n", (unsigned)word);
		mutex_unlock(&codec->codec_mutex);
		return ENODEV;
	}

	/* The revisions are for the log only. */
	error = sdw_bus_read32(codec->bus, codec->dev_num, CS42L43_REG_REVID,
			       &found.revid);
	if (error == 0)
		error = sdw_bus_read32(codec->bus, codec->dev_num,
				       CS42L43_REG_OTP_REVISION_ID, &found.otp);

	/* The processor's firmware and BIOS revisions. */
	if (error == 0)
		error = sdw_bus_read32(codec->bus, codec->dev_num,
				       CS42L43_REG_MCU_SW_REV, &word);
	if (error != 0) {
		mutex_unlock(&codec->codec_mutex);
		return error;
	}
	found.mcu_rev = cs42l43_firmware_rev(word);
	found.bios_rev = cs42l43_bios_rev(word);
	found.patched = found.mcu_rev != CS42L43_MCU_ROM_REV ||
			found.bios_rev != CS42L43_MCU_ROM_BIOS_REV;
	found.shadow = found.mcu_rev >= CS42L43_MCU_SHADOW_REV ||
		       found.bios_rev >= CS42L43_BIOS_SHADOW_REV;

	/* The hardware lock decides whether an unpatched part can be used. */
	error = sdw_bus_read32(codec->bus, codec->dev_num,
			       CS42L43_REG_BOOT_CONTROL, &word);
	if (error != 0) {
		mutex_unlock(&codec->codec_mutex);
		return error;
	}
	found.hw_lock = (word & CS42L43_BOOT_CONTROL_HW_LOCK) != 0U;

	/* Names the processor's state for the log: shadow implies patched. */
	if (found.shadow != 0U)
		mcu = "shadow";
	else if (found.patched != 0U)
		mcu = "patched";
	else
		mcu = "rom";
	kern_logf("cs42l43: devid %#x rev %#x mcu %s fw %#x bios %#x lock %s\n",
		  (unsigned)found.devid, (unsigned)found.revid, mcu,
		  found.mcu_rev, found.bios_rev,
		  found.hw_lock != 0U ? "yes" : "no");

	/* Succeeded: the identity is known. */
	codec->state = CS42L43_IDENTIFIED;
	*identity = found;
	mutex_unlock(&codec->codec_mutex);
	return 0;
}

/*
 * Boots the codec: decides from the processor state, loads the patch when it
 * is needed, resets the codec, applies the register patch and starts the
 * clock domain.
 *
 * The function has no implementation yet and does nothing.
 */
int
cs42l43_boot(
	struct cs42l43 *codec,
	const struct ace_fw_image *patch,
	const struct ace_cancel *cancel)
{
	(void)codec;
	(void)patch;
	(void)cancel;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Takes a reference on the codec's clock, starting it when it was off.
 *
 * The function has no implementation yet and does nothing.
 */
int
cs42l43_pll_get(
	struct cs42l43 *codec,
	const struct ace_cancel *cancel)
{
	(void)codec;
	(void)cancel;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Drops a reference on the codec's clock, stopping it at the last one.
 *
 * The function has no implementation yet and does nothing.
 */
void
cs42l43_pll_put(
	struct cs42l43 *codec)
{
	(void)codec;
}

/*
 * Selects the output and the input of the codec.
 *
 * The function has no implementation yet and does nothing.
 */
int
cs42l43_route_set(
	struct cs42l43 *codec,
	enum cs42l43_out out,
	enum cs42l43_in in,
	const struct ace_cancel *cancel)
{
	(void)codec;
	(void)out;
	(void)in;
	(void)cancel;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Mutes or unmutes the outputs.
 *
 * The function has no implementation yet and does nothing.
 */
int
cs42l43_mute(
	struct cs42l43 *codec,
	int mute)
{
	(void)codec;
	(void)mute;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Sets the volume of the current output.
 *
 * The function has no implementation yet and does nothing.
 */
int
cs42l43_volume_set(
	struct cs42l43 *codec,
	const struct audio_volume *volume)
{
	(void)codec;
	(void)volume;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Serves the interrupt of the codec.
 *
 * The function has no implementation yet and does nothing.
 */
int
cs42l43_alert_service(
	struct cs42l43 *codec,
	struct cs42l43_events *events)
{
	(void)codec;
	(void)events;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Reads what is plugged into the jack.
 *
 * The function has no implementation yet and does nothing.
 */
int
cs42l43_jack_state(
	struct cs42l43 *codec,
	enum cs42l43_jack *jack)
{
	(void)codec;
	(void)jack;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Reads the codec's reset-indicator register.
 *
 * The function has no implementation yet and does nothing.
 */
int
cs42l43_relid(
	struct cs42l43 *codec,
	uint32_t *relid)
{
	(void)codec;
	(void)relid;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Powers the codec down: stops the clock and the jack bias.
 *
 * Nothing starts the clock yet, so this only forgets the references.
 */
void
cs42l43_power_off(
	struct cs42l43 *codec)
{
	if (codec == NULL || codec->bus == NULL)
		return;

	mutex_lock(&codec->codec_mutex);
	codec->pll_refs = 0;
	codec->jack_pll = 0;
	codec->state = CS42L43_NONE;
	mutex_unlock(&codec->codec_mutex);
}
