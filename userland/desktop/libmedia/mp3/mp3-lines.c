/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The lines of a granule of MPEG audio Layer III: the Huffman coded big values
 * (pairs, with linbits and signs) and count1 region (quadruples of -1, 0, 1),
 * walked bit by bit through binary trees made from the tables; the
 * requantization, sign(v) |v|^(4/3) 2^(exponent/4) (ISO/IEC 11172-3
 * 2.4.3.4); and the middle/side and intensity stereo (ISO/IEC 11172-3
 * 2.4.3.4 and ISO/IEC 13818-3 2.4.3.2).
 */

#include "mp3-lines.h"
#include <errno.h>
#include <math.h>
#include <string.h>

/* The most bands a granule's channel is cut into: 13 short bands of three windows. */
#define MP3_BANDS_MAX		39U

/* pi, for the intensity positions of MPEG-1. */
#define MP3_PI			3.14159265358979323846

/* One scalefactor band in the order the lines are coded: its first line, width, window (-1 for long) and scalefactor. */
struct mp3_band {
	unsigned start;
	unsigned width;
	int window;
	unsigned index;
};

static void mp3_tree_add(struct mp3_math *math, unsigned *nodes, unsigned root, unsigned code, unsigned bits, unsigned symbol);
static unsigned mp3_tree_walk(const struct mp3_math *math, struct media_bits *bits, unsigned root);
static unsigned mp3_bands(const struct mp3_side *side, const struct mp3_header *header, struct mp3_band *bands);
static float mp3_scale(int quarters);
static void mp3_intensity(const struct mp3_header *header, const struct mp3_channel *right, unsigned position, double *left_part, double *right_part);

/*
 * Makes the decoding trees of the Huffman tables and the powers of the values.
 */
void
mp3_lines_prepare(
	struct mp3_math *math)
{
	const struct mp3_codebook *book;
	const struct mp3_code *code;
	unsigned nodes;
	unsigned number;
	unsigned x;
	unsigned y;
	unsigned i;

	/* No node is linked yet; node 0 is never a child, so 0 means unset. */
	memset(math->next, 0, sizeof(math->next));
	memset(math->root, 0, sizeof(math->root));
	nodes = 1U;

	/* A tree for each table of pairs, its leaves x * 16 + y. */
	for (number = 0U; number < MP3_CODEBOOKS; number++) {
		book = &mp3_codebooks[number];
		if (book->side == 0U)
			continue;

		/* One more node, the table's root. */
		math->root[number] = (int16_t)nodes;
		nodes++;
		for (x = 0U; x < book->side; x++) {
			for (y = 0U; y < book->side; y++) {
				code = &book->codes[x * book->side + y];
				mp3_tree_add(math, &nodes, (unsigned)math->root[number], code->code, code->bits, x * 16U + y);
			}
		}
	}

	/* A tree for each count1 table, its leaves the four bits v w x y. */
	for (number = 0U; number < 2U; number++) {
		math->quad_root[number] = (int16_t)nodes;
		nodes++;
		for (i = 0U; i < 16U; i++) {
			code = &mp3_quads[number][i];
			mp3_tree_add(math, &nodes, (unsigned)math->quad_root[number], code->code, code->bits, i);
		}
	}

	/* The fourth-thirds power of every value. */
	for (i = 0U; i < MP3_POWERS; i++)
		math->power[i] = (float)pow((double)i, 4.0 / 3.0);
}

/*
 * Reads one channel's Huffman coded lines up to the bit end: the big values'
 * pairs, then the count1 region's quadruples; the rest of the lines are zero
 * and the reader is left at end.  Returns 0, or EBADMSG for a table that does
 * not exist.
 */
