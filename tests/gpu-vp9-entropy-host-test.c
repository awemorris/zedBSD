/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host check of the VP9 frame contexts kept in software
 * (src/drivers/gpu/video/vp9-entropy.c): the compressed headers and the
 * adaptation of eight pictures against a model of the specification, headers
 * that end early or are not headers, the table of the changes, the padding
 * after a header, a lost picture, and random headers and counts.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The source itself, for the checks of its table and its changes. */
#include "drivers/gpu/video/vp9-entropy.c"

/* One picture of the vectors: what it is, its header and what it leaves. */
struct vector {
	uint32_t flags, context, reset, filter, quantizer, sign_bias;	/* the picture; the deltas are 0 */
	const uint8_t *header;
	size_t bytes;
	uint32_t seed;			/* of the counts */
	uint32_t used;			/* the context */
	uint32_t transform_mode, reference_mode, fixed, variable[2];
	uint32_t frame_crc;		/* CRC-32 of the picture's probabilities */
	uint32_t contexts_crc;		/* CRC-32 of the four contexts after its end */
};

#include "gpu-vp9-entropy-vectors.h"

#define VECTORS (sizeof(vectors) / sizeof(vectors[0]))
#define COUNT_WORDS (sizeof(struct drv_gpu_vp9_counts) / sizeof(uint32_t))

/* The random headers of the last check, and the longest of them. */
#define RANDOM_HEADERS 100000U
#define RANDOM_BYTES_MAX 400U

/* Count of checks run and failed. */
static int g_checks;
static int g_failures;

/* The states and counts are too large for the stack. */
static struct drv_gpu_vp9_entropy g_entropy;
static struct drv_gpu_vp9_entropy g_other;
static struct drv_gpu_vp9_entropy_frame g_frame;
static struct drv_gpu_vp9_entropy_frame g_other_frame;
static struct drv_gpu_vp9_counts g_counts;

static void check(const char *name, uint32_t index, int ok);
static uint32_t crc32_bytes(const void *data, size_t size);
static void make_picture(const struct vector *vector, struct drv_gpu_vp9_picture *picture);
static void make_counts(uint32_t seed);
static uint32_t next_random(uint32_t *state);
static int in_range(const struct drv_gpu_vp9_probabilities *probabilities);
static int run_picture(struct drv_gpu_vp9_entropy *entropy, const struct vector *vector, struct drv_gpu_vp9_entropy_frame *frame);
static void test_vectors(void);
static void test_truncations(void);
static void test_table(void);
static void test_padding(void);
static void test_lost(void);
static void test_random(void);

/* Records one check of one case. */
static void
check(
	const char *name,
	uint32_t index,
	int ok)
{
	g_checks++;
	if (ok)
		return;

	g_failures++;
	if (g_failures <= 20)
		printf("FAIL %s %u\n", name, (unsigned)index);
}

/* The IEEE CRC-32 of some bytes, as zlib computes it. */
static uint32_t
crc32_bytes(
	const void *data,
	size_t size)
{
	const uint8_t *bytes;
	uint32_t crc;
	size_t index;
	unsigned bit;

	bytes = data;
	crc = 0xffffffffU;

	/* The reflected polynomial, one bit at a time. */
	for (index = 0U; index < size; index++) {
		crc ^= bytes[index];
		for (bit = 0U; bit < 8U; bit++) {
			if ((crc & 1U) != 0U)
				crc = (crc >> 1) ^ 0xedb88320U;
			else
				crc >>= 1;
		}
	}

	return crc ^ 0xffffffffU;
}

/* The picture a vector describes. */
static void
make_picture(
	const struct vector *vector,
	struct drv_gpu_vp9_picture *picture)
{
	memset(picture, 0, sizeof(*picture));
	picture->flags = vector->flags;
	picture->context = vector->context;
	picture->reset_context = vector->reset;
	picture->filter = vector->filter;
	picture->quantizer = vector->quantizer;
	picture->sign_bias = vector->sign_bias;
}

