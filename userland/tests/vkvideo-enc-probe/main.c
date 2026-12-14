/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * vkvideo-enc-probe: encodes one frame, or a few, of synthetic NV12
 * pictures through libmedia's H.264 encoder and writes the Annex-B stream
 * to a file.
 *
 * It exists to run the Vulkan Video encode of the GPU (the i915 VDEnc path)
 * alone: with --hw-only the encoder is opened with the hardware back ends
 * only, so a configuration the GPU does not take is an error instead of a
 * silent fall back to libmedia's software h264 encoder (BUG-740).  The back
 * end that opened, each packet's size and the stream's size are printed.
 *
 *   vkvideo-enc-probe [--frames N] [--size WxH] [--qp Q] [--out FILE]
 *                     [--profile baseline|main|high] [--key-interval N]
 *                     [--hw-only] [--list]
 *
 * The first frame is a key frame; --key-interval N makes every N-th one a
 * key frame (1: all frames are I frames; 0, the default: only the first).
 * Exit status: 0 success, 1 usage, 2 the encoder did not open (with
 * --hw-only: no hardware back end takes the configuration), 3 an encode
 * failed, 4 the file could not be written, 5 the back end that opened is
 * software although --hw-only was given.
 */

#include "userland/desktop/libmedia/media.h"
#include "userland/desktop/libmedia/media-encoder.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most pictures one run encodes: the pictures are made in memory, one at a time. */
#define PROBE_MAX_FRAMES	100000U

/* The largest side of a picture the probe makes. */
#define PROBE_MAX_SIDE		8192U

/* The back end rows media_encoder_query lists at most. */
#define PROBE_MAX_INFOS		16U

/* One run's options. */
struct probe_options {
	unsigned frames;
	uint32_t width;
	uint32_t height;
	unsigned qp;
	unsigned profile;
	uint32_t key_interval;
	const char *out;
	int hw_only;
	int list;
};

static void probe_log(void *context, const char *line);
static int probe_parse(int argc, char **argv, struct probe_options *options);
static int probe_size(const char *text, uint32_t *width, uint32_t *height);
static int probe_number(const char *text, unsigned long maximum, unsigned long *value);
static void probe_list(void);
static void probe_picture(uint8_t *luma, uint8_t *chroma, uint32_t width, uint32_t height, unsigned frame);
static int probe_take(struct media_encoder *encoder, FILE *file, unsigned flags, unsigned *packets, uint64_t *bytes, int *drained);

/*
 * Encodes the frames and writes the stream.
 */
