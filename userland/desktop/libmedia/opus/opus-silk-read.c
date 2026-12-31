/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The reading of the SILK layer of one Opus frame (RFC 6716 4.2): the header
 * bits, the LBRR frames, which are read and dropped, and the regular frames
 * with their stereo weights, gains, LSFs, pitch lags, LTP filters and
 * excitation.  Everything a frame's synthesis needs comes out as numbers, so
 * the reading does not depend on the synthesis.  Damaged bytes only change
 * which symbols are read; every value stays within its range.
 */

#include "opus-silk-private.h"
#include "opus-silk-tables.h"

#include <string.h>

/* The samples of one shell block of the excitation. */
#define OPUS_SILK_BLOCK		16U

/* The most shell blocks: 20 ms of WB. */
#define OPUS_SILK_BLOCKS	20U

/* The pulse count that says one more LSB bit, and the rate levels used then. */
#define OPUS_SILK_ESCAPE	17U
#define OPUS_SILK_ESCAPE_LEVEL	9U
#define OPUS_SILK_LAST_LEVEL	10U

/* The signal types. */
#define OPUS_SILK_INACTIVE	0U
#define OPUS_SILK_VOICED	2U

/*
 * The header bits of the layer: which frames of each channel have voice
 * activity, and which have an LBRR frame, one bit per interval.
 */
struct opus_silk_header {
	unsigned activity[MEDIA_OPUS_SILK_CHANNELS];
	unsigned redundant[MEDIA_OPUS_SILK_CHANNELS];
};

/* What the rate and length of the Opus frame decide for each of its frames. */
struct opus_silk_shape {
	unsigned rate;
	unsigned order;
	unsigned subframes;
	unsigned samples;
};

/*
 * How one frame is coded: with voice activity, against the channel's frame
 * before (conditional), and with an LTP scaling symbol when voiced (scaled).
 */
struct opus_silk_coding {
	int active;
	int conditional;
	int scaled;
};

/*
 * The LTP scaling factors, Q14; the first is also the one of a frame that
 * codes none.
 *
 * Values referenced: RFC 6716 section 4.2.7.6.3
 */
static const int32_t opus_silk_scales[3] = {
	15565, 12288, 8192
};

static void opus_silk_header_read(struct media_opus_range *coder, unsigned channels, unsigned intervals, struct opus_silk_header *header);
static void opus_silk_redundant_read(struct media_opus_range *coder, const struct opus_silk_shape *shape, unsigned channels, const struct opus_silk_header *header, struct media_opus_silk_layer *layer);
static void opus_silk_regular_read(struct media_opus_range *coder, const struct opus_silk_shape *shape, unsigned channels, const struct opus_silk_header *header, struct media_opus_silk_history *history, struct media_opus_silk_layer *layer);
static void opus_silk_stereo_read(struct media_opus_range *coder, int32_t *weight);
static void opus_silk_frame_read(struct media_opus_range *coder, const struct opus_silk_shape *shape, const struct opus_silk_coding *coding, struct media_opus_silk_history *history, struct media_opus_silk_frame *frame);
static void opus_silk_gain_read(struct media_opus_range *coder, unsigned signal, int conditional, struct media_opus_silk_history *history, struct media_opus_silk_frame *frame);
static void opus_silk_lsf_read(struct media_opus_range *coder, const struct opus_silk_shape *shape, int voiced, struct media_opus_silk_history *history, struct media_opus_silk_frame *frame);
static void opus_silk_lag_read(struct media_opus_range *coder, const struct opus_silk_shape *shape, int conditional, struct media_opus_silk_history *history, struct media_opus_silk_frame *frame);
static void opus_silk_filter_read(struct media_opus_range *coder, int scaled, struct media_opus_silk_frame *frame);
static void opus_silk_excitation_read(struct media_opus_range *coder, const struct opus_silk_shape *shape, unsigned signal, unsigned offset_type, struct media_opus_silk_frame *frame);
static void opus_silk_excitation_noise(const struct opus_silk_shape *shape, int32_t offset, unsigned seed, struct media_opus_silk_frame *frame);
static void opus_silk_split(struct media_opus_range *coder, unsigned pulses, unsigned size, int32_t *magnitude);

