/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The formats the executor's surfaces and vertex fetches name.
 *
 * drv_xe_gfx_surface_format() gives a VkFormat's surface format (ENOTSUP
 * for one the executor neither reads nor writes); drv_xe_gfx_vertex_format()
 * the vertex fetcher's entry of a VkFormat (ENOTSUP for one it is not
 * given); drv_xe_gfx_vertex_format_supported() whether there is one; and
 * drv_xe_gfx_texel_buffer_format() the surface format and texel size of
 * a texel buffer's format (ENOTSUP for another); and
 * drv_xe_gfx_format_channels() how many colour channels a format's texel
 * holds.
 */

#ifndef DRIVERS_GPU_XE_VK_VK_FORMAT_H
#define DRIVERS_GPU_XE_VK_VK_FORMAT_H

#include <stdint.h>

/*
 * One vertex attribute format the fetcher reads: the VkFormat, its surface
 * format, how many components it has and whether they are integers (a
 * missing w is then the integer 1, not 1.0).
 */
struct xe_gfx_vertex_format {
	uint32_t vk_format;
	uint32_t surface_format;
	uint32_t components;
	uint32_t integer;
};

int drv_xe_gfx_surface_format(uint32_t format, uint32_t *surface_format);
int drv_xe_gfx_vertex_format(uint32_t format, const struct xe_gfx_vertex_format **entry);
int drv_xe_gfx_vertex_format_supported(uint32_t format);
int drv_xe_gfx_texel_buffer_format(uint32_t format, uint32_t *surface_format, uint32_t *bytes);
uint32_t drv_xe_gfx_format_channels(uint32_t format);

#endif
