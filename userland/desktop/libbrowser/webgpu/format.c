/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The table of the texture formats and the questions about them.
 *
 * A row holds what a format can do with every feature that adds to it; the
 * functions here take away what the features of a device do not give, and what
 * a compatibility device (one without the core feature) cannot do.
 */

#include "webgpu/format.h"

#include <string.h>

/* What the formats that can be drawn into can do: they differ by blending. */
#define WEBGPU_DRAWS		(WEBGPU_CAN_RENDER | WEBGPU_CAN_MULTISAMPLE)
#define WEBGPU_BLENDS		(WEBGPU_CAN_RENDER | WEBGPU_CAN_BLEND | WEBGPU_CAN_MULTISAMPLE | WEBGPU_CAN_RESOLVE)

/* What the formats that can be stored into can do: writing or reading, or also both at once. */
#define WEBGPU_STORES		WEBGPU_CAN_STORE
#define WEBGPU_STORES_BOTH	(WEBGPU_CAN_STORE | WEBGPU_CAN_STORE_BOTH)

/* The copies of the depth aspect. */
#define WEBGPU_DEPTH_OUT	WEBGPU_CAN_COPY_DEPTH_OUT
#define WEBGPU_DEPTH_BOTH	(WEBGPU_CAN_COPY_DEPTH_OUT | WEBGPU_CAN_COPY_DEPTH_IN)

/*
 * One row per format, in the order of enum webgpu_format, so that a value is
 * its own index; the row of WEBGPU_FORMAT_NONE is empty.  The columns are
 * those of struct webgpu_format_info.  The table is constant.
 */
