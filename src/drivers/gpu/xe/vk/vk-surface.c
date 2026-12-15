/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The surface and sampler states of the executor's images, buffers and
 * samplers on Xe2 (see vk-surface.h).
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/isl/isl_surface_state.c
 * (isl_genX(surf_fill_state_s), isl_genX(buffer_fill_state_s),
 * isl_genX(null_fill_state_s)) and src/intel/vulkan/genX_init_state.c
 * (genX(CreateSampler)).
 */

#include "vk-surface.h"
#include "vk-format.h"
#include "vk-genxml.h"
#include "vk-gfx.h"
#include "vk-math.h"

#include <libc/vulkan/vulkan_core.h>

#include <uapi/errno.h>
#include <stddef.h>
#include <stdint.h>

/* The surface formats a depth or stencil plane is read and written as. */
#define XE_SURFACE_R32_FLOAT		0x0d8U
#define XE_SURFACE_R16_UNORM		0x10aU
#define XE_SURFACE_R8_UNORM		0x140U
#define XE_SURFACE_R8_UINT		0x143U
#define XE_SURFACE_R32_UINT		0x0d7U

/* The largest width and height of a 2D surface. */
#define XE_SURFACE_MAX_EXTENT		16384U

/*
 * The Mip Tail Start LOD that keeps every level out of a mip tail, and the
 * one of a Tile64 surface: the level after its one level, so none is in
 * the tail (as isl chooses for a surface of one level).
 *
 * Value referenced: Mesa 25.0.7 src/intel/isl/isl.c
 * (isl_choose_miptail_start_level).
 */
#define XE_SURFACE_NO_MIP_TAIL		15U
#define XE_SURFACE_TILE64_MIP_TAIL	1U

/* The bytes of one Tile64 tile, and the alignment of a Tile64 surface's address. */
#define XE_SURFACE_TILE64_BYTES		65536U

/* A Tile4 tile: 128 bytes across by 32 rows. */
#define XE_SURFACE_TILE4_ROW_BYTES	128U
#define XE_SURFACE_TILE4_ROWS		32U

/* The fields' widths: the depth and the array elements (11 bits), and a level (4 bits). */
#define XE_SURFACE_DEPTH_MASK		0x7ffU
#define XE_SURFACE_LOD_MASK		0xfU

/*
 * The sampler's LOD fixed point (8 fraction bits) and its limits: the bias
 * in [-16, 16), the LOD range in [0, 14].
 */
#define XE_SAMPLER_LOD_FRACTION_BITS	8U
#define XE_SAMPLER_LOD_MAX		(14 * 256)
#define XE_SAMPLER_LOD_BIAS_MIN		(-16 * 256)
#define XE_SAMPLER_LOD_BIAS_MAX		(16 * 256 - 1)

/* The address mode a sampler clamps to for an address mode it does not know. */
#define XE_SAMPLER_CLAMP		2U

/*
 * The plane a depth or stencil format's surface is: its surface format,
 * its bytes to a texel and its Tile4 alignments.
 */
struct xe_surface_plane {
	uint32_t format;
	uint32_t texel_bytes;
	uint32_t halign;
	uint32_t valign;
};

/*
 * The hardware address mode (TCM_*) of each VkSamplerAddressMode: wrap,
 * mirror, clamp, clamp to the border, mirror once.
 *
 * Values referenced: Mesa 25.0.7 src/intel/vulkan/genX_init_state.c
 * (vk_to_intel_tex_address).
 */
static const uint32_t xe_sampler_address_modes[5] = {
	0U,
	1U,
	2U,
	4U,
	5U,
};

/*
 * The Shadow Function of each VkCompareOp: the hardware's prefilter
 * operation is the opposite of the comparison.
 *
 * Values referenced: Mesa 25.0.7 src/intel/vulkan/genX_init_state.c
 * (vk_to_intel_shadow_compare_op).
 */
static const uint32_t xe_sampler_shadow_functions[8] = {
	0U,
	4U,
	6U,
	2U,
	7U,
	3U,
	5U,
	1U,
};

/*
 * The extent of one Tile64 tile of a 2D surface, by the samples it holds
 * of each texel (one, two, four) and the bytes of a texel (1, 2, 4, 8,
 * 16): the log2 of the bytes across a row of the tile, and of its rows.
 * The samples of a texel share the tile's 64 KiB, so a tile of more
 * samples covers fewer texels.  A depth or stencil plane interleaves its
 * samples, and its tile is the one of a single sample.
 *
 * Values referenced: Mesa 25.0.7 src/intel/isl/isl.c (isl_tiling_get_info,
 * ISL_TILING_64_XE2: the 2D table of each sample count, Cu the bytes and
 * Cv the rows).
 */
static const uint8_t xe_surface_tile64_shape[3][5][2] = {
	{ { 8U, 8U }, { 9U, 7U }, { 9U, 7U }, { 10U, 6U }, { 10U, 6U } },
	{ { 7U, 8U }, { 8U, 7U }, { 8U, 7U }, { 9U, 6U }, { 10U, 5U } },
	{ { 7U, 7U }, { 8U, 6U }, { 8U, 6U }, { 9U, 5U }, { 9U, 5U } },
};

static int xe_surface_depth_plane(uint32_t format, int sampled, struct xe_surface_plane *plane);
static int xe_surface_planar_write(uint32_t *rss, const struct xe_gfx_image *image, uint64_t va, const struct xe_image_range *range, uint32_t mocs);
static uint32_t xe_surface_slices(const struct xe_gfx_image *image);
static uint32_t xe_sampler_address_mode(uint32_t mode);
static int xe_surface_tile64_rows(uint32_t texel_bytes, uint32_t samples, uint32_t height, uint32_t *rows);
static uint32_t xe_surface_log2(uint32_t value);
static uint32_t xe_surface_present_channels(uint32_t channels, uint32_t format);

/*
 * Lays out one 2D plane of one level and one layer in Tile64: the plane of
 * a colour image of `samples` samples (each tile holding every sample of
 * its texels), or with `interleaved` the plane of a depth or stencil image,
 * whose samples are side by side (two across, four in a square) in a plane
 * of one sample that is that much larger, its extent first rounded up to
 * whole pixel pairs.  The plane is whole tiles across and down: the pitch
 * is a whole number of tile rows' bytes, the rows (the QPitch) a whole
 * number of tiles' rows, and the bytes the tiles.
 *
 * Returns EINVAL for an empty plane, a texel size that is not a power of
 * two up to 16 bytes, or samples other than one, two and four.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/isl/isl.c (isl_surf_init_s:
 * the physical extent of an interleaved plane,
 * isl_msaa_interleaved_scale_px_to_sa; the row pitch and the size in whole
 * tiles) and isl_gfx20.c (isl_gfx20_choose_image_alignment_el: a Tile64
 * surface aligned to whole tiles).
 */
int
drv_xe_gfx_tile64_layout(
	uint32_t texel_bytes,
	uint32_t samples,
	int interleaved,
	uint32_t width,
	uint32_t height,
	struct xe_tile64_layout *layout)
{
	const uint8_t *shape;
	uint32_t tile_samples;
	uint32_t row_bytes;
	uint32_t tile_width;
	uint32_t tile_rows;
	uint32_t tiles_across;
	uint32_t tiles_down;
	int error;

