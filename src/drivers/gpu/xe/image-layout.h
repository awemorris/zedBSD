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
 * drawing, sampling and sharing, keeps linear rows.
 *
 * An NV12 picture is laid out as the Vulkan executor lays out the video
 * decoder's pictures (vk/vk-image.c): an optimal one in Tile4 (pitch the
 * width rounded to the 16-pixel macroblock and then to whole tiles, the Y
 * rows the height rounded to the macroblock and then to whole tile rows,
 * the CbCr half on a tile row boundary at pitch times those rows), a
 * linear one in rows of a pitch a multiple of 64 with the CbCr half right
 * after the Y rows.  The node offers NV12 in Tile4 first, then in linear
 * rows, both sampled and shared, and shown by the panel's display while
 * that display offers its overlay plane (the other displays show no NV12
 * plane); an export of a picture that names no layout is described by the
 * picture the executor bound to the allocation.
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

/* The video decoder's macroblock, to which its pictures' extent is rounded. */
#define XE_IMAGE_VIDEO_MB		16U

/* The panel's display, as bootfb.c numbers it; only the panel has an overlay plane that shows an NV12 picture. */
#define XE_IMAGE_PANEL_DISPLAY		1U

/*
 * Where an NV12 picture bound to an allocation lies, as the executor laid
 * it out: in linear rows or in Tile4, its extent, its pitch, the offset it
 * is bound at, and the CbCr half's offset from the picture's start.
 */
struct xe_nv12_layout {
	uint32_t linear;
	uint32_t width;
	uint32_t height;
	uint32_t pitch;
	uint64_t offset;
	uint64_t chroma_offset;
};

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

/*
 * Describes an exported NV12 picture by the picture bound to its
 * allocation: the layout (Tile4 or linear rows), the pitch, the offset it
 * is bound at and its CbCr offset; the colour space and range bits stay as
 * asked.  EINVAL when the bound picture is not the one described (another
 * extent) or its place cannot be named (a Tile4 picture off a tile, a CbCr
 * offset past the field).
 */
