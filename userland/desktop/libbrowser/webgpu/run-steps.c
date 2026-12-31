/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The queue's submit on a run: the commands of the command buffers, one by one,
 * recorded into the batch and sent.  Each command's barriers come from its own
 * usage scope (run-barrier.c).
 *
 * A dispatch leaves bound what the next one needs, so that only what changed
 * is bound again; a new batch has nothing bound.  A batch of many dispatches
 * is sent early, which only takes a later number.
 *
 * A failure stops at the command that failed: what was recorded before it is
 * sent in its order, and the rest is not run.
 */

#include "webgpu/run-internal.h"

#include "webgpu/buffer.h"
#include "webgpu/encoder.h"
#include "webgpu/group.h"
#include "webgpu/pipeline.h"

#include <assert.h>
#include <errno.h>
#include <string.h>

/* The most dispatches of one batch, which bounds what the GPU is given at once. */
#define RUN_DISPATCHES_MOST	4096U

/* The most dynamic offsets of one set: more than the limits of a pipeline layout allow. */
#define RUN_OFFSETS_MOST	16U

/* What the dispatches of one submit have bound in the batch being recorded. */
struct run_bound {
	uint64_t batch;			/* the batch the rest is of; 0 for none */
	VkPipeline pipeline;
	uint64_t form;			/* the shape whose layout the sets are bound with */
	VkDescriptorSet sets[WEBGPU_FORM_SETS];
	uint32_t offsets[WEBGPU_FORM_SETS][RUN_OFFSETS_MOST];
	uint32_t counts[WEBGPU_FORM_SETS];
	uint32_t dispatches;		/* recorded in the batch */
};

static int run_step(struct webgpu_run *run, struct run_bound *bound, const struct webgpu_steps *steps, const struct webgpu_step *step);
static int run_dispatch(struct webgpu_run *run, struct run_bound *bound, const struct webgpu_steps *steps, const struct webgpu_step *step);
static int run_dispatch_uses(struct webgpu_run *run, const struct webgpu_step *step);
static void run_bind(VkCommandBuffer command, struct run_bound *bound, const struct webgpu_form *form, const struct webgpu_steps *steps, const struct webgpu_step *step, const VkDescriptorSet *sets);
static int run_copy(struct webgpu_run *run, const struct webgpu_step *step);
static int run_clear(struct webgpu_run *run, const struct webgpu_step *step);
static int run_copy_uses(struct webgpu_run *run, struct webgpu_buffer *source, struct webgpu_buffer *target);

/*
 * Records the commands of command buffers the device layer passed and sends the
 * batch.  Returns 0, ENOMEM, ENOTSUP or EIO.
 */
int
webgpu_run_submit(
	void *native,
	struct webgpu_commands *const *commands,
	uint32_t count)
{
	struct webgpu_run *run;
	struct run_bound bound;
	const struct webgpu_steps *steps;
	const struct webgpu_step *step;
	uint32_t index;
	size_t at;
	int error;
	int sent;

	/* A lost run records nothing. */
	run = native;
	if (run->lost)
		return EIO;

	/* Each command of each command buffer, until one fails. */
	memset(&bound, 0, sizeof(bound));
	error = 0;
	for (index = 0; index < count && error == 0; index++) {
		steps = &commands[index]->steps;
		for (at = 0; at < steps->steps.count && error == 0; at++) {
			step = wb_vector_at(&steps->steps, at);
			error = run_step(run, &bound, steps, step);
		}
	}

	/* A lost device sends nothing more. */
	if (error == EIO)
		return EIO;

	/* What was recorded runs, in its order. */
	sent = webgpu_run_send(run);
	if (sent != 0)
		return sent;

	/* The command that failed is told after what runs is sent. */
	if (error != 0)
		return error;

	/* Succeeded: the commands are on their way. */
	return 0;
}

