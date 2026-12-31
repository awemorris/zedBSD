/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * setBindGroup and setImmediates of a pass or a bundle, and the rules a
 * dispatch or a draw checks of the groups set against its pipeline
 * ("Validate encoder bind groups" of WebGPU).
 *
 * The range of a buffer binding is the one worked out when its group was
 * made; a dynamic offset moves it and must keep it inside the buffer.
 */

#include "webgpu/binder.h"

#include "webgpu/buffer.h"
#include "webgpu/device.h"
#include "webgpu/format.h"
#include "webgpu/texture-object.h"

#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* How many writable buffer bindings of one stage are compared without an allocation. */
#define BINDER_RANGES_HERE	16U

/* The part of a buffer a writable binding reaches. */
struct binder_range {
	const struct webgpu_object *buffer;
	uint64_t start, end;
};

static int webgpu_binder_offsets_check(struct webgpu_recorder *recorder, const struct webgpu_group *group, const uint32_t *offsets);
static int webgpu_binder_note(struct webgpu_steps *steps, struct webgpu_group *group);
static int webgpu_binder_fit_check(const struct webgpu_binder *binder, struct webgpu_recorder *recorder, const struct webgpu_pipeline_layout *layout, const struct webgpu_requirement *requirements, uint32_t count);
static int webgpu_binder_buffers_apart(const struct webgpu_binder *binder, struct webgpu_recorder *recorder, const struct webgpu_steps *steps, const struct webgpu_pipeline_layout *layout, uint32_t stage);
static uint32_t webgpu_binder_writable(const struct webgpu_binder *binder, const struct webgpu_steps *steps, const struct webgpu_pipeline_layout *layout, uint32_t stage, struct binder_range *ranges, uint32_t most);
static int webgpu_binder_range_order(const void *left, const void *right);
static int webgpu_binder_textures_apart(const struct webgpu_binder *binder, struct webgpu_recorder *recorder, const struct webgpu_pipeline_layout *layout, uint32_t stage);
static int webgpu_binder_texture_alone(const struct webgpu_binder *binder, const struct webgpu_pipeline_layout *layout, uint32_t stage, const struct webgpu_bound *written);
static int webgpu_binder_storage_texture(const struct webgpu_bound *bound, uint32_t stage);
static int webgpu_binder_views_check(const struct webgpu_binder *binder, struct webgpu_recorder *recorder, const struct webgpu_pipeline_layout *layout);
static int webgpu_binder_view_alike(const struct webgpu_binder *binder, const struct webgpu_pipeline_layout *layout, const struct webgpu_view *view);

/*
 * setBindGroup: sets or clears (group NULL) the group at index with its
 * dynamic offsets.  0, or EINVAL or ENOMEM when the command broke the
 * recorder.
 */
int
webgpu_binder_set(
	struct webgpu_binder *binder,
	struct webgpu_recorder *recorder,
	struct webgpu_steps *steps,
	uint32_t index,
	struct webgpu_group *group,
	const uint32_t *offsets,
	uint32_t count)
{
	struct webgpu_device *device;
	uint32_t dynamic;
	uint32_t place;
	size_t at;
	int open;
	int usable;
	int error;

	/* The state of the recorder decides first. */
	open = webgpu_recorder_open(recorder);
	if (open == 0)
		return EINVAL;

	/* The index names one of the device's groups. */
	device = recorder->object.device;
	if (index >= device->limits.max_bind_groups) {
		webgpu_recorder_fail(recorder, "setBindGroup: index %u is not below maxBindGroups", (unsigned int)index);
		return EINVAL;
	}

	/* A group must be one of this device; it says how many dynamic offsets it takes. */
	dynamic = 0;
	if (group != NULL) {
		usable = webgpu_object_usable(&group->object, device);
		if (usable == 0) {
			webgpu_recorder_fail(recorder, "setBindGroup: the bind group is invalid or of another device");
			return EINVAL;
		}

		dynamic = group->layout->dynamic_count;
	}

	/* There is one offset for each dynamic binding. */
	if (count != dynamic) {
		webgpu_recorder_fail(recorder, "setBindGroup: %u dynamic offsets are given for %u dynamic bindings", (unsigned int)count, (unsigned int)dynamic);
		return EINVAL;
	}

	/* The offsets are aligned and keep the bindings inside their buffers. */
	if (group != NULL) {
		error = webgpu_binder_offsets_check(recorder, group, offsets);
		if (error != 0)
			return error;
	}

	/* The list keeps the offsets, which the commands that follow name by their place. */
	at = steps->words.count;
	if (at > UINT32_MAX - count) {
		webgpu_recorder_fail(recorder, "setBindGroup: out of memory");
		return ENOMEM;
	}

	error = 0;
	for (place = 0; place < count && error == 0; place++)
		error = wb_vector_push(&steps->words, &offsets[place]);

	/* The list holds the group and what it is made of. */
	if (error == 0 && group != NULL)
		error = webgpu_binder_note(steps, group);

	if (error != 0) {
		webgpu_recorder_fail(recorder, "setBindGroup: out of memory");
		return ENOMEM;
	}

	/*
	 * The groups set have changed, so a dispatch or a draw looks at them again.
	 * A pipeline layout has no group past the ones kept here, whatever the
	 * device's maxBindGroups.
	 */
	if (index < WEBGPU_BIND_GROUPS_MOST) {
		binder->groups[index] = group;
		binder->offsets[index] = (uint32_t)at;
		binder->checked = 0;
	}

	/* Succeeded: the group is set. */
	return 0;
}

