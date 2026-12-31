/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The shapes of a CELT frame's bands (RFC 6716 4.3.4): the unit vector of
 * each band and channel.  A band's vector is a count of pulses in a codebook
 * whose size depends on the bits the band gets; a vector with too many bits
 * for one codebook is split in two, with an angle that shares the energy
 * between the halves, and stereo is coded the same way.  Bands without pulses
 * are filled from a lower band or with noise.
 *
 * All amounts of bits are in eighths of a bit, and the choices follow the
 * encoder's to the bit: they decide what is read next.  Damaged input ends in
 * wrong numbers, never in a read outside the frame or the arrays.
 */

#include "opus-celt-tables.h"

#include "userland/desktop/libmedia/media-os.h"

#include <math.h>
#include <string.h>

/* One bit. */
#define OPUS_CELT_ONE		8

/* The most bins of a band, the most pulses, and the codes of a codebook's size. */
#define OPUS_CELT_PULSES	128U
#define OPUS_CELT_CODES		40U

/* The room of the counts of the codebooks' sizes, V(N, K) below 2^32. */
#define OPUS_CELT_COUNTS	2092U

/* The bits past a codebook's largest cost that a vector needs before it splits, about 1.5. */
#define OPUS_CELT_SPLIT_MARGIN	11

/* A half of a split that leaves more than 3 bits over gives the rest to the other. */
#define OPUS_CELT_SPARE		24

/* The angle of a split, from all in the first half to all in the second. */
#define OPUS_CELT_ANGLE_FULL	16384

/* The most eighths of a band's bits. */
#define OPUS_CELT_BAND_MOST	16383

/* The height of the noise added to a folded band. */
#define OPUS_CELT_FOLD_NOISE	(1.0f / 256.0f)

/* The energy below which the stereo halves are too weak to merge. */
#define OPUS_CELT_MERGE_LEAST	6.0e-4f

/* The square root of a half, the Haar step's scale. */
#define OPUS_CELT_HALF_ROOT	0.70710678118654752f

#define OPUS_CELT_PI		3.14159265358979323846

/* A split angle as read: its place from 0 to 16384, the two gains, their log ratio and the bits it took. */
struct opus_celt_angle {
	int32_t angle;
	int32_t cosine;
	int32_t sine;
	int32_t delta;
	int32_t used;
	int inversion;
};

/*
 * The order of the sequency of 2, 4, 8 and 16 columns, one after the other:
 * the place of each column when a frame of one block has its bins reordered.
 *
 * Values referenced: RFC 6716 Appendix A celt/bands.c (ordery_table).
 */
static const unsigned char opus_celt_orders[30] = {
	1, 0,
	3, 0, 2, 1,
	7, 0, 4, 3, 6, 1, 5, 2,
	15, 0, 8, 7, 12, 3, 11, 4, 14, 1, 9, 6, 13, 2, 10, 5,
};

/*
 * The steps of the angle: a sixteen-bit 2^(i/8) for the eighths of a bit.
 *
 * Values referenced: RFC 6716 Appendix A celt/bands.c (exp2_table8).
 */
static const int32_t opus_celt_powers[8] = {
	16384, 17866, 19483, 21247, 23170, 25267, 27554, 30048,
};

/*
 * The codebooks' tables, built once and then only read: V(N, K) below 2^32
 * row by row (row N starts at opus_celt_count_start[N] and holds
 * opus_celt_count_length[N] numbers, from K = 0), the cost in eighths of a
 * bit of each size's codes, and the largest code of each size.
 */
static uint32_t opus_celt_counts[OPUS_CELT_COUNTS];
static unsigned short opus_celt_count_start[MEDIA_OPUS_CELT_BINS + 1U];
static unsigned short opus_celt_count_length[MEDIA_OPUS_CELT_BINS + 1U];
static unsigned short opus_celt_costs[MEDIA_OPUS_CELT_BINS + 1U][OPUS_CELT_CODES + 1U];
static unsigned char opus_celt_largest[MEDIA_OPUS_CELT_BINS + 1U];
static struct media_os_once opus_celt_bands_once = MEDIA_OS_ONCE_INIT;

static void opus_celt_bands_initialize(void);
static void opus_celt_build_counts(void);
static int32_t opus_celt_cost_of(uint32_t count);
static void opus_celt_square(uint32_t *number);
static unsigned opus_celt_pulse_count(unsigned code);
static uint32_t opus_celt_count(unsigned bins, unsigned pulses);
static int32_t opus_celt_shift(int32_t number, unsigned by);
static int32_t opus_celt_truncate(int32_t number, int32_t divisor);
static int32_t opus_celt_narrow(int32_t number);
static int32_t opus_celt_product(int32_t a, int32_t b);
static int32_t opus_celt_bit_length(uint32_t number);
static int32_t opus_celt_cosine(int32_t angle);
static int32_t opus_celt_log_ratio(int32_t sine, int32_t cosine);
static uint32_t opus_celt_square_root(uint32_t number);
static uint32_t opus_celt_noise(struct media_opus_celt_bands *bands);
static void opus_celt_load(struct media_opus_celt_bands *bands, unsigned channel, unsigned from, unsigned bins, unsigned decoded);
static unsigned opus_celt_fill_mask(const struct media_opus_celt_bands *bands, unsigned channel, unsigned from, unsigned bins, unsigned band);
static void opus_celt_decode_band(struct media_opus_celt_bands *bands, unsigned band, int32_t bits, int fold, int *dual);
static void opus_celt_read_angle(struct media_opus_celt_bands *bands, unsigned bins, int lm, unsigned blocks, int stereo, int32_t bits, struct opus_celt_angle *angle);
static void opus_celt_read_angle_step(struct media_opus_celt_bands *bands, unsigned bins, unsigned blocks, int stereo, int32_t steps, struct opus_celt_angle *angle);
static void opus_celt_shares(int32_t bits, int32_t delta, int32_t *mid, int32_t *side);
static unsigned opus_celt_decode_vector(struct media_opus_celt_bands *bands, float *out, const float *source, unsigned bins, int32_t bits, unsigned blocks, int lm, float gain, unsigned fill);
static unsigned opus_celt_decode_split(struct media_opus_celt_bands *bands, float *out, const float *source, unsigned bins, int32_t bits, unsigned blocks, int lm, float gain, unsigned fill);
static unsigned opus_celt_decode_leaf(struct media_opus_celt_bands *bands, float *out, const float *source, unsigned bins, int32_t bits, unsigned blocks, float gain, unsigned fill);
static unsigned opus_celt_decode_codeword(struct media_opus_celt_bands *bands, float *out, unsigned bins, unsigned pulses, unsigned blocks, float gain);
static void opus_celt_read_pulses(struct media_opus_celt_bands *bands, unsigned bins, unsigned pulses);
static unsigned opus_celt_fill(struct media_opus_celt_bands *bands, float *out, const float *source, unsigned bins, unsigned blocks, float gain, unsigned fill);
static void opus_celt_scale(float *vector, unsigned bins, float gain);
static void opus_celt_spread(float *vector, unsigned bins, unsigned pulses, unsigned blocks, unsigned spread);
static void opus_celt_rotate(float *vector, unsigned bins, float cosine, float sine, unsigned stride);
static void opus_celt_decode_single(struct media_opus_celt_bands *bands, float *out, float *norm);
static unsigned opus_celt_decode_mono(struct media_opus_celt_bands *bands, float *out, float *source, float *norm, unsigned bins, int32_t bits, unsigned fill, float gain);
static void opus_celt_haar(float *vector, unsigned rows, unsigned columns);
static void opus_celt_to_blocks(float *vector, float *scratch, unsigned bins, unsigned columns, int sequency);
static void opus_celt_from_blocks(float *vector, float *scratch, unsigned bins, unsigned columns, int sequency);
static unsigned opus_celt_inner_fill(unsigned fill, unsigned blocks, unsigned inner, unsigned merge);
static unsigned opus_celt_entry_mask(unsigned mask, unsigned blocks, unsigned inner, unsigned merge, unsigned split);
static unsigned opus_celt_decode_stereo(struct media_opus_celt_bands *bands, unsigned at, float *source, unsigned bins, int32_t bits, unsigned fill);
static unsigned opus_celt_decode_pair(struct media_opus_celt_bands *bands, unsigned at, float *source, int32_t bits, unsigned fill, const struct opus_celt_angle *angle);
static unsigned opus_celt_decode_mid_side(struct media_opus_celt_bands *bands, unsigned at, float *source, unsigned bins, int32_t bits, unsigned fill, const struct opus_celt_angle *angle);
static void opus_celt_merge(float *first, float *second, unsigned bins, float mid_gain);

