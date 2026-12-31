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
#include "paint/layer-filter.h"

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
 * A picture nobody drew for this long (microseconds), nor in this many of the
 * last frames, is destroyed: a page that was not drawn for a while keeps the
 * pictures of what it shows for the frame that draws it again.
 */
#define LAYER_IDLE_US		2000000
#define LAYER_IDLE_FRAMES	2U

/* A group's picture that no frame has found again after this many is drawn over, not kept beside a new one. */
#define LAYER_UNFOUND_FRAMES	4U

/*
 * The most pictures the pool keeps (and so the most descriptor sets it makes):
 * a frame's, the intermediate ones of its filters, and older ones kept for the
 * frames that draw the same groups again.
 */
#define LAYER_TABLE_MAX	(PAINT_GPU_LAYERS_FRAME + 128U)

/*
 * The size of one vertex of a composition or a blur: four vectors, the
 * corner's place in the parent's pixels and in the picture, and the clip that
 * cuts it (its rectangle and its corners' two radii).
 */
#define LAYER_VERTEX_BYTES	80U

/*
 * The uniform buffer holds blocks a shader reads by dynamic offset (a blur's
 * sixty-four vectors of weights, or a composition's color functions): each
 * block LAYER_BLOCK_BYTES apart, and the frame has room for blocks_max of them
 * (LAYER_BLOCKS_FEW, or LAYER_BLOCKS_MANY on the devices that are known to take
 * the longer command buffer).
 */
#define LAYER_BLOCK_BYTES	1024U
#define LAYER_BLOCKS_FEW	64U
#define LAYER_BLOCKS_MANY	256U

/*
 * The most quads a frame holds, six vertices each: a composition for each
 * picture the frame draws (at most PAINT_GPU_LAYERS_FRAME) and a copy for each
 * that blends inside a picture (as many), and the quads of the passes of the
 * filters (stage_quads_max: LAYER_STAGE_QUADS_FEW, or LAYER_STAGE_QUADS_MANY as
 * the blocks).
 */
#define LAYER_COMPOSE_QUADS	(2U * PAINT_GPU_LAYERS_FRAME)
#define LAYER_STAGE_QUADS_FEW	160U
#define LAYER_STAGE_QUADS_MANY	1024U

/* The most pictures a frame's filters take for their passes (between a group's own picture and its result). */
#define LAYER_TEMPS_FRAME	128U

/* The sizes of pictures are rounded up to a multiple of this many texels. */
#define LAYER_STEP	64U

/*
 * The kinds of command a frame's drawing is made of, in the order they are
 * drawn: a range of instances, a hole (an instance written as it is, over what
 * is under it), the composition of a group's picture (a job), a backdrop
 * filter (a job too): the drawing so far is copied out, filtered, and drawn
 * over itself again, a range of one or more instances drawn from an
 * image's own texture, and the composition of a group's picture that blends
 * with what is under it (a job): the drawing so far is read from a copy (in
 * the page the frame is divided there and the part under the picture copied
 * out; in a picture the drawing goes on in another picture that starts as a
 * copy of it).
 */
#define GPU_COMMAND_RANGE	0
#define GPU_COMMAND_HOLE	1
#define GPU_COMMAND_LAYER	2
#define GPU_COMMAND_BACKDROP	3
#define GPU_COMMAND_IMAGE	4
#define GPU_COMMAND_BLEND	5
#define GPU_COMMAND_VIDEO	6

/*
 * One command: a range is count instances from the instance first; a hole is
 * the one instance first; a composition or a backdrop is the job first; an
 * image's is count instances from the instance first, drawn through the set of
 * the texture of that index (texture.h).  A video's is one instance first, not
 * drawn: the quad of the number texture (video-gpu.h) is drawn in its place
 * from the planes of the video's picture.
 */
struct paint_gpu_command {
	int kind;
	size_t first;
	size_t count;
	size_t texture;
};

