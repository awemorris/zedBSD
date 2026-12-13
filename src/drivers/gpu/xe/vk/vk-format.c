/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The formats the executor's surfaces and vertex fetches name (see
 * vk-format.h): each VkFormat's surface format, as the surface state, the
 * render target and the vertex elements give it, and the formats a texel
 * buffer and a vertex buffer may have.
 */

#include "vk-format.h"
#include "vk-gfx.h"

#include <libc/vulkan/vulkan_core.h>

#include <uapi/errno.h>
#include <stdint.h>

/*
 * The surface formats of the VkFormats the render paths read and write.
 *
 * Values referenced: Mesa 25.0.7 src/intel/isl/isl.h (enum isl_format).
 */
#define XE_GFX_SURFACE_R8G8B8A8_UNORM		0x0c7U
#define XE_GFX_SURFACE_B8G8R8A8_UNORM		0x0c0U
#define XE_GFX_SURFACE_R8G8B8A8_UNORM_SRGB	0x0c8U
#define XE_GFX_SURFACE_B8G8R8A8_UNORM_SRGB	0x0c1U
#define XE_GFX_SURFACE_R8G8B8A8_SINT		0x0caU
#define XE_GFX_SURFACE_R8G8B8A8_UINT		0x0cbU
#define XE_GFX_SURFACE_R16_UNORM		0x10aU
#define XE_GFX_SURFACE_R8_UNORM		0x140U
#define XE_GFX_SURFACE_R8G8_UNORM		0x106U
#define XE_GFX_SURFACE_R16G16B16A16_FLOAT	0x084U
#define XE_GFX_SURFACE_R11G11B10_FLOAT	0x0d3U
#define XE_GFX_SURFACE_R32_FLOAT		0x0d8U
#define XE_GFX_SURFACE_R32G32_FLOAT		0x085U
#define XE_GFX_SURFACE_R32G32B32_FLOAT	0x040U
#define XE_GFX_SURFACE_R32G32B32A32_FLOAT	0x000U

/*
 * The 32-bit integer ones, for integer vertex attributes.
 *
 * Values referenced: Mesa 25.0.7 src/intel/isl/isl.h (enum isl_format).
 */
#define XE_GFX_SURFACE_R32_SINT		0x0d6U
#define XE_GFX_SURFACE_R32_UINT		0x0d7U
#define XE_GFX_SURFACE_R32G32_SINT		0x086U
#define XE_GFX_SURFACE_R32G32_UINT		0x087U
#define XE_GFX_SURFACE_R32G32B32_SINT		0x041U
#define XE_GFX_SURFACE_R32G32B32_UINT		0x042U
#define XE_GFX_SURFACE_R32G32B32A32_SINT	0x001U
#define XE_GFX_SURFACE_R32G32B32A32_UINT	0x002U

/*
 * The 8- and 16-bit normalized, signed normalized, integer and half float
 * ones, the 10-bit packed ones and the shared exponent one (sampled only).
 *
 * Values referenced: Mesa 25.0.7 src/intel/isl/isl.h (enum isl_format),
 * src/intel/vulkan/anv_formats.c (the VkFormat of each).
 */
