/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the band shapes and the synthesis of the CELT layer
 * (tests/opus-celt-host-test.sh): the inverse MDCT against its plain formula,
 * the costs of the codebooks and the angle's gains against values computed
 * from the specification, the public test vectors that are CELT only (the
 * final range of every packet and the sound against the reference), and
 * damaged frames.  The synthesis and the band shapes are included as source,
 * so that their parts can be reached.  OPUS_VECTORS names a directory of the
 * public test vectors; without it the vectors are skipped.
 */

#include "userland/desktop/libmedia/opus/opus-celt-bands.c"
#include "userland/desktop/libmedia/opus/opus-celt-synth.c"

#include "userland/desktop/libmedia/opus/opus-celt.h"
#include "userland/desktop/libmedia/opus/opus-packet.h"

#include "opus-vector.h"

#include <stdio.h>
#include <stdlib.h>
#include <time.h>

/* The largest difference of the fast transform from the plain formula. */
#define TEST_TRANSFORM_ERROR	1.0e-5

/* The least value of the comparison of a vector with its reference. */
#define TEST_QUALITY		90.0

/* The damaged frames tried, the most bytes of one, and the most samples of a frame. */
#define TEST_DAMAGED		2000U
#define TEST_BYTES		1275U
#define TEST_SAMPLES		960U

/* The packets of a span whose signal to noise ratio is shown when a vector fails. */
#define TEST_SPAN		50U

/* A row of the table of the codebooks' costs: the costs of codes 1 to 5 (0 where the codebook does not fit), the largest code and its cost. */
struct test_costs {
	unsigned bins;
	int cost[5];
	unsigned largest;
	int largest_cost;
};

/* The checks made and the failures. */
static unsigned long test_checks;
static unsigned long test_failures;

static void test_check(int ok, const char *what, unsigned long at);
static double test_uniform(uint32_t *seed);
static void test_transform(void);
static void test_tables(void);
static void test_vector(const char *directory, unsigned number);
static void test_snr(const short *reference, const short *mine, size_t frames);
static void test_damaged(void);
static double test_seconds(void);

int
main(void)
{
	const char *directory;

	/* The fast inverse transform is the plain one. */
	test_transform();

	/* The numbers that decide what is read next. */
	test_tables();

	/* The public vectors that are CELT only. */
	directory = getenv("OPUS_VECTORS");
	if (directory == NULL) {
		printf("vectors: skipped\n");
	} else {
		test_vector(directory, 1U);
		test_vector(directory, 7U);
		test_vector(directory, 11U);
	}

	/* Damaged frames end and give finite samples. */
	test_damaged();

	/* The result of the run. */
	if (test_failures != 0UL) {
		printf("opus-celt-host-test: FAIL (%lu of %lu checks)\n", test_failures, test_checks);
		return 1;
	}

	/* Every check held. */
	printf("opus-celt-host-test: PASS (%lu checks)\n", test_checks);

	/* Succeeded: the test passed. */
	return 0;
}

/* Counts a check, and shows the first few that fail. */
static void
test_check(
	int ok,
	const char *what,
	unsigned long at)
{
	test_checks++;
	if (ok)
		return;

	/* Counts it and reports the first ones. */
	test_failures++;
	if (test_failures <= 20UL)
		printf("failed: %s at %lu\n", what, at);
}

/* Gives the next number of a fixed sequence, from -1 to 1. */
static double
test_uniform(
	uint32_t *seed)
{
	*seed = *seed * 1103515245U + 12345U;

	/* A value between -1 and 1. */
	return (double)(*seed >> 16) / 32767.5 - 1.0;
}

/*
 * Compares the kept, windowed part of each length's inverse transform with the
 * sum of cosines that defines it.
 */
