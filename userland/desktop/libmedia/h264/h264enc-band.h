/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The bands of the software H.264 encoder: a picture cut into rows of
 * macroblocks, each band coded as one slice of the picture (ITU-T H.264
 * (08/2021) 7.4.3) from its own rows alone, so that the bands can be coded at
 * the same time.  The bytes of a picture depend on the number of its bands,
 * not on which thread codes which band or when.
 *
 * The bands are coded by the caller's thread and, when there are more bands
 * than one, by threads made at the open that live until the close, at most one
 * fewer than the bands.  A picture expected to leave the threads little to take
 * from the caller (by what the picture before wrote in each band) is coded by
 * the caller alone, one band after the other, as waking them would cost more
 * than they save; its bytes are the same.
 *
 * A picture may first be loaded (h264enc_bands_load), which tells how much of
 * it changed before anything of it is coded, and then coded
 * (h264enc_bands_encode, loaded).  Or it is coded at once, each macroblock
 * loaded as it is coded.
 */

#ifndef LIBMEDIA_H264ENC_BAND_H
#define LIBMEDIA_H264ENC_BAND_H

#include "h264enc-mb.h"
#include "userland/desktop/libmedia/media-encoder.h"

/*
 * Divides the encoder's picture into bands as config asks (thread_count, and
 * for 0 its purpose), allocates the bands' buffers and the access unit's, and
 * starts the threads, with config->threads when given.  enc's size in
 * macroblocks is set.  A thread that cannot start leaves its bands to the
 * others and to the caller, so it does not fail the open.  Returns 0 or
 * ENOMEM; what a failed open left is freed by h264enc_bands_close.
 */
int h264enc_bands_open(struct h264sw_enc *enc, const struct media_encoder_config *config);

/*
 * Takes picture into the planes kept of it and sets each macroblock's
 * enc->mb_state and each band's count of those that changed.  picture is only
 * read, and not after the return.
 */
void h264enc_bands_load(struct h264sw_enc *enc, const struct media_encoder_picture *picture);

/*
 * Codes picture into enc->au_buf and au_len: the slices of the bands in
 * order, of an IDR picture when is_idr, with the quantizer and the numbers in
 * enc.  loaded says h264enc_bands_load took the picture already, and then
 * picture is not read.  Each band counts the macroblocks it wrote.  picture is
 * only read, and not after the return.  Returns 0, or ENOBUFS when the slice of
 * a band does not fit its buffers.
 */
int h264enc_bands_encode(struct h264sw_enc *enc, const struct media_encoder_picture *picture, int is_idr, int loaded);

/* Ends the threads, and frees the buffers of the bands and of the access unit. */
void h264enc_bands_close(struct h264sw_enc *enc);

#endif
