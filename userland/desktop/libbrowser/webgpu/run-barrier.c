/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The barriers of a run: the uses a scope moved a resource between (usage.c)
 * as Vulkan's stages, accesses and layouts, and the zeros of the buffers and
 * textures never written.
 *
 * Reads that follow a resource's write join it with no barrier of their own
 * (usage.c), so a barrier before a read waits for, and makes visible to, every
 * read the resource can be put to.  A write that follows reads waits for all
 * the stages that could have read, and has nothing of theirs to make visible.
 *
 * An image with both depth and stencil moves both aspects together, to one
 * layout, so the run keeps the layout of each of its parts itself and leaves
 * out what usage.c lists of it.
 *
 * A texture's part is zeroed with all its aspects at its first use, and has
 * one bit for them; what writes only one aspect of a part without the bit
 * zeros the part first too.
 */

#include "webgpu/run-internal.h"

#include "webgpu/buffer.h"
#include "webgpu/texture-object.h"

#include <assert.h>
#include <errno.h>
#include <string.h>

/* The stages a shader's binding can be used in. */
#define RUN_SHADER_STAGES	(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT)

/* The stages a depth or stencil attachment is tested in. */
#define RUN_DEPTH_STAGES	(VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT)

/* What one use of WebGPU is in Vulkan. */
struct run_use {
	uint16_t use;
	VkPipelineStageFlags stages;
	VkAccessFlags access;
};

/* The uses, but for a depth or stencil texture's attachment; the table is constant. */
static const struct run_use run_uses[] = {
	{WEBGPU_USE_COPY_SRC, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT},
	{WEBGPU_USE_COPY_DST, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT},
	{WEBGPU_USE_INDEX, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, VK_ACCESS_INDEX_READ_BIT},
	{WEBGPU_USE_VERTEX, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT},
	{WEBGPU_USE_INDIRECT, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, VK_ACCESS_INDIRECT_COMMAND_READ_BIT},
	{WEBGPU_USE_UNIFORM, RUN_SHADER_STAGES, VK_ACCESS_UNIFORM_READ_BIT},
	{WEBGPU_USE_STORAGE_READ, RUN_SHADER_STAGES, VK_ACCESS_SHADER_READ_BIT},
	{WEBGPU_USE_SAMPLED, RUN_SHADER_STAGES, VK_ACCESS_SHADER_READ_BIT},
	{WEBGPU_USE_STORAGE, RUN_SHADER_STAGES, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT},
	{WEBGPU_USE_STORAGE_WRITE, RUN_SHADER_STAGES, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT},
	{WEBGPU_USE_STORAGE_BOTH, RUN_SHADER_STAGES, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT},
	{WEBGPU_USE_ATTACHMENT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT}
};

/* The uses a depth or stencil texture has otherwise; the table is constant. */
static const struct run_use run_depth_uses[] = {
	{WEBGPU_USE_DEPTH_READ, RUN_DEPTH_STAGES | RUN_SHADER_STAGES, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_SHADER_READ_BIT},
	{WEBGPU_USE_ATTACHMENT, RUN_DEPTH_STAGES, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT}
};

/* The read a usage of a buffer allows. */
struct run_buffer_read {
	uint32_t usage;
	uint16_t use;
};

/* The reads of a buffer's usages; the table is constant. */
static const struct run_buffer_read run_buffer_reads[] = {
	{WEBGPU_BUFFER_COPY_SRC, WEBGPU_USE_COPY_SRC},
	{WEBGPU_BUFFER_INDEX, WEBGPU_USE_INDEX},
	{WEBGPU_BUFFER_VERTEX, WEBGPU_USE_VERTEX},
	{WEBGPU_BUFFER_INDIRECT, WEBGPU_USE_INDIRECT},
	{WEBGPU_BUFFER_UNIFORM, WEBGPU_USE_UNIFORM},
	{WEBGPU_BUFFER_STORAGE, WEBGPU_USE_STORAGE_READ}
};

