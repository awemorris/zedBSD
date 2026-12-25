/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The markers of a JPEG file: SOI, the frame (SOF0, SOF1
 * and SOF2, Huffman with 8-bit samples), the tables (DQT, DHT), the
 * restart interval (DRI), the scan header (SOS), and the APP0 (JFIF) and
 * APP14 (Adobe) markers whose facts decide the colour space.  APPn and
 * COM segments are kept when the program asked (jpeg_save_markers) and
 * skipped otherwise; the other frame types are refused.  Finding a marker
 * and telling its kind are parts/stream_rules.c's.
 */

#include "internal.h"
#include "parts/stream_rules.h"

#include <string.h>

/* The markers (the byte after 0xFF; ITU-T T.81 (09/92) Table B.1). */
#define JPEG_SOF0		0xC0
#define JPEG_SOF1		0xC1
#define JPEG_SOF2		0xC2
#define JPEG_DHT		0xC4
#define JPEG_SOF9		0xC9
#define JPEG_SOF10		0xCA
#define JPEG_DAC		0xCC
#define JPEG_SOI		0xD8
#define JPEG_SOS		0xDA
#define JPEG_DQT		0xDB
#define JPEG_DRI		0xDD
#define JPEG_APP14		0xEE
#define JPEG_APP15		0xEF

/* The most blocks in one MCU of an interleaved scan (T.81 B.2.3). */
#define JPEG_MCU_BLOCKS_MAX	10

/*
 * The bytes of an APP0 (JFIF, ITU-T T.871 (05/2011) 10.1) and an APP14
 * (Adobe's published description of its APP14 marker) segment that say what
 * it is.
 */
#define JPEG_JFIF_HEAD		14
#define JPEG_ADOBE_HEAD		12

static void jpeg_compat_refill(j_decompress_ptr cinfo);
static boolean jpeg_compat_input_left(j_decompress_ptr cinfo);
static int jpeg_compat_marker_after_rows(j_decompress_ptr cinfo);
static boolean jpeg_compat_skip_after_rows(j_decompress_ptr cinfo);
static unsigned jpeg_compat_read_word(j_decompress_ptr cinfo);
static unsigned jpeg_compat_segment_length(j_decompress_ptr cinfo);
static unsigned jpeg_compat_skipped_length(j_decompress_ptr cinfo);
static void jpeg_compat_skip_segment(j_decompress_ptr cinfo, unsigned length);
static void jpeg_compat_read_frame(j_decompress_ptr cinfo, int marker);
static void jpeg_compat_read_scan(j_decompress_ptr cinfo);
static void jpeg_compat_bind_scan_component(j_decompress_ptr cinfo, int position, int identifier);
static void jpeg_compat_check_scan_values(j_decompress_ptr cinfo);
static void jpeg_compat_check_scan_order(j_decompress_ptr cinfo);
static void jpeg_compat_read_dqt(j_decompress_ptr cinfo);
static void jpeg_compat_read_dht(j_decompress_ptr cinfo);
static void jpeg_compat_read_dac(j_decompress_ptr cinfo);
static void jpeg_compat_read_dri(j_decompress_ptr cinfo);
static void jpeg_compat_read_other(j_decompress_ptr cinfo, int marker);
static void jpeg_compat_save_segment(j_decompress_ptr cinfo, int marker, unsigned length, unsigned char *head, size_t head_size);
static int jpeg_compat_saved_kind(int marker);
static void jpeg_compat_parse_app0(j_decompress_ptr cinfo, const unsigned char *head);
static void jpeg_compat_parse_app14(j_decompress_ptr cinfo, const unsigned char *head);

/*
 * Reads the next byte of the source (EOI once a program's own source has
 * nothing more).
 */
int
jpeg_compat_fetch_source_byte(
	j_decompress_ptr cinfo)
{
	struct jpeg_source_mgr *source;
	int byte;

	/* More bytes when the buffer is empty. */
	source = cinfo->src;
	if (source->bytes_in_buffer == 0)
		jpeg_compat_refill(cinfo);

	/* Succeeded: the byte. */
	byte = *source->next_input_byte;
	source->next_input_byte++;
	source->bytes_in_buffer--;
	return byte;
}

/*
 * Asks for the APPn or COM markers of a kind to be kept in marker_list
 * (up to length_limit bytes of each; 0 keeps none), before
 * jpeg_read_header.
 */
void
jpeg_save_markers(
	j_decompress_ptr cinfo,
	int marker_code,
	unsigned int length_limit)
{
	int kind;

	/* Only APP0 to APP15 and COM can be kept. */
	kind = jpeg_compat_saved_kind(marker_code);
	if (kind < 0)
		jpeg_compat_fail_number((j_common_ptr)cinfo, ZJPEG_NOTICE_UNKNOWN_MARKER, marker_code, 0);

	/* The limit, remembered for the markers read from now on. */
	cinfo->master->save_limit[kind] = length_limit;
}

/*
 * Reads markers and their segments up to the next SOS (whose header is
 * read) or EOI.  in_image is 0 for the markers before the first scan
 * (starting with SOI) and 1 between scans (starting with the marker the
 * entropy decoder met, if any).  Returns JPEG_SOS or JPEG_EOI.
 */