static void
test_transform(void)
{
	static float coefficients[MEDIA_OPUS_CELT_LONG];
	static struct media_opus_celt_workspace work;
	double plain;
	double window;
	double difference;
	double largest;
	double phase;
	uint32_t seed;
	unsigned length;
	unsigned shift;
	unsigned first;
	unsigned time;
	unsigned index;
	unsigned bin;
	int error;

	/* The tables the transform needs. */
	error = media_opus_celt_synth_prepare();
	test_check(error == 0, "synth tables", 0);

	/* The same coefficients every run. */
	seed = 7U;
	for (shift = 0; shift < 4U; shift++) {
		length = MEDIA_OPUS_CELT_OVERLAP << shift;
		for (bin = 0; bin < length; bin++)
			coefficients[bin] = (float)(test_uniform(&seed) / 16.0);

		/* The transform under test. */
		opus_celt_inverse(&work, coefficients, 1U, length);

		/* y[t] = sum of X[k] cos(pi/n (t + 1/2 + n/2) (k + 1/2)), windowed. */
		first = (length - MEDIA_OPUS_CELT_OVERLAP) / 2U;
		largest = 0.0;
		for (index = 0; index < length + MEDIA_OPUS_CELT_OVERLAP; index++) {
			time = first + index;
			plain = 0.0;
			for (bin = 0; bin < length; bin++) {
				phase = OPUS_CELT_PI / (double)length * ((double)time + 0.5 + (double)length / 2.0) * ((double)bin + 0.5);
				plain += (double)coefficients[bin] * cos(phase);
			}

			/* The window: one between the overlap's rise and its fall. */
			window = 1.0;
			if (index < MEDIA_OPUS_CELT_OVERLAP) {
				phase = sin(OPUS_CELT_PI * ((double)index + 0.5) / 240.0);
				window = sin(OPUS_CELT_PI / 2.0 * phase * phase);
			} else if (index >= length) {
				phase = sin(OPUS_CELT_PI * ((double)(119U - (index - length)) + 0.5) / 240.0);
				window = sin(OPUS_CELT_PI / 2.0 * phase * phase);
			}

			/* The largest difference over the segment. */
			difference = fabs(plain * window - (double)work.segment[index]);
			if (difference > largest)
				largest = difference;
		}

		/* The transform has to agree with the sum. */
		printf("inverse transform of %u: largest difference %g\n", length, largest);
		test_check(largest <= TEST_TRANSFORM_ERROR, "inverse transform", shift);
	}
}

/* The costs of the codebooks and the gains of two angles. */
static void
test_tables(void)
{
	static const struct test_costs rows[] = {
		{ 2U, { 16, 24, 29, 32, 35 }, 40U, 72 },
		{ 3U, { 21, 34, 42, 49, 54 }, 40U, 129 },
		{ 4U, { 24, 40, 52, 61, 68 }, 40U, 180 },
		{ 6U, { 29, 50, 66, 79, 90 }, 35U, 252 },
		{ 8U, { 32, 56, 76, 92, 106 }, 25U, 256 },
		{ 9U, { 34, 59, 80, 98, 113 }, 21U, 252 },
		{ 11U, { 36, 64, 87, 107, 124 }, 17U, 251 },
		{ 12U, { 37, 66, 90, 111, 129 }, 16U, 251 },
		{ 16U, { 40, 72, 100, 124, 145 }, 12U, 254 },
		{ 18U, { 42, 75, 104, 129, 152 }, 11U, 256 },
		{ 22U, { 44, 80, 111, 139, 164 }, 9U, 247 },
		{ 24U, { 45, 82, 114, 143, 169 }, 9U, 256 },
		{ 32U, { 48, 88, 124, 156, 185 }, 7U, 238 },
		{ 36U, { 50, 91, 128, 161, 192 }, 7U, 248 },
		{ 44U, { 52, 96, 135, 171, 204 }, 6U, 235 },
		{ 48U, { 53, 98, 138, 175, 209 }, 6U, 241 },
		{ 64U, { 56, 104, 148, 188, 225 }, 5U, 225 },
		{ 72U, { 58, 107, 152, 193, 232 }, 5U, 232 },
		{ 88U, { 60, 112, 159, 203, 244 }, 5U, 244 },
		{ 96U, { 61, 114, 162, 207, 249 }, 5U, 249 },
		{ 144U, { 66, 123, 176, 225, 0 }, 4U, 225 },
		{ 176U, { 68, 128, 183, 235, 0 }, 4U, 235 },
	};
	const struct test_costs *row;
	unsigned at;
	unsigned code;
	unsigned bins;
	int cost;
	int error;
	int32_t cosine;
	int32_t sine;
	int32_t ratio;

	/* The codebook tables. */
	error = media_opus_celt_bands_prepare();
	test_check(error == 0, "codebook tables", 0);

	/* Each row of the reference's costs. */
	for (at = 0; at < sizeof(rows) / sizeof(rows[0]); at++) {
		row = &rows[at];
		bins = row->bins;
		for (code = 1; code <= 5U; code++) {
			cost = opus_celt_costs[bins][code];
			if (row->cost[code - 1U] == 0) {
				test_check(code > opus_celt_largest[bins], "code past the codebook", bins);
			} else {
				test_check(cost == row->cost[code - 1U], "cost", bins);
			}
		}

		/* The largest code and its cost. */
		test_check(opus_celt_largest[bins] == row->largest, "largest code", bins);
		test_check(opus_celt_costs[bins][row->largest] == row->largest_cost, "largest cost", bins);
	}

	/* The one code whose cost is one more than its codebook's size says. */
	test_check(opus_celt_costs[11][9] == 178, "cost of 11 bins, code 9", 0);

	/* A larger code never costs less, which the choice of a code relies on. */
	for (bins = 2; bins <= MEDIA_OPUS_CELT_BINS; bins++) {
		for (code = 1; code <= opus_celt_largest[bins]; code++)
			test_check(opus_celt_costs[bins][code] >= opus_celt_costs[bins][code - 1U], "costs in order", bins);
	}

	/* The gains of one angle, and the ratio of their logarithms. */
	cosine = opus_celt_cosine(4096);
	sine = opus_celt_cosine(16384 - 4096);
	ratio = opus_celt_log_ratio(sine, cosine);
	test_check(cosine == 30274, "cosine of 4096", (unsigned long)cosine);
	test_check(sine == 12540, "sine of 4096", (unsigned long)sine);
	test_check(ratio == -2611, "log ratio of 4096", (unsigned long)-ratio);
	cosine = opus_celt_cosine(8192);
	sine = opus_celt_cosine(16384 - 8192);
	test_check(cosine == 23171, "cosine of 8192", (unsigned long)cosine);
	test_check(sine == 23171, "sine of 8192", (unsigned long)sine);
}

