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
 *	h264-encoder-host-test --rated DIRECTORY THREADS
 *	h264-encoder-host-test --rated-check DIRECTORY
 *	h264-encoder-host-test --recover THREADS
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
 * and guess, worked out by hand from the rates, and the SPS's level of some
 * sizes and frame rates.
 *
 * --rated codes 1280 by 720 pictures under VBR with 4 Mbit/s on average and
 * 8 Mbit/s at most, with THREADS threads, into rated.h264: a page that
 * scrolls for five seconds and stops for two, a moving pattern in a box for
 * five, five pictures a second apart, and after the rates are halved twelve
 * and a half more seconds of a narrower page scrolling.  Each part changes
 * more than the rates hold at quantizer 26 and less than they hold at the
 * coarsest.  A key picture comes every sixty.  It checks the bits of every second and of
 * every ten, and that once the page stops every macroblock is soon written at
 * quantizer 26 or finer, and prints the bits and the quantizer of each
 * second.  --rated-check compares the picture the page stopped at as ffmpeg
 * decoded it (still.dec.yuv) with the one sent.
 *
 * --recover codes, at the same rates, ten seconds of a moving pattern over the
 * whole picture, which takes more than the rates hold at the coarsest
 * quantizer, then the pattern stopped, and checks that the pattern did take
 * more and that within a second and a half of the stop every macroblock is
 * written at quantizer 26 or finer.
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

/*
 * The pictures under VBR: their size and rates, how long each part lasts at
 * thirty pictures a second, and the pictures a second apart.
 */
#define TEST_RATED_WIDTH	1280U
#define TEST_RATED_HEIGHT	720U
#define TEST_RATED_BITRATE	4000000U
#define TEST_RATED_PEAK		8000000U
#define TEST_RATED_SCROLL	150U
#define TEST_RATED_STILL	60U
#define TEST_RATED_PATTERN	150U
#define TEST_RATED_SLOW		5U
#define TEST_RATED_HALVED	375U

/* The right margins of the page's text, before and after the rates are halved, and the box of the moving pattern. */
#define TEST_RATED_TEXT		480U
#define TEST_RATED_NARROW	320U
#define TEST_RATED_BOX_LEFT	320U
#define TEST_RATED_BOX_TOP	192U
#define TEST_RATED_BOX_WIDTH	640U
#define TEST_RATED_BOX_HEIGHT	352U
#define TEST_RATED_FRAMES	(TEST_RATED_SCROLL + TEST_RATED_STILL + TEST_RATED_PATTERN + TEST_RATED_SLOW + TEST_RATED_HALVED)

/* The time between pictures at thirty a second, in microseconds. */
#define TEST_RATED_PERIOD	33333

/* The pictures after the page stops by which every macroblock is fine, and the coarsest quantizer that counts as fine. */
#define TEST_RATED_SETTLED	10U
#define TEST_RATED_FINE		26U

/* The seconds after the rates are halved from which they are kept. */
#define TEST_RATED_HALVED_LATE	2000000

/* The least PSNR of the stopped page's luma. */
#define TEST_RATED_PSNR		38.0

/*
 * The pictures of the moving pattern the rates do not hold, ten seconds, and
 * those after it stops by which every macroblock is fine, a second and a half.
 */
