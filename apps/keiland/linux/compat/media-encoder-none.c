/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The video encoder where libmedia is not built: Linux and FreeBSD.
 *
 * The compositor's network display (netdisp.c) and RDP headless session
 * (rdp-headless.c) encode the screen with libmedia's media_encoder_*.
 * Linux and FreeBSD do not build libmedia, so an encoder cannot be made
 * here: creating one answers ENOTSUP, which both of them already handle as
 * a session that cannot start, and the calls on an encoder are never made.
 * media_encoder_backend() names no back end, whatever it is given.
 * The declarations are libmedia's (userland/desktop/libmedia/media-encoder.h).
 */

#include "userland/desktop/libmedia/media-encoder.h"

#include <errno.h>
#include <stddef.h>

/*
 * Makes no encoder: there is no back end to encode with.
 */
int
media_encoder_create(
	const struct media_encoder_config *config,
	struct media_encoder **encoder)
{
	/* No encoder is given. */
	(void)config;
	if (encoder != NULL)
		*encoder = NULL;
	return ENOTSUP;
}

/*
 * Takes no picture: there is no encoder to take it.
 */
int
media_encoder_send(
	struct media_encoder *encoder,
	const struct media_encoder_picture *picture,
	int64_t time_us,
	unsigned flags)
{
	/* Nothing is sent. */
	(void)encoder;
	(void)picture;
	(void)time_us;
	(void)flags;
	return ENOTSUP;
}

/*
 * Gives no packet: there is no encoder to take one from.
 */
int
media_encoder_receive(
	struct media_encoder *encoder,
	unsigned flags,
	struct media_encoded *packet)
{
	/* Nothing is received. */
	(void)encoder;
	(void)flags;
	(void)packet;
	return ENOTSUP;
}

/*
 * Changes no quantizer: there is no encoder.
 */
int
media_encoder_set_quantizer(
	struct media_encoder *encoder,
	unsigned qp)
{
	/* Nothing is changed. */
	(void)encoder;
	(void)qp;
	return ENOTSUP;
}

/*
 * Closes nothing: no encoder was made.
 */
void
media_encoder_close(
	struct media_encoder *encoder)
{
	/* There is nothing to let go of. */
	(void)encoder;
}

/*
 * Names no back end: there is no encoder.
 */
const char *
media_encoder_backend(
	const struct media_encoder *encoder)
{
	/* No encoder has a back end. */
	(void)encoder;
	return "";
}