#define XE_GFX_SURFACE_R16G16B16A16_UNORM	0x080U
#define XE_GFX_SURFACE_R16G16B16A16_SNORM	0x081U
#define XE_GFX_SURFACE_R16G16B16A16_SINT	0x082U
#define XE_GFX_SURFACE_R16G16B16A16_UINT	0x083U
#define XE_GFX_SURFACE_R10G10B10A2_UNORM	0x0c2U
#define XE_GFX_SURFACE_R10G10B10A2_UINT	0x0c4U
#define XE_GFX_SURFACE_R8G8B8A8_SNORM		0x0c9U
#define XE_GFX_SURFACE_R16G16_UNORM		0x0ccU
#define XE_GFX_SURFACE_R16G16_SNORM		0x0cdU
#define XE_GFX_SURFACE_R16G16_SINT		0x0ceU
#define XE_GFX_SURFACE_R16G16_UINT		0x0cfU
#define XE_GFX_SURFACE_R16G16_FLOAT		0x0d0U
#define XE_GFX_SURFACE_R9G9B9E5_SHAREDEXP	0x0edU
#define XE_GFX_SURFACE_R8G8_SNORM		0x107U
#define XE_GFX_SURFACE_R8G8_SINT		0x108U
#define XE_GFX_SURFACE_R8G8_UINT		0x109U
#define XE_GFX_SURFACE_R16_SNORM		0x10bU
#define XE_GFX_SURFACE_R16_SINT		0x10cU
#define XE_GFX_SURFACE_R16_UINT		0x10dU
#define XE_GFX_SURFACE_R16_FLOAT		0x10eU
#define XE_GFX_SURFACE_R8_SNORM		0x141U
#define XE_GFX_SURFACE_R8_SINT		0x142U
#define XE_GFX_SURFACE_R8_UINT		0x143U

/*
 * The vertex formats the draw takes: the 32-bit floats and integers, and the
 * 8-, 16- and 10-bit ones libGLESv2 hands the executor (normalized, scaled
 * and integer; 16-bit floats).  Vulkan's A2B10G10R10 packs red in the low
 * bits, the surface format R10G10B10A2.  The table is constant and lives
 * for the kernel's lifetime.
 *
 * Values referenced: Mesa 25.0.7 src/intel/isl/isl.h (enum isl_format),
 * vulkan/anv_formats.c (the Vulkan to surface format table).
 */
