/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The conditions the decoder reports, and what it says about each.
 */

#include "notice.h"

/*
 * The text of every condition, indexed by its number.
 *
 * Each entry names its number, so that a text cannot slide to a neighbouring
 * condition when the list changes.  The table is constant for the life of the
 * program, so every thread may read it without a lock.  Every conversion takes
 * an int, and the comments name what the numbers are.
 */
const char *const zjpeg_notice_text[ZJPEG_NOTICE_COUNT] = {
	/* The number that stands in for one outside this list. */
	[ZJPEG_NOTICE_UNKNOWN] = "jpeg: internal message %d has no text",

	/* The version expected and the version passed. */
	[ZJPEG_NOTICE_API_VERSION] = "jpeg: header version %d expected, caller was built with %d",

	/* The size here and the size the caller passed. */
	[ZJPEG_NOTICE_API_SIZE] = "jpeg: state structure is %d bytes here, caller passed %d",

	/* The state the object is in. */
	[ZJPEG_NOTICE_API_ORDER] = "jpeg: this call is not allowed in state %d",

	/* The conditions of the surroundings, which carry no number. */
	[ZJPEG_NOTICE_NO_MEMORY] = "jpeg: the system has no memory left for this image",
	[ZJPEG_NOTICE_NO_INPUT] = "jpeg: the input is empty",

	/* The two bytes the input starts with. */
	[ZJPEG_NOTICE_NOT_JPEG] = "jpeg: input starts with %02x %02x instead of an SOI marker",

	/* A part of the file that may appear only once. */
	[ZJPEG_NOTICE_SECOND_SOI] = "jpeg: another SOI marker inside the image",
	[ZJPEG_NOTICE_SECOND_FRAME] = "jpeg: more than one frame header",

	/* The marker of the frame header, and the bits of a sample. */
	[ZJPEG_NOTICE_FRAME_KIND] = "jpeg: frame type %02x is not supported",
	[ZJPEG_NOTICE_PRECISION] = "jpeg: %d-bit samples are not supported",

	/* The size of the image; the numbers are the limits that were passed. */
	[ZJPEG_NOTICE_EMPTY_IMAGE] = "jpeg: image has no samples",
	[ZJPEG_NOTICE_TOO_LARGE] = "jpeg: image side is longer than %d",
	[ZJPEG_NOTICE_COMPONENTS] = "jpeg: %d components, at most %d supported",

	/* The sampling factors of the frame header. */
	[ZJPEG_NOTICE_SAMPLING] = "jpeg: sampling factor out of range",
	[ZJPEG_NOTICE_SAMPLING_RATIO] = "jpeg: component sampling ratio is not a whole number",

	/* The shape and the order of the segments; the number is a marker. */
	[ZJPEG_NOTICE_SEGMENT_LENGTH] = "jpeg: segment length does not match its contents",
	[ZJPEG_NOTICE_UNKNOWN_MARKER] = "jpeg: marker code %02x cannot be handled at this point",
	[ZJPEG_NOTICE_SCAN_BEFORE_FRAME] = "jpeg: scan header before the frame header",
	[ZJPEG_NOTICE_NO_SCAN] = "jpeg: end of image reached without any scan",

	/* The component id a scan asks for. */
	[ZJPEG_NOTICE_SCAN_COMPONENT] = "jpeg: scan refers to component id %d, which is not in the frame",

	/* The first and last coefficient and the two bit positions of a scan. */
	[ZJPEG_NOTICE_SCAN_PARAMETERS] = "jpeg: bad progressive scan range Ss=%d Se=%d Ah=%d Al=%d",

	/* The number of a quantization or Huffman table. */
	[ZJPEG_NOTICE_QUANT_INDEX] = "jpeg: quantization table number %d is out of range",
	[ZJPEG_NOTICE_QUANT_MISSING] = "jpeg: the file uses quantization table %d without giving it",
	[ZJPEG_NOTICE_HUFFMAN_INDEX] = "jpeg: Huffman table number %d is out of range",
	[ZJPEG_NOTICE_HUFFMAN_TABLE] = "jpeg: Huffman table lengths are inconsistent",
	[ZJPEG_NOTICE_HUFFMAN_MISSING] = "jpeg: the file uses Huffman table %d without giving it",

	/* What the decoder cannot do. */
	[ZJPEG_NOTICE_MCU_TOO_BIG] = "jpeg: too many blocks in one MCU",
	[ZJPEG_NOTICE_ARITHMETIC] = "jpeg: arithmetic coding is not supported",

	/* The two color spaces, and the two halves of the scale fraction. */
	[ZJPEG_NOTICE_COLOR_CONVERSION] = "jpeg: no conversion from color space %d to %d",
	[ZJPEG_NOTICE_SCALE] = "jpeg: scale %d/%d is not supported",

	/* The application asked to finish too early. */
	[ZJPEG_NOTICE_OUTPUT_INCOMPLETE] = "jpeg: finish requested before all rows were read",

	/* Warnings about rows and about where the input ends. */
	[ZJPEG_NOTICE_READ_PAST_END] = "jpeg: no more rows in this image",
	[ZJPEG_NOTICE_INPUT_ENDS] = "jpeg: input ends before the EOI marker",

	/* The count of bytes passed over and the marker that followed them. */
	[ZJPEG_NOTICE_SKIPPED_BYTES] = "jpeg: skipped %d stray bytes before marker %02x",

	/* Damage in the compressed data. */
	[ZJPEG_NOTICE_SCAN_DATA_ENDS] = "jpeg: scan data ends early",
	[ZJPEG_NOTICE_BAD_CODE] = "jpeg: invalid Huffman code in scan data",
	[ZJPEG_NOTICE_BAD_REFINEMENT] = "jpeg: invalid refinement code in scan data",

	/* The marker found and the number of the restart that was due. */
	[ZJPEG_NOTICE_RESTART_MISMATCH] = "jpeg: found marker %02x while waiting for restart %d",

	/* Scan headers that are odd but can be decoded. */
	[ZJPEG_NOTICE_SEQUENTIAL_RANGE] = "jpeg: sequential scan carries progressive parameters",
	[ZJPEG_NOTICE_SCAN_HISTORY] = "jpeg: scan does not follow the earlier scans of component %d, coefficient %d",

	/* The transform number of the Adobe segment. */
	[ZJPEG_NOTICE_ADOBE_TRANSFORM] = "jpeg: the Adobe segment asks for color transform %d, which has no meaning here",

	/* Too many scans in one image. */
	[ZJPEG_NOTICE_SCAN_LIMIT] = "jpeg: stopped after %d scans"
};

/*
 * Tells whether decoding goes on after a condition.
 */
int
zjpeg_notice_is_warning(
	int notice)
{
	/* Everything before the first warning is an error, and so is a number below the list. */
	if (notice < ZJPEG_NOTICE_READ_PAST_END)
		return 0;

	/* A number past the last warning is not in the list, which makes it an error. */
	if (notice > ZJPEG_NOTICE_SCAN_LIMIT)
		return 0;

	/* Succeeded: the condition is a warning. */
	return 1;
}
