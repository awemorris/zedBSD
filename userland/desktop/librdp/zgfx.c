/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * RDP 8.0 bulk decompressor (ZGFX) for RDP_SEGMENTED_DATA messages.
 *
 * Maintains a 2,500,000-byte circular history across calls for the lifetime
 * of one graphics channel and expands single or multipart segments into an
 * internal buffer that grows on demand up to 64 MiB.
 */

#include "zgfx.h"
#include "rdp.h"

#include <stdlib.h>
#include <string.h>

/* Descriptor bytes of an RDP_SEGMENTED_DATA envelope. */
#define ZGFX_DESC_SINGLE		0xE0U
#define ZGFX_DESC_MULTIPART		0xE1U

/* Segment header masks and flags from RDP8_BULK_ENCODED_DATA. */
#define ZGFX_TYPE_MASK			0x0FU
#define ZGFX_TYPE_RDP8			0x04U
#define ZGFX_FLAG_COMPRESSED		0x20U

/* Protocol limits for history, per-segment output, and per-message output. */
#define ZGFX_HISTORY_SIZE		2500000U
#define ZGFX_MAX_SEGMENT_OUT		65535U
#define ZGFX_MAX_EXPANDED		(64U * 1024U * 1024U)
#define ZGFX_MAX_LENGTH_ONES		14U

/*
 * Bit cursor over the payload bytes of one compressed ZGFX segment.
 *
 * Bits are consumed from the most-significant bit of each byte toward the
 * least-significant bit, stopping strictly at total_bits.
 */
struct zgfx_bits {
	const uint8_t *data;
	size_t total_bits;
	size_t pos;
};

/*
 * Persistent ZGFX decompressor state for a single graphics channel.
 *
 * The history ring retains the most recent 2,500,000 decompressed bytes
 * across messages, while out holds the expanded bytes of the latest message.
 */
struct rdp_zgfx {
	uint8_t *history;
	size_t history_cursor;
	size_t history_filled;
	uint8_t *out;
	size_t out_len;
	size_t out_cap;
	uint8_t empty_sentinel;
};

static uint16_t read_u16_le(const uint8_t *p);
static uint32_t read_u32_le(const uint8_t *p);
static int bits_read(struct zgfx_bits *bits, unsigned int count, uint32_t *out_value);
static int ensure_output_space(struct rdp_zgfx *zgfx, size_t extra);
static void push_history_bytes(struct rdp_zgfx *zgfx, const uint8_t *src, size_t len);
static int emit_literal(struct rdp_zgfx *zgfx, uint8_t value, size_t *seg_out);
static int decode_short_literal(struct zgfx_bits *bits, uint8_t *out_value);
static int decode_match_distance(struct zgfx_bits *bits, uint32_t *out_distance);
static int decode_match_length(struct zgfx_bits *bits, uint32_t *out_length);
static int emit_unencoded_run(struct rdp_zgfx *zgfx, struct zgfx_bits *bits, size_t *seg_out);
static int emit_history_match(struct rdp_zgfx *zgfx, uint32_t distance, uint32_t match_len, size_t *seg_out);
static int decode_compressed_segment(struct rdp_zgfx *zgfx, const uint8_t *payload, size_t payload_len);
static int decode_segment(struct rdp_zgfx *zgfx, const uint8_t *seg, size_t seg_len);
static int decode_multipart(struct rdp_zgfx *zgfx, const uint8_t *message, size_t len);

/*
 * Allocates a ZGFX decompressor with an empty history ring buffer.
 *
 * Returns NULL when memory cannot be allocated.
 */
struct rdp_zgfx *
rdp_zgfx_new(void)
{
	struct rdp_zgfx *zgfx;

	/* Allocates the decompressor state structure. */
	zgfx = (struct rdp_zgfx *)calloc(1U, sizeof(*zgfx));
	if (zgfx == NULL)
		return NULL;

	/* Allocates the 2,500,000-byte sliding history ring. */
	zgfx->history = (uint8_t *)malloc(ZGFX_HISTORY_SIZE);
	if (zgfx->history == NULL) {
		free(zgfx);
		return NULL;
	}

	/* Succeeded: decompressor is ready for the first message. */
	return zgfx;
}

/*
 * Releases a ZGFX decompressor and all buffers it owns.
 */
