/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the sound of SILK in the Opus decoder (tests/opus-silk-host-test.sh):
 * the synthesis filters against values worked out by hand, the conversion to
 * 48 kHz against its delay and level, the state from frame to frame, the sound
 * of the public test vectors against their decoded sound, without a shift in
 * time, and damaged input.
 */

#include "opus-vector.h"
#include "userland/desktop/libmedia/opus/opus-packet.h"
#include "userland/desktop/libmedia/opus/opus-silk.h"
#include "userland/desktop/libmedia/opus/opus-silk-private.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_PI			3.14159265358979323846

/* The most 48 kHz frames of one Opus frame of SILK (60 ms). */
#define TEST_FRAMES		2880U

/* The values that the resampler tests run over: 20 blocks of 20 ms. */
#define TEST_BLOCKS		20U
#define TEST_RATES		3U

/* The damaged inputs tried, and the longest of them. */
#define TEST_DAMAGED		2000U
#define TEST_BYTES		1275U

/*
 * The least quality of the sound against each of the vectors of SILK alone, 02,
 * 03 and 04.  The format passes a decoder at 0; this decoder's integer
 * arithmetic also gives every sample of their decoded sound.
 */
#define TEST_QUALITY_LEAST	99.9

/* The samples of time shift tried on each side when the sound is aligned. */
#define TEST_SHIFT		4

/* The checks made and the ones that failed. */
static unsigned long test_checks;
static unsigned long test_failures;

/* The state of the random numbers, the same on every run. */
static uint32_t test_seed = 20261231U;

static void test_check(int ok, const char *what, double got, double want);
static uint32_t test_random(void);
static void test_synthesis_unvoiced(void);
static void test_synthesis_filter(void);
static void test_synthesis_voiced(void);
static void test_synthesis_extreme(void);
static void test_resampler(void);
static void test_states(void);
static void test_decode_random(struct media_opus_silk *silk, unsigned rate, unsigned channels, unsigned milliseconds, float *stereo);
static void test_vector(const char *directory, unsigned number, double least);
static int test_shift(const short *reference, const short *mine, size_t frames);
static void test_damage(const char *directory);
static void test_damage_one(struct media_opus_silk *silk, const unsigned char *data, size_t size, unsigned rate, unsigned channels, unsigned milliseconds);
static unsigned test_rate(unsigned bandwidth);

/*
 * Runs every case.
 */
int
main(
	void)
{
	const char *directory;

	/* The cases made by hand. */
	test_synthesis_unvoiced();
	test_synthesis_filter();
	test_synthesis_voiced();
	test_synthesis_extreme();
	test_resampler();
	test_states();

	/* The vectors of SILK alone, when they are given. */
	directory = getenv("OPUS_VECTORS");
	if (directory == NULL) {
		printf("vectors: skipped\n");
	} else {
		test_vector(directory, 2, TEST_QUALITY_LEAST);
		test_vector(directory, 3, TEST_QUALITY_LEAST);
		test_vector(directory, 4, TEST_QUALITY_LEAST);
	}

	/* Damaged packets, with the vectors or without. */
	test_damage(directory);

	/* The verdict. */
	if (test_failures != 0) {
		printf("opus-silk-host-test: FAIL (%lu of %lu checks)\n", test_failures, test_checks);
		return 1;
	}

	/* Every check held. */
	printf("opus-silk-host-test: PASS (%lu checks)\n", test_checks);

	/* Succeeded: the test passed. */
	return 0;
}

/* Counts one check and says what failed (the first twenty times). */
static void
test_check(
	int ok,
	const char *what,
	double got,
	double want)
{
	test_checks++;
	if (ok != 0)
		return;

	/* Counts it and shows the first ones. */
	test_failures++;
	if (test_failures <= 20)
		printf("FAIL %s: %.10g, wanted %.10g\n", what, got, want);
}

