/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The executor's VP9 session: what the video decoder (NVDEC) needs that it
 * does not keep itself.  Before a picture the driver writes the
 * probabilities it is decoded with, the picture structure and the tile
 * sizes, and puts the picture's compressed header and tiles into a copy of
 * its own; after it, it reads the counts the decoder returned and moves the
 * probabilities and the DPB slots on.  The tables and the copy are in
 * system memory the CPU's cache works on.
 *
 * The wire, the objects, the check and the run are vk-video.c's; the
 * tables' layouts are nvdec-vp9.c's.
 */

#include <stdint.h>

#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/kmem.h>
#include <uapi/errno.h>

#include "drivers/gpu/nvrtx/vk/nvrtx-video.h"
#include "drivers/gpu/nvrtx/vk/nvrtx-vk.h"

/*
 * Makes a session's VP9 part for pictures of at most width by height: the
 * sizes of its work buffers, the run of its tables, and the state before
 * the first picture.  Returns 0, ENOMEM or the node's error.
 */
int
nvrtx_video_vp9_open(
	void *owner,
	uint32_t width,
	uint32_t height,
	struct nvrtx_video_vp9 **opened)
{
	struct nvrtx_video_vp9 *vp9;
	uint64_t bytes;
	int error;

	/* The part, too large for the stack. */
	vp9 = kern_calloc(1U, sizeof(*vp9));
	if (vp9 == NULL)
		return ENOMEM;

	/* The greatest picture decides the sizes of the work buffers. */
	vp9->owner = owner;
	vp9->width = width;
	vp9->height = height;
	nvrtx_nvdec_vp9_buffer_sizes(width, height, &vp9->buffers);

	/* The run of the tables and of the two segment maps. */
	bytes = NVRTX_VIDEO_VP9_MAPS_AT + (uint64_t)vp9->buffers.map * 2U;
	error = nvrtx_vk_gpu_alloc_system(owner, bytes, &vp9->token, &vp9->cpu, &vp9->va);
	if (error != 0) {
		kern_free(vp9);
		return error;
	}

	/* Nothing is in the slots and the probabilities hold nothing usable. */
	nvrtx_nvdec_vp9_reset(&vp9->state);

	/* Succeeded: the session has its VP9 part. */
	*opened = vp9;
	return 0;
}

/* Gives back a session's VP9 part: its bitstream copies, its tables' run and itself. */
void
nvrtx_video_vp9_close(
	struct nvrtx_video_vp9 *vp9)
{
	uint32_t index;

	/* Every bitstream copy the session took, once its runs have ended. */
	for (index = 0U; index < vp9->stream_count; index++)
		nvrtx_vk_gpu_free(vp9->owner, vp9->stream_tokens[index]);

	/* The tables' run, then the part. */
	nvrtx_vk_gpu_free(vp9->owner, vp9->token);
	kern_free(vp9);
}
