/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The public calls of decompression.  jpeg_read_header reads the markers up
 * to the first scan, jpeg_start_decompress reads every scan into planes of
 * samples, and jpeg_read_scanlines makes one output row at a time: each
 * component's row is spread to the width of the picture
 * (parts/chroma_expand.c) and its colour converted (parts/color_convert.c).
 */

#include "internal.h"
#include "parts/chroma_expand.h"
#include "parts/color_convert.h"
#include "parts/stream_rules.h"

#include <limits.h>
#include <string.h>

static void decompress_refuse_caller(j_decompress_ptr cinfo, size_t structsize, int code, int wanted, int given);
static void decompress_preset_output(j_decompress_ptr cinfo);
static void decompress_output_defaults(j_decompress_ptr cinfo);
static int decompress_block_samples(j_decompress_ptr cinfo);
static boolean decompress_image_complete(j_decompress_ptr cinfo);
static void decompress_unknown_transform(j_decompress_ptr cinfo);
static void decompress_geometry(j_decompress_ptr cinfo);
static void decompress_scale(j_decompress_ptr cinfo);
static void decompress_component_ratios(j_decompress_ptr cinfo, int index, JDIMENSION *ratio_h, JDIMENSION *ratio_v);
static void decompress_start_image(j_decompress_ptr cinfo);
static void decompress_choose_conversion(j_decompress_ptr cinfo, boolean must_exist);
static int decompress_layout(J_COLOR_SPACE space, struct zjpeg_pixel_layout *layout);
static void decompress_row(j_decompress_ptr cinfo, JDIMENSION y, JSAMPROW out);
static void decompress_upsample(j_decompress_ptr cinfo, int index, JDIMENSION y);
static void decompress_convert(j_decompress_ptr cinfo, JSAMPROW out);
static void decompress_state(j_decompress_ptr cinfo, int state);

/*
 * Makes a decompression object that has no image yet.
 *
 * On entry only err and client_data have a meaning; no other field may be read.
 * The call fails if version is not JPEG_LIB_VERSION, if structsize is not the
 * size of this header's structure, or if memory runs out.  The first two report
 * the value wanted and the value given, INT_MAX standing for a larger size.
 *
 * A failed object must be safe to destroy, and error_exit may destroy it at once.
 * So before an error is reported, all memory taken is given back, mem is NULL and
 * global_state is 0.  When the size or the version is wrong, the caller's
 * structure may be shorter than this one: only the part that is a struct
 * jpeg_common_struct is written, and nothing if structsize is less than that.
 *
 * After success err and client_data are as they were, is_decompressor is TRUE,
 * the memory manager and the decoder's own state exist, no marker is set to be
 * kept, all other fields are zero, and jpeg_read_header may be called.
 *
 * The code follows the steps written above.  The same procedure is also
 * found in libjpeg-turbo 3.1.0 (based on the Independent JPEG Group's
 * software), src/jdapimin.c,
 * jpeg_CreateDecompress().
 */
void
jpeg_CreateDecompress(
	j_decompress_ptr cinfo,
	int version,
	size_t structsize)
{
	struct jpeg_error_mgr *err;
	void *client_data;
	int given;

	/* Refuses a program built with another version of the header. */
	if (version != JPEG_LIB_VERSION)
		decompress_refuse_caller(cinfo, structsize, ZJPEG_NOTICE_API_VERSION, JPEG_LIB_VERSION, version);

	/* Refuses a program whose structure does not have this library's size. */
	if (structsize != sizeof(*cinfo)) {
		/* A size that no int holds is reported as the largest one. */
		given = INT_MAX;
		if (structsize < (size_t)INT_MAX)
			given = (int)structsize;

		decompress_refuse_caller(cinfo, structsize, ZJPEG_NOTICE_API_SIZE, (int)sizeof(*cinfo), given);
	}

	/* Clears the whole object, keeping the two members the program had filled in. */
	err = cinfo->err;
	client_data = cinfo->client_data;
	memset(cinfo, 0, sizeof(*cinfo));
	cinfo->err = err;
	cinfo->client_data = client_data;
	cinfo->is_decompressor = TRUE;

	/*
	 * Makes the memory manager and the decoder's state, all zero.  If that
	 * fails the object still has no memory and an unusable state.
	 */
	jpeg_compat_build_object_state((j_common_ptr)cinfo);

	/* From here on a header can be read. */
	cinfo->global_state = JPEG_STATE_CREATED;
}

/*
 * Ends a decompression object and frees all it holds.
 */
void
jpeg_destroy_decompress(
	j_decompress_ptr cinfo)
{
	/* The common destruction. */
	jpeg_destroy((j_common_ptr)cinfo);
}

/*
 * Abandons the image in progress (the object can read another).
 */
void
jpeg_abort_decompress(
	j_decompress_ptr cinfo)
{
	/* The common abort. */
	jpeg_abort((j_common_ptr)cinfo);
}

/*
 * Reads the markers up to the first scan: the image's size, components
 * and colour space, and sets the output's defaults.  Returns
 * JPEG_HEADER_OK, or JPEG_HEADER_TABLES_ONLY for a file of tables alone
 * when require_image is FALSE.
 */
