/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The conditions the decoder reports, and what it says about each.
 *
 * This module only holds the numbers and the texts.  Deciding that a condition
 * has occurred, and calling the application's error functions, is the caller's
 * work.
 */

#ifndef ZJPEG_NOTICE_H
#define ZJPEG_NOTICE_H

/* The size of the longest finished text, with the terminating zero. */
#define ZJPEG_NOTICE_LENGTH_MAX 200

/*
 * The conditions, numbered from zero without gaps.
 *
 * An application sees the value in the public msg_code member, and it is also
 * the index of the text.  The text says what each one means and which numbers go
 * with it.  A new condition goes to the end, just before ZJPEG_NOTICE_COUNT.
 */
enum zjpeg_notice {
	/* A number that is not in this list; its text prints that number. */
	ZJPEG_NOTICE_UNKNOWN,

	/* Errors: decoding cannot go on. */
	ZJPEG_NOTICE_API_VERSION,
	ZJPEG_NOTICE_API_SIZE,
	ZJPEG_NOTICE_API_ORDER,
	ZJPEG_NOTICE_NO_MEMORY,
	ZJPEG_NOTICE_NO_INPUT,
	ZJPEG_NOTICE_NOT_JPEG,
	ZJPEG_NOTICE_SECOND_SOI,
	ZJPEG_NOTICE_SECOND_FRAME,
	ZJPEG_NOTICE_FRAME_KIND,
	ZJPEG_NOTICE_PRECISION,
	ZJPEG_NOTICE_EMPTY_IMAGE,
	ZJPEG_NOTICE_TOO_LARGE,
	ZJPEG_NOTICE_COMPONENTS,
	ZJPEG_NOTICE_SAMPLING,
	ZJPEG_NOTICE_SAMPLING_RATIO,
	ZJPEG_NOTICE_SEGMENT_LENGTH,
	ZJPEG_NOTICE_UNKNOWN_MARKER,
	ZJPEG_NOTICE_SCAN_BEFORE_FRAME,
	ZJPEG_NOTICE_NO_SCAN,
	ZJPEG_NOTICE_SCAN_COMPONENT,
	ZJPEG_NOTICE_SCAN_PARAMETERS,
	ZJPEG_NOTICE_QUANT_INDEX,
	ZJPEG_NOTICE_QUANT_MISSING,
	ZJPEG_NOTICE_HUFFMAN_INDEX,
	ZJPEG_NOTICE_HUFFMAN_TABLE,
	ZJPEG_NOTICE_HUFFMAN_MISSING,
	ZJPEG_NOTICE_MCU_TOO_BIG,
	ZJPEG_NOTICE_ARITHMETIC,
	ZJPEG_NOTICE_COLOR_CONVERSION,
	ZJPEG_NOTICE_SCALE,
	ZJPEG_NOTICE_OUTPUT_INCOMPLETE,

	/* Warnings: decoding goes on, and the image may be damaged. */
	ZJPEG_NOTICE_READ_PAST_END,
	ZJPEG_NOTICE_INPUT_ENDS,
	ZJPEG_NOTICE_SKIPPED_BYTES,
	ZJPEG_NOTICE_SCAN_DATA_ENDS,
	ZJPEG_NOTICE_BAD_CODE,
	ZJPEG_NOTICE_BAD_REFINEMENT,
	ZJPEG_NOTICE_RESTART_MISMATCH,
	ZJPEG_NOTICE_SEQUENTIAL_RANGE,
	ZJPEG_NOTICE_SCAN_HISTORY,
	ZJPEG_NOTICE_ADOBE_TRANSFORM,
	ZJPEG_NOTICE_SCAN_LIMIT,

	/* The number of conditions; not a condition itself. */
	ZJPEG_NOTICE_COUNT
};

/*
 * The text of every condition, as a printf format.
 *
 * It never changes.  Each conversion takes an int, in the order of the public
 * msg_parm.i member, and there are at most eight.  No text is longer than
 * ZJPEG_NOTICE_LENGTH_MAX after formatting, whatever the numbers are.
 */
extern const char *const zjpeg_notice_text[ZJPEG_NOTICE_COUNT];

/*
 * Tells whether decoding goes on after a condition.
 *
 * Returns 1 for a warning and 0 for an error.  A number outside the list is an
 * error.
 */
int zjpeg_notice_is_warning(int notice);

#endif
