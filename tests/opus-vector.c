/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The vectors' files, the comparison of two decodings and the range encoder
 * of the Opus host tests (tests/opus-vector.h).
 */

#include "opus-vector.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The comparison's window, hop, bins and bands. */
#define QUALITY_WINDOW		480U
#define QUALITY_HOP		120U
#define QUALITY_BINS		200U
#define QUALITY_BANDS		21U

/* The power added to each bin so that silence compares. */
#define QUALITY_FLOOR		100000.0

#define QUALITY_PI		3.14159265358979323846

/* A complex number of the comparison's transform. */
struct quality_complex {
	double real;
	double imaginary;
};

/* The edges of the comparison's bands, in bins. */
static const unsigned quality_edges[QUALITY_BANDS + 1U] = {
	0, 2, 4, 6, 8, 10, 12, 14, 16, 20, 24, 28, 32, 40, 48, 56, 68, 80, 96, 120, 156, 200
};

/* The window and the roots of unity of the transform, filled at the first comparison. */
static double quality_hann[QUALITY_WINDOW];
static struct quality_complex quality_roots[QUALITY_WINDOW];

static unsigned char *vector_file(const char *directory, unsigned number, const char *ending, size_t *size);
static void writer_carry(struct opus_writer *writer, unsigned carried_byte);
static void writer_put(struct opus_writer *writer, unsigned byte);
static void writer_normalize(struct opus_writer *writer);
static int32_t writer_log(uint32_t number);
static void quality_tables(void);
static void quality_transform(const struct quality_complex *input, struct quality_complex *output, unsigned length, unsigned stride);
static void quality_power(const short *samples, size_t start, unsigned channel, double *power);

/*
 * Reads a vector's packets and its reference sound.
 */
int
opus_vector_open(
	struct opus_vector *vector,
	const char *directory,
	unsigned number)
{
	unsigned char *bytes;
	size_t size;
	size_t index;
	unsigned value;
	int number_of_sample;

	/* The packets. */
	memset(vector, 0, sizeof(*vector));
	vector->stream = vector_file(directory, number, "bit", &vector->stream_size);
	if (vector->stream == NULL)
		return -1;

	/* The reference, as bytes. */
	bytes = vector_file(directory, number, "dec", &size);
	if (bytes == NULL) {
		opus_vector_close(vector);
		return -1;
	}

	/* The samples are 16 bits, little endian, left and right by turns. */
	vector->frames = size / 4U;
	vector->reference = malloc(vector->frames * 4U + 1U);
	if (vector->reference == NULL) {
		free(bytes);
		opus_vector_close(vector);
		return -1;
	}

	/* The samples, little-endian. */
	for (index = 0; index < vector->frames * 2U; index++) {
		value = bytes[2U * index] | ((unsigned)bytes[2U * index + 1U] << 8);
		number_of_sample = (int)value;
		if (value >= 0x8000U)
			number_of_sample = (int)value - 0x10000;

		/* Keeps the sample. */
		vector->reference[index] = (short)number_of_sample;
	}

	/* The file's bytes are no longer needed. */
	free(bytes);

	/* Succeeded: the vector is open. */
	return 0;
}

/*
 * Gives the next packet of the .bit file: a big-endian length and final
 * range, then the bytes.
 */
int
opus_vector_next(
	struct opus_vector *vector,
	const unsigned char **data,
	size_t *size,
	uint32_t *range)
{
	const unsigned char *head;
	size_t length;

	/* A record needs its eight bytes of head. */
	if (vector->stream_size - vector->at < 8U)
		return 0;

	/* The record's head: the length, then the range. */
	head = vector->stream + vector->at;
	length = ((size_t)head[0] << 24) | ((size_t)head[1] << 16) | ((size_t)head[2] << 8) | head[3];
	if (length > vector->stream_size - vector->at - 8U)
		return 0;

	/* The packet and what the range must end at. */
	*range = ((uint32_t)head[4] << 24) | ((uint32_t)head[5] << 16) | ((uint32_t)head[6] << 8) | head[7];
	*data = head + 8;
	*size = length;
	vector->at += 8U + length;

	/* Succeeded: one record is read. */
	return 1;
}