/*
 * Decodes a CELT-only vector: every packet's final range against the file's,
 * the sound against the reference.
 */
static void
test_vector(
	const char *directory,
	unsigned number)
{
	static const unsigned ends[5] = { 13U, 17U, 17U, 19U, 21U };
	static float out[2U * TEST_SAMPLES];
	struct opus_vector vector;
	struct media_opus_packet packet;
	struct media_opus_celt *celt;
	struct media_opus_range coder;
	const unsigned char *data;
	short *mine;
	double quality;
	double began;
	double spent;
	double microseconds;
	double sample;
	size_t size;
	size_t at;
	size_t index;
	uint32_t range;
	unsigned long packets;
	unsigned long frames;
	unsigned long mismatches;
	unsigned long other_modes;
	unsigned long short_frames;
	unsigned frame;
	unsigned shift;
	unsigned samples;
	int error;
	int found;

	/* The vector's files. */
	error = opus_vector_open(&vector, directory, number);
	test_check(error == 0, "vector files", number);
	if (error != 0)
		return;

	/* The decoder under test. */
	error = media_opus_celt_create(&celt);
	test_check(error == 0, "decoder", number);
	mine = calloc(vector.frames, 2U * sizeof(mine[0]));
	if (error != 0 || mine == NULL) {
		opus_vector_close(&vector);
		free(mine);
		return;
	}

	/* Nothing is decoded yet. */
	packets = 0;
	frames = 0;
	mismatches = 0;
	other_modes = 0;
	short_frames = 0;
	at = 0;
	spent = 0.0;
	for (;;) {
		found = opus_vector_next(&vector, &data, &size, &range);
		if (found == 0)
			break;

		/* What the packet holds; only CELT packets are decoded here. */
		error = media_opus_packet_read(data, size, &packet);
		if (error != 0 || packet.mode != MEDIA_OPUS_CELT) {
			other_modes++;
			packets++;
			continue;
		}

		/* The frame's size as a shift of 120 samples. */
		samples = packet.samples;
		for (shift = 0; (120U << shift) < samples; shift++)
			continue;

		/* A fresh coder for the packet. */
		memset(&coder, 0, sizeof(coder));
		for (frame = 0; frame < packet.count; frame++) {
			began = test_seconds();
			if (packet.length[frame] <= 1U) {
				short_frames++;
				media_opus_celt_silence(celt, shift, out);
			} else {
				media_opus_range_start(&coder, data + packet.offset[frame], packet.length[frame]);
				media_opus_celt_decode(celt, &coder, packet.length[frame], shift, packet.channels,
						       0U, ends[packet.bandwidth], out);
			}

			/* The time the frame took. */
			spent += test_seconds() - began;
			frames++;

			/* The frame's samples as 16 bits, rounded and held in range. */
			for (index = 0; index < 2U * samples && at < 2U * vector.frames; index++) {
				sample = (double)out[index] * 32768.0;
				sample = floor(sample + 0.5);
				if (sample > 32767.0)
					sample = 32767.0;

				/* And held above the least. */
				if (sample < -32768.0)
					sample = -32768.0;

				/* The sample of the frame. */
				mine[at] = (short)sample;
				at++;
			}
		}

		/* The packet's final range has to be the reference's. */
		if (coder.range != range) {
			mismatches++;
			if (mismatches == 1UL) {
				printf("vector %02u: first range mismatch at packet %lu (shift %u, %u channels, end %u, %u frames)\n",
				       number, packets, shift, packet.channels, ends[packet.bandwidth], packet.count);
			}
		}

		/* The next packet. */
		packets++;
	}

	/* The quality of the whole sound. */
	quality = opus_vector_quality(vector.reference, mine, vector.frames);

	/* The time a frame took, in microseconds. */
	microseconds = 0.0;
	if (frames != 0UL)
		microseconds = spent * 1.0e6 / (double)frames;

	/* Reports the vector's counts, quality and speed. */
	printf("vector %02u: %lu packets, %lu frames, %lu range mismatches, %lu not CELT, %lu short, %zu of %zu samples, quality %.2f, %.1f us a frame\n",
	       number, packets, frames, mismatches, other_modes, short_frames, at / 2U, vector.frames, quality,
	       microseconds);
	test_check(mismatches == 0UL, "final range", number);
	test_check(other_modes == 0UL, "CELT only", number);
	test_check(at == 2U * vector.frames, "length of the sound", number);
	test_check(quality >= TEST_QUALITY, "quality", number);
	if (quality < TEST_QUALITY)
		test_snr(vector.reference, mine, vector.frames);

	/* Done with the vector. */
	media_opus_celt_free(celt);
	free(mine);
	opus_vector_close(&vector);
}