/*
 * Checks that the groups set fit a pipeline: a group for each of its layouts,
 * group-equivalent to it, buffer bindings large enough for its shaders, no
 * writable resource bound twice, and, without the core features, one texture
 * seen the same way through every view.  The pipeline is the id of the one the
 * layout and the requirements are of.  0, or EINVAL or ENOMEM when the
 * recorder is broken.
 */
int
webgpu_binder_check(
	struct webgpu_binder *binder,
	struct webgpu_recorder *recorder,
	const struct webgpu_steps *steps,
	const struct webgpu_pipeline_layout *layout,
	const struct webgpu_requirement *requirements,
	uint32_t count,
	uint64_t pipeline)
{
	static const uint32_t stages[] = { WEBGPU_STAGE_VERTEX, WEBGPU_STAGE_FRAGMENT, WEBGPU_STAGE_COMPUTE };
	struct webgpu_device *device;
	uint32_t at;
	int error;

	assert(pipeline != 0);

	/* Groups that passed with this pipeline and have not changed still pass. */
	if (binder->checked == pipeline)
		return 0;

	/* The groups are there, fit and are large enough. */
	error = webgpu_binder_fit_check(binder, recorder, layout, requirements, count);
	if (error != 0)
		return error;

	/* No stage sees a writable resource through two bindings. */
	for (at = 0; at < sizeof(stages) / sizeof(stages[0]); at++) {
		error = webgpu_binder_buffers_apart(binder, recorder, steps, layout, stages[at]);
		if (error != 0)
			return error;

		error = webgpu_binder_textures_apart(binder, recorder, layout, stages[at]);
		if (error != 0)
			return error;
	}

	/* Without the core features, a texture has one view. */
	device = recorder->object.device;
	if ((device->features & WEBGPU_FEATURE_CORE) == 0U) {
		error = webgpu_binder_views_check(binder, recorder, layout);
		if (error != 0)
			return error;
	}

	/* Succeeded: the groups pass with this pipeline until one changes. */
	binder->checked = pipeline;
	return 0;
}

/*
 * setImmediates: checks the range of the bytes.  The bytes are not kept, since
 * no shader can read them.
 */
void
webgpu_binder_immediates(
	struct webgpu_recorder *recorder,
	uint32_t offset,
	uint64_t size)
{
	uint32_t most;
	int open;

	/* The state of the recorder decides first. */
	open = webgpu_recorder_open(recorder);
	if (open == 0)
		return;

	/* The range starts at a multiple of 4 and ends inside the device's one. */
	if (offset % 4U != 0U) {
		webgpu_recorder_fail(recorder, "setImmediates: the offset %u is not a multiple of 4", (unsigned int)offset);
		return;
	}

	most = recorder->object.device->limits.max_immediate_size;
	if (offset > most || size > most - offset)
		webgpu_recorder_fail(recorder, "setImmediates: the range ends past maxImmediateSize");
}