/* Gives back the vector's memory. */
void
opus_vector_close(
	struct opus_vector *vector)
{
	free(vector->stream);
	free(vector->reference);
	memset(vector, 0, sizeof(*vector));
}

/*
 * Measures how near two stereo sounds are, as the conformance comparison of
 * RFC 6716 section 6 does: the differences of the power spectra, weighted by
 * what the reference masks.  100 is equal and 0 is the threshold of passing.
 */
double
opus_vector_quality(
	const short *reference,
	const short *mine,
	size_t frames)
{
	static double power_x[2][QUALITY_BINS];
	static double power_y[2][QUALITY_BINS];
	static double last_x[2][QUALITY_BINS];
	static double last_y[2][QUALITY_BINS];
	double mask[2][QUALITY_BANDS];
	double spread[2][QUALITY_BANDS];
	double sum_x;
	double sum_y;
	double x;
	double y;
	double ratio;
	double distance;
	double band_distance;
	double frame_error;
	double total;
	double error;
	double quality;
	size_t windows;
	size_t window;
	unsigned channel;
	unsigned band;
	unsigned bin;

	/* A sound shorter than a window cannot be compared. */
	if (frames < QUALITY_WINDOW)
		return -1000.0;

	/* How many windows fit, a hop apart. */
	windows = (frames - (QUALITY_WINDOW - QUALITY_HOP)) / QUALITY_HOP;

	/* Nothing is masked and nothing was before the first window. */
	quality_tables();
	memset(mask, 0, sizeof(mask));
	total = 0.0;

	/* Each window adds its error. */
	for (window = 0; window < windows; window++) {
		/* The power spectra of both sounds. */
		for (channel = 0; channel < 2U; channel++) {
			quality_power(reference, window * QUALITY_HOP, channel, power_x[channel]);
			quality_power(mine, window * QUALITY_HOP, channel, power_y[channel]);
		}

		/* The mask of each channel, from the reference alone: band means spread up, then down. */
		for (channel = 0; channel < 2U; channel++) {
			for (band = 0; band < QUALITY_BANDS; band++) {
				sum_x = 0.0;
				for (bin = quality_edges[band]; bin < quality_edges[band + 1U]; bin++)
					sum_x += power_x[channel][bin];

				/* The band's mean. */
				spread[channel][band] = sum_x / (quality_edges[band + 1U] - quality_edges[band]);
			}

			/* The masking spreads up the bands. */
			for (band = 1; band < QUALITY_BANDS; band++)
				spread[channel][band] += 0.1 * spread[channel][band - 1U];

			/* Down. */
			for (band = QUALITY_BANDS - 1U; band > 0U; band--)
				spread[channel][band - 1U] += 0.03 * spread[channel][band];

			/* The window before masks half as much (its finished value). */
			if (window > 0U) {
				for (band = 0; band < QUALITY_BANDS; band++)
					spread[channel][band] += 0.5 * mask[channel][band];
			}
		}

		/* Each channel masks a little of the other, both from the values before this step. */
		for (band = 0; band < QUALITY_BANDS; band++) {
			mask[0][band] = spread[0][band] + 0.01 * spread[1][band];
			mask[1][band] = spread[1][band] + 0.01 * spread[0][band];
		}

		/* The masked spectra, summed with the window before, and their distance by band. */
		frame_error = 0.0;
		for (band = 0; band < QUALITY_BANDS; band++) {
			band_distance = 0.0;
			for (channel = 0; channel < 2U; channel++) {
				for (bin = quality_edges[band]; bin < quality_edges[band + 1U]; bin++) {
					x = power_x[channel][bin] + 0.1 * mask[channel][band];
					y = power_y[channel][bin] + 0.1 * mask[channel][band];
					sum_x = x;
					sum_y = y;
					if (window > 0U) {
						sum_x += last_x[channel][bin];
						sum_y += last_y[channel][bin];
					}

					/* This window's spectra are the next one's past. */
					last_x[channel][bin] = x;
					last_y[channel][bin] = y;

					/* The distance of the two spectra at the bin. */
					ratio = sum_y / sum_x;
					distance = ratio - log(ratio) - 1.0;
					if (bin >= 79U && bin <= 81U)
						distance *= 0.1;

					/* Less weight still at the middle bin. */
					if (bin == 80U)
						distance *= 0.1;

					/* Adds the bin's distance. */
					band_distance += distance;
				}
			}

			/* The band's mean. */
			band_distance /= (quality_edges[band + 1U] - quality_edges[band]) * 2U;
			frame_error += band_distance * band_distance;
		}

		/* The window's error to the fourth power. */
		frame_error /= QUALITY_BANDS;
		total += frame_error * frame_error * frame_error * frame_error;
	}

	/* The mean, its sixteenth root, and the scale of the value. */
	error = pow(total / (double)windows, 1.0 / 16.0);

	/* Succeeded: the value, 100 for the same sound. */
	quality = 100.0 * (1.0 - 0.5 * log(1.0 + error) / log(1.13));
	return quality;
}

