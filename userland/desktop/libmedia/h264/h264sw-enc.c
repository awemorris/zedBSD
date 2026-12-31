/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Software H.264 Constrained Baseline encoder (CAVLC, I and P slices,
 * low-latency, zero B-frames) registered as a libmedia encoding back end.
 * A picture is coded as one slice for each of its bands (h264enc-band.h),
 * at the configured quantizer, or under CBR and VBR at the one the bit rate
 * control chooses (h264enc-rate.h).
 */

#include "h264enc-band.h"
#include "h264enc-bits.h"
#include "h264enc-mb.h"
#include "h264enc-residual.h"
#include "userland/desktop/libmedia/media-private.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The level_idc a stream has unless it needs a higher one, level 4.1. */
#define H264ENC_LEVEL_MIN	41U

/* Under a rate control, unchanged macroblocks are written again while fewer than one in this many changed. */
#define H264ENC_STILL_PART	10U

/* Minimum and maximum quantizer values in H.264. */
#define H264ENC_QP_MIN		10U
#define H264ENC_QP_MAX		51U

static int enc_query(unsigned codec, struct media_encoder_info *infos, unsigned capacity, unsigned *count);
static int enc_open(const struct media_encoder_config *config, void **state);
static int enc_send(void *state, const struct media_encoder_picture *picture, int64_t time_us, unsigned flags);
static int enc_receive(void *state, unsigned flags, struct media_encoded *packet);
static int enc_set_rate(void *state, uint32_t bitrate, uint32_t max_bitrate);
static int enc_set_quantizer(void *state, unsigned qp);
static int enc_parameter_sets(const void *state, const uint8_t **data, size_t *size);
static void enc_stats(const void *state, struct media_encoder_stats *stats);
static void enc_close(void *state);

static int code_fixed(struct h264sw_enc *enc, const struct media_encoder_picture *picture, int is_idr, unsigned flags);
static int code_rated(struct h264sw_enc *enc, const struct media_encoder_picture *picture, int is_idr, int64_t time_us);
static void share_again(struct h264sw_enc *enc, uint32_t changed, uint64_t budget);
static int build_parameter_sets(struct h264sw_enc *enc, const struct media_encoder_config *config);
static uint32_t choose_level(const struct h264sw_enc *enc, const struct media_encoder_config *config);
static void write_video_signal_type(struct h264enc_bits *bits, const struct media_encoder_config *config);

/* Software H.264 encoder operations table. */
const struct media_encoder_ops media_h264sw_encoder_ops = {
	"h264sw-enc",
	MEDIA_ENCODER_SOFTWARE,
	enc_query,
	enc_open,
	enc_send,
	NULL,
	NULL,
	NULL,
	enc_receive,
	enc_set_rate,
	enc_set_quantizer,
	enc_parameter_sets,
	enc_stats,
	enc_close
};

/* Reports h264sw-enc capabilities for H.264 queries. */
static int
enc_query(
	unsigned codec,
	struct media_encoder_info *infos,
	unsigned capacity,
	unsigned *count)
{
	/* The count is where the answer goes. */
	if (count == NULL)
		return EINVAL;

	/* No other codec is encoded here. */
	if (codec != MEDIA_CODEC_H264) {
		*count = 0U;
		return 0;
	}

	/* One encoder, described when there is room for it. */
	*count = 1U;
	if (infos != NULL && capacity > 0U) {
		memset(&infos[0], 0, sizeof(infos[0]));
		snprintf(infos[0].backend, sizeof(infos[0].backend), "h264sw-enc");
		infos[0].kind = MEDIA_ENCODER_SOFTWARE;
		infos[0].codec = MEDIA_CODEC_H264;
		infos[0].profiles =
			(1U << MEDIA_ENCODER_PROFILE_DEFAULT) |
			(1U << MEDIA_ENCODER_PROFILE_H264_CONSTRAINED_BASELINE);
		infos[0].min_width = 16U;
		infos[0].min_height = 16U;
		infos[0].max_width = 3840U;
		infos[0].max_height = 2160U;
		infos[0].step = 2U;
		infos[0].rate_controls =
			(1U << MEDIA_ENCODER_RATE_DEFAULT) |
			(1U << MEDIA_ENCODER_RATE_CQP) |
			(1U << MEDIA_ENCODER_RATE_CBR) |
			(1U << MEDIA_ENCODER_RATE_VBR);
		infos[0].min_qp = H264ENC_QP_MIN;
		infos[0].max_qp = H264ENC_QP_MAX;
		infos[0].max_b_frames = 0U;
		infos[0].max_references = 1U;
		infos[0].quality_levels = 1U;
		infos[0].inputs =
			MEDIA_ENCODER_INPUT_NV12 | MEDIA_ENCODER_INPUT_I420;
		infos[0].flags = MEDIA_ENCODER_RATE_CHANGE;
	}

	/* Succeeded: what it can do. */
	return 0;
}

