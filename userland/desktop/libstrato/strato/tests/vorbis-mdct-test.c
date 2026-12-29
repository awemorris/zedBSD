/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit test for Vorbis I inverse MDCT (N = 64..8192) comparing the
 * N/4-FFT implementation against the double-precision definition formula.
 */

#include "vorbis/internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Mathematical constant pi in double precision for reference IMDCT. */
#define TEST_PI		3.14159265358979323846

/* Counts failed assertions across all test cases. */
static int test_failures;

static void check_cond(int cond, const char *name);
static uint32_t next_rng(uint32_t *state);
static void ref_imdct(const float *in, double *out, unsigned n);
static void verify_mdct_case(const struct strato_mdct *m, const float *in, const char *label);
static void test_mdct_sizes(void);
static void test_mdct_invalid_and_inplace(void);

int
main(void)
{
	/* Tests all required Vorbis blocksizes and edge conditions. */
	test_mdct_sizes();
	test_mdct_invalid_and_inplace();

	/* Reports overall pass/fail status. */
	if (test_failures != 0) {
		fprintf(stderr, "vorbis-mdct-test: %d failure(s)\n", test_failures);
		return 1;
	}

	printf("vorbis-mdct-test: PASS\n");
	return 0;
}

/* Records a failure message if cond is false. */
static void
check_cond(
	int cond,
	const char *name)
{
	/* Prints failing check name without aborting remaining tests. */
	if (cond == 0) {
		fprintf(stderr, "FAIL: %s\n", name);
		test_failures++;
	}
}

/* Generates deterministic pseudo-random numbers via 32-bit xorshift. */
static uint32_t
next_rng(
	uint32_t *state)
{
	uint32_t x;

	x = *state;
	x ^= x << 13U;
	x ^= x >> 17U;
	x ^= x << 5U;
	*state = x;

	/* Returns updated state as next pseudo-random sample. */
	return x;
}

/* Computes the Vorbis I section 4.3.7 inverse MDCT by double-precision nested loop. */
static void
ref_imdct(
	const float *in,
	double *out,
	unsigned n)
{
	unsigned half_n;
	unsigned i;
	unsigned k;
	double dn;
	double qn;
	double sum;
	double angle_base;

	half_n = n / 2U;
	dn = (double)n;
	qn = dn / 4.0;

	/* Evaluates the direct cosine sum for every output time sample. */
	for (i = 0U; i < n; i++) {
		sum = 0.0;
		angle_base = (2.0 * TEST_PI / dn) * ((double)i + 0.5 + qn);
		for (k = 0U; k < half_n; k++)
			sum += (double)in[k] * cos(angle_base * ((double)k + 0.5));

		out[i] = sum;
	}
}

/* Compares strato_mdct_inverse against the double reference within 1e-5 relative error. */
static void
verify_mdct_case(
	const struct strato_mdct *m,
	const float *in,
	const char *label)
{
	unsigned n;
	unsigned i;
	float *got;
	double *ref;
	double max_ref;
	double max_abs;
	double diff;
	double sum_sq_err;
	double sum_sq_ref;
	double l2_rel;
	double norm_rel;
	char msg[128];

	n = m->n;
	got = malloc((size_t)n * sizeof(*got));
	ref = malloc((size_t)n * sizeof(*ref));
	check_cond(got != NULL && ref != NULL, "verify_alloc");
	if (got == NULL || ref == NULL) {
		free(got);
		free(ref);
		return;
	}

	/* Runs both the N/4-FFT IMDCT and the double-precision reference. */
	strato_mdct_inverse(m, in, got);
	ref_imdct(in, ref, n);

	max_ref = 0.0;
	max_abs = 0.0;
	sum_sq_err = 0.0;
	sum_sq_ref = 0.0;
	for (i = 0U; i < n; i++) {
		if (fabs(ref[i]) > max_ref)
			max_ref = fabs(ref[i]);

		diff = fabs((double)got[i] - ref[i]);
		if (diff > max_abs)
			max_abs = diff;

		sum_sq_err += diff * diff;
		sum_sq_ref += ref[i] * ref[i];
	}

	norm_rel = max_ref > 0.0 ? max_abs / max_ref : max_abs;
	l2_rel = sum_sq_ref > 0.0 ? sqrt(sum_sq_err / sum_sq_ref) : sqrt(sum_sq_err);
	sprintf(msg, "%s_norm_rel_%g", label, norm_rel);
	check_cond(norm_rel <= 1e-5, msg);
	sprintf(msg, "%s_l2_rel_%g", label, l2_rel);
	check_cond(l2_rel <= 1e-5, msg);

	free(got);
	free(ref);
}

