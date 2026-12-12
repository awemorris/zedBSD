/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The image layouts the xe node names besides linear rows
 * (drv_gpu_layout_ops), and where a frame's bytes lie, as pure functions
 * the host checks.
 *
 * The node names Intel's Tile4 (uapi/gpu.h, GPU_IMAGE_INTEL_TILE_4) for a
 * 32-bit RGB image it shares and its display scans out.  The executor
 * draws and samples colour images in linear rows only, so Tile4 is listed
 * only for a question that names neither drawing nor sampling; one that
 * names either gets linear rows alone, exactly the answer of a device
 * without layouts (gpu_layouts_linear), so a swapchain, which asks for
 * drawing, sampling and sharing, keeps linear rows.  NV12 pictures are
 * linear rows too.
 *
 * A frame the display presents lies where its blob's export recorded it
 * when the record names Tile4, else in linear rows as the presentation
 * says.  Within Tile4, byte x of row y lies where uapi/gpu.h puts it: in
 * the tile of its row of tiles (32 rows, stride bytes apart per row) and
 * its column of tiles (4 KiB apart), at the place the formula there gives
 * within the tile.  Runs of 16 bytes of a row are contiguous, so a row is
 * copied in pieces of 16 bytes.
 */

#ifndef DRIVERS_GPU_XE_IMAGE_LAYOUT_H
#define DRIVERS_GPU_XE_IMAGE_LAYOUT_H

#include "../gpu-image-check.h"

#include <uapi/errno.h>
#include <uapi/gpu.h>
#include <stdint.h>

/* A Tile4 tile: 128 bytes across by 32 rows, 4 KiB. */
#define XE_TILE4_ROW_BYTES		128U
#define XE_TILE4_ROWS			32U
#define XE_TILE4_BYTES			4096U

/* The contiguous run of a Tile4 row: 16 bytes, four 32-bit pixels. */
#define XE_TILE4_RUN_BYTES		16U

/* The bytes of a pixel of the RGB formats the node lays out in Tile4. */
#define XE_IMAGE_PIXEL_BYTES		4U

/* The largest side of an image the node shares in Tile4: the executor's largest image. */
#define XE_IMAGE_MAX_SIDE		16384U

/*
 * Where a frame lies in its object: the offset of its first byte, the
 * bytes from one row (linear) or one row of tiles' row (Tile4) to the
 * next, the extent shown, the pixel format, and whether it is in Tile4.
 */
struct xe_frame_layout {
	uint64_t offset;
	uint32_t stride;
	uint32_t width;
	uint32_t height;
	uint32_t format;
	int tile4;
};

/* Rounds a value up to a multiple of a power of two. */
static inline uint64_t
xe_image_align(
	uint64_t value,
	uint64_t alignment)
{
	/* Succeeded: the multiple at or above the value. */
	return (value + alignment - 1U) & ~(alignment - 1U);
}

/*
 * Reports the bytes a Tile4 image takes from its offset: its rows of
 * tiles, the height rounded up to whole tiles, stride bytes apart per row.
 * EOPNOTSUPP for another layout, a variant, or a format the node does not
 * lay out in Tile4; EINVAL for an image the tiles cannot hold (a stride
 * not whole tiles or shorter than a row, an offset off a tile, an empty
 * or overlarge side).
 */
static inline int
xe_image_tile4_bytes(
	const struct gpu_image_descriptor *image,
	uint64_t *bytes)
{
	/* Only 32-bit RGB in Tile4 without a variant is the node's own. */
	if (image->tiling != GPU_IMAGE_INTEL_TILE_4 || image->layout_parameter != 0U)
		return EOPNOTSUPP;
	if (image->format != GPU_PIXEL_BGRA8888 && image->format != GPU_PIXEL_RGBA8888)
		return EOPNOTSUPP;

	/* A side the executor takes. */
	if (image->width == 0U ||
	    image->height == 0U ||
	    image->width > XE_IMAGE_MAX_SIDE ||
	    image->height > XE_IMAGE_MAX_SIDE)
		return EINVAL;

	/* Whole tiles across holding a row, from a tile. */
	if (image->stride == 0U ||
	    (image->stride % XE_TILE4_ROW_BYTES) != 0U ||
	    image->stride / XE_IMAGE_PIXEL_BYTES < image->width ||
	    (image->offset % XE_TILE4_BYTES) != 0U)
		return EINVAL;

	/* Succeeded: whole rows of tiles. */
	*bytes = (uint64_t)image->stride * xe_image_align(image->height, XE_TILE4_ROWS);
	return 0;
}

