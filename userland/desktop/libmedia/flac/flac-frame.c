/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * FLAC's subframes, predictors, residual coding and channel coding, decoded
 * as RFC 9639 section 9 gives them.  Every value is computed in 64 bits (a
 * side channel of 32-bit sound takes 33), and one outside its sample size
 * makes the frame damaged.
 */

#include "flac-frame.h"
#include "userland/desktop/portable.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The kinds of subframe (RFC 9639 9.2.1). */
#define FLAC_SUBFRAME_CONSTANT	0U
#define FLAC_SUBFRAME_VERBATIM	1U
#define FLAC_SUBFRAME_FIXED	8U
#define FLAC_SUBFRAME_FIXED_END	12U
#define FLAC_SUBFRAME_LPC	32U

/* The highest order of linear prediction (RFC 9639 9.2.6). */
#define FLAC_ORDER_MAX		32U

/* The channel codes that code a side channel (RFC 9639 9.1.3). */
#define FLAC_LEFT_SIDE		8U
#define FLAC_SIDE_RIGHT		9U
#define FLAC_MID_SIDE		10U

/*
 * The bits of a frame not yet read: the next ones at the top of cache.  A
 * read past the end gives zeros and sets over.
 */
struct flac_reader {
	const unsigned char *data;
	size_t length;
	size_t at;
	uint64_t cache;
	unsigned count;
	int over;
};

static int flac_subframe(struct flac_reader *reader, unsigned depth, unsigned samples, int64_t *out);
static int flac_warmup(struct flac_reader *reader, unsigned depth, unsigned order, unsigned samples, int64_t *out);
static int flac_fixed(struct flac_reader *reader, unsigned depth, unsigned order, unsigned samples, int64_t *out);
static int flac_lpc(struct flac_reader *reader, unsigned depth, unsigned order, unsigned samples, int64_t *out);
static int flac_residual(struct flac_reader *reader, unsigned order, unsigned samples, int64_t *out);
static int flac_fits(int64_t value, unsigned depth);
static void flac_refill(struct flac_reader *reader);
static uint64_t flac_bits(struct flac_reader *reader, unsigned count);
static int64_t flac_signed(struct flac_reader *reader, unsigned count);
static uint64_t flac_unary(struct flac_reader *reader);

/*
 * Decodes the frame of size bytes at data: its header, a subframe for each
 * channel and the CRC-16 that ends it.
 */
int
flac_frame_decode(
	const struct flac_stream *stream,
	const unsigned char *data,
	size_t size,
	struct flac_header *header,
	int32_t *samples)
{
	struct flac_reader reader;
	int64_t *scratch;
	int64_t *first;
	int64_t *second;
	int64_t *values;
	int32_t *out;
	int64_t side;
	int64_t mid;
	int64_t left;
	int64_t right;
	unsigned channel;
	unsigned depth;
	unsigned count;
	unsigned index;
	unsigned stored;
	uint16_t crc;
	int stereo;
	int fits;
	int error;

	/* The header, then the CRC-16 over all before the footer. */
	error = flac_header_read(data, size, stream, header);
	if (error != 0)
		return error;

	/* The footer's two bytes follow the header. */
	if (size < header->size + 2U)
		return EBADMSG;

	/* The CRC-16 the footer holds must match. */
	crc = flac_crc16(0U, data, size - 2U);
	stored = ((unsigned)data[size - 2U] << 8) | data[size - 1U];
	if (crc != stored)
		return EBADMSG;

	/* Room for two channels' values in 64 bits. */
	count = header->samples;
	scratch = malloc((size_t)count * 2U * sizeof(*scratch));
	if (scratch == NULL)
		return ENOMEM;

	/* The first channel, then the second. */
	first = scratch;
	second = scratch + count;

	/* The bits of the subframes, after the header. */
	memset(&reader, 0, sizeof(reader));
	reader.data = data + header->size;
	reader.length = size - 2U - header->size;

	/* Each channel's subframe, a side channel one bit wider. */
	stereo = 0;
	if (header->assignment >= FLAC_LEFT_SIDE)
		stereo = 1;

	/* Each subframe is checked as it is read. */
	error = 0;
	for (channel = 0U; channel < header->channels; channel++) {
		depth = header->bits;
		if ((header->assignment == FLAC_LEFT_SIDE && channel == 1U) ||
		    (header->assignment == FLAC_SIDE_RIGHT && channel == 0U) ||
		    (header->assignment == FLAC_MID_SIDE && channel == 1U))
			depth++;

		/* A coded pair keeps its second channel apart from the first. */
		values = first;
		if (stereo && channel == 1U)
			values = second;

		/* The channel's subframe. */
		error = flac_subframe(&reader, depth, count, values);
		if (error != 0)
			break;

		/* An independent channel is done. */
		if (!stereo) {
			out = samples + (size_t)channel * count;
			for (index = 0U; index < count; index++)
				out[index] = (int32_t)first[index];
		}
	}

	/* The footer follows the last subframe's byte: nothing is left over. */
	if (error == 0) {
		flac_bits(&reader, reader.count % 8U);
		if (reader.over || reader.at - reader.count / 8U != reader.length)
			error = EBADMSG;
	}

	/* The two sides from the coded pair. */
	if (error == 0 && stereo) {
		for (index = 0U; index < count; index++) {
			if (header->assignment == FLAC_LEFT_SIDE) {
				left = first[index];
				right = first[index] - second[index];
			} else if (header->assignment == FLAC_SIDE_RIGHT) {
				left = first[index] + second[index];
				right = second[index];
			} else {
				side = second[index];
				mid = first[index] * 2 + (side & 1);
				left = (mid + side) >> 1;
				right = (mid - side) >> 1;
			}

			/* Both sides must fit the sample size. */
			fits = flac_fits(left, header->bits);
			if (fits)
				fits = flac_fits(right, header->bits);

			/* A damaged pair gives no frame. */
			if (!fits) {
				error = EBADMSG;
				break;
			}

			/* The two sides of the frame. */
			samples[index] = (int32_t)left;
			samples[count + index] = (int32_t)right;
		}
	}

	/* Done with the room. */
	free(scratch);

	/* A damaged frame. */
	if (error != 0)
		return error;

	/* Succeeded: the frame's samples are made. */
	return 0;
}

