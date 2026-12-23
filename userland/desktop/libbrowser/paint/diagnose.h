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
 *                        drawing changes).
 *   BROWSER_GPU_DRAW     draws only part of each frame, so that the time of
 *                        the parts can be told by taking them away: none (no
 *                        draw at all), rects (only the rectangles), flat (the
 *                        plain opaque rectangles by a short shader that does
 *                        not blend; the picture is the same), nobackdrop (no
 *                        backdrop filter).
 *   BROWSER_GPU_CHECK    not empty: each frame is drawn a second time into
 *                        an image of its own and the two are compared by the
 *                        CPU once the frame has finished; the pixels that
 *                        differ are written to the standard error.
 */

#ifndef KEILAND_BROWSER_PAINT_DIAGNOSE_H
#define KEILAND_BROWSER_PAINT_DIAGNOSE_H

#include "paint/gpu.h"
#include "paint/instance.h"

/* The ways a frame is drawn (BROWSER_GPU_DRAW). */
#define PAINT_DRAW_ALL		0
#define PAINT_DRAW_NONE		1
#define PAINT_DRAW_RECTS	2
#define PAINT_DRAW_FLAT		3
#define PAINT_DRAW_NO_BACKDROP	4

/* How a drawing way takes one instance of a range: drawn as usual, by the flat pipeline, or not at all. */
#define PAINT_CLASS_PLAIN	0
#define PAINT_CLASS_FLAT	1
#define PAINT_CLASS_SKIP	2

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
int paint_diagnose_class(int draw_mode, const struct gpu_instance *instance);
int paint_instance_flat(const struct gpu_instance *instance);

/* The check's second drawing (diagnose.c): between the two the renderer records the frame into *framebuffer. */
int paint_check_begin(struct paint_gpu *gpu, VkCommandBuffer commands, VkExtent2D extent, struct paint_check_target *saved, VkFramebuffer *framebuffer);
void paint_check_end(struct paint_gpu *gpu, VkCommandBuffer commands, VkExtent2D extent, const struct paint_check_target *saved);

#endif