/*
 * Builds the codebooks' tables once in the process.
 */
int
media_opus_celt_bands_prepare(
	void)
{
	int error;

	/* The first decoder builds the tables; the others wait for it. */
	error = media_os_once(&opus_celt_bands_once, opus_celt_bands_initialize);
	if (error != 0)
		return error;

	/* Succeeded: the tables are ready. */
	return 0;
}

/*
 * Decodes the shapes of every band of a frame.
 *
 * Procedure referenced: RFC 6716 section 4.3.4 and Appendix A
 */
void
media_opus_celt_decode_bands(
	struct media_opus_celt_bands *bands,
	struct media_opus_range *coder,
	const struct media_opus_celt_frame *frame)
{
	int32_t limit;
	int32_t used;
	int32_t bits;
	int32_t most;
	int32_t balance;
	int32_t previous;
	unsigned coded_left;
	unsigned previous_bins;
	unsigned band;
	unsigned bins;
	unsigned start;
	unsigned first;
	int fold;
	int dual;

	/* Keeps what the bands are read with and from. */
	bands->coder = coder;
	bands->frame = frame;

	/* The short blocks of a transient frame. */
	bands->blocks = 1U;
	if (frame->transient != 0)
		bands->blocks = 1U << frame->shift;

	/* The bits of the whole frame that the shapes may use. */
	limit = (int32_t)(64U * frame->size) - frame->reserve;
	first = (unsigned)media_opus_celt_edges[frame->start] << frame->shift;

	/* Each band gets its share and what the bands before it left over, and reads its shapes. */
	balance = frame->balance;
	dual = frame->dual;
	fold = -1;
	previous = 0;
	previous_bins = 0;
	for (band = frame->start; band < frame->end; band++) {
		bands->band = band;
		start = (unsigned)media_opus_celt_edges[band] << frame->shift;
		bins = (unsigned)(media_opus_celt_edges[band + 1U] - media_opus_celt_edges[band]) << frame->shift;

		/* What the band before used comes off the carried balance. */
		used = media_opus_range_tell8(coder);
		if (band != frame->start)
			balance -= used;

		/* Takes off what was already used and the bit held back. */
		bands->rest = limit - used - 1;

		/* A coded band takes its bits and a third of the balance, over at most the three next bands. */
		bits = 0;
		if (band < frame->coded) {
			coded_left = frame->coded - band;
			if (coded_left > 3U)
				coded_left = 3U;

			/* Adds the band's own bits to its part of the balance. */
			bits = frame->bits[band] + opus_celt_truncate(balance, (int32_t)coded_left);

			/* No more than what is left, and nothing from a negative amount. */
			most = bands->rest + 1;
			if (most > OPUS_CELT_BAND_MOST)
				most = OPUS_CELT_BAND_MOST;

			/* Takes no more than a band may have. */
			if (bits > most)
				bits = most;

			/* Takes nothing when the balance is negative. */
			if (bits < 0)
				bits = 0;
		}

		/* What the band was to take and what was used before it count to the balance. */
		balance += frame->bits[band] + used;

		/*
		 * The band to fold from moves here when this band is far enough in,
		 * or is the second band of a frame, and the band before had bits
		 * enough for a shape of its own.
		 *
		 * Procedure referenced: RFC 8251 section 9
		 */
		if (start >= first + bins || band == frame->start + 1U) {
			if (fold < 0 || previous > OPUS_CELT_ONE * (int32_t)previous_bins)
				fold = (int)band;
		}

		/* The next band looks at what this one had. */
		previous = bits;
		previous_bins = bins;

		/* Reads the band's shapes. */
		opus_celt_decode_band(bands, band, bits, fold, &dual);
	}
}

/*
 * Builds the codebooks' tables.
 *
 * Procedure referenced: RFC 6716 section 4.3.4.1 and Appendix A
 */
static void
opus_celt_bands_initialize(
	void)
{
	unsigned bins;
	unsigned code;
	unsigned pulses;
	int32_t cost;
	uint32_t count;

	/* Counts the codebooks' sizes first. */
	opus_celt_build_counts();

	/* The cost of each code of each size, as far as the codebook's size fits 32 bits. */
	for (bins = 1; bins <= MEDIA_OPUS_CELT_BINS; bins++) {
		opus_celt_costs[bins][0] = 0;
		opus_celt_largest[bins] = 0;
		for (code = 1; code <= OPUS_CELT_CODES; code++) {
			pulses = opus_celt_pulse_count(code);
			if (pulses >= opus_celt_count_length[bins])
				break;

			/* Eight times the logarithm of the size, rounded up. */
			count = opus_celt_count(bins, pulses);
			cost = opus_celt_cost_of(count);

			/* The one code whose cost the format counts one more. */
			if (bins == 11U && code == 9U)
				cost++;

			/* Keeps the code's cost, and the code as the largest so far. */
			opus_celt_costs[bins][code] = (unsigned short)cost;
			opus_celt_largest[bins] = (unsigned char)code;
		}
	}
}

/*
 * Builds V(N, K), the ways K pulses lie in N samples, up to 2^32:
 * V(N, K) = V(N-1, K) + V(N, K-1) + V(N-1, K-1), V(N, 0) = 1, V(0, K) = 0.
 *
 * Procedure referenced: RFC 6716 section 4.3.4.2
 */
static void
opus_celt_build_counts(
	void)
{
	uint32_t *previous;
	uint32_t *row;
	uint64_t sum;
	unsigned bins;
	unsigned pulses;
	unsigned start;
	unsigned length;

	/* The row of no samples. */
	opus_celt_count_start[0] = 0;
	opus_celt_count_length[0] = (unsigned short)(OPUS_CELT_PULSES + 1U);
	opus_celt_counts[0] = 1U;
	for (pulses = 1; pulses <= OPUS_CELT_PULSES; pulses++)
		opus_celt_counts[pulses] = 0;

	/* Each row from the one before, while the numbers fit. */
	start = OPUS_CELT_PULSES + 1U;
	for (bins = 1; bins <= MEDIA_OPUS_CELT_BINS; bins++) {
		previous = opus_celt_counts + opus_celt_count_start[bins - 1U];
		length = opus_celt_count_length[bins - 1U];
		row = opus_celt_counts + start;
		row[0] = 1U;
		for (pulses = 1; pulses < length; pulses++) {
			sum = (uint64_t)previous[pulses] + row[pulses - 1U] + previous[pulses - 1U];
			if (sum > 0xffffffffU)
				break;

			/* Keeps the count. */
			row[pulses] = (uint32_t)sum;
		}

		/* The row and where the next one starts. */
		opus_celt_count_start[bins] = (unsigned short)start;
		opus_celt_count_length[bins] = (unsigned short)pulses;
		start += pulses;
	}
}

/* Gives 8 * log2(count) rounded up: the least r with 2^r >= count^8. */
static int32_t
opus_celt_cost_of(
	uint32_t count)
{
	uint32_t number[8];
	uint32_t top;
	unsigned step;
	unsigned word;
	int32_t length;

	/* count^8, by squaring three times in 32-bit words. */
	memset(number, 0, sizeof(number));
	number[0] = count;
	for (step = 0; step < 3U; step++)
		opus_celt_square(number);

	/* count^8 - 1, whose length in bits is the rounded-up logarithm. */
	for (word = 0; word < 8U; word++) {
		number[word]--;
		if (number[word] != 0xffffffffU)
			break;
	}

	/* The highest word that is not zero gives the length. */
	for (word = 8U; word > 0U; word--) {
		top = number[word - 1U];
		if (top != 0U) {
			length = opus_celt_bit_length(top);
			return (int32_t)(32U * (word - 1U)) + length;
		}
	}

	/* A count of 0 costs nothing. */
	return 0;
}