static const struct webgpu_format_info webgpu_formats[WEBGPU_FORMAT_COUNT] = {
	{NULL, 0, 0, 0, 0, 0, 0, 0, 0, WEBGPU_SAMPLE_NONE, WEBGPU_FORMAT_NONE, 0, 0},

	/* The 8 bit color formats. */
	{"r8unorm", 1, 1, 1, 0, WEBGPU_ASPECT_COLOR, 1, 1, 1, WEBGPU_SAMPLE_FLOAT, WEBGPU_FORMAT_R8UNORM, WEBGPU_BLENDS, 0},
	{"r8snorm", 1, 1, 1, 0, WEBGPU_ASPECT_COLOR, 1, 0, 0, WEBGPU_SAMPLE_FLOAT, WEBGPU_FORMAT_R8SNORM, 0, 0},
	{"r8uint", 1, 1, 1, 0, WEBGPU_ASPECT_COLOR, 1, 1, 1, WEBGPU_SAMPLE_UINT, WEBGPU_FORMAT_R8UINT, WEBGPU_DRAWS, 0},
	{"r8sint", 1, 1, 1, 0, WEBGPU_ASPECT_COLOR, 1, 1, 1, WEBGPU_SAMPLE_SINT, WEBGPU_FORMAT_R8SINT, WEBGPU_DRAWS, 0},
	{"rg8unorm", 1, 1, 2, 0, WEBGPU_ASPECT_COLOR, 2, 2, 1, WEBGPU_SAMPLE_FLOAT, WEBGPU_FORMAT_RG8UNORM, WEBGPU_BLENDS, 0},
	{"rg8snorm", 1, 1, 2, 0, WEBGPU_ASPECT_COLOR, 2, 0, 0, WEBGPU_SAMPLE_FLOAT, WEBGPU_FORMAT_RG8SNORM, 0, 0},
	{"rg8uint", 1, 1, 2, 0, WEBGPU_ASPECT_COLOR, 2, 2, 1, WEBGPU_SAMPLE_UINT, WEBGPU_FORMAT_RG8UINT, WEBGPU_DRAWS, 0},
	{"rg8sint", 1, 1, 2, 0, WEBGPU_ASPECT_COLOR, 2, 2, 1, WEBGPU_SAMPLE_SINT, WEBGPU_FORMAT_RG8SINT, WEBGPU_DRAWS, 0},

	/* The 32 bit color formats of four 8 bit parts. */
	{"rgba8unorm", 1, 1, 4, 0, WEBGPU_ASPECT_COLOR, 4, 8, 1, WEBGPU_SAMPLE_FLOAT, WEBGPU_FORMAT_RGBA8UNORM, WEBGPU_BLENDS | WEBGPU_STORES, 0},
	{"rgba8unorm-srgb", 1, 1, 4, 0, WEBGPU_ASPECT_COLOR, 4, 8, 1, WEBGPU_SAMPLE_FLOAT, WEBGPU_FORMAT_RGBA8UNORM, WEBGPU_BLENDS, 0},
	{"rgba8snorm", 1, 1, 4, 0, WEBGPU_ASPECT_COLOR, 4, 0, 0, WEBGPU_SAMPLE_FLOAT, WEBGPU_FORMAT_RGBA8SNORM, WEBGPU_STORES, 0},
	{"rgba8uint", 1, 1, 4, 0, WEBGPU_ASPECT_COLOR, 4, 4, 1, WEBGPU_SAMPLE_UINT, WEBGPU_FORMAT_RGBA8UINT, WEBGPU_DRAWS | WEBGPU_STORES, 0},
	{"rgba8sint", 1, 1, 4, 0, WEBGPU_ASPECT_COLOR, 4, 4, 1, WEBGPU_SAMPLE_SINT, WEBGPU_FORMAT_RGBA8SINT, WEBGPU_DRAWS | WEBGPU_STORES, 0},
	{"bgra8unorm", 1, 1, 4, 0, WEBGPU_ASPECT_COLOR, 4, 8, 1, WEBGPU_SAMPLE_FLOAT, WEBGPU_FORMAT_BGRA8UNORM, WEBGPU_BLENDS, 0},
	{"bgra8unorm-srgb", 1, 1, 4, 0, WEBGPU_ASPECT_COLOR, 4, 8, 1, WEBGPU_SAMPLE_FLOAT, WEBGPU_FORMAT_BGRA8UNORM, WEBGPU_BLENDS, 0},

	/* The 16 bit color formats and their pairs and fours. */
	{"r16uint", 1, 1, 2, 0, WEBGPU_ASPECT_COLOR, 1, 2, 2, WEBGPU_SAMPLE_UINT, WEBGPU_FORMAT_R16UINT, WEBGPU_DRAWS, 0},
	{"r16sint", 1, 1, 2, 0, WEBGPU_ASPECT_COLOR, 1, 2, 2, WEBGPU_SAMPLE_SINT, WEBGPU_FORMAT_R16SINT, WEBGPU_DRAWS, 0},
	{"r16float", 1, 1, 2, 0, WEBGPU_ASPECT_COLOR, 1, 2, 2, WEBGPU_SAMPLE_FLOAT, WEBGPU_FORMAT_R16FLOAT, WEBGPU_BLENDS, 0},
	{"rg16uint", 1, 1, 4, 0, WEBGPU_ASPECT_COLOR, 2, 4, 2, WEBGPU_SAMPLE_UINT, WEBGPU_FORMAT_RG16UINT, WEBGPU_DRAWS, 0},
	{"rg16sint", 1, 1, 4, 0, WEBGPU_ASPECT_COLOR, 2, 4, 2, WEBGPU_SAMPLE_SINT, WEBGPU_FORMAT_RG16SINT, WEBGPU_DRAWS, 0},
	{"rg16float", 1, 1, 4, 0, WEBGPU_ASPECT_COLOR, 2, 4, 2, WEBGPU_SAMPLE_FLOAT, WEBGPU_FORMAT_RG16FLOAT, WEBGPU_BLENDS, 0},
	{"rgba16uint", 1, 1, 8, 0, WEBGPU_ASPECT_COLOR, 4, 8, 2, WEBGPU_SAMPLE_UINT, WEBGPU_FORMAT_RGBA16UINT, WEBGPU_DRAWS | WEBGPU_STORES, 0},
	{"rgba16sint", 1, 1, 8, 0, WEBGPU_ASPECT_COLOR, 4, 8, 2, WEBGPU_SAMPLE_SINT, WEBGPU_FORMAT_RGBA16SINT, WEBGPU_DRAWS | WEBGPU_STORES, 0},
	{"rgba16float", 1, 1, 8, 0, WEBGPU_ASPECT_COLOR, 4, 8, 2, WEBGPU_SAMPLE_FLOAT, WEBGPU_FORMAT_RGBA16FLOAT, WEBGPU_BLENDS | WEBGPU_STORES, 0},

	/* The 32 bit color formats and their pairs and fours. */
	{"r32uint", 1, 1, 4, 0, WEBGPU_ASPECT_COLOR, 1, 4, 4, WEBGPU_SAMPLE_UINT, WEBGPU_FORMAT_R32UINT, WEBGPU_CAN_RENDER | WEBGPU_STORES_BOTH, 0},
	{"r32sint", 1, 1, 4, 0, WEBGPU_ASPECT_COLOR, 1, 4, 4, WEBGPU_SAMPLE_SINT, WEBGPU_FORMAT_R32SINT, WEBGPU_CAN_RENDER | WEBGPU_STORES_BOTH, 0},
	{"r32float", 1, 1, 4, 0, WEBGPU_ASPECT_COLOR, 1, 4, 4, WEBGPU_SAMPLE_UNFILTERABLE_FLOAT, WEBGPU_FORMAT_R32FLOAT, WEBGPU_DRAWS | WEBGPU_STORES_BOTH, 0},
	{"rg32uint", 1, 1, 8, 0, WEBGPU_ASPECT_COLOR, 2, 8, 4, WEBGPU_SAMPLE_UINT, WEBGPU_FORMAT_RG32UINT, WEBGPU_CAN_RENDER | WEBGPU_STORES, 0},
	{"rg32sint", 1, 1, 8, 0, WEBGPU_ASPECT_COLOR, 2, 8, 4, WEBGPU_SAMPLE_SINT, WEBGPU_FORMAT_RG32SINT, WEBGPU_CAN_RENDER | WEBGPU_STORES, 0},
	{"rg32float", 1, 1, 8, 0, WEBGPU_ASPECT_COLOR, 2, 8, 4, WEBGPU_SAMPLE_UNFILTERABLE_FLOAT, WEBGPU_FORMAT_RG32FLOAT, WEBGPU_CAN_RENDER | WEBGPU_STORES, 0},
	{"rgba32uint", 1, 1, 16, 0, WEBGPU_ASPECT_COLOR, 4, 16, 4, WEBGPU_SAMPLE_UINT, WEBGPU_FORMAT_RGBA32UINT, WEBGPU_CAN_RENDER | WEBGPU_STORES, 0},
	{"rgba32sint", 1, 1, 16, 0, WEBGPU_ASPECT_COLOR, 4, 16, 4, WEBGPU_SAMPLE_SINT, WEBGPU_FORMAT_RGBA32SINT, WEBGPU_CAN_RENDER | WEBGPU_STORES, 0},
	{"rgba32float", 1, 1, 16, 0, WEBGPU_ASPECT_COLOR, 4, 16, 4, WEBGPU_SAMPLE_UNFILTERABLE_FLOAT, WEBGPU_FORMAT_RGBA32FLOAT, WEBGPU_CAN_RENDER | WEBGPU_STORES, 0},

	/* The packed 32 bit color formats. */
	{"rgb10a2uint", 1, 1, 4, 0, WEBGPU_ASPECT_COLOR, 4, 8, 4, WEBGPU_SAMPLE_UINT, WEBGPU_FORMAT_RGB10A2UINT, WEBGPU_DRAWS, 0},
	{"rgb10a2unorm", 1, 1, 4, 0, WEBGPU_ASPECT_COLOR, 4, 8, 4, WEBGPU_SAMPLE_FLOAT, WEBGPU_FORMAT_RGB10A2UNORM, WEBGPU_BLENDS, 0},
	{"rg11b10ufloat", 1, 1, 4, 0, WEBGPU_ASPECT_COLOR, 3, 8, 4, WEBGPU_SAMPLE_FLOAT, WEBGPU_FORMAT_RG11B10UFLOAT, WEBGPU_BLENDS, 0},
	{"rgb9e5ufloat", 1, 1, 4, 0, WEBGPU_ASPECT_COLOR, 3, 0, 0, WEBGPU_SAMPLE_FLOAT, WEBGPU_FORMAT_RGB9E5UFLOAT, 0, 0},

	/* The depth and stencil formats. */
	{"stencil8", 1, 1, 0, 0, WEBGPU_ASPECT_STENCIL, 0, 0, 0, WEBGPU_SAMPLE_NONE, WEBGPU_FORMAT_STENCIL8, WEBGPU_DRAWS, 0},
	{"depth16unorm", 1, 1, 0, 2, WEBGPU_ASPECT_DEPTH, 0, 0, 0, WEBGPU_SAMPLE_NONE, WEBGPU_FORMAT_DEPTH16UNORM, WEBGPU_DRAWS | WEBGPU_DEPTH_BOTH, 0},
	{"depth32float", 1, 1, 0, 4, WEBGPU_ASPECT_DEPTH, 0, 0, 0, WEBGPU_SAMPLE_NONE, WEBGPU_FORMAT_DEPTH32FLOAT, WEBGPU_DRAWS | WEBGPU_DEPTH_OUT, 0},
	{"depth24plus", 1, 1, 0, 0, WEBGPU_ASPECT_DEPTH, 0, 0, 0, WEBGPU_SAMPLE_NONE, WEBGPU_FORMAT_DEPTH24PLUS, WEBGPU_DRAWS, 0},
	{"depth24plus-stencil8", 1, 1, 0, 0, WEBGPU_ASPECT_DEPTH | WEBGPU_ASPECT_STENCIL, 0, 0, 0, WEBGPU_SAMPLE_NONE, WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8, WEBGPU_DRAWS, 0},
	{"depth32float-stencil8", 1, 1, 0, 4, WEBGPU_ASPECT_DEPTH | WEBGPU_ASPECT_STENCIL, 0, 0, 0, WEBGPU_SAMPLE_NONE, WEBGPU_FORMAT_DEPTH32FLOAT_STENCIL8, WEBGPU_DRAWS | WEBGPU_DEPTH_OUT, WEBGPU_FEATURE_DEPTH32FLOAT_STENCIL8},

	/* The block compressed formats, in blocks of 4 by 4. */
	{"bc1-rgba-unorm", 4, 4, 8, 0, WEBGPU_ASPECT_COLOR, 4, 0, 0, WEBGPU_SAMPLE_FLOAT, WEBGPU_FORMAT_BC1_RGBA_UNORM, 0, WEBGPU_FEATURE_COMPRESSION_BC},
	{"bc1-rgba-unorm-srgb", 4, 4, 8, 0, WEBGPU_ASPECT_COLOR, 4, 0, 0, WEBGPU_SAMPLE_FLOAT, WEBGPU_FORMAT_BC1_RGBA_UNORM, 0, WEBGPU_FEATURE_COMPRESSION_BC},
	{"bc2-rgba-unorm", 4, 4, 16, 0, WEBGPU_ASPECT_COLOR, 4, 0, 0, WEBGPU_SAMPLE_FLOAT, WEBGPU_FORMAT_BC2_RGBA_UNORM, 0, WEBGPU_FEATURE_COMPRESSION_BC},
	{"bc2-rgba-unorm-srgb", 4, 4, 16, 0, WEBGPU_ASPECT_COLOR, 4, 0, 0, WEBGPU_SAMPLE_FLOAT, WEBGPU_FORMAT_BC2_RGBA_UNORM, 0, WEBGPU_FEATURE_COMPRESSION_BC},
	{"bc3-rgba-unorm", 4, 4, 16, 0, WEBGPU_ASPECT_COLOR, 4, 0, 0, WEBGPU_SAMPLE_FLOAT, WEBGPU_FORMAT_BC3_RGBA_UNORM, 0, WEBGPU_FEATURE_COMPRESSION_BC},
	{"bc3-rgba-unorm-srgb", 4, 4, 16, 0, WEBGPU_ASPECT_COLOR, 4, 0, 0, WEBGPU_SAMPLE_FLOAT, WEBGPU_FORMAT_BC3_RGBA_UNORM, 0, WEBGPU_FEATURE_COMPRESSION_BC},
	{"bc4-r-unorm", 4, 4, 8, 0, WEBGPU_ASPECT_COLOR, 1, 0, 0, WEBGPU_SAMPLE_FLOAT, WEBGPU_FORMAT_BC4_R_UNORM, 0, WEBGPU_FEATURE_COMPRESSION_BC},
	{"bc4-r-snorm", 4, 4, 8, 0, WEBGPU_ASPECT_COLOR, 1, 0, 0, WEBGPU_SAMPLE_FLOAT, WEBGPU_FORMAT_BC4_R_SNORM, 0, WEBGPU_FEATURE_COMPRESSION_BC},
	{"bc5-rg-unorm", 4, 4, 16, 0, WEBGPU_ASPECT_COLOR, 2, 0, 0, WEBGPU_SAMPLE_FLOAT, WEBGPU_FORMAT_BC5_RG_UNORM, 0, WEBGPU_FEATURE_COMPRESSION_BC},
	{"bc5-rg-snorm", 4, 4, 16, 0, WEBGPU_ASPECT_COLOR, 2, 0, 0, WEBGPU_SAMPLE_FLOAT, WEBGPU_FORMAT_BC5_RG_SNORM, 0, WEBGPU_FEATURE_COMPRESSION_BC},
	{"bc6h-rgb-ufloat", 4, 4, 16, 0, WEBGPU_ASPECT_COLOR, 3, 0, 0, WEBGPU_SAMPLE_FLOAT, WEBGPU_FORMAT_BC6H_RGB_UFLOAT, 0, WEBGPU_FEATURE_COMPRESSION_BC},
	{"bc6h-rgb-float", 4, 4, 16, 0, WEBGPU_ASPECT_COLOR, 3, 0, 0, WEBGPU_SAMPLE_FLOAT, WEBGPU_FORMAT_BC6H_RGB_FLOAT, 0, WEBGPU_FEATURE_COMPRESSION_BC},
	{"bc7-rgba-unorm", 4, 4, 16, 0, WEBGPU_ASPECT_COLOR, 4, 0, 0, WEBGPU_SAMPLE_FLOAT, WEBGPU_FORMAT_BC7_RGBA_UNORM, 0, WEBGPU_FEATURE_COMPRESSION_BC},
	{"bc7-rgba-unorm-srgb", 4, 4, 16, 0, WEBGPU_ASPECT_COLOR, 4, 0, 0, WEBGPU_SAMPLE_FLOAT, WEBGPU_FORMAT_BC7_RGBA_UNORM, 0, WEBGPU_FEATURE_COMPRESSION_BC}
};

