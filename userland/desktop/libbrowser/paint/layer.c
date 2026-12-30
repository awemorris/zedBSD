/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pool of the pictures of groups (layer.h): the Vulkan objects they are
 * drawn and read with, the pictures themselves with their keys, and the
 * budget and the order in which they are given up.
 */

#include "paint/diagnose.h"
#include "paint/layer.h"
#include "paint/mapping.h"
#include "paint/shaders.h"

#include "base/stats.h"
#include "svg/svg-filter-program.h"
#include "svg/svg-filter.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The PCI vendors whose GPUs take the longer command buffer of a frame's filters. */
#define LAYER_VENDOR_INTEL	0x8086U
#define LAYER_VENDOR_NVIDIA	0x10deU
#define LAYER_VENDOR_AMD	0x1002U

/* The bytes of the push constants the layer shaders share: the frame's size, a tint and the counts, and a backdrop's own shape. */
#define LAYER_PUSH_BYTES	128U
#define LAYER_PUSH_FLOATS	32U

/* The widest deviation a backdrop is blurred with at its own size, and the most times a wider one's picture is halved. */
#define LAYER_BACKDROP_SIGMA	8.0f
#define LAYER_BACKDROP_HALVES	4

/* What a program's pass does (shaders/filter.glsl's mode). */
#define LAYER_STEP_FLOOD	0
#define LAYER_STEP_COMBINE	1
#define LAYER_STEP_MATRIX	2
#define LAYER_STEP_TRANSFER	3
#define LAYER_STEP_BLUR		4
#define LAYER_STEP_OFFSET	5
#define LAYER_STEP_SHADE	6
#define LAYER_STEP_UNDER	7
#define LAYER_STEP_COPY		8
#define LAYER_STEP_ALPHA	9

/* The most values the four transfer tables of a step have in a block, and one channel's. */
#define LAYER_TABLE_VALUES	192
#define LAYER_TABLE_CHANNEL	64

/* Where the transfer tables' values start in a block (after three vectors a channel), in floats. */
#define LAYER_TABLE_AT		48

/* The shader of each part of a program's passes, by LAYER_FILTER_*. */
static const struct {
	const uint32_t *words;
	size_t size;
} layer_filter_shaders[LAYER_FILTER_PARTS] = {
	{paint_filter_frag, sizeof(paint_filter_frag)},
	{paint_filter_combine_frag, sizeof(paint_filter_combine_frag)},
	{paint_filter_transfer_frag, sizeof(paint_filter_transfer_frag)},
	{paint_filter_blur_frag, sizeof(paint_filter_blur_frag)},
	{paint_filter_move_frag, sizeof(paint_filter_move_frag)}
};

static VkResult layer_objects(struct paint_gpu *gpu, struct paint_gpu_layers *layers);
static VkResult layer_pass(struct paint_gpu *gpu, struct paint_gpu_layers *layers);
static VkResult layer_sets(struct paint_gpu *gpu, struct paint_gpu_layers *layers);
static VkResult layer_pipelines(struct paint_gpu *gpu, struct paint_gpu_layers *layers);
static VkResult layer_pipeline(struct paint_gpu *gpu, struct paint_gpu_layers *layers, VkShaderModule vertex, VkShaderModule fragment, int additive, VkPipeline *pipeline);
static void layer_objects_free(struct paint_gpu *gpu, struct paint_gpu_layers *layers);
static VkResult layer_create(struct paint_gpu *gpu, struct paint_gpu_layers *layers, struct paint_gpu_layer *layer, uint32_t width, uint32_t height, int evict);
static int layer_new(struct paint_gpu *gpu, struct paint_gpu_layers *layers, uint32_t width, uint32_t height, size_t estimate, int evict, size_t *index);
static int layer_room(const struct paint_gpu_layers *layers);
static void layer_free(struct paint_gpu_layer *layer);
static void layer_destroy(struct paint_gpu *gpu, struct paint_gpu_layers *layers, struct paint_gpu_layer *layer);
static VkResult layer_buffers(struct paint_gpu *gpu, struct paint_gpu_layers *layers);
static VkResult layer_buffer(struct paint_gpu *gpu, VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer *buffer, VkDeviceMemory *memory, size_t *bytes, void **map);
static int layer_slot(struct paint_gpu *gpu, struct paint_gpu_layers *layers, size_t *index);
static int layer_evict(struct paint_gpu *gpu, struct paint_gpu_layers *layers, int current);
static uint32_t layer_round(uint32_t value);
static void layer_limits(const struct paint_gpu *gpu, struct paint_gpu_layers *layers);
static int layer_acquire(struct paint_gpu *gpu, uint64_t key, uint32_t width, uint32_t height, int text, int temp, size_t *index, int *cached);
static int layer_rank(const struct paint_gpu_layer *layer);
struct layer_build;
static int build_temp(struct layer_build *build, uint32_t width, uint32_t height, size_t *index);
static int build_shared(const struct layer_build *build, uint32_t width, uint32_t height, size_t *index);
static int build_target(struct layer_build *build, int last, uint32_t width, uint32_t height, size_t *index);
static int build_block(struct layer_build *build, uint32_t *offset, float **data);
static int build_stage(struct layer_build *build, const struct paint_gpu_stage *stage);
static void build_undo(struct layer_build *build);
static void build_pass(struct paint_gpu_stage *stage, int kind, size_t source, size_t target, uint32_t width, uint32_t height);
static int build_color(struct layer_build *build, const struct css_filter *const *functions, int count, size_t source, uint32_t width, uint32_t height, int last, size_t *result);
static int build_blur(struct layer_build *build, size_t source, uint32_t width, uint32_t height, float sigma, int last, size_t *result);
static int build_shadow(struct layer_build *build, const struct css_filter *filter, size_t source, uint32_t width, uint32_t height, int last, size_t *result);
struct layer_program;
static unsigned program_parts(const struct svg_filter_program *program);
static void layer_filter_make(struct paint_gpu *gpu, struct paint_gpu_layers *layers, int part);
static int program_ready(const struct paint_gpu_layers *layers, const struct svg_filter_program *program);
static int layer_filter_part(int mode);
static int build_program(struct layer_build *build, const struct svg_filter_program *program, size_t source, uint32_t width, uint32_t height, size_t *result);
static int program_temp(struct layer_program *run, uint32_t width, uint32_t height, size_t *index);
static void program_release(struct layer_program *run, int step);
static void program_box(const struct layer_program *run, const struct svg_filter_step *step, int box[4]);
static int program_whole(const struct layer_program *run, const int box[4]);
static void program_pass(const struct layer_program *run, struct paint_gpu_stage *stage, int mode, size_t first, size_t second, size_t target, int linear, const int box[4]);
static int program_draw(struct layer_program *run, int mode, size_t first, size_t second, int linear, const int box[4], const float *tint, size_t *result);
static int program_alias(struct layer_program *run, size_t input, const int box[4], size_t *result);
static int program_combine(struct layer_program *run, const struct svg_filter_step *step, size_t first, size_t second, const int box[4], size_t *result);
static int program_blur(struct layer_program *run, size_t input, const float sigma[2], int linear, const int box[4], size_t *result);
static int program_blur_axis(struct layer_program *run, size_t source, uint32_t width, uint32_t height, const float *weights, int taps, int first, int vertical, int linear, const int box[4], size_t *result);
static int program_move(struct layer_program *run, const struct svg_filter_step *step, size_t input, const int box[4], size_t *result);
static int program_matrix(struct layer_program *run, const struct svg_filter_step *step, size_t input, const int box[4], size_t *result);
static int program_table(struct layer_program *run, const struct svg_filter_step *step, size_t input, const int box[4], size_t *result);
static int program_step_draw(struct layer_program *run, const struct svg_filter_step *step, size_t first, size_t second, const int box[4], size_t *result);
static void layer_quad(float *vertex, const float *rect, const float *part, const struct paint_gpu_layer *layer);
static void layer_begin(struct paint_gpu *gpu, VkCommandBuffer commands, const struct paint_gpu_layer *layer, uint32_t width, uint32_t height);
static void layer_draw(struct paint_gpu *gpu, VkCommandBuffer commands, VkPipeline pipeline, size_t picture, const struct paint_gpu_layer *under, uint32_t block, size_t quad, const float *push);
static void layer_record_stage(struct paint_gpu *gpu, VkCommandBuffer commands, const struct paint_gpu_stage *stage);
static int build_other(struct layer_build *build, size_t grab, size_t *spare, int *spare_taken, size_t current, uint32_t width, uint32_t height, size_t *target);
static void layer_barrier(VkCommandBuffer commands, const struct paint_gpu_layer *layer, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags source_stage, VkPipelineStageFlags target_stage, VkAccessFlags source_access, VkAccessFlags target_access);

/*
 * Makes the pool of pictures for a renderer: the render pass and the samplers
 * and descriptors the pictures use, and the two pipelines that compose and
 * blur them (every pipeline the renderer draws with is made at open, because a
 * pipeline's creation is slow on some GPUs, except the <filter> programs'
 * passes, made when a program first needs them).  budget is the most bytes of
 * picture memory kept.
 *
 * When an object cannot be made the pictures are switched off (the renderer
 * draws without them) and the Vulkan error is reported; gpu->operation names
 * the call.  The renderer is not made to fail by it.
 */
VkResult
layer_pool_open(
	struct paint_gpu *gpu,
	size_t budget)
{
	struct paint_gpu_layers *layers;
	int64_t started;
	VkResult error;

	/* The pool's own table; without memory for it there are no pictures. */
	layers = calloc(1U, sizeof(*layers));
	if (layers == NULL)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	wb_vector_init(&layers->table, sizeof(struct paint_gpu_layer));
	layers->budget = budget;
	layer_limits(gpu, layers);
	layers->target_scale = 1U;
	gpu->layers = layers;

	/* The objects, and the time the pipelines among them took is counted with the renderer's. */
	started = wb_stats_now_us();
	error = layer_objects(gpu, layers);
	wb_stats_add(WB_STAT_GPU_PIPELINE_US, wb_stats_now_us() - started);

	/* A pool without its objects is off: pictures are refused, and what was made goes. */
	if (error != VK_SUCCESS) {
		layers->disabled = 1;
		wb_stats_set(WB_STAT_GPU_LAYER_DISABLED, 1);
		layer_objects_free(gpu, layers);
		return error;
	}

	/* Succeeded: pictures can be taken. */
	return VK_SUCCESS;
}

/*
 * Sets how many blocks and quads a frame's filters may take: the GPUs of
 * Intel, NVIDIA and AMD, and a device on the CPU (llvmpipe, which the tests
 * use), take a command buffer of as many passes as a full screen of filtered
 * boxes needs.  Others keep the fewer: a driver may hold only so many render
 * jobs in one command buffer, and its limits or speed are not known.
 */
static void
layer_limits(
	const struct paint_gpu *gpu,
	struct paint_gpu_layers *layers)
{
	VkPhysicalDeviceProperties device;

	layers->stage_quads_max = LAYER_STAGE_QUADS_FEW;
	layers->blocks_max = LAYER_BLOCKS_FEW;
	vkGetPhysicalDeviceProperties(gpu->physical, &device);
	if (device.vendorID != LAYER_VENDOR_INTEL &&
	    device.vendorID != LAYER_VENDOR_NVIDIA &&
	    device.vendorID != LAYER_VENDOR_AMD &&
	    device.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU)
		return;
	layers->stage_quads_max = LAYER_STAGE_QUADS_MANY;
	layers->blocks_max = LAYER_BLOCKS_MANY;
}

/*
 * Destroys every picture and object of the pool, once the device has finished
 * with them.
 */
void
layer_pool_close(
	struct paint_gpu *gpu)
{
	struct paint_gpu_layer *layer;
	struct paint_gpu_layers *layers;
	size_t index;

	/* No pool was made. */
	layers = gpu->layers;
	if (layers == NULL)
		return;

	/* Each picture's objects. */
	for (index = 0; index < layers->table.count; index++) {
		layer = wb_vector_at(&layers->table, index);
		layer_destroy(gpu, layers, layer);
	}

	/* The pool's objects, then the pool. */
	layer_objects_free(gpu, layers);
	wb_vector_release(&layers->table);
	free(layers);
	gpu->layers = NULL;
}

/*
 * Takes the picture of a group for the frame being staged: the one kept under
 * key (cached is then 1: its pixels are there, filters applied, and only its
 * composition is to be drawn), or another that is free or the least recently
 * used and not wanted by the last frame (cached is then 0 and the frame draws
 * it; it is reserved: it holds the group's picture only once the frame was
 * submitted, and is not a picture to find until then).  width and height are
 * the picture's size in texels; text says it holds glyphs.  index is the
 * picture's place in the pool.
 *
 * Returns 0, ENOMEM when the budget, the frame's number of pictures or the
 * device's memory has no room (the caller draws the group without a picture),
 * ENOTSUP when pictures are off (also when a picture could not be made for
 * another reason: the pictures are then switched off, the Vulkan result is
 * kept in the pool and counted), or EINVAL for a size past
 * PAINT_GPU_LAYER_EDGE.
 */
int
layer_take(
	struct paint_gpu *gpu,
	uint64_t key,
	uint32_t width,
	uint32_t height,
	int text,
	size_t *index,
	int *cached)
{
	return layer_acquire(gpu, key, width, height, text, 0, index, cached);
}

/*
 * Takes a picture for one pass of a filter of the frame being staged: one
 * that no key names, drawn whatever it held, and kept until a later frame
 * needs a picture of the size again.  It is reserved for the frame.  The
 * results are those of layer_take, with ENOMEM also when the frame has taken
 * LAYER_TEMPS_FRAME of them.
 */
int
layer_take_temp(
	struct paint_gpu *gpu,
	uint32_t width,
	uint32_t height,
	size_t *index)
{
	int cached;

	return layer_acquire(gpu, 0, width, height, 0, 1, index, &cached);
}

/*
 * Gives back a picture the frame being staged took and will not draw (the
 * group that wanted it is drawn without): it is free again.  A kept picture
 * that was only found (it is drawn) stays, and the frame does not count it.
 */
void
layer_give_back(
	struct paint_gpu *gpu,
	size_t index)
{
	struct paint_gpu_layer *layer;
	struct paint_gpu_layers *layers;

	/* Only a picture reserved by this frame can be given back. */
	layers = gpu->layers;
	if (layers == NULL || index >= layers->table.count)
		return;
	layer = wb_vector_at(&layers->table, index);
	if (layer->state == LAYER_DRAWN && !layer->temp) {
		if (layers->taken > 0)
			layers->taken--;
		return;
	}
	if (layer->state != LAYER_RESERVED)
		return;

	/* The frame's count of pictures goes down with it. */
	if (layer->temp) {
		if (layers->temps > 0)
			layers->temps--;
	} else if (layers->taken > 0) {
		layers->taken--;
	}
	layer_free(layer);
}

/* Orders the pictures that can be drawn over: a free one first, then a filter's pass picture (it holds nothing worth keeping), then a group's. */
static int
layer_rank(
	const struct paint_gpu_layer *layer)
{
	if (layer->state == LAYER_FREE)
		return 0;
	if (layer->temp)
		return 1;
	return 2;
}

/* Takes a picture for a key (layer_take) or for a pass of a filter (layer_take_temp). */
static int
layer_acquire(
	struct paint_gpu *gpu,
	uint64_t key,
	uint32_t width,
	uint32_t height,
	int text,
	int temp,
	size_t *index,
	int *cached)
{
	struct paint_gpu_layer *layer;
	struct paint_gpu_layer *best;
	struct paint_gpu_layer *stale;
	struct paint_gpu_layers *layers;
	size_t best_index;
	size_t stale_index;
	size_t slot;
	size_t estimate;
	uint32_t round_width;
	uint32_t round_height;
	int error;

	/* Pictures are off. */
	layers = gpu->layers;
	if (layers == NULL || layers->disabled)
		return ENOTSUP;

	/* A picture has a size, within the largest image. */
	if (width == 0U || height == 0U || width > PAINT_GPU_LAYER_EDGE || height > PAINT_GPU_LAYER_EDGE)
		return EINVAL;

	/* A frame composes only so many pictures, and a frame's filters take only so many for their passes. */
	if (temp && layers->temps >= LAYER_TEMPS_FRAME)
		return ENOMEM;
	if (!temp && layers->taken >= PAINT_GPU_LAYERS_FRAME)
		return ENOMEM;

	/* A drawn picture of the same key and size is the one wanted. */
	for (slot = 0; !temp && slot < layers->table.count; slot++) {
		layer = wb_vector_at(&layers->table, slot);
		if (layer->state != LAYER_DRAWN || layer->temp)
			continue;
		if (layer->key != key)
			continue;
		if (layer->picture_width != width || layer->picture_height != height)
			continue;
		layer->used = gpu->frame;
		layer->stamp = wb_stats_now_us();
		layer->found = 1;
		layers->taken++;
		*index = slot;
		*cached = 1;

		/* Succeeded: the group's picture is kept. */
		return 0;
	}

	/*
	 * An image of the same rounded size that nothing needs is drawn over: a free one, or a drawn one that neither
	 * this frame nor the last took (the last frame's groups are drawn again by the next); a filter's pass picture
	 * of the last frame is wanted again by the passes of this one, and no other frame's group wants it.  That the
	 * last frame's pass pictures are written again assumes the frame before has finished on the device (one frame
	 * is in flight): with more, a pass would write what the device still reads.
	 */
	round_width = layer_round(width);
	round_height = layer_round(height);
	best = NULL;
	best_index = 0;
	for (slot = 0; slot < layers->table.count; slot++) {
		layer = wb_vector_at(&layers->table, slot);
		if (layer->state != LAYER_FREE && layer->state != LAYER_DRAWN)
			continue;
		if (layer->width != round_width || layer->height != round_height)
			continue;
		if (layer->state == LAYER_DRAWN && layer->used >= gpu->frame)
			continue;
		if (layer->state == LAYER_DRAWN && !(temp && layer->temp) && layer->used + 1U >= gpu->frame)
			continue;
		if (best == NULL ||
		    layer_rank(layer) < layer_rank(best) ||
		    (layer_rank(layer) == layer_rank(best) && layer->used < best->used)) {
			best = layer;
			best_index = slot;
		}
	}

	/*
	 * A drawn picture of a group is given up for the new one only when the budget has no room for another image, or when
	 * no frame has found it since it was drawn: a group that changes with each frame then goes through a few pictures.
	 */
	estimate = (size_t)round_width * (size_t)round_height * 4U;
	stale = NULL;
	stale_index = 0;
	if (best != NULL && best->state == LAYER_DRAWN && !best->temp && (best->found || best->used + LAYER_UNFOUND_FRAMES > gpu->frame) && layers->bytes + estimate <= layers->budget && layer_room(layers)) {
		stale = best;
		stale_index = best_index;
		best = NULL;
	}

	/* A new image, when the budget has room for it after the oldest pictures are given up (none are, when one can be reused instead). */
	if (best == NULL) {
		error = layer_new(gpu, layers, round_width, round_height, estimate, stale == NULL, &best_index);
		if (error == 0) {
			best = wb_vector_at(&layers->table, best_index);
		} else if (error == ENOMEM && stale != NULL) {
			best = stale;
			best_index = stale_index;
		} else {
			return error;
		}
	}

	/* The picture is reserved for this frame: it is drawn by the frame, and nothing finds it until the frame was submitted. */
	best->key = key;
	best->picture_width = width;
	best->picture_height = height;
	best->text = text;
	best->discard = 0;
	best->temp = temp;
	best->shared = 0;
	best->found = 0;
	best->used = gpu->frame;
	best->stamp = wb_stats_now_us();
	best->state = LAYER_RESERVED;
	if (temp)
		layers->temps++;
	else
		layers->taken++;
	*index = best_index;
	*cached = 0;

	/* Succeeded: the picture to draw. */
	return 0;
}