void
rdp_zgfx_free(
	struct rdp_zgfx *zgfx)
{
	/* Ignores a NULL handle so callers can tear down unconditionally. */
	if (zgfx == NULL)
		return;

	/* Releases the history ring, output buffer, and state object. */
	free(zgfx->history);
	free(zgfx->out);
	free(zgfx);
}

/*
 * Expands one RDP_SEGMENTED_DATA message into the decompressor's output buffer.
 *
 * On success, *data points into internal storage that remains valid until the
 * next rdp_zgfx_expand() or rdp_zgfx_free() call.
 */
int
rdp_zgfx_expand(
	struct rdp_zgfx *zgfx,
	const uint8_t *message,
	size_t len,
	const uint8_t **data,
	size_t *data_len)
{
	uint8_t descriptor;
	int error;

	/* Rejects missing required caller pointers. */
	if (zgfx == NULL || data == NULL || data_len == NULL)
		return RDP_ERR_INVAL;

	/* Rejects a NULL input buffer when a nonzero length is claimed. */
	if (message == NULL && len > 0U)
		return RDP_ERR_INVAL;

	/* Clears output pointers and resets the current message length. */
	*data = NULL;
	*data_len = 0U;
	zgfx->out_len = 0U;

	/* Requires at least the 1-byte RDP_SEGMENTED_DATA descriptor. */
	if (len < 1U)
		return RDP_ERR_PROTO;

	/* Dispatches single-segment or multipart envelopes. */
	descriptor = message[0];
	if (descriptor == ZGFX_DESC_SINGLE) {
		/* Expands the remainder of the message as one segment. */
		error = decode_segment(zgfx, message + 1U, len - 1U);
		if (error != RDP_OK)
			return error;
	} else if (descriptor == ZGFX_DESC_MULTIPART) {
		/* Expands every length-prefixed segment in the multipart envelope. */
		error = decode_multipart(zgfx, message, len);
		if (error != RDP_OK)
			return error;
	} else {
		/* Rejects unrecognized envelope descriptors. */
		return RDP_ERR_PROTO;
	}

	/* Publishes the expanded slice, using a valid pointer even when empty. */
	if (zgfx->out != NULL) {
		*data = zgfx->out;
	} else {
		*data = &zgfx->empty_sentinel;
	}

	/* Records the expanded byte length for the caller. */
	*data_len = zgfx->out_len;

	/* Succeeded: message expanded into zgfx->out. */
	return RDP_OK;
}

/* Reads a 16-bit little-endian unsigned integer from two bytes. */
static uint16_t
read_u16_le(
	const uint8_t *p)
{
	uint16_t value;

	/* Combines the low and high bytes in little-endian order. */
	value = (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));

	/* Succeeded: returns the decoded 16-bit integer. */
	return value;
}

/* Reads a 32-bit little-endian unsigned integer from four bytes. */
static uint32_t
read_u32_le(
	const uint8_t *p)
{
	uint32_t value;

	/* Combines four bytes in little-endian order. */
	value = (uint32_t)p[0] |
		((uint32_t)p[1] << 8) |
		((uint32_t)p[2] << 16) |
		((uint32_t)p[3] << 24);

	/* Succeeded: returns the decoded 32-bit integer. */
	return value;
}

/* Reads count bits (1..24) MSB-first without passing total_bits. */
static int
bits_read(
	struct zgfx_bits *bits,
	unsigned int count,
	uint32_t *out_value)
{
	uint32_t acc;
	unsigned int remaining;
	size_t byte_index;
	unsigned int bit_offset;
	unsigned int avail;
	unsigned int take;
	uint8_t chunk;

	/* Refuses reads that cross into the trailer's unused bits. */
	if ((size_t)count > bits->total_bits - bits->pos)
		return RDP_ERR_PROTO;

	/* Extracts bits chunk by chunk across byte boundaries, MSB-first. */
	acc = 0U;
	remaining = count;
	while (remaining > 0U) {
		byte_index = bits->pos >> 3;
		bit_offset = (unsigned int)(bits->pos & 7U);
		avail = 8U - bit_offset;
		take = remaining < avail ? remaining : avail;
		chunk = (uint8_t)((bits->data[byte_index] >> (avail - take)) &
				  ((1U << take) - 1U));
		acc = (acc << take) | (uint32_t)chunk;
		bits->pos += (size_t)take;
		remaining -= take;
	}

	/* Stores the assembled unsigned bit field. */
	*out_value = acc;

	/* Succeeded: requested bits extracted. */
	return RDP_OK;
}

