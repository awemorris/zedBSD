/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One macroblock of the software H.264 encoder: its prediction and levels,
 * their syntax (ITU-T H.264 (08/2021) 7.3.5) and the reconstruction a decoder
 * makes of them.  A key picture's macroblocks are Intra 16x16 with DC
 * prediction, a P picture's are P_L0_16x16 with a motion vector of zero.
 *
 * A band's macroblocks are taken in raster order.  Each is first taken from
 * the picture by h264enc_mb_load.  For each one that is written,
 * h264enc_mb_transform, h264enc_mb_write and h264enc_mb_rebuild are then
 * called in turn; for each one that a P picture skips, h264enc_mb_skip.  A P
 * picture also skips one whose transform leaves nothing (a coded_block_pattern
 * of 0): a skipped macroblock is the reference at the same place.
 *
 * A picture is divided into bands of macroblock rows, each coded as a slice of
 * its own.  A macroblock of another slice is not there for the prediction or
 * for the nC of the blocks (6.4.9 to 6.4.11), so the row above is used only
 * below a band's first row, and a band reads and writes its own rows alone.
 */

#ifndef LIBMEDIA_H264ENC_MB_H
#define LIBMEDIA_H264ENC_MB_H

#include "h264enc-bits.h"
#include "h264enc-rate.h"
#include "userland/desktop/libmedia/media-private.h"

#include <stddef.h>
#include <stdint.h>

/* The most bands a picture is divided into. */
#define H264ENC_BANDS_MAX	8U

/*
 * What the load of a picture found of a macroblock: its source as the picture
 * before's, or changed.  An unchanged one the picture writes again at a finer
 * quantizer, with bits the rate control has to spare, is AGAIN.
 */
#define H264ENC_MB_SAME		0U
#define H264ENC_MB_CHANGED	1U
#define H264ENC_MB_AGAIN	2U

/* The threads that code an encoder's bands (h264enc-band.c). */
struct h264enc_pool;

/*
 * One band of macroblock rows, coded as one slice by one thread at a time.
 * first_row and rows never change after the open; rbsp and nal are the band's
 * own buffers, of room bytes each.  bits writes the slice into rbsp, nal_size
 * is the length of the slice's NAL unit in nal and error why it could not be
 * made, both of the last picture.  written counts the macroblocks of the last
 * picture that were not skipped, qp_sum the sum of their quantizers, and
 * changed, after a load, those whose source changed and coarse those that did
 * not but were last written coarser than the rate control keeps them; quota is
 * how many of the latter this picture writes again, taken in turn from again,
 * the band's place where the last picture stopped.  last_qp is the
 * quantizer of the slice's last written macroblock (mb_qp_delta counts from
 * it) and share, under a rate control, the bits the band's changed macroblocks
 * may take before their quantizer is raised.
 */
struct h264enc_band {
	uint32_t first_row;
	uint32_t rows;
	struct h264enc_bits bits;
	uint8_t *rbsp;
	uint8_t *nal;
	size_t nal_size;
	size_t room;
	int error;
	uint32_t changed;
	uint32_t coarse;
	uint32_t quota;
	uint32_t again;
	uint32_t written;
	uint64_t qp_sum;
	uint32_t last_qp;
	uint64_t share;
};

/*
 * One open encoder, from open to close: the configuration it was made with,
 * the access unit that waits to be received, the picture last sent (cur_*,
 * and for NV12 input its chroma as it came, interleaved, in cur_uv, whose rows
 * are stride_y long), which the next one is compared with, the decoder's picture as it stands (ref_*, rewritten in place, as
 * no motion vector is other than zero) and the counts of the coded values of
 * every 4x4 block, which choose the codes of the blocks after them (9.2.1).
 * The planes are of whole macroblocks.  The bands (h264enc-band.h) share the
 * planes and the counts, each its own rows of them.  qp is the picture's
 * quantizer, its slices': the configured one, or under CBR or VBR (rate_on)
 * the one rate chooses for each picture.  again_qp is the quantizer of the
 * unchanged macroblocks a picture writes again.
 */