	/* Refuses an empty plane, and samples Xe2 has no Tile64 layout of here. */
	if (width == 0U || height == 0U)
		return EINVAL;
	if (samples != 1U && samples != 2U && samples != 4U)
		return EINVAL;

	/* The extent in samples: an interleaved plane's pixel pairs, two samples across and with four two down. */
	layout->sample_width = width;
	layout->sample_height = height;
	tile_samples = samples;
	if (interleaved != 0 && samples > 1U) {
		layout->sample_width = ((width + 1U) & ~1U) * 2U;
		layout->sample_height = (height + 1U) & ~1U;
		if (samples == 4U)
			layout->sample_height *= 2U;
		tile_samples = 1U;
	}

	/* The plane's rows in whole tiles; refuses a texel size without a tile. */
	error = xe_surface_tile64_rows(texel_bytes, tile_samples, layout->sample_height, &layout->rows);
	if (error != 0)
		return error;

	/* The tile's shape (the table's row is the log2 of its samples, its column the log2 of the texel's bytes). */
	shape = xe_surface_tile64_shape[xe_surface_log2(tile_samples)][xe_surface_log2(texel_bytes)];
	row_bytes = 1U << shape[0];
	tile_rows = 1U << shape[1];
	tile_width = row_bytes / texel_bytes;

	/* The pitch in whole tiles across, and the plane's tiles. */
	tiles_across = (layout->sample_width + tile_width - 1U) / tile_width;
	tiles_down = layout->rows / tile_rows;
	layout->pitch = tiles_across * row_bytes;
	layout->bytes = (uint64_t)tiles_across * tiles_down * XE_SURFACE_TILE64_BYTES;

	/* Succeeded: the plane is whole 64 KiB tiles. */
	return 0;
}

/*
 * Lays out a 2D colour image of one sample in Tile4: the pitch, the QPitch,
 * where each level starts, the bytes, and the alignment the surface state
 * names.
 *
 * A level starts on the alignment (`halign` bytes across, `valign` rows
 * down): the levels lie in the hardware's 2D mip layout, level 0 on top,
 * level 1 below it at the left edge, level 2 to the right of level 1 and
 * every further level below the one before.  An image of one level is its
 * extent as it is, with no padding to the alignment.  The rows of a layer
 * are the layout's height rounded up to the vertical alignment (the
 * QPitch, which need not be a whole number of tile rows), the pitch is the
 * layout's width in bytes rounded up to whole 128-byte tiles, and the
 * bytes are the layout's rows, every layer's, rounded up to whole 32-row
 * tiles.  A surface that is never compressed has the alignment of an
 * uncompressed surface: 32 bytes across for a texel of up to four bytes,
 * 64 for a larger one, and 4 rows down.
 *
 * Returns EINVAL for a texel size that is not 1, 2, 4, 8 or 16 bytes, an
 * empty extent or one larger than a 2D surface state names, no level or
 * more levels than halve the extent down to one texel, and no layer or
 * more layers than the surface state names.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/isl/isl.c (isl_surf_init_s:
 * isl_calc_phys_slice0_extent_sa_gfx4_2d,
 * isl_calc_array_pitch_el_rows_gfx4_2d, isl_calc_phys_total_extent_el_gfx4_2d,
 * isl_calc_tiled_min_row_pitch, isl_calc_size and
 * get_image_offset_sa_gfx4_2d, the tiling without a mip tail) and
 * isl_gfx20.c (isl_gfx20_choose_image_alignment_el).
 */
int
drv_xe_gfx_tile4_colour_layout(
	uint32_t texel_bytes,
	uint32_t width,
	uint32_t height,
	uint32_t levels,
	uint32_t layers,
	struct xe_tile4_layout *layout)
{
	uint32_t halign_texels;
	uint32_t largest;
	uint32_t level_count;
	uint32_t level;
	uint32_t level_width;
	uint32_t level_height;
	uint32_t top_width;
	uint32_t bottom_width;
	uint32_t left_height;
	uint32_t right_height;
	uint32_t slice_width;
	uint32_t slice_height;
	uint64_t total_rows;

	/* Refuses a texel size no Tile4 colour surface has, and an empty or too large extent. */
	if (texel_bytes != 1U && texel_bytes != 2U && texel_bytes != 4U && texel_bytes != 8U && texel_bytes != 16U)
		return EINVAL;
	if (width == 0U || height == 0U)
		return EINVAL;
	if (width > XE_SURFACE_MAX_EXTENT || height > XE_SURFACE_MAX_EXTENT)
		return EINVAL;

	/* Refuses no level, and more levels than halve the larger side down to one texel. */
	largest = width;
	if (height > largest)
		largest = height;
	level_count = 1U;
	while (largest > 1U) {
		largest >>= 1;
		level_count++;
	}
	if (levels == 0U || levels > level_count)
		return EINVAL;

	/* Refuses no layer, and more layers than the surface state's depth field names. */
	if (layers == 0U || layers > XE_SURFACE_DEPTH_MASK + 1U)
		return EINVAL;

	/* The alignment of an uncompressed Tile4 surface. */
	layout->halign = 32U;
	if (texel_bytes > 4U)
		layout->halign = 64U;
	layout->valign = 4U;
	halign_texels = layout->halign / texel_bytes;

	/* Every level starts at the image's first texel until the levels below place it. */
	for (level = 0U; level < XE_TILE4_COLOUR_MAX_LEVELS; level++) {
		layout->level_x[level] = 0U;
		layout->level_y[level] = 0U;
	}

	/* An image of one level is its extent, not padded to the alignment. */
	slice_width = width;
	slice_height = height;

	/*
	 * Places each level of several: level 0 spans the top, level 1 heads
	 * the left column below it, level 2 heads the right column beside
	 * level 1, and every further level goes below the one before in the
	 * right column.  Each level is its extent rounded up to the alignment.
	 */
	if (levels > 1U) {
		top_width = 0U;
		bottom_width = 0U;
		left_height = 0U;
		right_height = 0U;
		for (level = 0U; level < levels; level++) {
			level_width = width >> level;
			if (level_width == 0U)
				level_width = 1U;
			level_height = height >> level;
			if (level_height == 0U)
				level_height = 1U;
			level_width = (level_width + halign_texels - 1U) / halign_texels * halign_texels;
			level_height = (level_height + layout->valign - 1U) / layout->valign * layout->valign;

			if (level == 0U) {
				/* Level 0 is above both columns. */
				top_width = level_width;
				left_height = level_height;
				right_height = level_height;
			} else if (level == 1U) {
				/* Level 1 heads the left column. */
				layout->level_x[level] = 0U;
				layout->level_y[level] = left_height;
				bottom_width = level_width;
				left_height += level_height;
			} else if (level == 2U) {
				/* Level 2 heads the right column, beside level 1. */
				layout->level_x[level] = bottom_width;
				layout->level_y[level] = right_height;
				bottom_width += level_width;
				right_height += level_height;
			} else {
				/* Every further level goes below the one before, in the right column. */
				layout->level_x[level] = layout->level_x[2];
				layout->level_y[level] = right_height;
				right_height += level_height;
			}
		}

		/* The layout is as wide as its wider part and as tall as its taller column. */
		slice_width = top_width;
		if (bottom_width > slice_width)
			slice_width = bottom_width;
		slice_height = left_height;
		if (right_height > slice_height)
			slice_height = right_height;
	}

