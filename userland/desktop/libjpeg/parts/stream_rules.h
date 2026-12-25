/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rules for reading a JPEG file that need no state of the decoder.
 *
 * They are kept apart from the decoder so that each can be checked against its
 * whole range of inputs.  The caller owns the input data and does the reading,
 * the reporting and the decoding that follow from an answer.
 */

#ifndef ZJPEG_STREAM_RULES_H
#define ZJPEG_STREAM_RULES_H

#include <stddef.h>
#include <stdint.h>

/* What the header reader does with a marker found between segments. */
enum zjpeg_marker_kind {
	/* The marker stands alone and means nothing here. */
	ZJPEG_MARKER_IGNORE,

	/* A length and contents follow, and nothing in them is needed. */
	ZJPEG_MARKER_SKIP_SEGMENT,

	/* The decoder has a routine for this marker. */
	ZJPEG_MARKER_HANDLE,

	/* A frame header of a coding process the decoder does not have. */
	ZJPEG_MARKER_BAD_FRAME,

	/* A marker that cannot occur in a file the decoder understands. */
	ZJPEG_MARKER_BAD
};

/* What the scan decoder does with a marker found where a restart is due. */
enum zjpeg_restart_action {
	/* Take it as the restart that is due and decode what follows it. */
	ZJPEG_RESTART_ACCEPT,

	/* Leave it in place, and decode the interval as if its data were missing. */
	ZJPEG_RESTART_KEEP,

	/* Drop it, find the next marker, and ask again. */
	ZJPEG_RESTART_DISCARD
};

/*
 * The part of a search for a marker that lasts when the input runs out.
 *
 * The caller sets every member to zero before a search and passes the same one
 * until the marker is found.
 */
struct zjpeg_marker_search {
	/* Nonzero after the FF byte that may begin a marker. */
	int after_prefix;

	/*
	 * How many stray bytes were passed over.  FF bytes that only fill are not
	 * counted.  A FF byte followed by zero counts as two.  The count stops at
	 * its largest value.
	 */
	uint32_t skipped;
};

/*
 * Finds the size at which one component's blocks are transformed (ITU-T T.81
 * (09/92) A.1.1 relates the sampling factors to the component sizes).
 *
 * Input: `image_scale` is the size of the output in eighths: 8, 4, 2 or 1.
 * `across` and `down` are the component's sampling factors, and `max_across`
 * and `max_down` the largest ones of the frame.  All four are 1..4, and the
 * component's are not larger than the largest.
 *
 * Returns the number of samples on the side of a block: `image_scale` times a
 * power of two, at most 8, and the largest one for which both of
 *
 *	max_across * image_scale / (across * result)
 *	max_down * image_scale / (down * result)
 *
 * are whole numbers.  They are how many output samples each sample then covers.
 * Returns -1 when not even `image_scale` itself gives whole numbers.
 */
int zjpeg_component_scale(int image_scale, int across, int down, int max_across, int max_down);

/*
 * Classifies a marker found between segments (ITU-T T.81 (09/92) Table B.1).
 *
 * Input: the marker's second byte, 0..255.
 *
 * Returns:
 *	ZJPEG_MARKER_IGNORE for TEM and the restart markers;
 *	ZJPEG_MARKER_SKIP_SEGMENT for DNL;
 *	ZJPEG_MARKER_BAD_FRAME for the frame headers of lossless and hierarchical
 *	coding (C3, C5..C7, CB, CD..CF) and for JPG (C8);
 *	ZJPEG_MARKER_HANDLE for the other frame headers (C0..C2, C9, CA), DHT, DAC,
 *	DQT, DRI, SOS, SOI, EOI, COM and the APPn markers, where the caller decides
 *	whether the marker is allowed at this point and whether its contents matter;
 *	ZJPEG_MARKER_BAD for everything else, which includes 0 and 255.
 */
enum zjpeg_marker_kind zjpeg_marker_classify(int marker);

/*
 * Finds the next marker (ITU-T T.81 (09/92) B.1.1.2).
 *
 * Input: `length` bytes at `data`, which may be NULL when `length` is zero.  The
 * input may be cut anywhere, so that each call gets the next piece.
 *
 * Output: `*used` is how many bytes of this piece are done with, including the
 * marker when it is found, and `*search` is brought up to date.
 *
 * Returns the marker's second byte, 1..254, or -1 when it is not in this piece.
 */
int zjpeg_marker_find(struct zjpeg_marker_search *search, const uint8_t *data, size_t length, size_t *used);

/*
 * Decides what to do with a marker found where a restart is due (ITU-T T.81
 * (09/92) B.2.1 numbers the restart markers modulo 8).
 *
 * Input: the marker's second byte, 1..254, and the number of the restart that is
 * due, 0..7.
 *
 * A restart marker is compared by how far its number is ahead of the one due,
 * modulo 8.  Returns ZJPEG_RESTART_ACCEPT for 0, 3, 4 and 5, ZJPEG_RESTART_KEEP
 * for 1 and 2, and ZJPEG_RESTART_DISCARD for 6 and 7.  For any other marker it
 * returns ZJPEG_RESTART_DISCARD below C0 and ZJPEG_RESTART_KEEP from C0 on.
 *
 * Every marker but the restart that is due deserves a warning, whatever the
 * action is; the caller gives it.
 */
enum zjpeg_restart_action zjpeg_restart_decide(int marker, int expected);

#endif
