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

#include <uapi/errno.h>

#include "cs42l43.h"

/*
 * Binds the codec to a bus and a device number.
 *
 * The function has no implementation yet and does nothing.
 */
void
cs42l43_bind(
	struct cs42l43 *codec,
	struct sdw_bus *bus,
	unsigned dev_num)
{
	(void)codec;
	(void)bus;
	(void)dev_num;
}

/*
 * Reads the codec's identity without changing it.
 *
 * The function has no implementation yet and does nothing.
 */
int
cs42l43_probe(
	struct cs42l43 *codec,
	struct cs42l43_identity *identity)
{
	(void)codec;
	(void)identity;

	/* Reports that the operation is not available. */
	return ENOSYS;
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
 * The function has no implementation yet and does nothing.
 */
void
cs42l43_power_off(
	struct cs42l43 *codec)
{
	(void)codec;
}