int
jpeg_read_header(
	j_decompress_ptr cinfo,
	boolean require_image)
{
	struct jpeg_decomp_master *master;
	int marker;

	/* Only a new object, or one whose last image ended. */
	if (cinfo->global_state != JPEG_STATE_CREATED)
		jpeg_compat_fail_number((j_common_ptr)cinfo, ZJPEG_NOTICE_API_ORDER, cinfo->global_state, 0);
	if (cinfo->src == NULL)
		jpeg_compat_fail_number((j_common_ptr)cinfo, ZJPEG_NOTICE_API_ORDER, cinfo->global_state, 0);

	/* A clean image: no frame, no marker pending or kept, no JFIF or Adobe facts.  The tables stay for later images (ITU-T T.81 (09/92) B.2.4). */
	master = cinfo->master;
	master->frame_seen = 0;
	cinfo->marker_list = NULL;
	master->newest_saved_marker = NULL;
	master->marker = 0;
	master->eof_warned = 0;
	cinfo->input_scan_number = 0;
	cinfo->restart_interval = 0;
	cinfo->saw_JFIF_marker = FALSE;
	cinfo->saw_Adobe_marker = FALSE;
	cinfo->Adobe_transform = 0;
	cinfo->err->reset_error_mgr((j_common_ptr)cinfo);
	cinfo->src->init_source(cinfo);

	/* The markers up to SOS or EOI. */
	marker = jpeg_compat_process_segments(cinfo, 0);
	if (marker == JPEG_EOI) {
		if (require_image)
			jpeg_compat_fail((j_common_ptr)cinfo, ZJPEG_NOTICE_NO_SCAN);
		jpeg_abort((j_common_ptr)cinfo);
		return JPEG_HEADER_TABLES_ONLY;
	}

	/* The image's geometry and the output's defaults. */
	decompress_geometry(cinfo);
	decompress_preset_output(cinfo);
	decompress_state(cinfo, JPEG_STATE_HEADER_READ);
	jpeg_calc_output_dimensions(cinfo);

	/* Succeeded: the header is read. */
	return JPEG_HEADER_OK;
}

/*
 * Sets the output's size and components from the parameters: the image's
 * size scaled by the 1/8, 1/4 or 1/2 that scale_num / scale_denom asks
 * for (the smallest of them not smaller than the scale asked, else the
 * image's size), each side rounded up.
 */
void
jpeg_calc_output_dimensions(
	j_decompress_ptr cinfo)
{
	/* After the header, before the decoding. */
	if (cinfo->global_state != JPEG_STATE_HEADER_READ)
		jpeg_compat_fail_number((j_common_ptr)cinfo, ZJPEG_NOTICE_API_ORDER, cinfo->global_state, 0);

	/* The scale, the size it gives, and the conversion to the colour space asked for. */
	decompress_scale(cinfo);
	decompress_choose_conversion(cinfo, FALSE);
	cinfo->rec_outbuf_height = 1;
}

/*
 * Decodes the image: every scan up to EOI, into the component planes.
 * Returns TRUE (a source cannot suspend here).
 */
boolean
jpeg_start_decompress(
	j_decompress_ptr cinfo)
{
	boolean complete;
	int marker;

	/* After the header. */
	if (cinfo->global_state != JPEG_STATE_HEADER_READ)
		jpeg_compat_fail_number((j_common_ptr)cinfo, ZJPEG_NOTICE_API_ORDER, cinfo->global_state, 0);

	/* The output's size and a conversion that exists, then the planes and rows. */
	jpeg_calc_output_dimensions(cinfo);
	decompress_choose_conversion(cinfo, TRUE);
	decompress_start_image(cinfo);

	/* Each scan, then the markers to the next scan or the end. */
	for (;;) {
		jpeg_compat_decode_scan(cinfo);
		complete = decompress_image_complete(cinfo);
		if (complete)
			break;
		marker = jpeg_compat_process_segments(cinfo, 1);
		if (marker == JPEG_EOI)
			break;

		/* Stops after the scan limit when another scan follows, warning once. */
		if (cinfo->input_scan_number > JPEG_SCAN_LIMIT) {
			cinfo->err->msg_parm.i[0] = JPEG_SCAN_LIMIT;
			jpeg_compat_warn((j_common_ptr)cinfo, ZJPEG_NOTICE_SCAN_LIMIT);
			break;
		}
	}

	/* A progressive image's coefficients are complete only now. */
	if (cinfo->progressive_mode)
		jpeg_compat_finish_progressive(cinfo);

	/* Succeeded: the rows can be read. */
	cinfo->output_scanline = 0;
	decompress_state(cinfo, JPEG_STATE_ROWS);
	return TRUE;
}

/*
 * Writes up to max_lines output rows into the program's rows; returns how
 * many (0 once every row has been read).
 */
