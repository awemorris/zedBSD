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
 * with forced key pictures and high quality pictures among them, each coded
 * by one thread, so in one slice.  A last case takes a large picture of noise
 * in four bands, then leaves one band too little room and expects ENOBUFS,
 * and after it a key picture.
 *
 *	h264-encoder-host-test --scenes DIRECTORY
 *	h264-encoder-host-test --check DIRECTORY
 *	h264-encoder-host-test --recon DIRECTORY
 *	h264-encoder-host-test --colour DIRECTORY
 *	h264-encoder-host-test --bands DIRECTORY THREADS
 *	h264-encoder-host-test --bands-check DIRECTORY
 *	h264-encoder-host-test --threads
 *	h264-encoder-host-test --rate
 *
 * The first writes, for scenes of pictures that hardly change, the stream
 * (NAME.h264) and the pictures as sent (NAME.yuv, I420), and checks the sizes
 * of the access units that have nothing to say.  The script decodes each
 * stream with ffmpeg into NAME.dec.yuv, and the second compares those pictures
 * with the sent ones.  The last writes, at quantizers below and above where
 * the chroma's differs from the luma's, each stream (recon-QP.h264) and the
 * encoder's own reconstruction of it (recon-QP.yuv), which the script
 * compares byte by byte with ffmpeg's decoding.  --colour writes streams with
 * a colour description and one without (signal-NAME.h264), which the script
 * reads with ffprobe.
 *
 * --bands codes a scrolling page, with a moving pattern of colour behind it in
 * the second half, with THREADS threads into band.h264, keeps the pictures as sent (band.yuv) and as the
 * encoder reconstructed them (band.rec.yuv), and checks that each access unit
 * has a slice for each thread.  The script runs it twice for each number of
 * threads, and --bands-check compares ffmpeg's decoding (band.dec.yuv) with
 * both.  --threads checks, without ffmpeg, a picture with rows for one band
 * only, the caller's threads (which may fail to start) against the system's,
 * and an open and close again and again.  --rate checks, without ffmpeg, the
 * bit rate control alone with made pictures' sizes: its budgets, quantizers
 * and guess, worked out by hand from the rates.
 */

#include "userland/desktop/libmedia/h264/h264enc-mb.h"
#include "userland/desktop/libmedia/h264/h264enc-rate.h"
#include "userland/desktop/libmedia/media-encoder.h"
#include "userland/desktop/libmedia/media-private.h"

#include <errno.h>
#include <math.h>
#include <pthread.h>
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

/* The scenes of pictures that hardly change. */
#define TEST_SCENE_STILL	0U
#define TEST_SCENE_PIXEL	1U
#define TEST_SCENE_BETTER	2U
#define TEST_SCENE_EDGE		3U
#define TEST_SCENE_EDGE_I420	4U
#define TEST_SCENE_COLOUR	5U
#define TEST_SCENE_COLOUR_I420	6U
#define TEST_SCENES		7U

/* The most bytes of an access unit that skips every macroblock. */
#define TEST_SKIPPED_BYTES	32U

/* The least PSNR of a scene's plane at quantizer 26. */
#define TEST_PSNR_MINIMUM	34.0

/* The size, the pictures and the quantizers of the comparison with the reconstruction. */
#define TEST_RECON_WIDTH	130U
#define TEST_RECON_HEIGHT	98U
#define TEST_RECON_FRAMES	8U
#define TEST_RECON_QUANTIZERS	7U

/* The size and the pictures of the streams in bands, 32 rows of macroblocks: enough for the most bands. */
#define TEST_BAND_WIDTH		320U
#define TEST_BAND_HEIGHT	512U
#define TEST_BAND_FRAMES	12U

/*
 * The size of the streams made with the caller's threads, 40 rows of
 * macroblocks: four bands, with enough outside one band for the threads to be
 * woken.
 */
#define TEST_THREADS_WIDTH	320U
#define TEST_THREADS_HEIGHT	640U
#define TEST_THREADS_FRAMES	8U

/*
 * The picture of those streams that repeats the one before: the threads are
 * not woken for the one after it, which changes everything again.
 */
#define TEST_THREADS_STILL	3U

/* The room of one of those streams. */
#define TEST_THREADS_BYTES	(1024U * 1024U)

/* The opens and closes. */
#define TEST_OPENS		200U

/* One scene: its name, size, input form, quantizer and number of pictures. */
struct test_scene {
	const char *name;
	unsigned width;
	unsigned height;
	unsigned input;
	unsigned qp;
	unsigned frames;
};

static int test_none_query(unsigned codec, struct media_encoder_info *infos, unsigned capacity, unsigned *count);
static uint8_t test_text_pixel(unsigned x, unsigned row);
static uint32_t test_random(uint32_t *state);
static void test_picture(uint8_t *luma, uint8_t *chroma, unsigned width, unsigned height, unsigned kind, unsigned frame);
static void test_stream(FILE *output, unsigned width, unsigned height, unsigned input, unsigned qp, unsigned kind);
static void test_large(void);
static struct media_encoder *test_open(unsigned width, unsigned height, unsigned input, unsigned qp);
static void *test_open_state(unsigned width, unsigned height, unsigned input, unsigned qp, unsigned threads);
static unsigned test_slices(const uint8_t *data, size_t size);
static void test_keep(FILE *kept, const struct h264sw_enc *encoder);
static int test_bands(const char *directory, unsigned threads);
static int test_bands_check(const char *directory);
static int test_threads(void);
static int test_rate(void);
static void test_value(const char *label, long long got, long long expected);
static void test_short(void);
static void test_caller_threads(void);
static void test_caller_stream(const struct media_threads *threads, uint8_t *stream, size_t *size);
static void test_open_close(void);
static int test_start(void *context, const char *name, void (*run)(void *argument), void *argument, void **thread);
static void test_join(void *context, void *thread);
static void *test_thread_main(void *argument);
static int test_scenes(const char *directory);
static void test_scene_stream(const char *directory, unsigned scene);
static void test_scene_picture(uint8_t *luma, uint8_t *chroma, unsigned scene, unsigned frame);
static int test_check(const char *directory);
static void test_scene_check(const char *directory, unsigned scene);
static double test_psnr(const uint8_t *first, const uint8_t *second, size_t size);
static int test_recon(const char *directory);
static void test_recon_stream(const char *directory, unsigned qp);
static int test_colour(const char *directory);
static void test_colour_stream(const char *directory, const char *name, int description, int full_range, unsigned code);

/* A thread the caller's start made: what it runs, and the system's thread. */
struct test_thread {
	void (*run)(void *argument);
	void *argument;
	pthread_t thread;
};

/*
 * The caller's threads of one encoder: how many may start, and how many were
 * started, refused and joined, and whether each was given the expected name.
 */
