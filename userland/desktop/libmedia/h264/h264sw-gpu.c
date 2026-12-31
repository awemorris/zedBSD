/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The software H.264 decoder's pictures the GPU holds (h264sw-gpu.h): the
 * sets of images, the choice of a free image, and the copy of a frame's
 * cropped samples into one.
 */

#include "h264sw-gpu.h"
#include "userland/desktop/libmedia/media-os.h"
#include "userland/desktop/libmedia/media-private.h"
#include "userland/desktop/libmedia/video/picture-neon.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The images a set has beyond the pictures the program keeps and those the decoder holds back. */
#define H264SW_GPU_SPARE 2U

/*
 * The memory of the pictures a program keeps beyond MEDIA_GPU_HOLD of them
 * goes no further than this for all it keeps: 14 pictures of 1920x1080, and
 * none beyond MEDIA_GPU_HOLD of 3840x2160.
 */
#define H264SW_GPU_HOLD_BYTES (44U * 1024U * 1024U)

/* The copies one line of the trace averages. */
#define H264SW_GPU_TRACE_COPIES 300U

/*
 * The sets' identities, counted from one in the upper half of the values
 * (the Vulkan Video back end counts its own contexts in the lower half),
 * so a program that sees pictures of both back ends never mistakes one
 * set for another.  Written with atomic additions; the counter is 32 bits
 * wide because a 32 bit platform has no lock-free 64 bit atomic (the
 * Vulkan Video back end's is 32 bits too), and the identity's upper bit
 * is set when the record is made.
 */
static uint32_t h264sw_gpu_identity;

static int h264sw_gpu_set(struct h264sw_gpu *gpu, uint32_t width, uint32_t height, unsigned reorder);
static int h264sw_gpu_free(const struct h264sw_gpu *gpu, unsigned *slot);
static void h264sw_gpu_retire(void *set);
static void h264sw_gpu_write_luma(const struct h264sw_frame *frame, const struct h264sw_gpu_image *image);
static void h264sw_gpu_write_chroma(struct h264sw_gpu *gpu, const struct h264sw_frame *frame, const struct h264sw_gpu_image *image);
static uint64_t h264sw_gpu_clock(const struct h264sw_gpu *gpu);
static void h264sw_gpu_count(struct h264sw_gpu *gpu, uint64_t start_ns, uint64_t luma_end_ns, uint64_t chroma_end_ns, uint64_t flush_end_ns);

/*
 * Starts the back end's GPU pictures: off when none were asked for, or
 * when the images the program keeps leave no room in a set for the
 * decoder's.
 */
void
h264sw_gpu_init(
	struct h264sw_gpu *gpu,
	unsigned hold)
{
	const char *trace;

	/* No set yet. */
	memset(gpu, 0, sizeof(*gpu));
	gpu->hold = hold;

	/* A developer's trace, as the engine's: MEDIA_AV_TRACE makes the copies write what they took. */
	trace = getenv("MEDIA_AV_TRACE");
	if (trace != NULL)
		gpu->trace = 1;

	/* None asked for, or more kept than a set leaves room for. */
	if (hold == 0U || hold + H264SW_GPU_SPARE > MEDIA_GPU_SLOTS)
		gpu->off = 1;
}

/*
 * Tells whether a frame may be taken from the decoder now: the GPU's
 * pictures are off, no set is made yet (the next frame makes one), or an
 * image of the set is free.
 */
int
h264sw_gpu_room(
	const struct h264sw_gpu *gpu)
{
	unsigned slot;
	int error;

	/* Pictures in the CPU's memory always have room. */
	if (gpu->off || gpu->slots == NULL)
		return 1;

	/* An image no picture holds. */
	error = h264sw_gpu_free(gpu, &slot);
	if (error != 0)
		return 0;

	/* Succeeded: the next frame has an image. */
	return 1;
}

/*
 * Copies a frame's cropped samples (the caller checked the window) into a
 * free image of the set of its size, made when the size is new; reorder is
 * the most frames the decoder holds back.  Returns 0 and the picture (with
 * its pixels named for the CPU when the planes' rows are alike), ENODEV
 * when the GPU's pictures are off (the caller copies into the CPU's
 * memory; a set that cannot be made turns them off for good), EAGAIN when
 * no image is free, or ENOMEM.
 */
