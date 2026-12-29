/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * StratoHAL
 * Vorbis floor parser, packet decoder, and curve synthesizer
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
 * Vorbis I specification sections 6, 7, 9.2, and 10.1 floor 0 and floor 1
 * setup parsing, packet decoding, and spectral envelope curve synthesis.
 */

#include "internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Mathematical constant pi in double precision for Bark map cos tables. */
#define VORBIS_FLOOR_PI		3.14159265358979323846

/*
 * 256-entry inverse dB lookup table from Vorbis I specification section 10.1
 * (floor1_inverse_dB_table).
 */
static const float floor1_inverse_db_table[256] = {
	1.0649863e-07f, 1.1341951e-07f, 1.2079015e-07f, 1.2863978e-07f,
	1.3699951e-07f, 1.4590251e-07f, 1.5538408e-07f, 1.6548181e-07f,
	1.7623575e-07f, 1.8768855e-07f, 1.9988561e-07f, 2.1287530e-07f,
	2.2670913e-07f, 2.4144197e-07f, 2.5713223e-07f, 2.7384213e-07f,
	2.9163793e-07f, 3.1059021e-07f, 3.3077411e-07f, 3.5226968e-07f,
	3.7516214e-07f, 3.9954229e-07f, 4.2550680e-07f, 4.5315863e-07f,
	4.8260743e-07f, 5.1396998e-07f, 5.4737065e-07f, 5.8294187e-07f,
	6.2082472e-07f, 6.6116941e-07f, 7.0413592e-07f, 7.4989464e-07f,
	7.9862701e-07f, 8.5052630e-07f, 9.0579828e-07f, 9.6466216e-07f,
	1.0273513e-06f, 1.0941144e-06f, 1.1652161e-06f, 1.2409384e-06f,
	1.3215816e-06f, 1.4074654e-06f, 1.4989305e-06f, 1.5963394e-06f,
	1.7000785e-06f, 1.8105592e-06f, 1.9282195e-06f, 2.0535261e-06f,
	2.1869758e-06f, 2.3290978e-06f, 2.4804557e-06f, 2.6416497e-06f,
	2.8133190e-06f, 2.9961443e-06f, 3.1908506e-06f, 3.3982101e-06f,
	3.6190449e-06f, 3.8542308e-06f, 4.1047004e-06f, 4.3714470e-06f,
	4.6555282e-06f, 4.9580707e-06f, 5.2802740e-06f, 5.6234160e-06f,
	5.9888572e-06f, 6.3780469e-06f, 6.7925283e-06f, 7.2339451e-06f,
	7.7040476e-06f, 8.2047000e-06f, 8.7378876e-06f, 9.3057248e-06f,
	9.9104632e-06f, 1.0554501e-05f, 1.1240392e-05f, 1.1970856e-05f,
	1.2748789e-05f, 1.3577278e-05f, 1.4459606e-05f, 1.5399272e-05f,
	1.6400004e-05f, 1.7465768e-05f, 1.8600792e-05f, 1.9809576e-05f,
	2.1096914e-05f, 2.2467911e-05f, 2.3928002e-05f, 2.5482978e-05f,
	2.7139006e-05f, 2.8902651e-05f, 3.0780908e-05f, 3.2781225e-05f,
	3.4911534e-05f, 3.7180282e-05f, 3.9596466e-05f, 4.2169667e-05f,
	4.4910090e-05f, 4.7828601e-05f, 5.0936773e-05f, 5.4246931e-05f,
	5.7772202e-05f, 6.1526565e-05f, 6.5524908e-05f, 6.9783085e-05f,
	7.4317983e-05f, 7.9147585e-05f, 8.4291040e-05f, 8.9768747e-05f,
	9.5602426e-05f, 0.00010181521f, 0.00010843174f, 0.00011547824f,
	0.00012298267f, 0.00013097477f, 0.00013948625f, 0.00014855085f,
	0.00015820453f, 0.00016848555f, 0.00017943469f, 0.00019109536f,
	0.00020351382f, 0.00021673929f, 0.00023082423f, 0.00024582449f,
	0.00026179955f, 0.00027881276f, 0.00029693158f, 0.00031622787f,
	0.00033677814f, 0.00035866388f, 0.00038197188f, 0.00040679456f,
	0.00043323036f, 0.00046138411f, 0.00049136745f, 0.00052329927f,
	0.00055730621f, 0.00059352311f, 0.00063209358f, 0.00067317058f,
	0.00071691700f, 0.00076350630f, 0.00081312324f, 0.00086596457f,
	0.00092223983f, 0.00098217216f, 0.0010459992f, 0.0011139742f,
	0.0011863665f, 0.0012634633f, 0.0013455702f, 0.0014330129f,
	0.0015261382f, 0.0016253153f, 0.0017309374f, 0.0018434235f,
	0.0019632195f, 0.0020908006f, 0.0022266726f, 0.0023713743f,
	0.0025254795f, 0.0026895994f, 0.0028643847f, 0.0030505286f,
	0.0032487691f, 0.0034598925f, 0.0036847358f, 0.0039241906f,
	0.0041792066f, 0.0044507950f, 0.0047400328f, 0.0050480668f,
	0.0053761186f, 0.0057254891f, 0.0060975636f, 0.0064938176f,
	0.0069158225f, 0.0073652516f, 0.0078438871f, 0.0083536271f,
	0.0088964928f, 0.009474637f, 0.010090352f, 0.010746080f,
	0.011444421f, 0.012188144f, 0.012980198f, 0.013823725f,
	0.014722068f, 0.015678791f, 0.016697687f, 0.017782797f,
	0.018938423f, 0.020169149f, 0.021479854f, 0.022875735f,
	0.024362330f, 0.025945531f, 0.027631618f, 0.029427276f,
	0.031339626f, 0.033376252f, 0.035545228f, 0.037855157f,
	0.040315199f, 0.042935108f, 0.045725273f, 0.048696758f,
	0.051861348f, 0.055231591f, 0.058820850f, 0.062643361f,
	0.066714279f, 0.071049749f, 0.075666962f, 0.080584227f,
	0.085821044f, 0.091398179f, 0.097337747f, 0.10366330f,
	0.11039993f, 0.11757434f, 0.12521498f, 0.13335215f,
	0.14201813f, 0.15124727f, 0.16107617f, 0.17154380f,
	0.18269168f, 0.19456402f, 0.20720788f, 0.22067342f,
	0.23501402f, 0.25028656f, 0.26655159f, 0.28387361f,
	0.30232132f, 0.32196786f, 0.34289114f, 0.36517414f,
	0.38890521f, 0.41417847f, 0.44109412f, 0.46975890f,
	0.50028648f, 0.53279791f, 0.56742212f, 0.60429640f,
	0.64356699f, 0.68538959f, 0.72993007f, 0.77736504f,
	0.82788260f, 0.88168307f, 0.9389798f, 1.0f
};

