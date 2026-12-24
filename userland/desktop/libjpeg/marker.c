/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The markers of a JPEG file (ITU T.81 B.1): SOI, the frame (SOF0, SOF1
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

/* The markers (the byte after 0xFF). */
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

/* The highest bit position a progressive scan may send (T.81 G.1.1.1.1). */
#define JPEG_SHIFT_MAX		13

/* The bytes of an APP0 (JFIF) and an APP14 (Adobe) segment that say what it is. */
#define JPEG_JFIF_HEAD		14
#define JPEG_ADOBE_HEAD		12

/*
 * The natural (row by row) position of each coefficient in zigzag order.
 * The table is constant for the life of the program.
 */
const int jpeg_compat_natural_order[DCTSIZE2] = {
	0, 1, 8, 16, 9, 2, 3, 10,
	17, 24, 32, 25, 18, 11, 4, 5,
	12, 19, 26, 33, 40, 48, 41, 34,
	27, 20, 13, 6, 7, 14, 21, 28,
	35, 42, 49, 56, 57, 50, 43, 36,
	29, 22, 15, 23, 30, 37, 44, 51,
	58, 59, 52, 45, 38, 31, 39, 46,
	53, 60, 61, 54, 47, 55, 62, 63
};

static void jpeg_compat_refill(j_decompress_ptr cinfo);
static unsigned jpeg_compat_read_word(j_decompress_ptr cinfo);
static unsigned jpeg_compat_segment_length(j_decompress_ptr cinfo);
static unsigned jpeg_compat_skipped_length(j_decompress_ptr cinfo);
static void jpeg_compat_skip_segment(j_decompress_ptr cinfo, unsigned length);
static void jpeg_compat_read_frame(j_decompress_ptr cinfo, int marker);
static void jpeg_compat_read_scan(j_decompress_ptr cinfo);
static void jpeg_compat_check_progression(j_decompress_ptr cinfo, int approximation);
static void jpeg_compat_check_history(j_decompress_ptr cinfo);
static void jpeg_compat_read_dqt(j_decompress_ptr cinfo);
static void jpeg_compat_read_dht(j_decompress_ptr cinfo);
static void jpeg_compat_read_dac(j_decompress_ptr cinfo);
static void jpeg_compat_read_dri(j_decompress_ptr cinfo);
static void jpeg_compat_read_other(j_decompress_ptr cinfo, int marker);
static int jpeg_compat_saved_kind(int marker);
static void jpeg_compat_parse_app0(j_decompress_ptr cinfo, const unsigned char *head);
static void jpeg_compat_parse_app14(j_decompress_ptr cinfo, const unsigned char *head);

/*
 * Reads the next byte of the source (a fake EOI once a program's own
 * source has nothing more).
 */
int
jpeg_compat_read_byte(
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
jpeg_compat_read_markers(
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
		first = jpeg_compat_read_byte(cinfo);
		second = jpeg_compat_read_byte(cinfo);
		if (first != 0xFF || second != JPEG_SOI)
			jpeg_compat_fail_number((j_common_ptr)cinfo, ZJPEG_NOTICE_NOT_JPEG, first, second);
	}

	/* Each marker until a scan or the end of the image. */
	for (;;) {
		marker = master->marker;
		master->marker = 0;
		if (marker == 0)
			marker = jpeg_compat_next_marker(cinfo);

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
jpeg_compat_next_marker(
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
 * Fills an empty buffer of the source.  A source with nothing more to give
 * (or one that suspends) reads as a fake EOI.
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
	master->fake_eoi[0] = 0xFF;
	master->fake_eoi[1] = JPEG_EOI;
	source->next_input_byte = master->fake_eoi;
	source->bytes_in_buffer = sizeof(master->fake_eoi);
}

/* Reads a big-endian 16-bit word. */
static unsigned
jpeg_compat_read_word(
	j_decompress_ptr cinfo)
{
	unsigned high;
	unsigned low;

	/* The high byte, then the low one. */
	high = (unsigned)jpeg_compat_read_byte(cinfo);
	low = (unsigned)jpeg_compat_read_byte(cinfo);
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
		jpeg_compat_read_byte(cinfo);
		length--;
	}
}

/* Reads SOF0, SOF1 or SOF2: the precision, the size and each component's sampling and table. */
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
	cinfo->data_precision = jpeg_compat_read_byte(cinfo);
	cinfo->image_height = jpeg_compat_read_word(cinfo);
	cinfo->image_width = jpeg_compat_read_word(cinfo);
	cinfo->num_components = jpeg_compat_read_byte(cinfo);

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
		component->component_id = jpeg_compat_read_byte(cinfo);
		sampling = jpeg_compat_read_byte(cinfo);
		component->h_samp_factor = sampling >> 4;
		component->v_samp_factor = sampling & 15;
		component->quant_tbl_no = jpeg_compat_read_byte(cinfo);
		if (component->h_samp_factor < 1 || component->h_samp_factor > 4 ||
		    component->v_samp_factor < 1 || component->v_samp_factor > 4)
			jpeg_compat_fail((j_common_ptr)cinfo, ZJPEG_NOTICE_SAMPLING);
		if (component->quant_tbl_no >= NUM_QUANT_TBLS)
			jpeg_compat_fail_number((j_common_ptr)cinfo, ZJPEG_NOTICE_QUANT_INDEX, component->quant_tbl_no, 0);
		component->component_needed = TRUE;
		component->DCT_scaled_size = DCTSIZE;
	}

	/* Succeeded: the frame is known, progressive for SOF2. */
	cinfo->comp_info = master->components;
	cinfo->progressive_mode = FALSE;
	if (marker == JPEG_SOF2)
		cinfo->progressive_mode = TRUE;
	cinfo->arith_code = FALSE;
	memset(master->coded_bits, -1, sizeof(master->coded_bits));
	master->frame_seen = 1;
}

