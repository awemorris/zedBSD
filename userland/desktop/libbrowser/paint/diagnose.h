/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The GPU renderer's measuring and checking modes (a diagnostic interface,
 * on only when the environment asks for one; paint/vulkan.c calls them):
 *
 *   BROWSER_GPU_PROFILE  not empty: each frame's counters of the pixels its
 *                        drawing fills, the passes it takes and the pixels
 *                        of its render areas are added to the engine's
 *                        counters (gpu.scroll.* for a frame whose scroll
 *                        changed, gpu.still.* for one whose scroll did not),
 *                        and each frame is compared with the one submitted
 *                        before it (gpu.damage.*: what would be drawn again
 *                        if only the parts that changed were; nothing of the
 *                        drawing changes).  Each recorded frame also writes
 *                        one line to the standard error, ZBROWSER GPUFRAME:
 *                        its number, how the frame before ended (last=1
 *                        submitted, 0 not, -1 not told), its scroll, the
 *                        target's pixels, its passes, the draws and changes
 *                        of pipeline of its drawing, and the pixels and number
 *                        of its items of each kind, pixels/number.
 *   BROWSER_GPU_DRAW     draws the frame in another way, so that the time of
 *                        the parts can be told: none (no draw at all), rects
 *                        (only the rectangles), long (every item by the long
 *                        shader, without the short ways, but the blurred
 *                        shadows and the glyphs showing an image, which have
 *                        no other; the picture is the same), nobackdrop (no
 *                        backdrop filter), videorgb (a video's picture is
 *                        converted on the CPU and drawn as an image, not
 *                        from its planes), noblur (no blur pipeline, as on
 *                        a device that refuses it).
 *   BROWSER_GPU_CHECK    not empty: each frame is drawn a second time, without
 *                        the short ways, into an image of its own and the
 *                        two are compared by the CPU once the frame has
 *                        finished; the pixels that differ are written to the
 *                        standard error.
 */

#ifndef KEILAND_BROWSER_PAINT_DIAGNOSE_H
#define KEILAND_BROWSER_PAINT_DIAGNOSE_H

#include "paint/gpu.h"
#include "paint/instance.h"

/* The ways a frame is drawn (BROWSER_GPU_DRAW). */
#define PAINT_DRAW_ALL		0
#define PAINT_DRAW_NONE		1
#define PAINT_DRAW_RECTS	2
#define PAINT_DRAW_LONG		3
#define PAINT_DRAW_NO_BACKDROP	4
#define PAINT_DRAW_VIDEO_RGB	5
#define PAINT_DRAW_NO_BLUR	6

/*
 * What the renderer had before a frame was recorded a second time into the
 * image of the check, to be put back after (paint_check_begin).
 */
struct paint_check_target {
	VkRenderPass pass;
	VkRenderPass split_first;
	VkRenderPass split_middle;
	VkRenderPass split_last;
	VkImage target_image;
};

/* The modes (diagnose.c). */
void paint_diagnose_open(struct paint_gpu *gpu);
void paint_diagnose_close(struct paint_gpu *gpu);
void paint_diagnose_frame(struct paint_gpu *gpu, const struct paint_scroll *scroll, VkExtent2D extent, uint32_t canvas);
void paint_diagnose_submitted(struct paint_gpu *gpu, int submitted);
void paint_diagnose_draw(struct paint_gpu *gpu, int switched);
void paint_diagnose_recorded(struct paint_gpu *gpu, VkExtent2D extent);
int paint_diagnose_skips(const struct gpu_instance *instance);

/* The check's second drawing (diagnose.c): between the two the renderer records the frame into *framebuffer. */
int paint_check_begin(struct paint_gpu *gpu, VkCommandBuffer commands, VkExtent2D extent, struct paint_check_target *saved, VkFramebuffer *framebuffer);
void paint_check_end(struct paint_gpu *gpu, VkCommandBuffer commands, VkExtent2D extent, const struct paint_check_target *saved);

#endif