static int webgpu_format_float32(enum webgpu_format format);
static int webgpu_format_core_multisample(enum webgpu_format format);

/*
 * Finds the format of a name as a page writes it.
 *
 * WEBGPU_FORMAT_NONE is reported for a name that is not in the table, the
 * names of formats this implementation does not have among them.
 */
enum webgpu_format
webgpu_format_find(
	const char *name,
	size_t length)
{
	size_t expected;
	uint32_t index;
	int differs;

	/* Compares the name with each row's in turn. */
	for (index = 1; index < WEBGPU_FORMAT_COUNT; index++) {
		expected = strlen(webgpu_formats[index].name);
		if (expected != length)
			continue;

		differs = memcmp(webgpu_formats[index].name, name, length);
		if (differs == 0)
			return (enum webgpu_format)index;
	}

	/* No row has the name. */
	return WEBGPU_FORMAT_NONE;
}

/*
 * Reports the row of a format, or NULL for WEBGPU_FORMAT_NONE and for a value
 * that is not a format.
 */
const struct webgpu_format_info *
webgpu_format_info(
	enum webgpu_format format)
{
	/* A value outside the formats has no row. */
	if (format <= WEBGPU_FORMAT_NONE || format >= WEBGPU_FORMAT_COUNT)
		return NULL;