/* The counts of a case, word by word, by the generator the model uses. */
static void
make_counts(
	uint32_t seed)
{
	uint32_t *words;
	uint32_t state;
	uint32_t value;
	size_t index;

	words = (uint32_t *)&g_counts;
	state = seed;

	for (index = 0U; index < COUNT_WORDS; index++) {
		state = state * 1103515245U + 12345U;
		value = (state >> 16) % 40U;
		if (value == 39U)
			value = 0xffffffffU;
		else if (value < 8U)
			value = 0U;
		words[index] = value;
	}
}

/* A step of a small generator for the random headers. */
static uint32_t
next_random(
	uint32_t *state)
{
	*state ^= *state << 13;
	*state ^= *state >> 17;
	*state ^= *state << 5;
	return *state;
}

/* Whether every probability a picture can read is 1 to 255. */
static int
in_range(
	const struct drv_gpu_vp9_probabilities *probabilities)
{
	const uint8_t *bytes;
	size_t index;
	size_t offset;
	size_t coefficient_first;
	size_t coefficient_end;
	size_t entry;

	bytes = (const uint8_t *)probabilities;
	coefficient_first = offsetof(struct drv_gpu_vp9_probabilities, coefficient);
	coefficient_end = coefficient_first + sizeof(probabilities->coefficient);

	for (index = 0U; index < sizeof(*probabilities); index++) {
		/* The three unused contexts of band 0 stay zero: 6 bands of 6 contexts of 3 nodes. */
		if (index >= coefficient_first && index < coefficient_end) {
			offset = index - coefficient_first;
			entry = offset % (6U * 6U * 3U);
			if (entry >= 3U * 3U && entry < 6U * 3U) {
				if (bytes[index] != 0U)
					return 0;
				continue;
			}
		}

		if (bytes[index] == 0U)
			return 0;
	}

	return 1;
}

/* Decodes one vector's picture: its begin and, with the model's counts, its end. */
static int
run_picture(
	struct drv_gpu_vp9_entropy *entropy,
	const struct vector *vector,
	struct drv_gpu_vp9_entropy_frame *frame)
{
	struct drv_gpu_vp9_picture picture;
	int error;
	bool adapts;

	make_picture(vector, &picture);
	error = drv_gpu_vp9_entropy_begin(entropy, &picture, vector->header, (uint32_t)vector->bytes, frame);
	if (error != 0)
		return error;

	/* A picture that does not adapt has no counts to fetch. */
	adapts = drv_gpu_vp9_entropy_adapts(&picture);
	make_counts(vector->seed);
	drv_gpu_vp9_entropy_end(entropy, &picture, frame, adapts ? &g_counts : NULL);

	return 0;
}

/* The eight pictures in order. */
static void
test_vectors(void)
{
	const struct vector *vector;
	uint32_t index;
	int error;

	check("probabilities have no padding", 0U, sizeof(struct drv_gpu_vp9_probabilities) == 2039U);

	drv_gpu_vp9_entropy_reset(&g_entropy);
	for (index = 0U; index < VECTORS; index++) {
		vector = &vectors[index];
		error = run_picture(&g_entropy, vector, &g_frame);
		check("vector accepted", index, error == 0);
		check("vector context", index, g_frame.context == vector->used);
		check("vector transform mode", index, g_frame.transform_mode == vector->transform_mode);
		check("vector reference mode", index, g_frame.reference_mode == vector->reference_mode);
		check("vector fixed reference", index, g_frame.fixed_reference == vector->fixed);
		check("vector variable reference", index,
		    g_frame.variable_reference[0] == vector->variable[0] &&
		    g_frame.variable_reference[1] == vector->variable[1]);
		check("vector probabilities", index,
		    crc32_bytes(&g_frame.probabilities, sizeof(g_frame.probabilities)) == vector->frame_crc);
		check("vector contexts", index,
		    crc32_bytes(g_entropy.contexts, sizeof(g_entropy.contexts)) == vector->contexts_crc);
	}
}