/*
 * Puts a channel's history at its start, as after a reset of the decoder.
 *
 * Procedure referenced: RFC 6716 section 4.2.7.4 and Appendix A
 */
void
media_opus_silk_history_reset(
	struct media_opus_silk_history *history)
{
	/* The gain index and lag a decoder starts from. */
	memset(history, 0, sizeof(*history));
	history->gain = 10;
	history->lag = 100;
	history->first = 1;
}

/*
 * Reads the SILK layer of one Opus frame.
 *
 * Procedure referenced: RFC 6716 section 4.2
 */
void
media_opus_silk_read(
	struct media_opus_range *coder,
	unsigned rate,
	unsigned channels,
	unsigned milliseconds,
	struct media_opus_silk_history *history,
	struct media_opus_silk_layer *layer)
{
	struct opus_silk_header header;
	struct opus_silk_shape shape;

	/* A layer starts with every value 0. */
	memset(layer, 0, sizeof(*layer));

	/* A 10 ms frame has two subframes; the others are 20 ms frames of four. */
	shape.rate = rate;
	shape.subframes = MEDIA_OPUS_SILK_SUBFRAMES;
	layer->intervals = milliseconds / 20U;
	if (milliseconds == 10U) {
		shape.subframes = MEDIA_OPUS_SILK_SUBFRAMES / 2U;
		layer->intervals = 1;
	}

	/* The order of the filter and the samples of one frame, at 5 ms a subframe. */
	shape.order = MEDIA_OPUS_SILK_ORDER_NARROW;
	if (rate == 16000U)
		shape.order = MEDIA_OPUS_SILK_ORDER_WIDE;

	/* Counts the samples of one frame. */
	shape.samples = (rate / 1000U) * 5U * shape.subframes;

	/* The header bits, the LBRR frames, then the frames of the sound. */
	opus_silk_header_read(coder, channels, layer->intervals, &header);
	opus_silk_redundant_read(coder, &shape, channels, &header, layer);
	opus_silk_regular_read(coder, &shape, channels, &header, history, layer);
}

/*
 * Reads the voice activity and LBRR flags of each channel, and then, for
 * frames of more than 20 ms, which of their intervals have an LBRR frame.
 *
 * Procedure referenced: RFC 6716 sections 4.2.3 and 4.2.4
 */
static void
opus_silk_header_read(
	struct media_opus_range *coder,
	unsigned channels,
	unsigned intervals,
	struct opus_silk_header *header)
{
	int flag;
	unsigned redundant[MEDIA_OPUS_SILK_CHANNELS];
	unsigned channel;
	unsigned interval;
	unsigned symbol;

	/* One activity bit an interval, then one LBRR bit, channel after channel. */
	for (channel = 0; channel < channels; channel++) {
		header->activity[channel] = 0;
		for (interval = 0; interval < intervals; interval++) {
			flag = media_opus_range_bit(coder, 1);
			header->activity[channel] |= (unsigned)flag << interval;
		}

		/* Takes the channel's LBRR bit after its activity bits. */
		flag = media_opus_range_bit(coder, 1);
		redundant[channel] = (unsigned)flag;
	}

	/* The intervals that have an LBRR frame: the flag itself for one interval. */
	for (channel = 0; channel < channels; channel++) {
		header->redundant[channel] = redundant[channel];
		if (redundant[channel] == 0U || intervals == 1U)
			continue;

		/* Longer frames code a symbol whose bits, plus one, name the intervals. */
		if (intervals == 2U) {
			symbol = media_opus_range_symbol(coder, media_opus_silk_lbrr_40, 8);
		} else {
			symbol = media_opus_range_symbol(coder, media_opus_silk_lbrr_60, 8);
		}

		/* Turns the symbol into one bit per interval. */
		header->redundant[channel] = symbol + 1U;
	}
}

/*
 * Reads the LBRR frames, interval after interval and mid before side.  Their
 * values go to places of the layer that the regular frames write over, and
 * their histories are their own, so they change nothing of the sound.
 *
 * Procedure referenced: RFC 6716 sections 4.2.5 and 4.2.7
 */
