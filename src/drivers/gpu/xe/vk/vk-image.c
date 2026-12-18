/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The executor's images, image views and samplers (see vk-image.h).
 *
 * Every command is decoded exactly as libvulkan encodes it: the records
 * through the generated codec, the framing around them as read from the
 * library's own senders (objects.c and resources.c of libvulkan).
 */

#include "vk-image.h"
#include "../../compiler/spirv.h"
#include "../../i915/vk/vk-codec.h"
#include "vk-gfx.h"
#include "vk-internal.h"
#include "vk-math.h"
#include "vk-object.h"
#include "vk-reply.h"
#include "vk-surface.h"
#include <kern/kcrt.h>

#include <kern/klog.h>
#include <kern/kmem.h>

#include <libc/vulkan/vulkan_core.h>
#include <libc/vulkan/vulkan_video.h>

#include <uapi/errno.h>
#include <stddef.h>
#include <stdint.h>

#include "../../i915/vk/vk-codec.inc"

/* The largest width and height of an image the executor lays out. */
#define XE_GFX_IMAGE_MAX_EXTENT	16384U

/* The most mip levels an image has: 16384 down to one texel. */
#define XE_GFX_IMAGE_MAX_LEVELS	15U

/*
 * The most array layers, and the largest depth of a 3D image, the executor
 * lays out: what the surface state's Depth field holds (11 bits).
 */
#define XE_GFX_IMAGE_MAX_SLICES	2048U

/*
 * The alignment of a mip level in the 2D mip layout of a linear colour
 * image: 128 bytes across (the Surface Horizontal Alignment HALIGN_128,
 * which every linear surface takes on Xe2) and 4 rows down (VALIGN_4).
 * The surface state names both (vk-state.c).
 *
 * Values referenced: Mesa 25.0.7 src/intel/isl/isl_gfx20.c
 * (isl_gfx20_choose_image_alignment_el).
 */
#define XE_GFX_IMAGE_ALIGN_BYTES	128U
#define XE_GFX_IMAGE_ALIGN_ROWS	4U

/*
 * A Tile4 tile: 128 bytes across by 32 rows, 4 KiB, the layout of every
 * depth and stencil plane (uapi/gpu.h, GPU_IMAGE_INTEL_TILE_4).
 */
#define XE_GFX_TILE4_BYTES		128U
#define XE_GFX_TILE4_ROWS		32U

/*
 * The video decoder's NV12 pictures: at most 4096 a side, their extent
 * rounded to the 16-pixel macroblock, whole 4 KiB pages.
 */
#define XE_GFX_VIDEO_MAX_EXTENT	4096U
#define XE_GFX_PAGE_BYTES		4096U

static uint32_t xe_gfx_row_pitch(uint32_t width, uint32_t texel_bytes);
static void xe_gfx_stencil_layout(struct xe_gfx_image *image, uint32_t slices);
static uint32_t xe_gfx_channel(uint32_t swizzle, uint32_t identity);
static int xe_gfx_depth_format(uint32_t format);
static int xe_gfx_placed_format(uint32_t format);
static int xe_gfx_is_depth(uint32_t format);
static int xe_gfx_image_supported(const VkImageCreateInfo *info);
static uint32_t xe_gfx_image_max_levels(uint32_t width, uint32_t height, uint32_t depth);
static uint32_t xe_gfx_one(uint32_t count);
static uint32_t xe_gfx_minify(uint32_t extent, uint32_t level);
static uint32_t xe_gfx_level_align_x(const struct xe_gfx_image *image, uint32_t extent);
static uint32_t xe_gfx_level_align_y(uint32_t extent);
static uint32_t xe_gfx_tile4_pitch(uint32_t row_bytes);
static uint32_t xe_gfx_tile4_rows(uint32_t rows);
static void xe_gfx_level_origin(const struct xe_gfx_image *image, uint32_t level, uint32_t *x, uint32_t *y);
static void xe_gfx_float_bits(uint32_t *destination, const float *source);
static int xe_gfx_video_image_supported(const struct xe_vk_session *session, const VkImageCreateInfo *info);
static void xe_gfx_nv12_layout(struct xe_gfx_image *image);
static void xe_gfx_plane_layout(const struct xe_gfx_image *image, const VkImageSubresource *subresource, VkSubresourceLayout *layout);

/*
 * Creates a VkImage: vkCreateImage, a generic create.
 *
 * A linear 1D, 2D or 3D image of one sample, with any number of mip levels
 * down to one texel and any number of array layers (a 2D one may be cube
 * compatible), or a 2D image of two or four samples, one level and one
 * layer, laid out in Tile64 by drv_xe_gfx_image_layout().  Anything else
 * is refused here, by name, rather than laid out wrongly.  A depth image
 * is 2D with one level, laid out in whole Tile4 tiles (Tile64 when it is
 * multisampled).
 */
int
drv_xe_gfx_create_image(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	VkImageCreateInfo info;
	struct xe_gfx_image *image;
	uint64_t identity;
	int supported;
	int error;

	/* Decodes the create info behind the device and its presence marker. */
	kern_memset(&info, 0, sizeof(info));
	(void)drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u64(reader);
	i915_vkc_dec_VkImageCreateInfo(reader, &session->arena, &info);
	identity = drv_xe_gfx_create_tail(reader);
	if (reader->error != 0)
		return EINVAL;

	/*
	 * Decides whether the image has a layout the executor supports: an NV12
	 * picture is the video decoder's.  A layout record (an image placed in
	 * the layout of a shared picture) names only Intel's Tile4 of an
	 * optimal image: the decoder's NV12 picture, checked against its CbCr
	 * offset once it is laid out, or a four-byte RGB image with no variant,
	 * which must come out in Tile4 (drv_xe_gfx_image_tile4_colour()).  An
	 * optimal colour image of one level and one layer that no shader stores
	 * to is in Tile4 without a record; every other colour image is linear
	 * rows, which is what its export describes.
	 */
	if (info.format == VK_FORMAT_G8_B8R8_2PLANE_420_UNORM)
		supported = xe_gfx_video_image_supported(session, &info);
	else
		supported = xe_gfx_image_supported(&info);
	if (reader->layout_tiling != 0U) {
		if (info.tiling != VK_IMAGE_TILING_OPTIMAL ||
		    reader->layout_tiling != GPU_IMAGE_INTEL_TILE_4)
			supported = 0;
		if (info.format != VK_FORMAT_G8_B8R8_2PLANE_420_UNORM &&
		    (xe_gfx_placed_format(info.format) == 0 || reader->layout_parameter != 0U))
			supported = 0;
	}

	/* Refuses any other image by name, and allocates a supported one. */
	image = NULL;
	error = 0;
	if (supported == 0) {
		kern_logf("xe: vk: XXX vkCreateImage refused: type %u format %u %ux%ux%u levels %u layers %u samples %u\n",
			  (unsigned)info.imageType,
			  (unsigned)info.format,
			  info.extent.width,
			  info.extent.height,
			  info.extent.depth,
			  info.mipLevels,
			  info.arrayLayers,
			  (unsigned)info.samples);
		error = ENOTSUP;
	} else {
		image = kern_calloc(1U, sizeof(*image));
	}

	/* Lays the image out from its format, extent and levels; the check above makes the layout succeed. */
	if (image != NULL) {
		image->gen = session->vk->gen;
		image->format = info.format;
		image->width = info.extent.width;
		image->height = info.extent.height;
		image->usage = info.usage;
		image->levels = info.mipLevels;
		image->type = info.imageType;
		image->depth = info.extent.depth;
		image->layers = info.arrayLayers;
		image->samples = (uint32_t)info.samples;
		image->cube = 0U;
		image->linear = (info.tiling == VK_IMAGE_TILING_LINEAR) ? 1U : 0U;
		if ((info.flags & VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT) != 0U)
			image->cube = 1U;
		(void)drv_xe_gfx_image_layout(image);

		/* A layout record names the CbCr offset the picture has here, or the image is refused. */
		if (reader->layout_tiling != 0U &&
		    image->planar != 0U &&
		    (reader->layout_parameter & GPU_IMAGE_NV12_UV_OFFSET_MASK) != (uint32_t)(image->chroma_offset >> GPU_IMAGE_NV12_UV_OFFSET_SHIFT)) {
			kern_logf("xe: vk: XXX vkCreateImage refused: a layout record's CbCr offset %u x 64 is not the picture's %llu\n",
				  reader->layout_parameter & GPU_IMAGE_NV12_UV_OFFSET_MASK,
				  (unsigned long long)image->chroma_offset);
			kern_free(image);
			image = NULL;
			error = ENOTSUP;
		}

		/* A layout record names Tile4 for an RGB image, which is refused when it is not laid out in Tile4. */
		if (image != NULL && reader->layout_tiling != 0U && image->planar == 0U &&
		    drv_xe_gfx_image_tile4_colour(image) == 0) {
			kern_logf("xe: vk: XXX vkCreateImage refused: a layout record names Tile4 for a colour image that is not laid out in it (levels %u layers %u usage 0x%x)\n",
				  image->levels,
				  image->layers,
				  image->usage);
			kern_free(image);
			image = NULL;
			error = ENOTSUP;
		}
	}

	/* Publishes the image and answers; a refused or failed image is reported there. */
	drv_xe_gfx_create_reply(session, reply, XE_VK_OBJ_IMAGE, identity, image, error);

	/* Succeeded: the reply carries the result of the create. */
	return 0;
}

