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
 * The zero bytes after the tiles of a copy, past the next 256-byte boundary,
 * which the decoder may read; and what a picture's tiles may exceed the
 * bytes of its samples by.
 */
#define VP9_STREAM_PADDING	256U
#define VP9_TILES_SPARE		65536U
#define VP9_STREAM_ALIGN	256U

static const char *vp9_copy_bitstream(struct nvrtx_video_vp9 *vp9, const uint8_t *stream, uint32_t *tiles, uint32_t *header_at, uint32_t *header);
static int vp9_grow_stream(struct nvrtx_video_vp9 *vp9, uint32_t need);
static void vp9_name_tables(const struct nvrtx_video_vp9 *vp9, const struct nvrtx_video_vp9_input *input, struct nvrtx_nvdec_vp9_frame *tables);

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

/*
 * Writes everything the decoder reads for vp9->picture and names it in frame
 * and tables; frame's status and serial are the caller's.  Returns NULL, or
 * why the picture cannot be decoded.
 *
 * vp9->picture has passed drv_gpu_vp9_picture_check(): its offsets rise
 * within the range and the range lies within the buffer, which the caller
 * checked before any byte of the application's memory is read.  That memory
 * is read once, into the driver's copy; the header and the tiles used are
 * the copy's.
 */
const char *
nvrtx_video_vp9_prepare(
	struct nvrtx_video_vp9 *vp9,
	const struct nvrtx_video_vp9_input *input,
	struct nvrtx_nvdec_frame *frame,
	struct nvrtx_nvdec_vp9_frame *tables)
{
	const struct drv_gpu_vp9_picture *picture;
	struct nvrtx_nvdec_vp9_decode decode;
	const char *reason;
	uint32_t tiles;
	uint32_t header_at;
	uint32_t header;
	uint32_t index;
	uint64_t map;
	int error;

	/* The compressed header and the tiles, copied out of the application's buffer. */
	picture = &vp9->picture;
	reason = vp9_copy_bitstream(vp9, input->stream, &tiles, &header_at, &header);
	if (reason != NULL)
		return reason;

	/* What the picture makes of the state, read before the contexts are touched. */
	nvrtx_nvdec_vp9_plan(&vp9->state, picture, &vp9->plan);

	/* The probabilities of this picture: the context with the compressed header's changes. */
	error = drv_gpu_vp9_entropy_begin(&vp9->state.entropy, picture, vp9->stream_cpu + header_at, header, &vp9->entropy);
	if (error != 0)
		return "a VP9 compressed header the driver cannot read";

	/* The map that is read is cleared when the previous one is not this picture's. */
	map = vp9->buffers.map;
	if (vp9->plan.clear_map != 0U)
		kern_memset(vp9->cpu + NVRTX_VIDEO_VP9_MAPS_AT + (uint64_t)(vp9->plan.map_write ^ 1U) * map, 0, (size_t)map);

	/* The counts start at zero, so that what the decoder leaves alone is not the last picture's. */
	kern_memset(vp9->cpu + NVRTX_VIDEO_VP9_COUNTS_AT, 0, NVRTX_NVDEC_VP9_COUNT_BYTES);
	nvrtx_nvdec_vp9_probabilities(vp9->cpu + NVRTX_VIDEO_VP9_PROBABILITIES_AT, picture, &vp9->entropy.probabilities);
	nvrtx_nvdec_vp9_tiles(vp9->cpu + NVRTX_VIDEO_VP9_TILES_AT, picture);

	/* The picture structure, with the planes' rows of the output and of the references. */
	kern_memset(&decode, 0, sizeof(decode));
	decode.picture = picture;
	decode.entropy = &vp9->entropy;
	decode.plan = &vp9->plan;
	decode.buffers = &vp9->buffers;
	decode.stream_bytes = tiles;
	decode.pitch = input->pitch[DRV_GPU_VP9_REFERENCES];
	for (index = 0U; index < DRV_GPU_VP9_REFERENCES; index++)
		decode.reference_pitch[index] = input->pitch[index];
	nvrtx_nvdec_vp9_pic(vp9->cpu + NVRTX_VIDEO_VP9_PIC_AT, &decode);

	/* The picture, its bitstream, its planes and the tables. */
	frame->pic = vp9->va + NVRTX_VIDEO_VP9_PIC_AT;
	frame->bitstream = vp9->stream_va;
	for (index = 0U; index < NVRTX_NVDEC_VP9_SURFACES; index++) {
		frame->luma[index] = input->luma[index];
		frame->chroma[index] = input->chroma[index];
	}
	vp9_name_tables(vp9, input, tables);

	/* Succeeded: the decoder can run. */
	return NULL;
}

/*
 * Moves the session on after the picture was decoded without an error: the
 * probabilities adapted by the counts the decoder returned, when the picture
 * adapts them, then its slot, its extent and its buffers.
 */
void
nvrtx_video_vp9_finish(
	struct nvrtx_video_vp9 *vp9)
{
	const struct drv_gpu_vp9_picture *picture;
	bool adapts;