/* Adds a layout to an answer when it has every use asked for. */
static inline void
xe_image_layouts_add(
	struct gpu_image_layouts *request,
	uint32_t tiling,
	uint32_t flags)
{
	/* A layout without a use asked for, or without any use, is left out. */
	if (flags == 0U || (flags & request->uses) != request->uses)
		return;
	if (request->count >= GPU_IMAGE_LAYOUTS_MAX)
		return;

	/* The entry after the last. */
	request->entry[request->count].tiling = tiling;
	request->entry[request->count].parameter = 0U;
	request->entry[request->count].flags = flags;
	request->entry[request->count].reserved = 0U;
	request->count++;
}

/*
 * Answers GPU_IMAGE_LAYOUTS for the node, whose capabilities are given,
 * and scanout_tile4 nonzero while its display scans Tile4 frames out:
 * linear rows alone, as the core answers a device without layouts, for
 * NV12 and for a question that names drawing or sampling; else Tile4
 * (shared, shown when the display is asked about and scans it out), then
 * linear rows with the uses the node's operations give them.
 */
static inline void
xe_image_layouts_answer(
	uint32_t capabilities,
	int scanout_tile4,
	struct gpu_image_layouts *request)
{
	uint32_t tile4;
	uint32_t linear;

	/* NV12, drawing and sampling: linear rows, the core's answer. */
	if (request->format == GPU_PIXEL_NV12 ||
	    (request->uses & (GPU_LAYOUT_RENDER | GPU_LAYOUT_SAMPLE)) != 0U) {
		gpu_layouts_linear(capabilities, request);
		return;
	}

	/* Tile4's uses: shared between the node's opens, shown by its display while it scans Tile4 out. */
	tile4 = 0U;
	if ((capabilities & GPU_CAP_SHARE) != 0U)
		tile4 |= GPU_LAYOUT_SHARE;
	if (request->display_id != 0U && (capabilities & GPU_CAP_DISPLAY) != 0U && scanout_tile4)
		tile4 |= GPU_LAYOUT_SCANOUT;

	/* Linear rows' uses, as the core gives them. */
	linear = 0U;
	if ((capabilities & GPU_CAP_COMMAND) != 0U)
		linear |= GPU_LAYOUT_RENDER | GPU_LAYOUT_SAMPLE;
	if ((capabilities & GPU_CAP_SHARE) != 0U)
		linear |= GPU_LAYOUT_SHARE;
	if (request->display_id != 0U && (capabilities & GPU_CAP_DISPLAY) != 0U)
		linear |= GPU_LAYOUT_SCANOUT;

	/* Tile4 for an extent it takes, then linear rows. */
	if (request->width <= XE_IMAGE_MAX_SIDE && request->height <= XE_IMAGE_MAX_SIDE)
		xe_image_layouts_add(request, GPU_IMAGE_INTEL_TILE_4, tile4);
	xe_image_layouts_add(request, GPU_IMAGE_LINEAR, linear);
}

/*
 * Reports where byte x of row y of a Tile4 image lies from the image's
 * start, its rows of tiles stride bytes apart per row.
 *
 * Values referenced: uapi/gpu.h (GPU_IMAGE_INTEL_TILE_4), checked against
 * Mesa 25.0.7 src/intel/isl/isl_tiled_memcpy.c (linear_to_tile4()).
 */
static inline uint64_t
xe_tile4_offset(
	uint32_t stride,
	uint32_t x,
	uint32_t y)
{
	uint64_t tile;
	uint32_t inner_x;
	uint32_t inner_y;
	uint32_t inner;

	/* The tile: its row of tiles, then its column. */
	tile = (uint64_t)(y / XE_TILE4_ROWS) * stride * XE_TILE4_ROWS + (uint64_t)(x / XE_TILE4_ROW_BYTES) * XE_TILE4_BYTES;

	/* Within the tile: blocks of 64 bytes by 8 rows, cells of 16 bytes by 4 rows, rows of 16 bytes. */
	inner_x = x % XE_TILE4_ROW_BYTES;
	inner_y = y % XE_TILE4_ROWS;
	inner = (inner_y / 8U) * 1024U +
		(inner_x / 64U) * 512U +
		((inner_y / 4U) % 2U) * 256U +
		((inner_x / 16U) % 4U) * 64U +
		(inner_y % 4U) * 16U +
		inner_x % 16U;

	/* Succeeded: the byte's place. */
	return tile + inner;
}

#endif /* DRIVERS_GPU_XE_IMAGE_LAYOUT_H */