/*
 * The kinds of pass the picture of a filtered group goes through before it is
 * composed over its parent: color functions (picture to picture), the picture
 * put as it is at a place and size of another (to reduce, enlarge or pad it),
 * one axis of a blur, a shadow laid under the picture, one box of the blur of a
 * backdrop (its edges mirrored), and one pass of a <filter>'s program
 * (shaders/filter.glsl, which reads two pictures).
 */
#define LAYER_STAGE_COLOR	0
#define LAYER_STAGE_COPY	1
#define LAYER_STAGE_BLUR	2
#define LAYER_STAGE_SHADOW	3
#define LAYER_STAGE_BOX		4
#define LAYER_STAGE_STEP	5

/* The push constants of a program's pass (the frame's words that shaders/filter.glsl reads), and the most steps of a program drawn by the device. */
#define LAYER_STEP_PARAMS	24U
#define LAYER_PROGRAM_STEPS_MAX	32

/* The parts a program's passes are drawn by, a shader and a pipeline each (filter.glsl's FILTER_PART). */
#define LAYER_FILTER_POINT	0
#define LAYER_FILTER_COMBINE	1
#define LAYER_FILTER_TRANSFER	2
#define LAYER_FILTER_BLUR	3
#define LAYER_FILTER_MOVE	4
#define LAYER_FILTER_PARTS	5

/* What a pipeline made when first needed is: not made yet, made, or one the device cannot make. */
#define LAYER_PART_UNMADE	0
#define LAYER_PART_MADE		1
#define LAYER_PART_REFUSED	2

/*
 * One pass of the filters: draws a quad over the part rect (x0, y0, x1, y1, in
 * texels) of the picture target (a size width by height) showing the part
 * source_rect of the picture source.  A shadow draws a second quad, the
 * picture over it: the shade (the picture of the blurred coverage) shows its
 * part shade_rect in the color tint (straight, red green blue alpha).  block
 * is the offset in the uniform buffer of the color functions (functions of
 * them) or the blur's weights (functions vectors of them), tap the offset of a
 * blur's first tap and vertical says its axis.  A box has functions taps from
 * the offset tap, over a region of width by height texels.  A program's pass
 * reads the pictures source and shade (both of the target's size) and takes its
 * push constants from params (its block, if any, at block).  quad is the first
 * of the stage's quads in the frame's vertices (a shadow has two).
 */
struct paint_gpu_stage {
	int kind;
	size_t source;
	size_t shade;
	size_t target;
	uint32_t width;
	uint32_t height;
	float rect[4];
	float source_rect[4];
	float shade_rect[4];
	float tint[4];
	uint32_t block;
	int functions;
	float tap;
	int vertical;
	size_t quad;
	float params[LAYER_STEP_PARAMS];
};

/*
 * What one group asks of a frame: the picture it is drawn into and how that
 * picture is composed over its parent.  The renderer fills it while it stages
 * the frame, and the pool records it.  layer is the picture's place in the
 * table; cached says the picture holds what the group draws already, so that
 * only its composition is drawn.  origin_x and origin_y are the picture's top
 * left in its parent's pixels before the map, width and height its size in
 * texels, scale the pixels a texel stands for along each axis (1 but for a
 * wide blur's picture and one too large to draw whole), map the group's map about the point map_x and map_y
 * in the parent's pixels (a, b, c, d, e, f, g, h: w = 1 + g x + h y, x' = (a x + c y + e) / w and
 * y' = (b x + d y + f) / w, e to h 0 but in perspective).
 * The composition is cut to the scissor (the parent's clip in whole pixels)
 * and by the rounded corners of clip (its rectangle) with its radii.  commands
 * are what draws the picture (struct paint_gpu_command), the compositions of
 * the groups inside it among them.  A filtered group is drawn into source (its
 * own picture, or a picture of the passes' when filters come before the last
 * color functions), and stages are the passes (struct paint_gpu_stage) that
 * make the picture of layer from it; functions color functions, in the
 * uniform block at block, are applied as the picture is composed.  quad is
 * the composition's place in the frame's quads.
 *
 * A backdrop filter is a job too (backdrop is set): source is the picture the
 * drawing so far is copied into (the part of the target grab says: left, top,
 * width and height in pixels), stages carry it to layer, and layer is composed
 * over the target at origin_x and origin_y, width by height pixels of it (what
 * the clip leaves of the rectangle), from part_x and part_y texels in; the
 * pixels are opaque, covered by opacity and by the rounded corners of shape
 * (its rectangle and its corners' radii) as well as the clip's.  Its passes
 * are recorded where the frame is divided, not with the pictures'.  A picture
 * of the backdrop kept from an earlier frame is cached: the frame is not
 * divided there, and the picture is composed like a group's.
 *
 * A group that blends with what is under it (blend, a paint_item blend
 * number) is composed through a pipeline of its own: plus-lighter adds the
 * picture to the target, and the other modes read the pixels under it from
 * the picture under, whose texel 0 is at under_x and under_y in the parent's
 * pixels.  In the page, under is a picture the part grab of the target is
 * copied into where the frame is divided; in a picture, it is the picture the
 * parent's drawing was in so far, and the drawing goes on in next, which is
 * first a copy of it (the quad copy_quad, over the parent's size
 * parent_width by parent_height).  A picture whose drawing passes through such
 * pictures (chained) starts in first, and the last of them is its source.
 */