/*
 * Begins a frame: the whole range is open and nothing is pending.
 */
void
opus_writer_start(
	struct opus_writer *writer)
{
	memset(writer, 0, sizeof(*writer));
	writer->range = 0x80000000U;
	writer->pending = -1;
	writer->bits = 33;
}

/*
 * Encodes a symbol: the first symbol keeps what the division leaves over, as
 * the decoder expects.
 *
 * Procedure referenced: RFC 6716 section 5.1.1
 */
void
opus_writer_encode(
	struct opus_writer *writer,
	uint32_t low,
	uint32_t high,
	uint32_t total)
{
	uint32_t step;

	/* The new interval. */
	step = writer->range / total;
	if (low > 0U) {
		writer->low += writer->range - step * (total - low);
		writer->range = step * (high - low);
	} else {
		writer->range -= step * (total - high);
	}

	/* Keeps the range large enough. */
	writer_normalize(writer);
}

/* Encodes a bit: the 1 has the top 1/2^log2 of the total. */
void
opus_writer_bit(
	struct opus_writer *writer,
	int one,
	unsigned log2)
{
	uint32_t total;

	/* A bit that is 1 once in 1 << log2. */
	total = 1U << log2;
	if (one != 0) {
		opus_writer_encode(writer, total - 1U, total, total);
	} else {
		opus_writer_encode(writer, 0, total - 1U, total);
	}
}

/* Encodes a symbol of a table of the frequencies that follow each symbol. */
void
opus_writer_symbol(
	struct opus_writer *writer,
	const unsigned char *tail,
	unsigned log2,
	unsigned symbol)
{
	uint32_t total;
	uint32_t low;

	/* The symbol's part of the range, from what follows it. */
	total = 1U << log2;
	low = 0;
	if (symbol > 0U)
		low = total - tail[symbol - 1U];

	/* Encodes it. */
	opus_writer_encode(writer, low, total - tail[symbol], total);
}

/*
 * Encodes one of total equally probable values.
 *
 * Procedure referenced: RFC 6716 section 5.1.4
 */