int
h264sw_gpu_copy(
	struct h264sw_gpu *gpu,
	const struct h264sw_frame *frame,
	unsigned reorder,
	struct media_picture **result)
{
	struct media_picture *picture;
	const struct h264sw_gpu_image *image;
	uint64_t bytes;
	uint64_t start_ns;
	uint64_t luma_end_ns;
	uint64_t chroma_end_ns;
	uint64_t flush_end_ns;
	unsigned slot;
	int error;

	/* Nothing is handed out unless the copy succeeds. */
	*result = NULL;
	if (gpu->off)
		return ENODEV;

	/*
	 * The set of the frame's cropped size, for as many pictures kept as the memory allows; one that cannot be made is
	 * tried for MEDIA_GPU_HOLD, and turns the GPU's pictures off when that fails too.
	 */
	if (gpu->slots == NULL || gpu->width != frame->crop_width || gpu->height != frame->crop_height) {
		bytes = (uint64_t)frame->crop_width * frame->crop_height * 3U / 2U;
		while (gpu->hold > MEDIA_GPU_HOLD && gpu->hold * bytes > H264SW_GPU_HOLD_BYTES)
			gpu->hold--;
		error = h264sw_gpu_set(gpu, frame->crop_width, frame->crop_height, reorder);
		if (error != 0 && gpu->hold > MEDIA_GPU_HOLD) {
			gpu->hold = MEDIA_GPU_HOLD;
			error = h264sw_gpu_set(gpu, frame->crop_width, frame->crop_height, reorder);
		}
		if (error != 0) {
			gpu->off = 1;
			media_log("h264sw: no pictures the GPU holds (%d); pictures are in the CPU's memory", error);
			return ENODEV;
		}
	}

	/* A free image and a picture of the set. */
	error = h264sw_gpu_free(gpu, &slot);
	if (error != 0)
		return error;
	picture = media_picture_pool_get(gpu->pool);
	if (picture == NULL)
		return ENOMEM;

	/* The samples into the image, visible to the GPU; each part is timed for the trace. */
	image = &gpu->images.image[slot];
	start_ns = h264sw_gpu_clock(gpu);
	h264sw_gpu_write_luma(frame, image);
	luma_end_ns = h264sw_gpu_clock(gpu);
	h264sw_gpu_write_chroma(gpu, frame, image);
	chroma_end_ns = h264sw_gpu_clock(gpu);
	h264sw_gpu_images_flush(gpu->set, slot);
	flush_end_ns = h264sw_gpu_clock(gpu);

	/* The copy's times join the trace's. */
	if (gpu->trace)
		h264sw_gpu_count(gpu, start_ns, luma_end_ns, chroma_end_ns, flush_end_ns);

	/* The picture holds the image; its pixels for the CPU are the image's mapping when both planes' rows are alike. */
	media_gpu_slots_hold(picture, gpu->slots, slot, 0U, 0U);
	picture->luma = NULL;
	picture->chroma = NULL;
	if (image->y_stride == image->uv_stride) {
		picture->luma = image->map + image->y_offset;
		picture->chroma = image->map + image->uv_offset;
		picture->pitch = image->y_stride;
	}

	/* Succeeded: the picture is the frame's. */
	*result = picture;
	return 0;
}

/*
 * Ends the back end's GPU pictures: the set's pictures stay valid until
 * they are freed (the set goes with the last).
 */
void
h264sw_gpu_close(
	struct h264sw_gpu *gpu)
{
	/* The pool, the record and the CbCr row. */
	media_picture_pool_close(gpu->pool);
	gpu->pool = NULL;
	media_gpu_slots_unref(gpu->slots);
	gpu->slots = NULL;
	gpu->set = NULL;
	free(gpu->row);
	gpu->row = NULL;
	gpu->row_bytes = 0U;
}

/*
 * Makes the set for pictures of a cropped size, replacing the current one
 * (whose pictures keep their images until they are freed): the provider's
 * images of the even size around it, their record with the handles, and a
 * pool of pictures.  Returns 0 or an errno (the current set stays).
 */