/* Opens a software H.264 encoder for config. */
static int
enc_open(
	const struct media_encoder_config *config,
	void **state)
{
	struct h264sw_enc *enc;
	size_t y_bytes;
	size_t c_bytes;
	size_t mb_count;
	int error;

	/* Only H.264 from a CPU picture, in the baseline profile. */
	if (config == NULL || state == NULL)
		return EINVAL;

	/* The codec. */
	if (config->codec != MEDIA_CODEC_H264)
		return MEDIA_PROBLEM_CONFIG;

	/* The picture's layout. */
	if (config->input != MEDIA_ENCODER_INPUT_NV12 &&
	    config->input != MEDIA_ENCODER_INPUT_I420)
		return MEDIA_PROBLEM_CONFIG;

	/* The profile. */
	if (config->profile != MEDIA_ENCODER_PROFILE_DEFAULT &&
	    config->profile != MEDIA_ENCODER_PROFILE_H264_CONSTRAINED_BASELINE)
		return MEDIA_PROBLEM_CONFIG;

	/* The encoder's record. */
	enc = (struct h264sw_enc *)calloc(1U, sizeof(*enc));
	if (enc == NULL)
		return ENOMEM;

	/* The picture's size, in macroblocks and the planes' strides. */
	enc->width = config->width;
	enc->height = config->height;
	enc->mb_w = (config->width + 15U) / 16U;
	enc->mb_h = (config->height + 15U) / 16U;
	enc->stride_y = enc->mb_w * 16U;
	enc->stride_c = enc->mb_w * 8U;
	enc->input = config->input;

	/* The quantizer of the configuration, within the range. */
	enc->qp = config->qp > 0U ? config->qp : 26U;
	if (enc->qp < H264ENC_QP_MIN)
		enc->qp = H264ENC_QP_MIN;

	/* Nor above it. */
	if (enc->qp > H264ENC_QP_MAX)
		enc->qp = H264ENC_QP_MAX;

	/* The first picture is a key picture. */
	enc->key_interval = config->key_interval > 0U ? config->key_interval : 60U;
	enc->force_idr = 1;

	/* CBR and VBR choose each picture's quantizer by the bits the pictures take. */
	if ((config->rate_control == MEDIA_ENCODER_RATE_CBR ||
	     config->rate_control == MEDIA_ENCODER_RATE_VBR) &&
	    config->bitrate > 0U) {
		enc->rate_on = 1;
		h264enc_rate_init(&enc->rate, config->bitrate, config->max_bitrate);
	}

	/* The planes, the counts and the parameter sets' room. */
	y_bytes = (size_t)enc->stride_y * (size_t)(enc->mb_h * 16U);
	c_bytes = (size_t)enc->stride_c * (size_t)(enc->mb_h * 8U);
	mb_count = (size_t)enc->mb_w * (size_t)enc->mb_h;
	enc->cur_y = (uint8_t *)calloc(1U, y_bytes);
	enc->cur_u = (uint8_t *)calloc(1U, c_bytes);
	enc->cur_v = (uint8_t *)calloc(1U, c_bytes);
	enc->ref_y = (uint8_t *)calloc(1U, y_bytes);
	enc->ref_u = (uint8_t *)calloc(1U, c_bytes);
	enc->ref_v = (uint8_t *)calloc(1U, c_bytes);
	enc->nz_y = (uint8_t *)calloc(mb_count, 16U);
	enc->nz_u = (uint8_t *)calloc(mb_count, 4U);
	enc->nz_v = (uint8_t *)calloc(mb_count, 4U);
	enc->coded_qp = (uint8_t *)malloc(mb_count);
	enc->mb_state = (uint8_t *)calloc(1U, mb_count);
	enc->ps_buf = (uint8_t *)malloc(256U);
	if (enc->cur_y == NULL ||
	    enc->cur_u == NULL ||
	    enc->cur_v == NULL ||
	    enc->ref_y == NULL ||
	    enc->ref_u == NULL ||
	    enc->ref_v == NULL ||
	    enc->nz_y == NULL ||
	    enc->nz_u == NULL ||
	    enc->nz_v == NULL ||
	    enc->coded_qp == NULL ||
	    enc->mb_state == NULL ||
	    enc->ps_buf == NULL) {
		enc_close(enc);
		return ENOMEM;
	}

	/* NV12's chroma pairs are kept as they come, to compare the next picture with. */
	if (config->input == MEDIA_ENCODER_INPUT_NV12) {
		enc->cur_uv = (uint8_t *)calloc(1U, (size_t)enc->stride_y * (size_t)(enc->mb_h * 8U));
		if (enc->cur_uv == NULL) {
			enc_close(enc);
			return ENOMEM;
		}
	}

	/* No macroblock is written yet. */
	memset(enc->coded_qp, 255, mb_count);

	/* The tables of the code and of this size, and the parameter sets. */
	h264enc_residual_init();
	h264enc_mb_tables(enc);
	error = build_parameter_sets(enc, config);
	if (error != 0) {
		enc_close(enc);
		return EINVAL;
	}

	/* The bands the picture is coded in, and their buffers. */
	error = h264enc_bands_open(enc, config);
	if (error != 0) {
		enc_close(enc);
		return error;
	}

	/* Succeeded: the encoder is the caller's. */
	*state = enc;
	return 0;
}

