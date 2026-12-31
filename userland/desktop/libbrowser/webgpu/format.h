/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The texture formats of WebGPU and what each one can do.
 *
 * The table behind webgpu_format_info has one row for each value of
 * enum webgpu_format, in the same order.  The properties that depend on the
 * features of a device (or on whether it is a compatibility device) are not
 * in the table: webgpu_format_abilities, webgpu_format_sample and
 * webgpu_format_allowed apply them.
 *
 * Nothing here knows about a GPU, the heap or JavaScript.
 */

#ifndef KEILAND_BROWSER_WEBGPU_FORMAT_H
#define KEILAND_BROWSER_WEBGPU_FORMAT_H

#include <stddef.h>
#include <stdint.h>

/* The features this implementation knows, as bits. */
#define WEBGPU_FEATURE_CORE			(1U << 0)
#define WEBGPU_FEATURE_COMPRESSION_BC		(1U << 1)
#define WEBGPU_FEATURE_DEPTH32FLOAT_STENCIL8	(1U << 2)
#define WEBGPU_FEATURE_RG11B10_RENDERABLE	(1U << 3)
#define WEBGPU_FEATURE_BGRA8_STORAGE		(1U << 4)
#define WEBGPU_FEATURE_FLOAT32_FILTERABLE	(1U << 5)
#define WEBGPU_FEATURE_FLOAT32_BLENDABLE	(1U << 6)

/* What a format can do on a device. */
#define WEBGPU_CAN_RENDER		(1U << 0)
#define WEBGPU_CAN_BLEND		(1U << 1)
#define WEBGPU_CAN_MULTISAMPLE		(1U << 2)
#define WEBGPU_CAN_RESOLVE		(1U << 3)
#define WEBGPU_CAN_STORE		(1U << 4)	/* as a write-only or a read-only storage texture */
#define WEBGPU_CAN_STORE_BOTH		(1U << 5)	/* as a read-write one */
#define WEBGPU_CAN_COPY_DEPTH_OUT	(1U << 6)
#define WEBGPU_CAN_COPY_DEPTH_IN	(1U << 7)

/* The aspects a format holds, as bits. */
#define WEBGPU_ASPECT_COLOR	(1U << 0)
#define WEBGPU_ASPECT_DEPTH	(1U << 1)
#define WEBGPU_ASPECT_STENCIL	(1U << 2)

