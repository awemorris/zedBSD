/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The encoder of a remote display's picture (remote-encoder.h).
 *
 * The hardware and the software encoder are opened by separate calls: a
 * hardware open may fail in ways that would end libmedia's own search before
 * the software encoder is asked.  libmedia never changes an open encoder's
 * back end, so a hardware encoder that fails is closed here and the software
 * one opened in its place.
 */

#include "remote-encoder.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>

/* The quantizer of the pictures, and of one asked in high quality, whose key frame is 3 finer: 8. */
#define REMOTE_QP		26U
#define REMOTE_FINE_QP		11U

/* The times a hardware encoder is given a picture before it is taken to have failed. */
#define REMOTE_HARDWARE_TRIES	2U

static int remote_create(struct kwl_remote_encoder *remote, unsigned kind);
static int remote_try(struct kwl_remote_encoder *remote, int64_t time_us, unsigned flags, struct media_encoded *packet);
static void remote_load_luma(struct kwl_remote_encoder *remote, const uint8_t *pixels, size_t red_at, size_t blue_at);
static void remote_load_chroma(struct kwl_remote_encoder *remote, const uint8_t *pixels, size_t red_at, size_t blue_at);
static int remote_clamp(int value);

/*
 * Opens the hardware encoder, or the software one, and makes the picture.
 */
int
kwl_remote_encoder_open(
	struct kwl_remote_encoder *remote,
	const char *name,
	uint32_t width,
	uint32_t height)
{
	int status;

	/* Nothing is open until the steps below succeed. */
	remote->encoder = NULL;
	remote->name = name;
	remote->width = width;
	remote->height = height;
	remote->hardware = 0;
	remote->sent = 0;
	remote->last_us = 0;

	/* The NV12 picture: a luma sample a pixel and half that for the chroma. */
	remote->picture_bytes = (size_t)width * (size_t)height * 3U / 2U;
	remote->picture = (uint8_t *)malloc(remote->picture_bytes);
	if (remote->picture == NULL) {
		remote->picture_bytes = 0U;
		return ENOMEM;
	}

	/*
	 * The hardware encoder first, unless it was given up.  A size it does
	 * not take or a busy device is not remembered, so a later open may use
	 * it; any other failure is.
	 */
	if (!remote->hardware_refused) {
		status = remote_create(remote, MEDIA_ENCODER_HARDWARE);
		if (status != 0 && status != MEDIA_PROBLEM_CONFIG && status != MEDIA_PROBLEM_BUSY)
			remote->hardware_refused = 1;
	}

	/* Else the software one. */
	if (remote->encoder == NULL) {
		status = remote_create(remote, MEDIA_ENCODER_SOFTWARE);
		if (status != 0) {
			kwl_remote_encoder_close(remote);
			if (status == ENOMEM)
				return ENOMEM;
			return EIO;
		}
	}

	/* Succeeded: an encoder is open and the picture is there. */
	return 0;
}

/*
 * Converts pixels into the NV12 picture.
 */
void
kwl_remote_encoder_load(
	struct kwl_remote_encoder *remote,
	const uint8_t *pixels,
	int is_rgba)
{
	size_t red_at;
	size_t blue_at;

	/* Where red and blue are in a pixel. */
	red_at = 2U;
	blue_at = 0U;
	if (is_rgba) {
		red_at = 0U;
		blue_at = 2U;
	}

	/* The luma plane, then the chroma rows after it. */
	remote_load_luma(remote, pixels, red_at, blue_at);
	remote_load_chroma(remote, pixels, red_at, blue_at);
}

/*
 * Hashes the whole picture.
 *
 * This is FNV-1a over 8 byte words.  Its product carries a change only
 * upward, so changes in the top bits of several words (a line of one pixel)
 * could cancel each other; the shift brings them down after each word.
 */
uint64_t
kwl_remote_encoder_hash(
	const struct kwl_remote_encoder *remote)
{
	uint64_t hash;
	uint64_t word;
	size_t offset;
	size_t rest;

	/* The words, the last of which may be part of one and is filled with zeros. */
	hash = 14695981039346656037ULL;
	for (offset = 0U; offset < remote->picture_bytes; offset += sizeof(word)) {
		rest = remote->picture_bytes - offset;
		word = 0U;
		if (rest >= sizeof(word))
			memcpy(&word, remote->picture + offset, sizeof(word));
		else
			memcpy(&word, remote->picture + offset, rest);

		/* Every step gives different hashes for different words. */
		hash ^= word;
		hash *= 1099511628211ULL;
		hash ^= hash >> 32;
	}

	/* The picture's hash. */
	return hash;
}

/*
 * Encodes the picture, changing to the software encoder when the hardware
 * one fails.
 */
int
kwl_remote_encoder_encode(
	struct kwl_remote_encoder *remote,
	int64_t time_us,
	unsigned flags,
	struct media_encoded *packet)
{
	unsigned attempt;
	unsigned attempt_flags;
	int status;

