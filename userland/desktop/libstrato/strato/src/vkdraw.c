/* -*- tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * StratoHAL
 * Vulkan 2D sprite renderer
 */

/*-
 * SPDX-License-Identifier: Zlib
 *
 * Copyright (C) 2026 Awe Morris
 *
 * This software is provided 'as-is', without any express or implied
 * warranty. In no event will the authors be held liable for any damages
 * arising from the use of this software.
 *
 * Permission is granted to anyone to use this software for any purpose,
 * including commercial applications, and to alter it and redistribute it
 * freely, subject to the following restrictions:
 *
 * 1. The origin of this software must not be misrepresented; you must not
 *      claim that you wrote the original software. If you use this software
 *      in a product, an acknowledgment in the product documentation would be
 *      appreciated but is not required.
 * 2. Altered source versions must be plainly marked as such, and must not be
 *      misrepresented as being the original software.
 * 3. This notice may not be removed or altered from any source distribution.
 */

#include "vkrender-private.h"

/* The 2D rendering layer table. */
const struct vkrender_layer vkdraw_layer = {
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL
};

/*
 * Chooses the Vulkan texture format matching the pixel byte order and endianness.
 */
VkFormat
vkrender_choose_texture_format(
	int order_rgba,
	int big_endian)
{
	if (order_rgba != 0) {
		if (big_endian != 0)
			return VK_FORMAT_A8B8G8R8_UNORM_PACK32;

		return VK_FORMAT_R8G8B8A8_UNORM;
	}

	if (big_endian != 0)
		return VK_FORMAT_UNDEFINED;

	return VK_FORMAT_B8G8R8A8_UNORM;
}

/*
 * Tells the renderer that an image's pixels changed.
 */
void
vulkan_notify_image_update(
	struct hal_image *img)
{
	UNUSED_PARAMETER(img);
}

/*
 * Tells the renderer that an image is going away.
 */
void
vulkan_notify_image_free(
	struct hal_image *img)
{
	UNUSED_PARAMETER(img);
}

