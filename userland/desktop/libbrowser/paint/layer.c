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

#include "paint/layer.h"
#include "paint/shaders.h"

#include "base/stats.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The bytes of the push constants the layer shaders share: the frame's size, a tint and the counts. */
#define LAYER_PUSH_BYTES	48U

static VkResult layer_objects(struct paint_gpu *gpu, struct paint_gpu_layers *layers);
static VkResult layer_pass(struct paint_gpu *gpu, struct paint_gpu_layers *layers);
static VkResult layer_sets(struct paint_gpu *gpu, struct paint_gpu_layers *layers);
static VkResult layer_pipelines(struct paint_gpu *gpu, struct paint_gpu_layers *layers);
static VkResult layer_pipeline(struct paint_gpu *gpu, struct paint_gpu_layers *layers, VkShaderModule vertex, VkShaderModule fragment, VkPipeline *pipeline);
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

/*
 * Makes the pool of pictures for a renderer: the render pass and the samplers
 * and descriptors the pictures use, and the two pipelines that compose and
 * blur them (every pipeline the renderer draws with is made at open, because a
 * pipeline's creation is slow on some GPUs).  budget is the most bytes of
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

	/* A frame composes only so many pictures. */
	if (layers->taken >= PAINT_GPU_LAYERS_FRAME)
		return ENOMEM;

	/* A drawn picture of the same key and size is the one wanted. */
	for (slot = 0; slot < layers->table.count; slot++) {
		layer = wb_vector_at(&layers->table, slot);
		if (layer->state != LAYER_DRAWN)
			continue;
		if (layer->key != key)
			continue;
		if (layer->picture_width != width || layer->picture_height != height)
			continue;
		layer->used = gpu->frame;
		layer->stamp = wb_stats_now_us();
		layers->taken++;
		*index = slot;
		*cached = 1;

		/* Succeeded: the group's picture is kept. */
		return 0;
	}

	/*
	 * An image of the same rounded size that nothing needs is drawn over: a free one, or a drawn one that neither
	 * this frame nor the last took (the last frame's groups are drawn again by the next).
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
		if (layer->state == LAYER_DRAWN && layer->used + 1U >= gpu->frame)
			continue;
		if (best == NULL ||
		    (best->state == LAYER_DRAWN && layer->state == LAYER_FREE) ||
		    (best->state == layer->state && layer->used < best->used)) {
			best = layer;
			best_index = slot;
		}
	}

	/* A drawn picture is given up for the new one only when the budget has no room for another image. */
	estimate = (size_t)round_width * (size_t)round_height * 4U;
	stale = NULL;
	stale_index = 0;
	if (best != NULL && best->state == LAYER_DRAWN && layers->bytes + estimate <= layers->budget && layer_room(layers)) {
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
	best->used = gpu->frame;
	best->stamp = wb_stats_now_us();
	best->state = LAYER_RESERVED;
	layers->taken++;
	*index = best_index;
	*cached = 0;

	/* Succeeded: the group has a picture to draw. */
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

	/* The free pictures hold nothing; the drawn ones go when the page changed or nobody wanted them for a while (every one when pictures are off). */
	now = wb_stats_now_us();
	for (index = 0; index < layers->table.count; index++) {
		layer = wb_vector_at(&layers->table, index);
		if (layer->state == LAYER_FREE ||
		    (layer->state == LAYER_DRAWN &&
		     (layers->forget_all || layers->disabled || now - layer->stamp > LAYER_IDLE_US)))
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
 * Tells the pool how the frame that was staged ended: submitted, its reserved
 * pictures are drawn (they hold the pictures of their keys, unless the frame
 * drew them incomplete); not submitted (the frame failed or was not drawn),
 * they hold nothing and are free.
 */
void
paint_gpu_frame_done(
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
	VkResult error;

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
 * (composite.vert with composite.frag) and one axis of a blur (composite.vert
 * with blur.frag).  The pipelines made are counted.
 */
static VkResult
layer_pipelines(
	struct paint_gpu *gpu,
	struct paint_gpu_layers *layers)
{
	VkDescriptorSetLayout set_layouts[2];
	VkPushConstantRange push;
	VkPipelineLayoutCreateInfo layout;
	VkShaderModule vertex;
	VkShaderModule composite;
	VkShaderModule blur;
	VkResult error;

	/* The layout: a picture in set 0, the uniform block in set 1, the push constants for both stages. */
	set_layouts[0] = layers->set_layout;
	set_layouts[1] = layers->uniform_layout;
	memset(&push, 0, sizeof(push));
	push.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	push.offset = 0U;
	push.size = LAYER_PUSH_BYTES;
	memset(&layout, 0, sizeof(layout));
	layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	layout.setLayoutCount = 2U;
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
	error = paint_gpu_module(gpu, paint_composite_frag, sizeof(paint_composite_frag), &composite);
	if (error != VK_SUCCESS) {
		vkDestroyShaderModule(gpu->device, vertex, NULL);
		return error;
	}
	error = paint_gpu_module(gpu, paint_blur_frag, sizeof(paint_blur_frag), &blur);
	if (error != VK_SUCCESS) {
		vkDestroyShaderModule(gpu->device, composite, NULL);
		vkDestroyShaderModule(gpu->device, vertex, NULL);
		return error;
	}

	/* The composition's pipeline, and the blur's when it was made. */
	error = layer_pipeline(gpu, layers, vertex, composite, &layers->composite);
	if (error == VK_SUCCESS)
		error = layer_pipeline(gpu, layers, vertex, blur, &layers->blur);

	/* The modules are not needed once the pipelines are made. */
	vkDestroyShaderModule(gpu->device, blur, NULL);
	vkDestroyShaderModule(gpu->device, composite, NULL);
	vkDestroyShaderModule(gpu->device, vertex, NULL);
	if (error != VK_SUCCESS)
		return error;

	/* The pipelines made are counted. */
	wb_stats_add(WB_STAT_GPU_PIPELINE_COUNT, 2);

	/* Succeeded: the pipelines. */
	return VK_SUCCESS;
}

/*
 * Makes one pipeline of the layer layout: a vertex is four vectors (the corner
 * in the parent and in the picture, the clip), triangles, the color blended
 * over the target as the renderer's own premultiplied output is.
 */
static VkResult
layer_pipeline(
	struct paint_gpu *gpu,
	struct paint_gpu_layers *layers,
	VkShaderModule vertex,
	VkShaderModule fragment,
	VkPipeline *pipeline)
{
	static const VkDynamicState dynamic[] = {
		VK_DYNAMIC_STATE_VIEWPORT,
		VK_DYNAMIC_STATE_SCISSOR
	};
	VkPipelineShaderStageCreateInfo stages[2];
	VkVertexInputBindingDescription bindings[1];
	VkVertexInputAttributeDescription attributes[4];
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

	/* One binding, and its four vectors at locations 0 to 3. */
	memset(bindings, 0, sizeof(bindings));
	bindings[0].binding = 0U;
	bindings[0].stride = LAYER_VERTEX_BYTES;
	bindings[0].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
	memset(attributes, 0, sizeof(attributes));
	for (index = 0U; index < 4U; index++) {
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
	input.vertexAttributeDescriptionCount = 4U;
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

	/* The device's objects, children before the objects they were made from. */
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
 * before drawn ones, and a reserved picture never.  A picture drawn in the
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
		    (oldest->state == LAYER_DRAWN && layer->state == LAYER_FREE) ||
		    (oldest->state == layer->state && layer->used < oldest->used))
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
	void *map;
	VkResult error;

	/* The uniform block: room for the largest block a shader reads (a blur's sixty-four vectors) at the first offset, and more for the offsets of the passes of a frame. */
	error = layer_buffer(gpu, LAYER_UNIFORM_BYTES, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, &layers->uniform_buffer, &layers->uniform_memory, &layers->uniform_memory_bytes, &map);
	if (error != VK_SUCCESS)
		return error;
	memset(map, 0, LAYER_UNIFORM_BYTES);

	/* The vertices: a quad of six for each composition the frame can hold. */
	error = layer_buffer(gpu, (VkDeviceSize)LAYER_QUADS_MAX * 6U * LAYER_VERTEX_BYTES, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, &layers->vertex_buffer, &layers->vertex_memory, &layers->vertex_memory_bytes, &layers->vertex_map);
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

	/* A reserved picture holds nothing yet. */
	for (index = 0; index < layers->table.count; index++) {
		layer = wb_vector_at(&layers->table, index);
		if (layer->state != LAYER_RESERVED)
			continue;
		layer_free(layer);
	}
}

/* Frees what a job holds: the commands that draw its picture. */
void
layer_job_release(
	struct paint_gpu_job *job)
{
	wb_vector_release(&job->commands);
}

/*
 * Writes the compositions of the frame's jobs, a quad of six vertices each in
 * the jobs' order: the picture's corners put where the group's map takes them
 * in the parent's pixels, and the part of the picture's image they show.
 * Counts the shapes the pictures have.
 */
VkResult
layer_stage(
	struct paint_gpu *gpu)
{
	static const float corners[6][2] = {
		{0.0f, 0.0f}, {1.0f, 0.0f}, {0.0f, 1.0f},
		{1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f}
	};
	const struct paint_gpu_job *job;
	const struct paint_gpu_layer *layer;
	const struct paint_gpu_layer *other;
	struct paint_gpu_layers *layers;
	float *vertex;
	float x;
	float y;
	size_t index;
	size_t corner;
	size_t known;
	size_t shapes;
	size_t earlier;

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

	/* A composition for each job, within the room the buffer was made with. */
	if (gpu->jobs.count > LAYER_QUADS_MAX)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	vertex = layers->vertex_map;
	for (index = 0; index < gpu->jobs.count; index++) {
		job = wb_vector_at(&gpu->jobs, index);
		layer = wb_vector_at(&layers->table, job->layer);
		for (corner = 0; corner < 6U; corner++) {
			/* The corner in the parent's pixels before the map, then where the map puts it. */
			x = (float)job->origin_x + corners[corner][0] * (float)job->width;
			y = (float)job->origin_y + corners[corner][1] * (float)job->height;
			vertex[0] = job->map_x + job->map[0] * (x - job->map_x) + job->map[2] * (y - job->map_y);
			vertex[1] = job->map_y + job->map[1] * (x - job->map_x) + job->map[3] * (y - job->map_y);

			/* The part of the image the picture fills (the image is a multiple of a step wider). */
			vertex[2] = corners[corner][0] * (float)job->width / (float)layer->width;
			vertex[3] = corners[corner][1] * (float)job->height / (float)layer->height;

			/* The clip that cuts it, the same at every corner. */
			for (known = 0; known < 4U; known++) {
				vertex[4 + known] = job->clip[known];
				vertex[8 + known] = job->radius_x[known];
				vertex[12 + known] = job->radius_y[known];
			}
			vertex += LAYER_VERTEX_BYTES / sizeof(float);
		}
	}

	/* Succeeded: the compositions are written. */
	return VK_SUCCESS;
}

/*
 * Records the drawing of the pictures that are drawn again, in the order of
 * the jobs (the pictures inside a picture first): each in a pass of its own,
 * cleared to transparent, over the picture's size.  A picture that is kept
 * is not drawn.  Called in the command buffer before the page's pass.
 */
void
layer_record(
	struct paint_gpu *gpu,
	VkCommandBuffer commands)
{
	const struct paint_gpu_job *job;
	const struct paint_gpu_layer *layer;
	struct paint_gpu_layers *layers;
	VkRenderPassBeginInfo pass;
	VkClearValue clear;
	VkViewport viewport;
	VkRect2D scissor;
	VkExtent2D extent;
	size_t index;

	/* No pool, no pictures. */
	layers = gpu->layers;
	if (layers == NULL || layers->disabled)
		return;

	/* Each picture to draw. */
	for (index = 0; index < gpu->jobs.count; index++) {
		job = wb_vector_at(&gpu->jobs, index);
		if (job->cached)
			continue;
		layer = wb_vector_at(&layers->table, job->layer);

		/* The pass clears the whole image, so the part past the picture is transparent for the sampler's edge. */
		memset(&clear, 0, sizeof(clear));
		memset(&pass, 0, sizeof(pass));
		pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
		pass.renderPass = layers->pass;
		pass.framebuffer = layer->framebuffer;
		pass.renderArea.extent.width = layer->width;
		pass.renderArea.extent.height = layer->height;
		pass.clearValueCount = 1U;
		pass.pClearValues = &clear;
		vkCmdBeginRenderPass(commands, &pass, VK_SUBPASS_CONTENTS_INLINE);

		/* The picture's size is the viewport: its pixels are the picture's texels. */
		extent.width = job->width;
		extent.height = job->height;
		memset(&viewport, 0, sizeof(viewport));
		viewport.width = (float)extent.width;
		viewport.height = (float)extent.height;
		viewport.maxDepth = 1.0f;
		memset(&scissor, 0, sizeof(scissor));
		scissor.extent = extent;
		vkCmdSetViewport(commands, 0U, 1U, &viewport);
		vkCmdSetScissor(commands, 0U, 1U, &scissor);

		/* The picture's own commands, the pictures inside it composed among them. */
		paint_gpu_commands_record(gpu, commands, &job->commands, extent);
		vkCmdEndRenderPass(commands);
		wb_stats_add(WB_STAT_GPU_LAYER_PASSES_COUNT, 1);
	}
}

/*
 * Records the composition of a job's picture over the drawing in a render pass
 * that is begun, of an extent: the picture's quad, cut by the parent's clip.
 * It leaves the pipeline, the sets, the buffer and the push constants those of
 * the composition, so the caller binds its own again.
 */
void
layer_record_composite(
	struct paint_gpu *gpu,
	VkCommandBuffer commands,
	size_t job_index,
	VkExtent2D extent)
{
	const struct paint_gpu_job *job;
	const struct paint_gpu_layer *layer;
	struct paint_gpu_layers *layers;
	VkDescriptorSet sets[2];
	VkBuffer buffers[1];
	VkDeviceSize offsets[1];
	VkRect2D scissor;
	uint32_t dynamic;
	float push[12];

	/* The picture and where it goes. */
	layers = gpu->layers;
	job = wb_vector_at(&gpu->jobs, job_index);
	layer = wb_vector_at(&layers->table, job->layer);

	/* The picture as it is, at full opacity: the target's size, mode 0 and the opacity, an empty tint and no functions. */
	memset(push, 0, sizeof(push));
	push[0] = (float)extent.width;
	push[1] = (float)extent.height;
	push[2] = 0.0f;
	push[3] = 1.0f;

	/* The picture's set and the uniform block's, with the block's first offset. */
	sets[0] = layer->set;
	sets[1] = layers->uniform_set;
	dynamic = 0U;
	buffers[0] = layers->vertex_buffer;
	offsets[0] = 0U;
	vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, layers->composite);
	vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, layers->layout, 0U, 2U, sets, 1U, &dynamic);
	vkCmdBindVertexBuffers(commands, 0U, 1U, buffers, offsets);
	vkCmdPushConstants(commands, layers->layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0U, sizeof(push), push);

	/* Cut by the parent's clip, in whole pixels as the CPU renderer cuts the picture of a group. */
	scissor.offset.x = job->scissor[0];
	scissor.offset.y = job->scissor[1];
	scissor.extent.width = (uint32_t)(job->scissor[2] - job->scissor[0]);
	scissor.extent.height = (uint32_t)(job->scissor[3] - job->scissor[1]);
	vkCmdSetScissor(commands, 0U, 1U, &scissor);
	vkCmdDraw(commands, 6U, 1U, (uint32_t)(job_index * 6U), 0U);

	/* The scissor is the whole drawing again for what follows. */
	scissor.offset.x = 0;
	scissor.offset.y = 0;
	scissor.extent = extent;
	vkCmdSetScissor(commands, 0U, 1U, &scissor);
}
