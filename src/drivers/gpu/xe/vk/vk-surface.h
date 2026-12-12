/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The surface and sampler states of the executor's images, buffers and
 * samplers on Xe2.
 *
 * A colour image of one sample is a linear surface (horizontal alignment
 * 128 bytes, vertical 4 rows); a depth or stencil plane of one sample is
 * in Tile4 with the alignments those planes take.  A multisampled image is
 * in Tile64, the only layout Xe2 multisamples: whole 64 KiB tiles, which
 * hold every sample of the texels they cover.  Every writer is pure: it
 * fills the words from the objects and the GPU address it is given, so
 * the host checks it against Mesa's packers and layouts.
 */

#ifndef DRIVERS_GPU_XE_VK_VK_SURFACE_H
#define DRIVERS_GPU_XE_VK_VK_SURFACE_H

#include <stdint.h>

struct xe_gfx_buffer_view;
struct xe_gfx_image;
struct xe_gfx_sampler;
struct xe_gfx_surface;
struct xe_gfx_view;

/*
 * The part of an image one surface state shows: the view type, the levels
 * and the layers, the format (0 for the image's own), the channel select
 * (taken when swizzle_set is nonzero), whether it is written as a render
 * target, whether it is the stencil plane, and which plane of a two-plane
 * NV12 picture it shows (0 none, 1 the Y plane, 2 the CbCr plane).
 */
struct xe_image_range {
	uint32_t view_type;
	uint32_t base_level;
	uint32_t level_count;
	uint32_t base_layer;
	uint32_t layer_count;
	uint32_t format;
	uint32_t channel_select;
	uint32_t swizzle_set;
	int render_target;
	uint32_t stencil;
	uint32_t plane;
};

/*
 * The Tile64 layout of one 2D plane of one level and one layer: the
 * extent in samples (an interleaved plane's samples side by side), the
 * bytes to a row of tiles' rows, the rows from the plane's start to where
 * a next layer would start (the QPitch, whole tiles), and the bytes the
 * plane occupies.
 */
struct xe_tile64_layout {
	uint32_t sample_width;
	uint32_t sample_height;
	uint32_t pitch;
	uint32_t rows;
	uint64_t bytes;
};

int drv_xe_gfx_tile64_layout(uint32_t texel_bytes, uint32_t samples, int interleaved, uint32_t width, uint32_t height, struct xe_tile64_layout *layout);
int drv_xe_gfx_multisample_layout(struct xe_gfx_image *image, uint32_t texel_bytes);
int drv_xe_gfx_surface_write(uint32_t *rss, const struct xe_gfx_surface *surface, uint32_t mocs, int sampled);
int drv_xe_gfx_image_surface_write(uint32_t *rss, const struct xe_gfx_image *image, uint64_t va, const struct xe_image_range *range, uint32_t mocs);
void drv_xe_gfx_view_range(const struct xe_gfx_view *view, struct xe_image_range *range);
int drv_xe_gfx_buffer_surface_write(uint32_t *rss, const struct xe_gfx_buffer_view *view, uint64_t va, uint32_t mocs);
void drv_xe_gfx_null_surface_write(uint32_t *rss, uint32_t width, uint32_t height);
void drv_xe_gfx_sampler_write(uint32_t *state, const struct xe_gfx_sampler *sampler);
void drv_xe_gfx_sampler_border_write(uint32_t *state, uint32_t *border, uint32_t offset, const struct xe_gfx_sampler *sampler);

#endif
