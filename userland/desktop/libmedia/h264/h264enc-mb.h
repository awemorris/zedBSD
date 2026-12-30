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
 * A picture's macroblocks are taken in raster order.  For each one that is
 * written, h264enc_mb_transform, h264enc_mb_write and h264enc_mb_rebuild are
 * called in turn; for each one that a P picture skips, h264enc_mb_skip.
 */

#ifndef LIBMEDIA_H264ENC_MB_H
#define LIBMEDIA_H264ENC_MB_H

#include "h264enc-bits.h"
#include "userland/desktop/libmedia/media-private.h"

#include <stddef.h>
#include <stdint.h>

/*
 * One open encoder, from open to close: the configuration it was made with,
 * the access unit that waits to be received, the picture being encoded
 * (cur_*), the decoder's picture as it stands (ref_*, rewritten in place, as
 * no motion vector is other than zero) and the counts of the coded values of
 * every 4x4 block, which choose the codes of the blocks after them (9.2.1).
 * The planes are of whole macroblocks.
 */
struct h264sw_enc {
	uint32_t width;
	uint32_t height;
	uint32_t mb_w;
	uint32_t mb_h;
	uint32_t stride_y;
	uint32_t stride_c;
	uint32_t qp;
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
	uint8_t *ref_y;
	uint8_t *ref_u;
	uint8_t *ref_v;
	uint8_t *nz_y;
	uint8_t *nz_u;
	uint8_t *nz_v;
	uint8_t code_of_cbp[2][48];	/* the codeNum of each coded_block_pattern, intra and inter, made at the open */
	uint8_t *rbsp;
	struct media_encoder_stats stats;
};

/*
 * What one macroblock comes to before it is written: its levels in coding
 * order, and which parts have one that is not 0.  cbp is the
 * coded_block_pattern: in bits 0 to 3 the luma's 8x8 quarters, in bits 4 and
 * 5 the chroma's 0 (nothing), 1 (the DC values alone) or 2 (the AC values
 * too).  An intra macroblock also keeps the values its DC prediction gave.
 */
struct h264enc_mb {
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
 * Tells whether a P picture can skip the macroblock at mbx, mby: 1 when the
 * picture differs so little from the reconstruction that nothing is to be
 * written, else 0.
 */
int h264enc_mb_can_skip(const struct h264sw_enc *enc, uint32_t mbx, uint32_t mby);

/* Skips the macroblock at mbx, mby: it has no coded values. */
void h264enc_mb_skip(struct h264sw_enc *enc, uint32_t mbx, uint32_t mby);

/* Predicts, transforms and quantizes the macroblock at mbx, mby into mb, as intra (is_idr) or inter. */
void h264enc_mb_transform(const struct h264sw_enc *enc, uint32_t mbx, uint32_t mby, int is_idr, struct h264enc_mb *mb);

/*
 * Writes the macroblock's syntax, after the run of skipped macroblocks before
 * it (which a P picture alone has), and keeps the counts of its blocks.
 */
void h264enc_mb_write(struct h264sw_enc *enc, struct h264enc_bits *bits, uint32_t mbx, uint32_t mby, int is_idr, const struct h264enc_mb *mb, uint32_t skip_run);

/* Makes the reconstruction of a written macroblock; the levels of mb are scaled in place. */
void h264enc_mb_rebuild(struct h264sw_enc *enc, uint32_t mbx, uint32_t mby, int is_idr, struct h264enc_mb *mb);

#endif
