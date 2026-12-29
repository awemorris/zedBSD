/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * StratoHAL
 * Ogg Vorbis stream decoder and PCM synthesis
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
 * Vorbis I specification sections 1.3.2, 4.3, and Appendix A.2 audio packet
 * decoder, windowing, overlap-add, granule trimming, and 16-bit PCM output.
 */

#include "internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Mathematical constant pi in double precision for Vorbis window slopes. */
#define VORBIS_PI		3.14159265358979323846

/* Initial PCM ring capacity in frames (holds at least one full Ogg page). */
#define VORBIS_PCM_RING_FRAMES	65536U

static int vorbis_init_windows(struct strato_vorbis *v);
static int vorbis_init_buffers(struct strato_vorbis *v);
static int vorbis_build_slope(struct strato_vorbis *v, unsigned half_n, float **out);
static short vorbis_float_to_s16(float sample);
static void vorbis_apply_window(const struct strato_vorbis *v, unsigned curr_n, unsigned blockflag, unsigned prev_flag, unsigned next_flag, float *time_data);
static void vorbis_overlap_and_queue(struct strato_vorbis *v, unsigned curr_n);
static void vorbis_apply_granule(struct strato_vorbis *v, int64_t granule, int last);
static void vorbis_drain_ring(struct strato_vorbis *v, short *dst, size_t take);
static int vorbis_decode_next_packet(struct strato_vorbis *v);

/*
 * Opens a Vorbis stream from a sequential read callback.
 *
 * Returns 0 on success or a negative value on failure.
 */
int
strato_vorbis_open(
	strato_vorbis_read read,
	void *context,
	struct strato_vorbis **out)
{
	struct strato_vorbis *v;
	int rc;

	/* Clears output pointer so callers never observe garbage on failure. */
	if (out != NULL)
		*out = NULL;

	/* Rejects missing read callback or output pointer. */
	if (read == NULL || out == NULL)
		return STRATO_VORBIS_ERR_CORRUPT;

	/* Allocates the zero-initialized stream state structure. */
	v = calloc(1U, sizeof(*v));
	if (v == NULL)
		return STRATO_VORBIS_ERR_NOMEM;

	/* Initializes the Ogg page and packet demultiplexer. */
	rc = strato_ogg_init(&v->ogg, read, context, v);
	if (rc != 0) {
		strato_vorbis_close(v);
		return STRATO_VORBIS_ERR_NOMEM;
	}

	/* Parses the mandatory identification, comment, and setup headers. */
	rc = strato_vorbis_read_headers(v);
	if (rc != 0) {
		strato_vorbis_close(v);
		return rc;
	}

	/* Initializes inverse MDCT plans for short and long blocksizes. */
	rc = strato_mdct_init(v, &v->mdct[0], (unsigned)v->blocksize_0);
	if (rc != 0) {
		strato_vorbis_close(v);
		return rc;
	}

	if (v->blocksize_1 != v->blocksize_0) {
		rc = strato_mdct_init(v, &v->mdct[1], (unsigned)v->blocksize_1);
		if (rc != 0) {
			strato_vorbis_close(v);
			return rc;
		}
	}

	/* Precomputes Vorbis window slope tables and per-stream work buffers. */
	rc = vorbis_init_windows(v);
	if (rc != 0) {
		strato_vorbis_close(v);
		return rc;
	}

	rc = vorbis_init_buffers(v);
	if (rc != 0) {
		strato_vorbis_close(v);
		return rc;
	}

	*out = v;

	/* Succeeded: stream is ready to decode audio packets. */
	return 0;
}

/*
 * Closes a Vorbis stream and releases all associated memory.
 */
void
strato_vorbis_close(
	struct strato_vorbis *v)
{
	unsigned c;

	/* Ignores a NULL stream handle safely. */
	if (v == NULL)
		return;