struct h264sw_enc {
	uint32_t width;
	uint32_t height;
	uint32_t mb_w;
	uint32_t mb_h;
	uint32_t stride_y;
	uint32_t stride_c;
	unsigned input;		/* the MEDIA_ENCODER_INPUT_* of the pictures */
	uint32_t qp;
	uint32_t again_qp;
	int rate_on;		/* 1 for CBR and VBR */
	struct h264enc_rate rate;
	uint32_t key_interval;
	uint32_t frame_num;
	uint32_t idr_id;
	uint32_t frames_since_idr;
	int force_idr;
	uint8_t *ps_buf;
	size_t ps_len;
	uint8_t *au_buf;
	size_t au_len;
	int has_packet;
	int64_t pkt_time;
	int pkt_key;
	int draining;
	uint8_t *cur_y;
	uint8_t *cur_u;
	uint8_t *cur_v;
	uint8_t *cur_uv;
	uint8_t *ref_y;
	uint8_t *ref_u;
	uint8_t *ref_v;
	uint8_t *nz_y;
	uint8_t *nz_u;
	uint8_t *nz_v;
	uint8_t *coded_qp;	/* each macroblock's quantizer when it was last written (not skipped); 255 before that */
	uint8_t *mb_state;	/* each macroblock's H264ENC_MB_* after a load */
	uint8_t code_of_cbp[2][48];	/* the codeNum of each coded_block_pattern, intra and inter, made at the open */
	struct h264enc_band bands[H264ENC_BANDS_MAX];	/* the first band_count of them */
	uint32_t band_count;
	struct h264enc_pool *pool;	/* NULL: the caller codes every band itself */
	struct media_encoder_stats stats;
};

/*
 * What one macroblock comes to before it is written: its levels in coding
 * order, and which parts have one that is not 0.  cbp is the
 * coded_block_pattern: in bits 0 to 3 the luma's 8x8 quarters, in bits 4 and
 * 5 the chroma's 0 (nothing), 1 (the DC values alone) or 2 (the AC values
 * too).  An intra macroblock also keeps the values its DC prediction gave.  qp
 * is the quantizer the macroblock is quantized, written and reconstructed at,
 * set before h264enc_mb_transform.
 */
struct h264enc_mb {
	uint32_t qp;
	int16_t luma[16][16];
	int16_t luma_dc[16];
	int16_t chroma[2][4][16];
	int16_t chroma_dc[2][4];
	unsigned cbp;
	uint8_t pred_luma;
	uint8_t pred_chroma[2][4];
};

/* Makes the codeNum tables of the coded_block_pattern, at the open. */
void h264enc_mb_tables(struct h264sw_enc *enc);

/*
 * Takes the macroblock at mbx, mby of the picture into cur_*, the last column
 * and row of the picture repeated past its edge.  Returns 1 when it differs
 * from what was there (the macroblock of the picture before), else 0.
 */
int h264enc_mb_load(struct h264sw_enc *enc, const struct media_encoder_picture *picture, uint32_t mbx, uint32_t mby);

/*
 * Tells whether a P picture can skip the macroblock at mbx, mby: 1 when the
 * picture did not change there (changed, h264enc_mb_load's answer) since it
 * was written at this quantizer or a finer one, or differs so little from the
 * reconstruction that nothing is to be written, else 0.
 */
int h264enc_mb_can_skip(const struct h264sw_enc *enc, uint32_t mbx, uint32_t mby, int changed);

/* Skips the macroblock at mbx, mby: it has no coded values. */
void h264enc_mb_skip(struct h264sw_enc *enc, uint32_t mbx, uint32_t mby);

/* Predicts, transforms and quantizes the macroblock at mbx, mby of the band into mb, as intra (is_idr) or inter. */
void h264enc_mb_transform(const struct h264sw_enc *enc, const struct h264enc_band *band, uint32_t mbx, uint32_t mby, int is_idr, struct h264enc_mb *mb);

/*
 * Writes the macroblock's syntax into the band's slice, after the run of
 * skipped macroblocks before it (which a P picture alone has), and keeps the
 * counts of its blocks.
 */
void h264enc_mb_write(struct h264sw_enc *enc, struct h264enc_band *band, uint32_t mbx, uint32_t mby, int is_idr, const struct h264enc_mb *mb, uint32_t skip_run);

/* Makes the reconstruction of a written macroblock, from the counts h264enc_mb_write kept; the levels of mb are scaled in place. */
void h264enc_mb_rebuild(struct h264sw_enc *enc, uint32_t mbx, uint32_t mby, int is_idr, struct h264enc_mb *mb);

#endif