/* Tests N = 64, 128, 256, 2048, and 8192 on random vectors and unit impulses. */
static void
test_mdct_sizes(void)
{
	static const unsigned sizes[5] = { 64U, 128U, 256U, 2048U, 8192U };
	size_t s_idx;
	unsigned n;
	unsigned half_n;
	unsigned k;
	struct strato_vorbis v;
	struct strato_mdct m;
	float *in;
	uint32_t rng;
	uint32_t rval;
	char label[64];
	int rc;

	rng = 0x12345678U;

	/* Verifies each blocksize on random data, unit impulses, and zero input. */
	for (s_idx = 0U; s_idx < 5U; s_idx++) {
		n = sizes[s_idx];
		half_n = n / 2U;

		memset(&v, 0, sizeof(v));
		rc = strato_mdct_init(&v, &m, n);
		sprintf(label, "init_%u", n);
		check_cond(rc == 0, label);
		check_cond(v.mem_used <= STRATO_VORBIS_MAX_ALLOC, "mdct_mem_budget");
		if (rc != 0)
			continue;

		in = malloc((size_t)half_n * sizeof(*in));
		check_cond(in != NULL, "in_alloc");
		if (in == NULL) {
			strato_mdct_cleanup(&m);
			continue;
		}

		/* Random spectrum vector in [-1.0, 1.0]. */
		for (k = 0U; k < half_n; k++) {
			rval = next_rng(&rng);
			in[k] = ((float)(rval & 0xffffU) / 32767.5f) - 1.0f;
		}
		sprintf(label, "rand_%u", n);
		verify_mdct_case(&m, in, label);

		/* Single unit impulse at bin 0. */
		memset(in, 0, (size_t)half_n * sizeof(*in));
		in[0] = 1.0f;
		sprintf(label, "imp0_%u", n);
		verify_mdct_case(&m, in, label);

		/* Single unit impulse at bin 1. */
		memset(in, 0, (size_t)half_n * sizeof(*in));
		in[1] = 1.0f;
		sprintf(label, "imp1_%u", n);
		verify_mdct_case(&m, in, label);

		/* Single unit impulse at bin N/4. */
		memset(in, 0, (size_t)half_n * sizeof(*in));
		in[n / 4U] = 1.0f;
		sprintf(label, "impq_%u", n);
		verify_mdct_case(&m, in, label);

		/* Single unit impulse at highest bin N/2 - 1. */
		memset(in, 0, (size_t)half_n * sizeof(*in));
		in[half_n - 1U] = 1.0f;
		sprintf(label, "implast_%u", n);
		verify_mdct_case(&m, in, label);

		/* All-zero spectrum vector. */
		memset(in, 0, (size_t)half_n * sizeof(*in));
		sprintf(label, "zero_%u", n);
		verify_mdct_case(&m, in, label);

		free(in);
		strato_mdct_cleanup(&m);
	}
}

/* Tests invalid block sizes and in-place aliased in == out execution. */
static void
test_mdct_invalid_and_inplace(void)
{
	struct strato_vorbis v;
	struct strato_mdct m;
	float buf[256];
	float out[256];
	unsigned i;
	int match;

	/* Rejects NULL pointers, non-power-of-two, and out-of-range sizes. */
	memset(&v, 0, sizeof(v));
	check_cond(strato_mdct_init(NULL, &m, 256U) < 0, "null_v");
	check_cond(strato_mdct_init(&v, NULL, 256U) < 0, "null_m");
	check_cond(strato_mdct_init(&v, &m, 0U) < 0, "size_0");
	check_cond(strato_mdct_init(&v, &m, 32U) < 0, "size_32");
	check_cond(strato_mdct_init(&v, &m, 100U) < 0, "size_100");
	check_cond(strato_mdct_init(&v, &m, 16384U) < 0, "size_16384");

	/* Verifies in == out aliasing produces identical output to out-of-place. */
	check_cond(strato_mdct_init(&v, &m, 256U) == 0, "init_256_alias");
	memset(buf, 0, sizeof(buf));
	for (i = 0U; i < 128U; i++)
		buf[i] = (float)(i + 1U) * 0.01f;

	strato_mdct_inverse(&m, buf, out);
	strato_mdct_inverse(&m, buf, buf);

	match = 1;
	for (i = 0U; i < 256U; i++) {
		if (fabs((double)buf[i] - (double)out[i]) > 1e-6) {
			match = 0;
			break;
		}
	}
	check_cond(match != 0, "inplace_alias_match");

	strato_mdct_cleanup(&m);
}
