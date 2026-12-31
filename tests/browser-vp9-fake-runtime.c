/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The entry points of libmedia's Vulkan Video runtime (video/vkvideo-runtime.h)
 * for host tests, linked in its place.  Only VP9 contexts are made; a decode
 * paints its picture a plain grey.  Opening H.264 or H.265 finds no device.
 * What the limits' question finds is chosen by FAKE_HARDWARE, a list of
 * "h264", "h265" and "vp9" (VP9 alone when it is not set).  The objects that
 * call it must be compiled with the tree's Vulkan headers, as this file is,
 * so that they agree on the job's layout.
 */

#include "tests/browser-vp9-fake-runtime.h"
#include "userland/desktop/libmedia/media-private.h"
#include "userland/desktop/libmedia/video/vkvideo-runtime.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The fake runtime of one context. */
struct vkvideo_runtime {
	uint32_t ticket;
};

struct vp9_fake vp9_fake;

/* The fake device's largest pictures of the codecs FAKE_HARDWARE names, or the problem the test chose for VP9. */
void
media_vkvideo_limits(
	struct media_codec_support *codecs,
	size_t count)
{
	const char *present;
	const char *name;
	const char *found;
	uint32_t height;
	size_t index;

	/* The codecs the fake device decodes. */
	present = getenv("FAKE_HARDWARE");
	if (present == NULL)
		present = "vp9";

	/* Each video codec's row; the others are left as they are. */
	for (index = 0U; index < count; index++) {
		name = NULL;
		height = 2304U;
		if (codecs[index].codec == MEDIA_CODEC_H264) {
			name = "h264";
			height = 4096U;
		} else if (codecs[index].codec == MEDIA_CODEC_HEVC) {
			name = "h265";
		} else if (codecs[index].codec == MEDIA_CODEC_VP9) {
			name = "vp9";
		}
		if (name == NULL)
			continue;

		/* No hardware for it. */
		codecs[index].problem = MEDIA_PROBLEM_DEVICE;
		codecs[index].width = 0U;
		codecs[index].height = 0U;
		if (codecs[index].codec == MEDIA_CODEC_VP9 && vp9_fake.limits_problem != 0) {
			codecs[index].problem = vp9_fake.limits_problem;
			continue;
		}
		found = strstr(present, name);
		if (found == NULL)
			continue;

		/* The fake device's limits. */
		codecs[index].problem = 0;
		codecs[index].width = 4096U;
		codecs[index].height = height;
	}
}

int
media_vkvideo_runtime_open(
	const StdVideoH264SequenceParameterSet *sps,
	unsigned reorder,
	unsigned hold,
	struct vkvideo_runtime **runtime)
{
	(void)sps;
	(void)reorder;
	(void)hold;
	*runtime = NULL;

	/* No H.264 device. */
	return MEDIA_PROBLEM_DEVICE;
}

int
media_vkvideo_runtime_open_h265(
	const struct vkvideo_shape *shape,
	unsigned reorder,
	unsigned hold,
	struct vkvideo_runtime **runtime)
{
	(void)shape;
	(void)reorder;
	(void)hold;
	*runtime = NULL;

	/* No H.265 device. */
	return MEDIA_PROBLEM_DEVICE;
}

int
media_vkvideo_runtime_open_vp9(
	const struct vkvideo_shape *shape,
	unsigned hold,
	struct vkvideo_runtime **runtime)
{
	struct vkvideo_runtime *video;

	(void)shape;
	(void)hold;
	*runtime = NULL;
	if (vp9_fake.open_problem != 0 && vp9_fake.opens >= vp9_fake.open_limit)
		return vp9_fake.open_problem;
	video = calloc(1U, sizeof(*video));
	if (video == NULL)
		return ENOMEM;
	vp9_fake.opens++;
	*runtime = video;

	/* Succeeded: a context. */
	return 0;
}

