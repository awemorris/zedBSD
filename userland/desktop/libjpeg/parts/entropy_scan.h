/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reading the entropy-coded data of a Huffman-coded scan.
 *
 * It takes the bits out of the file's bytes, and decodes the blocks of
 * sequential scans and the DC coefficients of progressive ones.  For the AC scans
 * of a progressive image it is the bit source of band_scan.  The caller knows
 * the frame: which block comes next, where a restart is due, and what to do about
 * damage.
 *
 * Damaged or missing data never makes it write outside a block, run forever or
 * fail.  Missing bits are zero.
 */

#ifndef ZJPEG_ENTROPY_SCAN_H
#define ZJPEG_ENTROPY_SCAN_H

#include <stddef.h>
#include <stdint.h>

#include "band_scan.h"
#include "code_table.h"

/* The damage the reader tells its owner about. */
enum zjpeg_entropy_problem {
	/* An interval had too few bits.  Told once for each interval. */
	ZJPEG_ENTROPY_DATA_ENDS,

	/* The data held no code word of the table.  Told each time. */
	ZJPEG_ENTROPY_BAD_CODE
};

/*
 * Where the bytes come from, and who hears about damage.
 *
 * The owner fills it in before a scan.
 */
struct zjpeg_entropy_input {
	/* The bytes at hand: the next one, and how many there are. */
	const uint8_t *next;
	size_t left;

	/* Passed back to the functions below; not looked at here. */
	void *owner;

	/*
	 * Gives more bytes.
	 *
	 * It is called only when `left` is zero.  It sets both numbers and returns
	 * 1.  When there is no more data it returns 0; setting `left` to zero
	 * means the same.  The bytes it gave before are not looked at again.
	 */
	int (*more)(void *owner, const uint8_t **next, size_t *left);

	/* Tells the owner about damage; decoding goes on when it returns. */
	void (*report)(void *owner, enum zjpeg_entropy_problem problem);
};

/*
 * The state of reading one scan.
 *
 * The owner keeps it.  It is filled in by zjpeg_entropy_begin(), and the owner
 * reads `input`, `exhausted` and nothing else.
 */
struct zjpeg_entropy_reader {
	/* The input.  Bytes already in the reservoir are gone from it. */
	struct zjpeg_entropy_input input;

	/*
	 * The bits taken from the input and not used yet, the next one highest.
	 * Those below the first `held` bits are zero.
	 */
	uint64_t reservoir;

	/* How many bits the reservoir holds, 0..64. */
	int held;

	/*
	 * How many zero bits were put behind the interval's own bits to stand for
	 * missing data.  When this is more than `held`, some of them have been used.
	 */
	int missing;

	/* Set once no byte of this interval is left in the input. */
	int ended;

	/* The marker that ended the interval, or zero when none was met. */
	int marker;

	/*
	 * Set when the data has run out.  The caller then leaves the blocks as
	 * they are until an interval starts with data.
	 */
	int exhausted;

	/* The code band_scan reads its symbols with. */
	const struct zjpeg_code_table *band_codes;
};

/*
 * Starts a scan.  The data is the entropy-coded segment of ITU-T T.81 (09/92)
 * B.1.1.5, with the stuffed zeros of F.1.2.3.
 *
 * `input` is copied.  The reader is ready for the first interval.
 */
void zjpeg_entropy_begin(struct zjpeg_entropy_reader *reader, const struct zjpeg_entropy_input *input);

/*
 * Ends an interval: a restart interval, or the scan.
 *
 * The bits that are left are dropped.  Returns the marker that ended the data,
 * or zero when the reader has not come to one; the caller then looks for it from
 * reader->input on.  The marker itself is no longer in the input.
 */
int zjpeg_entropy_end_interval(struct zjpeg_entropy_reader *reader);

/*
 * Starts the next interval after zjpeg_entropy_end_interval().
 *
 * `marker` is zero when the data goes on in the input; the reader is then not
 * exhausted.  Otherwise it is a marker that was found there and does not belong
 * to this interval: the interval has no data and ends with that marker again,
 * and reader->exhausted stays as the interval before left it.  When that one had
 * its data, the first MCU is therefore decoded from zero bits and
 * zjpeg_entropy_end_unit() reports ZJPEG_ENTROPY_DATA_ENDS.  The caller sets
 * its DC predictions and blocks_without_codes to zero.
 */
void zjpeg_entropy_begin_interval(struct zjpeg_entropy_reader *reader, int marker);

/*
 * Ends one MCU, or one block of a scan with a single component.
 *
 * It must be called after each of them, also after a block of an AC scan.  When
 * the MCU used bits that were missing, it reports ZJPEG_ENTROPY_DATA_ENDS and
 * sets reader->exhausted.  Data that ends together with the MCU is no damage.
 * Returns reader->exhausted.
 */
int zjpeg_entropy_end_unit(struct zjpeg_entropy_reader *reader);

/*
 * Decodes one block of a sequential scan.
 *
 * `previous` is the component's last DC coefficient, -32768..32767; the block's
 * own one replaces it.  `coefficient` is the block in natural order, and it is
 * zero before the call.
 *
 * Returns the highest zigzag index at which it stored something, 0..63, so that
 * the caller can choose a shorter transform.
 *
 * A run that leads past the last coefficient stores its value at index 63 and
 * ends the block.  A DC coefficient too large for its type wraps around.
 */
int zjpeg_entropy_sequential_block(struct zjpeg_entropy_reader *reader, const struct zjpeg_code_table *dc_codes,
	const struct zjpeg_code_table *ac_codes, int *previous, int16_t *coefficient);

/*
 * Decodes the DC coefficient of one block in its first progressive scan.
 *
 * `shift` is the bit position the scan sends, 0..13, and `previous` is the last
 * value before shifting, as above.  Only coefficient[0] is written.
 */
void zjpeg_entropy_dc_first(struct zjpeg_entropy_reader *reader, const struct zjpeg_code_table *dc_codes, int shift,
	int *previous, int16_t *coefficient);

/*
 * Adds one bit of precision to the DC coefficient of one block.
 *
 * A bit of one sets the bit at `shift`, 0..13, in the two's complement form of
 * coefficient[0]; a bit of zero changes nothing.
 */
void zjpeg_entropy_dc_refine(struct zjpeg_entropy_reader *reader, int shift, int16_t *coefficient);

/*
 * Makes the reader the bit source of an AC scan.
 *
 * `source` and `ac_codes` must stay alive while the scan is decoded.
 */
void zjpeg_entropy_band_source(struct zjpeg_entropy_reader *reader, const struct zjpeg_code_table *ac_codes,
	struct zjpeg_bit_source *source);

#endif