static int run_zero(struct webgpu_run *run, const struct webgpu_scope *scope, const struct webgpu_run_whole *whole);
static int run_zero_texture(struct webgpu_run *run, const struct webgpu_scope *scope, uint32_t index, const struct webgpu_run_whole *whole);
static int run_part_unwritten(const struct webgpu_scope *scope, uint32_t index, const struct webgpu_texture *texture, uint32_t level, uint32_t layer, const struct webgpu_run_whole *whole);
static uint32_t run_layers_unwritten(const struct webgpu_scope *scope, uint32_t index, const struct webgpu_texture *texture, uint32_t level, uint32_t from, const struct webgpu_run_whole *whole, uint32_t *first);
static int run_clear(struct webgpu_run *run, uint32_t index);
static int run_clear_layers(struct webgpu_run *run, const struct webgpu_texture *texture, uint32_t level, uint32_t first, uint32_t count);
static int run_clear_blocks(struct webgpu_run *run, const struct webgpu_texture *texture, uint32_t level, uint32_t first, uint32_t count);
static int run_scope_record(struct webgpu_run *run, const struct webgpu_scope *scope);
static size_t run_image_room(const struct webgpu_scope *scope);
static void run_buffer_barrier(struct webgpu_run *run, const struct webgpu_barrier *barrier, VkPipelineStageFlags *source, VkPipelineStageFlags *destination);
static void run_image_barrier(struct webgpu_run *run, const struct webgpu_barrier *barrier, VkPipelineStageFlags *source, VkPipelineStageFlags *destination);
static void run_dual_barriers(struct webgpu_run *run, const struct webgpu_scope *scope, uint32_t index, VkPipelineStageFlags *source, VkPipelineStageFlags *destination);
static void run_image_push(struct webgpu_run *run, VkImageMemoryBarrier *item, VkImage image);
static void run_layout_masks(VkImageLayout layout, VkPipelineStageFlags *stages, VkAccessFlags *writes, VkAccessFlags *all);
static int run_scope_add(struct webgpu_scope *scope, struct webgpu_buffer *buffer, uint16_t use);
static struct webgpu_track *run_track(void *resource);
static int run_depth_stencil(const struct webgpu_object *resource);
static void run_use_masks(const struct webgpu_object *resource, uint16_t uses, VkPipelineStageFlags *stages, VkAccessFlags *access);

/*
 * Empties run->scope for the uses of one command, making it, the scope of the
 * zeros and the lists of barriers at their first use.  0 or ENOMEM.
 */
int
webgpu_run_scope_begin(
	struct webgpu_run *run)
{
	int error;

	/* The scope of a command, with the lists its barriers go in. */
	if (run->scope == NULL) {
		error = webgpu_scope_create(&run->scope);
		if (error != 0)
			return error;
		wb_vector_init(&run->barriers, sizeof(struct webgpu_barrier));
		wb_vector_init(&run->buffer_barriers, sizeof(VkBufferMemoryBarrier));
		wb_vector_init(&run->image_barriers, sizeof(VkImageMemoryBarrier));
	}

	/* The scope of the zeros a command needs first. */
	if (run->zero_scope == NULL) {
		error = webgpu_scope_create(&run->zero_scope);
		if (error != 0)
			return error;
	}

	/* Succeeded: the scope is empty. */
	webgpu_scope_clear(run->scope);
	return 0;
}

/* Adds one use of a buffer to run->scope.  0, ENOMEM, or the scope's refusal. */
int
webgpu_run_use(
	struct webgpu_run *run,
	struct webgpu_buffer *buffer,
	uint16_t use)
{
	int error;

	/* A buffer is one part. */
	error = run_scope_add(run->scope, buffer, use);
	if (error != 0)
		return error;

	/* Succeeded: the scope has the use. */
	return 0;
}

/*
 * Adds one use of some layers of a level of a texture, in the WEBGPU_ASPECT
 * bits given, to run->scope.  0 or ENOMEM.
 */
int
webgpu_run_use_texture(
	struct webgpu_run *run,
	struct webgpu_texture *texture,
	uint32_t level,
	uint32_t base_layer,
	uint32_t layers,
	uint32_t aspects,
	uint16_t use)
{
	struct webgpu_range range;
	struct webgpu_conflict conflict;
	int error;

	/* The box of parts: with two aspects the track keeps depth first, stencil second. */
	memset(&range, 0, sizeof(range));
	range.base_level = level;
	range.levels = 1U;
	range.base_layer = base_layer;
	range.layers = layers;
	range.aspects = 1U;
	if (texture->track.shape.aspects == 2U) {
		range.aspects = 0U;
		if ((aspects & WEBGPU_ASPECT_DEPTH) != 0U)
			range.aspects |= 1U;
		if ((aspects & WEBGPU_ASPECT_STENCIL) != 0U)
			range.aspects |= 2U;
	}

	/* The device layer refused what could not be together. */
	error = webgpu_scope_add(run->scope, texture, &texture->track.shape, &range, use, &conflict);
	assert(error == 0 || error == ENOMEM);
	if (error != 0)
		return error;

	/* Succeeded: the scope has the use. */
	return 0;
}

