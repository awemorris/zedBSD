/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The recorder's encoder (video.h).
 *
 * The hardware encoder of the compositor's device is tried first, taking the
 * compositor's pictures in its own GPU images at a fixed quantizer which
 * rate.c moves once a second; then, when allowed, the software encoder at a
 * variable bit rate, taking NV12 from shared memory.  A key picture comes at
 * the start, after a picture the device failed, and four seconds after the
 * last one.
 */

#include "userland/desktop/recorder/video.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <unistd.h>

/* The slots of shared memory, the names tried for each, and the bytes zeroed at once. */
#define VIDEO_SHARED_SLOTS	3U
#define VIDEO_NAME_TRIES	16
#define VIDEO_ZEROS		65536U

/* The time from a key picture to the next forced one. */
#define VIDEO_KEY_US		4000000

/* The software encoder's average and highest bit rate. */
#define VIDEO_BITRATE		8000000U
#define VIDEO_MAX_BITRATE	12000000U

/* The longer side a size the encoder refused is shrunk to. */
#define VIDEO_LONGEST		1920U

static int video_try(struct record_video *video, const struct record_start *start, int hardware);
static int video_create(struct record_video *video, const struct record_start *start, int hardware);
static void video_configure(const struct record_video *video, const struct record_start *start, struct media_encoder_config *config);
static int video_answer(int status);
static int video_hardware_slots(struct record_video *video);
static int video_shared_slots(struct record_video *video);
static int video_shared_slot(struct record_video_slot *slot, unsigned index, size_t bytes);
static int video_shared_object(unsigned index, int *out_descriptor);
static int video_zero(int descriptor, size_t bytes);

/*
 * Opens the encoder START asks for and makes its slots.
 */
int
record_video_open(
	struct record_video *video,
	const struct record_start *start,
	int64_t now_us)
{
	int status;
	int error;

	/* Nothing is open yet. */
	memset(video, 0, sizeof(*video));

	/* The hardware encoder of the compositor's device, else, when allowed, the software one. */
	status = video_try(video, start, 1);
	if (status != 0 && (start->flags & RECORD_ALLOW_SOFTWARE) != 0U)
		status = video_try(video, start, 0);

	/* Neither kind of encoder could be opened. */
	if (status != 0) {
		error = video_answer(status);
		return error;
	}

	/* The codec data the file's header carries. */
	status = media_encoder_codec_data(video->encoder, MEDIA_CODEC_DATA_AVCC, video->avcc, sizeof(video->avcc), &video->avcc_size);
	if (status != 0) {
		record_video_close(video);
		error = video_answer(status);
		return error;
	}

	/* The slots the compositor writes into. */
	if (video->hardware) {
		error = video_hardware_slots(video);
	} else {
		error = video_shared_slots(video);
	}

	/* Slots that could not be made close the encoder again. */
	if (error != 0) {
		record_video_close(video);
		return error;
	}

	/* The quantizer of the hardware encoder moves from the start. */
	record_rate_start(&video->rate, now_us);
	if (video->hardware)
		video->quantizer = video->rate.quantizer;

	/* Succeeded: the slots are all the compositor's. */
	return 0;
}

/*
 * Encodes the picture in a slot and waits for it.
 */