JDIMENSION
jpeg_read_scanlines(
	j_decompress_ptr cinfo,
	JSAMPARRAY scanlines,
	JDIMENSION max_lines)
{
	JDIMENSION count;

	/* After jpeg_start_decompress. */
	if (cinfo->global_state != JPEG_STATE_ROWS)
		jpeg_compat_fail_number((j_common_ptr)cinfo, ZJPEG_NOTICE_API_ORDER, cinfo->global_state, 0);

	/* Asking for rows once every row has been read is reported. */
	if (max_lines > 0 && cinfo->output_scanline >= cinfo->output_height)
		jpeg_compat_warn((j_common_ptr)cinfo, ZJPEG_NOTICE_READ_PAST_END);

	/* Each row, while the image has rows. */
	for (count = 0; count < max_lines && cinfo->output_scanline < cinfo->output_height; count++) {
		decompress_row(cinfo, cinfo->output_scanline, scanlines[count]);
		cinfo->output_scanline++;
	}

	/* Succeeded: the rows written. */
	return count;
}

/*
 * Ends the image once every row has been read: the source is told, the
 * image's memory freed, and the object can read another image.
 */
boolean
jpeg_finish_decompress(
	j_decompress_ptr cinfo)
{
	/* Every row read. */
	if (cinfo->global_state != JPEG_STATE_ROWS)
		jpeg_compat_fail_number((j_common_ptr)cinfo, ZJPEG_NOTICE_API_ORDER, cinfo->global_state, 0);
	if (cinfo->output_scanline < cinfo->output_height)
		jpeg_compat_fail((j_common_ptr)cinfo, ZJPEG_NOTICE_OUTPUT_INCOMPLETE);

	/* What is left of the image in the input. */
	jpeg_compat_skip_to_eoi(cinfo);

	/* The source's end, then the image's memory. */
	cinfo->src->term_source(cinfo);
	jpeg_abort((j_common_ptr)cinfo);

	/* Succeeded: the image is finished. */
	return TRUE;
}

/* Fails the making of an object for a program that does not fit this library (does not return). */
static void
decompress_refuse_caller(
	j_decompress_ptr cinfo,
	size_t structsize,
	int code,
	int wanted,
	int given)
{
	/* Leaves the object safe to destroy, as far as the program's structure reaches. */
	if (structsize >= sizeof(struct jpeg_common_struct)) {
		cinfo->mem = NULL;
		cinfo->global_state = JPEG_STATE_UNUSABLE;
	}

	/* Reports the value wanted and the one the program passed. */
	jpeg_compat_fail_number((j_common_ptr)cinfo, code, wanted, given);
}

/* Sets the colour spaces of the file and the output, then the other parameters a program may change before the image is started. */
static void
decompress_preset_output(
	j_decompress_ptr cinfo)
{
	/* The colour space of the file, and the output's: gray for gray, CMYK for four components, else RGB. */
	cinfo->jpeg_color_space = JCS_YCbCr;
	cinfo->out_color_space = JCS_RGB;
	if (cinfo->num_components == 1) {
		cinfo->jpeg_color_space = JCS_GRAYSCALE;
		cinfo->out_color_space = JCS_GRAYSCALE;
	} else if (cinfo->num_components == 4) {
		/* Adobe's transform 0 is CMYK and 2 YCCK; another is read as YCCK. */
		cinfo->jpeg_color_space = JCS_CMYK;
		cinfo->out_color_space = JCS_CMYK;
		if (cinfo->saw_Adobe_marker && cinfo->Adobe_transform != 0) {
			cinfo->jpeg_color_space = JCS_YCCK;
			if (cinfo->Adobe_transform != 2)
				decompress_unknown_transform(cinfo);
		}
	} else if (cinfo->saw_JFIF_marker) {
		/* JFIF is YCbCr. */
		cinfo->jpeg_color_space = JCS_YCbCr;
	} else if (cinfo->saw_Adobe_marker) {
		/* Adobe says: transform 0 is RGB, 1 and any other YCbCr. */
		if (cinfo->Adobe_transform == 0) {
			cinfo->jpeg_color_space = JCS_RGB;
		} else if (cinfo->Adobe_transform != 1) {
			decompress_unknown_transform(cinfo);
		}
	} else if (cinfo->comp_info[0].component_id == 'R' && cinfo->comp_info[1].component_id == 'G' && cinfo->comp_info[2].component_id == 'B') {
		/* Components named R, G and B are RGB. */
		cinfo->jpeg_color_space = JCS_RGB;
	}

	/* The parameters a program may change. */
	decompress_output_defaults(cinfo);
}

/*
 * Sets the output parameters that a program may then change.
 *
 * This is done for every image whose header has been read, and replaces whatever
 * the program set for the image before.
 *
 * The picture is complete, in full size and at full quality: scale_num and
 * scale_denom are 1, dct_method is JDCT_DEFAULT, do_fancy_upsampling and
 * do_block_smoothing are TRUE, and output_gamma is 1.0, which changes no sample.
 * It is given once, as finished rows: buffered_image and raw_data_out are FALSE.
 * Colours are never reduced, so quantize_colors, enable_1pass_quant,
 * enable_external_quant and enable_2pass_quant are FALSE and colormap is NULL.
 *
 * The code follows the steps written above.  The same procedure is also
 * found in libjpeg-turbo 3.1.0 (based on the Independent JPEG Group's
 * software), src/jdapimin.c,
 * default_decompress_parms().
 */