/* Marks the parts a recorded command wrote all of as written. */
void
webgpu_run_written(
	const struct webgpu_run_whole *whole)
{
	struct webgpu_texture *texture;
	uint32_t level;
	uint32_t layer;
	uint32_t bit;

	/* Nothing was written whole. */
	if (whole == NULL)
		return;

	/* One bit a level and layer. */
	texture = (struct webgpu_texture *)whole->resource;
	for (level = whole->range.base_level; level < whole->range.base_level + whole->range.levels; level++) {
		for (layer = whole->range.base_layer; layer < whole->range.base_layer + whole->range.layers; layer++) {
			bit = level * texture->track.shape.layers + layer;
			texture->cleared[bit / 8U] |= (uint8_t)(1U << (bit % 8U));
		}
	}
}

/*
 * Records what a command's scope needs before it: zeros in each buffer never
 * written (but the one the command writes whole, run->overwritten) and in each
 * texture part never written (but the parts in whole, which the command
 * writes all of; NULL for none), then the barriers from each resource's last
 * use, which the tracks move on from.
 * Returns 0, ENOMEM with the tracks as they were for the scope, or EIO.
 */
int
webgpu_run_enter(
	struct webgpu_run *run,
	struct webgpu_scope *scope,
	const struct webgpu_run_whole *whole)
{
	int error;

	/* The contents of a buffer are zero before its first use. */
	error = run_zero(run, scope, whole);
	if (error != 0)
		return error;

	/* The barriers of the command itself. */
	error = run_scope_record(run, scope);
	if (error != 0)
		return error;

	/* Succeeded: the command may be recorded. */
	return 0;
}

/* Gives the stages and accesses of every read a resource can be put to. */
void
webgpu_run_reads(
	const struct webgpu_object *resource,
	VkPipelineStageFlags *stages,
	VkAccessFlags *access)
{
	const struct webgpu_buffer *buffer;
	uint16_t uses;
	size_t index;
	int depth;

	*stages = 0;
	*access = 0;

	/* A buffer's usage says what it can be read as. */
	if (resource->kind == WEBGPU_KIND_BUFFER) {
		buffer = (const struct webgpu_buffer *)resource;
		uses = 0;
		for (index = 0; index < sizeof(run_buffer_reads) / sizeof(run_buffer_reads[0]); index++) {
			if ((buffer->usage & run_buffer_reads[index].usage) != 0U)
				uses |= run_buffer_reads[index].use;
		}
		run_use_masks(resource, uses, stages, access);
		return;
	}

	/* A texture can be copied out, sampled or read as storage. */
	uses = WEBGPU_USE_COPY_SRC | WEBGPU_USE_SAMPLED | WEBGPU_USE_STORAGE_READ;
	run_use_masks(resource, uses, stages, access);

	/* A depth or stencil one can be tested against too. */
	depth = run_depth_stencil(resource);
	if (depth != 0) {
		*stages |= RUN_DEPTH_STAGES;
		*access |= VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
	}
}

/*
 * Gives what a change of a resource's use from before to after makes wait and
 * for what.  A part with no use before waits for nothing.
 */
void
webgpu_run_barrier_masks(
	const struct webgpu_object *resource,
	uint16_t before,
	uint16_t after,
	struct webgpu_run_masks *masks)
{
	VkAccessFlags unused;

	memset(masks, 0, sizeof(*masks));

	/* What is waited for: reads leave nothing to make visible to a write. */
	if (before == WEBGPU_USE_NONE) {
		masks->source = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
	} else if ((before & WEBGPU_USE_WRITES) == 0U) {
		webgpu_run_reads(resource, &masks->source, &unused);
	} else {
		run_use_masks(resource, before, &masks->source, &masks->source_access);
	}

	/* What waits: reads that follow without a barrier are served as well. */
	if ((after & WEBGPU_USE_WRITES) == 0U) {
		webgpu_run_reads(resource, &masks->destination, &masks->destination_access);
	} else {
		run_use_masks(resource, after, &masks->destination, &masks->destination_access);
	}
}