	/* The counts are read only for a picture that adapts. */
	picture = &vp9->picture;
	adapts = drv_gpu_vp9_entropy_adapts(picture);
	if (adapts) {
		nvrtx_nvdec_vp9_counts(vp9->cpu + NVRTX_VIDEO_VP9_COUNTS_AT, &vp9->counts);
		drv_gpu_vp9_entropy_end(&vp9->state.entropy, picture, &vp9->entropy, &vp9->counts);
	} else {
		drv_gpu_vp9_entropy_end(&vp9->state.entropy, picture, &vp9->entropy, NULL);
	}

	/* The slot, the extent and the next picture's buffers. */
	nvrtx_nvdec_vp9_done(&vp9->state, picture);
}

/*
 * Copies the picture's tiles to the start of the copy, zeros after them, and
 * the compressed header past them.  Returns NULL, or why the picture cannot
 * be copied.
 */
static const char *
vp9_copy_bitstream(
	struct nvrtx_video_vp9 *vp9,
	const uint8_t *stream,
	uint32_t *tiles,
	uint32_t *header_at,
	uint32_t *header)
{
	const struct drv_gpu_vp9_picture *picture;
	uint64_t greatest;
	uint32_t bytes;
	uint32_t at;
	int error;

	/* The sizes of the two parts, which the check keeps from wrapping. */
	picture = &vp9->picture;
	bytes = picture->range_bytes - picture->tiles_offset;
	*header = picture->tiles_offset - picture->compressed_offset;

	/* Tiles past what the largest picture of the session can take are refused. */
	greatest = (uint64_t)vp9->width * (uint64_t)vp9->height * 3U / 2U + VP9_TILES_SPARE;
	if (bytes > greatest)
		return "a VP9 picture larger than its size allows";

	/* A copy large enough. */
	at = ((bytes + VP9_STREAM_ALIGN - 1U) & ~(VP9_STREAM_ALIGN - 1U)) + VP9_STREAM_PADDING;
	error = vp9_grow_stream(vp9, at + *header);
	if (error != 0)
		return "no memory for a VP9 bitstream";

	/* The tiles, the zeros and the compressed header: the only reads of the application's memory. */
	kern_memcpy(vp9->stream_cpu, stream + picture->tiles_offset, bytes);
	kern_memset(vp9->stream_cpu + bytes, 0, at - bytes);
	kern_memcpy(vp9->stream_cpu + at, stream + picture->compressed_offset, *header);

	/* Succeeded: the copy holds what the decoder and the header's reader need. */
	*tiles = bytes;
	*header_at = at;
	return NULL;
}

/*
 * Makes the copy hold at least need bytes.  A smaller copy is kept for the
 * session's end: giving it back would let go of the node's lock while the
 * run that used it goes on.  Returns 0, ENOSPC past the most copies, or
 * the node's error.
 */
static int
vp9_grow_stream(
	struct nvrtx_video_vp9 *vp9,
	uint32_t need)
{
	uint32_t bytes;
	void *token;
	uint8_t *cpu;
	uint64_t va;
	int error;

	/* The copy in use is large enough. */
	if (need <= vp9->stream_bytes)
		return 0;

	/* The smallest of the doubling sizes that holds the need. */
	bytes = NVRTX_VIDEO_VP9_STREAM_BYTES;
	while (bytes < need && bytes < (NVRTX_VIDEO_VP9_STREAM_BYTES << (NVRTX_VIDEO_VP9_STREAMS - 1U)))
		bytes <<= 1;
	if (bytes < need || vp9->stream_count >= NVRTX_VIDEO_VP9_STREAMS)
		return ENOSPC;

	/* The new copy; the one before stays usable when there is none. */
	error = nvrtx_vk_gpu_alloc_system(vp9->owner, bytes, &token, &cpu, &va);
	if (error != 0)
		return error;

	/* Succeeded: the new copy is the one used. */
	vp9->stream_tokens[vp9->stream_count] = token;
	vp9->stream_count++;
	vp9->stream_bytes = bytes;
	vp9->stream_cpu = cpu;
	vp9->stream_va = va;
	return 0;
}

/* Names the tables of the run, the session's buffers and the sides of the map and motion this picture reads and writes. */
static void
vp9_name_tables(
	const struct nvrtx_video_vp9 *vp9,
	const struct nvrtx_video_vp9_input *input,
	struct nvrtx_nvdec_vp9_frame *tables)
{
	uint64_t map;
	uint64_t motion;

	/* The sizes of one map and of one picture's motion data. */
	map = vp9->buffers.map;
	motion = vp9->buffers.motion;

	/* The tables of the run. */
	tables->probabilities = vp9->va + NVRTX_VIDEO_VP9_PROBABILITIES_AT;
	tables->counts = vp9->va + NVRTX_VIDEO_VP9_COUNTS_AT;
	tables->tiles = vp9->va + NVRTX_VIDEO_VP9_TILES_AT;

	/* The map and the motion data written by this picture, and the other ones read. */
	tables->map_read = vp9->va + NVRTX_VIDEO_VP9_MAPS_AT + (uint64_t)(vp9->plan.map_write ^ 1U) * map;
	tables->map_write = vp9->va + NVRTX_VIDEO_VP9_MAPS_AT + (uint64_t)vp9->plan.map_write * map;
	tables->filter = input->filter;
	tables->motion_read = input->motion + (uint64_t)(vp9->plan.motion_write ^ 1U) * motion;
	tables->motion_write = input->motion + (uint64_t)vp9->plan.motion_write * motion;
}
