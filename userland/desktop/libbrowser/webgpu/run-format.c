/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The VkFormat behind each texture format of WebGPU, and whether the GPU can
 * do with it what WebGPU lets a page do (webgpu_format_abilities).  depth24plus
 * and stencil8 may be held in a larger format, as WebGPU allows.
 */

#include "webgpu/run-internal.h"

#include <string.h>

/* The most VkFormats one texture format may be held in. */
#define RUN_CANDIDATES	3U

/* The sample count of WebGPU's multisampling. */
#define RUN_SAMPLES	VK_SAMPLE_COUNT_4_BIT

/* The features a format may belong to, all of them a device of a level may be asked to have. */
#define RUN_FORMAT_FEATURES	(WEBGPU_FEATURE_COMPRESSION_BC | WEBGPU_FEATURE_DEPTH32FLOAT_STENCIL8)

/* The VkFormats of one texture format, in the order they are preferred; VK_FORMAT_UNDEFINED ends the row. */
struct run_format_row {
	VkFormat candidates[RUN_CANDIDATES];
};

/*
 * One row per texture format, in the order of enum webgpu_format.  The table
 * is constant.
 */
static const struct run_format_row run_format_rows[WEBGPU_FORMAT_COUNT] = {
	{{VK_FORMAT_UNDEFINED}},

	/* The 8 bit color formats. */
	{{VK_FORMAT_R8_UNORM}},
	{{VK_FORMAT_R8_SNORM}},
	{{VK_FORMAT_R8_UINT}},
	{{VK_FORMAT_R8_SINT}},
	{{VK_FORMAT_R8G8_UNORM}},
	{{VK_FORMAT_R8G8_SNORM}},
	{{VK_FORMAT_R8G8_UINT}},
	{{VK_FORMAT_R8G8_SINT}},

	/* The 32 bit color formats of four 8 bit parts. */
	{{VK_FORMAT_R8G8B8A8_UNORM}},
	{{VK_FORMAT_R8G8B8A8_SRGB}},
	{{VK_FORMAT_R8G8B8A8_SNORM}},
	{{VK_FORMAT_R8G8B8A8_UINT}},
	{{VK_FORMAT_R8G8B8A8_SINT}},
	{{VK_FORMAT_B8G8R8A8_UNORM}},
	{{VK_FORMAT_B8G8R8A8_SRGB}},

	/* The 16 bit color formats and their pairs and fours. */
	{{VK_FORMAT_R16_UINT}},
	{{VK_FORMAT_R16_SINT}},
	{{VK_FORMAT_R16_SFLOAT}},
	{{VK_FORMAT_R16G16_UINT}},
	{{VK_FORMAT_R16G16_SINT}},
	{{VK_FORMAT_R16G16_SFLOAT}},
	{{VK_FORMAT_R16G16B16A16_UINT}},
	{{VK_FORMAT_R16G16B16A16_SINT}},
	{{VK_FORMAT_R16G16B16A16_SFLOAT}},

	/* The 32 bit color formats and their pairs and fours. */
	{{VK_FORMAT_R32_UINT}},
	{{VK_FORMAT_R32_SINT}},
	{{VK_FORMAT_R32_SFLOAT}},
	{{VK_FORMAT_R32G32_UINT}},
	{{VK_FORMAT_R32G32_SINT}},
	{{VK_FORMAT_R32G32_SFLOAT}},
	{{VK_FORMAT_R32G32B32A32_UINT}},
	{{VK_FORMAT_R32G32B32A32_SINT}},
	{{VK_FORMAT_R32G32B32A32_SFLOAT}},

	/* The packed 32 bit color formats. */
	{{VK_FORMAT_A2B10G10R10_UINT_PACK32}},
	{{VK_FORMAT_A2B10G10R10_UNORM_PACK32}},
	{{VK_FORMAT_B10G11R11_UFLOAT_PACK32}},
	{{VK_FORMAT_E5B9G9R9_UFLOAT_PACK32}},

	/* The depth and stencil formats; stencil8 and depth24plus-stencil8 may carry more bits. */
	{{VK_FORMAT_S8_UINT, VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT}},
	{{VK_FORMAT_D16_UNORM}},
	{{VK_FORMAT_D32_SFLOAT}},
	{{VK_FORMAT_D32_SFLOAT}},
	{{VK_FORMAT_D32_SFLOAT_S8_UINT, VK_FORMAT_D24_UNORM_S8_UINT}},
	{{VK_FORMAT_D32_SFLOAT_S8_UINT}},

	/* The block compressed formats. */
	{{VK_FORMAT_BC1_RGBA_UNORM_BLOCK}},
	{{VK_FORMAT_BC1_RGBA_SRGB_BLOCK}},
	{{VK_FORMAT_BC2_UNORM_BLOCK}},
	{{VK_FORMAT_BC2_SRGB_BLOCK}},
	{{VK_FORMAT_BC3_UNORM_BLOCK}},
	{{VK_FORMAT_BC3_SRGB_BLOCK}},
	{{VK_FORMAT_BC4_UNORM_BLOCK}},
	{{VK_FORMAT_BC4_SNORM_BLOCK}},
	{{VK_FORMAT_BC5_UNORM_BLOCK}},
	{{VK_FORMAT_BC5_SNORM_BLOCK}},
	{{VK_FORMAT_BC6H_UFLOAT_BLOCK}},
	{{VK_FORMAT_BC6H_SFLOAT_BLOCK}},
	{{VK_FORMAT_BC7_UNORM_BLOCK}},
	{{VK_FORMAT_BC7_SRGB_BLOCK}}
};