/* Records one command. */
static int
run_step(
	struct webgpu_run *run,
	struct run_bound *bound,
	const struct webgpu_steps *steps,
	const struct webgpu_step *step)
{
	int error;

	/* By the kind of the command. */
	switch (step->kind) {
	case WEBGPU_STEP_DISPATCH:
		error = run_dispatch(run, bound, steps, step);
		break;
	case WEBGPU_STEP_COPY_BUFFER:
		error = run_copy(run, step);
		break;
	case WEBGPU_STEP_CLEAR_BUFFER:
		error = run_clear(run, step);
		break;
	case WEBGPU_STEP_COPY_BUFFER_TEXTURE:
		error = webgpu_run_copy_buffer_texture(run, step);
		break;
	case WEBGPU_STEP_COPY_TEXTURE_BUFFER:
		error = webgpu_run_copy_texture_buffer(run, step);
		break;
	case WEBGPU_STEP_COPY_TEXTURE:
		error = webgpu_run_copy_textures(run, step);
		break;
	default:
		error = ENOTSUP;
		break;
	}

	/* The errno value of the command. */
	return error;
}

/* Records one dispatch: its sets, its barriers, what is not bound yet, and the grid. */
static int
run_dispatch(
	struct webgpu_run *run,
	struct run_bound *bound,
	const struct webgpu_steps *steps,
	const struct webgpu_step *step)
{
	const struct webgpu_compute_pipeline *pipeline;
	struct webgpu_form *form;
	VkDescriptorSet sets[WEBGPU_FORM_SETS];
	VkCommandBuffer command;
	VkPipeline vulkan;
	uint32_t set;
	int error;

	/* The counts from a buffer are not read yet. */
	if (step->u.dispatch.indirect != NULL)
		return ENOTSUP;

	/*
	 * A batch that holds many dispatches is sent, and this one starts the
	 * next.  A set taken within a dispatch is used in the batch it was
	 * taken in, so the send comes before the first set is taken.
	 */
	if (bound->batch == run->recording && bound->dispatches >= RUN_DISPATCHES_MOST) {
		error = webgpu_run_send(run);
		if (error != 0)
			return error;
	}

	/* What the dispatch uses, in one scope. */
	error = run_dispatch_uses(run, step);
	if (error != 0)
		return error;

	/* The descriptor sets, made before the barriers since making one can fail. */
	pipeline = step->u.dispatch.pipeline;
	form = pipeline->form;
	for (set = 0; set < WEBGPU_FORM_SETS; set++) {
		error = webgpu_run_set(run, form, set, step->u.dispatch.groups, &sets[set]);
		if (error != 0)
			return error;
	}

	/* The zeros and barriers, then the batch they are in, which may be new. */
	error = webgpu_run_enter(run, run->scope, NULL);
	if (error != 0)
		return error;
	error = webgpu_run_record(run, &command);
	if (error != 0)
		return error;
	if (bound->batch != run->recording) {
		memset(bound, 0, sizeof(*bound));
		bound->batch = run->recording;
	}

	/* The pipeline, when it is not the one bound. */
	vulkan = webgpu_run_pipeline_of(&pipeline->object);
	if (bound->pipeline != vulkan) {
		vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, vulkan);
		bound->pipeline = vulkan;
	}

	/* The sets and offsets, then the grid. */
	run_bind(command, bound, form, steps, step, sets);
	vkCmdDispatch(command, step->u.dispatch.count[0], step->u.dispatch.count[1], step->u.dispatch.count[2]);
	bound->dispatches++;

	/* Succeeded: the dispatch is recorded. */
	return 0;
}

/* Fills run->scope with what the groups of a dispatch use. */
static int
run_dispatch_uses(
	struct webgpu_run *run,
	const struct webgpu_step *step)
{
	const struct webgpu_pipeline_layout *layout;
	struct webgpu_conflict conflict;
	uint32_t index;
	int error;

	/* An empty scope. */
	error = webgpu_run_scope_begin(run);
	if (error != 0)
		return error;

	/* Every binding of the groups the pipeline's layout has; the device layer found them fit together. */
	layout = step->u.dispatch.pipeline->layout;
	for (index = 0; index < layout->count; index++) {
		if (layout->groups[index] == NULL)
			continue;
		error = webgpu_group_uses(step->u.dispatch.groups[index], run->scope, &conflict);
		assert(error == 0 || error == ENOMEM);
		if (error != 0)
			return error;
	}

	/* Succeeded: the scope has every use. */
	return 0;
}