/*
 * Valid Floor 1 prediction ranges indexed by (multiplier - 1) per section 7.2.4.
 */
static const int floor1_ranges[4] = {
	256, 128, 86, 64
};

static double floor_bark(double x);
static int floor_build_bark_map(struct strato_vorbis *v, struct strato_vorbis_floor0 *f0, unsigned slot, unsigned half_n);
static int floor_read_type0(struct strato_vorbis *v, struct strato_vorbis_bits *b, struct strato_vorbis_floor0 *f0);
static int floor_read_type1(const struct strato_vorbis *v, struct strato_vorbis_bits *b, struct strato_vorbis_floor1 *f1);
static int floor_decode_type0(const struct strato_vorbis *v, const struct strato_vorbis_floor0 *f0, struct strato_vorbis_bits *b, struct strato_vorbis_floor_data *data);
static int floor_decode_type1(const struct strato_vorbis *v, const struct strato_vorbis_floor1 *f1, struct strato_vorbis_bits *b, struct strato_vorbis_floor_data *data);
static int floor_synthesize_type0(const struct strato_vorbis_floor0 *f0, const struct strato_vorbis_floor_data *data, float *out, unsigned n);
static int floor_synthesize_type1(const struct strato_vorbis_floor1 *f1, const struct strato_vorbis_floor_data *data, float *out, unsigned n);
static int floor1_render_point(int x0, int y0, int x1, int y1, int x);

/*
 * Reads and validates one Vorbis I floor configuration from bit reader b.
 *
 * Returns 0 on success or a negative error code on malformed input.
 */
int
strato_vorbis_floor_read(
	struct strato_vorbis *v,
	struct strato_vorbis_bits *b,
	struct strato_vorbis_floor *fl)
{
	uint32_t floor_type;
	int overrun;
	int rc;

	/* Rejects missing state or bit reader pointers. */
	if (v == NULL || b == NULL || fl == NULL)
		return STRATO_VORBIS_ERR_CORRUPT;

	/* Clears the output structure before reading. */
	memset(fl, 0, sizeof(*fl));

	/* Reads the 16-bit floor type selector from the setup bitstream. */
	floor_type = strato_vorbis_bits_read(b, 16U);
	overrun = strato_vorbis_bits_overrun(b);
	if (overrun != 0)
		return STRATO_VORBIS_ERR_CORRUPT;

	/* Rejects floor types outside Vorbis I (0 and 1). */
	if (floor_type > 1U)
		return STRATO_VORBIS_ERR_CORRUPT;

	fl->type = (uint16_t)floor_type;

	/* Dispatches to the floor 0 or floor 1 configuration parser. */
	if (floor_type == 0U)
		rc = floor_read_type0(v, b, &fl->f0);
	else
		rc = floor_read_type1(v, b, &fl->f1);

	/* Clears partial fields if the type-specific read failed. */
	if (rc != 0) {
		strato_vorbis_floor_cleanup(fl);
		return rc;
	}

	/* Succeeded: floor configuration is loaded and validated. */
	return 0;
}

/*
 * Releases any resources owned by a floor configuration and clears its fields.
 */
void
strato_vorbis_floor_cleanup(
	struct strato_vorbis_floor *fl)
{
	unsigned slot;

	/* Allows NULL to be cleaned up safely. */
	if (fl == NULL)
		return;

	/* Frees any precomputed Bark maps, cosine tables, and Floor 0 scratch. */
	if (fl->type == 0U) {
		for (slot = 0U; slot < 2U; slot++) {
			free(fl->f0.bark_map[slot]);
			free(fl->f0.cos_table[slot]);
		}

		free(fl->f0.coeff_scratch);
	}

	/* Zeroes all floor fields so stale metadata cannot be reused. */
	memset(fl, 0, sizeof(*fl));
}