	/* The pitch holds the layout's width in whole tiles, and a layer's rows are the height to the vertical alignment. */
	layout->pitch = (uint32_t)(((uint64_t)slice_width * texel_bytes + XE_SURFACE_TILE4_ROW_BYTES - 1U) / XE_SURFACE_TILE4_ROW_BYTES * XE_SURFACE_TILE4_ROW_BYTES);
	layout->qpitch = (slice_height + layout->valign - 1U) / layout->valign * layout->valign;

	/* The bytes are the rows of every layer in whole tile rows. */
	total_rows = (uint64_t)layout->qpitch * (layers - 1U) + slice_height;
	total_rows = (total_rows + XE_SURFACE_TILE4_ROWS - 1U) / XE_SURFACE_TILE4_ROWS * XE_SURFACE_TILE4_ROWS;
	layout->bytes = total_rows * layout->pitch;

	/* Succeeded: the image is whole tiles. */
	return 0;
}

/*
 * Tells whether an image is a colour image the executor lays out in Tile4.
 *
 * An optimal 2D colour image of one sample, one level and one layer whose
 * texels are 1, 2, 4, 8 or 16 bytes and that no shader stores to: a level
 * or a layer past the first would have to start inside a tile, which a
 * rectangle's surface cannot, and a storage image is read as rows of
 * words.  Every other colour image is linear rows.
 */
int
drv_xe_gfx_image_tile4_colour(
	const struct xe_gfx_image *image)
{
	struct xe_surface_plane plane;
	uint32_t texel_bytes;

	/* An image of the video decoder, a linear one and a multisampled one have their own layouts. */
	if (image->planar != 0U || image->linear != 0U || image->samples > 1U)
		return 0;

	/* Only a 2D image of one level and one layer (an unset layer count reads as one). */
	if (image->type != VK_IMAGE_TYPE_2D || image->levels != 1U || image->layers > 1U)
		return 0;

	/* A depth or stencil image is laid out in Tile4 on its own. */
	if (xe_surface_depth_plane(image->format, 0, &plane) == 0)
		return 0;

	/* A storage image is read as rows of words. */
	if ((image->usage & VK_IMAGE_USAGE_STORAGE_BIT) != 0U)
		return 0;

	/* Only a texel Tile4 holds whole. */
	texel_bytes = drv_xe_gfx_format_bytes(image->format);
	if (texel_bytes != 1U && texel_bytes != 2U && texel_bytes != 4U && texel_bytes != 8U && texel_bytes != 16U)
		return 0;

	/* Succeeded: the image is in Tile4. */
	return 1;
}

/*
 * Lays out a multisampled image (2D, one level, one layer) in Tile64:
 * a colour image is one plane whose tiles hold every sample of their
 * texels; a depth image is one plane of its samples interleaved, and a
 * format with stencil adds, on the next tile, a stencil plane of its
 * bytes laid out alike (a stencil-only image is that plane alone).  The
 * slice rows are the plane's rows, whole tiles, which the surface states
 * and the depth buffer name as the QPitch.  `texel_bytes` is the bytes of
 * the main plane's texel.  Returns EINVAL for more than one level or
 * layer, or a texel size or a sample count Tile64 does not lay out.
 *
 * Values referenced: Mesa 25.0.7 src/intel/isl/isl_gfx20.c
 * (isl_gfx20_filter_tiling: multisampling only in Tile64) and
 * src/intel/isl/isl_gfx8.c (isl_gfx8_choose_msaa_layout: the samples of a
 * depth or stencil surface interleaved, of a colour one apart).
 */
int
drv_xe_gfx_multisample_layout(
	struct xe_gfx_image *image,
	uint32_t texel_bytes)
{
	struct xe_tile64_layout plane;
	struct xe_tile64_layout stencil;
	struct xe_surface_plane depth;
	int interleaved;
	int error;

	/* Only one level of one layer. */
	if (image->levels != 1U || xe_surface_slices(image) != 1U)
		return EINVAL;

	/* The main plane: the colour's, or the depth's interleaved (a stencil-only image's stencil plane). */
	interleaved = 0;
	error = xe_surface_depth_plane(image->format, 0, &depth);
	if (error == 0)
		interleaved = 1;
	error = drv_xe_gfx_tile64_layout(texel_bytes, image->samples, interleaved, image->width, image->height, &plane);
	if (error != 0)
		return error;
	image->pitch = plane.pitch;
	image->slice_rows = plane.rows;
	image->bytes = plane.bytes;
	image->sample_width = plane.sample_width;
	image->sample_height = plane.sample_height;
	image->stencil = 0U;

	/* A format without stencil is the one plane. */
	if (image->format != VK_FORMAT_D32_SFLOAT_S8_UINT && image->format != VK_FORMAT_S8_UINT)
		return 0;

	/* The stencil plane: its bytes interleaved alike, after the depth plane (at the start of a stencil-only image). */
	error = drv_xe_gfx_tile64_layout(1U, image->samples, 1, image->width, image->height, &stencil);
	if (error != 0)
		return error;
	image->stencil = 1U;
	image->stencil_offset = image->bytes;
	if (image->format == VK_FORMAT_S8_UINT)
		image->stencil_offset = 0U;
	image->stencil_pitch = stencil.pitch;
	image->stencil_slice_rows = stencil.rows;
	image->bytes = image->stencil_offset + stencil.bytes;

	/* Succeeded: the depth and the stencil planes are whole tiles. */
	return 0;
}

/*
 * Writes the RENDER_SURFACE_STATE of a 2D one-level surface: a render
 * target or a source of a rectangle.
 *
 * The surface is checked first: a GPU address, an extent of at most 16384
 * each way, and a pitch that holds a row of its texels.  A depth or
 * stencil format is its plane (R32_FLOAT, R16_UNORM, R8_UNORM), in Tile4
 * when it has one sample; a colour surface of one sample is linear, or in
 * Tile4 or Tile64 as the surface says.  A multisampled surface is in
 * Tile64, its samples stored apart for a colour format and interleaved for
 * a depth or stencil one, with the QPitch of whole tiles.  A `sampled`
 * surface (a rectangle's source) reads the channels its format lacks as 0
 * (alpha as 1), which Xe2 wants said in the channel select.
 */
