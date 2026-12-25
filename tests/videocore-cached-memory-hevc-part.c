/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The HEVC half of tests/videocore-cached-memory-host-test.c: it includes the
 * real vk/vulkan-video-hevc.c and hands its video session memory binding and
 * picture addressing to the test.
 */

#include <stdint.h>
#include <stdlib.h>

/* Host process typedefs stay distinct from the kernel scheduler's names. */
typedef int32_t tid_t;
#define sigset_t cached_kernel_sigset_t
/* The main part stands in for the video session query. */
#define bcm2711_vulkan_video_session cached_hevc_part_video_session
#include "../src/drivers/gpu/videocore/vk/vulkan-video-hevc.c"
#undef sigset_t

#include "videocore-cached-memory-parts.h"

/* A video session with two pictures of the given size, unbound. */
void *
cached_hevc_video_create(
	uint64_t picture_bytes)
{
	struct video_session *video;

	video = calloc(1, sizeof(*video));
	if (video == NULL)
		return NULL;
	video->pictures = 2;
	video->picture_bytes = picture_bytes;
	return video;
}

/* The memory object bound to one picture, or NULL. */
const struct bcm2711_vulkan_object *
cached_hevc_video_memory(
	const void *opaque,
	uint32_t index)
{
	const struct video_session *video;

	video = opaque;
	return video->picture[index].memory;
}

/* Names a picture's memory as the binding would, past the binding's own checks. */
void
cached_hevc_video_force(
	void *opaque,
	uint32_t index,
	struct bcm2711_vulkan_object *memory)
{
	struct video_session *video;

	video = opaque;
	video->picture[index].memory = memory;
}

/* Sends vkBindVideoSessionMemoryKHR. */
int
cached_hevc_session_bind(
	struct bcm2711_vulkan_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	return session_bind(session, reader, reply);
}

/* The bus and V3D addresses of one picture. */
int
cached_hevc_picture_address(
	const void *video,
	uint32_t index,
	uint64_t *physical,
	uint32_t *native)
{
	return picture_address(video, index, physical, native);
}