struct test_calls {
	const char *name;
	unsigned allowed;
	unsigned started;
	unsigned refused;
	unsigned joined;
	unsigned misnamed;
};

/* The checks that failed. */
static unsigned test_failures;

/* The scenes, in the order of the TEST_SCENE_ numbers. */
static const struct test_scene test_scene_table[TEST_SCENES] = {
	{ "still", 320U, 192U, MEDIA_ENCODER_INPUT_NV12, 26U, 5U },
	{ "pixel", 320U, 192U, MEDIA_ENCODER_INPUT_NV12, 26U, 2U },
	{ "better", 320U, 192U, MEDIA_ENCODER_INPUT_NV12, 40U, 3U },
	{ "edge", 130U, 98U, MEDIA_ENCODER_INPUT_NV12, 26U, 2U },
	{ "edge-i420", 130U, 98U, MEDIA_ENCODER_INPUT_I420, 26U, 2U },
	{ "colour", 320U, 192U, MEDIA_ENCODER_INPUT_NV12, 26U, 3U },
	{ "colour-i420", 130U, 98U, MEDIA_ENCODER_INPUT_I420, 26U, 3U }
};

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
	int order;
	int status;

	/* The checks of the threads. */
	if (argc == 2) {
		order = strcmp(argv[1], "--threads");
		if (order == 0) {
			status = test_threads();
			return status;
		}
	}

	/* The bit rate control alone. */
	if (argc == 2) {
		order = strcmp(argv[1], "--rate");
		if (order == 0) {
			status = test_rate();
			return status;
		}
	}

	/* The streams in bands. */
	if (argc == 4) {
		order = strcmp(argv[1], "--bands");
		if (order == 0) {
			status = test_bands(argv[2], (unsigned)atoi(argv[3]));
			return status;
		}
	}

	/* The scenes, or their check. */
	if (argc == 3) {
		order = strcmp(argv[1], "--scenes");
		if (order == 0) {
			status = test_scenes(argv[2]);
			return status;
		}
		order = strcmp(argv[1], "--check");
		if (order == 0) {
			status = test_check(argv[2]);
			return status;
		}
		order = strcmp(argv[1], "--recon");
		if (order == 0) {
			status = test_recon(argv[2]);
			return status;
		}
		order = strcmp(argv[1], "--colour");
		if (order == 0) {
			status = test_colour(argv[2]);
			return status;
		}
		order = strcmp(argv[1], "--bands-check");
		if (order == 0) {
			status = test_bands_check(argv[2]);
			return status;
		}
	}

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
	config.thread_count = 1U;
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

/*
 * A large picture of noise fits the bands' buffers; a band with too little
 * room for its slice is ENOBUFS, and the picture after it a key picture.
 */
static void
test_large(
	void)
{
	struct media_encoder_picture picture;
	struct media_encoded packet;
	struct h264sw_enc *encoder;
	uint8_t *luma;
	uint8_t *chroma;
	void *state;
	size_t room;
	unsigned slices;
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

	/* Its access unit fits the four bands' buffers. */
	state = test_open_state(TEST_LARGE_WIDTH, TEST_LARGE_HEIGHT, MEDIA_ENCODER_INPUT_NV12, 10U, 4U);
	encoder = state;
	error = media_h264sw_encoder_ops.send(state, &picture, 0, 0U);
	if (error == 0)
		error = media_h264sw_encoder_ops.receive(state, 0U, &packet);
	if (error != 0) {
		printf("large picture: error %d\n", error);
		test_failures++;
	} else {
		slices = test_slices(packet.data, packet.size);
		printf("large picture: %zu bytes in %u slices\n", packet.size, slices);
		if (slices != 4U)
			test_failures++;
	}

	/* The second band cannot hold its slice of the next picture. */
	room = encoder->bands[1].room;
	encoder->bands[1].room = 64U;
	test_picture(luma, chroma, TEST_LARGE_WIDTH, TEST_LARGE_HEIGHT, TEST_NOISE, 1U);
	error = media_h264sw_encoder_ops.send(state, &picture, 33333, 0U);
	if (error != ENOBUFS) {
		printf("band without room: error %d, not ENOBUFS\n", error);
		test_failures++;
	}
	encoder->bands[1].room = room;

	/* The picture after the one that failed starts again from a key picture. */
	error = media_h264sw_encoder_ops.send(state, &picture, 66666, 0U);
	if (error == 0)
		error = media_h264sw_encoder_ops.receive(state, 0U, &packet);
	if (error != 0) {
		printf("picture after ENOBUFS: error %d\n", error);
		test_failures++;
	} else if ((packet.flags & MEDIA_ENCODED_KEY) == 0U) {
		printf("picture after ENOBUFS: not a key picture\n");
		test_failures++;
	}

	/* The encoder and the pictures go. */
	media_h264sw_encoder_ops.close(state);
	free(luma);
	free(chroma);
}

/* Encodes every scene into the directory and checks the sizes. */
static int
test_scenes(
	const char *directory)
{
	unsigned scene;

	/* Each scene. */
	for (scene = 0U; scene < TEST_SCENES; scene++)
		test_scene_stream(directory, scene);

	/* The result. */
	if (test_failures != 0U) {
		printf("%u failures\n", test_failures);
		return 1;
	}

	/* Succeeded: every scene was encoded. */
	return 0;
}

