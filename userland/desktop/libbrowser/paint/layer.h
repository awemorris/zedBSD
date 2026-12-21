/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pictures of groups, kept between frames (the GPU renderer's, vulkan.c).
 *
 * A group that is turned or filtered is drawn into a picture of its own (a
 * layer: a color attachment that is later sampled, in the target's format) and
 * the picture is composed over its parent.  A picture is kept under the key of
 * what it was drawn from (layer-key.h), so a frame in which the group is only
 * moved or turned draws nothing of it again.  The pool here owns the pictures,
 * the render pass they are drawn in, the samplers and descriptors they are read
 * through and the pipelines that compose and blur them.  Only the drawing
 * thread touches it, with the renderer.
 *
 * A picture is in one of three states: free (it holds nothing), reserved (a
 * frame took it and has not drawn it yet: it is not a picture to reuse) and
 * drawn (it holds the picture of its key).  The renderer's frame makes a
 * reserved picture drawn once the frame was submitted (paint_gpu_frame_done)
 * and frees it when it was not.  Pictures are destroyed only when no work that
 * reads them can be running: at the start of a frame, after the last one has
 * finished.
 */

#ifndef KEILAND_BROWSER_PAINT_LAYER_H
#define KEILAND_BROWSER_PAINT_LAYER_H

#include "paint/gpu.h"

/*
 * The states of a picture: no Vulkan object at all (an unused place in the
 * table), objects that hold no picture, a picture a frame is to draw, and a
 * picture drawn.
 */
#define LAYER_EMPTY	0
#define LAYER_FREE	1
#define LAYER_RESERVED	2
#define LAYER_DRAWN	3

/*
 * The most pictures the pool keeps (and so the most descriptor sets it makes):
 * a frame's, the intermediate ones of its filters, and older ones kept for the
 * frames that draw the same groups again.
 */
#define LAYER_TABLE_MAX	128U

/* The sizes of pictures are rounded up to a multiple of this many texels. */
#define LAYER_STEP	64U

/*
 * One picture of a group, kept between frames.  key is the hash of what the
 * group draws (layer_key) and picture_width and picture_height the size it was
 * drawn at, texels, 1 to PAINT_GPU_LAYER_EDGE; width and height are the size
 * of the image, which is the picture's rounded up to a multiple of
 * LAYER_STEP (pictures of a few shapes are kept, because the PowerVR renders
 * each shape of framebuffer in a target of its own).  used is the frame that
 * last took or composed it.  text says the picture holds glyphs, which go
 * when the text system's faces change.  Owned by the pool.
 */
struct paint_gpu_layer {
	uint64_t key;
	uint32_t picture_width;
	uint32_t picture_height;
	uint32_t width;
	uint32_t height;
	VkImage image;
	VkDeviceMemory memory;
	size_t memory_bytes;
	VkImageView view;
	VkFramebuffer framebuffer;
	/* The picture bound for sampling (binding 0, the linear sampler). */
	VkDescriptorSet set;
	uint64_t used;
	int state;
	int text;
};

/*
 * The pool of pictures and the Vulkan objects they are drawn and read with.
 * table holds the pictures (struct paint_gpu_layer; a picture is named by its
 * index, which does not change while it lives).  bytes is the memory of the
 * pictures that exist, kept under budget.  taken is how many pictures the
 * frame being staged took or found, kept under PAINT_GPU_LAYERS_FRAME.
 * disabled is set when the objects could not be made: the renderer then draws
 * without pictures.  forget_text asks the next frame to drop the pictures that
 * hold glyphs.
 */
struct paint_gpu_layers {
	struct wb_vector table;
	size_t bytes;
	size_t budget;
	size_t taken;
	int disabled;
	int forget_text;

	/* The render pass a picture is drawn in: cleared to transparent, left readable by a shader. */
	VkRenderPass pass;
	VkSampler linear;
	/* The set a picture is sampled through (binding 0), and the set of the uniform block read by dynamic offset (binding 0). */
	VkDescriptorSetLayout set_layout;
	VkDescriptorSetLayout uniform_layout;
	VkDescriptorPool descriptors;
	VkPipelineLayout layout;
	/* A picture composed over its parent, and one axis of a blur of a picture into another. */
	VkPipeline composite;
	VkPipeline blur;
};

/* The layers (layer.c). */
VkResult layer_pool_open(struct paint_gpu *gpu, size_t budget);
void layer_pool_close(struct paint_gpu *gpu);
int layer_take(struct paint_gpu *gpu, uint64_t key, uint32_t width, uint32_t height, int text, size_t *index, int *cached);
void layer_frame_begin(struct paint_gpu *gpu);
void layer_frame_end(struct paint_gpu *gpu);
void layer_forget_text(struct paint_gpu *gpu);

/* The renderer's helpers the layers share (vulkan.c). */
VkResult paint_gpu_memory(VkPhysicalDevice physical, VkDevice device, const VkMemoryRequirements *requirements, VkMemoryPropertyFlags wanted, VkDeviceMemory *memory, const char **operation);
VkResult paint_gpu_module(struct paint_gpu *gpu, const uint32_t *code, size_t size, VkShaderModule *module);

#endif