	/* Frees synthesis buffers and precomputed window tables. */
	free(v->win_slope[0]);
	free(v->win_slope[1]);
	for (c = 0U; c < 2U; c++) {
		free(v->floor_buf[c]);
		free(v->res_buf[c]);
		free(v->time_buf[c]);
		free(v->prev_right[c]);
	}
	free(v->spec_buf);
	free(v->pcm_buf);

	/* Releases IMDCT plans, setup tables, Ogg buffers, and the stream struct. */
	strato_mdct_cleanup(&v->mdct[0]);
	strato_mdct_cleanup(&v->mdct[1]);
	strato_vorbis_setup_cleanup(v);
	strato_ogg_cleanup(&v->ogg);
	free(v);
}

/*
 * Returns the number of audio channels in the stream.
 */
int
strato_vorbis_channels(
	const struct strato_vorbis *v)
{
	/* Rejects NULL or failed stream handles. */
	if (v == NULL || v->error != 0)
		return -1;

	/* Reports validated channel count (1 or 2). */
	return (int)v->channels;
}

/*
 * Returns the sampling rate of the stream in Hz.
 */
long
strato_vorbis_rate(
	const struct strato_vorbis *v)
{
	/* Rejects NULL or failed stream handles. */
	if (v == NULL || v->error != 0)
		return -1L;

	/* Reports validated sampling rate in Hz. */
	return (long)v->rate;
}

/*
 * Returns the Vorbis comment string at index, or NULL at the end of the list.
 */
const char *
strato_vorbis_comment(
	const struct strato_vorbis *v,
	unsigned index)
{
	/* Rejects NULL, failed streams, or out-of-range indices. */
	if (v == NULL || v->error != 0 || index >= v->comment_count)
		return NULL;

	/* Reports the NUL-terminated comment entry. */
	return v->comments[index];
}

/*
 * Decodes up to count interleaved 16-bit PCM frames into frames.
 *
 * Returns the number of decoded frames, 0 at end of stream, or a negative
 * value on error.
 */
long
strato_vorbis_read_s16(
	struct strato_vorbis *v,
	short *frames,
	long count)
{
	size_t target;
	size_t copied;
	size_t max_pkt_frames;
	size_t safe_avail;
	size_t take;
	int rc;

	/* Rejects NULL or failed streams so errors stay sticky across calls. */
	if (v == NULL || v->error != 0)
		return -1L;

	/* Rejects invalid output buffer or negative frame requests. */
	if (count < 0L || (count > 0L && frames == NULL))
		return -1L;

	/* Accepts zero-frame requests immediately without advancing the stream. */
	if (count == 0L)
		return 0L;

	target = (size_t)count;
	copied = 0U;
	max_pkt_frames = (size_t)v->blocksize_1 / 2U;

	/* Fills caller buffer while holding at least one packet when EOS trimming may apply. */
	while (copied < target) {
		if (v->head_calibrated != 0 && v->pcm_len > 0U) {
			if (v->eof != 0) {
				take = target - copied;
				if (take > v->pcm_len)
					take = v->pcm_len;
				vorbis_drain_ring(v,
						  frames + copied * (size_t)v->channels,
						  take);
				copied += take;
				break;
			}

			if (v->pcm_len > max_pkt_frames) {
				safe_avail = v->pcm_len - max_pkt_frames;
				take = target - copied;
				if (take > safe_avail)
					take = safe_avail;
				vorbis_drain_ring(v,
						  frames + copied * (size_t)v->channels,
						  take);
				copied += take;
				continue;
			}
		}

		/* Returns any remaining frames once end-of-stream has been reached. */
		if (v->eof != 0)
			break;

		/* Stops waiting for head calibration if the ring cannot hold another packet. */
		if (v->head_calibrated == 0 &&
		    v->pcm_len + max_pkt_frames > v->pcm_cap) {
			v->head_calibrated = 1;
			continue;
		}

		/* Decodes the next audio packet into the PCM output ring. */
		rc = vorbis_decode_next_packet(v);
		if (rc < 0) {
			v->error = 1;
			if (copied > 0U)
				return (long)copied;
			return -1L;
		}
	}

	/* Reports the number of interleaved frames placed in frames (0 at EOS). */
	return (long)copied;
}