/* Encodes one scene into NAME.h264, with its pictures in NAME.yuv. */
static void
test_scene_stream(
	const char *directory,
	unsigned scene)
{
	const struct test_scene *shape;
	struct media_encoder *encoder;
	struct media_encoder_picture picture;
	struct media_encoded packet;
	uint8_t sets[256];
	char path[1024];
	uint8_t *luma;
	uint8_t *chroma;
	uint8_t *u;
	uint8_t *v;
	FILE *stream;
	FILE *sent;
	size_t size;
	size_t index;
	size_t chroma_width;
	size_t chroma_height;
	unsigned frame;
	unsigned flags;
	int skipped;
	int error;

	/* The buffers: the luma, NV12's chroma, and the two planes of I420. */
	shape = &test_scene_table[scene];
	chroma_width = shape->width / 2U;
	chroma_height = shape->height / 2U;
	luma = malloc((size_t)shape->width * shape->height);
	chroma = malloc((size_t)shape->width * chroma_height);
	u = malloc(chroma_width * chroma_height);
	v = malloc(chroma_width * chroma_height);
	if (luma == NULL || chroma == NULL || u == NULL || v == NULL)
		exit(2);

	/* The two files of the scene. */
	snprintf(path, sizeof(path), "%s/%s.h264", directory, shape->name);
	stream = fopen(path, "wb");
	snprintf(path, sizeof(path), "%s/%s.yuv", directory, shape->name);
	sent = fopen(path, "wb");
	if (stream == NULL || sent == NULL) {
		perror(path);
		exit(2);
	}

	/* The parameter sets go first. */
	encoder = test_open(shape->width, shape->height, shape->input, shape->qp);
	size = 0;
	error = media_encoder_codec_data(encoder, MEDIA_CODEC_DATA_PARAMETER_SETS, sets, sizeof(sets), &size);
	if (error != 0) {
		printf("parameter sets: error %d\n", error);
		exit(2);
	}
	fwrite(sets, 1, size, stream);

	/* Each picture: kept as sent, then encoded. */
	for (frame = 0; frame < shape->frames; frame++) {
		test_scene_picture(luma, chroma, scene, frame);
		for (index = 0; index < chroma_width * chroma_height; index++) {
			u[index] = chroma[index * 2U];
			v[index] = chroma[index * 2U + 1U];
		}
		fwrite(luma, 1, (size_t)shape->width * shape->height, sent);
		fwrite(u, 1, chroma_width * chroma_height, sent);
		fwrite(v, 1, chroma_width * chroma_height, sent);
		memset(&picture, 0, sizeof(picture));
		picture.plane[0] = luma;
		picture.stride[0] = shape->width;
		if (shape->input == MEDIA_ENCODER_INPUT_NV12) {
			picture.plane[1] = chroma;
			picture.stride[1] = shape->width;
		} else {
			picture.plane[1] = u;
			picture.plane[2] = v;
			picture.stride[1] = (uint32_t)chroma_width;
			picture.stride[2] = (uint32_t)chroma_width;
		}

		/* The second picture of the better scene is asked for in high quality. */
		flags = 0U;
		if (scene == TEST_SCENE_BETTER && frame == 1U)
			flags = MEDIA_ENCODE_HIGH_QUALITY;
		error = media_encoder_send(encoder, &picture, (int64_t)frame * 33333, flags);
		if (error == 0)
			error = media_encoder_receive(encoder, 0U, &packet);
		if (error != 0) {
			printf("%s picture %u: error %d\n", shape->name, frame, error);
			test_failures++;
			break;
		}
		fwrite(packet.data, 1, packet.size, stream);

		/* A picture that says nothing new is all P_Skip: every repeat, and the one after the high quality picture. */
		skipped = 0;
		if (scene == TEST_SCENE_STILL && frame >= 1U)
			skipped = 1;
		if (scene == TEST_SCENE_BETTER && frame == 2U)
			skipped = 1;
		if (skipped != 0 && packet.size > TEST_SKIPPED_BYTES) {
			printf("%s picture %u: %zu bytes, more than %u\n", shape->name, frame, packet.size, TEST_SKIPPED_BYTES);
			test_failures++;
		}
	}

	/* The encoder, the files and the pictures go. */
	media_encoder_close(encoder);
	fclose(stream);
	fclose(sent);
	free(luma);
	free(chroma);
	free(u);
	free(v);
}

/* Makes one picture of a scene: a page of letters over a smooth chroma (NV12's pairs), and what the scene changes. */
static void
test_scene_picture(
	uint8_t *luma,
	uint8_t *chroma,
	unsigned scene,
	unsigned frame)
{
	const struct test_scene *shape;
	unsigned x;
	unsigned y;
	unsigned chroma_height;

	/* The page and the colour behind it. */
	shape = &test_scene_table[scene];
	chroma_height = shape->height / 2U;
	for (y = 0; y < shape->height; y++) {
		for (x = 0; x < shape->width; x++)
			luma[y * shape->width + x] = test_text_pixel(x, y);
	}
	for (y = 0; y < chroma_height; y++) {
		for (x = 0; x < shape->width; x += 2U) {
			chroma[y * shape->width + x] = (uint8_t)(100U + x / 8U);
			chroma[y * shape->width + x + 1U] = (uint8_t)(150U - y / 4U);
		}
	}

	/* The first picture of a scene is the page as it is. */
	if (frame == 0U)
		return;

	/* One pixel, 16 brighter or darker. */
	if (scene == TEST_SCENE_PIXEL) {
		if (luma[50U * shape->width + 100U] > 128U)
			luma[50U * shape->width + 100U] -= 16U;
		else
			luma[50U * shape->width + 100U] += 16U;
	}

	/* The last two columns and rows, which are in the macroblocks the picture does not fill. */
	if (scene == TEST_SCENE_EDGE || scene == TEST_SCENE_EDGE_I420) {
		for (y = 0; y < shape->height; y++) {
			for (x = 0; x < shape->width; x++) {
				if (x + 2U >= shape->width || y + 2U >= shape->height)
					luma[y * shape->width + x] = (uint8_t)(255U - luma[y * shape->width + x]);
			}
		}
	}

	/* The colour alone: Cb of a square from the second picture, then Cr of the corner from the third. */
	if (scene != TEST_SCENE_COLOUR && scene != TEST_SCENE_COLOUR_I420)
		return;
	for (y = 8U; y < 24U; y++) {
		for (x = 32U; x < 64U; x += 2U)
			chroma[y * shape->width + x] = 220U;
	}
	if (frame < 2U)
		return;
	for (y = chroma_height - 2U; y < chroma_height; y++) {
		for (x = shape->width - 4U; x < shape->width; x += 2U)
			chroma[y * shape->width + x + 1U] = 30U;
	}
}

/* Compares every scene's decoded pictures with the sent ones. */
static int
test_check(
	const char *directory)
{
	unsigned scene;

	/* Each scene. */
	for (scene = 0U; scene < TEST_SCENES; scene++)
		test_scene_check(directory, scene);

	/* The result. */
	if (test_failures != 0U) {
		printf("%u failures\n", test_failures);
		return 1;
	}

	/* Succeeded: every scene decodes to what was sent. */
	return 0;
}