int
jpeg_compat_process_segments(
	j_decompress_ptr cinfo,
	int in_image)
{
	struct jpeg_decomp_master *master;
	enum zjpeg_marker_kind kind;
	unsigned length;
	int first;
	int second;
	int marker;

	/* The file starts with SOI. */
	master = cinfo->master;
	if (!in_image) {
		first = jpeg_compat_fetch_source_byte(cinfo);
		second = jpeg_compat_fetch_source_byte(cinfo);
		if (first != 0xFF || second != JPEG_SOI)
			jpeg_compat_fail_number((j_common_ptr)cinfo, ZJPEG_NOTICE_NOT_JPEG, first, second);
		master->has_read_end = FALSE;
	}

	/* Each marker until a scan or the end of the image. */
	for (;;) {
		marker = master->marker;
		master->marker = 0;
		if (marker == 0)
			marker = jpeg_compat_advance_to_marker(cinfo);

		/* A marker that stands alone or only has to be passed over. */
		kind = zjpeg_marker_classify(marker);
		if (kind == ZJPEG_MARKER_IGNORE)
			continue;
		if (kind == ZJPEG_MARKER_SKIP_SEGMENT) {
			length = jpeg_compat_skipped_length(cinfo);
			jpeg_compat_skip_segment(cinfo, length);
			continue;
		}

		/* A frame this library has no decoding for, or a marker no file may hold. */
		if (kind == ZJPEG_MARKER_BAD_FRAME)
			jpeg_compat_fail_number((j_common_ptr)cinfo, ZJPEG_NOTICE_FRAME_KIND, marker, 0);
		if (kind == ZJPEG_MARKER_BAD)
			jpeg_compat_fail_number((j_common_ptr)cinfo, ZJPEG_NOTICE_UNKNOWN_MARKER, marker, 0);

		/* The markers the decoder reads. */
		switch (marker) {
		case JPEG_SOF0:
		case JPEG_SOF1:
		case JPEG_SOF2:
			jpeg_compat_read_frame(cinfo, marker);
			break;
		case JPEG_SOF9:
		case JPEG_SOF10:
			jpeg_compat_fail((j_common_ptr)cinfo, ZJPEG_NOTICE_ARITHMETIC);
			break;
		case JPEG_DAC:
			jpeg_compat_read_dac(cinfo);
			break;
		case JPEG_DHT:
			jpeg_compat_read_dht(cinfo);
			break;
		case JPEG_DQT:
			jpeg_compat_read_dqt(cinfo);
			break;
		case JPEG_DRI:
			jpeg_compat_read_dri(cinfo);
			break;
		case JPEG_SOS:
			if (!master->frame_seen)
				jpeg_compat_fail((j_common_ptr)cinfo, ZJPEG_NOTICE_SCAN_BEFORE_FRAME);
			jpeg_compat_read_scan(cinfo);
			return JPEG_SOS;
		case JPEG_EOI:
			master->has_read_end = TRUE;
			return JPEG_EOI;
		case JPEG_SOI:
			jpeg_compat_fail((j_common_ptr)cinfo, ZJPEG_NOTICE_SECOND_SOI);
			break;
		default:
			/* APPn and COM: kept when asked, and JFIF and Adobe read. */
			jpeg_compat_read_other(cinfo, marker);
			break;
		}
	}
}

/* Finds the next marker, skipping (and reporting) any bytes before it and the 0xFF fill. */
int
jpeg_compat_advance_to_marker(
	j_decompress_ptr cinfo)
{
	struct zjpeg_marker_search search;
	struct jpeg_source_mgr *source;
	size_t used;
	int marker;

	/* Searches the source's buffer, a buffer at a time, until a marker ends the search. */
	source = cinfo->src;
	memset(&search, 0, sizeof(search));
	do {
		if (source->bytes_in_buffer == 0)
			jpeg_compat_refill(cinfo);
		marker = zjpeg_marker_find(&search, source->next_input_byte, source->bytes_in_buffer, &used);
		source->next_input_byte += used;
		source->bytes_in_buffer -= used;
	} while (marker < 0);

	/* Garbage before the marker is corrupt data, but decoding goes on. */
	if (search.skipped != 0) {
		cinfo->err->msg_parm.i[0] = (int)search.skipped;
		cinfo->err->msg_parm.i[1] = marker;
		jpeg_compat_warn((j_common_ptr)cinfo, ZJPEG_NOTICE_SKIPPED_BYTES);
	}

	/* Succeeded: the marker's code. */
	return marker;
}

/*
 * Reads the rest of an image whose rows have all been given out, up to its EOI.
 *
 * The next image in the stream starts right behind EOI, so that is where reading
 * must stop.  If EOI was read before, nothing is read here.
 *
 * Nothing found on the way is used, and nothing is an error: ITU-T T.81 (09/92)
 * B.2.1 allows only EOI behind the last scan and its DNL segment, so all else is
 * damage that the picture does not depend on.  Bytes between markers are skipped
 * with the usual warning.
 *
 * A marker segment is passed over by its length (B.1.1.4), because its content may
 * hold an EOI of its own, as the thumbnail in an APP1 segment does.  A length
 * below 2 counts as 2.  Markers that stand alone, and markers for which T.81
 * defines no content in such a file, are passed over as two bytes.
 *
 * The marker that stopped a scan which lacked data is passed over as two bytes
 * too, unless it is EOI.  It most likely is a damaged piece of the scan data, and
 * the bytes behind it are no length; believing them could skip the real EOI and
 * part of the next image.
 *
 * Running out of input ends the image like EOI.  That is also so if
 * fill_input_buffer returns FALSE or supplies no byte.
 */
