/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Decoding one scan: its Huffman tables are built (parts/code_table.c), its
 * MCUs are read (parts/entropy_scan.c for sequential blocks and for the DC of
 * a progressive image, parts/band_scan.c for a band of AC coefficients), and
 * the restart intervals are crossed.
 * A sequential block is turned into samples at once
 * (parts/block_transform.c).  A progressive scan only adds to the
 * coefficients kept for each block, and jpeg_compat_finish_progressive turns
 * them into samples after the last scan.
 *
 * Damaged data does not stop the decoding.  Once the data of an interval has
 * run out, its remaining MCUs get no values (every coefficient of such a
 * sequential block is zero, so each of its samples is the middle value of
 * the sample range), and a code that no table has is reported and read as 0.
 */

#include "internal.h"
#include "parts/block_transform.h"

#include <limits.h>
#include <string.h>

/* First marker code that zjpeg_restart_decide always keeps instead of discarding. */
#define JPEG_KEEP_MARKER_MIN	0xC0

static void jpeg_compat_decode_single_scan(j_decompress_ptr cinfo);
static void jpeg_compat_decode_interleaved_scan(j_decompress_ptr cinfo);
static void jpeg_compat_scan_tables(j_decompress_ptr cinfo);
static const struct zjpeg_code_table *jpeg_compat_code_table(j_decompress_ptr cinfo, int for_ac_coefficients, int number, unsigned *built);
static void jpeg_compat_start_entropy(j_decompress_ptr cinfo);
static void jpeg_compat_start_band(j_decompress_ptr cinfo);
static void jpeg_compat_give_input(j_decompress_ptr cinfo);
static void jpeg_compat_take_input(j_decompress_ptr cinfo);
static int jpeg_compat_more_input(void *owner, const uint8_t **next, size_t *left);
static void jpeg_compat_report_input(void *owner, enum zjpeg_entropy_problem problem);
static void jpeg_compat_decode_block(j_decompress_ptr cinfo, int index, JDIMENSION column, JDIMENSION row, int skip);
static void jpeg_compat_fill_block_center(j_decompress_ptr cinfo, int index, JDIMENSION column, JDIMENSION row);
static void jpeg_compat_fill_rect_center(j_decompress_ptr cinfo, int index, JDIMENSION col_start, JDIMENSION col_end, JDIMENSION row_start, JDIMENSION row_end);
static void jpeg_compat_decode_sequential(j_decompress_ptr cinfo, int index, JDIMENSION column, JDIMENSION row);
static JCOEF *jpeg_compat_coefficients(j_decompress_ptr cinfo, int index, JDIMENSION column, JDIMENSION row);
static void jpeg_compat_give_quantizers(j_decompress_ptr cinfo);
static const UINT16 *jpeg_compat_component_quantizer(j_decompress_ptr cinfo, int index);
static void jpeg_compat_store_block(j_decompress_ptr cinfo, int index, JDIMENSION column, JDIMENSION row, const JCOEF *coefficients);
static void jpeg_compat_transform(struct jpeg_plane *plane, const JCOEF *coefficients, const UINT16 *quantization, JDIMENSION column, JDIMENSION row);
static int jpeg_compat_can_skip_restarts(j_decompress_ptr cinfo, int left, JDIMENSION total_mcus, JDIMENSION done);
static int jpeg_compat_cross_interval(j_decompress_ptr cinfo, int expected_number);
static int jpeg_compat_before_mcu(j_decompress_ptr cinfo, JDIMENSION mcu);

/*
 * Decodes the scan whose header was just read: its MCUs (one block of
 * its component when it has one, else each component's blocks in turn),
 * with the restart markers between intervals (ITU-T T.81 (09/92) B.2.1 and
 * B.2.4.4).
 */
void
jpeg_compat_decode_scan(
	j_decompress_ptr cinfo)
{
	struct jpeg_decomp_master *master;
	int slot;

	/* The tables it needs, and a clean start: the data from the source, predictions of 0, the first interval. */
	master = cinfo->master;
	jpeg_compat_scan_tables(cinfo);
	jpeg_compat_give_quantizers(cinfo);
	jpeg_compat_start_entropy(cinfo);

	master->scan_was_cut_short = FALSE;

	/* A progressive scan of AC coefficients starts its band. */
	if (cinfo->progressive_mode && master->spectral_start != 0)
		jpeg_compat_start_band(cinfo);
	for (slot = 0; slot < master->scan_count; slot++)
		master->planes[master->scan_components[slot]].prediction = 0;

	/* One component: its blocks row by row, each block an MCU; else interleaved MCUs. */
	if (master->scan_count == 1) {
		jpeg_compat_decode_single_scan(cinfo);
	} else {
		jpeg_compat_decode_interleaved_scan(cinfo);
	}

	/* The marker that ended the data is the next one read; without one the source goes on. */
	master->marker = zjpeg_entropy_end_interval(&master->entropy);
	jpeg_compat_give_input(cinfo);
	master->scan_was_cut_short = master->entropy.exhausted;

	/* Succeeded: the scan's components are decoded. */
	for (slot = 0; slot < master->scan_count; slot++)
		master->planes[master->scan_components[slot]].decoded = 1;
}