/* Grows zgfx->out on demand so at least extra more bytes fit within 64 MiB. */
static int
ensure_output_space(
	struct rdp_zgfx *zgfx,
	size_t extra)
{
	size_t needed;
	size_t new_cap;
	uint8_t *new_buf;

	/* Enforces the 64 MiB maximum expanded message size. */
	if (extra > ZGFX_MAX_EXPANDED - zgfx->out_len)
		return RDP_ERR_PROTO;

	/* Returns immediately when current capacity is already sufficient. */
	needed = zgfx->out_len + extra;
	if (needed <= zgfx->out_cap)
		return RDP_OK;

	/* Doubles capacity from 4 KiB without overshooting ZGFX_MAX_EXPANDED. */
	new_cap = zgfx->out_cap == 0U ? 4096U : zgfx->out_cap;
	while (new_cap < needed) {
		if (new_cap > ZGFX_MAX_EXPANDED / 2U) {
			new_cap = ZGFX_MAX_EXPANDED;
			break;
		}

		/* Doubles the target allocation size for amortized linear growth. */
		new_cap *= 2U;
	}

	/* Reallocates the output buffer to the grown capacity. */
	new_buf = (uint8_t *)realloc(zgfx->out, new_cap);
	if (new_buf == NULL)
		return RDP_ERR_NOMEM;

	/* Installs the grown output buffer. */
	zgfx->out = new_buf;
	zgfx->out_cap = new_cap;

	/* Succeeded: output buffer can hold the upcoming bytes. */
	return RDP_OK;
}

/* Appends len bytes into the 2,500,000-byte circular history buffer. */
static void
push_history_bytes(
	struct rdp_zgfx *zgfx,
	const uint8_t *src,
	size_t len)
{
	size_t first;
	size_t second;
	size_t tail;

	/* Ignores empty appends. */
	if (len == 0U)
		return;

	/* Discards bytes that would be overwritten before this block finishes. */
	if (len >= ZGFX_HISTORY_SIZE) {
		src += len - ZGFX_HISTORY_SIZE;
		memcpy(zgfx->history, src, ZGFX_HISTORY_SIZE);
		zgfx->history_cursor = 0U;
		zgfx->history_filled = ZGFX_HISTORY_SIZE;
		return;
	}

	/* Splits the copy around the end of the circular buffer when needed. */
	tail = ZGFX_HISTORY_SIZE - zgfx->history_cursor;
	first = len < tail ? len : tail;
	second = len - first;
	memcpy(zgfx->history + zgfx->history_cursor, src, first);

	/* Advances the ring cursor, wrapping to the start when crossing the end. */
	if (second > 0U) {
		memcpy(zgfx->history, src + first, second);
		zgfx->history_cursor = second;
	} else {
		zgfx->history_cursor += first;
		if (zgfx->history_cursor == ZGFX_HISTORY_SIZE)
			zgfx->history_cursor = 0U;
	}

	/* Advances the count of valid history bytes up to the ring capacity. */
	if (zgfx->history_filled < ZGFX_HISTORY_SIZE) {
		if (len > ZGFX_HISTORY_SIZE - zgfx->history_filled) {
			zgfx->history_filled = ZGFX_HISTORY_SIZE;
		} else {
			zgfx->history_filled += len;
		}
	}
}

