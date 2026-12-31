/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the Opus decoder (tests/opus-decode-host-test.sh): the public test
 * vectors from end to end (the final range of every packet and the sound
 * against the reference), streams made by joining packets of the vectors so
 * that the mode and the channel count change without an extra frame, empty
 * frames, and damaged packets.  OPUS_VECTORS names a directory of the public
 * test vectors; without it the vectors and the joined streams are skipped.
 */

#include "userland/desktop/libmedia/opus/opus-frame.h"
#include "userland/desktop/libmedia/opus/opus-packet.h"

#include "opus-vector.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * The least value of the comparison.  Vectors 02 to 04, SILK alone, must also
 * give every sample of their decoded sound.
 */
#define TEST_QUALITY		99.0

/* The packets of a span whose signal to noise ratio is shown. */
#define TEST_SPAN		50U

/* The damaged packets tried, and the most bytes of one. */
#define TEST_DAMAGED		2000U
#define TEST_BYTES		1500U

/* The packets of one half of a joined stream, the packets left out at each end of a run, and the most bytes of one packet. */
#define TEST_PART		12U
#define TEST_MARGIN		5U
#define TEST_PACKET		3000U

/* The samples of 10 ms, and of 60 ms. */
#define TEST_TEN		480U
#define TEST_SIXTY		2880U

/* The most samples of a joined stream. */
#define TEST_STREAM		(4U * TEST_PART * 5760U)

/* Packets copied from a vector, all with one TOC byte. */
struct test_run {
	unsigned char data[TEST_PART][TEST_PACKET];
	size_t size[TEST_PART];
	unsigned toc;
};

/* A decoded stream of two channels, and where each packet of it began. */
struct test_stream {
	float *sound;
	size_t samples;
	size_t start[64];
	uint32_t range[64];
	unsigned count;
};

/* The checks made and the failures. */
static unsigned long test_checks;
static unsigned long test_failures;

static void test_check(int ok, const char *what, unsigned long at);
static void test_vector(const char *directory, unsigned number);
static void test_spans(const short *reference, const short *mine, size_t frames);
static int16_t test_integer(float value);
static void test_joined(const char *directory);
static int test_find(const char *directory, unsigned mode, int bandwidth, unsigned channels, struct test_run *run);
static int test_matches(unsigned toc, unsigned mode, int bandwidth, unsigned channels);
static void test_open(struct test_stream *stream);
static void test_feed(struct media_opus *opus, struct test_stream *stream, const unsigned char *data, size_t size);
static void test_seam(const struct test_stream *stream, size_t seam, const char *what);
static void test_switch(const struct test_run *first, const struct test_run *second, const char *what);
static void test_gap(const struct test_run *run, unsigned empties, const char *what);
static void test_unheard(void);
static void test_damaged(void);

int
main(void)
{
	const char *directory;
	unsigned number;

	/* The public vectors, and streams joined from their packets. */
	directory = getenv("OPUS_VECTORS");
	if (directory == NULL) {
		printf("vectors: skipped\n");
	} else {
		for (number = 1U; number <= 12U; number++)
			test_vector(directory, number);

		/* And the streams joined from their packets. */
		test_joined(directory);
	}

	/* Empty frames before anything was heard, and damaged packets. */
	test_unheard();
	test_damaged();

	/* The result of the run. */
	if (test_failures != 0UL) {
		printf("opus-decode-host-test: FAIL (%lu of %lu checks)\n", test_failures, test_checks);
		return 1;
	}

	/* Every check held. */
	printf("opus-decode-host-test: PASS (%lu checks)\n", test_checks);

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
	if (test_failures <= 30UL)
		printf("failed: %s at %lu\n", what, at);
}