int
drv_xe_gfx_surface_write(
	uint32_t *rss,
	const struct xe_gfx_surface *surface,
	uint32_t mocs,
	int sampled)
{
	struct xe2_surface_state state;
	struct xe_surface_plane plane;
	struct xe_tile64_layout layout;
	uint32_t texel_bytes;
	uint32_t samples;
	int depth;
	int error;

	/* Refuses a surface with no storage, an empty one, and one larger than a 2D surface state names. */
	if (surface->va == 0U)
		return EINVAL;
	if (surface->width == 0U || surface->height == 0U)
		return EINVAL;
	if (surface->width > XE_SURFACE_MAX_EXTENT || surface->height > XE_SURFACE_MAX_EXTENT)
		return EINVAL;

	/* A 2D surface of one level, linear with the linear alignments unless it is a plane in Tile4. */
	state.type = XE2_SURFTYPE_2D;
	state.array = 0U;
	state.halign = XE2_HALIGN_128;
	state.valign = XE2_VALIGN_4;
	state.tile = XE2_TILE_LINEAR;
	state.cube_faces = 0U;
	state.mocs = mocs;
	state.width = surface->width;
	state.height = surface->height;
	state.pitch = surface->pitch;
	state.depth = 0U;
	state.min_array_element = 0U;
	state.view_extent = 0U;
	state.mip_count = 0U;
	state.min_lod = 0U;
	state.mip_tail_start = 1U;
	state.samples_log2 = 0U;
	state.msfmt = XE2_MSFMT_MSS;
	state.channels = XE2_RSS_CHANNELS_IDENTITY;
	state.address = surface->va;
	state.qpitch = (surface->height + 3U) & ~3U;

	/* A depth or stencil plane is written as the colour it holds, in Tile4. */
	depth = xe_surface_depth_plane(surface->format, 0, &plane);
	if (depth == 0) {
		state.format = plane.format;
		state.halign = plane.halign;
		state.valign = plane.valign;
		state.tile = XE2_TILE_TILE4;
		state.mip_tail_start = XE_SURFACE_NO_MIP_TAIL;
		state.msfmt = XE2_MSFMT_DEPTH_STENCIL;
		texel_bytes = plane.texel_bytes;
	} else {
		/* Refuses a colour format the surface state cannot name. */
		error = drv_xe_gfx_surface_format(surface->format, &state.format);
		if (error != 0)
			return EINVAL;

		/* An image format's own texel; a vertex-only format counts as four bytes. */
		texel_bytes = drv_xe_gfx_format_bytes(surface->format);
		if (texel_bytes == 0U)
			texel_bytes = 4U;

		/* A colour surface in Tile4. */
		if (surface->tiled == XE_GFX_SURFACE_TILE4) {
			state.tile = XE2_TILE_TILE4;
			state.mip_tail_start = XE_SURFACE_NO_MIP_TAIL;

			/*
			 * A Tile4 colour surface is never compressed: 32 bytes across for
			 * a texel of up to four bytes (an NV12 plane, in the format a copy
			 * moves it in too, is one), 64 for a larger one, and 4 rows down.
			 *
			 * Values referenced: Mesa 25.0.7 src/intel/isl/isl_gfx20.c
			 * (isl_gfx20_choose_image_alignment_el: a power of two bits a
			 * texel, not lossless-compressed, tiled).
			 */
			state.halign = XE2_HALIGN_32;
			if (texel_bytes > 4U)
				state.halign = XE2_HALIGN_64;
			state.valign = XE2_VALIGN_4;
		}
	}

	/*
	 * A multisampled surface, or a plane in Tile64 of one sample (an
	 * interleaved plane drawn as the pixels it holds), is in Tile64 with
	 * the alignments it ignores and its one level out of the mip tail;
	 * its QPitch is whole
	 * tiles of the plane (a depth or stencil plane's samples
	 * interleaved).
	 */
	samples = surface->samples;
	if (samples == 0U)
		samples = 1U;
	if (samples > 1U || surface->tiled == XE_GFX_SURFACE_TILE64) {
		error = drv_xe_gfx_tile64_layout(texel_bytes, samples, depth == 0, surface->width, surface->height, &layout);
		if (error != 0)
			return EINVAL;
		state.tile = XE2_TILE_TILE64;
		state.halign = XE2_HALIGN_128;
		state.valign = XE2_VALIGN_4;
		state.mip_tail_start = XE_SURFACE_TILE64_MIP_TAIL;
		state.samples_log2 = xe_surface_log2(samples);
		state.qpitch = layout.rows;
	}

	/* Only a multisampled surface names how its samples are stored. */
	if (samples == 1U)
		state.msfmt = XE2_MSFMT_MSS;

	/* A sampled surface selects 0 or 1 for the channels its format lacks. */
	if (sampled != 0)
		state.channels = xe_surface_present_channels(state.channels, surface->format);

	/* Refuses a pitch too short for a row of texels, and a tiled surface of partial tiles. */
	if (surface->pitch < surface->width * texel_bytes)
		return EINVAL;
	if (state.tile == XE2_TILE_TILE4 && ((surface->pitch & 127U) != 0U || (surface->va & 4095U) != 0U))
		return EINVAL;
	if (state.tile == XE2_TILE_TILE64 && ((surface->pitch & 127U) != 0U || (surface->va & (XE_SURFACE_TILE64_BYTES - 1U)) != 0U))
		return EINVAL;

	/* Succeeded: the surface state describes the surface. */
	xe2_pack_surface_state(rss, &state);
	return 0;
}

/*
 * Writes the RENDER_SURFACE_STATE of a range of an image at `va` (the
 * image's first byte), sampled or written as a render target.
 *
 * A sampled surface is 2D (a 1D image is one texel high, and arrays set
 * Surface Array), 3D, or a cube for a cube view (all six faces enabled,
 * Depth the cubes less one); a render target is 2D, or 3D for a 3D image,
 * and writes level MIP Count at Minimum Array Element.  A colour image is
 * linear, or in Tile4 for an image of one level and one layer; a depth image is sampled as the R32_FLOAT or R16_UNORM it holds
 * and the stencil plane as R8_UINT, in Tile4.  A multisampled image is in
 * Tile64: a colour one with its samples stored apart (sampled or a render
 * target), a depth or stencil plane with them interleaved (sampled); its
 * QPitch is the image's slice rows, whole tiles.  A view of a plane of an
 * NV12 picture (the range's plane 1 the Y plane, 2 the CbCr plane) is the
 * plane's own surface: the plane's extent (the CbCr plane half the size,
 * rounded up), the view's one-byte or two-byte format, and the plane's
 * start (the CbCr plane after the Y rows), in Tile4 or linear as the
 * picture is.  Returns EINVAL for a format the surface state cannot name,
 * levels or layers the image does not have, a multisampled depth or
 * stencil plane as a render target, or a plane view that is a render
 * target, names no plane or is of a format of another texel size.
 *
 * A colour image of one level and one layer that is not stored to is in
 * Tile4 (drv_xe_gfx_image_tile4_colour()): the surface takes the layout's
 * alignments and QPitch and keeps every level out of a mip tail.
 */