static const struct xe_gfx_vertex_format xe_gfx_vertex_formats[] = {
	{ VK_FORMAT_R32_SFLOAT, 0x0d8U, 1U, 0U },
	{ VK_FORMAT_R32G32_SFLOAT, 0x085U, 2U, 0U },
	{ VK_FORMAT_R32G32B32_SFLOAT, 0x040U, 3U, 0U },
	{ VK_FORMAT_R32G32B32A32_SFLOAT, 0x000U, 4U, 0U },
	{ VK_FORMAT_R32_SINT, 0x0d6U, 1U, 1U },
	{ VK_FORMAT_R32_UINT, 0x0d7U, 1U, 1U },
	{ VK_FORMAT_R32G32_SINT, 0x086U, 2U, 1U },
	{ VK_FORMAT_R32G32_UINT, 0x087U, 2U, 1U },
	{ VK_FORMAT_R32G32B32_SINT, 0x041U, 3U, 1U },
	{ VK_FORMAT_R32G32B32_UINT, 0x042U, 3U, 1U },
	{ VK_FORMAT_R32G32B32A32_SINT, 0x001U, 4U, 1U },
	{ VK_FORMAT_R32G32B32A32_UINT, 0x002U, 4U, 1U },
	{ VK_FORMAT_B8G8R8A8_UNORM, 0x0c0U, 4U, 0U },
	{ VK_FORMAT_R8_UNORM, 320U, 1U, 0U },
	{ VK_FORMAT_R8_SNORM, 321U, 1U, 0U },
	{ VK_FORMAT_R8_SINT, 322U, 1U, 1U },
	{ VK_FORMAT_R8_UINT, 323U, 1U, 1U },
	{ VK_FORMAT_R8_SSCALED, 329U, 1U, 0U },
	{ VK_FORMAT_R8_USCALED, 330U, 1U, 0U },
	{ VK_FORMAT_R8G8_UNORM, 262U, 2U, 0U },
	{ VK_FORMAT_R8G8_SNORM, 263U, 2U, 0U },
	{ VK_FORMAT_R8G8_SINT, 264U, 2U, 1U },
	{ VK_FORMAT_R8G8_UINT, 265U, 2U, 1U },
	{ VK_FORMAT_R8G8_SSCALED, 284U, 2U, 0U },
	{ VK_FORMAT_R8G8_USCALED, 285U, 2U, 0U },
	{ VK_FORMAT_R8G8B8_UNORM, 403U, 3U, 0U },
	{ VK_FORMAT_R8G8B8_SNORM, 404U, 3U, 0U },
	{ VK_FORMAT_R8G8B8_SSCALED, 405U, 3U, 0U },
	{ VK_FORMAT_R8G8B8_USCALED, 406U, 3U, 0U },
	{ VK_FORMAT_R8G8B8_UINT, 456U, 3U, 1U },
	{ VK_FORMAT_R8G8B8_SINT, 457U, 3U, 1U },
	{ VK_FORMAT_R8G8B8A8_UNORM, 199U, 4U, 0U },
	{ VK_FORMAT_R8G8B8A8_SNORM, 201U, 4U, 0U },
	{ VK_FORMAT_R8G8B8A8_SINT, 202U, 4U, 1U },
	{ VK_FORMAT_R8G8B8A8_UINT, 203U, 4U, 1U },
	{ VK_FORMAT_R8G8B8A8_SSCALED, 244U, 4U, 0U },
	{ VK_FORMAT_R8G8B8A8_USCALED, 245U, 4U, 0U },
	{ VK_FORMAT_R16_UNORM, 266U, 1U, 0U },
	{ VK_FORMAT_R16_SNORM, 267U, 1U, 0U },
	{ VK_FORMAT_R16_SINT, 268U, 1U, 1U },
	{ VK_FORMAT_R16_UINT, 269U, 1U, 1U },
	{ VK_FORMAT_R16_SFLOAT, 270U, 1U, 0U },
	{ VK_FORMAT_R16_SSCALED, 286U, 1U, 0U },
	{ VK_FORMAT_R16_USCALED, 287U, 1U, 0U },
	{ VK_FORMAT_R16G16_UNORM, 204U, 2U, 0U },
	{ VK_FORMAT_R16G16_SNORM, 205U, 2U, 0U },
	{ VK_FORMAT_R16G16_SINT, 206U, 2U, 1U },
	{ VK_FORMAT_R16G16_UINT, 207U, 2U, 1U },
	{ VK_FORMAT_R16G16_SFLOAT, 208U, 2U, 0U },
	{ VK_FORMAT_R16G16_SSCALED, 246U, 2U, 0U },
	{ VK_FORMAT_R16G16_USCALED, 247U, 2U, 0U },
	{ VK_FORMAT_R16G16B16_SFLOAT, 411U, 3U, 0U },
	{ VK_FORMAT_R16G16B16_UNORM, 412U, 3U, 0U },
	{ VK_FORMAT_R16G16B16_SNORM, 413U, 3U, 0U },
	{ VK_FORMAT_R16G16B16_SSCALED, 414U, 3U, 0U },
	{ VK_FORMAT_R16G16B16_USCALED, 415U, 3U, 0U },
	{ VK_FORMAT_R16G16B16_UINT, 432U, 3U, 1U },
	{ VK_FORMAT_R16G16B16_SINT, 433U, 3U, 1U },
	{ VK_FORMAT_R16G16B16A16_UNORM, 128U, 4U, 0U },
	{ VK_FORMAT_R16G16B16A16_SNORM, 129U, 4U, 0U },
	{ VK_FORMAT_R16G16B16A16_SINT, 130U, 4U, 1U },
	{ VK_FORMAT_R16G16B16A16_UINT, 131U, 4U, 1U },
	{ VK_FORMAT_R16G16B16A16_SFLOAT, 132U, 4U, 0U },
	{ VK_FORMAT_R16G16B16A16_SSCALED, 147U, 4U, 0U },
	{ VK_FORMAT_R16G16B16A16_USCALED, 148U, 4U, 0U },
	{ VK_FORMAT_A2B10G10R10_UNORM_PACK32, 194U, 4U, 0U },
	{ VK_FORMAT_A2B10G10R10_UINT_PACK32, 196U, 4U, 1U },
	{ VK_FORMAT_A2B10G10R10_SNORM_PACK32, 435U, 4U, 0U },
	{ VK_FORMAT_A2B10G10R10_USCALED_PACK32, 436U, 4U, 0U },
	{ VK_FORMAT_A2B10G10R10_SSCALED_PACK32, 437U, 4U, 0U },
};