static VkFormat run_choose(VkPhysicalDevice physical, enum webgpu_format format, uint32_t features);
static int run_gives(VkPhysicalDevice physical, VkFormat vulkan, enum webgpu_format format, uint32_t features);
static int run_has(VkPhysicalDevice physical, VkFormat vulkan, VkFormatFeatureFlags needed);
static int run_multisamples(VkPhysicalDevice physical, VkFormat vulkan, VkImageUsageFlags attachment);

/*
 * Chooses the VkFormat of each texture format on a GPU, and tells which levels
 * lack a format and which optional features the formats give.
 */
void
webgpu_run_formats(
	VkPhysicalDevice physical,
	struct webgpu_run_formats *formats)
{
	static const enum webgpu_format floats[] = {
		WEBGPU_FORMAT_R32FLOAT,
		WEBGPU_FORMAT_RG32FLOAT,
		WEBGPU_FORMAT_RGBA32FLOAT
	};
	const uint32_t core = WEBGPU_FEATURE_CORE | WEBGPU_FEATURE_COMPRESSION_BC;
	const uint32_t compatibility = WEBGPU_FEATURE_COMPRESSION_BC;
	enum webgpu_format format;
	VkFormat vulkan;
	uint32_t index;
	int filterable;
	int blendable;
	int allowed;
	int gives;

	/* Each format: the one chosen, and whether each level has it. */
	memset(formats, 0, sizeof(*formats));
	for (index = 1U; index < WEBGPU_FORMAT_COUNT; index++) {
		format = (enum webgpu_format)index;
		vulkan = run_choose(physical, format, core | RUN_FORMAT_FEATURES);
		if (vulkan == VK_FORMAT_UNDEFINED)
			vulkan = run_choose(physical, format, compatibility | RUN_FORMAT_FEATURES);
		formats->chosen[index] = vulkan;

		/* A core device's formats. */
		allowed = webgpu_format_allowed(format, core);
		if (allowed) {
			gives = run_gives(physical, vulkan, format, core);
			if (!gives)
				formats->lacking |= WEBGPU_RUN_LACKS_CORE_FORMATS;
		}

		/* A compatibility device's. */
		allowed = webgpu_format_allowed(format, compatibility);
		if (allowed) {
			gives = run_gives(physical, vulkan, format, compatibility);
			if (!gives)
				formats->lacking |= WEBGPU_RUN_LACKS_COMPAT_FORMATS;
		}
	}

	/* depth32float-stencil8 as a feature of its own. */
	gives = run_gives(physical, formats->chosen[WEBGPU_FORMAT_DEPTH32FLOAT_STENCIL8], WEBGPU_FORMAT_DEPTH32FLOAT_STENCIL8, core | WEBGPU_FEATURE_DEPTH32FLOAT_STENCIL8);
	if (gives)
		formats->optional |= WEBGPU_FEATURE_DEPTH32FLOAT_STENCIL8;

	/* rg11b10ufloat drawn into and blended. */
	gives = run_gives(physical, formats->chosen[WEBGPU_FORMAT_RG11B10UFLOAT], WEBGPU_FORMAT_RG11B10UFLOAT, core | WEBGPU_FEATURE_RG11B10_RENDERABLE);
	if (gives)
		formats->optional |= WEBGPU_FEATURE_RG11B10_RENDERABLE;

	/* The 32 bit float formats filtered and blended, all three or none. */
	filterable = 1;
	blendable = 1;
	for (index = 0U; index < sizeof(floats) / sizeof(floats[0]); index++) {
		vulkan = formats->chosen[floats[index]];
		gives = run_has(physical, vulkan, VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT);
		if (!gives)
			filterable = 0;
		gives = run_has(physical, vulkan, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT);
		if (!gives)
			blendable = 0;
	}

