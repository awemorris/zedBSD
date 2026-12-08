/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The image layouts the node names (drv_gpu_layout_ops) and the
 * description of a shared NV12 picture by the image bound to its
 * allocation (drv_gpu_layout_ops.describe_image), as pure functions the
 * host checks.
 *
 * An NV12 picture is laid out as the Vulkan executor lays it out
 * (vk/vk-image.c): an optimal one in Intel's Y tiles (pitch a multiple of
 * 128, the Y rows rounded to whole tile rows, the CbCr half on a tile row
 * boundary at pitch times those rows), a linear one in rows of a pitch a
 * multiple of 64 with the CbCr half right after the Y rows.  The node
 * offers NV12 in Y tiles first, then in linear rows, and lays every RGB
 * image it shares in linear rows: its RGB answer is the core's for a
 * device without layouts (gpu_layouts_linear), so a swapchain's choice of
 * layout does not change with the layouts the node names.
 */

#ifndef DRIVERS_GPU_I915_IMAGE_LAYOUT_H
#define DRIVERS_GPU_I915_IMAGE_LAYOUT_H

#include "../gpu-image-check.h"

#include <uapi/errno.h>
#include <uapi/gpu.h>
#include <stdint.h>

/* An Intel Y tile: 128 bytes by 32 rows, 4 KiB. */
#define I915_IMAGE_TILE_Y_BYTES		128U
#define I915_IMAGE_TILE_Y_ROWS		32U
#define I915_IMAGE_TILE_BYTES		4096U

/* The video decoder's macroblock, to which its pictures' extent is rounded. */
#define I915_IMAGE_VIDEO_MB		16U

/*
 * Where an NV12 picture bound to an allocation lies, as the executor laid
 * it out: in linear rows or in Y tiles, its extent, its pitch, the offset
 * it is bound at, and the CbCr half's offset from the picture's start.
 */
struct i915_nv12_layout {
	uint32_t linear;
	uint32_t width;
	uint32_t height;
	uint32_t pitch;
	uint64_t offset;
	uint64_t chroma_offset;
};

/* Rounds a value up to a multiple of a power of two. */
static inline uint64_t
i915_image_align(
	uint64_t value,
	uint64_t alignment)
{
	/* Succeeded: the multiple at or above the value. */
	return (value + alignment - 1U) & ~(alignment - 1U);
}

/*
 * Describes an exported NV12 picture by the picture bound to its
 * allocation: the layout (Y tiles or linear rows), the pitch, the offset
 * it is bound at and its CbCr offset; the colour space and range bits stay
 * as asked.  EINVAL when the bound picture is not the one described (another
 * extent) or its place cannot be named (a Y-tiled picture off a tile, a
 * CbCr offset past the field).
 */
static inline int
i915_nv12_describe(
	const struct i915_nv12_layout *layout,
	struct gpu_image_descriptor *image)
{
	uint64_t units;

	/* The picture described is the one bound. */
	if (image->width != layout->width || image->height != layout->height)
		return EINVAL;

	/* The CbCr offset in the field's 64-byte units. */
	if ((layout->chroma_offset & ((1U << GPU_IMAGE_NV12_UV_OFFSET_SHIFT) - 1U)) != 0U)
		return EINVAL;
	units = layout->chroma_offset >> GPU_IMAGE_NV12_UV_OFFSET_SHIFT;
	if (units == 0U || units > GPU_IMAGE_NV12_UV_OFFSET_MASK)
		return EINVAL;

	/* Y tiles start on a tile. */
	if (!layout->linear && (layout->offset & (I915_IMAGE_TILE_BYTES - 1U)) != 0U)
		return EINVAL;

	/* The layout and where the picture lies; the colour bits are the exporter's. */
	image->tiling = GPU_IMAGE_INTEL_TILE_Y;
	if (layout->linear)
		image->tiling = GPU_IMAGE_LINEAR;
	image->stride = layout->pitch;
	image->offset = layout->offset;
	image->layout_parameter &= ~GPU_IMAGE_NV12_UV_OFFSET_MASK;
	image->layout_parameter |= (uint32_t)units;

	/* Succeeded: the description names the bound picture. */
	return 0;
}