/*
 * Reports whether the vertex fetcher reads a format.
 *
 * The device's format properties claim the vertex buffer feature for these
 * formats, so a client binds its buffer objects as they are instead of
 * copying the vertices out of its own bytes first.  Returns 1 for a format
 * in the fetcher's table and 0 for any other.
 */
int
drv_xe_gfx_vertex_format_supported(
	uint32_t format)
{
	const struct xe_gfx_vertex_format *entry;
	int error;

	/* Looks the format up in the fetcher's table. */
	error = drv_xe_gfx_vertex_format(format, &entry);
	if (error != 0)
		return 0;

	/* Succeeded: the fetcher reads the format. */
	return 1;
}

/*
 * Finds the surface format and the texel size of a texel buffer's format.
 *
 * A uniform texel buffer is a buffer surface the sampler reads with the ld
 * message; its formats are the ones the surface state names whose texel
 * size is known here.  Returns 0, or ENOTSUP for any other format.
 */
int
drv_xe_gfx_texel_buffer_format(
	uint32_t format,
	uint32_t *surface_format,
	uint32_t *bytes)
{
	int error;

	/* The texel's size; a format of another size is not a texel buffer's here. */
	switch (format) {
	case VK_FORMAT_R8_UNORM:
		*bytes = 1U;
		break;
	case VK_FORMAT_R8G8_UNORM:
		*bytes = 2U;
		break;
	case VK_FORMAT_R8G8B8A8_UNORM:
	case VK_FORMAT_R8G8B8A8_SINT:
	case VK_FORMAT_R8G8B8A8_UINT:
	case VK_FORMAT_R32_SFLOAT:
	case VK_FORMAT_R32_SINT:
	case VK_FORMAT_R32_UINT:
		*bytes = 4U;
		break;
	case VK_FORMAT_R16G16B16A16_SFLOAT:
	case VK_FORMAT_R32G32_SFLOAT:
	case VK_FORMAT_R32G32_SINT:
	case VK_FORMAT_R32G32_UINT:
		*bytes = 8U;
		break;
	case VK_FORMAT_R32G32B32_SFLOAT:
	case VK_FORMAT_R32G32B32_SINT:
	case VK_FORMAT_R32G32B32_UINT:
		*bytes = 12U;
		break;
	case VK_FORMAT_R32G32B32A32_SFLOAT:
	case VK_FORMAT_R32G32B32A32_SINT:
	case VK_FORMAT_R32G32B32A32_UINT:
		*bytes = 16U;
		break;
	default:
		return ENOTSUP;
	}

	/* The surface format the surface state names it by. */
	error = drv_xe_gfx_surface_format(format, surface_format);
	if (error != 0)
		return ENOTSUP;

	/* Succeeded: the format is a texel buffer's. */
	return 0;
}

/*
 * Reports how many colour channels a format's texel holds, in order from
 * red: one for the R formats and for the depth and stencil formats (read
 * as the one value they hold), two for the RG formats, three for the RGB
 * and shared exponent ones, four for any other.
 */