/*
 * Accepts one CPU picture (or NULL to drain) and encodes it immediately,
 * time_us being when it was taken.
 */
static int
enc_send(
	void *state,
	const struct media_encoder_picture *picture,
	int64_t time_us,
	unsigned flags)
{
	struct h264sw_enc *enc;
	int is_idr;
	int error;

	/* A NULL picture drains: the packet that waits is the last one. */
	enc = (struct h264sw_enc *)state;
	if (picture == NULL) {
		enc->draining = 1;
		return 0;
	}

	/* One picture's packet waits at a time. */
	if (enc->has_packet != 0)
		return EAGAIN;

	/* A key picture when one is forced or due, else one predicted from the one before. */
	is_idr = 0;
	if (enc->force_idr != 0 ||
	    (flags & MEDIA_ENCODE_FORCE_KEY) != 0U ||
	    enc->frames_since_idr >= enc->key_interval) {
		is_idr = 1;
		enc->force_idr = 0;
		enc->frames_since_idr = 0U;
		enc->frame_num = 0U;
	} else {
		enc->frames_since_idr++;
	}

	/* At the configured quantizer, or at the one the rate control chooses. */
	if (enc->rate_on != 0)
		error = code_rated(enc, picture, is_idr, time_us);
	else
		error = code_fixed(enc, picture, is_idr, flags);

	/* A picture that failed leaves the planes of the decoder behind, so the next one is a key picture. */
	if (error != 0) {
		enc->force_idr = 1;
		return error;
	}

	/* The packet waits, and the numbers of the next picture are counted on. */
	enc->pkt_time = time_us;
	enc->pkt_key = is_idr;
	enc->has_packet = 1;
	enc->frame_num = (enc->frame_num + 1U) & 15U;
	if (is_idr != 0)
		enc->idr_id = (enc->idr_id + 1U) & 7U;

	/* Succeeded: the picture is coded. */
	return 0;
}

