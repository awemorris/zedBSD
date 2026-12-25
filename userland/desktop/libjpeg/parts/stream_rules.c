/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rules for reading a JPEG file that need no state of the decoder.
 *
 * Every function here answers from its arguments alone.
 */

#include "stream_rules.h"

/* The byte that opens a marker, and that may be repeated in front of one. */
#define MARKER_PREFIX 0xFF

/* The byte which, after the prefix, does not make a marker. */
#define MARKER_STUFFED 0x00

/* The temporary marker of arithmetic coding, which stands alone. */
#define MARKER_TEM 0x01

/* The first of all the frame header codes, C0 to CF with a few exceptions. */
#define MARKER_SOF0 0xC0

/* The first and last of the eight restart markers. */
#define MARKER_RST0 0xD0
#define MARKER_RST7 0xD7

/* The number of lines, which the decoder never needs. */
#define MARKER_DNL 0xDC

/* The first and last of the sixteen application segments. */
#define MARKER_APP0 0xE0
#define MARKER_APP15 0xEF

/* The largest block side, in samples. */
#define BLOCK_SIDE_MAX 8

/* The largest sampling factor a frame header can give. */
#define SAMPLING_MAX 4

static int is_sampling_pair(int factor, int largest);
static void count_skipped(struct zjpeg_marker_search *search, uint32_t count);

/*
 * Chooses the size that the blocks of one component are decoded to.
 *
 * ITU-T T.81 (09/92) A.1.1 relates a component to the picture by its sampling
 * factors.  A component with few samples can be decoded at a larger size than the
 * picture, which leaves less to enlarge.
 *
 * The answer is the largest of 1, 2, 4 and 8 that is not below the picture's size
 * and leaves a whole enlargement in both directions.  The enlargement across is
 * the largest horizontal factor times the picture's size, divided by the
 * component's horizontal factor times its own size; down, the same with the
 * vertical factors.  Where even the picture's own size leaves a fraction no size
 * fits, and the answer is -1.
 *
 * The code follows the steps written above.  The same procedure is also
 * found in libjpeg-turbo 3.1.0 (based on the Independent JPEG Group's
 * software), src/jdmaster.c,
 * jpeg_calc_output_dimensions().
 */
int
zjpeg_component_scale(
	int image_scale,
	int across,
	int down,
	int max_across,
	int max_down)
{
	int valid;
	int spare_across;
	int spare_down;
	int size;

	/* Refuses an output size that is not 8, 4, 2 or 1 eighths. */
	if (image_scale != 1 &&
	    image_scale != 2 &&
	    image_scale != 4 &&
	    image_scale != BLOCK_SIDE_MAX)
		return -1;

	/* Refuses factors no frame can have, which also keeps the divisors positive. */
	valid = is_sampling_pair(across, max_across);
	if (!valid)
		return -1;

	valid = is_sampling_pair(down, max_down);
	if (!valid)
		return -1;

	/* A fraction left at the picture's own size stays a fraction at every larger one. */
	if (max_across % across != 0 || max_down % down != 0)
		return -1;

	/* How much the component would be enlarged if its blocks had the picture's size. */
	spare_across = max_across / across;
	spare_down = max_down / down;

	/* Doubles the block side for as long as both enlargements can give up a factor of two. */
	size = image_scale;
	while (size < BLOCK_SIDE_MAX &&
	       spare_across % 2 == 0 &&
	       spare_down % 2 == 0) {
		size *= 2;
		spare_across /= 2;
		spare_down /= 2;
	}

	/* Succeeded: the largest block side that leaves whole enlargements. */
	return size;
}

/*
 * Classifies a marker found between segments by its code (ITU-T T.81 (09/92)
 * Table B.1).
 */
enum zjpeg_marker_kind
zjpeg_marker_classify(
	int marker)
{
	/* The restart markers carry nothing and mean nothing outside a scan. */
	if (marker >= MARKER_RST0 && marker <= MARKER_RST7)
		return ZJPEG_MARKER_IGNORE;

	/* The application segments are all looked at by the caller. */
	if (marker >= MARKER_APP0 && marker <= MARKER_APP15)
		return ZJPEG_MARKER_HANDLE;

	/* Sorts the single codes by what the decoder can do with them. */
	switch (marker) {
	case MARKER_TEM:
		return ZJPEG_MARKER_IGNORE;
	case MARKER_DNL:
		return ZJPEG_MARKER_SKIP_SEGMENT;
	case 0xC3: /* SOF3, lossless. */
	case 0xC5: /* SOF5, differential sequential. */
	case 0xC6: /* SOF6, differential progressive. */
	case 0xC7: /* SOF7, differential lossless. */
	case 0xC8: /* JPG, reserved for extensions. */
	case 0xCB: /* SOF11, arithmetic lossless. */
	case 0xCD: /* SOF13, arithmetic differential sequential. */
	case 0xCE: /* SOF14, arithmetic differential progressive. */
	case 0xCF: /* SOF15, arithmetic differential lossless. */
		return ZJPEG_MARKER_BAD_FRAME;
	case MARKER_SOF0: /* SOF0, baseline. */
	case 0xC1: /* SOF1, extended sequential. */
	case 0xC2: /* SOF2, progressive. */
	case 0xC4: /* DHT, Huffman tables. */
	case 0xC9: /* SOF9, arithmetic sequential. */
	case 0xCA: /* SOF10, arithmetic progressive. */
	case 0xCC: /* DAC, arithmetic conditioning. */
	case 0xD8: /* SOI, start of image. */
	case 0xD9: /* EOI, end of image. */
	case 0xDA: /* SOS, start of scan. */
	case 0xDB: /* DQT, quantization tables. */
	case 0xDD: /* DRI, restart interval. */
	case 0xFE: /* COM, comment. */
		break;
	default:
		/* Reserved, hierarchical and impossible codes cannot be read past. */
		return ZJPEG_MARKER_BAD;
	}

	/* Succeeded: the decoder has a routine for this marker. */
	return ZJPEG_MARKER_HANDLE;
}

