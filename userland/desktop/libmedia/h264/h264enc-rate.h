/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The bit rate control of the software H.264 encoder, for CBR and VBR: each
 * picture's quantizer from what the pictures before it took.
 *
 * The bits are accounted by the pictures' times, not by their number: every
 * picture gives back what bitrate allows since the picture before it, and
 * takes what it was coded in.  A picture's budget is a tenth of a second of
 * bitrate less the debt, so a picture that follows a quiet time may be larger
 * and the average holds over some pictures.  The quantizer is the finest at
 * which the macroblocks that changed are expected to fit the budget, from a
 * running guess of what a macroblock takes.
 *
 * A picture that does not fit the rate even at the coarsest quantizer is coded
 * all the same: for a recording to a file a passing overrun is better than a
 * dropped picture.  What such pictures owe is kept only up to one second of
 * bitrate and the rest is forgotten, so the quality comes back soon after them.
 * A key picture soon after such pictures has little budget and is coded coarse,
 * so a stream that repeats its key pictures goes coarse there for up to about a
 * second before it comes back.
 *
 * Nothing here reads a clock or calls the math library: the same pictures at
 * the same times give the same quantizers.
 */

#ifndef LIBMEDIA_H264ENC_RATE_H
#define LIBMEDIA_H264ENC_RATE_H

#include <stdint.h>

/* The finest and the coarsest quantizer the control chooses. */
#define H264ENC_RATE_QP_MIN		20U
#define H264ENC_RATE_QP_MAX		51U

/*
 * The quantizer a macroblock is brought to once it stops changing: one written
 * at a coarser one is written again when there are bits to spare, and finer
 * than this only in a picture that writes all of them.
 */
#define H264ENC_RATE_QP_STILL		26U

/*
 * The state of one stream's control.  bitrate is the average asked for and
 * max_bitrate the highest rate (CBR: the same), in bits a second.  debt is how
 * many bits the stream is over what bitrate allowed up to the last picture
 * (negative: under), bound at each picture by what a quiet time may save and by
 * one second of bitrate, and last_us that picture's time.  scale is the running
 * guess of a changed macroblock's bits at quantizer 26.  qp is the last
 * picture's quantizer, 0 before the first.
 */
struct h264enc_rate {
	uint32_t bitrate;
	uint32_t max_bitrate;
	int64_t last_us;
	int64_t debt;
	double scale;
	uint32_t qp;
};

/*
 * Starts the control of a stream of bitrate bits a second on average and
 * max_bitrate at most (a max_bitrate below bitrate is taken as bitrate).
 */
void h264enc_rate_init(struct h264enc_rate *rate, uint32_t bitrate, uint32_t max_bitrate);

/*
 * Changes the rates of a stream from its next picture on; what was accounted
 * stays.
 */
void h264enc_rate_set(struct h264enc_rate *rate, uint32_t bitrate, uint32_t max_bitrate);

/*
 * Starts the picture of time_us: gives back what bitrate allows since the last
 * picture, and returns its quantizer and in *budget the bits it may take.
 * changed is the number of its macroblocks that are to be coded, macroblocks
 * the number of all, key whether it is a key picture, all of whose
 * macroblocks are coded.
 */
uint32_t h264enc_rate_picture(struct h264enc_rate *rate, int64_t time_us, uint32_t changed, uint32_t macroblocks, int key, uint64_t *budget);

/*
 * Returns how many macroblocks that did not change the picture can also write
 * with what budget leaves after the changed ones, at the quantizer
 * h264enc_rate_picture answered.
 */
uint64_t h264enc_rate_spare(const struct h264enc_rate *rate, uint32_t changed, uint64_t budget);

/*
 * Accounts the picture as it was coded: bits is its access unit's size,
 * written the number of macroblocks that were not skipped and qp_sum the sum
 * of their quantizers.
 */
void h264enc_rate_done(struct h264enc_rate *rate, uint64_t bits, uint32_t written, uint64_t qp_sum);

#endif