/* A xorshift generator, so that every run reads the same streams. */
static uint32_t
test_random(
	void)
{
	test_seed ^= test_seed << 13;
	test_seed ^= test_seed >> 17;
	test_seed ^= test_seed << 5;

	/* The next of the sequence. */
	return test_seed;
}

/* An unvoiced frame with no LPC filter is the excitation times the gain, limited. */
static void
test_synthesis_unvoiced(
	void)
{
	static struct media_opus_silk_synthesis past;
	static struct media_opus_silk_frame frame;
	int16_t output[MEDIA_OPUS_SILK_SAMPLES];
	unsigned index;
	int exact;

	/* A gain of 2, and excitation of a quarter, then three quarters at sample 7. */
	memset(&past, 0, sizeof(past));
	memset(&frame, 0, sizeof(frame));
	frame.coded = 1;
	frame.subframes = 4;
	for (index = 0; index < 4U; index++)
		frame.gain[index] = 2 * 65536;

	/* A quarter everywhere. */
	for (index = 0; index < 160U; index++)
		frame.excitation[index] = 1 << 21;

	/* Three quarters at sample 7. */
	frame.excitation[7] = 3 << 21;
	media_opus_silk_synthesize(&past, 8000, &frame, output);

	/* Every other sample is half of a full step. */
	exact = 1;
	for (index = 0; index < 160U; index++) {
		if (index != 7U && output[index] != 16384)
			exact = 0;
	}

	/* The gain of 2 makes a quarter a half; sample 7 is held at the largest. */
	test_check(exact != 0, "unvoiced samples", output[0], 16384.0);
	test_check(output[7] == 32767, "unvoiced limit", output[7], 32767.0);
}

/*
 * A first-order filter of one half: an impulse of a half comes out as its
 * powers, in every subframe and into the next frame.
 */
static void
test_synthesis_filter(
	void)
{
	static struct media_opus_silk_synthesis past;
	static struct media_opus_silk_frame frame;
	int16_t output[MEDIA_OPUS_SILK_SAMPLES];
	double want;
	unsigned index;

	/* A frame of nothing but what is set here. */
	memset(&past, 0, sizeof(past));
	memset(&frame, 0, sizeof(frame));
	frame.coded = 1;
	frame.subframes = 2;
	frame.gain[0] = 65536;
	frame.gain[1] = 65536;
	frame.lpc[0][0] = 2048;
	frame.lpc[1][0] = 2048;
	frame.excitation[0] = 1 << 22;
	media_opus_silk_synthesize(&past, 8000, &frame, output);

	/* 2 subframes of 40 samples: the powers cross the subframe boundary. */
	for (index = 0; index < 80U; index++) {
		want = pow(0.5, (double)index + 1.0) * 32768.0;
		test_check(fabs(output[index] - want) <= 1.0, "filter powers", output[index], want);
	}

	/* The next frame of no excitation goes on from the last value. */
	frame.excitation[0] = 0;
	media_opus_silk_synthesize(&past, 8000, &frame, output);
	want = pow(0.5, 81.0) * 32768.0;
	test_check(fabs(output[0] - want) <= 1.0, "filter next frame", output[0], want);
}

/*
 * A voiced frame with no LPC filter, a lag of 16 and a middle tap of a half:
 * the impulse repeats every 16 samples at half the level, and the next frame
 * takes it from the past output with the LTP scaling.
 */