int
drv_xe_gfx_image_surface_write(
	uint32_t *rss,
	const struct xe_gfx_image *image,
	uint64_t va,
	const struct xe_image_range *range,
	uint32_t mocs)
{
	struct xe2_surface_state state;
	struct xe_surface_plane plane;
	struct xe_tile4_layout tile4;
	uint32_t channel_format;
	uint32_t slices;
	uint32_t rows;
	int depth;
	int error;

	/* Refuses an image with no storage. */
	if (va == 0U)
		return EINVAL;

	/* Refuses an empty range of levels, and one past the image's last level. */
	if (range->level_count == 0U || range->base_level >= image->levels)
		return EINVAL;
	if (range->level_count > image->levels - range->base_level)
		return EINVAL;

	/* Refuses an empty range of slices, and one past the image's last one. */
	slices = xe_surface_slices(image);
	if (range->layer_count == 0U || range->base_layer >= slices)
		return EINVAL;
	if (range->layer_count > slices - range->base_layer)
		return EINVAL;

	/* A plane of an NV12 picture is a surface of its own: its extent, its format, its place in the picture. */
	if (image->planar != 0U) {
		error = xe_surface_planar_write(rss, image, va, range, mocs);
		if (error != 0)
			return EINVAL;

		/* Succeeded: the surface state describes the plane. */
		return 0;
	}

	/* The common fields: linear colour of the image's extent, pitch and levels. */
	state.type = XE2_SURFTYPE_2D;
	state.array = 0U;
	state.halign = XE2_HALIGN_128;
	state.valign = XE2_VALIGN_4;
	state.tile = XE2_TILE_LINEAR;
	state.cube_faces = 0U;
	state.mocs = mocs;
	state.width = image->width;
	state.height = image->height;
	state.pitch = image->pitch;
	state.depth = range->layer_count - 1U;
	state.min_array_element = range->base_layer & XE_SURFACE_DEPTH_MASK;
	state.view_extent = 0U;
	state.mip_tail_start = image->levels & XE_SURFACE_LOD_MASK;
	state.samples_log2 = 0U;
	state.msfmt = XE2_MSFMT_MSS;
	state.channels = XE2_RSS_CHANNELS_IDENTITY;
	if (range->render_target == 0 && range->swizzle_set != 0U)
		state.channels = range->channel_select;
	state.address = va;

	/*
	 * A multisampled image is in Tile64, with the alignments Tile64
	 * ignores and its one level out of the mip tail; a depth or stencil
	 * one is only sampled, its samples interleaved.
	 */
	if (image->samples > 1U) {
		depth = xe_surface_depth_plane(image->format, 1, &plane);
		if (depth == 0 && range->render_target != 0)
			return EINVAL;
		state.tile = XE2_TILE_TILE64;
		state.mip_tail_start = XE_SURFACE_TILE64_MIP_TAIL;
		state.samples_log2 = xe_surface_log2(image->samples);
		if (depth == 0)
			state.msfmt = XE2_MSFMT_DEPTH_STENCIL;
	}

	/*
	 * The QPitch is the rows from slice to slice; a single slice counts
	 * its whole layout, which for a format with stencil ends where the
	 * stencil plane starts.
	 */
	rows = image->slice_rows;
	if (rows == 0U && image->stencil != 0U)
		rows = (uint32_t)(image->stencil_offset / image->pitch);
	if (rows == 0U)
		rows = (uint32_t)(image->bytes / image->pitch);

	/* The stencil plane: R8_UINT in Tile4 at the plane's offset, pitch and rows, one level. */
	if (range->stencil != 0U && image->stencil != 0U) {
		if (range->render_target != 0 || image->levels != 1U || range->base_level != 0U)
			return EINVAL;
		state.format = XE_SURFACE_R8_UINT;
		state.halign = XE2_HALIGN_16;
		state.valign = XE2_VALIGN_8;
		if (image->samples > 1U) {
			state.halign = XE2_HALIGN_128;
			state.valign = XE2_VALIGN_4;
		} else {
			state.tile = XE2_TILE_TILE4;
			state.mip_tail_start = XE_SURFACE_NO_MIP_TAIL;
		}
		state.pitch = image->stencil_pitch;
		state.address = va + image->stencil_offset;
		rows = image->stencil_slice_rows;
		if (range->layer_count > 1U || range->view_type == VK_IMAGE_VIEW_TYPE_2D_ARRAY)
			state.array = 1U;
		state.qpitch = rows;
		state.mip_count = 0U;
		state.min_lod = 0U;
		state.channels = xe_surface_present_channels(state.channels, VK_FORMAT_S8_UINT);
		xe2_pack_surface_state(rss, &state);
		return 0;
	}

	/* A colour image of one level and one layer in Tile4: its alignment and its QPitch are the layout's. */
	if (drv_xe_gfx_image_tile4_colour(image) != 0) {
		error = drv_xe_gfx_tile4_colour_layout(drv_xe_gfx_format_bytes(image->format), image->width, image->height, 1U, 1U, &tile4);
		if (error != 0)
			return EINVAL;
		state.tile = XE2_TILE_TILE4;
		state.halign = XE2_HALIGN_32;
		if (tile4.halign == 64U)
			state.halign = XE2_HALIGN_64;
		state.valign = XE2_VALIGN_4;
		state.mip_tail_start = XE_SURFACE_NO_MIP_TAIL;
		rows = tile4.qpitch;
	}

	/* A depth image is the colour it holds, in Tile4; a colour one its view's format or its own. */
	depth = xe_surface_depth_plane(image->format, 1, &plane);
	if (depth == 0 && image->samples > 1U) {
		state.format = plane.format;
	} else if (depth == 0) {
		state.format = plane.format;
		state.halign = plane.halign;
		state.valign = plane.valign;
		state.tile = XE2_TILE_TILE4;
		state.mip_tail_start = XE_SURFACE_NO_MIP_TAIL;
	} else if (range->format != 0U) {
		error = drv_xe_gfx_surface_format(range->format, &state.format);
		if (error != 0)
			return EINVAL;
	} else {
		error = drv_xe_gfx_surface_format(image->format, &state.format);
		if (error != 0)
			return EINVAL;
	}
	state.qpitch = (rows + 3U) & ~3U;

	/* A sampled surface selects 0 or 1 for the channels its format (the view's, or a depth image's own) lacks. */
	if (range->render_target == 0) {
		channel_format = image->format;
		if (range->format != 0U && depth != 0)
			channel_format = range->format;
		state.channels = xe_surface_present_channels(state.channels, channel_format);
	}

	/* A 3D image is a 3D surface: its depth, and for a render target the one slice written. */
	if (image->type == VK_IMAGE_TYPE_3D) {
		state.type = XE2_SURFTYPE_3D;
		state.depth = slices - 1U;
	} else if (range->render_target == 0 &&
		   (range->view_type == VK_IMAGE_VIEW_TYPE_CUBE || range->view_type == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY)) {
		/* A cube view samples a cube: six faces a cube, all enabled. */
		state.type = XE2_SURFTYPE_CUBE;
		state.depth = range->layer_count / 6U - 1U;
		state.array = 1U;
		state.cube_faces = XE2_CUBE_FACES_ALL;
	} else if (range->layer_count > 1U ||
		   range->view_type == VK_IMAGE_VIEW_TYPE_1D_ARRAY ||
		   range->view_type == VK_IMAGE_VIEW_TYPE_2D_ARRAY) {
		/* An array view is a surface array. */
		state.array = 1U;
	}

	/* A render target writes level MIP Count over its extent; a sampled surface reads from Surface Min LOD. */
	state.mip_count = (range->level_count - 1U) & XE_SURFACE_LOD_MASK;
	state.min_lod = range->base_level & XE_SURFACE_LOD_MASK;
	if (range->render_target != 0) {
		state.mip_count = range->base_level & XE_SURFACE_LOD_MASK;
		state.min_lod = 0U;
		state.view_extent = state.depth;
		if (state.type == XE2_SURFTYPE_3D)
			state.view_extent = 0U;
	}
	state.depth &= XE_SURFACE_DEPTH_MASK;
	state.view_extent &= XE_SURFACE_DEPTH_MASK;

	/* Succeeded: the surface state describes the image. */
	xe2_pack_surface_state(rss, &state);
	return 0;
}