/*
 * Makes the image of a new picture, of the rounded size width by height, in a
 * place of the table: the pool's budget is made room in first when evict says
 * the oldest pictures may be given up for it (estimate is the memory it will
 * take, to see that giving them up can help).  Returns 0 with the place in
 * index, ENOMEM when there is no room for it, or ENOTSUP after a Vulkan call
 * failed (the pictures are switched off: the group is drawn without one).
 */
static int
layer_new(
	struct paint_gpu *gpu,
	struct paint_gpu_layers *layers,
	uint32_t width,
	uint32_t height,
	size_t estimate,
	int evict,
	size_t *index)
{
	struct paint_gpu_layer *layer;
	size_t reclaimable;
	size_t slot;
	size_t place;
	VkResult created;
	int error;

	/* What the pictures that can be given up would free: if that does not make room, none are given up for nothing. */
	if (evict) {
		reclaimable = 0;
		for (slot = 0; slot < layers->table.count; slot++) {
			layer = wb_vector_at(&layers->table, slot);
			if (layer->state != LAYER_FREE && layer->state != LAYER_DRAWN)
				continue;
			if (layer->state == LAYER_DRAWN && layer->used >= gpu->frame)
				continue;
			reclaimable += layer->memory_bytes;
		}
		if (layers->bytes - reclaimable + estimate > layers->budget)
			return ENOMEM;
	}

	/* A place in the table for it. */
	if (!evict && !layer_room(layers))
		return ENOMEM;
	error = layer_slot(gpu, layers, &place);
	if (error != 0)
		return error;
	layer = wb_vector_at(&layers->table, place);

	/* The image, its view, framebuffer and descriptor set; the budget is judged by the memory the image really takes. */
	created = layer_create(gpu, layers, layer, width, height, evict);
	if (created == VK_ERROR_OUT_OF_DEVICE_MEMORY || created == VK_ERROR_OUT_OF_HOST_MEMORY ||
	    created == VK_ERROR_FRAGMENTED_POOL || created == VK_ERROR_OUT_OF_POOL_MEMORY)
		return ENOMEM;
	if (created != VK_SUCCESS) {
		/* The pictures are off from now on, and the call that failed is kept. */
		layers->disabled = 1;
		layers->error = created;
		wb_stats_set(WB_STAT_GPU_LAYER_DISABLED, 1);
		wb_stats_set(WB_STAT_GPU_LAYER_ERROR, (int64_t)created);
		return ENOTSUP;
	}
	*index = place;

	/* Succeeded: the new picture's place. */
	return 0;
}

/* Tells whether the table has a place for a new picture without giving one up. */
static int
layer_room(
	const struct paint_gpu_layers *layers)
{
	const struct paint_gpu_layer *layer;
	size_t slot;

	/* A place that holds no objects, or room at the end. */
	if (layers->table.count < LAYER_TABLE_MAX)
		return 1;
	for (slot = 0; slot < layers->table.count; slot++) {
		layer = wb_vector_at(&layers->table, slot);
		if (layer->state == LAYER_EMPTY)
			return 1;
	}
	return 0;
}

/* Makes a place that holds a picture nothing but free. */
static void
layer_free(
	struct paint_gpu_layer *layer)
{
	layer->state = LAYER_FREE;
	layer->key = 0;
	layer->text = 0;
	layer->discard = 0;
	layer->temp = 0;
	layer->shared = 0;
}

/*
 * Starts the next frame's staging: the frame's number moves on (the pictures'
 * order of use counts in it), no picture is taken yet, and a picture still
 * reserved from a frame nobody reported on is given up (it may not have been
 * drawn).
 */
void
layer_frame_begin(
	struct paint_gpu *gpu)
{
	struct paint_gpu_layer *layer;
	struct paint_gpu_layers *layers;
	size_t index;

	/* The frame's number is what the least recently used order counts in. */
	gpu->frame++;

	/* No pool, nothing more. */
	layers = gpu->layers;
	if (layers == NULL)
		return;
	layers->taken = 0;
	layers->temps = 0;
	layers->blocks = 0;
	layers->quads = 0;

	/* A reserved picture that was never reported as submitted holds nothing to trust. */
	for (index = 0; index < layers->table.count; index++) {
		layer = wb_vector_at(&layers->table, index);
		if (layer->state != LAYER_RESERVED)
			continue;
		layer_free(layer);
	}
}

/*
 * Ends the frame that has finished on the GPU: the pictures of the glyphs of
 * faces that changed go (all of them when the page changed), the free pictures
 * and the drawn ones nobody used for a while are destroyed, and the pool is
 * brought under its budget by giving up the least recently used pictures that
 * the last frame did not use.  Called at the start of the next frame, after the
 * last one's fence.
 */
void
layer_frame_end(
	struct paint_gpu *gpu)
{
	struct paint_gpu_layer *layer;
	struct paint_gpu_layers *layers;
	size_t index;
	int64_t now;
	int evicted;

	/* No pool, nothing to keep. */
	layers = gpu->layers;
	if (layers == NULL)
		return;

	/* The text system's faces changed: a face's number may now mean another font, so the pictures of glyphs hold nothing to trust. */
	if (layers->forget_text) {
		for (index = 0; index < layers->table.count; index++) {
			layer = wb_vector_at(&layers->table, index);
			if (layer->state != LAYER_DRAWN || !layer->text)
				continue;
			layer_free(layer);
		}
		layers->forget_text = 0;
	}

	/*
	 * The free pictures hold nothing; the drawn ones go when the page changed or nobody wanted them for a while nor
	 * in the last LAYER_IDLE_FRAMES frames, the one that finished among them (every one when pictures are off).
	 */
	now = wb_stats_now_us();
	for (index = 0; index < layers->table.count; index++) {
		layer = wb_vector_at(&layers->table, index);
		if (layer->state == LAYER_FREE ||
		    (layer->state == LAYER_DRAWN &&
		     (layers->forget_all || layers->disabled ||
		      (now - layer->stamp > LAYER_IDLE_US && layer->used + LAYER_IDLE_FRAMES <= gpu->frame))))
			layer_destroy(gpu, layers, layer);
	}
	layers->forget_all = 0;

	/* Over the budget: the pictures that were used longest ago go, but not the ones the last frame drew. */
	while (layers->bytes > layers->budget) {
		evicted = layer_evict(gpu, layers, 0);
		if (!evicted)
			break;
	}
}

/*
 * Asks for the pictures that hold glyphs to be given up: the text system's
 * faces changed.  They go at the end of the frame that is running, when no work
 * reads them.
 */
void
layer_forget_text(
	struct paint_gpu *gpu)
{
	/* Without a pool there is nothing to forget. */
	if (gpu->layers == NULL)
		return;

	/* The next frame's end drops them. */
	gpu->layers->forget_text = 1;
}

/*
 * Asks for every picture to be given up: the page changed.  They go at the end
 * of the frame that is running, when no work reads them.
 */
void
layer_forget_all(
	struct paint_gpu *gpu)
{
	/* Without a pool there is nothing to forget. */
	if (gpu->layers == NULL)
		return;

	/* The next frame's end drops them. */
	gpu->layers->forget_all = 1;
}

/*
 * Marks the pictures the frame being staged reserved as drawn incomplete (the
 * atlas had no room for everything): they are not kept as the pictures of
 * their keys, whether or not the frame is submitted.
 */
void
layer_frame_discard(
	struct paint_gpu *gpu)
{
	struct paint_gpu_layer *layer;
	struct paint_gpu_layers *layers;
	size_t index;

	/* No pool, nothing was reserved. */
	layers = gpu->layers;
	if (layers == NULL)
		return;

	/* Each picture the frame reserved. */
	for (index = 0; index < layers->table.count; index++) {
		layer = wb_vector_at(&layers->table, index);
		if (layer->state == LAYER_RESERVED)
			layer->discard = 1;
	}
}

/*
 * Marks one picture the frame being staged reserved as drawn incomplete (an
 * item inside it was drawn without what it asks for): it is not kept as the
 * picture of its key, whether or not the frame is submitted.
 */
void
layer_discard(
	struct paint_gpu *gpu,
	size_t index)
{
	struct paint_gpu_layer *layer;

	/* The picture named, when the frame reserved it. */
	layer = wb_vector_at(&gpu->layers->table, index);
	if (layer->state == LAYER_RESERVED)
		layer->discard = 1;
}

/*
 * Tells the pool how the frame that was staged ended (paint_gpu_frame_done):
 * submitted, its reserved pictures are drawn (they hold the pictures of their
 * keys, unless the frame drew them incomplete); not submitted (the frame failed
 * or was not drawn), they hold nothing and are free.
 */
void
layer_frame_done(
	struct paint_gpu *gpu,
	int submitted)
{
	struct paint_gpu_layer *layer;
	struct paint_gpu_layers *layers;
	size_t index;

	/* No pool, nothing was reserved. */
	layers = gpu->layers;
	if (layers == NULL)
		return;

	/* Each picture the frame reserved. */
	for (index = 0; index < layers->table.count; index++) {
		layer = wb_vector_at(&layers->table, index);
		if (layer->state != LAYER_RESERVED)
			continue;
		if (submitted && !layer->discard) {
			layer->state = LAYER_DRAWN;
			continue;
		}
		layer_free(layer);
	}
}

/* Makes the pool's objects in the order they depend on each other. */
static VkResult
layer_objects(
	struct paint_gpu *gpu,
	struct paint_gpu_layers *layers)
{
	VkSamplerCreateInfo sampler;
	VkFormatProperties properties;
	VkResult error;

	/*
	 * Whether a picture can be copied into (a backdrop's pixels are): its image is then made for it.  Only the
	 * transfer bit is taken: a device that reports no such bit gets no such usage, or every layer image could be refused.
	 */
	vkGetPhysicalDeviceFormatProperties(gpu->physical, gpu->format, &properties);
	layers->transfer = (properties.optimalTilingFeatures & VK_FORMAT_FEATURE_TRANSFER_DST_BIT) != 0U;

	/* The pass the pictures are drawn in. */
	error = layer_pass(gpu, layers);
	if (error != VK_SUCCESS)
		return error;

	/* The linear sampler: a picture read between texels is mixed, as the CPU renderer mixes the four it takes. */
	memset(&sampler, 0, sizeof(sampler));
	sampler.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
	sampler.magFilter = VK_FILTER_LINEAR;
	sampler.minFilter = VK_FILTER_LINEAR;
	sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
	sampler.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	gpu->operation = "vkCreateSampler";
	error = vkCreateSampler(gpu->device, &sampler, NULL, &layers->linear);
	if (error != VK_SUCCESS)
		return error;

	/* The set layouts and the pool the pictures' sets come from. */
	error = layer_sets(gpu, layers);
	if (error != VK_SUCCESS)
		return error;

	/* The pipelines. */
	error = layer_pipelines(gpu, layers);
	if (error != VK_SUCCESS)
		return error;

	/* The buffers the compositions read, and the set that names the uniform one. */
	error = layer_buffers(gpu, layers);
	if (error != VK_SUCCESS)
		return error;

	/* Succeeded: the pool can make pictures. */
	return VK_SUCCESS;
}

/*
 * Makes the pass a picture is drawn in: one color attachment of the target's
 * format, cleared to transparent and kept, left for a shader to read.  The
 * first dependency makes what an earlier pass of the frame read of the image
 * (it is drawn again) finish before this pass writes it; the second, the
 * drawing finish before a shader reads it.  The pass is compatible with the
 * renderer's own, so its pipelines draw in it too.
 */
static VkResult
layer_pass(
	struct paint_gpu *gpu,
	struct paint_gpu_layers *layers)
{
	VkAttachmentDescription attachment;
	VkAttachmentReference reference;
	VkSubpassDescription subpass;
	VkSubpassDependency dependencies[2];
	VkRenderPassCreateInfo create;
	VkResult error;

	/* The picture, cleared at the start and kept at the end. */
	memset(&attachment, 0, sizeof(attachment));
	attachment.format = gpu->format;
	attachment.samples = VK_SAMPLE_COUNT_1_BIT;
	attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	attachment.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

	/* The one subpass. */
	reference.attachment = 0U;
	reference.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	memset(&subpass, 0, sizeof(subpass));
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = 1U;
	subpass.pColorAttachments = &reference;

	/* The dependencies every pass of the renderer has. */
	paint_gpu_dependencies(dependencies);

	/* The pass. */
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
	create.attachmentCount = 1U;
	create.pAttachments = &attachment;
	create.subpassCount = 1U;
	create.pSubpasses = &subpass;
	create.dependencyCount = 2U;
	create.pDependencies = dependencies;
	gpu->operation = "vkCreateRenderPass";
	error = vkCreateRenderPass(gpu->device, &create, NULL, &layers->pass);
	if (error != VK_SUCCESS)
		return error;

	/* Succeeded: the pass. */
	return VK_SUCCESS;
}

/*
 * Makes the set layouts (a picture sampled; a uniform block read by dynamic
 * offset) and the pool the pictures' sets come from.  A picture's set is freed
 * with the picture, so the pool allows that, and holds as many sets as the
 * table has pictures, and the one uniform set.
 */
static VkResult
layer_sets(
	struct paint_gpu *gpu,
	struct paint_gpu_layers *layers)
{
	VkDescriptorSetLayoutBinding binding;
	VkDescriptorSetLayoutCreateInfo set_layout;
	VkDescriptorPoolSize sizes[2];
	VkDescriptorPoolCreateInfo pool;
	VkResult error;

	/* The set of a picture: one combined image sampler for the fragment shader. */
	memset(&binding, 0, sizeof(binding));
	binding.binding = 0U;
	binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	binding.descriptorCount = 1U;
	binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	memset(&set_layout, 0, sizeof(set_layout));
	set_layout.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	set_layout.bindingCount = 1U;
	set_layout.pBindings = &binding;
	gpu->operation = "vkCreateDescriptorSetLayout";
	error = vkCreateDescriptorSetLayout(gpu->device, &set_layout, NULL, &layers->set_layout);
	if (error != VK_SUCCESS)
		return error;

	/* The set of the uniform block (the filter functions of a composition, the weights of a blur): its offset is given when it is bound. */
	binding.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
	error = vkCreateDescriptorSetLayout(gpu->device, &set_layout, NULL, &layers->uniform_layout);
	if (error != VK_SUCCESS)
		return error;

	/* The pool: a set for each picture the table holds, and the uniform block's. */
	memset(sizes, 0, sizeof(sizes));
	sizes[0].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	sizes[0].descriptorCount = LAYER_TABLE_MAX;
	sizes[1].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
	sizes[1].descriptorCount = 1U;
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
	pool.maxSets = LAYER_TABLE_MAX + 1U;
	pool.poolSizeCount = 2U;
	pool.pPoolSizes = sizes;
	gpu->operation = "vkCreateDescriptorPool";
	error = vkCreateDescriptorPool(gpu->device, &pool, NULL, &layers->descriptors);
	if (error != VK_SUCCESS)
		return error;

	/* Succeeded: the layouts and the pool. */
	return VK_SUCCESS;
}

/*
 * Makes the layout the two pipelines share (a picture's set, the uniform
 * block's set and the push constants) and the two pipelines: the composition
 * (composite.vert with composite.frag) and, where the GPU's compiler takes
 * them, one axis of a blur (composite.vert with blur.frag), the blends and the
 * backdrop's blur.  The pipelines made are counted.
 */
static VkResult
layer_pipelines(
	struct paint_gpu *gpu,
	struct paint_gpu_layers *layers)
{
	VkDescriptorSetLayout set_layouts[3];
	VkPushConstantRange push;
	VkPipelineLayoutCreateInfo layout;
	VkShaderModule vertex;
	VkShaderModule composite;
	VkShaderModule blur;
	VkShaderModule mirror;
	VkShaderModule mix;
	VkResult error;

	/* The layout: a picture in set 0, the uniform block in set 1, the picture under a blend in set 2, the push constants for both stages. */
	set_layouts[0] = layers->set_layout;
	set_layouts[1] = layers->uniform_layout;
	set_layouts[2] = layers->set_layout;
	memset(&push, 0, sizeof(push));
	push.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	push.offset = 0U;
	push.size = LAYER_PUSH_BYTES;
	memset(&layout, 0, sizeof(layout));
	layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	layout.setLayoutCount = 3U;
	layout.pSetLayouts = set_layouts;
	layout.pushConstantRangeCount = 1U;
	layout.pPushConstantRanges = &push;
	gpu->operation = "vkCreatePipelineLayout";
	error = vkCreatePipelineLayout(gpu->device, &layout, NULL, &layers->layout);
	if (error != VK_SUCCESS)
		return error;

	/* The shader modules. */
	error = paint_gpu_module(gpu, paint_composite_vert, sizeof(paint_composite_vert), &vertex);
	if (error != VK_SUCCESS)
		return error;
	layers->vertex = vertex;
	error = paint_gpu_module(gpu, paint_composite_frag, sizeof(paint_composite_frag), &composite);
	if (error != VK_SUCCESS)
		return error;

	/* The composition's pipeline: no picture is drawn without it. */
	error = layer_pipeline(gpu, layers, vertex, composite, 0, &layers->composite);