static void
opus_silk_redundant_read(
	struct media_opus_range *coder,
	const struct opus_silk_shape *shape,
	unsigned channels,
	const struct opus_silk_header *header,
	struct media_opus_silk_layer *layer)
{
	struct media_opus_silk_history spare[MEDIA_OPUS_SILK_CHANNELS];
	struct opus_silk_coding coding;
	unsigned channel;
	unsigned interval;
	unsigned bit;

	/* LBRR frames start from nothing of the earlier frames. */
	for (channel = 0; channel < channels; channel++)
		media_opus_silk_history_reset(&spare[channel]);

	/* Reads each interval's LBRR frames, mid before side. */
	for (interval = 0; interval < layer->intervals; interval++) {
		bit = 1U << interval;
		for (channel = 0; channel < channels; channel++) {
			if ((header->redundant[channel] & bit) == 0U)
				continue;

			/* The mid frame of stereo begins with the weights, and the mid-only flag when the side has no LBRR frame. */
			if (channel == 0U && channels == 2U) {
				opus_silk_stereo_read(coder, layer->weight[interval]);
				if ((header->redundant[1] & bit) == 0U)
					(void)media_opus_range_symbol(coder, media_opus_silk_mid_only, 8);
			}

			/* LBRR frames are active; they are coded on their own unless the one before is here. */
			coding.active = 1;
			coding.conditional = 0;
			if (interval > 0U && (header->redundant[channel] & (bit >> 1)) != 0U)
				coding.conditional = 1;

			/* A frame coded on its own has the LTP scaling symbol. */
			coding.scaled = 0;
			if (coding.conditional == 0)
				coding.scaled = 1;

			/* Reads the frame into a place the regular frames write over. */
			opus_silk_frame_read(coder, shape, &coding, &spare[channel], &layer->frame[interval][channel]);
		}
	}
}

/*
 * Reads the frames of the sound, interval after interval and mid before side.
 * A side frame that the mid-only flag leaves out resets the side channel's
 * history at once, and the next side frame is coded on its own.
 *
 * Procedure referenced: RFC 6716 sections 4.2.6 and 4.2.7, and Appendix A
 */
static void
opus_silk_regular_read(
	struct media_opus_range *coder,
	const struct opus_silk_shape *shape,
	unsigned channels,
	const struct opus_silk_header *header,
	struct media_opus_silk_history *history,
	struct media_opus_silk_layer *layer)
{
	struct opus_silk_coding coding;
	unsigned interval;
	unsigned bit;
	unsigned flag;
	int side;
	int side_before;

	/* No side frame came before the first interval. */
	side_before = 0;

	/* Reads each interval's frames, mid before side. */
	for (interval = 0; interval < layer->intervals; interval++) {
		bit = 1U << interval;

		/* Stereo begins with the weights, and the mid-only flag when the side is not active. */
		side = 0;
		if (channels == 2U) {
			opus_silk_stereo_read(coder, layer->weight[interval]);
			side = 1;
			if ((header->activity[1] & bit) == 0U) {
				flag = media_opus_range_symbol(coder, media_opus_silk_mid_only, 8);
				if (flag != 0U) {
					side = 0;
					media_opus_silk_history_reset(&history[1]);
				}
			}
		}

		/* The first interval is coded on its own, the later ones against the one before. */
		coding.conditional = 0;
		coding.scaled = 1;
		if (interval > 0U) {
			coding.conditional = 1;
			coding.scaled = 0;
		}

		/* The mid frame. */
		coding.active = 0;
		if ((header->activity[0] & bit) != 0U)
			coding.active = 1;

		/* Reads the mid frame. */
		opus_silk_frame_read(coder, shape, &coding, &history[0], &layer->frame[interval][0]);
		if (channels != 2U)
			continue;

		/* The side frame, unless it was left out. */
		if (side == 0) {
			layer->frame[interval][1].coded = 0;
		} else {
			/* A side frame after one left out is coded on its own, but with no scaling symbol. */
			coding.active = 0;
			if ((header->activity[1] & bit) != 0U)
				coding.active = 1;

			/* Reads a side frame that has no frame before it as one coded on its own. */
			if (side_before == 0)
				coding.conditional = 0;

			/* Reads the side frame. */
			opus_silk_frame_read(coder, shape, &coding, &history[1], &layer->frame[interval][1]);
		}

		/* The next interval's side frame follows this one, or its absence. */
		side_before = side;
	}
}

