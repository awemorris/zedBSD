/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Encodes made pictures with libmedia's software H.264 encoder and writes
 * every byte it gives (the parameter sets and the access units of each
 * stream, one after the other) to a file, which the script hashes: a change
 * to the encoder that must not change its output is told by that hash.
 *
 *	h264-encoder-host-test OUTPUT
 *
 * The streams cover text, a scrolling page, a moving pattern and noise, in
 * two sizes (one not a multiple of 16), NV12 and I420, three quantizers,
 * with forced key pictures and high quality pictures among them.  A last
 * case fills a picture too large for the encoder's buffer and expects
 * ENOBUFS.
 */

#include "userland/desktop/libmedia/media-encoder.h"
#include "userland/desktop/libmedia/media-private.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The pictures of each stream. */
#define TEST_FRAMES		12U

/* The sizes: one with a part of a macroblock left over, and one without. */
#define TEST_SIZES		2U

/* A picture whose noise at the lowest quantizer does not fit the encoder's 4 MiB. */
#define TEST_LARGE_WIDTH	3840U
#define TEST_LARGE_HEIGHT	2160U

/* What a picture holds. */
#define TEST_TEXT		0U
#define TEST_SCROLL		1U
#define TEST_PATTERN		2U
#define TEST_NOISE		3U
#define TEST_KINDS		4U

static int test_none_query(unsigned codec, struct media_encoder_info *infos, unsigned capacity, unsigned *count);
static uint8_t test_text_pixel(unsigned x, unsigned row);
static uint32_t test_random(uint32_t *state);
static void test_picture(uint8_t *luma, uint8_t *chroma, unsigned width, unsigned height, unsigned kind, unsigned frame);
static void test_stream(FILE *output, unsigned width, unsigned height, unsigned input, unsigned qp, unsigned kind);
static void test_large(void);
static struct media_encoder *test_open(unsigned width, unsigned height, unsigned input, unsigned qp);

/* The checks that failed. */
static unsigned test_failures;

/* There is no hardware encoder. */
const struct media_encoder_ops media_vkvideo_encoder_ops = {
	.name = "none",
	.query = test_none_query
};

int
main(
	int argc,
	char **argv)
{
	static const unsigned widths[TEST_SIZES] = { 130U, 320U };
	static const unsigned heights[TEST_SIZES] = { 98U, 192U };
	static const unsigned inputs[2] = { MEDIA_ENCODER_INPUT_NV12, MEDIA_ENCODER_INPUT_I420 };
	static const unsigned quantizers[3] = { 10U, 26U, 51U };
	FILE *output;
	unsigned size;
	unsigned input;
	unsigned quantizer;
	unsigned kind;
	int failed;

	/* The file the streams go to. */
	if (argc != 2) {
		fprintf(stderr, "usage: h264-encoder-host-test OUTPUT\n");
		return 2;
	}
	output = fopen(argv[1], "wb");
	if (output == NULL) {
		perror(argv[1]);
		return 2;
	}

	/* Every size, input, quantizer and kind of picture. */
	for (size = 0; size < TEST_SIZES; size++) {
		for (input = 0; input < 2U; input++) {
			for (quantizer = 0; quantizer < 3U; quantizer++) {
				for (kind = 0; kind < TEST_KINDS; kind++)
					test_stream(output, widths[size], heights[size], inputs[input], quantizers[quantizer], kind);
			}
		}
	}

	/* The streams are whole in the file. */
	failed = fclose(output);
	if (failed != 0) {
		perror(argv[1]);
		return 2;
	}

	/* A picture that does not fit. */
	test_large();

	/* The result. */
	if (test_failures != 0U) {
		printf("%u failures\n", test_failures);
		return 1;
	}

	/* Succeeded: every stream was encoded. */
	return 0;
}

/* The query of the hardware encoder there is not. */
static int
test_none_query(
	unsigned codec,
	struct media_encoder_info *infos,
	unsigned capacity,
	unsigned *count)
{
	(void)codec;
	(void)infos;
	(void)capacity;

	/* None. */
	*count = 0U;
	return 0;
}