static inline int
xe_nv12_describe(
	const struct xe_nv12_layout *layout,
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

	/* Tile4 starts on a tile. */
	if (!layout->linear && (layout->offset % XE_TILE4_BYTES) != 0U)
		return EINVAL;

	/* The layout and where the picture lies; the colour bits are the exporter's. */
	image->tiling = GPU_IMAGE_INTEL_TILE_4;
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
 * Reports the bytes an NV12 picture in Tile4 takes from its offset: the
 * CbCr half's offset (a whole number of tile rows, past the Y rows) and
 * the CbCr rows rounded to a tile row.  EOPNOTSUPP for another layout or
 * format, EINVAL for a picture the tiles cannot hold.
 */
static inline int
xe_image_nv12_tile4_bytes(
	const struct gpu_image_descriptor *image,
	uint64_t *bytes)
{
	uint64_t uv_offset;
	uint64_t tile_row;

	/* Only NV12 in Tile4. */
	if (image->tiling != GPU_IMAGE_INTEL_TILE_4 || image->format != GPU_PIXEL_NV12)
		return EOPNOTSUPP;

	/* A side the decoder takes, whole tiles across, a picture on a tile. */
	if (image->width == 0U ||
	    image->height == 0U ||
	    image->width > XE_IMAGE_MAX_SIDE ||
	    image->height > XE_IMAGE_MAX_SIDE)
		return EINVAL;
	if (image->stride == 0U ||
	    (image->stride % XE_TILE4_ROW_BYTES) != 0U ||
	    image->stride < image->width ||
	    (image->offset % XE_TILE4_BYTES) != 0U)
		return EINVAL;

	/* The CbCr half on a tile row, past the Y rows. */
	uv_offset = (uint64_t)(image->layout_parameter & GPU_IMAGE_NV12_UV_OFFSET_MASK) << GPU_IMAGE_NV12_UV_OFFSET_SHIFT;
	tile_row = (uint64_t)image->stride * XE_TILE4_ROWS;
	if (uv_offset == 0U ||
	    uv_offset % tile_row != 0U ||
	    uv_offset < (uint64_t)image->stride * image->height)
		return EINVAL;

	/* Succeeded: the Y rows and the CbCr rows, both in whole tile rows. */
	*bytes = uv_offset + (uint64_t)image->stride * xe_image_align((image->height + 1U) / 2U, XE_TILE4_ROWS);
	return 0;
}

/*
 * Answers GPU_IMAGE_LAYOUTS for an NV12 picture on a node whose
 * capabilities are given, and scanout_nv12 nonzero while the panel shows
 * an overlay plane: Tile4 with the CbCr offset the decoder gives a picture
 * of that extent, then linear rows, both sampled and shared, and shown
 * when the question names the panel's display and the panel's overlay is
 * offered; each only when it has every use asked for (another display
 * shows no NV12 plane).
 */
static inline void
xe_image_layouts_nv12(
	uint32_t capabilities,
	int scanout_nv12,
	struct gpu_image_layouts *request)
{
	uint64_t pitch;
	uint64_t rows;
	uint64_t units;
	uint32_t flags;

	/* The uses of NV12: sampled and shared. */
	flags = 0U;
	if ((capabilities & GPU_CAP_COMMAND) != 0U)
		flags |= GPU_LAYOUT_SAMPLE;
	if ((capabilities & GPU_CAP_SHARE) != 0U)
		flags |= GPU_LAYOUT_SHARE;

	/* Shown by the panel's overlay plane, both in Tile4 and in linear rows, while the panel offers it. */
	if (scanout_nv12 &&
	    request->display_id == XE_IMAGE_PANEL_DISPLAY &&
	    (capabilities & GPU_CAP_DISPLAY) != 0U)
		flags |= GPU_LAYOUT_SCANOUT;

	/* No layout has every use asked for. */
	if (flags == 0U || (flags & request->uses) != request->uses)
		return;

	/* Tile4 first, with the decoder's CbCr offset for the extent. */
	pitch = xe_image_align(xe_image_align(request->width, XE_IMAGE_VIDEO_MB), XE_TILE4_ROW_BYTES);
	rows = xe_image_align(xe_image_align(request->height, XE_IMAGE_VIDEO_MB), XE_TILE4_ROWS);
	units = (pitch * rows) >> GPU_IMAGE_NV12_UV_OFFSET_SHIFT;
	if (request->width <= XE_IMAGE_MAX_SIDE &&
	    request->height <= XE_IMAGE_MAX_SIDE &&
	    units != 0U &&
	    units <= GPU_IMAGE_NV12_UV_OFFSET_MASK &&
	    request->count < GPU_IMAGE_LAYOUTS_MAX) {
		request->entry[request->count].tiling = GPU_IMAGE_INTEL_TILE_4;
		request->entry[request->count].parameter = (uint32_t)units;
		request->entry[request->count].flags = flags;
		request->entry[request->count].reserved = 0U;
		request->count++;
	}

	/* Then linear rows. */
	if (request->count < GPU_IMAGE_LAYOUTS_MAX) {
		request->entry[request->count].tiling = GPU_IMAGE_LINEAR;
		request->entry[request->count].parameter = 0U;
		request->entry[request->count].flags = flags;
		request->entry[request->count].reserved = 0U;
		request->count++;
	}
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
 * scanout_tile4 nonzero while its display scans Tile4 frames out, and
 * scanout_nv12 nonzero while the panel shows an overlay plane:
 * NV12 as xe_image_layouts_nv12() answers; linear rows alone, as the core
 * answers a device without layouts, for a question that names drawing or
 * sampling; else Tile4
 * (shared, shown when the display is asked about and scans it out), then
 * linear rows with the uses the node's operations give them.
 */
static inline void
xe_image_layouts_answer(
	uint32_t capabilities,
	int scanout_tile4,
	int scanout_nv12,
	struct gpu_image_layouts *request)
{
	uint32_t tile4;
	uint32_t linear;

	/* NV12: the decoder's pictures. */
	if (request->format == GPU_PIXEL_NV12) {
		xe_image_layouts_nv12(capabilities, scanout_nv12, request);
		return;
	}

	/* Drawing and sampling: linear rows, the core's answer. */
	if ((request->uses & (GPU_LAYOUT_RENDER | GPU_LAYOUT_SAMPLE)) != 0U) {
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