int
record_video_encode(
	struct record_video *video,
	unsigned index,
	int64_t time_us,
	struct media_encoded *packet,
	unsigned *freed)
{
	struct media_encoder_picture picture;
	const uint8_t *map;
	unsigned flags;
	int status;
	int received;

	/* A key picture four seconds after the last one. */
	flags = 0U;
	if (video->keyed && time_us - video->key_us >= VIDEO_KEY_US)
		flags = MEDIA_ENCODE_FORCE_KEY;

	/* Sends the GPU image as it is, or the planes of the shared memory. */
	if (video->hardware) {
		status = media_encoder_send_slot(video->encoder, index, time_us, flags);
	} else {
		map = video->slots[index].map;
		memset(&picture, 0, sizeof(picture));
		picture.plane[0] = map + video->slots[index].message.offset[0];
		picture.plane[1] = map + video->slots[index].message.offset[1];
		picture.stride[0] = (size_t)video->slots[index].message.pitch[0];
		picture.stride[1] = (size_t)video->slots[index].message.pitch[1];
		status = media_encoder_send(video->encoder, &picture, time_us, flags);
	}

	/* A picture the encoder did not take is a failure of the recording. */
	if (status != 0)
		return EIO;

	/* The time of the last picture sent, which the next one must pass. */
	video->sent = 1;
	video->sent_us = time_us;

	/* One picture is in flight at a time, so the next packet is its. */
	received = media_encoder_receive(video->encoder, 0U, packet);
	if (received != 0 && received != EAGAIN)
		return EIO;

	/*
	 * The software encoder copied the picture at the send.  The hardware one
	 * gives its image back at the receive, unless the device never finished
	 * the picture, which leaves no image free.
	 */
	*freed = index;
	if (video->hardware) {
		status = media_encoder_acquire(video->encoder, freed);
		if (status != 0)
			return EIO;
	}

	/* A picture the device never finished has no packet. */
	if (received != 0)
		return EAGAIN;

	/* A key picture restarts the four seconds; the bytes move the quantizer. */
	if ((packet->flags & MEDIA_ENCODED_KEY) != 0U) {
		video->keyed = 1;
		video->key_us = time_us;
	}

	/* The bytes of the picture count toward the quantizer's next move. */
	record_rate_add(&video->rate, packet->size);

	/* Succeeded: *packet holds the picture. */
	return 0;
}

/*
 * Moves the hardware encoder's quantizer once a second.
 */
void
record_video_step(
	struct record_video *video,
	int64_t now_us)
{
	unsigned quantizer;
	int status;

	/* The software encoder keeps its own bit rate. */
	if (!video->hardware)
		return;

	/* A quantizer outside the device's range is left as it was. */
	quantizer = record_rate_step(&video->rate, now_us);
	if (quantizer == video->quantizer)
		return;

	/* Asks the encoder for the new quantizer. */
	status = media_encoder_set_quantizer(video->encoder, quantizer);
	if (status == 0)
		video->quantizer = quantizer;
}

/*
 * Closes the encoder and frees the slots.
 */
void
record_video_close(
	struct record_video *video)
{
	unsigned index;

	/* The shared memory is this process's; the GPU images are the encoder's. */
	for (index = 0U; index < video->count; index++) {
		if (video->hardware)
			continue;

		/* Lets the slot's map go. */
		if (video->slots[index].map != NULL)
			(void)munmap(video->slots[index].map, (size_t)video->slots[index].message.bytes);

		/* Closes the slot's object. */
		(void)close(video->slots[index].descriptor);
	}

	/* No slot is left. */
	video->count = 0U;

	/* The encoder waits for its picture and lets the device go. */
	media_encoder_close(video->encoder);
	video->encoder = NULL;
}

/* Opens one kind of encoder at the size START asks for, shrunk once when the encoder does not take it. */
static int
video_try(
	struct record_video *video,
	const struct record_start *start,
	int hardware)
{
	uint32_t longer;
	int status;

	/* The size the pictures are recorded in. */
	record_fit(start->width, start->height, start->longest, &video->size);
	status = video_create(video, start, hardware);

	/* A size too large for the encoder is shrunk to 1920 on its longer side. */
	longer = video->size.width;
	if (video->size.height > longer)
		longer = video->size.height;

	/* Tries again at the smaller size. */
	if (status == MEDIA_PROBLEM_CONFIG && longer > VIDEO_LONGEST) {
		record_fit(start->width, start->height, VIDEO_LONGEST, &video->size);
		status = video_create(video, start, hardware);
	}

	/* An encoder neither size opens is not to be had. */
	if (status != 0)
		return status;

	/* Succeeded: the encoder is open. */
	return 0;
}