	/* The blur's is made after, and without it (or when a test asks for none) a group that blurs is drawn apart: the pictures stay. */
	if (error == VK_SUCCESS && gpu->draw_mode != PAINT_DRAW_NO_BLUR && paint_gpu_module(gpu, paint_blur_frag, sizeof(paint_blur_frag), &blur) == VK_SUCCESS) {
		if (layer_pipeline(gpu, layers, vertex, blur, 0, &layers->blur) == VK_SUCCESS)
			wb_stats_add(WB_STAT_GPU_PIPELINE_COUNT, 1);
		else
			layers->blur = VK_NULL_HANDLE;
		vkDestroyShaderModule(gpu->device, blur, NULL);
	}

	/* The blends' are made after, and without them a group that blends is drawn apart: the pictures stay. */
	if (error == VK_SUCCESS) {
		if (layer_pipeline(gpu, layers, vertex, composite, 1, &layers->plus) == VK_SUCCESS)
			wb_stats_add(WB_STAT_GPU_PIPELINE_COUNT, 1);
		else
			layers->plus = VK_NULL_HANDLE;
		if (paint_gpu_module(gpu, paint_blend_frag, sizeof(paint_blend_frag), &mix) == VK_SUCCESS) {
			if (layer_pipeline(gpu, layers, vertex, mix, 0, &layers->mix) == VK_SUCCESS)
				wb_stats_add(WB_STAT_GPU_PIPELINE_COUNT, 1);
			else
				layers->mix = VK_NULL_HANDLE;
			vkDestroyShaderModule(gpu->device, mix, NULL);
		}
	}

	/* The <filter> programs' blur is refused with the blur when a test asks for none. */
	if (gpu->draw_mode == PAINT_DRAW_NO_BLUR)
		layers->filter_state[LAYER_FILTER_BLUR] = LAYER_PART_REFUSED;

	/* The backdrop's blur is made last, and without it only the backdrops are drawn apart: the pictures stay. */
	if (error == VK_SUCCESS && paint_gpu_module(gpu, paint_mirror_frag, sizeof(paint_mirror_frag), &mirror) == VK_SUCCESS) {
		if (layer_pipeline(gpu, layers, vertex, mirror, 0, &layers->mirror) == VK_SUCCESS)
			wb_stats_add(WB_STAT_GPU_PIPELINE_COUNT, 1);
		else
			layers->mirror = VK_NULL_HANDLE;
		vkDestroyShaderModule(gpu->device, mirror, NULL);
	}

	/* The module is not needed once the pipelines are made (the vertex one is kept for those made later). */
	vkDestroyShaderModule(gpu->device, composite, NULL);
	if (error != VK_SUCCESS)
		return error;

	/* The pipelines made are counted. */
	wb_stats_add(WB_STAT_GPU_PIPELINE_COUNT, 1);

	/* Succeeded: the pipelines. */
	return VK_SUCCESS;
}

/*
 * Makes one pipeline of the layer layout: a vertex is four vectors (the corner
 * in the parent and in the picture, the clip), triangles, the color blended
 * over the target as the renderer's own premultiplied output is, or (additive)
 * added to it.
 */
static VkResult
layer_pipeline(
	struct paint_gpu *gpu,
	struct paint_gpu_layers *layers,
	VkShaderModule vertex,
	VkShaderModule fragment,
	int additive,
	VkPipeline *pipeline)
{
	static const VkDynamicState dynamic[] = {
		VK_DYNAMIC_STATE_VIEWPORT,
		VK_DYNAMIC_STATE_SCISSOR
	};
	VkPipelineShaderStageCreateInfo stages[2];
	VkVertexInputBindingDescription bindings[1];
	VkVertexInputAttributeDescription attributes[5];
	VkPipelineVertexInputStateCreateInfo input;
	VkPipelineInputAssemblyStateCreateInfo assembly;
	VkPipelineViewportStateCreateInfo viewport;
	VkPipelineRasterizationStateCreateInfo raster;
	VkPipelineMultisampleStateCreateInfo multisample;
	VkPipelineColorBlendAttachmentState blend_attachment;
	VkPipelineColorBlendStateCreateInfo blend;
	VkPipelineDynamicStateCreateInfo dynamic_state;
	VkGraphicsPipelineCreateInfo create;
	uint32_t index;
	VkResult error;

	/* The two stages. */
	memset(stages, 0, sizeof(stages));
	stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	stages[0].module = vertex;
	stages[0].pName = "main";
	stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	stages[1].module = fragment;
	stages[1].pName = "main";

	/* One binding, and its five vectors at locations 0 to 4. */
	memset(bindings, 0, sizeof(bindings));
	bindings[0].binding = 0U;
	bindings[0].stride = LAYER_VERTEX_BYTES;
	bindings[0].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
	memset(attributes, 0, sizeof(attributes));
	for (index = 0U; index < 5U; index++) {
		attributes[index].location = index;
		attributes[index].binding = 0U;
		attributes[index].format = VK_FORMAT_R32G32B32A32_SFLOAT;
		attributes[index].offset = index * 4U * (uint32_t)sizeof(float);
	}

	/* The input state: that buffer, drawn as a list of triangles. */
	memset(&input, 0, sizeof(input));
	input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
	input.vertexBindingDescriptionCount = 1U;
	input.pVertexBindingDescriptions = bindings;
	input.vertexAttributeDescriptionCount = 5U;
	input.pVertexAttributeDescriptions = attributes;
	memset(&assembly, 0, sizeof(assembly));
	assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
	assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

	/* The viewport and scissor follow the target (the picture or the frame), set when it is drawn. */
	memset(&viewport, 0, sizeof(viewport));
	viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
	viewport.viewportCount = 1U;
	viewport.scissorCount = 1U;
	memset(&raster, 0, sizeof(raster));
	raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
	raster.polygonMode = VK_POLYGON_MODE_FILL;
	raster.cullMode = VK_CULL_MODE_NONE;
	raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
	raster.lineWidth = 1.0f;
	memset(&multisample, 0, sizeof(multisample));
	multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
	multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

	/* The color leaves the shader premultiplied: over the target. */
	memset(&blend_attachment, 0, sizeof(blend_attachment));
	blend_attachment.blendEnable = VK_TRUE;
	blend_attachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
	blend_attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	blend_attachment.colorBlendOp = VK_BLEND_OP_ADD;
	blend_attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
	blend_attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	blend_attachment.alphaBlendOp = VK_BLEND_OP_ADD;
	blend_attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
	    VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
	if (additive) {
		/* Plus-lighter: the sum, which the target's channels cut at 1. */
		blend_attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
		blend_attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
	}
	memset(&blend, 0, sizeof(blend));
	blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
	blend.attachmentCount = 1U;
	blend.pAttachments = &blend_attachment;
	memset(&dynamic_state, 0, sizeof(dynamic_state));
	dynamic_state.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
	dynamic_state.dynamicStateCount = 2U;
	dynamic_state.pDynamicStates = dynamic;

	/* The pipeline, made for the picture's pass (the renderer's own pass is compatible with it). */
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
	create.stageCount = 2U;
	create.pStages = stages;
	create.pVertexInputState = &input;
	create.pInputAssemblyState = &assembly;
	create.pViewportState = &viewport;
	create.pRasterizationState = &raster;
	create.pMultisampleState = &multisample;
	create.pColorBlendState = &blend;
	create.pDynamicState = &dynamic_state;
	create.layout = layers->layout;
	create.renderPass = layers->pass;
	gpu->operation = "vkCreateGraphicsPipelines";
	error = vkCreateGraphicsPipelines(gpu->device, VK_NULL_HANDLE, 1U, &create, NULL, pipeline);
	if (error != VK_SUCCESS)
		return error;

	/* Succeeded: the pipeline. */
	return VK_SUCCESS;
}

/* Destroys the pool's Vulkan objects that were made, once nothing runs. */
static void
layer_objects_free(
	struct paint_gpu *gpu,
	struct paint_gpu_layers *layers)
{
	int part;

	/* The buffers and their memory (the uniform block's set goes with its pool). */
	if (layers->vertex_buffer != VK_NULL_HANDLE)
		vkDestroyBuffer(gpu->device, layers->vertex_buffer, NULL);
	if (layers->vertex_memory != VK_NULL_HANDLE) {
		vkFreeMemory(gpu->device, layers->vertex_memory, NULL);
		wb_stats_memory_add(WB_MEMORY_GPU, -(int64_t)layers->vertex_memory_bytes);
	}
	if (layers->uniform_buffer != VK_NULL_HANDLE)
		vkDestroyBuffer(gpu->device, layers->uniform_buffer, NULL);
	if (layers->uniform_memory != VK_NULL_HANDLE) {
		vkFreeMemory(gpu->device, layers->uniform_memory, NULL);
		wb_stats_memory_add(WB_MEMORY_GPU, -(int64_t)layers->uniform_memory_bytes);
	}
	layers->vertex_buffer = VK_NULL_HANDLE;
	layers->vertex_memory = VK_NULL_HANDLE;
	layers->vertex_map = NULL;
	layers->uniform_buffer = VK_NULL_HANDLE;
	layers->uniform_memory = VK_NULL_HANDLE;
	layers->uniform_set = VK_NULL_HANDLE;
	layers->uniform_map = NULL;

	/* The device's objects, children before the objects they were made from. */
	if (layers->mix != VK_NULL_HANDLE)
		vkDestroyPipeline(gpu->device, layers->mix, NULL);
	if (layers->plus != VK_NULL_HANDLE)
		vkDestroyPipeline(gpu->device, layers->plus, NULL);
	if (layers->mirror != VK_NULL_HANDLE)
		vkDestroyPipeline(gpu->device, layers->mirror, NULL);
	for (part = 0; part < LAYER_FILTER_PARTS; part++) {
		if (layers->filter[part] != VK_NULL_HANDLE)
			vkDestroyPipeline(gpu->device, layers->filter[part], NULL);
		layers->filter[part] = VK_NULL_HANDLE;
		layers->filter_state[part] = LAYER_PART_UNMADE;
	}
	if (layers->vertex != VK_NULL_HANDLE)
		vkDestroyShaderModule(gpu->device, layers->vertex, NULL);
	layers->vertex = VK_NULL_HANDLE;
	if (layers->blur != VK_NULL_HANDLE)
		vkDestroyPipeline(gpu->device, layers->blur, NULL);
	if (layers->composite != VK_NULL_HANDLE)
		vkDestroyPipeline(gpu->device, layers->composite, NULL);
	if (layers->layout != VK_NULL_HANDLE)
		vkDestroyPipelineLayout(gpu->device, layers->layout, NULL);
	if (layers->descriptors != VK_NULL_HANDLE)
		vkDestroyDescriptorPool(gpu->device, layers->descriptors, NULL);
	if (layers->uniform_layout != VK_NULL_HANDLE)
		vkDestroyDescriptorSetLayout(gpu->device, layers->uniform_layout, NULL);
	if (layers->set_layout != VK_NULL_HANDLE)
		vkDestroyDescriptorSetLayout(gpu->device, layers->set_layout, NULL);
	if (layers->linear != VK_NULL_HANDLE)
		vkDestroySampler(gpu->device, layers->linear, NULL);
	if (layers->pass != VK_NULL_HANDLE)
		vkDestroyRenderPass(gpu->device, layers->pass, NULL);

	/* Nothing is left to destroy twice. */
	layers->mix = VK_NULL_HANDLE;
	layers->plus = VK_NULL_HANDLE;
	layers->mirror = VK_NULL_HANDLE;
	layers->blur = VK_NULL_HANDLE;
	layers->composite = VK_NULL_HANDLE;
	layers->layout = VK_NULL_HANDLE;
	layers->descriptors = VK_NULL_HANDLE;
	layers->uniform_layout = VK_NULL_HANDLE;
	layers->set_layout = VK_NULL_HANDLE;
	layers->linear = VK_NULL_HANDLE;
	layers->pass = VK_NULL_HANDLE;
}

/*
 * Makes the objects of a picture of width by height texels in the table's
 * place layer: the image (color attachment and sampled, in the target's
 * format, device-local), its memory, view, framebuffer in the pictures' pass,
 * and the set that samples it.  What was made goes when a call fails.  The
 * pool's budget is judged by the memory the image needs (the device's own
 * figure): when it has no room the oldest pictures are given up for it if
 * evict says so, and otherwise VK_ERROR_OUT_OF_DEVICE_MEMORY is returned.
 */
static VkResult
layer_create(
	struct paint_gpu *gpu,
	struct paint_gpu_layers *layers,
	struct paint_gpu_layer *layer,
	uint32_t width,
	uint32_t height,
	int evict)
{
	VkImageCreateInfo image;
	VkMemoryRequirements requirements;
	VkImageViewCreateInfo view;
	VkFramebufferCreateInfo framebuffer;
	VkDescriptorSetAllocateInfo allocate;
	VkDescriptorImageInfo picture;
	VkWriteDescriptorSet write;
	VkResult error;

	/* The place starts empty, of this size. */
	memset(layer, 0, sizeof(*layer));
	layer->width = width;
	layer->height = height;

	/* The image. */
	memset(&image, 0, sizeof(image));
	image.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	image.imageType = VK_IMAGE_TYPE_2D;
	image.format = gpu->format;
	image.extent.width = width;
	image.extent.height = height;
	image.extent.depth = 1U;
	image.mipLevels = 1U;
	image.arrayLayers = 1U;
	image.samples = VK_SAMPLE_COUNT_1_BIT;
	image.tiling = VK_IMAGE_TILING_OPTIMAL;
	image.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
	if (layers->transfer)
		image.usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	image.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	image.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	gpu->operation = "vkCreateImage";
	error = vkCreateImage(gpu->device, &image, NULL, &layer->image);
	if (error != VK_SUCCESS) {
		layer_destroy(gpu, layers, layer);
		return error;
	}

	/* Its memory, in the device's own. */
	vkGetImageMemoryRequirements(gpu->device, layer->image, &requirements);
	while (layers->bytes + (size_t)requirements.size > layers->budget) {
		if (!evict || !layer_evict(gpu, layers, 0)) {
			layer_destroy(gpu, layers, layer);
			return VK_ERROR_OUT_OF_DEVICE_MEMORY;
		}
	}
	error = paint_gpu_memory(gpu->physical, gpu->device, &requirements, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &layer->memory, &gpu->operation);
	if (error != VK_SUCCESS) {
		layer_destroy(gpu, layers, layer);
		return error;
	}
	layer->memory_bytes = (size_t)requirements.size;
	gpu->operation = "vkBindImageMemory";
	error = vkBindImageMemory(gpu->device, layer->image, layer->memory, 0U);
	if (error != VK_SUCCESS) {
		layer_destroy(gpu, layers, layer);
		return error;
	}

	/* The view the framebuffer and the sampler read through. */
	memset(&view, 0, sizeof(view));
	view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view.image = layer->image;
	view.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view.format = gpu->format;
	view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	view.subresourceRange.levelCount = 1U;
	view.subresourceRange.layerCount = 1U;
	gpu->operation = "vkCreateImageView";
	error = vkCreateImageView(gpu->device, &view, NULL, &layer->view);
	if (error != VK_SUCCESS) {
		layer_destroy(gpu, layers, layer);
		return error;
	}

	/* The framebuffer over the whole image, in the pictures' pass. */
	memset(&framebuffer, 0, sizeof(framebuffer));
	framebuffer.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
	framebuffer.renderPass = layers->pass;
	framebuffer.attachmentCount = 1U;
	framebuffer.pAttachments = &layer->view;
	framebuffer.width = width;
	framebuffer.height = height;
	framebuffer.layers = 1U;
	gpu->operation = "vkCreateFramebuffer";
	error = vkCreateFramebuffer(gpu->device, &framebuffer, NULL, &layer->framebuffer);
	if (error != VK_SUCCESS) {
		layer_destroy(gpu, layers, layer);
		return error;
	}

	/* The set that samples the picture. */
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocate.descriptorPool = layers->descriptors;
	allocate.descriptorSetCount = 1U;
	allocate.pSetLayouts = &layers->set_layout;
	gpu->operation = "vkAllocateDescriptorSets";
	error = vkAllocateDescriptorSets(gpu->device, &allocate, &layer->set);
	if (error != VK_SUCCESS) {
		layer_destroy(gpu, layers, layer);
		return error;
	}
	memset(&picture, 0, sizeof(picture));
	picture.sampler = layers->linear;
	picture.imageView = layer->view;
	picture.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	memset(&write, 0, sizeof(write));
	write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	write.dstSet = layer->set;
	write.dstBinding = 0U;
	write.descriptorCount = 1U;
	write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	write.pImageInfo = &picture;
	vkUpdateDescriptorSets(gpu->device, 1U, &write, 0U, NULL);

	/* The image's memory counts against the budget. */
	layers->bytes += layer->memory_bytes;
	layer->state = LAYER_FREE;
	layer->stamp = wb_stats_now_us();

	/* Succeeded: the picture's objects. */
	return VK_SUCCESS;
}

/*
 * Destroys the objects of a picture that were made and leaves its place
 * empty, giving its memory back to the budget.  No work may read it.
 */
static void
layer_destroy(
	struct paint_gpu *gpu,
	struct paint_gpu_layers *layers,
	struct paint_gpu_layer *layer)
{
	/* The objects, children before the image they were made from. */
	if (layer->set != VK_NULL_HANDLE)
		(void)vkFreeDescriptorSets(gpu->device, layers->descriptors, 1U, &layer->set);
	if (layer->framebuffer != VK_NULL_HANDLE)
		vkDestroyFramebuffer(gpu->device, layer->framebuffer, NULL);
	if (layer->view != VK_NULL_HANDLE)
		vkDestroyImageView(gpu->device, layer->view, NULL);
	if (layer->image != VK_NULL_HANDLE)
		vkDestroyImage(gpu->device, layer->image, NULL);

	/* The memory is given back to the process's count, and to the pool's budget when the picture was counted in it. */
	if (layer->memory != VK_NULL_HANDLE) {
		vkFreeMemory(gpu->device, layer->memory, NULL);
		wb_stats_memory_add(WB_MEMORY_GPU, -(int64_t)layer->memory_bytes);
	}
	if (layer->state != LAYER_EMPTY)
		layers->bytes -= layer->memory_bytes;

	/* The place holds nothing now. */
	memset(layer, 0, sizeof(*layer));
	layer->state = LAYER_EMPTY;
}

/*
 * Finds a place in the table for a new picture: an empty one, or a new one
 * at the end; at the table's limit the least recently used picture is given
 * up for its place.  Returns 0, or ENOMEM when no place can be had.
 */