/*
 * Reads the two stereo prediction weights of an interval, Q13.
 *
 * Procedure referenced: RFC 6716 section 4.2.7.1
 */
static void
opus_silk_stereo_read(
	struct media_opus_range *coder,
	int32_t *weight)
{
	unsigned first;
	unsigned coarse[2];
	unsigned offset[2];
	unsigned place[2];
	unsigned which;
	int32_t low;
	int32_t step;

	/* The joint high part, then a low part and an offset for each weight. */
	first = media_opus_range_symbol(coder, media_opus_silk_stereo_first, 8);
	for (which = 0; which < 2U; which++) {
		coarse[which] = media_opus_range_symbol(coder, media_opus_silk_stereo_second, 8);
		offset[which] = media_opus_range_symbol(coder, media_opus_silk_stereo_third, 8);
	}

	/* Places each weight in the table from the joint symbol and its low part. */
	place[0] = coarse[0] + 3U * (first / 5U);
	place[1] = coarse[1] + 3U * (first % 5U);

	/* Each weight lies between two entries of the table, in tenths. */
	for (which = 0; which < 2U; which++) {
		low = media_opus_silk_stereo_weights[place[which]];
		step = ((media_opus_silk_stereo_weights[place[which] + 1U] - low) * 6554) >> 16;
		weight[which] = low + step * (int32_t)(2U * offset[which] + 1U);
	}

	/* The first weight is coded with the second one in it. */
	weight[0] -= weight[1];
}

/*
 * Reads one 10 or 20 ms frame of one channel.
 *
 * Procedure referenced: RFC 6716 section 4.2.7
 */
static void
opus_silk_frame_read(
	struct media_opus_range *coder,
	const struct opus_silk_shape *shape,
	const struct opus_silk_coding *coding,
	struct media_opus_silk_history *history,
	struct media_opus_silk_frame *frame)
{
	unsigned type;
	unsigned signal;
	unsigned seed;
	int voiced;

	/* Nothing of an LBRR frame read here before stays. */
	memset(frame, 0, sizeof(*frame));
	frame->coded = 1;
	frame->subframes = shape->subframes;
	frame->ltp_scale = opus_silk_scales[0];

	/* The frame type: the signal type and the quantization offset type. */
	if (coding->active != 0) {
		type = media_opus_range_symbol(coder, media_opus_silk_type_active, 8) + 2U;
	} else {
		type = media_opus_range_symbol(coder, media_opus_silk_type_inactive, 8);
	}

	/* The signal type is the type's high part. */
	signal = type / 2U;
	voiced = 0;
	if (signal == OPUS_SILK_VOICED)
		voiced = 1;

	/* Keeps whether the frame is voiced for its synthesis. */
	frame->voiced = voiced;

	/* The gains and the short-term filter. */
	opus_silk_gain_read(coder, signal, coding->conditional, history, frame);
	opus_silk_lsf_read(coder, shape, voiced, history, frame);

	/* A voiced frame has the pitch and its filter. */
	if (voiced != 0) {
		opus_silk_lag_read(coder, shape, coding->conditional, history, frame);
		opus_silk_filter_read(coder, coding->scaled, frame);
	}

	/* The seed of the noise, then the excitation it goes into. */
	seed = media_opus_range_symbol(coder, media_opus_silk_seed, 8);
	opus_silk_excitation_read(coder, shape, signal, type % 2U, frame);
	opus_silk_excitation_noise(shape, media_opus_silk_quantization_offset[signal][type % 2U], seed, frame);

	/* What the next frame of the channel is coded against. */
	history->voiced = voiced;
	history->first = 0;
}

/*
 * Reads the gain of each subframe: the first of a frame coded on its own as
 * six bits, limited by the last gain; the others as changes.
 *
 * Procedure referenced: RFC 6716 section 4.2.7.4
 */