/* Precomputes half-window slope tables for short and long blocksizes. */
static int
vorbis_init_windows(
	struct strato_vorbis *v)
{
	int rc;

	/* Builds the short half-window slope table of length blocksize_0 / 2. */
	rc = vorbis_build_slope(v, (unsigned)v->blocksize_0 / 2U, &v->win_slope[0]);
	if (rc != 0)
		return rc;

	/* Builds or shares the long half-window slope table for blocksize_1 / 2. */
	if (v->blocksize_1 != v->blocksize_0) {
		rc = vorbis_build_slope(v, (unsigned)v->blocksize_1 / 2U, &v->win_slope[1]);
		if (rc != 0)
			return rc;
	}

	/* Succeeded: window slope tables are ready. */
	return 0;
}

/* Allocates one Vorbis slope table using double precision per section 4.3.1. */
static int
vorbis_build_slope(
	struct strato_vorbis *v,
	unsigned half_n,
	float **out)
{
	float *tbl;
	unsigned i;
	double inner;

	/* Allocates half_n floats within the per-stream 8 MiB budget. */
	tbl = strato_vorbis_alloc(v, (size_t)half_n, sizeof(*tbl));
	if (tbl == NULL)
		return STRATO_VORBIS_ERR_NOMEM;

	/* Evaluates sin((pi / 2) * sin^2(((i + 0.5) / half_n) * (pi / 2))). */
	for (i = 0U; i < half_n; i++) {
		inner = sin((((double)i + 0.5) / (double)half_n) * (0.5 * VORBIS_PI));
		tbl[i] = (float)sin(0.5 * VORBIS_PI * inner * inner);
	}

	*out = tbl;

	/* Succeeded: slope table populated. */
	return 0;
}

/* Allocates synthesis scratch vectors and the interleaved PCM output ring. */
static int
vorbis_init_buffers(
	struct strato_vorbis *v)
{
	size_t half_max;
	size_t full_max;
	unsigned c;

	half_max = (size_t)v->blocksize_1 / 2U;
	full_max = (size_t)v->blocksize_1;

	/* Allocates per-channel floor, residue, IMDCT output, and overlap history buffers. */
	for (c = 0U; c < (unsigned)v->channels; c++) {
		v->floor_buf[c] = strato_vorbis_alloc(v, half_max, sizeof(float));
		if (v->floor_buf[c] == NULL)
			return STRATO_VORBIS_ERR_NOMEM;

		v->res_buf[c] = strato_vorbis_alloc(v, half_max, sizeof(float));
		if (v->res_buf[c] == NULL)
			return STRATO_VORBIS_ERR_NOMEM;

		v->time_buf[c] = strato_vorbis_alloc(v, full_max, sizeof(float));
		if (v->time_buf[c] == NULL)
			return STRATO_VORBIS_ERR_NOMEM;

		v->prev_right[c] = strato_vorbis_alloc(v, half_max, sizeof(float));
		if (v->prev_right[c] == NULL)
			return STRATO_VORBIS_ERR_NOMEM;
	}

	/* Allocates the temporary spectrum dot-product vector. */
	v->spec_buf = strato_vorbis_alloc(v, half_max, sizeof(float));
	if (v->spec_buf == NULL)
		return STRATO_VORBIS_ERR_NOMEM;

	/* Allocates the interleaved 16-bit PCM output ring buffer. */
	v->pcm_cap = VORBIS_PCM_RING_FRAMES;
	v->pcm_buf = strato_vorbis_alloc(v,
					 v->pcm_cap * (size_t)v->channels,
					 sizeof(*v->pcm_buf));
	if (v->pcm_buf == NULL)
		return STRATO_VORBIS_ERR_NOMEM;