	/* The row is at the index of the value. */
	return &webgpu_formats[format];
}

/*
 * Reports whether a device with a set of features may use a format: 1 when it
 * may, 0 when the format needs a feature it lacks or is not a format.
 */
int
webgpu_format_allowed(
	enum webgpu_format format,
	uint32_t features)
{
	const struct webgpu_format_info *info;

	/* Finds what the format needs. */
	info = webgpu_format_info(format);
	if (info == NULL)
		return 0;

	/* A format that needs a feature is for devices that hold it. */
	if (info->feature != 0 && (features & info->feature) == 0)
		return 0;

	/* The format is allowed. */
	return 1;
}

/*
 * Reports what a format can do on a device with a set of features, as bits of
 * WEBGPU_CAN_; 0 for a value that is not a format.
 *
 * bgra8unorm with its feature is stored into by writing only, which
 * WEBGPU_CAN_STORE does not tell apart from reading.
 */
uint32_t
webgpu_format_abilities(
	enum webgpu_format format,
	uint32_t features)
{
	const struct webgpu_format_info *info;
	uint32_t abilities;
	int float32;
	int core_only;

	/* Finds what the format can do at most. */
	info = webgpu_format_info(format);
	if (info == NULL)
		return 0;

	abilities = info->abilities;

	/* rg11b10ufloat is drawn into only with its feature. */
	if (format == WEBGPU_FORMAT_RG11B10UFLOAT && (features & WEBGPU_FEATURE_RG11B10_RENDERABLE) == 0)
		abilities &= ~(uint32_t)WEBGPU_BLENDS;

	/* bgra8unorm is stored into with its feature. */
	if (format == WEBGPU_FORMAT_BGRA8UNORM && (features & WEBGPU_FEATURE_BGRA8_STORAGE) != 0)
		abilities |= WEBGPU_CAN_STORE;

	/* The 32 bit float formats blend with their feature. */
	float32 = webgpu_format_float32(format);
	if (float32 && (features & WEBGPU_FEATURE_FLOAT32_BLENDABLE) != 0)
		abilities |= WEBGPU_CAN_BLEND;

	/* A core device has everything above; a compatibility one has less. */
	if ((features & WEBGPU_FEATURE_CORE) != 0)
		return abilities;

	/* The pairs of 32 bit parts are not stored into. */
	if (format == WEBGPU_FORMAT_RG32UINT ||
	    format == WEBGPU_FORMAT_RG32SINT ||
	    format == WEBGPU_FORMAT_RG32FLOAT)
		abilities &= ~(uint32_t)WEBGPU_STORES_BOTH;

	/* The integer formats and two float formats are not multisampled. */
	core_only = webgpu_format_core_multisample(format);
	if (core_only)
		abilities &= ~(uint32_t)WEBGPU_CAN_MULTISAMPLE;

	/* What a compatibility device can do. */
	return abilities;
}