/* Squares a number of eight 32-bit words, whose square fits them. */
static void
opus_celt_square(
	uint32_t *number)
{
	uint32_t product[8];
	uint64_t carry;
	uint64_t term;
	unsigned a;
	unsigned b;

	/* The product starts empty. */
	memset(product, 0, sizeof(product));

	/* The words of the product, from each pair of words that lands in them. */
	for (a = 0; a < 8U; a++) {
		carry = 0;
		for (b = 0; a + b < 8U; b++) {
			term = (uint64_t)number[a] * number[b] + product[a + b] + carry;
			product[a + b] = (uint32_t)term;
			carry = term >> 32;
		}
	}

	/* The square takes the number's place. */
	memcpy(number, product, sizeof(product));
}

/*
 * Gives the pulses of a code: each step up to 7, then eight codes an octave.
 *
 * Procedure referenced: RFC 6716 section 4.3.4.1 and Appendix A
 */
static unsigned
opus_celt_pulse_count(
	unsigned code)
{
	/* The first codes are their own number of pulses. */
	if (code < 8U)
		return code;

	/* Reports the pulses of a later code. */
	return (8U + (code & 7U)) << ((code >> 3) - 1U);
}

/* Gives V(bins, pulses), for numbers within the row. */
static uint32_t
opus_celt_count(
	unsigned bins,
	unsigned pulses)
{
	/* The row of this number of bins, at this number of pulses. */
	return opus_celt_counts[opus_celt_count_start[bins] + pulses];
}

/* Shifts a signed number right, rounding toward minus infinity. */
static int32_t
opus_celt_shift(
	int32_t number,
	unsigned by)
{
	int32_t magnitude;

	/* A negative number is shifted as its magnitude, rounded up. */
	if (number < 0) {
		magnitude = (-number + (int32_t)((1U << by) - 1U)) >> by;
		return -magnitude;
	}

	/* Reports the shifted number. */
	return number >> by;
}

/* Divides rounding toward zero, by a divisor above zero. */
static int32_t
opus_celt_truncate(
	int32_t number,
	int32_t divisor)
{
	int32_t magnitude;

	/* A negative number is divided as its magnitude. */
	if (number < 0) {
		magnitude = -number / divisor;
		return -magnitude;
	}

	/* Reports the quotient. */
	return number / divisor;
}

/* Gives the low 16 bits of a number as a signed number. */
static int32_t
opus_celt_narrow(
	int32_t number)
{
	int32_t low;

	/* Takes the low 16 bits. */
	low = (int32_t)((uint32_t)number & 0xffffU);

	/* The top bit is the sign. */
	if (low >= 0x8000)
		low -= 0x10000;

	/* Reports the signed number. */
	return low;
}

/* The fixed-point product of two 16-bit numbers in Q15, rounded. */
static int32_t
opus_celt_product(
	int32_t a,
	int32_t b)
{
	int32_t first;
	int32_t second;
	int32_t product;

	/* Multiplies the two low halves and keeps the rounded Q15 product. */
	first = opus_celt_narrow(a);
	second = opus_celt_narrow(b);
	product = opus_celt_shift(first * second + 16384, 15);

	/* Reports the product. */
	return product;
}

/* Gives the bits a number takes: 0 for 0. */
static int32_t
opus_celt_bit_length(
	uint32_t number)
{
	int32_t length;

	/* One for each bit up to the highest set. */
	for (length = 0; number != 0U; length++)
		number >>= 1;

	/* Reports the bits. */
	return length;
}

/*
 * The cosine of an angle from 0 to 16384 (a quarter turn), in Q15.
 *
 * Procedure referenced: RFC 6716 section 4.3.4.4 and Appendix A
 */
static int32_t
opus_celt_cosine(
	int32_t angle)
{
	int32_t square;
	int32_t series;

	/* Sums the series of the cosine in the squared angle. */
	square = (angle * angle + 4096) >> 13;
	series = opus_celt_product(-626, square);
	series = opus_celt_product(square, 8277 + series);
	series = opus_celt_product(square, -7651 + series);

	/* Reports the cosine. */
	return 1 + (32767 - square) + series;
}

/*
 * The base-2 logarithm of sine over cosine, in Q11.
 *
 * Procedure referenced: RFC 6716 section 4.3.4.4 and Appendix A
 */
static int32_t
opus_celt_log_ratio(
	int32_t sine,
	int32_t cosine)
{
	int32_t sine_length;
	int32_t cosine_length;
	int32_t sine_part;
	int32_t cosine_part;
	int32_t series;
	int32_t ratio;

	/* Takes each number's length in bits. */
	sine_length = opus_celt_bit_length((uint32_t)sine);
	cosine_length = opus_celt_bit_length((uint32_t)cosine);

	/* Each number's own logarithm, from its top 15 bits. */
	sine_part = sine << (15 - sine_length);
	cosine_part = cosine << (15 - cosine_length);
	series = opus_celt_product(sine_part, -2597);
	sine_part = opus_celt_product(sine_part, series + 7932);
	series = opus_celt_product(cosine_part, -2597);
	cosine_part = opus_celt_product(cosine_part, series + 7932);

	/* The difference of the two logarithms. */
	ratio = 2048 * (sine_length - cosine_length) + sine_part - cosine_part;

	/* Reports the ratio. */
	return ratio;
}

/* Gives the whole square root of a number, rounded down. */
static uint32_t
opus_celt_square_root(
	uint32_t number)
{
	uint32_t root;
	uint32_t bit;
	uint32_t trial;

	/* From the highest bit down, keeping each bit whose square fits. */
	root = 0;
	for (bit = 0x8000U; bit != 0U; bit >>= 1) {
		trial = root | bit;
		if (trial * trial <= number)
			root = trial;
	}

	/* Reports the root. */
	return root;
}

/*
 * Steps the noise generator.
 *
 * Procedure referenced: RFC 6716 section 4.3.4 and Appendix A
 */
static uint32_t
opus_celt_noise(
	struct media_opus_celt_bands *bands)
{
	bands->seed = bands->seed * MEDIA_OPUS_CELT_NOISE_STEP + MEDIA_OPUS_CELT_NOISE_ADD;

	/* Reports the new state. */
	return bands->seed;
}

/*
 * Copies the bins from a channel's earlier bands to fold from into
 * bands->source.  Past the decoded end (decoded) the copy goes on with the end
 * of the first band.
 *
 * Procedure referenced: RFC 8251 section 9
 */
static void
opus_celt_load(
	struct media_opus_celt_bands *bands,
	unsigned channel,
	unsigned from,
	unsigned bins,
	unsigned decoded)
{
	unsigned index;
	unsigned at;

	/* Bin by bin, wrapping to the end of the first band past the decoded end. */
	for (index = 0; index < bins; index++) {
		at = from + index;
		if (at >= decoded)
			at = decoded - bins + index;

		/* Copies the bin. */
		bands->source[index] = bands->norm[channel][at];
	}
}

/*
 * Gives the blocks that have pulses in the decoded bands that the bins from a place overlap.
 *
 * Procedure referenced: RFC 6716 section 4.3.4 and Appendix A
 */
static unsigned
opus_celt_fill_mask(
	const struct media_opus_celt_bands *bands,
	unsigned channel,
	unsigned from,
	unsigned bins,
	unsigned band)
{
	unsigned mask;
	unsigned other;
	unsigned first;
	unsigned after;
	unsigned shift;

	/* Starts with no block filled. */
	shift = bands->frame->shift;
	mask = 0;

	/* The bands decoded before this one. */
	for (other = bands->frame->start; other < band; other++) {
		first = (unsigned)media_opus_celt_edges[other] << shift;
		after = (unsigned)media_opus_celt_edges[other + 1U] << shift;

		/* A band that reaches into the bins gives its blocks. */
		if (first < from + bins && after > from)
			mask |= bands->masks[channel][other];
	}

	/* Reports the blocks that have pulses. */
	return mask;
}

/*
 * Decodes one band's shapes: picks what to fold from, then reads mono, the
 * two channels apart, or the two channels together.
 *
 * Procedure referenced: RFC 6716 section 4.3.4 and Appendix A
 */
