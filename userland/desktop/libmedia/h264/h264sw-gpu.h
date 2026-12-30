/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Pictures the GPU holds for the software H.264 decoder (h264sw-backend.c),
 * when the program asked for them (media_decoder_gpu_pictures).
 *
 * The decoder's frames are in the CPU's memory; each one the back end
 * hands out is copied (as it is copied into a picture of the CPU's memory
 * otherwise) into one of a set of NV12 images of a GPU, whose memory the
 * program imports (OPAQUE_FD) and may show on a display's overlay
 * (BLOB_FD with its description).  The copy is the same one as before, so
 * the program's own NV12-to-RGB conversion on the CPU and its upload are
 * the work saved.  The images come from a provider (h264sw-gpu-vulkan.c:
 * an export-only Vulkan device on a GPU whose NV12 images lie in linear
 * rows the CPU can write); without one, or when it fails, the pictures are
 * in the CPU's memory as before.
 *
 * A set has a fixed number of images (the pictures the program keeps, the
 * pictures the decoder may hold back for reordering, and two), at most
 * MEDIA_GPU_SLOTS.  A picture holds its image until the program frees it;
 * when no image is free, the back end leaves the decoder's frames in its
 * output queue (the program receives and frees first).  Each picture also
 * names its image's mapping as its pixels, so a program that cannot use
 * the image can still scale the picture on the CPU (slowly: the memory is
 * not cached).
 */

#ifndef LIBMEDIA_H264SW_GPU_H
#define LIBMEDIA_H264SW_GPU_H

#include "h264sw-frame.h"
#include "userland/desktop/libmedia/video/picture.h"

#include <uapi/gpu.h>
#include <stddef.h>
#include <stdint.h>

/*
 * One image of a set, as the provider made it: its memory mapped for the
 * CPU (map), the Y and CbCr planes' offsets and row lengths in it, the
 * memory's OPAQUE_FD handle, and the scanout capability (BLOB_FD, -1
 * without) with the description the kernel recorded for it.  The handles
 * go to the set's record, which closes them.
 */
struct h264sw_gpu_image {
	uint8_t *map;
	uint64_t y_offset;
	uint64_t uv_offset;
	uint32_t y_stride;
	uint32_t uv_stride;
	int fd;
	int scanout_fd;
	struct gpu_image_descriptor scanout_image;
};

/*
 * A set of images of one size from a provider: the images' extent, their
 * number, the memory's size and type (the same for every image), and each
 * image.
 */
struct h264sw_gpu_images {
	uint32_t width;
	uint32_t height;
	unsigned count;
	uint64_t memory_bytes;
	uint32_t memory_type;
	struct h264sw_gpu_image image[MEDIA_GPU_SLOTS];
};

/*
 * The provider of the images (h264sw-gpu-vulkan.c).
 *
 * create makes count images of width by height (even) and fills images,
 * with an opaque set it keeps them in; it returns 0, ENODEV when there is
 * no GPU it can use (it says so once), or another errno.  flush makes one
 * image's CPU writes visible to the GPU.  destroy frees a set's images and
 * memory, once its record has closed the handles and no picture holds an
 * image.
 */
int h264sw_gpu_images_create(uint32_t width, uint32_t height, unsigned count, struct h264sw_gpu_images *images, void **set);
void h264sw_gpu_images_flush(void *set, unsigned index);
void h264sw_gpu_images_destroy(void *set);

/*
 * The back end's pictures the GPU holds.
 *
 * hold: the pictures the program keeps at once (zero: none asked for).
 * off: the GPU's pictures are not used (none asked for, no provider, or
 * one that failed): the pictures are in the CPU's memory.  width and
 * height: the cropped size of the current set's pictures.  slots: the
 * current set's record (the back end's reference), with its images'
 * handles; set: the provider's set, images its description; pool: the
 * pictures of the set.  row: a CPU row the CbCr samples are interleaved
 * in before they go to the image's memory (row_bytes long).
 *
 * trace: MEDIA_AV_TRACE was set when the pictures started.  trace_count:
 * the copies since the last line of the trace; trace_luma_ns,
 * trace_chroma_ns and trace_flush_ns: the time their luma rows, their CbCr
 * rows and their flushes took together.
 */
struct h264sw_gpu {
	unsigned hold;
	int off;
	uint32_t width;
	uint32_t height;
	struct media_gpu_slots *slots;
	void *set;
	struct h264sw_gpu_images images;
	struct media_picture_pool *pool;
	uint8_t *row;
	size_t row_bytes;
	int trace;
	unsigned trace_count;
	uint64_t trace_luma_ns;
	uint64_t trace_chroma_ns;
	uint64_t trace_flush_ns;
};

void h264sw_gpu_init(struct h264sw_gpu *gpu, unsigned hold);
int h264sw_gpu_room(const struct h264sw_gpu *gpu);
int h264sw_gpu_copy(struct h264sw_gpu *gpu, const struct h264sw_frame *frame, unsigned reorder, struct media_picture **result);
void h264sw_gpu_close(struct h264sw_gpu *gpu);

#endif