/* Every shorter piece of every header, and a header whose first bit is 1. */
static void
test_truncations(void)
{
	const struct vector *vector;
	struct drv_gpu_vp9_picture picture;
	uint8_t *piece;
	uint32_t index;
	size_t length;
	int error;

	for (index = 0U; index < VECTORS; index++) {
		vector = &vectors[index];
		make_picture(vector, &picture);
		drv_gpu_vp9_entropy_reset(&g_entropy);

		/* A block of the exact size, so a read past it is seen. */
		for (length = 0U; length < vector->bytes; length++) {
			piece = malloc(length);
			if (length != 0U) {
				if (piece == NULL) {
					check("memory", index, 0);
					return;
				}
				memcpy(piece, vector->header, length);
			}
			error = drv_gpu_vp9_entropy_begin(&g_entropy, &picture, piece, (uint32_t)length, &g_frame);
			check("truncated header", index, error == EBADMSG);
			free(piece);
		}

		/* The marker bit of the first byte. */
		piece = malloc(vector->bytes);
		if (piece == NULL) {
			check("memory", index, 0);
			return;
		}
		memcpy(piece, vector->header, vector->bytes);
		piece[0] |= 0x80U;
		error = drv_gpu_vp9_entropy_begin(&g_entropy, &picture, piece, (uint32_t)vector->bytes, &g_frame);
		check("marker bit", index, error == EBADMSG);
		free(piece);
	}
}

/* The table of the changes as it is built, and every change of every probability. */
static void
test_table(void)
{
	uint8_t expected[255];
	uint32_t count;
	uint32_t value;
	uint32_t index;
	uint32_t delta;
	uint32_t probability;
	int first;
	int ok;

	/* 7 to 254 in steps of 13. */
	count = 0U;
	for (value = 7U; value <= 254U; value += 13U)
		expected[count++] = (uint8_t)value;
	check("table's first part", count, count == 20U);

	/* Then the rest of 1 to 253, then 253. */
	for (value = 1U; value <= 253U; value++) {
		first = 0;
		for (index = 0U; index < 20U; index++) {
			if (expected[index] == value)
				first = 1;
		}
		if (first == 0)
			expected[count++] = (uint8_t)value;
	}
	expected[count++] = 253U;
	check("table's size", count, count == 255U);

	for (index = 0U; index < 255U; index++)
		check("table's value", index, vp9_delta_values[index] == expected[index]);

	/* Every change of every probability stays a probability. */
	ok = 1;
	for (delta = 0U; delta <= 254U; delta++) {
		for (probability = 1U; probability <= 255U; probability++) {
			if (vp9_remap(delta, probability) == 0U)
				ok = 0;
		}
	}
	check("changes are 1 to 255", 0U, ok);

	/*
	 * Worked by hand: index 0 stands for 7, which is below 2 * 127 and odd,
	 * so 1 + (127 - 4); index 254 stands for 253, beyond 2 * 0, so 1 + 253;
	 * from 255 the count is from the top, so 255 - 7.
	 */
	check("change of 128", 0U, vp9_remap(0U, 128U) == 124U);
	check("change of 1", 254U, vp9_remap(254U, 1U) == 254U);
	check("change of 255", 0U, vp9_remap(0U, 255U) == 248U);
}

/* A header with padding that is not zero is the same header. */
static void
test_padding(void)
{
	const struct vector *vector;
	struct drv_gpu_vp9_picture picture;
	uint8_t *longer;
	int error;

	vector = &vectors[0];
	make_picture(vector, &picture);
	longer = malloc(vector->bytes + 1U);
	if (longer == NULL) {
		check("memory", 0U, 0);
		return;
	}
	memcpy(longer, vector->header, vector->bytes);
	longer[vector->bytes] = 0xffU;

	drv_gpu_vp9_entropy_reset(&g_entropy);
	error = drv_gpu_vp9_entropy_begin(&g_entropy, &picture, longer, (uint32_t)vector->bytes + 1U, &g_frame);
	check("padded header accepted", 0U, error == 0);
	check("padded header's probabilities", 0U,
	    crc32_bytes(&g_frame.probabilities, sizeof(g_frame.probabilities)) == vector->frame_crc);
	check("padded header's transform mode", 0U, g_frame.transform_mode == vector->transform_mode);
	free(longer);
}

