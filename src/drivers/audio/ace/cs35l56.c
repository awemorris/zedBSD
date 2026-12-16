/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CS35L56 amplifier of the Intel ACE audio driver.
 */

#include <stddef.h>

#include <uapi/errno.h>

#include "cs35l56.h"

/*
 * Binds the amplifier to its codec and chip select.
 *
 * The function has no implementation yet and does nothing.
 */
void
cs35l56_bind(
	struct cs35l56 *amp,
	struct cs42l43 *codec,
	unsigned index,
	unsigned cs,
	struct mutex *amp_mutex)
{
	(void)amp;
	(void)codec;
	(void)index;
	(void)cs;
	(void)amp_mutex;
}

/*
 * Reads the identity of the amplifier without changing it.
 *
 * The function has no implementation yet and does nothing.
 */
int
cs35l56_identify(
	struct cs35l56 *amp,
	struct cs35l56_identity *identity)
{
	(void)amp;
	(void)identity;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Resets the amplifier and reads its identity again, to learn what its
 * firmware state is after a reset.
 *
 * The function has no implementation yet and does nothing.
 */
int
cs35l56_probe_reset(
	struct cs35l56 *amp,
	struct cs35l56_identity *after)
{
	(void)amp;
	(void)after;

	/* Reports that the operation is not available. */
	return ENOSYS;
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
