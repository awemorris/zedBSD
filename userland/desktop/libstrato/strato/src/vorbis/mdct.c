/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * StratoHAL
 * Vorbis inverse MDCT
 */

/*-
 * SPDX-License-Identifier: Zlib
 *
 * Copyright (C) 2026 Awe Morris
 *
 * This software is provided 'as-is', without any express or implied
 * warranty. In no event will the authors be held liable for any damages
 * arising from the use of this software.
 *
 * Permission is granted to anyone to use this software for any purpose,
 * including commercial applications, and to alter it and redistribute it
 * freely, subject to the following restrictions:
 *
 * 1. The origin of this software must not be misrepresented; you must not
 *      claim that you wrote the original software. If you use this software
 *      in a product, an acknowledgment in the product documentation would be
 *      appreciated but is not required.
 * 2. Altered source versions must be plainly marked as such, and must not
 *      misrepresented as being the original software.
 * 3. This notice may not be removed or altered from any source distribution.
 */

/*
 * Vorbis I specification section 4.3.7 unwindowed inverse MDCT implemented via
 * pre-rotation, an N/4-point complex radix-2 FFT, and post-rotation.
 */

#include "internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Mathematical constant pi in double precision for twiddle table setup. */
#define VORBIS_MDCT_PI	3.14159265358979323846

static int mdct_is_valid_size(unsigned n);
static unsigned mdct_bitrev(unsigned x, unsigned bits);
static void mdct_build_tables(struct strato_mdct *m);
static void mdct_fft(const struct strato_mdct *m, float *fft_buf);

/*
 * Initializes an N-point inverse MDCT plan (N power of 2 in 64..8192).
 *
 * Returns 0 on success or a negative error code on invalid size or OOM.
 */
int
strato_mdct_init(
	struct strato_vorbis *v,
	struct strato_mdct *m,
	unsigned n)
{
	unsigned q;
	unsigned log2_q;
	unsigned tmp;
	int valid;

	/* Rejects missing state pointers or block sizes outside Vorbis I bounds. */
	if (v == NULL || m == NULL)
		return STRATO_VORBIS_ERR_CORRUPT;

	valid = mdct_is_valid_size(n);
	if (valid == 0)
		return STRATO_VORBIS_ERR_CORRUPT;

	/* Clears the plan so partial cleanup on OOM is safe. */
	memset(m, 0, sizeof(*m));
	q = n / 4U;

	/* Computes log2(N/4) for radix-2 stages and bit-reversal width. */
	log2_q = 0U;
	tmp = q;
	while (tmp > 1U) {
		log2_q++;
		tmp >>= 1U;
	}

	m->n = n;
	m->log2_q = log2_q;

	/* Allocates the bit-reversal table and twiddle arrays within the stream budget. */
	m->bitrev = strato_vorbis_alloc(v, (size_t)q, sizeof(*m->bitrev));
	if (m->bitrev == NULL) {
		strato_mdct_cleanup(m);
		return STRATO_VORBIS_ERR_NOMEM;
	}

	m->pre_cos = strato_vorbis_alloc(v, (size_t)q, sizeof(*m->pre_cos));
	if (m->pre_cos == NULL) {
		strato_mdct_cleanup(m);
		return STRATO_VORBIS_ERR_NOMEM;
	}

	m->pre_sin = strato_vorbis_alloc(v, (size_t)q, sizeof(*m->pre_sin));
	if (m->pre_sin == NULL) {
		strato_mdct_cleanup(m);
		return STRATO_VORBIS_ERR_NOMEM;
	}

	m->post_cos = strato_vorbis_alloc(v, (size_t)q, sizeof(*m->post_cos));
	if (m->post_cos == NULL) {
		strato_mdct_cleanup(m);
		return STRATO_VORBIS_ERR_NOMEM;
	}

	m->post_sin = strato_vorbis_alloc(v, (size_t)q, sizeof(*m->post_sin));
	if (m->post_sin == NULL) {
		strato_mdct_cleanup(m);
		return STRATO_VORBIS_ERR_NOMEM;
	}

	m->fft_cos = strato_vorbis_alloc(v, (size_t)(q / 2U), sizeof(*m->fft_cos));
	if (m->fft_cos == NULL) {
		strato_mdct_cleanup(m);
		return STRATO_VORBIS_ERR_NOMEM;
	}

	m->fft_sin = strato_vorbis_alloc(v, (size_t)(q / 2U), sizeof(*m->fft_sin));
	if (m->fft_sin == NULL) {
		strato_mdct_cleanup(m);
		return STRATO_VORBIS_ERR_NOMEM;
	}

	/* Populates bit-reversal indices and double-precision trig tables. */
	mdct_build_tables(m);

	/* Succeeded: inverse MDCT tables are ready for use. */
	return 0;
}