static void
decompress_output_defaults(
	j_decompress_ptr cinfo)
{
	/* The whole picture in full size, with the samples unchanged. */
	cinfo->scale_num = 1;
	cinfo->scale_denom = 1;
	cinfo->output_gamma = 1.0;

	/* The most faithful way of decoding and of enlarging. */
	cinfo->dct_method = JDCT_DEFAULT;
	cinfo->do_fancy_upsampling = TRUE;
	cinfo->do_block_smoothing = TRUE;

	/* Finished rows, given once. */
	cinfo->buffered_image = FALSE;
	cinfo->raw_data_out = FALSE;

	/* Full colour, without a colour map. */
	cinfo->quantize_colors = FALSE;
	cinfo->enable_1pass_quant = FALSE;
	cinfo->enable_external_quant = FALSE;
	cinfo->enable_2pass_quant = FALSE;
	cinfo->colormap = NULL;
}

/* Reports an Adobe colour transform this library does not know. */
static void
decompress_unknown_transform(
	j_decompress_ptr cinfo)
{
	/* The number goes with the warning. */
	cinfo->err->msg_parm.i[0] = cinfo->Adobe_transform;
	jpeg_compat_warn((j_common_ptr)cinfo, ZJPEG_NOTICE_ADOBE_TRANSFORM);
}

/*
 * Works out the frame's geometry: the largest sampling factors, each
 * component's size in samples (unscaled; decompress_scale sets them at
 * the output's scale) and blocks, and the MCUs (ITU-T T.81 (09/92) A.1.1
 * and A.2).  A lone component is one block per MCU whatever its factors.
 */
static void
decompress_geometry(
	j_decompress_ptr cinfo)
{
	struct jpeg_decomp_master *master;
	jpeg_component_info *component;
	JDIMENSION max_h;
	JDIMENSION max_v;
	JDIMENSION h;
	JDIMENSION v;
	int index;

	/* The largest factors. */
	master = cinfo->master;
	cinfo->max_h_samp_factor = 1;
	cinfo->max_v_samp_factor = 1;
	for (index = 0; index < cinfo->num_components; index++) {
		component = &master->components[index];
		if (component->h_samp_factor > cinfo->max_h_samp_factor)
			cinfo->max_h_samp_factor = component->h_samp_factor;
		if (component->v_samp_factor > cinfo->max_v_samp_factor)
			cinfo->max_v_samp_factor = component->v_samp_factor;
	}

	/* A lone component counts as 1 by 1. */
	max_h = (JDIMENSION)cinfo->max_h_samp_factor;
	max_v = (JDIMENSION)cinfo->max_v_samp_factor;
	if (cinfo->num_components == 1) {
		max_h = 1;
		max_v = 1;
	}

	/* The MCUs across and down. */
	master->unit_grid_width = (cinfo->image_width + max_h * DCTSIZE - 1U) / (max_h * DCTSIZE);
	master->unit_grid_height = (cinfo->image_height + max_v * DCTSIZE - 1U) / (max_v * DCTSIZE);
	cinfo->total_iMCU_rows = master->unit_grid_height;
	cinfo->min_DCT_scaled_size = DCTSIZE;

	/* Each component: its size in samples and blocks. */
	for (index = 0; index < cinfo->num_components; index++) {
		component = &master->components[index];
		h = (JDIMENSION)component->h_samp_factor;
		v = (JDIMENSION)component->v_samp_factor;
		if (cinfo->num_components == 1) {
			h = 1;
			v = 1;
		}

		component->downsampled_width = (JDIMENSION)(((uint64_t)cinfo->image_width * h + max_h - 1U) / max_h);
		component->downsampled_height = (JDIMENSION)(((uint64_t)cinfo->image_height * v + max_v - 1U) / max_v);
		component->width_in_blocks = (component->downsampled_width + DCTSIZE - 1U) / DCTSIZE;
		component->height_in_blocks = (component->downsampled_height + DCTSIZE - 1U) / DCTSIZE;
		component->DCT_scaled_size = DCTSIZE;
	}
}

/*
 * Sets the size the output has and the size of the blocks of each component
 * (ITU-T T.81 (09/92) A.1.1 and A.2).  The output is 1/1, 1/2, 1/4 or 1/8
 * of the image (min_DCT_scaled_size 8, 4, 2 or 1), each side rounded up.  A
 * component may take a larger block than the output, which leaves less to
 * enlarge: parts/stream_rules.c chooses the size, or finds that the sampling
 * factors leave no whole enlargement.
 */
