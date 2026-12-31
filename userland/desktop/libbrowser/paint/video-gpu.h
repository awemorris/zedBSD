/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The videos of the GPU renderer (vulkan.c) drawn from the planes of their
 * pictures (struct paint_video_planes): each video layer keeps a texture of
 * its luma (R8) and one of its interleaved chroma (R8G8), written when the
 * layer shows a new picture, and a shader of its own converts them to RGB as
 * it draws (shaders/video/).  Nothing is made before the first video.
 *
 * A texture is written or destroyed only when the frame being staged has not
 * used it yet: the last frame has finished on the GPU by then, and a frame
 * staged again finds its picture already there.  A device without what the
 * textures need draws videos the way images are drawn (the CPU converts
 * them), and so does one that lacks memory, until a second has passed.  Only
 * the drawing thread touches it, with the renderer.
 */

#ifndef KEILAND_BROWSER_PAINT_VIDEO_GPU_H
#define KEILAND_BROWSER_PAINT_VIDEO_GPU_H

#include "paint/gpu.h"

/* The most videos drawn from their planes at once: the layers a view's board holds. */
#define PAINT_GPU_VIDEOS_MAX		8U

/*
 * The textures of one video layer and what converts them: the layer (0: an
 * empty place) and the number of the picture they hold (0: none), its size,
 * the luma and chroma images with their views in one memory, mapped for good,
 * where their rows are, the descriptor set, the luma's scale and offset and
 * the chroma coefficients of the picture's colours, the frame it was last
 * drawn in and the time of that, the time before which it is not made again
 * after a failure, whether memory ran short the last time it was made (no room
 * is made for it then), and whether the images are still in the layout they
 * were made in, were written since the last barrier and were all made.
 */
struct paint_gpu_video {
	uint32_t layer;
	uint64_t serial;
	uint32_t width;
	uint32_t height;
	VkImage images[2];
	VkImageView views[2];
	VkDeviceMemory memory;
	size_t memory_bytes;
	unsigned char *maps[2];
	size_t pitches[2];
	VkDescriptorSet set;
	float luma[2];
	float chroma[4];
	uint64_t used;
	int64_t stamp;
	int64_t retry_us;
	int starved;
	int fresh;
	int written;
	int live;
};

/*
 * One video as a frame draws it: its place in the table, its rectangle cut to
 * the clip, its uncut left and top with its texels to a pixel, the rounded
 * clip with its corners' radii (top left, top right, bottom right, bottom
 * left), its opacity, and whether the rounded clip cuts it (all in the
 * target's pixels).  swapped is 1 for a picture shown turned a quarter turn
 * or three: the shader reads its rows down the target's columns, and source
 * is then given in that order (the target's top first, then its left).
 */
struct paint_video_quad {
	size_t entry;
	float rect[4];
	float source[4];
	float clip[4];
	float radius[4];
	float opacity;
	int round;
	int swapped;
};

/*
 * The videos of one renderer: the table of layers, the frame's quads, the
 * largest side a picture may have, the objects the layers share, the
 * pipelines without and with a rounded clip, whether the rounded one is
 * refused for good, whether the shared objects were made, whether this
 * renderer draws no video from its planes, and the time before which nothing
 * is made again.
 */
struct paint_videos {
	struct paint_gpu_video table[PAINT_GPU_VIDEOS_MAX];
	struct wb_vector quads;
	uint32_t edge;
	VkSampler sampler;
	VkDescriptorSetLayout set_layout;
	VkDescriptorPool pool;
	VkPipelineLayout layout;
	VkPipeline pipelines[2];
	int round_broken;
	int open;
	int disabled;
	int64_t retry_us;
};

/* The videos of the renderer (video-gpu.c); all but video_gpu_take do nothing before the first video. */
void video_gpu_stage_begin(struct paint_gpu *gpu);
int video_gpu_take(struct paint_gpu *gpu, uint32_t layer, const struct paint_video_planes *planes, int round, size_t *entry);
int video_gpu_quad(struct paint_gpu *gpu, const struct paint_video_quad *quad, size_t *index);
uint64_t video_gpu_serial(const struct paint_gpu *gpu, size_t quad);
void video_gpu_frame_begin(struct paint_gpu *gpu);
size_t video_gpu_fresh(const struct paint_gpu *gpu, VkImage *images, size_t room);
void video_gpu_settled(struct paint_gpu *gpu);
void video_gpu_record(struct paint_gpu *gpu, VkCommandBuffer commands);
void video_gpu_draw(struct paint_gpu *gpu, VkCommandBuffer commands, size_t quad, VkExtent2D extent);
void video_gpu_close(struct paint_gpu *gpu);

#endif