/*
 * Releases all heap tables owned by an inverse MDCT plan.
 */
void
strato_mdct_cleanup(
	struct strato_mdct *m)
{
	/* Allows NULL to be cleaned up safely. */
	if (m == NULL)
		return;

	/* Frees all allocated tables and zeroes metadata fields. */
	free(m->bitrev);
	free(m->pre_cos);
	free(m->pre_sin);
	free(m->post_cos);
	free(m->post_sin);
	free(m->fft_cos);
	free(m->fft_sin);
	memset(m, 0, sizeof(*m));
}

/*
 * Computes the unwindowed N-point inverse MDCT from n/2 spectrum samples in
 * into n time-domain samples out.
 */
void
strato_mdct_inverse(
	const struct strato_mdct *m,
	const float *in,
	float *out)
{
	unsigned n;
	unsigned half_n;
	unsigned q;
	unsigned half_q;
	unsigned r;
	unsigned p;
	unsigned qp;
	unsigned b;
	float *fft_buf;
	float xr;
	float xi;
	float c;
	float s;
	float zp_re;
	float zp_im;
	float zq_re;
	float zq_im;
	float up_re;
	float up_im;
	float uq_re;
	float uq_im;

	/* Guards against uninitialized plans or missing buffers. */
	if (m == NULL || in == NULL || out == NULL || m->n == 0U || m->bitrev == NULL)
		return;

	n = m->n;
	half_n = n / 2U;
	q = n / 4U;
	half_q = q / 2U;

	/*
	 * Places the N/4 complex FFT input in the upper half of out so even an
	 * aliased in == out call consumes all spectrum inputs before overwriting.
	 */
	fft_buf = out + half_n;

	/* Pre-rotates spectrum pairs and scatters them in bit-reversed order. */
	for (r = 0U; r < q; r++) {
		xr = in[2U * r];
		xi = -in[half_n - 1U - 2U * r];
		c = m->pre_cos[r];
		s = m->pre_sin[r];
		b = (unsigned)m->bitrev[r];
		fft_buf[2U * b] = xr * c - xi * s;
		fft_buf[2U * b + 1U] = xr * s + xi * c;
	}

	/* Executes the N/4-point complex radix-2 FFT in place inside fft_buf. */
	mdct_fft(m, fft_buf);

	/*
	 * Post-rotates paired bins (p, q - 1 - p) and expands all four symmetric
	 * time-domain quadrants in place without clobbering unread FFT outputs.
	 */
	for (p = 0U; p < half_q; p++) {
		qp = q - 1U - p;

		zp_re = fft_buf[2U * p];
		zp_im = fft_buf[2U * p + 1U];
		zq_re = fft_buf[2U * qp];
		zq_im = fft_buf[2U * qp + 1U];

		c = m->post_cos[p];
		s = m->post_sin[p];
		up_re = zp_re * c - zp_im * s;
		up_im = zp_re * s + zp_im * c;

		c = m->post_cos[qp];
		s = m->post_sin[qp];
		uq_re = zq_re * c - zq_im * s;
		uq_im = zq_re * s + zq_im * c;

		out[2U * p] = up_re;
		out[2U * qp + 1U] = -up_re;
		out[half_n + 2U * p] = -up_im;
		out[half_n + 2U * qp + 1U] = -up_im;

		out[2U * qp] = uq_re;
		out[2U * p + 1U] = -uq_re;
		out[half_n + 2U * qp] = -uq_im;
		out[half_n + 2U * p + 1U] = -uq_im;
	}
}