static int
layer_slot(
	struct paint_gpu *gpu,
	struct paint_gpu_layers *layers,
	size_t *index)
{
	struct paint_gpu_layer *layer;
	struct paint_gpu_layer empty;
	size_t slot;
	int evicted;
	int error;

	/* A place that holds no objects. */
	for (slot = 0; slot < layers->table.count; slot++) {
		layer = wb_vector_at(&layers->table, slot);
		if (layer->state != LAYER_EMPTY)
			continue;
		*index = slot;

		/* Succeeded: the empty place. */
		return 0;
	}

	/* The table is full: a picture is given up for its place. */
	if (layers->table.count >= LAYER_TABLE_MAX) {
		evicted = layer_evict(gpu, layers, 0);
		if (!evicted)
			return ENOMEM;
		return layer_slot(gpu, layers, index);
	}

	/* A new place at the end. */
	memset(&empty, 0, sizeof(empty));
	empty.state = LAYER_EMPTY;
	error = wb_vector_push(&layers->table, &empty);
	if (error != 0)
		return ENOMEM;
	*index = layers->table.count - 1U;

	/* Succeeded: the new place. */
	return 0;
}

/*
 * Gives up the picture used longest ago, destroying its objects: free ones go
 * first, then the passes' pictures of the filters (nothing is kept in them),
 * then the groups' drawn ones, and a reserved picture never.  A picture drawn in the
 * frame being staged is kept unless current says it is over (the frame has
 * finished: its pictures are the oldest in use but still not wanted before a
 * budget is met).  Returns 1 when a picture was given up, 0 when there is
 * none to give.
 */
static int
layer_evict(
	struct paint_gpu *gpu,
	struct paint_gpu_layers *layers,
	int current)
{
	struct paint_gpu_layer *layer;
	struct paint_gpu_layer *oldest;
	size_t index;

	/* The best picture to give up: free first, then the least recently used. */
	oldest = NULL;
	for (index = 0; index < layers->table.count; index++) {
		layer = wb_vector_at(&layers->table, index);
		if (layer->state != LAYER_FREE && layer->state != LAYER_DRAWN)
			continue;
		if (layer->state == LAYER_DRAWN && !current && layer->used >= gpu->frame)
			continue;
		if (oldest == NULL ||
		    layer_rank(layer) < layer_rank(oldest) ||
		    (layer_rank(layer) == layer_rank(oldest) && layer->used < oldest->used))
			oldest = layer;
	}

	/* None can go. */
	if (oldest == NULL)
		return 0;

	/* Its objects, and with them its memory. */
	layer_destroy(gpu, layers, oldest);

	/* Succeeded: a picture was given up. */
	return 1;
}

/* Rounds a size up to a multiple of LAYER_STEP. */
static uint32_t
layer_round(
	uint32_t value)
{
	uint32_t steps;

	/* The number of steps that holds the size. */
	steps = (value + LAYER_STEP - 1U) / LAYER_STEP;

	/* Succeeded: the rounded size. */
	return steps * LAYER_STEP;
}

/*
 * Makes the buffers of the compositions: the uniform block (zeroed, read by
 * dynamic offset: the filter functions of a composition, the weights of a blur)
 * with the set that names it, and the vertices of the frame's compositions.
 */
static VkResult
layer_buffers(
	struct paint_gpu *gpu,
	struct paint_gpu_layers *layers)
{
	VkDescriptorSetAllocateInfo allocate;
	VkDescriptorBufferInfo block;
	VkWriteDescriptorSet write;
	VkDeviceSize bytes;
	void *map;
	VkResult error;

	/* The uniform block: room for the largest block a shader reads (a blur's sixty-four vectors) at the first offset, and more for the offsets of the passes of a frame. */
	bytes = (VkDeviceSize)LAYER_BLOCK_BYTES * layers->blocks_max;
	error = layer_buffer(gpu, bytes, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, &layers->uniform_buffer, &layers->uniform_memory, &layers->uniform_memory_bytes, &map);
	if (error != VK_SUCCESS)
		return error;
	memset(map, 0, (size_t)bytes);
	layers->uniform_map = map;

	/* The vertices: a quad of six for each composition the frame can hold. */
	bytes = (VkDeviceSize)(LAYER_COMPOSE_QUADS + layers->stage_quads_max) * 6U * LAYER_VERTEX_BYTES;
	error = layer_buffer(gpu, bytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, &layers->vertex_buffer, &layers->vertex_memory, &layers->vertex_memory_bytes, &layers->vertex_map);
	if (error != VK_SUCCESS)
		return error;

	/* The set of the uniform block, naming the block's first sixty-four vectors (the offset is given when it is bound). */
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocate.descriptorPool = layers->descriptors;
	allocate.descriptorSetCount = 1U;
	allocate.pSetLayouts = &layers->uniform_layout;
	gpu->operation = "vkAllocateDescriptorSets";
	error = vkAllocateDescriptorSets(gpu->device, &allocate, &layers->uniform_set);
	if (error != VK_SUCCESS)
		return error;
	memset(&block, 0, sizeof(block));
	block.buffer = layers->uniform_buffer;
	block.offset = 0U;
	block.range = LAYER_BLOCK_BYTES;
	memset(&write, 0, sizeof(write));
	write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	write.dstSet = layers->uniform_set;
	write.dstBinding = 0U;
	write.descriptorCount = 1U;
	write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
	write.pBufferInfo = &block;
	vkUpdateDescriptorSets(gpu->device, 1U, &write, 0U, NULL);

	/* Succeeded: the buffers and the set. */
	return VK_SUCCESS;
}

/* Makes a host-visible buffer of a size and usage with its memory, bound and mapped for good. */
static VkResult
layer_buffer(
	struct paint_gpu *gpu,
	VkDeviceSize size,
	VkBufferUsageFlags usage,
	VkBuffer *buffer,
	VkDeviceMemory *memory,
	size_t *bytes,
	void **map)
{
	VkBufferCreateInfo create;
	VkMemoryRequirements requirements;
	VkResult error;

	/* The buffer. */
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	create.size = size;
	create.usage = usage;
	create.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	gpu->operation = "vkCreateBuffer";
	error = vkCreateBuffer(gpu->device, &create, NULL, buffer);
	if (error != VK_SUCCESS)
		return error;

	/* Its memory, counted as the process's GPU memory (the pool gives it back when it frees it). */
	vkGetBufferMemoryRequirements(gpu->device, *buffer, &requirements);
	error = paint_gpu_memory(gpu->physical, gpu->device, &requirements, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, memory, &gpu->operation);
	if (error != VK_SUCCESS)
		return error;
	*bytes = (size_t)requirements.size;

	/* Bound and mapped. */
	gpu->operation = "vkBindBufferMemory";
	error = vkBindBufferMemory(gpu->device, *buffer, *memory, 0U);
	if (error != VK_SUCCESS)
		return error;
	gpu->operation = "vkMapMemory";
	error = vkMapMemory(gpu->device, *memory, 0U, VK_WHOLE_SIZE, 0U, map);
	if (error != VK_SUCCESS)
		return error;

	/* Succeeded: the buffer. */
	return VK_SUCCESS;
}

/*
 * Gives back the pictures the frame being staged took and was not drawn (the
 * staging starts over): the reserved ones are free, and the frame's count of
 * pictures starts again.  Pictures found kept stay.
 */
void
layer_frame_reset(
	struct paint_gpu *gpu)
{
	struct paint_gpu_layer *layer;
	struct paint_gpu_layers *layers;
	size_t index;

	/* No pool, nothing was taken. */
	layers = gpu->layers;
	if (layers == NULL)
		return;
	layers->taken = 0;
	layers->temps = 0;
	layers->blocks = 0;
	layers->quads = 0;

	/* A reserved picture holds nothing yet. */
	for (index = 0; index < layers->table.count; index++) {
		layer = wb_vector_at(&layers->table, index);
		if (layer->state != LAYER_RESERVED)
			continue;
		layer_free(layer);
	}
}

/*
 * What making the passes of one group's filters keeps: the pictures and the
 * blocks and quads it took, so that all are given back when the passes cannot
 * be made whole.
 */
struct layer_build {
	struct paint_gpu *gpu;
	struct paint_gpu_layers *layers;
	struct paint_gpu_job *job;
	/* The pictures the build draws in: fresh marks those it took itself, share lets it draw in those another build took. */
	size_t held[LAYER_TEMPS_FRAME];
	int fresh[LAYER_TEMPS_FRAME];
	size_t held_count;
	int share;
	size_t stages;
	size_t blocks;
	size_t quads;
};

/* Takes a picture of a size for a pass of the filters; it is given back with the others when the build fails. */
static int
build_temp(
	struct layer_build *build,
	uint32_t width,
	uint32_t height,
	size_t *index)
{
	struct paint_gpu_layer *layer;
	int found;
	int error;

	/*
	 * The groups of a frame are drawn one after another, each group's passes all before the next's, so the passes of
	 * this one can draw in a picture that another group's passes drew in (not this build's own: its passes read what
	 * earlier ones drew).  A frame's groups then take a few pictures, however many they are.
	 */
	if (build->share) {
		found = build_shared(build, layer_round(width), layer_round(height), index);
		if (found) {
			build->fresh[build->held_count] = 0;
			build->held[build->held_count++] = *index;
			return 0;
		}
	}

	/* Another picture, and a note of it. */
	error = layer_take_temp(build->gpu, width, height, index);
	if (error != 0) {
		if (error == ENOMEM && build->layers->temps >= LAYER_TEMPS_FRAME)
			build->job->over_count = 1;
		return error;
	}
	if (build->share) {
		layer = wb_vector_at(&build->layers->table, *index);
		layer->shared = 1;
	}
	build->fresh[build->held_count] = 1;
	build->held[build->held_count++] = *index;

	/* Succeeded: the picture. */
	return 0;
}

/* Finds a shared pass picture of a rounded size that this build does not draw in yet: 1 with its place. */
static int
build_shared(
	const struct layer_build *build,
	uint32_t width,
	uint32_t height,
	size_t *index)
{
	const struct paint_gpu_layer *layer;
	size_t slot;
	size_t held;

	/* Pictures are off. */
	if (build->layers->disabled)
		return 0;

	for (slot = 0; slot < build->layers->table.count; slot++) {
		layer = wb_vector_at(&build->layers->table, slot);
		if (layer->state != LAYER_RESERVED || !layer->temp || !layer->shared)
			continue;
		if (layer->width != width || layer->height != height)
			continue;
		for (held = 0; held < build->held_count; held++) {
			if (build->held[held] == slot)
				break;
		}
		if (held < build->held_count)
			continue;
		*index = slot;
		return 1;
	}
	return 0;
}

/* Takes the picture a pass draws into: the group's own result when the pass makes it, and a picture of the passes' otherwise. */
static int
build_target(
	struct layer_build *build,
	int last,
	uint32_t width,
	uint32_t height,
	size_t *index)
{
	/* The result. */
	if (last) {
		*index = build->job->layer;
		return 0;
	}

	/* Another picture of the passes'. */
	return build_temp(build, width, height, index);
}

/* Takes a block of the uniform buffer, zeroed: its offset in bytes and where it is written. */
static int
build_block(
	struct layer_build *build,
	uint32_t *offset,
	float **data)
{
	struct paint_gpu_layers *layers;

	/* The frame has so many. */
	layers = build->layers;
	if (layers->blocks >= layers->blocks_max) {
		build->job->over_count = 1;
		return ENOMEM;
	}
	*offset = (uint32_t)(layers->blocks * LAYER_BLOCK_BYTES);
	*data = layers->uniform_map + (size_t)*offset / sizeof(float);
	memset(*data, 0, LAYER_BLOCK_BYTES);
	layers->blocks++;

	/* Succeeded: the block. */
	return 0;
}

/* Adds a pass to the group's, with the quads it draws. */
static int
build_stage(
	struct layer_build *build,
	const struct paint_gpu_stage *stage)
{
	struct paint_gpu_layers *layers;
	size_t quads;
	int error;

	/* The frame has room for so many quads. */
	layers = build->layers;
	quads = 1U;
	if (stage->kind == LAYER_STAGE_SHADOW)
		quads = 2U;
	if (layers->quads + quads > layers->stage_quads_max) {
		build->job->over_count = 1;
		return ENOMEM;
	}

	/* The pass. */
	error = wb_vector_push(&build->job->stages, stage);
	if (error != 0)
		return error;
	layers->quads += quads;

	/* Succeeded: the pass. */
	return 0;
}

/* Gives back everything a build took (the group is drawn without its filters, or not at all). */
static void
build_undo(
	struct layer_build *build)
{
	size_t index;

	/* The pictures it took (one it shares holds what another group draws, and is not this build's to give back). */
	for (index = 0; index < build->held_count; index++) {
		if (build->fresh[index])
			layer_give_back(build->gpu, build->held[index]);
	}
	build->held_count = 0;

	/* The passes, blocks and quads. */
	build->job->stages.count = build->stages;
	build->layers->blocks = build->blocks;
	build->layers->quads = build->quads;
	build->job->functions = 0;
	build->job->source = build->job->layer;
}

/* Starts a pass over a whole picture of a size: it draws what the source picture of that size holds. */
static void
build_pass(
	struct paint_gpu_stage *stage,
	int kind,
	size_t source,
	size_t target,
	uint32_t width,
	uint32_t height)
{
	memset(stage, 0, sizeof(*stage));
	stage->kind = kind;
	stage->source = source;
	stage->target = target;
	stage->width = width;
	stage->height = height;
	stage->rect[2] = (float)width;
	stage->rect[3] = (float)height;
	stage->source_rect[2] = (float)width;
	stage->source_rect[3] = (float)height;
}

/* Makes the pass of up to LAYER_FUNCTIONS color functions in a row: the picture to a picture. */
static int
build_color(
	struct layer_build *build,
	const struct css_filter *const *functions,
	int count,
	size_t source,
	uint32_t width,
	uint32_t height,
	int last,
	size_t *result)
{
	struct paint_gpu_stage stage;
	size_t target;
	uint32_t block;
	float *data;
	int index;
	int error;

	/* Where the functions go, and where the result is drawn. */
	error = build_block(build, &block, &data);
	if (error != 0)
		return error;
	error = build_target(build, last, width, height, &target);
	if (error != 0)
		return error;
	for (index = 0; index < count; index++)
		layer_filter_function(functions[index], data + (size_t)index * LAYER_FUNCTION_FLOATS);

	/* The pass. */
	build_pass(&stage, LAYER_STAGE_COLOR, source, target, width, height);
	stage.block = block;
	stage.functions = count;
	error = build_stage(build, &stage);
	if (error != 0)
		return error;
	*result = target;

	/* Succeeded: the picture with the functions applied. */
	return 0;
}

/*
 * Makes the passes of a blur of a standard deviation over a picture of a size
 * and gives the picture that holds the result (the source itself when the
 * deviation blurs nothing).  A kernel of more taps than a pass reads is made
 * by blurring a picture made half as large, as many times as it takes, and
 * making that picture as large again.
 */
static int
build_blur(
	struct layer_build *build,
	size_t source,
	uint32_t width,
	uint32_t height,
	float sigma,
	int last,
	size_t *result)
{
	struct paint_gpu_stage stage;
	float weights[LAYER_KERNEL_TAPS];
	float reduced;
	size_t current;
	size_t across;
	size_t target;
	uint32_t block;
	uint32_t part_width;
	uint32_t part_height;
	uint32_t next_width;
	uint32_t next_height;
	float *data;
	int first;
	int taps;
	int halves;
	int groups;
	int index;
	int error;

	/* The kernel: of the smallest picture it fits a pass in. */
	halves = 0;
	reduced = sigma;
	for (;;) {
		taps = layer_blur_kernel(reduced, weights, LAYER_KERNEL_TAPS, &first);
		if (taps <= LAYER_KERNEL_TAPS || halves >= 4)
			break;
		halves++;
		reduced = sigma / (float)(1 << halves);
	}
	if (taps == 0 || taps > LAYER_KERNEL_TAPS) {
		*result = source;
		return 0;
	}

	/* The picture made smaller, a half at a time. */
	current = source;
	part_width = width;
	part_height = height;
	for (index = 0; index < halves; index++) {
		next_width = (part_width + 1U) / 2U;
		next_height = (part_height + 1U) / 2U;
		error = build_temp(build, next_width, next_height, &target);
		if (error != 0)
			return error;
		build_pass(&stage, LAYER_STAGE_COPY, current, target, next_width, next_height);
		stage.source_rect[2] = (float)part_width;
		stage.source_rect[3] = (float)part_height;
		error = build_stage(build, &stage);
		if (error != 0)
			return error;
		current = target;
		part_width = next_width;
		part_height = next_height;
	}

	/* The weights, four to a vector (the last vector's rest is zero). */
	error = build_block(build, &block, &data);
	if (error != 0)
		return error;
	groups = (taps + 3) / 4;
	memcpy(data, weights, (size_t)taps * sizeof(float));

	/* Along the rows into a picture of the passes', then down the columns. */
	error = build_temp(build, part_width, part_height, &across);
	if (error != 0)
		return error;
	build_pass(&stage, LAYER_STAGE_BLUR, current, across, part_width, part_height);
	stage.block = block;
	stage.functions = groups;
	stage.tap = (float)first;
	error = build_stage(build, &stage);
	if (error != 0)
		return error;
	error = build_target(build, last && halves == 0, part_width, part_height, &target);
	if (error != 0)
		return error;
	build_pass(&stage, LAYER_STAGE_BLUR, across, target, part_width, part_height);
	stage.block = block;
	stage.functions = groups;
	stage.tap = (float)first;
	stage.vertical = 1;
	error = build_stage(build, &stage);
	if (error != 0)
		return error;

	/* The smaller picture made as large as the group's again. */
	if (halves > 0) {
		current = target;
		error = build_target(build, last, width, height, &target);
		if (error != 0)
			return error;
		build_pass(&stage, LAYER_STAGE_COPY, current, target, width, height);
		stage.source_rect[2] = (float)part_width;
		stage.source_rect[3] = (float)part_height;
		error = build_stage(build, &stage);
		if (error != 0)
			return error;
	}
	*result = target;

	/* Succeeded: the blurred picture. */
	return 0;
}

/*
 * Makes the passes of a drop shadow: the picture's coverage (laid in a wider
 * picture, so that the blur has room to spread where the offset takes it from)
 * blurred, and the picture over it in the shadow's color, moved by the offset
 * (rounded to whole pixels).  A shadow moved past the picture shows none, and
 * the picture is the result.
 */
