/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host build of the screen recorder has no hardware encoder: libmedia's
 * Vulkan Video encoder is replaced by one with no device, so that the software
 * encoder is used.
 */

#include "userland/desktop/libmedia/media-private.h"

#include <errno.h>

static int stub_query(unsigned codec, struct media_encoder_info *infos, unsigned capacity, unsigned *count);
static int stub_open(const struct media_encoder_config *config, void **state);

/* The absent hardware encoder. */
const struct media_encoder_ops media_vkvideo_encoder_ops = {
	.name = "test-none",
	.kind = MEDIA_ENCODER_HARDWARE,
	.query = stub_query,
	.open = stub_open,
};

/* It lists nothing. */
static int
stub_query(
	unsigned codec,
	struct media_encoder_info *infos,
	unsigned capacity,
	unsigned *count)
{
	(void)codec;
	(void)infos;
	(void)capacity;

	/* No rows. */
	*count = 0;
	return 0;
}

/* And opens nothing. */
static int
stub_open(
	const struct media_encoder_config *config,
	void **state)
{
	(void)config;
	(void)state;

	/* No device. */
	return MEDIA_PROBLEM_DEVICE;
}