	/* The software encoder that failed in an earlier call is opened again. */
	if (remote->encoder == NULL) {
		status = remote_create(remote, MEDIA_ENCODER_SOFTWARE);
		if (status != 0) {
			if (status == ENOMEM)
				return ENOMEM;
			return EIO;
		}
	}

	/*
	 * The hardware encoder.  A picture the device failed is sent again as a
	 * key frame at the normal quantizer, so that a picture too large for it
	 * does not fail the same way; any other failure ends the tries.
	 */
	if (remote->hardware) {
		attempt_flags = flags;
		for (attempt = 0U; attempt < REMOTE_HARDWARE_TRIES; attempt++) {
			status = remote_try(remote, time_us, attempt_flags, packet);
			if (status == 0)
				return 0;
			if (status != EAGAIN)
				break;
			attempt_flags = MEDIA_ENCODE_FORCE_KEY;
		}

		/* The hardware is given up for good, and the software encoder takes the same picture. */
		media_encoder_close(remote->encoder);
		remote->encoder = NULL;
		remote->hardware_refused = 1;
		remote->hardware = 0;
		status = remote_create(remote, MEDIA_ENCODER_SOFTWARE);
		if (status != 0) {
			if (status == ENOMEM)
				return ENOMEM;
			return EIO;
		}
		flags |= MEDIA_ENCODE_FORCE_KEY;
	}

	/* The software encoder; one that fails is closed, and the next call opens it again. */
	status = remote_try(remote, time_us, flags, packet);
	if (status != 0) {
		media_encoder_close(remote->encoder);
		remote->encoder = NULL;
		return EIO;
	}

	/* Succeeded: *packet is the encoder's until the next call. */
	return 0;
}

/*
 * Closes the encoder and frees the picture, keeping whether the hardware was
 * given up.
 */
void
kwl_remote_encoder_close(
	struct kwl_remote_encoder *remote)
{
	/* The encoder, which may be none. */
	media_encoder_close(remote->encoder);
	remote->encoder = NULL;

	/* The picture, and what belonged to the encoder. */
	free(remote->picture);
	remote->picture = NULL;
	remote->picture_bytes = 0U;
	remote->hardware = 0;
	remote->sent = 0;
	remote->last_us = 0;
}

/* Opens an encoder of one kind and logs which back end it is; returns media_encoder_create's answer. */
static int
remote_create(
	struct kwl_remote_encoder *remote,
	unsigned kind)
{
	struct media_encoder_config config;
	const char *backend;
	int status;

	/* A low latency H.264 stream of NV12 pictures at a constant quantizer. */
	memset(&config, 0, sizeof(config));
	config.codec = MEDIA_CODEC_H264;
	config.profile = MEDIA_ENCODER_PROFILE_H264_CONSTRAINED_BASELINE;
	config.width = remote->width;
	config.height = remote->height;
	config.rate_num = 60U;
	config.rate_den = 1U;
	config.input = MEDIA_ENCODER_INPUT_NV12;
	config.allow = kind;
	config.purpose = MEDIA_ENCODER_LOW_LATENCY;
	config.output = MEDIA_ENCODER_ANNEX_B;
	config.rate_control = MEDIA_ENCODER_RATE_CQP;
	config.qp = REMOTE_QP;

	/* The stream says it is sRGB sent as BT.709 in full range (the H.273 code points). */
	config.colour_description = 1;
	config.full_range = 1;
	config.primaries = 1U;
	config.transfer = 13U;
	config.matrix = 1U;
	status = media_encoder_create(&config, &remote->encoder);
	if (status != 0)
		return status;

	/* A new encoder has taken no picture yet. */
	remote->hardware = 0;
	if (kind == MEDIA_ENCODER_HARDWARE)
		remote->hardware = 1;
	remote->sent = 0;
	remote->last_us = 0;

	/* Which encoder was opened, to the session's output and to the system log, which the next session does not truncate. */
	backend = media_encoder_backend(remote->encoder);
	printf("KWL %s encoder backend=%s hardware=%d size=%ux%u\n", remote->name, backend, remote->hardware, remote->width, remote->height);
	fflush(stdout);
	openlog("wayland", LOG_PID, LOG_USER);
	syslog(LOG_NOTICE, "%s encoder backend=%s hardware=%d size=%ux%u", remote->name, backend, remote->hardware, remote->width, remote->height);

	/* Succeeded: the encoder is open. */
	return 0;
}

/*
 * Sends the picture once and takes its packet.  Returns 0; EAGAIN when the
 * device failed the picture; EIO for any other failure or an empty packet.
 */
static int
remote_try(
	struct kwl_remote_encoder *remote,
	int64_t time_us,
	unsigned flags,
	struct media_encoded *packet)
{
	struct media_encoder_picture picture;
	int fine;
	int status;

