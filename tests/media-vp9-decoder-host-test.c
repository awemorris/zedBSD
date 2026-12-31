/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of libmedia's VP9 back end (vp9/vkvideo-vp9.c), run through
 * the Vulkan Video back end's operations.  The Vulkan Video runtime is the
 * test's own: it records each decode, checks it against the test's own
 * model of the eight reference slots, marks each picture with the decode
 * that made it, and fails or holds pictures as a test asks.  The streams
 * are ffmpeg's libvpx-vp9 (the "stream" runs) and headers written here bit
 * by bit (the "unit" run).
 */

#include "userland/desktop/libmedia/media-private.h"
#include "userland/desktop/libmedia/video/vkvideo-runtime.h"
#include "userland/desktop/libmedia/vp9/vp9-header.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) check((condition), __LINE__, #condition)

#define JOBS	1024U
#define GOT	16U

/* The test's runtime: a context's shape and slots, and the decode submitted last. */
struct vkvideo_runtime {
	struct vkvideo_shape shape;
	unsigned hold;
	int gpu;
	uint32_t slots;
	struct media_gpu_slots *gpu_slots;
	uint32_t ticket;
	uint32_t submits;
	struct media_vp9_frame pending;
	uint32_t pending_slot;
};

/* One decode as it was submitted. */
struct job_record {
	int32_t setup;
	int reset;
	uint32_t reference_count;
	int32_t references[3];
	int32_t names[3];
	uint32_t deactivate_count;
	int32_t deactivate[MEDIA_GPU_SLOTS];
	uint32_t width;
	uint32_t height;
	uint32_t compressed_offset;
	uint32_t tiles_offset;
	struct vkvideo_extent extents[MEDIA_GPU_SLOTS];
	StdVideoDecodeVP9PictureInfo info;
	StdVideoVP9ColorConfig color;
	StdVideoVP9LoopFilter loop;
	StdVideoVP9Segmentation segmentation;
	int segmented;
};

/* One picture the decoder gave. */
struct got {
	int64_t time;
	uint32_t serial;
	int width;
	int height;
	unsigned colour;
	int full_range;
};

/* One frame header to write. */
struct spec {
	unsigned profile;
	int show_existing;
	unsigned slot;
	int key;
	int show;
	int error_resilient;
	int intra_only;
	unsigned refresh;
	unsigned reference[3];
	unsigned sign[3];
	int size_from;
	unsigned width;
	unsigned height;
	unsigned color_space;
	int full_range;
	unsigned context;
	int features;
};

/* The bytes of one frame being written. */
struct bits {
	uint8_t data[512];
	size_t position;
};

/* What the test's device is asked to do, and what it saw. */
static int fake_open_problem;
static int fake_gpu;
static int fake_submit_error;
static unsigned fake_submit_failures;
static int fake_finish_error;
static unsigned fake_finish_failures;
static unsigned fake_opens;
static unsigned fake_closes;
static unsigned fake_submits;
static struct vkvideo_shape fake_shape;
static struct job_record fake_jobs[JOBS];
static uint32_t fake_gpu_serial[MEDIA_GPU_SLOTS];

/* The test's model of the eight slots (each slot's picture is its image slot), the image sizes and the active slots. */
static struct media_vp9_stream model;
static struct vkvideo_extent model_extent[MEDIA_GPU_SLOTS];
static uint32_t model_active;

static unsigned failures;
static unsigned checks;

/* Counts one check, and reports the first ones that fail. */
static void
check(
	int condition,
	int line,
	const char *text)
{
	checks++;
	if (condition)
		return;
	failures++;
	if (failures < 40U)
		printf("line %d: %s\n", line, text);
}

/*
 * The entry points of the Vulkan Video runtime, as the test has them: only
 * VP9 contexts are made; the H.264 and H.265 ones refuse.
 */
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
	return MEDIA_PROBLEM_DEVICE;
}

int
media_vkvideo_vp9_limits(
	uint32_t *width,
	uint32_t *height)
{
	/* The back end's tests do not ask for the limits. */
	*width = 0U;
	*height = 0U;
	return MEDIA_PROBLEM_DEVICE;
}

int
media_vkvideo_runtime_open_vp9(
	const struct vkvideo_shape *shape,
	unsigned hold,
	struct vkvideo_runtime **runtime)
{
	struct vkvideo_runtime *video;

	*runtime = NULL;
	fake_shape = *shape;
	if (fake_open_problem != 0)
		return fake_open_problem;
	CHECK(shape->codec == VKVIDEO_VP9);
	CHECK(shape->references == 8U && shape->active == 3U);
	CHECK(shape->width % 8U == 0U && shape->height % 8U == 0U);
	video = calloc(1U, sizeof(*video));
	if (video == NULL)
		return ENOMEM;
	video->shape = *shape;
	video->hold = hold;
	video->slots = 9U;
	if (fake_gpu && hold != 0U) {
		video->gpu = 1;
		video->slots = 10U + hold;
		video->gpu_slots = media_gpu_slots_create(video->slots);
		CHECK(video->gpu_slots != NULL);
	}
	fake_opens++;
	*runtime = video;
	return 0;
}

int
media_vkvideo_runtime_parameters(
	struct vkvideo_runtime *video,
	const struct h264_stream *stream)
{
	(void)video;
	(void)stream;
	return EINVAL;
}

int
media_vkvideo_runtime_parameters_h265(
	struct vkvideo_runtime *video,
	const VkVideoDecodeH265SessionParametersAddInfoKHR *add)
{
	(void)video;
	(void)add;
	return EINVAL;
}

int
media_vkvideo_runtime_reserve(
	struct vkvideo_runtime *video)
{
	(void)video;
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
	return EINVAL;
}

