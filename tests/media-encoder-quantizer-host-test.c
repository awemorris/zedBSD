/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks media_encoder_set_quantizer on libmedia's software H.264 encoder:
 * P pictures shrink after a coarser quantizer, the refusals keep the value
 * in use, a picture already sent keeps its own, and an encoder that is given
 * the quantizer it already has writes the same bytes as one never asked.
 * The refusals for another rate control, a lost encoder and a back end
 * without the call are checked too.
 *
 *   media-encoder-quantizer-host-test OUTPUT.h264
 *
 * Writes the stream of the first check to OUTPUT.h264; the script beside this
 * file reads its slice quantizers with ffmpeg.
 */

#include "userland/desktop/libmedia/media-encoder.h"
#include "userland/desktop/libmedia/media-private.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The picture's size and the number of pictures of one stream. */
#define WIDTH		160U
#define HEIGHT		96U
#define PICTURES	12U

/* The pictures sent before the quantizer changes. */
#define BEFORE		5U

/* The bytes one stream is kept in. */
#define STREAM_BYTES	(1024U * 1024U)

/* What one stream is made of. */
struct stream {
	uint8_t data[STREAM_BYTES];
	size_t size;
	size_t packet[PICTURES];
};

static struct stream stream_first;
static struct stream stream_plain;
static struct stream stream_same;
static unsigned failures;
static unsigned fake_calls;

static int none_query(unsigned codec, struct media_encoder_info *infos, unsigned capacity, unsigned *count);
static int fake_open(const struct media_encoder_config *config, void **state);
static int fake_set_quantizer(void *state, unsigned qp);
static void fake_close(void *state);

/* No hardware. */
const struct media_encoder_ops media_vkvideo_encoder_ops = {
	.name = "none",
	.query = none_query
};

/* A back end whose device is lost at the first change. */
static const struct media_encoder_ops fake_lost_ops = {
	.name = "lost",
	.kind = MEDIA_ENCODER_SOFTWARE,
	.open = fake_open,
	.set_quantizer = fake_set_quantizer,
	.close = fake_close
};

/* A back end that cannot change its quantizer. */
static const struct media_encoder_ops fake_fixed_ops = {
	.name = "fixed",
	.kind = MEDIA_ENCODER_SOFTWARE,
	.open = fake_open,
	.close = fake_close
};

/* Lists no hardware encoder. */
static int
none_query(
	unsigned codec,
	struct media_encoder_info *infos,
	unsigned capacity,
	unsigned *count)
{
	(void)codec;
	(void)infos;
	(void)capacity;
	*count = 0U;
	return 0;
}

/* Opens a fake encoder, which has no state. */
static int
fake_open(
	const struct media_encoder_config *config,
	void **state)
{
	(void)config;
	*state = NULL;
	return 0;
}

/* Loses the device. */
static int
fake_set_quantizer(
	void *state,
	unsigned qp)
{
	(void)state;
	(void)qp;
	fake_calls++;
	return MEDIA_PROBLEM_LOST;
}

/* Has nothing to close. */
static void
fake_close(
	void *state)
{
	(void)state;
}

/* Counts a check that did not hold. */
static void
check(
	const char *what,
	int held)
{
	if (held)
		return;
	printf("FAIL: %s\n", what);
	failures++;
}

/* Fills the configuration of the tests' streams. */
static void
config_fill(
	struct media_encoder_config *config,
	unsigned rate_control)
{
	memset(config, 0, sizeof(*config));
	config->codec = MEDIA_CODEC_H264;
	config->width = WIDTH;
	config->height = HEIGHT;
	config->rate_num = 30U;
	config->rate_den = 1U;
	config->rate_control = rate_control;
	config->qp = 20U;
	config->bitrate = 1000000U;
	config->key_interval = UINT32_MAX;
	config->input = MEDIA_ENCODER_INPUT_NV12;
	config->output = MEDIA_ENCODER_ANNEX_B;
	config->allow = MEDIA_ENCODER_SOFTWARE;
}

/* Makes picture number n: a pattern that moves everywhere. */
static void
picture_fill(
	uint8_t *luma,
	uint8_t *chroma,
	unsigned n)
{
	unsigned x;
	unsigned y;

	for (y = 0U; y < HEIGHT; y++) {
		for (x = 0U; x < WIDTH; x++)
			luma[y * WIDTH + x] = (uint8_t)(16U + ((x * 7U + n * 11U) ^ (y * 5U + n * 3U)) % 220U);
	}
	for (y = 0U; y < HEIGHT / 2U; y++) {
		for (x = 0U; x < WIDTH; x++)
			chroma[y * WIDTH + x] = (uint8_t)(96U + (x + y * 3U + n) % 64U);
	}
}

/* Sends picture number n to the encoder. */
static int
picture_send(
	struct media_encoder *encoder,
	unsigned n)
{
	static uint8_t luma[WIDTH * HEIGHT];
	static uint8_t chroma[WIDTH * HEIGHT / 2U];
	struct media_encoder_picture picture;

	picture_fill(luma, chroma, n);
	memset(&picture, 0, sizeof(picture));
	picture.plane[0] = luma;
	picture.stride[0] = WIDTH;
	picture.plane[1] = chroma;
	picture.stride[1] = WIDTH;
	return media_encoder_send(encoder, &picture, (int64_t)n * 33333, 0U);
}