void
jpeg_compat_skip_to_eoi(
	j_decompress_ptr cinfo)
{
	struct jpeg_decomp_master *master;
	enum zjpeg_marker_kind kind;
	boolean two_bytes_only;
	boolean skipped;
	int marker;

	/* The image may already have been read to its end. */
	master = cinfo->master;
	if (master->has_read_end)
		return;

	/* Starts with the marker that ended the scan data, if the scan met one. */
	two_bytes_only = FALSE;
	marker = master->marker;
	master->marker = 0;
	if (marker != 0) {
		two_bytes_only = master->scan_was_cut_short;
	} else {
		marker = jpeg_compat_marker_after_rows(cinfo);
	}

	/* Passes over one marker after another until EOI or the end of the input. */
	while (marker >= 0 && marker != JPEG_EOI) {
		/* A restart or other lone marker, and one without defined content, has no length. */
		kind = zjpeg_marker_classify(marker);
		if (kind == ZJPEG_MARKER_IGNORE) {
			two_bytes_only = TRUE;
		} else if (kind == ZJPEG_MARKER_BAD) {
			two_bytes_only = TRUE;
		} else if (marker == JPEG_SOI) {
			two_bytes_only = TRUE;
		}

		/* Any other marker's segment is skipped whole. */
		if (!two_bytes_only) {
			skipped = jpeg_compat_skip_after_rows(cinfo);
			if (!skipped)
				break;
		}

		/* Only the marker that stopped the scan is taken as two bytes on account of the data. */
		two_bytes_only = FALSE;
		marker = jpeg_compat_marker_after_rows(cinfo);
	}

	master->has_read_end = TRUE;
}

/*
 * Fills an empty buffer of the source.  A source with nothing more to give
 * (or one that suspends) reads as EOI.
 */
static void
jpeg_compat_refill(
	j_decompress_ptr cinfo)
{
	struct jpeg_source_mgr *source;
	struct jpeg_decomp_master *master;
	boolean filled;

	/* The source's next bytes. */
	source = cinfo->src;
	filled = source->fill_input_buffer(cinfo);
	if (filled && source->bytes_in_buffer != 0)
		return;

	/* The file is cut: reported once, and ended with EOI. */
	master = cinfo->master;
	if (!master->eof_warned)
		jpeg_compat_warn((j_common_ptr)cinfo, ZJPEG_NOTICE_INPUT_ENDS);
	master->eof_warned = 1;
	master->end_of_input_marker[0] = 0xFF;
	master->end_of_input_marker[1] = JPEG_EOI;
	source->next_input_byte = master->end_of_input_marker;
	source->bytes_in_buffer = sizeof(master->end_of_input_marker);
}

/*
 * Tells whether the source has a byte in hand, asking it for more if not.  Unlike
 * jpeg_compat_refill it stands in no EOI and warns of nothing: after the rows,
 * the end of the input simply ends the image.
 */
static boolean
jpeg_compat_input_left(
	j_decompress_ptr cinfo)
{
	struct jpeg_source_mgr *source;
	boolean filled;

	/* Bytes that are in hand already. */
	source = cinfo->src;
	if (source->bytes_in_buffer != 0)
		return TRUE;

	/* Asks for more; a source may refuse, or give nothing. */
	filled = (*source->fill_input_buffer)(cinfo);
	if (!filled)
		return FALSE;
	if (source->bytes_in_buffer == 0)
		return FALSE;

	/* Succeeded: there is at least one byte. */
	return TRUE;
}

/* Finds the next marker behind the rows, warning of stray bytes; returns -1 when the input ends first. */
static int
jpeg_compat_marker_after_rows(
	j_decompress_ptr cinfo)
{
	struct zjpeg_marker_search search;
	struct jpeg_source_mgr *source;
	boolean left;
	size_t used;
	int marker;

	/* Searches the source's buffer, a buffer at a time, until a marker or the end. */
	source = cinfo->src;
	memset(&search, 0, sizeof(search));
	do {
		left = jpeg_compat_input_left(cinfo);
		if (!left)
			return -1;

		marker = zjpeg_marker_find(&search, source->next_input_byte, source->bytes_in_buffer, &used);
		source->next_input_byte += used;
		source->bytes_in_buffer -= used;
	} while (marker < 0);

	/* Stray bytes before the marker are damage that changes nothing. */
	if (search.skipped != 0) {
		cinfo->err->msg_parm.i[0] = (int)search.skipped;
		cinfo->err->msg_parm.i[1] = marker;
		jpeg_compat_warn((j_common_ptr)cinfo, ZJPEG_NOTICE_SKIPPED_BYTES);
	}

	/* Succeeded: the marker's code. */
	return marker;
}

/* Skips the segment behind a marker by its length; returns FALSE when the input ends inside the length. */
static boolean
jpeg_compat_skip_after_rows(
	j_decompress_ptr cinfo)
{
	struct jpeg_source_mgr *source;
	boolean left;
	unsigned int length;
	int index;

	/* Takes the two bytes of the length, the high one first (ITU-T T.81 (09/92) B.1.1.4). */
	source = cinfo->src;
	length = 0;
	for (index = 0; index < 2; index++) {
		left = jpeg_compat_input_left(cinfo);
		if (!left)
			return FALSE;

		length = (length << 8) | (unsigned int)*source->next_input_byte;
		source->next_input_byte++;
		source->bytes_in_buffer--;
	}

	/* The length counts its own two bytes; what is left of the segment is the source's to skip. */
	if (length > 2U)
		(*source->skip_input_data)(cinfo, (long)(length - 2U));

	/* Succeeded: the source stands behind the segment. */
	return TRUE;
}