static void
opus_silk_gain_read(
	struct media_opus_range *coder,
	unsigned signal,
	int conditional,
	struct media_opus_silk_history *history,
	struct media_opus_silk_frame *frame)
{
	int index;
	int delta;
	int least;
	unsigned high;
	unsigned low;
	unsigned subframe;

	/* Reads each subframe's gain. */
	for (subframe = 0; subframe < frame->subframes; subframe++) {
		if (subframe == 0U && conditional == 0) {
			/* The high three bits by signal type, then the low three. */
			high = media_opus_range_symbol(coder, media_opus_silk_gain_high[signal], 8);
			low = media_opus_range_symbol(coder, media_opus_silk_gain_low, 8);
			index = (int)(high * 8U + low);
			if (index < history->gain - 16)
				index = history->gain - 16;
		} else {
			/* A change from the last one, a large one counting twice. */
			delta = (int)media_opus_range_symbol(coder, media_opus_silk_gain_delta, 8);
			index = history->gain + delta - 4;
			least = 2 * delta - 16;
			if (least > index)
				index = least;

			/* The index stays in the table of gains from below. */
			if (index < 0)
				index = 0;

			/* Keeps the index in the table. */
			if (index > 63)
				index = 63;
		}

		/* Keeps the index for the next change and gives the frame its gain. */
		history->gain = index;
		frame->gain[subframe] = media_opus_silk_gain((unsigned)index);
	}
}

/*
 * Reads the LSF indices and the interpolation weight, and makes the LPC
 * filters of the frame.
 *
 * Procedure referenced: RFC 6716 section 4.2.7.5
 */
static void
opus_silk_lsf_read(
	struct media_opus_range *coder,
	const struct opus_silk_shape *shape,
	int voiced,
	struct media_opus_silk_history *history,
	struct media_opus_silk_frame *frame)
{
	int second[MEDIA_OPUS_SILK_ORDER_WIDE];
	int16_t lsf[MEDIA_OPUS_SILK_ORDER_WIDE];
	int16_t mixed[MEDIA_OPUS_SILK_ORDER_WIDE];
	unsigned wide;
	unsigned kind;
	unsigned first;
	unsigned book;
	unsigned extension;
	unsigned weight;
	unsigned k;
	int value;

	/* The first stage, by width and whether the frame is voiced. */
	wide = 0;
	if (shape->order == MEDIA_OPUS_SILK_ORDER_WIDE)
		wide = 1;

	/* Picks the codebook: voiced frames use the second of each width. */
	kind = 2U * wide;
	if (voiced != 0)
		kind++;

	/* Reads the first-stage index. */
	first = media_opus_range_symbol(coder, media_opus_silk_lsf_first[kind], 8);

	/* The second stage: one index a coefficient, extended at its ends. */
	for (k = 0; k < shape->order; k++) {
		if (wide != 0U) {
			book = media_opus_silk_lsf_books_wb[first][k];
		} else {
			book = media_opus_silk_lsf_books_nb[first][k];
		}

		/* Reads the second-stage index, centred on 0. */
		value = (int)media_opus_range_symbol(coder, media_opus_silk_lsf_second[wide][book], 8) - 4;
		if (value == -4 || value == 4) {
			extension = media_opus_range_symbol(coder, media_opus_silk_lsf_extension, 8);
			if (value < 0) {
				value -= (int)extension;
			} else {
				value += (int)extension;
			}
		}

		/* Keeps the coefficient's index. */
		second[k] = value;
	}

	/* Makes the LSFs from the two stages. */
	media_opus_silk_lsf(shape->order, first, second, lsf);

	/* A 20 ms frame may mix the last frame's LSFs into its first half; after a reset it does not. */
	weight = 4;
	if (shape->subframes == MEDIA_OPUS_SILK_SUBFRAMES) {
		weight = media_opus_range_symbol(coder, media_opus_silk_lsf_interpolation, 8);
		if (history->first != 0)
			weight = 4;
	}

	/* The filter of the second half, and of the first. */
	media_opus_silk_lpc(shape->order, lsf, frame->lpc[1]);
	frame->interpolated = 0;
	if (weight < 4U)
		frame->interpolated = 1;