static int
build_shadow(
	struct layer_build *build,
	const struct css_filter *filter,
	size_t source,
	uint32_t width,
	uint32_t height,
	int last,
	size_t *result)
{
	struct paint_gpu_stage stage;
	float sigma;
	size_t shade;
	size_t target;
	uint32_t wide;
	uint32_t high;
	int shift_x;
	int shift_y;
	int pad_x;
	int pad_y;
	int first;
	int error;

	/* A shadow moved past the picture (or by a length that is not a number) shows none of it. */
	if (!(fabsf(filter->dx) < (float)(width - 2U) && fabsf(filter->dy) < (float)(height - 2U))) {
		*result = source;
		return 0;
	}
	shift_x = (int)floorf(filter->dx + 0.5f);
	shift_y = (int)floorf(filter->dy + 0.5f);

	/* The coverage as it is, shifted: where the shadow is read from. */
	sigma = layer_sigma(filter->blur);
	shade = source;
	build_pass(&stage, LAYER_STAGE_SHADOW, source, 0, width, height);
	stage.shade_rect[0] = (float)-shift_x;
	stage.shade_rect[1] = (float)-shift_y;
	stage.shade_rect[2] = (float)width - (float)shift_x;
	stage.shade_rect[3] = (float)height - (float)shift_y;

	/* Blurred: in a picture wider than the group's by the blur's reach and the offset. */
	if (layer_blur_kernel(sigma, NULL, 0, &first) != 0) {
		pad_x = (int)ceilf(3.0f * sigma) + (shift_x < 0 ? -shift_x : shift_x);
		pad_y = (int)ceilf(3.0f * sigma) + (shift_y < 0 ? -shift_y : shift_y);
		wide = width + 2U * (uint32_t)pad_x;
		high = height + 2U * (uint32_t)pad_y;
		error = build_temp(build, wide, high, &target);
		if (error != 0)
			return error;
		build_pass(&stage, LAYER_STAGE_COPY, source, target, wide, high);
		stage.rect[0] = (float)pad_x;
		stage.rect[1] = (float)pad_y;
		stage.rect[2] = (float)pad_x + (float)width;
		stage.rect[3] = (float)pad_y + (float)height;
		stage.source_rect[2] = (float)width;
		stage.source_rect[3] = (float)height;
		error = build_stage(build, &stage);
		if (error != 0)
			return error;
		error = build_blur(build, target, wide, high, sigma, 0, &shade);
		if (error != 0)
			return error;
		build_pass(&stage, LAYER_STAGE_SHADOW, source, 0, width, height);
		stage.shade_rect[0] = (float)(pad_x - shift_x);
		stage.shade_rect[1] = (float)(pad_y - shift_y);
		stage.shade_rect[2] = (float)(pad_x - shift_x) + (float)width;
		stage.shade_rect[3] = (float)(pad_y - shift_y) + (float)height;
	}

	/* The shadow under the picture. */
	error = build_target(build, last, width, height, &target);
	if (error != 0)
		return error;
	stage.shade = shade;
	stage.target = target;
	stage.tint[0] = (float)((filter->color >> 16) & 0xffU) / 255.0f;
	stage.tint[1] = (float)((filter->color >> 8) & 0xffU) / 255.0f;
	stage.tint[2] = (float)(filter->color & 0xffU) / 255.0f;
	stage.tint[3] = (float)(filter->color >> 24) / 255.0f;
	error = build_stage(build, &stage);
	if (error != 0)
		return error;
	*result = target;

	/* Succeeded: the picture with its shadow. */
	return 0;
}

/*
 * What making the passes of one program keeps: the pictures it took (so that
 * one whose result nothing reads again is drawn into by a later step), where
 * the program's origin is in the picture, the picture it filters (input, which
 * a pass that reads nothing binds, so that it never reads what it draws) and
 * those of its sources, each step's result and the last step that reads it.
 */
struct layer_program {
	struct layer_build *build;
	const struct svg_filter_program *program;
	uint32_t width;
	uint32_t height;
	int origin[2];
	size_t input;
	size_t source;
	size_t alpha;
	int source_read;
	int alpha_read;
	size_t pictures[LAYER_TEMPS_FRAME];
	uint32_t wide[LAYER_TEMPS_FRAME];
	uint32_t high[LAYER_TEMPS_FRAME];
	int live[LAYER_TEMPS_FRAME];
	size_t count;
	size_t results[LAYER_PROGRAM_STEPS_MAX];
	int last_read[LAYER_PROGRAM_STEPS_MAX];
};

/* The parts (bits of LAYER_FILTER_*) a program's passes are drawn by: the point part for what joins them, and each step's. */
static unsigned
program_parts(
	const struct svg_filter_program *program)
{
	const struct svg_filter_step *steps;
	const struct svg_filter_step *step;
	unsigned parts;
	int blurs;
	int index;

	parts = 1U << LAYER_FILTER_POINT;
	steps = svg_filter_program_steps(program);
	for (index = 0; index < program->step_count; index++) {
		step = &steps[index];
		blurs = step->sigma[0] > 0.0f || step->sigma[1] > 0.0f;
		switch (step->kind) {
		case SVG_FILTER_STEP_OVER:
		case SVG_FILTER_STEP_COMPOSITE:
		case SVG_FILTER_STEP_BLEND:
			parts |= 1U << LAYER_FILTER_COMBINE;
			break;
		case SVG_FILTER_STEP_BLUR:
			if (blurs)
				parts |= 1U << LAYER_FILTER_BLUR;
			break;
		case SVG_FILTER_STEP_OFFSET:
			parts |= 1U << LAYER_FILTER_MOVE;
			break;
		case SVG_FILTER_STEP_SHADOW:
			parts |= 1U << LAYER_FILTER_MOVE;
			if (blurs)
				parts |= 1U << LAYER_FILTER_BLUR;
			break;
		case SVG_FILTER_STEP_TRANSFER:
			parts |= 1U << LAYER_FILTER_TRANSFER;
			break;
		default:
			break;
		}
	}
	return parts;
}

/*
 * Makes a part's pipeline.  One the device cannot make is refused for the
 * renderer's life; the pictures stay, and the renderer's last operation too.
 */
static void
layer_filter_make(
	struct paint_gpu *gpu,
	struct paint_gpu_layers *layers,
	int part)
{
	const char *operation;
	VkShaderModule module;
	int64_t started;
	VkResult error;

	operation = gpu->operation;
	started = wb_stats_now_us();
	layers->filter_state[part] = LAYER_PART_REFUSED;
	error = paint_gpu_module(gpu, layer_filter_shaders[part].words, layer_filter_shaders[part].size, &module);
	if (error == VK_SUCCESS) {
		error = layer_pipeline(gpu, layers, layers->vertex, module, 0, &layers->filter[part]);
		vkDestroyShaderModule(gpu->device, module, NULL);
		if (error == VK_SUCCESS) {
			layers->filter_state[part] = LAYER_PART_MADE;
			wb_stats_add(WB_STAT_GPU_PIPELINE_COUNT, 1);
		} else {
			layers->filter[part] = VK_NULL_HANDLE;
		}
	}
	wb_stats_add(WB_STAT_GPU_PIPELINE_US, wb_stats_now_us() - started);
	gpu->operation = operation;
}

/*
 * Makes the pipelines the <filter> programs of a filter list draw with, those
 * not made yet.  Called before a frame is staged, so that every answer of
 * layer_filters_ready in it is of the same pipelines.
 */
void
layer_filters_prepare(
	struct paint_gpu *gpu,
	const struct css_filter *filters,
	int count)
{
	struct paint_gpu_layers *layers;
	const struct svg_filter_program *program;
	unsigned parts;
	int index;
	int part;

	layers = gpu->layers;
	if (layers == NULL || layers->disabled)
		return;
	for (index = 0; index < count && index < CSS_FILTERS; index++) {
		program = filters[index].program;
		if (program == NULL || program->refused || program->step_count > LAYER_PROGRAM_STEPS_MAX)
			continue;
		parts = program_parts(program);
		for (part = 0; part < LAYER_FILTER_PARTS; part++) {
			if ((parts & (1U << part)) != 0U && layers->filter_state[part] == LAYER_PART_REFUSED)
				parts = 0U;
		}

		/* A program a part of which is refused is drawn on the CPU: none is made for it. */
		for (part = 0; part < LAYER_FILTER_PARTS; part++) {
			if ((parts & (1U << part)) != 0U && layers->filter_state[part] == LAYER_PART_UNMADE)
				layer_filter_make(gpu, layers, part);
		}
	}
}

/* Tells whether a program's passes can be drawn: none of its parts refused, its number of steps and its tables. */
static int
program_ready(
	const struct paint_gpu_layers *layers,
	const struct svg_filter_program *program)
{
	const struct svg_filter_step *steps;
	const struct svg_filter_step *step;
	int values;
	int count;
	int channel;
	int index;
	int part;
	unsigned parts;

	if (program->refused || program->step_count > LAYER_PROGRAM_STEPS_MAX)
		return 0;
	parts = program_parts(program);
	for (part = 0; part < LAYER_FILTER_PARTS; part++) {
		if ((parts & (1U << part)) != 0U && layers->filter_state[part] == LAYER_PART_REFUSED)
			return 0;
	}

	/* Each step. */
	steps = svg_filter_program_steps(program);
	for (index = 0; index < program->step_count; index++) {
		step = &steps[index];
		if (step->kind != SVG_FILTER_STEP_TRANSFER)
			continue;

		/* The tables that go in one block. */
		values = 0;
		for (channel = 0; channel < 4; channel++) {
			count = step->transfer[channel].count;
			if (count > LAYER_TABLE_CHANNEL)
				return 0;
			values += count > 0 ? count : 0;
		}
		if (values > LAYER_TABLE_VALUES)
			return 0;
	}

	return 1;
}

/*
 * Makes the passes of a <filter>'s program over a picture (SourceGraphic) and
 * gives the picture that holds its result.  Returns 0 or an error of the
 * pictures, blocks or passes (the caller gives everything back).
 */
static int
build_program(
	struct layer_build *build,
	const struct svg_filter_program *program,
	size_t source,
	uint32_t width,
	uint32_t height,
	size_t *result)
{
	const struct svg_filter_step *steps;
	const struct svg_filter_step *step;
	struct layer_program run;
	size_t first;
	size_t second;
	int region[4];
	unsigned parts;
	int box[4];
	int index;
	int error;

	/* Every part the passes draw with is made (layer_filters_prepare). */
	parts = program_parts(program);
	for (index = 0; index < LAYER_FILTER_PARTS; index++) {
		if ((parts & (1U << index)) != 0U && build->layers->filter_state[index] != LAYER_PART_MADE)
			return ENOTSUP;
	}

	/* What the passes keep, and where the origin is in the picture, on a whole pixel. */
	memset(&run, 0, sizeof(run));
	run.build = build;
	run.program = program;
	run.width = width;
	run.height = height;
	run.origin[0] = (int)lroundf(build->job->filter_origin[0] / (float)build->job->scale);
	run.origin[1] = (int)lroundf(build->job->filter_origin[1] / (float)build->job->scale);

	/* The last step that reads each step's result, and each source. */
	steps = svg_filter_program_steps(program);
	svg_filter_program_last_reads(program, run.last_read, &run.source_read, &run.alpha_read);

	/* SourceGraphic is the picture cut to the filter region, and SourceAlpha its coverage. */
	svg_filter_program_region_box(program, region);
	region[0] += run.origin[0];
	region[1] += run.origin[1];
	region[2] += run.origin[0];
	region[3] += run.origin[1];
	run.input = source;
	run.source = source;
	if (run.source_read >= 0 || run.alpha_read >= 0) {
		error = program_alias(&run, source, region, &run.source);
		if (error != 0)
			return error;
	}
	if (run.alpha_read >= 0) {
		box[0] = 0;
		box[1] = 0;
		box[2] = (int)width;
		box[3] = (int)height;
		error = program_draw(&run, LAYER_STEP_ALPHA, run.source, run.source, 0, box, NULL, &run.alpha);
		if (error != 0)
			return error;
	}

	/* A filter of no primitive draws nothing. */
	if (program->step_count == 0) {
		box[0] = 0;
		box[1] = 0;
		box[2] = (int)width;
		box[3] = (int)height;
		error = program_draw(&run, LAYER_STEP_FLOOD, run.input, run.input, 0, box, NULL, result);
		return error;
	}

	/* The steps in turn, the pictures nothing reads again given to the later ones. */
	for (index = 0; index < program->step_count; index++) {
		step = &steps[index];
		program_box(&run, step, box);
		first = step->in >= 0 ? run.results[step->in] : (step->in == SVG_FILTER_SOURCE_ALPHA ? run.alpha : run.source);
		second = step->in2 >= 0 ? run.results[step->in2] : (step->in2 == SVG_FILTER_SOURCE_ALPHA ? run.alpha : run.source);
		error = program_step_draw(&run, step, first, second, box, &run.results[index]);
		if (error != 0)
			return error;
		program_release(&run, index);
	}
	*result = run.results[program->step_count - 1];

	/* Succeeded: the filtered picture. */
	return 0;
}

/* Takes a picture of a size for a program's pass: one the program no longer reads, or another. */
static int
program_temp(
	struct layer_program *run,
	uint32_t width,
	uint32_t height,
	size_t *index)
{
	size_t slot;
	int error;

	/* One of the size that nothing reads again. */
	for (slot = 0; slot < run->count; slot++) {
		if (run->live[slot] || run->wide[slot] != width || run->high[slot] != height)
			continue;
		run->live[slot] = 1;
		*index = run->pictures[slot];
		return 0;
	}

	/* Another (a program has no more than a frame's). */
	if (run->count >= LAYER_TEMPS_FRAME)
		return ENOMEM;
	error = build_temp(run->build, width, height, index);
	if (error != 0)
		return error;
	run->pictures[run->count] = *index;
	run->wide[run->count] = width;
	run->high[run->count] = height;
	run->live[run->count] = 1;
	run->count++;

	/* Succeeded: the picture. */
	return 0;
}

/* Frees the program's pictures that no step after step reads (the last step's result is the program's). */
static void
program_release(
	struct layer_program *run,
	int step)
{
	size_t slot;
	int needed;
	int index;

	for (slot = 0; slot < run->count; slot++) {
		if (!run->live[slot])
			continue;
		needed = 0;
		if (run->pictures[slot] == run->source && (run->source_read > step || run->alpha_read > step))
			needed = 1;
		if (run->pictures[slot] == run->alpha && run->alpha_read > step)
			needed = 1;
		for (index = 0; index <= step; index++) {
			if (run->results[index] != run->pictures[slot])
				continue;
			if (run->last_read[index] > step || index == run->program->step_count - 1)
				needed = 1;
		}
		run->live[slot] = needed;
	}
}

/* The texels a step's result keeps: its box from the origin within the picture, or the whole of it. */
static void
program_box(
	const struct layer_program *run,
	const struct svg_filter_step *step,
	int box[4])
{
	int side;
	int limit;

	box[0] = 0;
	box[1] = 0;
	box[2] = (int)run->width;
	box[3] = (int)run->height;
	if (!step->cropped)
		return;

	/* The step's box, moved to the picture and cut to it. */
	for (side = 0; side < 4; side++) {
		limit = (int)((side & 1) != 0 ? run->height : run->width);
		box[side] = step->box[side] + run->origin[side & 1];
		if (box[side] < 0)
			box[side] = 0;
		if (box[side] > limit)
			box[side] = limit;
	}
}

/* Tells whether a box keeps the whole picture. */
static int
program_whole(
	const struct layer_program *run,
	const int box[4])
{
	return box[0] <= 0 && box[1] <= 0 && box[2] >= (int)run->width && box[3] >= (int)run->height;
}

/* The part (LAYER_FILTER_*) whose shader draws a program's mode. */
static int
layer_filter_part(
	int mode)
{
	switch (mode) {
	case LAYER_STEP_COMBINE:
		return LAYER_FILTER_COMBINE;
	case LAYER_STEP_TRANSFER:
		return LAYER_FILTER_TRANSFER;
	case LAYER_STEP_BLUR:
		return LAYER_FILTER_BLUR;
	case LAYER_STEP_OFFSET:
	case LAYER_STEP_UNDER:
		return LAYER_FILTER_MOVE;
	default:
		break;
	}

	/* A flood, a matrix, a shade, a copy and the coverage alone. */
	return LAYER_FILTER_POINT;
}

/* Starts a program's pass of the pictures' size: its mode, the pictures it reads and draws, its space and the box it keeps. */
static void
program_pass(
	const struct layer_program *run,
	struct paint_gpu_stage *stage,
	int mode,
	size_t first,
	size_t second,
	size_t target,
	int linear,
	const int box[4])
{
	int side;

	build_pass(stage, LAYER_STAGE_STEP, first, target, run->width, run->height);
	stage->shade = second;
	stage->params[2] = (float)mode;
	stage->params[3] = linear ? 1.0f : 0.0f;
	for (side = 0; side < 4; side++)
		stage->params[12 + side] = (float)box[side];
}

/* Makes a pass of a mode with no numbers but a color (none for zeros) into a picture. */
static int
program_draw(
	struct layer_program *run,
	int mode,
	size_t first,
	size_t second,
	int linear,
	const int box[4],
	const float *tint,
	size_t *result)
{
	struct paint_gpu_stage stage;
	size_t target;
	int channel;
	int error;

	error = program_temp(run, run->width, run->height, &target);
	if (error != 0)
		return error;
	program_pass(run, &stage, mode, first, second, target, linear, box);
	for (channel = 0; tint != NULL && channel < 4; channel++)
		stage.params[4 + channel] = tint[channel];
	error = build_stage(run->build, &stage);
	if (error != 0)
		return error;
	*result = target;

	/* Succeeded: the pass. */
	return 0;
}

/* A step that keeps its input: the input itself when the box keeps the whole, else a copy cut to it. */
static int
program_alias(
	struct layer_program *run,
	size_t input,
	const int box[4],
	size_t *result)
{
	int whole;
	int error;

	whole = program_whole(run, box);
	if (whole) {
		*result = input;
		return 0;
	}
	error = program_draw(run, LAYER_STEP_COPY, input, input, 0, box, NULL, result);
	return error;
}

/*
 * Makes the pass that puts two pictures together: feMerge's layer over the
 * ones before, feComposite's operator or feBlend's mode, as the factors of
 * the one formula shaders/filter.glsl works out (the first is in, the second
 * in2; a merge's layer is the first).
 */