/* Compares one scene's decoded pictures (NAME.dec.yuv) with NAME.yuv. */
static void
test_scene_check(
	const char *directory,
	unsigned scene)
{
	const struct test_scene *shape;
	char path[1024];
	uint8_t *sent_picture;
	uint8_t *decoded_picture;
	FILE *sent;
	FILE *decoded;
	size_t luma_size;
	size_t chroma_size;
	size_t picture_size;
	size_t got_sent;
	size_t got_decoded;
	double luma;
	double cb;
	double cr;
	double first_luma;
	unsigned frame;

	/* The two files and a picture of each. */
	shape = &test_scene_table[scene];
	luma_size = (size_t)shape->width * shape->height;
	chroma_size = luma_size / 4U;
	picture_size = luma_size + 2U * chroma_size;
	sent_picture = malloc(picture_size);
	decoded_picture = malloc(picture_size);
	if (sent_picture == NULL || decoded_picture == NULL)
		exit(2);
	snprintf(path, sizeof(path), "%s/%s.yuv", directory, shape->name);
	sent = fopen(path, "rb");
	snprintf(path, sizeof(path), "%s/%s.dec.yuv", directory, shape->name);
	decoded = fopen(path, "rb");
	if (sent == NULL || decoded == NULL) {
		perror(path);
		exit(2);
	}

	/* Each picture's three planes. */
	first_luma = 0.0;
	for (frame = 0; frame < shape->frames; frame++) {
		got_sent = fread(sent_picture, 1, picture_size, sent);
		got_decoded = fread(decoded_picture, 1, picture_size, decoded);
		if (got_sent != picture_size || got_decoded != picture_size) {
			printf("%s picture %u: missing\n", shape->name, frame);
			test_failures++;
			break;
		}
		luma = test_psnr(sent_picture, decoded_picture, luma_size);
		cb = test_psnr(sent_picture + luma_size, decoded_picture + luma_size, chroma_size);
		cr = test_psnr(sent_picture + luma_size + chroma_size, decoded_picture + luma_size + chroma_size, chroma_size);
		printf("%-12s picture %u: PSNR y %.2f u %.2f v %.2f\n", shape->name, frame, luma, cb, cr);

		/* At quantizer 26 every plane is close to what was sent, so nothing that changed was left behind. */
		if (shape->qp == 26U && (luma < TEST_PSNR_MINIMUM || cb < TEST_PSNR_MINIMUM || cr < TEST_PSNR_MINIMUM)) {
			printf("%s picture %u: below %.0f dB\n", shape->name, frame, TEST_PSNR_MINIMUM);
			test_failures++;
		}

		/* The high quality picture is better than the first, and the one after it keeps that. */
		if (frame == 0U) {
			first_luma = luma;
		} else if (scene == TEST_SCENE_BETTER && luma <= first_luma) {
			printf("%s picture %u: not better than the first\n", shape->name, frame);
			test_failures++;
		}
	}

	/* The files and the pictures go. */
	fclose(sent);
	fclose(decoded);
	free(sent_picture);
	free(decoded_picture);
}

/* The PSNR of two planes, 99 dB when they are the same. */
static double
test_psnr(
	const uint8_t *first,
	const uint8_t *second,
	size_t size)
{
	double error;
	double difference;
	double ratio;
	size_t index;

	/* The mean square of the differences. */
	error = 0.0;
	for (index = 0; index < size; index++) {
		difference = (double)first[index] - (double)second[index];
		error += difference * difference;
	}
	if (error == 0.0)
		return 99.0;

	/* Succeeded: against the largest sample. */
	ratio = 255.0 * 255.0 * (double)size / error;
	return 10.0 * log10(ratio);
}

/* Writes each quantizer's stream and reconstruction into the directory. */
static int
test_recon(
	const char *directory)
{
	static const unsigned quantizers[TEST_RECON_QUANTIZERS] = { 10U, 26U, 29U, 30U, 34U, 40U, 51U };
	unsigned at;

	/* Each quantizer. */
	for (at = 0U; at < TEST_RECON_QUANTIZERS; at++)
		test_recon_stream(directory, quantizers[at]);

	/* The result. */
	if (test_failures != 0U) {
		printf("%u failures\n", test_failures);
		return 1;
	}

	/* Succeeded: every stream and reconstruction is written. */
	return 0;
}

/*
 * Encodes a moving pattern and noise at one quantizer, one picture in high
 * quality, through the back end itself, and keeps its reconstruction after
 * each picture, cropped to the picture's size.
 */
static void
test_recon_stream(
	const char *directory,
	unsigned qp)
{
	struct media_encoder_config config;
	struct media_encoder_picture picture;
	struct media_encoded packet;
	const struct h264sw_enc *encoder;
	const uint8_t *sets;
	char path[1024];
	uint8_t *luma;
	uint8_t *chroma;
	FILE *stream;
	FILE *kept;
	void *state;
	size_t size;
	unsigned frame;
	unsigned kind;
	unsigned flags;
	int error;

	/* The buffers and the two files. */
	luma = malloc((size_t)TEST_RECON_WIDTH * TEST_RECON_HEIGHT);
	chroma = malloc((size_t)TEST_RECON_WIDTH * TEST_RECON_HEIGHT / 2U);
	if (luma == NULL || chroma == NULL)
		exit(2);
	snprintf(path, sizeof(path), "%s/recon-%u.h264", directory, qp);
	stream = fopen(path, "wb");
	snprintf(path, sizeof(path), "%s/recon-%u.yuv", directory, qp);
	kept = fopen(path, "wb");
	if (stream == NULL || kept == NULL) {
		perror(path);
		exit(2);
	}

	/* The back end, so that the planes it reconstructs can be read; the parameter sets go first. */
	memset(&config, 0, sizeof(config));
	config.codec = MEDIA_CODEC_H264;
	config.width = TEST_RECON_WIDTH;
	config.height = TEST_RECON_HEIGHT;
	config.qp = qp;
	config.input = MEDIA_ENCODER_INPUT_NV12;
	config.thread_count = 1U;
	error = media_h264sw_encoder_ops.open(&config, &state);
	if (error != 0) {
		printf("recon qp %u: open error %d\n", qp, error);
		exit(2);
	}
	encoder = state;
	error = media_h264sw_encoder_ops.parameter_sets(state, &sets, &size);
	if (error != 0) {
		printf("recon qp %u: parameter sets error %d\n", qp, error);
		exit(2);
	}
	fwrite(sets, 1, size, stream);

	/* Pictures of the pattern, then of noise; the third is asked for in high quality. */
	for (frame = 0; frame < TEST_RECON_FRAMES; frame++) {
		kind = TEST_PATTERN;
		if (frame >= TEST_RECON_FRAMES / 2U)
			kind = TEST_NOISE;
		test_picture(luma, chroma, TEST_RECON_WIDTH, TEST_RECON_HEIGHT, kind, frame);
		memset(&picture, 0, sizeof(picture));
		picture.plane[0] = luma;
		picture.plane[1] = chroma;
		picture.stride[0] = TEST_RECON_WIDTH;
		picture.stride[1] = TEST_RECON_WIDTH;
		flags = 0U;
		if (frame == 2U)
			flags = MEDIA_ENCODE_HIGH_QUALITY;
		error = media_h264sw_encoder_ops.send(state, &picture, (int64_t)frame * 33333, flags);
		if (error == 0)
			error = media_h264sw_encoder_ops.receive(state, 0U, &packet);
		if (error != 0) {
			printf("recon qp %u picture %u: error %d\n", qp, frame, error);
			test_failures++;
			break;
		}
		fwrite(packet.data, 1, packet.size, stream);
		test_keep(kept, encoder);
	}

	/* The encoder, the files and the pictures go. */
	media_h264sw_encoder_ops.close(state);
	fclose(stream);
	fclose(kept);
	free(luma);
	free(chroma);
}