/*
 * Decodes one channel's floor packet parameters from bit reader b into data.
 *
 * Sets data->used to 0 if the floor is unused or hits end-of-packet, or 1
 * when active.  Returns 0 on success or a negative error code on invalid input.
 */
int
strato_vorbis_floor_decode_packet(
	const struct strato_vorbis *v,
	const struct strato_vorbis_floor *fl,
	struct strato_vorbis_bits *b,
	struct strato_vorbis_floor_data *data)
{
	int rc;

	/* Rejects missing decoder state, floor config, bit reader, or output. */
	if (v == NULL || fl == NULL || b == NULL || data == NULL)
		return STRATO_VORBIS_ERR_CORRUPT;

	/* Clears output state so unused/EOP returns clean zeroes. */
	memset(data, 0, sizeof(*data));

	/* Dispatches to floor 0 or floor 1 packet bitstream decode. */
	if (fl->type == 0U)
		rc = floor_decode_type0(v, &fl->f0, b, data);
	else if (fl->type == 1U)
		rc = floor_decode_type1(v, &fl->f1, b, data);
	else
		rc = STRATO_VORBIS_ERR_CORRUPT;

	/* Propagates any hard bitstream or codebook configuration error. */
	if (rc != 0)
		return rc;

	/* Succeeded: data->used indicates whether the floor is active. */
	return 0;
}

/*
 * Synthesizes an n-sample linear floor curve from decoded floor packet data.
 *
 * Writes all zeroes when data->used is 0.  Returns 0 on success or a negative
 * error code on invalid arguments.
 */
int
strato_vorbis_floor_synthesize(
	const struct strato_vorbis_floor *fl,
	const struct strato_vorbis_floor_data *data,
	float *out,
	unsigned n)
{
	int rc;

	/* Rejects missing floor config, decoded data, output buffer, or zero size. */
	if (fl == NULL || data == NULL || out == NULL || n == 0U)
		return STRATO_VORBIS_ERR_CORRUPT;

	/* Outputs an all-zero floor vector when the channel was marked unused. */
	if (data->used == 0) {
		memset(out, 0, (size_t)n * sizeof(float));
		return 0;
	}

	/* Dispatches to floor 0 LSP synthesis or floor 1 line synthesis. */
	if (fl->type == 0U)
		rc = floor_synthesize_type0(&fl->f0, data, out, n);
	else if (fl->type == 1U)
		rc = floor_synthesize_type1(&fl->f1, data, out, n);
	else
		rc = STRATO_VORBIS_ERR_CORRUPT;

	/* Propagates synthesis failure such as unmapped blocksize. */
	if (rc != 0)
		return rc;

	/* Succeeded: linear floor curve populated in out[0..n-1]. */
	return 0;
}

/*
 * Plots one integer floor segment from (x0, y0) to (x1 - 1, y1) into v[0..n-1].
 */
void
strato_vorbis_floor1_render_line(
	int x0,
	int y0,
	int x1,
	int y1,
	int *v,
	int n)
{
	int dy;
	int adx;
	int ady;
	int base;
	int sy;
	int err;
	int x;
	int y;
	int abs_base;

	/* Guards against degenerate segments or missing output array. */
	if (v == NULL || n <= 0 || x1 <= x0)
		return;

	dy = y1 - y0;
	adx = x1 - x0;
	ady = dy < 0 ? -dy : dy;

	/* Uses round-toward-zero division explicitly for portable C89 semantics. */
	if (dy < 0)
		base = -((-dy) / adx);
	else
		base = dy / adx;

	abs_base = base < 0 ? -base : base;
	if (dy < 0)
		sy = base - 1;
	else
		sy = base + 1;

	ady -= abs_base * adx;
	x = x0;
	y = y0;
	err = 0;

	/* Plots the starting point when it falls inside [0, n). */
	if (x >= 0 && x < n)
		v[x] = y;

	/* Walks x0 + 1 .. x1 - 1 using Bresenham-style error accumulation. */
	for (x = x0 + 1; x < x1; x++) {
		err += ady;
		if (err >= adx) {
			err -= adx;
			y += sy;
		} else {
			y += base;
		}

		if (x >= 0 && x < n)
			v[x] = y;
	}
}

/* Computes the Vorbis I section 6.2.3 Bark scale frequency mapping. */
static double
floor_bark(
	double x)
{
	/* Evaluates bark(x) using the corrected 2015 specification formula. */
	return 13.1 * atan(0.00074 * x) +
	       2.24 * atan(0.0000000185 * x * x) +
	       0.0001 * x;
}

