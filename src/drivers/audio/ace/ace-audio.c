/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The audio framework side of the Intel ACE audio driver.
 */

#include <stddef.h>

#include <uapi/errno.h>

#include "ace-audio.h"

/*
 * Registers the device node with the audio framework.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_audio_publish(
	struct ace_controller *ctl)
{
	(void)ctl;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Removes the device node once.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_audio_withdraw(
	struct ace_controller *ctl)
{
	(void)ctl;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Puts the streams aside before the hardware is reset.
 *
 * The function has no implementation yet and does nothing.
 */
void
ace_audio_park(
	struct ace_controller *ctl,
	enum ace_park_reason why)
{
	(void)ctl;
	(void)why;
}

/*
 * Restarts the streams that were stalled.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_audio_unpark(
	struct ace_controller *ctl)
{
	(void)ctl;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Chooses the output and the input again from the jack, the amplifier
 * readiness and the requests, and applies the change.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_audio_route_update(
	struct ace_controller *ctl,
	const struct ace_cancel *cancel)
{
	(void)ctl;
	(void)cancel;

	/* Reports that the operation is not available. */
	return ENOSYS;
}