/* Reads SOS: the scan's components and their Huffman tables, and the spectral selection. */
static void
jpeg_compat_read_scan(
	j_decompress_ptr cinfo)
{
	struct jpeg_decomp_master *master;
	jpeg_component_info *component;
	unsigned length;
	int count;
	int index;
	int found;
	int identity;
	int tables;
	int approximation;
	int blocks;

	/* The number of components (1 to 4, among the frame's). */
	master = cinfo->master;
	length = jpeg_compat_segment_length(cinfo);
	count = jpeg_compat_read_byte(cinfo);
	if (count < 1 || count > MAX_COMPS_IN_SCAN || count > cinfo->num_components)
		jpeg_compat_fail_number((j_common_ptr)cinfo, ZJPEG_NOTICE_COMPONENTS, count, cinfo->num_components);
	if (length != 4U + 2U * (unsigned)count)
		jpeg_compat_fail((j_common_ptr)cinfo, ZJPEG_NOTICE_SEGMENT_LENGTH);

	/* Each component, found by its identity, with its DC and AC tables. */
	blocks = 0;
	for (index = 0; index < count; index++) {
		identity = jpeg_compat_read_byte(cinfo);
		tables = jpeg_compat_read_byte(cinfo);
		for (found = 0; found < cinfo->num_components; found++) {
			if (master->components[found].component_id == identity)
				break;
		}

		/* A component the frame does not have. */
		if (found == cinfo->num_components)
			jpeg_compat_fail_number((j_common_ptr)cinfo, ZJPEG_NOTICE_SCAN_COMPONENT, identity, 0);
		component = &master->components[found];
		component->dc_tbl_no = tables >> 4;
		component->ac_tbl_no = tables & 15;
		master->scan_components[index] = found;
		blocks += component->h_samp_factor * component->v_samp_factor;
	}

	/* An MCU of several components holds a limited number of blocks. */
	if (count > 1 && blocks > JPEG_MCU_BLOCKS_MAX)
		jpeg_compat_fail((j_common_ptr)cinfo, ZJPEG_NOTICE_MCU_TOO_BIG);

	/* The spectral selection and the successive approximation (high bits, low bits). */
	master->scan_count = count;
	master->spectral_start = jpeg_compat_read_byte(cinfo);
	master->spectral_end = jpeg_compat_read_byte(cinfo);
	approximation = jpeg_compat_read_byte(cinfo);
	master->approximation = approximation;

	/* A sequential scan is the whole block, once; other values are reported and ignored. */
	if (!cinfo->progressive_mode) {
		if (master->spectral_start != 0 || master->spectral_end != DCTSIZE2 - 1 || approximation != 0)
			jpeg_compat_warn((j_common_ptr)cinfo, ZJPEG_NOTICE_SEQUENTIAL_RANGE);
	}

	/* A progressive scan has a band of the format's, which follows the earlier ones. */
	if (cinfo->progressive_mode) {
		jpeg_compat_check_progression(cinfo, approximation);
		jpeg_compat_check_history(cinfo);
	}

	/* Succeeded: one more scan. */
	cinfo->input_scan_number++;
}

