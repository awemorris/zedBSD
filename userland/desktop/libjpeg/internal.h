/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The private declarations of the library: the state of a decompression
 * object behind cinfo->master and the functions the files share.  The rules
 * of the format that need no decoder state are in parts/: the Huffman tables,
 * the entropy-coded data, the inverse DCT, the AC scans of a progressive
 * image, upsampling, colour conversion, the messages and the default error
 * manager, the data sources and the markers.
 *
 * jpeg_start_decompress reads the whole image.  The blocks of each component
 * are turned into a plane of samples, padded to whole MCUs; where
 * scale_num / scale_denom asks for a smaller picture, each block gives fewer
 * samples through a reduced inverse DCT.  A progressive image keeps the
 * coefficients of each component until its last scan and is turned into
 * samples then.  jpeg_read_scanlines makes one row at a time: each
 * component's row is spread to the width of the picture, by the triangle
 * methods unless plain repetition is asked for, and the colours are
 * converted.
 */

#ifndef KERN_LIBJPEG_INTERNAL_H
#define KERN_LIBJPEG_INTERNAL_H

#include <jpeglib.h>

#include "parts/band_scan.h"
#include "parts/byte_source.h"
#include "parts/code_table.h"
#include "parts/entropy_scan.h"
#include "parts/notice.h"

#include <stdint.h>

/*
 * The states of a decompression object (global_state).  The numbers are
 * private to the library, except that 0 always means unusable.
 */
enum jpeg_state {
	/* Never made, or destroyed. */
	JPEG_STATE_UNUSABLE = 0,

	/* Made or aborted: a header may be read. */
	JPEG_STATE_CREATED = 1,

	/* A header has been read: the image may be started. */
	JPEG_STATE_HEADER_READ = 2,

	/* The image has been started: rows may be read. */
	JPEG_STATE_ROWS = 3
};

/* How a row's colour is made from the components. */
enum color_conversion {
	COLOR_COPY,
	COLOR_YCC_RGB,
	COLOR_GRAY_RGB,
	COLOR_RGB_RGB,
	COLOR_YCC_GRAY,
	COLOR_RGB_GRAY,
	COLOR_YCCK_CMYK
};

/* The most components a frame may have (gray, YCbCr, RGB, CMYK or YCCK). */
#define JPEG_COMPONENTS_MAX	4

/* The markers jpeg_save_markers can keep: APP0 to APP15, then COM. */
#define JPEG_SAVED_KINDS	17

/* The largest image decoded, in samples of all its planes. */
#define JPEG_SAMPLES_MAX	((size_t)1024U * 1024U * 1024U)

/*
 * The largest number of scans decoded for one image.
 *
 * A normal progressive JPEG file has around ten scans; capping the count
 * prevents images packed with empty or repeated scans from spending excessive
 * time in scan headers and per-scan setup.
 */
#define JPEG_SCAN_LIMIT		500

/*
 * One component's decoded samples: the plane (stride bytes a row,
 * padded to whole MCUs), its rows, and the DC prediction of the scan.
 * Each block of the component is block_size by block_size samples of
 * the plane (8, or 4, 2 or 1 when the output is scaled down: the
 * component's DCT_scaled_size), columns_of_blocks by rows_of_blocks blocks.
 * A progressive image also keeps the coefficients of each block of the
 * plane (64 a block, block rows one after another).
 */
struct jpeg_plane {
	JSAMPLE *samples;
	size_t stride;
	size_t rows;
	int block_size;
	size_t columns_of_blocks;
	size_t rows_of_blocks;
	int prediction;
	int decoded;
	JCOEF *coefficients;
};

/*
 * An allocation of a pool, followed by the caller's bytes (aligned for
 * any object).
 */
struct jpeg_pool_block {
	struct jpeg_pool_block *next;
	union {
		long long integer;
		long double real;
		void *pointer;
		void (*function)(void);
	} align;
};

/*
 * The decoder's state (cinfo->master): the pools, the source, the tables,
 * the frame and its planes, the scan being read and its data, and the
 * output rows.
 */
struct jpeg_decomp_master {
	/* The allocations of each pool. */
	struct jpeg_pool_block *pools[JPOOL_NUMPOOLS];

	/* The library's own data source once jpeg_stdio_src or jpeg_mem_src made it (NULL before). */
	struct zjpeg_byte_source *byte_source;