/* Fills with zeros the resources of a scope that were never written, after the barriers that asks. */
static int
run_zero(
	struct webgpu_run *run,
	const struct webgpu_scope *scope,
	const struct webgpu_run_whole *whole)
{
	VkCommandBuffer command;
	struct webgpu_object *resource;
	struct webgpu_run_buffer *kept;
	uint32_t index;
	uint32_t count;
	int error;

	/* The buffers and texture parts that need zeros, as copy destinations. */
	webgpu_scope_clear(run->zero_scope);
	count = webgpu_scope_count(scope);
	for (index = 0; index < count; index++) {
		resource = webgpu_scope_resource(scope, index);
		if (resource->kind == WEBGPU_KIND_TEXTURE) {
			error = run_zero_texture(run, scope, index, whole);
			if (error != 0)
				return error;
			continue;
		}
		if (resource == run->overwritten)
			continue;

		kept = resource->native;
		if (kept->cleared != 0U)
			continue;

		error = run_scope_add(run->zero_scope, (struct webgpu_buffer *)resource, WEBGPU_USE_COPY_DST);
		if (error != 0)
			return error;
	}

	/* Nothing to fill. */
	count = webgpu_scope_count(run->zero_scope);
	if (count == 0)
		return 0;

	/* What they were used for before is waited for. */
	error = run_scope_record(run, run->zero_scope);
	if (error != 0)
		return error;

	/* Each is filled, and is zero from now on; a fill of a texture may send the batch. */
	for (index = 0; index < count; index++) {
		resource = webgpu_scope_resource(run->zero_scope, index);
		if (resource->kind == WEBGPU_KIND_TEXTURE) {
			error = run_clear(run, index);
			if (error != 0)
				return error;
			continue;
		}

		error = webgpu_run_record(run, &command);
		if (error != 0)
			return error;
		kept = resource->native;
		vkCmdFillBuffer(command, kept->buffer, 0U, VK_WHOLE_SIZE, 0U);
		kept->cleared = 1U;
	}

	/* Succeeded: the resources start as zeros. */
	return 0;
}

/* Adds the parts of a texture of a scope that were never written to the scope of the zeros. */
static int
run_zero_texture(
	struct webgpu_run *run,
	const struct webgpu_scope *scope,
	uint32_t index,
	const struct webgpu_run_whole *whole)
{
	struct webgpu_texture *texture;
	struct webgpu_range range;
	struct webgpu_conflict conflict;
	uint32_t level;
	uint32_t layer;
	uint32_t first;
	uint32_t count;
	int error;

	/* Each run of layers of a level that needs them, with every aspect. */
	texture = webgpu_scope_resource(scope, index);
	for (level = 0U; level < texture->track.shape.levels; level++) {
		layer = 0U;
		for (;;) {
			count = run_layers_unwritten(scope, index, texture, level, layer, whole, &first);
			if (count == 0U)
				break;

			memset(&range, 0, sizeof(range));
			range.base_level = level;
			range.levels = 1U;
			range.base_layer = first;
			range.layers = count;
			range.aspects = (1U << texture->track.shape.aspects) - 1U;
			error = webgpu_scope_add(run->zero_scope, texture, &texture->track.shape, &range, WEBGPU_USE_COPY_DST, &conflict);
			if (error != 0)
				return error;
			layer = first + count;
		}
	}

	/* Succeeded: the zeros' scope has them. */
	return 0;
}

/* Tells whether a scope uses a part of a texture that was never written. */
static int
run_part_unwritten(
	const struct webgpu_scope *scope,
	uint32_t index,
	const struct webgpu_texture *texture,
	uint32_t level,
	uint32_t layer,
	const struct webgpu_run_whole *whole)
{
	const struct webgpu_range *range;
	uint32_t bit;
	uint32_t aspect;
	uint16_t use;

	/* Written before. */
	bit = level * texture->track.shape.layers + layer;
	if ((texture->cleared[bit / 8U] & (1U << (bit % 8U))) != 0U)
		return 0;

	/* A part the command writes all of needs none. */
	if (whole != NULL && whole->resource == &texture->object) {
		range = &whole->range;
		if (level >= range->base_level && level - range->base_level < range->levels &&
		    layer >= range->base_layer && layer - range->base_layer < range->layers)
			return 0;
	}

	/* Used in any aspect. */
	for (aspect = 0U; aspect < texture->track.shape.aspects; aspect++) {
		use = webgpu_scope_use(scope, index, level, layer, aspect);
		if (use != WEBGPU_USE_NONE)
			return 1;
	}

	/* Not used. */
	return 0;
}

/* Finds the next run of layers of a level, from a layer on, that need zeros: its length, 0 for none. */
static uint32_t
run_layers_unwritten(
	const struct webgpu_scope *scope,
	uint32_t index,
	const struct webgpu_texture *texture,
	uint32_t level,
	uint32_t from,
	const struct webgpu_run_whole *whole,
	uint32_t *first)
{
	uint32_t layer;
	int unwritten;

	/* The first that needs them. */
	for (layer = from; layer < texture->track.shape.layers; layer++) {
		unwritten = run_part_unwritten(scope, index, texture, level, layer, whole);
		if (unwritten != 0)
			break;
	}
	*first = layer;

	/* As far as they need them. */
	for (; layer < texture->track.shape.layers; layer++) {
		unwritten = run_part_unwritten(scope, index, texture, level, layer, whole);
		if (unwritten == 0)
			break;
	}

	/* The length of the run. */
	return layer - *first;
}