/* Decodes a single-component scan, stopping early once the remaining intervals have no data. */
static void
jpeg_compat_decode_single_scan(
	j_decompress_ptr cinfo)
{
	struct jpeg_decomp_master *master;
	jpeg_component_info *component;
	JDIMENSION across;
	JDIMENSION down;
	JDIMENSION total_mcus;
	JDIMENSION column;
	JDIMENSION row;
	JDIMENSION done;
	int index;
	int left;
	int can_skip;
	int skip;

	master = cinfo->master;
	index = master->scan_components[0];
	component = &master->components[index];
	across = component->width_in_blocks;
	down = component->height_in_blocks;
	total_mcus = across * down;
	done = 0;

	/* Walks every block row by row until complete or the remaining data is known absent. */
	for (row = 0; row < down; row++) {
		for (column = 0; column < across; column++) {
			left = jpeg_compat_before_mcu(cinfo, done);
			can_skip = jpeg_compat_can_skip_restarts(cinfo, left, total_mcus, done);
			if (can_skip) {
				/* Fills the current and later block rows directly for sequential scans. */
				if (!cinfo->progressive_mode) {
					jpeg_compat_fill_rect_center(cinfo, index, column, across, row, row + 1);
					jpeg_compat_fill_rect_center(cinfo, index, 0, across, row + 1, down);
				}

				return;
			}

			skip = master->entropy.exhausted;
			jpeg_compat_decode_block(cinfo, index, column, row, skip);
			zjpeg_entropy_end_unit(&master->entropy);
			done++;

			/* Without restarts, an exhausted scan has no further data to decode. */
			if (cinfo->restart_interval == 0 && master->entropy.exhausted) {
				if (!cinfo->progressive_mode) {
					jpeg_compat_fill_rect_center(cinfo, index, column + 1, across, row, row + 1);
					jpeg_compat_fill_rect_center(cinfo, index, 0, across, row + 1, down);
				}

				return;
			}
		}
	}
}

/* Decodes an interleaved multi-component scan, stopping early once the remaining intervals have no data. */
static void
jpeg_compat_decode_interleaved_scan(
	j_decompress_ptr cinfo)
{
	struct jpeg_decomp_master *master;
	jpeg_component_info *component;
	JDIMENSION total_mcus;
	JDIMENSION column;
	JDIMENSION row;
	JDIMENSION done;
	JDIMENSION h_factor;
	JDIMENSION v_factor;
	int index;
	int slot;
	int left;
	int can_skip;
	int skip;
	int h;
	int v;

	master = cinfo->master;
	total_mcus = master->unit_grid_width * master->unit_grid_height;
	done = 0;

	/* Walks every MCU row by row; each MCU holds each component's h by v blocks. */
	for (row = 0; row < master->unit_grid_height; row++) {
		for (column = 0; column < master->unit_grid_width; column++) {
			left = jpeg_compat_before_mcu(cinfo, done);
			can_skip = jpeg_compat_can_skip_restarts(cinfo, left, total_mcus, done);
			if (can_skip) {
				/* Fills the remaining MCUs directly for sequential scans. */
				if (!cinfo->progressive_mode) {
					for (slot = 0; slot < master->scan_count; slot++) {
						index = master->scan_components[slot];
						component = &master->components[index];
						h_factor = (JDIMENSION)component->h_samp_factor;
						v_factor = (JDIMENSION)component->v_samp_factor;
						jpeg_compat_fill_rect_center(cinfo, index, column * h_factor, master->unit_grid_width * h_factor, row * v_factor, (row + 1) * v_factor);
						jpeg_compat_fill_rect_center(cinfo, index, 0, master->unit_grid_width * h_factor, (row + 1) * v_factor, master->unit_grid_height * v_factor);
					}
				}

				return;
			}

			skip = master->entropy.exhausted;
			for (slot = 0; slot < master->scan_count; slot++) {
				index = master->scan_components[slot];
				component = &master->components[index];
				for (v = 0; v < component->v_samp_factor; v++) {
					for (h = 0; h < component->h_samp_factor; h++)
						jpeg_compat_decode_block(cinfo, index, column * (JDIMENSION)component->h_samp_factor + (JDIMENSION)h, row * (JDIMENSION)component->v_samp_factor + (JDIMENSION)v, skip);
				}
			}

			/* One more MCU of the scan. */
			zjpeg_entropy_end_unit(&master->entropy);
			done++;

			/* Without restarts, an exhausted scan has no further data to decode. */
			if (cinfo->restart_interval == 0 && master->entropy.exhausted) {
				if (!cinfo->progressive_mode) {
					for (slot = 0; slot < master->scan_count; slot++) {
						index = master->scan_components[slot];
						component = &master->components[index];
						h_factor = (JDIMENSION)component->h_samp_factor;
						v_factor = (JDIMENSION)component->v_samp_factor;
						jpeg_compat_fill_rect_center(cinfo, index, (column + 1) * h_factor, master->unit_grid_width * h_factor, row * v_factor, (row + 1) * v_factor);
						jpeg_compat_fill_rect_center(cinfo, index, 0, master->unit_grid_width * h_factor, (row + 1) * v_factor, master->unit_grid_height * v_factor);
					}
				}

				return;
			}
		}
	}
}