static int
h264sw_gpu_set(
	struct h264sw_gpu *gpu,
	uint32_t width,
	uint32_t height,
	unsigned reorder)
{
	struct h264sw_gpu_images images;
	struct media_gpu_slots *slots;
	struct media_picture_pool *pool;
	uint8_t *row;
	unsigned count;
	unsigned index;
	void *set;
	int error;

	/* The program's pictures, the decoder's and the spare ones, at most a record's. */
	count = gpu->hold + reorder + H264SW_GPU_SPARE;
	if (count > MEDIA_GPU_SLOTS)
		count = MEDIA_GPU_SLOTS;

	/* The record and the CbCr row of the even width. */
	slots = media_gpu_slots_create(count);
	if (slots == NULL)
		return ENOMEM;
	row = malloc(((size_t)width + 1U) & ~(size_t)1U);
	if (row == NULL) {
		media_gpu_slots_unref(slots);
		return ENOMEM;
	}

	/* The images, of the even size. */
	memset(&images, 0, sizeof(images));
	error = h264sw_gpu_images_create((width + 1U) & ~1U, (height + 1U) & ~1U, count, &images, &set);
	if (error != 0) {
		free(row);
		media_gpu_slots_unref(slots);
		return error;
	}

	/* The record takes the handles now, and the set goes with the record's last reference. */
	for (index = 0U; index < count; index++) {
		/* One image's handles and description. */
		slots->fd[index] = images.image[index].fd;
		slots->scanout_fd[index] = images.image[index].scanout_fd;
		slots->scanout_image[index] = images.image[index].scanout_image;
	}
	slots->retire = h264sw_gpu_retire;
	slots->retire_context = set;

	/* Every image's planes lie where the first one's do (the record names them once). */
	for (index = 1U; index < count; index++) {
		/* One image's layout against the first's. */
		if (images.image[index].y_offset != images.image[0].y_offset ||
		    images.image[index].uv_offset != images.image[0].uv_offset ||
		    images.image[index].y_stride != images.image[0].y_stride ||
		    images.image[index].uv_stride != images.image[0].uv_stride) {
			free(row);
			media_gpu_slots_unref(slots);
			return EINVAL;
		}
	}

	/* The record's description of the images. */
	slots->identity = (1ULL << 63) | (uint64_t)portable_atomic_add_fetch(&h264sw_gpu_identity, 1U, PORTABLE_RELAXED);
	slots->memory_bytes = images.memory_bytes;
	slots->memory_type = images.memory_type;
	slots->image_width = images.width;
	slots->image_height = images.height;
	slots->y_stride = images.image[0].y_stride;
	slots->uv_stride = images.image[0].uv_stride;
	slots->y_offset = images.image[0].y_offset;
	slots->uv_offset = images.image[0].uv_offset;

	/* The pictures of the set. */
	pool = media_picture_pool_create_gpu(width, height, count);
	if (pool == NULL) {
		free(row);
		media_gpu_slots_unref(slots);
		return ENOMEM;
	}

	/* The new set replaces the current one, whose pictures keep theirs. */
	media_picture_pool_close(gpu->pool);
	media_gpu_slots_unref(gpu->slots);
	free(gpu->row);
	gpu->pool = pool;
	gpu->slots = slots;
	gpu->set = set;
	gpu->images = images;
	gpu->row = row;
	gpu->row_bytes = ((size_t)width + 1U) & ~(size_t)1U;
	gpu->width = width;
	gpu->height = height;

	/* Succeeded: the set's pictures may be made (said once a set). */
	media_log("h264sw: pictures the GPU holds, %u slots of %ux%u, rows of %u, CbCr at %llu, scanout %s",
		  count, images.width, images.height, images.image[0].y_stride,
		  (unsigned long long)images.image[0].uv_offset,
		  images.image[0].scanout_fd >= 0 ? "yes" : "no");
	return 0;
}

/* Finds an image of the set no picture holds: 0 and its index, or EAGAIN. */
static int
h264sw_gpu_free(
	const struct h264sw_gpu *gpu,
	unsigned *slot)
{
	uint32_t held;
	unsigned index;

	/* The images pictures hold, as a mask. */
	held = media_gpu_slots_held(gpu->slots);

	/* The first one not held. */
	for (index = 0U; index < gpu->images.count; index++) {
		/* A held image is decoded into only after its picture goes. */
		if ((held & (1U << index)) != 0U)
			continue;
		*slot = index;
		return 0;
	}

	/* Succeeded at finding none: the program frees a picture first. */
	return EAGAIN;
}

/* Frees a set's images once its record's last reference went (any thread). */
static void
h264sw_gpu_retire(
	void *set)
{
	/* The provider's images and memory. */
	h264sw_gpu_images_destroy(set);
}