/* Zeros the parts of a texture of the zeros' scope and marks them written. */
static int
run_clear(
	struct webgpu_run *run,
	uint32_t index)
{
	struct webgpu_texture *texture;
	uint32_t level;
	uint32_t layer;
	uint32_t first;
	uint32_t count;
	uint32_t bit;
	int error;

	/* Each run of layers of a level. */
	texture = webgpu_scope_resource(run->zero_scope, index);
	for (level = 0U; level < texture->track.shape.levels; level++) {
		layer = 0U;
		for (;;) {
			count = run_layers_unwritten(run->zero_scope, index, texture, level, layer, NULL, &first);
			if (count == 0U)
				break;

			error = run_clear_layers(run, texture, level, first, count);
			if (error != 0)
				return error;
			for (layer = first; layer < first + count; layer++) {
				bit = level * texture->track.shape.layers + layer;
				texture->cleared[bit / 8U] |= (uint8_t)(1U << (bit % 8U));
			}
		}
	}

	/* Succeeded: they start as zeros. */
	return 0;
}

/* Records the zeros of some layers of a level of a texture, which is a copy destination. */
static int
run_clear_layers(
	struct webgpu_run *run,
	const struct webgpu_texture *texture,
	uint32_t level,
	uint32_t first,
	uint32_t count)
{
	const struct webgpu_format_info *info;
	const struct webgpu_run_texture *native;
	VkImageSubresourceRange range;
	VkClearColorValue color;
	VkClearDepthStencilValue depth;
	VkCommandBuffer command;
	int error;

	/* A compressed image cannot be cleared, so blocks of zeros are copied into it. */
	info = webgpu_format_info(texture->shape.format);
	if (info->block_width > 1U) {
		error = run_clear_blocks(run, texture, level, first, count);
		return error;
	}

	/* The rest are cleared, color or depth and stencil. */
	error = webgpu_run_record(run, &command);
	if (error != 0)
		return error;
	run->zero_clears++;
	native = texture->object.native;
	memset(&range, 0, sizeof(range));
	range.aspectMask = native->aspects;
	range.baseMipLevel = level;
	range.levelCount = 1U;
	range.baseArrayLayer = first;
	range.layerCount = count;
	if (native->aspects == VK_IMAGE_ASPECT_COLOR_BIT) {
		memset(&color, 0, sizeof(color));
		vkCmdClearColorImage(command, native->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1U, &range);
	} else {
		memset(&depth, 0, sizeof(depth));
		vkCmdClearDepthStencilImage(command, native->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &depth, 1U, &range);
	}

	/* Succeeded: the layers are zero. */
	return 0;
}

/* Copies blocks of zeros into some layers of a level of a compressed texture. */
static int
run_clear_blocks(
	struct webgpu_run *run,
	const struct webgpu_texture *texture,
	uint32_t level,
	uint32_t first,
	uint32_t count)
{
	const struct webgpu_format_info *info;
	const struct webgpu_run_texture *native;
	struct webgpu_extent size;
	struct webgpu_staging place;
	VkBufferImageCopy region;
	VkCommandBuffer command;
	VkDeviceSize bytes;
	uint32_t depth;
	uint32_t layer;
	int error;

	/* The blocks of one layer of the level, or of a 3d level's whole depth. */
	info = webgpu_format_info(texture->shape.format);
	webgpu_level_size(&texture->shape, level, 0, &size);
	depth = 1U;
	if (texture->shape.dimension == WEBGPU_DIMENSION_3D)
		depth = size.layers;
	bytes = (VkDeviceSize)((size.width + info->block_width - 1U) / info->block_width);
	bytes *= (size.height + info->block_height - 1U) / info->block_height;
	bytes *= (VkDeviceSize)depth * info->block_bytes;

	/* One place of zeros, which every layer copies; asking for it may send the batch. */
	error = webgpu_run_staging(run, bytes, 16U, &place);
	if (error != 0)
		return error;
	memset(place.mapped, 0, (size_t)bytes);
	error = webgpu_run_record(run, &command);
	if (error != 0)
		return error;

	/* Each layer in turn. */
	run->zero_clears++;
	native = texture->object.native;
	memset(&region, 0, sizeof(region));
	region.bufferOffset = place.offset;
	region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	region.imageSubresource.mipLevel = level;
	region.imageSubresource.layerCount = 1U;
	region.imageExtent.width = size.width;
	region.imageExtent.height = size.height;
	region.imageExtent.depth = depth;
	for (layer = first; layer < first + count; layer++) {
		region.imageSubresource.baseArrayLayer = layer;
		vkCmdCopyBufferToImage(command, place.buffer, native->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1U, &region);
	}

	/* Succeeded: the layers are zero. */
	return 0;
}