static void
opus_celt_decode_band(
	struct media_opus_celt_bands *bands,
	unsigned band,
	int32_t bits,
	int fold,
	int *dual)
{
	const struct media_opus_celt_frame *frame;
	float *source;
	unsigned channel;
	unsigned first;
	unsigned start;
	unsigned bins;
	unsigned from;
	unsigned edge;
	unsigned place;
	unsigned fill[2];
	unsigned mask;
	int folding;

	/* Takes the band's place in the frame. */
	frame = bands->frame;
	first = (unsigned)media_opus_celt_edges[frame->start] << frame->shift;
	start = (unsigned)media_opus_celt_edges[band] << frame->shift;
	bins = (unsigned)(media_opus_celt_edges[band + 1U] - media_opus_celt_edges[band]) << frame->shift;

	/* From the first intensity band the two channels share one history: their mean. */
	if (*dual != 0 && band == frame->intensity) {
		*dual = 0;
		for (place = first; place < start; place++)
			bands->norm[0][place] = 0.5f * (bands->norm[0][place] + bands->norm[1][place]);
	}

	/* Folding copies a lower band, unless a frame of one block is to keep its tone. */
	folding = 0;
	if (fold >= 0) {
		if (frame->spread != 3U ||
		    bands->blocks > 1U ||
		    frame->tf[band] < 0)
			folding = 1;
	}

	/* The bins to copy end where the folding band starts, and begin no lower than the first band. */
	fill[0] = (1U << bands->blocks) - 1U;
	fill[1] = fill[0];
	from = first;
	if (folding != 0) {
		edge = (unsigned)media_opus_celt_edges[fold] << frame->shift;
		if (edge >= first + bins)
			from = edge - bins;

		/* Takes the blocks that had pulses under the bins to copy. */
		fill[0] = opus_celt_fill_mask(bands, 0U, from, bins, band);
		fill[1] = opus_celt_fill_mask(bands, frame->channels - 1U, from, bins, band);
	}

	/* The two channels apart: each has half the bits and its own history. */
	if (*dual != 0) {
		for (channel = 0; channel < 2U; channel++) {
			source = NULL;
			if (folding != 0) {
				opus_celt_load(bands, channel, from, bins, start);
				source = bands->source;
			}

			/* A mono band, folded from its own history. */
			bands->masks[channel][band] = opus_celt_decode_mono(bands, bands->shape[channel] + start, source, bands->norm[channel] + start, bins, bits / 2, fill[channel], 1.0f);
		}

		/* Both channels are read. */
		return;
	}

	/* Otherwise both channels fold from the first's history, with the blocks of both. */
	source = NULL;
	if (folding != 0) {
		opus_celt_load(bands, 0U, from, bins, start);
		source = bands->source;
	}

	/* The two channels together share one mask. */
	if (frame->channels == 2U) {
		mask = opus_celt_decode_stereo(bands, start, source, bins, bits, fill[0] | fill[1]);
		bands->masks[0][band] = mask;
		bands->masks[1][band] = mask;
		return;
	}

	/* Reads the one channel of a mono frame. */
	bands->masks[0][band] = opus_celt_decode_mono(bands, bands->shape[0] + start, source, bands->norm[0] + start, bins, bits, fill[0], 1.0f);
}

/*
 * Reads the angle that shares a vector's energy between its halves, or
 * between the mid and the side, and with it the number of its steps.  blocks
 * is that of the vector before it splits.
 *
 * Procedure referenced: RFC 6716 section 4.3.4.4 and Appendix A
 */
static void
opus_celt_read_angle(
	struct media_opus_celt_bands *bands,
	unsigned bins,
	int lm,
	unsigned blocks,
	int stereo,
	int32_t bits,
	struct opus_celt_angle *angle)
{
	int32_t cap;
	int32_t offset;
	int32_t freedom;
	int32_t precision;
	int32_t most;
	int32_t steps;
	int32_t before;
	int inverted;

	/* The precision the angle gets grows with the bits over the band's size. */
	cap = media_opus_celt_log_widths[bands->band] + OPUS_CELT_ONE * lm;
	freedom = 2 * (int32_t)bins - 1;
	offset = opus_celt_shift(cap, 1) - 4;
	if (stereo != 0 && bins == 2U) {
		offset = opus_celt_shift(cap, 1) - 16;
		freedom--;
	}

	/* No more than the bits over the band's size, and at most 64. */
	precision = opus_celt_truncate(bits + freedom * offset, freedom);
	most = bits - cap - 32;
	if (precision > most)
		precision = most;

	/* At most 64. */
	if (precision > 64)
		precision = 64;

	/* The steps of the angle, an even number; 1 for an angle not coded. */
	steps = 1;
	if (precision >= 4)
		steps = ((opus_celt_powers[precision & 7] >> (14 - (precision >> 3))) + 1) >> 1 << 1;

	/* The bands from the first intensity band have no angle. */
	if (stereo != 0 && bands->band >= bands->frame->intensity)
		steps = 1;

	/* Starts with no angle, and notes the bits used before it. */
	angle->angle = 0;
	angle->inversion = 0;
	before = media_opus_range_tell8(bands->coder);

	/* A coded angle, or for stereo without one only the inversion flag. */
	if (steps != 1) {
		opus_celt_read_angle_step(bands, bins, blocks, stereo, steps, angle);
	} else if (stereo != 0) {
		/* Without an angle a flag may invert the second channel. */
		if (bits > 16 && bands->rest > 16) {
			inverted = media_opus_range_bit(bands->coder, 2);
			angle->inversion = inverted;
		}
	}

	/* The bits the angle or the flag took. */
	angle->used = media_opus_range_tell8(bands->coder) - before;

	/* The two gains and the logarithm of their ratio, exact at the ends. */
	if (angle->angle == 0) {
		angle->cosine = 32767;
		angle->sine = 0;
		angle->delta = -16384;
	} else if (angle->angle == OPUS_CELT_ANGLE_FULL) {
		angle->cosine = 0;
		angle->sine = 32767;
		angle->delta = 16384;
	} else {
		angle->cosine = opus_celt_cosine(angle->angle);
		angle->sine = opus_celt_cosine(OPUS_CELT_ANGLE_FULL - angle->angle);
		angle->delta = opus_celt_product(128 * ((int32_t)bins - 1), opus_celt_log_ratio(angle->sine, angle->cosine));
	}
}

/*
 * Reads an angle's step, with the distribution of its case: stereo of more
 * than two bins favours the mid; several blocks or a pair are uniform; the
 * split of one block is a triangle.
 *
 * Procedure referenced: RFC 6716 section 4.3.4.4 and Appendix A
 */
static void
opus_celt_read_angle_step(
	struct media_opus_celt_bands *bands,
	unsigned bins,
	unsigned blocks,
	int stereo,
	int32_t steps,
	struct opus_celt_angle *angle)
{
	uint32_t total;
	uint32_t place;
	uint32_t low;
	uint32_t high;
	uint32_t half;
	uint32_t step;
	uint32_t count;

	/* Takes the half of the steps and their count. */
	half = (uint32_t)steps / 2U;
	count = (uint32_t)steps;

	/* The distribution of the case. */
	if (stereo != 0 && bins > 2U) {
		/* The steps up to the half are three times as likely. */
		total = 3U * (half + 1U) + half;
		place = media_opus_range_find(bands->coder, total);
		if (place < 3U * (half + 1U)) {
			step = place / 3U;
			low = 3U * step;
			high = low + 3U;
		} else {
			step = half + 1U + (place - 3U * (half + 1U));
			low = place;
			high = place + 1U;
		}

		/* Takes the step's share of the range. */
		media_opus_range_take(bands->coder, low, high, total);
	} else if (blocks > 1U || stereo != 0) {
		step = media_opus_range_uniform(bands->coder, count + 1U);
	} else {
		/* A triangle with its peak at the half. */
		total = (half + 1U) * (half + 1U);
		place = media_opus_range_find(bands->coder, total);
		if (place < half * (half + 1U) / 2U) {
			step = (opus_celt_square_root(8U * place + 1U) - 1U) >> 1;
			low = step * (step + 1U) / 2U;
			high = low + step + 1U;
		} else {
			step = (2U * (count + 1U) - opus_celt_square_root(8U * (total - place - 1U) + 1U)) >> 1;
			low = total - (count + 1U - step) * (count + 2U - step) / 2U;
			high = low + count + 1U - step;
		}

		/* Takes the step's share of the range. */
		media_opus_range_take(bands->coder, low, high, total);
	}

