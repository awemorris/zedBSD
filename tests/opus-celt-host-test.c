/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the band shapes and the synthesis of the CELT layer
 * (tests/opus-celt-host-test.sh): the inverse MDCT against its plain formula.
 * The synthesis is included as source, so that its transform can be reached.
 */

#include "userland/desktop/libmedia/opus/opus-celt-synth.c"

#include <stdio.h>
#include <stdlib.h>

/* The largest difference of the fast transform from the plain formula. */
#define TEST_TRANSFORM_ERROR	1.0e-5

/* The checks made and the failures. */
static unsigned long test_checks;
static unsigned long test_failures;

static void test_check(int ok, const char *what, unsigned long at);
static double test_uniform(uint32_t *seed);
static void test_transform(void);

int
main(void)
{
	/* The fast inverse transform is the plain one. */
	test_transform();

	/* The result of the run. */
	if (test_failures != 0UL) {
		printf("opus-celt-host-test: FAIL (%lu of %lu checks)\n", test_failures, test_checks);
		return 1;
	}

	/* Every check held. */
	printf("opus-celt-host-test: PASS (%lu checks)\n", test_checks);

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

	error = media_opus_celt_synth_prepare();
	test_check(error == 0, "synth tables", 0);

	seed = 7U;
	for (shift = 0; shift < 4U; shift++) {
		length = MEDIA_OPUS_CELT_OVERLAP << shift;
		for (bin = 0; bin < length; bin++)
			coefficients[bin] = (float)(test_uniform(&seed) / 16.0);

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

			window = 1.0;
			if (index < MEDIA_OPUS_CELT_OVERLAP) {
				phase = sin(OPUS_CELT_PI * ((double)index + 0.5) / 240.0);
				window = sin(OPUS_CELT_PI / 2.0 * phase * phase);
			} else if (index >= length) {
				phase = sin(OPUS_CELT_PI * ((double)(119U - (index - length)) + 0.5) / 240.0);
				window = sin(OPUS_CELT_PI / 2.0 * phase * phase);
			}

			difference = fabs(plain * window - (double)work.segment[index]);
			if (difference > largest)
				largest = difference;
		}

		printf("inverse transform of %u: largest difference %g\n", length, largest);
		test_check(largest <= TEST_TRANSFORM_ERROR, "inverse transform", shift);
	}
}