void
opus_writer_uniform(
	struct opus_writer *writer,
	uint32_t number,
	uint32_t total)
{
	uint32_t top;
	int32_t width;
	unsigned shift;

	/* One value takes no bits. */
	if (total <= 1U)
		return;

	/* A small total is one symbol; a large one is eight bits of symbol and raw bits. */
	width = writer_log(total - 1U);
	if (width <= 8) {
		opus_writer_encode(writer, number, number + 1U, total);
		return;
	}

	/* The high eight bits as a symbol, the rest as raw bits. */
	shift = (unsigned)width - 8U;
	top = ((total - 1U) >> shift) + 1U;
	opus_writer_encode(writer, number >> shift, (number >> shift) + 1U, top);
	opus_writer_raw(writer, number & ((1U << shift) - 1U), shift);
}

/* Adds raw bits, the first ones in the low bits of the last byte. */
void
opus_writer_raw(
	struct opus_writer *writer,
	uint32_t number,
	unsigned count)
{
	writer->bits += (int32_t)count;
	writer->window |= number << writer->window_count;
	writer->window_count += count;

	/* Each full byte goes to the back. */
	while (writer->window_count >= 8U) {
		if (writer->back_count >= OPUS_WRITER_BYTES) {
			writer->overflow = 1;
			return;
		}

		/* Takes the low byte of the window. */
		writer->back[writer->back_count++] = (unsigned char)(writer->window & 0xffU);
		writer->window >>= 8;
		writer->window_count -= 8U;
	}
}

/* Gives the whole bits used so far. */
int32_t
opus_writer_tell(
	const struct opus_writer *writer)
{
	int32_t held;

	/* What the range still holds. */
	held = writer_log(writer->range);

	/* Succeeded: the bits put in, less those. */
	return writer->bits - held;
}

/*
 * Gives the bits used so far in eighths.
 *
 * Procedure referenced: RFC 6716 section 4.1.6.2
 */
int32_t
opus_writer_tell8(
	const struct opus_writer *writer)
{
	uint32_t fraction;
	int32_t estimate;
	unsigned step;

	/* The bits of the range, with more of the fraction from each squaring. */
	estimate = writer_log(writer->range);
	fraction = writer->range >> (estimate - 16);
	for (step = 0; step < 3U; step++) {
		fraction = (fraction * fraction) >> 15;
		estimate = 2 * estimate + (int32_t)(fraction >> 16);
		if ((fraction >> 16) != 0U)
			fraction >>= 1;
	}

	/* The bits used. */
	return writer->bits * 8 - estimate;
}

/*
 * Ends the frame: a value in the last interval with as many free low bits as
 * can be, then the raw bits at the end, sharing the last range byte when the
 * raw bits fit in its free bits.
 *
 * Procedure referenced: RFC 6716 section 5.1.5
 */
size_t
opus_writer_finish(
	struct opus_writer *writer,
	unsigned char *out,
	size_t room)
{
	uint64_t top;
	uint64_t mask;
	uint64_t end;
	uint32_t rest;
	unsigned free_bits;
	unsigned used;
	unsigned bytes;
	unsigned index;
	int low_zeros;
	size_t size;
	size_t at;

	/* The value with the most trailing bits that any value may follow. */
	top = (uint64_t)writer->low + writer->range;
	end = writer->low;
	for (low_zeros = 31; low_zeros > 0; low_zeros--) {
		mask = ((uint64_t)1 << low_zeros) - 1U;
		end = ((uint64_t)writer->low + mask) & ~mask;
		if (end + mask < top)
			break;

		/* Otherwise the lowest value itself. */
		end = writer->low;
	}

	/* The bytes that hold its fixed bits; the rest of the last one is free. */
	bytes = (unsigned)(31 - low_zeros + 7) / 8U;
	if (bytes == 0U && end != 0U)
		bytes = 1U;

	/* Writes those bytes out. */
	rest = (uint32_t)end;
	for (index = 0; index < bytes; index++) {
		writer_carry(writer, rest >> 23);
		rest = (rest << 8) & 0x7fffffffU;
	}

	/* The bits of the last byte that are still free. */
	free_bits = 0;
	if (bytes > 0U) {
		free_bits = bytes * 8U - (unsigned)(31 - low_zeros);
		if (free_bits > 8U)
			free_bits = 8U;
	}

	/* What is still pending is written out. */
	if (writer->pending >= 0 || writer->carried > 0U)
		writer_carry(writer, 0);

	/* The last raw bits make a byte of their own. */
	used = 0;
	if (writer->back_count > 0U)
		used = 8U;

	/* The raw bits left over make a last byte at the back. */
	if (writer->window_count > 0U) {
		if (writer->back_count >= OPUS_WRITER_BYTES)
			return 0;

		/* Keeps it. */
		writer->back[writer->back_count++] = (unsigned char)writer->window;
		used = writer->window_count;
	}

	/* The two ends share a byte when the raw bits fit in the free ones. */
	size = writer->front_count + writer->back_count;
	if (writer->back_count > 0U &&
	    writer->front_count > 0U &&
	    used <= free_bits)
		size--;

	/* The frame has to fit, with nothing overflowed. */
	if (writer->overflow != 0 || size > room)
		return 0;

	/* The range bytes from the front, the raw bytes from the back. */
	memset(out, 0, size);
	memcpy(out, writer->front, writer->front_count);
	for (at = 0; at < writer->back_count; at++)
		out[size - 1U - at] |= writer->back[at];

	/* The frame's length. */
	return size;
}