/*
 * Finds the next marker.
 */
int
zjpeg_marker_find(
	struct zjpeg_marker_search *search,
	const uint8_t *data,
	size_t length,
	size_t *used)
{
	size_t position;
	int byte;
	int marker;

	/*
	 * Takes the bytes one at a time, so that all that is remembered between
	 * two pieces is in the search record (ITU-T T.81 (09/92) B.1.1.2).
	 */
	marker = -1;
	for (position = 0; position < length && marker < 0; position++) {
		byte = data[position];

		/* Without a prefix, only a FF byte can lead to a marker. */
		if (!search->after_prefix) {
			/* Any other byte is stray. */
			if (byte == MARKER_PREFIX) {
				search->after_prefix = 1;
			} else {
				count_skipped(search, 1);
			}
			continue;
		}

		/* A further FF byte only fills, and the prefix stays open. */
		if (byte == MARKER_PREFIX)
			continue;

		/* A FF byte followed by zero is data, so both bytes are stray. */
		search->after_prefix = 0;
		if (byte == MARKER_STUFFED) {
			count_skipped(search, 2);
			continue;
		}

		/* The marker is complete, and the loop ends behind its second byte. */
		marker = byte;
	}

	/* Reports how much of the piece is done with, marker included. */
	*used = position;

	/* The piece is used up without a marker; the next one carries on. */
	if (marker < 0)
		return -1;

	/* Succeeded: reports the marker's second byte. */
	return marker;
}

/*
 * Decides what a marker found at the end of a restart interval stands for.
 *
 * ITU-T T.81 (09/92) B.2.1 numbers restart markers modulo 8, so a number tells how
 * far the data has slipped, provided it slipped by less than half a turn.  Let the
 * distance be the number found less the number expected, modulo 8.
 *  - 0: the marker expected; it is accepted.
 *  - 1 or 2: it belongs to a later interval and the data between was lost.  It is
 *    kept, and the intervals up to it have no data.
 *  - 6 or 7: it belongs to an earlier interval; it is discarded.
 *  - 3 to 5: too far to tell.  It is accepted as if it had the right number.
 * A marker that is no restart marker is kept from X'C0' upwards, since it may
 * start the next segment of the file, and discarded below that.
 *
 * The same procedure is also found in libjpeg-turbo 3.1.0 (based on the
 * Independent JPEG Group's software), src/jdmarker.c,
 * jpeg_resync_to_restart().
 */
enum zjpeg_restart_action
zjpeg_restart_decide(
	int marker,
	int expected)
{
	unsigned int ahead;

	/*
	 * A marker other than a restart is either noise below the frame codes, to
	 * be dropped, or the start of what follows the scan, to be left in place.
	 */
	if (marker < MARKER_SOF0)
		return ZJPEG_RESTART_DISCARD;
	if (marker < MARKER_RST0 || marker > MARKER_RST7)
		return ZJPEG_RESTART_KEEP;

	/*
	 * Finds how far the number is ahead of the one due, modulo 8.  Unsigned
	 * subtraction wraps at a multiple of 8, so the low three bits are right
	 * even when the number is behind.
	 */
	ahead = ((unsigned int)(marker - MARKER_RST0) - (unsigned int)expected) & 7U;

	/* Chooses by the distance. */
	switch (ahead) {
	case 1:
	case 2:
		/* Data was lost, and this marker belongs to a later interval. */
		return ZJPEG_RESTART_KEEP;
	case 6:
	case 7:
		/* The marker is an old one that is still in the way. */
		return ZJPEG_RESTART_DISCARD;
	default:
		break;
	}

	/* Succeeded: the marker is taken as the restart that is due. */
	return ZJPEG_RESTART_ACCEPT;
}

/* Tells whether a component's factor and the frame's largest one can occur together. */
static int
is_sampling_pair(
	int factor,
	int largest)
{
	/* A factor is at least 1. */
	if (factor < 1)
		return 0;

	/* No component is sampled more densely than the largest factor says. */
	if (factor > largest)
		return 0;

	/* The largest factor has its own limit. */
	if (largest > SAMPLING_MAX)
		return 0;

	/* Succeeded: both factors are possible. */
	return 1;
}

/* Adds to the count of stray bytes, stopping at the largest value it can hold. */
static void
count_skipped(
	struct zjpeg_marker_search *search,
	uint32_t count)
{
	/* A long run of rubbish must not make the count wrap around to a small one. */
	if (search->skipped > UINT32_MAX - count) {
		search->skipped = UINT32_MAX;
		return;
	}

	search->skipped += count;
}