/* Opens the hardware encoder of the compositor's device, or the software one. */
static int
video_create(
	struct record_video *video,
	const struct record_start *start,
	int hardware)
{
	struct media_encoder_config config;
	int status;

	/*
	 * The hardware encoder takes the device's images at a fixed quantizer;
	 * the software one takes no device and keeps a variable bit rate.
	 */
	video_configure(video, start, &config);
	if (hardware) {
		config.allow = MEDIA_ENCODER_HARDWARE;
		config.input = MEDIA_ENCODER_INPUT_GPU_NV12;
		config.rate_control = MEDIA_ENCODER_RATE_CQP;
		config.qp = RECORD_QUANTIZER_START;
		memcpy(config.device_uuid, start->device_uuid, sizeof(config.device_uuid));
		memcpy(config.driver_uuid, start->driver_uuid, sizeof(config.driver_uuid));
	} else {
		config.allow = MEDIA_ENCODER_SOFTWARE;
		config.input = MEDIA_ENCODER_INPUT_NV12;
		config.rate_control = MEDIA_ENCODER_RATE_VBR;
		config.bitrate = VIDEO_BITRATE;
		config.max_bitrate = VIDEO_MAX_BITRATE;
	}

	/* Opens it. */
	status = media_encoder_create(&config, &video->encoder);
	if (status != 0)
		return status;

	/* Succeeded: the encoder of this kind is open. */
	video->hardware = hardware;
	return 0;
}

/* The configuration both encoders share: H.264 for a file, BT.709 in limited range, key pictures only when asked. */
static void
video_configure(
	const struct record_video *video,
	const struct record_start *start,
	struct media_encoder_config *config)
{
	/* Starts from a configuration with nothing chosen. */
	memset(config, 0, sizeof(*config));
	config->codec = MEDIA_CODEC_H264;
	config->width = video->size.width;
	config->height = video->size.height;
	config->rate_num = start->rate;
	config->rate_den = 1U;
	config->key_interval = UINT32_MAX;
	config->purpose = MEDIA_ENCODER_RECORDING;
	config->output = MEDIA_ENCODER_LENGTH_PREFIXED;
	config->colour_description = 1;
	config->full_range = 0;
	config->primaries = 1U;
	config->transfer = 1U;
	config->matrix = 1U;
}

/* An errno value for an answer of the encoder. */
static int
video_answer(
	int status)
{
	/* No memory stays no memory; every other refusal is a missing encoder. */
	if (status == ENOMEM)
		return ENOMEM;

	/* A recording cannot start without an encoder. */
	return ENODEV;
}

/* Takes the hardware encoder's images, all of which become the compositor's. */
static int
video_hardware_slots(
	struct record_video *video)
{
	struct media_encoder_slot slots[RECORD_SLOTS_MAX];
	struct record_video_slot *slot;
	unsigned count;
	unsigned index;
	unsigned taken;
	int status;
	int error;

	/* The images the encoder made when it opened. */
	status = media_encoder_slots(video->encoder, slots, RECORD_SLOTS_MAX, &count);
	if (status != 0) {
		error = video_answer(status);
		return error;
	}

	/* The encoder must give slots the messages can name. */
	if (count == 0U || count > RECORD_SLOTS_MAX)
		return ENODEV;

	/* What SLOT says of each, with the encoder's own descriptor. */
	for (index = 0U; index < count; index++) {
		slot = &video->slots[index];
		slot->message.index = slots[index].index;
		slot->message.kind = RECORD_SLOT_GPU;
		slot->message.memory_type = slots[index].memory_type;
		slot->message.bytes = slots[index].memory_bytes;
		slot->message.offset[0] = slots[index].plane_offset[0];
		slot->message.offset[1] = slots[index].plane_offset[1];
		slot->message.pitch[0] = slots[index].plane_pitch[0];
		slot->message.pitch[1] = slots[index].plane_pitch[1];
		slot->descriptor = slots[index].fd;
	}

	/* The slots are known from now on. */
	video->count = count;

	/* Every image is acquired for the compositor, which writes them first. */
	for (index = 0U; index < count; index++) {
		status = media_encoder_acquire(video->encoder, &taken);
		if (status != 0) {
			error = video_answer(status);
			return error;
		}
	}

	/* Succeeded: all the images wait for the compositor. */
	return 0;
}

