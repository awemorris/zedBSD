/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* Private standard Vulkan Video ownership; no GPU hardware format is exposed to the media backend. */
#ifndef LIBMEDIA_VKVIDEO_RUNTIME_H
#define LIBMEDIA_VKVIDEO_RUNTIME_H
#include "userland/desktop/libmedia/h264/h264-dpb.h"
#include "picture.h"

/* The codecs a context decodes. */
#define VKVIDEO_H264 0U
#define VKVIDEO_H265 1U
#define VKVIDEO_VP9 2U

/* One slot's coded size. */
struct vkvideo_extent {
	uint32_t width;
	uint32_t height;
};

/*
 * What a context is made for: its codec, its profile and level (the
 * codec's StdVideo enumerants), the sequence's coded size, the references
 * it keeps at most, and the references one picture is made from at most
 * (0: the same as references).
 */
struct vkvideo_shape {
	unsigned codec;
	uint32_t profile;
	uint32_t level;
	uint32_t width;
	uint32_t height;
	uint32_t references;
	uint32_t active;
};

/*
 * One picture's decode as a codec-neutral job: the slice segments (each
 * at slice_offsets[i] in data, slice_sizes[i] bytes; an H.264 or H.265
 * one is sent behind a start code), the slot it is decoded into (setup),
 * whether the coding scope is reset, the slots it references with their
 * StdVideo reference records (an array of the codec's
 * StdVideoDecode*ReferenceInfo), the slots the scope deactivates, the
 * codec's StdVideo records of the written slot and of the picture, the
 * coded size and the crop of the sequence.
 *
 * Where references have sizes of their own, extents holds each slot's
 * coded size by slot (an entry for every slot of the session); the written
 * slot always has the job's.
 *
 * A VP9 job is one frame (one slice, sent as it is): its picture record is
 * a StdVideoDecodeVP9PictureInfo and it has no reference or setup records.
 * names are the slots the frame's three reference names use, each one of
 * references or -1; the two offsets say where its compressed header and
 * its tiles start.
 */
struct vkvideo_job {
	const uint8_t *data;
	uint32_t slice_count;
	const size_t *slice_offsets;
	const size_t *slice_sizes;
	int32_t setup;
	int reset;
	uint32_t reference_count;
	const int32_t *references;
	const void *reference_info;
	uint32_t deactivate_count;
	const int32_t *deactivate;
	const void *setup_info;
	const void *picture_info;
	uint32_t width;
	uint32_t height;
	uint32_t crop_x;
	uint32_t crop_y;
	int64_t time_us;
	const struct vkvideo_extent *extents;	/* each slot's coded size, by slot; NULL: every slot has the job's */
	int32_t names[3];			/* VP9: the slots of last, golden and altref, -1 for none */
	uint32_t compressed_offset;		/* VP9: the compressed header and the tiles, from the frame's start */
	uint32_t tiles_offset;
};

struct media_codec_support;
struct vkvideo_runtime;
int media_vkvideo_runtime_open(const StdVideoH264SequenceParameterSet *sps, unsigned reorder, unsigned hold, struct vkvideo_runtime **runtime);
int media_vkvideo_runtime_open_h265(const struct vkvideo_shape *shape, unsigned reorder, unsigned hold, struct vkvideo_runtime **runtime);
int media_vkvideo_runtime_open_vp9(const struct vkvideo_shape *shape, unsigned hold, struct vkvideo_runtime **runtime);
/* Answers the video codecs' rows (problem, width, height) from the devices; makes and closes an instance and no device. */
void media_vkvideo_limits(struct media_codec_support *codecs, size_t count);
int media_vkvideo_gpu_fit(unsigned references, unsigned reorder, unsigned flights, unsigned hold, unsigned limit, unsigned *flights_used, unsigned *hold_used, unsigned *slots_used);
unsigned media_vkvideo_runtime_hold(const struct vkvideo_runtime *runtime);
int media_vkvideo_runtime_gpu(const struct vkvideo_runtime *runtime);
int media_vkvideo_runtime_parameters(struct vkvideo_runtime *runtime, const struct h264_stream *stream);
int media_vkvideo_runtime_parameters_h265(struct vkvideo_runtime *runtime, const VkVideoDecodeH265SessionParametersAddInfoKHR *add);
int media_vkvideo_runtime_reserve(struct vkvideo_runtime *runtime);
int media_vkvideo_runtime_submit(struct vkvideo_runtime *runtime, const struct h264_stream *stream, const struct h264_picture *picture, const struct h264_dpb_plan *plan, int64_t time_us, struct media_picture *output, uint32_t *ticket);
int media_vkvideo_runtime_submit_h265(struct vkvideo_runtime *runtime, const struct vkvideo_job *job, struct media_picture *output, uint32_t *ticket);
int media_vkvideo_runtime_submit_vp9(struct vkvideo_runtime *runtime, const struct vkvideo_job *job, struct media_picture *output, uint32_t *ticket);
int media_vkvideo_runtime_finish(struct vkvideo_runtime *runtime, uint32_t ticket);
void media_vkvideo_runtime_discard(struct vkvideo_runtime *runtime);
uint32_t media_vkvideo_runtime_busy(const struct vkvideo_runtime *runtime);
uint32_t media_vkvideo_runtime_slots(const struct vkvideo_runtime *runtime);
uint32_t media_vkvideo_runtime_flights(const struct vkvideo_runtime *runtime);
int media_vkvideo_runtime_skips_failed(const struct vkvideo_runtime *runtime);
void media_vkvideo_runtime_close(struct vkvideo_runtime *runtime);
void media_vkvideo_runtime_reset(struct vkvideo_runtime *runtime);
/* Pictures read back whose time is before before_us are not copied out; finish reports them with ECANCELED. */
void media_vkvideo_runtime_unseen(struct vkvideo_runtime *runtime, int64_t before_us);
#endif