/* Allocates and populates Bark map and cos(omega) tables for half_n bins. */
static int
floor_build_bark_map(
	struct strato_vorbis *v,
	struct strato_vorbis_floor0 *f0,
	unsigned slot,
	unsigned half_n)
{
	int32_t *map;
	float *cos_tbl;
	double nyquist_bark;
	double scale;
	double freq;
	double foobar;
	int32_t mapped;
	int32_t max_bin;
	unsigned i;

	/* Rejects invalid half-blocksize or Bark map parameters. */
	if (half_n == 0U || f0->bark_map_size == 0U || f0->rate == 0U)
		return STRATO_VORBIS_ERR_CORRUPT;

	nyquist_bark = floor_bark(0.5 * (double)f0->rate);
	if (nyquist_bark <= 0.0)
		return STRATO_VORBIS_ERR_CORRUPT;

	/* Allocates map[half_n + 1] with trailing -1 sentinel and cos[half_n]. */
	map = strato_vorbis_alloc(v, (size_t)half_n + 1U, sizeof(*map));
	if (map == NULL)
		return STRATO_VORBIS_ERR_NOMEM;

	cos_tbl = strato_vorbis_alloc(v, (size_t)half_n, sizeof(*cos_tbl));
	if (cos_tbl == NULL) {
		free(map);
		return STRATO_VORBIS_ERR_NOMEM;
	}

	/* Computes each bin's Bark map index and corresponding cos(omega). */
	scale = (double)f0->bark_map_size / nyquist_bark;
	max_bin = (int32_t)f0->bark_map_size - 1;
	for (i = 0U; i < half_n; i++) {
		freq = ((double)f0->rate * (double)i) / (2.0 * (double)half_n);
		foobar = floor(floor_bark(freq) * scale);
		if (foobar < 0.0)
			mapped = 0;
		else if (foobar >= (double)max_bin)
			mapped = max_bin;
		else
			mapped = (int32_t)foobar;

		map[i] = mapped;
		cos_tbl[i] = (float)cos((VORBIS_FLOOR_PI * (double)mapped) /
					(double)f0->bark_map_size);
	}

	map[half_n] = -1;
	f0->map_len[slot] = half_n;
	f0->bark_map[slot] = map;
	f0->cos_table[slot] = cos_tbl;

	/* Succeeded: Bark map and precomputed cosine table are ready. */
	return 0;
}

/* Reads and validates a floor type 0 setup header per Vorbis I section 6.2.1. */
static int
floor_read_type0(
	struct strato_vorbis *v,
	struct strato_vorbis_bits *b,
	struct strato_vorbis_floor0 *f0)
{
	uint32_t order;
	uint32_t rate;
	uint32_t bark_map_size;
	uint32_t amp_bits;
	uint32_t amp_offset;
	uint32_t num_books;
	uint32_t book;
	uint32_t i;
	size_t max_dim;
	int overrun;
	int rc;

	/* Reads the six fixed floor 0 configuration fields. */
	order = strato_vorbis_bits_read(b, 8U);
	rate = strato_vorbis_bits_read(b, 16U);
	bark_map_size = strato_vorbis_bits_read(b, 16U);
	amp_bits = strato_vorbis_bits_read(b, 6U);
	amp_offset = strato_vorbis_bits_read(b, 8U);
	num_books = strato_vorbis_bits_read(b, 4U) + 1U;
	overrun = strato_vorbis_bits_overrun(b);
	if (overrun != 0)
		return STRATO_VORBIS_ERR_CORRUPT;

	/* Rejects amplitude bit widths > 32 or zero rate/bark_map_size. */
	if (amp_bits > 32U || rate == 0U || bark_map_size == 0U)
		return STRATO_VORBIS_ERR_CORRUPT;

	f0->order = (uint8_t)order;
	f0->rate = (uint16_t)rate;
	f0->bark_map_size = (uint16_t)bark_map_size;
	f0->amplitude_bits = (uint8_t)amp_bits;
	f0->amplitude_offset = (uint8_t)amp_offset;
	f0->number_of_books = (uint8_t)num_books;

	/* Reads and bounds-checks every codebook index in floor0_book_list. */
	max_dim = 0U;
	for (i = 0U; i < num_books; i++) {
		book = strato_vorbis_bits_read(b, 8U);
		overrun = strato_vorbis_bits_overrun(b);
		if (overrun != 0)
			return STRATO_VORBIS_ERR_CORRUPT;

		if (book >= (uint32_t)v->codebook_count)
			return STRATO_VORBIS_ERR_CORRUPT;

		f0->book_list[i] = (uint8_t)book;
		if (v->codebooks != NULL &&
		    (size_t)v->codebooks[book].dimensions > max_dim)
			max_dim = (size_t)v->codebooks[book].dimensions;
	}

	/* Allocates VQ scratch vector when stream codebooks are present. */
	if (max_dim > 0U) {
		f0->coeff_scratch = strato_vorbis_alloc(v, max_dim, sizeof(float));
		if (f0->coeff_scratch == NULL)
			return STRATO_VORBIS_ERR_NOMEM;

		f0->coeff_scratch_cap = max_dim;
	}

	/* Precomputes Bark maps and cos tables when stream blocksizes are known. */
	if (v->blocksize_0 >= STRATO_VORBIS_MIN_BLOCKSIZE) {
		rc = floor_build_bark_map(v, f0, 0U, (unsigned)v->blocksize_0 / 2U);
		if (rc != 0)
			return rc;
	}

	if (v->blocksize_1 >= STRATO_VORBIS_MIN_BLOCKSIZE &&
	    v->blocksize_1 != v->blocksize_0) {
		rc = floor_build_bark_map(v, f0, 1U, (unsigned)v->blocksize_1 / 2U);
		if (rc != 0)
			return rc;
	}

	/* Succeeded: floor 0 header parameters and Bark maps are ready. */
	return 0;
}