/* Reads a whole file of the vectors; NULL when it cannot. */
static unsigned char *
vector_file(
	const char *directory,
	unsigned number,
	const char *ending,
	size_t *size)
{
	char path[1024];
	FILE *file;
	unsigned char *data;
	long length;
	size_t taken;
	int failed;

	/* The vector's file. */
	snprintf(path, sizeof(path), "%s/testvector%02u.%s", directory, number, ending);
	file = fopen(path, "rb");
	if (file == NULL)
		return NULL;

	/* The length first. */
	data = NULL;
	length = -1;
	failed = fseek(file, 0, SEEK_END);
	if (failed == 0)
		length = ftell(file);

	/* The room for that many bytes, read from the start. */
	if (length >= 0) {
		failed = fseek(file, 0, SEEK_SET);
		if (failed == 0)
			data = malloc((size_t)length + 1U);
	}

	/* Then the bytes. */
	if (data != NULL) {
		taken = fread(data, 1, (size_t)length, file);
		if (taken != (size_t)length) {
			free(data);
			data = NULL;
		}
	}

	/* Done with the file. */
	fclose(file);
	if (data != NULL)
		*size = (size_t)length;

	/* The bytes, or NULL. */
	return data;
}

/*
 * Takes a byte of output with its carry: a byte of all ones waits, since a
 * later carry would change it.
 *
 * Procedure referenced: RFC 6716 section 5.1.1.2
 */
static void
writer_carry(
	struct opus_writer *writer,
	unsigned carried_byte)
{
	unsigned carry;

	/* A 255 may still take a carry, so it waits. */
	if (carried_byte == 255U) {
		writer->carried++;
		return;
	}

	/* The carry goes into the byte that waited. */
	carry = carried_byte >> 8;
	if (writer->pending >= 0)
		writer_put(writer, (unsigned)writer->pending + carry);

	/* The 255s that waited turn with it. */
	while (writer->carried > 0U) {
		writer_put(writer, (255U + carry) & 255U);
		writer->carried--;
	}

	/* The new byte waits in turn. */
	writer->pending = (int)(carried_byte & 255U);
}

/* Appends a range byte; a byte that does not fit, or a carry past it, is an overflow. */
static void
writer_put(
	struct opus_writer *writer,
	unsigned byte)
{
	if (writer->front_count >= OPUS_WRITER_BYTES || byte > 255U) {
		writer->overflow = 1;
		return;
	}

	/* Appends the byte. */
	writer->front[writer->front_count++] = (unsigned char)byte;
}