	/* Succeeded: all synthesis and output buffers are allocated. */
	return 0;
}

/* Converts one normalized float sample in [-1.0, 1.0] to clamped 16-bit PCM. */
static short
vorbis_float_to_s16(
	float sample)
{
	double scaled;
	long rounded;

	/* Maps NaN samples directly to zero without invoking undefined conversion. */
	if (!(sample == sample))
		return 0;

	/* Scales by 32767 and clamps out-of-range magnitudes before rounding. */
	scaled = (double)sample * 32767.0;
	if (scaled >= 32767.0)
		return 32767;
	if (scaled <= -32768.0)
		return -32768;

	/* Rounds to the nearest integer and clamps to signed 16-bit bounds. */
	rounded = (long)floor(scaled + 0.5);
	if (rounded > 32767L)
		return 32767;
	if (rounded < -32768L)
		return -32768;

	/* Succeeded: returns clamped 16-bit signed sample. */
	return (short)rounded;
}

/* Multiplies time_data[0..curr_n-1] in place by the Vorbis I section 4.3.1 window. */
static void
vorbis_apply_window(
	const struct strato_vorbis *v,
	unsigned curr_n,
	unsigned blockflag,
	unsigned prev_flag,
	unsigned next_flag,
	float *time_data)
{
	unsigned half_n;
	unsigned left_start;
	unsigned left_end;
	unsigned right_start;
	unsigned right_end;
	unsigned right_n;
	const float *left_slope;
	const float *right_slope;
	unsigned i;

	half_n = curr_n / 2U;

	/* Selects the left window slope range and lookup table. */
	if (blockflag != 0U && prev_flag == 0U) {
		left_start = curr_n / 4U - (unsigned)v->blocksize_0 / 4U;
		left_end = curr_n / 4U + (unsigned)v->blocksize_0 / 4U;
		left_slope = v->win_slope[0];
	} else {
		left_start = 0U;
		left_end = half_n;
		if (blockflag != 0U && v->win_slope[1] != NULL)
			left_slope = v->win_slope[1];
		else
			left_slope = v->win_slope[0];
	}

	/* Selects the right window slope range and lookup table. */
	if (blockflag != 0U && next_flag == 0U) {
		right_start = (curr_n * 3U) / 4U - (unsigned)v->blocksize_0 / 4U;
		right_end = (curr_n * 3U) / 4U + (unsigned)v->blocksize_0 / 4U;
		right_n = (unsigned)v->blocksize_0 / 2U;
		right_slope = v->win_slope[0];
	} else {
		right_start = half_n;
		right_end = curr_n;
		right_n = half_n;
		if (blockflag != 0U && v->win_slope[1] != NULL)
			right_slope = v->win_slope[1];
		else
			right_slope = v->win_slope[0];
	}

	/* Zeroes the leading flat region before left_window_start. */
	for (i = 0U; i < left_start; i++)
		time_data[i] = 0.0f;

	/* Applies the rising left slope across [left_start, left_end). */
	for (i = left_start; i < left_end; i++)
		time_data[i] *= left_slope[i - left_start];

	/* Leaves the middle plateau [left_end, right_start) multiplied by 1.0. */
	for (i = right_start; i < right_end; i++)
		time_data[i] *= right_slope[right_n - 1U - (i - right_start)];

	/* Zeroes the trailing flat region from right_end through curr_n - 1. */
	for (i = right_end; i < curr_n; i++)
		time_data[i] = 0.0f;
}