/* Reads and validates a floor type 1 setup header per Vorbis I section 7.2.2. */
static int
floor_read_type1(
	const struct strato_vorbis *v,
	struct strato_vorbis_bits *b,
	struct strato_vorbis_floor1 *f1)
{
	uint32_t partitions;
	int max_class;
	uint32_t cls;
	uint32_t dim;
	uint32_t subclasses;
	uint32_t masterbook;
	uint32_t sub_count;
	uint32_t raw_book;
	uint32_t multiplier;
	uint32_t rangebits;
	uint32_t values;
	uint32_t x_val;
	uint32_t i;
	uint32_t j;
	int lo;
	int hi;
	uint8_t tmp_idx;
	int overrun;

	/* Reads the partition count (0..31). */
	partitions = strato_vorbis_bits_read(b, 5U);
	overrun = strato_vorbis_bits_overrun(b);
	if (overrun != 0)
		return STRATO_VORBIS_ERR_CORRUPT;

	f1->partitions = (uint8_t)partitions;
	max_class = -1;

	/* Reads the partition class indices and finds the highest class used. */
	for (i = 0U; i < partitions; i++) {
		cls = strato_vorbis_bits_read(b, 4U);
		overrun = strato_vorbis_bits_overrun(b);
		if (overrun != 0)
			return STRATO_VORBIS_ERR_CORRUPT;

		f1->partition_class_list[i] = (uint8_t)cls;
		if ((int)cls > max_class)
			max_class = (int)cls;
	}

	/* Reads each partition class definition from 0 up to maximum_class. */
	f1->class_count = (uint8_t)(max_class + 1);
	for (i = 0U; (int)i <= max_class; i++) {
		dim = strato_vorbis_bits_read(b, 3U) + 1U;
		subclasses = strato_vorbis_bits_read(b, 2U);
		overrun = strato_vorbis_bits_overrun(b);
		if (overrun != 0)
			return STRATO_VORBIS_ERR_CORRUPT;

		f1->class_dimensions[i] = (uint8_t)dim;
		f1->class_subclasses[i] = (uint8_t)subclasses;

		/* Reads and validates the master codebook when subclasses are present. */
		if (subclasses != 0U) {
			masterbook = strato_vorbis_bits_read(b, 8U);
			overrun = strato_vorbis_bits_overrun(b);
			if (overrun != 0)
				return STRATO_VORBIS_ERR_CORRUPT;

			if (masterbook >= (uint32_t)v->codebook_count)
				return STRATO_VORBIS_ERR_CORRUPT;

			f1->class_masterbooks[i] = (uint8_t)masterbook;
		}

		/* Reads and validates all 2^subclasses subclass codebook indices. */
		sub_count = 1U << subclasses;
		for (j = 0U; j < sub_count; j++) {
			raw_book = strato_vorbis_bits_read(b, 8U);
			overrun = strato_vorbis_bits_overrun(b);
			if (overrun != 0)
				return STRATO_VORBIS_ERR_CORRUPT;

			if (raw_book == 0U) {
				f1->subclass_books[i][j] = -1;
			} else {
				if (raw_book - 1U >= (uint32_t)v->codebook_count)
					return STRATO_VORBIS_ERR_CORRUPT;

				f1->subclass_books[i][j] = (int16_t)(raw_book - 1U);
			}
		}
	}

	/* Reads amplitude multiplier and X coordinate bit width. */
	multiplier = strato_vorbis_bits_read(b, 2U) + 1U;
	rangebits = strato_vorbis_bits_read(b, 4U);
	overrun = strato_vorbis_bits_overrun(b);
	if (overrun != 0)
		return STRATO_VORBIS_ERR_CORRUPT;

	f1->multiplier = (uint8_t)multiplier;
	f1->rangebits = (uint8_t)rangebits;

	/* Initializes the fixed endpoint coordinates 0 and 2^rangebits. */
	f1->x_list[0] = 0U;
	f1->x_list[1] = (uint16_t)(1U << rangebits);
	values = 2U;

	/* Reads per-partition X coordinates while enforcing the 65-value ceiling. */
	for (i = 0U; i < partitions; i++) {
		cls = (uint32_t)f1->partition_class_list[i];
		dim = (uint32_t)f1->class_dimensions[cls];
		for (j = 0U; j < dim; j++) {
			if (values >= STRATO_VORBIS_FLOOR1_MAX_VALUES)
				return STRATO_VORBIS_ERR_CORRUPT;

			x_val = strato_vorbis_bits_read(b, rangebits);
			overrun = strato_vorbis_bits_overrun(b);
			if (overrun != 0)
				return STRATO_VORBIS_ERR_CORRUPT;

			f1->x_list[values] = (uint16_t)x_val;
			values++;
		}
	}

	f1->values = (uint8_t)values;

	/* Rejects duplicate X coordinates per Vorbis I section 7.2.2. */
	for (i = 0U; i < values; i++) {
		for (j = i + 1U; j < values; j++) {
			if (f1->x_list[i] == f1->x_list[j])
				return STRATO_VORBIS_ERR_CORRUPT;
		}
	}

	/* Precomputes low_neighbor and high_neighbor offsets for step 1 prediction. */
	for (i = 2U; i < values; i++) {
		lo = -1;
		hi = -1;
		for (j = 0U; j < i; j++) {
			if (f1->x_list[j] < f1->x_list[i]) {
				if (lo < 0 || f1->x_list[j] > f1->x_list[lo])
					lo = (int)j;
			}

			if (f1->x_list[j] > f1->x_list[i]) {
				if (hi < 0 || f1->x_list[j] < f1->x_list[hi])
					hi = (int)j;
			}
		}

		if (lo < 0 || hi < 0)
			return STRATO_VORBIS_ERR_CORRUPT;

		f1->low_neighbor[i] = (uint8_t)lo;
		f1->high_neighbor[i] = (uint8_t)hi;
	}