/* Checks one decode against the model, records it, and marks its picture. */
int
media_vkvideo_runtime_submit_vp9(
	struct vkvideo_runtime *video,
	const struct vkvideo_job *job,
	struct media_picture *output,
	uint32_t *ticket)
{
	const StdVideoDecodeVP9PictureInfo *info;
	struct media_vp9_frame *frame;
	struct job_record *record;
	uint32_t kept;
	uint32_t listed;
	uint32_t expected;
	uint32_t index;
	uint32_t slot;
	unsigned name;
	unsigned count;
	int error;

	if (fake_submit_failures != 0U) {
		fake_submit_failures--;
		return fake_submit_error;
	}

	/* The first decode of a context resets it; a reset forgets every reference. */
	CHECK(video->submits != 0U || job->reset);
	video->submits++;
	if (job->reset) {
		media_vp9_stream_reset(&model);
		model_active = 0U;
	}
	frame = &video->pending;
	CHECK(job->slice_count == 1U);
	error = media_vp9_header_read(&model, job->data + job->slice_offsets[0], job->slice_sizes[0], frame);
	CHECK(error == 0);
	CHECK(!frame->show_existing);
	CHECK(job->width == frame->width && job->height == frame->height);
	CHECK(job->width <= video->shape.width && job->height <= video->shape.height);
	CHECK(job->compressed_offset == frame->header_size);
	CHECK(job->tiles_offset == frame->header_size + frame->compressed_size);
	CHECK(job->tiles_offset < job->slice_sizes[0]);

	/* The image slots the model's slots name. */
	kept = 0U;
	for (index = 0U; index < MEDIA_VP9_SLOTS; index++) {
		if (model.slots[index].present)
			kept |= 1U << model.slots[index].picture;
	}

	/* The written slot is one nothing names and no one holds. */
	CHECK(job->setup >= 0 && (uint32_t)job->setup < video->slots);
	CHECK((kept & (1U << (unsigned)job->setup)) == 0U);
	CHECK((media_gpu_slots_held(video->gpu_slots) & (1U << (unsigned)job->setup)) == 0U);

	/* The reference names, and each image once. */
	listed = 0U;
	count = 0U;
	for (name = 0U; name < 3U; name++) {
		if (frame->key || frame->intra_only) {
			CHECK(job->names[name] == -1);
			continue;
		}
		slot = model.slots[frame->reference[name]].picture;
		CHECK(job->names[name] == (int32_t)slot);
		if ((listed & (1U << slot)) == 0U)
			count++;
		listed |= 1U << slot;
	}
	CHECK(job->reference_count == count);
	for (index = 0U; index < job->reference_count; index++) {
		slot = (uint32_t)job->references[index];
		CHECK((listed & (1U << slot)) != 0U);
		CHECK(job->references[index] != job->setup);
		listed &= ~(1U << slot);
		CHECK(job->extents[slot].width == model_extent[slot].width);
		CHECK(job->extents[slot].height == model_extent[slot].height);
	}

	/* Exactly the active slots no model slot names are let go. */
	expected = model_active & ~kept;
	for (index = 0U; index < job->deactivate_count; index++) {
		slot = (uint32_t)job->deactivate[index];
		CHECK((expected & (1U << slot)) != 0U);
		expected &= ~(1U << slot);
	}
	CHECK(expected == 0U);

	/* The record of the decode. */
	info = job->picture_info;
	CHECK(fake_submits < JOBS);
	record = &fake_jobs[fake_submits % JOBS];
	memset(record, 0, sizeof(*record));
	record->setup = job->setup;
	record->reset = job->reset;
	record->reference_count = job->reference_count;
	for (index = 0U; index < job->reference_count && index < 3U; index++)
		record->references[index] = job->references[index];
	memcpy(record->names, job->names, sizeof(record->names));
	record->deactivate_count = job->deactivate_count;
	for (index = 0U; index < job->deactivate_count && index < MEDIA_GPU_SLOTS; index++)
		record->deactivate[index] = job->deactivate[index];
	record->width = job->width;
	record->height = job->height;
	record->compressed_offset = job->compressed_offset;
	record->tiles_offset = job->tiles_offset;
	for (index = 0U; index < video->slots; index++)
		record->extents[index] = job->extents[index];
	record->info = *info;
	record->color = *info->pColorConfig;
	record->loop = *info->pLoopFilter;
	if (info->pSegmentation != NULL) {
		record->segmented = 1;
		record->segmentation = *info->pSegmentation;
	}

	/* The picture carries the number of its decode. */
	video->pending_slot = (uint32_t)job->setup;
	if (video->gpu) {
		media_gpu_slots_hold(output, video->gpu_slots, (unsigned)job->setup, 0U, 0U);
		fake_gpu_serial[job->setup] = fake_submits;
	} else {
		CHECK(output->width == job->width && output->height == job->height);
		memcpy(output->luma, &fake_submits, sizeof(fake_submits));
	}
	fake_submits++;
	video->ticket++;
	*ticket = video->ticket;
	return 0;
}

/* Completes the decode: the model takes it when it succeeds. */
int
media_vkvideo_runtime_finish(
	struct vkvideo_runtime *video,
	uint32_t ticket)
{
	uint32_t released[MEDIA_VP9_SLOTS];
	uint32_t kept;
	uint32_t index;
	unsigned count;

	CHECK(ticket == video->ticket);
	if (fake_finish_failures != 0U) {
		fake_finish_failures--;
		return fake_finish_error;
	}
	kept = 0U;
	for (index = 0U; index < MEDIA_VP9_SLOTS; index++) {
		if (model.slots[index].present)
			kept |= 1U << model.slots[index].picture;
	}
	model_extent[video->pending_slot].width = video->pending.width;
	model_extent[video->pending_slot].height = video->pending.height;
	media_vp9_stream_advance(&model, &video->pending, video->pending_slot, released, &count);
	model_active = kept;
	if (video->pending.refresh != 0U)
		model_active |= 1U << video->pending_slot;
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
	return media_gpu_slots_held(video->gpu_slots);
}

uint32_t
media_vkvideo_runtime_slots(
	const struct vkvideo_runtime *video)
{
	return video->slots;
}

uint32_t
media_vkvideo_runtime_flights(
	const struct vkvideo_runtime *video)
{
	(void)video;
	return 1U;
}

int
media_vkvideo_runtime_skips_failed(
	const struct vkvideo_runtime *video)
{
	(void)video;
	return 0;
}

int
media_vkvideo_runtime_gpu(
	const struct vkvideo_runtime *video)
{
	return video != NULL && video->gpu;
}

unsigned
media_vkvideo_runtime_hold(
	const struct vkvideo_runtime *video)
{
	if (video == NULL || !video->gpu)
		return 0U;
	return video->hold;
}