static void
test_synthesis_voiced(
	void)
{
	static struct media_opus_silk_synthesis past;
	static struct media_opus_silk_frame frame;
	int16_t output[MEDIA_OPUS_SILK_SAMPLES];
	double want;
	unsigned index;
	unsigned k;

	/* A frame of nothing but what is set here. */
	memset(&past, 0, sizeof(past));
	memset(&frame, 0, sizeof(frame));
	frame.coded = 1;
	frame.voiced = 1;
	frame.subframes = 4;
	for (k = 0; k < 4U; k++) {
		frame.gain[k] = 65536;
		frame.lag[k] = 16;
		frame.ltp[k][2] = 64;
	}

	/* One pulse at the start. */
	frame.ltp_scale = 8192;
	frame.excitation[0] = 1 << 22;
	media_opus_silk_synthesize(&past, 8000, &frame, output);

	/* Every 16th sample is half the one before; the others are 0. */
	for (index = 0; index < 160U; index++) {
		want = 0.0;
		if (index % 16U == 0U)
			want = pow(0.5, (double)(index / 16U) + 1.0) * 32768.0;

		/* The sample is an echo of the pulse, or nothing. */
		test_check(fabs(output[index] - want) <= 1.0, "pitch pulses", output[index], want);
	}

	/*
	 * The next frame has no excitation.  Its first subframe takes the past
	 * output times the scaling of a half, so sample 0 is half of half of
	 * the pulse at 144 (0.5 to the 10th): 0.5 to the 12th.
	 */
	frame.excitation[0] = 0;
	media_opus_silk_synthesize(&past, 8000, &frame, output);
	want = pow(0.5, 12.0) * 32768.0;
	test_check(fabs(output[0] - want) <= 1.0, "scaled rewhitening", output[0], want);
	want = pow(0.5, 13.0) * 32768.0;
	test_check(fabs(output[16] - want) <= 1.0, "pulse of the scaled past", output[16], want);

	/* The second subframe goes on with this frame's residual, unscaled. */
	want = pow(0.5, 15.0) * 32768.0;
	test_check(fabs(output[48] - want) <= 1.0, "unscaled subframe", output[48], want);
}

/*
 * Frames of the largest values there are, voiced and unvoiced, with a gain
 * that jumps between the least and the most from subframe to subframe: no
 * sum may overflow (the sanitizer stops the test at one that does).
 */
static void
test_synthesis_extreme(
	void)
{
	static struct media_opus_silk_synthesis past;
	static struct media_opus_silk_frame frame;
	static const unsigned rates[TEST_RATES] = { 8000, 12000, 16000 };
	int16_t output[MEDIA_OPUS_SILK_SAMPLES];
	unsigned which;
	unsigned round;
	unsigned k;
	unsigned n;
	unsigned step;

	/* The longest frame, from nothing. */
	memset(&past, 0, sizeof(past));
	memset(&frame, 0, sizeof(frame));
	frame.coded = 1;
	frame.subframes = 4;
	frame.ltp_scale = 15565;

	/* The largest excitations of both signs. */
	for (k = 0; k < MEDIA_OPUS_SILK_SAMPLES; k++) {
		frame.excitation[k] = INT32_MAX;
		if (k % 3U == 0U)
			frame.excitation[k] = INT32_MIN;
	}

	/* The largest coefficients, their signs in turn in the second filter. */
	for (k = 0; k < MEDIA_OPUS_SILK_ORDER_WIDE; k++) {
		frame.lpc[0][k] = 32767;

		/* The other sign on every other one. */
		frame.lpc[1][k] = 32767;
		if (k % 2U == 0U)
			frame.lpc[1][k] = -32767;
	}

	/* Each subframe's gain and pitch taps. */
	for (k = 0; k < MEDIA_OPUS_SILK_SUBFRAMES; k++) {
		step = 63U;
		if (k % 2U == 0U)
			step = 0U;

		/* The subframe's gain. */
		frame.gain[k] = media_opus_silk_gain(step);

		/* The largest taps. */
		for (n = 0; n < MEDIA_OPUS_SILK_TAPS; n++)
			frame.ltp[k][n] = 127;
	}

	/* Each rate, a few frames with its shortest and longest lag, voiced or not. */
	for (which = 0; which < TEST_RATES; which++) {
		memset(&past, 0, sizeof(past));
		for (round = 0; round < 8U; round++) {
			frame.voiced = 0;
			if (round % 4U != 3U)
				frame.voiced = 1;

			/* Interpolated in every other round. */
			frame.interpolated = 0;
			if (round % 2U != 0U)
				frame.interpolated = 1;

			/* The longest lag, or the shortest every third round. */
			for (k = 0; k < MEDIA_OPUS_SILK_SUBFRAMES; k++) {
				frame.lag[k] = (int)(rates[which] * 18U / 1000U);
				if (round % 3U == 0U)
					frame.lag[k] = (int)(rates[which] / 500U);
			}

			/* The synthesis has to take them. */
			media_opus_silk_synthesize(&past, rates[which], &frame, output);
		}

		/* The last gain is kept for the next frame. */
		test_check(past.gain == frame.gain[3], "extreme frames", past.gain, frame.gain[3]);
	}
}

