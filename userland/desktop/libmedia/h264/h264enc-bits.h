/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The bit writer of the software H.264 encoder: the RBSP of the syntax of
 * ITU-T H.264 (08/2021) 7.2 and 9.1 (the Exp-Golomb codes ue(v) and se(v)),
 * and the NAL unit of Annex B, with its start code and the
 * emulation_prevention_three_byte of 7.4.1.
 */

#ifndef LIBMEDIA_H264ENC_BITS_H
#define LIBMEDIA_H264ENC_BITS_H

#include <stddef.h>
#include <stdint.h>

/*
 * Builds an RBSP: the bytes written so far, and up to seven bits that wait
 * for the rest of their byte.  overflow is 1 once a byte did not fit;
 * nothing is written from then on.
 */
struct h264enc_bits {
	uint8_t *data;
	size_t room;
	size_t size;
	uint32_t held;
	unsigned held_bits;
	int overflow;
};

/* Starts an empty RBSP in data, which holds room bytes. */
void h264enc_bits_init(struct h264enc_bits *bits, uint8_t *data, size_t room);

/*
 * Writes the low count bits of value (count 0 to 32), the highest of them
 * first.  value has no bit above count.
 */
void h264enc_bits_put(struct h264enc_bits *bits, uint32_t value, unsigned count);

/* Writes value as an unsigned Exp-Golomb code, ue(v). */
void h264enc_bits_ue(struct h264enc_bits *bits, uint32_t value);

/* Writes value as a signed Exp-Golomb code, se(v). */
void h264enc_bits_se(struct h264enc_bits *bits, int32_t value);

/*
 * Ends the RBSP with rbsp_trailing_bits: a one, then zeros to the end of its
 * byte.
 */
void h264enc_bits_end(struct h264enc_bits *bits);

/*
 * Writes a NAL unit of Annex B to output: the four-byte start code, the
 * header byte and the RBSP's bytes, escaped.  Returns its length, or 0 when
 * it does not fit in room bytes.
 */
size_t h264enc_nal(const uint8_t *rbsp, size_t size, uint8_t header, uint8_t *output, size_t room);

#endif