void
media_vkvideo_runtime_close(
	struct vkvideo_runtime *video)
{
	if (video == NULL)
		return;
	fake_closes++;
	media_gpu_slots_unref(video->gpu_slots);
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

/* Puts the device back to one that decodes everything. */
static void
device_reset(
	void)
{
	fake_open_problem = 0;
	fake_gpu = 0;
	fake_submit_failures = 0U;
	fake_finish_failures = 0U;
	fake_opens = 0U;
	fake_closes = 0U;
	fake_submits = 0U;
	media_vp9_stream_reset(&model);
	model_active = 0U;
}

/* Opens a VP9 track of a size and codec record through the back end. */
static int
open_track(
	uint32_t width,
	uint32_t height,
	const uint8_t *private_data,
	size_t private_size,
	void **decoder)
{
	struct media_track track;

	memset(&track, 0, sizeof(track));
	track.codec = MEDIA_CODEC_VP9;
	track.width = width;
	track.height = height;
	track.private_data = private_data;
	track.private_size = private_size;
	return media_vkvideo_ops.open(&track, decoder);
}

/* Reports the number of the decode that made a picture. */
static uint32_t
serial_of(
	const struct media_picture *picture)
{
	uint32_t serial;

	if (picture->gpu != NULL)
		return fake_gpu_serial[picture->gpu_slot];
	memcpy(&serial, picture->luma, sizeof(serial));
	return serial;
}

/* Takes every picture the decoder has: their count, or a negative errno value. */
static int
take(
	void *decoder,
	struct got *got)
{
	struct media_picture *picture;
	int64_t time;
	int received;
	int count;

	count = 0;
	for (;;) {
		received = media_vkvideo_ops.receive(decoder, &time);
		if (received < 0)
			return received;
		if (received == 0)
			return count;
		picture = media_vkvideo_ops.picture(decoder);
		CHECK(picture != NULL);
		if (got != NULL && count < (int)GOT) {
			got[count].time = time;
			got[count].serial = serial_of(picture);
			media_vkvideo_ops.picture_size(picture, &got[count].width, &got[count].height);
			got[count].colour = picture->colour;
			got[count].full_range = picture->full_range;
		}
		count++;
		media_vkvideo_ops.picture_free(picture);
	}
}

/* Sends one packet and takes its pictures: their count, or a negative errno value. */
static int
feed(
	void *decoder,
	const uint8_t *data,
	size_t size,
	int64_t time,
	struct got *got)
{
	struct media_packet packet;
	int error;

	memset(&packet, 0, sizeof(packet));
	packet.data = data;
	packet.size = size;
	packet.pts_us = time;
	error = media_vkvideo_ops.send(decoder, &packet);
	if (error != 0)
		return -error;
	return take(decoder, got);
}

/* Appends the low bits of a value, the highest first. */
static void
put(
	struct bits *bits,
	uint32_t value,
	unsigned count)
{
	unsigned index;
	uint32_t bit;

	for (index = count; index > 0U; index--) {
		bit = (value >> (index - 1U)) & 1U;
		bits->data[bits->position / 8U] |= (uint8_t)(bit << (7U - bits->position % 8U));
		bits->position++;
	}
}

/* Appends a magnitude and then its sign. */
static void
put_signed(
	struct bits *bits,
	int value,
	unsigned count)
{
	put(bits, (uint32_t)abs(value), count);
	put(bits, value < 0, 1U);
}

/* Appends a frame's width and height, each less one. */
static void
put_size(
	struct bits *bits,
	const struct spec *spec)
{
	put(bits, spec->width - 1U, 16U);
	put(bits, spec->height - 1U, 16U);
}

/*
 * The loop filter, quantizers and segmentation: plain, or with every kind of
 * value (features), whose numbers the test of the records expects.
 */
static void
put_values(
	struct bits *bits,
	const struct spec *spec)
{
	unsigned index;

	put(bits, 17U, 6U);
	put(bits, 3U, 3U);
	put(bits, spec->features != 0, 1U);
	if (spec->features) {
		put(bits, 1U, 1U);
		put(bits, 0U, 1U);
		put(bits, 1U, 1U);
		put_signed(bits, -5, 6U);
		put(bits, 0U, 1U);
		put(bits, 1U, 1U);
		put_signed(bits, 7, 6U);
		put(bits, 0U, 1U);
		put(bits, 1U, 1U);
		put_signed(bits, -3, 6U);
	}
	put(bits, 99U, 8U);
	if (spec->features) {
		put(bits, 1U, 1U);
		put_signed(bits, -2, 4U);
		put(bits, 0U, 1U);
		put(bits, 1U, 1U);
		put_signed(bits, 9, 4U);
	} else {
		put(bits, 0U, 3U);
	}
	put(bits, spec->features != 0, 1U);
	if (spec->features) {
		put(bits, 1U, 1U);
		for (index = 0U; index < 7U; index++) {
			put(bits, 1U, 1U);
			put(bits, 10U + index, 8U);
		}
		put(bits, 1U, 1U);
		for (index = 0U; index < 3U; index++) {
			put(bits, index == 1U, 1U);
			if (index == 1U)
				put(bits, 200U, 8U);
		}
		put(bits, 1U, 1U);
		put(bits, 1U, 1U);
		for (index = 0U; index < 8U; index++) {
			put(bits, index == 2U, 1U);
			if (index == 2U)
				put_signed(bits, 40, 8U);
			put(bits, 0U, 1U);
			put(bits, index == 5U, 1U);
			if (index == 5U)
				put(bits, 2U, 2U);
			put(bits, 0U, 1U);
		}
	}
}

/* Writes one frame: its uncompressed header, a byte of compressed header and two of tile data.  Returns its bytes. */
static size_t
write_frame(
	uint8_t *out,
	const struct spec *spec)
{
	struct bits bits;
	unsigned index;
	unsigned superblocks;
	size_t size;

	memset(&bits, 0, sizeof(bits));
	put(&bits, 2U, 2U);
	put(&bits, spec->profile & 1U, 1U);
	put(&bits, spec->profile >> 1, 1U);
	put(&bits, spec->show_existing != 0, 1U);
	if (spec->show_existing) {
		put(&bits, spec->slot, 3U);
		out[0] = bits.data[0];
		return 1U;
	}
	put(&bits, !spec->key, 1U);
	put(&bits, spec->show != 0, 1U);
	put(&bits, spec->error_resilient != 0, 1U);
	if (!spec->key) {
		if (!spec->show)
			put(&bits, spec->intra_only != 0, 1U);
		if (!spec->error_resilient)
			put(&bits, 0U, 2U);
	}
	if (spec->key || spec->intra_only) {
		put(&bits, 0x498342U, 24U);
		if (spec->key || spec->profile > 0U) {
			put(&bits, spec->color_space, 3U);
			put(&bits, spec->full_range != 0, 1U);
			if (spec->profile == 1U)
				put(&bits, 0U, 3U);
		}
		if (!spec->key)
			put(&bits, spec->refresh, 8U);
		put_size(&bits, spec);
		put(&bits, 0U, 1U);
	} else {
		put(&bits, spec->refresh, 8U);
		for (index = 0U; index < 3U; index++) {
			put(&bits, spec->reference[index], 3U);
			put(&bits, spec->sign[index], 1U);
		}
		for (index = 0U; index < 3U; index++) {
			put(&bits, spec->size_from == (int)index, 1U);
			if (spec->size_from == (int)index)
				break;
		}
		if (spec->size_from < 0)
			put_size(&bits, spec);
		put(&bits, 0U, 1U);
		put(&bits, spec->features != 0, 1U);
		put(&bits, 0U, 1U);
		put(&bits, 2U, 2U);
	}
	if (!spec->error_resilient) {
		put(&bits, 1U, 1U);
		put(&bits, 0U, 1U);
	}
	put(&bits, spec->context, 2U);
	put_values(&bits, spec);

	/* No more tile columns than the least (one bit says so when more were allowed), and one row. */
	superblocks = (spec->width + 63U) / 64U;
	if (superblocks / 2U >= 4U)
		put(&bits, 0U, 1U);
	put(&bits, 0U, 1U);
	put(&bits, 1U, 16U);
	size = (bits.position + 7U) / 8U;
	memcpy(out, bits.data, size);
	out[size] = 0x11U;
	out[size + 1U] = 0x22U;
	out[size + 2U] = 0x33U;
	return size + 3U;
}

/* A shown key frame of a size, in BT.709. */
static struct spec
key_spec(
	unsigned width,
	unsigned height)
{
	struct spec spec;

	memset(&spec, 0, sizeof(spec));
	spec.key = 1;
	spec.show = 1;
	spec.width = width;
	spec.height = height;
	spec.color_space = 2U;
	return spec;
}

/* An inter frame of the first reference's size. */
static struct spec
inter_spec(
	unsigned refresh,
	unsigned last,
	unsigned golden,
	unsigned altref)
{
	struct spec spec;

	memset(&spec, 0, sizeof(spec));
	spec.show = 1;
	spec.refresh = refresh;
	spec.reference[0] = last;
	spec.reference[1] = golden;
	spec.reference[2] = altref;
	spec.size_from = 0;
	spec.width = 320U;
	spec.height = 240U;
	return spec;
}

/* A frame that shows a slot's picture again. */
static struct spec
existing_spec(
	unsigned slot)
{
	struct spec spec;

	memset(&spec, 0, sizeof(spec));
	spec.show_existing = 1;
	spec.slot = slot;
	return spec;
}

/* Writes and feeds one frame. */
static int
feed_spec(
	void *decoder,
	struct spec spec,
	int64_t time,
	struct got *got)
{
	uint8_t frame[600];
	size_t size;