/* Returns the encoded access unit in Annex B without parameter sets. */
static int
enc_receive(
	void *state,
	unsigned flags,
	struct media_encoded *packet)
{
	struct h264sw_enc *enc;

	/* No flag changes what is given. */
	(void)flags;

	/* Without a packet: drained for good, or not yet. */
	enc = (struct h264sw_enc *)state;
	if (enc->has_packet == 0) {
		if (enc->draining != 0)
			return MEDIA_ENCODER_DRAINED;

		/* The caller sends a picture first. */
		return EAGAIN;
	}

	/* The access unit of the last picture, given once. */
	packet->data = enc->au_buf;
	packet->size = enc->au_len;
	packet->time_us = enc->pkt_time;
	packet->decode_time_us = enc->pkt_time;
	packet->flags = enc->pkt_key != 0 ? MEDIA_ENCODED_KEY : 0U;
	enc->has_packet = 0;

	/* Succeeded: the packet points into the encoder's buffer. */
	return 0;
}

/* Changes the bit rates of a CBR or VBR encoder from the next picture on. */
static int
enc_set_rate(
	void *state,
	uint32_t bitrate,
	uint32_t max_bitrate)
{
	struct h264sw_enc *enc;

	/* Only a rate control has bit rates to change. */
	enc = (struct h264sw_enc *)state;
	if (enc->rate_on == 0 || bitrate == 0U)
		return EINVAL;

	/* The new rates count from the next picture. */
	h264enc_rate_set(&enc->rate, bitrate, max_bitrate);

	/* Succeeded: the next picture is coded to them. */
	return 0;
}

/* Sets the quantizer of the pictures sent from now on. */
static int
enc_set_quantizer(
	void *state,
	unsigned qp)
{
	struct h264sw_enc *enc;

	/* The encoder. */
	enc = (struct h264sw_enc *)state;

	/* Refuses a quantizer outside the range the query states. */
	if (qp < H264ENC_QP_MIN || qp > H264ENC_QP_MAX)
		return EINVAL;

	/* Each picture's slice and blocks are made with it. */
	enc->qp = qp;

	/* Succeeded: the next picture has the new quantizer. */
	return 0;
}

/* Returns Annex-B SPS + PPS parameter sets owned by enc until close. */
static int
enc_parameter_sets(
	const void *state,
	const uint8_t **data,
	size_t *size)
{
	const struct h264sw_enc *enc;

	/* Succeeded: the sets built at the open. */
	enc = (const struct h264sw_enc *)state;
	*data = enc->ps_buf;
	*size = enc->ps_len;
	return 0;
}

/* Reports encoder statistics. */
static void
enc_stats(
	const void *state,
	struct media_encoder_stats *stats)
{
	const struct h264sw_enc *enc;

	/* The counts so far. */
	enc = (const struct h264sw_enc *)state;
	*stats = enc->stats;
}

/* Frees all buffers allocated by the software H.264 encoder. */
static void
enc_close(
	void *state)
{
	struct h264sw_enc *enc;

	/* Nothing to free. */
	if (state == NULL)
		return;

	/* The encoder. */
	enc = (struct h264sw_enc *)state;

	/* The bands go first: their threads end before the planes they code into. */
	h264enc_bands_close(enc);

	/* The planes, the tables and the record. */
	free(enc->cur_y);
	free(enc->cur_u);
	free(enc->cur_v);
	free(enc->cur_uv);
	free(enc->ref_y);
	free(enc->ref_u);
	free(enc->ref_v);
	free(enc->nz_y);
	free(enc->nz_u);
	free(enc->nz_v);
	free(enc->coded_qp);
	free(enc->mb_state);
	free(enc->ps_buf);
	free(enc);
}

/*
 * Codes a picture at the configured quantizer, or for one asked in high
 * quality at a finer one, each macroblock loaded as it is coded.
 */