	/* Precomputes ascending X-order index permutation once at setup time. */
	for (i = 0U; i < values; i++)
		f1->sorted_idx[i] = (uint8_t)i;

	for (i = 1U; i < values; i++) {
		tmp_idx = f1->sorted_idx[i];
		j = i;
		while (j > 0U && f1->x_list[f1->sorted_idx[j - 1U]] > f1->x_list[tmp_idx]) {
			f1->sorted_idx[j] = f1->sorted_idx[j - 1U];
			j--;
		}
		f1->sorted_idx[j] = tmp_idx;
	}

	/* Succeeded: floor 1 header parameters, neighbor indices, and sort order are valid. */
	return 0;
}

/* Decodes a floor 0 packet's amplitude and LSP coefficients per section 6.2.2. */
static int
floor_decode_type0(
	const struct strato_vorbis *v,
	const struct strato_vorbis_floor0 *f0,
	struct strato_vorbis_bits *b,
	struct strato_vorbis_floor_data *data)
{
	uint32_t amplitude;
	uint32_t booknum;
	unsigned book_bits;
	uint32_t cb_idx;
	const struct strato_vorbis_codebook *cb;
	float last;
	uint32_t count;
	uint32_t i;
	float val;
	int overrun;
	int rc;

	/* Reads the frame amplitude; zero or EOP marks the floor as unused. */
	amplitude = strato_vorbis_bits_read(b, (unsigned)f0->amplitude_bits);
	overrun = strato_vorbis_bits_overrun(b);
	if (overrun != 0 || amplitude == 0U) {
		data->used = 0;
		return 0;
	}

	/* Reads the floor 0 codebook selector in ilog(number_of_books) bits. */
	book_bits = strato_vorbis_ilog((uint32_t)f0->number_of_books);
	booknum = strato_vorbis_bits_read(b, book_bits);
	overrun = strato_vorbis_bits_overrun(b);
	if (overrun != 0) {
		data->used = 0;
		return 0;
	}

	/* Rejects reserved book indices exceeding the configured book list. */
	if (booknum >= (uint32_t)f0->number_of_books)
		return STRATO_VORBIS_ERR_CORRUPT;

	cb_idx = (uint32_t)f0->book_list[booknum];
	if (v->codebooks == NULL || cb_idx >= (uint32_t)v->codebook_count)
		return STRATO_VORBIS_ERR_CORRUPT;

	cb = &v->codebooks[cb_idx];
	if (cb->lookup_type == 0U || cb->dimensions == 0U)
		return STRATO_VORBIS_ERR_CORRUPT;

	if (f0->coeff_scratch == NULL || (size_t)cb->dimensions > f0->coeff_scratch_cap)
		return STRATO_VORBIS_ERR_CORRUPT;

	/* Decodes VQ vectors until at least floor0_order coefficients are collected. */
	last = 0.0f;
	count = 0U;
	while (count < (uint32_t)f0->order) {
		rc = strato_codebook_vector(cb, b, f0->coeff_scratch, 0);
		if (rc < 0) {
			overrun = strato_vorbis_bits_overrun(b);
			if (overrun != 0) {
				data->used = 0;
				return 0;
			}

			return STRATO_VORBIS_ERR_CORRUPT;
		}

		for (i = 0U; i < cb->dimensions; i++) {
			val = f0->coeff_scratch[i] + last;
			f0->coeff_scratch[i] = val;
			if (count < (uint32_t)f0->order) {
				data->f0_coeffs[count] = val;
				count++;
			}
		}

		last = f0->coeff_scratch[cb->dimensions - 1U];
	}

	data->used = 1;
	data->amplitude = amplitude;

	/* Succeeded: floor 0 amplitude and LSP coefficients decoded. */
	return 0;
}

/* Decodes a floor 1 packet's nonzero flag and Y difference codes per section 7.2.3. */
static int
floor_decode_type1(
	const struct strato_vorbis *v,
	const struct strato_vorbis_floor1 *f1,
	struct strato_vorbis_bits *b,
	struct strato_vorbis_floor_data *data)
{
	uint32_t nonzero;
	int range;
	unsigned rbits;
	uint32_t offset;
	uint32_t i;
	uint32_t j;
	uint32_t cls;
	uint32_t cdim;
	uint32_t cbits;
	uint32_t csub;
	uint32_t cval;
	int16_t book;
	long sym;
	int overrun;

	/* Checks the 1-bit nonzero flag; unset or EOP marks the channel unused. */
	nonzero = strato_vorbis_bits_read(b, 1U);
	overrun = strato_vorbis_bits_overrun(b);
	if (overrun != 0 || nonzero == 0U) {
		data->used = 0;
		return 0;
	}

	if (f1->multiplier < 1U || f1->multiplier > 4U)
		return STRATO_VORBIS_ERR_CORRUPT;