static int
program_combine(
	struct layer_program *run,
	const struct svg_filter_step *step,
	size_t first,
	size_t second,
	const int box[4],
	size_t *result)
{
	struct paint_gpu_stage stage;
	float factors[4];
	float terms[4];
	size_t target;
	int channel;
	int error;

	/* "over": A + B (1 - A.a), which feMerge and most of the modes start from. */
	memset(terms, 0, sizeof(terms));
	factors[0] = 1.0f;
	factors[1] = 0.0f;
	factors[2] = 1.0f;
	factors[3] = -1.0f;
	if (step->kind == SVG_FILTER_STEP_COMPOSITE) {
		if (step->operation == SVG_FILTER_IN) {
			factors[0] = 0.0f;
			factors[1] = 1.0f;
			factors[2] = 0.0f;
			factors[3] = 0.0f;
		} else if (step->operation == SVG_FILTER_OUT) {
			factors[1] = -1.0f;
			factors[2] = 0.0f;
			factors[3] = 0.0f;
		} else if (step->operation == SVG_FILTER_ATOP) {
			factors[0] = 0.0f;
			factors[1] = 1.0f;
		} else if (step->operation == SVG_FILTER_XOR) {
			factors[1] = -1.0f;
		} else if (step->operation == SVG_FILTER_LIGHTER) {
			factors[3] = 0.0f;
		} else if (step->operation == SVG_FILTER_ARITHMETIC) {
			factors[0] = step->k[1];
			factors[2] = step->k[2];
			factors[3] = 0.0f;
			terms[0] = step->k[0];
			terms[1] = step->k[3];
		}
	} else if (step->kind == SVG_FILTER_STEP_BLEND) {
		if (step->operation == SVG_FILTER_MULTIPLY) {
			factors[1] = -1.0f;
			terms[0] = 1.0f;
		} else if (step->operation == SVG_FILTER_SCREEN) {
			factors[3] = 0.0f;
			terms[0] = -1.0f;
		} else if (step->operation == SVG_FILTER_DARKEN) {
			factors[1] = -1.0f;
			terms[2] = 1.0f;
		} else if (step->operation == SVG_FILTER_LIGHTEN) {
			factors[1] = -1.0f;
			terms[3] = 1.0f;
		}
	}

	/* The pass. */
	error = program_temp(run, run->width, run->height, &target);
	if (error != 0)
		return error;
	program_pass(run, &stage, LAYER_STEP_COMBINE, first, second, target, step->linear, box);
	for (channel = 0; channel < 4; channel++) {
		stage.params[4 + channel] = terms[channel];
		stage.params[16 + channel] = factors[channel];
	}
	error = build_stage(run->build, &stage);
	if (error != 0)
		return error;
	*result = target;

	/* Succeeded: the two together. */
	return 0;
}

/*
 * Makes the passes that blur a picture by a deviation on each axis, with the
 * CPU filter's kernels (svg_filter_kernel_weights).  A kernel of more taps
 * than a pass reads is made on a picture made half as large, as build_blur.
 */
static int
program_blur(
	struct layer_program *run,
	size_t input,
	const float sigma[2],
	int linear,
	const int box[4],
	size_t *result)
{
	struct paint_gpu_stage stage;
	float weights[2][LAYER_KERNEL_TAPS];
	size_t current;
	size_t target;
	uint32_t part_width;
	uint32_t part_height;
	uint32_t next_width;
	uint32_t next_height;
	int cut[4];
	float deviation[2];
	float limit;
	int taps[2];
	int first[2];
	int halves;
	int whole;
	int last;
	int axis;
	int index;
	int error;

	/* The largest deviation is the CPU's, in the picture's texels. */
	limit = LAYER_SIGMA_MAX / (float)run->build->job->scale;
	for (axis = 0; axis < 2; axis++)
		deviation[axis] = sigma[axis] < limit ? sigma[axis] : limit;

	/* The kernels, of the smallest pictures they fit a pass in. */
	halves = 0;
	for (;;) {
		for (axis = 0; axis < 2; axis++)
			taps[axis] = svg_filter_kernel_weights(deviation[axis] / (float)(1 << halves), weights[axis], LAYER_KERNEL_TAPS, &first[axis]);
		if ((taps[0] <= LAYER_KERNEL_TAPS && taps[1] <= LAYER_KERNEL_TAPS) || halves >= 4)
			break;
		halves++;
	}
	if (taps[0] > LAYER_KERNEL_TAPS || taps[1] > LAYER_KERNEL_TAPS)
		return ENOTSUP;

	/* Nothing to blur. */
	if (taps[0] == 0 && taps[1] == 0 && halves == 0) {
		error = program_alias(run, input, box, result);
		return error;
	}

	/* The picture made smaller, a half at a time. */
	current = input;
	part_width = run->width;
	part_height = run->height;
	for (index = 0; index < halves; index++) {
		next_width = (part_width + 1U) / 2U;
		next_height = (part_height + 1U) / 2U;
		error = program_temp(run, next_width, next_height, &target);
		if (error != 0)
			return error;
		build_pass(&stage, LAYER_STAGE_COPY, current, target, next_width, next_height);
		stage.source_rect[2] = (float)part_width;
		stage.source_rect[3] = (float)part_height;
		error = build_stage(run->build, &stage);
		if (error != 0)
			return error;
		current = target;
		part_width = next_width;
		part_height = next_height;
	}

	/* Along the rows, then down the columns; the last pass of the full size cuts to the box. */
	whole = program_whole(run, box);
	cut[0] = 0;
	cut[1] = 0;
	cut[2] = (int)part_width;
	cut[3] = (int)part_height;
	for (axis = 0; axis < 2; axis++) {
		if (taps[axis] == 0)
			continue;
		last = halves == 0 && (axis == 1 || taps[1] == 0);
		error = program_blur_axis(run, current, part_width, part_height, weights[axis], taps[axis], first[axis], axis, linear, last ? box : cut, &current);
		if (error != 0)
			return error;
	}

	/* The smaller picture made as large again, and cut. */
	if (halves > 0) {
		error = program_temp(run, run->width, run->height, &target);
		if (error != 0)
			return error;
		build_pass(&stage, LAYER_STAGE_COPY, current, target, run->width, run->height);
		stage.source_rect[2] = (float)part_width;
		stage.source_rect[3] = (float)part_height;
		error = build_stage(run->build, &stage);
		if (error != 0)
			return error;
		current = target;
		if (!whole) {
			error = program_draw(run, LAYER_STEP_COPY, current, current, 0, box, NULL, &current);
			if (error != 0)
				return error;
		}
	}
	*result = current;

	/* Succeeded: the blurred picture. */
	return 0;
}

/* Makes one pass of a program's blur along an axis, over a picture of a size, its weights in a block. */
static int
program_blur_axis(
	struct layer_program *run,
	size_t source,
	uint32_t width,
	uint32_t height,
	const float *weights,
	int taps,
	int first,
	int vertical,
	int linear,
	const int box[4],
	size_t *result)
{
	struct paint_gpu_stage stage;
	size_t target;
	uint32_t block;
	float *data;
	int error;

	/* The weights, four to a vector (the last vector's rest is zero). */
	error = build_block(run->build, &block, &data);
	if (error != 0)
		return error;
	memcpy(data, weights, (size_t)taps * sizeof(float));
	error = program_temp(run, width, height, &target);
	if (error != 0)
		return error;

	/* The pass, over the pictures of this size (which may be smaller than the group's). */
	program_pass(run, &stage, LAYER_STEP_BLUR, source, source, target, linear, box);
	stage.width = width;
	stage.height = height;
	stage.rect[2] = (float)width;
	stage.rect[3] = (float)height;
	stage.source_rect[2] = (float)width;
	stage.source_rect[3] = (float)height;
	stage.block = block;
	stage.params[8] = (float)((taps + 3) / 4);
	stage.params[9] = (float)first;
	stage.params[22] = vertical ? 0.0f : 1.0f;
	stage.params[23] = vertical ? 1.0f : 0.0f;
	error = build_stage(run->build, &stage);
	if (error != 0)
		return error;
	*result = target;

	/* Succeeded: the axis blurred. */
	return 0;
}

/*
 * Makes the passes of feOffset, or of feDropShadow (its shade, blurred, and the
 * input laid over it moved).  A move past the picture (or one that is not a
 * number) leaves an offset nothing and a shadow the input alone, as
 * svg_filter_offset does.
 */
static int
program_move(
	struct layer_program *run,
	const struct svg_filter_step *step,
	size_t input,
	const int box[4],
	size_t *result)
{
	struct paint_gpu_stage stage;
	size_t shade;
	size_t target;
	int whole[4];
	float dx;
	float dy;
	int near;
	int error;

	dx = step->shift[0];
	dy = step->shift[1];
	near = fabsf(dx) < (float)run->width + 1.0f && fabsf(dy) < (float)run->height + 1.0f;
	if (step->kind == SVG_FILTER_STEP_OFFSET) {
		if (!near) {
			error = program_draw(run, LAYER_STEP_FLOOD, run->input, run->input, 0, box, NULL, result);
			return error;
		}
		if (dx == 0.0f && dy == 0.0f) {
			error = program_alias(run, input, box, result);
			return error;
		}
		error = program_temp(run, run->width, run->height, &target);
		if (error != 0)
			return error;
		program_pass(run, &stage, LAYER_STEP_OFFSET, input, input, target, step->linear, box);
	} else {
		if (!near) {
			error = program_alias(run, input, box, result);
			return error;
		}

		/* The shade, its color over the input's coverage, blurred. */
		whole[0] = 0;
		whole[1] = 0;
		whole[2] = (int)run->width;
		whole[3] = (int)run->height;
		error = program_draw(run, LAYER_STEP_SHADE, input, input, step->linear, whole, step->color, &shade);
		if (error != 0)
			return error;
		error = program_blur(run, shade, step->sigma, step->linear, whole, &shade);
		if (error != 0)
			return error;
		error = program_temp(run, run->width, run->height, &target);
		if (error != 0)
			return error;
		program_pass(run, &stage, LAYER_STEP_UNDER, input, shade, target, step->linear, box);
	}
	stage.params[20] = dx;
	stage.params[21] = dy;
	error = build_stage(run->build, &stage);
	if (error != 0)
		return error;
	*result = target;

	/* Succeeded: the moved picture. */
	return 0;
}

/* Makes the pass of feColorMatrix or of a CSS color function: its four rows of factors, then their offsets, in a block. */
static int
program_matrix(
	struct layer_program *run,
	const struct svg_filter_step *step,
	size_t input,
	const int box[4],
	size_t *result)
{
	struct paint_gpu_stage stage;
	struct css_filter function;
	float values[LAYER_FUNCTION_FLOATS];
	size_t target;
	uint32_t block;
	float *data;
	int row;
	int column;
	int error;

	error = build_block(run->build, &block, &data);
	if (error != 0)
		return error;
	if (step->kind == SVG_FILTER_STEP_MATRIX) {
		for (row = 0; row < 4; row++) {
			for (column = 0; column < 4; column++)
				data[4 * row + column] = step->matrix[row][column];
			data[16 + row] = step->matrix[row][4];
		}
	} else {
		/* As svg_filter_function: three rows with their offsets, and the alpha's factor alone. */
		memset(&function, 0, sizeof(function));
		function.kind = step->operation;
		function.amount = step->amount;
		layer_filter_function(&function, values);
		for (row = 0; row < 3; row++) {
			for (column = 0; column < 3; column++)
				data[4 * row + column] = values[4 * row + column];
			data[16 + row] = values[4 * row + 3];
		}
		data[15] = values[12];
	}

	error = program_temp(run, run->width, run->height, &target);
	if (error != 0)
		return error;
	program_pass(run, &stage, LAYER_STEP_MATRIX, input, input, target, step->linear, box);
	stage.block = block;
	error = build_stage(run->build, &stage);
	if (error != 0)
		return error;
	*result = target;

	/* Succeeded: the matrix applied. */
	return 0;
}

/* Makes the pass of feComponentTransfer: each channel's function and its table values in a block. */
static int
program_table(
	struct layer_program *run,
	const struct svg_filter_step *step,
	size_t input,
	const int box[4],
	size_t *result)
{
	const struct svg_filter_step_transfer *transfer;
	const float *values;
	struct paint_gpu_stage stage;
	size_t target;
	uint32_t block;
	float *data;
	float *kind;
	int channel;
	int first;
	int count;
	int error;

	error = build_block(run->build, &block, &data);
	if (error != 0)
		return error;

	/* The tables' values follow the program's steps. */
	values = (const float *)(svg_filter_program_steps(run->program) + run->program->step_count);
	first = 0;
	for (channel = 0; channel < 4; channel++) {
		transfer = &step->transfer[channel];
		count = transfer->count > 0 ? transfer->count : 0;
		kind = data + 12 * channel;
		kind[0] = (float)transfer->kind;
		kind[1] = (float)first;
		kind[2] = (float)count;
		kind[4] = transfer->slope;
		kind[5] = transfer->intercept;
		kind[6] = transfer->amplitude;
		kind[7] = transfer->exponent;
		kind[8] = transfer->offset;
		if (count > 0)
			memcpy(data + LAYER_TABLE_AT + first, &values[transfer->first], (size_t)count * sizeof(float));
		first += count;
	}

	error = program_temp(run, run->width, run->height, &target);
	if (error != 0)
		return error;
	program_pass(run, &stage, LAYER_STEP_TRANSFER, input, input, target, step->linear, box);
	stage.block = block;
	error = build_stage(run->build, &stage);
	if (error != 0)
		return error;
	*result = target;

	/* Succeeded: the channels mapped. */
	return 0;
}

/* Makes one step's passes, its result cut to its box. */
static int
program_step_draw(
	struct layer_program *run,
	const struct svg_filter_step *step,
	size_t first,
	size_t second,
	const int box[4],
	size_t *result)
{
	float color[4];
	int channel;
	int error;

	switch (step->kind) {
	case SVG_FILTER_STEP_CLEAR:
		error = program_draw(run, LAYER_STEP_FLOOD, run->input, run->input, 0, box, NULL, result);
		break;
	case SVG_FILTER_STEP_FLOOD:
		/* The color premultiplied, as it is stored. */
		for (channel = 0; channel < 3; channel++)
			color[channel] = step->color[channel] * step->color[3];
		color[3] = step->color[3];
		error = program_draw(run, LAYER_STEP_FLOOD, run->input, run->input, 0, box, color, result);
		break;
	case SVG_FILTER_STEP_OVER:
		/* The layer (in2) over the ones before (in). */
		error = program_combine(run, step, second, first, box, result);
		break;
	case SVG_FILTER_STEP_COMPOSITE:
	case SVG_FILTER_STEP_BLEND:
		error = program_combine(run, step, first, second, box, result);
		break;
	case SVG_FILTER_STEP_BLUR:
		error = program_blur(run, first, step->sigma, step->linear, box, result);
		break;
	case SVG_FILTER_STEP_OFFSET:
	case SVG_FILTER_STEP_SHADOW:
		error = program_move(run, step, first, box, result);
		break;
	case SVG_FILTER_STEP_MATRIX:
	case SVG_FILTER_STEP_FUNCTION:
		error = program_matrix(run, step, first, box, result);
		break;
	case SVG_FILTER_STEP_TRANSFER:
		error = program_table(run, step, first, box, result);
		break;
	default:
		error = program_alias(run, first, box, result);
		break;
	}

	return error;
}

/*
 * Tells whether the passes of a filter list can be drawn on the device: a blur
 * of more than 0, or a shadow with one, needs the blur's pipeline (a blur of 0
 * makes no pass), and a <filter>'s program needs its pipeline and to be within
 * what its passes hold.
 */
int
layer_filters_ready(
	const struct paint_gpu *gpu,
	const struct css_filter *filters,
	int count)
{
	const struct paint_gpu_layers *layers;
	int ready;
	int index;

	/* No pool yet: nothing is known against it. */
	layers = gpu->layers;
	if (layers == NULL)
		return 1;

	/* Each <filter>'s program. */
	for (index = 0; index < count && index < CSS_FILTERS; index++) {
		if (filters[index].program == NULL)
			continue;
		ready = program_ready(layers, filters[index].program);
		if (!ready)
			return 0;
	}

	if (layers->blur != VK_NULL_HANDLE)
		return 1;
	for (index = 0; index < count && index < CSS_FILTERS; index++) {
		if (filters[index].kind == CSS_FILTER_BLUR && filters[index].amount > 0.0f)
			return 0;
		if (filters[index].kind == CSS_FILTER_DROP_SHADOW && filters[index].blur > 0.0f)
			return 0;
	}
	return 1;
}

/*
 * Makes the passes that give a filtered group's picture its filters (turned
 * says the group's map is not the identity).  The color functions the list
 * ends with are applied as the picture is composed
 * (job->functions of them, in a block at job->block, the picture being kept
 * without them); the ones before them, and the blurs and shadows (their
 * lengths in the picture's texels, by job->scale), are passes
 * from the picture the group's items are drawn into (job->source, a picture
 * of the passes') to the result in job->layer.  A picture kept (job->cached)
 * has its passes done and needs only the functions.  The job's layer is the
 * one the result goes in, already taken.
 *
 * Returns 0, ENOTSUP when the passes cannot be drawn (no uniform block, or a
 * blur without its pipeline; nothing is taken), or ENOMEM and the like when a
 * picture, block or quad could not be had (everything this took is given back:
 * the group is drawn without it).
 */