/*
 * Reports the bytes an NV12 picture in Y tiles takes from its offset: the
 * CbCr half's offset (a whole number of tile rows, past the Y rows) and
 * the CbCr rows rounded to a tile row.  EOPNOTSUPP for another layout or
 * format (the node shares RGB only in linear rows), EINVAL for a picture
 * the tiles cannot hold.
 */
static inline int
i915_image_layout_bytes(
	const struct gpu_image_descriptor *image,
	uint64_t *bytes)
{
	uint64_t uv_offset;
	uint64_t tile_row;

	/* Only NV12 in Y tiles is the node's own. */
	if (image->tiling != GPU_IMAGE_INTEL_TILE_Y || image->format != GPU_PIXEL_NV12)
		return EOPNOTSUPP;

	/* Whole tiles across, a picture on a tile. */
	if (image->stride == 0U ||
	    (image->stride & (I915_IMAGE_TILE_Y_BYTES - 1U)) != 0U ||
	    image->stride < image->width ||
	    (image->offset & (I915_IMAGE_TILE_BYTES - 1U)) != 0U)
		return EINVAL;

	/* The CbCr half on a tile row, past the Y rows. */
	uv_offset = (uint64_t)(image->layout_parameter & GPU_IMAGE_NV12_UV_OFFSET_MASK) << GPU_IMAGE_NV12_UV_OFFSET_SHIFT;
	tile_row = (uint64_t)image->stride * I915_IMAGE_TILE_Y_ROWS;
	if (uv_offset == 0U ||
	    uv_offset % tile_row != 0U ||
	    uv_offset < (uint64_t)image->stride * image->height)
		return EINVAL;

	/* Succeeded: the Y rows and the CbCr rows, both in whole tile rows. */
	*bytes = uv_offset + (uint64_t)image->stride * i915_image_align(image->height / 2U, I915_IMAGE_TILE_Y_ROWS);
	return 0;
}

/*
 * Answers GPU_IMAGE_LAYOUTS for the node, whose capabilities are given,
 * and scanout_nv12 nonzero when its display shows NV12 overlays: RGB in
 * linear rows exactly as the core answers a device without layouts; NV12
 * in Y tiles (sampled, shared, shown) with the CbCr offset the video
 * decoder gives a picture of that size, then in linear rows (sampled,
 * shared, shown); each only when it has every use asked for.
 */
static inline void
i915_image_layouts_answer(
	uint32_t capabilities,
	int scanout_nv12,
	struct gpu_image_layouts *request)
{
	uint64_t pitch;
	uint64_t rows;
	uint64_t units;
	uint32_t flags;

	/* RGB: linear rows, the core's answer. */
	if (request->format != GPU_PIXEL_NV12) {
		gpu_layouts_linear(capabilities, request);
		return;
	}

	/* The uses of NV12: sampled, shared, shown by an overlay. */
	flags = 0U;
	if ((capabilities & GPU_CAP_COMMAND) != 0U)
		flags |= GPU_LAYOUT_SAMPLE;
	if ((capabilities & GPU_CAP_SHARE) != 0U)
		flags |= GPU_LAYOUT_SHARE;
	if (request->display_id != 0U && scanout_nv12)
		flags |= GPU_LAYOUT_SCANOUT;

	/* No layout has every use asked for. */
	if (flags == 0U || (flags & request->uses) != request->uses)
		return;

	/* Y tiles first, with the decoder's CbCr offset for the extent. */
	pitch = i915_image_align(i915_image_align(request->width, I915_IMAGE_VIDEO_MB), I915_IMAGE_TILE_Y_BYTES);
	rows = i915_image_align(i915_image_align(request->height, I915_IMAGE_VIDEO_MB), I915_IMAGE_TILE_Y_ROWS);
	units = (pitch * rows) >> GPU_IMAGE_NV12_UV_OFFSET_SHIFT;
	if (units != 0U && units <= GPU_IMAGE_NV12_UV_OFFSET_MASK) {
		request->entry[request->count].tiling = GPU_IMAGE_INTEL_TILE_Y;
		request->entry[request->count].parameter = (uint32_t)units;
		request->entry[request->count].flags = flags;
		request->count++;
	}

	/* Then linear rows. */
	request->entry[request->count].tiling = GPU_IMAGE_LINEAR;
	request->entry[request->count].parameter = 0U;
	request->entry[request->count].flags = flags;
	request->count++;
}

#endif /* DRIVERS_GPU_I915_IMAGE_LAYOUT_H */