/* Describes the range of its image a view shows, sampled. */
void
drv_xe_gfx_view_range(
	const struct xe_gfx_view *view,
	struct xe_image_range *range)
{
	/* The view's own type, levels, layers, format and channel select. */
	range->view_type = view->view_type;
	range->base_level = view->base_level;
	range->level_count = view->level_count;
	range->base_layer = view->base_layer;
	range->layer_count = view->layer_count;
	if (range->layer_count == 0U)
		range->layer_count = 1U;
	range->format = drv_xe_gfx_view_format(view);
	range->channel_select = view->channel_select;
	range->swizzle_set = view->swizzle_set;
	range->render_target = 0;
	range->stencil = view->stencil;

	/* The plane of an NV12 picture the view shows, if it is a plane's. */
	range->plane = view->plane;
}

/*
 * Writes the RENDER_SURFACE_STATE of a uniform texel buffer at `va` (the
 * view's first byte): SURFTYPE_BUFFER of the view's format, the element
 * count less one spread over width (7 bits), height (14) and depth (11),
 * the texel size less one as the pitch.  Refuses a view whose buffer is
 * not bound, whose range runs past the buffer, or that holds no whole
 * texel.
 */
int
drv_xe_gfx_buffer_surface_write(
	uint32_t *rss,
	const struct xe_gfx_buffer_view *view,
	uint64_t va,
	uint32_t mocs)
{
	const struct xe_gfx_buffer *buffer;
	uint64_t size;
	uint64_t elements;
	uint32_t format;
	uint32_t bytes;
	uint32_t last;
	uint32_t index;
	int error;

	/* The buffer must be bound, and the view must start inside it. */
	buffer = view->buffer;
	if (buffer == NULL || va == 0U)
		return EINVAL;
	if (view->offset > buffer->size)
		return EINVAL;

	/* The surface format and the texel size of the view's format. */
	error = drv_xe_gfx_texel_buffer_format(view->format, &format, &bytes);
	if (error != 0)
		return error;

	/* The bytes the view reads: to the buffer's end for VK_WHOLE_SIZE, and never past it. */
	size = buffer->size - view->offset;
	if (view->range != VK_WHOLE_SIZE) {
		if (view->range > size)
			return EINVAL;
		size = view->range;
	}

	/* Whole texels only, at most 2^27 of them (the device's limit). */
	elements = size / bytes;
	if (elements == 0U)
		return EINVAL;
	if (elements > (1U << 27))
		elements = 1U << 27;
	last = (uint32_t)(elements - 1U);

	/* Fills the surface state. */
	for (index = 0U; index < XE2_RSS_DWORDS; index++)
		rss[index] = 0U;
	rss[0] = (XE2_SURFTYPE_BUFFER << 29) | (format << 18);
	rss[1] = mocs << 24;
	rss[2] = (last & 0x7fU) | (((last >> 7) & 0x3fffU) << 16);
	rss[3] = (((last >> 21) & 0x7ffU) << 21) | (bytes - 1U);
	rss[5] = XE2_L1_CACHE_WB << 16;
	rss[7] = xe_surface_present_channels(XE2_RSS_CHANNELS_IDENTITY, view->format);
	rss[8] = (uint32_t)va;
	rss[9] = (uint32_t)(va >> 32);

	/* Succeeded: the surface state describes the texels. */
	return 0;
}

/*
 * Writes a null RENDER_SURFACE_STATE of an extent: writes to it are
 * dropped and reads return zero.
 */
void
drv_xe_gfx_null_surface_write(
	uint32_t *rss,
	uint32_t width,
	uint32_t height)
{
	uint32_t index;

	/* A null surface still names an extent of at least one texel. */
	if (width == 0U)
		width = 1U;
	if (height == 0U)
		height = 1U;

	/* The type, R32_UINT in Tile4, and the extent. */
	for (index = 0U; index < XE2_RSS_DWORDS; index++)
		rss[index] = 0U;
	rss[0] = (XE2_SURFTYPE_NULL << 29) | (XE_SURFACE_R32_UINT << 18) | (XE2_TILE_TILE4 << 12);
	rss[2] = (width - 1U) | ((height - 1U) << 16);
}

/*
 * Writes the SAMPLER_STATE of a sampler.
 *
 * The fields: the OpenGL LOD pre-clamp, the mip filter of the mipmap mode,
 * the two filters (both anisotropic with anisotropy, the EWA algorithm) and
 * the LOD bias; the LOD range, the cube override (seamless cube maps) and
 * the shadow function of a depth comparison; address rounding for a linear
 * filter, the maximum anisotropy, unnormalized coordinates and the three
 * address modes.  The bias is clamped to [-16, 15.996] and both LOD limits
 * to [0, 14]; the surface state then limits the levels to the ones the
 * view has.  The border colour pointer is
 * drv_xe_gfx_sampler_border_write()'s.
 */