/* Appends one literal byte to the output buffer and history ring. */
static int
emit_literal(
	struct rdp_zgfx *zgfx,
	uint8_t value,
	size_t *seg_out)
{
	int error;

	/* Enforces the 65,535-byte output limit for a single segment. */
	if (*seg_out >= ZGFX_MAX_SEGMENT_OUT)
		return RDP_ERR_PROTO;

	/* Ensures space for one more byte in the message output buffer. */
	error = ensure_output_space(zgfx, 1U);
	if (error != RDP_OK)
		return error;

	/* Appends the byte to the output buffer and records it in the history ring. */
	zgfx->out[zgfx->out_len] = value;
	zgfx->out_len++;
	*seg_out += 1U;
	zgfx->history[zgfx->history_cursor] = value;
	zgfx->history_cursor++;

	/* Wraps the ring cursor back to zero at the end of the history buffer. */
	if (zgfx->history_cursor == ZGFX_HISTORY_SIZE)
		zgfx->history_cursor = 0U;

	/* Tracks how many history bytes exist so future match distances stay bounded. */
	if (zgfx->history_filled < ZGFX_HISTORY_SIZE)
		zgfx->history_filled++;

	/* Succeeded: literal byte appended. */
	return RDP_OK;
}

/* Decodes a short literal token after its leading "11" bits were read. */
static int
decode_short_literal(
	struct zgfx_bits *bits,
	uint8_t *out_value)
{
	static const uint8_t group4[4] = { 0x06U, 0x07U, 0x08U, 0x09U };
	static const uint8_t group5[4] = { 0x0AU, 0x0BU, 0x3AU, 0x3BU };
	static const uint8_t group6[4] = { 0x3CU, 0x3DU, 0x3EU, 0x3FU };
	uint32_t sub;
	uint32_t ext;
	int error;

	/* Reads the next three bits to classify the short literal prefix. */
	error = bits_read(bits, 3U, &sub);
	if (error != RDP_OK)
		return error;

	/* Maps each static Huffman prefix to its literal byte value. */
	switch (sub) {
	case 0U:
		*out_value = 0x00U;
		break;
	case 1U:
		*out_value = 0x01U;
		break;
	case 2U:
		/* Distinguishes 110100 (0x02) from 110101 (0x03). */
		error = bits_read(bits, 1U, &ext);
		if (error != RDP_OK)
			return error;

		/* Selects 0x02 or 0x03 from the trailing prefix bit. */
		*out_value = ext == 0U ? 0x02U : 0x03U;
		break;
	case 3U:
		/* Distinguishes 110110 (0xFF) from 1101110 (0x04) and 1101111 (0x05). */
		error = bits_read(bits, 1U, &ext);
		if (error != RDP_OK)
			return error;

		/* Resolves 0xFF directly or reads one more bit for 0x04 and 0x05. */
		if (ext == 0U) {
			*out_value = 0xFFU;
		} else {
			error = bits_read(bits, 1U, &ext);
			if (error != RDP_OK)
				return error;

			/* Selects 0x04 or 0x05 from the seventh prefix bit. */
			*out_value = ext == 0U ? 0x04U : 0x05U;
		}

		break;
	case 4U:
		/* Decodes the 7-bit prefixes 1110000..1110011. */
		error = bits_read(bits, 2U, &ext);
		if (error != RDP_OK)
			return error;

		/* Looks up the literal byte in the 0x06..0x09 group. */
		*out_value = group4[ext];
		break;
	case 5U:
		/* Decodes the 7-bit prefixes 1110100..1110111. */
		error = bits_read(bits, 2U, &ext);
		if (error != RDP_OK)
			return error;

		/* Looks up the literal byte in the 0x0A, 0x0B, 0x3A, 0x3B group. */
		*out_value = group5[ext];
		break;
	case 6U:
		/* Decodes the 7-bit prefixes 1111000..1111011. */
		error = bits_read(bits, 2U, &ext);
		if (error != RDP_OK)
			return error;

		/* Looks up the literal byte in the 0x3C..0x3F group. */
		*out_value = group6[ext];
		break;
	default:
		/* Decodes 1111100 (0x40), 1111101 (0x80), and the four 8-bit literals. */
		error = bits_read(bits, 2U, &ext);
		if (error != RDP_OK)
			return error;

		/* Dispatches the final four branches of the 11111xx subtree. */
		if (ext == 0U) {
			*out_value = 0x40U;
		} else if (ext == 1U) {
			*out_value = 0x80U;
		} else if (ext == 2U) {
			error = bits_read(bits, 1U, &ext);
			if (error != RDP_OK)
				return error;

			/* Selects 0x0C (11111100) or 0x38 (11111101). */
			*out_value = ext == 0U ? 0x0CU : 0x38U;
		} else {
			error = bits_read(bits, 1U, &ext);
			if (error != RDP_OK)
				return error;

			/* Selects 0x39 (11111110) or 0x66 (11111111). */
			*out_value = ext == 0U ? 0x39U : 0x66U;
		}

		break;
	}

	/* Succeeded: short literal decoded. */
	return RDP_OK;
}