uint32_t
drv_xe_gfx_format_channels(
	uint32_t format)
{
	/* The formats of fewer than four channels. */
	switch (format) {
	case VK_FORMAT_R8_UNORM:
	case VK_FORMAT_R8_SNORM:
	case VK_FORMAT_R8_UINT:
	case VK_FORMAT_R8_SINT:
	case VK_FORMAT_R16_UNORM:
	case VK_FORMAT_R16_SNORM:
	case VK_FORMAT_R16_UINT:
	case VK_FORMAT_R16_SINT:
	case VK_FORMAT_R16_SFLOAT:
	case VK_FORMAT_R32_UINT:
	case VK_FORMAT_R32_SINT:
	case VK_FORMAT_R32_SFLOAT:
	case VK_FORMAT_D16_UNORM:
	case VK_FORMAT_D32_SFLOAT:
	case VK_FORMAT_D32_SFLOAT_S8_UINT:
	case VK_FORMAT_S8_UINT:
		return 1U;
	case VK_FORMAT_R8G8_UNORM:
	case VK_FORMAT_R8G8_SNORM:
	case VK_FORMAT_R8G8_UINT:
	case VK_FORMAT_R8G8_SINT:
	case VK_FORMAT_R16G16_UNORM:
	case VK_FORMAT_R16G16_SNORM:
	case VK_FORMAT_R16G16_UINT:
	case VK_FORMAT_R16G16_SINT:
	case VK_FORMAT_R16G16_SFLOAT:
	case VK_FORMAT_R32G32_UINT:
	case VK_FORMAT_R32G32_SINT:
	case VK_FORMAT_R32G32_SFLOAT:
		return 2U;
	case VK_FORMAT_B10G11R11_UFLOAT_PACK32:
	case VK_FORMAT_E5B9G9R9_UFLOAT_PACK32:
	case VK_FORMAT_R32G32B32_UINT:
	case VK_FORMAT_R32G32B32_SINT:
	case VK_FORMAT_R32G32B32_SFLOAT:
		return 3U;
	default:
		/* Succeeded: four channels. */
		return 4U;
	}
}