	/* Reads the two endpoint Y values in ilog(range - 1) bits each. */
	range = floor1_ranges[f1->multiplier - 1U];
	rbits = strato_vorbis_ilog((uint32_t)range - 1U);
	data->f1_y[0] = (int32_t)strato_vorbis_bits_read(b, rbits);
	data->f1_y[1] = (int32_t)strato_vorbis_bits_read(b, rbits);
	overrun = strato_vorbis_bits_overrun(b);
	if (overrun != 0) {
		data->used = 0;
		return 0;
	}

	/* Reads each partition's optional masterbook selector and scalar Y values. */
	offset = 2U;
	for (i = 0U; i < (uint32_t)f1->partitions; i++) {
		cls = (uint32_t)f1->partition_class_list[i];
		cdim = (uint32_t)f1->class_dimensions[cls];
		cbits = (uint32_t)f1->class_subclasses[cls];
		csub = (1U << cbits) - 1U;
		cval = 0U;

		if (cbits > 0U) {
			if (v->codebooks == NULL ||
			    (uint32_t)f1->class_masterbooks[cls] >= (uint32_t)v->codebook_count)
				return STRATO_VORBIS_ERR_CORRUPT;

			sym = strato_codebook_scalar(&v->codebooks[f1->class_masterbooks[cls]], b);
			if (sym < 0) {
				overrun = strato_vorbis_bits_overrun(b);
				if (overrun != 0) {
					data->used = 0;
					return 0;
				}

				return STRATO_VORBIS_ERR_CORRUPT;
			}

			cval = (uint32_t)sym;
		}

		for (j = 0U; j < cdim; j++) {
			if (offset + j >= STRATO_VORBIS_FLOOR1_MAX_VALUES)
				return STRATO_VORBIS_ERR_CORRUPT;

			book = f1->subclass_books[cls][cval & csub];
			cval >>= cbits;
			if (book >= 0) {
				if (v->codebooks == NULL ||
				    (uint32_t)book >= (uint32_t)v->codebook_count)
					return STRATO_VORBIS_ERR_CORRUPT;

				sym = strato_codebook_scalar(&v->codebooks[book], b);
				if (sym < 0) {
					overrun = strato_vorbis_bits_overrun(b);
					if (overrun != 0) {
						data->used = 0;
						return 0;
					}

					return STRATO_VORBIS_ERR_CORRUPT;
				}

				data->f1_y[offset + j] = (int32_t)sym;
			} else {
				data->f1_y[offset + j] = 0;
			}
		}

		offset += cdim;
	}

	data->used = 1;

	/* Succeeded: floor 1 packet Y values decoded. */
	return 0;
}

/* Synthesizes a floor 0 LSP spectral envelope curve per section 6.2.3. */
static int
floor_synthesize_type0(
	const struct strato_vorbis_floor0 *f0,
	const struct strato_vorbis_floor_data *data,
	float *out,
	unsigned n)
{
	const int32_t *map;
	const float *cos_tbl;
	float cos_coeffs[STRATO_VORBIS_FLOOR0_MAX_ORDER];
	float amp_scale;
	float cos_w;
	float p;
	float q;
	float d;
	float pq;
	float db;
	float lin_val;
	int32_t iter_cond;
	int order;
	int j;
	int limit;
	unsigned i;

	/* Selects the precomputed Bark map and cosine table matching n bins. */
	if (f0->map_len[0] == n && f0->bark_map[0] != NULL && f0->cos_table[0] != NULL) {
		map = f0->bark_map[0];
		cos_tbl = f0->cos_table[0];
	} else if (f0->map_len[1] == n && f0->bark_map[1] != NULL && f0->cos_table[1] != NULL) {
		map = f0->bark_map[1];
		cos_tbl = f0->cos_table[1];
	} else {
		return STRATO_VORBIS_ERR_CORRUPT;
	}

	/* Computes cos(coeff) once per LSP coefficient outside the bin loop. */
	order = (int)f0->order;
	for (j = 0; j < order; j++)
		cos_coeffs[j] = (float)cos((double)data->f0_coeffs[j]);

	amp_scale = (float)(ldexp(1.0, (int)f0->amplitude_bits) - 1.0);

	/* Evaluates the LSP filter frequency response once per unique Bark bin. */
	i = 0U;
	while (i < n) {
		cos_w = cos_tbl[i];

		if ((order & 1) != 0) {
			p = 1.0f - cos_w * cos_w;
			limit = (order - 3) / 2;
			for (j = 0; j <= limit; j++) {
				d = cos_coeffs[2 * j + 1] - cos_w;
				p *= 4.0f * d * d;
			}

			q = 0.25f;
			limit = (order - 1) / 2;
			for (j = 0; j <= limit; j++) {
				d = cos_coeffs[2 * j] - cos_w;
				q *= 4.0f * d * d;
			}
		} else {
			p = (1.0f - cos_w) * 0.5f;
			limit = (order - 2) / 2;
			for (j = 0; j <= limit; j++) {
				d = cos_coeffs[2 * j + 1] - cos_w;
				p *= 4.0f * d * d;
			}

			q = (1.0f + cos_w) * 0.5f;
			for (j = 0; j <= limit; j++) {
				d = cos_coeffs[2 * j] - cos_w;
				q *= 4.0f * d * d;
			}
		}

		pq = p + q;
		if (pq <= 0.0f || amp_scale <= 0.0f) {
			lin_val = 0.0f;
		} else {
			db = ((float)data->amplitude * (float)f0->amplitude_offset) /
			     (amp_scale * (float)sqrt((double)pq)) -
			     (float)f0->amplitude_offset;
			lin_val = (float)exp(0.11512925 * (double)db);
		}

		/* Replicates the evaluated amplitude across consecutive identical Bark bins. */
		iter_cond = map[i];
		while (i < n && map[i] == iter_cond) {
			out[i] = lin_val;
			i++;
		}
	}

	/* Succeeded: floor 0 spectral envelope synthesized. */
	return 0;
}