/* Reads a big-endian 16-bit word. */
static unsigned
jpeg_compat_read_word(
	j_decompress_ptr cinfo)
{
	unsigned high;
	unsigned low;

	/* The high byte, then the low one. */
	high = (unsigned)jpeg_compat_fetch_source_byte(cinfo);
	low = (unsigned)jpeg_compat_fetch_source_byte(cinfo);
	return (high << 8) | low;
}

/* Reads a segment's length and returns the bytes that follow it (the length counts its own two). */
static unsigned
jpeg_compat_segment_length(
	j_decompress_ptr cinfo)
{
	unsigned length;

	/* A length under 2 is corrupt. */
	length = jpeg_compat_read_word(cinfo);
	if (length < 2U)
		jpeg_compat_fail((j_common_ptr)cinfo, ZJPEG_NOTICE_SEGMENT_LENGTH);

	/* Succeeded: the bytes after the length. */
	return length - 2U;
}

/*
 * Reads the length of a segment whose contents do not decide the decoding
 * (APPn, COM and DNL); a length under 2 counts as an empty segment.
 */
static unsigned
jpeg_compat_skipped_length(
	j_decompress_ptr cinfo)
{
	unsigned length;

	/* A length that cannot even count itself has nothing after it. */
	length = jpeg_compat_read_word(cinfo);
	if (length < 2U)
		return 0;

	/* Succeeded: the bytes after the length. */
	return length - 2U;
}

/* Skips the rest of a segment. */
static void
jpeg_compat_skip_segment(
	j_decompress_ptr cinfo,
	unsigned length)
{
	/* One byte at a time (the segments skipped are short). */
	while (length > 0) {
		jpeg_compat_fetch_source_byte(cinfo);
		length--;
	}
}

/* Reads SOF0, SOF1 or SOF2: the precision, the size and each component's sampling and table (ITU-T T.81 (09/92) B.2.2). */
static void
jpeg_compat_read_frame(
	j_decompress_ptr cinfo,
	int marker)
{
	struct jpeg_decomp_master *master;
	jpeg_component_info *component;
	unsigned length;
	int sampling;
	int index;

	/* An image has one frame. */
	master = cinfo->master;
	if (master->frame_seen)
		jpeg_compat_fail((j_common_ptr)cinfo, ZJPEG_NOTICE_SECOND_FRAME);

	/* The frame's header. */
	length = jpeg_compat_segment_length(cinfo);
	cinfo->data_precision = jpeg_compat_fetch_source_byte(cinfo);
	cinfo->image_height = jpeg_compat_read_word(cinfo);
	cinfo->image_width = jpeg_compat_read_word(cinfo);
	cinfo->num_components = jpeg_compat_fetch_source_byte(cinfo);

	/* 8-bit samples, a size given in the frame, and 1, 3 or 4 components. */
	if (cinfo->data_precision != 8)
		jpeg_compat_fail_number((j_common_ptr)cinfo, ZJPEG_NOTICE_PRECISION, cinfo->data_precision, 0);
	if (cinfo->image_height == 0 || cinfo->image_width == 0 || cinfo->num_components == 0)
		jpeg_compat_fail((j_common_ptr)cinfo, ZJPEG_NOTICE_EMPTY_IMAGE);
	if (cinfo->image_height > (JDIMENSION)JPEG_MAX_DIMENSION || cinfo->image_width > (JDIMENSION)JPEG_MAX_DIMENSION)
		jpeg_compat_fail_number((j_common_ptr)cinfo, ZJPEG_NOTICE_TOO_LARGE, (int)JPEG_MAX_DIMENSION, 0);
	if (cinfo->num_components != 1 && cinfo->num_components != 3 && cinfo->num_components != 4)
		jpeg_compat_fail_number((j_common_ptr)cinfo, ZJPEG_NOTICE_COMPONENTS, cinfo->num_components, JPEG_COMPONENTS_MAX);
	if (length != 6U + 3U * (unsigned)cinfo->num_components)
		jpeg_compat_fail((j_common_ptr)cinfo, ZJPEG_NOTICE_SEGMENT_LENGTH);

	/* Each component's identity, sampling (1 to 4) and quantization table. */
	for (index = 0; index < cinfo->num_components; index++) {
		component = &master->components[index];
		memset(component, 0, sizeof(*component));
		component->component_index = index;
		component->component_id = jpeg_compat_fetch_source_byte(cinfo);
		sampling = jpeg_compat_fetch_source_byte(cinfo);
		component->h_samp_factor = sampling >> 4;
		component->v_samp_factor = sampling & 15;
		component->quant_tbl_no = jpeg_compat_fetch_source_byte(cinfo);
		if (component->h_samp_factor < 1 || component->h_samp_factor > 4 ||
		    component->v_samp_factor < 1 || component->v_samp_factor > 4)
			jpeg_compat_fail((j_common_ptr)cinfo, ZJPEG_NOTICE_SAMPLING);
		component->component_needed = TRUE;
		component->DCT_scaled_size = DCTSIZE;
	}

	/* No component has a table of its own or a history of scans yet. */
	memset(master->has_own_quantizer, 0, sizeof(master->has_own_quantizer));
	memset(master->next_high_position, 0, sizeof(master->next_high_position));
	memset(master->has_first_dc_scan, 0, sizeof(master->has_first_dc_scan));

	/* Succeeded: the frame is known, progressive for SOF2. */
	cinfo->comp_info = master->components;
	cinfo->progressive_mode = FALSE;
	if (marker == JPEG_SOF2)
		cinfo->progressive_mode = TRUE;
	cinfo->arith_code = FALSE;
	master->frame_seen = 1;
}