	/* A mixed filter for the first half, or the second half's filter. */
	if (frame->interpolated != 0) {
		media_opus_silk_interpolate(shape->order, weight, history->lsf, lsf, mixed);
		media_opus_silk_lpc(shape->order, mixed, frame->lpc[0]);
	} else {
		memcpy(frame->lpc[0], frame->lpc[1], sizeof(frame->lpc[0]));
	}

	/* Keeps the LSFs for the next frame's mixing. */
	memcpy(history->lsf, lsf, shape->order * sizeof(lsf[0]));
}

/*
 * Reads the pitch lags: the primary lag, absolute or as a change from the
 * last voiced frame, and the contour that moves it in each subframe.
 *
 * Procedure referenced: RFC 6716 section 4.2.7.6.1
 */
static void
opus_silk_lag_read(
	struct media_opus_range *coder,
	const struct opus_silk_shape *shape,
	int conditional,
	struct media_opus_silk_history *history,
	struct media_opus_silk_frame *frame)
{
	const unsigned char *low_table;
	const unsigned char *contour_table;
	const signed char *offsets;
	int scale;
	int least;
	int most;
	int absolute;
	int lag;
	int moved;
	unsigned delta;
	unsigned high;
	unsigned low;
	unsigned contour;
	unsigned subframe;

	/*
	 * The low part's table, its scale, and the range of the lag, 2 to 18 ms.
	 *
	 * Values referenced: RFC 6716 Table 30
	 */
	switch (shape->rate) {
	case 8000U:
		low_table = media_opus_silk_lag_low_nb;
		scale = 4;
		least = 16;
		most = 144;
		break;
	case 12000U:
		low_table = media_opus_silk_lag_low_mb;
		scale = 6;
		least = 24;
		most = 216;
		break;
	default:
		low_table = media_opus_silk_lag_low_wb;
		scale = 8;
		least = 32;
		most = 288;
		break;
	}

	/* A change from the last voiced frame, unless it says an absolute lag follows. */
	absolute = 1;
	lag = 0;
	if (conditional != 0 && history->voiced != 0) {
		delta = media_opus_range_symbol(coder, media_opus_silk_lag_change, 8);
		if (delta != 0U) {
			lag = history->lag + (int)delta - 9;
			absolute = 0;
		}
	}

	/* An absolute lag: the high part times the scale, then the low part. */
	if (absolute != 0) {
		high = media_opus_range_symbol(coder, media_opus_silk_lag_high, 8);
		low = media_opus_range_symbol(coder, low_table, 8);
		lag = (int)high * scale + (int)low + least;
	}

	/* Keeps the primary lag for the next frame's change. */
	history->lag = lag;

	/* The contour of this width and length. */
	if (shape->rate == 8000U && shape->subframes == MEDIA_OPUS_SILK_SUBFRAMES) {
		contour_table = media_opus_silk_contour_nb_20;
	} else if (shape->rate == 8000U) {
		contour_table = media_opus_silk_contour_nb_10;
	} else if (shape->subframes == MEDIA_OPUS_SILK_SUBFRAMES) {
		contour_table = media_opus_silk_contour_20;
	} else {
		contour_table = media_opus_silk_contour_10;
	}

	/* Reads the contour and takes its offsets. */
	contour = media_opus_range_symbol(coder, contour_table, 8);
	if (shape->rate == 8000U && shape->subframes == MEDIA_OPUS_SILK_SUBFRAMES) {
		offsets = media_opus_silk_lag_offsets_nb_20[contour];
	} else if (shape->rate == 8000U) {
		offsets = media_opus_silk_lag_offsets_nb_10[contour];
	} else if (shape->subframes == MEDIA_OPUS_SILK_SUBFRAMES) {
		offsets = media_opus_silk_lag_offsets_20[contour];
	} else {
		offsets = media_opus_silk_lag_offsets_10[contour];
	}

	/* Each subframe's lag is kept within the range. */
	for (subframe = 0; subframe < shape->subframes; subframe++) {
		moved = lag + offsets[subframe];
		if (moved < least)
			moved = least;

		/* Limits the lag from above. */
		if (moved > most)
			moved = most;

		/* Keeps the subframe's lag. */
		frame->lag[subframe] = moved;
	}
}