/*
 * The conversion to 48 kHz keeps a full constant full, a tone of 1 kHz at its
 * level, and delays it by about what the format gives the rate.
 */
static void
test_resampler(
	void)
{
	static struct media_opus_silk_resampler resampler;
	static int16_t input[MEDIA_OPUS_SILK_SAMPLES];
	static float output[TEST_BLOCKS * 960U];
	static const unsigned rates[TEST_RATES] = { 8000, 12000, 16000 };
	static const double delays[TEST_RATES] = { 0.538, 0.692, 0.706 };
	double in_phase;
	double quadrature;
	double level;
	double decibel;
	double delay;
	double want;
	double angle;
	unsigned which;
	unsigned rate;
	unsigned samples;
	unsigned block;
	unsigned index;
	unsigned place;
	unsigned window;
	double least;
	double most;

	/* Each of the three rates. */
	for (which = 0; which < TEST_RATES; which++) {
		rate = rates[which];
		samples = rate / 50U;

		/* A constant of a full step, over the last blocks. */
		memset(&resampler, 0, sizeof(resampler));
		for (index = 0; index < samples; index++)
			input[index] = INT16_MAX;

		/* Resamples them, block after block. */
		for (block = 0; block < TEST_BLOCKS; block++)
			media_opus_silk_resample(&resampler, rate, input, samples, output + block * 960U, 1);

		/* The least and the most after the start. */
		least = 2.0;
		most = -2.0;
		for (index = 960U * 2U; index < 960U * TEST_BLOCKS; index++) {
			if (output[index] < least)
				least = output[index];

			/* And the most. */
			if (output[index] > most)
				most = output[index];
		}

		/* A constant keeps its level. */
		test_check(least >= 0.99 && most <= 1.01, "constant level", most, 1.0);

		/* A tone of 1 kHz at half of a full step. */
		memset(&resampler, 0, sizeof(resampler));
		place = 0;
		for (block = 0; block < TEST_BLOCKS; block++) {
			for (index = 0; index < samples; index++) {
				input[index] = (int16_t)lround(16384.0 * sin(2.0 * TEST_PI * 1000.0 * (double)place / (double)rate));
				place++;
			}

			/* Resamples the block. */
			media_opus_silk_resample(&resampler, rate, input, samples, output + block * 960U, 1);
		}

		/* Its sine and cosine parts over whole periods after the start. */
		in_phase = 0.0;
		quadrature = 0.0;
		window = 960U * (TEST_BLOCKS - 2U);
		for (index = 960U * 2U; index < 960U * TEST_BLOCKS; index++) {
			angle = 2.0 * TEST_PI * 1000.0 * (double)index / 48000.0;
			in_phase += output[index] * sin(angle);
			quadrature += output[index] * cos(angle);
		}

		/* The tone's level and delay. */
		level = 2.0 * sqrt(in_phase * in_phase + quadrature * quadrature) / (double)window / 0.5;
		decibel = 20.0 * log10(level);
		delay = atan2(-quadrature, in_phase) * 48000.0 / (2.0 * TEST_PI * 1000.0);
		if (delay < 0.0)
			delay += 48.0;

		/* The delay the format gives the rate, at 48 kHz. */
		want = delays[which] * 48.0;
		printf("resampler %u Hz: level %+.4f dB, delay %.2f samples (format %.2f)\n", rate, decibel, delay, want);
		test_check(fabs(decibel) <= 0.1, "tone level", decibel, 0.0);
		test_check(fabs(delay - want) <= 2.0, "tone delay", delay, want);
	}
}

