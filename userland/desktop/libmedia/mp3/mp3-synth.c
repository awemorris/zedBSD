/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The second half of the MPEG audio Layer III decoder (ISO/IEC 11172-3
 * 2.4.3.4): the lines of the short blocks are put in the order of frequency,
 * the aliases between neighbouring subbands are reduced, each subband's 18
 * lines go through the inverse modified discrete cosine transform (one long
 * window of 36, or three short of 12) and overlap the half before, and the
 * 32 subbands' samples go through the synthesis filter bank of the window D.
 */

#include "mp3-synth.h"
#include "mp3-tables.h"
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* pi, for the windows and cosines. */
#define MP3_PI			3.14159265358979323846

/* The subbands, and each one's lines in a granule. */
#define MP3_SUBBANDS		32U
#define MP3_SUBBAND_LINES	18U

/* The filter bank's memory: the last 1024 values. */
#define MP3_HISTORY		1024U

/* A parameter a function's signature takes and does not read. */
#define UNUSED_PARAMETER(name)	((void)(name))

/* One channel's memory between granules: the second halves of the last transform, and the last 1024 values of the filter bank. */
struct mp3_synth_channel {
	float overlap[MP3_SUBBANDS][MP3_SUBBAND_LINES];
	float history[MP3_HISTORY];
	unsigned head;
};

/*
 * The decoder's synthesis: the two channels' memory, then the tables made
 * once: the three long windows (0 normal, 1 start, 3 stop), the short window,
 * the cosines of the long and short transforms and of the filter bank's
 * matrix, the alias reduction's coefficients and the reordering's room.
 */
struct mp3_synth {
	struct mp3_synth_channel channel[2];
	float window[4][36];
	float short_window[12];
	float long_cos[36][18];
	float short_cos[12][6];
	float matrix[64][32];
	float alias_cs[8];
	float alias_ca[8];
	float reordered[MP3_LINES];
};

static void mp3_synth_tables(struct mp3_synth *synth);
static void mp3_reorder(struct mp3_synth *synth, struct mp3_channel *lines, unsigned row);
static void mp3_alias(const struct mp3_synth *synth, struct mp3_channel *lines);
static void mp3_transform(const struct mp3_synth *synth, const float *lines, unsigned type, float *block);
static void mp3_filter(const struct mp3_synth *synth, struct mp3_synth_channel *channel, const float *subbands, float *samples, unsigned step);

/*
 * Makes a synthesis with its tables and silent memory.  Returns 0 or ENOMEM.
 */
int
mp3_synth_create(
	struct mp3_synth **synth)
{
	struct mp3_synth *created;

	/* The synthesis. */
	*synth = NULL;
	created = calloc(1, sizeof(*created));
	if (created == NULL)
		return ENOMEM;

	/* Its tables. */
	mp3_synth_tables(created);

	/* Succeeded: the synthesis is ready. */
	*synth = created;
	return 0;
}

/*
 * Frees a synthesis (NULL is allowed).
 */
void
mp3_synth_free(
	struct mp3_synth *synth)
{
	/* The one allocation. */
	free(synth);
}

/*
 * Forgets the channels' memory, as after a seek or a damaged frame.
 */
void
mp3_synth_reset(
	struct mp3_synth *synth)
{
	/* Silence before the next granule. */
	memset(synth->channel, 0, sizeof(synth->channel));
}

/*
 * Makes 576 samples of one channel from a granule's lines, which are
 * reordered and alias reduced in place.  samples[0], samples[step] and so on
 * receive them.
 */
