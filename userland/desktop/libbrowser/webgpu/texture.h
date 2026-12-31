/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rules of WebGPU for textures, their views and the copies between a
 * texture and a buffer.
 *
 * Every number here may come from a page, so no sum or product of them is
 * made without a check.  A check reports 0 when the values are right, and
 * EINVAL with a sentence in text that says what is wrong.
 */

#ifndef KEILAND_BROWSER_WEBGPU_TEXTURE_H
#define KEILAND_BROWSER_WEBGPU_TEXTURE_H

#include "webgpu/format.h"
#include "webgpu/limits.h"

#include <stddef.h>
#include <stdint.h>

/* The usages of a texture, with the values of the interface GPUTextureUsage. */
#define WEBGPU_TEXTURE_COPY_SRC			0x01U
#define WEBGPU_TEXTURE_COPY_DST			0x02U
#define WEBGPU_TEXTURE_TEXTURE_BINDING		0x04U
#define WEBGPU_TEXTURE_STORAGE_BINDING		0x08U
#define WEBGPU_TEXTURE_RENDER_ATTACHMENT	0x10U
#define WEBGPU_TEXTURE_TRANSIENT_ATTACHMENT	0x20U

/* Every usage above. */
#define WEBGPU_TEXTURE_USAGES			0x3fU

/* A count or a size the page left out. */
#define WEBGPU_WHOLE				UINT32_MAX

/* The size of a texture, or an origin in one. */
struct webgpu_extent {
	uint32_t width, height, layers;
};

/* The dimension of a texture. */
enum webgpu_dimension {
	WEBGPU_DIMENSION_1D,
	WEBGPU_DIMENSION_2D,
	WEBGPU_DIMENSION_3D
};

/* The dimension of a view; the default is the one of the texture. */
enum webgpu_view_dimension {
	WEBGPU_VIEW_DEFAULT,
	WEBGPU_VIEW_1D,
	WEBGPU_VIEW_2D,
	WEBGPU_VIEW_2D_ARRAY,
	WEBGPU_VIEW_CUBE,
	WEBGPU_VIEW_CUBE_ARRAY,
	WEBGPU_VIEW_3D
};

/* The aspects a view or a copy names. */
enum webgpu_aspect {
	WEBGPU_ASPECT_ALL,
	WEBGPU_ASPECT_STENCIL_ONLY,
	WEBGPU_ASPECT_DEPTH_ONLY
};

/*
 * What a texture is made with.  view_formats points to view_format_count
 * values that the caller keeps while the shape is used.
 */
struct webgpu_texture_shape {
	struct webgpu_extent size;
	uint32_t levels, samples, usage;
	enum webgpu_dimension dimension;
	enum webgpu_format format;
	const enum webgpu_format *view_formats;
	uint32_t view_format_count;
};

/* What a view is made with, before or after the defaults are put in. */
struct webgpu_view_shape {
	enum webgpu_format format;	/* WEBGPU_FORMAT_NONE for the default */
	enum webgpu_view_dimension dimension;
	enum webgpu_aspect aspect;
	uint32_t usage;			/* 0 for the texture's */
	uint32_t base_level, levels, base_layer, layers;
};

/* How a texture's bytes lie in a buffer. */
struct webgpu_layout {
	uint64_t offset;
	uint32_t row_bytes;		/* WEBGPU_WHOLE when left out */
	uint32_t rows;			/* of blocks, in an image; WEBGPU_WHOLE when left out */
};

int webgpu_texture_check(const struct webgpu_texture_shape *shape, const struct webgpu_limits *limits, uint32_t features, char *text, size_t room);
int webgpu_view_resolve(const struct webgpu_texture_shape *texture, struct webgpu_view_shape *view, uint32_t features, char *text, size_t room);
void webgpu_level_size(const struct webgpu_texture_shape *shape, uint32_t level, int physical, struct webgpu_extent *size);
uint32_t webgpu_level_most(enum webgpu_dimension dimension, const struct webgpu_extent *size);
int webgpu_copy_place_check(const struct webgpu_texture_shape *shape, uint32_t level, const struct webgpu_extent *origin, const struct webgpu_extent *size, char *text, size_t room);
int webgpu_copy_layout_check(const struct webgpu_layout *layout, uint32_t block_width, uint32_t block_height, uint32_t block_bytes, const struct webgpu_extent *size, uint64_t available, int aligned, uint64_t *needed, char *text, size_t room);

#endif