/* Reads SOS: the scan's components and their Huffman tables, and the spectral selection (ITU-T T.81 (09/92) B.2.3). */
static void
jpeg_compat_read_scan(
	j_decompress_ptr cinfo)
{
	struct jpeg_decomp_master *master;
	jpeg_component_info *component;
	unsigned length;
	int count;
	int index;
	int identity;
	int tables;
	int approximation;
	int blocks;

	/* The number of components (1 to 4, among the frame's). */
	master = cinfo->master;
	length = jpeg_compat_segment_length(cinfo);
	count = jpeg_compat_fetch_source_byte(cinfo);
	if (count < 1 || count > MAX_COMPS_IN_SCAN || count > cinfo->num_components)
		jpeg_compat_fail_number((j_common_ptr)cinfo, ZJPEG_NOTICE_COMPONENTS, count, cinfo->num_components);
	if (length != 4U + 2U * (unsigned)count)
		jpeg_compat_fail((j_common_ptr)cinfo, ZJPEG_NOTICE_SEGMENT_LENGTH);

	/* Each component's identity and its DC and AC tables. */
	blocks = 0;
	for (index = 0; index < count; index++) {
		identity = jpeg_compat_fetch_source_byte(cinfo);
		tables = jpeg_compat_fetch_source_byte(cinfo);
		jpeg_compat_bind_scan_component(cinfo, index, identity);
		component = &master->components[master->scan_components[index]];
		component->dc_tbl_no = tables >> 4;
		component->ac_tbl_no = tables & 15;
		blocks += component->h_samp_factor * component->v_samp_factor;
	}

	/* An MCU of several components holds a limited number of blocks. */
	if (count > 1 && blocks > JPEG_MCU_BLOCKS_MAX)
		jpeg_compat_fail((j_common_ptr)cinfo, ZJPEG_NOTICE_MCU_TOO_BIG);

	/* The spectral selection and the successive approximation (high bits, low bits). */
	master->scan_count = count;
	master->spectral_start = jpeg_compat_fetch_source_byte(cinfo);
	master->spectral_end = jpeg_compat_fetch_source_byte(cinfo);
	approximation = jpeg_compat_fetch_source_byte(cinfo);
	master->approximation = approximation;

	/* A sequential scan is the whole block, once; other values are reported and ignored. */
	if (!cinfo->progressive_mode) {
		if (master->spectral_start != 0 || master->spectral_end != DCTSIZE2 - 1 || approximation != 0)
			jpeg_compat_warn((j_common_ptr)cinfo, ZJPEG_NOTICE_SEQUENTIAL_RANGE);
	}

	/* A progressive scan's values and its place among the earlier scans are checked. */
	if (cinfo->progressive_mode) {
		jpeg_compat_check_scan_values(cinfo);
		jpeg_compat_check_scan_order(cinfo);
	}

	/* Succeeded: one more scan. */
	cinfo->input_scan_number++;
}

/*
 * Finds the frame's component for each identifier in a scan header.
 *
 * By ITU-T T.81 (09/92) A.2 and B.2.3 a scan names its components in the order of
 * the frame header, and none twice.  It may leave some out.  So each identifier
 * stands for the first component that has it and comes after the component of the
 * identifier before; the search for the first identifier takes in all components.
 *
 * A file may break the order and still say plainly what it means, so it is
 * decoded: the identifier then stands for the first component that has it and
 * that the scan has not named yet.
 *
 * If there is none, the identifier is unknown or repeated.  The image cannot be
 * decoded, and the error gives the identifier.
 *
 * A frame header that breaks B.2.2 by using one identifier for several components
 * needs no special care: the rule still gives every entry a component of its own.
 * The order of one scan says nothing about that of another.
 */
static void
jpeg_compat_bind_scan_component(
	j_decompress_ptr cinfo,
	int position,
	int identifier)
{
	struct jpeg_decomp_master *master;
	int index;
	int earlier;

	/* The search begins behind the component of the identifier before, if any. */
	master = cinfo->master;
	index = 0;
	if (position > 0)
		index = master->scan_components[position - 1] + 1;

	/* Walks the rest of the frame's components to the one with the identifier. */
	for (; index < cinfo->num_components; index++) {
		if (master->components[index].component_id == identifier)
			break;
	}

	/* Out of the frame's order: takes the first component with it that the scan has not named. */
	if (index >= cinfo->num_components) {
		for (index = 0; index < cinfo->num_components; index++) {
			if (master->components[index].component_id != identifier)
				continue;

			/* Looks for it among the entries before this one. */
			for (earlier = 0; earlier < position; earlier++) {
				if (master->scan_components[earlier] == index)
					break;
			}

			if (earlier == position)
				break;
		}
	}

	/* The identifier is unknown or repeated. */
	if (index >= cinfo->num_components)
		jpeg_compat_fail_number((j_common_ptr)cinfo, ZJPEG_NOTICE_SCAN_COMPONENT, identifier, 0);

	master->scan_components[position] = index;
}

