/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The bit writer of the software H.264 encoder (h264enc-bits.h).  The bits of
 * one put go after the up to seven held ones in a 64-bit number, whose whole
 * bytes are then written out; the rest is held for the next put.
 */

#include "h264enc-bits.h"

/* The bytes of a NAL unit before its RBSP: the start code and the header. */
#define H264ENC_NAL_PREFIX	5U

/*
 * Starts an empty RBSP in the caller's buffer.
 */
void
h264enc_bits_init(
	struct h264enc_bits *bits,
	uint8_t *data,
	size_t room)
{
	/* No byte and no bit yet. */
	bits->data = data;
	bits->room = room;
	bits->size = 0U;
	bits->held = 0U;
	bits->held_bits = 0U;
	bits->overflow = 0;
}

/*
 * Writes the low count bits of a value, the highest of them first, the whole
 * bytes going out at once.
 */
void
h264enc_bits_put(
	struct h264enc_bits *bits,
	uint32_t value,
	unsigned count)
{
	uint64_t pending;
	unsigned waiting;

	/* Nothing is written after a byte did not fit. */
	if (bits->overflow)
		return;

	/* The held bits, then the new ones (at most 39 in all). */
	pending = ((uint64_t)bits->held << count) | value;
	waiting = bits->held_bits + count;

	/* Each whole byte, from the first. */
	while (waiting >= 8U) {
		if (bits->size >= bits->room) {
			bits->overflow = 1;
			return;
		}

		/* A whole byte goes out. */
		waiting -= 8U;
		bits->data[bits->size] = (uint8_t)(pending >> waiting);
		bits->size++;
	}

	/* The bits left wait for the rest of their byte. */
	bits->held = (uint32_t)(pending & ((1U << waiting) - 1U));
	bits->held_bits = waiting;
}

/*
 * Writes an unsigned Exp-Golomb code: the value plus one, after as many zeros
 * as it has bits less one.
 */
void
h264enc_bits_ue(
	struct h264enc_bits *bits,
	uint32_t value)
{
	uint32_t code;
	uint32_t rest;
	unsigned length;

	/* The bits of the value plus one. */
	code = value + 1U;
	length = 0U;
	for (rest = code; rest != 0U; rest >>= 1)
		length++;

	/* A zero code takes nothing. */
	if (length == 0U)
		return;

	/* One put when the zeros and the code fit in it, else two. */
	if (2U * length - 1U <= 32U) {
		h264enc_bits_put(bits, code, 2U * length - 1U);
		return;
	}

	/* The zeros that say its length, then the code. */
	h264enc_bits_put(bits, 0U, length - 1U);
	h264enc_bits_put(bits, code, length);
}

/*
 * Writes a signed Exp-Golomb code: 0, 1, -1, 2, -2 ... as the unsigned codes
 * 0, 1, 2, 3, 4 ... (9.1.1).
 */
void
h264enc_bits_se(
	struct h264enc_bits *bits,
	int32_t value)
{
	uint32_t mapped;

	/* The unsigned code of the value. */
	if (value <= 0)
		mapped = (uint32_t)(-value) * 2U;
	else
		mapped = (uint32_t)value * 2U - 1U;

	/* Coded as the unsigned code of its place. */
	h264enc_bits_ue(bits, mapped);
}

/*
 * Ends the RBSP with rbsp_trailing_bits: rbsp_stop_one_bit, then
 * rbsp_alignment_zero_bit up to the end of the byte.
 */
void
h264enc_bits_end(
	struct h264enc_bits *bits)
{
	/* The one, then the zeros that fill its byte. */
	h264enc_bits_put(bits, 1U, 1U);
	if (bits->held_bits != 0U)
		h264enc_bits_put(bits, 0U, 8U - bits->held_bits);
}

/*
 * Writes a NAL unit of Annex B: the start code, the header, and the RBSP with
 * an emulation_prevention_three_byte where two zeros are followed by a byte
 * of 3 or less.
 */
size_t
h264enc_nal(
	const uint8_t *rbsp,
	size_t size,
	uint8_t header,
	uint8_t *output,
	size_t room)
{
	size_t length;
	size_t index;
	unsigned zeros;

	/* The start code and the header. */
	if (room < H264ENC_NAL_PREFIX)
		return 0U;

	/* The four bytes of the start code, then the header. */
	output[0] = 0x00U;
	output[1] = 0x00U;
	output[2] = 0x00U;
	output[3] = 0x01U;
	output[4] = header;
	length = H264ENC_NAL_PREFIX;

	/* The RBSP, a three put in wherever two zeros would be read as a start code. */
	zeros = 0U;
	for (index = 0U; index < size; index++) {
		if (zeros == 2U && rbsp[index] <= 0x03U) {
			if (length >= room)
				return 0U;

			/* The emulation prevention byte. */
			output[length] = 0x03U;
			length++;
			zeros = 0U;
		}

		/* No room for the byte. */
		if (length >= room)
			return 0U;

		/* The byte itself. */
		output[length] = rbsp[index];
		length++;
		if (rbsp[index] == 0x00U)
			zeros++;
		else
			zeros = 0U;
	}

	/* Succeeded: the unit's length. */
	return length;
}
