/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Software H.264 Constrained Baseline encoder (CAVLC, I and P slices,
 * low-latency, zero B-frames) registered as a libmedia encoding back end.
 */

#include "h264enc-bits.h"
#include "h264enc-mb.h"
#include "h264enc-residual.h"
#include "userland/desktop/libmedia/media-private.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Bitstream scratch capacity for one encoded access unit (4 MiB). */
#define H264ENC_BUF_CAP		(4U * 1024U * 1024U)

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

static int build_parameter_sets(struct h264sw_enc *enc, const struct media_encoder_config *config);
static void write_video_signal_type(struct h264enc_bits *bits, const struct media_encoder_config *config);
static int encode_frame(struct h264sw_enc *enc, const struct media_encoder_picture *picture, int is_idr);
static void write_slice_header(const struct h264sw_enc *enc, struct h264enc_bits *bits, int is_idr);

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
	if (count == NULL)
		return EINVAL;
	if (codec != MEDIA_CODEC_H264) {
		*count = 0U;
		return 0;
	}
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
	if (config == NULL || state == NULL)
		return EINVAL;
	if (config->codec != MEDIA_CODEC_H264)
		return MEDIA_PROBLEM_CONFIG;
	if (config->input != MEDIA_ENCODER_INPUT_NV12 &&
	    config->input != MEDIA_ENCODER_INPUT_I420)
		return MEDIA_PROBLEM_CONFIG;
	if (config->profile != MEDIA_ENCODER_PROFILE_DEFAULT &&
	    config->profile != MEDIA_ENCODER_PROFILE_H264_CONSTRAINED_BASELINE)
		return MEDIA_PROBLEM_CONFIG;
	enc = (struct h264sw_enc *)calloc(1U, sizeof(*enc));
	if (enc == NULL)
		return ENOMEM;
	enc->width = config->width;
	enc->height = config->height;
	enc->mb_w = (config->width + 15U) / 16U;
	enc->mb_h = (config->height + 15U) / 16U;
	enc->stride_y = enc->mb_w * 16U;
	enc->stride_c = enc->mb_w * 8U;
	enc->input = config->input;
	enc->qp = config->qp > 0U ? config->qp : 26U;
	if (enc->qp < H264ENC_QP_MIN)
		enc->qp = H264ENC_QP_MIN;
	if (enc->qp > H264ENC_QP_MAX)
		enc->qp = H264ENC_QP_MAX;
	enc->key_interval = config->key_interval > 0U ? config->key_interval : 60U;
	enc->force_idr = 1;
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
	enc->ps_buf = (uint8_t *)malloc(256U);
	enc->au_buf = (uint8_t *)malloc(H264ENC_BUF_CAP);
	enc->rbsp = (uint8_t *)malloc(H264ENC_BUF_CAP);
	if (enc->cur_y == NULL || enc->cur_u == NULL || enc->cur_v == NULL ||
	    enc->ref_y == NULL || enc->ref_u == NULL || enc->ref_v == NULL ||
	    enc->nz_y == NULL || enc->nz_u == NULL || enc->nz_v == NULL ||
	    enc->coded_qp == NULL ||
	    enc->ps_buf == NULL || enc->au_buf == NULL || enc->rbsp == NULL) {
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

	/* One band holds the whole picture. */
	enc->bands[0].first_row = 0U;
	enc->bands[0].rows = enc->mb_h;
	enc->band_count = 1U;

	h264enc_residual_init();
	h264enc_mb_tables(enc);
	if (build_parameter_sets(enc, config) != 0) {
		enc_close(enc);
		return EINVAL;
	}
	*state = enc;
	return 0;
}