/* Decodes one channel's subframe of the depth into out. */
static int
flac_subframe(
	struct flac_reader *reader,
	unsigned depth,
	unsigned samples,
	int64_t *out)
{
	uint64_t zero;
	uint64_t type;
	uint64_t flag;
	uint64_t wasted;
	int64_t value;
	unsigned index;
	int error;

	/* The header: a zero bit, the kind and whether low bits are left out. */
	zero = flac_bits(reader, 1U);
	type = flac_bits(reader, 6U);
	flag = flac_bits(reader, 1U);
	if (zero != 0U)
		return EBADMSG;

	/* The low bits left out, coded as a count of zeros and a one, one more than the zeros. */
	wasted = 0U;
	if (flag != 0U) {
		wasted = flac_unary(reader) + 1U;
		if (wasted >= depth)
			return EBADMSG;

		/* The samples are coded in the bits left. */
		depth -= (unsigned)wasted;
	}

	/* The samples by the kind. */
	error = 0;
	if (type == FLAC_SUBFRAME_CONSTANT) {
		value = flac_signed(reader, depth);
		for (index = 0U; index < samples; index++)
			out[index] = value;
	} else if (type == FLAC_SUBFRAME_VERBATIM) {
		for (index = 0U; index < samples && !reader->over; index++)
			out[index] = flac_signed(reader, depth);
	} else if (type >= FLAC_SUBFRAME_FIXED && type <= FLAC_SUBFRAME_FIXED_END) {
		error = flac_fixed(reader, depth, (unsigned)type - FLAC_SUBFRAME_FIXED, samples, out);
	} else if (type >= FLAC_SUBFRAME_LPC) {
		error = flac_lpc(reader, depth, (unsigned)type - FLAC_SUBFRAME_LPC + 1U, samples, out);
	} else {
		return EBADMSG;
	}

	/* A damaged subframe. */
	if (error != 0)
		return error;

	/* The frame ran out of bits. */
	if (reader->over)
		return EBADMSG;

	/* The left-out bits back; a sample that fitted the depth without them fits it with them. */
	if (wasted != 0U) {
		for (index = 0U; index < samples; index++)
			out[index] *= (int64_t)1 << wasted;
	}

	/* Succeeded: the channel's samples. */
	return 0;
}