struct paint_gpu_job {
	size_t layer;
	size_t source;
	int cached;
	int origin_x;
	int origin_y;
	uint32_t width;
	uint32_t height;
	uint32_t scale;
	float map[8];
	float map_x;
	float map_y;
	int scissor[4];
	float clip[4];
	float radius_x[4];
	float radius_y[4];
	struct wb_vector commands;
	struct wb_vector stages;
	int functions;
	/*
	 * Set by layer_filters when a count of the frame's (blocks, quads or pass pictures) refused it: a smaller picture
	 * would not pass either, so the group is drawn another way rather than shrunk.
	 */
	int over_count;
	uint32_t block;
	size_t quad;
	int backdrop;
	int grab[4];
	int part_x;
	int part_y;
	float opacity;
	float shape[4];
	float shape_x[4];
	float shape_y[4];
	/* The key its picture was taken by, whether it holds glyphs, and its group's item and the group's last (the frame drawn again takes the picture again). */
	uint64_t key;
	int text;
	size_t group;
	size_t group_end;
	/* The edges of the parent's clip in pixels (left, top, right, bottom), cut by the shader; all 0 for none. */
	float edges[4];
	/* How it blends with what is under it, and the pictures it reads and leaves (see above). */
	int blend;
	size_t under;
	size_t next;
	int under_x;
	int under_y;
	uint32_t parent_width;
	uint32_t parent_height;
	size_t copy_quad;
	int chained;
	size_t first;
	/* The opacity the composition is drawn with (1 but for a group with a filter's program), and where its box's border box's top left is from the picture's, in the parent's pixels. */
	float fade;
	float filter_origin[2];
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
 * full), so that it must not be kept as the picture of its key.  temp says it
 * is a picture of a filter's pass, which no key names: a later frame draws it
 * again whatever it holds.  Owned by the pool.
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
	int temp;
	/* A pass picture that the frame's filters draw in turn: a later group's passes may draw over it. */
	int shared;
	/* Whether a later frame found it by its key (one that is never found is of a group that changes with each frame). */
	int found;
};

/*
 * The pool of pictures and the Vulkan objects they are drawn and read with.
 * table holds the pictures (struct paint_gpu_layer; a picture is named by its
 * index, which does not change while it lives).  bytes is the memory of the
 * pictures that exist, kept under budget.  taken is how many pictures the
 * frame being staged took or found, kept under PAINT_GPU_LAYERS_FRAME.
 * temps, blocks and quads are how many pictures, uniform blocks and quads the
 * frame's filters have taken, kept under LAYER_TEMPS_FRAME, blocks_max and
 * stage_quads_max.
 * disabled is set when the objects could not be made, or a picture could not
 * be: the renderer then draws without pictures (error is the Vulkan result of
 * the one that failed).  forget_text asks the next frame to drop the pictures
 * that hold glyphs, forget_all to drop every picture.  target_scale is the
 * pixels a texel stands for in what is being recorded (a job's scale, 1 for
 * the page).
 */