/* Decodes a match distance (or 0 for an unencoded run) after leading "10". */
static int
decode_match_distance(
	struct zgfx_bits *bits,
	uint32_t *out_distance)
{
	uint32_t sub;
	uint32_t ext;
	uint32_t base;
	unsigned int value_bits;
	uint32_t offset;
	int error;

	/* Reads the next three bits to identify the match distance bucket. */
	error = bits_read(bits, 3U, &sub);
	if (error != RDP_OK)
		return error;

	/* Selects the base distance and number of extra value bits. */
	switch (sub) {
	case 0U:
		/* Prefix 10000 is undefined in the token table. */
		return RDP_ERR_PROTO;
	case 1U:
		base = 0U;
		value_bits = 5U;
		break;
	case 2U:
		base = 32U;
		value_bits = 7U;
		break;
	case 3U:
		base = 160U;
		value_bits = 9U;
		break;
	case 4U:
		base = 672U;
		value_bits = 10U;
		break;
	case 5U:
		base = 1696U;
		value_bits = 12U;
		break;
	case 6U:
		/* Distinguishes 101100 (5792..22175) from 101101 (22176..54943). */
		error = bits_read(bits, 1U, &ext);
		if (error != RDP_OK)
			return error;

		/* Assigns the base and value-bit width for the 6-bit match bucket. */
		if (ext == 0U) {
			base = 5792U;
			value_bits = 14U;
		} else {
			base = 22176U;
			value_bits = 15U;
		}

		break;
	default:
		/* Classifies 10111xx match distance prefixes and rejects 1011111. */
		error = bits_read(bits, 2U, &ext);
		if (error != RDP_OK)
			return error;

		/* Assigns the base and value-bit width for the deepest match buckets. */
		if (ext == 0U) {
			base = 54944U;
			value_bits = 18U;
		} else if (ext == 1U) {
			base = 317088U;
			value_bits = 20U;
		} else if (ext == 2U) {
			error = bits_read(bits, 1U, &ext);
			if (error != RDP_OK)
				return error;

			/* Distinguishes 10111100 from 10111101. */
			if (ext == 0U) {
				base = 1365664U;
				value_bits = 20U;
			} else {
				base = 2414240U;
				value_bits = 21U;
			}
		} else {
			/* Prefix 1011111 is undefined in the token table. */
			return RDP_ERR_PROTO;
		}

		break;
	}

	/* Reads the extra offset bits and adds them to the bucket base. */
	error = bits_read(bits, value_bits, &offset);
	if (error != RDP_OK)
		return error;

	/* Stores the full match distance for the caller. */
	*out_distance = base + offset;

	/* Succeeded: match distance decoded. */
	return RDP_OK;
}

/* Decodes the variable-length match copy count following a nonzero distance. */
static int
decode_match_length(
	struct zgfx_bits *bits,
	uint32_t *out_length)
{
	uint32_t bit;
	unsigned int ones;
	uint32_t extra;
	int error;

	/* Reads the first length bit; 0 encodes the minimum match length 3. */
	error = bits_read(bits, 1U, &bit);
	if (error != RDP_OK)
		return error;

	/* Returns length 3 directly when the single-bit prefix 0 is seen. */
	if (bit == 0U) {
		*out_length = 3U;
		return RDP_OK;
	}

	/* Counts leading 1 bits up to the terminating 0 bit (max 14 ones). */
	ones = 1U;
	while (1) {
		error = bits_read(bits, 1U, &bit);
		if (error != RDP_OK)
			return error;

		/* Stops counting when the terminating 0 bit is reached. */
		if (bit == 0U)
			break;

		/* Rejects unary prefixes longer than the 65,535-byte table entry. */
		ones++;
		if (ones > ZGFX_MAX_LENGTH_ONES)
			return RDP_ERR_PROTO;
	}

	/* Reads ones + 1 value bits and adds them to base 2^(ones + 1). */
	error = bits_read(bits, ones + 1U, &extra);
	if (error != RDP_OK)
		return error;

	/* Combines the power-of-two base with the extra length bits. */
	*out_length = ((uint32_t)1U << (ones + 1U)) + extra;

	/* Succeeded: match length decoded. */
	return RDP_OK;
}