/* Decodes a frame of random symbols. */
static void
test_decode_random(
	struct media_opus_silk *silk,
	unsigned rate,
	unsigned channels,
	unsigned milliseconds,
	float *stereo)
{
	static unsigned char bytes[TEST_BYTES];
	struct media_opus_range coder;
	unsigned index;

	/* Random bytes. */
	for (index = 0; index < sizeof(bytes); index++)
		bytes[index] = (unsigned char)test_random();

	/* Decodes them. */
	media_opus_range_start(&coder, bytes, sizeof(bytes));
	media_opus_silk_decode(silk, &coder, rate, channels, milliseconds, stereo);
}

/*
 * A reset gives the state of a new decoder; a mono frame has the same sound in
 * both channels, at once when the rate changed too, and from the second frame
 * when only the channels did.
 */
static void
test_states(
	void)
{
	static float used_sound[TEST_FRAMES * 2U];
	static float fresh_sound[TEST_FRAMES * 2U];
	struct media_opus_silk *used;
	struct media_opus_silk *fresh;
	uint32_t seed;
	unsigned index;
	int made;
	int same;

	/* Two decoders. */
	made = media_opus_silk_create(&used);
	test_check(made == 0, "create", made, 0);
	made = media_opus_silk_create(&fresh);
	test_check(made == 0, "create", made, 0);

	/* A used decoder and a new one give the same sound of the same bytes after a reset. */
	test_decode_random(used, 16000, 2, 60, used_sound);
	test_decode_random(used, 12000, 1, 20, used_sound);
	media_opus_silk_reset(used);
	seed = test_seed;
	test_decode_random(used, 16000, 2, 40, used_sound);
	test_seed = seed;
	test_decode_random(fresh, 16000, 2, 40, fresh_sound);
	same = memcmp(used_sound, fresh_sound, 40U * 48U * 2U * sizeof(used_sound[0]));
	test_check(same == 0, "reset", same, 0);

	/* The same rate: the second mono frame has equal channels. */
	test_decode_random(used, 16000, 2, 20, used_sound);
	test_decode_random(used, 16000, 1, 20, used_sound);
	test_decode_random(used, 16000, 1, 20, used_sound);
	same = 1;
	for (index = 0; index < 960U; index++) {
		if (used_sound[2U * index] != used_sound[2U * index + 1U])
			same = 0;
	}

	/* Both channels hold the same sound. */
	test_check(same != 0, "mono after stereo", same, 1);

	/* A new rate: the first mono frame already has equal channels. */
	test_decode_random(used, 16000, 2, 20, used_sound);
	test_decode_random(used, 8000, 1, 20, used_sound);
	same = 1;
	for (index = 0; index < 960U; index++) {
		if (used_sound[2U * index] != used_sound[2U * index + 1U])
			same = 0;
	}

	/* And again after the rate changed. */
	test_check(same != 0, "mono after a new rate", same, 1);

	/* Done with both decoders. */
	media_opus_silk_free(used);
	media_opus_silk_free(fresh);
}

/* The internal rate of a bandwidth of SILK alone. */
static unsigned
test_rate(
	unsigned bandwidth)
{
	if (bandwidth == MEDIA_OPUS_NARROW)
		return 8000;

	/* And the medium band's. */
	if (bandwidth == MEDIA_OPUS_MEDIUM)
		return 12000;

	/* The wide band's rate. */
	return 16000;
}

/*
 * Decodes a test vector and compares its sound with the reference.  A frame
 * with a redundant CELT part is heard as SILK alone, so its final range is not
 * compared.
 */