/*
 * Rejects a progressive scan header whose parameters describe no possible scan.
 *
 * By ITU-T T.81 (09/92) B.2.3 and G.1.1.1.1 the DC coefficient is always sent on
 * its own: if Ss is 0, Se is 0 too.  Otherwise Se is from Ss to 63, and the scan
 * has a single component; only DC scans may have more.
 *
 * By G.1.1.1.2 a scan either sends a band for the first time, with Ah of 0, or
 * adds one bit to it, with Ah one above Al.  Al is at most 13, as in Table B.3.
 * Ah has no bound of its own, so Ah of 14 with Al of 13 is let through.
 *
 * A scan that breaks any of this is an error, which gives Ss, Se, Ah and Al.
 *
 * The code follows the steps written above.  The same procedure is also
 * found in libjpeg-turbo 3.1.0 (based on the Independent JPEG Group's
 * software), src/jdphuff.c,
 * start_pass_phuff_decoder().
 */
static void
jpeg_compat_check_scan_values(
	j_decompress_ptr cinfo)
{
	struct jpeg_decomp_master *master;
	int first;
	int last;
	int high;
	int low;
	int possible;

	master = cinfo->master;
	first = master->spectral_start;
	last = master->spectral_end;
	high = master->approximation >> 4;
	low = master->approximation & 15;

	/* The band is either the DC alone, or AC coefficients of one component. */
	possible = 1;
	if (first == 0) {
		if (last != 0)
			possible = 0;
	} else if (last < first) {
		possible = 0;
	} else if (last >= DCTSIZE2) {
		possible = 0;
	} else if (master->scan_count != 1) {
		possible = 0;
	}

	/* The bit positions describe a first scan or one more bit. */
	if (low > 13) {
		possible = 0;
	} else if (high != 0 && high != low + 1) {
		possible = 0;
	}

	/* The message takes all four values; the last two are put in place here. */
	if (!possible) {
		cinfo->err->msg_parm.i[2] = high;
		cinfo->err->msg_parm.i[3] = low;
		jpeg_compat_fail_number((j_common_ptr)cinfo, ZJPEG_NOTICE_SCAN_PARAMETERS, first, last);
	}
}

/*
 * Warns about a progressive scan that does not continue the scans before it.
 *
 * ITU-T T.81 (09/92) G.1.1.1.2: for each coefficient Ah is the Al of the latest
 * scan that carried it, or 0 if there was none.  This also holds for a scan with
 * Ah of 0, so sending a band again is only right if its Al was 0.  G.1.1.1.1:
 * before any AC scan of a component there is a DC scan of it with Ah of 0.
 *
 * Each component of the scan is checked on its own, in the order of the scan
 * header.  It gets at most one warning, with its identifier and one coefficient:
 * 0 if the DC scan is missing, else the lowest zigzag index at which Ah differs.
 *
 * Decoding continues all the same, and the scan counts as the latest one for its
 * coefficients even if it was warned about.  Nothing is remembered from one frame
 * to the next.
 *
 * The code follows the steps written above.  The same procedure is also
 * found in libjpeg-turbo 3.1.0 (based on the Independent JPEG Group's
 * software), src/jdphuff.c,
 * start_pass_phuff_decoder().
 */
static void
jpeg_compat_check_scan_order(
	j_decompress_ptr cinfo)
{
	struct jpeg_decomp_master *master;
	uint8_t *history;
	int first;
	int last;
	int high;
	int low;
	int slot;
	int index;
	int coefficient;
	int wrong;

	master = cinfo->master;
	first = master->spectral_start;
	last = master->spectral_end;
	high = master->approximation >> 4;
	low = master->approximation & 15;

	/* Checks each component of the scan against what it has had, then records this scan. */
	for (slot = 0; slot < master->scan_count; slot++) {
		index = master->scan_components[slot];
		history = master->next_high_position[index];

		/* Finds the coefficient to complain about, if there is one. */
		wrong = -1;
		if (first > 0 && !master->has_first_dc_scan[index]) {
			/* AC coefficients before any DC: the missing DC is named. */
			wrong = 0;
		} else {
			for (coefficient = first; coefficient <= last; coefficient++) {
				if (history[coefficient] != high) {
					wrong = coefficient;
					break;
				}
			}
		}

		/* Tells the program which component and coefficient do not follow. */
		if (wrong >= 0) {
			cinfo->err->msg_parm.i[0] = master->components[index].component_id;
			cinfo->err->msg_parm.i[1] = wrong;
			jpeg_compat_warn((j_common_ptr)cinfo, ZJPEG_NOTICE_SCAN_HISTORY);
		}

		/* This scan is now the latest one for its coefficients. */
		for (coefficient = first; coefficient <= last; coefficient++)
			history[coefficient] = (uint8_t)low;

		/* A first DC scan allows the AC scans that follow. */
		if (first == 0 && high == 0)
			master->has_first_dc_scan[index] = TRUE;
	}
}