/*
 * Ends a progressive image: every block's coefficients, as the last scan
 * left them, go through the inverse DCT into the planes.
 */
void
jpeg_compat_finish_progressive(
	j_decompress_ptr cinfo)
{
	struct jpeg_decomp_master *master;
	struct jpeg_plane *plane;
	const UINT16 *quantization;
	JDIMENSION across;
	JDIMENSION down;
	JDIMENSION column;
	JDIMENSION row;
	int index;

	/* Each component's blocks, row by row, with the component's own table. */
	master = cinfo->master;
	for (index = 0; index < cinfo->num_components; index++) {
		plane = &master->planes[index];
		across = (JDIMENSION)plane->columns_of_blocks;
		down = (JDIMENSION)plane->rows_of_blocks;

		/* A component without one keeps its plane at the centre sample. */
		quantization = jpeg_compat_component_quantizer(cinfo, index);
		if (quantization == NULL)
			continue;
		for (row = 0; row < down; row++) {
			for (column = 0; column < across; column++) {
				jpeg_compat_transform(
					plane,
					plane->coefficients + ((size_t)row * across + column) * DCTSIZE2,
					quantization,
					column,
					row);
			}
		}
	}
}

/*
 * Makes the Huffman tables of the scan ready and refuses a component that
 * names a table it cannot use.  A sequential scan uses each component's DC
 * and AC tables; a progressive one the DC table for the DC's first bits
 * and the AC table for a band of AC.
 */
static void
jpeg_compat_scan_tables(
	j_decompress_ptr cinfo)
{
	struct jpeg_decomp_master *master;
	jpeg_component_info *component;
	unsigned built;
	int needs_dc;
	int needs_ac;
	int index;
	int slot;

	/* The tables this kind of scan reads. */
	master = cinfo->master;
	needs_dc = 1;
	needs_ac = 1;
	if (cinfo->progressive_mode) {
		needs_dc = 0;
		needs_ac = 0;
		if (master->spectral_start == 0 && (master->approximation >> 4) == 0)
			needs_dc = 1;
		if (master->spectral_start != 0)
			needs_ac = 1;
	}

	/* Each component of the scan: its Huffman tables. */
	built = 0;
	for (slot = 0; slot < master->scan_count; slot++) {
		index = master->scan_components[slot];
		component = &master->components[index];
		if (needs_dc)
			master->dc_codes[index] = jpeg_compat_code_table(cinfo, 0, component->dc_tbl_no, &built);
		if (needs_ac)
			master->ac_codes[index] = jpeg_compat_code_table(cinfo, 1, component->ac_tbl_no, &built);
	}
}

/*
 * Builds the decoding table of the DC (for_ac_coefficients 0) or AC table with a number,
 * unless this scan has built it already (built holds a bit for each).  A
 * sequential file may leave tables 0 and 1 out, and the typical tables of
 * ITU-T T.81 (09/92) K.3 then stand for them; a progressive scan needs
 * every table it uses.
 */