	/* Turns the step into the angle. */
	angle->angle = (int32_t)(step * (uint32_t)OPUS_CELT_ANGLE_FULL / count);
}

/*
 * Shares the bits left after an angle between the two halves, by the angle's log ratio.
 *
 * Procedure referenced: RFC 6716 section 4.3.4.4 and Appendix A
 */
static void
opus_celt_shares(
	int32_t bits,
	int32_t delta,
	int32_t *mid,
	int32_t *side)
{
	int32_t share;

	/* Takes half of what the angle's ratio leaves. */
	share = opus_celt_truncate(bits - delta, 2);

	/* The mid takes at most all the bits and at least none. */
	if (share > bits)
		share = bits;

	/* The mid takes at least nothing. */
	if (share < 0)
		share = 0;

	/* The side takes the rest. */
	*mid = share;
	*side = bits - share;
}

/*
 * Decodes a unit vector of bins in blocks short blocks, scaled by gain: with
 * a codebook, or by splitting it when its bits exceed the largest codebook.
 * source is what to fill the vector from without pulses (NULL for noise).
 *
 * Procedure referenced: RFC 6716 section 4.3.4.4 and Appendix A
 */
static unsigned
opus_celt_decode_vector(
	struct media_opus_celt_bands *bands,
	float *out,
	const float *source,
	unsigned bins,
	int32_t bits,
	unsigned blocks,
	int lm,
	float gain,
	unsigned fill)
{
	unsigned mask;

	/* A vector splits while its bits are past its largest codebook's by more than the margin. */
	if (lm != -1 &&
	    bins > 2U &&
	    bits > (int32_t)opus_celt_costs[bins][opus_celt_largest[bins]] + OPUS_CELT_SPLIT_MARGIN) {
		mask = opus_celt_decode_split(bands, out, source, bins, bits, blocks, lm, gain, fill);
		return mask;
	}

	/* A vector with few enough bits is read at once. */
	mask = opus_celt_decode_leaf(bands, out, source, bins, bits, blocks, gain, fill);
	return mask;
}

/*
 * Decodes a vector as two halves: the angle between them, then the half with
 * more bits first, so that what it leaves over goes to the other.
 *
 * Procedure referenced: RFC 6716 section 4.3.4.4 and Appendix A
 */
static unsigned
opus_celt_decode_split(
	struct media_opus_celt_bands *bands,
	float *out,
	const float *source,
	unsigned bins,
	int32_t bits,
	unsigned blocks,
	int lm,
	float gain,
	unsigned fill)
{
	struct opus_celt_angle angle;
	const float *side_source;
	float mid_gain;
	float side_gain;
	int32_t mid_bits;
	int32_t side_bits;
	int32_t before;
	int32_t left;
	int32_t delta;
	unsigned half;
	unsigned half_blocks;
	unsigned mid_fill;
	unsigned side_fill;
	unsigned mid_mask;
	unsigned side_mask;
	unsigned shift;

	/* Each half has half of the bins and blocks, and one size less. */
	half = bins / 2U;
	half_blocks = (blocks + 1U) / 2U;
	lm--;

	/* A vector of one block shares its one block bit; more blocks split between the halves. */
	mid_fill = fill & 1U;
	side_fill = fill & 1U;
	if (blocks > 1U) {
		mid_fill = fill & ((1U << half_blocks) - 1U);
		side_fill = (fill >> half_blocks) & ((1U << half_blocks) - 1U);
	}

	/* The angle, and the bits it took. */
	opus_celt_read_angle(bands, half, lm, blocks, 0, bits, &angle);
	bits -= angle.used;
	bands->rest -= angle.used;

	/* A half without energy is not filled. */
	if (angle.angle == OPUS_CELT_ANGLE_FULL)
		mid_fill = 0;

	/* A second half without energy is not filled either. */
	if (angle.angle == 0)
		side_fill = 0;

	/* Short blocks lean the share toward the quieter half. */
	delta = angle.delta;
	if (blocks > 1U &&
	    angle.angle != 0 &&
	    angle.angle != OPUS_CELT_ANGLE_FULL) {
		if (angle.angle > 8192) {
			delta -= opus_celt_shift(delta, (unsigned)(4 - lm));
		} else {
			delta += opus_celt_shift(OPUS_CELT_ONE * (int32_t)half, (unsigned)(5 - lm));
			if (delta > 0)
				delta = 0;
		}
	}

	/* The two halves' bits. */
	opus_celt_shares(bits, delta, &mid_bits, &side_bits);

	/* The halves' gains and what they fill from. */
	mid_gain = gain * (float)angle.cosine / 32768.0f;
	side_gain = gain * (float)angle.sine / 32768.0f;
	side_source = NULL;
	if (source != NULL)
		side_source = source + half;

	/* The half with more bits goes first; what it left over goes to the other. */
	if (mid_bits >= side_bits) {
		before = bands->rest;
		mid_mask = opus_celt_decode_vector(bands, out, source, half, mid_bits, half_blocks, lm, mid_gain, mid_fill);
		left = mid_bits - (before - bands->rest);
		if (left > OPUS_CELT_SPARE && angle.angle != 0)
			side_bits += left - OPUS_CELT_SPARE;

		/* Reads the second half with what it has now. */
		side_mask = opus_celt_decode_vector(bands, out + half, side_source, half, side_bits, half_blocks, lm, side_gain, side_fill);
	} else {
		before = bands->rest;
		side_mask = opus_celt_decode_vector(bands, out + half, side_source, half, side_bits, half_blocks, lm, side_gain, side_fill);
		left = side_bits - (before - bands->rest);
		if (left > OPUS_CELT_SPARE && angle.angle != OPUS_CELT_ANGLE_FULL)
			mid_bits += left - OPUS_CELT_SPARE;

		/* Reads the first half with what it has now. */
		mid_mask = opus_celt_decode_vector(bands, out, source, half, mid_bits, half_blocks, lm, mid_gain, mid_fill);
	}

	/* The second half's blocks follow the first's, or share the one block. */
	shift = 0;
	if (blocks > 1U)
		shift = blocks / 2U;

	/* Reports the blocks of both halves that have pulses. */
	return mid_mask | (side_mask << shift);
}

/*
 * Decodes a vector without a split: the code nearest the bits, as far as the
 * frame has them, then its pulses, or fills it when it gets none.
 *
 * Procedure referenced: RFC 6716 section 4.3.4.1 and Appendix A
 */
static unsigned
opus_celt_decode_leaf(
	struct media_opus_celt_bands *bands,
	float *out,
	const float *source,
	unsigned bins,
	int32_t bits,
	unsigned blocks,
	float gain,
	unsigned fill)
{
	const unsigned short *cost;
	unsigned code;
	unsigned largest;
	unsigned low;
	unsigned high;
	unsigned pulses;
	unsigned mask;

	/* Takes the costs of this size's codes. */
	cost = opus_celt_costs[bins];
	largest = opus_celt_largest[bins];

	/* The last code cheaper than the bits, or the next when it is nearer. */
	code = 0;
	if (bits > 0) {
		low = 0;
		while (low < largest && (int32_t)cost[low + 1U] < bits)
			low++;

		/* Starts from the last code cheaper than the bits. */
		code = low;
		if (low < largest) {
			high = low + 1U;
			if (bits - (int32_t)cost[low] > (int32_t)cost[high] - bits)
				code = high;
		}
	}

	/* A code the frame cannot pay for gives way to smaller ones. */
	bands->rest -= (int32_t)cost[code];
	while (bands->rest < 0 && code > 0U) {
		bands->rest += (int32_t)cost[code];
		code--;
		bands->rest -= (int32_t)cost[code];
	}

	/* A vector with pulses is its codeword, one without is filled. */
	if (code > 0U) {
		pulses = opus_celt_pulse_count(code);
		mask = opus_celt_decode_codeword(bands, out, bins, pulses, blocks, gain);
		return mask;
	}

	/* A vector without pulses is filled. */
	mask = opus_celt_fill(bands, out, source, bins, blocks, gain, fill);
	return mask;
}

/*
 * Reads a vector of pulses, makes it a unit vector scaled by gain, rotates it
 * back, and gives the blocks that have pulses.
 *
 * Procedure referenced: RFC 6716 sections 4.3.4.2 and 4.3.4.3 and Appendix A
 */