static int
code_fixed(
	struct h264sw_enc *enc,
	const struct media_encoder_picture *picture,
	int is_idr,
	unsigned flags)
{
	uint32_t configured;
	int error;

	/* The finer quantizer lasts for this picture alone. */
	configured = enc->qp;
	if ((flags & MEDIA_ENCODE_HIGH_QUALITY) != 0U && enc->qp > 8U)
		enc->qp = 8U;

	/* Each macroblock loaded as it is coded. */
	error = h264enc_bands_encode(enc, picture, is_idr, 0);
	enc->qp = configured;
	if (error != 0)
		return error;

	/* Succeeded: the picture is coded. */
	return 0;
}

/*
 * Codes a picture under a rate control: loads it, chooses its quantizer and
 * each band's share of its budget by how much of it changed, codes it, and
 * accounts what it took.  A picture asked in high quality is coded like any
 * other.
 */
static int
code_rated(
	struct h264sw_enc *enc,
	const struct media_encoder_picture *picture,
	int is_idr,
	int64_t time_us)
{
	struct h264enc_band *band;
	uint64_t budget;
	uint64_t qp_sum;
	uint32_t macroblocks;
	uint32_t changed;
	uint32_t expected;
	uint32_t written;
	uint32_t index;
	int error;

	/* How much of the picture changed. */
	h264enc_bands_load(enc, picture);
	macroblocks = enc->mb_w * enc->mb_h;
	changed = 0U;
	for (index = 0U; index < enc->band_count; index++)
		changed += enc->bands[index].changed;

	/* A key picture changes every one. */
	if (is_idr != 0)
		changed = macroblocks;

	/* The picture's quantizer and budget, and each band's share of twice its part, before its rows are made coarser. */
	enc->qp = h264enc_rate_picture(&enc->rate, time_us, changed, macroblocks, is_idr, &budget);
	for (index = 0U; index < enc->band_count; index++) {
		band = &enc->bands[index];
		expected = band->changed;
		if (is_idr != 0)
			expected = band->rows * enc->mb_w;

		/* The share of this band's changed part. */
		band->share = 0U;
		if (changed > 0U)
			band->share = budget * expected * 2U / changed;
	}

	/* A picture that hardly changed also brings coarse macroblocks up, with what its budget leaves. */
	for (index = 0U; index < enc->band_count; index++)
		enc->bands[index].quota = 0U;

	/* No coarse one is coded again yet. */
	if (is_idr == 0 && changed * H264ENC_STILL_PART < macroblocks)
		share_again(enc, changed, budget);

	/* The slices. */
	error = h264enc_bands_encode(enc, picture, is_idr, 1);
	if (error != 0)
		return error;

	/* What the picture took. */
	written = 0U;
	qp_sum = 0U;
	for (index = 0U; index < enc->band_count; index++) {
		written += enc->bands[index].written;
		qp_sum += enc->bands[index].qp_sum;
	}

	/* What the rate control learns from the picture. */
	h264enc_rate_done(&enc->rate, (uint64_t)enc->au_len * 8U, written, qp_sum);

	/* Succeeded: the picture is coded and accounted. */
	return 0;
}

/*
 * Shares the coarse macroblocks the budget has room to write again among the
 * bands, each by its part of all the coarse ones.
 */
static void
share_again(
	struct h264sw_enc *enc,
	uint32_t changed,
	uint64_t budget)
{
	struct h264enc_band *band;
	uint64_t spare;
	uint32_t coarse;
	uint32_t before;
	uint32_t upto;
	uint32_t index;

	/* The coarse macroblocks, and how many of them there is room for. */
	coarse = 0U;
	for (index = 0U; index < enc->band_count; index++)
		coarse += enc->bands[index].coarse;

	/* None is coarse. */
	if (coarse == 0U)
		return;

	/* The room the budget has for them. */
	spare = h264enc_rate_spare(&enc->rate, changed, budget);
	if (spare > coarse)
		spare = coarse;

	/*
	 * They are written finer than quantizer 26 only when this picture writes
	 * every one: while some have to wait, the bits go to more of them.
	 */
	enc->again_qp = enc->qp;
	if (enc->again_qp > H264ENC_RATE_QP_STILL || spare < coarse)
		enc->again_qp = H264ENC_RATE_QP_STILL;

	/* Each band's part of them, counted from the first band on so that the parts add up to all. */
	before = 0U;
	upto = 0U;
	for (index = 0U; index < enc->band_count; index++) {
		band = &enc->bands[index];
		upto += band->coarse;
		band->quota = (uint32_t)(spare * upto / coarse) - before;
		before += band->quota;
	}
}