/* Synthesizes a floor 1 piecewise linear curve and converts to linear amplitude. */
static int
floor_synthesize_type1(
	const struct strato_vorbis_floor1 *f1,
	const struct strato_vorbis_floor_data *data,
	float *out,
	unsigned n)
{
	int floor_iv[STRATO_VORBIS_MAX_BLOCKSIZE / 2U];
	int32_t final_y[STRATO_VORBIS_FLOOR1_MAX_VALUES];
	int step2_flag[STRATO_VORBIS_FLOOR1_MAX_VALUES];
	int range;
	uint32_t values;
	uint32_t i;
	int lo;
	int hi;
	int predicted;
	int val;
	int highroom;
	int lowroom;
	int room;
	int lx;
	int ly;
	int hx;
	int hy;
	uint8_t idx;
	int db_idx;

	/* Validates synthesis length against maximum half-blocksize. */
	if (n == 0U || n > STRATO_VORBIS_MAX_BLOCKSIZE / 2U || f1->values < 2U)
		return STRATO_VORBIS_ERR_CORRUPT;

	if (f1->multiplier < 1U || f1->multiplier > 4U)
		return STRATO_VORBIS_ERR_CORRUPT;

	range = floor1_ranges[f1->multiplier - 1U];
	values = (uint32_t)f1->values;

	/* Step 1: unwraps Y differences and predicts each post amplitude in list order. */
	step2_flag[0] = 1;
	step2_flag[1] = 1;
	final_y[0] = data->f1_y[0];
	final_y[1] = data->f1_y[1];

	for (i = 2U; i < values; i++) {
		lo = (int)f1->low_neighbor[i];
		hi = (int)f1->high_neighbor[i];
		predicted = floor1_render_point((int)f1->x_list[lo],
						(int)final_y[lo],
						(int)f1->x_list[hi],
						(int)final_y[hi],
						(int)f1->x_list[i]);
		val = (int)data->f1_y[i];
		highroom = range - predicted;
		lowroom = predicted;
		room = highroom < lowroom ? highroom * 2 : lowroom * 2;

		if (val != 0) {
			step2_flag[lo] = 1;
			step2_flag[hi] = 1;
			step2_flag[i] = 1;

			if (val >= room) {
				if (highroom > lowroom)
					final_y[i] = (int32_t)(val - lowroom + predicted);
				else
					final_y[i] = (int32_t)(predicted - val + highroom - 1);
			} else {
				if ((val & 1) != 0)
					final_y[i] = (int32_t)(predicted - ((val + 1) / 2));
				else
					final_y[i] = (int32_t)(predicted + (val / 2));
			}
		} else {
			step2_flag[i] = 0;
			final_y[i] = (int32_t)predicted;
		}
	}

	/* Clamps final_y elements to [0, range - 1] to guard against crafted streams. */
	for (i = 0U; i < values; i++) {
		if (final_y[i] < 0)
			final_y[i] = 0;
		else if (final_y[i] >= range)
			final_y[i] = range - 1;
	}

	/* Step 2: plots line segments across sorted X posts, skipping step2_flag == 0. */
	memset(floor_iv, 0, (size_t)n * sizeof(int));
	hx = 0;
	lx = 0;
	ly = (int)final_y[f1->sorted_idx[0]] * (int)f1->multiplier;
	hy = ly;

	for (i = 1U; i < values; i++) {
		idx = f1->sorted_idx[i];
		if (step2_flag[idx] != 0) {
			hy = (int)final_y[idx] * (int)f1->multiplier;
			hx = (int)f1->x_list[idx];
			strato_vorbis_floor1_render_line(lx, ly, hx, hy, floor_iv, (int)n);
			lx = hx;
			ly = hy;
		}
	}

	/* Extends the last post value horizontally to n when hx < n. */
	if (hx < (int)n)
		strato_vorbis_floor1_render_line(hx, hy, (int)n, hy, floor_iv, (int)n);

	/* Converts integer dB indices to linear amplitude via section 10.1 table. */
	for (i = 0U; i < n; i++) {
		db_idx = floor_iv[i];
		if (db_idx < 0)
			db_idx = 0;
		else if (db_idx > 255)
			db_idx = 255;

		out[i] = floor1_inverse_db_table[db_idx];
	}

	/* Succeeded: floor 1 linear curve synthesized. */
	return 0;
}

/* Interpolates a single predicted Y value at x per Vorbis I section 9.2.6. */
static int
floor1_render_point(
	int x0,
	int y0,
	int x1,
	int y1,
	int x)
{
	int dy;
	int adx;
	int ady;
	int err;
	int off;

	dy = y1 - y0;
	adx = x1 - x0;
	if (adx <= 0)
		return y0;

	ady = dy < 0 ? -dy : dy;
	err = ady * (x - x0);
	off = err / adx;

	/* Shifts baseline y0 toward y1 by integer offset. */
	if (dy < 0)
		return y0 - off;

	return y0 + off;
}