/* Writes a stream of each colour description into the directory: none, BT.709 limited and SMPTE 170M full. */
static int
test_colour(
	const char *directory)
{
	test_colour_stream(directory, "none", 0, 0, 0U);
	test_colour_stream(directory, "bt709", 1, 0, 1U);
	test_colour_stream(directory, "170m-full", 1, 1, 6U);

	/* The result. */
	if (test_failures != 0U) {
		printf("%u failures\n", test_failures);
		return 1;
	}

	/* Succeeded: every stream is written. */
	return 0;
}

/* Encodes one picture with the primaries, transfer and matrix all the code point code. */
static void
test_colour_stream(
	const char *directory,
	const char *name,
	int description,
	int full_range,
	unsigned code)
{
	struct media_encoder_config config;
	struct media_encoder *encoder;
	struct media_encoder_picture picture;
	struct media_encoded packet;
	uint8_t sets[256];
	char path[1024];
	uint8_t *luma;
	uint8_t *chroma;
	FILE *stream;
	size_t size;
	int error;

	/* A grey picture. */
	luma = malloc(64U * 48U);
	chroma = malloc(64U * 24U);
	if (luma == NULL || chroma == NULL)
		exit(2);
	memset(luma, 100, 64U * 48U);
	memset(chroma, 128, 64U * 24U);
	snprintf(path, sizeof(path), "%s/signal-%s.h264", directory, name);
	stream = fopen(path, "wb");
	if (stream == NULL) {
		perror(path);
		exit(2);
	}

	/* The encoder with the colour description. */
	memset(&config, 0, sizeof(config));
	config.codec = MEDIA_CODEC_H264;
	config.width = 64U;
	config.height = 48U;
	config.rate_num = 30U;
	config.rate_den = 1U;
	config.rate_control = MEDIA_ENCODER_RATE_CQP;
	config.qp = 26U;
	config.input = MEDIA_ENCODER_INPUT_NV12;
	config.allow = MEDIA_ENCODER_SOFTWARE;
	config.colour_description = description;
	config.full_range = full_range;
	config.primaries = code;
	config.transfer = code;
	config.matrix = code;
	encoder = NULL;
	error = media_encoder_create(&config, &encoder);
	if (error != 0) {
		printf("colour %s: create error %d\n", name, error);
		exit(2);
	}
	size = 0;
	error = media_encoder_codec_data(encoder, MEDIA_CODEC_DATA_PARAMETER_SETS, sets, sizeof(sets), &size);
	if (error != 0) {
		printf("colour %s: parameter sets error %d\n", name, error);
		exit(2);
	}
	fwrite(sets, 1, size, stream);

	/* The one picture. */
	memset(&picture, 0, sizeof(picture));
	picture.plane[0] = luma;
	picture.plane[1] = chroma;
	picture.stride[0] = 64U;
	picture.stride[1] = 64U;
	error = media_encoder_send(encoder, &picture, 0, 0U);
	if (error == 0)
		error = media_encoder_receive(encoder, 0U, &packet);
	if (error != 0) {
		printf("colour %s: error %d\n", name, error);
		test_failures++;
	} else {
		fwrite(packet.data, 1, packet.size, stream);
	}

	/* The encoder, the file and the picture go. */
	media_encoder_close(encoder);
	fclose(stream);
	free(luma);
	free(chroma);
}

/* Opens the back end itself at a constant quantizer, so that its state can be read. */
static void *
test_open_state(
	unsigned width,
	unsigned height,
	unsigned input,
	unsigned qp,
	unsigned threads)
{
	struct media_encoder_config config;
	void *state;
	int error;

	/* The configuration of a recording with the threads asked for. */
	memset(&config, 0, sizeof(config));
	config.codec = MEDIA_CODEC_H264;
	config.width = width;
	config.height = height;
	config.qp = qp;
	config.input = input;
	config.thread_count = threads;
	error = media_h264sw_encoder_ops.open(&config, &state);
	if (error != 0) {
		printf("open %ux%u: error %d\n", width, height, error);
		exit(2);
	}

	/* Succeeded: the back end's encoder. */
	return state;
}

/* Counts the slices (NAL units of types 1 and 5) of an access unit in Annex B. */
static unsigned
test_slices(
	const uint8_t *data,
	size_t size)
{
	size_t at;
	unsigned type;
	unsigned slices;

	/* Each start code, which no escaped NAL unit holds inside it. */
	slices = 0U;
	for (at = 0U; at + 3U < size; at++) {
		if (data[at] != 0U || data[at + 1U] != 0U || data[at + 2U] != 1U)
			continue;
		type = data[at + 3U] & 31U;
		if (type == 1U || type == 5U)
			slices++;
	}

	/* Succeeded: the slices found. */
	return slices;
}

/* Writes the encoder's reconstruction, cropped to the picture's size, as one I420 picture. */
static void
test_keep(
	FILE *kept,
	const struct h264sw_enc *encoder)
{
	size_t row;

	/* The luma, then Cb and Cr. */
	for (row = 0; row < encoder->height; row++)
		fwrite(encoder->ref_y + row * encoder->stride_y, 1, encoder->width, kept);
	for (row = 0; row < encoder->height / 2U; row++)
		fwrite(encoder->ref_u + row * encoder->stride_c, 1, encoder->width / 2U, kept);
	for (row = 0; row < encoder->height / 2U; row++)
		fwrite(encoder->ref_v + row * encoder->stride_c, 1, encoder->width / 2U, kept);
}

/*
 * Encodes a scrolling page, its colour grey and then a moving pattern, with
 * forced key pictures and a high quality one, and keeps the stream, the
 * pictures sent and the reconstructions in the directory.
 */