/* Reads DQT: tables of 8-bit or 16-bit values in zigzag order (ITU-T T.81 (09/92) B.2.4.1), stored in natural order. */
static void
jpeg_compat_read_dqt(
	j_decompress_ptr cinfo)
{
	JQUANT_TBL *table;
	unsigned length;
	unsigned needed;
	int precision;
	int number;
	int value;
	int index;

	/* Each table of the segment. */
	length = jpeg_compat_segment_length(cinfo);
	while (length > 0) {
		value = jpeg_compat_fetch_source_byte(cinfo);
		precision = value >> 4;
		number = value & 15;
		needed = 1U + DCTSIZE2;
		if (precision != 0)
			needed = 1U + 2U * DCTSIZE2;
		if (number >= NUM_QUANT_TBLS)
			jpeg_compat_fail_number((j_common_ptr)cinfo, ZJPEG_NOTICE_QUANT_INDEX, number, 0);
		if (precision > 1)
			jpeg_compat_fail_number((j_common_ptr)cinfo, ZJPEG_NOTICE_QUANT_INDEX, value, 0);
		if (length < needed)
			jpeg_compat_fail((j_common_ptr)cinfo, ZJPEG_NOTICE_SEGMENT_LENGTH);

		/* The values, from zigzag into natural order. */
		table = &cinfo->master->quant[number];
		for (index = 0; index < DCTSIZE2; index++) {
			if (precision != 0) {
				value = (int)jpeg_compat_read_word(cinfo);
			} else {
				value = jpeg_compat_fetch_source_byte(cinfo);
			}

			/* Stored at its natural position. */
			table->quantval[zjpeg_natural_of_zigzag[index]] = (UINT16)value;
		}

		/* The table is known. */
		table->sent_table = TRUE;
		cinfo->quant_tbl_ptrs[number] = table;
		length -= needed;
	}
}

/* Reads DHT: Huffman tables (ITU-T T.81 (09/92) B.2.4.2: their code counts and values), checked when a scan uses them. */
static void
jpeg_compat_read_dht(
	j_decompress_ptr cinfo)
{
	struct jpeg_decomp_master *master;
	JHUFF_TBL *table;
	unsigned length;
	unsigned total;
	int value;
	int number;
	int index;

	/* Each table of the segment. */
	master = cinfo->master;
	length = jpeg_compat_segment_length(cinfo);
	while (length > 0) {
		/* Its class (DC or AC) and number. */
		value = jpeg_compat_fetch_source_byte(cinfo);
		number = value & 15;
		if ((value >> 4) > 1)
			jpeg_compat_fail_number((j_common_ptr)cinfo, ZJPEG_NOTICE_HUFFMAN_INDEX, value, 0);
		if (number >= NUM_HUFF_TBLS)
			jpeg_compat_fail_number((j_common_ptr)cinfo, ZJPEG_NOTICE_HUFFMAN_INDEX, number, 0);
		if (length < 17U)
			jpeg_compat_fail((j_common_ptr)cinfo, ZJPEG_NOTICE_SEGMENT_LENGTH);
		table = &master->dc_tables[number];
		if ((value >> 4) == 1)
			table = &master->ac_tables[number];

		/* The count of codes of each length, then the values. */
		table->bits[0] = 0;
		total = 0;
		for (index = 1; index <= 16; index++) {
			table->bits[index] = (UINT8)jpeg_compat_fetch_source_byte(cinfo);
			total += table->bits[index];
		}

		/* At most 256 values, all in the segment. */
		if (total > 256U)
			jpeg_compat_fail((j_common_ptr)cinfo, ZJPEG_NOTICE_HUFFMAN_TABLE);
		if (length < 17U + total)
			jpeg_compat_fail((j_common_ptr)cinfo, ZJPEG_NOTICE_SEGMENT_LENGTH);
		memset(table->huffval, 0, sizeof(table->huffval));
		for (index = 0; index < (int)total; index++)
			table->huffval[index] = (UINT8)jpeg_compat_fetch_source_byte(cinfo);

		/* The table is known. */
		table->sent_table = TRUE;
		if ((value >> 4) == 1) {
			cinfo->ac_huff_tbl_ptrs[number] = table;
		} else {
			cinfo->dc_huff_tbl_ptrs[number] = table;
		}

		/* The next table of the segment. */
		length -= 17U + total;
	}
}

/*
 * Reads DAC, the conditioning of arithmetic coding.  A Huffman file does
 * not use it, but its contents must be the format's (T.81 B.2.4.3): pairs
 * of a table (the class in the high four bits, DC 0 or AC 1) and a value,
 * which for a DC table holds the two bounds, the lower one not above the
 * upper.
 */
static void
jpeg_compat_read_dac(
	j_decompress_ptr cinfo)
{
	unsigned length;
	int table;
	int value;

	/* Whole pairs only. */
	length = jpeg_compat_segment_length(cinfo);
	if (length % 2U != 0)
		jpeg_compat_fail((j_common_ptr)cinfo, ZJPEG_NOTICE_SEGMENT_LENGTH);

	/* Each pair: a table that exists, and bounds in order. */
	while (length > 0) {
		table = jpeg_compat_fetch_source_byte(cinfo);
		value = jpeg_compat_fetch_source_byte(cinfo);
		if (table > 0x1F || (table < 0x10 && (value & 15) > (value >> 4)))
			jpeg_compat_fail((j_common_ptr)cinfo, ZJPEG_NOTICE_SEGMENT_LENGTH);
		length -= 2U;
	}
}

/* Reads DRI: the number of MCUs between restart markers, 0 for none (ITU-T T.81 (09/92) B.2.4.4). */
static void
jpeg_compat_read_dri(
	j_decompress_ptr cinfo)
{
	unsigned length;

	/* A two-byte interval. */
	length = jpeg_compat_segment_length(cinfo);
	if (length != 2U)
		jpeg_compat_fail((j_common_ptr)cinfo, ZJPEG_NOTICE_SEGMENT_LENGTH);
	cinfo->restart_interval = jpeg_compat_read_word(cinfo);
}

/*
 * Reads an APPn or COM segment: the bytes the program asked to keep go
 * into a saved marker at the end of marker_list, and the start of an
 * APP0 or APP14 segment is read for its JFIF or Adobe facts.
 */