int
layer_filters(
	struct paint_gpu *gpu,
	struct paint_gpu_job *job,
	const struct css_filter *filters,
	int count,
	int turned)
{
	const struct css_filter *used[CSS_FILTERS];
	struct css_filter scaled[CSS_FILTERS];
	struct svg_filter_program *reduced;
	const struct svg_filter_program *program;
	struct layer_build build;
	struct paint_gpu_stage stage;
	struct paint_gpu_layers *layers;
	float *data;
	size_t current;
	uint32_t width;
	uint32_t height;
	int functions;
	int trail;
	int lead;
	int next;
	int last;
	int index;
	int error;

	/* The functions drawn (a url with no program is not). */
	layers = gpu->layers;
	functions = 0;
	for (index = 0; index < count && index < CSS_FILTERS; index++) {
		if (filters[index].kind == CSS_FILTER_URL && filters[index].program == NULL)
			continue;
		scaled[functions] = filters[index];
		if (filters[index].kind == CSS_FILTER_BLUR) {
			scaled[functions].amount = layer_sigma(filters[index].amount) / (float)job->scale;
		} else if (filters[index].kind == CSS_FILTER_DROP_SHADOW) {
			scaled[functions].dx = filters[index].dx / (float)job->scale;
			scaled[functions].dy = filters[index].dy / (float)job->scale;
			scaled[functions].blur = layer_sigma(filters[index].blur) / (float)job->scale;
		}
		used[functions] = &scaled[functions];
		functions++;
	}

	/* The color functions the list ends with go with the composition (unless the picture is turned: the CPU renderer applies them before it resamples the picture, which the composition would do after); one composition applies LAYER_FUNCTIONS at most, as layer_filter_lead counts. */
	trail = 0;
	while (!turned && trail < functions && trail < LAYER_FUNCTIONS && layer_filter_is_color(used[functions - 1 - trail]))
		trail++;
	lead = functions - trail;

	/* What it takes is given back if a part cannot be had. */
	memset(&build, 0, sizeof(build));
	build.gpu = gpu;
	build.layers = layers;
	build.job = job;
	build.share = 1;
	build.stages = job->stages.count;
	build.blocks = layers->blocks;
	build.quads = layers->quads;
	job->source = job->layer;
	job->functions = 0;
	if (layers->uniform_map == NULL)
		return ENOTSUP;

	/* Without the blur's pipeline, a list that blurs (a shadow with a blur too) is not drawn here. */
	if (!layer_filters_ready(gpu, filters, count))
		return ENOTSUP;

	/* The trailing functions: in a block of the uniform buffer, applied as the picture is composed. */
	if (trail > 0) {
		error = build_block(&build, &job->block, &data);
		if (error != 0)
			return error;
		for (index = 0; index < trail; index++)
			layer_filter_function(used[lead + index], data + (size_t)index * LAYER_FUNCTION_FLOATS);
		job->functions = trail;
	}

	/* A picture kept, or one with only the trailing functions: nothing before them to draw. */
	if (job->cached || lead == 0)
		return 0;

	/* The group's items go in a picture of the passes', and the passes carry it to the result. */
	width = job->width;
	height = job->height;
	error = build_temp(&build, width, height, &current);
	if (error != 0)
		goto failed;
	job->source = current;
	index = 0;
	while (index < lead) {
		next = index + 1;
		if (layer_filter_is_color(used[index])) {
			while (next < lead && next - index < LAYER_FUNCTIONS && layer_filter_is_color(used[next]))
				next++;
		}
		last = next == lead;
		if (layer_filter_is_color(used[index]))
			error = build_color(&build, used + index, next - index, current, width, height, last, &current);
		else if (used[index]->kind == CSS_FILTER_BLUR)
			error = build_blur(&build, current, width, height, layer_sigma(used[index]->amount), last, &current);
		else if (used[index]->kind == CSS_FILTER_DROP_SHADOW)
			error = build_shadow(&build, used[index], current, width, height, last, &current);
		else {
			/* A <filter>'s program, its lengths in the picture's texels. */
			program = used[index]->program;
			reduced = NULL;
			if (job->scale > 1U) {
				reduced = svg_filter_program_scaled(program, 1.0f / (float)job->scale, 1.0f / (float)job->scale);
				if (reduced == NULL) {
					error = ENOMEM;
					goto failed;
				}
				program = reduced;
			}
			error = build_program(&build, program, current, width, height, &current);
			free(reduced);
		}
		if (error != 0)
			goto failed;
		index = next;
	}

	/* The passes that blur or shadow nothing left the result in a picture of the passes': it is carried to the group's. */
	if (current != job->layer) {
		build_pass(&stage, LAYER_STAGE_COPY, current, job->layer, width, height);
		error = build_stage(&build, &stage);
		if (error != 0)
			goto failed;
	}

	/* Succeeded: the passes. */
	return 0;

failed:
	build_undo(&build);
	return error;
}

/* Frees what a job holds: the commands that draw its picture and the passes of its filters. */
void
layer_job_release(
	struct paint_gpu_job *job)
{
	wb_vector_release(&job->commands);
	wb_vector_release(&job->stages);
}

/* Writes the six vertices of a quad over a rectangle of a target (pixels), showing a rectangle of a picture (texels), with no clip. */
static void
layer_quad(
	float *vertex,
	const float *rect,
	const float *part,
	const struct paint_gpu_layer *layer)
{
	static const float corners[6][2] = {
		{0.0f, 0.0f}, {1.0f, 0.0f}, {0.0f, 1.0f},
		{1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f}
	};
	size_t corner;

	/* Each corner: where it is drawn, and the point of the picture it shows (the image is a multiple of a step wider). */
	for (corner = 0; corner < 6U; corner++) {
		vertex[0] = rect[0] + corners[corner][0] * (rect[2] - rect[0]);
		vertex[1] = rect[1] + corners[corner][1] * (rect[3] - rect[1]);
		vertex[2] = (part[0] + corners[corner][0] * (part[2] - part[0])) / (float)layer->width;
		vertex[3] = (part[1] + corners[corner][1] * (part[3] - part[1])) / (float)layer->height;
		memset(vertex + 4, 0, 16U * sizeof(float));
		vertex[16] = 1.0f;
		vertex += LAYER_VERTEX_BYTES / sizeof(float);
	}
}

/*
 * Writes the quads of the frame's jobs, six vertices each: for each job in
 * order, the quads of the passes of its filters, then its composition (the
 * picture's corners put where the group's map takes them in the parent's
 * pixels, and the part of the picture's image they show).  Counts the shapes
 * the pictures have.
 */
VkResult
layer_stage(
	struct paint_gpu *gpu)
{
	static const float corners[6][2] = {
		{0.0f, 0.0f}, {1.0f, 0.0f}, {0.0f, 1.0f},
		{1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f}
	};
	struct paint_gpu_job *job;
	struct paint_gpu_stage *stage;
	const struct paint_gpu_layer *layer;
	const struct paint_gpu_layer *other;
	struct paint_gpu_layers *layers;
	float *vertices;
	float *vertex;
	float whole[4];
	float x;
	float y;
	float w;
	int divides;
	size_t index;
	size_t pass;
	size_t corner;
	size_t known;
	size_t shapes;
	size_t earlier;
	size_t quad;
	size_t limit;

	/* No pool, no pictures to compose. */
	layers = gpu->layers;
	if (layers == NULL || layers->disabled)
		return VK_SUCCESS;

	/* The number of different shapes of image the pool holds (each is a render target of its own on some GPUs). */
	shapes = 0;
	for (index = 0; index < layers->table.count; index++) {
		layer = wb_vector_at(&layers->table, index);
		if (layer->state == LAYER_EMPTY)
			continue;
		for (earlier = 0; earlier < index; earlier++) {
			other = wb_vector_at(&layers->table, earlier);
			if (other->state != LAYER_EMPTY && other->width == layer->width && other->height == layer->height)
				break;
		}
		if (earlier == index)
			shapes++;
	}
	wb_stats_set(WB_STAT_GPU_LAYER_SHAPES_COUNT, (int64_t)shapes);

	/* A quad for each pass of a filter and each composition, within the room the buffer was made with. */
	vertices = layers->vertex_map;
	limit = LAYER_COMPOSE_QUADS + layers->stage_quads_max;
	quad = 0;
	for (index = 0; index < gpu->jobs.count; index++) {
		job = wb_vector_at(&gpu->jobs, index);
		for (pass = 0; pass < job->stages.count; pass++) {
			stage = wb_vector_at(&job->stages, pass);
			if (quad + (stage->kind == LAYER_STAGE_SHADOW ? 2U : 1U) > limit)
				return VK_ERROR_OUT_OF_HOST_MEMORY;
			stage->quad = quad;

			/* A shadow draws the shade's quad, then the picture's. */
			if (stage->kind == LAYER_STAGE_SHADOW) {
				layer = wb_vector_at(&layers->table, stage->shade);
				layer_quad(vertices + quad * 6U * LAYER_VERTEX_BYTES / sizeof(float), stage->rect, stage->shade_rect, layer);
				quad++;
			}
			layer = wb_vector_at(&layers->table, stage->source);
			layer_quad(vertices + quad * 6U * LAYER_VERTEX_BYTES / sizeof(float), stage->rect, stage->source_rect, layer);
			quad++;
		}
		/* A blend in a picture first copies the drawing so far into the picture the drawing goes on in. */
		if (job->blend > PAINT_BLEND_PLUS_LIGHTER && job->parent_width > 0U) {
			if (quad + 1U > limit)
				return VK_ERROR_OUT_OF_HOST_MEMORY;
			whole[0] = 0.0f;
			whole[1] = 0.0f;
			whole[2] = (float)job->parent_width;
			whole[3] = (float)job->parent_height;
			job->copy_quad = quad;
			layer_quad(vertices + quad * 6U * LAYER_VERTEX_BYTES / sizeof(float), whole, whole, wb_vector_at(&layers->table, job->under));
			quad++;
		}
		if (quad + 1U > limit)
			return VK_ERROR_OUT_OF_HOST_MEMORY;
		job->quad = quad;
		vertex = vertices + quad * 6U * LAYER_VERTEX_BYTES / sizeof(float);
		quad++;
		layer = wb_vector_at(&layers->table, job->layer);
		for (corner = 0; corner < 6U; corner++) {
			/* The corner in the parent's pixels before the map, then where the map puts it. */
			x = (float)job->origin_x + corners[corner][0] * (float)(job->width * job->scale);
			y = (float)job->origin_y + corners[corner][1] * (float)(job->height * job->scale);

			/* In perspective, over the corner's w, which the shader takes to interpolate the picture. */
			w = 1.0f;
			divides = paint_map_divides(job->map);
			if (divides) {
				/* A corner a whole texel past the cut at the viewer is held at the nearest depth drawn. */
				w = 1.0f + job->map[6] * (x - job->map_x) + job->map[7] * (y - job->map_y);
				if (w < LAYOUT_MAP_NEAR)
					w = LAYOUT_MAP_NEAR;
				vertex[0] = job->map_x + (job->map[0] * (x - job->map_x) + job->map[2] * (y - job->map_y) + job->map[4]) / w;
				vertex[1] = job->map_y + (job->map[1] * (x - job->map_x) + job->map[3] * (y - job->map_y) + job->map[5]) / w;
			} else {
				vertex[0] = job->map_x + job->map[0] * (x - job->map_x) + job->map[2] * (y - job->map_y);
				vertex[1] = job->map_y + job->map[1] * (x - job->map_x) + job->map[3] * (y - job->map_y);
			}

			/* The part of the image the picture fills (the image is a multiple of a step wider). */
			vertex[2] = ((float)job->part_x + corners[corner][0] * (float)job->width) / (float)layer->width;
			vertex[3] = ((float)job->part_y + corners[corner][1] * (float)job->height) / (float)layer->height;

			/* The clip that cuts it, the same at every corner. */
			for (known = 0; known < 4U; known++) {
				vertex[4 + known] = job->clip[known];
				vertex[8 + known] = job->radius_x[known];
				vertex[12 + known] = job->radius_y[known];
			}
			vertex[16] = w;
			vertex[17] = 0.0f;
			vertex[18] = 0.0f;
			vertex[19] = 0.0f;
			vertex += LAYER_VERTEX_BYTES / sizeof(float);
		}
	}

	/* Succeeded: the quads are written. */
	return VK_SUCCESS;
}

/* Begins the pass that draws into a picture (every texel of its image is cleared) with a viewport and scissor of a size. */
static void
layer_begin(
	struct paint_gpu *gpu,
	VkCommandBuffer commands,
	const struct paint_gpu_layer *layer,
	uint32_t width,
	uint32_t height)
{
	VkRenderPassBeginInfo pass;
	VkClearValue clear;
	VkViewport viewport;
	VkRect2D scissor;

	/* The pass clears the whole image, so the part past the picture is transparent for the sampler's edge. */
	memset(&clear, 0, sizeof(clear));
	memset(&pass, 0, sizeof(pass));
	pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
	pass.renderPass = gpu->layers->pass;
	pass.framebuffer = layer->framebuffer;
	pass.renderArea.extent.width = layer->width;
	pass.renderArea.extent.height = layer->height;
	pass.clearValueCount = 1U;
	pass.pClearValues = &clear;
	vkCmdBeginRenderPass(commands, &pass, VK_SUBPASS_CONTENTS_INLINE);

	/* The picture's size is the viewport: its pixels are the picture's texels. */
	memset(&viewport, 0, sizeof(viewport));
	viewport.width = (float)width;
	viewport.height = (float)height;
	viewport.maxDepth = 1.0f;
	memset(&scissor, 0, sizeof(scissor));
	scissor.extent.width = width;
	scissor.extent.height = height;
	vkCmdSetViewport(commands, 0U, 1U, &viewport);
	vkCmdSetScissor(commands, 0U, 1U, &scissor);
}

/*
 * Binds the pipeline of the layers (a composition's or a blur's) with a
 * picture to read (and, for a blend, the picture under it), the uniform block
 * at an offset, the frame's quads and the push constants (the target's size,
 * the mode and opacity, the tint and the counts), and draws a quad.
 */
static void
layer_draw(
	struct paint_gpu *gpu,
	VkCommandBuffer commands,
	VkPipeline pipeline,
	size_t picture,
	const struct paint_gpu_layer *under,
	uint32_t block,
	size_t quad,
	const float *push)
{
	const struct paint_gpu_layer *layer;
	struct paint_gpu_layers *layers;
	VkDescriptorSet sets[3];
	VkBuffer buffers[1];
	VkDeviceSize offsets[1];

	/* The picture's set and the uniform block's, with the block's offset. */
	layers = gpu->layers;
	layer = wb_vector_at(&layers->table, picture);
	sets[0] = layer->set;
	sets[1] = layers->uniform_set;
	sets[2] = under != NULL ? under->set : VK_NULL_HANDLE;
	buffers[0] = layers->vertex_buffer;
	offsets[0] = 0U;
	vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
	vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, layers->layout, 0U, under != NULL ? 3U : 2U, sets, 1U, &block);
	vkCmdBindVertexBuffers(commands, 0U, 1U, buffers, offsets);
	vkCmdPushConstants(commands, layers->layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0U, LAYER_PUSH_BYTES, push);
	vkCmdDraw(commands, 6U, 1U, (uint32_t)(quad * 6U), 0U);
}

/* Records one pass of a filter: a picture drawn from another (or two), in a pass of its own. */
static void
layer_record_stage(
	struct paint_gpu *gpu,
	VkCommandBuffer commands,
	const struct paint_gpu_stage *stage)
{
	const struct paint_gpu_layer *source;
	struct paint_gpu_layers *layers;
	float push[LAYER_PUSH_FLOATS];
	size_t index;
	int part;

	/* The target is cleared and drawn over its picture's size. */
	layers = gpu->layers;
	layer_begin(gpu, commands, wb_vector_at(&layers->table, stage->target), stage->width, stage->height);

	/* The target's size is what the vertex shader divides by; the rest of the constants are for the fragment's. */
	memset(push, 0, sizeof(push));
	push[0] = (float)stage->width;
	push[1] = (float)stage->height;
	if (stage->kind == LAYER_STAGE_COLOR) {
		/* The functions of the block, in order. */
		push[2] = 1.0f;
		push[3] = 1.0f;
		push[8] = (float)stage->functions;
		layer_draw(gpu, commands, layers->composite, stage->source, NULL, stage->block, stage->quad, push);
	} else if (stage->kind == LAYER_STAGE_COPY) {
		/* The picture as it is. */
		push[3] = 1.0f;
		layer_draw(gpu, commands, layers->composite, stage->source, NULL, 0U, stage->quad, push);
	} else if (stage->kind == LAYER_STAGE_BLUR) {
		/* The first tap, and the step along the axis in the source image's coordinates. */
		source = wb_vector_at(&layers->table, stage->source);
		push[8] = (float)stage->functions;
		push[9] = stage->tap;
		if (stage->vertical)
			push[11] = 1.0f / (float)source->height;
		else
			push[10] = 1.0f / (float)source->width;
		layer_draw(gpu, commands, layers->blur, stage->source, NULL, stage->block, stage->quad, push);
	} else if (stage->kind == LAYER_STAGE_STEP) {
		/* The pass's numbers, with the target's size and one texel of the pictures read (of one size). */
		source = wb_vector_at(&layers->table, stage->source);
		for (index = 2U; index < LAYER_STEP_PARAMS; index++)
			push[index] = stage->params[index];
		push[10] = 1.0f / (float)source->width;
		push[11] = 1.0f / (float)source->height;
		part = layer_filter_part((int)stage->params[2]);
		layer_draw(gpu, commands, layers->filter[part], stage->source, wb_vector_at(&layers->table, stage->shade), stage->block, stage->quad, push);
	} else if (stage->kind == LAYER_STAGE_BOX) {
		/* The region's size and the image's, the taps and the first one's offset, and the axis. */
		source = wb_vector_at(&layers->table, stage->source);
		push[4] = (float)stage->width;
		push[5] = (float)stage->height;
		push[6] = (float)source->width;
		push[7] = (float)source->height;
		push[8] = (float)stage->functions;
		push[9] = stage->tap;
		if (stage->vertical)
			push[11] = 1.0f;
		else
			push[10] = 1.0f;
		layer_draw(gpu, commands, layers->mirror, stage->source, NULL, 0U, stage->quad, push);
	} else {
		/* The shade in the shadow's color, then the picture over it. */
		push[2] = 2.0f;
		push[3] = 1.0f;
		push[4] = stage->tint[0];
		push[5] = stage->tint[1];
		push[6] = stage->tint[2];
		push[7] = stage->tint[3];
		layer_draw(gpu, commands, layers->composite, stage->shade, NULL, 0U, stage->quad, push);
		push[2] = 0.0f;
		memset(push + 4, 0, 4U * sizeof(float));
		layer_draw(gpu, commands, layers->composite, stage->source, NULL, 0U, stage->quad + 1U, push);
	}
	vkCmdEndRenderPass(commands);
	wb_stats_add(WB_STAT_GPU_LAYER_PASSES_COUNT, 1);
}

/*
 * Records the drawing of the pictures that are drawn again, in the order of
 * the jobs (the pictures inside a picture first): each in a pass of its own,
 * cleared to transparent, over the picture's size, then the passes of its
 * filters.  A picture that is kept is not drawn.  A group inside it that
 * blends by a mode other than plus-lighter ends the pass: the drawing goes on
 * in the group's next picture, which is first a copy of the drawing so far,
 * and the group is composed over it reading that drawing.  Called in the
 * command buffer before the page's pass.
 */