/* A pixel of a page of made-up letters, 8 by 16 cells, with soft edges. */
static uint8_t
test_text_pixel(
	unsigned x,
	unsigned row)
{
	unsigned cell;
	unsigned bit;

	/* The lines are apart, and some cells are blank. */
	if (row % 20U >= 14U)
		return 235U;
	cell = (x / 9U) * 7919U + (row / 20U) * 104729U;
	cell = cell * 1103515245U + 12345U;
	if ((cell >> 16) % 6U == 0U)
		return 235U;

	/* A dot of the letter, dark, grey or the paper. */
	bit = (cell >> 8) ^ ((row % 20U) / 2U * 37U) ^ ((x % 9U) / 2U * 101U);
	bit = bit * 2654435761U;
	if ((bit >> 28) < 5U)
		return 30U;
	if ((bit >> 28) < 7U)
		return 130U;
	return 235U;
}

/* The next number of a linear congruential sequence. */
static uint32_t
test_random(
	uint32_t *state)
{
	*state = *state * 1664525U + 1013904223U;
	return *state >> 24;
}

/* Makes one picture: the luma, and the chroma as NV12's pairs. */
static void
test_picture(
	uint8_t *luma,
	uint8_t *chroma,
	unsigned width,
	unsigned height,
	unsigned kind,
	unsigned frame)
{
	uint32_t state;
	unsigned x;
	unsigned y;

	/* The luma, by the kind of the picture. */
	state = 0x1234567U + frame * 97U + width;
	for (y = 0; y < height; y++) {
		for (x = 0; x < width; x++) {
			if (kind == TEST_TEXT)
				luma[y * width + x] = test_text_pixel(x, y + (y / 20U == 2U) * frame);
			else if (kind == TEST_SCROLL)
				luma[y * width + x] = test_text_pixel(x, y + frame * 8U);
			else if (kind == TEST_PATTERN)
				luma[y * width + x] = (uint8_t)(16U + ((x * 3U + frame * 5U) ^ (y * 2U + frame * 3U)) % 200U);
			else
				luma[y * width + x] = (uint8_t)test_random(&state);
		}
	}

	/* The chroma, grey but for the pattern and the noise. */
	for (y = 0; y < (height + 1U) / 2U; y++) {
		for (x = 0; x < width; x++) {
			if (kind == TEST_PATTERN)
				chroma[y * width + x] = (uint8_t)(100U + (x + y + frame * 2U) % 56U);
			else if (kind == TEST_NOISE)
				chroma[y * width + x] = (uint8_t)test_random(&state);
			else
				chroma[y * width + x] = 128U;
		}
	}
}

/* Opens the software encoder. */
static struct media_encoder *
test_open(
	unsigned width,
	unsigned height,
	unsigned input,
	unsigned qp)
{
	struct media_encoder_config config;
	struct media_encoder *encoder;
	int error;

	/* The software encoder at a constant quantizer. */
	memset(&config, 0, sizeof(config));
	config.codec = MEDIA_CODEC_H264;
	config.width = width;
	config.height = height;
	config.rate_num = 30U;
	config.rate_den = 1U;
	config.rate_control = MEDIA_ENCODER_RATE_CQP;
	config.qp = qp;
	config.input = input;
	config.allow = MEDIA_ENCODER_SOFTWARE;
	encoder = NULL;
	error = media_encoder_create(&config, &encoder);
	if (error != 0) {
		printf("create %ux%u: error %d\n", width, height, error);
		exit(2);
	}
	return encoder;
}