void
mp3_synth_granule(
	struct mp3_synth *synth,
	unsigned channel,
	struct mp3_channel *lines,
	unsigned row,
	int low_rate,
	float *samples,
	unsigned step)
{
	struct mp3_synth_channel *memory;
	float block[36];
	float slots[MP3_SUBBAND_LINES][MP3_SUBBANDS];
	unsigned type;
	unsigned subband;
	unsigned slot;

	/* The row names the rate's bands; the two granule kinds differ nowhere else here. */
	UNUSED_PARAMETER(low_rate);

	/* The short bands in the order of frequency, then the aliases reduced. */
	mp3_reorder(synth, lines, row);
	mp3_alias(synth, lines);

	/* Each subband: transformed, windowed and added to the half kept from the granule before. */
	memory = &synth->channel[channel];
	for (subband = 0U; subband < MP3_SUBBANDS; subband++) {
		/* A mixed block's first two subbands are long. */
		type = lines->side.block_type;
		if (lines->side.mixed && subband < 2U)
			type = 0U;

		/* Its 36 samples. */
		mp3_transform(synth, lines->lines + subband * MP3_SUBBAND_LINES, type, block);

		/* The first half overlaps; the second is kept.  Odd samples of odd subbands change sign. */
		for (slot = 0U; slot < MP3_SUBBAND_LINES; slot++) {
			slots[slot][subband] = block[slot] + memory->overlap[subband][slot];
			memory->overlap[subband][slot] = block[slot + MP3_SUBBAND_LINES];
			if ((subband & 1U) != 0U && (slot & 1U) != 0U)
				slots[slot][subband] = -slots[slot][subband];
		}
	}

	/* The filter bank: 32 samples for each of the 18 times. */
	for (slot = 0U; slot < MP3_SUBBAND_LINES; slot++)
		mp3_filter(synth, memory, slots[slot], samples + (size_t)slot * MP3_SUBBANDS * step, step);
}

/* Makes the windows, the cosines and the alias coefficients. */
static void
mp3_synth_tables(
	struct mp3_synth *synth)
{
	static const double alias[8] = {
		-0.6, -0.535, -0.33, -0.185, -0.095, -0.041, -0.0142, -0.0037
	};
	double short_sine;
	unsigned i;
	unsigned k;

	/* The normal window, the start window and the stop window (the start window reversed). */
	for (i = 0U; i < 36U; i++) {
		synth->window[0][i] = (float)sin(MP3_PI / 36.0 * ((double)i + 0.5));
		short_sine = 0.0;
		if (i >= 18U && i < 24U)
			short_sine = 1.0;
		else if (i >= 24U && i < 30U)
			short_sine = sin(MP3_PI / 12.0 * ((double)(i - 18U) + 0.5));

		/* The window's first half is the normal one. */
		synth->window[1][i] = (float)short_sine;
		if (i < 18U)
			synth->window[1][i] = synth->window[0][i];
	}

	/* The stop window is the start window backwards. */
	for (i = 0U; i < 36U; i++)
		synth->window[3][i] = synth->window[1][35U - i];

	/* The short window. */
	for (i = 0U; i < 12U; i++)
		synth->short_window[i] = (float)sin(MP3_PI / 12.0 * ((double)i + 0.5));

	/* The transforms of 36 and of 12 points. */
	for (i = 0U; i < 36U; i++) {
		for (k = 0U; k < 18U; k++)
			synth->long_cos[i][k] = (float)cos(MP3_PI / 72.0 * (2.0 * i + 1.0 + 18.0) * (2.0 * k + 1.0));
	}

	/* The cosines of the 12-point transforms. */
	for (i = 0U; i < 12U; i++) {
		for (k = 0U; k < 6U; k++)
			synth->short_cos[i][k] = (float)cos(MP3_PI / 24.0 * (2.0 * i + 1.0 + 6.0) * (2.0 * k + 1.0));
	}

	/* The filter bank's matrix. */
	for (i = 0U; i < 64U; i++) {
		for (k = 0U; k < 32U; k++)
			synth->matrix[i][k] = (float)cos((16.0 + i) * (2.0 * k + 1.0) * MP3_PI / 64.0);
	}

	/* The alias reduction's butterflies. */
	for (i = 0U; i < 8U; i++) {
		synth->alias_cs[i] = (float)(1.0 / sqrt(1.0 + alias[i] * alias[i]));
		synth->alias_ca[i] = (float)(alias[i] / sqrt(1.0 + alias[i] * alias[i]));
	}
}

/*
 * Puts a short block's lines, coded band by band and window by window, in the
 * order of frequency: line 3 * j + window of the band.  A mixed block's long
 * bands stay.
 */
static void
mp3_reorder(
	struct mp3_synth *synth,
	struct mp3_channel *lines,
	unsigned row)
{
	const uint16_t *ends;
	unsigned first;
	unsigned band;
	unsigned window;
	unsigned width;
	unsigned start;
	unsigned j;

	/* Only short blocks are reordered. */
	if (lines->side.block_type != 2U)
		return;

	/* Each short band from the third on in a mixed block (the first two are of the long part). */
	ends = mp3_band_short[row];
	first = 0U;
	if (lines->side.mixed)
		first = 3U;

	/* The lines as coded are kept aside while they are moved. */
	memcpy(synth->reordered, lines->lines, sizeof(synth->reordered));
	for (band = first; band < 13U; band++) {
		width = (unsigned)(ends[band + 1U] - ends[band]);
		start = 3U * ends[band];
		for (window = 0U; window < 3U; window++) {
			for (j = 0U; j < width; j++)
				synth->reordered[start + 3U * j + window] = lines->lines[start + window * width + j];
		}
	}

	/* The reordered lines replace them. */
	memcpy(lines->lines, synth->reordered, sizeof(synth->reordered));
}