/*
 * Reports the kind of values a shader reads from one aspect of a format:
 * WEBGPU_SAMPLE_NONE when the format has no such single aspect.
 */
enum webgpu_sample_type
webgpu_format_sample(
	enum webgpu_format format,
	uint32_t aspect,
	uint32_t features)
{
	const struct webgpu_format_info *info;
	int float32;

	/* Finds the aspects of the format. */
	info = webgpu_format_info(format);
	if (info == NULL)
		return WEBGPU_SAMPLE_NONE;

	/* The depth aspect reads as depth, the stencil one as an unsigned number. */
	if (aspect == WEBGPU_ASPECT_DEPTH && (info->aspects & WEBGPU_ASPECT_DEPTH) != 0)
		return WEBGPU_SAMPLE_DEPTH;
	if (aspect == WEBGPU_ASPECT_STENCIL && (info->aspects & WEBGPU_ASPECT_STENCIL) != 0)
		return WEBGPU_SAMPLE_UINT;

	/* Only the color aspect of a color format is left. */
	if (aspect != WEBGPU_ASPECT_COLOR || (info->aspects & WEBGPU_ASPECT_COLOR) == 0)
		return WEBGPU_SAMPLE_NONE;

	/* The 32 bit float formats are filtered with their feature. */
	float32 = webgpu_format_float32(format);
	if (float32 && (features & WEBGPU_FEATURE_FLOAT32_FILTERABLE) != 0)
		return WEBGPU_SAMPLE_FLOAT;

	/* The color aspect reads as the row says. */
	return info->sample;
}