int
mp3_lines_huffman(
	const struct mp3_math *math,
	struct media_bits *bits,
	size_t end,
	const struct mp3_side *side,
	int32_t *values,
	unsigned *filled)
{
	const struct mp3_select *select;
	int32_t pair[2];
	int32_t quad[4];
	unsigned big;
	unsigned i;
	unsigned j;
	unsigned region;
	unsigned symbol;
	uint32_t sign;
	uint32_t linbits;

	/* Every line starts at zero. */
	memset(values, 0, MP3_LINES * sizeof(*values));

	/* The big values, a pair at a time, each region with its table. */
	big = side->big_values * 2U;
	for (i = 0U; i < big; i += 2U) {
		region = 2U;
		if (i < side->region_end[0])
			region = 0U;
		else if (i < side->region_end[1])
			region = 1U;

		/* The region's table; a number the standard leaves unused is damage. */
		select = &mp3_table_select[side->table[region]];
		if (select->table < 0)
			return EBADMSG;

		/* Table 0 codes zeros in no bits; past the end nothing more is coded. */
		if (select->table == 0 || bits->position >= end)
			continue;

		/* One leaf holds both values of the pair. */
		symbol = mp3_tree_walk(math, bits, (unsigned)math->root[select->table]);
		pair[0] = (int32_t)(symbol >> 4);
		pair[1] = (int32_t)(symbol & 15U);

		/* A value of 15 takes linbits more, then each value that is not zero a sign. */
		for (j = 0U; j < 2U; j++) {
			if (pair[j] == 15 && select->linbits != 0U) {
				linbits = media_bits_read(bits, select->linbits);
				pair[j] += (int32_t)linbits;
			}

			/* A value that is not zero carries its sign. */
			if (pair[j] != 0) {
				sign = media_bits_read1(bits);
				if (sign != 0U)
					pair[j] = -pair[j];
			}

			/* The line's value. */
			values[i + j] = pair[j];
		}
	}

	/* The count1 region, quadruples until the end of the channel's bits. */
	while (i + 4U <= MP3_LINES && bits->position < end) {
		symbol = mp3_tree_walk(math, bits, (unsigned)math->quad_root[side->count1_table]);
		for (j = 0U; j < 4U; j++) {
			quad[j] = 0;
			if (((symbol >> (3U - j)) & 1U) == 0U)
				continue;

			/* The sign of a value that is not zero. */
			sign = media_bits_read1(bits);
			quad[j] = 1;
			if (sign != 0U)
				quad[j] = -1;
		}

		/* A last quadruple that runs past the end is stuffing. */
		if (bits->position > end)
			break;

		/* The four lines of the quadruple. */
		for (j = 0U; j < 4U; j++)
			values[i + j] = quad[j];

		/* The next quadruple. */
		i += 4U;
	}

	/* The next channel's bits start at the end of this one's. */
	if (end <= bits->count)
		bits->position = end;

	/* The lines that were coded. */
	*filled = i;

	/* Succeeded: the lines are read. */
	return 0;
}

/*
 * Requantizes a channel's values into its lines, band by band, by the global
 * gain, the subblock gains, the scalefactors and the preemphasis.
 */
void
mp3_lines_requantize(
	const struct mp3_math *math,
	const struct mp3_header *header,
	struct mp3_channel *channel,
	const int32_t *values)
{
	struct mp3_band bands[MP3_BANDS_MAX];
	const struct mp3_side *side;
	unsigned count;
	unsigned b;
	unsigned i;
	int quarters;
	int step;
	int raised;
	float scale;
	int32_t value;

	/* The channel's bands in coded order. */
	side = &channel->side;
	count = mp3_bands(side, header, bands);

	/* The scalefactor's step: half a power of two, or a whole one (two or four quarters). */
	step = 2;
	if (side->coarse)
		step = 4;

	/* Each band's lines scaled by its exponent. */
	for (b = 0U; b < count; b++) {
		quarters = (int)side->gain - 210;
		if (bands[b].window >= 0)
			quarters -= 8 * (int)side->subblock_gain[bands[b].window];

		/* The band's scalefactor, with the preemphasis on a long band. */
		raised = channel->scalefactor[bands[b].index];
		if (side->preflag && bands[b].window < 0)
			raised += mp3_pretab[bands[b].index];

		/* The scalefactor lowers the exponent by its steps. */
		quarters -= step * raised;
		scale = mp3_scale(quarters);
		for (i = bands[b].start; i < bands[b].start + bands[b].width; i++) {
			value = values[i];
			if (value >= 0)
				channel->lines[i] = math->power[value] * scale;
			else
				channel->lines[i] = -math->power[-value] * scale;
		}
	}
}

/*
 * Applies the stereo tools to a granule's two channels: intensity stereo in the
 * bands above the right channel's last non-zero ones, middle/side elsewhere.
 */