static void
decompress_scale(
	j_decompress_ptr cinfo)
{
	jpeg_component_info *component;
	JDIMENSION max_h;
	JDIMENSION max_v;
	JDIMENSION h;
	JDIMENSION v;
	JDIMENSION scaled;
	int size;
	int index;

	/* The samples on a block side of the output. */
	scaled = (JDIMENSION)decompress_block_samples(cinfo);

	/* The output's size, each side rounded up. */
	cinfo->min_DCT_scaled_size = (int)scaled;
	cinfo->output_width = (JDIMENSION)(((uint64_t)cinfo->image_width * scaled + DCTSIZE - 1U) / DCTSIZE);
	cinfo->output_height = (JDIMENSION)(((uint64_t)cinfo->image_height * scaled + DCTSIZE - 1U) / DCTSIZE);

	/* A lone component counts as 1 by 1, as decompress_geometry counts it. */
	max_h = (JDIMENSION)cinfo->max_h_samp_factor;
	max_v = (JDIMENSION)cinfo->max_v_samp_factor;
	if (cinfo->num_components == 1) {
		max_h = 1;
		max_v = 1;
	}

	/* Each component's block size and its size in samples at the scale. */
	for (index = 0; index < cinfo->num_components; index++) {
		component = &cinfo->master->components[index];
		h = (JDIMENSION)component->h_samp_factor;
		v = (JDIMENSION)component->v_samp_factor;
		if (cinfo->num_components == 1) {
			h = 1;
			v = 1;
		}

		/* The largest block that keeps the upsampling ratios whole; none means they are not whole at all. */
		size = zjpeg_component_scale((int)scaled, (int)h, (int)v, (int)max_h, (int)max_v);
		if (size < 0)
			jpeg_compat_fail((j_common_ptr)cinfo, ZJPEG_NOTICE_SAMPLING_RATIO);

		/* The block size, and the samples it gives across and down. */
		component->DCT_scaled_size = size;
		component->downsampled_width = (JDIMENSION)(((uint64_t)cinfo->image_width * h * (JDIMENSION)size + max_h * DCTSIZE - 1U) / (max_h * DCTSIZE));
		component->downsampled_height = (JDIMENSION)(((uint64_t)cinfo->image_height * v * (JDIMENSION)size + max_v * DCTSIZE - 1U) / (max_v * DCTSIZE));
	}
}

/*
 * Chooses the number of samples, 1, 2, 4 or 8, that a block side is decoded to.
 *
 * The picture must not come out smaller than scale_num / scale_denom asks for.
 * So the choice is the smallest size that, multiplied by scale_denom, is at least
 * 8 times scale_num.  If even 8 is too small it is still 8, as this decoder does
 * not enlarge.
 *
 * The rule has no division and holds for zeros as well: 1/0 gives 8, and 0/1 and
 * 0/0 give 1; none of them is an error.  Both products are computed in 64 bits,
 * because 32 are not enough for large fields.
 *
 * The code follows the steps written above.  The same procedure is also
 * found in libjpeg-turbo 3.1.0 (based on the Independent JPEG Group's
 * software), src/jdmaster.c,
 * jpeg_core_output_dimensions().
 */
static int
decompress_block_samples(
	j_decompress_ptr cinfo)
{
	uint64_t wanted;
	uint64_t offered;
	int size;

	wanted = (uint64_t)cinfo->scale_num * DCTSIZE;

	/* Tries the sizes from the smallest; the full block is what is left. */
	for (size = 1; size < DCTSIZE; size *= 2) {
		offered = (uint64_t)cinfo->scale_denom * (unsigned int)size;
		if (offered >= wanted)
			break;
	}

	/* Succeeded: the samples on a block side. */
	return size;
}

/* Allocates the planes (at the centre sample, 128, for a component no scan fills) and the upsampled rows. */
static void
decompress_start_image(
	j_decompress_ptr cinfo)
{
	struct jpeg_decomp_master *master;
	jpeg_component_info *component;
	struct jpeg_plane *plane;
	uint64_t total;
	uint64_t size;
	int index;
	int h;
	int v;

	/* Each plane covers whole MCUs (whole blocks for a lone component), each block at the component's scaled size. */
	master = cinfo->master;
	total = 0;
	for (index = 0; index < cinfo->num_components; index++) {
		component = &master->components[index];
		plane = &master->planes[index];
		h = component->h_samp_factor;
		v = component->v_samp_factor;
		if (cinfo->num_components == 1) {
			h = 1;
			v = 1;
		}

		/* Its blocks and size, and a start without a prediction, samples or coefficients. */
		plane->block_size = component->DCT_scaled_size;
		plane->columns_of_blocks = (size_t)master->unit_grid_width * (size_t)h;
		plane->rows_of_blocks = (size_t)master->unit_grid_height * (size_t)v;
		plane->stride = plane->columns_of_blocks * (size_t)plane->block_size;
		plane->rows = plane->rows_of_blocks * (size_t)plane->block_size;
		plane->prediction = 0;
		plane->decoded = 0;
		plane->coefficients = NULL;

		/* Its bytes: the samples, and a progressive image's coefficients of every block at full size. */
		size = (uint64_t)plane->stride * plane->rows;
		if (cinfo->progressive_mode)
			size += (uint64_t)plane->columns_of_blocks * plane->rows_of_blocks * DCTSIZE2 * sizeof(JCOEF);
		total += size;
		if (total > JPEG_SAMPLES_MAX)
			jpeg_compat_fail((j_common_ptr)cinfo, ZJPEG_NOTICE_NO_MEMORY);
	}

	/* The samples, and a row per component at the output's width (and a few more for the 2:1 filters). */
	for (index = 0; index < cinfo->num_components; index++) {
		plane = &master->planes[index];
		plane->samples = jpeg_compat_alloc(cinfo, JPOOL_IMAGE, plane->stride * plane->rows);
		memset(plane->samples, CENTERJSAMPLE, plane->stride * plane->rows);
		master->upsampled[index] = jpeg_compat_alloc(cinfo, JPOOL_IMAGE, (size_t)cinfo->output_width + 2U * DCTSIZE * 4U);

		/* A progressive image keeps every coefficient of the plane's blocks, starting at zero. */
		if (cinfo->progressive_mode) {
			size = (uint64_t)plane->columns_of_blocks * plane->rows_of_blocks * DCTSIZE2 * sizeof(JCOEF);
			plane->coefficients = jpeg_compat_alloc(cinfo, JPOOL_IMAGE, (size_t)size);
			memset(plane->coefficients, 0, (size_t)size);
		}
	}
}

