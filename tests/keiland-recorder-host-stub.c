/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host build of the screen recorder has no hardware encoder: libmedia's
 * Vulkan Video encoder is replaced by one with no device, so that the software
 * encoder is used.  It also holds the disk that is nearly full, which the
 * recorder built with tests/keiland-recorder-host-full.h asks about.
 */

#include "userland/desktop/libmedia/media-private.h"

#include <errno.h>
#include <string.h>
#include <sys/statvfs.h>

static int stub_query(unsigned codec, struct media_encoder_info *infos, unsigned capacity, unsigned *count);
static int stub_open(const struct media_encoder_config *config, void **state);
int record_test_fstatvfs(int descriptor, struct statvfs *disk);

/* The absent hardware encoder. */
const struct media_encoder_ops media_vkvideo_encoder_ops = {
	.name = "test-none",
	.kind = MEDIA_ENCODER_HARDWARE,
	.query = stub_query,
	.open = stub_open,
};

/* A disk with 1 MB left for an unprivileged program. */
int
record_test_fstatvfs(
	int descriptor,
	struct statvfs *disk)
{
	(void)descriptor;

	/* 256 blocks of 4 KB. */
	memset(disk, 0, sizeof(*disk));
	disk->f_frsize = 4096U;
	disk->f_bavail = 256U;
	return 0;
}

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