/* Binds the sets that are not bound with these offsets already. */
static void
run_bind(
	VkCommandBuffer command,
	struct run_bound *bound,
	const struct webgpu_form *form,
	const struct webgpu_steps *steps,
	const struct webgpu_step *step,
	const VkDescriptorSet *sets)
{
	const uint32_t *words;
	const uint32_t *offsets;
	uint32_t dynamic[RUN_OFFSETS_MOST];
	uint32_t count;
	uint32_t set;
	int differs;

	/* Another shape's layout may disturb what is bound, so everything is bound again. */
	if (bound->form != form->id) {
		memset(bound->sets, 0, sizeof(bound->sets));
		bound->form = form->id;
	}

	/* Each set with something in it, with its group's offsets in the order of its bindings. */
	words = steps->words.items;
	for (set = 0; set < WEBGPU_FORM_SETS; set++) {
		if (sets[set] == VK_NULL_HANDLE)
			continue;

		offsets = words;
		if (offsets != NULL)
			offsets += step->u.dispatch.offsets[set];
		count = webgpu_run_offsets(form, set, offsets, dynamic);
		assert(count <= RUN_OFFSETS_MOST);

		differs = 1;
		if (bound->sets[set] == sets[set] && bound->counts[set] == count)
			differs = memcmp(bound->offsets[set], dynamic, count * sizeof(dynamic[0]));
		if (differs == 0)
			continue;

		vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, webgpu_run_form_layout(form), set, 1U, &sets[set], count, dynamic);
		bound->sets[set] = sets[set];
		bound->counts[set] = count;
		memcpy(bound->offsets[set], dynamic, count * sizeof(dynamic[0]));
	}
}

/* Records a copy between buffers. */
static int
run_copy(
	struct webgpu_run *run,
	const struct webgpu_step *step)
{
	struct webgpu_buffer *source;
	struct webgpu_buffer *target;
	struct webgpu_run_buffer *from;
	struct webgpu_run_buffer *to;
	VkCommandBuffer command;
	VkBufferCopy region;
	int error;

	/* The two uses of the command. */
	source = step->u.copy.source;
	target = step->u.copy.target;
	error = run_copy_uses(run, source, target);
	if (error != 0)
		return error;

	/* A destination written whole needs no zeros first. */
	if (step->u.copy.target_offset == 0 && step->u.copy.size >= target->size)
		run->overwritten = &target->object;
	error = webgpu_run_enter(run, run->scope, NULL);
	run->overwritten = NULL;
	if (error != 0)
		return error;

	/* The copy. */
	error = webgpu_run_record(run, &command);
	if (error != 0)
		return error;
	from = source->object.native;
	to = target->object.native;
	region.srcOffset = step->u.copy.source_offset;
	region.dstOffset = step->u.copy.target_offset;
	region.size = step->u.copy.size;
	vkCmdCopyBuffer(command, from->buffer, to->buffer, 1U, &region);
	to->cleared = 1U;

	/* Succeeded: the copy is recorded. */
	return 0;
}

/* Records a clear of a part of a buffer to zeros. */
static int
run_clear(
	struct webgpu_run *run,
	const struct webgpu_step *step)
{
	struct webgpu_buffer *target;
	struct webgpu_run_buffer *to;
	VkCommandBuffer command;
	int error;

	/* The one use of the command. */
	target = step->u.clear.target;
	error = run_copy_uses(run, NULL, target);
	if (error != 0)
		return error;

	/* A buffer cleared whole needs no zeros first. */
	if (step->u.clear.offset == 0 && step->u.clear.size >= target->size)
		run->overwritten = &target->object;
	error = webgpu_run_enter(run, run->scope, NULL);
	run->overwritten = NULL;
	if (error != 0)
		return error;

	/* The zeros. */
	error = webgpu_run_record(run, &command);
	if (error != 0)
		return error;
	to = target->object.native;
	vkCmdFillBuffer(command, to->buffer, step->u.clear.offset, step->u.clear.size, 0U);
	to->cleared = 1U;

	/* Succeeded: the clear is recorded. */
	return 0;
}

/* Fills run->scope with the source, when there is one, and the destination of a copy. */
static int
run_copy_uses(
	struct webgpu_run *run,
	struct webgpu_buffer *source,
	struct webgpu_buffer *target)
{
	int error;

	/* An empty scope. */
	error = webgpu_run_scope_begin(run);
	if (error != 0)
		return error;

	/* What is copied from. */
	if (source != NULL) {
		error = webgpu_run_use(run, source, WEBGPU_USE_COPY_SRC);
		if (error != 0)
			return error;
	}

	/* What is written. */
	error = webgpu_run_use(run, target, WEBGPU_USE_COPY_DST);
	if (error != 0)
		return error;

	/* Succeeded: the scope has both. */
	return 0;
}