/*
 * Refuses a progressive scan's band or bit positions that the format does
 * not allow: the DC alone, or a band of AC of one component, with at most
 * 13 as the low bit, and a refinement one bit below the last (T.81 G.1.1.1).
 */
static void
jpeg_compat_check_progression(
	j_decompress_ptr cinfo,
	int approximation)
{
	struct jpeg_decomp_master *master;
	int high;
	int low;
	int bad;

	/* The successive approximation's two halves. */
	master = cinfo->master;
	high = approximation >> 4;
	low = approximation & 15;

	/* Each rule of the band and of the bits. */
	bad = 0;
	if (master->spectral_start > master->spectral_end || master->spectral_end > DCTSIZE2 - 1) {
		bad = 1;
	} else if (master->spectral_start == 0 && master->spectral_end != 0) {
		bad = 1;
	} else if (master->spectral_start != 0 && master->scan_count != 1) {
		bad = 1;
	} else if (low > JPEG_SHIFT_MAX) {
		bad = 1;
	} else if (high != 0 && high - low != 1) {
		bad = 1;
	}

	/* The scan's four values go with the error. */
	if (bad) {
		cinfo->err->msg_parm.i[2] = high;
		cinfo->err->msg_parm.i[3] = low;
		jpeg_compat_fail_number((j_common_ptr)cinfo, ZJPEG_NOTICE_SCAN_PARAMETERS, master->spectral_start, master->spectral_end);
	}
}

/*
 * Reports a progressive scan that does not follow the earlier scans of its
 * coefficients (a refinement of a bit not yet sent, or AC before the DC),
 * and records the bit it sends.
 */
static void
jpeg_compat_check_history(
	j_decompress_ptr cinfo)
{
	struct jpeg_decomp_master *master;
	jpeg_component_info *component;
	signed char *sent;
	int high;
	int low;
	int coefficient;
	int slot;

	/* Each component of the scan. */
	master = cinfo->master;
	high = master->approximation >> 4;
	low = master->approximation & 15;
	for (slot = 0; slot < master->scan_count; slot++) {
		component = &master->components[master->scan_components[slot]];
		sent = master->coded_bits[master->scan_components[slot]];

		/* A band of AC needs the DC's first scan before it. */
		if (master->spectral_start != 0 && sent[0] < 0) {
			cinfo->err->msg_parm.i[0] = component->component_id;
			cinfo->err->msg_parm.i[1] = 0;
			jpeg_compat_warn((j_common_ptr)cinfo, ZJPEG_NOTICE_SCAN_HISTORY);
		}

		/* A refinement goes on where the last scan of a coefficient stopped. */
		for (coefficient = master->spectral_start; coefficient <= master->spectral_end; coefficient++) {
			if (high != 0 && sent[coefficient] != high) {
				cinfo->err->msg_parm.i[0] = component->component_id;
				cinfo->err->msg_parm.i[1] = coefficient;
				jpeg_compat_warn((j_common_ptr)cinfo, ZJPEG_NOTICE_SCAN_HISTORY);
			}

			/* The bit this scan sends. */
			sent[coefficient] = (signed char)low;
		}
	}
}