/* Reads the first samples of a predicted subframe as they are. */
static int
flac_warmup(
	struct flac_reader *reader,
	unsigned depth,
	unsigned order,
	unsigned samples,
	int64_t *out)
{
	unsigned index;

	/* A predictor longer than the block predicts nothing. */
	if (order > samples)
		return EBADMSG;

	/* The first samples are coded as they are. */
	for (index = 0U; index < order; index++)
		out[index] = flac_signed(reader, depth);

	/* Succeeded: the samples the prediction starts from. */
	return 0;
}

/* Decodes a subframe of one of the five fixed polynomial predictors (RFC 9639 9.2.5). */
static int
flac_fixed(
	struct flac_reader *reader,
	unsigned depth,
	unsigned order,
	unsigned samples,
	int64_t *out)
{
	int64_t predicted;
	unsigned index;
	int fits;
	int error;

	/* The first samples, then the residual of the rest into place. */
	error = flac_warmup(reader, depth, order, samples, out);
	if (error != 0)
		return error;

	/* The residuals are read into their places. */
	error = flac_residual(reader, order, samples, out);
	if (error != 0)
		return error;

	/* Each sample from the ones before it; a value out of range stops at once, so the history stays small. */
	for (index = order; index < samples; index++) {
		predicted = 0;
		if (order == 1U)
			predicted = out[index - 1U];
		else if (order == 2U)
			predicted = 2 * out[index - 1U] - out[index - 2U];
		else if (order == 3U)
			predicted = 3 * out[index - 1U] - 3 * out[index - 2U] + out[index - 3U];
		else if (order == 4U)
			predicted = 4 * out[index - 1U] - 6 * out[index - 2U] + 4 * out[index - 3U] - out[index - 4U];

		/* The prediction added to the residual. */
		out[index] += predicted;
		fits = flac_fits(out[index], depth);
		if (!fits)
			return EBADMSG;
	}

	/* Succeeded: the subframe. */
	return 0;
}

/* Decodes a subframe of linear prediction (RFC 9639 9.2.6). */
static int
flac_lpc(
	struct flac_reader *reader,
	unsigned depth,
	unsigned order,
	unsigned samples,
	int64_t *out)
{
	int64_t coefficients[FLAC_ORDER_MAX];
	int64_t sum;
	int64_t shift;
	uint64_t precision;
	unsigned index;
	unsigned step;
	int fits;
	int error;

	/* The first samples, then the coefficients' precision and shift and the coefficients. */
	error = flac_warmup(reader, depth, order, samples, out);
	if (error != 0)
		return error;

	/* The precision is one more than its four bits; 16 is reserved. */
	precision = flac_bits(reader, 4U) + 1U;
	if (precision == 16U)
		return EBADMSG;

	/* A negative shift is not allowed. */
	shift = flac_signed(reader, 5U);
	if (shift < 0)
		return EBADMSG;

	/* The predictor's coefficients. */
	for (index = 0U; index < order; index++)
		coefficients[index] = flac_signed(reader, (unsigned)precision);

	/* The residual of the rest into place. */
	error = flac_residual(reader, order, samples, out);
	if (error != 0)
		return error;

	/* Each sample from the ones before it; 32 terms of 15 by 33 bits fit in 64. */
	for (index = order; index < samples; index++) {
		sum = 0;
		for (step = 0U; step < order; step++)
			sum += coefficients[step] * out[index - 1U - step];

		/* The prediction added to the residual. */
		out[index] += sum >> shift;
		fits = flac_fits(out[index], depth);
		if (!fits)
			return EBADMSG;
	}

	/* Succeeded: the subframe. */
	return 0;
}