/* Makes the shared memory slots the software encoder reads. */
static int
video_shared_slots(
	struct record_video *video)
{
	struct record_video_slot *slot;
	size_t luma;
	size_t bytes;
	unsigned index;
	int error;

	/* NV12 of the coded size: the Y rows, then the rows of CbCr. */
	luma = (size_t)video->size.coded_width * video->size.coded_height;
	bytes = luma + luma / 2U;

	/* Each slot is its own object; one failure leaves the ones made to record_video_close. */
	for (index = 0U; index < VIDEO_SHARED_SLOTS; index++) {
		slot = &video->slots[index];
		error = video_shared_slot(slot, index, bytes);
		if (error != 0)
			return error;

		/* What SLOT says of the slot the recorder made. */
		slot->message.index = index;
		slot->message.kind = RECORD_SLOT_SHARED;
		slot->message.bytes = bytes;
		slot->message.offset[0] = 0U;
		slot->message.offset[1] = luma;
		slot->message.pitch[0] = video->size.coded_width;
		slot->message.pitch[1] = video->size.coded_width;
		video->count = index + 1U;
	}

	/* Succeeded: the slots are made. */
	return 0;
}

/* Makes one shared object of bytes zeros, its memory taken now, and maps it for reading. */
static int
video_shared_slot(
	struct record_video_slot *slot,
	unsigned index,
	size_t bytes)
{
	void *map;
	int descriptor;
	int status;
	int error;

	/* The object, without a name. */
	error = video_shared_object(index, &descriptor);
	if (error != 0)
		return error;

	/* Its size, written whole so that the memory is held from now on. */
	status = ftruncate(descriptor, (off_t)bytes);
	if (status != 0) {
		error = errno;
		(void)close(descriptor);
		return error;
	}

	/* Takes the memory by writing it. */
	error = video_zero(descriptor, bytes);
	if (error != 0) {
		(void)close(descriptor);
		return error;
	}

	/* The encoder reads the pictures from the map. */
	map = mmap(NULL, bytes, PROT_READ, MAP_SHARED, descriptor, 0);
	if (map == MAP_FAILED) {
		error = errno;
		(void)close(descriptor);
		return error;
	}

	/* Succeeded: the slot holds the object and its map. */
	slot->descriptor = descriptor;
	slot->map = map;
	return 0;
}

/* Makes a shared object and takes its name away. */
static int
video_shared_object(
	unsigned index,
	int *out_descriptor)
{
	char name[64];
	int descriptor;
	int attempt;

	/* A name of this process; a taken one is left and the next tried. */
	descriptor = -1;
	for (attempt = 0; attempt < VIDEO_NAME_TRIES; attempt++) {
		(void)snprintf(name, sizeof(name), "/keiland-recorder-%ld-%u-%d", (long)getpid(), index, attempt);
		descriptor = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
		if (descriptor >= 0 || errno != EEXIST)
			break;
	}

	/* No name could be taken. */
	if (descriptor < 0)
		return errno;

	/* The name goes at once, and the descriptor is not handed on by an exec. */
	(void)shm_unlink(name);
	(void)fcntl(descriptor, F_SETFD, FD_CLOEXEC);

	/* Succeeded: only descriptors reach the object. */
	*out_descriptor = descriptor;
	return 0;
}

/* Writes bytes zeros into an object. */
static int
video_zero(
	int descriptor,
	size_t bytes)
{
	static const uint8_t zeros[VIDEO_ZEROS];
	size_t done;
	size_t piece;
	ssize_t written;

	/* Piece by piece, without memory of the size of the object. */
	done = 0U;
	while (done < bytes) {
		piece = bytes - done;
		if (piece > sizeof(zeros))
			piece = sizeof(zeros);

		/* Writes the next piece; an interrupted write is tried again. */
		written = write(descriptor, zeros, piece);
		if (written < 0 && errno == EINTR)
			continue;

		/* A full memory or disk ends the making of the slot. */
		if (written < 0)
			return errno;

		/* A write that takes nothing would never end. */
		if (written == 0)
			return ENOSPC;

		/* The bytes written so far. */
		done += (size_t)written;
	}

	/* Succeeded: the memory is taken. */
	return 0;
}