/* Decodes one vector and compares every range and the sound. */
static void
test_vector(
	const char *directory,
	unsigned number)
{
	struct opus_vector vector;
	struct media_opus *opus;
	const unsigned char *data;
	static float sound[2U * MEDIA_OPUS_SAMPLES];
	short *mine;
	size_t size;
	size_t samples;
	size_t at;
	size_t index;
	uint32_t range;
	uint32_t mine_range;
	unsigned long packets;
	unsigned long mismatches;
	unsigned before_toc;
	unsigned toc;
	double quality;
	size_t different;
	int status;
	int more;

	/* The vector's files. */
	status = opus_vector_open(&vector, directory, number);
	test_check(status == 0, "vector opens", number);
	if (status != 0)
		return;

	/* The decoder and room for the whole reference. */
	status = media_opus_create(&opus);
	test_check(status == 0, "decoder made", number);
	mine = calloc(2U * vector.frames + 2U * MEDIA_OPUS_SAMPLES, sizeof(mine[0]));
	if (status != 0 || mine == NULL) {
		free(mine);
		media_opus_free(opus);
		opus_vector_close(&vector);
		return;
	}

	/* Nothing is decoded yet. */
	at = 0;
	packets = 0;
	mismatches = 0;
	before_toc = 0;
	toc = 0;
	for (;;) {
		more = opus_vector_next(&vector, &data, &size, &range);
		if (!more)
			break;

		/* The TOC byte, and the one before it, to report a mismatch with. */
		before_toc = toc;
		toc = 0U;
		if (size > 0U)
			toc = data[0];

		/* Decodes it; a refused packet gives no samples. */
		status = media_opus_decode(opus, data, size, sound, &samples, &mine_range);
		if (status != 0)
			samples = 0;

		/* The final range has to be the reference's. */
		if (mine_range != range) {
			if (mismatches == 0UL) {
				printf("vector %02u: first range mismatch at packet %lu, toc 0x%02x after 0x%02x\n", number, packets, toc, before_toc);
			}

			/* Counts it. */
			mismatches++;
		}

		/* No more than the reference holds. */
		if (at + samples > vector.frames)
			break;

		/* The samples as 16 bits. */
		for (index = 0; index < 2U * samples; index++)
			mine[2U * at + index] = test_integer(sound[index]);

		/* The next packet. */
		at += samples;
		packets++;
	}

	/* The length, the ranges and the sound. */
	test_check(at == vector.frames, "vector length", number);
	test_check(mismatches == 0UL, "vector range", number);
	quality = opus_vector_quality(vector.reference, mine, at);
	different = 0;
	for (index = 0; index < 2U * at; index++) {
		if (mine[index] != vector.reference[index])
			different++;
	}

	/* Reports the vector's counts and quality. */
	printf("vector %02u: %lu packets, %lu range mismatches, %zu of %zu samples, quality %.2f, %zu differ\n", number, packets, mismatches, at, vector.frames, quality, different);
	test_check(quality >= TEST_QUALITY, "vector quality", number);
	if (number >= 2U && number <= 4U)
		test_check(different == 0, "vector samples", number);

	/* A poor vector shows where it goes wrong. */
	if (quality < TEST_QUALITY)
		test_spans(vector.reference, mine, at);

	/* Done with the vector. */
	free(mine);
	media_opus_free(opus);
	opus_vector_close(&vector);
}

/* Shows the signal to noise ratio of each span of 50 packets' worth of 20 ms. */
static void
test_spans(
	const short *reference,
	const short *mine,
	size_t frames)
{
	size_t span;
	size_t from;
	size_t index;
	double signal;
	double noise;
	double difference;

	/* A line of figures, one a span. */
	span = (size_t)TEST_SPAN * 960U;
	printf("  snr per %u packets (dB):", TEST_SPAN);
	for (from = 0; from + span <= frames; from += span) {
		signal = 1.0;
		noise = 1.0;
		for (index = 2U * from; index < 2U * (from + span); index++) {
			signal += (double)reference[index] * (double)reference[index];
			difference = (double)reference[index] - (double)mine[index];
			noise += difference * difference;
		}

		/* The span's ratio. */
		printf(" %.0f", 10.0 * log10(signal / noise));
	}

	/* Ends the line. */
	printf("\n");
}

/* Rounds a sample to the reference's 16 bits. */
static int16_t
test_integer(
	float value)
{
	long rounded;

	/* Scaled to 16 bits and held in range. */
	rounded = lrintf(value * 32768.0f);
	if (rounded > 32767L)
		rounded = 32767L;

	/* And above the least. */
	if (rounded < -32768L)
		rounded = -32768L;

	/* The sample. */
	return (int16_t)rounded;
}