static void
jpeg_compat_read_other(
	j_decompress_ptr cinfo,
	int marker)
{
	unsigned char head[JPEG_JFIF_HEAD];
	unsigned length;

	/* The segment's length, then its content, the first bytes of it given back in head. */
	length = jpeg_compat_skipped_length(cinfo);
	memset(head, 0, sizeof(head));
	jpeg_compat_save_segment(cinfo, marker, length, head, sizeof(head));

	/* JFIF's and Adobe's facts, when the segment is long enough to hold them. */
	if (marker == JPEG_APP0 && length >= JPEG_JFIF_HEAD)
		jpeg_compat_parse_app0(cinfo, head);
	if (marker == JPEG_APP14 && length >= JPEG_ADOBE_HEAD)
		jpeg_compat_parse_app14(cinfo, head);
}

/*
 * Reads an APPn or COM segment and keeps the part of it the program asked for.
 *
 * The content of the segment is all that follows its two length bytes; a length
 * below 2 means no content.  jpeg_save_markers has set for each kind of marker how
 * many bytes of the content to keep.  With 0 the segment leaves no trace.
 *
 * Otherwise it becomes the last entry of marker_list, so that the list has the
 * order of the file whatever the kinds.  marker is the marker's code,
 * original_length the length of the content, data_length that length or the limit
 * if it is lower, and data the first data_length bytes.  A segment without content
 * is entered too.  Entries live in JPOOL_IMAGE.
 *
 * The limit concerns only the copy: JFIF (ITU-T T.871 (05/2011) 10.1) and Adobe
 * information is taken from the whole content, and reading always goes on behind
 * the segment.
 *
 * The code follows the steps written above.  The same procedure is also
 * found in libjpeg-turbo 3.1.0 (based on the Independent JPEG Group's
 * software), src/jdmarker.c,
 * save_marker().
 */
static void
jpeg_compat_save_segment(
	j_decompress_ptr cinfo,
	int marker,
	unsigned length,
	unsigned char *head,
	size_t head_size)
{
	struct jpeg_decomp_master *master;
	jpeg_saved_marker_ptr entry;
	unsigned int limit;
	unsigned int kept;
	unsigned int position;
	int kind;
	int byte;

	/* How many bytes of this kind of marker the program wants. */
	master = cinfo->master;
	limit = 0;
	kind = jpeg_compat_saved_kind(marker);
	if (kind >= 0)
		limit = master->save_limit[kind];

	/* Makes the entry, with its bytes behind it, when the kind is wanted. */
	entry = NULL;
	kept = 0;
	if (limit > 0) {
		kept = length;
		if (limit < kept)
			kept = limit;

		entry = jpeg_compat_alloc(cinfo, JPOOL_IMAGE, sizeof(*entry) + kept);
		entry->next = NULL;
		entry->marker = (UINT8)marker;
		entry->original_length = length;
		entry->data_length = kept;
		entry->data = (JOCTET *)(entry + 1);
	}

	/* Reads the whole content, giving the start to the caller and the kept part to the entry. */
	for (position = 0; position < length; position++) {
		byte = jpeg_compat_fetch_source_byte(cinfo);
		if (position < head_size)
			head[position] = (unsigned char)byte;

		if (position < kept)
			entry->data[position] = (JOCTET)byte;
	}

	/* A kind nobody asked for leaves nothing behind. */
	if (entry == NULL)
		return;

	/* Links the entry at the end of the list. */
	if (cinfo->marker_list == NULL) {
		cinfo->marker_list = entry;
	} else {
		master->newest_saved_marker->next = entry;
	}

	master->newest_saved_marker = entry;
}

/* Tells which kind of kept marker a code is (APP0 to APP15 are 0 to 15, COM 16), or -1. */
static int
jpeg_compat_saved_kind(
	int marker)
{
	/* APPn. */
	if (marker >= JPEG_APP0 && marker <= JPEG_APP15)
		return marker - JPEG_APP0;

	/* COM. */
	if (marker == JPEG_COM)
		return JPEG_SAVED_KINDS - 1;

	/* Any other marker cannot be kept. */
	return -1;
}

/* Reads a JFIF header's version and density from the start of an APP0 segment (ITU-T T.871 (05/2011) 10.1). */
static void
jpeg_compat_parse_app0(
	j_decompress_ptr cinfo,
	const unsigned char *head)
{
	int differs;

	/* "JFIF\0", the version, the unit and the densities; another APP0 says nothing. */
	differs = memcmp(head, "JFIF", 5);
	if (differs != 0)
		return;

	/* The header's facts. */
	cinfo->saw_JFIF_marker = TRUE;
	cinfo->JFIF_major_version = head[5];
	cinfo->JFIF_minor_version = head[6];
	cinfo->density_unit = head[7];
	cinfo->X_density = (UINT16)((head[8] << 8) | head[9]);
	cinfo->Y_density = (UINT16)((head[10] << 8) | head[11]);
}

/* Reads Adobe's colour transform (0 for RGB or CMYK, 1 for YCbCr, 2 for YCCK) from the start of an APP14 segment (Adobe's published description of its APP14 marker). */
static void
jpeg_compat_parse_app14(
	j_decompress_ptr cinfo,
	const unsigned char *head)
{
	int differs;

	/* "Adobe", the version and flags, then the transform; another APP14 says nothing. */
	differs = memcmp(head, "Adobe", 5);
	if (differs != 0)
		return;

	/* The marker's transform. */
	cinfo->saw_Adobe_marker = TRUE;
	cinfo->Adobe_transform = head[11];
}
