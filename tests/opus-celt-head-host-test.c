/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the reading of a CELT frame's symbols around its band shapes
 * (tests/opus-celt-head-host-test.sh): frame by frame against values
 * computed from the specification in OPUS_GOLDEN, then the budget relation
 * of the allocation and the bounds of every number on random frames.  The
 * reader is included as source, so that the boosts, which the frame does not
 * keep, can be counted.
 */

#include "userland/desktop/libmedia/opus/opus-celt-bits.c"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

/* The random frames tried, and the most bytes of one. */
#define TEST_FRAMES		2000U
#define TEST_BYTES		1000U

/* The mono frames with a boost that the random frames have to reach. */
#define TEST_MONO_BOOSTED	100U

/* The longest line of a golden file, and the fields of one. */
#define TEST_LINE		32768U
#define TEST_FIELDS		19U

/* The largest error of an energy of a golden line. */
#define TEST_ERROR		0.001

/* The checks made and the failures. */
static unsigned long test_checks;
static unsigned long test_failures;

static void test_check(int ok, const char *what, unsigned long at);
static unsigned test_random(uint32_t *seed);
static void test_relations(const struct media_opus_celt_frame *frame, int32_t tell8, unsigned long at);
static int test_boosted(const unsigned char *bytes, const struct media_opus_celt_frame *asked, float energy[2][MEDIA_OPUS_BANDS]);
static void test_frames(void);
static void test_boundaries(void);
static int32_t test_read(struct media_opus_celt_frame *frame, const unsigned char *bytes);
static void test_golden_file(const char *directory, const char *name, unsigned long *lines);
static void test_golden_line(char *line, unsigned long at);
static unsigned test_bytes(const char *text, unsigned char *bytes);
static unsigned test_list(char *text, double *values, unsigned most);