/* Decodes a distance-0 unencoded byte run after aligning to a byte boundary. */
static int
emit_unencoded_run(
	struct rdp_zgfx *zgfx,
	struct zgfx_bits *bits,
	size_t *seg_out)
{
	uint32_t run_len;
	unsigned int rem_bits;
	size_t pad_bits;
	size_t byte_pos;
	const uint8_t *raw;
	int error;

	/* Reads the 15-bit count of raw bytes that follow alignment. */
	error = bits_read(bits, 15U, &run_len);
	if (error != RDP_OK)
		return error;

	/* Rounds the bit cursor up to the next whole-byte boundary. */
	rem_bits = (unsigned int)(bits->pos & 7U);
	if (rem_bits != 0U) {
		pad_bits = (size_t)(8U - rem_bits);
		if (pad_bits > bits->total_bits - bits->pos)
			return RDP_ERR_PROTO;

		/* Skips the alignment padding bits within the current byte. */
		bits->pos += pad_bits;
	}

	/* Verifies that all raw bytes fit before the trailer's unused bits. */
	if ((size_t)run_len * 8U > bits->total_bits - bits->pos)
		return RDP_ERR_PROTO;

	/* Enforces the 65,535-byte output limit for a single segment. */
	if ((size_t)run_len > ZGFX_MAX_SEGMENT_OUT - *seg_out)
		return RDP_ERR_PROTO;

	/* Reserves output space for the entire unencoded run at once. */
	error = ensure_output_space(zgfx, (size_t)run_len);
	if (error != RDP_OK)
		return error;

	/* Copies the unencoded bytes to the output buffer and history ring. */
	byte_pos = bits->pos >> 3;
	raw = bits->data + byte_pos;
	if (run_len > 0U) {
		memcpy(zgfx->out + zgfx->out_len, raw, (size_t)run_len);
		zgfx->out_len += (size_t)run_len;
		*seg_out += (size_t)run_len;
		push_history_bytes(zgfx, raw, (size_t)run_len);
		bits->pos += (size_t)run_len * 8U;
	}

	/* Succeeded: unencoded run copied. */
	return RDP_OK;
}

/* Copies match_len bytes from distance bytes back in the history ring. */
static int
emit_history_match(
	struct rdp_zgfx *zgfx,
	uint32_t distance,
	uint32_t match_len,
	size_t *seg_out)
{
	size_t src_index;
	uint32_t i;
	uint8_t byte_value;
	int error;

	/* Rejects distances past the 2,500,000-byte history ring capacity. */
	if (distance > ZGFX_HISTORY_SIZE)
		return RDP_ERR_PROTO;

	/* Rejects distances referencing bytes before the start of the stream. */
	if ((size_t)distance > zgfx->history_filled)
		return RDP_ERR_PROTO;

	/* Enforces the 65,535-byte output limit for a single segment. */
	if ((size_t)match_len > ZGFX_MAX_SEGMENT_OUT - *seg_out)
		return RDP_ERR_PROTO;

	/* Reserves output space for the entire match before copying. */
	error = ensure_output_space(zgfx, (size_t)match_len);
	if (error != RDP_OK)
		return error;

	/* Computes the starting index in the circular history buffer. */
	src_index = zgfx->history_cursor + (ZGFX_HISTORY_SIZE - (size_t)distance);
	if (src_index >= ZGFX_HISTORY_SIZE)
		src_index -= ZGFX_HISTORY_SIZE;

	/* Copies byte-by-byte so overlapping matches replicate properly. */
	for (i = 0U; i < match_len; i++) {
		byte_value = zgfx->history[src_index];
		src_index++;

		/* Wraps the source index at the end of the history ring. */
		if (src_index == ZGFX_HISTORY_SIZE)
			src_index = 0U;

		/* Writes the matched byte to output and advances the history ring. */
		zgfx->out[zgfx->out_len] = byte_value;
		zgfx->out_len++;
		zgfx->history[zgfx->history_cursor] = byte_value;
		zgfx->history_cursor++;

		/* Wraps the write cursor at the end of the history ring. */
		if (zgfx->history_cursor == ZGFX_HISTORY_SIZE)
			zgfx->history_cursor = 0U;

		/* Tracks total bytes pushed into history up to the ring capacity. */
		if (zgfx->history_filled < ZGFX_HISTORY_SIZE)
			zgfx->history_filled++;
	}

	/* Accounts for all copied match bytes in the current segment output count. */
	*seg_out += (size_t)match_len;

	/* Succeeded: match bytes emitted into output and history. */
	return RDP_OK;
}