void
drv_xe_gfx_sampler_write(
	uint32_t *state,
	const struct xe_gfx_sampler *sampler)
{
	struct xe2_sampler_state fields;
	uint32_t ratio;
	int32_t lod_bias;

	/* The address modes and the OpenGL pre-clamp; seamless cube maps. */
	fields.tcx = xe_sampler_address_mode(sampler->address_u);
	fields.tcy = xe_sampler_address_mode(sampler->address_v);
	fields.tcz = xe_sampler_address_mode(sampler->address_w);
	fields.lod_preclamp = XE2_CLAMP_MODE_OGL;
	fields.cube_control = 1U;
	fields.border_offset = 0U;

	/* The shadow function of a comparison; without one, the hardware's ALWAYS. */
	fields.shadow = 0U;
	if (sampler->compare_enable != 0U && sampler->compare_op < 8U)
		fields.shadow = xe_sampler_shadow_functions[sampler->compare_op];

	/* The filters: linear or nearest each way, and address rounding with a linear one. */
	fields.mag_filter = XE2_MAPFILTER_NEAREST;
	if (sampler->mag_filter == VK_FILTER_LINEAR)
		fields.mag_filter = XE2_MAPFILTER_LINEAR;
	fields.min_filter = XE2_MAPFILTER_NEAREST;
	if (sampler->min_filter == VK_FILTER_LINEAR)
		fields.min_filter = XE2_MAPFILTER_LINEAR;
	fields.rounding = 0U;
	if (fields.mag_filter != XE2_MAPFILTER_NEAREST || fields.min_filter != XE2_MAPFILTER_NEAREST)
		fields.rounding = XE2_SAMPLER_ROUNDING_ALL;

	/* Anisotropy filters both ways anisotropically (EWA), the ratio of 2 to 16 as (ratio - 2) / 2. */
	fields.anisotropic_ewa = 0U;
	fields.max_anisotropy = 0U;
	if (sampler->anisotropy_enable != 0U) {
		ratio = (uint32_t)drv_xe_float_to_fixed(sampler->max_anisotropy, 0U, 2, 16);
		fields.max_anisotropy = (ratio - 2U) / 2U;
		fields.mag_filter = XE2_MAPFILTER_ANISOTROPIC;
		fields.min_filter = XE2_MAPFILTER_ANISOTROPIC;
		fields.anisotropic_ewa = 1U;
		fields.rounding = XE2_SAMPLER_ROUNDING_ALL;
	}

	/* How levels are picked and blended: a linear mode blends the two nearest. */
	fields.mip_filter = XE2_MIPFILTER_NEAREST;
	if (sampler->mipmap_mode == VK_SAMPLER_MIPMAP_MODE_LINEAR)
		fields.mip_filter = XE2_MIPFILTER_LINEAR;

	/* The bias and the LOD range in the sampler's fixed point, clamped. */
	lod_bias = drv_xe_float_to_fixed(sampler->lod_bias,
					 XE_SAMPLER_LOD_FRACTION_BITS,
					 XE_SAMPLER_LOD_BIAS_MIN,
					 XE_SAMPLER_LOD_BIAS_MAX);
	fields.lod_bias = (uint32_t)lod_bias;
	fields.min_lod = (uint32_t)drv_xe_float_to_fixed(sampler->min_lod, XE_SAMPLER_LOD_FRACTION_BITS, 0, XE_SAMPLER_LOD_MAX);
	fields.max_lod = (uint32_t)drv_xe_float_to_fixed(sampler->max_lod, XE_SAMPLER_LOD_FRACTION_BITS, 0, XE_SAMPLER_LOD_MAX);

	/* Unnormalized coordinates. */
	fields.nonnormalized = 0U;
	if (sampler->unnormalized != 0U)
		fields.nonnormalized = 1U;

	/* Packs the sampler. */
	xe2_pack_sampler_state(state, &fields);
}

/*
 * Writes a sampler's SAMPLER_BORDER_COLOR_STATE at `border`, `offset`
 * bytes into the dynamic state heap (64-byte aligned), and points the
 * SAMPLER_STATE at it: the four channels of the VkBorderColor, floats for
 * a FLOAT colour and integers for an INT one.
 *
 * Values referenced: Mesa 25.0.7 src/intel/vulkan/anv_device.c
 * (anv_device_init_border_colors).
 */
void
drv_xe_gfx_sampler_border_write(
	uint32_t *state,
	uint32_t *border,
	uint32_t offset,
	const struct xe_gfx_sampler *sampler)
{
	uint32_t one;
	uint32_t alpha;
	uint32_t colour;
	uint32_t index;

	/* One is 1.0 for a float colour and 1 for an integer one. */
	one = 0x3f800000U;
	if (sampler->border_color == VK_BORDER_COLOR_INT_TRANSPARENT_BLACK ||
	    sampler->border_color == VK_BORDER_COLOR_INT_OPAQUE_BLACK ||
	    sampler->border_color == VK_BORDER_COLOR_INT_OPAQUE_WHITE)
		one = 1U;

	/* Transparent black is all zero; opaque black has alpha one; opaque white is all one. */
	alpha = 0U;
	colour = 0U;
	if (sampler->border_color == VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK ||
	    sampler->border_color == VK_BORDER_COLOR_INT_OPAQUE_BLACK) {
		alpha = one;
	} else if (sampler->border_color == VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE ||
		   sampler->border_color == VK_BORDER_COLOR_INT_OPAQUE_WHITE) {
		alpha = one;
		colour = one;
	}

	/* Writes the four channels and points the sampler at them. */
	for (index = 0U; index < XE2_SAMPLER_BORDER_BYTES / 4U; index++)
		border[index] = 0U;
	border[0] = colour;
	border[1] = colour;
	border[2] = colour;
	border[3] = alpha;
	state[2] = offset & ~63U;
}

/*
 * Describes the plane of a depth or stencil format: D32 is R32_FLOAT
 * (alignment 8 texels by 4 rows), D16 R16_UNORM (8 by 8), the stencil
 * plane R8_UNORM to write or R8_UINT to sample (16 by 8).  Returns 0, or
 * ENOENT for a colour format.
 *
 * Values referenced: Mesa 25.0.7 src/intel/isl/isl_gfx20.c
 * (isl_gfx20_choose_image_alignment_el).
 */
static int
xe_surface_depth_plane(
	uint32_t format,
	int sampled,
	struct xe_surface_plane *plane)
{
	/* The plane by format. */
	switch (format) {
	case VK_FORMAT_D32_SFLOAT:
	case VK_FORMAT_D32_SFLOAT_S8_UINT:
		/* Four bytes of float depth. */
		plane->format = XE_SURFACE_R32_FLOAT;
		plane->texel_bytes = 4U;
		plane->halign = XE2_HALIGN_32;
		plane->valign = XE2_VALIGN_4;
		return 0;
	case VK_FORMAT_D16_UNORM:
		/* Two bytes of unorm depth. */
		plane->format = XE_SURFACE_R16_UNORM;
		plane->texel_bytes = 2U;
		plane->halign = XE2_HALIGN_16;
		plane->valign = XE2_VALIGN_8;
		return 0;
	case VK_FORMAT_S8_UINT:
		/* A stencil byte: written as unorm (a clear writes value / 255), sampled as an integer. */
		plane->format = XE_SURFACE_R8_UNORM;
		if (sampled != 0)
			plane->format = XE_SURFACE_R8_UINT;
		plane->texel_bytes = 1U;
		plane->halign = XE2_HALIGN_16;
		plane->valign = XE2_VALIGN_8;
		return 0;
	default:
		/* A colour format. */
		return ENOENT;
	}
}

/*
 * Writes the RENDER_SURFACE_STATE of a view of one plane of an NV12
 * picture, sampled.
 *
 * The Y plane (range plane 1) is the picture's extent in one-byte texels
 * from the picture's start; the CbCr plane (range plane 2) is half that
 * extent, rounded up, in two-byte texels from chroma_offset bytes in.
 * Both are one level of one layer of a 2D surface at the picture's pitch,
 * in Tile4 or linear as the picture is, and out of the mip tail.  The
 * view's format must have the plane's texel size, or a row would run past
 * the pitch.  Returns EINVAL for a render target, a plane that is neither,
 * a format of the wrong texel size or one the surface state cannot name,
 * an empty plane, a pitch shorter than a row or a Tile4 plane that is not
 * whole tiles across or does not start on a tile.
 *
 * Values referenced: Mesa 25.0.7 src/intel/isl/isl_gfx20.c
 * (isl_gfx20_choose_image_alignment_el: a tiled surface of 8 or 16 bits a
 * texel that is not lossless-compressed is 32 bytes aligned across and 4
 * rows down, a linear one 128 bytes across and 4 rows down).
 */