static void
test_vector(
	const char *directory,
	unsigned number,
	double least)
{
	static float sound[TEST_FRAMES * 2U];
	struct opus_vector vector;
	struct media_opus_packet packet;
	struct media_opus_silk *silk;
	struct media_opus_range coder;
	const unsigned char *data;
	short *mine;
	size_t size;
	size_t frames;
	size_t got;
	size_t index;
	uint32_t range;
	int32_t tell;
	double value;
	double quality;
	unsigned long packets;
	unsigned long redundant;
	unsigned long other;
	unsigned long ranges;
	unsigned frame;
	unsigned milliseconds;
	int have;
	int opened;
	int read;
	int last_redundant;
	int shift;
	size_t different;

	/* The vector's files. */
	opened = opus_vector_open(&vector, directory, number);
	test_check(opened == 0, "vector opens", number, 0);
	if (opened != 0)
		return;

	/* The decoder, and room for its sound. */
	media_opus_silk_create(&silk);
	mine = calloc(vector.frames * 2U + 1U, sizeof(mine[0]));
	frames = 0;
	packets = 0;
	redundant = 0;
	other = 0;
	ranges = 0;

	/* Each packet's frames, in order. */
	for (;;) {
		have = opus_vector_next(&vector, &data, &size, &range);
		if (have == 0)
			break;

		/* Counts the packet. */
		packets++;
		read = media_opus_packet_read(data, size, &packet);
		if (read != 0 || packet.mode != MEDIA_OPUS_SILK) {
			other++;
			continue;
		}

		/* Its frames' length. */
		milliseconds = packet.samples / 48U;
		last_redundant = 0;
		for (frame = 0; frame < packet.count; frame++) {
			memset(sound, 0, sizeof(sound));
			last_redundant = 0;
			if (packet.length[frame] > 1U) {
				media_opus_range_start(&coder, data + packet.offset[frame], packet.length[frame]);
				media_opus_silk_decode(silk, &coder, test_rate(packet.bandwidth), packet.channels, milliseconds, sound);
				tell = media_opus_range_tell(&coder);
				if (tell + 17 <= (int32_t)(8U * packet.length[frame])) {
					redundant++;
					last_redundant = 1;
				}
			}

			/* The frame's samples as 16 bits, rounded and held in range. */
			got = packet.samples;
			for (index = 0; index < got * 2U && frames * 2U + index < vector.frames * 2U; index++) {
				value = floor((double)sound[index] * 32768.0 + 0.5);
				if (value > 32767.0)
					value = 32767.0;

				/* And above the least. */
				if (value < -32768.0)
					value = -32768.0;

				/* The sample. */
				mine[frames * 2U + index] = (short)value;
			}

			/* The next frame's place. */
			frames += got;
		}

		/* The packet's final range has to be the reference's, unless redundancy followed. */
		if (last_redundant == 0 &&
		    packet.length[packet.count - 1U] > 1U &&
		    coder.range != range)
			ranges++;
	}

	/* The quality of the whole sound. */
	quality = opus_vector_quality(vector.reference, mine, vector.frames);
	different = 0;
	for (index = 0; index < vector.frames * 2U; index++) {
		if (mine[index] != vector.reference[index])
			different++;
	}

	/* Reports the vector. */
	printf("vector %02u: quality %.2f, %zu samples differ, %lu packets, %lu frames with redundancy\n", number, quality, different, packets, redundant);
	test_check(other == 0, "packets of SILK alone", (double)other, 0);
	test_check(frames == vector.frames, "samples", (double)frames, (double)vector.frames);
	test_check(ranges == 0, "final ranges", (double)ranges, 0);
	test_check(quality >= least, "quality", quality, least);
	test_check(different == 0, "samples of the decoded sound", (double)different, 0);
	shift = test_shift(vector.reference, mine, vector.frames);
	test_check(shift == 0, "time shift", shift, 0);

	/* Done with the vector. */
	free(mine);
	media_opus_silk_free(silk);
	opus_vector_close(&vector);
}