static const struct zjpeg_code_table *
jpeg_compat_code_table(
	j_decompress_ptr cinfo,
	int for_ac_coefficients,
	int number,
	unsigned *built)
{
	struct jpeg_decomp_master *master;
	const JHUFF_TBL *given;
	struct zjpeg_code_table *codes;
	const uint8_t *counts;
	const uint8_t *symbols;
	uint8_t typical_counts[ZJPEG_CODE_LENGTHS];
	uint8_t typical_symbols[ZJPEG_CODE_SYMBOLS];
	unsigned flag;
	int highest;
	int status;

	/* A number that exists. */
	master = cinfo->master;
	if (number >= NUM_HUFF_TBLS)
		jpeg_compat_fail_number((j_common_ptr)cinfo, ZJPEG_NOTICE_HUFFMAN_INDEX, number, 0);

	/* Already built for this scan. */
	codes = master->codes[for_ac_coefficients][number];
	flag = 1U << (for_ac_coefficients * NUM_HUFF_TBLS + number);
	if ((*built & flag) != 0)
		return codes;

	/* The counts and symbols the file gave, or else the typical ones. */
	given = &master->dc_tables[number];
	if (for_ac_coefficients)
		given = &master->ac_tables[number];
	if (given->sent_table) {
		counts = &given->bits[1];
		symbols = given->huffval;
	} else {
		status = -1;
		if (!cinfo->progressive_mode)
			status = zjpeg_code_table_typical(for_ac_coefficients, number, typical_counts, typical_symbols);
		if (status != 0)
			jpeg_compat_fail_number((j_common_ptr)cinfo, ZJPEG_NOTICE_HUFFMAN_MISSING, number, 0);
		counts = typical_counts;
		symbols = typical_symbols;
	}

	/* The storage, kept for the object's later scans and images. */
	if (codes == NULL) {
		codes = jpeg_compat_alloc(cinfo, JPOOL_PERMANENT, sizeof(*codes));
		master->codes[for_ac_coefficients][number] = codes;
	}

	/* The table, whose DC symbols are the sizes of a difference. */
	highest = 15;
	if (for_ac_coefficients)
		highest = 255;
	status = zjpeg_code_table_build(codes, counts, symbols, highest);
	if (status != 0)
		jpeg_compat_fail((j_common_ptr)cinfo, ZJPEG_NOTICE_HUFFMAN_TABLE);

	/* Succeeded: the table can decode. */
	*built |= flag;
	return codes;
}

/* Starts reading the scan's data from the source's bytes. */
static void
jpeg_compat_start_entropy(
	j_decompress_ptr cinfo)
{
	struct zjpeg_entropy_input input;

	/* The bytes at hand, and how to get more and tell about damage. */
	input.next = cinfo->src->next_input_byte;
	input.left = cinfo->src->bytes_in_buffer;
	input.owner = cinfo;
	input.more = jpeg_compat_more_input;
	input.report = jpeg_compat_report_input;

	/* The first interval. */
	zjpeg_entropy_begin(&cinfo->master->entropy, &input);
}

/* Sets up the band of a progressive AC scan, which has one component, and its source of bits. */
static void
jpeg_compat_start_band(
	j_decompress_ptr cinfo)
{
	struct jpeg_decomp_master *master;
	int index;

	/* The band and the bit it sends, with no end-of-band run yet. */
	master = cinfo->master;
	master->band.first = master->spectral_start;
	master->band.last = master->spectral_end;
	master->band.shift = master->approximation & 15;
	master->band.blocks_without_codes = 0;

	/* The bits and the codes of the scan's AC table. */
	index = master->scan_components[0];
	zjpeg_entropy_band_source(&master->entropy, master->ac_codes[index], &master->band_source);
}

/* The source goes on from the first byte the entropy reader has not taken. */
static void
jpeg_compat_give_input(
	j_decompress_ptr cinfo)
{
	const struct zjpeg_entropy_reader *entropy;

	/* The bytes left. */
	entropy = &cinfo->master->entropy;
	cinfo->src->next_input_byte = entropy->input.next;
	cinfo->src->bytes_in_buffer = entropy->input.left;
}

/* The entropy reader goes on from the byte the source stands at. */
static void
jpeg_compat_take_input(
	j_decompress_ptr cinfo)
{
	struct zjpeg_entropy_reader *entropy;

	/* The bytes the source has at hand. */
	entropy = &cinfo->master->entropy;
	entropy->input.next = cinfo->src->next_input_byte;
	entropy->input.left = cinfo->src->bytes_in_buffer;
}

/*
 * Fills the source's buffer again for the entropy reader, which has used
 * all of it.  A source with nothing more (or one that suspends) gives no
 * data.
 */
