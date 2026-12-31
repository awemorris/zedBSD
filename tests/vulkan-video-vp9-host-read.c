/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The renderer's side of tests/vulkan-video-vp9-host-test.c: reads a VP9
 * picture record's fields with the reader the GPU drivers share
 * (src/drivers/gpu/video/vp9-picture.c).  It is a file of its own because
 * the kernel's and libvulkan's headers cannot be seen together.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "drivers/gpu/i915/vk/vk-codec.h"
#include "drivers/gpu/video/vp9-picture.h"

int vp9_host_read(const uint8_t *bytes, size_t size, struct drv_gpu_vp9_picture *picture, size_t *consumed);

/* Reads the fields, and reports how many bytes the reader took. */
int
vp9_host_read(
	const uint8_t *bytes,
	size_t size,
	struct drv_gpu_vp9_picture *picture,
	size_t *consumed)
{
	struct i915_wire_reader reader;
	int error;

	/* Starts at the first field of the record. */
	memset(&reader, 0, sizeof(reader));
	reader.base = bytes;
	reader.size = size;

	/* Reads with the common part. */
	error = drv_gpu_vp9_picture_read(&reader, picture);
	*consumed = reader.offset;

	/* Succeeded: the reader's verdict. */
	return error;
}
