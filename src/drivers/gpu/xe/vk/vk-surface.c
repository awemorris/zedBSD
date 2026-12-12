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

/* The Mip Tail Start LOD that keeps every level out of a mip tail. */
#define XE_SURFACE_NO_MIP_TAIL		15U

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

static int xe_surface_depth_plane(uint32_t format, int sampled, struct xe_surface_plane *plane);
static uint32_t xe_surface_slices(const struct xe_gfx_image *image);
static uint32_t xe_sampler_address_mode(uint32_t mode);

/*
 * Writes the RENDER_SURFACE_STATE of a 2D one-level surface: a render
 * target or a source of a rectangle.
 *
 * The surface is checked first: a GPU address, an extent of at most 16384
 * each way, and a pitch that holds a row of its texels.  A depth or
 * stencil format is its plane in Tile4 (R32_FLOAT, R16_UNORM, R8_UNORM); a
 * colour surface is linear, or in Tile4 when the surface says so.
 */
int
drv_xe_gfx_surface_write(
	uint32_t *rss,
	const struct xe_gfx_surface *surface,
	uint32_t mocs)
{
	struct xe2_surface_state state;
	struct xe_surface_plane plane;
	uint32_t texel_bytes;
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
		if (surface->tiled != 0U) {
			state.tile = XE2_TILE_TILE4;
			state.mip_tail_start = XE_SURFACE_NO_MIP_TAIL;
		}
	}

	/* Refuses a pitch too short for a row of texels, and a Tile4 surface of partial tiles. */
	if (surface->pitch < surface->width * texel_bytes)
		return EINVAL;
	if (state.tile == XE2_TILE_TILE4 && ((surface->pitch & 127U) != 0U || (surface->va & 4095U) != 0U))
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
 * linear; a depth image is sampled as the R32_FLOAT or R16_UNORM it holds
 * and the stencil plane as R8_UINT, in Tile4.  Returns EINVAL for a format
 * the surface state cannot name, levels or layers the image does not have,
 * or a multisampled image.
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
	uint32_t slices;
	uint32_t rows;
	int depth;
	int error;

	/* Refuses an image with no storage, and a multisampled one, which is not laid out. */
	if (va == 0U)
		return EINVAL;
	if (image->samples > 1U)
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
	state.channels = XE2_RSS_CHANNELS_IDENTITY;
	if (range->render_target == 0 && range->swizzle_set != 0U)
		state.channels = range->channel_select;
	state.address = va;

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
		state.tile = XE2_TILE_TILE4;
		state.pitch = image->stencil_pitch;
		state.address = va + image->stencil_offset;
		state.mip_tail_start = XE_SURFACE_NO_MIP_TAIL;
		rows = image->stencil_slice_rows;
		if (range->layer_count > 1U || range->view_type == VK_IMAGE_VIEW_TYPE_2D_ARRAY)
			state.array = 1U;
		state.qpitch = rows;
		state.mip_count = 0U;
		state.min_lod = 0U;
		xe2_pack_surface_state(rss, &state);
		return 0;
	}

	/* A depth image is the colour it holds, in Tile4; a colour one its view's format or its own. */
	depth = xe_surface_depth_plane(image->format, 1, &plane);
	if (depth == 0) {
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
	rss[7] = XE2_RSS_CHANNELS_IDENTITY;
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