/* Decodes the Huffman-and-LZ77 bit stream of one compressed segment. */
static int
decode_compressed_segment(
	struct rdp_zgfx *zgfx,
	const uint8_t *payload,
	size_t payload_len)
{
	uint8_t unused_bits;
	size_t data_bytes;
	struct zgfx_bits bits;
	size_t seg_out;
	uint32_t first_bit;
	uint32_t second_bit;
	uint32_t lit_bits;
	uint8_t literal;
	uint32_t distance;
	uint32_t match_len;
	int error;

	/* Requires at least the 1-byte unused-bit trailer. */
	if (payload_len < 1U)
		return RDP_ERR_PROTO;

	/* Validates the trailing unused-bit count (0..7). */
	unused_bits = payload[payload_len - 1U];
	if (unused_bits > 7U)
		return RDP_ERR_PROTO;

	/* Prevents overflow when converting payload bytes to a bit count. */
	data_bytes = payload_len - 1U;
	if (data_bytes > SIZE_MAX / 8U)
		return RDP_ERR_PROTO;

	/* Rejects a nonzero unused-bit count when no payload byte precedes it. */
	if ((size_t)unused_bits > data_bytes * 8U)
		return RDP_ERR_PROTO;

	/* Initializes the bit cursor over the compressed payload bytes. */
	bits.data = payload;
	bits.total_bits = data_bytes * 8U - (size_t)unused_bits;
	bits.pos = 0U;
	seg_out = 0U;

	/* Decodes tokens until every significant bit in the segment is consumed. */
	while (bits.pos < bits.total_bits) {
		error = bits_read(&bits, 1U, &first_bit);
		if (error != RDP_OK)
			return error;

		/* Dispatches 9-bit literals (0...), short literals (11...), and matches (10...). */
		if (first_bit == 0U) {
			/* Reads an 8-bit literal value after the leading 0 bit. */
			error = bits_read(&bits, 8U, &lit_bits);
			if (error != RDP_OK)
				return error;

			/* Emits the literal byte to output and history. */
			error = emit_literal(zgfx, (uint8_t)lit_bits, &seg_out);
			if (error != RDP_OK)
				return error;
		} else {
			/* Reads the second bit to separate short literals from matches. */
			error = bits_read(&bits, 1U, &second_bit);
			if (error != RDP_OK)
				return error;

			/* Handles short literal tokens (11...) or match tokens (10...). */
			if (second_bit == 1U) {
				/* Decodes a short literal from the static Huffman table. */
				error = decode_short_literal(&bits, &literal);
				if (error != RDP_OK)
					return error;

				/* Emits the decoded short literal byte. */
				error = emit_literal(zgfx, literal, &seg_out);
				if (error != RDP_OK)
					return error;
			} else {
				/* Decodes the match distance (0 selects an unencoded run). */
				error = decode_match_distance(&bits, &distance);
				if (error != RDP_OK)
					return error;

				/* Copies an unencoded byte run or a history back-reference. */
				if (distance == 0U) {
					error = emit_unencoded_run(zgfx, &bits, &seg_out);
					if (error != RDP_OK)
						return error;
				} else {
					/* Decodes the match copy length after the distance. */
					error = decode_match_length(&bits, &match_len);
					if (error != RDP_OK)
						return error;

					/* Copies the matched bytes from the history ring. */
					error = emit_history_match(zgfx, distance,
								   match_len, &seg_out);
					if (error != RDP_OK)
						return error;
				}
			}
		}
	}

	/* Succeeded: compressed segment expanded cleanly. */
	return RDP_OK;
}