/* Accepts one CPU picture (or NULL to drain) and encodes it immediately. */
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
	enc = (struct h264sw_enc *)state;
	if (picture == NULL) {
		enc->draining = 1;
		return 0;
	}
	if (enc->has_packet != 0)
		return EAGAIN;
	is_idr = 0;
	if (enc->force_idr != 0 || (flags & MEDIA_ENCODE_FORCE_KEY) != 0U ||
	    enc->frames_since_idr >= enc->key_interval) {
		is_idr = 1;
		enc->force_idr = 0;
		enc->frames_since_idr = 0U;
		enc->frame_num = 0U;
	} else {
		enc->frames_since_idr++;
	}
	{
		uint32_t saved_qp;
		saved_qp = enc->qp;
		if ((flags & MEDIA_ENCODE_HIGH_QUALITY) != 0U && enc->qp > 8U)
			enc->qp = 8U;
		error = encode_frame(enc, picture, is_idr);
		enc->qp = saved_qp;
	}

	/* A picture that failed leaves the planes of the decoder behind, so the next one is a key picture. */
	if (error != 0) {
		enc->force_idr = 1;
		return error;
	}
	enc->pkt_time = time_us;
	enc->pkt_key = is_idr;
	enc->has_packet = 1;
	enc->frame_num = (enc->frame_num + 1U) & 15U;
	if (is_idr != 0)
		enc->idr_id = (enc->idr_id + 1U) & 7U;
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
	(void)flags;
	enc = (struct h264sw_enc *)state;
	if (enc->has_packet == 0) {
		if (enc->draining != 0)
			return MEDIA_ENCODER_DRAINED;
		return EAGAIN;
	}
	packet->data = enc->au_buf;
	packet->size = enc->au_len;
	packet->time_us = enc->pkt_time;
	packet->decode_time_us = enc->pkt_time;
	packet->flags = enc->pkt_key != 0 ? MEDIA_ENCODED_KEY : 0U;
	enc->has_packet = 0;
	return 0;
}

/* Updates target bitrate by adjusting QP slightly within safe bounds. */
static int
enc_set_rate(
	void *state,
	uint32_t bitrate,
	uint32_t max_bitrate)
{
	struct h264sw_enc *enc;
	(void)max_bitrate;
	enc = (struct h264sw_enc *)state;
	if (bitrate < 500000U)
		enc->qp = 34U;
	else if (bitrate < 2000000U)
		enc->qp = 28U;
	else
		enc->qp = 24U;
	return 0;
}

/* Sets the quantizer of the pictures sent from now on. */
static int
enc_set_quantizer(
	void *state,
	unsigned qp)
{
	struct h264sw_enc *enc;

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
	enc = (const struct h264sw_enc *)state;
	*stats = enc->stats;
}

