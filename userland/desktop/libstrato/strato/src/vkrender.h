/* -*- tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * StratoHAL
 * Vulkan renderer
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

/*
 * The Vulkan renderer.  It knows no window: the caller names the instance's
 * surface extensions and makes the surface.  The drawing calls take the same
 * arguments as the OpenGL renderer's (glrender.h).
 *
 * Only the frame is made so far: each one is cleared to black, and the
 * drawing calls draw nothing yet.
 */

#ifndef STRATOHAL_VKRENDER_H
#define STRATOHAL_VKRENDER_H

#include <strato/strato.h>

#include <vulkan/vulkan.h>

/*
 * What the renderer needs from the window.
 */
struct vkrender_host {
	/* Passed back to create_surface(). */
	void *context;

	/* The instance extensions the surface needs. */
	const char *const *extensions;
	unsigned extension_count;

	/* Returns 0 or an errno value.  NULL draws into an off-screen image (for tests). */
	int (*create_surface)(void *context, VkInstance instance, VkSurfaceKHR *surface);
};

/* What became of a frame. */
#define VKRENDER_SHOWN		0U	/* presented */
#define VKRENDER_SKIPPED	1U	/* the same as the frame shown, so not presented again */
#define VKRENDER_DROPPED	2U	/* not presented: no size, an out of date swapchain or no image in time */

/*
 * What vulkan_end() did with a frame.
 */
struct vkrender_frame {
	unsigned outcome;	/* VKRENDER_* */
	bool timed_out;		/* no image was given in time */
	uint32_t acquire_us;	/* how long the image was waited for */
	uint32_t present_us;	/* how long the present took */
};

/*
 * Makes the Vulkan objects.  screen_w and screen_h are the size the program
 * draws at, pixel_w and pixel_h the size of the surface.  Returns 0 or an
 * errno value (ENOTSUP without create_surface).
 */
int vulkan_init(const struct vkrender_host *host, int screen_w, int screen_h, int pixel_w, int pixel_h);

/* Releases every Vulkan object. */
void vulkan_cleanup(void);

/* Takes a new size of the surface; the next frame is drawn at it.  Returns 0 or an errno value. */
int vulkan_resize(int pixel_w, int pixel_h);

/* Names the rectangle of the surface the screen is drawn in. */
void vulkan_set_viewport(int x, int y, int w, int h);

/* Starts a frame.  Returns 0 or an errno value. */
int vulkan_begin(void);

/* Draws and shows the frame.  Returns 0, or an errno value when nothing can be drawn any more. */
int vulkan_end(void);

/* Tells what became of the frame the last vulkan_end() ended, for the pacing of the next. */
void vulkan_frame_report(struct vkrender_frame *report);

/* Reads the off-screen image back (ENOTSUP for a surface). */
int vulkan_read_pixels(uint32_t *rgba);

/* Tells the renderer that an image's pixels changed. */
void vulkan_notify_image_update(struct hal_image *img);

/* Tells the renderer that an image is going away. */
void vulkan_notify_image_free(struct hal_image *img);

void
vulkan_render_image_normal(
	int dst_left,
	int dst_top,
	int dst_width,
	int dst_height,
	struct hal_image *src_image,
	int src_left,
	int src_top,
	int src_width,
	int src_height,
	int alpha);

void
vulkan_render_image_add(
	int dst_left,
	int dst_top,
	int dst_width,
	int dst_height,
	struct hal_image *src_image,
	int src_left,
	int src_top,
	int src_width,
	int src_height,
	int alpha);

void
vulkan_render_image_sub(
	int dst_left,
	int dst_top,
	int dst_width,
	int dst_height,
	struct hal_image *src_image,
	int src_left,
	int src_top,
	int src_width,
	int src_height,
	int alpha);

void
vulkan_render_image_dim(
	int dst_left,
	int dst_top,
	int dst_width,
	int dst_height,
	struct hal_image *src_image,
	int src_left,
	int src_top,
	int src_width,
	int src_height,
	int alpha);

void
vulkan_render_image_rule(
	struct hal_image *src_image,
	struct hal_image *rule_image,
	int threshold);

void
vulkan_render_image_melt(
	struct hal_image *src_image,
	struct hal_image *rule_image,
	int progress);

void
vulkan_render_image_cross(
	struct hal_image *src1_image,
	struct hal_image *src2_image,
	int src1_left,
	int src1_top,
	int src2_left,
	int src2_top,
	int alpha);

void
vulkan_render_image_3d_normal(
	float x1,
	float y1,
	float x2,
	float y2,
	float x3,
	float y3,
	float x4,
	float y4,
	struct hal_image *src_image,
	int src_left,
	int src_top,
	int src_width,
	int src_height,
	int alpha);

void
vulkan_render_image_3d_add(
	float x1,
	float y1,
	float x2,
	float y2,
	float x3,
	float y3,
	float x4,
	float y4,
	struct hal_image *src_image,
	int src_left,
	int src_top,
	int src_width,
	int src_height,
	int alpha);

void
vulkan_render_image_3d_sub(
	float x1,
	float y1,
	float x2,
	float y2,
	float x3,
	float y3,
	float x4,
	float y4,
	struct hal_image *src_image,
	int src_left,
	int src_top,
	int src_width,
	int src_height,
	int alpha);

void
vulkan_render_image_3d_dim(
	float x1,
	float y1,
	float x2,
	float y2,
	float x3,
	float y3,
	float x4,
	float y4,
	struct hal_image *src_image,
	int src_left,
	int src_top,
	int src_width,
	int src_height,
	int alpha);

void
vulkan_render_image_3d_cross(
	struct hal_image *src1_image,
	struct hal_image *src2_image,
	float src1_x1,
	float src1_y1,
	float src1_x2,
	float src1_y2,
	float src1_x3,
	float src1_y3,
	float src1_x4,
	float src1_y4,
	float src2_x1,
	float src2_y1,
	float src2_x2,
	float src2_y2,
	float src2_x3,
	float src2_y3,
	float src2_x4,
	float src2_y4,
	int alpha);

#endif