static int
xe_surface_planar_write(
	uint32_t *rss,
	const struct xe_gfx_image *image,
	uint64_t va,
	const struct xe_image_range *range,
	uint32_t mocs)
{
	struct xe2_surface_state state;
	uint64_t plane_va;
	uint32_t plane_bytes;
	uint32_t view_bytes;
	uint32_t width;
	uint32_t height;
	int error;

	/* A plane of a picture is sampled; no render target names one. */
	if (range->render_target != 0)
		return EINVAL;

	/* The extent, the start and the texel size of the plane the view names. */
	if (range->plane == 1U) {
		plane_va = va;
		width = image->width;
		height = image->height;
		plane_bytes = 1U;
	} else if (range->plane == 2U) {
		plane_va = va + image->chroma_offset;
		width = (image->width + 1U) / 2U;
		height = (image->height + 1U) / 2U;
		plane_bytes = 2U;
	} else {
		/* Not a plane of the picture. */
		return EINVAL;
	}

	/* Refuses an empty plane. */
	if (width == 0U || height == 0U)
		return EINVAL;

	/* Refuses a view whose texels are not the plane's size, which would read past the pitch. */
	view_bytes = drv_xe_gfx_format_bytes(range->format);
	if (view_bytes != plane_bytes)
		return EINVAL;

	/* Refuses a view format the surface state cannot name. */
	error = drv_xe_gfx_surface_format(range->format, &state.format);
	if (error != 0)
		return EINVAL;

	/* Refuses a pitch too short for a row of the plane. */
	if (image->pitch < width * plane_bytes)
		return EINVAL;

	/* A 2D surface of one level and one layer, out of the mip tail. */
	state.type = XE2_SURFTYPE_2D;
	state.array = 0U;
	state.cube_faces = 0U;
	state.mocs = mocs;
	state.width = width;
	state.height = height;
	state.pitch = image->pitch;
	state.depth = 0U;
	state.min_array_element = 0U;
	state.view_extent = 0U;
	state.mip_count = 0U;
	state.min_lod = 0U;
	state.mip_tail_start = XE_SURFACE_NO_MIP_TAIL;
	state.samples_log2 = 0U;
	state.msfmt = XE2_MSFMT_MSS;
	state.address = plane_va;
	state.qpitch = (height + 3U) & ~3U;

	/* The tiling the picture is in, with the alignment Xe2 asks of it. */
	if (image->linear != 0U) {
		state.tile = XE2_TILE_LINEAR;
		state.halign = XE2_HALIGN_128;
		state.valign = XE2_VALIGN_4;
	} else {
		state.tile = XE2_TILE_TILE4;
		state.halign = XE2_HALIGN_32;
		state.valign = XE2_VALIGN_4;
	}

	/* Refuses a Tile4 plane of partial tiles across, or one that does not start on a tile. */
	if (state.tile == XE2_TILE_TILE4 && ((image->pitch & 127U) != 0U || (plane_va & 4095U) != 0U))
		return EINVAL;

	/* The channels the view selects, the ones its format lacks read as 0 (alpha as 1). */
	state.channels = XE2_RSS_CHANNELS_IDENTITY;
	if (range->swizzle_set != 0U)
		state.channels = range->channel_select;
	state.channels = xe_surface_present_channels(state.channels, range->format);

	/* Succeeded: the surface state describes the plane. */
	xe2_pack_surface_state(rss, &state);
	return 0;
}

/* Reports the slices of an image's level 0: a 3D image's depth, or the array layers (0 reads as one). */
static uint32_t
xe_surface_slices(
	const struct xe_gfx_image *image)
{
	/* A 3D image's depth. */
	if (image->type == VK_IMAGE_TYPE_3D && image->depth != 0U)
		return image->depth;

	/* The layers of any other image, at least one. */
	if (image->layers == 0U)
		return 1U;

	/* Succeeded: the layers. */
	return image->layers;
}

/* Translates a VkSamplerAddressMode, clamping one the table does not know. */
static uint32_t
xe_sampler_address_mode(
	uint32_t mode)
{
	/* An unknown mode clamps. */
	if (mode >= 5U)
		return XE_SAMPLER_CLAMP;

	/* Succeeded: the hardware's mode. */
	return xe_sampler_address_modes[mode];
}

/*
 * Reports the rows of a Tile64 plane `height` rows high: whole tiles of a
 * texel of `texel_bytes` bytes holding `samples` samples.  Returns EINVAL
 * for a texel size that is not a power of two up to 16 bytes, or samples
 * other than one, two and four.
 */
static int
xe_surface_tile64_rows(
	uint32_t texel_bytes,
	uint32_t samples,
	uint32_t height,
	uint32_t *rows)
{
	uint32_t tile_rows;

	/* Refuses a texel size, and samples, the table has no tile of. */
	if (texel_bytes == 0U || texel_bytes > 16U || (texel_bytes & (texel_bytes - 1U)) != 0U)
		return EINVAL;
	if (samples != 1U && samples != 2U && samples != 4U)
		return EINVAL;

	/* Rounds the height up to whole tiles. */
	tile_rows = 1U << xe_surface_tile64_shape[xe_surface_log2(samples)][xe_surface_log2(texel_bytes)][1];
	*rows = (height + tile_rows - 1U) & ~(tile_rows - 1U);

	/* Succeeded: the rows are whole tiles. */
	return 0;
}

/* Returns the log2 of a power of two. */
static uint32_t
xe_surface_log2(
	uint32_t value)
{
	uint32_t power;

	/* Counts the halvings down to one. */
	power = 0U;
	while (value > 1U) {
		value >>= 1;
		power++;
	}

	/* Succeeded: the exponent. */
	return power;
}

/*
 * Returns a channel select (RENDER_SURFACE_STATE dword 7) with each
 * channel that selects one the format lacks selecting 0 instead, or 1 for
 * alpha: Xe2 leaves a channel undefined that selects a missing one.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/isl/isl_surface_state.c
 * (isl_get_shader_channel_select: the format's own select of 0 for a
 * missing red, green or blue and 1 for a missing alpha, composed with the
 * view's).
 */
static uint32_t
xe_surface_present_channels(
	uint32_t channels,
	uint32_t format)
{
	uint32_t present;
	uint32_t output;
	uint32_t shift;
	uint32_t select;
	uint32_t composed;

	/* The channels the format has, from red. */
	present = drv_xe_gfx_format_channels(format);

	/* Each output channel's select (red at bit 25, then green, blue, alpha three bits lower each). */
	composed = channels & ~(0xfffU << 16);
	for (output = 0U; output < 4U; output++) {
		shift = 25U - 3U * output;
		select = (channels >> shift) & 7U;

		/* A select of a red, green or blue the format lacks reads 0, of a missing alpha 1. */
		if (select == 7U && present < 4U) {
			select = 1U;
		} else if (select >= 4U && select - 4U >= present) {
			select = 0U;
		}
		composed |= select << shift;
	}

	/* Succeeded: every select names a channel the format has, or 0 or 1. */
	return composed;
}
