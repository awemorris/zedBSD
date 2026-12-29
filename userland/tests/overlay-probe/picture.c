/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The overlay probe's pictures and report lines.
 *
 * The program's own picture is an NV12 test card in linear rows (75% colour
 * bars over a grey ramp, a red block at the top left) in a shareable blob of
 * the GPU node, exported with its description.  The decoded pictures come
 * from the video decoder (libmedia's pictures the GPU holds) with the
 * description the kernel recorded at their export: on i915 the decoder's Y
 * tiles.  The backlight is set through the panel's backlight device.
 */

#include "probe.h"

#include "userland/desktop/libmedia/media-decoder.h"

#include <uapi/backlight.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

/* The GPU node the program's own pictures are made on. */
#define PROBE_GPU_NODE		"/dev/gpu0"

/* The panel's backlight device. */
#define PROBE_BACKLIGHT		"/dev/backlight/backlight0"

/* The CbCr half of the program's own picture starts on a multiple of this (the display's linear CbCr alignment). */
#define PROBE_UV_ALIGN		0x40000U

/* The bytes one write of the program's own picture copies at most. */
#define PROBE_WRITE_CHUNK	65536U

/* The decoder's pictures a run may keep at once (the frames shown and the next). */
#define PROBE_DECODER_HOLD	4U

/* The BT.709 limited-range 75% colour bars (Y, Cb, Cr): white, yellow, cyan, green, magenta, red, blue, black. */
static const uint8_t probe_bars[8][3] = {
	{ 180U, 128U, 128U }, { 168U, 44U, 136U }, { 145U, 147U, 44U }, { 133U, 63U, 52U },
	{ 63U, 193U, 204U }, { 51U, 109U, 212U }, { 28U, 212U, 120U }, { 16U, 128U, 128U }
};

/* The checks that failed; the report is on one thread. */
static int probe_failed;

/* The program's open of the GPU node, -1 until its first picture. */
static int probe_gpu = -1;

static void probe_sample(uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint8_t *sample);
static int probe_write(uint64_t handle, const uint8_t *data, uint64_t bytes);
static int probe_video_feed(struct probe_video *video, const struct media_packet *packet, unsigned wanted, unsigned *seen);
static int probe_video_take(struct probe_video *video, unsigned *seen, unsigned wanted);

/*
 * Prints one check, "OVERLAY ok|NG <what> (<first> <second>)", and counts a failed one.
 */
void
probe_check(
	int passed,
	const char *what,
	long long first,
	long long second)
{
	/* The line, at once, so that a run cut short keeps it. */
	printf("OVERLAY %s %s (%lld %lld)\n", passed ? "ok" : "NG", what, first, second);
	fflush(stdout);

	/* A failure counts. */
	if (!passed)
		probe_failed++;
}

/* Reports how many checks failed. */
int
probe_failures(
	void)
{
	/* Succeeded: the count. */
	return probe_failed;
}

/* Sleeps for a number of milliseconds. */
void
probe_sleep_ms(
	unsigned milliseconds)
{
	struct timespec pause;

	/* Seconds and the rest in nanoseconds. */
	pause.tv_sec = milliseconds / 1000U;
	pause.tv_nsec = (long)(milliseconds % 1000U) * 1000000L;
	(void)nanosleep(&pause, NULL);
}

/*
 * Makes the program's own NV12 test card of a size in linear rows (pitch a
 * multiple of 64, the CbCr half on 256 KiB) in a shareable blob, and
 * exports it with its description.  Returns 0 or an errno.
 */
int
probe_linear_picture(
	uint32_t width,
	uint32_t height,
	struct probe_picture *picture)
{
	struct gpu_blob_create blob;
	struct gpu_resource_export request;
	uint8_t sample[3];
	uint8_t *data;
	uint64_t bytes;
	uint32_t pitch;
	uint32_t uv_offset;
	uint32_t x;
	uint32_t y;
	int status;
	int error;

	/* The node, opened once. */
	memset(picture, 0, sizeof(*picture));
	picture->fd = -1;
	if (probe_gpu < 0) {
		probe_gpu = open(PROBE_GPU_NODE, O_RDWR | O_CLOEXEC);
		if (probe_gpu < 0)
			return errno;
	}

	/* The rows: Y, then CbCr on its alignment. */
	pitch = (width + 63U) & ~63U;
	uv_offset = (pitch * height + PROBE_UV_ALIGN - 1U) & ~(PROBE_UV_ALIGN - 1U);
	bytes = ((uint64_t)uv_offset + (uint64_t)pitch * (height / 2U) + 4095U) & ~(uint64_t)4095U;

	/* A blob a display of another open may scan. */
	memset(&blob, 0, sizeof(blob));
	blob.version = GPU_ABI_VERSION;
	blob.size = sizeof(blob);
	blob.bytes = bytes;
	blob.flags = GPU_BLOB_MAPPABLE | GPU_BLOB_SHAREABLE | GPU_BLOB_CROSS_DEVICE;
	status = ioctl(probe_gpu, GPU_BLOB_CREATE, &blob);
	if (status != 0)
		return errno;

	/* The test card's samples, written into the blob. */
	data = calloc(1U, (size_t)bytes);
	if (data == NULL)
		return ENOMEM;
	for (y = 0U; y < height; y++) {
		for (x = 0U; x < width; x++) {
			probe_sample(x, y, width, height, sample);
			data[(size_t)y * pitch + x] = sample[0];
		}
	}
	for (y = 0U; y < height / 2U; y++) {
		for (x = 0U; x < width / 2U; x++) {
			probe_sample(2U * x, 2U * y, width, height, sample);
			data[uv_offset + (size_t)y * pitch + 2U * x] = sample[1];
			data[uv_offset + (size_t)y * pitch + 2U * x + 1U] = sample[2];
		}
	}
	error = probe_write(blob.handle, data, bytes);
	free(data);
	if (error != 0)
		return error;

	/* The export with the description of linear rows. */
	memset(&request, 0, sizeof(request));
	request.version = GPU_ABI_VERSION;
	request.size = sizeof(request);
	request.handle = blob.handle;
	request.flags = GPU_HANDLE_CLOEXEC;
	request.fd = -1;
	request.image.version = GPU_ABI_VERSION;
	request.image.size = sizeof(request.image);
	request.image.width = width;
	request.image.height = height;
	request.image.format = GPU_PIXEL_NV12;
	request.image.stride = pitch;
	request.image.allocation_bytes = bytes;
	request.image.usage = 4U;
	request.image.tiling = GPU_IMAGE_LINEAR;
	request.image.layout_parameter = uv_offset >> GPU_IMAGE_NV12_UV_OFFSET_SHIFT;
	status = ioctl(probe_gpu, GPU_RESOURCE_EXPORT, &request);
	if (status != 0)
		return errno;

	/* Succeeded: the capability and the kernel's description. */
	picture->fd = request.fd;
	picture->image = request.image;
	return 0;
}

/* Lets the program's own picture's capability go (the blob goes with the program). */
void
probe_linear_free(
	struct probe_picture *picture)
{
	/* The fd is the program's. */
	if (picture->fd >= 0)
		(void)close(picture->fd);
	picture->fd = -1;
}

/*
 * Opens a video file and decodes its video track until it has wanted
 * pictures the GPU holds with a scanout capability (the first and, for
 * two, the tenth), with their descriptions.  Returns 0 or an errno
 * (ENOTSUP when the pictures have no scanout capability).
 */
int
probe_video_open(
	const char *path,
	unsigned wanted,
	struct probe_video *video)
{
	const struct media_track *track;
	struct media_packet packet;
	unsigned count;
	unsigned index;
	unsigned seen;
	int status;
	int error;

	/* Pictures the GPU holds, a few at once. */
	memset(video, 0, sizeof(*video));
	if (wanted > PROBE_DECODED_MAX)
		wanted = PROBE_DECODED_MAX;
	media_decoder_gpu_pictures(PROBE_DECODER_HOLD);

	/* The file and its first video track. */
	error = media_file_open(path, &video->file);
	if (error != 0)
		return error;
	count = media_file_track_count(video->file);
	track = NULL;
	for (index = 0U; index < count; index++) {
		track = media_file_track(video->file, index);
		if (track->kind == MEDIA_TRACK_VIDEO)
			break;
	}
	if (index == count)
		return ENOENT;
	video->track = index;
	error = media_decoder_open(track, &video->decoder);
	if (error != 0)
		return error;

	/* Packets until the pictures are had, or the file ends (then drained). */
	seen = 0U;
	while (video->count < wanted) {
		status = media_file_read(video->file, &packet);
		if (status != 0 && status != ENODATA)
			return status;
		if (status == 0 && packet.track != video->track)
			continue;
		if (status == ENODATA) {
			error = probe_video_feed(video, NULL, wanted, &seen);
			if (error != 0)
				return error;
			break;
		}
		error = probe_video_feed(video, &packet, wanted, &seen);
		if (error != 0)
			return error;
	}

	/* Too few pictures in the file. */
	if (video->count < wanted)
		return ENODATA;

	/* Succeeded: the pictures, kept until the close. */
	return 0;
}

/* Frees the kept pictures, the decoder and the file. */
void
probe_video_close(
	struct probe_video *video)
{
	unsigned index;

	/* Each kept frame, which owns its capability. */
	for (index = 0U; index < video->count; index++)
		media_frame_free(&video->pictures[index].frame);
	video->count = 0U;

	/* The decoder, then the file. */
	if (video->decoder != NULL)
		media_decoder_close(video->decoder);
	video->decoder = NULL;
	if (video->file != NULL)
		media_file_close(video->file);
	video->file = NULL;
}

/*
 * Sets the panel's backlight to a percentage and gives the one it had.
 * Returns 0 or an errno.
 */
int
probe_backlight(
	unsigned percent,
	unsigned *previous)
{
	struct backlight_props props;
	int descriptor;
	int status;
	int error;

	/* The device, to set. */
	descriptor = open(PROBE_BACKLIGHT, O_RDWR | O_CLOEXEC);
	if (descriptor < 0)
		return errno;

	/* The brightness it has. */
	memset(&props, 0, sizeof(props));
	status = ioctl(descriptor, BACKLIGHTGETSTATUS, &props);
	if (status != 0) {
		error = errno;
		(void)close(descriptor);
		return error;
	}
	*previous = props.brightness;

	/* The new one. */
	memset(&props, 0, sizeof(props));
	props.brightness = percent;
	status = ioctl(descriptor, BACKLIGHTUPDATESTATUS, &props);
	error = 0;
	if (status != 0)
		error = errno;
	(void)close(descriptor);
	if (error != 0)
		return error;

	/* Succeeded: the panel has the brightness asked for. */
	return 0;
}

/* Gives the test card's (Y, Cb, Cr) at a place. */
static void
probe_sample(
	uint32_t x,
	uint32_t y,
	uint32_t width,
	uint32_t height,
	uint8_t *sample)
{
	unsigned bar;

	/* The red block at the top left. */
	if (x < width / 16U && y < height / 9U) {
		sample[0] = 63U;
		sample[1] = 102U;
		sample[2] = 240U;
		return;
	}

	/* The colour bars in the upper two thirds. */
	if (y < (2U * height) / 3U) {
		bar = (x * 8U) / width;
		sample[0] = probe_bars[bar][0];
		sample[1] = probe_bars[bar][1];
		sample[2] = probe_bars[bar][2];
		return;
	}

	/* A white line in the ramp. */
	if (y >= (5U * height) / 6U && y < (5U * height) / 6U + 8U) {
		sample[0] = 235U;
		sample[1] = 128U;
		sample[2] = 128U;
		return;
	}

	/* The grey ramp from black to white. */
	sample[0] = (uint8_t)(16U + (219U * x) / (width - 1U));
	sample[1] = 128U;
	sample[2] = 128U;
}

/* Copies bytes into a blob of the program's open, a bounded piece at a time. */
static int
probe_write(
	uint64_t handle,
	const uint8_t *data,
	uint64_t bytes)
{
	struct gpu_transfer transfer;
	uint64_t at;
	uint32_t chunk;
	int status;

	/* Each piece. */
	for (at = 0U; at < bytes; at += chunk) {
		chunk = PROBE_WRITE_CHUNK;
		if (bytes - at < chunk)
			chunk = (uint32_t)(bytes - at);
		memset(&transfer, 0, sizeof(transfer));
		transfer.version = GPU_ABI_VERSION;
		transfer.size = sizeof(transfer);
		transfer.handle = handle;
		transfer.offset = at;
		transfer.address = (uint64_t)(uintptr_t)(data + at);
		transfer.bytes = chunk;
		status = ioctl(probe_gpu, GPU_RESOURCE_WRITE, &transfer);
		if (status != 0)
			return errno;
	}

	/* Succeeded: the blob holds the bytes. */
	return 0;
}

/* Feeds a packet (NULL drains) and takes the pictures it gives. */
static int
probe_video_feed(
	struct probe_video *video,
	const struct media_packet *packet,
	unsigned wanted,
	unsigned *seen)
{
	int64_t time;
	int received;
	int status;
	int attempts;
	int error;

	/* A packet the decoder has no room for is sent again after its pictures are taken. */
	for (attempts = 0; attempts < 3; attempts++) {
		status = media_decoder_send(video->decoder, packet);
		if (status != 0 && status != EAGAIN)
			return status;

		/* Every picture it has now. */
		for (;;) {
			received = media_decoder_receive(video->decoder, &time);
			if (received < 0)
				return -received;
			if (received == 0)
				break;
			error = probe_video_take(video, seen, wanted);
			if (error != 0)
				return error;
		}
		if (status == 0)
			return 0;
	}

	/* Succeeded: the decoder will take the packet no sooner. */
	return 0;
}

/* Keeps the first decoded picture and the tenth, and frees the others. */
static int
probe_video_take(
	struct probe_video *video,
	unsigned *seen,
	unsigned wanted)
{
	struct media_gpu_scanout scanout;
	struct media_gpu_description description;
	struct probe_picture *picture;
	struct media_frame *frame;
	int keep;
	int error;

	/* The picture. */
	frame = media_decoder_picture(video->decoder);
	if (frame == NULL)
		return ENOMEM;
	keep = 0;
	if ((*seen == 0U || *seen == 9U) && video->count < wanted)
		keep = 1;
	(*seen)++;
	if (!keep) {
		media_frame_free(&frame);
		return 0;
	}

	/* Its scanout capability and description. */
	picture = &video->pictures[video->count];
	memset(&scanout, 0, sizeof(scanout));
	memset(&description, 0, sizeof(description));
	error = media_frame_gpu_scanout(frame, &scanout);
	if (error == 0)
		error = media_frame_gpu_scanout_image(frame, &description);
	if (error != 0 || description.size != sizeof(picture->image)) {
		media_frame_free(&frame);
		return ENOTSUP;
	}
	memcpy(&picture->image, description.data, sizeof(picture->image));

	/* Succeeded: kept with its frame. */
	picture->fd = scanout.scanout_fd;
	picture->frame = frame;
	video->count++;
	return 0;
}