static unsigned
opus_celt_decode_codeword(
	struct media_opus_celt_bands *bands,
	float *out,
	unsigned bins,
	unsigned pulses,
	unsigned blocks,
	float gain)
{
	unsigned mask;
	unsigned block;
	unsigned length;
	unsigned index;

	/* Reads the pulses of each bin. */
	opus_celt_read_pulses(bands, bins, pulses);

	/* The pulses as numbers of the vector. */
	for (index = 0; index < bins; index++)
		out[index] = (float)bands->pulses[index];

	/* Gives the vector the length of the gain. */
	opus_celt_scale(out, bins, gain);

	/* The rotation that spreads the pulses is undone. */
	opus_celt_spread(out, bins, pulses, blocks, bands->frame->spread);

	/* One block is filled when the vector has pulses at all. */
	if (blocks <= 1U)
		return 1U;

	/* Otherwise each block that has a pulse. */
	mask = 0;
	length = bins / blocks;
	for (block = 0; block < blocks; block++) {
		for (index = 0; index < length; index++) {
			if (bands->pulses[block * length + index] != 0)
				mask |= 1U << block;
		}
	}

	/* Reports the blocks that have pulses. */
	return mask;
}

/*
 * Reads the codeword of pulses in bins and turns it into the signed pulses of
 * each bin, in bands->pulses.
 *
 * Procedure referenced: RFC 6716 section 4.3.4.2
 */
static void
opus_celt_read_pulses(
	struct media_opus_celt_bands *bands,
	unsigned bins,
	unsigned pulses)
{
	uint32_t index;
	uint32_t total;
	uint64_t part;
	int32_t value;
	unsigned before;
	unsigned left;
	unsigned at;
	int negative;

	/* Reads the codeword among all of this size. */
	total = opus_celt_count(bins, pulses);
	index = media_opus_range_uniform(bands->coder, total);

	/* Each bin takes its sign, then its pulses from those left. */
	left = pulses;
	for (at = 0; at < bins; at++) {
		part = (uint64_t)opus_celt_count(bins - at - 1U, left) + opus_celt_count(bins - at, left);
		part /= 2U;

		/* The upper half of the codewords has a negative value. */
		negative = 0;
		if ((uint64_t)index >= part) {
			negative = 1;
			index -= (uint32_t)part;
		}

		/* The pulses this bin takes: as many as leave the index within reach. */
		before = left;
		part -= opus_celt_count(bins - at - 1U, left);
		while (part > (uint64_t)index) {
			left--;
			part -= opus_celt_count(bins - at - 1U, left);
		}

		/* The bin's value, with its sign. */
		value = (int32_t)(before - left);
		if (negative != 0)
			value = -value;

		/* Gives the bin its value and keeps what is left of the index. */
		bands->pulses[at] = value;
		index -= (uint32_t)part;
	}
}

/*
 * Fills a vector that got no pulses: with noise, or with a lower band and a
 * little noise, and gives the blocks that it fills.
 *
 * Procedure referenced: RFC 6716 section 4.3.4 and Appendix A
 */
static unsigned
opus_celt_fill(
	struct media_opus_celt_bands *bands,
	float *out,
	const float *source,
	unsigned bins,
	unsigned blocks,
	float gain,
	unsigned fill)
{
	uint32_t seed;
	int32_t noise;
	unsigned index;

	/* Only the blocks the vector has. */
	fill &= (1U << blocks) - 1U;
	if (fill == 0U) {
		memset(out, 0, bins * sizeof(out[0]));
		return 0;
	}

	/* With nothing to fold from, the blocks get noise. */
	if (source == NULL) {
		/* Noise: the top 12 bits of the generator, as a signed number. */
		for (index = 0; index < bins; index++) {
			seed = opus_celt_noise(bands);
			noise = (int32_t)(seed >> 20);
			if (noise >= 2048)
				noise -= 4096;

			/* Keeps the noise in the bin. */
			out[index] = (float)noise;
		}

		/* Every block has noise now. */
		fill = (1U << blocks) - 1U;
	} else {
		/* The lower band, with noise about 48 dB below it. */
		for (index = 0; index < bins; index++) {
			seed = opus_celt_noise(bands);
			if ((seed & 0x8000U) != 0U) {
				out[index] = source[index] + OPUS_CELT_FOLD_NOISE;
			} else {
				out[index] = source[index] - OPUS_CELT_FOLD_NOISE;
			}
		}
	}

	/* Gives the filled vector the length of the gain. */
	opus_celt_scale(out, bins, gain);

	/* Reports the blocks that are filled. */
	return fill;
}

/* Scales a vector to the length gain. */
static void
opus_celt_scale(
	float *vector,
	unsigned bins,
	float gain)
{
	float energy;
	float scale;
	unsigned index;

	/* The vector's energy, never zero. */
	energy = 1.0e-15f;
	for (index = 0; index < bins; index++)
		energy += vector[index] * vector[index];

	/* Every bin times the gain over the length. */
	scale = (float)(sqrt((double)energy));
	scale = gain / scale;
	for (index = 0; index < bins; index++)
		vector[index] *= scale;
}

/*
 * Undoes the spreading of a codeword: a chain of rotations of neighbouring
 * bins within each block, and first a wider one for long blocks.
 *
 * Procedure referenced: RFC 6716 section 4.3.4.3 and Appendix A
 */
static void
opus_celt_spread(
	float *vector,
	unsigned bins,
	unsigned pulses,
	unsigned blocks,
	unsigned spread)
{
	static const unsigned factors[3] = { 15U, 10U, 5U };
	double gain;
	double angle;
	float cosine;
	float sine;
	float wide_cosine;
	float wide_sine;
	unsigned length;
	unsigned stride;
	unsigned block;

	/* A codeword with enough pulses, or a frame without spreading, is left alone. */
	if (spread == 0U || 2U * pulses >= bins)
		return;

	/* The angle, the smaller the more pulses fill the vector. */
	gain = (double)bins / (double)(bins + factors[spread - 1U] * pulses);
	angle = OPUS_CELT_PI * gain * gain / 4.0;
	cosine = (float)cos(angle);
	sine = (float)sin(angle);
	wide_cosine = (float)cos(OPUS_CELT_PI / 2.0 - angle);
	wide_sine = (float)sin(OPUS_CELT_PI / 2.0 - angle);

	/* A long block is also rotated at about the root of its length. */
	stride = 0;
	if (bins >= 8U * blocks) {
		stride = 1U;
		while ((stride * stride + stride) * blocks + (blocks >> 2) < bins)
			stride++;
	}

	/* Each short block is rotated by itself. */
	length = bins / blocks;
	for (block = 0; block < blocks; block++) {
		if (stride != 0U)
			opus_celt_rotate(vector + block * length, length, wide_cosine, wide_sine, stride);

		/* Rotates the block's neighbouring bins. */
		opus_celt_rotate(vector + block * length, length, cosine, sine, 1U);
	}
}

/* Rotates each pair of numbers stride apart, forward and then back. */
static void
opus_celt_rotate(
	float *vector,
	unsigned bins,
	float cosine,
	float sine,
	unsigned stride)
{
	float first;
	float second;
	unsigned index;

	/* Numbers that have no partner stay. */
	if (bins <= stride)
		return;

	/* Forward from the start. */
	for (index = 0; index < bins - stride; index++) {
		first = vector[index];
		second = vector[index + stride];
		vector[index] = cosine * first - sine * second;
		vector[index + stride] = sine * first + cosine * second;
	}

	/* Back from two strides before the end. */
	if (bins <= 2U * stride)
		return;

	/* Rotates the pairs back toward the start. */
	for (index = bins - 2U * stride; index > 0U; index--) {
		first = vector[index - 1U];
		second = vector[index - 1U + stride];
		vector[index - 1U] = cosine * first - sine * second;
		vector[index - 1U + stride] = sine * first + cosine * second;
	}
}

