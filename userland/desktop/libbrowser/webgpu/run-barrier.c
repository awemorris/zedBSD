/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The barriers of a run: the uses a scope moved a resource between (usage.c)
 * as Vulkan's stages and accesses, and the zeros of the buffers never written.
 *
 * Reads that follow a resource's write join it with no barrier of their own
 * (usage.c), so a barrier before a read waits for, and makes visible to, every
 * read the resource can be put to.  A write that follows reads waits for all
 * the stages that could have read, and has nothing of theirs to make visible.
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

static int run_zero(struct webgpu_run *run, const struct webgpu_scope *scope);
static int run_scope_record(struct webgpu_run *run, const struct webgpu_scope *scope);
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
 * Records what a command's scope needs before it: zeros in each buffer never
 * written (but the one the command writes whole, run->overwritten), then the
 * barriers from each resource's last use, which the tracks move on from.
 * Returns 0, ENOMEM with the tracks as they were for the scope, or EIO.
 */
int
webgpu_run_enter(
	struct webgpu_run *run,
	struct webgpu_scope *scope)
{
	int error;

	/* The contents of a buffer are zero before its first use. */
	error = run_zero(run, scope);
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

/* Fills with zeros the buffers of a scope that were never written, after the barriers that asks. */
static int
run_zero(
	struct webgpu_run *run,
	const struct webgpu_scope *scope)
{
	VkCommandBuffer command;
	struct webgpu_object *resource;
	struct webgpu_run_buffer *kept;
	uint32_t index;
	uint32_t count;
	int error;

	/* The buffers that need zeros, as copy destinations. */
	webgpu_scope_clear(run->zero_scope);
	count = webgpu_scope_count(scope);
	for (index = 0; index < count; index++) {
		resource = webgpu_scope_resource(scope, index);
		if (resource->kind != WEBGPU_KIND_BUFFER || resource == run->overwritten)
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
	error = webgpu_run_record(run, &command);
	if (error != 0)
		return error;

	/* Each is filled whole, and is zero from now on. */
	for (index = 0; index < count; index++) {
		resource = webgpu_scope_resource(run->zero_scope, index);
		kept = resource->native;
		vkCmdFillBuffer(command, kept->buffer, 0U, VK_WHOLE_SIZE, 0U);
		kept->cleared = 1U;
	}

	/* Succeeded: the buffers start as zeros. */
	return 0;
}

/* Enters a scope and records its barriers, all in one. */
static int
run_scope_record(
	struct webgpu_run *run,
	const struct webgpu_scope *scope)
{
	VkCommandBuffer command;
	VkBufferMemoryBarrier item;
	struct webgpu_run_masks masks;
	const struct webgpu_barrier *barrier;
	const struct webgpu_object *resource;
	const struct webgpu_run_buffer *kept;
	VkPipelineStageFlags source;
	VkPipelineStageFlags destination;
	uint32_t count;
	size_t index;
	int error;

	/* The room for the barriers, one for each buffer, made before the tracks move on. */
	wb_vector_clear(&run->barriers);
	wb_vector_clear(&run->buffer_barriers);
	count = webgpu_scope_count(scope);
	error = wb_vector_reserve(&run->buffer_barriers, count);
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
	if (run->barriers.count == 0)
		return 0;

	/* Each buffer's barrier, with the stages of all of them together. */
	source = 0;
	destination = 0;
	memset(&item, 0, sizeof(item));
	item.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
	item.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	item.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	item.size = VK_WHOLE_SIZE;
	for (index = 0; index < run->barriers.count; index++) {
		barrier = wb_vector_at(&run->barriers, index);
		resource = barrier->resource;
		assert(resource->kind == WEBGPU_KIND_BUFFER);
		kept = resource->native;
		webgpu_run_barrier_masks(resource, barrier->before, barrier->after, &masks);
		source |= masks.source;
		destination |= masks.destination;
		item.srcAccessMask = masks.source_access;
		item.dstAccessMask = masks.destination_access;
		item.buffer = kept->buffer;
		error = wb_vector_push(&run->buffer_barriers, &item);
		assert(error == 0);
		UNUSED_PARAMETER(error);
	}

	/* One command for all of them. */
	vkCmdPipelineBarrier(command, source, destination, 0U, 0U, NULL, (uint32_t)run->buffer_barriers.count, run->buffer_barriers.items, 0U, NULL);

	/* Succeeded: the command waits for what it must. */
	return 0;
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