/* Takes the packet of picture number n and keeps it. */
static void
packet_keep(
	struct media_encoder *encoder,
	struct stream *stream,
	unsigned n)
{
	struct media_encoded packet;
	int status;

	status = media_encoder_receive(encoder, 0U, &packet);
	check("receive", status == 0);
	if (status != 0)
		return;
	check("stream room", packet.size <= STREAM_BYTES - stream->size);
	if (packet.size > STREAM_BYTES - stream->size)
		return;
	memcpy(stream->data + stream->size, packet.data, packet.size);
	stream->size += packet.size;
	stream->packet[n] = packet.size;
}

/*
 * Sends the pictures of one stream.  change is the quantizer asked for after
 * picture BEFORE - 1 is sent and before it is received (0: none asked).
 * With refusals, out-of-range values are asked after picture BEFORE + 2.
 */
static void
stream_make(
	struct stream *stream,
	unsigned change,
	int refusals)
{
	struct media_encoder_config config;
	struct media_encoder *encoder;
	unsigned n;
	int status;

	config_fill(&config, MEDIA_ENCODER_RATE_CQP);
	status = media_encoder_create(&config, &encoder);
	check("create CQP", status == 0);
	if (status != 0)
		return;
	stream->size = 0U;
	for (n = 0U; n < PICTURES; n++) {
		status = picture_send(encoder, n);
		check("send", status == 0);
		if (n == BEFORE - 1U && change != 0U) {
			status = media_encoder_set_quantizer(encoder, change);
			check("set a quantizer in range", status == 0);
		}
		if (n == BEFORE + 2U && refusals) {
			status = media_encoder_set_quantizer(encoder, 9U);
			check("below min_qp is EINVAL", status == EINVAL);
			status = media_encoder_set_quantizer(encoder, 0U);
			check("0 is EINVAL for this back end", status == EINVAL);
			status = media_encoder_set_quantizer(encoder, 52U);
			check("above max_qp is EINVAL", status == EINVAL);
		}
		packet_keep(encoder, stream, n);
	}
	media_encoder_close(encoder);
}

/* Checks the refusals that need no stream. */
static void
refusals_check(void)
{
	static const unsigned other[] = {
		MEDIA_ENCODER_RATE_DEFAULT,
		MEDIA_ENCODER_RATE_CBR,
		MEDIA_ENCODER_RATE_VBR
	};
	static const struct media_encoder_ops *const lost_backends[] = { &fake_lost_ops, NULL };
	static const struct media_encoder_ops *const fixed_backends[] = { &fake_fixed_ops, NULL };
	struct media_encoder_config config;
	struct media_encoder *encoder;
	unsigned index;
	int status;

	check("a missing encoder is EINVAL", media_encoder_set_quantizer(NULL, 26U) == EINVAL);

	for (index = 0U; index < sizeof(other) / sizeof(other[0]); index++) {
		config_fill(&config, other[index]);
		status = media_encoder_create(&config, &encoder);
		check("create without CQP", status == 0);
		if (status != 0)
			continue;
		status = media_encoder_set_quantizer(encoder, 30U);
		check("another rate control is EINVAL", status == EINVAL);
		media_encoder_close(encoder);
	}

	config_fill(&config, MEDIA_ENCODER_RATE_CQP);
	status = media_encoding_create(lost_backends, &config, &encoder);
	check("create the lost back end", status == 0);
	if (status == 0) {
		status = media_encoder_set_quantizer(encoder, 30U);
		check("a lost device is LOST", status == MEDIA_PROBLEM_LOST);
		status = media_encoder_set_quantizer(encoder, 30U);
		check("a lost encoder stays LOST", status == MEDIA_PROBLEM_LOST);
		check("a lost encoder asks the back end no more", fake_calls == 1U);
		media_encoder_close(encoder);
	}

	status = media_encoding_create(fixed_backends, &config, &encoder);
	check("create the fixed back end", status == 0);
	if (status == 0) {
		status = media_encoder_set_quantizer(encoder, 30U);
		check("a back end that cannot is ENOTSUP", status == ENOTSUP);
		media_encoder_close(encoder);
	}
}

int
main(
	int argc,
	char **argv)
{
	FILE *output;
	size_t before;
	size_t after;
	unsigned n;

	if (argc != 2)
		return 2;

	/* 20 then 40, with the refusals on the way: the P pictures after the change are smaller. */
	stream_make(&stream_first, 40U, 1);
	before = 0U;
	for (n = 1U; n < BEFORE; n++)
		before += stream_first.packet[n];
	before /= BEFORE - 1U;
	after = 0U;
	for (n = BEFORE; n < PICTURES; n++)
		after += stream_first.packet[n];
	after /= PICTURES - BEFORE;
	printf("mean P bytes: %zu at quantizer 20, %zu at quantizer 40\n", before, after);
	check("P pictures shrink at the coarser quantizer", after * 2U < before);

	/* Asking for the quantizer in use changes no byte. */
	stream_make(&stream_plain, 0U, 0);
	stream_make(&stream_same, 20U, 0);
	check("same size", stream_plain.size == stream_same.size);
	if (stream_plain.size == stream_same.size)
		check("same bytes", memcmp(stream_plain.data, stream_same.data, stream_plain.size) == 0);

	refusals_check();

	output = fopen(argv[1], "wb");
	check("open the output", output != NULL);
	if (output != NULL) {
		check("write the output", fwrite(stream_first.data, 1U, stream_first.size, output) == stream_first.size);
		fclose(output);
	}
	if (failures != 0U)
		return 1;
	return 0;
}