/* Checks the dynamic offsets of a group: the alignment of each, and that the range stays in the buffer. */
static int
webgpu_binder_offsets_check(
	struct webgpu_recorder *recorder,
	const struct webgpu_group *group,
	const uint32_t *offsets)
{
	const struct webgpu_bound *bound;
	const struct webgpu_buffer *buffer;
	struct webgpu_device *device;
	uint32_t align;
	uint32_t offset;
	uint32_t place;

	device = recorder->object.device;

	/* Each dynamic binding, whose offset is at its place among them. */
	for (place = 0; place < group->count; place++) {
		bound = &group->bound[place];
		if (bound->dynamic == UINT32_MAX)
			continue;

		offset = offsets[bound->dynamic];
		align = device->limits.min_storage_buffer_offset_alignment;
		if (bound->entry->kind == WEBGPU_BINDING_UNIFORM)
			align = device->limits.min_uniform_buffer_offset_alignment;

		if (offset % align != 0U) {
			webgpu_recorder_fail(recorder, "setBindGroup: the dynamic offset %u is not a multiple of %u", (unsigned int)offset, (unsigned int)align);
			return EINVAL;
		}

		/* The group's own range is inside the buffer, so only what is left after it can be taken. */
		buffer = (const struct webgpu_buffer *)bound->resource;
		if (offset > buffer->size - bound->offset - bound->size) {
			webgpu_recorder_fail(recorder, "setBindGroup: the dynamic offset %u moves binding %u past the end of its buffer", (unsigned int)offset, (unsigned int)bound->entry->binding);
			return EINVAL;
		}
	}

	/* Succeeded: every offset is good. */
	return 0;
}

/* Puts a group and the textures and buffers it is made of in the list: 0, or ENOMEM. */
static int
webgpu_binder_note(
	struct webgpu_steps *steps,
	struct webgpu_group *group)
{
	struct webgpu_object *resource;
	struct webgpu_view *view;
	uint32_t place;
	int error;

	/* A group this list named last has had what it is made of noted already. */
	if (group->object.used_by == steps->id)
		return 0;

	/* Samplers cannot be taken away, so only the buffers and textures are noted. */
	for (place = 0; place < group->count; place++) {
		resource = group->bound[place].resource;
		error = 0;
		if (resource->kind == WEBGPU_KIND_BUFFER) {
			error = webgpu_steps_use(steps, resource);
		} else if (resource->kind == WEBGPU_KIND_VIEW) {
			view = (struct webgpu_view *)resource;
			error = webgpu_steps_use(steps, &view->texture->object);
		}

		if (error != 0)
			return error;
	}