/* Enters a scope and records its barriers, all in one. */
static int
run_scope_record(
	struct webgpu_run *run,
	const struct webgpu_scope *scope)
{
	VkCommandBuffer command;
	const struct webgpu_barrier *barrier;
	const struct webgpu_object *resource;
	const struct webgpu_texture *texture;
	const struct webgpu_run_texture *native;
	VkPipelineStageFlags source;
	VkPipelineStageFlags destination;
	uint32_t count;
	uint32_t object;
	size_t room;
	size_t index;
	int error;

	/* The room for the barriers, made before the tracks move on. */
	wb_vector_clear(&run->barriers);
	wb_vector_clear(&run->buffer_barriers);
	wb_vector_clear(&run->image_barriers);
	count = webgpu_scope_count(scope);
	error = wb_vector_reserve(&run->buffer_barriers, count);
	if (error != 0)
		return error;
	room = run_image_room(scope);
	error = wb_vector_reserve(&run->image_barriers, room);
	if (error != 0)
		return error;

	/* The batch that records them. */
	error = webgpu_run_record(run, &command);
	if (error != 0)
		return error;

	/* The tracks move on and give the barriers; a failure leaves them as they were. */
	error = webgpu_scope_enter(scope, run_track, &run->barriers);
	if (error != 0)
		return error;

	/* Each buffer's and image's barrier, with the stages of all of them together. */
	source = 0;
	destination = 0;
	for (index = 0; index < run->barriers.count; index++) {
		barrier = wb_vector_at(&run->barriers, index);
		resource = barrier->resource;
		if (resource->kind == WEBGPU_KIND_BUFFER)
			run_buffer_barrier(run, barrier, &source, &destination);
		else
			run_image_barrier(run, barrier, &source, &destination);
	}

	/* The images of depth and stencil, by the layouts the run keeps. */
	for (object = 0U; object < count; object++) {
		resource = webgpu_scope_resource(scope, object);
		if (resource->kind != WEBGPU_KIND_TEXTURE)
			continue;
		texture = (const struct webgpu_texture *)resource;
		native = texture->object.native;
		if (native->parts != NULL)
			run_dual_barriers(run, scope, object, &source, &destination);
	}
	if (run->buffer_barriers.count == 0 && run->image_barriers.count == 0)
		return 0;

	/* One command for all of them. */
	vkCmdPipelineBarrier(command, source, destination, 0U, 0U, NULL, (uint32_t)run->buffer_barriers.count, run->buffer_barriers.items,
			     (uint32_t)run->image_barriers.count, run->image_barriers.items);

	/* Succeeded: the command waits for what it must. */
	return 0;
}

/* The most image barriers a scope can ask for: one for each part of its textures. */
static size_t
run_image_room(
	const struct webgpu_scope *scope)
{
	const struct webgpu_object *resource;
	const struct webgpu_texture *texture;
	uint32_t count;
	uint32_t index;
	size_t room;

	/* Each texture's parts. */
	room = 0U;
	count = webgpu_scope_count(scope);
	for (index = 0U; index < count; index++) {
		resource = webgpu_scope_resource(scope, index);
		if (resource->kind != WEBGPU_KIND_TEXTURE)
			continue;
		texture = (const struct webgpu_texture *)resource;
		room += (size_t)texture->track.shape.levels * texture->track.shape.layers * texture->track.shape.aspects;
	}

	/* The most there can be. */
	return room;
}

/* Adds one buffer's barrier and its stages. */
static void
run_buffer_barrier(
	struct webgpu_run *run,
	const struct webgpu_barrier *barrier,
	VkPipelineStageFlags *source,
	VkPipelineStageFlags *destination)
{
	VkBufferMemoryBarrier item;
	struct webgpu_run_masks masks;
	const struct webgpu_object *resource;
	const struct webgpu_run_buffer *kept;
	int error;

	/* The whole buffer. */
	resource = barrier->resource;
	kept = resource->native;
	webgpu_run_barrier_masks(resource, barrier->before, barrier->after, &masks);
	*source |= masks.source;
	*destination |= masks.destination;
	memset(&item, 0, sizeof(item));
	item.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
	item.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	item.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	item.size = VK_WHOLE_SIZE;
	item.srcAccessMask = masks.source_access;
	item.dstAccessMask = masks.destination_access;
	item.buffer = kept->buffer;

	/* The room was made before. */
	error = wb_vector_push(&run->buffer_barriers, &item);
	assert(error == 0);
	UNUSED_PARAMETER(error);
}