	/*
	 * The tables as the file gave them, and the decoding tables of the
	 * Huffman ones (DC in codes[0], AC in codes[1]; made when first used).
	 * dc_codes and ac_codes are the ones each component of the scan uses.
	 */
	JQUANT_TBL quant[NUM_QUANT_TBLS];
	JHUFF_TBL dc_tables[NUM_HUFF_TBLS];
	JHUFF_TBL ac_tables[NUM_HUFF_TBLS];
	struct zjpeg_code_table *codes[2][NUM_HUFF_TBLS];
	const struct zjpeg_code_table *dc_codes[JPEG_COMPONENTS_MAX];
	const struct zjpeg_code_table *ac_codes[JPEG_COMPONENTS_MAX];

	/* The frame. */
	int frame_seen;
	jpeg_component_info components[JPEG_COMPONENTS_MAX];
	struct jpeg_plane planes[JPEG_COMPONENTS_MAX];
	JDIMENSION unit_grid_width;
	JDIMENSION unit_grid_height;

	/* The scan: its components (indexes into components) and spectral selection. */
	int scan_count;
	int scan_components[MAX_COMPS_IN_SCAN];
	int spectral_start;
	int spectral_end;
	int approximation;

	/*
	 * The reader of the scan's entropy-coded data, the marker met after it
	 * (or 0), and whether the source's end has been reported.
	 */
	struct zjpeg_entropy_reader entropy;
	int marker;
	int eof_warned;

	/*
	 * The AC scan of a progressive image being read: what it covers (with
	 * the blocks an end-of-band run still passes over), and where its bits
	 * and codes come from.
	 */
	struct zjpeg_band band;
	struct zjpeg_bit_source band_source;

	/*
	 * How many bytes of each kind of marker jpeg_save_markers asked to
	 * keep (APP0 to APP15, then COM; 0 keeps none).
	 */
	unsigned int save_limit[JPEG_SAVED_KINDS];

	/* The two bytes of EOI, read in place of input that has run out. */
	JOCTET end_of_input_marker[2];

	/*
	 * The end of marker_list, where the next saved marker is linked.  It has a
	 * meaning only while the list is not empty.
	 */
	jpeg_saved_marker_ptr newest_saved_marker;

	/*
	 * For each component of the frame, the quantization table it keeps, taken at
	 * the first scan that names it (has_own_quantizer tells whether it has one).
	 */
	JQUANT_TBL own_quantizer[JPEG_COMPONENTS_MAX];
	boolean has_own_quantizer[JPEG_COMPONENTS_MAX];

	/*
	 * The history of a progressive image, from the frame header on: for each
	 * coefficient in zigzag order the Al of the latest scan that carried it (0
	 * without one), which is the Ah the next one should have, and whether the
	 * component has had a DC scan with Ah of 0.
	 */
	uint8_t next_high_position[JPEG_COMPONENTS_MAX][DCTSIZE2];
	boolean has_first_dc_scan[JPEG_COMPONENTS_MAX];

	/*
	 * For jpeg_finish_decompress: whether the last scan's data ran out before
	 * its blocks did, and whether the image's EOI has been read.
	 */
	boolean scan_was_cut_short;
	boolean has_read_end;

	/* How jpeg_read_scanlines makes a row's colour. */
	enum color_conversion conversion;

	/* The rows of each component upsampled to the output's width, and the output's own colour. */
	JSAMPLE *upsampled[JPEG_COMPONENTS_MAX];
};

/* Errors and warnings (error.c). */
void jpeg_compat_fail(j_common_ptr cinfo, int code);
void jpeg_compat_fail_number(j_common_ptr cinfo, int code, int first, int second);
void jpeg_compat_warn(j_common_ptr cinfo, int code);

/* Memory (memory.c). */
void jpeg_compat_build_object_state(j_common_ptr cinfo);
void *jpeg_compat_alloc(j_decompress_ptr cinfo, int pool, size_t size);

/* The markers and the bytes of the source (marker.c). */
int jpeg_compat_fetch_source_byte(j_decompress_ptr cinfo);
int jpeg_compat_process_segments(j_decompress_ptr cinfo, int in_image);
int jpeg_compat_advance_to_marker(j_decompress_ptr cinfo);
void jpeg_compat_skip_to_eoi(j_decompress_ptr cinfo);

/* Entropy decoding (huffman.c). */
void jpeg_compat_decode_scan(j_decompress_ptr cinfo);
void jpeg_compat_finish_progressive(j_decompress_ptr cinfo);

#endif