/* Frees all buffers allocated by the software H.264 encoder. */
static void
enc_close(
	void *state)
{
	struct h264sw_enc *enc;
	if (state == NULL)
		return;
	enc = (struct h264sw_enc *)state;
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
	free(enc->ps_buf);
	free(enc->au_buf);
	free(enc->rbsp);
	free(enc);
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

	/* Encodes SPS RBSP. */
	h264enc_bits_init(&bw, tmp, sizeof(tmp));
	h264enc_bits_put(&bw, 66U, 8U);
	h264enc_bits_put(&bw, 0x40U, 8U);
	h264enc_bits_put(&bw, 41U, 8U);
	h264enc_bits_ue(&bw, 0U);
	h264enc_bits_ue(&bw, 0U);
	h264enc_bits_ue(&bw, 2U);
	h264enc_bits_ue(&bw, 1U);
	h264enc_bits_put(&bw, 0U, 1U);
	h264enc_bits_ue(&bw, enc->mb_w - 1U);
	h264enc_bits_ue(&bw, enc->mb_h - 1U);
	h264enc_bits_put(&bw, 1U, 1U);
	h264enc_bits_put(&bw, 1U, 1U);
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
	if (bw.overflow != 0)
		return EINVAL;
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
	if (bw.overflow != 0)
		return EINVAL;
	pps_sz = h264enc_nal(tmp, bw.size, 0x68U, enc->ps_buf + sps_sz,
				256U - sps_sz);
	if (pps_sz == 0U)
		return EINVAL;
	enc->ps_len = sps_sz + pps_sz;
	return 0;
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

/*
 * Encodes one picture, the whole of it one I slice (is_idr) or P slice, into
 * enc->au_buf.
 */
static int
encode_frame(
	struct h264sw_enc *enc,
	const struct media_encoder_picture *picture,
	int is_idr)
{
	struct h264enc_band *band;
	struct h264enc_mb mb;
	uint32_t mbx;
	uint32_t mby;
	uint32_t skip_run;
	uint8_t nal_hdr;
	size_t out_sz;
	int changed;
	int skipped;

	/* The slice header; a key picture starts with no coded values. */
	band = &enc->bands[0];
	h264enc_bits_init(&band->bits, enc->rbsp, H264ENC_BUF_CAP);
	write_slice_header(enc, &band->bits, is_idr);
	if (is_idr != 0) {
		memset(enc->nz_y, 0, (size_t)enc->mb_w * enc->mb_h * 16U);
		memset(enc->nz_u, 0, (size_t)enc->mb_w * enc->mb_h * 4U);
		memset(enc->nz_v, 0, (size_t)enc->mb_w * enc->mb_h * 4U);
	}

	/* Each macroblock in raster order: skipped, or predicted, written and reconstructed. */
	skip_run = 0U;
	for (mby = 0U; mby < enc->mb_h; mby++) {
		for (mbx = 0U; mbx < enc->mb_w; mbx++) {
			/* The macroblock of the picture, and whether it changed since the one before. */
			changed = h264enc_mb_load(enc, picture, mbx, mby);

			/* A P picture skips a macroblock that has nothing new to say. */
			skipped = 0;
			if (is_idr == 0)
				skipped = h264enc_mb_can_skip(enc, mbx, mby, changed);
			if (skipped != 0) {
				h264enc_mb_skip(enc, mbx, mby);
				skip_run++;
				continue;
			}

			/* The levels; a P picture also skips a macroblock that the transform leaves nothing of. */
			h264enc_mb_transform(enc, band, mbx, mby, is_idr, &mb);
			if (is_idr == 0 && mb.cbp == 0U) {
				h264enc_mb_skip(enc, mbx, mby);
				skip_run++;
				continue;
			}

			/* Their syntax and what a decoder makes of them. */
			h264enc_mb_write(enc, band, mbx, mby, is_idr, &mb, skip_run);
			h264enc_mb_rebuild(enc, mbx, mby, is_idr, &mb);
			skip_run = 0U;
		}
	}

	/* The skips at the end of a P slice, and the end of the slice. */
	if (is_idr == 0 && skip_run > 0U)
		h264enc_bits_ue(&band->bits, skip_run);
	h264enc_bits_end(&band->bits);
	if (band->bits.overflow != 0)
		return ENOBUFS;

	/* The slice as a NAL unit: an IDR picture's, or one of a P picture. */
	nal_hdr = 0x41U;
	if (is_idr != 0)
		nal_hdr = 0x65U;
	out_sz = h264enc_nal(enc->rbsp, band->bits.size, nal_hdr, enc->au_buf, H264ENC_BUF_CAP);
	if (out_sz == 0U)
		return ENOBUFS;
	enc->au_len = out_sz;

	/* Succeeded: the access unit waits to be received. */
	return 0;
}

/* Writes the slice header (7.3.3) of the slice that holds the whole picture. */
static void
write_slice_header(
	const struct h264sw_enc *enc,
	struct h264enc_bits *bits,
	int is_idr)
{
	/* first_mb_in_slice, slice_type (7: all I, 5: all P), pic_parameter_set_id and frame_num. */
	h264enc_bits_ue(bits, 0U);
	if (is_idr != 0)
		h264enc_bits_ue(bits, 7U);
	else
		h264enc_bits_ue(bits, 5U);
	h264enc_bits_ue(bits, 0U);
	h264enc_bits_put(bits, enc->frame_num, 4U);

	/* idr_pic_id and the marking of an IDR picture, or a P picture's reference lists and marking unchanged. */
	if (is_idr != 0) {
		h264enc_bits_ue(bits, enc->idr_id);
		h264enc_bits_put(bits, 0U, 1U);
		h264enc_bits_put(bits, 0U, 1U);
	} else {
		h264enc_bits_put(bits, 0U, 1U);
		h264enc_bits_put(bits, 0U, 1U);
		h264enc_bits_put(bits, 0U, 1U);
	}

	/* slice_qp_delta, and disable_deblocking_filter_idc 1: no filter. */
	h264enc_bits_se(bits, (int32_t)enc->qp - 26);
	h264enc_bits_ue(bits, 1U);
}