/*
 * Creates a VkImageView: vkCreateImageView, a generic create.
 *
 * The view keeps its type and its ranges of mip levels and of array
 * layers (VK_REMAINING_MIP_LEVELS and VK_REMAINING_ARRAY_LAYERS run to the
 * last one).  A view of an unknown image, or of levels or layers the image
 * does not have, fails.  The component swizzle becomes the surface state's
 * shader channel select.
 */
int
drv_xe_gfx_create_image_view(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	VkImageViewCreateInfo info;
	struct xe_gfx_view *view;
	struct xe_gfx_image *image;
	uint64_t identity;
	uint32_t base_level;
	uint32_t level_count;
	uint32_t base_layer;
	uint32_t layer_count;
	uint32_t slices;
	int error;

	/* Decodes the create info behind the device and its presence marker. */
	kern_memset(&info, 0, sizeof(info));
	(void)drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u64(reader);
	i915_vkc_dec_VkImageViewCreateInfo(reader, &session->arena, &info);
	identity = drv_xe_gfx_create_tail(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Resolves the image the view shows; the view of an unknown image fails. */
	view = NULL;
	error = 0;
	image = drv_xe_vk_object_lookup(session, XE_VK_OBJ_IMAGE, (uint64_t)(uintptr_t)info.image);
	if (image == NULL)
		error = EINVAL;

	/* Resolves the levels the view shows; the remaining levels run to the last one. */
	base_level = info.subresourceRange.baseMipLevel;
	level_count = info.subresourceRange.levelCount;
	if (image != NULL && level_count == VK_REMAINING_MIP_LEVELS && base_level < image->levels)
		level_count = image->levels - base_level;

	/* Refuses a first level the image does not have, an empty range and one past the last level. */
	if (image != NULL) {
		if (base_level >= image->levels) {
			error = EINVAL;
		} else if (level_count == 0U) {
			error = EINVAL;
		} else if (level_count > image->levels - base_level) {
			error = EINVAL;
		}
	}

	/* Resolves the layers the same way: a 2D view of a 3D image's slices is not implemented. */
	base_layer = info.subresourceRange.baseArrayLayer;
	layer_count = info.subresourceRange.layerCount;
	slices = 1U;
	if (image != NULL)
		slices = xe_gfx_one(image->layers);
	if (layer_count == VK_REMAINING_ARRAY_LAYERS && base_layer < slices)
		layer_count = slices - base_layer;
	if (image != NULL && error == 0) {
		if (base_layer >= slices || layer_count == 0U || layer_count > slices - base_layer) {
			error = EINVAL;
		} else if ((info.viewType == VK_IMAGE_VIEW_TYPE_CUBE || info.viewType == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY) &&
			   (layer_count % 6U) != 0U) {
			error = EINVAL;
		}
	}

	/* Says why the view of an existing image was refused, and allocates an accepted view. */
	if (image != NULL && error != 0) {
		kern_logf("xe: vk: vkCreateImageView refused: type %u levels %u count %u, layers %u count %u of an image of %u levels %u layers\n",
			  (unsigned)info.viewType,
			  info.subresourceRange.baseMipLevel,
			  info.subresourceRange.levelCount,
			  info.subresourceRange.baseArrayLayer,
			  info.subresourceRange.layerCount,
			  image->levels,
			  xe_gfx_one(image->layers));
	} else if (image != NULL) {
		view = kern_calloc(1U, sizeof(*view));
	}

	/* Records the image, the format and the levels the view was created with. */
	if (view != NULL) {
		view->image = image;
		view->format = info.format;
		view->base_level = base_level;
		view->level_count = level_count;
		view->view_type = info.viewType;
		view->base_layer = base_layer;
		view->layer_count = layer_count;
		view->channel_select = (xe_gfx_channel(info.components.r, 4U) << 25) |
		    (xe_gfx_channel(info.components.g, 5U) << 22) |
		    (xe_gfx_channel(info.components.b, 6U) << 19) |
		    (xe_gfx_channel(info.components.a, 7U) << 16);
		view->swizzle_set = 1U;
		if (image->planar != 0U && info.subresourceRange.aspectMask == VK_IMAGE_ASPECT_PLANE_0_BIT)
			view->plane = 1U;
		else if (image->planar != 0U && info.subresourceRange.aspectMask == VK_IMAGE_ASPECT_PLANE_1_BIT)
			view->plane = 2U;
		if (image->stencil != 0U && info.subresourceRange.aspectMask == VK_IMAGE_ASPECT_STENCIL_BIT)
			view->stencil = 1U;
	}

	/* Publishes the view and answers; a failed view is reported there. */
	drv_xe_gfx_create_reply(session, reply, XE_VK_OBJ_IMAGE_VIEW, identity, view, error);

	/* Succeeded: the reply carries the result of the create. */
	return 0;
}

/*
 * Creates a VkSampler: vkCreateSampler, a generic create.
 *
 * The sampler keeps what a texture read uses: the filters, the mipmap
 * mode, the LOD bias and range, the three address modes, the depth
 * comparison, the border colour, unnormalized coordinates and anisotropy.
 */
int
drv_xe_gfx_create_sampler(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	VkSamplerCreateInfo info;
	struct xe_gfx_sampler *sampler;
	uint64_t identity;

	/* Decodes the create info behind the device and its presence marker. */
	kern_memset(&info, 0, sizeof(info));
	(void)drv_i915_wire_read_u64(reader);
	(void)drv_i915_wire_read_u64(reader);
	i915_vkc_dec_VkSamplerCreateInfo(reader, &session->arena, &info);
	identity = drv_xe_gfx_create_tail(reader);
	if (reader->error != 0)
		return EINVAL;

	/* Allocates the sampler and keeps what a texture read uses. */
	sampler = kern_calloc(1U, sizeof(*sampler));
	if (sampler != NULL) {
		sampler->mag_filter = info.magFilter;
		sampler->min_filter = info.minFilter;
		sampler->address_u = info.addressModeU;
		sampler->address_v = info.addressModeV;
		sampler->mipmap_mode = info.mipmapMode;
		xe_gfx_float_bits(&sampler->lod_bias, &info.mipLodBias);
		xe_gfx_float_bits(&sampler->min_lod, &info.minLod);
		xe_gfx_float_bits(&sampler->max_lod, &info.maxLod);
		sampler->address_w = info.addressModeW;
		sampler->compare_enable = info.compareEnable;
		sampler->compare_op = info.compareOp;
		sampler->border_color = info.borderColor;
		sampler->unnormalized = info.unnormalizedCoordinates;
		sampler->anisotropy_enable = info.anisotropyEnable;
		xe_gfx_float_bits(&sampler->max_anisotropy, &info.maxAnisotropy);
	}

	/* Publishes the sampler and answers; a failed allocation is reported there. */
	drv_xe_gfx_create_reply(session, reply, XE_VK_OBJ_SAMPLER, identity, sampler, 0);

	/* Succeeded: the reply carries the result of the create. */
	return 0;
}

/*
 * Reports the layout of one subresource of an image:
 * vkGetImageSubresourceLayout.
 *
 * The command is [device][image][present][VkImageSubresource][present] and
 * the reply [present][VkSubresourceLayout].  A level starts at its place in
 * the mip layout of its array layer's slice and has the image's pitch; the
 * array and depth pitch are a slice.  An unknown image, level or layer
 * reports an empty layout.
 */
int
drv_xe_gfx_subresource_layout(
	struct xe_vk_session *session,
	struct i915_wire_reader *reader,
	struct i915_wire_writer *reply)
{
	VkImageSubresource subresource;
	VkSubresourceLayout layout;
	struct xe_gfx_image *image;
	uint64_t image_id;
	uint64_t present;
	uint32_t level_x;
	uint32_t level_y;
	uint32_t level_width;
	uint32_t level_height;
	uint32_t texel_bytes;
	uint32_t layers;

	/* Reads the image behind the device and resolves it. */
	(void)drv_i915_wire_read_u64(reader);
	image_id = drv_i915_wire_read_u64(reader);
	image = drv_xe_vk_object_lookup(session, XE_VK_OBJ_IMAGE, image_id);

	/* Decodes the subresource when it is present; an absent one is level 0. */
	kern_memset(&subresource, 0, sizeof(subresource));
	present = drv_i915_wire_read_u64(reader);
	if (present != 0U)
		i915_vkc_dec_VkImageSubresource(reader, &session->arena, &subresource);

	/* Skips the output's presence marker. */
	(void)drv_i915_wire_read_u64(reader);
	if (reader->error != 0)
		return EINVAL;

	/*
	 * Describes the level: its first texel in the mip layout, its rows at
	 * the image's pitch up to its last texel, and the whole image as the
	 * array and depth pitch.  A single-level image is its whole allocation,
	 * padding rows of a depth image included.  An NV12 picture describes
	 * the plane its aspect names.
	 */
	kern_memset(&layout, 0, sizeof(layout));
	layers = 0U;
	if (image != NULL)
		layers = xe_gfx_one(image->layers);
	if (image != NULL && image->planar != 0U) {
		xe_gfx_plane_layout(image, &subresource, &layout);
	} else if (image != NULL && subresource.mipLevel < image->levels && subresource.arrayLayer < layers) {
		xe_gfx_level_origin(image, subresource.mipLevel, &level_x, &level_y);
		level_width = xe_gfx_minify(image->width, subresource.mipLevel);
		level_height = xe_gfx_minify(image->height, subresource.mipLevel);
		texel_bytes = drv_xe_gfx_format_bytes(image->format);
		layout.offset = ((uint64_t)subresource.arrayLayer * image->slice_rows + level_y) * image->pitch +
		    (uint64_t)level_x * texel_bytes;
		layout.size = (uint64_t)(level_height - 1U) * image->pitch + (uint64_t)level_width * texel_bytes;
		if (image->levels == 1U && image->slice_rows == 0U)
			layout.size = image->bytes;
		layout.rowPitch = image->pitch;
		layout.arrayPitch = (uint64_t)image->slice_rows * image->pitch;
		layout.depthPitch = layout.arrayPitch;
		if (image->slice_rows == 0U) {
			layout.arrayPitch = image->bytes;
			layout.depthPitch = image->bytes;
		}
	}

	/* Writes the layout behind its presence marker. */
	drv_i915_wire_reply_u64(reply, 1U);
	i915_vkc_enc_VkSubresourceLayout(reply, &layout);

	/* Succeeded: the reply carries the layout. */
	return 0;
}

/*
 * Lays an image out from its format, width, height and levels: sets its
 * pitch and the bytes it occupies.
 *
 * A colour image of one level and one layer that is optimal and not stored
 * to is in Tile4 (drv_xe_gfx_tile4_colour_layout()): rows of whole 128-byte
 * tiles, whole 32-row tile rows.  Any other colour image is linear rows:
 * one level of one slice is unpadded rows of whole 32-bit words.  Several
 * levels take the 2D mip layout the hardware samples: level 0 at the top,
 * level 1 below it at the left edge, level 2 to the right of level 1 and every further level below the
 * one before, each level's extent rounded up to the level alignment (128
 * bytes across, 4 rows down); all levels share one pitch.
 *
 * Several slices (array layers, or a 3D image's depth, whose level n has
 * the depth halved n times) each take a whole mip layout, one below the
 * other, slice_rows apart: the layout's height rounded up to the vertical
 * alignment, which the surface state names as its QPitch.  A single slice
 * has slice_rows 0.
 *
 * A depth or stencil image is laid out in Tile4: rows of whole 128-byte
 * tiles, every slice whole 32-row tile rows; nothing reads a depth plane
 * texel by texel on the CPU.
 *
 * A multisampled image (2D, one level, one layer) is laid out in Tile64,
 * the only layout Xe2 multisamples (drv_xe_gfx_multisample_layout(),
 * vk-surface.c).
 * Returns EINVAL for an image the executor does not lay out.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/isl/isl.c
 * (isl_calc_phys_slice0_extent_sa_gfx4_2d,
 * isl_calc_array_pitch_el_rows_gfx4_2d), isl_gfx20.c
 * (isl_gfx20_filter_tiling), isl_emit_depth_stencil.c.
 */
int
drv_xe_gfx_image_layout(
	struct xe_gfx_image *image)
{
	uint32_t texel_bytes;
	uint32_t max_levels;
	uint32_t level;
	uint32_t level_width;
	uint32_t level_height;
	uint32_t top_width;
	uint32_t bottom_width;
	uint32_t left_height;
	uint32_t right_height;
	uint32_t layout_width;
	uint32_t layout_height;
	uint32_t slices;
	struct xe_tile4_layout tile4;
	int depth;
	int error;

	/* Refuses an empty image. */
	if (image->width == 0U || image->height == 0U)
		return EINVAL;

	/* An NV12 picture of the video decoder has its own layout. */
	if (image->format == VK_FORMAT_G8_B8R8_2PLANE_420_UNORM && image->levels == 1U) {
		xe_gfx_nv12_layout(image);
		return 0;
	}

	/* Refuses a format the executor does not lay out. */
	texel_bytes = drv_xe_gfx_format_bytes(image->format);
	if (texel_bytes == 0U)
		return EINVAL;

	/* Refuses no level, and more levels than halve the extent down to one texel. */
	max_levels = xe_gfx_image_max_levels(image->width, image->height, image->depth);
	if (image->type != VK_IMAGE_TYPE_3D)
		max_levels = xe_gfx_image_max_levels(image->width, image->height, 1U);
	if (image->levels == 0U || image->levels > max_levels)
		return EINVAL;

	/* A multisampled image has a Tile64 layout of its own. */
	if (image->samples > 1U) {
		error = drv_xe_gfx_multisample_layout(image, texel_bytes);
		if (error != 0)
			return error;

		/* Succeeded: the planes are whole Tile64 tiles. */
		return 0;
	}

	/* Counts the slices. */
	slices = drv_xe_gfx_image_slices(image, 0U);
	if (slices > XE_GFX_IMAGE_MAX_SLICES)
		return EINVAL;
	depth = xe_gfx_is_depth(image->format);
	image->slice_rows = 0U;
	image->stencil = 0U;
	image->sample_width = image->width;
	image->sample_height = image->height;

	/* A format with stencil: its planes (the depth's, then the stencil's). */
	if (image->format == VK_FORMAT_D32_SFLOAT_S8_UINT || image->format == VK_FORMAT_S8_UINT) {
		if (image->levels != 1U)
			return EINVAL;
		xe_gfx_stencil_layout(image, slices);
		return 0;
	}

	/* A depth image: whole Tile4 tiles, each slice whole tile rows. */
	if (depth != 0) {
		if (image->levels != 1U)
			return EINVAL;
		image->pitch = xe_gfx_tile4_pitch(image->width * texel_bytes);
		image->bytes = (uint64_t)image->pitch * xe_gfx_tile4_rows(image->height) * slices;
		if (slices > 1U)
			image->slice_rows = xe_gfx_tile4_rows(image->height);
		return 0;
	}

	/* A colour image of one level and one layer in Tile4: whole tiles, whole tile rows. */
	if (drv_xe_gfx_image_tile4_colour(image) != 0) {
		error = drv_xe_gfx_tile4_colour_layout(texel_bytes, image->width, image->height, 1U, 1U, &tile4);
		if (error != 0)
			return error;
		image->pitch = tile4.pitch;
		image->bytes = tile4.bytes;
		return 0;
	}

	/* One level of one slice is linear rows of whole texels. */
	if (image->levels == 1U && slices == 1U) {
		image->pitch = xe_gfx_row_pitch(image->width, texel_bytes);
		image->bytes = (uint64_t)image->pitch * image->height;
		return 0;
	}

	/* One level of several slices is the level itself, its rows rounded up to the alignment. */
	if (image->levels == 1U) {
		image->pitch = xe_gfx_row_pitch(image->width, texel_bytes);
		image->slice_rows = xe_gfx_level_align_y(image->height);
		image->bytes = (uint64_t)image->pitch * image->slice_rows * slices;
		return 0;
	}

	/*
	 * Measures the two columns of the layout: level 0 spans the top; level
	 * 1 starts the left column below it, level 2 the right column, and every
	 * further level extends the right column downwards.
	 */
	top_width = 0U;
	bottom_width = 0U;
	left_height = 0U;
	right_height = 0U;
	for (level = 0U; level < image->levels; level++) {
		level_width = xe_gfx_level_align_x(image, xe_gfx_minify(image->width, level));
		level_height = xe_gfx_level_align_y(xe_gfx_minify(image->height, level));
		if (level == 0U) {
			/* Level 0 is above both columns. */
			top_width = level_width;
			left_height = level_height;
			right_height = level_height;
		} else if (level == 1U) {
			/* Level 1 heads the left column. */
			bottom_width = level_width;
			left_height += level_height;
		} else if (level == 2U) {
			/* Level 2 heads the right column, beside level 1. */
			bottom_width += level_width;
			right_height += level_height;
		} else {
			/* Every further level goes below the one before, in the right column. */
			right_height += level_height;
		}
	}

	/* The layout is as wide as its wider part and as tall as its taller column. */
	layout_width = top_width;
	if (bottom_width > layout_width)
		layout_width = bottom_width;
	layout_height = left_height;
	if (right_height > layout_height)
		layout_height = right_height;

	/* Every level shares the layout's pitch; several slices each take a whole layout. */
	image->pitch = xe_gfx_row_pitch(layout_width, texel_bytes);
	image->bytes = (uint64_t)image->pitch * layout_height;
	if (slices > 1U) {
		image->slice_rows = xe_gfx_level_align_y(layout_height);
		image->bytes = (uint64_t)image->pitch * image->slice_rows * slices;
	}

	/* Succeeded: the image has its pitch and its size. */
	return 0;
}

/* Describes one mip level of an image's first slice: drv_xe_gfx_image_slice() of slice 0. */
int
drv_xe_gfx_image_level(
	const struct xe_gfx_image *image,
	uint32_t level,
	struct xe_gfx_surface *surface)
{
	int error;

	/* Succeeded or not as the first slice is. */
	error = drv_xe_gfx_image_slice(image, level, 0U, surface);
	return error;
}

/*
 * Reports how many slices one level of an image has: a 3D image's depth
 * halved `level` times, or the array layers.
 */
uint32_t
drv_xe_gfx_image_slices(
	const struct xe_gfx_image *image,
	uint32_t level)
{
	/* A 3D image's depth shrinks with the level. */
	if (image->type == VK_IMAGE_TYPE_3D)
		return xe_gfx_minify(xe_gfx_one(image->depth), level);

	/* Succeeded: the layers of any other image. */
	return xe_gfx_one(image->layers);
}

/*
 * Describes one mip level of one slice (an array layer, or a depth of a 3D
 * image) as the surface it is: its first texel, its extent and the
 * image's pitch, in the image's format, in linear rows or in Tile4.  A
 * multisampled image's one level and layer is its Tile64 surface of its
 * samples (its depth or stencil samples interleaved).
 *
 * Returns EINVAL for a level or a slice the image does not have, or an
 * image that is not bound to storage.
 */
int
drv_xe_gfx_image_slice(
	const struct xe_gfx_image *image,
	uint32_t level,
	uint32_t slice,
	struct xe_gfx_surface *surface)
{
	uint32_t level_x;
	uint32_t level_y;
	uint32_t slices;
	uint64_t offset;

	/* Refuses NV12 in generic image operations; the copies describe its planes themselves. */
	if (image->planar != 0U)
		return EINVAL;

	/* Refuses a level or a slice the image does not have. */
	if (level >= image->levels)
		return EINVAL;
	slices = drv_xe_gfx_image_slices(image, level);
	if (slice >= slices)
		return EINVAL;

	/* Finds the level's first texel in the slice's mip layout. */
	xe_gfx_level_origin(image, level, &level_x, &level_y);
	offset = ((uint64_t)slice * image->slice_rows + level_y) * image->pitch +
	    (uint64_t)level_x * drv_xe_gfx_format_bytes(image->format);

	/* Takes the level's address, its extent, the shared pitch and the format. */
	surface->va = drv_xe_gfx_memory_va(image->memory, image->offset + offset);
	surface->width = xe_gfx_minify(image->width, level);
	surface->height = xe_gfx_minify(image->height, level);
	surface->pitch = image->pitch;
	surface->format = image->format;
	surface->tiled = XE_GFX_SURFACE_LINEAR;
	surface->samples = 1U;
	surface->gen = image->gen;
	surface->memory = image->memory;
	if (image->samples > 1U) {
		surface->tiled = XE_GFX_SURFACE_TILE64;
		surface->samples = image->samples;
	} else if (drv_xe_gfx_image_tile4_colour(image) != 0) {
		surface->tiled = XE_GFX_SURFACE_TILE4;
	}

	/* Refuses an image that is not bound to storage. */
	if (surface->va == 0U)
		return EINVAL;

	/* Succeeded: the surface describes the level. */
	return 0;
}

/*
 * Describes a view bound as a storage image the way a shader whose storage
 * images were lowered to buffers reads it (spirv-lower-image.inc): the
 * address of the first texel of the view's level in its first layer (a 3D
 * image's first slice), the bytes from there to the image's end, and the
 * shape -- the level's width and height, its slices (a 3D image's depth at
 * the level, or the view's layers), and the 32-bit words from row to row
 * and from slice to slice.
 *
 * Every colour image here is linear: a level's rows are the image's pitch
 * apart in every slice, and the slices (array layers, or a 3D image's
 * depths at any level) slice_rows rows apart (drv_xe_gfx_image_layout()).
 * Returns EINVAL for an image that is multisampled, depth or stencil, of a format
 * the executor does not lay out, or not bound to memory.
 */
int
drv_xe_gfx_storage_view(
	const struct xe_gfx_view *view,
	uint64_t *va,
	uint64_t *range,
	uint32_t shape[8])
{
	const struct xe_gfx_image *image;
	struct xe_gfx_surface surface;
	uint64_t first;
	uint32_t slices;
	uint32_t index;
	int error;

	/* Refuses a view of no image, and a multisampled, depth or stencil image, which are not linear. */
	if (view == NULL || view->image == NULL)
		return EINVAL;
	image = view->image;
	if (image->samples > 1U)
		return EINVAL;
	if (xe_gfx_is_depth(image->format) != 0)
		return EINVAL;

	/* Refuses an image in Tile4, which no shader reads as rows (a storage image is laid out in rows). */
	if (drv_xe_gfx_image_tile4_colour(image) != 0)
		return EINVAL;

	/* The level's first texel, in the view's first layer (a 3D image's first slice). */
	first = 0U;
	if (image->type != VK_IMAGE_TYPE_3D)
		first = view->base_layer;
	error = drv_xe_gfx_image_slice(image, view->base_level, (uint32_t)first, &surface);
	if (error != 0)
		return error;

	/* The slices the view shows: a 3D image's depth at the level, or the view's layers. */
	slices = xe_gfx_one(view->layer_count);
	if (image->type == VK_IMAGE_TYPE_3D)
		slices = drv_xe_gfx_image_slices(image, view->base_level);

	/* The bytes from the first texel to the image's end. */
	*va = surface.va;
	*range = image->bytes - (surface.va - drv_xe_gfx_memory_va(image->memory, image->offset));

	/* The shape, in texels and 32-bit words. */
	for (index = 0U; index < 8U; index++)
		shape[index] = 0U;
	shape[DRV_GPU_SPIRV_IMAGE_INFO_WIDTH] = surface.width;
	shape[DRV_GPU_SPIRV_IMAGE_INFO_HEIGHT] = surface.height;
	shape[DRV_GPU_SPIRV_IMAGE_INFO_SLICES] = slices;
	shape[DRV_GPU_SPIRV_IMAGE_INFO_ROW_WORDS] = image->pitch / 4U;
	shape[DRV_GPU_SPIRV_IMAGE_INFO_SLICE_WORDS] = (uint32_t)(((uint64_t)image->slice_rows * image->pitch) / 4U);

	/* Succeeded: the view is described. */
	return 0;
}

/*
 * Reports the shader channel select of one VkComponentSwizzle: SCS_ZERO 0,
 * SCS_ONE 1, SCS_RED to SCS_ALPHA 4 to 7; IDENTITY (and an unknown value)
 * is the component's own channel, `identity`.
 */
static uint32_t
xe_gfx_channel(
	uint32_t swizzle,
	uint32_t identity)
{
	/* Picks the channel the swizzle names. */
	switch (swizzle) {
	case VK_COMPONENT_SWIZZLE_ZERO:
		return 0U;
	case VK_COMPONENT_SWIZZLE_ONE:
		return 1U;
	case VK_COMPONENT_SWIZZLE_R:
		return 4U;
	case VK_COMPONENT_SWIZZLE_G:
		return 5U;
	case VK_COMPONENT_SWIZZLE_B:
		return 6U;
	case VK_COMPONENT_SWIZZLE_A:
		return 7U;
	default:
		/* The component's own channel. */
		return identity;
	}
}

/*
 * Lays out an image with stencil, one level: for D32_SFLOAT_S8_UINT the
 * depth plane as a D32 image's (Tile4), then on the next page the stencil
 * plane of bytes, also in Tile4, each slice a whole number of tile rows;
 * for S8_UINT the stencil plane alone.
 *
 * Values referenced: Mesa 25.0.7 src/intel/isl/isl_gfx20.c
 * (isl_gfx20_filter_tiling: depth and stencil in Tile4 or Tile64).
 */
static void
xe_gfx_stencil_layout(
	struct xe_gfx_image *image,
	uint32_t slices)
{
	uint64_t depth_bytes;

	/* The depth plane, as a D32 image lays it out. */
	depth_bytes = 0U;
	image->pitch = xe_gfx_tile4_pitch(image->width);
	if (image->format == VK_FORMAT_D32_SFLOAT_S8_UINT) {
		image->pitch = xe_gfx_tile4_pitch(image->width * 4U);
		depth_bytes = (uint64_t)image->pitch * xe_gfx_tile4_rows(image->height) * slices;
		if (slices > 1U)
			image->slice_rows = xe_gfx_tile4_rows(image->height);
	}

	/* The stencil plane, page aligned after it. */
	image->stencil = 1U;
	image->stencil_offset = (depth_bytes + 4095U) & ~(uint64_t)4095U;
	image->stencil_pitch = xe_gfx_tile4_pitch(image->width);
	image->stencil_slice_rows = xe_gfx_tile4_rows(image->height);
	image->bytes = image->stencil_offset + (uint64_t)image->stencil_pitch * image->stencil_slice_rows * slices;

	/* A stencil-only image's slices are the stencil plane's. */
	if (image->format == VK_FORMAT_S8_UINT && slices > 1U)
		image->slice_rows = image->stencil_slice_rows;
}

/* Reports the pitch of rows of `row_bytes` in Tile4: whole 128-byte tiles. */
static uint32_t
xe_gfx_tile4_pitch(
	uint32_t row_bytes)
{
	return (row_bytes + XE_GFX_TILE4_BYTES - 1U) & ~(XE_GFX_TILE4_BYTES - 1U);
}

/* Reports `rows` rounded up to whole Tile4 tile rows. */
static uint32_t
xe_gfx_tile4_rows(
	uint32_t rows)
{
	return (rows + XE_GFX_TILE4_ROWS - 1U) & ~(XE_GFX_TILE4_ROWS - 1U);
}

/* Reports the bytes to a row of `width` texels, rounded up to whole 32-bit words. */
static uint32_t
xe_gfx_row_pitch(
	uint32_t width,
	uint32_t texel_bytes)
{
	/* A 1- or 2-byte format's rows start on a word, as a 4-byte one's do. */
	return (width * texel_bytes + 3U) & ~3U;
}

/* Reports the bytes to a texel of a format the executor lays out; 0 for any other. */
uint32_t
drv_xe_gfx_format_bytes(
	uint32_t format)
{
	/* Only these formats are laid out. */
	switch (format) {
	case VK_FORMAT_R8_UNORM:
	case VK_FORMAT_R8_SNORM:
	case VK_FORMAT_R8_UINT:
	case VK_FORMAT_R8_SINT:
		/* A one-byte texel. */
		return 1U;
	case VK_FORMAT_R8G8_UNORM:
	case VK_FORMAT_R8G8_SNORM:
	case VK_FORMAT_R8G8_UINT:
	case VK_FORMAT_R8G8_SINT:
	case VK_FORMAT_R16_UNORM:
	case VK_FORMAT_R16_SNORM:
	case VK_FORMAT_R16_UINT:
	case VK_FORMAT_R16_SINT:
	case VK_FORMAT_R16_SFLOAT:
		/* A two-byte colour texel. */
		return 2U;
	case VK_FORMAT_R16G16B16A16_SFLOAT:
	case VK_FORMAT_R16G16B16A16_UNORM:
	case VK_FORMAT_R16G16B16A16_SNORM:
	case VK_FORMAT_R16G16B16A16_UINT:
	case VK_FORMAT_R16G16B16A16_SINT:
	case VK_FORMAT_R32G32_SFLOAT:
	case VK_FORMAT_R32G32_UINT:
	case VK_FORMAT_R32G32_SINT:
		/* Four 16-bit or two 32-bit components. */
		return 8U;
	case VK_FORMAT_R32G32B32A32_SFLOAT:
	case VK_FORMAT_R32G32B32A32_UINT:
	case VK_FORMAT_R32G32B32A32_SINT:
		/* Four 32-bit components. */
		return 16U;
	case VK_FORMAT_R8G8B8A8_SNORM:
	case VK_FORMAT_R16G16_UNORM:
	case VK_FORMAT_R16G16_SNORM:
	case VK_FORMAT_R16G16_UINT:
	case VK_FORMAT_R16G16_SINT:
	case VK_FORMAT_R16G16_SFLOAT:
	case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
	case VK_FORMAT_A2B10G10R10_UINT_PACK32:
	case VK_FORMAT_E5B9G9R9_UFLOAT_PACK32:
		/* A four-byte texel of the formats a GL ES 3.0 device needs. */
		return 4U;
	case VK_FORMAT_B10G11R11_UFLOAT_PACK32:
	case VK_FORMAT_R8G8B8A8_UNORM:
	case VK_FORMAT_B8G8R8A8_UNORM:
	case VK_FORMAT_R8G8B8A8_SRGB:
	case VK_FORMAT_B8G8R8A8_SRGB:
	case VK_FORMAT_R8G8B8A8_UINT:
	case VK_FORMAT_R8G8B8A8_SINT:
	case VK_FORMAT_R32_SFLOAT:
	case VK_FORMAT_R32_UINT:
	case VK_FORMAT_R32_SINT:
	case VK_FORMAT_D32_SFLOAT:
		/* A four-byte texel. */
		return 4U;
	case VK_FORMAT_D16_UNORM:
		/* A two-byte depth texel. */
		return 2U;
	case VK_FORMAT_D32_SFLOAT_S8_UINT:
		/* The depth plane's four-byte texel (the stencil plane has its own bytes). */
		return 4U;
	case VK_FORMAT_S8_UINT:
		/* A stencil byte. */
		return 1U;
	default:
		/* Not a format the executor lays out. */
		return 0U;
	}
}

/*
 * Gives the VkFormat a view's surfaces are described in: the
 * view's own, reinterpreting the image's texels (VK_IMAGE_CREATE_MUTABLE_
 * FORMAT_BIT, e.g. an UNORM image drawn as SRGB), when both are colour
 * formats the executor lays out with texels of the same size; otherwise the
 * image's.  A depth or stencil view, a format of no known size and a view
 * of another texel size keep the image's format.
 */
uint32_t
drv_xe_gfx_view_format(
	const struct xe_gfx_view *view)
{
	uint32_t image_bytes;
	uint32_t view_bytes;
	int depth;

	/* A plane of an NV12 image is viewed in the view's own format. */
	if (view->plane != 0U)
		return view->format;

	/* The image's own format, or no other given. */
	if (view->format == view->image->format || view->format == VK_FORMAT_UNDEFINED)
		return view->image->format;

	/* Not a depth or stencil image or view. */
	depth = xe_gfx_depth_format(view->format) || xe_gfx_depth_format(view->image->format);
	if (depth)
		return view->image->format;

	/* Texels of the same, known size. */
	image_bytes = drv_xe_gfx_format_bytes(view->image->format);
	view_bytes = drv_xe_gfx_format_bytes(view->format);
	if (view_bytes == 0U || view_bytes != image_bytes)
		return view->image->format;

	/* Succeeded: the view's format. */
	return view->format;
}

/* Tells whether a VkFormat is one of the depth and stencil formats the executor lays out. */
static int
xe_gfx_depth_format(
	uint32_t format)
{
	/* The four. */
	switch (format) {
	case VK_FORMAT_D16_UNORM:
	case VK_FORMAT_D32_SFLOAT:
	case VK_FORMAT_D32_SFLOAT_S8_UINT:
	case VK_FORMAT_S8_UINT:
		return 1;
	default:
		/* Succeeded: a colour format. */
		return 0;
	}
}

/*
 * Tells whether a VkFormat is one of the four-byte RGB formats the node
 * shares in Tile4 (image-layout.h): red, green, blue, alpha or blue, green,
 * red, alpha in memory, as unorm or sRGB.
 */
static int
xe_gfx_placed_format(
	uint32_t format)
{
	/* The four. */
	switch (format) {
	case VK_FORMAT_R8G8B8A8_UNORM:
	case VK_FORMAT_R8G8B8A8_SRGB:
	case VK_FORMAT_B8G8R8A8_UNORM:
	case VK_FORMAT_B8G8R8A8_SRGB:
		return 1;
	default:
		/* Succeeded: another format. */
		return 0;
	}
}

/* Decides whether an image has the one layout the executor supports. */
static int
xe_gfx_image_supported(
	const VkImageCreateInfo *info)
{
	uint32_t texel_bytes;
	uint32_t max_levels;
	int depth;

	/* Only a 1D, 2D or 3D image. */
	if (info->imageType != VK_IMAGE_TYPE_1D && info->imageType != VK_IMAGE_TYPE_2D && info->imageType != VK_IMAGE_TYPE_3D)
		return 0;

	/*
	 * One sample; or two or four for a 2D image of one level and one
	 * layer that is not stored to, nor cube compatible (Tile64 holds the
	 * samples).
	 */
	if (info->samples != VK_SAMPLE_COUNT_1_BIT &&
	    info->samples != VK_SAMPLE_COUNT_2_BIT &&
	    info->samples != VK_SAMPLE_COUNT_4_BIT)
		return 0;
	if (info->samples != VK_SAMPLE_COUNT_1_BIT &&
	    (info->imageType != VK_IMAGE_TYPE_2D || info->mipLevels != 1U || info->arrayLayers != 1U ||
	     (info->usage & VK_IMAGE_USAGE_STORAGE_BIT) != 0U || (info->flags & VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT) != 0U))
		return 0;

	/* Refuses an empty image. */
	if (info->extent.width == 0U || info->extent.height == 0U || info->extent.depth == 0U || info->arrayLayers == 0U)
		return 0;

	/* A 1D image is one texel high, only a 3D image is deeper than one, and a 3D image has one layer. */
	if (info->imageType == VK_IMAGE_TYPE_1D && info->extent.height != 1U)
		return 0;
	if (info->imageType != VK_IMAGE_TYPE_3D && info->extent.depth != 1U)
		return 0;
	if (info->imageType == VK_IMAGE_TYPE_3D && info->arrayLayers != 1U)
		return 0;

	/* Refuses more slices than the surface state names. */
	if (info->extent.depth > XE_GFX_IMAGE_MAX_SLICES || info->arrayLayers > XE_GFX_IMAGE_MAX_SLICES)
		return 0;

	/* A cube compatible image is square and 2D, with whole cubes of layers. */
	if ((info->flags & VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT) != 0U &&
	    (info->imageType != VK_IMAGE_TYPE_2D || info->extent.width != info->extent.height || (info->arrayLayers % 6U) != 0U))
		return 0;

	/* Refuses an image wider or taller than the executor lays out. */
	if (info->extent.width > XE_GFX_IMAGE_MAX_EXTENT || info->extent.height > XE_GFX_IMAGE_MAX_EXTENT)
		return 0;

	/* Only a format the executor lays out; a multisampled one in Tile64, whose texels are 1 to 16 bytes, a power of two. */
	texel_bytes = drv_xe_gfx_format_bytes(info->format);
	if (texel_bytes == 0U)
		return 0;
	if (info->samples != VK_SAMPLE_COUNT_1_BIT && (texel_bytes > 16U || (texel_bytes & (texel_bytes - 1U)) != 0U))
		return 0;

	/* Only levels down to one texel. */
	max_levels = xe_gfx_image_max_levels(info->extent.width, info->extent.height, info->extent.depth);
	if (info->mipLevels == 0U || info->mipLevels > max_levels)
		return 0;

	/* Only one level of a 2D depth image. */
	depth = xe_gfx_is_depth(info->format);
	if (depth != 0 && (info->mipLevels != 1U || info->imageType != VK_IMAGE_TYPE_2D))
		return 0;

	/* Succeeded: the image has the supported layout. */
	return 1;
}

/* Reports how many mip levels an extent has down to one texel, the largest side halving each time. */
static uint32_t
xe_gfx_image_max_levels(
	uint32_t width,
	uint32_t height,
	uint32_t depth)
{
	uint32_t largest;
	uint32_t levels;

	/* Halves the largest side until it is one texel, counting the levels. */
	largest = width;
	if (height > largest)
		largest = height;
	if (depth > largest)
		largest = depth;
	levels = 1U;
	while (largest > 1U && levels < XE_GFX_IMAGE_MAX_LEVELS) {
		largest >>= 1;
		levels++;
	}

	/* Succeeded: the number of levels. */
	return levels;
}

/* Decides whether a format is a depth or stencil format the executor lays out in Tile4. */
static int
xe_gfx_is_depth(
	uint32_t format)
{
	/* D32_SFLOAT and D16_UNORM, and the stencil formats D32_SFLOAT_S8_UINT and S8_UINT. */
	if (format == VK_FORMAT_D32_SFLOAT || format == VK_FORMAT_D16_UNORM ||
	    format == VK_FORMAT_D32_SFLOAT_S8_UINT || format == VK_FORMAT_S8_UINT)
		return 1;

	/* Succeeded: any other format is a colour one. */
	return 0;
}

/*
 * Reports the 32-bit word a clear writes over a depth image's bytes for a
 * depth value (float bits): the float itself for D32_SFLOAT, the 16-bit
 * unorm value in both halves for D16_UNORM (the value times 65536, clamped
 * to 65535: 1.0 and 0.0 are exact).
 */
uint32_t
drv_xe_gfx_depth_clear_word(
	uint32_t format,
	uint32_t depth)
{
	uint32_t unorm;

	/* A D32 image holds the float. */
	if (format != VK_FORMAT_D16_UNORM)
		return depth;

	/* A D16 image holds two unorm values to the word. */
	unorm = (uint32_t)drv_xe_float_to_fixed(depth, 16U, 0, 65535);
	return unorm | (unorm << 16);
}

/*
 * Packs the red, green and blue of four clear words (float bits) into an
 * E5B9G9R9 word: each clamped to [0, 65408], the shared exponent the
 * largest one's, each mantissa the value's 9 bits below it (rounded down).
 * Integer arithmetic only.
 *
 * Procedure referenced: the Vulkan specification, 1.3 section "Shared
 * Exponent Color Conversion".
 */
uint32_t
drv_xe_gfx_rgb9e5(
	const uint32_t words[4])
{
	uint32_t channels[3];
	uint32_t largest;
	uint32_t exponent;
	uint32_t shared;
	uint32_t mantissa;
	uint32_t packed;
	uint32_t index;

	/* Each channel's bits, clamped: negative and NaN to zero, past 65408 (0x477f8000) to it. */
	largest = 0U;
	for (index = 0U; index < 3U; index++) {
		channels[index] = words[index];
		if ((channels[index] & 0x80000000U) != 0U || channels[index] > 0x7f800000U)
			channels[index] = 0U;
		if (channels[index] > 0x477f8000U)
			channels[index] = 0x477f8000U;
		if (channels[index] > largest)
			largest = channels[index];
	}

	/* The shared exponent: the largest one's, biased by 15, at least -16 + 1 (a value of 0 shares the smallest). */
	exponent = largest >> 23;
	shared = 0U;
	if (exponent > 127U - 16U)
		shared = exponent - (127U - 16U);

	/* Each mantissa: the value as a 9-bit fraction of 2^(shared - 15 + 1), the implicit one included. */
	packed = shared << 27;
	for (index = 0U; index < 3U; index++) {
		exponent = channels[index] >> 23;
		mantissa = 0U;
		if (exponent != 0U && exponent + 8U + 16U >= 127U + shared) {
			mantissa = ((channels[index] & 0x7fffffU) | 0x800000U) >> (15U + (127U + shared - 16U) - exponent);
		}
		packed |= (mantissa & 0x1ffU) << (9U * index);
	}

	/* Succeeded: the packed word. */
	return packed;
}

/* Reports a count that may be left zero (an image or a view filled by hand) as at least one. */
static uint32_t
xe_gfx_one(
	uint32_t count)
{
	/* Zero reads as one. */
	if (count == 0U)
		return 1U;

	/* Succeeded: the count itself. */
	return count;
}

/* Reports the extent of a level: the level-0 extent halved `level` times, at least one texel. */
static uint32_t
xe_gfx_minify(
	uint32_t extent,
	uint32_t level)
{
	uint32_t minified;

	/* A level past the bits of the extent is one texel. */
	if (level >= 32U)
		return 1U;

	/* Halves the extent once for each level, stopping at one texel. */
	minified = extent >> level;
	if (minified == 0U)
		minified = 1U;

	/* Succeeded: the extent of the level. */
	return minified;
}

/*
 * Rounds a level's width up to the horizontal alignment: 128 bytes of the
 * image's texels.
 */
static uint32_t
xe_gfx_level_align_x(
	const struct xe_gfx_image *image,
	uint32_t extent)
{
	uint32_t texels;

	/* The texels of 128 bytes; every format laid out has a power-of-two texel. */
	texels = XE_GFX_IMAGE_ALIGN_BYTES / drv_xe_gfx_format_bytes(image->format);

	/* Succeeded: the width in whole alignment units. */
	return (extent + texels - 1U) & ~(texels - 1U);
}

/* Rounds a level's height up to the vertical alignment. */
static uint32_t
xe_gfx_level_align_y(
	uint32_t extent)
{
	/* Succeeded: the height in whole alignment units. */
	return (extent + XE_GFX_IMAGE_ALIGN_ROWS - 1U) & ~(XE_GFX_IMAGE_ALIGN_ROWS - 1U);
}

/*
 * Finds where a level starts in the 2D mip layout, in texels across and
 * rows down: below level 0 for level 1, and from level 2 on to the right
 * of level 1, below the levels between.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/isl/isl.c
 * (get_image_offset_sa_gfx4_2d).
 */
static void
xe_gfx_level_origin(
	const struct xe_gfx_image *image,
	uint32_t level,
	uint32_t *x,
	uint32_t *y)
{
	uint32_t before;

	/* Moves past every level before this one: level 1 moves right, every other level down. */
	*x = 0U;
	*y = 0U;
	for (before = 0U; before < level; before++) {
		if (before == 1U) {
			*x += xe_gfx_level_align_x(image, xe_gfx_minify(image->width, before));
		} else {
			*y += xe_gfx_level_align_y(xe_gfx_minify(image->height, before));
		}
	}
}

/* Copies a float as its 32 bits; no floating-point register is involved. */
static void
xe_gfx_float_bits(
	uint32_t *destination,
	const float *source)
{
	/* The bytes of the float are its bit pattern. */
	kern_memcpy(destination, source, sizeof(*destination));
}

/*
 * Decides whether an NV12 image is a picture the video decoder or encoder
 * takes: only on a device that offers video, 2D, one level, one layer, one
 * sample, optimal (Tile4) or linear, no create flags but the ones that let
 * the planes be viewed in their own formats, at most 4096 a side; an
 * optimal one used as decode output, encode input, reference pictures, a
 * transfer's source or destination or sampled, a linear one for staging,
 * storage or sampling.
 */
static int
xe_gfx_video_image_supported(
	const struct xe_vk_session *session,
	const VkImageCreateInfo *info)
{
	uint32_t video_usage;

	/* Only a device that offers video has NV12 images. */
	if (!session->vk->video)
		return 0;

	/* One 2D picture of one sample in Tile4 or linear, whose planes may be viewed in their own formats. */
	if (info->imageType != VK_IMAGE_TYPE_2D ||
	    (info->tiling != VK_IMAGE_TILING_OPTIMAL && info->tiling != VK_IMAGE_TILING_LINEAR))
		return 0;
	if (info->mipLevels != 1U || info->arrayLayers != 1U || info->samples != VK_SAMPLE_COUNT_1_BIT)
		return 0;
	if ((info->flags & ~(uint32_t)(VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT)) != 0U)
		return 0;

	/* Not empty, and not larger than the decoder takes. */
	if (info->extent.width == 0U || info->extent.height == 0U || info->extent.depth != 1U)
		return 0;
	if (info->extent.width > XE_GFX_VIDEO_MAX_EXTENT || info->extent.height > XE_GFX_VIDEO_MAX_EXTENT)
		return 0;

	/* The uses each tiling has. */
	if (info->tiling == VK_IMAGE_TILING_LINEAR) {
		video_usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
			      VK_IMAGE_USAGE_TRANSFER_DST_BIT |
			      VK_IMAGE_USAGE_STORAGE_BIT |
			      VK_IMAGE_USAGE_SAMPLED_BIT;
	} else {
		video_usage = VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR |
			      VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR |
			      VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR |
			      VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR |
			      VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
			      VK_IMAGE_USAGE_TRANSFER_DST_BIT |
			      VK_IMAGE_USAGE_SAMPLED_BIT;
	}
	if (info->usage == 0U || (info->usage & ~video_usage) != 0U)
		return 0;

	/* Succeeded: the decoder takes the picture. */
	return 1;
}

/*
 * Lays an NV12 picture out as the decoder and the node's layouts name it
 * (image-layout.h): its extent in whole macroblocks; linear rows of a
 * 64-byte pitch with the CbCr plane right after the Y rows, or Tile4 with
 * a pitch of whole tiles and both planes in whole tile rows; whole pages.
 */
static void
xe_gfx_nv12_layout(
	struct xe_gfx_image *image)
{
	uint32_t width;
	uint32_t height;
	uint32_t chroma_height;
	uint64_t bytes;

	/* The extent in whole macroblocks. */
	width = (uint32_t)xe_image_align(image->width, XE_IMAGE_VIDEO_MB);
	height = (uint32_t)xe_image_align(image->height, XE_IMAGE_VIDEO_MB);

	if (image->linear != 0U) {
		/* Rows of a 64-byte pitch, the CbCr rows right after the Y rows. */
		image->pitch = (uint32_t)xe_image_align(width, 64U);
		image->chroma_rows = height;
		image->chroma_offset = (uint64_t)image->pitch * image->chroma_rows;
		chroma_height = height / 2U;
	} else {
		/* The Y plane: whole tiles across, whole tile rows down; the CbCr plane below it in whole tile rows. */
		image->pitch = (uint32_t)xe_image_align(width, XE_GFX_TILE4_BYTES);
		image->chroma_rows = (uint32_t)xe_image_align(height, XE_GFX_TILE4_ROWS);
		image->chroma_offset = (uint64_t)image->pitch * image->chroma_rows;
		chroma_height = (uint32_t)xe_image_align(height / 2U, XE_GFX_TILE4_ROWS);
	}
	bytes = image->chroma_offset + (uint64_t)image->pitch * chroma_height;
	image->bytes = xe_image_align(bytes, XE_GFX_PAGE_BYTES);
	image->planar = 1U;
	image->slice_rows = 0U;
	image->stencil = 0U;
	image->sample_width = image->width;
	image->sample_height = image->height;
}

/*
 * Describes one plane of an NV12 picture (a private promise of zedBSD):
 * VK_IMAGE_ASPECT_PLANE_0_BIT the Y plane, VK_IMAGE_ASPECT_PLANE_1_BIT
 * the CbCr plane, each at the image's pitch (in Tile4 for an optimal
 * picture); the whole image is the array and depth pitch.  Another aspect,
 * level or layer is an empty layout.
 */
static void
xe_gfx_plane_layout(
	const struct xe_gfx_image *image,
	const VkImageSubresource *subresource,
	VkSubresourceLayout *layout)
{
	/* Only the one level and layer. */
	if (subresource->mipLevel != 0U || subresource->arrayLayer != 0U)
		return;

	/* The plane the aspect names. */
	if (subresource->aspectMask == VK_IMAGE_ASPECT_PLANE_0_BIT) {
		layout->offset = 0U;
		layout->size = image->chroma_offset;
	} else if (subresource->aspectMask == VK_IMAGE_ASPECT_PLANE_1_BIT) {
		layout->offset = image->chroma_offset;
		layout->size = image->bytes - image->chroma_offset;
	} else {
		return;
	}

	/* Both planes have the image's pitch; the image is one slice. */
	layout->rowPitch = image->pitch;
	layout->arrayPitch = image->bytes;
	layout->depthPitch = image->bytes;
}
