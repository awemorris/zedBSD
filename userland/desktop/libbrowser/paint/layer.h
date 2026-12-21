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

/* A picture nobody drew for this long (microseconds) is destroyed. */
#define LAYER_IDLE_US	2000000

/*
 * The most pictures the pool keeps (and so the most descriptor sets it makes):
 * a frame's, the intermediate ones of its filters, and older ones kept for the
 * frames that draw the same groups again.
 */
#define LAYER_TABLE_MAX	128U

/*
 * The size of one vertex of a composition or a blur: four vectors, the
 * corner's place in the parent's pixels and in the picture, and the clip that
 * cuts it (its rectangle and its corners' two radii).
 */
#define LAYER_VERTEX_BYTES	64U

/* The bytes of the uniform buffer, and of the block a shader reads from it (a blur's sixty-four vectors). */
#define LAYER_UNIFORM_BYTES	16384U
#define LAYER_BLOCK_BYTES	1024U

/* The most compositions (and blur passes) a frame holds: six vertices each. */
#define LAYER_QUADS_MAX	(PAINT_GPU_LAYERS_FRAME * 4U)

/* The sizes of pictures are rounded up to a multiple of this many texels. */
#define LAYER_STEP	64U

/*
 * The kinds of command a frame's drawing is made of, in the order they are
 * drawn: a range of instances, a hole (an instance written as it is, over what
 * is under it), and the composition of a group's picture (a job).
 */
#define GPU_COMMAND_RANGE	0
#define GPU_COMMAND_HOLE	1
#define GPU_COMMAND_LAYER	2

/*
 * One command: a range is count instances from the instance first; a hole is
 * the one instance first; a composition is the job first.
 */
struct paint_gpu_command {
	int kind;
	size_t first;
	size_t count;
};

/*
 * What one group asks of a frame: the picture it is drawn into and how that
 * picture is composed over its parent.  The renderer fills it while it stages
 * the frame, and the pool records it.  layer is the picture's place in the
 * table; cached says the picture holds what the group draws already, so that
 * only its composition is drawn.  origin_x and origin_y are the picture's top
 * left in its parent's pixels before the map, width and height its size in
 * texels (one to a pixel), map the group's map (a, b, c, d: x' = a x + c y,
 * y' = b x + d y) about the point map_x and map_y in the parent's pixels.
 * The composition is cut to the scissor (the parent's clip in whole pixels)
 * and by the rounded corners of clip (its rectangle) with its radii.  commands
 * are what draws the picture (struct paint_gpu_command), the compositions of
 * the groups inside it among them.
 */
struct paint_gpu_job {
	size_t layer;
	int cached;
	int origin_x;
	int origin_y;
	uint32_t width;
	uint32_t height;
	float map[4];
	float map_x;
	float map_y;
	int scissor[4];
	float clip[4];
	float radius_x[4];
	float radius_y[4];
	struct wb_vector commands;
};

/*
 * One picture of a group, kept between frames.  key is the hash of what the
 * group draws (layer_key) and picture_width and picture_height the size it was
 * drawn at, texels, 1 to PAINT_GPU_LAYER_EDGE; width and height are the size
 * of the image, which is the picture's rounded up to a multiple of
 * LAYER_STEP (pictures of a few shapes are kept, because the PowerVR renders
 * each shape of framebuffer in a target of its own).  used is the frame that
 * last took or composed it and stamp the time of that, microseconds.  text says
 * the picture holds glyphs, which go when the text system's faces change.
 * discard says the frame that reserved it drew it incomplete (the atlas was
 * full), so that it must not be kept as the picture of its key.  Owned by the
 * pool.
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
	int64_t stamp;
	int state;
	int text;
	int discard;
};

/*
 * The pool of pictures and the Vulkan objects they are drawn and read with.
 * table holds the pictures (struct paint_gpu_layer; a picture is named by its
 * index, which does not change while it lives).  bytes is the memory of the
 * pictures that exist, kept under budget.  taken is how many pictures the
 * frame being staged took or found, kept under PAINT_GPU_LAYERS_FRAME.
 * disabled is set when the objects could not be made, or a picture could not
 * be: the renderer then draws without pictures (error is the Vulkan result of
 * the one that failed).  forget_text asks the next frame to drop the pictures
 * that hold glyphs, forget_all to drop every picture.
 */
struct paint_gpu_layers {
	struct wb_vector table;
	size_t bytes;
	size_t budget;
	size_t taken;
	int disabled;
	int forget_text;
	int forget_all;
	VkResult error;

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

	/* The uniform block the two pipelines read by dynamic offset: its buffer (host-visible, zeroed) and the set that names it. */
	VkDescriptorSet uniform_set;
	VkBuffer uniform_buffer;
	VkDeviceMemory uniform_memory;
	size_t uniform_memory_bytes;

	/* The frame's compositions: a quad each, six vertices of LAYER_VERTEX_BYTES, in the order of the jobs (host-visible and mapped). */
	VkBuffer vertex_buffer;
	VkDeviceMemory vertex_memory;
	size_t vertex_memory_bytes;
	void *vertex_map;
};

/* The layers (layer.c). */
VkResult layer_pool_open(struct paint_gpu *gpu, size_t budget);
void layer_pool_close(struct paint_gpu *gpu);
int layer_take(struct paint_gpu *gpu, uint64_t key, uint32_t width, uint32_t height, int text, size_t *index, int *cached);
void layer_frame_begin(struct paint_gpu *gpu);
void layer_frame_end(struct paint_gpu *gpu);
void layer_forget_text(struct paint_gpu *gpu);
void layer_forget_all(struct paint_gpu *gpu);
void layer_frame_discard(struct paint_gpu *gpu);
void layer_frame_reset(struct paint_gpu *gpu);
VkResult layer_stage(struct paint_gpu *gpu);
void layer_record(struct paint_gpu *gpu, VkCommandBuffer commands);
void layer_record_composite(struct paint_gpu *gpu, VkCommandBuffer commands, size_t job, VkExtent2D extent);
void layer_job_release(struct paint_gpu_job *job);

/* The renderer's helpers the layers share (vulkan.c). */
VkResult paint_gpu_memory(VkPhysicalDevice physical, VkDevice device, const VkMemoryRequirements *requirements, VkMemoryPropertyFlags wanted, VkDeviceMemory *memory, const char **operation);
VkResult paint_gpu_module(struct paint_gpu *gpu, const uint32_t *code, size_t size, VkShaderModule *module);
void paint_gpu_dependencies(VkSubpassDependency *dependencies);
void paint_gpu_commands_record(struct paint_gpu *gpu, VkCommandBuffer commands, const struct wb_vector *list, VkExtent2D extent);

#endif
