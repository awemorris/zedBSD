/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Decoding the AC scans of a progressive JPEG image, one block at a time.
 *
 * A code of an AC scan has a run of zeros in its upper four bits and a size in
 * its lower four.  A size of zero announces either the end of the band for a
 * number of blocks or sixteen zeros; any other size announces one coefficient
 * that was zero until now.
 *
 * A later scan of a band also adds one bit of precision to
 * every coefficient that is already non-zero.  Those correction bits have no
 * code of their own: they follow the code whose run passes over the
 * coefficient, and a run counts only the coefficients that are still zero.
 *
 * The data may be damaged, so every place a run leads to is kept inside the
 * block.
 */

#include "band_scan.h"

/* The number of coefficients of a block. */
#define ZJPEG_BLOCK_COEFFICIENTS 64

/* The run that, with a size of zero, means sixteen zeros and not an end of band. */
#define ZJPEG_SIXTEEN_ZEROS_RUN 15

/*
 * The place in natural order (8 * v + u) of each zigzag index: the indices
 * walk the diagonals u + v = 0 to 14 in turn, the direction changing at each
 * diagonal.  It is constant, so any number of threads may read it.
 *
 * Value(s) referenced: ITU-T T.81 (09/92), Figure A.6
 * The same table is also found in libjpeg-turbo 3.1.0 (based on the
 * Independent JPEG Group's software), src/jutils.c, jpeg_natural_order.
 */
const uint8_t zjpeg_natural_of_zigzag[ZJPEG_BLOCK_COEFFICIENTS] = {
	 0,  1,  8, 16,  9,  2,  3, 10,
	17, 24, 32, 25, 18, 11,  4,  5,
	12, 19, 26, 33, 40, 48, 41, 34,
	27, 20, 13,  6,  7, 14, 21, 28,
	35, 42, 49, 56, 57, 50, 43, 36,
	29, 22, 15, 23, 30, 37, 44, 51,
	58, 59, 52, 45, 38, 31, 39, 46,
	53, 60, 61, 54, 47, 55, 62, 63
};

static uint32_t read_end_of_band_run(const struct zjpeg_bit_source *source, int run);
static int extend_value(int bits, int size);
static int pass_zeros(const struct zjpeg_bit_source *source, int16_t *coefficient, int index, int last, int zeros, int step);
static void correct_coefficient(const struct zjpeg_bit_source *source, int16_t *place, int step);
static int16_t wrap_to_coefficient(int value);

/*
 * Decodes one block in the first scan of a band.
 */
void
zjpeg_band_decode_first(
	struct zjpeg_band *band,
	const struct zjpeg_bit_source *source,
	int16_t *coefficient)
{
	uint32_t length;
	int symbol;
	int run;
	int size;
	int bits;
	int value;
	int index;
	int position;

	/* A block inside an announced end-of-band run holds nothing and reads nothing. */
	if (band->blocks_without_codes > 0) {
		band->blocks_without_codes--;
		return;
	}

	/* Reads one code after another until the band is used up. */
	index = band->first;
	while (index <= band->last) {
		/* Takes the next code apart into its run of zeros and its size. */
		symbol = source->read_code(source->owner);
		run = symbol >> 4;
		size = symbol & 15;

		/* A size of zero places no coefficient. */
		if (size == 0) {
			/* Ends the block; it is the first of the run, so it leaves the count. */
			if (run != ZJPEG_SIXTEEN_ZEROS_RUN) {
				length = read_end_of_band_run(source, run);
				band->blocks_without_codes = length - 1;
				return;
			}

			/* Passes sixteen zeros. */
			index += 16;
			continue;
		}

		/* Passes the zeros and reads the value of the coefficient after them. */
		index += run;
		bits = source->read_bits(source->owner, size);
		value = extend_value(bits, size);

		/* A damaged run may lead past the band, but never past the block. */
		position = index;
		if (position > ZJPEG_BLOCK_COEFFICIENTS - 1)
			position = ZJPEG_BLOCK_COEFFICIENTS - 1;

		/* Stores the value scaled to the bit position this scan sends. */
		coefficient[zjpeg_natural_of_zigzag[position]] = wrap_to_coefficient(value * (1 << band->shift));

		/* Goes on after the coefficient. */
		index++;
	}
}

/*
 * Adds one bit of precision to one block of a band.
 */
