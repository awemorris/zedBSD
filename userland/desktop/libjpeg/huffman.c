/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib AND IJG
 */

/*
 * Decoding one scan: its Huffman tables are built (parts/code_table.c), its
 * MCUs are read (parts/entropy_scan.c for sequential blocks and for the DC of
 * a progressive image, parts/band_scan.c for a band of AC coefficients), and
 * the restart intervals are crossed (ITU-T T.81 (09/92) B.2.1 and B.2.4.4).
 * A sequential block is turned into samples at once
 * (parts/block_transform.c).  A progressive scan only adds to the
 * coefficients kept for each block, and jpeg_compat_finish_progressive turns
 * them into samples after the last scan.
 *
 * Damaged data does not stop the decoding.  Once the data of an interval has
 * run out, its remaining MCUs get no values (a sequential block is then
 * uniform gray), and a code that no table has is reported and read as 0.
 */

#include "internal.h"
#include "parts/block_transform.h"

#include <string.h>

static void jpeg_compat_scan_tables(j_decompress_ptr cinfo);
static const struct zjpeg_code_table *jpeg_compat_code_table(j_decompress_ptr cinfo, int is_ac, int number, unsigned *built);
static void jpeg_compat_start_entropy(j_decompress_ptr cinfo);
static void jpeg_compat_start_band(j_decompress_ptr cinfo);
static void jpeg_compat_take_input(j_decompress_ptr cinfo);
static void jpeg_compat_give_input(j_decompress_ptr cinfo);
static int jpeg_compat_more_input(void *owner, const uint8_t **next, size_t *left);
static void jpeg_compat_report_input(void *owner, enum zjpeg_entropy_problem problem);
static void jpeg_compat_decode_block(j_decompress_ptr cinfo, int index, JDIMENSION column, JDIMENSION row, int skip);
static void jpeg_compat_decode_sequential(j_decompress_ptr cinfo, int index, JDIMENSION column, JDIMENSION row);
static JCOEF *jpeg_compat_coefficients(j_decompress_ptr cinfo, int index, JDIMENSION column, JDIMENSION row);
static void jpeg_compat_latch_quantization(j_decompress_ptr cinfo);
static void jpeg_compat_store_block(j_decompress_ptr cinfo, int index, JDIMENSION column, JDIMENSION row, const JCOEF *coefficients);
static void jpeg_compat_transform(struct jpeg_plane *plane, const JCOEF *coefficients, const UINT16 *quantization, JDIMENSION column, JDIMENSION row);
static void jpeg_compat_restart(j_decompress_ptr cinfo);
static void jpeg_compat_next_mcu(j_decompress_ptr cinfo, JDIMENSION done);

/*
 * Decodes the scan whose header was just read: its MCUs (one block of
 * its component when it has one, else each component's blocks in turn),
 * with the restart markers between intervals.
 */