static int
jpeg_compat_more_input(
	void *owner,
	const uint8_t **next,
	size_t *left)
{
	j_decompress_ptr cinfo;
	boolean filled;

	/* The source sees its bytes as used before it is asked. */
	cinfo = owner;
	cinfo->src->next_input_byte = *next;
	cinfo->src->bytes_in_buffer = 0;
	filled = cinfo->src->fill_input_buffer(cinfo);
	if (!filled || cinfo->src->bytes_in_buffer == 0)
		return 0;

	/* Succeeded: the new bytes. */
	*next = cinfo->src->next_input_byte;
	*left = cinfo->src->bytes_in_buffer;
	return 1;
}

/* Warns about damage the entropy reader found. */
static void
jpeg_compat_report_input(
	void *owner,
	enum zjpeg_entropy_problem problem)
{
	int code;

	/* The data ran out, or a code is in no table. */
	code = ZJPEG_NOTICE_BAD_CODE;
	if (problem == ZJPEG_ENTROPY_DATA_ENDS)
		code = ZJPEG_NOTICE_SCAN_DATA_ENDS;
	jpeg_compat_warn((j_common_ptr)owner, code);
}

/*
 * Decodes one block of a component at a block position of its plane: a
 * sequential block into samples, a progressive scan's part into the
 * block's coefficients.  skip leaves the block as it is (the data ran out
 * earlier in the interval), which for a sequential block is zero.
 */
static void
jpeg_compat_decode_block(
	j_decompress_ptr cinfo,
	int index,
	JDIMENSION column,
	JDIMENSION row,
	int skip)
{
	struct jpeg_decomp_master *master;
	struct jpeg_plane *plane;
	JCOEF *block;
	int low;
	int damaged;

	/* A sequential block becomes samples at once; without data all its coefficients are zero, so every sample is mid-range. */
	master = cinfo->master;
	if (!cinfo->progressive_mode) {
		if (skip) {
			jpeg_compat_fill_block_center(cinfo, index, column, row);
			return;
		}

		/* The block's samples. */
		jpeg_compat_decode_sequential(cinfo, index, column, row);
		return;
	}

	/* A progressive block outside the plane (a corrupt frame) or past the data is left alone. */
	block = jpeg_compat_coefficients(cinfo, index, column, row);
	if (block == NULL || skip)
		return;

	/* The part of the block this scan carries. */
	plane = &master->planes[index];
	low = master->approximation & 15;
	if (master->spectral_start == 0) {
		if ((master->approximation >> 4) == 0) {
			/* The DC's first bits. */
			zjpeg_entropy_dc_first(&master->entropy, master->dc_codes[index], low, &plane->prediction, block);
		} else {
			/* One more bit of the DC. */
			zjpeg_entropy_dc_refine(&master->entropy, low, block);
		}
	} else if ((master->approximation >> 4) == 0) {
		/* A band of AC coefficients. */
		zjpeg_band_decode_first(&master->band, &master->band_source, block);
	} else {
		/* One more bit of each AC coefficient of a band; a damaged code is reported. */
		damaged = zjpeg_band_refine(&master->band, &master->band_source, block);
		if (damaged)
			jpeg_compat_warn((j_common_ptr)cinfo, ZJPEG_NOTICE_BAD_REFINEMENT);
	}
}

/* Fills one block's samples in its component plane with the middle sample value. */
static void
jpeg_compat_fill_block_center(
	j_decompress_ptr cinfo,
	int index,
	JDIMENSION column,
	JDIMENSION row)
{
	struct jpeg_plane *plane;
	JSAMPLE *out;
	size_t size;
	size_t y;

	/* A block outside the plane (a corrupt frame) is dropped. */
	plane = &cinfo->master->planes[index];
	if ((size_t)row >= plane->rows_of_blocks || (size_t)column >= plane->columns_of_blocks)
		return;

	/* Every zero coefficient yields CENTERJSAMPLE after level shift. */
	size = (size_t)plane->block_size;
	out = plane->samples + (size_t)row * size * plane->stride + (size_t)column * size;
	for (y = 0; y < size; y++)
		memset(out + y * plane->stride, CENTERJSAMPLE, size);
}