/* Returns non-zero if n is a power of two within Vorbis I blocksize bounds. */
static int
mdct_is_valid_size(
	unsigned n)
{
	/* Enforces [64, 8192] range. */
	if (n < STRATO_VORBIS_MIN_BLOCKSIZE || n > STRATO_VORBIS_MAX_BLOCKSIZE)
		return 0;

	/* Verifies power-of-two size. */
	if ((n & (n - 1U)) != 0U)
		return 0;

	/* Succeeded: blocksize is valid for Vorbis I IMDCT. */
	return 1;
}

/* Reverses the low bits bits of x. */
static unsigned
mdct_bitrev(
	unsigned x,
	unsigned bits)
{
	unsigned rev;
	unsigned i;

	/* Shifts bits from LSB of x into LSB of rev. */
	rev = 0U;
	for (i = 0U; i < bits; i++) {
		rev = (rev << 1U) | (x & 1U);
		x >>= 1U;
	}

	/* Succeeded: returns bit-reversed index. */
	return rev;
}

/* Populates pre-rotation, post-rotation, FFT twiddle, and bit-reversal tables. */
static void
mdct_build_tables(
	struct strato_mdct *m)
{
	unsigned q;
	unsigned half_q;
	unsigned i;
	double dq;
	double angle;

	q = m->n / 4U;
	half_q = q / 2U;
	dq = (double)q;

	/* Precomputes bit-reversal indices and pre/post-rotation trig values. */
	for (i = 0U; i < q; i++) {
		m->bitrev[i] = (uint16_t)mdct_bitrev(i, m->log2_q);

		angle = VORBIS_MDCT_PI * (double)i +
			VORBIS_MDCT_PI * (double)i / (2.0 * dq) +
			VORBIS_MDCT_PI / (8.0 * dq);
		m->pre_cos[i] = (float)cos(angle);
		m->pre_sin[i] = (float)sin(angle);

		angle = VORBIS_MDCT_PI * (double)i / (2.0 * dq) + VORBIS_MDCT_PI / 4.0;
		m->post_cos[i] = (float)cos(angle);
		m->post_sin[i] = (float)sin(angle);
	}

	/* Precomputes radix-2 FFT twiddles exp(+2*pi*i*k / Q). */
	for (i = 0U; i < half_q; i++) {
		angle = (2.0 * VORBIS_MDCT_PI * (double)i) / dq;
		m->fft_cos[i] = (float)cos(angle);
		m->fft_sin[i] = (float)sin(angle);
	}
}

/* Runs an in-place decimation-in-time radix-2 complex FFT of length N/4. */
static void
mdct_fft(
	const struct strato_mdct *m,
	float *fft_buf)
{
	unsigned q;
	unsigned stage;
	unsigned half_step;
	unsigned full_step;
	unsigned tw_step;
	unsigned group;
	unsigned k;
	unsigned tw_idx;
	unsigned i0;
	unsigned i1;
	float wc;
	float ws;
	float ar;
	float ai;
	float br;
	float bi;
	float tr;
	float ti;

	q = m->n / 4U;

	/* Applies each radix-2 butterfly stage across the bit-reversed array. */
	for (stage = 1U; stage <= m->log2_q; stage++) {
		half_step = 1U << (stage - 1U);
		full_step = half_step << 1U;
		tw_step = q >> stage;

		for (group = 0U; group < q; group += full_step) {
			for (k = 0U; k < half_step; k++) {
				tw_idx = k * tw_step;
				wc = m->fft_cos[tw_idx];
				ws = m->fft_sin[tw_idx];

				i0 = 2U * (group + k);
				i1 = 2U * (group + k + half_step);

				ar = fft_buf[i0];
				ai = fft_buf[i0 + 1U];
				br = fft_buf[i1];
				bi = fft_buf[i1 + 1U];

				tr = br * wc - bi * ws;
				ti = br * ws + bi * wc;

				fft_buf[i0] = ar + tr;
				fft_buf[i0 + 1U] = ai + ti;
				fft_buf[i1] = ar - tr;
				fft_buf[i1 + 1U] = ai - ti;
			}
		}
	}
}