void
mp3_lines_stereo(
	const struct mp3_header *header,
	struct mp3_channel *left,
	struct mp3_channel *right,
	const int32_t *right_values)
{
	struct mp3_band bands[MP3_BANDS_MAX];
	unsigned char intense[MP3_BANDS_MAX];
	int alive_long;
	int alive_short[3];
	unsigned count;
	unsigned b;
	unsigned n;
	unsigned i;
	unsigned k;
	unsigned position;
	unsigned refused;
	int window;
	int top;
	double left_part;
	double right_part;
	double middle;
	double side_value;
	double half;

	/* Nothing to do for a plain stereo frame. */
	if (!header->mid_side && !header->intensity)
		return;

	/* The bands are the right channel's. */
	count = mp3_bands(&right->side, header, bands);

	/*
	 * Intensity bands: from the top, per window, while the right channel is
	 * zero; a long band counts only while no short window has been seen.
	 */
	memset(intense, 0, sizeof(intense));
	alive_long = 1;
	alive_short[0] = 1;
	alive_short[1] = 1;
	alive_short[2] = 1;
	for (n = count; header->intensity && n != 0U; n--) {
		b = n - 1U;
		window = bands[b].window;
		for (i = bands[b].start; i < bands[b].start + bands[b].width; i++) {
			if (right_values[i] == 0)
				continue;

			/* A short window with a value ends its intensity run. */
			if (window >= 0)
				alive_short[window] = 0;

			/* Any value ends the long run; the rest of the band is not looked at. */
			alive_long = 0;
			break;
		}

		/* A long band is not intensity once any window has had a value. */
		if (window < 0 &&
		    (!alive_short[0] || !alive_short[1] || !alive_short[2]))
			alive_long = 0;

		/* A long band above every value is intensity. */
		if (window < 0 && alive_long)
			intense[b] = 1;

		/* So is a window's band above that window's values. */
		if (window >= 0 && alive_short[window])
			intense[b] = 1;
	}

	/* Each band: by its intensity position, or middle and side. */
	half = sqrt(0.5);
	for (b = 0U; b < count; b++) {
		/* The last band uses the position of the band before (the last has no scalefactor). */
		top = 0;
		if (bands[b].start + bands[b].width == MP3_LINES)
			top = 1;

		/* The last short bands of the three windows are those last three entries. */
		if (bands[b].window >= 0 && bands[b].index + 2U >= bands[count - 1U].index)
			top = 1;

		/* The band's position, or that of the band before for the last. */
		k = bands[b].index;
		if (top && bands[b].window >= 0)
			k -= 3U;
		else if (top)
			k -= 1U;

		/* The position the right channel's scalefactor gives. */
		position = right->scalefactor[k];

		/*
		 * A position that is not allowed means no intensity here: the value MPEG-1
		 * names is 7, and 9 has no ratio (tan of 135 degrees is -1); the low rates
		 * name the largest value of each scalefactor length.
		 */
		refused = 0U;
		if (position == right->refused[k])
			refused = 1U;
		else if (!header->low_rate && position == 9U)
			refused = 1U;

		/* An intensity band: both sides made of the left channel's line. */
		if (intense[b] && !refused) {
			mp3_intensity(header, right, position, &left_part, &right_part);
			for (i = bands[b].start; i < bands[b].start + bands[b].width; i++) {
				right->lines[i] = (float)(left->lines[i] * right_part);
				left->lines[i] = (float)(left->lines[i] * left_part);
			}

			/* A plain band stays as it is. */
			continue;
		}

		/* A middle and side band. */
		if (!header->mid_side)
			continue;

		/* Middle plus and minus side, each scaled by the square root of a half. */
		for (i = bands[b].start; i < bands[b].start + bands[b].width; i++) {
			middle = left->lines[i];
			side_value = right->lines[i];
			left->lines[i] = (float)((middle + side_value) * half);
			right->lines[i] = (float)((middle - side_value) * half);
		}
	}

	/* Either channel may now be non-zero as far as the other was. */
	if (left->filled < right->filled)
		left->filled = right->filled;

	/* Both channels are non-zero as far as the further one. */
	right->filled = left->filled;
}

/* Adds one code to a decoding tree, making the nodes on its path. */
static void
mp3_tree_add(
	struct mp3_math *math,
	unsigned *nodes,
	unsigned root,
	unsigned code,
	unsigned bits,
	unsigned symbol)
{
	unsigned node;
	unsigned bit;
	unsigned n;

	/* Down the path, the first bit first. */
	node = root;
	for (n = bits; n > 1U; n--) {
		bit = (code >> (n - 1U)) & 1U;
		if (math->next[node][bit] == 0) {
			math->next[node][bit] = (int16_t)*nodes;
			(*nodes)++;
		}

		/* Down to the node of that bit. */
		node = (unsigned)math->next[node][bit];
	}

	/* The last bit holds the leaf. */
	math->next[node][code & 1U] = (int16_t)(-(int)symbol - 1);
}