/* Fills a block rectangle [col_start, col_end) x [row_start, row_end) with CENTERJSAMPLE. */
static void
jpeg_compat_fill_rect_center(
	j_decompress_ptr cinfo,
	int index,
	JDIMENSION col_start,
	JDIMENSION col_end,
	JDIMENSION row_start,
	JDIMENSION row_end)
{
	struct jpeg_plane *plane;
	JSAMPLE *out;
	size_t size;
	size_t col_limit;
	size_t row_limit;
	size_t span;
	size_t row;
	size_t y;

	/* Clips the block rectangle to the allocated plane bounds. */
	plane = &cinfo->master->planes[index];
	if ((size_t)col_start >= (size_t)col_end || (size_t)row_start >= (size_t)row_end)
		return;
	if ((size_t)col_start >= plane->columns_of_blocks || (size_t)row_start >= plane->rows_of_blocks)
		return;

	col_limit = (size_t)col_end;
	if (col_limit > plane->columns_of_blocks)
		col_limit = plane->columns_of_blocks;

	row_limit = (size_t)row_end;
	if (row_limit > plane->rows_of_blocks)
		row_limit = plane->rows_of_blocks;

	size = (size_t)plane->block_size;

	/* A full-width span is contiguous across block rows and takes one memset. */
	if (col_start == 0 && col_limit == plane->columns_of_blocks) {
		out = plane->samples + (size_t)row_start * size * plane->stride;
		memset(out, CENTERJSAMPLE, (row_limit - (size_t)row_start) * size * plane->stride);
		return;
	}

	/* Otherwise fills each sample row of the rectangle. */
	span = (col_limit - (size_t)col_start) * size;
	for (row = (size_t)row_start; row < row_limit; row++) {
		out = plane->samples + row * size * plane->stride + (size_t)col_start * size;
		for (y = 0; y < size; y++)
			memset(out + y * plane->stride, CENTERJSAMPLE, span);
	}
}

/*
 * Decodes one sequential block into its coefficients and puts its samples
 * at a block position of the plane.
 */
static void
jpeg_compat_decode_sequential(
	j_decompress_ptr cinfo,
	int index,
	JDIMENSION column,
	JDIMENSION row)
{
	struct jpeg_decomp_master *master;
	struct jpeg_plane *plane;
	JCOEF coefficients[DCTSIZE2];

	/* The block's coefficients, the DC added to the component's prediction. */
	master = cinfo->master;
	plane = &master->planes[index];
	memset(coefficients, 0, sizeof(coefficients));
	zjpeg_entropy_sequential_block(&master->entropy, master->dc_codes[index], master->ac_codes[index], &plane->prediction, coefficients);

	/* The samples. */
	jpeg_compat_store_block(cinfo, index, column, row, coefficients);
}

/* Finds the coefficients kept for a block position of a component's plane (NULL outside it). */
static JCOEF *
jpeg_compat_coefficients(
	j_decompress_ptr cinfo,
	int index,
	JDIMENSION column,
	JDIMENSION row)
{
	struct jpeg_plane *plane;

	/* A block outside the plane (a corrupt frame) has none. */
	plane = &cinfo->master->planes[index];
	if ((size_t)row >= plane->rows_of_blocks || (size_t)column >= plane->columns_of_blocks)
		return NULL;

	/* Succeeded: the block's 64 coefficients, blocks row by row. */
	return plane->coefficients + ((size_t)row * plane->columns_of_blocks + column) * DCTSIZE2;
}

/* Puts a block's samples (its inverse DCT) at a block position of its component's plane. */
static void
jpeg_compat_store_block(
	j_decompress_ptr cinfo,
	int index,
	JDIMENSION column,
	JDIMENSION row,
	const JCOEF *coefficients)
{
	struct jpeg_decomp_master *master;
	jpeg_component_info *component;
	struct jpeg_plane *plane;

	/* A block outside the plane (a corrupt frame) is dropped. */
	master = cinfo->master;
	component = &master->components[index];
	plane = &master->planes[index];
	if ((size_t)row >= plane->rows_of_blocks || (size_t)column >= plane->columns_of_blocks)
		return;

	/* The inverse DCT into the plane. */
	jpeg_compat_transform(plane, coefficients, master->quant[component->quant_tbl_no].quantval, column, row);
}

/* Puts a block's inverse DCT, full or reduced to the plane's block size, at its block position in the plane. */
static void
jpeg_compat_transform(
	struct jpeg_plane *plane,
	const JCOEF *coefficients,
	const UINT16 *quantization,
	JDIMENSION column,
	JDIMENSION row)
{
	JSAMPLE *out;
	size_t size;

	/* The block's first sample in the plane. */
	size = (size_t)plane->block_size;
	out = plane->samples + (size_t)row * size * plane->stride + (size_t)column * size;

	/* A full block takes the 8-point transform, a smaller one the reduced transform. */
	if (plane->block_size == DCTSIZE) {
		zjpeg_block_to_samples(coefficients, quantization, out, (ptrdiff_t)plane->stride);
	} else {
		zjpeg_block_to_reduced_samples(coefficients, quantization, plane->block_size, out, (ptrdiff_t)plane->stride);
	}
}