/* Streams joined from the vectors' packets, without the extra frames a real change would carry. */
static void
test_joined(
	const char *directory)
{
	static struct test_run silk;
	static struct test_run narrow;
	static struct test_run celt;
	static struct test_run hybrid;
	static struct test_run stereo;
	static struct test_run mono;
	int found_silk;
	int found_narrow;
	int found_celt;
	int found_hybrid;
	int found_stereo;
	int found_mono;

	/* A run of packets of each kind, from the vectors. */
	found_silk = test_find(directory, MEDIA_OPUS_SILK, -1, 0U, &silk);
	found_narrow = test_find(directory, MEDIA_OPUS_SILK, (int)MEDIA_OPUS_NARROW, 0U, &narrow);
	found_celt = test_find(directory, MEDIA_OPUS_CELT, -1, 0U, &celt);
	found_hybrid = test_find(directory, MEDIA_OPUS_HYBRID, -1, 0U, &hybrid);
	found_stereo = test_find(directory, MEDIA_OPUS_CELT, -1, 2U, &stereo);
	found_mono = test_find(directory, MEDIA_OPUS_CELT, -1, 1U, &mono);
	printf("joined: silk 0x%02x, narrow 0x%02x, celt 0x%02x, hybrid 0x%02x, stereo 0x%02x, mono 0x%02x\n", silk.toc, narrow.toc, celt.toc, hybrid.toc, stereo.toc, mono.toc);
	test_check(found_silk && found_narrow && found_celt && found_hybrid && found_stereo && found_mono, "runs found", 0);

	/* Without a run of every kind there is nothing to join. */
	if (!(found_silk &&
	      found_narrow &&
	      found_celt &&
	      found_hybrid &&
	      found_stereo &&
	      found_mono))
		return;

	/* Each pair of modes and channel counts. */
	test_switch(&silk, &celt, "silk to celt");
	test_switch(&celt, &silk, "celt to silk");
	test_switch(&narrow, &hybrid, "narrow silk to hybrid");
	test_switch(&hybrid, &celt, "hybrid to celt");
	test_switch(&stereo, &mono, "stereo to mono");
	test_switch(&mono, &stereo, "mono to stereo");

	/* Empty frames within a stream. */
	test_gap(&silk, 1U, "empty frames in silk");
	test_gap(&celt, 2U, "empty frames in celt");
	test_gap(&hybrid, 3U, "empty frames in hybrid");
	test_gap(&celt, 4U, "four empty frames");
}

/*
 * Copies packets of one TOC byte from the first vector that has a long enough
 * run of them, leaving out the ends of the run.  A negative bandwidth or a
 * channel count of 0 takes any.
 */
static int
test_find(
	const char *directory,
	unsigned mode,
	int bandwidth,
	unsigned channels,
	struct test_run *run)
{
	struct opus_vector vector;
	const unsigned char *data;
	size_t size;
	uint32_t range;
	unsigned number;
	unsigned toc;
	unsigned kept;
	unsigned skipped;
	int matching;
	int status;
	int more;

	/* Each vector in turn, until one has a long enough run. */
	for (number = 1U; number <= 12U; number++) {
		status = opus_vector_open(&vector, directory, number);
		if (status != 0)
			continue;

		/* Nothing is kept of this vector yet. */
		kept = 0;
		skipped = 0;
		toc = 0x100U;
		for (;;) {
			more = opus_vector_next(&vector, &data, &size, &range);
			if (!more)
				break;

			/* An unusable packet breaks the run. */
			if (size < 2U || size > TEST_PACKET) {
				kept = 0;
				skipped = 0;
				continue;
			}

			/* A new TOC byte starts a new run. */
			if ((data[0] & 0xfcU) != toc) {
				toc = data[0] & 0xfcU;
				kept = 0;
				skipped = 0;
			}

			/* Only runs of the kind asked. */
			matching = test_matches(toc, mode, bandwidth, channels);
			if (!matching)
				continue;

			/* The start of the run is left out. */
			if (skipped < TEST_MARGIN) {
				skipped++;
				continue;
			}

			/* Keeps the packet. */
			memcpy(run->data[kept], data, size);
			run->size[kept] = size;
			run->toc = data[0];
			kept++;
			if (kept == TEST_PART)
				break;
		}

		/* Done with the vector. */
		opus_vector_close(&vector);
		if (kept == TEST_PART)
			return 1;
	}

	/* No vector has such a run. */
	return 0;
}

/* Tells whether a TOC byte is of the mode, bandwidth and channels wanted. */
static int
test_matches(
	unsigned toc,
	unsigned mode,
	int bandwidth,
	unsigned channels)
{
	struct media_opus_packet packet;
	unsigned char byte[2];
	int status;

	/* A packet of the TOC byte and one byte says its kind. */
	byte[0] = (unsigned char)toc;
	byte[1] = 0;
	status = media_opus_packet_read(byte, 2U, &packet);
	if (status != 0)
		return 0;

	/* The mode asked. */
	if (packet.mode != mode)
		return 0;

	/* The bandwidth, unless any. */
	if (bandwidth >= 0 && packet.bandwidth != (unsigned)bandwidth)
		return 0;

	/* The channels, unless any. */
	if (channels != 0U && packet.channels != channels)
		return 0;

	/* The kind asked. */
	return 1;
}