/* Reads a band of one bin: a sign bit when there is room for it. */
static void
opus_celt_decode_single(
	struct media_opus_celt_bands *bands,
	float *out,
	float *norm)
{
	uint32_t negative;
	float value;

	/* A band without a sign bit is positive. */
	value = 1.0f;

	/* A sign bit, when the frame can pay for it. */
	if (bands->rest >= OPUS_CELT_ONE) {
		negative = media_opus_range_raw(bands->coder, 1);
		bands->rest -= OPUS_CELT_ONE;
		if (negative != 0U)
			value = -1.0f;
	}

	/* The band's one bin is the sign. */
	out[0] = value;

	/* The copy for folding, of a band one bin wide, is the value itself. */
	if (norm != NULL)
		norm[0] = value;
}

/*
 * Decodes one channel's band.  The time-frequency change of the band merges
 * or splits its short blocks with Haar steps before the vector is decoded and
 * after, and more than one block is put side by side for the decoding.  norm,
 * when not NULL, gets the band for later folding.
 *
 * Procedure referenced: RFC 6716 sections 4.3.4 and 4.3.4.5 and Appendix A
 */
static unsigned
opus_celt_decode_mono(
	struct media_opus_celt_bands *bands,
	float *out,
	float *source,
	float *norm,
	unsigned bins,
	int32_t bits,
	unsigned fill,
	float gain)
{
	const struct media_opus_celt_frame *frame;
	float root;
	unsigned blocks;
	unsigned inner;
	unsigned merge;
	unsigned split;
	unsigned length;
	unsigned columns;
	unsigned level;
	unsigned index;
	unsigned mask;
	int change;
	int sequency;

	/* A band of one bin is only a sign. */
	if (bins == 1U) {
		opus_celt_decode_single(bands, out, norm);
		return 1U;
	}

	/* How far the band's short blocks merge, or split. */
	frame = bands->frame;
	blocks = bands->blocks;
	change = frame->tf[bands->band];
	merge = 0;
	split = 0;
	if (change > 0) {
		merge = (unsigned)change;
	} else if (change < 0) {
		length = bins / blocks;
		while (split < (unsigned)-change && (length & 1U) == 0U) {
			split++;
			length >>= 1;
		}
	}

	/* The blocks the vector is decoded in. */
	inner = (blocks >> merge) << split;

	/* The source goes to the inner shape, as the vector will have it. */
	if (source != NULL) {
		for (level = 0; level < merge; level++)
			opus_celt_haar(source, bins >> level, 1U << level);

		/* Takes the length of one short block. */
		length = bins / blocks;
		for (level = 0; level < split; level++)
			opus_celt_haar(source, length >> level, blocks << level);
	}

	/* The blocks to fill, in that shape. */
	fill = opus_celt_inner_fill(fill, blocks, inner, merge);

	/* Several blocks lie side by side; a frame of one block in sequency order. */
	columns = blocks;
	if (inner > columns)
		columns = inner;

	/* A frame of one block is put in the order of its sequency. */
	sequency = 0;
	if (blocks == 1U)
		sequency = 1;

	/* Puts the source's blocks side by side. */
	if (inner > 1U && source != NULL)
		opus_celt_to_blocks(source, bands->scratch, bins, columns, sequency);

	/* Decodes the vector. */
	mask = opus_celt_decode_vector(bands, out, source, bins, bits, inner, (int)frame->shift, gain, fill);

	/* The vector goes back to the entry's shape. */
	if (inner > 1U)
		opus_celt_from_blocks(out, bands->scratch, bins, columns, sequency);

	/* Undoes the merging steps. */
	for (level = 0; level < merge; level++)
		opus_celt_haar(out, bins >> level, 1U << level);

	/* Takes the length of one short block. */
	length = bins / blocks;
	for (level = split; level > 0U; level--)
		opus_celt_haar(out, length >> (level - 1U), blocks << (level - 1U));

	/* Gives the mask in the entry's blocks. */
	mask = opus_celt_entry_mask(mask, blocks, inner, merge, split);

	/* The band for folding has the energy of one per bin. */
	if (norm != NULL) {
		root = (float)sqrt((double)bins);
		for (index = 0; index < bins; index++)
			norm[index] = out[index] * root;
	}

	/* Reports the blocks that have pulses. */
	return mask;
}

/*
 * Replaces each pair of rows of each column by their sum and difference over the root of 2.
 *
 * Procedure referenced: RFC 6716 section 4.3.4.5 and Appendix A
 */
static void
opus_celt_haar(
	float *vector,
	unsigned rows,
	unsigned columns)
{
	float first;
	float second;
	unsigned column;
	unsigned row;

	/* Column by column, pair of rows by pair of rows. */
	for (column = 0; column < columns; column++) {
		for (row = 0; row + 1U < rows; row += 2U) {
			first = vector[columns * row + column];
			second = vector[columns * (row + 1U) + column];
			vector[columns * row + column] = (first + second) * OPUS_CELT_HALF_ROOT;
			vector[columns * (row + 1U) + column] = (first - second) * OPUS_CELT_HALF_ROOT;
		}
	}
}

/*
 * Puts each column of the interleaved vector in a run of its own, the runs in
 * sequency order when sequency is set.
 *
 * Procedure referenced: RFC 6716 section 4.3.4.5 and Appendix A
 */
static void
opus_celt_to_blocks(
	float *vector,
	float *scratch,
	unsigned bins,
	unsigned columns,
	int sequency)
{
	unsigned column;
	unsigned place;
	unsigned rows;
	unsigned row;

	/* Takes the number of rows of each column. */
	rows = bins / columns;

	/* Each column to the run of its place. */
	for (column = 0; column < columns; column++) {
		place = column;
		if (sequency != 0)
			place = opus_celt_orders[columns - 2U + column];

		/* Copies the column's rows into its run. */
		for (row = 0; row < rows; row++)
			scratch[place * rows + row] = vector[column + columns * row];
	}

	/* The runs take the vector's place. */
	memcpy(vector, scratch, bins * sizeof(vector[0]));
}

/* Undoes opus_celt_to_blocks. */
static void
opus_celt_from_blocks(
	float *vector,
	float *scratch,
	unsigned bins,
	unsigned columns,
	int sequency)
{
	unsigned column;
	unsigned place;
	unsigned rows;
	unsigned row;

	/* Takes the number of rows of each column. */
	rows = bins / columns;

	/* Each column back from the run of its place. */
	for (column = 0; column < columns; column++) {
		place = column;
		if (sequency != 0)
			place = opus_celt_orders[columns - 2U + column];

		/* Copies the run back into its column. */
		for (row = 0; row < rows; row++)
			scratch[column + columns * row] = vector[place * rows + row];
	}

	/* The columns take the vector's place. */
	memcpy(vector, scratch, bins * sizeof(vector[0]));
}

/*
 * Gives the blocks to fill in the inner shape, from those of the entry.
 *
 * Procedure referenced: RFC 6716 section 4.3.4.5 and Appendix A
 */
static unsigned
opus_celt_inner_fill(
	unsigned fill,
	unsigned blocks,
	unsigned inner,
	unsigned merge)
{
	unsigned group;
	unsigned result;
	unsigned block;

	/* The same shape keeps the blocks. */
	if (inner == blocks)
		return fill;

	/* A merged block is filled when any of its parts is; a split block's parts as the block. */
	result = 0;
	group = (1U << (1U << merge)) - 1U;
	for (block = 0; block < inner; block++) {
		if (merge != 0U) {
			if (((fill >> (block << merge)) & group) != 0U)
				result |= 1U << block;
		} else {
			if ((fill & (1U << (block % blocks))) != 0U)
				result |= 1U << block;
		}
	}

	/* Reports the blocks to fill. */
	return result;
}

/*
 * Gives the entry's blocks that have pulses, from those of the inner shape.
 *
 * Procedure referenced: RFC 6716 section 4.3.4.5 and Appendix A
 */
static unsigned
opus_celt_entry_mask(
	unsigned mask,
	unsigned blocks,
	unsigned inner,
	unsigned merge,
	unsigned split)
{
	unsigned result;
	unsigned block;
	unsigned part;

	/* The same shape keeps the mask. */
	if (merge == 0U && split == 0U)
		return mask;

	/* Starts with no block filled. */
	result = 0;

	/* A merged block's parts are all filled when it is; a split block when any of its parts is. */
	for (block = 0; block < blocks; block++) {
		if (merge != 0U) {
			if ((mask & (1U << (block >> merge))) != 0U)
				result |= 1U << block;
		} else {
			for (part = block; part < inner; part += blocks) {
				if ((mask & (1U << part)) != 0U)
					result |= 1U << block;
			}
		}
	}

	/* Reports the blocks that have pulses. */
	return result;
}