/* Translates a VkFormat to its genxml SURFACE_FORMAT; ENOTSUP for any other format. */
int
drv_xe_gfx_surface_format(
	uint32_t format,
	uint32_t *surface_format)
{
	/* Picks the surface format of each supported VkFormat. */
	switch (format) {
	case VK_FORMAT_R8G8B8A8_UNORM:
		*surface_format = XE_GFX_SURFACE_R8G8B8A8_UNORM;
		return 0;
	case VK_FORMAT_B8G8R8A8_UNORM:
		*surface_format = XE_GFX_SURFACE_B8G8R8A8_UNORM;
		return 0;
	case VK_FORMAT_R8G8B8A8_SRGB:
		*surface_format = XE_GFX_SURFACE_R8G8B8A8_UNORM_SRGB;
		return 0;
	case VK_FORMAT_B8G8R8A8_SRGB:
		*surface_format = XE_GFX_SURFACE_B8G8R8A8_UNORM_SRGB;
		return 0;
	case VK_FORMAT_R8G8B8A8_SINT:
		*surface_format = XE_GFX_SURFACE_R8G8B8A8_SINT;
		return 0;
	case VK_FORMAT_R8G8B8A8_UINT:
		*surface_format = XE_GFX_SURFACE_R8G8B8A8_UINT;
		return 0;
	case VK_FORMAT_R32_SFLOAT:
		*surface_format = XE_GFX_SURFACE_R32_FLOAT;
		return 0;
	case VK_FORMAT_R8_UNORM:
		*surface_format = XE_GFX_SURFACE_R8_UNORM;
		return 0;
	case VK_FORMAT_R8G8_UNORM:
		*surface_format = XE_GFX_SURFACE_R8G8_UNORM;
		return 0;
	case VK_FORMAT_R16G16B16A16_SFLOAT:
		*surface_format = XE_GFX_SURFACE_R16G16B16A16_FLOAT;
		return 0;
	case VK_FORMAT_B10G11R11_UFLOAT_PACK32:
		*surface_format = XE_GFX_SURFACE_R11G11B10_FLOAT;
		return 0;
	case VK_FORMAT_R32G32_SFLOAT:
		*surface_format = XE_GFX_SURFACE_R32G32_FLOAT;
		return 0;
	case VK_FORMAT_R32G32B32_SFLOAT:
		*surface_format = XE_GFX_SURFACE_R32G32B32_FLOAT;
		return 0;
	case VK_FORMAT_R32G32B32A32_SFLOAT:
		*surface_format = XE_GFX_SURFACE_R32G32B32A32_FLOAT;
		return 0;
	default:
		break;
	}

	/* The 8- and 16-bit and the packed formats, each its own surface format. */
	switch (format) {
	case VK_FORMAT_R16_UNORM:
		*surface_format = XE_GFX_SURFACE_R16_UNORM;
		return 0;
	case VK_FORMAT_R16_SNORM:
		*surface_format = XE_GFX_SURFACE_R16_SNORM;
		return 0;
	case VK_FORMAT_R16_UINT:
		*surface_format = XE_GFX_SURFACE_R16_UINT;
		return 0;
	case VK_FORMAT_R16_SINT:
		*surface_format = XE_GFX_SURFACE_R16_SINT;
		return 0;
	case VK_FORMAT_R16_SFLOAT:
		*surface_format = XE_GFX_SURFACE_R16_FLOAT;
		return 0;
	case VK_FORMAT_R16G16_UNORM:
		*surface_format = XE_GFX_SURFACE_R16G16_UNORM;
		return 0;
	case VK_FORMAT_R16G16_SNORM:
		*surface_format = XE_GFX_SURFACE_R16G16_SNORM;
		return 0;
	case VK_FORMAT_R16G16_UINT:
		*surface_format = XE_GFX_SURFACE_R16G16_UINT;
		return 0;
	case VK_FORMAT_R16G16_SINT:
		*surface_format = XE_GFX_SURFACE_R16G16_SINT;
		return 0;
	case VK_FORMAT_R16G16_SFLOAT:
		*surface_format = XE_GFX_SURFACE_R16G16_FLOAT;
		return 0;
	case VK_FORMAT_R16G16B16A16_UNORM:
		*surface_format = XE_GFX_SURFACE_R16G16B16A16_UNORM;
		return 0;
	case VK_FORMAT_R16G16B16A16_SNORM:
		*surface_format = XE_GFX_SURFACE_R16G16B16A16_SNORM;
		return 0;
	case VK_FORMAT_R16G16B16A16_UINT:
		*surface_format = XE_GFX_SURFACE_R16G16B16A16_UINT;
		return 0;
	case VK_FORMAT_R16G16B16A16_SINT:
		*surface_format = XE_GFX_SURFACE_R16G16B16A16_SINT;
		return 0;
	case VK_FORMAT_R8_SNORM:
		*surface_format = XE_GFX_SURFACE_R8_SNORM;
		return 0;
	case VK_FORMAT_R8_UINT:
		*surface_format = XE_GFX_SURFACE_R8_UINT;
		return 0;
	case VK_FORMAT_R8_SINT:
		*surface_format = XE_GFX_SURFACE_R8_SINT;
		return 0;
	case VK_FORMAT_R8G8_SNORM:
		*surface_format = XE_GFX_SURFACE_R8G8_SNORM;
		return 0;
	case VK_FORMAT_R8G8_UINT:
		*surface_format = XE_GFX_SURFACE_R8G8_UINT;
		return 0;
	case VK_FORMAT_R8G8_SINT:
		*surface_format = XE_GFX_SURFACE_R8G8_SINT;
		return 0;
	case VK_FORMAT_R8G8B8A8_SNORM:
		*surface_format = XE_GFX_SURFACE_R8G8B8A8_SNORM;
		return 0;
	case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
		*surface_format = XE_GFX_SURFACE_R10G10B10A2_UNORM;
		return 0;
	case VK_FORMAT_A2B10G10R10_UINT_PACK32:
		*surface_format = XE_GFX_SURFACE_R10G10B10A2_UINT;
		return 0;
	case VK_FORMAT_E5B9G9R9_UFLOAT_PACK32:
		*surface_format = XE_GFX_SURFACE_R9G9B9E5_SHAREDEXP;
		return 0;
	default:
		break;
	}

	/* The 32-bit integers, delivered to the vertex kernel bit for bit. */
	switch (format) {
	case VK_FORMAT_R32_SINT:
		*surface_format = XE_GFX_SURFACE_R32_SINT;
		return 0;
	case VK_FORMAT_R32_UINT:
		*surface_format = XE_GFX_SURFACE_R32_UINT;
		return 0;
	case VK_FORMAT_R32G32_SINT:
		*surface_format = XE_GFX_SURFACE_R32G32_SINT;
		return 0;
	case VK_FORMAT_R32G32_UINT:
		*surface_format = XE_GFX_SURFACE_R32G32_UINT;
		return 0;
	case VK_FORMAT_R32G32B32_SINT:
		*surface_format = XE_GFX_SURFACE_R32G32B32_SINT;
		return 0;
	case VK_FORMAT_R32G32B32_UINT:
		*surface_format = XE_GFX_SURFACE_R32G32B32_UINT;
		return 0;
	case VK_FORMAT_R32G32B32A32_SINT:
		*surface_format = XE_GFX_SURFACE_R32G32B32A32_SINT;
		return 0;
	case VK_FORMAT_R32G32B32A32_UINT:
		*surface_format = XE_GFX_SURFACE_R32G32B32A32_UINT;
		return 0;
	default:
		break;
	}

	/* Any other format. */
	return ENOTSUP;
}