/* Sends out bytes until the range is above its floor, as the decoder does. */
static void
writer_normalize(
	struct opus_writer *writer)
{
	while (writer->range <= 0x800000U) {
		writer_carry(writer, writer->low >> 23);
		writer->low = (writer->low << 8) & 0x7fffffffU;
		writer->range <<= 8;
		writer->bits += 8;
	}
}

/* Gives the number of bits of a number. */
static int32_t
writer_log(
	uint32_t number)
{
	int32_t width;

	/* Counts the bits. */
	width = 0;
	while (number != 0U) {
		number >>= 1;
		width++;
	}

	/* The width. */
	return width;
}

/* Fills the window and the roots of unity. */
static void
quality_tables(
	void)
{
	unsigned index;

	/* The window and the roots of unity. */
	for (index = 0; index < QUALITY_WINDOW; index++) {
		quality_hann[index] = 0.5 - 0.5 * cos(2.0 * QUALITY_PI * index / (QUALITY_WINDOW - 1U));
		quality_roots[index].real = cos(2.0 * QUALITY_PI * index / QUALITY_WINDOW);
		quality_roots[index].imaginary = -sin(2.0 * QUALITY_PI * index / QUALITY_WINDOW);
	}
}

/*
 * Transforms length points of input, stride apart, into output, splitting by
 * the smallest factor.  length must divide the window.
 */
static void
quality_transform(
	const struct quality_complex *input,
	struct quality_complex *output,
	unsigned length,
	unsigned stride)
{
	struct quality_complex parts[5];
	struct quality_complex root;
	struct quality_complex sum;
	unsigned factor;
	unsigned step;
	unsigned part;
	unsigned line;
	unsigned branch;
	unsigned place;

	/* One point is its own transform. */
	if (length == 1U) {
		output[0] = input[0];
		return;
	}

	/* 480 is made of 2, 3 and 5. */
	factor = 2U;
	if (length % 2U != 0U)
		factor = 3U;

	/* Or of 5. */
	if (length % 2U != 0U && length % 3U != 0U)
		factor = 5U;

	/* The length of each branch. */
	part = length / factor;

	/* Each branch is transformed by itself. */
	for (branch = 0; branch < factor; branch++)
		quality_transform(input + branch * stride, output + branch * part, part, stride * factor);

	/* The branches are joined, line by line. */
	step = QUALITY_WINDOW / length;
	for (line = 0; line < part; line++) {
		for (branch = 0; branch < factor; branch++)
			parts[branch] = output[branch * part + line];

		/* Each output of the line. */
		for (place = 0; place < factor; place++) {
			sum.real = 0.0;
			sum.imaginary = 0.0;
			for (branch = 0; branch < factor; branch++) {
				root = quality_roots[(branch * (line + place * part) * step) % QUALITY_WINDOW];
				sum.real += parts[branch].real * root.real - parts[branch].imaginary * root.imaginary;
				sum.imaginary += parts[branch].real * root.imaginary + parts[branch].imaginary * root.real;
			}

			/* Stores it in its place. */
			output[place * part + line] = sum;
		}
	}
}

/* Gives the floored power of the first 200 bins of one channel's window. */
static void
quality_power(
	const short *samples,
	size_t start,
	unsigned channel,
	double *power)
{
	static struct quality_complex input[QUALITY_WINDOW];
	static struct quality_complex output[QUALITY_WINDOW];
	unsigned index;

	/* The windowed samples of the channel. */
	for (index = 0; index < QUALITY_WINDOW; index++) {
		input[index].real = quality_hann[index] * samples[2U * (start + index) + channel];
		input[index].imaginary = 0.0;
	}

	/* Their spectrum's power. */
	quality_transform(input, output, QUALITY_WINDOW, 1);
	for (index = 0; index < QUALITY_BINS; index++)
		power[index] = output[index].real * output[index].real + output[index].imaginary * output[index].imaginary + QUALITY_FLOOR;
}