static int
test_bands(
	const char *directory,
	unsigned threads)
{
	struct media_encoder_picture picture;
	struct media_encoded packet;
	struct h264sw_enc *encoder;
	const uint8_t *sets;
	char path[1024];
	uint8_t *luma;
	uint8_t *chroma;
	uint8_t *planar;
	uint8_t *pattern;
	FILE *stream;
	FILE *sent;
	FILE *kept;
	void *state;
	size_t size;
	size_t index;
	size_t chroma_size;
	unsigned expected;
	unsigned slices;
	unsigned frame;
	unsigned flags;
	int error;

	/* The buffers: the luma, NV12's chroma, the two planes of I420, and a pattern whose colour is taken. */
	chroma_size = (size_t)TEST_BAND_WIDTH * TEST_BAND_HEIGHT / 4U;
	luma = malloc((size_t)TEST_BAND_WIDTH * TEST_BAND_HEIGHT);
	chroma = malloc(2U * chroma_size);
	planar = malloc(2U * chroma_size);
	pattern = malloc((size_t)TEST_BAND_WIDTH * TEST_BAND_HEIGHT);
	if (luma == NULL || chroma == NULL || planar == NULL || pattern == NULL)
		exit(2);

	/* The three files. */
	snprintf(path, sizeof(path), "%s/band.h264", directory);
	stream = fopen(path, "wb");
	snprintf(path, sizeof(path), "%s/band.yuv", directory);
	sent = fopen(path, "wb");
	snprintf(path, sizeof(path), "%s/band.rec.yuv", directory);
	kept = fopen(path, "wb");
	if (stream == NULL || sent == NULL || kept == NULL) {
		perror(path);
		exit(2);
	}

	/* The encoder and its parameter sets. */
	state = test_open_state(TEST_BAND_WIDTH, TEST_BAND_HEIGHT, MEDIA_ENCODER_INPUT_NV12, 26U, threads);
	encoder = state;
	error = media_h264sw_encoder_ops.parameter_sets(state, &sets, &size);
	if (error != 0) {
		printf("bands: parameter sets error %d\n", error);
		exit(2);
	}
	fwrite(sets, 1, size, stream);

	/* The picture has rows for the most bands, so there is one for each thread up to them. */
	expected = threads;
	if (expected > H264ENC_BANDS_MAX)
		expected = H264ENC_BANDS_MAX;

	/* Each picture: kept as sent, encoded, and its reconstruction kept. */
	for (frame = 0; frame < TEST_BAND_FRAMES; frame++) {
		test_picture(luma, chroma, TEST_BAND_WIDTH, TEST_BAND_HEIGHT, TEST_SCROLL, frame);
		if (frame >= TEST_BAND_FRAMES / 2U)
			test_picture(pattern, chroma, TEST_BAND_WIDTH, TEST_BAND_HEIGHT, TEST_PATTERN, frame);
		for (index = 0; index < chroma_size; index++) {
			planar[index] = chroma[index * 2U];
			planar[chroma_size + index] = chroma[index * 2U + 1U];
		}
		fwrite(luma, 1, (size_t)TEST_BAND_WIDTH * TEST_BAND_HEIGHT, sent);
		fwrite(planar, 1, 2U * chroma_size, sent);
		memset(&picture, 0, sizeof(picture));
		picture.plane[0] = luma;
		picture.plane[1] = chroma;
		picture.stride[0] = TEST_BAND_WIDTH;
		picture.stride[1] = TEST_BAND_WIDTH;
		flags = 0U;
		if (frame == 3U)
			flags = MEDIA_ENCODE_HIGH_QUALITY;
		if (frame == 5U || frame == 9U)
			flags = MEDIA_ENCODE_FORCE_KEY;
		error = media_h264sw_encoder_ops.send(state, &picture, (int64_t)frame * 33333, flags);
		if (error == 0)
			error = media_h264sw_encoder_ops.receive(state, 0U, &packet);
		if (error != 0) {
			printf("bands picture %u: error %d\n", frame, error);
			test_failures++;
			break;
		}
		fwrite(packet.data, 1, packet.size, stream);
		test_keep(kept, encoder);
		slices = test_slices(packet.data, packet.size);
		if (slices != expected) {
			printf("bands picture %u: %u slices, not %u\n", frame, slices, expected);
			test_failures++;
		}
	}

	/* The encoder, the files and the pictures go. */
	media_h264sw_encoder_ops.close(state);
	fclose(stream);
	fclose(sent);
	fclose(kept);
	free(luma);
	free(chroma);
	free(planar);
	free(pattern);

	/* The result. */
	if (test_failures != 0U) {
		printf("%u failures\n", test_failures);
		return 1;
	}

	/* Succeeded: every picture was coded in its slices. */
	return 0;
}

/*
 * Checks that ffmpeg's decoding of the stream in bands is the encoder's
 * reconstruction byte for byte, and close to the pictures sent.
 */
static int
test_bands_check(
	const char *directory)
{
	char path[1024];
	uint8_t *sent_picture;
	uint8_t *decoded_picture;
	uint8_t *kept_picture;
	FILE *sent;
	FILE *decoded;
	FILE *kept;
	size_t luma_size;
	size_t picture_size;
	size_t got_sent;
	size_t got_decoded;
	size_t got_kept;
	double luma;
	double least;
	unsigned frame;
	int order;

	/* A picture of each file. */
	luma_size = (size_t)TEST_BAND_WIDTH * TEST_BAND_HEIGHT;
	picture_size = luma_size + luma_size / 2U;
	sent_picture = malloc(picture_size);
	decoded_picture = malloc(picture_size);
	kept_picture = malloc(picture_size);
	if (sent_picture == NULL || decoded_picture == NULL || kept_picture == NULL)
		exit(2);
	snprintf(path, sizeof(path), "%s/band.yuv", directory);
	sent = fopen(path, "rb");
	snprintf(path, sizeof(path), "%s/band.dec.yuv", directory);
	decoded = fopen(path, "rb");
	snprintf(path, sizeof(path), "%s/band.rec.yuv", directory);
	kept = fopen(path, "rb");
	if (sent == NULL || decoded == NULL || kept == NULL) {
		perror(path);
		exit(2);
	}

	/* Each picture: the same as the reconstruction, and its luma close to what was sent. */
	least = 99.0;
	for (frame = 0; frame < TEST_BAND_FRAMES; frame++) {
		got_sent = fread(sent_picture, 1, picture_size, sent);
		got_decoded = fread(decoded_picture, 1, picture_size, decoded);
		got_kept = fread(kept_picture, 1, picture_size, kept);
		if (got_sent != picture_size || got_decoded != picture_size || got_kept != picture_size) {
			printf("bands picture %u: missing\n", frame);
			test_failures++;
			break;
		}
		order = memcmp(decoded_picture, kept_picture, picture_size);
		if (order != 0) {
			printf("bands picture %u: the decoding is not the reconstruction\n", frame);
			test_failures++;
		}
		luma = test_psnr(sent_picture, decoded_picture, luma_size);
		if (luma < least)
			least = luma;
		if (luma < TEST_PSNR_MINIMUM) {
			printf("bands picture %u: PSNR y %.2f below %.0f dB\n", frame, luma, TEST_PSNR_MINIMUM);
			test_failures++;
		}
	}
	printf("bands: %u pictures, least PSNR y %.2f\n", frame, least);

	/* The files and the pictures go. */
	fclose(sent);
	fclose(decoded);
	fclose(kept);
	free(sent_picture);
	free(decoded_picture);
	free(kept_picture);

	/* The result. */
	if (test_failures != 0U) {
		printf("%u failures\n", test_failures);
		return 1;
	}

	/* Succeeded: the decoding is right. */
	return 0;
}