	/* The group itself last, so that its mark means all of it is noted. */
	error = webgpu_steps_use(steps, &group->object);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Checks that each group of the layout is set, group-equivalent to it, and large enough. */
static int
webgpu_binder_fit_check(
	const struct webgpu_binder *binder,
	struct webgpu_recorder *recorder,
	const struct webgpu_pipeline_layout *layout,
	const struct webgpu_requirement *requirements,
	uint32_t count)
{
	const struct webgpu_requirement *requirement;
	const struct webgpu_bound *bound;
	const struct webgpu_group_layout *expected;
	const struct webgpu_group *group;
	uint32_t index;

	/* A slot with no layout takes any group, or none. */
	for (index = 0; index < layout->count; index++) {
		expected = layout->groups[index];
		if (expected == NULL)
			continue;

		group = binder->groups[index];
		if (group == NULL) {
			webgpu_recorder_fail(recorder, "bind group %u is not set, which the pipeline needs", (unsigned int)index);
			return EINVAL;
		}

		if (group->layout->shape_id != expected->shape_id) {
			webgpu_recorder_fail(recorder, "bind group %u does not fit the pipeline's layout", (unsigned int)index);
			return EINVAL;
		}
	}

	/* The buffer bindings whose layout sets no minimum are checked against the shaders. */
	for (index = 0; index < count; index++) {
		requirement = &requirements[index];
		bound = &binder->groups[requirement->group]->bound[requirement->place];
		if (bound->size < requirement->least) {
			webgpu_recorder_fail(recorder, "binding %u of bind group %u is smaller than the shader needs", (unsigned int)bound->entry->binding, (unsigned int)requirement->group);
			return EINVAL;
		}
	}

	/* Succeeded: the groups serve the pipeline. */
	return 0;
}

/*
 * Checks that the writable buffer bindings a stage sees do not overlap.  Those
 * that are only read need no look: a buffer bound both ways is refused by the
 * usage scope.
 */
static int
webgpu_binder_buffers_apart(
	const struct webgpu_binder *binder,
	struct webgpu_recorder *recorder,
	const struct webgpu_steps *steps,
	const struct webgpu_pipeline_layout *layout,
	uint32_t stage)
{
	struct binder_range here[BINDER_RANGES_HERE];
	struct binder_range *ranges;
	uint32_t count;
	uint32_t at;
	int apart;

	/* How many there are; one alone cannot overlap. */
	count = webgpu_binder_writable(binder, steps, layout, stage, here, BINDER_RANGES_HERE);
	if (count < 2U)
		return 0;

	/* More than fit here are listed in memory of their own. */
	ranges = here;
	if (count > BINDER_RANGES_HERE) {
		ranges = calloc(count, sizeof(*ranges));
		if (ranges == NULL) {
			webgpu_recorder_fail(recorder, "out of memory while the bind groups are checked");
			return ENOMEM;
		}

		webgpu_binder_writable(binder, steps, layout, stage, ranges, count);
	}

	/* In the order of buffer and start, two that overlap are next to each other. */
	qsort(ranges, count, sizeof(*ranges), webgpu_binder_range_order);
	apart = 1;
	for (at = 1; at < count && apart != 0; at++) {
		if (ranges[at].buffer == ranges[at - 1U].buffer && ranges[at].start < ranges[at - 1U].end)
			apart = 0;
	}

	if (ranges != here)
		free(ranges);

	if (apart == 0) {
		webgpu_recorder_fail(recorder, "two writable bindings of the bind groups cover the same part of a buffer");
		return EINVAL;
	}

	/* Succeeded: the writable bindings are apart. */
	return 0;
}

/* Lists the first most writable buffer ranges a stage sees, and returns how many there are. */
static uint32_t
webgpu_binder_writable(
	const struct webgpu_binder *binder,
	const struct webgpu_steps *steps,
	const struct webgpu_pipeline_layout *layout,
	uint32_t stage,
	struct binder_range *ranges,
	uint32_t most)
{
	const struct webgpu_group *group;
	const struct webgpu_bound *bound;
	const uint32_t *offset;
	uint32_t count;
	uint32_t index;
	uint32_t place;

	count = 0;

	/* The bindings of each group the layout uses. */
	for (index = 0; index < layout->count; index++) {
		if (layout->groups[index] == NULL)
			continue;

		group = binder->groups[index];
		for (place = 0; place < group->count; place++) {
			bound = &group->bound[place];
			if (bound->entry->kind != WEBGPU_BINDING_STORAGE || (bound->entry->visibility & stage) == 0U)
				continue;

			if (count < most) {
				ranges[count].buffer = bound->resource;
				ranges[count].start = bound->offset;
				if (bound->dynamic != UINT32_MAX) {
					offset = wb_vector_at(&steps->words, (size_t)binder->offsets[index] + bound->dynamic);
					ranges[count].start += *offset;
				}

				ranges[count].end = ranges[count].start + bound->size;
			}

			count++;
		}
	}

	/* Succeeded: every writable binding is counted. */
	return count;
}

/* The order of two ranges: by buffer, then by start. */
static int
webgpu_binder_range_order(
	const void *left,
	const void *right)
{
	const struct binder_range *first;
	const struct binder_range *second;

	first = left;
	second = right;

	/* The buffers are told apart by where they are. */
	if (first->buffer != second->buffer)
		return (uintptr_t)first->buffer < (uintptr_t)second->buffer ? -1 : 1;

	if (first->start != second->start)
		return first->start < second->start ? -1 : 1;

	/* Succeeded: the two start at the same place. */
	return 0;
}

/*
 * Checks that the parts of textures a stage writes through storage bindings
 * are seen by no other writing binding.  A part both read and written is
 * refused by the usage scope.
 */
static int
webgpu_binder_textures_apart(
	const struct webgpu_binder *binder,
	struct webgpu_recorder *recorder,
	const struct webgpu_pipeline_layout *layout,
	uint32_t stage)
{
	const struct webgpu_group *group;
	const struct webgpu_bound *bound;
	uint32_t index;
	uint32_t place;
	int written;
	int alone;

	/* Each writing storage texture against the others. */
	for (index = 0; index < layout->count; index++) {
		if (layout->groups[index] == NULL)
			continue;

		group = binder->groups[index];
		for (place = 0; place < group->count; place++) {
			bound = &group->bound[place];
			written = webgpu_binder_storage_texture(bound, stage);
			if (written == 0)
				continue;

			alone = webgpu_binder_texture_alone(binder, layout, stage, bound);
			if (alone == 0) {
				webgpu_recorder_fail(recorder, "two writable storage textures of the bind groups cover the same subresource");
				return EINVAL;
			}
		}
	}

	/* Succeeded: the writing views are apart. */
	return 0;
}

/* Reports whether no other writing storage binding of the stage sees a subresource of this one. */
static int
webgpu_binder_texture_alone(
	const struct webgpu_binder *binder,
	const struct webgpu_pipeline_layout *layout,
	uint32_t stage,
	const struct webgpu_bound *written)
{
	const struct webgpu_group *group;
	const struct webgpu_bound *bound;
	const struct webgpu_view *view;
	const struct webgpu_view *other;
	struct webgpu_range range;
	struct webgpu_range against;
	uint32_t index;
	uint32_t place;
	int storage;

	view = (const struct webgpu_view *)written->resource;
	webgpu_group_view_range(view, &range);

	/* Every other writing binding of the same texture. */
	for (index = 0; index < layout->count; index++) {
		if (layout->groups[index] == NULL)
			continue;

		group = binder->groups[index];
		for (place = 0; place < group->count; place++) {
			bound = &group->bound[place];
			storage = webgpu_binder_storage_texture(bound, stage);
			if (storage == 0 || bound == written)
				continue;

			other = (const struct webgpu_view *)bound->resource;
			if (other->texture != view->texture)
				continue;

			webgpu_group_view_range(other, &against);
			if (range.base_level < against.base_level + against.levels &&
			    against.base_level < range.base_level + range.levels &&
			    range.base_layer < against.base_layer + against.layers &&
			    against.base_layer < range.base_layer + range.layers &&
			    (range.aspects & against.aspects) != 0U)
				return 0;
		}
	}

	/* Succeeded: no other writing binding reaches it. */
	return 1;
}

/* Reports whether a binding writes a texture and the stage sees it. */
static int
webgpu_binder_storage_texture(
	const struct webgpu_bound *bound,
	uint32_t stage)
{
	/* The kind, the access and the visibility. */
	return bound->entry->kind == WEBGPU_BINDING_STORAGE_TEXTURE &&
	       bound->entry->access != WEBGPU_ACCESS_READ_ONLY &&
	       (bound->entry->visibility & stage) != 0U;
}

/* Checks that the views of one texture in the groups the layout uses have the same levels and aspect. */
static int
webgpu_binder_views_check(
	const struct webgpu_binder *binder,
	struct webgpu_recorder *recorder,
	const struct webgpu_pipeline_layout *layout)
{
	const struct webgpu_group *group;
	const struct webgpu_bound *bound;
	uint32_t index;
	uint32_t place;
	int alike;

	/* Each view against the others of its texture. */
	for (index = 0; index < layout->count; index++) {
		if (layout->groups[index] == NULL)
			continue;

		group = binder->groups[index];
		for (place = 0; place < group->count; place++) {
			bound = &group->bound[place];
			if (bound->resource->kind != WEBGPU_KIND_VIEW)
				continue;

			alike = webgpu_binder_view_alike(binder, layout, (const struct webgpu_view *)bound->resource);
			if (alike == 0) {
				webgpu_recorder_fail(recorder, "the views of one texture in the bind groups differ, which needs core features");
				return EINVAL;
			}
		}
	}

	/* Succeeded: each texture is seen one way. */
	return 0;
}

/* Reports whether every view of the view's texture has its levels and aspect. */
static int
webgpu_binder_view_alike(
	const struct webgpu_binder *binder,
	const struct webgpu_pipeline_layout *layout,
	const struct webgpu_view *view)
{
	const struct webgpu_group *group;
	const struct webgpu_view *other;
	uint32_t index;
	uint32_t place;

	/* Every view of the same texture. */
	for (index = 0; index < layout->count; index++) {
		if (layout->groups[index] == NULL)
			continue;

		group = binder->groups[index];
		for (place = 0; place < group->count; place++) {
			if (group->bound[place].resource->kind != WEBGPU_KIND_VIEW)
				continue;

			other = (const struct webgpu_view *)group->bound[place].resource;
			if (other->texture != view->texture)
				continue;

			if (other->shape.base_level != view->shape.base_level ||
			    other->shape.levels != view->shape.levels ||
			    other->shape.aspect != view->shape.aspect)
				return 0;
		}
	}

	/* Succeeded: the views agree. */
	return 1;
}