/*
 * Reads the LTP filter of each subframe, from the codebook the frame's
 * periodicity names, and the LTP scaling when the frame codes it.
 *
 * Procedure referenced: RFC 6716 sections 4.2.7.6.2 and 4.2.7.6.3
 */
static void
opus_silk_filter_read(
	struct media_opus_range *coder,
	int scaled,
	struct media_opus_silk_frame *frame)
{
	const unsigned char *index_table;
	const signed char *taps;
	unsigned periodicity;
	unsigned entry;
	unsigned subframe;
	unsigned tap;
	unsigned scale;

	/* Reads the periodicity, which names the codebook. */
	periodicity = media_opus_range_symbol(coder, media_opus_silk_periodicity, 8);
	if (periodicity == 0U) {
		index_table = media_opus_silk_ltp_index_0;
	} else if (periodicity == 1U) {
		index_table = media_opus_silk_ltp_index_1;
	} else {
		index_table = media_opus_silk_ltp_index_2;
	}

	/* One filter a subframe. */
	for (subframe = 0; subframe < frame->subframes; subframe++) {
		entry = media_opus_range_symbol(coder, index_table, 8);
		if (periodicity == 0U) {
			taps = media_opus_silk_ltp_taps_0[entry];
		} else if (periodicity == 1U) {
			taps = media_opus_silk_ltp_taps_1[entry];
		} else {
			taps = media_opus_silk_ltp_taps_2[entry];
		}

		/* Copies the filter's taps into the frame. */
		for (tap = 0; tap < MEDIA_OPUS_SILK_TAPS; tap++)
			frame->ltp[subframe][tap] = taps[tap];
	}

	/* A frame that codes no scaling takes the first factor. */
	if (scaled != 0) {
		scale = media_opus_range_symbol(coder, media_opus_silk_ltp_scale, 8);
		frame->ltp_scale = opus_silk_scales[scale];
	}
}

/*
 * Reads the excitation: the rate level, each shell block's pulse count, the
 * places of the pulses, the LSBs and the signs.  The frame holds the raw
 * values afterwards.  A 10 ms MB frame codes eight blocks and drops the
 * last eight samples.
 *
 * Procedure referenced: RFC 6716 sections 4.2.7.8.1 to 4.2.7.8.5
 */
static void
opus_silk_excitation_read(
	struct media_opus_range *coder,
	const struct opus_silk_shape *shape,
	unsigned signal,
	unsigned offset_type,
	struct media_opus_silk_frame *frame)
{
	int32_t magnitude[OPUS_SILK_BLOCKS * OPUS_SILK_BLOCK];
	unsigned pulses[OPUS_SILK_BLOCKS];
	unsigned bits[OPUS_SILK_BLOCKS];
	unsigned blocks;
	unsigned block;
	unsigned level;
	unsigned rate_level;
	unsigned kind;
	unsigned count;
	unsigned index;
	unsigned bit;
	unsigned sign;
	unsigned column;
	unsigned value;

	/* Counts the shell blocks that cover the frame's samples. */
	blocks = (shape->samples + OPUS_SILK_BLOCK - 1U) / OPUS_SILK_BLOCK;

	/* The rate level is that of voiced frames or of the others. */
	kind = 0;
	if (signal == OPUS_SILK_VOICED)
		kind = 1;

	/* Reads the rate level. */
	rate_level = media_opus_range_symbol(coder, media_opus_silk_rate_level[kind], 8);

	/* Every block's pulse count first; each 17 adds one LSB bit. */
	for (block = 0; block < blocks; block++) {
		level = rate_level;
		bits[block] = 0;
		count = media_opus_range_symbol(coder, media_opus_silk_pulse_count[level], 8);
		while (count == OPUS_SILK_ESCAPE) {
			bits[block]++;
			level = OPUS_SILK_ESCAPE_LEVEL;
			if (bits[block] >= 10U)
				level = OPUS_SILK_LAST_LEVEL;

			/* Reads the block's pulse count again at the escape's level. */
			count = media_opus_range_symbol(coder, media_opus_silk_pulse_count[level], 8);
		}

		/* Keeps the block's pulse count. */
		pulses[block] = count;
	}