/* The checks of the bands' threads that need no decoder. */
static int
test_threads(
	void)
{
	/* A picture for one band, the caller's threads, and many opens. */
	test_short();
	test_caller_threads();
	test_open_close();

	/* The result. */
	if (test_failures != 0U) {
		printf("%u failures\n", test_failures);
		return 1;
	}

	/* Succeeded: the threads behave. */
	return 0;
}

/*
 * The bit rate control with 4 Mbit/s on average and 8 Mbit/s at most, on 3600
 * macroblocks: each budget, quantizer and guess is worked out here.
 */
static int
test_rate(
	void)
{
	struct h264enc_rate rate;
	uint64_t budget;
	uint64_t spare;
	uint32_t qp;

	/*
	 * The first picture is a key one, budget B / 10 = 400000 bits: 3600
	 * macroblocks of 400 bits are 1440000 at quantizer 26, and fit at 38,
	 * a quarter (at 37 they are 404000).
	 */
	h264enc_rate_init(&rate, 4000000U, 8000000U);
	qp = h264enc_rate_picture(&rate, 0, 0U, 3600U, 1, &budget);
	test_value("first budget", (long long)budget, 400000);
	test_value("first quantizer", qp, 38);

	/* It took 400000 bits at 38: a macroblock at 26 is 400000 / 3600 * 4 = 444.4, and the guess 413.3. */
	h264enc_rate_done(&rate, 400000U, 3600U, (uint64_t)38U * 3600U);
	test_value("debt", (long long)rate.debt, 400000);
	test_value("guess", (long long)(rate.scale * 10.0), 4133);

	/* A thirtieth of a second gives back 133332, so the budget is 400000 - 266668; the quantizer comes down by 2. */
	qp = h264enc_rate_picture(&rate, 33333, 100U, 3600U, 0, &budget);
	test_value("second budget", (long long)budget, 133332);
	test_value("second quantizer", qp, 36);

	/* What 100 changed macroblocks at 36 leave of it, in macroblocks of 413.3 bits at 26: (133332 - 13019) / 413.3. */
	spare = h264enc_rate_spare(&rate, 100U, budget);
	test_value("spare", (long long)spare, 291);
	test_value("spare without changes", (long long)h264enc_rate_spare(&rate, 0U, budget), 322);
	test_value("no spare", (long long)h264enc_rate_spare(&rate, 100000U, budget), 0);

	/* A picture that wrote fewer than 16 macroblocks changes the debt and not the guess. */
	h264enc_rate_done(&rate, 10000U, 15U, 15U * 36U);
	test_value("guess after few", (long long)(rate.scale * 10.0), 4133);

	/* A quiet minute, of which 10 s count: the debt goes down to minus half a second, and the budget to a quarter of M. */
	qp = h264enc_rate_picture(&rate, 60000000, 0U, 3600U, 0, &budget);
	test_value("debt after quiet", (long long)rate.debt, -2000000);
	test_value("budget after quiet", (long long)budget, 2000000);
	test_value("quantizer after quiet", qp, 34);

	/* 10 Mbit on one picture: the next budget is B / 200, and nothing fits, so the quantizer is the coarsest. */
	h264enc_rate_done(&rate, 12000000U, 3600U, (uint64_t)34U * 3600U);
	qp = h264enc_rate_picture(&rate, 60033333, 3600U, 3600U, 0, &budget);
	test_value("floor budget", (long long)budget, 20000);
	test_value("coarsest quantizer", qp, 51);

	/* Half the rates take effect at the next picture: after a quiet time, half of B is 1000000 and M / 4 1000000. */
	h264enc_rate_set(&rate, 2000000U, 4000000U);
	h264enc_rate_picture(&rate, 80000000, 0U, 3600U, 0, &budget);
	test_value("budget at half the rate", (long long)budget, 1000000);

	/* CBR saves no more than a tenth of a second: a budget of B / 10 + B / 10. */
	h264enc_rate_init(&rate, 4000000U, 4000000U);
	h264enc_rate_picture(&rate, 0, 0U, 3600U, 1, &budget);
	h264enc_rate_done(&rate, 0U, 0U, 0U);
	h264enc_rate_picture(&rate, 10000000, 0U, 3600U, 0, &budget);
	test_value("CBR's budget after quiet", (long long)budget, 800000);

	/* The result. */
	if (test_failures != 0U) {
		printf("%u failures\n", test_failures);
		return 1;
	}

	/* Succeeded: the control answers as worked out. */
	return 0;
}

/* Fails and reports a value that is not the one expected. */
static void
test_value(
	const char *label,
	long long got,
	long long expected)
{
	/* Anything else is a failure. */
	if (got != expected) {
		printf("%s: %lld, not %lld\n", label, got, expected);
		test_failures++;
	}
}

/* A picture 32 samples high has rows for one band only, whatever threads are asked. */
static void
test_short(
	void)
{
	struct media_encoder_picture picture;
	struct media_encoded packet;
	const struct h264sw_enc *encoder;
	uint8_t luma[320U * 32U];
	uint8_t chroma[320U * 16U];
	void *state;
	unsigned slices;
	unsigned frame;
	int error;

	/* The encoder, asked for four threads. */
	state = test_open_state(320U, 32U, MEDIA_ENCODER_INPUT_NV12, 26U, 4U);
	encoder = state;
	if (encoder->band_count != 1U || encoder->pool != NULL) {
		printf("height 32: %u bands\n", encoder->band_count);
		test_failures++;
	}

	/* A key picture and two after it, each in one slice. */
	for (frame = 0; frame < 3U; frame++) {
		test_picture(luma, chroma, 320U, 32U, TEST_SCROLL, frame);
		memset(&picture, 0, sizeof(picture));
		picture.plane[0] = luma;
		picture.plane[1] = chroma;
		picture.stride[0] = 320U;
		picture.stride[1] = 320U;
		error = media_h264sw_encoder_ops.send(state, &picture, (int64_t)frame * 33333, 0U);
		if (error == 0)
			error = media_h264sw_encoder_ops.receive(state, 0U, &packet);
		if (error != 0) {
			printf("height 32 picture %u: error %d\n", frame, error);
			test_failures++;
			break;
		}
		slices = test_slices(packet.data, packet.size);
		if (slices != 1U) {
			printf("height 32 picture %u: %u slices\n", frame, slices);
			test_failures++;
		}
	}

	/* The encoder goes. */
	media_h264sw_encoder_ops.close(state);
}

/*
 * The caller's threads give the same bytes as the system's, with all of them,
 * with none and with one of the three, and every one started is joined.
 */