/*
 * Gives each component of a scan the quantization table it keeps.
 *
 * Samples can only be made when all scans have been read, and by then the file
 * may have redefined a table.  ITU-T T.81 (09/92) B.2.2 forbids that while scans
 * of the component remain, but the picture must be defined for such files too.
 *
 * A component keeps the 64 values its table had when the header of the first scan
 * that names the component was read.  Any kind of scan counts as the first, and
 * tables that come later change nothing for it.  Components that have had no scan
 * yet still see the newer tables.
 *
 * If the table number is above 3, or no such table has been read, the image
 * cannot be decoded, and the error gives the number.  That holds also for a
 * component the output does not use.
 *
 * The code follows the steps written above.  The same procedure is also
 * found in libjpeg-turbo 3.1.0 (based on the Independent JPEG Group's
 * software), src/jdinput.c,
 * latch_quant_tables().
 */
static void
jpeg_compat_give_quantizers(
	j_decompress_ptr cinfo)
{
	struct jpeg_decomp_master *master;
	jpeg_component_info *component;
	const JQUANT_TBL *table;
	int number;
	int index;
	int slot;

	/* Copies the table of each component that this scan names for the first time. */
	master = cinfo->master;
	for (slot = 0; slot < master->scan_count; slot++) {
		index = master->scan_components[slot];
		if (master->has_own_quantizer[index])
			continue;

		/* Finds the table the component names. */
		component = &master->components[index];
		number = component->quant_tbl_no;
		table = NULL;
		if (number >= 0 && number < NUM_QUANT_TBLS)
			table = cinfo->quant_tbl_ptrs[number];

		/* Without it the component's samples cannot be made. */
		if (table == NULL)
			jpeg_compat_fail_number((j_common_ptr)cinfo, ZJPEG_NOTICE_QUANT_MISSING, number, 0);

		/* The component's description points at the copy it keeps. */
		master->own_quantizer[index] = *table;
		master->has_own_quantizer[index] = TRUE;
		component->quant_table = &master->own_quantizer[index];
	}
}

/* Gives the values of the table a component keeps, in natural order, or NULL when no scan has named it. */
static const UINT16 *
jpeg_compat_component_quantizer(
	j_decompress_ptr cinfo,
	int index)
{
	/* A component without any scan has no table. */
	if (!cinfo->master->has_own_quantizer[index])
		return NULL;

	/* Succeeded: the component's own copy. */
	return cinfo->master->own_quantizer[index].quantval;
}

/*
 * Finds the places in a scan where a restart marker stands, and its number.
 *
 * ITU-T T.81 (09/92) B.2.1 divides the MCUs of a scan into intervals.  Each has
 * as many MCUs as restart_interval said when the scan header was read, except the
 * last, which has the rest.  A restart marker stands between two intervals.  So
 * there is none before the first MCU, none after the last one even if the last
 * interval is full, and none at all if restart_interval is 0, which is also
 * its value when no DRI segment (B.2.4.4) has set it.
 *
 * The first marker of every scan has number 0, each following one is one higher,
 * and 0 comes again after 7.
 *
 * The code follows the steps written above.  The same procedure is also
 * found in libjpeg-turbo 3.1.0 (based on the Independent JPEG Group's
 * software), src/jdhuff.c and src/jdphuff.c,
 * decode_mcu(), decode_mcu_DC_first(), decode_mcu_AC_first(),
 * decode_mcu_DC_refine() and decode_mcu_AC_refine().
 */
static int
jpeg_compat_before_mcu(
	j_decompress_ptr cinfo,
	JDIMENSION mcu)
{
	JDIMENSION interval;
	JDIMENSION passed;
	int left;

	/* A scan without intervals, and the start of the scan, have no marker. */
	interval = (JDIMENSION)cinfo->restart_interval;
	if (interval == 0 || mcu == 0)
		return 0;

	/* Within an interval there is none either. */
	if (mcu % interval != 0)
		return 0;

	/* Crosses the marker before this MCU; its number counts from 0 and wraps after 7. */
	passed = mcu / interval;
	left = jpeg_compat_cross_interval(cinfo, (int)((passed - 1U) % 8U));
	return left;
}

/*
 * Crosses from one restart interval to the next, given the number expected.
 *
 * Data left over from the old interval is skipped up to the next marker.  The
 * restart marker with the expected number is consumed.  For any other marker the
 * source's resync_to_restart decides; a program can replace that function, and it
 * is also the one that warns.  It has either consumed a marker or left one.
 *
 * If a marker was consumed, the new interval reads the data behind it, and a lack
 * of data in the old interval is forgotten.  If one was left, or the function
 * returned FALSE, the new interval has no data: every bit it needs is 0, a lack
 * of data in the old interval goes on, and the marker stays for whoever looks for
 * the next one.
 *
 * Either way the interval starts as ITU-T T.81 (09/92) E.2.4 and G.1.2.2 require,
 * with the DC predictions of all components of the scan and the end-of-band run
 * set to 0.
 *
 * Returns the marker left in place (0 if a restart marker was consumed).
 *
 * The code follows the steps written above.  The same procedure is also
 * found in libjpeg-turbo 3.1.0 (based on the Independent JPEG Group's
 * software), src/jdhuff.c, src/jdphuff.c and src/jdmarker.c,
 * process_restart() and read_restart_marker().
 */