int
media_vkvideo_runtime_parameters(
	struct vkvideo_runtime *video,
	const struct h264_stream *stream)
{
	(void)video;
	(void)stream;

	/* No H.264. */
	return EINVAL;
}

int
media_vkvideo_runtime_parameters_h265(
	struct vkvideo_runtime *video,
	const VkVideoDecodeH265SessionParametersAddInfoKHR *add)
{
	(void)video;
	(void)add;

	/* No H.265. */
	return EINVAL;
}

int
media_vkvideo_runtime_reserve(
	struct vkvideo_runtime *video)
{
	(void)video;

	/* Room for one. */
	return 0;
}

int
media_vkvideo_runtime_submit(
	struct vkvideo_runtime *video,
	const struct h264_stream *stream,
	const struct h264_picture *picture,
	const struct h264_dpb_plan *plan,
	int64_t time_us,
	struct media_picture *output,
	uint32_t *ticket)
{
	(void)video;
	(void)stream;
	(void)picture;
	(void)plan;
	(void)time_us;
	(void)output;
	(void)ticket;

	/* No H.264. */
	return EINVAL;
}

int
media_vkvideo_runtime_submit_h265(
	struct vkvideo_runtime *video,
	const struct vkvideo_job *job,
	struct media_picture *output,
	uint32_t *ticket)
{
	(void)video;
	(void)job;
	(void)output;
	(void)ticket;

	/* No H.265. */
	return EINVAL;
}

int
media_vkvideo_runtime_submit_vp9(
	struct vkvideo_runtime *video,
	const struct vkvideo_job *job,
	struct media_picture *output,
	uint32_t *ticket)
{
	(void)job;
	vp9_fake.submits++;

	/* A plain grey picture. */
	memset(output->luma, 0x80, (size_t)output->pitch * output->height);
	memset(output->chroma, 0x80, (size_t)output->pitch * ((output->height + 1U) / 2U));
	video->ticket++;
	*ticket = video->ticket;

	/* Succeeded: submitted. */
	return 0;
}

int
media_vkvideo_runtime_finish(
	struct vkvideo_runtime *video,
	uint32_t ticket)
{
	(void)video;
	(void)ticket;

	/* The device stops at the decodes chosen. */
	if (vp9_fake.submits == vp9_fake.failures_at[0] || vp9_fake.submits == vp9_fake.failures_at[1])
		return EIO;

	/* Succeeded: decoded. */
	return 0;
}

void
media_vkvideo_runtime_discard(
	struct vkvideo_runtime *video)
{
	(void)video;
}

uint32_t
media_vkvideo_runtime_busy(
	const struct vkvideo_runtime *video)
{
	(void)video;

	/* No picture is held on a GPU. */
	return 0U;
}

uint32_t
media_vkvideo_runtime_slots(
	const struct vkvideo_runtime *video)
{
	(void)video;

	/* The references and the written picture. */
	return 9U;
}

uint32_t
media_vkvideo_runtime_flights(
	const struct vkvideo_runtime *video)
{
	(void)video;

	/* One at a time. */
	return 1U;
}

int
media_vkvideo_runtime_skips_failed(
	const struct vkvideo_runtime *video)
{
	(void)video;

	/* Never. */
	return 0;
}

int
media_vkvideo_runtime_gpu(
	const struct vkvideo_runtime *video)
{
	(void)video;

	/* Pictures are in the CPU's memory. */
	return 0;
}

unsigned
media_vkvideo_runtime_hold(
	const struct vkvideo_runtime *video)
{
	(void)video;

	/* None held. */
	return 0U;
}

void
media_vkvideo_runtime_close(
	struct vkvideo_runtime *video)
{
	if (video == NULL)
		return;
	vp9_fake.closes++;
	free(video);
}

void
media_vkvideo_runtime_reset(
	struct vkvideo_runtime *video)
{
	(void)video;
}

void
media_vkvideo_runtime_unseen(
	struct vkvideo_runtime *video,
	int64_t before_us)
{
	(void)video;
	(void)before_us;
}