void vulkan_render_image_normal(int dst_left, int dst_top, int dst_width, int dst_height, struct hal_image *src_image, int src_left, int src_top, int src_width, int src_height, int alpha) { UNUSED_PARAMETER(dst_left); UNUSED_PARAMETER(dst_top); UNUSED_PARAMETER(dst_width); UNUSED_PARAMETER(dst_height); UNUSED_PARAMETER(src_image); UNUSED_PARAMETER(src_left); UNUSED_PARAMETER(src_top); UNUSED_PARAMETER(src_width); UNUSED_PARAMETER(src_height); UNUSED_PARAMETER(alpha); }
void vulkan_render_image_add(int dst_left, int dst_top, int dst_width, int dst_height, struct hal_image *src_image, int src_left, int src_top, int src_width, int src_height, int alpha) { UNUSED_PARAMETER(dst_left); UNUSED_PARAMETER(dst_top); UNUSED_PARAMETER(dst_width); UNUSED_PARAMETER(dst_height); UNUSED_PARAMETER(src_image); UNUSED_PARAMETER(src_left); UNUSED_PARAMETER(src_top); UNUSED_PARAMETER(src_width); UNUSED_PARAMETER(src_height); UNUSED_PARAMETER(alpha); }
void vulkan_render_image_sub(int dst_left, int dst_top, int dst_width, int dst_height, struct hal_image *src_image, int src_left, int src_top, int src_width, int src_height, int alpha) { UNUSED_PARAMETER(dst_left); UNUSED_PARAMETER(dst_top); UNUSED_PARAMETER(dst_width); UNUSED_PARAMETER(dst_height); UNUSED_PARAMETER(src_image); UNUSED_PARAMETER(src_left); UNUSED_PARAMETER(src_top); UNUSED_PARAMETER(src_width); UNUSED_PARAMETER(src_height); UNUSED_PARAMETER(alpha); }
void vulkan_render_image_dim(int dst_left, int dst_top, int dst_width, int dst_height, struct hal_image *src_image, int src_left, int src_top, int src_width, int src_height, int alpha) { UNUSED_PARAMETER(dst_left); UNUSED_PARAMETER(dst_top); UNUSED_PARAMETER(dst_width); UNUSED_PARAMETER(dst_height); UNUSED_PARAMETER(src_image); UNUSED_PARAMETER(src_left); UNUSED_PARAMETER(src_top); UNUSED_PARAMETER(src_width); UNUSED_PARAMETER(src_height); UNUSED_PARAMETER(alpha); }
void vulkan_render_image_rule(struct hal_image *src_image, struct hal_image *rule_image, int threshold) { UNUSED_PARAMETER(src_image); UNUSED_PARAMETER(rule_image); UNUSED_PARAMETER(threshold); }
void vulkan_render_image_melt(struct hal_image *src_image, struct hal_image *rule_image, int progress) { UNUSED_PARAMETER(src_image); UNUSED_PARAMETER(rule_image); UNUSED_PARAMETER(progress); }
void vulkan_render_image_cross(struct hal_image *src1_image, struct hal_image *src2_image, int src1_left, int src1_top, int src2_left, int src2_top, int alpha) { UNUSED_PARAMETER(src1_image); UNUSED_PARAMETER(src2_image); UNUSED_PARAMETER(src1_left); UNUSED_PARAMETER(src1_top); UNUSED_PARAMETER(src2_left); UNUSED_PARAMETER(src2_top); UNUSED_PARAMETER(alpha); }
void vulkan_render_image_3d_normal(float x1, float y1, float x2, float y2, float x3, float y3, float x4, float y4, struct hal_image *src_image, int src_left, int src_top, int src_width, int src_height, int alpha) { UNUSED_PARAMETER(x1); UNUSED_PARAMETER(y1); UNUSED_PARAMETER(x2); UNUSED_PARAMETER(y2); UNUSED_PARAMETER(x3); UNUSED_PARAMETER(y3); UNUSED_PARAMETER(x4); UNUSED_PARAMETER(y4); UNUSED_PARAMETER(src_image); UNUSED_PARAMETER(src_left); UNUSED_PARAMETER(src_top); UNUSED_PARAMETER(src_width); UNUSED_PARAMETER(src_height); UNUSED_PARAMETER(alpha); }
void vulkan_render_image_3d_add(float x1, float y1, float x2, float y2, float x3, float y3, float x4, float y4, struct hal_image *src_image, int src_left, int src_top, int src_width, int src_height, int alpha) { UNUSED_PARAMETER(x1); UNUSED_PARAMETER(y1); UNUSED_PARAMETER(x2); UNUSED_PARAMETER(y2); UNUSED_PARAMETER(x3); UNUSED_PARAMETER(y3); UNUSED_PARAMETER(x4); UNUSED_PARAMETER(y4); UNUSED_PARAMETER(src_image); UNUSED_PARAMETER(src_left); UNUSED_PARAMETER(src_top); UNUSED_PARAMETER(src_width); UNUSED_PARAMETER(src_height); UNUSED_PARAMETER(alpha); }
void vulkan_render_image_3d_sub(float x1, float y1, float x2, float y2, float x3, float y3, float x4, float y4, struct hal_image *src_image, int src_left, int src_top, int src_width, int src_height, int alpha) { UNUSED_PARAMETER(x1); UNUSED_PARAMETER(y1); UNUSED_PARAMETER(x2); UNUSED_PARAMETER(y2); UNUSED_PARAMETER(x3); UNUSED_PARAMETER(y3); UNUSED_PARAMETER(x4); UNUSED_PARAMETER(y4); UNUSED_PARAMETER(src_image); UNUSED_PARAMETER(src_left); UNUSED_PARAMETER(src_top); UNUSED_PARAMETER(src_width); UNUSED_PARAMETER(src_height); UNUSED_PARAMETER(alpha); }
void vulkan_render_image_3d_dim(float x1, float y1, float x2, float y2, float x3, float y3, float x4, float y4, struct hal_image *src_image, int src_left, int src_top, int src_width, int src_height, int alpha) { UNUSED_PARAMETER(x1); UNUSED_PARAMETER(y1); UNUSED_PARAMETER(x2); UNUSED_PARAMETER(y2); UNUSED_PARAMETER(x3); UNUSED_PARAMETER(y3); UNUSED_PARAMETER(x4); UNUSED_PARAMETER(y4); UNUSED_PARAMETER(src_image); UNUSED_PARAMETER(src_left); UNUSED_PARAMETER(src_top); UNUSED_PARAMETER(src_width); UNUSED_PARAMETER(src_height); UNUSED_PARAMETER(alpha); }
void vulkan_render_image_3d_cross(struct hal_image *src1_image, struct hal_image *src2_image, float src1_x1, float src1_y1, float src1_x2, float src1_y2, float src1_x3, float src1_y3, float src1_x4, float src1_y4, float src2_x1, float src2_y1, float src2_x2, float src2_y2, float src2_x3, float src2_y3, float src2_x4, float src2_y4, int alpha) { UNUSED_PARAMETER(src1_image); UNUSED_PARAMETER(src2_image); UNUSED_PARAMETER(src1_x1); UNUSED_PARAMETER(src1_y1); UNUSED_PARAMETER(src1_x2); UNUSED_PARAMETER(src1_y2); UNUSED_PARAMETER(src1_x3); UNUSED_PARAMETER(src1_y3); UNUSED_PARAMETER(src1_x4); UNUSED_PARAMETER(src1_y4); UNUSED_PARAMETER(src2_x1); UNUSED_PARAMETER(src2_y1); UNUSED_PARAMETER(src2_x2); UNUSED_PARAMETER(src2_y2); UNUSED_PARAMETER(src2_x3); UNUSED_PARAMETER(src2_y3); UNUSED_PARAMETER(src2_x4); UNUSED_PARAMETER(src2_y4); UNUSED_PARAMETER(alpha); }