void
jpeg_compat_decode_scan(
	j_decompress_ptr cinfo)
{
	struct jpeg_decomp_master *master;
	jpeg_component_info *component;
	JDIMENSION across;
	JDIMENSION down;
	JDIMENSION column;
	JDIMENSION row;
	JDIMENSION done;
	int index;
	int slot;
	int skip;
	int h;
	int v;

	/* The tables it needs, and a clean start: the data from the source, predictions of 0, the first interval. */
	master = cinfo->master;
	jpeg_compat_scan_tables(cinfo);
	jpeg_compat_latch_quantization(cinfo);
	jpeg_compat_start_entropy(cinfo);

	/* A progressive scan of AC coefficients starts its band. */
	if (cinfo->progressive_mode && master->spectral_start != 0)
		jpeg_compat_start_band(cinfo);
	for (slot = 0; slot < master->scan_count; slot++)
		master->planes[master->scan_components[slot]].prediction = 0;
	master->restarts_left = cinfo->restart_interval;
	master->next_restart = 0;

	/* One component: its blocks row by row, each block an MCU. */
	done = 0;
	if (master->scan_count == 1) {
		index = master->scan_components[0];
		component = &master->components[index];
		across = component->width_in_blocks;
		down = component->height_in_blocks;
		for (row = 0; row < down; row++) {
			for (column = 0; column < across; column++) {
				jpeg_compat_next_mcu(cinfo, done);
				skip = master->entropy.exhausted;
				jpeg_compat_decode_block(cinfo, index, column, row, skip);
				zjpeg_entropy_end_unit(&master->entropy);
				done++;
			}
		}
	} else {
		/* Several: each MCU holds each component's h by v blocks. */
		for (row = 0; row < master->mcus_down; row++) {
			for (column = 0; column < master->mcus_across; column++) {
				jpeg_compat_next_mcu(cinfo, done);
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
			}
		}
	}

	/* The marker that ended the data is the next one read; without one the source goes on. */
	master->marker = zjpeg_entropy_end_interval(&master->entropy);
	jpeg_compat_give_input(cinfo);

	/* Succeeded: the scan's components are decoded. */
	for (slot = 0; slot < master->scan_count; slot++)
		master->planes[master->scan_components[slot]].decoded = 1;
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
	JDIMENSION across;
	JDIMENSION down;
	JDIMENSION column;
	JDIMENSION row;
	int index;

	/* Each component's blocks, row by row, with the table its first scan latched. */
	master = cinfo->master;
	for (index = 0; index < cinfo->num_components; index++) {
		plane = &master->planes[index];
		across = (JDIMENSION)plane->blocks_across;
		down = (JDIMENSION)plane->blocks_down;

		/* A component no scan named keeps its plane at the centre sample. */
		if (!plane->quant_latched)
			continue;
		for (row = 0; row < down; row++) {
			for (column = 0; column < across; column++) {
				jpeg_compat_transform(
					plane,
					plane->coefficients + ((size_t)row * across + column) * DCTSIZE2,
					plane->quant.quantval,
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
 * and the AC table for a band of AC.  Every component needs its
 * quantization table.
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

	/* Each component of the scan: its Huffman and quantization tables. */
	built = 0;
	for (slot = 0; slot < master->scan_count; slot++) {
		index = master->scan_components[slot];
		component = &master->components[index];
		if (needs_dc)
			master->dc_codes[index] = jpeg_compat_code_table(cinfo, 0, component->dc_tbl_no, &built);
		if (needs_ac)
			master->ac_codes[index] = jpeg_compat_code_table(cinfo, 1, component->ac_tbl_no, &built);
		if (!master->quant[component->quant_tbl_no].sent_table)
			jpeg_compat_fail_number((j_common_ptr)cinfo, ZJPEG_NOTICE_QUANT_MISSING, component->quant_tbl_no, 0);
	}
}

/*
 * Builds the decoding table of the DC (is_ac 0) or AC table with a number,
 * unless this scan has built it already (built holds a bit for each).  A
 * sequential file may leave tables 0 and 1 out, and the typical tables of
 * ITU-T T.81 (09/92) K.3 then stand for them; a progressive scan needs
 * every table it uses.
 */
static const struct zjpeg_code_table *
jpeg_compat_code_table(
	j_decompress_ptr cinfo,
	int is_ac,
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
	codes = master->codes[is_ac][number];
	flag = 1U << (is_ac * NUM_HUFF_TBLS + number);
	if ((*built & flag) != 0)
		return codes;

	/* The counts and symbols the file gave, or else the typical ones. */
	given = &master->dc_tables[number];
	if (is_ac)
		given = &master->ac_tables[number];
	if (given->sent_table) {
		counts = &given->bits[1];
		symbols = given->huffval;
	} else {
		status = -1;
		if (!cinfo->progressive_mode)
			status = zjpeg_code_table_typical(is_ac, number, typical_counts, typical_symbols);
		if (status != 0)
			jpeg_compat_fail_number((j_common_ptr)cinfo, ZJPEG_NOTICE_HUFFMAN_MISSING, number, 0);
		counts = typical_counts;
		symbols = typical_symbols;
	}

	/* The storage, kept for the object's later scans and images. */
	if (codes == NULL) {
		codes = jpeg_compat_alloc(cinfo, JPOOL_PERMANENT, sizeof(*codes));
		master->codes[is_ac][number] = codes;
	}

	/* The table, whose DC symbols are the sizes of a difference. */
	highest = 15;
	if (is_ac)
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

/* The entropy reader's bytes go on from where the source stands. */
static void
jpeg_compat_take_input(
	j_decompress_ptr cinfo)
{
	struct zjpeg_entropy_reader *entropy;

	/* The bytes at hand. */
	entropy = &cinfo->master->entropy;
	entropy->input.next = cinfo->src->next_input_byte;
	entropy->input.left = cinfo->src->bytes_in_buffer;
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
	JCOEF zero[DCTSIZE2];
	JCOEF *block;
	int low;
	int damaged;

	/* A sequential block becomes samples at once; without data its coefficients are all zero, which is uniform gray. */
	master = cinfo->master;
	if (!cinfo->progressive_mode) {
		if (skip) {
			memset(zero, 0, sizeof(zero));
			jpeg_compat_store_block(cinfo, index, column, row, zero);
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
	if ((size_t)row >= plane->blocks_down || (size_t)column >= plane->blocks_across)
		return NULL;

	/* Succeeded: the block's 64 coefficients, blocks row by row. */
	return plane->coefficients + ((size_t)row * plane->blocks_across + column) * DCTSIZE2;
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
	if ((size_t)row >= plane->blocks_down || (size_t)column >= plane->blocks_across)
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
 * Latches the quantization table of each component of a progressive scan
 * the first time the component is scanned: its coefficients go through
 * the inverse DCT only at the end, with the table in force then.
 */
static void
jpeg_compat_latch_quantization(
	j_decompress_ptr cinfo)
{
	struct jpeg_decomp_master *master;
	jpeg_component_info *component;
	struct jpeg_plane *plane;
	int index;
	int slot;

	/* Only a progressive image keeps coefficients. */
	master = cinfo->master;
	if (!cinfo->progressive_mode)
		return;

	/* Each component of the scan not latched yet. */
	for (slot = 0; slot < master->scan_count; slot++) {
		index = master->scan_components[slot];
		component = &master->components[index];
		plane = &master->planes[index];
		if (plane->quant_latched)
			continue;
		plane->quant = master->quant[component->quant_tbl_no];
		plane->quant_latched = 1;
	}
}

/* Starts an MCU: at the end of a restart interval, the restart marker comes first. */
static void
jpeg_compat_next_mcu(
	j_decompress_ptr cinfo,
	JDIMENSION done)
{
	struct jpeg_decomp_master *master;

	/* No intervals, or the first MCU. */
	master = cinfo->master;
	if (cinfo->restart_interval == 0)
		return;
	if (done != 0 && master->restarts_left == 0)
		jpeg_compat_restart(cinfo);

	/* One MCU of the interval is used. */
	master->restarts_left--;
}

/*
 * Reads a restart marker: the bits left are padding, the marker should be
 * the next RSTn (else the source's resync decides, leaving a marker that
 * belongs to a later place), and the predictions start again.
 */
static void
jpeg_compat_restart(
	j_decompress_ptr cinfo)
{
	struct jpeg_decomp_master *master;
	int marker;
	int slot;

	/* The marker the data ran into, or the next one in the source. */
	master = cinfo->master;
	marker = zjpeg_entropy_end_interval(&master->entropy);
	jpeg_compat_give_input(cinfo);
	if (marker == 0)
		marker = jpeg_compat_next_marker(cinfo);
	master->marker = marker;

	/* The expected RSTn is used up; anything else is for the source to resynchronize. */
	if (marker == JPEG_RST0 + master->next_restart) {
		master->marker = 0;
	} else {
		cinfo->src->resync_to_restart(cinfo, master->next_restart);
	}

	/* A new interval, without data while a marker is left in place. */
	jpeg_compat_take_input(cinfo);
	zjpeg_entropy_begin_interval(&master->entropy, master->marker);

	/* New predictions and no end-of-band run. */
	for (slot = 0; slot < master->scan_count; slot++)
		master->planes[master->scan_components[slot]].prediction = 0;
	master->band.blocks_without_codes = 0;
	master->next_restart = (master->next_restart + 1) & 7;
	master->restarts_left = cinfo->restart_interval;
}