	/* Then every block's places. */
	for (block = 0; block < blocks; block++)
		opus_silk_split(coder, pulses[block], OPUS_SILK_BLOCK, &magnitude[block * OPUS_SILK_BLOCK]);

	/* Then the LSBs, sample by sample, the highest first. */
	for (block = 0; block < blocks; block++) {
		if (bits[block] == 0U)
			continue;

		/* Takes the block's samples, each with its LSBs. */
		for (index = block * OPUS_SILK_BLOCK; index < (block + 1U) * OPUS_SILK_BLOCK; index++) {
			for (bit = 0; bit < bits[block]; bit++) {
				value = media_opus_range_symbol(coder, media_opus_silk_lsb, 8);
				magnitude[index] = magnitude[index] * 2 + (int32_t)value;
			}
		}
	}

	/* Then the signs of the nonzero ones, by the block's pulses. */
	for (block = 0; block < blocks; block++) {
		column = pulses[block];
		if (column > 6U)
			column = 6;

		/* Gives each pulse of the block its sign. */
		for (index = block * OPUS_SILK_BLOCK; index < (block + 1U) * OPUS_SILK_BLOCK; index++) {
			if (magnitude[index] == 0)
				continue;

			/* Reads the sign: symbol 0 is negative. */
			sign = media_opus_range_symbol(coder, media_opus_silk_sign[signal][offset_type][column], 8);
			if (sign == 0U)
				magnitude[index] = -magnitude[index];
		}
	}

	/* The frame keeps its own samples. */
	for (index = 0; index < shape->samples; index++)
		frame->excitation[index] = magnitude[index];
}

/*
 * Adds the quantization offset to the raw excitation and flips signs by the
 * noise of the seed, which takes each sample in.
 *
 * Procedure referenced: RFC 6716 section 4.2.7.8.6
 */
static void
opus_silk_excitation_noise(
	const struct opus_silk_shape *shape,
	int32_t offset,
	unsigned seed,
	struct media_opus_silk_frame *frame)
{
	uint32_t state;
	int32_t raw;
	int32_t value;
	unsigned index;

	/* The noise starts from the frame's seed. */
	state = seed;

	/* Offsets every sample and takes the noise's sign. */
	for (index = 0; index < shape->samples; index++) {
		/* A nonzero sample is moved a little toward 0 and by the offset. */
		raw = frame->excitation[index];
		value = raw * 256 + offset;
		if (raw > 0)
			value -= 20;

		/* A negative sample is moved up instead. */
		if (raw < 0)
			value += 20;

		/* The noise's next number decides the sign. */
		state = 196314165U * state + 907633515U;
		if ((state & 0x80000000U) != 0U)
			value = -value;

		/* Takes the raw sample into the noise and keeps the value. */
		state += (uint32_t)raw;
		frame->excitation[index] = value;
	}
}

/*
 * Splits the pulses of a partition of size samples between its halves, the
 * left one first, down to single samples.
 *
 * Procedure referenced: RFC 6716 section 4.2.7.8.3
 */
static void
opus_silk_split(
	struct media_opus_range *coder,
	unsigned pulses,
	unsigned size,
	int32_t *magnitude)
{
	const unsigned char *table;
	unsigned left;

	/* One sample takes all the pulses of its partition. */
	if (size == 1U) {
		magnitude[0] = (int32_t)pulses;
		return;
	}

	/* A partition without pulses codes nothing. */
	left = 0;
	if (pulses > 0U) {
		if (size == 16U) {
			table = media_opus_silk_split_16[pulses - 1U];
		} else if (size == 8U) {
			table = media_opus_silk_split_8[pulses - 1U];
		} else if (size == 4U) {
			table = media_opus_silk_split_4[pulses - 1U];
		} else {
			table = media_opus_silk_split_2[pulses - 1U];
		}

		/* Reads how many of the pulses the left half has. */
		left = media_opus_range_symbol(coder, table, 8);
	}

	/* Splits each half in turn. */
	opus_silk_split(coder, left, size / 2U, magnitude);
	opus_silk_split(coder, pulses - left, size / 2U, magnitude + size / 2U);
}