int
main(
	int argc,
	char **argv)
{
	struct probe_options options;
	struct media_encoder_config config;
	struct media_encoder_picture picture;
	struct media_encoder *encoder;
	const char *backend;
	uint8_t *luma;
	uint8_t *chroma;
	FILE *file;
	uint64_t bytes;
	unsigned packets;
	unsigned frame;
	unsigned sent;
	int drained;
	int error;

	/* Reads the options. */
	if (probe_parse(argc, argv, &options) != 0) {
		fprintf(stderr, "usage: %s [--frames N] [--size WxH] [--qp Q] [--out FILE] [--profile baseline|main|high] [--key-interval N] [--hw-only] [--list]\n", argv[0]);
		return 1;
	}
	media_set_log(probe_log, NULL);

	/* Lists the encoders first when asked. */
	if (options.list != 0)
		probe_list();

	/* Opens the encoder: CQP, NV12 pictures from memory, Annex-B packets, hardware only when asked. */
	memset(&config, 0, sizeof(config));
	config.codec = MEDIA_CODEC_H264;
	config.profile = options.profile;
	config.width = options.width;
	config.height = options.height;
	config.rate_num = 30U;
	config.rate_den = 1U;
	config.rate_control = MEDIA_ENCODER_RATE_CQP;
	config.qp = options.qp;
	config.key_interval = (options.key_interval == 0U) ? UINT32_MAX : options.key_interval;
	config.purpose = MEDIA_ENCODER_LOW_LATENCY;
	config.input = MEDIA_ENCODER_INPUT_NV12;
	config.output = MEDIA_ENCODER_ANNEX_B;
	config.allow = (options.hw_only != 0) ? MEDIA_ENCODER_HARDWARE : (MEDIA_ENCODER_HARDWARE | MEDIA_ENCODER_SOFTWARE);

	encoder = NULL;
	error = media_encoder_create(&config, &encoder);
	if (error != 0) {
		fprintf(stderr, "vkvideo-enc-probe: media_encoder_create failed: %d%s\n", error,
			(options.hw_only != 0) ? " (--hw-only: no hardware back end takes the configuration)" : "");
		return 2;
	}
	backend = media_encoder_backend(encoder);
	printf("vkvideo-enc-probe: back end %s, %ux%u, qp %u, %u frame(s)\n", backend,
	       (unsigned)options.width, (unsigned)options.height, options.qp, options.frames);
	if (options.hw_only != 0 && strncmp(backend, "h264sw", 6) == 0) {
		fprintf(stderr, "vkvideo-enc-probe: the back end is software (%s) although --hw-only was given\n", backend);
		media_encoder_close(encoder);
		return 5;
	}

	/* Opens the output file and makes the picture memory. */
	file = fopen(options.out, "wb");
	luma = malloc((size_t)options.width * options.height);
	chroma = malloc((size_t)options.width * (options.height / 2U));
	if (file == NULL || luma == NULL || chroma == NULL) {
		fprintf(stderr, "vkvideo-enc-probe: cannot open %s or allocate the picture\n", options.out);
		if (file != NULL)
			fclose(file);
		free(luma);
		free(chroma);
		media_encoder_close(encoder);
		return 4;
	}

	/* Sends each picture and takes the packets as they come. */
	bytes = 0U;
	packets = 0U;
	drained = 0;
	sent = 0U;
	for (frame = 0U; frame < options.frames; frame++) {
		probe_picture(luma, chroma, options.width, options.height, frame);
		memset(&picture, 0, sizeof(picture));
		picture.plane[0] = luma;
		picture.stride[0] = options.width;
		picture.plane[1] = chroma;
		picture.stride[1] = options.width;

		/* A full encoder gives nothing until a packet is taken. */
		for (;;) {
			error = media_encoder_send(encoder, &picture, (int64_t)frame * 33333, 0U);
			if (error != EAGAIN)
				break;
			if (probe_take(encoder, file, 0U, &packets, &bytes, &drained) != 0) {
				error = EIO;
				break;
			}
		}
		if (error != 0) {
			fprintf(stderr, "vkvideo-enc-probe: media_encoder_send failed for frame %u: %d\n", frame, error);
			fclose(file);
			free(luma);
			free(chroma);
			media_encoder_close(encoder);
			return 3;
		}
		sent++;

		/* Takes what is ready without waiting. */
		(void)probe_take(encoder, file, MEDIA_RECEIVE_NOWAIT, &packets, &bytes, &drained);
	}

	/* Drains: the rest of the packets. */
	error = media_encoder_send(encoder, NULL, 0, 0U);
	while (error == 0 && drained == 0) {
		if (probe_take(encoder, file, 0U, &packets, &bytes, &drained) != 0) {
			error = EIO;
			break;
		}
	}
	fclose(file);
	free(luma);
	free(chroma);
	media_encoder_close(encoder);
	if (error != 0) {
		fprintf(stderr, "vkvideo-enc-probe: drain failed: %d\n", error);
		return 3;
	}

	/* A run that made fewer packets than pictures lost one. */
	printf("vkvideo-enc-probe: sent %u, packets %u, %llu bytes written to %s\n", sent, packets,
	       (unsigned long long)bytes, options.out);
	if (packets != sent || bytes == 0U) {
		fprintf(stderr, "vkvideo-enc-probe: FAIL (%u packets for %u pictures)\n", packets, sent);
		return 3;
	}
	printf("vkvideo-enc-probe: PASS\n");
	return 0;
}

/*
 * Reads the command line into options; returns 0, or -1 for a bad one.
 */
static int
probe_parse(
	int argc,
	char **argv,
	struct probe_options *options)
{
	unsigned long value;
	int index;

	options->frames = 1U;
	options->width = 320U;
	options->height = 240U;
	options->qp = 26U;
	options->profile = MEDIA_ENCODER_PROFILE_H264_MAIN;
	options->key_interval = 0U;
	options->out = "vkvideo-enc-probe.h264";
	options->hw_only = 0;
	options->list = 0;

	for (index = 1; index < argc; index++) {
		if (strcmp(argv[index], "--hw-only") == 0) {
			options->hw_only = 1;
		} else if (strcmp(argv[index], "--list") == 0) {
			options->list = 1;
		} else if (strcmp(argv[index], "--frames") == 0 && index + 1 < argc) {
			if (probe_number(argv[++index], PROBE_MAX_FRAMES, &value) != 0 || value == 0UL)
				return -1;
			options->frames = (unsigned)value;
		} else if (strcmp(argv[index], "--size") == 0 && index + 1 < argc) {
			if (probe_size(argv[++index], &options->width, &options->height) != 0)
				return -1;
		} else if (strcmp(argv[index], "--qp") == 0 && index + 1 < argc) {
			if (probe_number(argv[++index], 51UL, &value) != 0)
				return -1;
			options->qp = (unsigned)value;
		} else if (strcmp(argv[index], "--key-interval") == 0 && index + 1 < argc) {
			if (probe_number(argv[++index], PROBE_MAX_FRAMES, &value) != 0)
				return -1;
			options->key_interval = (uint32_t)value;
		} else if (strcmp(argv[index], "--out") == 0 && index + 1 < argc) {
			options->out = argv[++index];
		} else if (strcmp(argv[index], "--profile") == 0 && index + 1 < argc) {
			index++;
			if (strcmp(argv[index], "baseline") == 0)
				options->profile = MEDIA_ENCODER_PROFILE_H264_CONSTRAINED_BASELINE;
			else if (strcmp(argv[index], "main") == 0)
				options->profile = MEDIA_ENCODER_PROFILE_H264_MAIN;
			else if (strcmp(argv[index], "high") == 0)
				options->profile = MEDIA_ENCODER_PROFILE_H264_HIGH;
			else
				return -1;
		} else {
			return -1;
		}
	}
	return 0;
}