/*
 * Decides how one pixel of the output is made from the decoded components.
 *
 * What a file can give depends on jpeg_color_space, which must match the number
 * of components:
 *  - JCS_YCbCr, 3: any RGB order and JCS_GRAYSCALE, which is Y alone;
 *  - JCS_RGB, 3: any RGB order, and JCS_GRAYSCALE computed as Y;
 *  - JCS_GRAYSCALE, 1: JCS_GRAYSCALE, and any RGB order with three equal values;
 *  - JCS_YCCK, 4: JCS_CMYK, where C, M and Y are 255 less R, G and B of the
 *    first three components and K is kept;
 *  - JCS_CMYK, 4, and JCS_UNKNOWN, any number: only themselves.
 * JCS_YCbCr and JCS_YCCK can also be given unchanged.  An RGB order is JCS_RGB or
 * one of the ten JCS_EXT_ values; its fourth byte, if it has one, is 255.  RGB
 * and Y are converted as in ITU-T T.871 (05/2011) clause 7.
 *
 * All else is an error that names both colour spaces.  output_components and
 * out_color_components are the bytes of a pixel.  Where only the first component
 * is used, the samples of the others are not needed.
 *
 * The code follows the steps written above.  The same procedure is also
 * found in libjpeg-turbo 3.1.0 (based on the Independent JPEG Group's
 * software), src/jdcolor.c,
 * _jinit_color_deconverter().
 */
static void
decompress_choose_conversion(
	j_decompress_ptr cinfo,
	boolean must_exist)
{
	struct zjpeg_pixel_layout layout;
	enum color_conversion conversion;
	J_COLOR_SPACE file_space;
	J_COLOR_SPACE out_space;
	int rgb_order;
	int count;
	int bytes;
	int index;

	file_space = cinfo->jpeg_color_space;
	out_space = cinfo->out_color_space;
	count = cinfo->num_components;
	rgb_order = decompress_layout(out_space, &layout);

	/* Looks for the pair of spaces; a pixel of no bytes means that there is none. */
	conversion = COLOR_COPY;
	bytes = 0;
	switch (file_space) {
	case JCS_YCbCr:
		if (count != 3)
			break;

		/* An RGB order is converted, gray is the first component, and YCbCr stays. */
		if (rgb_order) {
			conversion = COLOR_YCC_RGB;
			bytes = layout.size;
		} else if (out_space == JCS_GRAYSCALE) {
			conversion = COLOR_YCC_GRAY;
			bytes = 1;
		} else if (out_space == JCS_YCbCr) {
			bytes = count;
		}

		break;
	case JCS_RGB:
		if (count != 3)
			break;

		/* The channels are placed in the order asked for, or weighted into gray. */
		if (rgb_order) {
			conversion = COLOR_RGB_RGB;
			bytes = layout.size;
		} else if (out_space == JCS_GRAYSCALE) {
			conversion = COLOR_RGB_GRAY;
			bytes = 1;
		}

		break;
	case JCS_GRAYSCALE:
		if (count != 1)
			break;

		/* Gray is the first component alone, as Y is; an RGB order repeats it. */
		if (rgb_order) {
			conversion = COLOR_GRAY_RGB;
			bytes = layout.size;
		} else if (out_space == JCS_GRAYSCALE) {
			conversion = COLOR_YCC_GRAY;
			bytes = 1;
		}

		break;
	case JCS_YCCK:
		if (count != 4)
			break;

		/* YCCK becomes CMYK, or stays as it is. */
		if (out_space == JCS_CMYK) {
			conversion = COLOR_YCCK_CMYK;
			bytes = count;
		} else if (out_space == JCS_YCCK) {
			bytes = count;
		}

		break;
	case JCS_CMYK:
		if (count == 4 && out_space == JCS_CMYK)
			bytes = count;

		break;
	case JCS_UNKNOWN:
		if (out_space == JCS_UNKNOWN)
			bytes = count;

		break;
	default:
		break;
	}

	/*
	 * A missing conversion stops the start of the decoding.  Before that it is
	 * not an error, and a pixel then counts as the file's components.
	 */
	if (bytes == 0) {
		if (must_exist)
			jpeg_compat_fail_number((j_common_ptr)cinfo, ZJPEG_NOTICE_COLOR_CONVERSION, (int)file_space, (int)out_space);

		bytes = count;
	}

	cinfo->master->conversion = conversion;
	cinfo->out_color_components = bytes;
	cinfo->output_components = bytes;

	/* Marks the components whose samples the output is made from. */
	for (index = 0; index < count; index++) {
		cinfo->master->components[index].component_needed = TRUE;
		if (index > 0 && conversion == COLOR_YCC_GRAY)
			cinfo->master->components[index].component_needed = FALSE;
	}
}