/* Reduces the aliases across the subband boundaries (a mixed block only at its long part's one, a short block at none). */
static void
mp3_alias(
	const struct mp3_synth *synth,
	struct mp3_channel *lines)
{
	float *data;
	unsigned boundaries;
	unsigned subband;
	unsigned i;
	unsigned up;
	unsigned down;
	float upper;
	float lower;

	/* The boundaries with long blocks on both sides. */
	boundaries = MP3_SUBBANDS;
	if (lines->side.block_type == 2U) {
		boundaries = 1U;
		if (lines->side.mixed)
			boundaries = 2U;
	}

	/* Eight butterflies at each. */
	data = lines->lines;
	for (subband = 1U; subband < boundaries; subband++) {
		for (i = 0U; i < 8U; i++) {
			up = MP3_SUBBAND_LINES * subband - 1U - i;
			down = MP3_SUBBAND_LINES * subband + i;
			upper = data[up];
			lower = data[down];
			data[up] = upper * synth->alias_cs[i] - lower * synth->alias_ca[i];
			data[down] = lower * synth->alias_cs[i] + upper * synth->alias_ca[i];
		}
	}
}

/* Transforms one subband's 18 lines into 36 windowed samples: one long transform, or three short ones placed at 6, 12 and 18. */
static void
mp3_transform(
	const struct mp3_synth *synth,
	const float *lines,
	unsigned type,
	float *block)
{
	unsigned i;
	unsigned k;
	unsigned window;
	float sum;

	/* Long: 36 samples from all 18 lines, under the block's window. */
	if (type != 2U) {
		for (i = 0U; i < 36U; i++) {
			sum = 0.0f;
			for (k = 0U; k < 18U; k++)
				sum += lines[k] * synth->long_cos[i][k];

			/* The block's window. */
			block[i] = sum * synth->window[type][i];
		}

		/* Succeeded: the long transform is made. */
		return;
	}

	/* Short: each window's 6 lines (every third) into 12 samples, added in. */
	memset(block, 0, 36U * sizeof(*block));
	for (window = 0U; window < 3U; window++) {
		for (i = 0U; i < 12U; i++) {
			sum = 0.0f;
			for (k = 0U; k < 6U; k++)
				sum += lines[3U * k + window] * synth->short_cos[i][k];

			/* Added under the short window at this window's place. */
			block[6U + 6U * window + i] += sum * synth->short_window[i];
		}
	}
}

/*
 * The synthesis filter bank for one time: 64 values from the 32 subband
 * samples go to the head of the memory, and 32 samples are made of 16
 * windowed parts of it.
 */
static void
mp3_filter(
	const struct mp3_synth *synth,
	struct mp3_synth_channel *channel,
	const float *subbands,
	float *samples,
	unsigned step)
{
	unsigned i;
	unsigned k;
	unsigned j;
	unsigned part;
	unsigned at;
	float sum;

	/* The new 64 values at the head of the ring. */
	channel->head = (channel->head + MP3_HISTORY - 64U) % MP3_HISTORY;
	for (i = 0U; i < 64U; i++) {
		sum = 0.0f;
		for (k = 0U; k < 32U; k++)
			sum += subbands[k] * synth->matrix[i][k];

		/* The new value in the ring. */
		channel->history[(channel->head + i) % MP3_HISTORY] = sum;
	}

	/* Each output sample: of 16 parts, the even ones from 64 i + j back, the odd ones from 64 i + 32 + j. */
	for (j = 0U; j < 32U; j++) {
		sum = 0.0f;
		for (part = 0U; part < 16U; part++) {
			at = 64U * part + j;
			if ((part & 1U) != 0U)
				at += 32U;

			/* The part under its window. */
			sum += channel->history[(channel->head + at) % MP3_HISTORY] * ((float)mp3_window[part * 32U + j] / 65536.0f);
		}

		/* The output sample. */
		samples[(size_t)j * step] = sum;
	}
}