/* Adds one texture's barrier, its change of layout and its stages; a depth and stencil image's are made apart. */
static void
run_image_barrier(
	struct webgpu_run *run,
	const struct webgpu_barrier *barrier,
	VkPipelineStageFlags *source,
	VkPipelineStageFlags *destination)
{
	const struct webgpu_texture *texture;
	const struct webgpu_run_texture *native;
	struct webgpu_run_masks masks;
	VkImageMemoryBarrier item;

	/* The images of depth and stencil have their own. */
	texture = barrier->resource;
	native = texture->object.native;
	assert(native != NULL);
	if (native->parts != NULL)
		return;

	/* The box of parts, from the layout of one use to that of the next. */
	webgpu_run_barrier_masks(&texture->object, barrier->before, barrier->after, &masks);
	*source |= masks.source;
	*destination |= masks.destination;
	memset(&item, 0, sizeof(item));
	item.srcAccessMask = masks.source_access;
	item.dstAccessMask = masks.destination_access;
	item.oldLayout = run_texture_layout(texture, barrier->before);
	item.newLayout = run_texture_layout(texture, barrier->after);
	item.subresourceRange.aspectMask = native->aspects;
	item.subresourceRange.baseMipLevel = barrier->range.base_level;
	item.subresourceRange.levelCount = barrier->range.levels;
	item.subresourceRange.baseArrayLayer = barrier->range.base_layer;
	item.subresourceRange.layerCount = barrier->range.layers;
	run_image_push(run, &item, native->image);
}

/*
 * Adds the barriers of an image of depth and stencil: for each part the scope
 * uses, one layout for both aspects, GENERAL when their uses ask for two.
 */
static void
run_dual_barriers(
	struct webgpu_run *run,
	const struct webgpu_scope *scope,
	uint32_t index,
	VkPipelineStageFlags *source,
	VkPipelineStageFlags *destination)
{
	const struct webgpu_texture *texture;
	const struct webgpu_run_texture *native;
	struct webgpu_run_part *part;
	VkImageMemoryBarrier item;
	VkPipelineStageFlags stages;
	VkAccessFlags writes;
	VkAccessFlags all;
	VkImageLayout layout;
	VkImageLayout wanted;
	uint32_t level;
	uint32_t layer;
	uint32_t aspect;
	uint16_t use;
	uint16_t written;

	/* Each part of the image. */
	texture = webgpu_scope_resource(scope, index);
	native = texture->object.native;
	for (level = 0U; level < texture->track.shape.levels; level++) {
		for (layer = 0U; layer < texture->track.shape.layers; layer++) {
			/* The layout the scope's uses of its aspects ask for. */
			layout = VK_IMAGE_LAYOUT_UNDEFINED;
			written = 0U;
			for (aspect = 0U; aspect < texture->track.shape.aspects; aspect++) {
				use = webgpu_scope_use(scope, index, level, layer, aspect);
				if (use == WEBGPU_USE_NONE)
					continue;
				wanted = run_texture_layout(texture, use);
				if (layout != VK_IMAGE_LAYOUT_UNDEFINED && wanted != layout)
					wanted = VK_IMAGE_LAYOUT_GENERAL;
				layout = wanted;
				written |= use & WEBGPU_USE_WRITES;
			}
			if (layout == VK_IMAGE_LAYOUT_UNDEFINED)
				continue;

			/* Reads after reads in the same layout wait for nothing. */
			part = &native->parts[level * texture->track.shape.layers + layer];
			if (part->layout == layout && part->written == 0U && written == 0U)
				continue;

			/* Waits for all the old layout allows, before all the new one does. */
			memset(&item, 0, sizeof(item));
			run_layout_masks(part->layout, &stages, &writes, &all);
			*source |= stages;
			item.srcAccessMask = writes;
			run_layout_masks(layout, &stages, &writes, &all);
			*destination |= stages;
			item.dstAccessMask = all;
			item.oldLayout = part->layout;
			item.newLayout = layout;
			item.subresourceRange.aspectMask = native->aspects;
			item.subresourceRange.baseMipLevel = level;
			item.subresourceRange.levelCount = 1U;
			item.subresourceRange.baseArrayLayer = layer;
			item.subresourceRange.layerCount = 1U;
			run_image_push(run, &item, native->image);
			part->layout = layout;
			part->written = (uint8_t)(written != 0U);
		}
	}
}