int
main(void)
{
	const char *directory;
	unsigned long lines;

	/* The frames of the public vectors, computed from the specification. */
	directory = getenv("OPUS_GOLDEN");
	if (directory == NULL) {
		printf("golden: skipped\n");
	} else {
		lines = 0;
		test_golden_file(directory, "celt-head-01.txt", &lines);
		test_golden_file(directory, "celt-head-07.txt", &lines);
		test_golden_file(directory, "celt-head-11.txt", &lines);
		printf("golden: %lu frames\n", lines);
		test_check(lines == 1033UL, "golden frame count", lines);
	}

	/* The relations that every frame holds, and the reserves at exactly one bit. */
	test_frames();
	test_boundaries();

	/* The result of the run. */
	if (test_failures != 0UL) {
		printf("opus-celt-head-host-test: FAIL (%lu of %lu checks)\n", test_failures, test_checks);
		return 1;
	}

	/* Every check held. */
	printf("opus-celt-head-host-test: PASS (%lu checks)\n", test_checks);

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

/* Gives the next number of a fixed sequence. */
static unsigned
test_random(
	uint32_t *seed)
{
	*seed = *seed * 1103515245U + 12345U;

	/* The high bits, which are the better ones. */
	return (unsigned)(*seed >> 16);
}

/*
 * Checks a read frame: the bits spent and left add up to the frame's budget to
 * within two eighths, and no number passes its bounds.
 */
static void
test_relations(
	const struct media_opus_celt_frame *frame,
	int32_t tell8,
	unsigned long at)
{
	int32_t sum;
	int32_t most;
	int32_t bins;
	int32_t left;
	unsigned band;

	/* A silent frame has nothing to share. */
	if (frame->silence != 0)
		return;

	/* Each band's bits stay within its bounds. */
	sum = 0;
	for (band = frame->start; band < frame->end; band++) {
		sum += frame->bits[band];

		/* The band's most bits, from its cap. */
		bins = (int32_t)(frame->channels * (unsigned)(media_opus_celt_edges[band + 1U] - media_opus_celt_edges[band]) << frame->shift);
		most = (int32_t)(media_opus_celt_caps[2U * frame->shift + frame->channels - 1U][band] + 64U) * bins / 4;
		test_check(frame->bits[band] >= 0 && frame->bits[band] <= most, "bits out of bounds", at);
		test_check(frame->fine[band] >= 0 && frame->fine[band] <= 8, "fine out of bounds", at);
		test_check(frame->priority[band] == 0 || frame->priority[band] == 1, "priority", at);
	}

	/* What is left of the budget is at most two eighths. */
	left = (int32_t)(64U * frame->size) - frame->reserve - tell8 - sum - frame->balance;
	test_check(left >= 0 && left <= 2, "budget relation", at);
	test_check(frame->coded > frame->start && frame->coded <= frame->end, "coded bands", at);
	test_check(frame->balance >= 0, "balance", at);
	if (frame->channels == 2U)
		test_check(frame->intensity == 0U || (frame->intensity >= frame->start && frame->intensity <= frame->coded), "intensity", at);
}

/* Reads a frame as far as its boosts again and tells whether any band has one. */
static int
test_boosted(
	const unsigned char *bytes,
	const struct media_opus_celt_frame *asked,
	float energy[2][MEDIA_OPUS_BANDS])
{
	struct media_opus_range coder;
	struct media_opus_celt_frame frame;
	struct opus_celt_allocation allocation;
	int silent;
	int intra;

	/* The same steps as the head, up to the boosts. */
	frame = *asked;
	media_opus_range_start(&coder, bytes, frame.size);
	opus_celt_clear(&frame);
	silent = opus_celt_read_silence(&coder, frame.size);
	if (silent != 0)
		return 0;

	/* The flags before the energy. */
	opus_celt_read_post_filter(&coder, &frame);
	if (frame.shift > 0U)
		frame.transient = opus_celt_read_rare(&coder, frame.size);

	/* The energy, the changes, the spread and the boosts. */
	intra = opus_celt_read_rare(&coder, frame.size);
	opus_celt_read_coarse(&coder, &frame, intra, energy);
	opus_celt_read_changes(&coder, &frame);
	opus_celt_read_spread(&coder, &frame);
	memset(&allocation, 0, sizeof(allocation));
	opus_celt_read_boosts(&coder, &frame, &allocation);

	/* Whether a band was boosted. */
	if (allocation.boosted > 0)
		return 1;

	/* Succeeded: none was. */
	return 0;
}

/* Reads random frames of every length, channel count and band range. */
static void
test_frames(void)
{
	static const unsigned ends[4] = { 13U, 17U, 19U, 21U };
	static unsigned char bytes[TEST_BYTES];
	struct media_opus_range coder;
	struct media_opus_celt_frame frame;
	float energy[2][MEDIA_OPUS_BANDS];
	float again[2][MEDIA_OPUS_BANDS];
	uint32_t seed;
	int32_t tell8;
	unsigned long mono_boosted;
	unsigned at;
	unsigned size;
	unsigned band;
	unsigned channel;
	unsigned index;
	unsigned draw;
	int boosted;

	/* The same frames every run. */
	seed = 1U;
	mono_boosted = 0;

	/* Each of the random frames. */
	for (at = 0; at < TEST_FRAMES; at++) {
		/* A frame of 2 to 1000 bytes, short ones more often. */
		size = 2U + test_random(&seed) % (TEST_BYTES - 1U);
		if ((at & 3U) == 0U)
			size = 2U + test_random(&seed) % 40U;

		/* The bytes. */
		for (index = 0; index < size; index++)
			bytes[index] = (unsigned char)test_random(&seed);

		/* A head of any size, shift, channels and end band. */
		memset(&frame, 0, sizeof(frame));
		frame.size = size;
		frame.shift = test_random(&seed) % 4U;
		frame.channels = 1U + test_random(&seed) % 2U;
		frame.start = 0;
		frame.end = ends[test_random(&seed) % 4U];
		/* A quarter of them start at band 17, as a hybrid frame does. */
		draw = test_random(&seed);
		if ((draw & 3U) == 0U) {
			frame.start = 17U;
			frame.end = ends[2U + test_random(&seed) % 2U];
		}

		/* The last frame's energy: anything from -28 to 27. */
		for (channel = 0; channel < 2U; channel++) {
			for (band = 0; band < MEDIA_OPUS_BANDS; band++) {
				energy[channel][band] = (float)(int)(test_random(&seed) % 56U) - 28.0f;
				again[channel][band] = energy[channel][band];
			}
		}

		/* Reads the head and checks its relations. */
		media_opus_range_start(&coder, bytes, size);
		media_opus_celt_read_head(&coder, &frame, energy);
		tell8 = media_opus_range_tell8(&coder);
		test_relations(&frame, tell8, at);

		/* Counts the mono frames with a boost. */
		if (frame.channels == 1U) {
			boosted = test_boosted(bytes, &frame, again);
			if (boosted != 0)
				mono_boosted++;
		}

		/* The last bits, after the shapes a later stage reads; here straight away. */
		media_opus_celt_read_tail(&coder, &frame, energy);
		for (channel = 0; channel < frame.channels; channel++) {
			for (band = frame.start; band < frame.end; band++)
				test_check(isfinite(energy[channel][band]), "energy", at);
		}
	}

	/* A frame of no bytes or one is silent and reads nothing. */
	for (size = 0; size < 2U; size++) {
		memset(&frame, 0, sizeof(frame));
		memset(energy, 0, sizeof(energy));
		frame.size = size;
		frame.shift = 3U;
		frame.channels = 2U;
		frame.end = 21U;
		bytes[0] = 0xffU;
		media_opus_range_start(&coder, bytes, size);
		media_opus_celt_read_head(&coder, &frame, energy);
		media_opus_celt_read_tail(&coder, &frame, energy);
		test_check(frame.coded == 0U || frame.silence == 0, "short frame", size);
	}

	/* Enough mono frames had a boost. */
	printf("mono frames with a boost: %lu\n", mono_boosted);
	test_check(mono_boosted >= TEST_MONO_BOOSTED, "mono boosted frames", mono_boosted);
}

/*
 * Checks the two reserves at exactly eight eighths, where "8 or more" and
 * "more than 8" differ.  The numbers follow by hand from the rules once the
 * bits left are known, and 64 * size - tell8 - 1 gives them: 8 before the
 * first frame's reserves (boost and trim use 119 of its 128) and 35 before
 * the second's (156 of 192).
 */
static void
test_boundaries(void)
{
	static const unsigned char skipping[2] = { 0xf5, 0xac };
	static const unsigned char stereo[3] = { 0xb1, 0x39, 0x3b };
	struct media_opus_celt_frame frame;
	int32_t tell8;

	/*
	 * A mono hybrid frame of 2.5 ms with 8 eighths left and band 18
	 * boosted: the skip flag takes the 8 and gives them back when band 18
	 * stays, so both bands are coded and the lower one gets the 8.
	 */
	memset(&frame, 0, sizeof(frame));
	frame.size = sizeof(skipping);
	frame.channels = 1U;
	frame.start = 17U;
	frame.end = 19U;
	tell8 = test_read(&frame, skipping);
	test_check(tell8 == 119, "skip reserve tell8", 0);
	test_check(frame.coded == 19U, "skip reserve coded", 0);
	test_check(frame.bits[17] == 8, "skip reserve bits 17", 0);
	test_check(frame.bits[18] == 0, "skip reserve bits 18", 0);

	/*
	 * A stereo hybrid frame of 5 ms with 35 eighths left: 8 for the skip
	 * flag and 19 for the intensity band leave 8, which hold the dual stereo
	 * flag.  With the intensity band above 17 the flag is read: 156 eighths
	 * before, 8 for one of two intensity bands and 8 for the flag.
	 */
	memset(&frame, 0, sizeof(frame));
	frame.size = sizeof(stereo);
	frame.shift = 1U;
	frame.channels = 2U;
	frame.start = 17U;
	frame.end = 21U;
	tell8 = test_read(&frame, stereo);
	test_check(frame.coded == 18U, "dual reserve coded", 0);
	test_check(frame.intensity == 18U, "dual reserve intensity", 0);
	test_check(tell8 == 172, "dual reserve tell8", 0);
}

/* Reads the head of a frame from no last energy and gives the eighths it used. */
static int32_t
test_read(
	struct media_opus_celt_frame *frame,
	const unsigned char *bytes)
{
	struct media_opus_range coder;
	float energy[2][MEDIA_OPUS_BANDS];
	int32_t tell8;

	/* Reads the head without a last frame's energy. */
	memset(energy, 0, sizeof(energy));
	media_opus_range_start(&coder, bytes, frame->size);
	media_opus_celt_read_head(&coder, frame, energy);
	tell8 = media_opus_range_tell8(&coder);

	/* The bits used after the head. */
	return tell8;
}

/* Reads one golden file, a frame on each line. */
static void
test_golden_file(
	const char *directory,
	const char *name,
	unsigned long *lines)
{
	static char line[TEST_LINE];
	char path[1024];
	char *read;
	FILE *file;

	/* Opens the file in the golden directory. */
	snprintf(path, sizeof(path), "%s/%s", directory, name);
	file = fopen(path, "r");
	if (file == NULL) {
		test_check(0, "golden file", *lines);
		return;
	}

	/* One frame a line. */
	for (;;) {
		read = fgets(line, sizeof(line), file);
		if (read == NULL)
			break;

		/* One more frame. */
		(*lines)++;
		test_golden_line(line, *lines);
	}

	/* Done with the file. */
	fclose(file);
}

/*
 * Checks one frame: its bytes, shift, channels, start, end, the last energy,
 * then the eighths used, the flags, the allocation and the energy read.
 */
static void
test_golden_line(
	char *line,
	unsigned long at)
{
	static unsigned char bytes[TEST_BYTES * 2U];
	struct media_opus_range coder;
	struct media_opus_celt_frame frame;
	float energy[2][MEDIA_OPUS_BANDS];
	double list[2U * MEDIA_OPUS_BANDS];
	char *fields[TEST_FIELDS];
	unsigned count;
	unsigned field;
	unsigned band;
	unsigned channel;
	unsigned values;
	int32_t tell8;

	/* The fields of the line, separated by spaces. */
	count = 0;
	fields[0] = strtok(line, " \n");
	while (fields[count] != NULL) {
		count++;
		if (count == TEST_FIELDS)
			break;

		/* The next field. */
		fields[count] = strtok(NULL, " \n");
	}

	/* A line of another shape is not a frame. */
	if (count != TEST_FIELDS) {
		test_check(0, "golden fields", at);
		return;
	}

	/* The frame as the golden line describes it. */
	memset(&frame, 0, sizeof(frame));
	frame.size = test_bytes(fields[0], bytes);
	frame.shift = (unsigned)atoi(fields[1]);
	frame.channels = (unsigned)atoi(fields[2]);
	frame.start = (unsigned)atoi(fields[3]);
	frame.end = (unsigned)atoi(fields[4]);
	values = test_list(fields[5], list, 2U * MEDIA_OPUS_BANDS);
	test_check(values == 2U * MEDIA_OPUS_BANDS, "energy before", at);
	for (channel = 0; channel < 2U; channel++) {
		for (band = 0; band < MEDIA_OPUS_BANDS; band++)
			energy[channel][band] = (float)list[channel * MEDIA_OPUS_BANDS + band];
	}

	/* Reads the head as the reference did. */
	media_opus_range_start(&coder, bytes, frame.size);
	media_opus_celt_read_head(&coder, &frame, energy);
	tell8 = media_opus_range_tell8(&coder);
	test_relations(&frame, tell8, at);

	/* A silent frame's other numbers were computed another way. */
	if (frame.silence != 0) {
		printf("silent frame at %lu\n", at);
		return;
	}

	/* Every field is as the reference read it. */
	test_check(tell8 == atol(fields[6]), "tell8", at);
	test_check(frame.transient == atoi(fields[7]), "transient", at);
	test_check(frame.spread == (unsigned)atoi(fields[8]), "spread", at);
	test_check((frame.reserve != 0) == (atoi(fields[9]) != 0), "anti-collapse reserve", at);
	test_check(frame.coded == (unsigned)atoi(fields[10]), "coded", at);
	test_check(frame.intensity == (unsigned)atoi(fields[11]), "intensity", at);
	test_check(frame.dual == atoi(fields[12]), "dual", at);
	test_check(frame.balance == atol(fields[13]), "balance", at);

	/* The bands of the frame: time-frequency change, bits, fine bits and priority. */
	for (field = 14U; field < 18U; field++) {
		values = test_list(fields[field], list, MEDIA_OPUS_BANDS);
		test_check(values == frame.end - frame.start, "band list", at);
		for (band = frame.start; band < frame.end; band++) {
			if (field == 14U) {
				test_check(frame.tf[band] == (int)list[band - frame.start], "tf", at);
			} else if (field == 15U) {
				test_check(frame.bits[band] == (int32_t)list[band - frame.start], "bits", at);
			} else if (field == 16U) {
				test_check(frame.fine[band] == (int)list[band - frame.start], "fine", at);
			} else {
				test_check(frame.priority[band] == (int)list[band - frame.start], "priority", at);
			}
		}
	}

	/* And the energy after the last bits. */
	values = test_list(fields[18], list, 2U * MEDIA_OPUS_BANDS);
	test_check(values == 2U * MEDIA_OPUS_BANDS, "energy after", at);
	for (channel = 0; channel < 2U; channel++) {
		for (band = 0; band < MEDIA_OPUS_BANDS; band++) {
			test_check(fabs((double)energy[channel][band] - list[channel * MEDIA_OPUS_BANDS + band]) <= TEST_ERROR, "energy", at);
		}
	}
}

/* Turns the hex of a golden line into bytes; "-" is none. */
static unsigned
test_bytes(
	const char *text,
	unsigned char *bytes)
{
	unsigned count;
	unsigned byte;
	int scanned;

	/* A dash stands for no bytes. */
	count = 0;
	if (text[0] == '-')
		return 0;

	/* Two digits a byte. */
	while (text[2U * count] != '\0' && count < TEST_BYTES * 2U) {
		scanned = sscanf(text + 2U * count, "%2x", &byte);
		if (scanned != 1)
			break;

		/* One byte of two digits. */
		bytes[count] = (unsigned char)byte;
		count++;
	}

	/* The bytes read. */
	return count;
}

/* Reads a list of numbers separated by commas. */
static unsigned
test_list(
	char *text,
	double *values,
	unsigned most)
{
	unsigned count;
	char *end;

	/* Each number of the list. */
	count = 0;
	while (*text != '\0' && count < most) {
		values[count] = strtod(text, &end);
		if (end == text)
			break;

		/* Past the number and its comma. */
		count++;
		text = end;
		if (*text == ',')
			text++;
	}

	/* The count of values read. */
	return count;
}