int
zjpeg_band_refine(
	struct zjpeg_band *band,
	const struct zjpeg_bit_source *source,
	int16_t *coefficient)
{
	int symbol;
	int run;
	int size;
	int sign;
	int placed;
	int step;
	int index;
	int position;
	int damaged;

	/* The amount one bit of this scan is worth, and the start of the band. */
	step = 1 << band->shift;
	index = band->first;
	damaged = 0;

	/* Reads codes until the band is used up or an end-of-band run covers the block. */
	while (band->blocks_without_codes == 0 && index <= band->last) {
		/* Takes the next code apart into its run of zeros and its size. */
		symbol = source->read_code(source->owner);
		run = symbol >> 4;
		size = symbol & 15;
		placed = 0;

		/* Tells an end of band or sixteen zeros from a new coefficient. */
		if (size == 0) {
			/* The run counts this block too; the rest of it only takes corrections. */
			if (run != ZJPEG_SIXTEEN_ZEROS_RUN) {
				band->blocks_without_codes = read_end_of_band_run(source, run);
				continue;
			}
		} else {
			/* A later scan can send only one bit of a new coefficient. */
			if (size != 1)
				damaged = 1;

			/* The sign of the new coefficient comes before the correction bits. */
			sign = source->read_bit(source->owner);
			placed = step;
			if (sign == 0)
				placed = -step;
		}

		/*
		 * Corrects what the run passes over and finds the zero it ends on.
		 * For sixteen zeros that is the sixteenth, which takes no value.
		 */
		index = pass_zeros(source, coefficient, index, band->last, run, step);

		/* Stores a new coefficient; with no free place left it lands after the band. */
		if (placed != 0) {
			position = index;
			if (position > ZJPEG_BLOCK_COEFFICIENTS - 1)
				position = ZJPEG_BLOCK_COEFFICIENTS - 1;

			/* One bit at this position always fits in a coefficient. */
			coefficient[zjpeg_natural_of_zigzag[position]] = (int16_t)placed;
		}

		/* The next code starts after the zero just used. */
		index++;
	}

	/* A block of an end-of-band run still has correction bits to read. */
	if (band->blocks_without_codes > 0) {
		/* No block has this many zeros, so every coefficient left is corrected. */
		pass_zeros(source, coefficient, index, band->last, ZJPEG_BLOCK_COEFFICIENTS, step);

		/* Takes this block off the count. */
		band->blocks_without_codes--;
	}

	/* Reports a code that announced more than one bit. */
	if (damaged != 0)
		return 1;

	/* Succeeded: every code of the block was well formed. */
	return 0;
}

/* Reads how many blocks an end-of-band code covers (T.81 Table G.1). */
static uint32_t
read_end_of_band_run(
	const struct zjpeg_bit_source *source,
	int run)
{
	uint32_t length;
	int extra;

	/* The code gives the highest bit of the length. */
	length = (uint32_t)1 << run;

	/* All but the shortest run are followed by the lower bits. */
	if (run > 0) {
		extra = source->read_bits(source->owner, run);
		length += (uint32_t)extra;
	}

	/* The number of blocks, the current one included. */
	return length;
}

/* Turns the `size` bits that follow a code into a signed value (T.81 Table F.2). */
static int
extend_value(
	int bits,
	int size)
{
	/* A positive value starts with a one and is sent as it is. */
	if (bits >= (1 << (size - 1)))
		return bits;

	/* A negative value, counted up from the lowest of its size. */
	return bits - (1 << size) + 1;
}

/*
 * Passes `zeros` zero coefficients from zigzag `index` on, correcting the
 * non-zero ones met on the way.  Returns the index of the zero that follows,
 * or last + 1 when the band ends first.
 */
static int
pass_zeros(
	const struct zjpeg_bit_source *source,
	int16_t *coefficient,
	int index,
	int last,
	int zeros,
	int step)
{
	int16_t *place;

	/* Walks the rest of the band in zigzag order. */
	for (; index <= last; index++) {
		place = &coefficient[zjpeg_natural_of_zigzag[index]];

		/* A non-zero coefficient takes a correction bit and is not counted. */
		if (*place != 0) {
			correct_coefficient(source, place, step);
		} else {
			/* Stops on the zero after those to be passed. */
			if (zeros == 0)
				break;

			/* Counts this zero as passed. */
			zeros--;
		}
	}

	/* Where the walk stopped. */
	return index;
}

/*
 * Applies one correction bit to a coefficient that is already nonzero.
 *
 * ITU-T T.81 (09/92) G.1.2.3: a bit of 1 makes the magnitude larger by the value
 * of the bit position being sent, away from zero for either sign; a bit of 0
 * changes nothing.
 *
 * In a sound file that position is still 0 in the coefficient.  A damaged file can
 * send the same position again.  Then the coefficient, taken in two's complement,
 * already has the bit set and is left alone, although the correction bit has been
 * read.  So the bits that follow keep their places, and repeated scans cannot make
 * a coefficient grow.
 *
 * The same procedure is also found in libjpeg-turbo 3.1.0 (based on the
 * Independent JPEG Group's software), src/jdphuff.c,
 * decode_mcu_AC_refine().
 */
static void
correct_coefficient(
	const struct zjpeg_bit_source *source,
	int16_t *place,
	int step)
{
	int bit;
	int value;

	/* A zero bit leaves the coefficient as it is. */
	bit = source->read_bit(source->owner);
	if (bit == 0)
		return;

	/* So does a two's complement pattern that already has the bit of this scan. */
	value = *place;
	if (((unsigned int)value & (unsigned int)step) != 0)
		return;

	/* Makes the magnitude larger, away from zero. */
	if (value > 0) {
		value += step;
	} else {
		value -= step;
	}

	/* A sum that leaves 16 bits wraps around. */
	*place = wrap_to_coefficient(value);
}

/* Keeps the low 16 bits of a value, read as two's complement. */
static int16_t
wrap_to_coefficient(
	int value)
{
	unsigned int low;

	/* The conversion to unsigned is modular for every value. */
	low = (unsigned int)value & 0xffffU;

	/* The upper half stands for the negative numbers. */
	if (low >= 0x8000U)
		return (int16_t)((int)low - 0x10000);

	/* A value that fits as it is. */
	return (int16_t)low;
}
