/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The bands of the software H.264 encoder (h264enc-band.h).
 *
 * The rows are shared among the bands as evenly as they go, the first bands
 * taking the rows left over.  A band reads the picture and writes the planes,
 * the counts and the quantizers of its own rows, and its own buffers; the
 * rest of the encoder it only reads.
 */

#include "h264enc-band.h"
#include "userland/desktop/libmedia/media-os.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The bytes of a band's buffers for each of its macroblocks, and the bytes beside them. */
#define H264ENC_BAND_MB_BYTES		768U
#define H264ENC_BAND_SPARE_BYTES	4096U

/* The fewest macroblock rows of a band. */
#define H264ENC_BAND_ROWS_MIN		4U

/* The most threads a recording takes when the caller leaves the number to the encoder. */
#define H264ENC_BAND_RECORDING_THREADS	4U

static uint32_t band_count_choose(const struct h264sw_enc *enc, const struct media_encoder_config *config);
static int band_alloc(const struct h264sw_enc *enc, struct h264enc_band *band);
static void band_encode(struct h264sw_enc *enc, struct h264enc_band *band, const struct media_encoder_picture *picture, int is_idr);
static void band_write_header(const struct h264sw_enc *enc, struct h264enc_band *band, int is_idr);

/*
 * Divides the picture into bands and allocates the buffers of each and of the
 * access unit they make.
 */
int
h264enc_bands_open(
	struct h264sw_enc *enc,
	const struct media_encoder_config *config)
{
	struct h264enc_band *band;
	size_t room;
	uint32_t rows;
	uint32_t extra;
	uint32_t row;
	uint32_t index;
	int error;

	/* The rows of each band: an equal share, and one more for the first of them while rows are left over. */
	enc->band_count = band_count_choose(enc, config);
	rows = enc->mb_h / enc->band_count;
	extra = enc->mb_h % enc->band_count;
	row = 0U;
	for (index = 0U; index < enc->band_count; index++) {
		band = &enc->bands[index];
		band->first_row = row;
		band->rows = rows;
		if (index < extra)
			band->rows = rows + 1U;
		row += band->rows;
	}

	/* The buffers of each band, and the access unit's, which holds all of them. */
	room = 0U;
	for (index = 0U; index < enc->band_count; index++) {
		error = band_alloc(enc, &enc->bands[index]);
		if (error != 0)
			return error;
		room += enc->bands[index].room;
	}
	enc->au_buf = (uint8_t *)malloc(room);
	if (enc->au_buf == NULL)
		return ENOMEM;

	/* Succeeded: the encoder has its bands. */
	return 0;
}

/*
 * Codes every band of a picture as its slice and joins the slices, in the
 * order of their rows, into the access unit.
 */
int
h264enc_bands_encode(
	struct h264sw_enc *enc,
	const struct media_encoder_picture *picture,
	int is_idr)
{
	const struct h264enc_band *band;
	size_t size;
	uint32_t index;

	/* Each band's slice. */
	for (index = 0U; index < enc->band_count; index++)
		band_encode(enc, &enc->bands[index], picture, is_idr);

	/* The slices one after the other; one that did not fit fails the picture. */
	size = 0U;
	for (index = 0U; index < enc->band_count; index++) {
		band = &enc->bands[index];
		if (band->error != 0)
			return band->error;
		memcpy(enc->au_buf + size, band->nal, band->nal_size);
		size += band->nal_size;
	}
	enc->au_len = size;

	/* Succeeded: the access unit is whole. */
	return 0;
}

/*
 * Frees the buffers of the bands and of the access unit, those a failed open
 * did not allocate being NULL.
 */
void
h264enc_bands_close(
	struct h264sw_enc *enc)
{
	uint32_t index;

	/* Each band's buffers. */
	for (index = 0U; index < H264ENC_BANDS_MAX; index++) {
		free(enc->bands[index].rbsp);
		free(enc->bands[index].nal);
	}

	/* The access unit's. */
	free(enc->au_buf);
}

/*
 * Chooses the number of bands: the threads asked for, or for 0 one for a
 * low-latency stream and by the processors for a recording, never more than
 * the most or than the picture has rows for.
 */