/* Reads the residual, in Rice-coded partitions, into out from the predictor's order on (RFC 9639 9.2.7). */
static int
flac_residual(
	struct flac_reader *reader,
	unsigned order,
	unsigned samples,
	int64_t *out)
{
	uint64_t method;
	uint64_t partitions;
	uint64_t parameter;
	uint64_t quotient;
	uint64_t value;
	unsigned parameter_bits;
	unsigned escape;
	unsigned raw;
	unsigned each;
	unsigned count;
	unsigned part;
	unsigned index;
	unsigned at;

	/* The coding method: 4-bit or 5-bit parameters. */
	method = flac_bits(reader, 2U);
	if (method > 1U)
		return EBADMSG;

	/* The parameter's width, and the value that escapes. */
	parameter_bits = 4U + (unsigned)method;
	escape = (1U << parameter_bits) - 1U;

	/* The partitions, each of the same number of samples; the first holds the warm-up too. */
	partitions = flac_bits(reader, 4U);
	if (samples % (1U << partitions) != 0U)
		return EBADMSG;

	/* The samples of one partition, which must cover the warm-up. */
	each = samples >> partitions;
	if (each < order)
		return EBADMSG;

	/* Each partition: its parameter, then its values. */
	at = order;
	for (part = 0U; part < (1U << partitions); part++) {
		count = each;
		if (part == 0U)
			count -= order;

		/* The partition's parameter. */
		parameter = flac_bits(reader, parameter_bits);
		if (parameter == escape) {
			raw = (unsigned)flac_bits(reader, 5U);
			for (index = 0U; index < count; index++)
				out[at++] = flac_signed(reader, raw);
		} else {
			for (index = 0U; index < count; index++) {
				quotient = flac_unary(reader);
				if (quotient >= (1ULL << (32U - (unsigned)parameter)))
					return EBADMSG;

				/* The quotient and the remainder make the folded value. */
				value = (quotient << parameter) | flac_bits(reader, (unsigned)parameter);
				out[at++] = (int64_t)(value >> 1) ^ -(int64_t)(value & 1U);
			}
		}

		/* The frame ran out of bits. */
		if (reader->over)
			return EBADMSG;
	}

	/* Succeeded: the residual. */
	return 0;
}

/* Tells whether a value fits a sample of depth bits (depth from 1 to 33). */
static int
flac_fits(
	int64_t value,
	unsigned depth)
{
	int64_t limit;

	/* From minus half the range to half of it less one. */
	limit = (int64_t)1 << (depth - 1U);
	if (value < -limit || value >= limit)
		return 0;

	/* It fits. */
	return 1;
}

/* Takes whole bytes into the cache while there is room for them. */
static void
flac_refill(
	struct flac_reader *reader)
{
	/* Below the bits already there. */
	while (reader->count <= 56U && reader->at < reader->length) {
		reader->cache |= (uint64_t)reader->data[reader->at] << (56U - reader->count);
		reader->at++;
		reader->count += 8U;
	}
}

/* Reads count bits (up to 33), the first highest. */
static uint64_t
flac_bits(
	struct flac_reader *reader,
	unsigned count)
{
	uint64_t high;
	uint64_t value;

	/* No bits. */
	if (count == 0U)
		return 0U;

	/* More than the cache is sure to hold at once: in two parts. */
	if (count > 32U) {
		high = flac_bits(reader, count - 32U);
		value = flac_bits(reader, 32U);
		return (high << 32) | value;
	}

	/* The top of the cache; past the end, zeros. */
	if (reader->count < count)
		flac_refill(reader);

	/* A read past the end gives zeros from here on. */
	if (reader->count < count) {
		reader->over = 1;
		reader->cache = 0U;
		reader->count = 0U;
		return 0U;
	}

	/* Takes the bits from the top of the cache. */
	value = reader->cache >> (64U - count);
	reader->cache <<= count;
	reader->count -= count;

	/* The bits. */
	return value;
}

/* Reads count bits as a two's complement number (0 bits give 0). */
static int64_t
flac_signed(
	struct flac_reader *reader,
	unsigned count)
{
	uint64_t value;
	uint64_t sign;

	/* No bits. */
	if (count == 0U)
		return 0;

	/* The top bit is the sign. */
	value = flac_bits(reader, count);
	sign = (uint64_t)1 << (count - 1U);

	/* Sign-extends the value from its top bit. */
	return (int64_t)(value ^ sign) - (int64_t)sign;
}

/* Reads the zeros before the next one, and the one, giving the count of zeros. */
static uint64_t
flac_unary(
	struct flac_reader *reader)
{
	uint64_t zeros;
	unsigned leading;

	/* A cache of zeros is counted whole; else its leading zeros. */
	zeros = 0U;
	for (;;) {
		if (reader->count == 0U)
			flac_refill(reader);

		/* An empty cache is refilled. */
		if (reader->count == 0U) {
			reader->over = 1;
			return zeros;
		}

		/* A cache of zeros is counted and emptied. */
		if (reader->cache == 0U) {
			zeros += reader->count;
			reader->count = 0U;
			continue;
		}

		/* Counts the zeros left and takes them and the one. */
		leading = (unsigned)PORTABLE_CLZLL(reader->cache);
		zeros += leading;
		reader->cache = (reader->cache << leading) << 1;
		reader->count -= leading + 1U;
		return zeros;
	}
}