/* Gives the shift of mine, in samples, at which it differs least from the reference. */
static int
test_shift(
	const short *reference,
	const short *mine,
	size_t frames)
{
	double error;
	double smallest;
	double difference;
	size_t index;
	int shift;
	int best;

	/* The squared difference of the left channel at each shift. */
	best = 0;
	smallest = -1.0;
	for (shift = -TEST_SHIFT; shift <= TEST_SHIFT; shift++) {
		error = 0.0;
		for (index = TEST_SHIFT; index + TEST_SHIFT < frames; index++) {
			difference = (double)reference[2U * index] - (double)mine[2 * ((int)index + shift)];
			error += difference * difference;
		}

		/* The first of the smallest. */
		if (smallest < 0.0 || error < smallest) {
			smallest = error;
			best = shift;
		}
	}

	/* The best shift. */
	return best;
}

/* Decodes damaged bytes and checks that the sound is finite and bounded. */
static void
test_damage_one(
	struct media_opus_silk *silk,
	const unsigned char *data,
	size_t size,
	unsigned rate,
	unsigned channels,
	unsigned milliseconds)
{
	static float sound[TEST_FRAMES * 2U];
	struct media_opus_range coder;
	unsigned char *copy;
	unsigned index;
	float level;
	int good;

	/* A copy of exactly the size, so that reading past it is seen. */
	copy = malloc(size + 1U);
	memcpy(copy, data, size);
	media_opus_range_start(&coder, copy, size);
	media_opus_silk_decode(silk, &coder, rate, channels, milliseconds, sound);

	/* Every sample stays within four times full scale. */
	good = 1;
	for (index = 0; index < milliseconds * 48U * 2U; index++) {
		level = fabsf(sound[index]);
		if (!(level <= 4.0f))
			good = 0;
	}

	/* No sample left the range. */
	test_check(good != 0, "damaged sound", good, 1);
	free(copy);
}

/*
 * Random bytes and damaged packets of the vectors, through one decoder so that
 * its state takes what each leaves.
 */
static void
test_damage(
	const char *directory)
{
	static unsigned char bytes[TEST_BYTES];
	static const unsigned rates[TEST_RATES] = { 8000, 12000, 16000 };
	static const unsigned lengths[4] = { 10, 20, 40, 60 };
	struct opus_vector vector;
	struct media_opus_silk *silk;
	const unsigned char *data;
	size_t size;
	size_t index;
	uint32_t range;
	unsigned round;
	unsigned changes;
	int have;
	int opened;

	/* One decoder, and the packets of vector 2 when they are given. */
	media_opus_silk_create(&silk);
	opened = -1;
	if (directory != NULL)
		opened = opus_vector_open(&vector, directory, 2);

	/* Each damaged or made-up packet. */
	for (round = 0; round < TEST_DAMAGED; round++) {
		/* A packet of the vector with some bytes changed, or bytes made up. */
		have = 0;
		if (opened == 0 && round % 2U == 0U)
			have = opus_vector_next(&vector, &data, &size, &range);

		/* The packet without its first byte, with some bytes changed. */
		if (have != 0 &&
		    size > 1U &&
		    size <= TEST_BYTES) {
			memcpy(bytes, data + 1, size - 1U);
			size--;
			changes = 1U + test_random() % 8U;
			for (index = 0; index < changes; index++)
				bytes[test_random() % size] ^= (unsigned char)(1U << (test_random() % 8U));
		} else {
			size = test_random() % 400U;
			for (index = 0; index < size; index++)
				bytes[index] = (unsigned char)test_random();
		}

		/* Decodes it in a rate, channel count and length drawn at random. */
		test_damage_one(silk, bytes, size, rates[test_random() % TEST_RATES], 1U + test_random() % 2U, lengths[test_random() % 4U]);
	}

	/* Done with the vector. */
	if (opened == 0)
		opus_vector_close(&vector);

	/* And with the decoder. */
	media_opus_silk_free(silk);
}