/* Tells where the channels of an RGB order go; 0 for a space that is not one. */
static int
decompress_layout(
	J_COLOR_SPACE space,
	struct zjpeg_pixel_layout *layout)
{
	/* RGB's positions unless the space says otherwise. */
	*layout = (struct zjpeg_pixel_layout){ 3, 0, 1, 2, -1 };

	/*
	 * The bytes of a pixel of the order, and the positions of red, green,
	 * blue and a fourth byte.  A fourth byte, whether the space calls it X
	 * or alpha, is written as 255.
	 */
	switch (space) {
	case JCS_RGB:
	case JCS_EXT_RGB:
		return 1;
	case JCS_EXT_RGBX:
	case JCS_EXT_RGBA:
		*layout = (struct zjpeg_pixel_layout){ 4, 0, 1, 2, 3 };
		return 1;
	case JCS_EXT_BGR:
		*layout = (struct zjpeg_pixel_layout){ 3, 2, 1, 0, -1 };
		return 1;
	case JCS_EXT_BGRX:
	case JCS_EXT_BGRA:
		*layout = (struct zjpeg_pixel_layout){ 4, 2, 1, 0, 3 };
		return 1;
	case JCS_EXT_XBGR:
	case JCS_EXT_ABGR:
		*layout = (struct zjpeg_pixel_layout){ 4, 3, 2, 1, 0 };
		return 1;
	case JCS_EXT_XRGB:
	case JCS_EXT_ARGB:
		*layout = (struct zjpeg_pixel_layout){ 4, 1, 2, 3, 0 };
		return 1;
	default:
		break;
	}

	/* Not an RGB order. */
	return 0;
}

/* Makes one output row: each component upsampled, then the colour. */
static void
decompress_row(
	j_decompress_ptr cinfo,
	JDIMENSION y,
	JSAMPROW out)
{
	int index;

	/* The components at the output's width. */
	for (index = 0; index < cinfo->num_components; index++)
		decompress_upsample(cinfo, index, y);

	/* The colour. */
	decompress_convert(cinfo, out);
}

/*
 * Upsamples one component's samples for output row y into its row
 * buffer, by the method parts/chroma_expand.c chooses for its ratios (the
 * triangle filters for 2:1 by default, else repetition).  The rows above
 * the first and below the last real row repeat them.
 */
static void
decompress_upsample(
	j_decompress_ptr cinfo,
	int index,
	JDIMENSION y)
{
	struct jpeg_decomp_master *master;
	jpeg_component_info *component;
	struct jpeg_plane *plane;
	enum zjpeg_expand_method method;
	const JSAMPLE *near;
	const JSAMPLE *far;
	JSAMPLE *out;
	JDIMENSION ratio_h;
	JDIMENSION ratio_v;
	JDIMENSION width;
	JDIMENSION row;
	JDIMENSION other;
	int lower;

	/* The component's ratios to the output, and the method they call for. */
	master = cinfo->master;
	component = &master->components[index];
	plane = &master->planes[index];
	out = master->upsampled[index];
	width = component->downsampled_width;
	decompress_component_ratios(cinfo, index, &ratio_h, &ratio_v);
	method = zjpeg_expand_choose((int)ratio_h, (int)ratio_v, width, cinfo->min_DCT_scaled_size, cinfo->do_fancy_upsampling);

	/* The plane's row, and for a 1:2 ratio the neighbour the filter leans to (clamped to the real rows). */
	row = y / ratio_v;
	near = plane->samples + (size_t)row * plane->stride;
	lower = (int)(y % 2U);
	other = row;
	if (ratio_v == 2 && lower && row + 1U < component->downsampled_height)
		other = row + 1U;
	if (ratio_v == 2 && !lower && row > 0)
		other = row - 1U;
	far = plane->samples + (size_t)other * plane->stride;

	/* The same size is the row as it is. */
	if (ratio_h == 1 && ratio_v == 1) {
		memcpy(out, near, cinfo->output_width);
		return;
	}

	/* Decide by the method. */
	switch (method) {
	case ZJPEG_EXPAND_TRIANGLE_H:
		zjpeg_expand_row_h(near, width, out);
		break;
	case ZJPEG_EXPAND_TRIANGLE_V:
		zjpeg_expand_row_v(near, far, width, lower, out);
		break;
	case ZJPEG_EXPAND_TRIANGLE_HV:
		zjpeg_expand_row_hv(near, far, width, out);
		break;
	default:
		zjpeg_expand_row_repeat(near, width, (int)ratio_h, out);
		break;
	}
}

/*
 * Works out a component's whole upsampling ratios across and down: the
 * largest factor at the output's block size over its own at its block
 * size (1 for a lone component).
 */