/* Encodes Constrained Baseline SPS and PPS into enc->ps_buf. */
static int
build_parameter_sets(
	struct h264sw_enc *enc,
	const struct media_encoder_config *config)
{
	struct h264enc_bits bw;
	uint8_t tmp[128];
	size_t sps_sz;
	size_t pps_sz;
	uint32_t crop_r;
	uint32_t crop_b;
	uint32_t level;

	/* Encodes SPS RBSP. */
	h264enc_bits_init(&bw, tmp, sizeof(tmp));
	h264enc_bits_put(&bw, 66U, 8U);
	h264enc_bits_put(&bw, 0x40U, 8U);
	level = choose_level(enc, config);
	h264enc_bits_put(&bw, level, 8U);
	h264enc_bits_ue(&bw, 0U);
	h264enc_bits_ue(&bw, 0U);
	h264enc_bits_ue(&bw, 2U);
	h264enc_bits_ue(&bw, 1U);
	h264enc_bits_put(&bw, 0U, 1U);
	h264enc_bits_ue(&bw, enc->mb_w - 1U);
	h264enc_bits_ue(&bw, enc->mb_h - 1U);
	h264enc_bits_put(&bw, 1U, 1U);
	h264enc_bits_put(&bw, 1U, 1U);

	/* The picture cropped to its size from whole macroblocks. */
	crop_r = (enc->mb_w * 16U - enc->width) / 2U;
	crop_b = (enc->mb_h * 16U - enc->height) / 2U;
	if (crop_r > 0U || crop_b > 0U) {
		h264enc_bits_put(&bw, 1U, 1U);
		h264enc_bits_ue(&bw, 0U);
		h264enc_bits_ue(&bw, crop_r);
		h264enc_bits_ue(&bw, 0U);
		h264enc_bits_ue(&bw, crop_b);
	} else {
		h264enc_bits_put(&bw, 0U, 1U);
	}

	/* Emits VUI with max_num_reorder_frames=0 for zero-reorder low-latency DPB. */
	h264enc_bits_put(&bw, 1U, 1U);
	h264enc_bits_put(&bw, 0U, 1U);
	h264enc_bits_put(&bw, 0U, 1U);
	write_video_signal_type(&bw, config);
	h264enc_bits_put(&bw, 0U, 1U);
	h264enc_bits_put(&bw, 0U, 1U);
	h264enc_bits_put(&bw, 0U, 1U);
	h264enc_bits_put(&bw, 0U, 1U);
	h264enc_bits_put(&bw, 0U, 1U);
	h264enc_bits_put(&bw, 1U, 1U);
	h264enc_bits_put(&bw, 1U, 1U);
	h264enc_bits_ue(&bw, 0U);
	h264enc_bits_ue(&bw, 0U);
	h264enc_bits_ue(&bw, 10U);
	h264enc_bits_ue(&bw, 10U);
	h264enc_bits_ue(&bw, 0U);
	h264enc_bits_ue(&bw, 1U);
	h264enc_bits_end(&bw);

	/* A set that did not fit is refused. */
	if (bw.overflow != 0)
		return EINVAL;

	/* The SPS as a NAL unit, first in the buffer. */
	sps_sz = h264enc_nal(tmp, bw.size, 0x67U, enc->ps_buf, 256U);
	if (sps_sz == 0U)
		return EINVAL;

	/* Encodes PPS RBSP. */
	h264enc_bits_init(&bw, tmp, sizeof(tmp));
	h264enc_bits_ue(&bw, 0U);
	h264enc_bits_ue(&bw, 0U);
	h264enc_bits_put(&bw, 0U, 1U);
	h264enc_bits_put(&bw, 0U, 1U);
	h264enc_bits_ue(&bw, 0U);
	h264enc_bits_ue(&bw, 0U);
	h264enc_bits_ue(&bw, 0U);
	h264enc_bits_put(&bw, 0U, 1U);
	h264enc_bits_put(&bw, 0U, 2U);
	h264enc_bits_se(&bw, 0);
	h264enc_bits_se(&bw, 0);
	h264enc_bits_se(&bw, 0);
	h264enc_bits_put(&bw, 1U, 1U);
	h264enc_bits_put(&bw, 0U, 1U);
	h264enc_bits_put(&bw, 0U, 1U);
	h264enc_bits_end(&bw);

	/* Nor one of the PPS. */
	if (bw.overflow != 0)
		return EINVAL;

	/* It lies after the SPS. */
	pps_sz = h264enc_nal(tmp, bw.size, 0x68U, enc->ps_buf + sps_sz,
				256U - sps_sz);
	if (pps_sz == 0U)
		return EINVAL;

	/* Succeeded: both sets, one after the other. */
	enc->ps_len = sps_sz + pps_sz;
	return 0;
}