struct paint_gpu_layers {
	struct wb_vector table;
	size_t bytes;
	size_t budget;
	size_t taken;
	size_t temps;
	size_t blocks;
	size_t quads;
	size_t blocks_max;
	size_t stage_quads_max;
	int disabled;
	int forget_text;
	int forget_all;
	uint32_t target_scale;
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
	/* A picture added to its parent (plus-lighter), and one blended with a copy of what is under it (none when they could not be made). */
	VkPipeline plus;
	VkPipeline mix;
	/* One box of a backdrop's blur, mirroring the pixels at the edges of the region (none when it could not be made). */
	VkPipeline mirror;
	/* The passes of a <filter>'s program, a part each, made when a program first needs it (LAYER_PART_*). */
	VkPipeline filter[LAYER_FILTER_PARTS];
	int filter_state[LAYER_FILTER_PARTS];
	/* The vertex stage of the layer pipelines, kept for the ones made later. */
	VkShaderModule vertex;
	/* The pictures can be copied into (a backdrop's pixels are). */
	int transfer;

	/* The uniform block the two pipelines read by dynamic offset: its buffer (host-visible, zeroed) and the set that names it. */
	VkDescriptorSet uniform_set;
	VkBuffer uniform_buffer;
	VkDeviceMemory uniform_memory;
	size_t uniform_memory_bytes;
	float *uniform_map;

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
int layer_take_temp(struct paint_gpu *gpu, uint32_t width, uint32_t height, size_t *index);
void layer_give_back(struct paint_gpu *gpu, size_t index);
void layer_filters_prepare(struct paint_gpu *gpu, const struct css_filter *filters, int count);
int layer_filters_ready(const struct paint_gpu *gpu, const struct css_filter *filters, int count);
int layer_filters(struct paint_gpu *gpu, struct paint_gpu_job *job, const struct css_filter *filters, int count, int turned);
void layer_frame_begin(struct paint_gpu *gpu);
void layer_frame_end(struct paint_gpu *gpu);
void layer_frame_done(struct paint_gpu *gpu, int submitted);
void layer_forget_text(struct paint_gpu *gpu);
void layer_forget_all(struct paint_gpu *gpu);
void layer_frame_discard(struct paint_gpu *gpu);
void layer_discard(struct paint_gpu *gpu, size_t index);
void layer_frame_reset(struct paint_gpu *gpu);
VkResult layer_stage(struct paint_gpu *gpu);
void layer_record(struct paint_gpu *gpu, VkCommandBuffer commands);
void layer_record_composite(struct paint_gpu *gpu, VkCommandBuffer commands, size_t job, VkExtent2D extent);
void layer_job_release(struct paint_gpu_job *job);
int layer_backdrop_ready(const struct paint_gpu *gpu);
int layer_backdrop(struct paint_gpu *gpu, struct paint_gpu_job *job, const struct css_filter *filters, int count, uint32_t width, uint32_t height, uint64_t key);
void layer_record_backdrop(struct paint_gpu *gpu, VkCommandBuffer commands, size_t job);
int layer_blend_ready(const struct paint_gpu *gpu, int blend);

/* The renderer's helpers the layers share (vulkan.c). */
VkResult paint_gpu_memory(VkPhysicalDevice physical, VkDevice device, const VkMemoryRequirements *requirements, VkMemoryPropertyFlags wanted, VkDeviceMemory *memory, const char **operation);
VkResult paint_gpu_module(struct paint_gpu *gpu, const uint32_t *code, size_t size, VkShaderModule *module);
void paint_gpu_dependencies(VkSubpassDependency *dependencies);
VkResult paint_gpu_pass_make(struct paint_gpu *gpu, VkAttachmentLoadOp load, VkImageLayout initial, VkImageLayout final_layout, VkRenderPass *pass);
size_t paint_gpu_commands_record(struct paint_gpu *gpu, VkCommandBuffer commands, const struct wb_vector *list, size_t first, VkExtent2D extent);
void paint_gpu_scissor(const struct paint_gpu *gpu, VkCommandBuffer commands, const VkRect2D *scissor);

#endif