static void
decompress_component_ratios(
	j_decompress_ptr cinfo,
	int index,
	JDIMENSION *ratio_h,
	JDIMENSION *ratio_v)
{
	jpeg_component_info *component;
	JDIMENSION scaled;
	JDIMENSION size;

	/* A lone component is the output's own samples. */
	*ratio_h = 1;
	*ratio_v = 1;
	if (cinfo->num_components == 1)
		return;

	/* The ratios, whole by decompress_geometry's check and decompress_scale's choice. */
	component = &cinfo->master->components[index];
	scaled = (JDIMENSION)cinfo->min_DCT_scaled_size;
	size = (JDIMENSION)component->DCT_scaled_size;
	*ratio_h = ((JDIMENSION)cinfo->max_h_samp_factor * scaled) / ((JDIMENSION)component->h_samp_factor * size);
	*ratio_v = ((JDIMENSION)cinfo->max_v_samp_factor * scaled) / ((JDIMENSION)component->v_samp_factor * size);
}

/* Converts the upsampled components of a row into the output's colour and order. */
static void
decompress_convert(
	j_decompress_ptr cinfo,
	JSAMPROW out)
{
	struct jpeg_decomp_master *master;
	struct zjpeg_pixel_layout layout;
	enum color_conversion conversion;
	JSAMPLE *pixel;
	JDIMENSION x;
	JSAMPLE red;
	JSAMPLE green;
	JSAMPLE blue;
	int index;

	/* The conversion and the output's order. */
	master = cinfo->master;
	conversion = master->conversion;
	decompress_layout(cinfo->out_color_space, &layout);

	/* The components interleaved as they are. */
	if (conversion == COLOR_COPY) {
		for (x = 0; x < cinfo->output_width; x++) {
			for (index = 0; index < cinfo->num_components; index++)
				out[(size_t)x * (size_t)cinfo->num_components + (size_t)index] = master->upsampled[index][x];
		}

		/* Succeeded: the row is the file's components. */
		return;
	}

	/* Gray from Y. */
	if (conversion == COLOR_YCC_GRAY) {
		memcpy(out, master->upsampled[0], cinfo->output_width);
		return;
	}

	/* Gray from RGB, weighted. */
	if (conversion == COLOR_RGB_GRAY) {
		zjpeg_color_rgb_to_gray(master->upsampled[0], master->upsampled[1], master->upsampled[2], cinfo->output_width, out);
		return;
	}

	/* YCCK to CMYK: the YCbCr part made RGB and inverted, K as it is. */
	if (conversion == COLOR_YCCK_CMYK) {
		zjpeg_color_ycck_to_cmyk(master->upsampled[0], master->upsampled[1], master->upsampled[2], master->upsampled[3], cinfo->output_width, out);
		return;
	}

	/* YCbCr to an RGB order, the common case. */
	if (conversion == COLOR_YCC_RGB) {
		zjpeg_color_ycc_to_rgb(master->upsampled[0], master->upsampled[1], master->upsampled[2], cinfo->output_width, &layout, out);
		return;
	}

	/* Gray or RGB to an RGB order: each pixel's channels, and the filler opaque. */
	for (x = 0; x < cinfo->output_width; x++) {
		red = master->upsampled[0][x];
		green = red;
		blue = red;
		if (conversion == COLOR_RGB_RGB) {
			/* The file's RGB. */
			green = master->upsampled[1][x];
			blue = master->upsampled[2][x];
		}

		/* The channels in the output's order. */
		pixel = out + (size_t)x * (size_t)layout.size;
		pixel[layout.red] = red;
		pixel[layout.green] = green;
		pixel[layout.blue] = blue;
		if (layout.filler >= 0)
			pixel[layout.filler] = MAXJSAMPLE;
	}
}

/* Moves the object to a state (the calls check it). */
static void
decompress_state(
	j_decompress_ptr cinfo,
	int state)
{
	/* The new state. */
	cinfo->global_state = state;
}

/*
 * Tells whether the image is complete once a scan has been read.
 *
 * In a sequential process each component is coded within a single scan (ITU-T T.81
 * (09/92) 3.1.116).  If the first scan of a sequential frame carries all of the
 * frame's components, no later scan can add anything, and the rows can be made at
 * once.  What stands behind the scan is then not looked at before the program has
 * its rows: damage there, or a file that goes on with something else, must not
 * cost it a picture that is already whole.
 *
 * The marker that stopped the scan data, if one was read, stays for the end of the
 * image, together with whether the scan lacked data.
 *
 * In every other frame only EOI tells that the last scan has been read, so the
 * file is read up to it before the first row, and errors on the way count.
 */
static boolean
decompress_image_complete(
	j_decompress_ptr cinfo)
{
	/* A progressive frame adds to its coefficients until EOI. */
	if (cinfo->progressive_mode)
		return FALSE;

	/* Only the first scan of the frame can have carried the whole of it. */
	if (cinfo->input_scan_number != 1)
		return FALSE;

	/* A scan that left a component out is followed by another. */
	if (cinfo->master->scan_count != cinfo->num_components)
		return FALSE;

	/* Succeeded: every component has its one scan. */
	return TRUE;
}