/* Writes the luma rows of a frame's cropped window into an image. */
static void
h264sw_gpu_write_luma(
	const struct h264sw_frame *frame,
	const struct h264sw_gpu_image *image)
{
	const uint8_t *source;
	unsigned y;

	/* The luma window, row by row. */
	for (y = 0U; y < frame->crop_height; y++) {
		source = frame->plane[0] + (size_t)(frame->crop_y + y) * frame->stride[0] + frame->crop_x;
		memcpy(image->map + image->y_offset + (size_t)y * image->y_stride, source, frame->crop_width);
	}
}

/*
 * Writes the CbCr rows of a frame's cropped window into an image, Cb and Cr
 * interleaved in the CPU's row first so the image's memory (not cached) gets
 * whole rows.
 */
static void
h264sw_gpu_write_chroma(
	struct h264sw_gpu *gpu,
	const struct h264sw_frame *frame,
	const struct h264sw_gpu_image *image)
{
	const uint8_t *cb;
	const uint8_t *cr;
	unsigned chroma_width;
	unsigned chroma_height;
	unsigned x;
	unsigned y;

	/* The chroma window, half of the luma window in each direction. */
	chroma_width = (frame->crop_width + 1U) / 2U;
	chroma_height = (frame->crop_height + 1U) / 2U;
	for (y = 0U; y < chroma_height; y++) {
		cb = frame->plane[1] + (size_t)(frame->crop_y / 2U + y) * frame->stride[1] + frame->crop_x / 2U;
		cr = frame->plane[2] + (size_t)(frame->crop_y / 2U + y) * frame->stride[2] + frame->crop_x / 2U;

		/* The pairs NEON interleaves first, where the build has it. */
		x = 0U;
#ifdef MEDIA_PICTURE_NEON
		x = media_picture_neon_interleave_row(cb, cr, chroma_width, gpu->row);
#endif

		/* Interleaves the remaining samples. */
		for (; x < chroma_width; x++) {
			gpu->row[2U * x] = cb[x];
			gpu->row[2U * x + 1U] = cr[x];
		}

		/* The row into the image. */
		memcpy(image->map + image->uv_offset + (size_t)y * image->uv_stride, gpu->row, (size_t)chroma_width * 2U);
	}
}

/* Reads the monotonic clock for the trace (0 when the trace is off, without reading it). */
static uint64_t
h264sw_gpu_clock(
	const struct h264sw_gpu *gpu)
{
	uint64_t now_ns;

	/* The clock is not read without the trace. */
	if (!gpu->trace)
		return 0U;

	/* Succeeded: the time now. */
	now_ns = media_os_clock_ns();
	return now_ns;
}

/*
 * Adds one copy's times to the trace's; every so many copies writes their
 * averages to the log and starts over.
 */
static void
h264sw_gpu_count(
	struct h264sw_gpu *gpu,
	uint64_t start_ns,
	uint64_t luma_end_ns,
	uint64_t chroma_end_ns,
	uint64_t flush_end_ns)
{
	unsigned long luma_us;
	unsigned long chroma_us;
	unsigned long flush_us;

	/* This copy's parts. */
	gpu->trace_luma_ns += luma_end_ns - start_ns;
	gpu->trace_chroma_ns += chroma_end_ns - luma_end_ns;
	gpu->trace_flush_ns += flush_end_ns - chroma_end_ns;
	gpu->trace_count++;

	/* A line only every so many copies. */
	if (gpu->trace_count < H264SW_GPU_TRACE_COPIES)
		return;

	/* The averages, in microseconds. */
	luma_us = (unsigned long)(gpu->trace_luma_ns / gpu->trace_count / 1000U);
	chroma_us = (unsigned long)(gpu->trace_chroma_ns / gpu->trace_count / 1000U);
	flush_us = (unsigned long)(gpu->trace_flush_ns / gpu->trace_count / 1000U);
	media_log("h264sw copy n=%u luma_us=%lu chroma_us=%lu flush_us=%lu", gpu->trace_count, luma_us, chroma_us, flush_us);

	/* The next line's sums start empty. */
	gpu->trace_count = 0U;
	gpu->trace_luma_ns = 0U;
	gpu->trace_chroma_ns = 0U;
	gpu->trace_flush_ns = 0U;
}