static void
test_caller_threads(
	void)
{
	static const struct {
		const char *label;
		const char *name;
		unsigned allowed;
		unsigned started;
	} cases[] = {
		{ "all", "band-test", 8U, 3U },
		{ "no name", NULL, 8U, 3U },
		{ "none", "band-test", 0U, 0U },
		{ "one", "band-test", 1U, 1U }
	};
	static uint8_t system_stream[TEST_THREADS_BYTES];
	static uint8_t caller_stream[TEST_THREADS_BYTES];
	struct media_threads threads;
	struct test_calls calls;
	size_t system_size;
	size_t caller_size;
	unsigned at;
	int order;

	/* The stream of the system's threads. */
	test_caller_stream(NULL, system_stream, &system_size);

	/* Each way the caller's threads can start. */
	for (at = 0U; at < sizeof(cases) / sizeof(cases[0]); at++) {
		memset(&calls, 0, sizeof(calls));
		calls.name = cases[at].name;
		if (calls.name == NULL)
			calls.name = "media-encode";
		calls.allowed = cases[at].allowed;
		memset(&threads, 0, sizeof(threads));
		threads.name = cases[at].name;
		threads.context = &calls;
		threads.start = test_start;
		threads.join = test_join;
		test_caller_stream(&threads, caller_stream, &caller_size);
		printf("caller's threads, %s: %u started, %u refused, %u joined, %zu bytes\n",
		       cases[at].label, calls.started, calls.refused, calls.joined, caller_size);

		/* The threads made and joined, the name given and the bytes of the system's. */
		if (calls.started != cases[at].started || calls.joined != calls.started) {
			printf("caller's threads, %s: the threads are wrong\n", cases[at].label);
			test_failures++;
		}
		if (calls.misnamed != 0U) {
			printf("caller's threads, %s: the name is wrong\n", cases[at].label);
			test_failures++;
		}
		order = 1;
		if (caller_size == system_size)
			order = memcmp(caller_stream, system_stream, system_size);
		if (order != 0) {
			printf("caller's threads, %s: the bytes differ\n", cases[at].label);
			test_failures++;
		}
	}
}

/* Encodes a scrolling page in four bands with the threads given, keeping the access units. */
static void
test_caller_stream(
	const struct media_threads *threads,
	uint8_t *stream,
	size_t *size)
{
	struct media_encoder_config config;
	struct media_encoder_picture picture;
	struct media_encoded packet;
	static uint8_t luma[TEST_THREADS_WIDTH * TEST_THREADS_HEIGHT];
	static uint8_t chroma[TEST_THREADS_WIDTH * TEST_THREADS_HEIGHT / 2U];
	void *state;
	unsigned frame;
	unsigned page;
	int error;

	/* The encoder with four threads. */
	memset(&config, 0, sizeof(config));
	config.codec = MEDIA_CODEC_H264;
	config.width = TEST_THREADS_WIDTH;
	config.height = TEST_THREADS_HEIGHT;
	config.qp = 26U;
	config.input = MEDIA_ENCODER_INPUT_NV12;
	config.thread_count = 4U;
	config.threads = threads;
	error = media_h264sw_encoder_ops.open(&config, &state);
	if (error != 0) {
		printf("caller's threads: open error %d\n", error);
		exit(2);
	}

	/* Each picture's access unit after the others. */
	*size = 0U;
	for (frame = 0; frame < TEST_THREADS_FRAMES; frame++) {
		page = frame;
		if (frame == TEST_THREADS_STILL)
			page = frame - 1U;
		test_picture(luma, chroma, TEST_THREADS_WIDTH, TEST_THREADS_HEIGHT, TEST_SCROLL, page);
		memset(&picture, 0, sizeof(picture));
		picture.plane[0] = luma;
		picture.plane[1] = chroma;
		picture.stride[0] = TEST_THREADS_WIDTH;
		picture.stride[1] = TEST_THREADS_WIDTH;
		error = media_h264sw_encoder_ops.send(state, &picture, (int64_t)frame * 33333, 0U);
		if (error == 0)
			error = media_h264sw_encoder_ops.receive(state, 0U, &packet);
		if (error != 0 || packet.size > TEST_THREADS_BYTES - *size) {
			printf("caller's threads picture %u: error %d\n", frame, error);
			test_failures++;
			break;
		}
		memcpy(stream + *size, packet.data, packet.size);
		*size += packet.size;
	}

	/* The encoder goes, and its threads with it. */
	media_h264sw_encoder_ops.close(state);
}

/* Opens and closes an encoder with four threads again and again, without a picture. */
static void
test_open_close(
	void)
{
	struct media_encoder_config config;
	struct media_encoder *encoder;
	unsigned at;
	int error;

	/* The configuration of a recording with four threads. */
	memset(&config, 0, sizeof(config));
	config.codec = MEDIA_CODEC_H264;
	config.width = 640U;
	config.height = 480U;
	config.rate_num = 30U;
	config.rate_den = 1U;
	config.rate_control = MEDIA_ENCODER_RATE_CQP;
	config.qp = 26U;
	config.input = MEDIA_ENCODER_INPUT_NV12;
	config.allow = MEDIA_ENCODER_SOFTWARE;
	config.thread_count = 4U;

	/* Each open and close. */
	for (at = 0U; at < TEST_OPENS; at++) {
		encoder = NULL;
		error = media_encoder_create(&config, &encoder);
		if (error != 0) {
			printf("open %u: error %d\n", at, error);
			test_failures++;
			return;
		}
		media_encoder_close(encoder);
	}
	printf("opened and closed %u times\n", at);
}

/* The caller's start: a system thread, while the encoder may have more. */
static int
test_start(
	void *context,
	const char *name,
	void (*run)(void *argument),
	void *argument,
	void **thread)
{
	struct test_calls *calls;
	struct test_thread *made;
	int order;
	int error;

	/* Checks the name given, and refuses a thread past the number allowed. */
	calls = context;
	order = strcmp(name, calls->name);
	if (order != 0)
		calls->misnamed++;
	if (calls->started >= calls->allowed) {
		calls->refused++;
		return EAGAIN;
	}

	/* The thread and what it runs. */
	made = malloc(sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->run = run;
	made->argument = argument;
	error = pthread_create(&made->thread, NULL, test_thread_main, made);
	if (error != 0) {
		free(made);
		return error;
	}
	calls->started++;
	*thread = made;

	/* Succeeded: the thread runs. */
	return 0;
}

/* The caller's join. */
static void
test_join(
	void *context,
	void *thread)
{
	struct test_calls *calls;
	struct test_thread *made;

	/* Waits for the thread and frees it. */
	calls = context;
	made = thread;
	pthread_join(made->thread, NULL);
	free(made);
	calls->joined++;
}

/* Runs what the caller's start was given. */
static void *
test_thread_main(
	void *argument)
{
	struct test_thread *thread;

	/* The encoder's function. */
	thread = argument;
	thread->run(thread->argument);

	/* Succeeded: the thread ends. */
	return NULL;
}