	/* The two features of the float formats. */
	if (filterable)
		formats->optional |= WEBGPU_FEATURE_FLOAT32_FILTERABLE;
	if (blendable)
		formats->optional |= WEBGPU_FEATURE_FLOAT32_BLENDABLE;
}

/*
 * Reports the VkFormat that holds a texture format on the run's GPU, or
 * VK_FORMAT_UNDEFINED.
 */
VkFormat
webgpu_run_format(
	const struct webgpu_run *run,
	enum webgpu_format format)
{
	/* A value outside the formats has none. */
	if (format <= WEBGPU_FORMAT_NONE || format >= WEBGPU_FORMAT_COUNT)
		return VK_FORMAT_UNDEFINED;

	/* The one chosen at the opening. */
	return run->formats[format];
}

/* The first candidate that gives a format everything a set of features lets it do. */
static VkFormat
run_choose(
	VkPhysicalDevice physical,
	enum webgpu_format format,
	uint32_t features)
{
	VkFormat vulkan;
	uint32_t index;
	int gives;

	/* Tries the candidates in order. */
	for (index = 0U; index < RUN_CANDIDATES; index++) {
		vulkan = run_format_rows[format].candidates[index];
		if (vulkan == VK_FORMAT_UNDEFINED)
			break;
		gives = run_gives(physical, vulkan, format, features);
		if (gives)
			return vulkan;
	}

	/* None serves. */
	return VK_FORMAT_UNDEFINED;
}

/* Tells whether a VkFormat gives a texture format everything WebGPU lets a page do with it under a set of features. */
static int
run_gives(
	VkPhysicalDevice physical,
	VkFormat vulkan,
	enum webgpu_format format,
	uint32_t features)
{
	const struct webgpu_format_info *info;
	VkFormatFeatureFlags needed;
	VkImageUsageFlags attachment;
	uint32_t abilities;
	int color;
	int has;

	/* Nothing serves no format. */
	if (vulkan == VK_FORMAT_UNDEFINED)
		return 0;

	/* What the page may do with the format. */
	info = webgpu_format_info(format);
	abilities = webgpu_format_abilities(format, features);
	color = 0;
	if ((info->aspects & WEBGPU_ASPECT_COLOR) != 0U)
		color = 1;

	/* Every format is sampled; a float one is filtered. */
	needed = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
	if (info->sample == WEBGPU_SAMPLE_FLOAT)
		needed |= VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;

	/* Drawing into it, with blending, and storing into it. */
	attachment = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
	if (!color)
		attachment = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
	if ((abilities & WEBGPU_CAN_RENDER) != 0U) {
		if (color)
			needed |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
		else
			needed |= VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
	}

	if ((abilities & WEBGPU_CAN_BLEND) != 0U)
		needed |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT;
	if ((abilities & WEBGPU_CAN_STORE) != 0U)
		needed |= VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
	has = run_has(physical, vulkan, needed);
	if (!has)
		return 0;

	/* Four samples of it. */
	if ((abilities & WEBGPU_CAN_MULTISAMPLE) != 0U) {
		has = run_multisamples(physical, vulkan, attachment);
		if (!has)
			return 0;
	}

	/* Succeeded: all there. */
	return 1;
}

/* Tells whether an optimally tiled image of a VkFormat has every one of the features. */
static int
run_has(
	VkPhysicalDevice physical,
	VkFormat vulkan,
	VkFormatFeatureFlags needed)
{
	VkFormatProperties properties;

	/* Nothing has nothing. */
	if (vulkan == VK_FORMAT_UNDEFINED)
		return 0;

	/* What the GPU says of the format. */
	vkGetPhysicalDeviceFormatProperties(physical, vulkan, &properties);
	if ((properties.optimalTilingFeatures & needed) != needed)
		return 0;

	/* Succeeded: all of them. */
	return 1;
}

/* Tells whether a 2D image of a VkFormat that is drawn into and sampled may have four samples. */
static int
run_multisamples(
	VkPhysicalDevice physical,
	VkFormat vulkan,
	VkImageUsageFlags attachment)
{
	VkImageFormatProperties properties;
	VkResult result;

	/* What the GPU says of such an image. */
	result = vkGetPhysicalDeviceImageFormatProperties(physical, vulkan, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, attachment | VK_IMAGE_USAGE_SAMPLED_BIT, 0U, &properties);
	if (result != VK_SUCCESS)
		return 0;
	if ((properties.sampleCounts & RUN_SAMPLES) == 0U)
		return 0;

	/* Succeeded: four samples. */
	return 1;
}