	size = write_frame(frame, &spec);
	return feed(decoder, frame, size, time, got);
}

/* Opens a 320x240 track on a new device. */
static void *
open_stream(
	void)
{
	void *decoder;
	int error;

	device_reset();
	error = open_track(320U, 240U, NULL, 0U, &decoder);
	CHECK(error == 0);
	if (error != 0)
		exit(2);
	return decoder;
}

/* Frames shown again: at once, twice, and seventy frames later; a frame that refreshes nothing; shared references. */
static void
test_references(
	void)
{
	struct got got[GOT];
	struct media_packet packet;
	struct spec hidden;
	void *decoder;
	unsigned index;
	uint32_t slot_of_key;

	decoder = open_stream();
	CHECK(feed_spec(decoder, key_spec(320U, 240U), 100, got) == 1);
	CHECK(got[0].serial == 0U && got[0].time == 100 && got[0].width == 320 && got[0].height == 240);
	CHECK(fake_jobs[0].reset == 1 && fake_jobs[0].reference_count == 0U);
	slot_of_key = (uint32_t)fake_jobs[0].setup;

	/* Three names of one image are one reference. */
	CHECK(feed_spec(decoder, inter_spec(0x01U, 0U, 1U, 2U), 101, got) == 1);
	CHECK(fake_jobs[1].reset == 0 && fake_jobs[1].reference_count == 1U);

	/* A frame using only the new picture leaves the key's image, which other slots name, active. */
	CHECK(feed_spec(decoder, inter_spec(0x01U, 0U, 0U, 0U), 102, got) == 1);
	CHECK(fake_jobs[2].reference_count == 1U && (uint32_t)fake_jobs[2].references[0] != slot_of_key);
	for (index = 0U; index < fake_jobs[2].deactivate_count; index++)
		CHECK((uint32_t)fake_jobs[2].deactivate[index] != slot_of_key);

	/* A frame that refreshes nothing is shown, and its image is free for the next frame. */
	CHECK(feed_spec(decoder, inter_spec(0x00U, 0U, 1U, 2U), 103, got) == 1);
	CHECK(got[0].serial == 3U);
	CHECK(feed_spec(decoder, inter_spec(0x01U, 0U, 1U, 2U), 104, got) == 1);
	CHECK(fake_jobs[4].setup == fake_jobs[3].setup);

	/* The key's picture shown again, twice, without a decode. */
	CHECK(feed_spec(decoder, existing_spec(7U), 200, got) == 1);
	CHECK(got[0].serial == 0U && got[0].time == 200);
	CHECK(feed_spec(decoder, existing_spec(7U), 201, got) == 1);
	CHECK(got[0].serial == 0U && got[0].time == 201);
	CHECK(fake_submits == 5U);

	/* Seventy frames later it is still there. */
	for (index = 0U; index < 70U; index++)
		CHECK(feed_spec(decoder, inter_spec(0x01U, 0U, 1U, 2U), 300 + (int64_t)index, got) == 1);
	CHECK(feed_spec(decoder, existing_spec(7U), 500, got) == 1);
	CHECK(got[0].serial == 0U);

	/* A hidden frame gives nothing; the drain ends; a packet after it is refused. */
	hidden = inter_spec(0x02U, 0U, 1U, 2U);
	hidden.show = 0;
	CHECK(feed_spec(decoder, hidden, 600, got) == 0);
	CHECK(media_vkvideo_ops.send(decoder, NULL) == 0);
	CHECK(take(decoder, got) == 0);
	memset(&packet, 0, sizeof(packet));
	CHECK(media_vkvideo_ops.send(decoder, &packet) == EINVAL);
	media_vkvideo_ops.close(decoder);
	CHECK(fake_opens == fake_closes);
}

/* A superframe: a hidden frame and a shown one in one packet, one picture out; and the records of a frame's values. */
static void
test_records(
	void)
{
	struct got got[GOT];
	const struct job_record *record;
	struct spec spec;
	uint8_t packet[1400];
	uint8_t first[600];
	uint8_t second[600];
	size_t first_size;
	size_t second_size;
	size_t size;
	size_t part;
	unsigned index;
	void *decoder;
	unsigned passed;

	decoder = open_stream();
	CHECK(media_vkvideo_ops.decoder_name(decoder) != NULL && strcmp(media_vkvideo_ops.decoder_name(decoder), "vp9") == 0);
	CHECK(media_vkvideo_ops.unseen(decoder, 0, &passed) == ENOTSUP);
	spec = key_spec(320U, 240U);
	spec.color_space = 0U;
	CHECK(feed_spec(decoder, spec, 1, got) == 1);
	CHECK(got[0].colour == MEDIA_COLOUR_601 && got[0].full_range == 0);

	/* The superframe, its hidden frame with every kind of value. */
	spec = inter_spec(0x04U, 0U, 1U, 2U);
	spec.show = 0;
	spec.sign[1] = 1U;
	spec.sign[2] = 1U;
	spec.context = 3U;
	spec.features = 1;
	first_size = write_frame(first, &spec);
	spec = inter_spec(0x01U, 2U, 0U, 1U);
	second_size = write_frame(second, &spec);
	memcpy(packet, first, first_size);
	memcpy(packet + first_size, second, second_size);
	size = first_size + second_size;
	packet[size++] = 0xc0U | (3U << 3) | 1U;
	for (index = 0U; index < 2U; index++) {
		part = index == 0U ? first_size : second_size;
		packet[size++] = (uint8_t)part;
		packet[size++] = (uint8_t)(part >> 8);
		packet[size++] = 0U;
		packet[size++] = 0U;
	}
	packet[size++] = 0xc0U | (3U << 3) | 1U;
	CHECK(feed(decoder, packet, size, 2, got) == 1);
	CHECK(fake_submits == 3U && got[0].serial == 2U && got[0].time == 2);

	record = &fake_jobs[1];
	CHECK(record->info.flags.show_frame == 0U && record->info.flags.intra_only == 0U);
	CHECK(record->info.flags.allow_high_precision_mv == 1U);
	CHECK(record->info.flags.refresh_frame_context == 1U && record->info.flags.frame_parallel_decoding_mode == 0U);
	CHECK(record->info.flags.segmentation_enabled == 1U && record->info.flags.UsePrevFrameMvs == 1U);
	CHECK(record->info.profile == STD_VIDEO_VP9_PROFILE_0 && record->info.frame_type == STD_VIDEO_VP9_FRAME_TYPE_NON_KEY);
	CHECK(record->info.frame_context_idx == 3U && record->info.refresh_frame_flags == 0x04U);
	CHECK(record->info.ref_frame_sign_bias_mask == ((1U << 2) | (1U << 3)));
	CHECK(record->info.interpolation_filter == STD_VIDEO_VP9_INTERPOLATION_FILTER_EIGHTTAP_SHARP);
	CHECK(record->info.base_q_idx == 99U && record->info.delta_q_y_dc == -2 && record->info.delta_q_uv_dc == 0 && record->info.delta_q_uv_ac == 9);
	CHECK(record->color.BitDepth == 8U && record->color.subsampling_x == 1U && record->color.subsampling_y == 1U);
	CHECK(record->loop.loop_filter_level == 17U && record->loop.loop_filter_sharpness == 3U);
	CHECK(record->loop.flags.loop_filter_delta_enabled == 1U && record->loop.flags.loop_filter_delta_update == 1U);
	CHECK(record->loop.update_ref_delta == ((1U << 1) | (1U << 3)) && record->loop.update_mode_delta == (1U << 1));
	CHECK(record->loop.loop_filter_ref_deltas[0] == 1 && record->loop.loop_filter_ref_deltas[1] == -5 && record->loop.loop_filter_ref_deltas[3] == 7);
	CHECK(record->loop.loop_filter_mode_deltas[0] == 0 && record->loop.loop_filter_mode_deltas[1] == -3);
	CHECK(record->segmented);
	CHECK(record->segmentation.flags.segmentation_update_map == 1U && record->segmentation.flags.segmentation_temporal_update == 1U);
	CHECK(record->segmentation.flags.segmentation_update_data == 1U && record->segmentation.flags.segmentation_abs_or_delta_update == 1U);
	CHECK(record->segmentation.segmentation_tree_probs[0] == 10U && record->segmentation.segmentation_tree_probs[6] == 16U);
	CHECK(record->segmentation.segmentation_pred_prob[0] == 255U && record->segmentation.segmentation_pred_prob[1] == 200U);
	CHECK(record->segmentation.FeatureEnabled[2] == 1U && record->segmentation.FeatureData[2][0] == 40);
	CHECK(record->segmentation.FeatureEnabled[5] == 4U && record->segmentation.FeatureData[5][2] == 2);
	CHECK(fake_jobs[2].segmented == 0 && fake_jobs[2].info.pSegmentation == NULL);

	/* The key frame's records. */
	record = &fake_jobs[0];
	CHECK(record->info.frame_type == STD_VIDEO_VP9_FRAME_TYPE_KEY && record->info.refresh_frame_flags == 0xffU);
	CHECK(record->names[0] == -1 && record->names[1] == -1 && record->names[2] == -1);

	/* An intra-only frame refreshing one slot. */
	spec = inter_spec(0x80U, 0U, 0U, 0U);
	spec.show = 0;
	spec.intra_only = 1;
	CHECK(feed_spec(decoder, spec, 3, got) == 0);
	CHECK(fake_jobs[3].info.flags.intra_only == 1U && fake_jobs[3].reference_count == 0U);
	media_vkvideo_ops.close(decoder);
}

/* Failed decodes: the references go, the next key frame recovers, and too many lose the stream. */
static void
test_failures(
	void)
{
	struct got got[GOT];
	void *decoder;
	unsigned index;
	int count;

	decoder = open_stream();
	CHECK(feed_spec(decoder, key_spec(320U, 240U), 1, got) == 1);
	fake_finish_error = EBADMSG;
	fake_finish_failures = 1U;
	CHECK(feed_spec(decoder, inter_spec(0x01U, 0U, 1U, 2U), 2, got) == 0);
	CHECK(fake_submits == 2U);

	/* Nothing before a key frame reaches the device, and those are not counted. */
	for (index = 0U; index < 20U; index++)
		CHECK(feed_spec(decoder, inter_spec(0x01U, 0U, 1U, 2U), 3, got) == 0);
	CHECK(feed_spec(decoder, existing_spec(0U), 3, got) == 0);
	CHECK(fake_submits == 2U);
	CHECK(feed_spec(decoder, key_spec(320U, 240U), 4, got) == 1);
	CHECK(fake_jobs[2].reset == 1 && got[0].time == 4);

	/* A submission the driver refuses is lost the same way. */
	fake_submit_error = EINVAL;
	fake_submit_failures = 1U;
	CHECK(feed_spec(decoder, inter_spec(0x01U, 0U, 1U, 2U), 5, got) == 0);
	CHECK(feed_spec(decoder, key_spec(320U, 240U), 6, got) == 1);

	/* Eight key frames that fail in a row. */
	fake_finish_error = EBADMSG;
	fake_finish_failures = 100U;
	for (index = 0U; index < 7U; index++)
		CHECK(feed_spec(decoder, key_spec(320U, 240U), 7, got) == 0);
	count = feed_spec(decoder, key_spec(320U, 240U), 8, got);
	CHECK(count == -EIO);
	CHECK(feed_spec(decoder, key_spec(320U, 240U), 9, got) == -EIO);

	/* A flush forgets the failure. */
	fake_finish_failures = 0U;
	media_vkvideo_ops.flush(decoder);
	CHECK(feed_spec(decoder, inter_spec(0x01U, 0U, 1U, 2U), 10, got) == 0);
	CHECK(feed_spec(decoder, key_spec(320U, 240U), 11, got) == 1);
	media_vkvideo_ops.close(decoder);
	CHECK(fake_opens == fake_closes);

	/* A device that stops is opened again once. */
	decoder = open_stream();
	CHECK(feed_spec(decoder, key_spec(320U, 240U), 1, got) == 1);
	fake_finish_error = EIO;
	fake_finish_failures = 1U;
	CHECK(feed_spec(decoder, inter_spec(0x01U, 0U, 1U, 2U), 2, got) == 0);
	CHECK(fake_opens == 2U && fake_closes == 1U);
	CHECK(feed_spec(decoder, key_spec(320U, 240U), 3, got) == 1);
	CHECK(fake_jobs[2].reset == 1);
	fake_submit_error = ENODEV;
	fake_submit_failures = 1U;
	CHECK(feed_spec(decoder, inter_spec(0x01U, 0U, 1U, 2U), 4, got) == -EIO);
	CHECK(fake_opens == 2U);
	media_vkvideo_ops.close(decoder);
	CHECK(fake_opens == fake_closes);

	/* One that cannot be opened again ends the stream. */
	decoder = open_stream();
	CHECK(feed_spec(decoder, key_spec(320U, 240U), 1, got) == 1);
	fake_finish_error = EIO;
	fake_finish_failures = 1U;
	fake_open_problem = MEDIA_PROBLEM_DEVICE;
	CHECK(feed_spec(decoder, inter_spec(0x01U, 0U, 1U, 2U), 2, got) == -EIO);
	media_vkvideo_ops.close(decoder);
	CHECK(fake_opens == fake_closes);

	/* Lack of memory ends it at once. */
	decoder = open_stream();
	fake_submit_error = ENOMEM;
	fake_submit_failures = 1U;
	CHECK(feed_spec(decoder, key_spec(320U, 240U), 1, got) == -ENOMEM);
	media_vkvideo_ops.close(decoder);
}

/* Sizes: smaller frames keep the context, a larger key frame makes one, a larger inter frame waits for a key frame. */
static void
test_sizes(
	void)
{
	struct got got[GOT];
	struct spec spec;
	void *decoder;
	uint32_t slot;

	decoder = open_stream();
	CHECK(fake_shape.width == 320U && fake_shape.height == 240U);
	CHECK(feed_spec(decoder, key_spec(161U, 121U), 1, got) == 1);
	CHECK(got[0].width == 161 && got[0].height == 121);
	spec = inter_spec(0x01U, 0U, 1U, 2U);
	spec.width = 161U;
	spec.height = 121U;
	CHECK(feed_spec(decoder, spec, 2, got) == 1);
	CHECK(fake_opens == 1U);
	slot = (uint32_t)fake_jobs[1].references[0];
	CHECK(fake_jobs[1].extents[slot].width == 161U && fake_jobs[1].extents[slot].height == 121U);

	spec = key_spec(402U, 300U);
	spec.full_range = 1;
	CHECK(feed_spec(decoder, spec, 3, got) == 1);
	CHECK(got[0].full_range == 1);
	CHECK(fake_opens == 2U && fake_closes == 1U);
	CHECK(fake_shape.width == 408U && fake_shape.height == 304U);
	CHECK(got[0].width == 402 && got[0].height == 300 && got[0].colour == MEDIA_COLOUR_709);
	CHECK(fake_jobs[2].reset == 1);

	/* A larger inter frame is dropped until a key frame. */
	spec = inter_spec(0x01U, 0U, 1U, 2U);
	spec.size_from = -1;
	spec.width = 448U;
	spec.height = 320U;
	CHECK(feed_spec(decoder, spec, 4, got) == 0);
	CHECK(feed_spec(decoder, inter_spec(0x01U, 0U, 1U, 2U), 5, got) == 0);
	CHECK(fake_submits == 3U && fake_opens == 2U);
	CHECK(feed_spec(decoder, key_spec(320U, 240U), 6, got) == 1);
	CHECK(fake_opens == 2U);
	media_vkvideo_ops.close(decoder);
	CHECK(fake_opens == fake_closes);
}

/* Pictures the GPU holds: with every image held the frame waits, and goes on once one is freed. */
static void
test_gpu(
	void)
{
	struct media_picture *held[24];
	struct media_packet packet;
	struct spec spec;
	uint8_t frame[600];
	unsigned hold;
	unsigned count;
	unsigned index;
	int64_t time;
	void *decoder;
	int gpu;

	device_reset();
	fake_gpu = 1;
	CHECK(open_track(320U, 240U, NULL, 0U, &decoder) == 0);
	CHECK(media_vkvideo_ops.gpu_hold(decoder, 6U) == 0);
	media_vkvideo_ops.gpu_info(decoder, &hold, &gpu);
	CHECK(gpu == 1 && hold == 6U);
	CHECK(media_vkvideo_ops.gpu_hold(decoder, 6U) == 0);
	CHECK(media_vkvideo_ops.room(decoder) == 1);

	/* The program keeps every picture: sixteen images. */
	count = 0U;
	for (index = 0U; index < 16U; index++) {
		spec = index == 0U ? key_spec(320U, 240U) : inter_spec(0x01U, 0U, 1U, 2U);
		memset(&packet, 0, sizeof(packet));
		packet.data = frame;
		packet.size = write_frame(frame, &spec);
		packet.pts_us = index;
		CHECK(media_vkvideo_ops.send(decoder, &packet) == 0);
		CHECK(media_vkvideo_ops.receive(decoder, &time) == 1);
		held[count++] = media_vkvideo_ops.picture(decoder);
		CHECK(media_vkvideo_ops.receive(decoder, &time) == 0);
	}
	CHECK(media_vkvideo_ops.room(decoder) == 0);

	/* The next frame is taken and waits; nothing of it is lost. */
	spec = inter_spec(0x01U, 0U, 1U, 2U);
	memset(&packet, 0, sizeof(packet));
	packet.data = frame;
	packet.size = write_frame(frame, &spec);
	packet.pts_us = 99;
	CHECK(media_vkvideo_ops.send(decoder, &packet) == 0);
	CHECK(media_vkvideo_ops.receive(decoder, &time) == 0);
	CHECK(media_vkvideo_ops.room(decoder) == 1);
	CHECK(media_vkvideo_ops.send(decoder, &packet) == EAGAIN);
	CHECK(fake_submits == 16U);
	media_vkvideo_ops.picture_free(held[5]);
	held[5] = NULL;
	CHECK(media_vkvideo_ops.receive(decoder, &time) == 1);
	CHECK(time == 99 && fake_submits == 17U);
	held[5] = media_vkvideo_ops.picture(decoder);
	CHECK(media_vkvideo_ops.receive(decoder, &time) == 0);

	/* A flush drops a waiting frame; after it only a key frame is decoded. */
	CHECK(media_vkvideo_ops.send(decoder, &packet) == 0);
	CHECK(media_vkvideo_ops.receive(decoder, &time) == 0);
	media_vkvideo_ops.flush(decoder);
	media_vkvideo_ops.picture_free(held[5]);
	held[5] = NULL;
	CHECK(media_vkvideo_ops.send(decoder, &packet) == 0);
	CHECK(media_vkvideo_ops.receive(decoder, &time) == 0);
	CHECK(fake_submits == 17U);
	spec = key_spec(320U, 240U);
	packet.size = write_frame(frame, &spec);
	CHECK(media_vkvideo_ops.send(decoder, &packet) == 0);
	CHECK(media_vkvideo_ops.receive(decoder, &time) == 1);
	held[5] = media_vkvideo_ops.picture(decoder);
	CHECK(media_vkvideo_ops.receive(decoder, &time) == 0);

	/* A close with a frame waiting; the program's pictures outlive the decoder. */
	spec = inter_spec(0x01U, 0U, 1U, 2U);
	packet.size = write_frame(frame, &spec);
	CHECK(media_vkvideo_ops.send(decoder, &packet) == 0);
	CHECK(media_vkvideo_ops.receive(decoder, &time) == 0);
	media_vkvideo_ops.close(decoder);
	CHECK(fake_opens == fake_closes);
	for (index = 0U; index < count; index++)
		media_vkvideo_ops.picture_free(held[index]);
}

/* Opening: the container's record, the device's refusal, the first key frame's refusal at send. */
static void
test_open(
	void)
{
	static const uint8_t webm_profile2[] = { 1U, 1U, 2U, 2U, 1U, 31U, 3U, 1U, 10U };
	static const uint8_t webm_level31[] = { 1U, 1U, 0U, 2U, 1U, 31U, 3U, 1U, 8U, 4U, 1U, 1U };
	static const uint8_t webm_deep[] = { 3U, 1U, 10U };
	static const uint8_t webm_short[] = { 1U, 200U, 2U };
	static const uint8_t vpcc_profile2[] = { 1U, 0U, 0U, 0U, 2U, 40U, 0xa2U, 1U, 1U, 1U, 0U, 0U };
	static const uint8_t vpcc_level50[] = { 1U, 0U, 0U, 0U, 0U, 50U, 0x82U, 1U, 1U, 1U, 0U, 0U };
	struct got got[GOT];
	struct spec spec;
	void *decoder;

	device_reset();
	CHECK(open_track(320U, 240U, webm_profile2, sizeof(webm_profile2), &decoder) == MEDIA_PROBLEM_PROFILE);
	CHECK(open_track(320U, 240U, vpcc_profile2, sizeof(vpcc_profile2), &decoder) == MEDIA_PROBLEM_PROFILE);
	CHECK(open_track(320U, 240U, webm_deep, sizeof(webm_deep), &decoder) == MEDIA_PROBLEM_PROFILE);
	CHECK(decoder == NULL);
	CHECK(open_track(320U, 240U, webm_level31, sizeof(webm_level31), &decoder) == 0);
	CHECK(fake_shape.level == STD_VIDEO_VP9_LEVEL_3_1);
	media_vkvideo_ops.close(decoder);
	CHECK(open_track(320U, 240U, vpcc_level50, sizeof(vpcc_level50), &decoder) == 0);
	CHECK(fake_shape.level == STD_VIDEO_VP9_LEVEL_5_0);
	media_vkvideo_ops.close(decoder);
	CHECK(open_track(320U, 240U, webm_short, sizeof(webm_short), &decoder) == 0);
	CHECK(fake_shape.level == STD_VIDEO_VP9_LEVEL_1_0);
	media_vkvideo_ops.close(decoder);
	CHECK(fake_opens == fake_closes);

	/* Without a size, a small context asks the device. */
	device_reset();
	CHECK(open_track(0U, 0U, NULL, 0U, &decoder) == 0);
	CHECK(fake_shape.width == 64U && fake_opens == 1U && fake_closes == 1U);
	CHECK(feed_spec(decoder, key_spec(320U, 240U), 1, got) == 1);
	CHECK(fake_opens == 2U && fake_shape.width == 320U);
	media_vkvideo_ops.close(decoder);
	CHECK(fake_opens == fake_closes);

	/* A device that does not decode VP9. */
	device_reset();
	fake_open_problem = MEDIA_PROBLEM_DEVICE;
	CHECK(open_track(320U, 240U, NULL, 0U, &decoder) == MEDIA_PROBLEM_DEVICE);
	CHECK(open_track(0U, 0U, NULL, 0U, &decoder) == MEDIA_PROBLEM_DEVICE);
	fake_open_problem = MEDIA_PROBLEM_PROFILE;
	CHECK(open_track(320U, 240U, NULL, 0U, &decoder) == MEDIA_PROBLEM_PROFILE);

	/* A first key frame of another profile, or larger than the device takes, is refused at send. */
	decoder = open_stream();
	spec = key_spec(320U, 240U);
	spec.profile = 1U;
	CHECK(feed_spec(decoder, spec, 1, got) == -ENOTSUP);
	CHECK(fake_submits == 0U);
	media_vkvideo_ops.close(decoder);
	decoder = open_stream();
	fake_open_problem = MEDIA_PROBLEM_PROFILE;
	CHECK(feed_spec(decoder, key_spec(448U, 320U), 1, got) == -ENOTSUP);
	media_vkvideo_ops.close(decoder);
	CHECK(fake_opens == fake_closes);
}

/* Reads a little-endian number of an ivf header. */
static uint32_t
read_le32(
	const uint8_t *bytes)
{
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

/* Reads a whole file; the test ends if it cannot. */
static uint8_t *
read_file(
	const char *path,
	size_t *size)
{
	FILE *file;
	uint8_t *data;
	long length;

	file = fopen(path, "rb");
	if (file == NULL)
		exit(2);
	fseek(file, 0, SEEK_END);
	length = ftell(file);
	fseek(file, 0, SEEK_SET);
	data = malloc((size_t)length);
	if (data == NULL || fread(data, 1U, (size_t)length, file) != (size_t)length)
		exit(2);
	fclose(file);
	*size = (size_t)length;
	return data;
}

/* An ivf stream of libvpx: each picture out is the one ffprobe lists, at its time and size. */
static void
test_stream(
	const char *stream_path,
	const char *probe_path)
{
	struct got got[GOT];
	FILE *probe;
	uint8_t *data;
	size_t size;
	size_t at;
	size_t length;
	long long time;
	long long expected_time;
	int width;
	int height;
	int count;
	int index;
	unsigned pictures;
	unsigned hidden;
	void *decoder;

	data = read_file(stream_path, &size);
	probe = fopen(probe_path, "r");
	if (probe == NULL)
		exit(2);
	device_reset();
	CHECK(open_track(0U, 0U, NULL, 0U, &decoder) == 0);
	pictures = 0U;
	for (at = 32U; at + 12U <= size; at += 12U + length) {
		length = read_le32(data + at);
		time = (long long)read_le32(data + at + 4U);
		count = feed(decoder, data + at + 12U, length, time, got);
		CHECK(count >= 0 && count <= 1);
		for (index = 0; index < count; index++) {
			CHECK(fscanf(probe, "%lld,%d,%d", &expected_time, &width, &height) == 3);
			CHECK(got[index].time == expected_time && got[index].width == width && got[index].height == height);
			pictures++;
		}
	}
	CHECK(fscanf(probe, "%lld", &expected_time) != 1);
	hidden = fake_submits > pictures ? fake_submits - pictures : 0U;
	printf("%s: %u pictures, %u decodes, %u hidden\n", stream_path, pictures, fake_submits, hidden);
	CHECK(pictures > 0U);
	media_vkvideo_ops.close(decoder);
	CHECK(fake_opens == fake_closes);
	fclose(probe);
	free(data);
}

/* The stream with one byte changed, two hundred ways: nothing stops the decoder or reads out of bounds. */
static void
test_damage(
	const char *stream_path)
{
	struct got got[GOT];
	uint8_t *data;
	uint8_t *copy;
	size_t size;
	size_t at;
	size_t length;
	size_t place;
	unsigned round;
	unsigned random;
	int count;
	void *decoder;

	data = read_file(stream_path, &size);
	copy = malloc(size);
	if (copy == NULL)
		exit(2);
	random = 1U;
	for (round = 0U; round < 200U; round++) {
		memcpy(copy, data, size);

		/* A byte of a packet, not of the ivf's frame headers: in its header's bytes on even rounds. */
		random = random * 1103515245U + 12345U;
		place = 32U;
		for (at = 32U; at + 12U <= size; at += 12U + length) {
			length = read_le32(data + at);
			place = at + 12U;
			if ((random >> 8) % 40U == 0U)
				break;
			random = random * 1103515245U + 12345U;
		}
		length = read_le32(data + place - 12U);
		random = random * 1103515245U + 12345U;
		if (round % 2U == 0U && length > 12U)
			copy[place + (random >> 8) % 12U] ^= (uint8_t)(1U << (random % 8U));
		else
			copy[place + (random >> 8) % length] ^= (uint8_t)(1U << (random % 8U));

		device_reset();
		CHECK(open_track(0U, 0U, NULL, 0U, &decoder) == 0);
		for (at = 32U; at + 12U <= size; at += 12U + length) {
			length = read_le32(copy + at);

			/* An error ends this copy's stream. */
			count = feed(decoder, copy + at + 12U, length, (int64_t)at, got);
			if (count < 0)
				break;
		}
		media_vkvideo_ops.close(decoder);
		CHECK(fake_opens == fake_closes);
	}
	free(copy);
	free(data);
}

int
main(
	int argc,
	char **argv)
{
	if (argc >= 2 && strcmp(argv[1], "unit") == 0) {
		test_references();
		test_records();
		test_failures();
		test_sizes();
		test_gpu();
		test_open();
	} else if (argc == 4 && strcmp(argv[1], "stream") == 0) {
		test_stream(argv[2], argv[3]);
	} else if (argc == 3 && strcmp(argv[1], "damage") == 0) {
		test_damage(argv[2]);
	} else {
		return 2;
	}
	printf("%u checks, %u failures\n", checks, failures);
	return failures != 0U;
}