/*
 * Reports whether a texture of one format may be viewed in another: 1 when the
 * two are the same, or differ only by -srgb, else 0.
 */
int
webgpu_format_views(
	enum webgpu_format texture,
	enum webgpu_format view)
{
	const struct webgpu_format_info *texture_info;
	const struct webgpu_format_info *view_info;

	/* Finds the row of the texture's format. */
	texture_info = webgpu_format_info(texture);
	if (texture_info == NULL)
		return 0;

	/* Finds the row of the view's format. */
	view_info = webgpu_format_info(view);
	if (view_info == NULL)
		return 0;

	/* The two forms of one layout share the form without -srgb. */
	if (texture_info->unencoded != view_info->unencoded)
		return 0;

	/* The view is allowed. */
	return 1;
}

/* Tells whether a format is one of the three of 32 bit floats. */
static int
webgpu_format_float32(
	enum webgpu_format format)
{
	/* One, two or four parts of 32 bit floats. */
	if (format == WEBGPU_FORMAT_R32FLOAT ||
	    format == WEBGPU_FORMAT_RG32FLOAT ||
	    format == WEBGPU_FORMAT_RGBA32FLOAT)
		return 1;

	/* Not one of them. */
	return 0;
}

/* Tells whether only a core device multisamples a format. */
static int
webgpu_format_core_multisample(
	enum webgpu_format format)
{
	/* The integer formats and two float ones. */
	switch (format) {
	case WEBGPU_FORMAT_R8UINT:
	case WEBGPU_FORMAT_R8SINT:
	case WEBGPU_FORMAT_RG8UINT:
	case WEBGPU_FORMAT_RG8SINT:
	case WEBGPU_FORMAT_RGBA8UINT:
	case WEBGPU_FORMAT_RGBA8SINT:
	case WEBGPU_FORMAT_R16UINT:
	case WEBGPU_FORMAT_R16SINT:
	case WEBGPU_FORMAT_RG16UINT:
	case WEBGPU_FORMAT_RG16SINT:
	case WEBGPU_FORMAT_RGBA16UINT:
	case WEBGPU_FORMAT_RGBA16SINT:
	case WEBGPU_FORMAT_RGB10A2UINT:
	case WEBGPU_FORMAT_RGBA16FLOAT:
	case WEBGPU_FORMAT_R32FLOAT:
		return 1;
	default:
		break;
	}

	/* Both kinds of device multisample it, or neither does. */
	return 0;
}