/* Puts an image barrier on the list; the room was made before. */
static void
run_image_push(
	struct webgpu_run *run,
	VkImageMemoryBarrier *item,
	VkImage image)
{
	int error;

	item->sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	item->srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	item->dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	item->image = image;
	error = wb_vector_push(&run->image_barriers, item);
	assert(error == 0);
	UNUSED_PARAMETER(error);
}

/* Gives the stages a depth and stencil image in a layout is used in, and its writes and all its accesses. */
static void
run_layout_masks(
	VkImageLayout layout,
	VkPipelineStageFlags *stages,
	VkAccessFlags *writes,
	VkAccessFlags *all)
{
	*writes = 0U;
	*all = 0U;

	/* By the layout; an image not yet used waits for nothing. */
	switch (layout) {
	case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
		*stages = VK_PIPELINE_STAGE_TRANSFER_BIT;
		*all = VK_ACCESS_TRANSFER_READ_BIT;
		break;
	case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
		*stages = VK_PIPELINE_STAGE_TRANSFER_BIT;
		*writes = VK_ACCESS_TRANSFER_WRITE_BIT;
		*all = VK_ACCESS_TRANSFER_WRITE_BIT;
		break;
	case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
		*stages = RUN_DEPTH_STAGES;
		*writes = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
		*all = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
		break;
	case VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL:
		*stages = RUN_DEPTH_STAGES | RUN_SHADER_STAGES;
		*all = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
		break;
	case VK_IMAGE_LAYOUT_GENERAL:
		*stages = RUN_DEPTH_STAGES | RUN_SHADER_STAGES | VK_PIPELINE_STAGE_TRANSFER_BIT;
		*writes = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
		*all = *writes | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
		break;
	default:
		*stages = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
		break;
	}
}

/* Adds one use of a buffer to a scope. */
static int
run_scope_add(
	struct webgpu_scope *scope,
	struct webgpu_buffer *buffer,
	uint16_t use)
{
	struct webgpu_range range;
	struct webgpu_conflict conflict;
	int error;

	/* A buffer is one level, one layer and one aspect. */
	memset(&range, 0, sizeof(range));
	range.levels = 1U;
	range.layers = 1U;
	range.aspects = 1U;
	error = webgpu_scope_add(scope, buffer, &buffer->track.shape, &range, use, &conflict);
	if (error != 0)
		return error;

	/* Succeeded: the scope has the use. */
	return 0;
}

/* The record of how a resource was last used. */
static struct webgpu_track *
run_track(
	void *resource)
{
	struct webgpu_object *object;

	/* A scope holds buffers, and textures by their own objects. */
	object = resource;
	if (object->kind == WEBGPU_KIND_BUFFER)
		return &((struct webgpu_buffer *)object)->track;

	/* A texture's. */
	return &((struct webgpu_texture *)object)->track;
}

/* Tells whether a resource is a texture of a depth or stencil format. */
static int
run_depth_stencil(
	const struct webgpu_object *resource)
{
	const struct webgpu_texture *texture;
	const struct webgpu_format_info *info;

	/* Only a texture has a format. */
	if (resource->kind != WEBGPU_KIND_TEXTURE)
		return 0;

	/* A format with no color bytes is a depth or stencil one. */
	texture = (const struct webgpu_texture *)resource;
	info = webgpu_format_info(texture->shape.format);
	if (info->block_bytes == 0U)
		return 1;

	/* A color format. */
	return 0;
}

/* Adds the stages and accesses of a set of a resource's uses. */
static void
run_use_masks(
	const struct webgpu_object *resource,
	uint16_t uses,
	VkPipelineStageFlags *stages,
	VkAccessFlags *access)
{
	const struct run_use *use;
	size_t index;
	int depth;

	/* A depth or stencil texture's own uses come first, and leave no color ones. */
	depth = run_depth_stencil(resource);
	if (depth != 0) {
		for (index = 0; index < sizeof(run_depth_uses) / sizeof(run_depth_uses[0]); index++) {
			use = &run_depth_uses[index];
			if ((uses & use->use) == 0U)
				continue;

			*stages |= use->stages;
			*access |= use->access;
			uses = (uint16_t)(uses & ~use->use);
		}
	}

	/* The rest, one by one. */
	for (index = 0; index < sizeof(run_uses) / sizeof(run_uses[0]); index++) {
		use = &run_uses[index];
		if ((uses & use->use) == 0U)
			continue;

		*stages |= use->stages;
		*access |= use->access;
	}
}