/* One texture format; the value is the index of its row in the table. */
enum webgpu_format {
	WEBGPU_FORMAT_NONE,
	WEBGPU_FORMAT_R8UNORM,
	WEBGPU_FORMAT_R8SNORM,
	WEBGPU_FORMAT_R8UINT,
	WEBGPU_FORMAT_R8SINT,
	WEBGPU_FORMAT_RG8UNORM,
	WEBGPU_FORMAT_RG8SNORM,
	WEBGPU_FORMAT_RG8UINT,
	WEBGPU_FORMAT_RG8SINT,
	WEBGPU_FORMAT_RGBA8UNORM,
	WEBGPU_FORMAT_RGBA8UNORM_SRGB,
	WEBGPU_FORMAT_RGBA8SNORM,
	WEBGPU_FORMAT_RGBA8UINT,
	WEBGPU_FORMAT_RGBA8SINT,
	WEBGPU_FORMAT_BGRA8UNORM,
	WEBGPU_FORMAT_BGRA8UNORM_SRGB,
	WEBGPU_FORMAT_R16UINT,
	WEBGPU_FORMAT_R16SINT,
	WEBGPU_FORMAT_R16FLOAT,
	WEBGPU_FORMAT_RG16UINT,
	WEBGPU_FORMAT_RG16SINT,
	WEBGPU_FORMAT_RG16FLOAT,
	WEBGPU_FORMAT_RGBA16UINT,
	WEBGPU_FORMAT_RGBA16SINT,
	WEBGPU_FORMAT_RGBA16FLOAT,
	WEBGPU_FORMAT_R32UINT,
	WEBGPU_FORMAT_R32SINT,
	WEBGPU_FORMAT_R32FLOAT,
	WEBGPU_FORMAT_RG32UINT,
	WEBGPU_FORMAT_RG32SINT,
	WEBGPU_FORMAT_RG32FLOAT,
	WEBGPU_FORMAT_RGBA32UINT,
	WEBGPU_FORMAT_RGBA32SINT,
	WEBGPU_FORMAT_RGBA32FLOAT,
	WEBGPU_FORMAT_RGB10A2UINT,
	WEBGPU_FORMAT_RGB10A2UNORM,
	WEBGPU_FORMAT_RG11B10UFLOAT,
	WEBGPU_FORMAT_RGB9E5UFLOAT,
	WEBGPU_FORMAT_STENCIL8,
	WEBGPU_FORMAT_DEPTH16UNORM,
	WEBGPU_FORMAT_DEPTH32FLOAT,
	WEBGPU_FORMAT_DEPTH24PLUS,
	WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8,
	WEBGPU_FORMAT_DEPTH32FLOAT_STENCIL8,
	WEBGPU_FORMAT_BC1_RGBA_UNORM,
	WEBGPU_FORMAT_BC1_RGBA_UNORM_SRGB,
	WEBGPU_FORMAT_BC2_RGBA_UNORM,
	WEBGPU_FORMAT_BC2_RGBA_UNORM_SRGB,
	WEBGPU_FORMAT_BC3_RGBA_UNORM,
	WEBGPU_FORMAT_BC3_RGBA_UNORM_SRGB,
	WEBGPU_FORMAT_BC4_R_UNORM,
	WEBGPU_FORMAT_BC4_R_SNORM,
	WEBGPU_FORMAT_BC5_RG_UNORM,
	WEBGPU_FORMAT_BC5_RG_SNORM,
	WEBGPU_FORMAT_BC6H_RGB_UFLOAT,
	WEBGPU_FORMAT_BC6H_RGB_FLOAT,
	WEBGPU_FORMAT_BC7_RGBA_UNORM,
	WEBGPU_FORMAT_BC7_RGBA_UNORM_SRGB,
	WEBGPU_FORMAT_COUNT
};

/* The kind of values a shader reads from an aspect of a format. */
enum webgpu_sample_type {
	WEBGPU_SAMPLE_NONE,
	WEBGPU_SAMPLE_FLOAT,
	WEBGPU_SAMPLE_UNFILTERABLE_FLOAT,
	WEBGPU_SAMPLE_DEPTH,
	WEBGPU_SAMPLE_SINT,
	WEBGPU_SAMPLE_UINT
};

/*
 * The properties of one format, as a device with every feature that changes
 * them would have them.  The instances are the rows of the constant table and
 * live as long as the program.
 */
struct webgpu_format_info {
	const char *name;		/* as a page writes it */
	uint8_t block_width, block_height;
	uint8_t block_bytes;		/* of the color aspect; 0 for a depth or stencil format */
	uint8_t depth_bytes;		/* of the depth aspect in a copy; 0 when it cannot be copied */
	uint8_t aspects;
	uint8_t components;
	uint8_t render_cost, render_alignment;
	enum webgpu_sample_type sample;	/* of the color aspect */
	enum webgpu_format unencoded;	/* the format without -srgb; itself when there is none */
	uint32_t abilities;
	uint32_t feature;		/* the one it needs, or 0 */
};

enum webgpu_format webgpu_format_find(const char *name, size_t length);
const struct webgpu_format_info *webgpu_format_info(enum webgpu_format format);
int webgpu_format_allowed(enum webgpu_format format, uint32_t features);
uint32_t webgpu_format_abilities(enum webgpu_format format, uint32_t features);
enum webgpu_sample_type webgpu_format_sample(enum webgpu_format format, uint32_t aspect, uint32_t features);
int webgpu_format_views(enum webgpu_format texture, enum webgpu_format view);

#endif