/* Shows the signal to noise ratio of each span of 20 ms units, to find where the sound goes wrong. */
static void
test_snr(
	const short *reference,
	const short *mine,
	size_t frames)
{
	double signal;
	double noise;
	double difference;
	size_t index;
	size_t span;

	/* A span of the samples. */
	span = (size_t)TEST_SPAN * 2U * TEST_SAMPLES;
	signal = 0.0;
	noise = 0.0;
	for (index = 0; index < 2U * frames; index++) {
		difference = (double)reference[index] - (double)mine[index];
		signal += (double)reference[index] * (double)reference[index];
		noise += difference * difference;
		if ((index + 1U) % span == 0U) {
			printf("  span %zu: %.1f dB\n", index / span, 10.0 * log10((signal + 1.0) / (noise + 1.0)));
			signal = 0.0;
			noise = 0.0;
		}
	}
}

/* Random bytes as frames of every length, channel count and band range, one stream. */
static void
test_damaged(void)
{
	static const unsigned ends[4] = { 13U, 17U, 19U, 21U };
	static unsigned char bytes[TEST_BYTES];
	static float out[2U * TEST_SAMPLES];
	struct media_opus_celt *celt;
	struct media_opus_range coder;
	uint32_t seed;
	unsigned at;
	unsigned size;
	unsigned shift;
	unsigned channels;
	unsigned start;
	unsigned end;
	unsigned index;
	unsigned bad;
	int finite;
	int error;

	/* The decoder under test. */
	error = media_opus_celt_create(&celt);
	test_check(error == 0, "decoder", 0);
	if (error != 0)
		return;

	/* The same damaged frames every run. */
	seed = 3U;
	for (at = 0; at < TEST_DAMAGED; at++) {
		size = 2U + (unsigned)((test_uniform(&seed) + 1.0) * 600.0) % (TEST_BYTES - 2U);
		if ((at & 3U) == 0U)
			size = (unsigned)((test_uniform(&seed) + 1.0) * 20.0);

		/* The bytes. */
		for (index = 0; index < size; index++) {
			seed = seed * 1103515245U + 12345U;
			bytes[index] = (unsigned char)(seed >> 16);
		}

		/* The frame's shape. */
		seed = seed * 1103515245U + 12345U;
		shift = (seed >> 16) % 4U;
		channels = 1U + (seed >> 18) % 2U;
		start = 0;
		end = ends[(seed >> 20) % 4U];
		if ((at & 1U) != 0U) {
			start = 17U;
			end = ends[2U + (seed >> 22) % 2U];
		}

		/* Decodes it: the samples have to stay finite. */
		media_opus_range_start(&coder, bytes, size);
		media_opus_celt_decode(celt, &coder, size, shift, channels, start, end, out);
		bad = 0;
		for (index = 0; index < 2U * (MEDIA_OPUS_CELT_OVERLAP << shift); index++) {
			finite = isfinite(out[index]);
			if (!finite)
				bad = 1;
		}

		/* No sample left the finite range. */
		test_check(bad == 0U, "finite samples", at);

		/* A silent frame now and then. */
		if (at % 97U == 0U)
			media_opus_celt_silence(celt, shift, out);
	}

	/* Done with the decoder. */
	media_opus_celt_free(celt);
}

/* Gives the time of a clock that only goes forward. */
static double
test_seconds(void)
{
	struct timespec now;

	/* A clock that only goes forward. */
	clock_gettime(CLOCK_MONOTONIC, &now);

	/* Seconds. */
	return (double)now.tv_sec + 1.0e-9 * (double)now.tv_nsec;
}