/* Decodes one RDP8_BULK_ENCODED_DATA segment (raw or compressed). */
static int
decode_segment(
	struct rdp_zgfx *zgfx,
	const uint8_t *seg,
	size_t seg_len)
{
	uint8_t header;
	const uint8_t *payload;
	size_t payload_len;
	int error;

	/* Requires the 1-byte compression header. */
	if (seg_len < 1U)
		return RDP_ERR_PROTO;

	/* Verifies that the low 4 bits identify RDP 8.0 compression (type 4). */
	header = seg[0];
	if ((header & ZGFX_TYPE_MASK) != ZGFX_TYPE_RDP8)
		return RDP_ERR_PROTO;

	/* Isolates the payload following the 1-byte segment header. */
	payload = seg + 1U;
	payload_len = seg_len - 1U;

	/* Expands compressed segments or copies raw segments into output and history. */
	if ((header & ZGFX_FLAG_COMPRESSED) != 0U) {
		error = decode_compressed_segment(zgfx, payload, payload_len);
		if (error != RDP_OK)
			return error;
	} else {
		/* Enforces the 65,535-byte single-segment cap on raw segments too. */
		if (payload_len > ZGFX_MAX_SEGMENT_OUT)
			return RDP_ERR_PROTO;

		/* Reserves space for the raw payload in the growing output buffer. */
		error = ensure_output_space(zgfx, payload_len);
		if (error != RDP_OK)
			return error;

		/* Copies non-empty raw payloads into both output and history. */
		if (payload_len > 0U) {
			memcpy(zgfx->out + zgfx->out_len, payload, payload_len);
			zgfx->out_len += payload_len;
			push_history_bytes(zgfx, payload, payload_len);
		}
	}

	/* Succeeded: segment expanded. */
	return RDP_OK;
}

/* Decodes a MULTIPART (0xE1) envelope containing one or more segments. */
static int
decode_multipart(
	struct rdp_zgfx *zgfx,
	const uint8_t *message,
	size_t len)
{
	uint16_t segment_count;
	uint32_t uncompressed_size;
	uint32_t segment_size;
	uint16_t index;
	size_t pos;
	size_t rem;
	int error;

	/* Reads the 6-byte multipart header after the 0xE1 descriptor. */
	if (len < 7U)
		return RDP_ERR_PROTO;

	/* Parses segmentCount and uncompressedSize in little-endian order. */
	segment_count = read_u16_le(message + 1U);
	uncompressed_size = read_u32_le(message + 3U);

	/* Rejects a declared size beyond the 64 MiB expansion cap. */
	if ((size_t)uncompressed_size > ZGFX_MAX_EXPANDED)
		return RDP_ERR_PROTO;

	/* Rejects zero segments or a segment count exceeding remaining bytes / 5. */
	rem = len - 7U;
	if (segment_count == 0U)
		return RDP_ERR_PROTO;

	/* Ensures each declared segment can have at least 4 length bytes and 1 header byte. */
	if ((size_t)segment_count > rem / 5U)
		return RDP_ERR_PROTO;

	/* Decodes each length-prefixed segment in order. */
	pos = 7U;
	for (index = 0U; index < segment_count; index++) {
		/* Requires the 4-byte segment size prefix. */
		if (len - pos < 4U)
			return RDP_ERR_PROTO;

		/* Reads the segment byte length and advances past it. */
		segment_size = read_u32_le(message + pos);
		pos += 4U;

		/* Requires each segment to contain at least its header byte. */
		if (segment_size < 1U || (size_t)segment_size > len - pos)
			return RDP_ERR_PROTO;

		/* Expands this segment into the growing output buffer. */
		error = decode_segment(zgfx, message + pos, (size_t)segment_size);
		if (error != RDP_OK)
			return error;

		/* Advances past the consumed segment payload. */
		pos += (size_t)segment_size;

		/* Stops early if accumulated output exceeds the declared total. */
		if (zgfx->out_len > (size_t)uncompressed_size)
			return RDP_ERR_PROTO;
	}

	/* Rejects trailing bytes after the declared segment array. */
	if (pos != len)
		return RDP_ERR_PROTO;

	/* Requires the total expanded byte count to match uncompressedSize. */
	if (zgfx->out_len != (size_t)uncompressed_size)
		return RDP_ERR_PROTO;

	/* Succeeded: all multipart segments expanded and verified. */
	return RDP_OK;
}