/* Encodes one stream of TEST_FRAMES pictures into the output. */
static void
test_stream(
	FILE *output,
	unsigned width,
	unsigned height,
	unsigned input,
	unsigned qp,
	unsigned kind)
{
	struct media_encoder *encoder;
	struct media_encoder_picture picture;
	struct media_encoded packet;
	uint8_t sets[256];
	uint8_t *luma;
	uint8_t *chroma;
	uint8_t *planar;
	uint8_t *u;
	uint8_t *v;
	size_t size;
	size_t index;
	size_t chroma_width;
	size_t chroma_height;
	unsigned frame;
	unsigned flags;
	int error;

	/* The buffers: the luma, NV12's chroma, and the two planes of I420. */
	chroma_width = (width + 1U) / 2U;
	chroma_height = (height + 1U) / 2U;
	luma = malloc((size_t)width * height);
	chroma = malloc((size_t)width * chroma_height);
	planar = malloc(2U * chroma_width * chroma_height);
	if (luma == NULL || chroma == NULL || planar == NULL)
		exit(2);
	u = planar;
	v = planar + chroma_width * chroma_height;

	/* The parameter sets go first. */
	encoder = test_open(width, height, input, qp);
	size = 0;
	error = media_encoder_codec_data(encoder, MEDIA_CODEC_DATA_PARAMETER_SETS, sets, sizeof(sets), &size);
	if (error != 0) {
		printf("parameter sets: error %d\n", error);
		exit(2);
	}
	fwrite(sets, 1, size, output);

	/* Then each picture's access unit: a forced key picture, a high quality one and both among them. */
	for (frame = 0; frame < TEST_FRAMES; frame++) {
		test_picture(luma, chroma, width, height, kind, frame);
		memset(&picture, 0, sizeof(picture));
		picture.plane[0] = luma;
		picture.stride[0] = width;
		if (input == MEDIA_ENCODER_INPUT_NV12) {
			picture.plane[1] = chroma;
			picture.stride[1] = width;
		} else {
			for (index = 0; index < chroma_width * chroma_height; index++) {
				u[index] = chroma[(index / chroma_width) * width + (index % chroma_width) * 2U];
				v[index] = chroma[(index / chroma_width) * width + (index % chroma_width) * 2U + 1U];
			}
			picture.plane[1] = u;
			picture.plane[2] = v;
			picture.stride[1] = (uint32_t)chroma_width;
			picture.stride[2] = (uint32_t)chroma_width;
		}
		flags = 0U;
		if (frame == 5U)
			flags = MEDIA_ENCODE_FORCE_KEY;
		if (frame == 8U)
			flags = MEDIA_ENCODE_HIGH_QUALITY;
		if (frame == 10U)
			flags = MEDIA_ENCODE_FORCE_KEY | MEDIA_ENCODE_HIGH_QUALITY;
		error = media_encoder_send(encoder, &picture, (int64_t)frame * 33333, flags);
		if (error == 0)
			error = media_encoder_receive(encoder, 0U, &packet);
		if (error != 0) {
			printf("%ux%u qp %u kind %u picture %u: error %d\n", width, height, qp, kind, frame, error);
			test_failures++;
			break;
		}
		fwrite(packet.data, 1, packet.size, output);
	}

	/* The encoder and the pictures go. */
	media_encoder_close(encoder);
	free(luma);
	free(chroma);
	free(planar);
}

/* A picture of noise too large for the encoder's buffer is ENOBUFS. */
static void
test_large(
	void)
{
	struct media_encoder *encoder;
	struct media_encoder_picture picture;
	uint8_t *luma;
	uint8_t *chroma;
	int error;

	/* A picture of noise. */
	luma = malloc((size_t)TEST_LARGE_WIDTH * TEST_LARGE_HEIGHT);
	chroma = malloc((size_t)TEST_LARGE_WIDTH * TEST_LARGE_HEIGHT / 2U);
	if (luma == NULL || chroma == NULL)
		exit(2);
	test_picture(luma, chroma, TEST_LARGE_WIDTH, TEST_LARGE_HEIGHT, TEST_NOISE, 0U);
	memset(&picture, 0, sizeof(picture));
	picture.plane[0] = luma;
	picture.plane[1] = chroma;
	picture.stride[0] = TEST_LARGE_WIDTH;
	picture.stride[1] = TEST_LARGE_WIDTH;

	/* Its access unit does not fit the encoder's buffer. */
	encoder = test_open(TEST_LARGE_WIDTH, TEST_LARGE_HEIGHT, MEDIA_ENCODER_INPUT_NV12, 10U);
	error = media_encoder_send(encoder, &picture, 0, 0U);
	if (error != ENOBUFS) {
		printf("large picture: error %d, not ENOBUFS\n", error);
		test_failures++;
	}
	media_encoder_close(encoder);
	free(luma);
	free(chroma);
}