/* After a lost picture an inter frame starts as after a reset. */
static void
test_lost(void)
{
	int error;

	/* Contexts that have adapted, with a key frame last. */
	drv_gpu_vp9_entropy_reset(&g_entropy);
	error = run_picture(&g_entropy, &vectors[1], &g_frame);
	check("before the loss", 1U, error == 0);
	error = run_picture(&g_entropy, &vectors[0], &g_frame);
	check("before the loss", 0U, error == 0);
	drv_gpu_vp9_entropy_lost(&g_entropy);

	drv_gpu_vp9_entropy_reset(&g_other);
	error = run_picture(&g_entropy, &vectors[1], &g_frame);
	check("after the loss", 1U, error == 0);
	error = run_picture(&g_other, &vectors[1], &g_other_frame);
	check("after a reset", 1U, error == 0);

	check("same probabilities", 1U,
	    memcmp(&g_frame.probabilities, &g_other_frame.probabilities, sizeof(g_frame.probabilities)) == 0);
	check("same contexts", 1U, memcmp(g_entropy.contexts, g_other.contexts, sizeof(g_entropy.contexts)) == 0);
}

/* Random headers and counts: nothing breaks and every probability stays one. */
static void
test_random(void)
{
	struct drv_gpu_vp9_picture picture;
	uint8_t *header;
	uint32_t *words;
	uint32_t state;
	uint32_t index;
	uint32_t accepted;
	uint32_t length;
	uint32_t byte;
	uint32_t context;
	size_t word;
	int error;
	int ok;

	state = 0x2545f491U;
	accepted = 0U;
	words = (uint32_t *)&g_counts;
	drv_gpu_vp9_entropy_reset(&g_entropy);

	for (index = 0U; index < RANDOM_HEADERS; index++) {
		length = 1U + next_random(&state) % RANDOM_BYTES_MAX;
		header = malloc(length);
		if (header == NULL) {
			check("memory", index, 0);
			return;
		}
		for (byte = 0U; byte < length; byte++)
			header[byte] = (uint8_t)next_random(&state);

		/* Any picture the check of the picture could let through. */
		memset(&picture, 0, sizeof(picture));
		picture.flags = next_random(&state) & (DRV_GPU_VP9_ERROR_RESILIENT | DRV_GPU_VP9_INTRA_ONLY |
		    DRV_GPU_VP9_HIGH_PRECISION | DRV_GPU_VP9_REFRESH_CONTEXT | DRV_GPU_VP9_PARALLEL | DRV_GPU_VP9_KEY);
		picture.context = next_random(&state) % 4U;
		picture.reset_context = next_random(&state) % 4U;
		picture.filter = next_random(&state) % 5U;
		picture.quantizer = next_random(&state) % 2U;
		picture.sign_bias = next_random(&state) & 0xeU;

		error = drv_gpu_vp9_entropy_begin(&g_entropy, &picture, header, length, &g_frame);
		free(header);
		if (error != 0) {
			check("random header's error", index, error == EBADMSG);
			drv_gpu_vp9_entropy_lost(&g_entropy);
			continue;
		}
		accepted++;

		/* Counts of any size, some of them the greatest. */
		for (word = 0U; word < COUNT_WORDS; word++) {
			words[word] = next_random(&state);
			if ((words[word] & 3U) == 0U)
				words[word] = 0xffffffffU;
			else if ((words[word] & 3U) == 1U)
				words[word] %= 64U;
		}
		drv_gpu_vp9_entropy_end(&g_entropy, &picture, &g_frame, &g_counts);

		ok = in_range(&g_frame.probabilities);
		check("random header's probabilities", index, ok);

		/* Only a picture kept in a context writes one. */
		if (g_entropy.needs_reset == 0U) {
			context = g_frame.context;
			ok = in_range(&g_entropy.contexts[context]);
			check("random counts' context", index, ok);
		}
	}

	printf("random headers accepted: %u of %u\n", (unsigned)accepted, (unsigned)RANDOM_HEADERS);
	check("random headers reach the adaptation", 0U, accepted > RANDOM_HEADERS / 10U);
}

/* Runs the checks and reports the result. */
int
main(void)
{
	test_vectors();
	test_truncations();
	test_table();
	test_padding();
	test_lost();
	test_random();

	if (g_failures != 0) {
		printf("gpu-vp9-entropy-host-test: FAIL (%d of %d)\n", g_failures, g_checks);
		return 1;
	}

	printf("gpu-vp9-entropy-host-test: PASS (%d checks)\n", g_checks);
	return 0;
}