#define TEST_RECOVER_PATTERN	300U
#define TEST_RECOVER_STILL	45U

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
static void test_level(uint32_t width, uint32_t height, uint32_t rate, unsigned level, unsigned expected);
static void *test_rated_open(unsigned threads);
static int test_rated(const char *directory, unsigned threads);
static int test_recover(unsigned threads);
static int test_rated_check(const char *directory);
static void test_window(uint8_t *luma, uint8_t *chroma, unsigned scroll, unsigned right);
static void test_rated_picture(uint8_t *luma, uint8_t *chroma, unsigned frame);
static void test_seconds(const size_t *bytes, const int64_t *times, const uint32_t *quantizers, unsigned halved);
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

	/* The pattern the rates do not hold, and the stop after it. */
	if (argc == 3) {
		order = strcmp(argv[1], "--recover");
		if (order == 0) {
			status = test_recover((unsigned)atoi(argv[2]));
			return status;
		}
	}

	/* The pictures under VBR, or their check. */
	if (argc == 4) {
		order = strcmp(argv[1], "--rated");
		if (order == 0) {
			status = test_rated(argv[2], (unsigned)atoi(argv[3]));
			return status;
		}
	}
	if (argc == 3) {
		order = strcmp(argv[1], "--rated-check");
		if (order == 0) {
			status = test_rated_check(argv[2]);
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
	test_value("debt at most a second", (long long)rate.debt, 4000000);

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

	/*
	 * The level: 4.1 while a frame has at most 8192 macroblocks and a second
	 * 245760, then 4.2 (8704, 522240), 5.0 (22080, 589824), 5.1 (36864,
	 * 983040) and 5.2 (36864, 2073600); the one configured when there is one.
	 */
	test_level(1280U, 720U, 30U, 0U, 41U);
	test_level(1920U, 1080U, 60U, 0U, 42U);
	test_level(2560U, 1440U, 30U, 0U, 50U);
	test_level(3840U, 2160U, 30U, 0U, 51U);
	test_level(3840U, 2160U, 60U, 0U, 52U);
	test_level(3840U, 2160U, 300U, 0U, 52U);
	test_level(1280U, 720U, 30U, 31U, 31U);

	/* The result. */
	if (test_failures != 0U) {
		printf("%u failures\n", test_failures);
		return 1;
	}

	/* Succeeded: the control answers as worked out. */
	return 0;
}

/* Checks the level_idc of the SPS of a stream of a size and frame rate, with the level configured (0: none). */
static void
test_level(
	uint32_t width,
	uint32_t height,
	uint32_t rate,
	unsigned level,
	unsigned expected)
{
	struct media_encoder_config config;
	const uint8_t *sets;
	void *state;
	size_t size;
	int error;

	/* The back end's encoder of the stream. */
	memset(&config, 0, sizeof(config));
	config.codec = MEDIA_CODEC_H264;
	config.width = width;
	config.height = height;
	config.rate_num = rate;
	config.rate_den = 1U;
	config.level = level;
	config.input = MEDIA_ENCODER_INPUT_NV12;
	config.thread_count = 1U;
	error = media_h264sw_encoder_ops.open(&config, &state);
	if (error != 0) {
		printf("level %ux%u: open error %d\n", width, height, error);
		exit(2);
	}

	/* level_idc follows the start code, the NAL header, profile_idc and the constraint flags. */
	error = media_h264sw_encoder_ops.parameter_sets(state, &sets, &size);
	if (error != 0 || size < 8U) {
		printf("level %ux%u: no parameter sets\n", width, height);
		test_failures++;
	} else if (sets[7] != expected) {
		printf("level %ux%u@%u: %u, not %u\n", width, height, rate, sets[7], expected);
		test_failures++;
	}

	/* The encoder goes. */
	media_h264sw_encoder_ops.close(state);
}

/*
 * A window over a page of text that scrolls: white paper, with lines of
 * letters 14 rows high every 32, from column 160 to right, and grey chroma.
 */
static void
test_window(
	uint8_t *luma,
	uint8_t *chroma,
	unsigned scroll,
	unsigned right)
{
	unsigned x;
	unsigned y;
	unsigned row;

	/* The paper, and the letters of each line. */
	for (y = 0U; y < TEST_RATED_HEIGHT; y++) {
		row = y + scroll;
		for (x = 0U; x < TEST_RATED_WIDTH; x++) {
			luma[y * TEST_RATED_WIDTH + x] = 235U;
			if (x >= 160U && x < right && row % 32U < 14U)
				luma[y * TEST_RATED_WIDTH + x] = test_text_pixel(x, row / 32U * 20U + row % 32U);
		}
	}
	memset(chroma, 128, (size_t)TEST_RATED_WIDTH * TEST_RATED_HEIGHT / 2U);
}

/*
 * The picture number frame of the stream under VBR: the page scrolling by 8
 * rows a picture, the page stopped where it was, the moving pattern in a box
 * over it, the page scrolling again a second apart, and a narrower page at
 * the halved rates.
 */
static void
test_rated_picture(
	uint8_t *luma,
	uint8_t *chroma,
	unsigned frame)
{
	unsigned stopped;
	unsigned halved;
	unsigned x;
	unsigned y;

	/* The page scrolls, then stops. */
	stopped = (TEST_RATED_SCROLL - 1U) * 8U;
	if (frame < TEST_RATED_SCROLL) {
		test_window(luma, chroma, frame * 8U, TEST_RATED_TEXT);
		return;
	}
	if (frame < TEST_RATED_SCROLL + TEST_RATED_STILL) {
		test_window(luma, chroma, stopped, TEST_RATED_TEXT);
		return;
	}

	/* The moving pattern, its luma, in a box over the stopped page. */
	if (frame < TEST_RATED_SCROLL + TEST_RATED_STILL + TEST_RATED_PATTERN) {
		test_window(luma, chroma, stopped, TEST_RATED_TEXT);
		for (y = TEST_RATED_BOX_TOP; y < TEST_RATED_BOX_TOP + TEST_RATED_BOX_HEIGHT; y++) {
			for (x = TEST_RATED_BOX_LEFT; x < TEST_RATED_BOX_LEFT + TEST_RATED_BOX_WIDTH; x++)
				luma[y * TEST_RATED_WIDTH + x] = (uint8_t)(16U + ((x * 3U + frame * 5U) ^ (y * 2U + frame * 3U)) % 200U);
		}
		return;
	}

	/* The page again, from where it is, narrower once the rates are halved. */
	halved = TEST_RATED_FRAMES - TEST_RATED_HALVED;
	if (frame < halved) {
		test_window(luma, chroma, frame * 8U, TEST_RATED_TEXT);
		return;
	}
	test_window(luma, chroma, frame * 8U, TEST_RATED_NARROW);
}

/*
 * Opens the back end's encoder of the streams under VBR, with threads threads:
 * the rated size and rates, BT.709 in limited range.
 */
static void *
test_rated_open(
	unsigned threads)
{
	struct media_encoder_config config;
	void *state;
	int error;

	/* The stream. */
	memset(&config, 0, sizeof(config));
	config.codec = MEDIA_CODEC_H264;
	config.width = TEST_RATED_WIDTH;
	config.height = TEST_RATED_HEIGHT;
	config.rate_num = 30U;
	config.rate_den = 1U;
	config.rate_control = MEDIA_ENCODER_RATE_VBR;
	config.bitrate = TEST_RATED_BITRATE;
	config.max_bitrate = TEST_RATED_PEAK;
	config.input = MEDIA_ENCODER_INPUT_NV12;
	config.colour_description = 1;
	config.primaries = 1U;
	config.transfer = 1U;
	config.matrix = 1U;
	config.thread_count = threads;
	error = media_h264sw_encoder_ops.open(&config, &state);
	if (error != 0) {
		printf("rated: open error %d\n", error);
		exit(2);
	}

	/* Succeeded: the encoder. */
	return state;
}

/*
 * Encodes ten seconds of a moving pattern over the whole picture, which takes
 * more than the rates hold, then the pattern stopped where it was, and checks
 * that every macroblock is soon written at quantizer 26 or finer.
 */
static int
test_recover(
	unsigned threads)
{
	struct media_encoder_picture picture;
	struct media_encoded packet;
	const struct h264sw_enc *encoder;
	uint8_t *luma;
	uint8_t *chroma;
	void *state;
	size_t index;
	size_t macroblocks;
	uint64_t bits;
	int64_t time_us;
	uint32_t coarse;
	unsigned settled;
	unsigned still;
	unsigned frame;
	int error;

	/* The pictures and the encoder. */
	luma = malloc((size_t)TEST_RATED_WIDTH * TEST_RATED_HEIGHT);
	chroma = malloc((size_t)TEST_RATED_WIDTH * TEST_RATED_HEIGHT / 2U);
	if (luma == NULL || chroma == NULL)
		exit(2);
	state = test_rated_open(threads);
	encoder = state;
	macroblocks = (size_t)encoder->mb_w * encoder->mb_h;

	/* The moving pattern, then its last picture again and again. */
	bits = 0U;
	settled = 0U;
	time_us = 0;
	for (frame = 0U; frame < TEST_RECOVER_PATTERN + TEST_RECOVER_STILL; frame++) {
		time_us += TEST_RATED_PERIOD;
		if (frame < TEST_RECOVER_PATTERN)
			test_picture(luma, chroma, TEST_RATED_WIDTH, TEST_RATED_HEIGHT, TEST_PATTERN, frame);
		memset(&picture, 0, sizeof(picture));
		picture.plane[0] = luma;
		picture.plane[1] = chroma;
		picture.stride[0] = TEST_RATED_WIDTH;
		picture.stride[1] = TEST_RATED_WIDTH;
		error = media_h264sw_encoder_ops.send(state, &picture, time_us, 0U);
		if (error == 0)
			error = media_h264sw_encoder_ops.receive(state, 0U, &packet);
		if (error != 0) {
			printf("recover picture %u: error %d\n", frame, error);
			test_failures++;
			break;
		}
		if (frame < TEST_RECOVER_PATTERN) {
			bits += (uint64_t)packet.size * 8U;
			continue;
		}

		/* How many macroblocks are still coarse. */
		coarse = 0U;
		for (index = 0U; index < macroblocks; index++) {
			if (encoder->coded_qp[index] > TEST_RATED_FINE)
				coarse++;
		}
		still = frame - TEST_RECOVER_PATTERN + 1U;
		if (coarse == 0U && settled == 0U)
			settled = still;
		if (still % 5U == 0U || still == 1U)
			printf("recover still picture %u: quantizer %u, %u coarse macroblocks, %zu bytes\n", still, encoder->qp,
			       coarse, packet.size);
	}

	/* The pattern must have taken more than the ten seconds' limit, or the check says nothing. */
	printf("recover: the pattern took %llu bits in ten seconds, every macroblock fine from still picture %u\n",
	       (unsigned long long)bits, settled);
	if (bits <= (uint64_t)TEST_RATED_BITRATE * 11U) {
		printf("recover: the pattern fits the rates\n");
		test_failures++;
	}
	if (settled == 0U) {
		printf("recover: macroblocks coarser than %u after %u pictures\n", TEST_RATED_FINE, TEST_RECOVER_STILL);
		test_failures++;
	}

	/* The encoder and the pictures go. */
	media_h264sw_encoder_ops.close(state);
	free(luma);
	free(chroma);

	/* The result. */
	if (test_failures != 0U) {
		printf("%u failures\n", test_failures);
		return 1;
	}

	/* Succeeded: the quality came back. */
	return 0;
}

/* Encodes the pictures under VBR into rated.h264 and checks their bits and quantizers. */
static int
test_rated(
	const char *directory,
	unsigned threads)
{
	static size_t bytes[TEST_RATED_FRAMES];
	static int64_t times[TEST_RATED_FRAMES];
	static uint32_t quantizers[TEST_RATED_FRAMES];
	struct media_encoder_picture picture;
	struct media_encoded packet;
	const struct h264sw_enc *encoder;
	const uint8_t *sets;
	char path[1024];
	uint8_t *luma;
	uint8_t *chroma;
	FILE *stream;
	void *state;
	size_t size;
	size_t index;
	size_t macroblocks;
	int64_t time_us;
	uint32_t coarse;
	unsigned halved;
	unsigned settled;
	unsigned still;
	unsigned frame;
	int error;

	/* The pictures and the stream's file. */
	luma = malloc((size_t)TEST_RATED_WIDTH * TEST_RATED_HEIGHT);
	chroma = malloc((size_t)TEST_RATED_WIDTH * TEST_RATED_HEIGHT / 2U);
	if (luma == NULL || chroma == NULL)
		exit(2);
	snprintf(path, sizeof(path), "%s/rated.h264", directory);
	stream = fopen(path, "wb");
	if (stream == NULL) {
		perror(path);
		exit(2);
	}

	/* The back end's encoder, so that its quantizers can be read. */
	state = test_rated_open(threads);
	encoder = state;
	error = media_h264sw_encoder_ops.parameter_sets(state, &sets, &size);
	if (error != 0) {
		printf("rated: parameter sets error %d\n", error);
		exit(2);
	}
	fwrite(sets, 1, size, stream);

	/* Each picture at its time, the rates halved before the last part. */
	macroblocks = (size_t)encoder->mb_w * encoder->mb_h;
	halved = TEST_RATED_FRAMES - TEST_RATED_HALVED;
	settled = 0U;
	time_us = 0;
	for (frame = 0U; frame < TEST_RATED_FRAMES; frame++) {
		if (frame == halved) {
			error = media_h264sw_encoder_ops.set_rate(state, TEST_RATED_BITRATE / 2U, TEST_RATED_PEAK / 2U);
			if (error != 0) {
				printf("rated: set_rate error %d\n", error);
				test_failures++;
			}
		}
		if (frame >= halved - TEST_RATED_SLOW && frame < halved)
			time_us += 1000000;
		else
			time_us += TEST_RATED_PERIOD;
		test_rated_picture(luma, chroma, frame);
		memset(&picture, 0, sizeof(picture));
		picture.plane[0] = luma;
		picture.plane[1] = chroma;
		picture.stride[0] = TEST_RATED_WIDTH;
		picture.stride[1] = TEST_RATED_WIDTH;
		error = media_h264sw_encoder_ops.send(state, &picture, time_us, 0U);
		if (error == 0)
			error = media_h264sw_encoder_ops.receive(state, 0U, &packet);
		if (error != 0) {
			printf("rated picture %u: error %d\n", frame, error);
			test_failures++;
			break;
		}
		fwrite(packet.data, 1, packet.size, stream);
		bytes[frame] = packet.size;
		times[frame] = time_us;
		quantizers[frame] = encoder->qp;

		/* While the page is stopped, the first picture after which every macroblock is fine. */
		if (frame < TEST_RATED_SCROLL || frame >= TEST_RATED_SCROLL + TEST_RATED_STILL)
			continue;
		coarse = 0U;
		for (index = 0U; index < macroblocks; index++) {
			if (encoder->coded_qp[index] > TEST_RATED_FINE)
				coarse++;
		}
		still = frame - TEST_RATED_SCROLL + 1U;
		if (coarse == 0U && settled == 0U)
			settled = still;
		if (still <= TEST_RATED_SETTLED || still % 10U == 0U)
			printf("rated still picture %u: quantizer %u, %u coarse macroblocks, %zu bytes\n", still, encoder->qp,
			       coarse, packet.size);
		if (still >= TEST_RATED_SETTLED && coarse != 0U) {
			printf("rated still picture %u: %u macroblocks coarser than %u\n", still, coarse, TEST_RATED_FINE);
			test_failures++;
		}
	}
	if (settled != 0U)
		printf("rated: every macroblock is fine from still picture %u\n", settled);

	/* The bits of each second and of every ten. */
	if (frame == TEST_RATED_FRAMES)
		test_seconds(bytes, times, quantizers, halved);

	/* The encoder, the file and the pictures go. */
	media_h264sw_encoder_ops.close(state);
	fclose(stream);
	free(luma);
	free(chroma);

	/* The result. */
	if (test_failures != 0U) {
		printf("%u failures\n", test_failures);
		return 1;
	}

	/* Succeeded: the rates are kept. */
	return 0;
}

/*
 * Checks every second (at most 1.3 times the peak, the first picture, a key
 * one, left out) and every ten seconds (at most 1.1 times the average) of the stream, both
 * before the rates are halved and from two seconds after, and prints the bits
 * and the mean quantizer of each second.
 */
static void
test_seconds(
	const size_t *bytes,
	const int64_t *times,
	const uint32_t *quantizers,
	unsigned halved)
{
	uint64_t bits;
	uint64_t peak;
	uint64_t average;
	uint64_t most_second[2];
	uint64_t most_ten[2];
	uint64_t quantizer;
	int64_t span;
	int64_t change;
	int64_t end;
	int64_t second;
	unsigned first;
	unsigned frame;
	unsigned count;
	unsigned part;

	/* The most bits of a second and of ten that start in each part, the windows of the first part ending in it. */
	change = times[halved];
	memset(most_second, 0, sizeof(most_second));
	memset(most_ten, 0, sizeof(most_ten));
	for (first = 0U; first < TEST_RATED_FRAMES; first++) {
		part = 0U;
		if (first >= halved)
			part = 1U;
		if (part == 1U && times[first] < change + TEST_RATED_HALVED_LATE)
			continue;
		for (span = 1000000; span <= 10000000; span *= 10) {
			end = times[first] + span;
			if (end > times[TEST_RATED_FRAMES - 1U] + TEST_RATED_PERIOD)
				continue;
			if (part == 0U && end > change)
				continue;
			bits = 0U;
			for (frame = first; frame < TEST_RATED_FRAMES && times[frame] < end; frame++) {
				if (frame != 0U)
					bits += (uint64_t)bytes[frame] * 8U;
			}
			if (span == 1000000 && bits > most_second[part])
				most_second[part] = bits;
			if (span == 10000000 && bits > most_ten[part])
				most_ten[part] = bits;
		}
	}

	/* Against the rates of each part. */
	for (part = 0U; part < 2U; part++) {
		peak = TEST_RATED_PEAK;
		average = TEST_RATED_BITRATE;
		if (part == 1U) {
			peak /= 2U;
			average /= 2U;
		}
		printf("rated %s: at most %llu bits in a second (limit %llu), %llu in ten (limit %llu)\n",
		       part == 0U ? "before halving" : "after halving", (unsigned long long)most_second[part],
		       (unsigned long long)(peak * 13U / 10U), (unsigned long long)most_ten[part],
		       (unsigned long long)(average * 11U));
		if (most_second[part] > peak * 13U / 10U || most_ten[part] > average * 11U) {
			printf("rated: the rates are not kept\n");
			test_failures++;
		}
		if (most_ten[part] == 0U) {
			printf("rated: no ten seconds to check\n");
			test_failures++;
		}
	}

	/* Each second's bits and mean quantizer. */
	frame = 0U;
	for (second = 0; frame < TEST_RATED_FRAMES; second++) {
		bits = 0U;
		quantizer = 0U;
		count = 0U;
		for (; frame < TEST_RATED_FRAMES && times[frame] < (second + 1) * 1000000; frame++) {
			bits += (uint64_t)bytes[frame] * 8U;
			quantizer += quantizers[frame];
			count++;
		}
		if (count == 0U)
			continue;
		printf("rated second %2lld: %8llu bit/s, %2u pictures, mean quantizer %.1f\n", (long long)second,
		       (unsigned long long)bits, count, (double)quantizer / count);
	}
}

/* Compares the stopped page as decoded with the one sent. */
static int
test_rated_check(
	const char *directory)
{
	char path[1024];
	uint8_t *sent;
	uint8_t *chroma;
	uint8_t *decoded;
	FILE *file;
	size_t size;
	size_t got;
	double psnr;

	/* The page as it was sent, and as decoded. */
	size = (size_t)TEST_RATED_WIDTH * TEST_RATED_HEIGHT;
	sent = malloc(size);
	chroma = malloc(size / 2U);
	decoded = malloc(size);
	if (sent == NULL || chroma == NULL || decoded == NULL)
		exit(2);
	test_rated_picture(sent, chroma, TEST_RATED_SCROLL + TEST_RATED_STILL - 1U);
	snprintf(path, sizeof(path), "%s/still.dec.yuv", directory);
	file = fopen(path, "rb");
	if (file == NULL) {
		perror(path);
		exit(2);
	}
	got = fread(decoded, 1, size, file);
	fclose(file);

	/* Its luma, the first plane of the picture. */
	psnr = 0.0;
	if (got == size)
		psnr = test_psnr(sent, decoded, size);
	printf("rated: the stopped page's luma PSNR %.2f dB\n", psnr);
	free(sent);
	free(chroma);
	free(decoded);
	if (psnr < TEST_RATED_PSNR)
		return 1;

	/* Succeeded: the stopped page is clear. */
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