/* Gives a stream room. */
static void
test_open(
	struct test_stream *stream)
{
	stream->sound = calloc(2U * TEST_STREAM, sizeof(stream->sound[0]));
	stream->samples = 0;
	stream->count = 0;
}

/* Decodes a packet at the end of the stream and checks its length, its numbers and that an empty frame has no range. */
static void
test_feed(
	struct media_opus *opus,
	struct test_stream *stream,
	const unsigned char *data,
	size_t size)
{
	struct media_opus_packet packet;
	size_t samples;
	size_t index;
	uint32_t range;
	int finite;
	int sample_finite;
	int status;
	int parsed;

	/* Where the packet's samples start. */
	stream->start[stream->count] = stream->samples;
	status = media_opus_decode(opus, data, size, stream->sound + 2U * stream->samples, &samples, &range);
	test_check(status == 0, "joined packet decoded", stream->count);
	if (status != 0)
		samples = 0;

	/* The length the packet itself says. */
	parsed = media_opus_packet_read(data, size, &packet);
	test_check(parsed != 0 || samples == packet.samples_total, "joined packet length", stream->count);

	/* An empty frame has no range. */
	if (size <= 1U)
		test_check(range == 0U, "empty frame range", stream->count);

	/* Every sample is a finite number. */
	finite = 1;
	for (index = 0; index < 2U * samples; index++) {
		sample_finite = isfinite(stream->sound[2U * stream->samples + index]);
		if (!sample_finite)
			finite = 0;
	}

	/* No sample left the finite range. */
	test_check(finite, "joined samples finite", stream->count);

	/* Keeps the packet's range and its samples. */
	stream->range[stream->count] = range;
	stream->samples += samples;
	stream->count++;
}

/* The step at a seam is no more than 4 times the largest step in the 10 ms around it. */
static void
test_seam(
	const struct test_stream *stream,
	size_t seam,
	const char *what)
{
	size_t index;
	size_t from;
	size_t to;
	unsigned channel;
	float step;
	float largest;
	float here;

	/* A seam at the very start or end has nothing on one side. */
	if (seam == 0U || seam >= stream->samples)
		return;

	/* From 10 ms before the seam, but not the first sample, which has none before it. */
	from = 1U;
	if (seam > TEST_TEN)
		from = seam - TEST_TEN;

	/* To 10 ms after it, within the stream. */
	to = stream->samples;
	if (seam + TEST_TEN < stream->samples)
		to = seam + TEST_TEN;

	/* Each channel. */
	for (channel = 0; channel < 2U; channel++) {
		here = fabsf(stream->sound[2U * seam + channel] - stream->sound[2U * (seam - 1U) + channel]);
		largest = 0.0f;
		for (index = from; index < to; index++) {
			if (index == seam)
				continue;

			/* The step between neighbouring samples. */
			step = fabsf(stream->sound[2U * index + channel] - stream->sound[2U * (index - 1U) + channel]);
			if (step > largest)
				largest = step;
		}

		/* Shows a step that stands out. */
		if (here > 4.0f * largest + 1.0e-4f)
			printf("  %s: step %.5f at sample %zu channel %u, largest around %.5f\n", what, here, seam, channel, largest);

		/* The seam's step is no more than that. */
		test_check(here <= 4.0f * largest + 1.0e-4f, what, (unsigned long)seam);
	}
}

/* Decodes one run and then the other in one decoder, and looks at the seam. */
static void
test_switch(
	const struct test_run *first,
	const struct test_run *second,
	const char *what)
{
	struct test_stream stream;
	struct media_opus *opus;
	unsigned index;
	size_t seam;
	int status;

	/* The decoder under test. */
	status = media_opus_create(&opus);
	test_check(status == 0, "joined decoder made", 0);
	if (status != 0)
		return;

	/* An empty stream to decode into. */
	test_open(&stream);

	/* The first run. */
	for (index = 0; index < TEST_PART; index++)
		test_feed(opus, &stream, first->data[index], first->size[index]);

	/* The seam is where the second run starts. */
	seam = stream.samples;
	for (index = 0; index < TEST_PART; index++)
		test_feed(opus, &stream, second->data[index], second->size[index]);

	/* The seam is smooth. */
	test_seam(&stream, seam, what);

	/* Done with the stream and the decoder. */
	free(stream.sound);
	media_opus_free(opus);
}