void
layer_record(
	struct paint_gpu *gpu,
	VkCommandBuffer commands)
{
	const struct paint_gpu_job *job;
	const struct paint_gpu_job *blended;
	const struct paint_gpu_command *command;
	const struct paint_gpu_layer *layer;
	struct paint_gpu_layers *layers;
	VkExtent2D extent;
	float push[LAYER_PUSH_FLOATS];
	size_t index;
	size_t pass;
	size_t first;

	/* No pool, no pictures. */
	layers = gpu->layers;
	if (layers == NULL || layers->disabled)
		return;

	/* Each picture to draw. */
	for (index = 0; index < gpu->jobs.count; index++) {
		job = wb_vector_at(&gpu->jobs, index);
		if (job->cached || job->backdrop)
			continue;
		layer = wb_vector_at(&layers->table, job->chained ? job->first : job->source);
		layer_begin(gpu, commands, layer, job->width, job->height);

		/* The picture's own commands, the pictures inside it composed among them, up to each blend that reads the drawing so far. */
		extent.width = job->width * job->scale;
		extent.height = job->height * job->scale;
		layers->target_scale = job->scale;
		first = 0;
		for (;;) {
			first = paint_gpu_commands_record(gpu, commands, &job->commands, first, extent);
			vkCmdEndRenderPass(commands);
			wb_stats_add(WB_STAT_GPU_LAYER_PASSES_COUNT, 1);
			if (first >= job->commands.count)
				break;

			/* The drawing goes on in the blend's next picture: the drawing so far, then the group blended over it. */
			command = wb_vector_at(&job->commands, first);
			blended = wb_vector_at(&gpu->jobs, command->first);
			layer_begin(gpu, commands, wb_vector_at(&layers->table, blended->next), job->width, job->height);
			memset(push, 0, sizeof(push));
			push[0] = (float)job->width;
			push[1] = (float)job->height;
			push[3] = 1.0f;
			layer_draw(gpu, commands, layers->composite, blended->under, NULL, 0U, blended->copy_quad, push);
			layer_record_composite(gpu, commands, command->first, extent);
			first++;
		}

		/* The filters' passes carry it to the picture that is composed. */
		for (pass = 0; pass < job->stages.count; pass++)
			layer_record_stage(gpu, commands, wb_vector_at(&job->stages, pass));
	}

	/* What is recorded next is the page. */
	layers->target_scale = 1U;
}

/*
 * Records the composition of a job's picture over the drawing in a render pass
 * that is begun, of an extent: the picture's quad, cut by the parent's clip,
 * with the color functions the filters end with.  It leaves the pipeline, the
 * sets, the buffer and the push constants those of the composition, so the
 * caller binds its own again.
 */
void
layer_record_composite(
	struct paint_gpu *gpu,
	VkCommandBuffer commands,
	size_t job_index,
	VkExtent2D extent)
{
	const struct paint_gpu_job *job;
	const struct paint_gpu_layer *under;
	struct paint_gpu_layers *layers;
	VkPipeline pipeline;
	VkRect2D scissor;
	float push[LAYER_PUSH_FLOATS];
	int scale;
	int index;

	/* The picture and where it goes, and the pixels a texel of the target stands for. */
	layers = gpu->layers;
	job = wb_vector_at(&gpu->jobs, job_index);
	scale = (int)layers->target_scale;

	/* The target's size, the mode (the picture as it is, or through the functions), the opacity, an empty tint and the number of functions. */
	memset(push, 0, sizeof(push));
	push[0] = (float)extent.width;
	push[1] = (float)extent.height;
	push[2] = job->functions > 0 ? 1.0f : 0.0f;
	push[3] = job->fade;
	push[8] = (float)job->functions;

	/* A backdrop's pixels are opaque, covered by the item's opacity and its own shape. */
	if (job->backdrop) {
		push[2] = 3.0f;
		push[3] = job->opacity;
		for (index = 0; index < 4; index++) {
			push[12 + index] = job->shape[index];
			push[16 + index] = job->shape_x[index];
			push[20 + index] = job->shape_y[index];
		}
	}

	/* The parent's clip's rectangle, whose fractional edges cut the composition (none for a backdrop). */
	if (!job->backdrop) {
		for (index = 0; index < 4; index++)
			push[24 + index] = job->edges[index];
	}

	/* Cut by the parent's clip in the whole pixels it touches; the shader cuts the fractional edges (the job's edges). */
	scissor.offset.x = job->scissor[0] / scale;
	scissor.offset.y = job->scissor[1] / scale;
	scissor.extent.width = (uint32_t)((job->scissor[2] + scale - 1) / scale - scissor.offset.x);
	scissor.extent.height = (uint32_t)((job->scissor[3] + scale - 1) / scale - scissor.offset.y);
	paint_gpu_scissor(gpu, commands, &scissor);

	/* A blend: plus-lighter adds the picture; another mode reads the copy under it, its texel 0 at a place of the parent's pixels. */
	pipeline = layers->composite;
	under = NULL;
	if (job->blend == PAINT_BLEND_PLUS_LIGHTER) {
		pipeline = layers->plus;
	} else if (job->blend != 0) {
		pipeline = layers->mix;
		under = wb_vector_at(&layers->table, job->under);
		push[9] = (float)job->blend;
		push[28] = (float)job->under_x;
		push[29] = (float)job->under_y;
		push[30] = 1.0f / (float)(under->width * layers->target_scale);
		push[31] = 1.0f / (float)(under->height * layers->target_scale);
	}
	layer_draw(gpu, commands, pipeline, job->layer, under, job->functions > 0 ? job->block : 0U, job->quad, push);
	paint_diagnose_draw(gpu, 1);

	/* The scissor is the whole drawing again for what follows. */
	scissor.offset.x = 0;
	scissor.offset.y = 0;
	scissor.extent.width = extent.width / layers->target_scale;
	scissor.extent.height = extent.height / layers->target_scale;
	paint_gpu_scissor(gpu, commands, &scissor);
}

/*
 * Tells whether backdrop filters can be drawn on the device: the pictures can be
 * copied into, the blur of a backdrop has its pipeline and the uniform block is
 * mapped.
 */
int
layer_backdrop_ready(
	const struct paint_gpu *gpu)
{
	const struct paint_gpu_layers *layers;

	layers = gpu->layers;
	if (layers == NULL || layers->disabled || !layers->transfer)
		return 0;
	if (layers->mirror == VK_NULL_HANDLE || layers->uniform_map == NULL)
		return 0;
	return 1;
}

/*
 * Tells whether a group that blends by a mode can be composed on the device:
 * plus-lighter has its pipeline; another mode has its own, and the pictures
 * can be copied into (a picture of the page's pixels under it is).
 */
int
layer_blend_ready(
	const struct paint_gpu *gpu,
	int blend)
{
	const struct paint_gpu_layers *layers;

	layers = gpu->layers;
	if (layers == NULL || layers->disabled)
		return 0;
	if (blend == PAINT_BLEND_PLUS_LIGHTER)
		return layers->plus != VK_NULL_HANDLE;
	return layers->mix != VK_NULL_HANDLE && layers->transfer;
}

/*
 * Takes the picture a pass of a backdrop's filters draws into: the one that
 * holds what was copied or the spare, whichever the pass does not read (the
 * spare is taken when it is first wanted).  Returns 0, or what layer_take_temp
 * returns.
 */
static int
build_other(
	struct layer_build *build,
	size_t grab,
	size_t *spare,
	int *spare_taken,
	size_t current,
	uint32_t width,
	uint32_t height,
	size_t *target)
{
	int error;

	/* The copied picture is free again once the passes have gone on from it. */
	if (current != grab) {
		*target = grab;
		return 0;
	}

	/* The spare. */
	if (!*spare_taken) {
		error = build_temp(build, width, height, spare);
		if (error != 0)
			return error;
		*spare_taken = 1;
	}
	*target = *spare;
	return 0;
}

/*
 * Makes the passes of a backdrop's filters over the picture of width by height
 * texels that the drawing so far is copied into, and sets the job to compose
 * the result (job->layer): the color functions of the list in order and a blur
 * as three boxes along each axis with the edges mirrored (the CPU renderer's
 * way; an opacity, a drop shadow and a url do nothing to an opaque backdrop).
 * A wide blur is drawn in a picture made smaller, a half at a time, and made
 * as large again, so that a pixel reads a few texels and not a hundred.
 * The caller says where the pixels come from and go (grab, origin and the rest
 * of the job).  Returns 0, or ENOTSUP, EINVAL (nothing changes the backdrop) or
 * ENOMEM and the like when a picture, block or quad could not be had
 * (everything this took is given back: the caller draws the backdrop another
 * way).
 * A key other than 0 names the filtered picture: when a picture of the key is
 * kept, the job composes it and nothing is copied or drawn (job->cached);
 * otherwise the last pass draws into a picture of the key, to be kept.
 */
int
layer_backdrop(
	struct paint_gpu *gpu,
	struct paint_gpu_job *job,
	const struct css_filter *filters,
	int count,
	uint32_t width,
	uint32_t height,
	uint64_t key)
{
	const struct css_filter *used[CSS_FILTERS];
	struct layer_build build;
	struct paint_gpu_stage *last;
	struct paint_gpu_stage stage;
	struct paint_gpu_layers *layers;
	float *data;
	size_t grab;
	size_t spare;
	size_t current;
	size_t target;
	size_t keyed;
	uint32_t block;
	int boxes[3][2];
	int cached;
	int spare_taken;
	int functions;
	int next;
	int box;
	int axis;
	int index;
	int error;
	size_t small[2];
	uint32_t part_width;
	uint32_t part_height;
	float amount;
	float step_x;
	float step_y;
	int halves;

	/* The pictures can take a copy, and the frame has room for another picture. */
	layers = gpu->layers;
	if (!layer_backdrop_ready(gpu))
		return ENOTSUP;
	if (layers->taken >= PAINT_GPU_LAYERS_FRAME)
		return ENOMEM;

	/* The functions that change a backdrop. */
	functions = 0;
	for (index = 0; index < count && index < CSS_FILTERS; index++) {
		if (filters[index].kind == CSS_FILTER_URL || filters[index].kind == CSS_FILTER_DROP_SHADOW || filters[index].kind == CSS_FILTER_OPACITY)
			continue;
		if (filters[index].kind == CSS_FILTER_BLUR && layer_box_blur(filters[index].amount, boxes) == 0)
			continue;
		used[functions++] = &filters[index];
	}
	if (functions == 0)
		return EINVAL;

	/* A picture of the key kept from an earlier frame is composed as it is; when none is, one is reserved for the last pass (a picture that cannot be had leaves the backdrop unkept). */
	keyed = 0;
	if (key != 0U) {
		if (layer_take(gpu, key, width, height, 0, &keyed, &cached) != 0) {
			key = 0U;
		} else if (cached) {
			job->layer = keyed;
			job->source = keyed;
			job->cached = 1;
			job->backdrop = 1;

			/* Succeeded: the kept picture. */
			return 0;
		}
	}

	/* What it takes is given back if a part cannot be had. */
	memset(&build, 0, sizeof(build));
	build.gpu = gpu;
	build.layers = layers;
	build.job = job;
	build.stages = job->stages.count;
	build.blocks = layers->blocks;
	build.quads = layers->quads;

	/* The picture the drawing is copied into. */
	error = build_temp(&build, width, height, &grab);
	if (error != 0)
		goto failed;
	job->source = grab;
	job->layer = grab;
	current = grab;
	spare = 0;
	spare_taken = 0;

	/* Each function in order: the color functions in a row in one pass, a blur in six (and the halvings of a wide one). */
	index = 0;
	while (index < functions) {
		if (layer_filter_is_color(used[index])) {
			error = build_other(&build, grab, &spare, &spare_taken, current, width, height, &target);
			if (error != 0)
				goto failed;
			next = index + 1;
			while (next < functions && next - index < LAYER_FUNCTIONS && layer_filter_is_color(used[next]))
				next++;
			error = build_block(&build, &block, &data);
			if (error != 0)
				goto failed;
			for (box = 0; box < next - index; box++)
				layer_filter_function(used[index + box], data + (size_t)box * LAYER_FUNCTION_FLOATS);
			build_pass(&stage, LAYER_STAGE_COLOR, current, target, width, height);
			stage.block = block;
			stage.functions = next - index;
			error = build_stage(&build, &stage);
			if (error != 0)
				goto failed;
			current = target;
			index = next;
			continue;
		}

		/* A wide blur: the picture halved (each texel the mean of four) until the deviation is narrow, and a second picture of that size. */
		amount = layer_sigma(used[index]->amount);
		part_width = width;
		part_height = height;
		for (halves = 0; halves < LAYER_BACKDROP_HALVES && amount > LAYER_BACKDROP_SIGMA * (float)(1 << halves); halves++) {
			error = build_temp(&build, (part_width + 1U) / 2U, (part_height + 1U) / 2U, &target);
			if (error != 0)
				goto failed;
			build_pass(&stage, LAYER_STAGE_COPY, current, target, (part_width + 1U) / 2U, (part_height + 1U) / 2U);
			stage.source_rect[2] = (float)part_width;
			stage.source_rect[3] = (float)part_height;
			error = build_stage(&build, &stage);
			if (error != 0)
				goto failed;
			current = target;
			part_width = (part_width + 1U) / 2U;
			part_height = (part_height + 1U) / 2U;
		}
		small[0] = current;
		small[1] = current;
		if (halves > 0) {
			error = build_temp(&build, part_width, part_height, &small[1]);
			if (error != 0)
				goto failed;
		}

		/* Three boxes along the rows, then three down the columns, of the deviation at that size. */
		(void)layer_box_blur(amount / (float)(1 << halves), boxes);
		for (axis = 0; axis < 2; axis++) {
			for (box = 0; box < 3; box++) {
				if (halves > 0) {
					target = current == small[0] ? small[1] : small[0];
				} else {
					error = build_other(&build, grab, &spare, &spare_taken, current, width, height, &target);
					if (error != 0)
						goto failed;
				}
				build_pass(&stage, LAYER_STAGE_BOX, current, target, part_width, part_height);
				stage.functions = boxes[box][0] + boxes[box][1] + 1;
				stage.tap = (float)-boxes[box][0];
				stage.vertical = axis;
				error = build_stage(&build, &stage);
				if (error != 0)
					goto failed;
				current = target;
			}
		}

		/* Made as large again: the centres of the first and last pixels read those of the first and last texels, and no texel past the part. */
		if (halves > 0) {
			error = build_other(&build, grab, &spare, &spare_taken, current, width, height, &target);
			if (error != 0)
				goto failed;
			step_x = width > 1U ? (float)(part_width - 1U) / (float)(width - 1U) : 0.0f;
			step_y = height > 1U ? (float)(part_height - 1U) / (float)(height - 1U) : 0.0f;
			build_pass(&stage, LAYER_STAGE_COPY, current, target, width, height);
			stage.source_rect[0] = 0.5f - 0.5f * step_x;
			stage.source_rect[1] = 0.5f - 0.5f * step_y;
			stage.source_rect[2] = stage.source_rect[0] + (float)width * step_x;
			stage.source_rect[3] = stage.source_rect[1] + (float)height * step_y;
			error = build_stage(&build, &stage);
			if (error != 0)
				goto failed;
			current = target;
		}
		index++;
	}

	/* The result is composed over the target. */
	job->layer = current;
	job->backdrop = 1;
	if (key != 0U) {
		/* The last pass draws the whole rectangle: it draws into the picture that is kept. */
		last = wb_vector_at(&job->stages, job->stages.count - 1U);
		last->target = keyed;
		job->layer = keyed;
	} else {
		layers->taken++;
	}

	/* Succeeded: the passes. */
	return 0;

failed:
	build_undo(&build);
	if (key != 0U)
		layer_give_back(gpu, keyed);
	return error;
}

/* Puts an image of a picture from one layout to another between two stages, the whole of it. */
static void
layer_barrier(
	VkCommandBuffer commands,
	const struct paint_gpu_layer *layer,
	VkImageLayout from,
	VkImageLayout to,
	VkPipelineStageFlags source_stage,
	VkPipelineStageFlags target_stage,
	VkAccessFlags source_access,
	VkAccessFlags target_access)
{
	VkImageMemoryBarrier barrier;

	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.srcAccessMask = source_access;
	barrier.dstAccessMask = target_access;
	barrier.oldLayout = from;
	barrier.newLayout = to;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = layer->image;
	barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	barrier.subresourceRange.levelCount = 1U;
	barrier.subresourceRange.layerCount = 1U;
	vkCmdPipelineBarrier(commands, source_stage, target_stage, 0U, 0U, NULL, 0U, NULL, 1U, &barrier);
}

/*
 * Records a backdrop's copy and passes between two passes of the page: the part of the
 * target the job names (it is in the transfer source layout) is copied into the job's
 * picture, and the passes of the filters carry it to the picture that is composed.
 */
void
layer_record_backdrop(
	struct paint_gpu *gpu,
	VkCommandBuffer commands,
	size_t job_index)
{
	const struct paint_gpu_job *job;
	const struct paint_gpu_layer *layer;
	struct paint_gpu_layers *layers;
	VkImageCopy copy;
	size_t pass;

	/* The picture the pixels go into (a blend's copy of what is under it). */
	layers = gpu->layers;
	job = wb_vector_at(&gpu->jobs, job_index);
	layer = wb_vector_at(&layers->table, job->backdrop ? job->source : job->under);

	/* The picture is the copy's destination (what it held is not wanted) once what read or drew it before is done. */
	layer_barrier(commands, layer, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
	    VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
	    VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);

	/* The pixels the filters read. */
	memset(&copy, 0, sizeof(copy));
	copy.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.srcSubresource.layerCount = 1U;
	copy.srcOffset.x = job->grab[0];
	copy.srcOffset.y = job->grab[1] + (int32_t)gpu->origin_y;
	copy.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.dstSubresource.layerCount = 1U;
	copy.extent.width = (uint32_t)job->grab[2];
	copy.extent.height = (uint32_t)job->grab[3];
	copy.extent.depth = 1U;
	vkCmdCopyImage(commands, gpu->target_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, layer->image,
	    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1U, &copy);

	/* The picture is read by the passes that follow. */
	layer_barrier(commands, layer, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
	    VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
	    VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);

	/* The filters' passes (a blend's are the picture's own, drawn before the page). */
	for (pass = 0; job->backdrop && pass < job->stages.count; pass++)
		layer_record_stage(gpu, commands, wb_vector_at(&job->stages, pass));
}