/* Overlaps the current windowed frame with the prior right half and queues PCM. */
static void
vorbis_overlap_and_queue(
	struct strato_vorbis *v,
	unsigned curr_n)
{
	unsigned half_curr;
	unsigned out_frames;
	unsigned skip;
	unsigned half_prev;
	unsigned i;
	unsigned c;
	unsigned ch;
	size_t ring_idx;
	float sample;

	half_curr = curr_n / 2U;
	ch = (unsigned)v->channels;

	/* Uses the first audio frame strictly to prime prev_right without PCM output. */
	if (v->primed == 0) {
		for (c = 0U; c < ch; c++)
			memcpy(v->prev_right[c],
			       v->time_buf[c] + half_curr,
			       (size_t)half_curr * sizeof(float));

		v->prev_n = curr_n;
		v->primed = 1;
		return;
	}

	/* Computes finished PCM output span per section 4.3.8. */
	out_frames = v->prev_n / 4U + curr_n / 4U;

	/* Overlaps previous right half with current left half and stores interleaved s16. */
	for (i = 0U; i < out_frames; i++) {
		ring_idx = (v->pcm_head + v->pcm_len + (size_t)i) % v->pcm_cap;
		for (c = 0U; c < ch; c++) {
			if (v->prev_n >= curr_n) {
				skip = (v->prev_n - curr_n) / 4U;
				if (i < skip)
					sample = v->prev_right[c][i];
				else
					sample = v->prev_right[c][i] + v->time_buf[c][i - skip];
			} else {
				skip = (curr_n - v->prev_n) / 4U;
				half_prev = v->prev_n / 2U;
				if (i < half_prev)
					sample = v->prev_right[c][i] + v->time_buf[c][skip + i];
				else
					sample = v->time_buf[c][skip + i];
			}

			v->pcm_buf[ring_idx * (size_t)ch + (size_t)c] = vorbis_float_to_s16(sample);
		}
	}

	v->pcm_len += (size_t)out_frames;
	v->pcm_pos += (uint64_t)out_frames;

	/* Caches the current frame's windowed right half for the next overlap. */
	for (c = 0U; c < ch; c++)
		memcpy(v->prev_right[c],
		       v->time_buf[c] + half_curr,
		       (size_t)half_curr * sizeof(float));

	v->prev_n = curr_n;
}

/* Trims leading or trailing buffered frames according to valid Ogg page granules. */
static void
vorbis_apply_granule(
	struct strato_vorbis *v,
	int64_t granule,
	int last)
{
	size_t trim;

	/* Handles end-of-stream page trimming before ignoring non-positive granules. */
	if (last != 0) {
		v->head_calibrated = 1;
		v->eof = 1;

		/* Ignores negative or regressive EOS granules without failing the stream. */
		if (granule < 0)
			return;
		if (v->have_last_granule != 0 && granule < v->last_granule)
			return;

		if (v->pcm_pos > (uint64_t)granule) {
			trim = (size_t)(v->pcm_pos - (uint64_t)granule);
			if (trim > v->pcm_len)
				trim = v->pcm_len;
			v->pcm_len -= trim;
		}
		return;
	}

	/* Ignores negative granules on non-EOS pages (including -1 mid-page packets). */
	if (granule < 0)
		return;

	/* Ignores regressive granules so malformed pages do not halt playback. */
	if (v->have_last_granule != 0 && granule < v->last_granule)
		return;

	/* Trims excess leading samples on the first non-EOS page with a valid granule. */
	if (v->head_calibrated == 0) {
		v->head_calibrated = 1;
		if (v->pcm_pos > (uint64_t)granule) {
			trim = (size_t)(v->pcm_pos - (uint64_t)granule);
			if (trim > v->pcm_len)
				trim = v->pcm_len;
			v->pcm_head = (v->pcm_head + trim) % v->pcm_cap;
			v->pcm_len -= trim;
		}
	}

	v->have_last_granule = 1;
	v->last_granule = granule;
	v->pcm_pos = (uint64_t)granule;
}