/*
 * Chooses the level_idc of the SPS: the configured one, else the lowest from
 * 4.1 on whose frame size and macroblock rate hold the stream, else 5.2.
 */
static uint32_t
choose_level(
	const struct h264sw_enc *enc,
	const struct media_encoder_config *config)
{
	/* level_idc, MaxFS and MaxMBPS of the levels from 4.1 (ITU-T H.264 (08/2021) Table A-1). */
	static const struct {
		uint32_t level;
		uint32_t frame;
		uint32_t second;
	} levels[] = {
		{ H264ENC_LEVEL_MIN, 8192U, 245760U },
		{ 42U, 8704U, 522240U },
		{ 50U, 22080U, 589824U },
		{ 51U, 36864U, 983040U },
		{ 52U, 36864U, 2073600U }
	};
	uint64_t needed;
	uint64_t allowed;
	uint32_t macroblocks;
	size_t at;

	/* A level the caller names is written as it is. */
	if (config->level != 0U && config->level <= 255U)
		return config->level;

	/* The first level whose picture and rate, in macroblocks a second, take the stream's. */
	macroblocks = enc->mb_w * enc->mb_h;
	needed = (uint64_t)macroblocks * config->rate_num;
	for (at = 0U; at < sizeof(levels) / sizeof(levels[0]) - 1U; at++) {
		allowed = (uint64_t)levels[at].second * config->rate_den;
		if (macroblocks <= levels[at].frame && needed <= allowed)
			break;
	}

	/* Succeeded: the level found, or 5.2. */
	return levels[at].level;
}

/*
 * Writes the video_signal_type of the VUI (E.1.1): the colour description of
 * the configuration, or nothing when it has none.
 */
static void
write_video_signal_type(
	struct h264enc_bits *bits,
	const struct media_encoder_config *config)
{
	/* video_signal_type_present_flag 0: a stream that says nothing of its colours. */
	if (config->colour_description == 0) {
		h264enc_bits_put(bits, 0U, 1U);
		return;
	}

	/* The flag, video_format 5 (unspecified), video_full_range_flag and colour_description_present_flag. */
	h264enc_bits_put(bits, 1U, 1U);
	h264enc_bits_put(bits, 5U, 3U);
	h264enc_bits_put(bits, (uint32_t)config->full_range, 1U);
	h264enc_bits_put(bits, 1U, 1U);

	/* colour_primaries, transfer_characteristics and matrix_coefficients, the code points of ITU-T H.273. */
	h264enc_bits_put(bits, config->primaries, 8U);
	h264enc_bits_put(bits, config->transfer, 8U);
	h264enc_bits_put(bits, config->matrix, 8U);
}