	/* The encoder takes only a time after the last one's. */
	if (remote->sent && time_us <= remote->last_us)
		time_us = remote->last_us + 1;

	/*
	 * A hardware encoder reads no quality flag, so a high quality picture is
	 * sent at a finer quantizer.  A failed change only leaves the picture at
	 * the normal one.
	 */
	fine = 0;
	if (remote->hardware && (flags & MEDIA_ENCODE_HIGH_QUALITY) != 0U) {
		(void)media_encoder_set_quantizer(remote->encoder, REMOTE_FINE_QP);
		fine = 1;
	}

	/* The luma plane and the interleaved chroma rows after it. */
	memset(&picture, 0, sizeof(picture));
	picture.plane[0] = remote->picture;
	picture.plane[1] = remote->picture + (size_t)remote->width * (size_t)remote->height;
	picture.stride[0] = remote->width;
	picture.stride[1] = remote->width;
	status = media_encoder_send(remote->encoder, &picture, time_us, flags);

	/* The quantizer is read as the picture is sent, so the next pictures' one comes back at once. */
	if (fine)
		(void)media_encoder_set_quantizer(remote->encoder, REMOTE_QP);

	/* EAGAIN here means the picture before is not done, which is no failed picture to send again. */
	if (status != 0)
		return EIO;
	remote->sent = 1;
	remote->last_us = time_us;

	/* The packet, waited for; EAGAIN says the device failed the picture. */
	memset(packet, 0, sizeof(*packet));
	status = media_encoder_receive(remote->encoder, 0U, packet);
	if (status == EAGAIN)
		return EAGAIN;
	if (status != 0)
		return EIO;
	if (packet->data == NULL || packet->size == 0U)
		return EIO;

	/* Succeeded: the packet is there. */
	return 0;
}

/* Writes the luma plane, a sample a pixel. */
static void
remote_load_luma(
	struct kwl_remote_encoder *remote,
	const uint8_t *pixels,
	size_t red_at,
	size_t blue_at)
{
	const uint8_t *row;
	uint8_t *out;
	size_t stride;
	uint32_t x;
	uint32_t y;
	int red;
	int green;
	int blue;
	int luma;

	/* BT.709's luma in full range, row by row, in 1/65536. */
	stride = (size_t)remote->width * 4U;
	for (y = 0U; y < remote->height; y++) {
		row = pixels + (size_t)y * stride;
		out = remote->picture + (size_t)y * (size_t)remote->width;
		for (x = 0U; x < remote->width; x++) {
			red = row[x * 4U + red_at];
			green = row[x * 4U + 1U];
			blue = row[x * 4U + blue_at];
			luma = (13933 * red + 46871 * green + 4732 * blue + 32768) >> 16;
			luma = remote_clamp(luma);
			out[x] = (uint8_t)luma;
		}
	}
}

/* Writes the chroma rows, one Cb and Cr pair for the mean of each 2 by 2 pixels. */
static void
remote_load_chroma(
	struct kwl_remote_encoder *remote,
	const uint8_t *pixels,
	size_t red_at,
	size_t blue_at)
{
	const uint8_t *row0;
	const uint8_t *row1;
	uint8_t *out;
	size_t stride;
	size_t left;
	size_t right;
	uint32_t x;
	uint32_t y;
	int red;
	int green;
	int blue;
	int cb;
	int cr;

	/* The chroma rows follow the luma plane, each as long as a luma row; a last odd row or column has none. */
	stride = (size_t)remote->width * 4U;
	for (y = 0U; y + 1U < remote->height; y += 2U) {
		row0 = pixels + (size_t)y * stride;
		row1 = pixels + (size_t)(y + 1U) * stride;
		out = remote->picture + (size_t)remote->width * (size_t)remote->height + (size_t)(y / 2U) * (size_t)remote->width;
		for (x = 0U; x + 1U < remote->width; x += 2U) {
			left = (size_t)x * 4U;
			right = left + 4U;
			red = (row0[left + red_at] + row0[right + red_at] + row1[left + red_at] + row1[right + red_at] + 2) >> 2;
			green = (row0[left + 1U] + row0[right + 1U] + row1[left + 1U] + row1[right + 1U] + 2) >> 2;
			blue = (row0[left + blue_at] + row0[right + blue_at] + row1[left + blue_at] + row1[right + blue_at] + 2) >> 2;
			cb = (-7509 * red - 25259 * green + 32768 * blue + (128 << 16) + 32768) >> 16;
			cr = (32768 * red - 29763 * green - 3005 * blue + (128 << 16) + 32768) >> 16;
			cb = remote_clamp(cb);
			cr = remote_clamp(cr);
			out[x] = (uint8_t)cb;
			out[x + 1U] = (uint8_t)cr;
		}
	}
}

/* Keeps a sample in the range of a byte. */
static int
remote_clamp(
	int value)
{
	if (value < 0)
		return 0;
	if (value > 255)
		return 255;

	/* The value was already in range. */
	return value;
}