/* Decodes a run with empty frames in its middle. */
static void
test_gap(
	const struct test_run *run,
	unsigned empties,
	const char *what)
{
	struct test_stream stream;
	struct media_opus *opus;
	unsigned char empty[1];
	unsigned index;
	size_t from;
	size_t after;
	size_t sample;
	int silent;
	int status;

	/* The decoder under test. */
	status = media_opus_create(&opus);
	test_check(status == 0, "gap decoder made", 0);
	if (status != 0)
		return;

	/* An empty stream, and a packet of the run's TOC byte alone. */
	test_open(&stream);
	empty[0] = (unsigned char)(run->toc & 0xfcU);

	/* The first half of the run. */
	for (index = 0; index < TEST_PART / 2U; index++)
		test_feed(opus, &stream, run->data[index], run->size[index]);

	/* The empty packets. */
	from = stream.samples;
	for (index = 0; index < empties; index++)
		test_feed(opus, &stream, empty, 1U);

	/* The second half of the run. */
	after = stream.samples;
	for (index = TEST_PART / 2U; index < TEST_PART; index++)
		test_feed(opus, &stream, run->data[index], run->size[index]);

	/* The start of the gap is smooth. */
	test_seam(&stream, from, what);

	/* A gap longer than 60 ms ends in silence. */
	silent = 1;
	for (sample = from + TEST_SIXTY; sample < after; sample++) {
		if (stream.sound[2U * sample] != 0.0f || stream.sound[2U * sample + 1U] != 0.0f)
			silent = 0;
	}

	/* The rest of the gap is silent. */
	test_check(silent, "long gap silent", empties);

	/* Done with the stream and the decoder. */
	free(stream.sound);
	media_opus_free(opus);
}

/* An empty frame or a broken packet before anything was heard is silence. */
static void
test_unheard(void)
{
	static float sound[2U * MEDIA_OPUS_SAMPLES];
	struct media_opus *opus;
	unsigned char data[2];
	size_t samples;
	size_t index;
	uint32_t range;
	unsigned toc;
	int silent;
	int status;

	/* The decoder under test. */
	status = media_opus_create(&opus);
	test_check(status == 0, "unheard decoder made", 0);
	if (status != 0)
		return;

	/* Each TOC byte's empty frame, before any sound. */
	for (toc = 0; toc < 256U; toc += 4U) {
		data[0] = (unsigned char)toc;
		status = media_opus_decode(opus, data, 1U, sound, &samples, &range);
		test_check(status == 0 && samples > 0U && range == 0U, "empty frame before sound", toc);
		silent = 1;
		for (index = 0; index < 2U * samples; index++) {
			if (sound[index] != 0.0f)
				silent = 0;
		}

		/* It gave only silence. */
		test_check(silent, "empty frame before sound silent", toc);
	}

	/* A packet with no TOC byte cannot be told at all. */
	status = media_opus_decode(opus, data, 0U, sound, &samples, &range);
	test_check(status != 0 && samples == 0U, "no bytes refused", 0);
	media_opus_free(opus);
}

/* Random packets, and damaged copies of the start of the decoder's state: every one ends with finite samples. */
static void
test_damaged(void)
{
	static float sound[2U * MEDIA_OPUS_SAMPLES];
	static unsigned char data[TEST_BYTES];
	struct media_opus *opus;
	unsigned long trial;
	size_t size;
	size_t samples;
	size_t index;
	uint32_t range;
	uint32_t seed;
	int finite;
	int sample_finite;
	int status;

	/* The decoder under test. */
	status = media_opus_create(&opus);
	test_check(status == 0, "damaged decoder made", 0);
	if (status != 0)
		return;

	/* The same packets every run. */
	seed = 12345U;
	for (trial = 0; trial < TEST_DAMAGED; trial++) {
		seed = seed * 1103515245U + 12345U;
		size = seed % TEST_BYTES;
		for (index = 0; index < size; index++) {
			seed = seed * 1103515245U + 12345U;
			data[index] = (unsigned char)(seed >> 16);
		}

		/* Now and then the bytes are few, or all of one value. */
		if (trial % 5U == 0UL)
			size = size % 8U;

		/* Or all the bytes after the TOC set. */
		if (trial % 11U == 0UL && size > 1U)
			memset(data + 1, 0xff, size - 1U);

		/* Decodes it: no more samples than a packet holds, and all of them finite. */
		samples = 0;
		status = media_opus_decode(opus, data, size, sound, &samples, &range);
		test_check(samples <= MEDIA_OPUS_SAMPLES, "damaged length", trial);
		finite = 1;
		for (index = 0; index < 2U * samples; index++) {
			sample_finite = isfinite(sound[index]);
			if (!sample_finite)
				finite = 0;
		}

		/* No sample left the finite range. */
		test_check(finite, "damaged samples finite", trial);
		(void)status;
	}

	/* Done with the decoder. */
	media_opus_free(opus);
}
