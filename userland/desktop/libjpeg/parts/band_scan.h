/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Decoding the AC scans of a progressive JPEG image, one block at a time.
 *
 * A progressive image sends a band of AC coefficients once with reduced
 * precision and then, in later scans, one more bit of precision at a time.
 * The caller owns the coefficients, the entropy-coded data and the Huffman
 * tables; this module knows what the codes mean.
 */

#ifndef ZJPEG_BAND_SCAN_H
#define ZJPEG_BAND_SCAN_H

#include <stdint.h>

/* The longest run of blocks without a coded coefficient that a code can announce. */
#define ZJPEG_BAND_RUN_MAX 32767

/*
 * The place in natural order (8 * v + u) of each of the 64 zigzag indices of a
 * block (ITU-T T.81 (09/92) Figure A.6).
 */
extern const uint8_t zjpeg_natural_of_zigzag[64];

/*
 * Where the entropy-coded bits of one scan come from.
 *
 * The scan's owner fills this in and keeps it, and `owner`, alive while the
 * scan is decoded.  The functions never fail: once the data has run out they
 * go on returning zero bits, so that a block always finishes.  Reporting the
 * missing data is the owner's work.
 */
struct zjpeg_bit_source {
	/* Passed back to every function below; not looked at here. */
	void *owner;

	/* Returns the next bit, 0 or 1. */
	int (*read_bit)(void *owner);

	/* Returns the next `count` bits, the first one highest.  `count` is 1..15. */
	int (*read_bits)(void *owner, int count);

	/*
	 * Returns the value, 0..255, of the next code of the scan's AC table.
	 * For a code the table does not have, the owner reports it and returns 0.
	 */
	int (*read_code)(void *owner);
};

/*
 * What one AC scan covers, and what carries over from block to block.
 *
 * The caller fills it in at the start of a scan, after checking the ranges
 * given here, and passes the same one for every block of the scan.
 */
struct zjpeg_band {
	/* The first and the last zigzag index of the band: 1 <= first <= last <= 63. */
	int first;
	int last;

	/* The bit position this scan sends, 0..13. */
	int shift;

	/*
	 * How many of the blocks still to come hold no further code.
	 *
	 * The caller sets it to zero at the start of a scan and of every restart
	 * interval.  The functions below keep it from 0 to ZJPEG_BAND_RUN_MAX.
	 */
	uint32_t blocks_without_codes;
};

/*
 * Decodes one block in the first scan of a band (ITU-T T.81 (09/92) G.1.2.2).
 *
 * Input: `coefficient` points to the block's 64 coefficients in natural order.
 * Those of the band are zero before the call.  The caller does not call this
 * for a block that starts after the data has already run out.
 *
 * Output: the coefficients of the band, and band->blocks_without_codes.
 *
 * Damaged data never makes it write outside the 64 coefficients or run
 * forever.  A coefficient whose run of zeros leads past the band is still
 * stored where the run leads, or at index 63 when it leads further, and the
 * block ends there.  A value too large for its type wraps around.  The DC
 * coefficient is never changed.
 */
void zjpeg_band_decode_first(struct zjpeg_band *band, const struct zjpeg_bit_source *source, int16_t *coefficient);

/*
 * Adds one bit of precision to one block of a band (ITU-T T.81 (09/92) G.1.2.3
 * and Figure G.7).
 *
 * Input: as for zjpeg_band_decode_first(), except that the coefficients hold
 * what the earlier scans of the band left.
 *
 * Output: the coefficients of the band, and band->blocks_without_codes.
 *
 * Returns 0, or 1 when the block held a code that announces more than one bit
 * for a new coefficient.  The block is complete in both cases, and reporting
 * the damage is the caller's work.
 *
 * Damaged data never makes it write outside the 64 coefficients or run
 * forever.  A new coefficient for which the band has no free place left is
 * stored at the index after the band, or at index 63, and the block ends there.
 * The DC coefficient is never changed.
 */
int zjpeg_band_refine(struct zjpeg_band *band, const struct zjpeg_bit_source *source, int16_t *coefficient);

#endif