/* Reads DQT: tables of 8-bit or 16-bit values, stored in natural order. */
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
		value = jpeg_compat_read_byte(cinfo);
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
				value = jpeg_compat_read_byte(cinfo);
			}

			/* Stored at its natural position. */
			table->quantval[jpeg_compat_natural_order[index]] = (UINT16)value;
		}

		/* The table is known. */
		table->sent_table = TRUE;
		cinfo->quant_tbl_ptrs[number] = table;
		length -= needed;
	}
}

/* Reads DHT: Huffman tables (their code counts and values), checked when a scan uses them. */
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
		value = jpeg_compat_read_byte(cinfo);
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
			table->bits[index] = (UINT8)jpeg_compat_read_byte(cinfo);
			total += table->bits[index];
		}

		/* At most 256 values, all in the segment. */
		if (total > 256U)
			jpeg_compat_fail((j_common_ptr)cinfo, ZJPEG_NOTICE_HUFFMAN_TABLE);
		if (length < 17U + total)
			jpeg_compat_fail((j_common_ptr)cinfo, ZJPEG_NOTICE_SEGMENT_LENGTH);
		memset(table->huffval, 0, sizeof(table->huffval));
		for (index = 0; index < (int)total; index++)
			table->huffval[index] = (UINT8)jpeg_compat_read_byte(cinfo);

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
		table = jpeg_compat_read_byte(cinfo);
		value = jpeg_compat_read_byte(cinfo);
		if (table > 0x1F || (table < 0x10 && (value & 15) > (value >> 4)))
			jpeg_compat_fail((j_common_ptr)cinfo, ZJPEG_NOTICE_SEGMENT_LENGTH);
		length -= 2U;
	}
}

/* Reads DRI: the number of MCUs between restart markers (0 for none). */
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
	struct jpeg_decomp_master *master;
	jpeg_saved_marker_ptr saved;
	unsigned char head[JPEG_JFIF_HEAD];
	unsigned length;
	unsigned keep;
	unsigned index;
	int kind;
	int byte;

	/* The segment's length, and how much of it the program keeps. */
	master = cinfo->master;
	length = jpeg_compat_skipped_length(cinfo);
	kind = jpeg_compat_saved_kind(marker);
	keep = master->save_limit[kind];
	if (keep > length)
		keep = length;

	/* A kept marker: its record and bytes in the image's pool. */
	saved = NULL;
	if (master->save_limit[kind] != 0) {
		saved = jpeg_compat_alloc(cinfo, JPOOL_IMAGE, sizeof(*saved) + keep);
		saved->next = NULL;
		saved->marker = (UINT8)marker;
		saved->original_length = length;
		saved->data_length = keep;
		saved->data = (JOCTET *)(saved + 1);
	}

	/* Each byte: into the record while it keeps them, and the first ones for JFIF and Adobe. */
	memset(head, 0, sizeof(head));
	for (index = 0; index < length; index++) {
		byte = jpeg_compat_read_byte(cinfo);
		if (saved != NULL && index < keep)
			saved->data[index] = (JOCTET)byte;
		if (index < sizeof(head))
			head[index] = (unsigned char)byte;
	}

	/* The kept marker goes at the end of the list. */
	if (saved != NULL) {
		if (master->last_saved == NULL) {
			cinfo->marker_list = saved;
		} else {
			master->last_saved->next = saved;
		}

		/* The next kept marker follows this one. */
		master->last_saved = saved;
	}

	/* JFIF's and Adobe's facts, when the segment is long enough to hold them. */
	if (marker == JPEG_APP0 && length >= JPEG_JFIF_HEAD)
		jpeg_compat_parse_app0(cinfo, head);
	if (marker == JPEG_APP14 && length >= JPEG_ADOBE_HEAD)
		jpeg_compat_parse_app14(cinfo, head);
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

/* Reads a JFIF header's version and density from the start of an APP0 segment. */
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

/* Reads Adobe's colour transform (0 for RGB or CMYK, 1 for YCbCr, 2 for YCCK) from the start of an APP14 segment. */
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