static uint32_t
band_count_choose(
	const struct h264sw_enc *enc,
	const struct media_encoder_config *config)
{
	uint32_t count;
	uint32_t most;
	unsigned processors;

	/* The threads asked for, or the encoder's own choice by what the stream is for. */
	count = config->thread_count;
	if (count == 0U) {
		count = 1U;
		if (config->purpose == MEDIA_ENCODER_RECORDING) {
			processors = media_os_cpu_count();
			count = H264ENC_BAND_RECORDING_THREADS;
			if (processors < count)
				count = processors;
		}
	}

	/* No more than the most bands, nor than bands of the fewest rows fit into the picture. */
	if (count > H264ENC_BANDS_MAX)
		count = H264ENC_BANDS_MAX;
	most = enc->mb_h / H264ENC_BAND_ROWS_MIN;
	if (most == 0U)
		most = 1U;
	if (count > most)
		count = most;

	/* Succeeded: the number of bands. */
	return count;
}

/* Allocates a band's RBSP and NAL unit buffers, by the number of its macroblocks. */
static int
band_alloc(
	const struct h264sw_enc *enc,
	struct h264enc_band *band)
{
	/* The room of both. */
	band->room = (size_t)band->rows * enc->mb_w * H264ENC_BAND_MB_BYTES + H264ENC_BAND_SPARE_BYTES;

	/* The slice's RBSP. */
	band->rbsp = (uint8_t *)malloc(band->room);
	if (band->rbsp == NULL)
		return ENOMEM;

	/* Its NAL unit. */
	band->nal = (uint8_t *)malloc(band->room);
	if (band->nal == NULL)
		return ENOMEM;

	/* Succeeded: the band can be coded. */
	return 0;
}

/*
 * Codes one band of a picture as one I slice (is_idr) or P slice, into the
 * band's NAL unit, and leaves in band->error whether it fitted.
 */
static void
band_encode(
	struct h264sw_enc *enc,
	struct h264enc_band *band,
	const struct media_encoder_picture *picture,
	int is_idr)
{
	struct h264enc_mb mb;
	size_t first;
	size_t macroblocks;
	uint32_t mbx;
	uint32_t mby;
	uint32_t skip_run;
	uint8_t nal_header;
	int changed;
	int skipped;

	/* The slice header; a key picture starts with no coded values. */
	h264enc_bits_init(&band->bits, band->rbsp, band->room);
	band_write_header(enc, band, is_idr);
	if (is_idr != 0) {
		first = (size_t)band->first_row * enc->mb_w;
		macroblocks = (size_t)band->rows * enc->mb_w;
		memset(enc->nz_y + first * 16U, 0, macroblocks * 16U);
		memset(enc->nz_u + first * 4U, 0, macroblocks * 4U);
		memset(enc->nz_v + first * 4U, 0, macroblocks * 4U);
	}

	/* Each macroblock of the band in raster order: skipped, or predicted, written and reconstructed. */
	skip_run = 0U;
	for (mby = band->first_row; mby < band->first_row + band->rows; mby++) {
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

	/* A slice that did not fit its RBSP fails the picture. */
	band->nal_size = 0U;
	band->error = ENOBUFS;
	if (band->bits.overflow != 0)
		return;

	/* The slice as a NAL unit: an IDR picture's, or one of a P picture. */
	nal_header = 0x41U;
	if (is_idr != 0)
		nal_header = 0x65U;
	band->nal_size = h264enc_nal(band->rbsp, band->bits.size, nal_header, band->nal, band->room);
	if (band->nal_size == 0U)
		return;

	/* Succeeded: the band's NAL unit is in band->nal. */
	band->error = 0;
}

/* Writes the slice header (7.3.3) of the slice that holds a band. */
static void
band_write_header(
	const struct h264sw_enc *enc,
	struct h264enc_band *band,
	int is_idr)
{
	struct h264enc_bits *bits;

	/* first_mb_in_slice, slice_type (7: all I, 5: all P), pic_parameter_set_id and frame_num. */
	bits = &band->bits;
	h264enc_bits_ue(bits, band->first_row * enc->mb_w);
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