static int
jpeg_compat_cross_interval(
	j_decompress_ptr cinfo,
	int expected_number)
{
	struct jpeg_decomp_master *master;
	boolean resynced;
	int marker;
	int left;
	int slot;

	/* Ends the old interval and lets the source go on behind the bytes it used. */
	master = cinfo->master;
	marker = zjpeg_entropy_end_interval(&master->entropy);
	jpeg_compat_give_input(cinfo);

	/* The reader has not met the marker yet: what is left of the data is passed over. */
	if (marker == 0)
		marker = jpeg_compat_advance_to_marker(cinfo);

	/* The marker that is due is used up; for any other one the source decides. */
	left = 0;
	if (marker != JPEG_RST0 + expected_number) {
		master->marker = marker;
		resynced = (*cinfo->src->resync_to_restart)(cinfo, expected_number);
		left = master->marker;
		master->marker = 0;

		/* A source that could not recover leaves the marker where it was. */
		if (!resynced && left == 0)
			left = marker;
	}

	/* The new interval reads from where the source now stands, unless a marker was left. */
	jpeg_compat_take_input(cinfo);
	zjpeg_entropy_begin_interval(&master->entropy, left);

	/* Predictions and the end-of-band run start from nothing. */
	for (slot = 0; slot < master->scan_count; slot++)
		master->planes[master->scan_components[slot]].prediction = 0;

	master->band.blocks_without_codes = 0;

	/* Tells the caller whether a marker remains in place. */
	return left;
}

/*
 * Tells whether the remaining restart intervals of the scan can be skipped
 * directly because the default recovery will keep the same non-restart
 * marker in place on every remaining interval without emitting output.
 *
 * When skipping is allowed, num_warnings and the last mismatch message are
 * updated to match running every remaining restart boundary one by one.
 */
static int
jpeg_compat_can_skip_restarts(
	j_decompress_ptr cinfo,
	int left,
	JDIMENSION total_mcus,
	JDIMENSION done)
{
	struct jpeg_error_mgr std_err;
	JDIMENSION interval;
	JDIMENSION last_cross;
	JDIMENSION current_cross;
	long remaining_crosses;

	/* A consumed restart or an active custom resync callback must proceed interval by interval. */
	if (left == 0)
		return 0;
	if (cinfo->src->resync_to_restart != jpeg_resync_to_restart)
		return 0;

	/* Only non-restart markers from 0xC0 upward are always kept by zjpeg_restart_decide. */
	if (left < JPEG_KEEP_MARKER_MIN)
		return 0;
	if (left >= JPEG_RST0 && left <= JPEG_RST0 + 7)
		return 0;

	/* Leaves the next interval to run normally until exhausted is already set. */
	if (!cinfo->master->entropy.exhausted)
		return 0;

	/* Preserves custom emit_message callbacks and detailed warning tracing. */
	jpeg_std_error(&std_err);
	if (cinfo->err->emit_message != std_err.emit_message)
		return 0;
	if (cinfo->err->trace_level >= 3 || cinfo->err->num_warnings <= 0)
		return 0;

	interval = (JDIMENSION)cinfo->restart_interval;
	if (interval == 0 || done >= total_mcus)
		return 0;

	/* Accounts for the ZJPEG_NOTICE_RESTART_MISMATCH warnings of all skipped interval boundaries. */
	last_cross = (total_mcus - 1U) / interval;
	current_cross = done / interval;
	if (last_cross > current_cross) {
		remaining_crosses = (long)(last_cross - current_cross);
		if (cinfo->err->num_warnings > LONG_MAX - remaining_crosses)
			cinfo->err->num_warnings = LONG_MAX;
		else
			cinfo->err->num_warnings += remaining_crosses;

		cinfo->err->msg_code = ZJPEG_NOTICE_RESTART_MISMATCH;
		cinfo->err->msg_parm.i[0] = left;
		cinfo->err->msg_parm.i[1] = (int)((last_cross - 1U) % 8U);
	}

	/* Succeeded: all remaining intervals repeat the same empty state. */
	return 1;
}