/* Walks a tree bit by bit to a leaf; the codes are complete, so every run of bits reaches one. */
static unsigned
mp3_tree_walk(
	const struct mp3_math *math,
	struct media_bits *bits,
	unsigned root)
{
	int node;
	uint32_t bit;

	/* A node for each bit until a leaf. */
	node = (int)root;
	do {
		bit = media_bits_read1(bits);
		node = math->next[node][bit];
	} while (node > 0);

	/* The leaf's symbol. */
	return (unsigned)(-node - 1);
}

/* Lists a channel's bands in the order its lines were coded; returns how many. */
static unsigned
mp3_bands(
	const struct mp3_side *side,
	const struct mp3_header *header,
	struct mp3_band *bands)
{
	const uint16_t *long_ends;
	const uint16_t *short_ends;
	unsigned count;
	unsigned longs;
	unsigned first;
	unsigned band;
	unsigned window;
	unsigned width;

	/* A long block: the 22 long bands. */
	long_ends = mp3_band_long[header->row];
	short_ends = mp3_band_short[header->row];
	count = 0U;
	if (side->block_type != 2U) {
		for (band = 0U; band < 22U; band++) {
			bands[count].start = long_ends[band];
			bands[count].width = (unsigned)(long_ends[band + 1U] - long_ends[band]);
			bands[count].window = -1;
			bands[count].index = band;
			count++;
		}

		/* The long bands are all. */
		return count;
	}

	/* A mixed block starts with the first long bands (8, or 6 at the low rates). */
	first = 0U;
	if (side->mixed) {
		longs = 8U;
		if (header->low_rate)
			longs = 6U;

		/* The long bands of the mixed block's lower part. */
		for (band = 0U; band < longs; band++) {
			bands[count].start = long_ends[band];
			bands[count].width = (unsigned)(long_ends[band + 1U] - long_ends[band]);
			bands[count].window = -1;
			bands[count].index = count;
			count++;
		}

		/* The short bands start above them. */
		first = 3U;
	}

	/* Then the short bands, each window of a band together. */
	for (band = first; band < 13U; band++) {
		width = (unsigned)(short_ends[band + 1U] - short_ends[band]);
		for (window = 0U; window < 3U; window++) {
			bands[count].start = 3U * short_ends[band] + window * width;
			bands[count].width = width;
			bands[count].window = (int)window;
			bands[count].index = count;
			count++;
		}
	}

	/* The count of bands. */
	return count;
}

/* Gives 2^(quarters/4). */
static float
mp3_scale(
	int quarters)
{
	static const float fourths[4] = {
		1.0f, 1.18920711500272106672f, 1.41421356237309504880f, 1.68179283050742908606f
	};
	int whole;
	float scale;

	/* The whole power of two below, and the fourth left over. */
	whole = (quarters + 1024) / 4 - 256;
	scale = ldexpf(fourths[quarters - whole * 4], whole);

	/* The factor. */
	return scale;
}

/* Gives the parts of an intensity position that go to each side. */
static void
mp3_intensity(
	const struct mp3_header *header,
	const struct mp3_channel *right,
	unsigned position,
	double *left_part,
	double *right_part)
{
	double ratio;
	double base;

	/* The low rates: powers of 2^-1/4 or 2^-1/2, by the scalefactor code's lowest bit. */
	if (header->low_rate) {
		base = pow(2.0, -0.25);
		if ((right->side.scalefactor_code & 1U) != 0U)
			base = pow(2.0, -0.5);

		/* Position 0 is the same on both sides. */
		*left_part = 1.0;
		*right_part = 1.0;
		if (position == 0U)
			return;

		/* An odd position lowers the left, an even one the right. */
		if ((position & 1U) != 0U)
			*left_part = pow(base, (double)((position + 1U) / 2U));
		else
			*right_part = pow(base, (double)(position / 2U));

		/* The low rates' parts are set. */
		return;
	}

	/* MPEG-1: the tangent of position times 15 degrees; position 6 is all on the left. */
	if (position == 6U) {
		*left_part = 1.0;
		*right_part = 0.0;
		return;
	}

	/* The tangent splits the line between the two sides. */
	ratio = tan((double)position * MP3_PI / 12.0);
	*left_part = ratio / (1.0 + ratio);
	*right_part = 1.0 / (1.0 + ratio);
}