/* Copies take interleaved frames from the ring buffer to dst and advances head. */
static void
vorbis_drain_ring(
	struct strato_vorbis *v,
	short *dst,
	size_t take)
{
	size_t first;
	size_t rest;
	size_t ch;

	ch = (size_t)v->channels;
	first = v->pcm_cap - v->pcm_head;
	if (first > take)
		first = take;
	rest = take - first;

	/* Copies the contiguous tail segment starting at pcm_head. */
	if (first > 0U)
		memcpy(dst,
		       v->pcm_buf + v->pcm_head * ch,
		       first * ch * sizeof(*dst));

	/* Copies the wrapped prefix segment from index 0 when needed. */
	if (rest > 0U)
		memcpy(dst + first * ch,
		       v->pcm_buf,
		       rest * ch * sizeof(*dst));

	v->pcm_head = (v->pcm_head + take) % v->pcm_cap;
	v->pcm_len -= take;
}

/* Fetches and decodes the next Ogg audio packet, appending any PCM to the ring. */
static int
vorbis_decode_next_packet(
	struct strato_vorbis *v)
{
	const unsigned char *pkt_data;
	size_t pkt_size;
	int64_t granule;
	int last;
	int ogg_rc;
	struct strato_vorbis_bits b;
	uint32_t pkt_type;
	uint32_t mode_num;
	unsigned mode_bits;
	const struct strato_vorbis_mode *mode;
	const struct strato_vorbis_mapping *map;
	unsigned curr_n;
	unsigned half_n;
	unsigned prev_flag;
	unsigned next_flag;
	unsigned c;
	unsigned s;
	unsigned ch_bundle;
	uint16_t step;
	uint8_t mag;
	uint8_t ang;
	uint8_t submap;
	struct strato_vorbis_floor_data fl_data[2];
	int no_residue[2];
	int dnd[2];
	float *res_ptrs[2];
	float m_val;
	float a_val;
	float new_m;
	float new_a;
	unsigned k;
	const struct strato_mdct *mdct;
	int overrun;
	int rc;

	/* Reads the next complete packet from the Ogg demultiplexer. */
	ogg_rc = strato_ogg_packet(&v->ogg, &pkt_data, &pkt_size, &granule, &last);
	if (ogg_rc < 0)
		return STRATO_VORBIS_ERR_CORRUPT;

	if (ogg_rc == 0) {
		v->head_calibrated = 1;
		v->eof = 1;
		return 0;
	}

	/* Decodes packet type, mode number, and long-window overlap flags (section 4.3.1). */
	strato_vorbis_bits_init(&b, pkt_data, pkt_size);
	mode_bits = v->mode_count > 1U ? strato_vorbis_ilog((uint32_t)v->mode_count - 1U) : 0U;
	pkt_type = strato_vorbis_bits_read(&b, 1U);
	mode_num = strato_vorbis_bits_read(&b, mode_bits);
	overrun = strato_vorbis_bits_overrun(&b);
	if (overrun != 0 || pkt_type != 0U || mode_num >= (uint32_t)v->mode_count) {
		if (last != 0) {
			v->head_calibrated = 1;
			v->eof = 1;
		}
		return 0;
	}

	mode = &v->modes[mode_num];
	curr_n = mode->blockflag != 0U ? (unsigned)v->blocksize_1 : (unsigned)v->blocksize_0;
	half_n = curr_n / 2U;

	prev_flag = 0U;
	next_flag = 0U;
	if (mode->blockflag != 0U) {
		prev_flag = strato_vorbis_bits_read(&b, 1U);
		next_flag = strato_vorbis_bits_read(&b, 1U);
		overrun = strato_vorbis_bits_overrun(&b);
		if (overrun != 0) {
			if (last != 0) {
				v->head_calibrated = 1;
				v->eof = 1;
			}
			return 0;
		}
	}

	map = &v->mappings[mode->mapping];

	/* Decodes per-channel floor curves and tracks unused channels (section 4.3.2). */
	for (c = 0U; c < (unsigned)v->channels; c++) {
		submap = map->submaps > 1U ? map->mux[c] : 0U;
		rc = strato_vorbis_floor_decode_packet(v,
						       &v->floors[map->submap_floor[submap]],
						       &b,
						       &fl_data[c]);
		if (rc < 0)
			return rc;

		no_residue[c] = fl_data[c].used == 0 ? 1 : 0;
	}