/*
 * Decodes a band of two channels together: each a single bin, or the angle
 * between their mid and side, a pair of bins or the two halves.
 *
 * Procedure referenced: RFC 6716 section 4.3.4.4 and Appendix A
 */
static unsigned
opus_celt_decode_stereo(
	struct media_opus_celt_bands *bands,
	unsigned at,
	float *source,
	unsigned bins,
	int32_t bits,
	unsigned fill)
{
	struct opus_celt_angle angle;
	float *second;
	unsigned mask;
	unsigned index;

	/* Two channels of one bin: a sign each. */
	if (bins == 1U) {
		opus_celt_decode_single(bands, bands->shape[0] + at, bands->norm[0] + at);
		opus_celt_decode_single(bands, bands->shape[1] + at, NULL);
		return 1U;
	}

	/* The angle between the mid and the side. */
	opus_celt_read_angle(bands, bins, (int)bands->frame->shift, bands->blocks, 1, bits, &angle);
	bits -= angle.used;

	/* A pair of bins has its own way to make the two channels. */
	if (bins == 2U) {
		mask = opus_celt_decode_pair(bands, at, source, bits, fill, &angle);
	} else {
		mask = opus_celt_decode_mid_side(bands, at, source, bins, bits, fill, &angle);
	}

	/* The flag that inverts the second channel. */
	if (angle.inversion != 0) {
		second = bands->shape[1] + at;
		for (index = 0; index < bins; index++)
			second[index] = -second[index];
	}

	/* Reports the blocks that have pulses. */
	return mask;
}

/*
 * Decodes a stereo band of two bins: one side is a codeword, the other is it
 * turned by a right angle, with a sign bit, and the angle mixes the two.
 *
 * Procedure referenced: RFC 6716 section 4.3.4.4 and Appendix A
 */
static unsigned
opus_celt_decode_pair(
	struct media_opus_celt_bands *bands,
	unsigned at,
	float *source,
	int32_t bits,
	unsigned fill,
	const struct opus_celt_angle *angle)
{
	float *primary;
	float *other;
	float *first;
	float *second;
	float cosine;
	float sine;
	float left;
	float right;
	float sign;
	uint32_t flipped;
	int32_t reserve;
	unsigned mask;
	unsigned index;

	/* A bit for the sign of the other side, unless one side has no energy. */
	reserve = 0;
	if (angle->angle != 0 && angle->angle != OPUS_CELT_ANGLE_FULL)
		reserve = OPUS_CELT_ONE;

	/* Takes the angle's bits and the sign's from what is left. */
	bands->rest -= angle->used + reserve;

	/* The side with more energy is the codeword. */
	first = bands->shape[0] + at;
	second = bands->shape[1] + at;
	primary = first;
	other = second;
	if (angle->angle > 8192) {
		primary = second;
		other = first;
	}

	/* The turned side is not inverted unless the bit says so. */
	sign = 1.0f;

	/* The sign of the turned side. */
	if (reserve != 0) {
		flipped = media_opus_range_raw(bands->coder, 1);
		if (flipped != 0U)
			sign = -1.0f;
	}

	/* The codeword, and the other side turned from it by a right angle. */
	mask = opus_celt_decode_mono(bands, primary, source, bands->norm[0] + at, 2U, bits - reserve, fill, 1.0f);
	other[0] = -sign * primary[1];
	other[1] = sign * primary[0];

	/* The mid and the side mixed into the two channels. */
	cosine = (float)angle->cosine / 32768.0f;
	sine = (float)angle->sine / 32768.0f;
	for (index = 0; index < 2U; index++) {
		left = first[index];
		right = second[index];
		first[index] = cosine * left - sine * right;
		second[index] = cosine * left + sine * right;
	}

	/* Reports the blocks that have pulses. */
	return mask;
}

/*
 * Decodes a stereo band of more bins as its mid, folded like a mono band, and
 * its side, which is only codewords and noise, then makes the two channels.
 *
 * Procedure referenced: RFC 6716 section 4.3.4.4 and Appendix A
 */
static unsigned
opus_celt_decode_mid_side(
	struct media_opus_celt_bands *bands,
	unsigned at,
	float *source,
	unsigned bins,
	int32_t bits,
	unsigned fill,
	const struct opus_celt_angle *angle)
{
	float *first;
	float *second;
	float side_gain;
	int32_t mid_bits;
	int32_t side_bits;
	int32_t before;
	int32_t left;
	unsigned mid_fill;
	unsigned mid_mask;
	unsigned side_mask;

	/* The angle's bits are spent. */
	bands->rest -= angle->used;

	/* A mid without energy is not filled; the side is never filled. */
	mid_fill = fill;
	if (angle->angle == OPUS_CELT_ANGLE_FULL)
		mid_fill = 0;

	/* Shares the bits between the mid and the side. */
	opus_celt_shares(bits, angle->delta, &mid_bits, &side_bits);
	first = bands->shape[0] + at;
	second = bands->shape[1] + at;
	side_gain = (float)angle->sine / 32768.0f;

	/* The half with more bits goes first; what it left over goes to the other. */
	if (mid_bits >= side_bits) {
		before = bands->rest;
		mid_mask = opus_celt_decode_mono(bands, first, source, bands->norm[0] + at, bins, mid_bits, mid_fill, 1.0f);
		left = mid_bits - (before - bands->rest);
		if (left > OPUS_CELT_SPARE && angle->angle != 0)
			side_bits += left - OPUS_CELT_SPARE;

		/* Reads the side with what it has now. */
		side_mask = opus_celt_decode_mono(bands, second, NULL, NULL, bins, side_bits, 0U, side_gain);
	} else {
		before = bands->rest;
		side_mask = opus_celt_decode_mono(bands, second, NULL, NULL, bins, side_bits, 0U, side_gain);
		left = side_bits - (before - bands->rest);
		if (left > OPUS_CELT_SPARE && angle->angle != OPUS_CELT_ANGLE_FULL)
			mid_bits += left - OPUS_CELT_SPARE;

		/* Reads the mid with what it has now. */
		mid_mask = opus_celt_decode_mono(bands, first, source, bands->norm[0] + at, bins, mid_bits, mid_fill, 1.0f);
	}

	/* Makes the two channels out of the mid and the side. */
	opus_celt_merge(first, second, bins, (float)angle->cosine / 32768.0f);

	/* Reports the blocks that have pulses in either. */
	return mid_mask | side_mask;
}

/*
 * Makes the left and right channels from a unit mid (in first), times its
 * gain, and the side (in second), each scaled back to a unit vector.
 *
 * Procedure referenced: RFC 6716 section 4.3.4.4 and Appendix A
 */
static void
opus_celt_merge(
	float *first,
	float *second,
	unsigned bins,
	float mid_gain)
{
	float product;
	float side;
	float mid;
	float left_energy;
	float right_energy;
	float left_scale;
	float right_scale;
	unsigned index;

	/* The product of the mid and the side, and the side's energy. */
	product = 0.0f;
	side = 0.0f;
	for (index = 0; index < bins; index++) {
		product += first[index] * second[index];
		side += second[index] * second[index];
	}

	/* The two channels' energies before scaling. */
	product *= mid_gain;
	left_energy = mid_gain * mid_gain + side - 2.0f * product;
	right_energy = mid_gain * mid_gain + side + 2.0f * product;

	/* Channels too weak to tell apart are both the mid. */
	if (left_energy < OPUS_CELT_MERGE_LEAST || right_energy < OPUS_CELT_MERGE_LEAST) {
		memcpy(second, first, bins * sizeof(second[0]));
		return;
	}

	/* The scales that make each channel a unit vector. */
	left_scale = (float)sqrt((double)left_energy);
	left_scale = 1.0f / left_scale;
	right_scale = (float)sqrt((double)right_energy);
	right_scale = 1.0f / right_scale;

	/* Each bin's two channels. */
	for (index = 0; index < bins; index++) {
		mid = mid_gain * first[index];
		side = second[index];
		first[index] = (mid - side) * left_scale;
		second[index] = (mid + side) * right_scale;
	}
}