/* Finds the vertex format of a VkFormat in the table; ENOTSUP for a format the fetcher is not given. */
int
drv_xe_gfx_vertex_format(
	uint32_t format,
	const struct xe_gfx_vertex_format **entry)
{
	uint32_t index;

	/* Looks the format up. */
	for (index = 0U; index < sizeof(xe_gfx_vertex_formats) / sizeof(xe_gfx_vertex_formats[0]); index++) {
		if (xe_gfx_vertex_formats[index].vk_format == format) {
			/* Succeeded: the format's entry. */
			*entry = &xe_gfx_vertex_formats[index];
			return 0;
		}
	}

	/* Any other format. */
	return ENOTSUP;
}

/*
 * Gives the format a copy moves a format's texels in, so that every bit
 * arrives as it was: the unsigned integer format of as many bits, with
 * four channels where the texel has them (8 bits R8_UINT, 16 R8G8_UINT, 32
 * R8G8B8A8_UINT, 64 R16G16B16A16_UINT, 128 R32G32B32A32_UINT).  The sampler
 * and the render target then move the integers untouched: no
 * normalization, no float conversion (which turns a NaN into another one),
 * no red-blue exchange of a BGRA format, no sRGB encoding.  A format of
 * another texel size, and the depth and stencil formats (copied through the
 * planes' own surfaces), are returned as they are.  Only a blit converts a
 * format.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/blorp/blorp_blit.c
 * (get_copy_format_for_bpb, blorp_copy_get_formats: a copy of colour
 * surfaces views both sides as the UINT format of their bits per texel).
 */
uint32_t
drv_xe_gfx_copy_format(
	uint32_t format)
{
	/* The depth and stencil formats are copied as the planes they are. */
	switch (format) {
	case VK_FORMAT_D16_UNORM:
	case VK_FORMAT_D32_SFLOAT:
	case VK_FORMAT_D32_SFLOAT_S8_UINT:
	case VK_FORMAT_S8_UINT:
		return format;
	default:
		break;
	}

	/* A colour texel moves as the integer format of its size. */
	switch (drv_xe_gfx_format_bytes(format)) {
	case 1U:
		return VK_FORMAT_R8_UINT;
	case 2U:
		return VK_FORMAT_R8G8_UINT;
	case 4U:
		return VK_FORMAT_R8G8B8A8_UINT;
	case 8U:
		return VK_FORMAT_R16G16B16A16_UINT;
	case 16U:
		return VK_FORMAT_R32G32B32A32_UINT;
	default:
		/* Succeeded: a texel of a size the executor does not lay out keeps its format. */
		return format;
	}
}