	/* Zeroes all channel vectors and jumps to overlap-add on EOP during floor decode. */
	overrun = strato_vorbis_bits_overrun(&b);
	if (overrun != 0) {
		for (c = 0U; c < (unsigned)v->channels; c++)
			memset(v->time_buf[c], 0, (size_t)curr_n * sizeof(float));

		vorbis_overlap_and_queue(v, curr_n);
		vorbis_apply_granule(v, granule, last);
		return 0;
	}

	/* Propagates nonzero residue status across coupled channel pairs (section 4.3.3). */
	for (step = 0U; step < map->coupling_steps; step++) {
		mag = map->coupling_mag[step];
		ang = map->coupling_ang[step];
		if (no_residue[mag] == 0 || no_residue[ang] == 0) {
			no_residue[mag] = 0;
			no_residue[ang] = 0;
		}
	}

	/* Decodes residue vectors grouped by submap (section 4.3.4). */
	for (s = 0U; s < (unsigned)map->submaps; s++) {
		ch_bundle = 0U;
		for (c = 0U; c < (unsigned)v->channels; c++) {
			submap = map->submaps > 1U ? map->mux[c] : 0U;
			if ((unsigned)submap == s) {
				dnd[ch_bundle] = no_residue[c];
				res_ptrs[ch_bundle] = v->res_buf[c];
				ch_bundle++;
			}
		}

		if (ch_bundle == 0U)
			continue;

		rc = strato_vorbis_residue_decode(v,
						  &v->residues[map->submap_residue[s]],
						  &b,
						  res_ptrs,
						  dnd,
						  ch_bundle,
						  curr_n);
		if (rc < 0)
			return rc;
	}

	/* Applies inverse channel coupling in descending step order (section 4.3.5). */
	for (step = map->coupling_steps; step > 0U; step--) {
		mag = map->coupling_mag[step - 1U];
		ang = map->coupling_ang[step - 1U];
		for (k = 0U; k < half_n; k++) {
			m_val = v->res_buf[mag][k];
			a_val = v->res_buf[ang][k];
			if (m_val > 0.0f) {
				if (a_val > 0.0f) {
					new_m = m_val;
					new_a = m_val - a_val;
				} else {
					new_a = m_val;
					new_m = m_val + a_val;
				}
			} else {
				if (a_val > 0.0f) {
					new_m = m_val;
					new_a = m_val + a_val;
				} else {
					new_a = m_val;
					new_m = m_val - a_val;
				}
			}
			v->res_buf[mag][k] = new_m;
			v->res_buf[ang][k] = new_a;
		}
	}

	/* Synthesizes floor curves, multiplies by residue, and runs windowed IMDCT. */
	mdct = (mode->blockflag != 0U && v->blocksize_1 != v->blocksize_0) ? &v->mdct[1] : &v->mdct[0];
	for (c = 0U; c < (unsigned)v->channels; c++) {
		submap = map->submaps > 1U ? map->mux[c] : 0U;
		rc = strato_vorbis_floor_synthesize(&v->floors[map->submap_floor[submap]],
						    &fl_data[c],
						    v->floor_buf[c],
						    half_n);
		if (rc < 0)
			return rc;

		for (k = 0U; k < half_n; k++)
			v->spec_buf[k] = v->floor_buf[c][k] * v->res_buf[c][k];

		strato_mdct_inverse(mdct, v->spec_buf, v->time_buf[c]);
		vorbis_apply_window(v,
				    curr_n,
				    (unsigned)mode->blockflag,
				    prev_flag,
				    next_flag,
				    v->time_buf[c]);
	}

	/* Overlaps with the previous frame, queues PCM, and applies page granule trimming. */
	vorbis_overlap_and_queue(v, curr_n);
	vorbis_apply_granule(v, granule, last);

	/* Succeeded: packet decoded. */
	return 0;
}