/*
 * Reads "WxH" (even, 16 or more, at most PROBE_MAX_SIDE).
 */
static int
probe_size(
	const char *text,
	uint32_t *width,
	uint32_t *height)
{
	char *end;
	unsigned long w;
	unsigned long h;

	w = strtoul(text, &end, 10);
	if (end == text || *end != 'x')
		return -1;
	text = end + 1;
	h = strtoul(text, &end, 10);
	if (end == text || *end != '\0')
		return -1;
	if (w < 16UL || h < 16UL || w > PROBE_MAX_SIDE || h > PROBE_MAX_SIDE || (w & 1UL) != 0UL || (h & 1UL) != 0UL)
		return -1;
	*width = (uint32_t)w;
	*height = (uint32_t)h;
	return 0;
}

/*
 * Reads a decimal number up to maximum.
 */
static int
probe_number(
	const char *text,
	unsigned long maximum,
	unsigned long *value)
{
	char *end;

	*value = strtoul(text, &end, 10);
	if (end == text || *end != '\0' || *value > maximum)
		return -1;
	return 0;
}

/*
 * Prints the H.264 encoders libmedia offers, one line each.
 */
static void
probe_list(void)
{
	struct media_encoder_info infos[PROBE_MAX_INFOS];
	unsigned count;
	unsigned index;
	int error;

	count = 0U;
	error = media_encoder_query(MEDIA_CODEC_H264, infos, PROBE_MAX_INFOS, &count);
	if (error != 0) {
		fprintf(stderr, "vkvideo-enc-probe: media_encoder_query failed: %d\n", error);
		return;
	}
	for (index = 0U; index < count && index < PROBE_MAX_INFOS; index++)
		printf("encoder %u: %s (%s), %ux%u..%ux%u, inputs 0x%x, rate controls 0x%x\n", index, infos[index].backend,
		       (infos[index].kind == MEDIA_ENCODER_HARDWARE) ? "hardware" : "software",
		       (unsigned)infos[index].min_width, (unsigned)infos[index].min_height,
		       (unsigned)infos[index].max_width, (unsigned)infos[index].max_height,
		       infos[index].inputs, infos[index].rate_controls);
}

/*
 * Makes the NV12 picture of a frame: a luma gradient with a moving
 * square, and chroma that follows the position.
 */
static void
probe_picture(
	uint8_t *luma,
	uint8_t *chroma,
	uint32_t width,
	uint32_t height,
	unsigned frame)
{
	uint32_t x;
	uint32_t y;
	uint32_t square_x;
	uint32_t square_y;
	uint8_t value;

	square_x = (frame * 8U) % (width - 16U);
	square_y = (frame * 4U) % (height - 16U);

	/* The luma plane. */
	for (y = 0U; y < height; y++) {
		for (x = 0U; x < width; x++) {
			value = (uint8_t)((x + y) / 2U);
			if (x >= square_x && x < square_x + 16U && y >= square_y && y < square_y + 16U)
				value = 235U;
			luma[(size_t)y * width + x] = value;
		}
	}

	/* The interleaved CbCr plane, half the rows. */
	for (y = 0U; y < height / 2U; y++) {
		for (x = 0U; x < width; x += 2U) {
			chroma[(size_t)y * width + x] = (uint8_t)(128U + (x * 64U) / width);
			chroma[(size_t)y * width + x + 1U] = (uint8_t)(128U + (y * 64U) / (height / 2U));
		}
	}
}

/*
 * Takes one packet (or, with MEDIA_RECEIVE_NOWAIT, none when it is not
 * ready) and writes it; returns 0, or -1 when the encoder or the file
 * failed.  *drained is set at the end of a drain.
 */
static int
probe_take(
	struct media_encoder *encoder,
	FILE *file,
	unsigned flags,
	unsigned *packets,
	uint64_t *bytes,
	int *drained)
{
	struct media_encoded packet;
	int error;

	memset(&packet, 0, sizeof(packet));
	error = media_encoder_receive(encoder, flags, &packet);
	if (error == EAGAIN)
		return 0;
	if (error == MEDIA_ENCODER_DRAINED) {
		*drained = 1;
		return 0;
	}
	if (error != 0) {
		fprintf(stderr, "vkvideo-enc-probe: media_encoder_receive failed: %d\n", error);
		return -1;
	}
	if (fwrite(packet.data, 1U, packet.size, file) != packet.size) {
		fprintf(stderr, "vkvideo-enc-probe: write failed\n");
		return -1;
	}
	printf("packet %u: %zu bytes%s\n", *packets, packet.size, ((packet.flags & MEDIA_ENCODED_KEY) != 0U) ? " (key)" : "");
	(*packets)++;
	*bytes += packet.size;
	return 0;
}

/*
 * Prints a library log line to stderr.
 */
static void
probe_log(
	void *context,
	const char *line)
{
	(void)context;
	fprintf(stderr, "vkvideo-enc-probe: log %s\n", line);
}
