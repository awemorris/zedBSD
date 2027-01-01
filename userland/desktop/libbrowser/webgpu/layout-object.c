/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * createBindGroupLayout and createPipelineLayout: the rules of WebGPU for the
 * entries of a layout, the binding slots they take against the limits of the
 * device, and the layouts a pipeline is made with.
 */

#include "webgpu/layout-object.h"

#include "webgpu/session.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The shader stages as indices of the counts below; stage i is visibility bit i. */
#define WEBGPU_STAGE_COUNT	3U

/*
 * The binding slots the entries of one bind group layout, or of all those of a
 * pipeline layout, take: by shader stage, and for the dynamic offsets.
 */
struct webgpu_layout_slots {
	uint32_t uniform_buffers[WEBGPU_STAGE_COUNT];
	uint32_t storage_buffers[WEBGPU_STAGE_COUNT];
	uint32_t samplers[WEBGPU_STAGE_COUNT];
	uint32_t sampled_textures[WEBGPU_STAGE_COUNT];
	uint32_t storage_textures[WEBGPU_STAGE_COUNT];
	uint32_t dynamic_uniform_buffers;
	uint32_t dynamic_storage_buffers;
};

static int webgpu_layout_entries_copy(const struct webgpu_layout_entry *entries, uint32_t count, struct webgpu_layout_entry **copy);
static void webgpu_layout_entry_copy(struct webgpu_layout_entry *made, const struct webgpu_layout_entry *entry);
static int webgpu_layout_entry_order(const void *first, const void *second);
static int webgpu_layout_entries_check(struct webgpu_device *device, const struct webgpu_layout_entry *entries, uint32_t count, char *text, size_t room);
static int webgpu_layout_bindings_check(const struct webgpu_layout_entry *entries, uint32_t count, const struct webgpu_limits *limits, char *text, size_t room);
static void webgpu_layout_slots_add(struct webgpu_layout_slots *slots, const struct webgpu_layout_entry *entry);
static int webgpu_layout_slots_check(const struct webgpu_layout_slots *slots, const struct webgpu_limits *limits, char *text, size_t room);
static int webgpu_layout_entry_check(const struct webgpu_layout_entry *entry, uint32_t features, char *text, size_t room);
static int webgpu_layout_storage_check(const struct webgpu_layout_entry *entry, uint32_t features, char *text, size_t room);
static int webgpu_pipeline_layout_check(const struct webgpu_device *device, const struct webgpu_pipeline_layout_descriptor *descriptor, uint64_t exclusive, struct webgpu_group_layout **groups, uint32_t *count, char *text, size_t room);
static void webgpu_layout_refuse(struct webgpu_device *device, const struct webgpu_object *object, const char *refusal);

/*
 * The createBindGroupLayout of a page: it makes the layout, and raises the
 * error of one that cannot be made.
 */
void
webgpu_group_layout_create(
	struct webgpu_device *device,
	struct webgpu_group_layout *layout,
	const struct webgpu_group_layout_descriptor *descriptor)
{
	char text[WEBGPU_ERROR_ROOM];
	int error;

	/* Makes the layout; only a pipeline's default layout belongs to a pipeline. */
	error = webgpu_group_layout_make(device, layout, descriptor->entries, descriptor->count, 0, text, sizeof(text));
	webgpu_object_label(&layout->object, descriptor->label);

	/* The layout the page has is valid. */
	if (error == 0)
		return;

	/* No memory for what the layout keeps. */
	if (error == ENOMEM) {
		webgpu_report_failure(device, ENOMEM, "out of memory");
		return;
	}

	/* A rule of createBindGroupLayout is broken. */
	webgpu_layout_refuse(device, &layout->object, text);
}

/*
 * Sets up a zeroed layout handle for a device and fills it from the entries, by
 * the rules of WebGPU.  EINVAL with a sentence in text for a broken rule,
 * ENOMEM without memory; the layout is then invalid.  A lost device only makes
 * invalid layouts, and reports nothing.  The default layouts of pipelines are
 * made with this too, with the pipeline's id as exclusive.
 */
int
webgpu_group_layout_make(
	struct webgpu_device *device,
	struct webgpu_group_layout *layout,
	const struct webgpu_layout_entry *entries,
	uint32_t count,
	uint64_t exclusive,
	char *text,
	size_t room)
{
	struct webgpu_layout_entry *copy;
	uint32_t dynamic_count;
	uint32_t index;
	int error;

	assert(layout->object.kind == WEBGPU_KIND_GROUP_LAYOUT);

	/* The layout holds its device and has its number, even when it is refused. */
	webgpu_object_begin(&layout->object, device, NULL);

	/* A lost device makes only invalid objects. */
	if (device->lost != 0) {
		layout->object.invalid = 1;
		return 0;
	}

	/* More entries than binding numbers cannot be right, and are refused before anything is allocated. */
	if (count > device->limits.max_bindings_per_bind_group) {
		layout->object.invalid = 1;
		snprintf(text, room, "there are more entries than maxBindingsPerBindGroup allows");
		return EINVAL;
	}

	/* The layout keeps its own copy, sorted by binding. */
	error = webgpu_layout_entries_copy(entries, count, &copy);
	if (error != 0) {
		layout->object.invalid = 1;
		return error;
	}

	/* The rules of createBindGroupLayout. */
	error = webgpu_layout_entries_check(device, copy, count, text, room);
	if (error != 0) {
		free(copy);
		layout->object.invalid = 1;
		return error;
	}

	/* The dynamic offsets setBindGroup will take for the layout. */
	dynamic_count = 0;
	for (index = 0; index < count; index++) {
		if (copy[index].dynamic != 0)
			dynamic_count++;
	}

	/* Publishes the entries. */
	layout->entries = copy;
	layout->count = count;
	layout->dynamic_count = dynamic_count;
	layout->exclusive = exclusive;

	/* The number that stands for them among the session's layouts. */
	error = webgpu_layout_shape_take(device->session, layout);
	if (error != 0) {
		layout->entries = NULL;
		layout->count = 0;
		layout->dynamic_count = 0;
		layout->exclusive = 0;
		layout->object.invalid = 1;
		free(copy);
		return error;
	}

	/* Succeeded: the layout can be used. */
	return 0;
}

/*
 * Releases what a bind group layout owns at its last hold.
 */
void
webgpu_group_layout_free(
	struct webgpu_object *object)
{
	struct webgpu_group_layout *layout;

	/* The object is the first member of its layout. */
	layout = (struct webgpu_group_layout *)object;

	/* A layout that was given a number gives it back; a handle never set up has none. */
	if (layout->shape_id != 0)
		webgpu_layout_shape_give(object->device->session, layout);

	free(layout->entries);
}

/*
 * Finds the entry of a binding number in a layout; NULL when it has none.
 */
const struct webgpu_layout_entry *
webgpu_layout_find(
	const struct webgpu_group_layout *layout,
	uint32_t binding)
{
	uint32_t low;
	uint32_t high;
	uint32_t middle;

	/* Halves the range of the sorted entries until the binding is met. */
	low = 0;
	high = layout->count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (layout->entries[middle].binding == binding)
			return &layout->entries[middle];

		if (layout->entries[middle].binding < binding) {
			low = middle + 1U;
		} else {
			high = middle;
		}
	}

	/* No entry has the binding. */
	return NULL;
}

/*
 * The createPipelineLayout of a page: it makes the layout, holding its group
 * layouts, or raises the error of one that cannot be made.
 */
void
webgpu_pipeline_layout_create(
	struct webgpu_device *device,
	struct webgpu_pipeline_layout *layout,
	const struct webgpu_pipeline_layout_descriptor *descriptor)
{
	char text[WEBGPU_ERROR_ROOM];
	int error;

	/* Makes the layout, of no pipeline's default layouts. */
	error = webgpu_pipeline_layout_make(device, layout, descriptor, 0, text, sizeof(text));
	if (error != 0)
		webgpu_layout_refuse(device, &layout->object, text);
}

/*
 * Sets up a zeroed pipeline layout handle and fills it from the descriptor, by
 * the rules of createPipelineLayout: 0, or EINVAL with a sentence in text.  The
 * group layouts must be of the pipeline whose id is exclusive (0: of none); a
 * pipeline makes its default layout with this.  A lost device only makes
 * invalid layouts.
 */
int
webgpu_pipeline_layout_make(
	struct webgpu_device *device,
	struct webgpu_pipeline_layout *layout,
	const struct webgpu_pipeline_layout_descriptor *descriptor,
	uint64_t exclusive,
	char *text,
	size_t room)
{
	struct webgpu_group_layout *groups[WEBGPU_BIND_GROUPS_MOST];
	uint32_t count;
	uint32_t index;
	int error;

	assert(layout->object.kind == WEBGPU_KIND_PIPELINE_LAYOUT);

	/* The layout holds its device and has its number, even when it is refused. */
	webgpu_object_begin(&layout->object, device, descriptor->label);

	/* A lost device makes only invalid objects, and raises nothing. */
	if (device->lost != 0) {
		layout->object.invalid = 1;
		return 0;
	}

	/* The rules of createPipelineLayout. */
	error = webgpu_pipeline_layout_check(device, descriptor, exclusive, groups, &count, text, room);
	if (error != 0) {
		layout->object.invalid = 1;
		return error;
	}

	/* The group layouts stay while the pipeline layout does. */
	for (index = 0; index < count; index++) {
		if (groups[index] != NULL)
			webgpu_object_hold(&groups[index]->object);

		/* NULL stays for a set with no entry. */
		layout->groups[index] = groups[index];
	}

	layout->count = count;
	layout->immediate_size = descriptor->immediate_size;

	/* Succeeded: the layout can be used. */
	return 0;
}

/*
 * Releases the holds a pipeline layout has on its group layouts at its last
 * hold.
 */
void
webgpu_pipeline_layout_free(
	struct webgpu_object *object)
{
	struct webgpu_pipeline_layout *layout;
	uint32_t index;

	/* The object is the first member of its layout. */
	layout = (struct webgpu_pipeline_layout *)object;

	/* The sets that had a layout let it go. */
	for (index = 0; index < layout->count; index++) {
		if (layout->groups[index] != NULL)
			webgpu_object_release(&layout->groups[index]->object);
	}
}

/* Makes a zeroed copy of the entries, sorted by binding; NULL for none, ENOMEM without memory. */
static int
webgpu_layout_entries_copy(
	const struct webgpu_layout_entry *entries,
	uint32_t count,
	struct webgpu_layout_entry **copy)
{
	struct webgpu_layout_entry *made;
	uint32_t index;

	/* A layout with no entry keeps nothing. */
	*copy = NULL;
	if (count == 0)
		return 0;

	/* Zeroed, so that the bytes between members are equal in equal entries. */
	made = calloc(count, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Takes each entry member by member. */
	for (index = 0; index < count; index++)
		webgpu_layout_entry_copy(&made[index], &entries[index]);

	/* The order of the bindings, which the finding of an entry needs. */
	qsort(made, count, sizeof(*made), webgpu_layout_entry_order);
	*copy = made;

	/* Succeeded: the caller owns the copy. */
	return 0;
}

/* Takes into a zeroed entry the members that belong to its kind. */
static void
webgpu_layout_entry_copy(
	struct webgpu_layout_entry *made,
	const struct webgpu_layout_entry *entry)
{
	/* What every kind has. */
	made->binding = entry->binding;
	made->visibility = entry->visibility;
	made->kind = entry->kind;
	made->named = entry->named;

	/* What this kind has; an unknown one has nothing and is refused later. */
	switch (entry->kind) {
	case WEBGPU_BINDING_UNIFORM:
	case WEBGPU_BINDING_STORAGE:
	case WEBGPU_BINDING_STORAGE_READ:
		if (entry->dynamic != 0)
			made->dynamic = 1;
		made->least = entry->least;
		break;
	case WEBGPU_BINDING_SAMPLER:
		made->sampler = entry->sampler;
		break;
	case WEBGPU_BINDING_TEXTURE:
		made->sample = entry->sample;
		made->dimension = entry->dimension;
		if (entry->multisampled != 0)
			made->multisampled = 1;
		break;
	case WEBGPU_BINDING_STORAGE_TEXTURE:
		made->access = entry->access;
		made->format = entry->format;
		made->dimension = entry->dimension;
		break;
	default:
		break;
	}
}

/* Orders two entries by their binding, for qsort. */
static int
webgpu_layout_entry_order(
	const void *first,
	const void *second)
{
	const struct webgpu_layout_entry *one;
	const struct webgpu_layout_entry *other;

	one = first;
	other = second;

	/* Lower bindings first. */
	if (one->binding < other->binding)
		return -1;

	/* Higher bindings last. */
	if (one->binding > other->binding)
		return 1;

	/* The same binding, which the rules refuse. */
	return 0;
}

/* Checks the sorted entries in the order of the specification: the bindings, the slots they take, each entry. */
static int
webgpu_layout_entries_check(
	struct webgpu_device *device,
	const struct webgpu_layout_entry *entries,
	uint32_t count,
	char *text,
	size_t room)
{
	struct webgpu_layout_slots slots;
	uint32_t index;
	int error;

	/* Each binding is there once and is in range. */
	error = webgpu_layout_bindings_check(entries, count, &device->limits, text, room);
	if (error != 0)
		return error;

	/* The entries together do not take more slots than the device has. */
	memset(&slots, 0, sizeof(slots));
	for (index = 0; index < count; index++)
		webgpu_layout_slots_add(&slots, &entries[index]);

	error = webgpu_layout_slots_check(&slots, &device->limits, text, room);
	if (error != 0)
		return error;

	/* Each entry keeps the rules of its kind. */
	for (index = 0; index < count; index++) {
		error = webgpu_layout_entry_check(&entries[index], device->features, text, room);
		if (error != 0)
			return error;
	}

	/* Succeeded: the entries make a layout. */
	return 0;
}

/* Checks that no binding is given twice and that each is below the limit. */
static int
webgpu_layout_bindings_check(
	const struct webgpu_layout_entry *entries,
	uint32_t count,
	const struct webgpu_limits *limits,
	char *text,
	size_t room)
{
	uint32_t index;

	/* The entries are sorted, so a repeated binding sits next to itself. */
	for (index = 1; index < count; index++) {
		if (entries[index].binding == entries[index - 1U].binding) {
			snprintf(text, room, "binding %u is given twice", (unsigned int)entries[index].binding);
			return EINVAL;
		}
	}

	/* Every binding number is below the limit. */
	for (index = 0; index < count; index++) {
		if (entries[index].binding >= limits->max_bindings_per_bind_group) {
			snprintf(text, room, "binding %u is not below maxBindingsPerBindGroup", (unsigned int)entries[index].binding);
			return EINVAL;
		}
	}

	/* Succeeded: the bindings are all different and in range. */
	return 0;
}

/* Adds the slots one entry takes, in each stage it is visible to and among the dynamic offsets. */
static void
webgpu_layout_slots_add(
	struct webgpu_layout_slots *slots,
	const struct webgpu_layout_entry *entry)
{
	uint32_t stage;

	/* A dynamic offset counts once, whatever stages see the buffer; a read-only storage buffer's counts as storage. */
	if (entry->dynamic != 0 && entry->kind == WEBGPU_BINDING_UNIFORM) {
		slots->dynamic_uniform_buffers++;
	} else if (entry->dynamic != 0 && entry->kind == WEBGPU_BINDING_STORAGE) {
		slots->dynamic_storage_buffers++;
	} else if (entry->dynamic != 0 && entry->kind == WEBGPU_BINDING_STORAGE_READ) {
		slots->dynamic_storage_buffers++;
	}

	/* Each stage that sees the binding takes its slots. */
	for (stage = 0; stage < WEBGPU_STAGE_COUNT; stage++) {
		if ((entry->visibility & (1U << stage)) == 0)
			continue;

		switch (entry->kind) {
		case WEBGPU_BINDING_UNIFORM:
			slots->uniform_buffers[stage]++;
			break;
		case WEBGPU_BINDING_STORAGE:
		case WEBGPU_BINDING_STORAGE_READ:
			slots->storage_buffers[stage]++;
			break;
		case WEBGPU_BINDING_SAMPLER:
			slots->samplers[stage]++;
			break;
		case WEBGPU_BINDING_TEXTURE:
			slots->sampled_textures[stage]++;
			break;
		case WEBGPU_BINDING_STORAGE_TEXTURE:
			slots->storage_textures[stage]++;
			break;
		case WEBGPU_BINDING_EXTERNAL:
			/* An external texture is sampled as four textures, with a sampler and a uniform buffer. */
			slots->sampled_textures[stage] += 4U;
			slots->samplers[stage]++;
			slots->uniform_buffers[stage]++;
			break;
		default:
			break;
		}
	}
}

/* Checks the counted slots against the limits of the device. */
static int
webgpu_layout_slots_check(
	const struct webgpu_layout_slots *slots,
	const struct webgpu_limits *limits,
	char *text,
	size_t room)
{
	uint32_t storage_buffers_most[WEBGPU_STAGE_COUNT];
	uint32_t storage_textures_most[WEBGPU_STAGE_COUNT];
	uint32_t stage;
	const char *name;

	/* The storage slots have a limit of their own in the vertex and fragment stages. */
	storage_buffers_most[0] = limits->max_storage_buffers_in_vertex_stage;
	storage_buffers_most[1] = limits->max_storage_buffers_in_fragment_stage;
	storage_buffers_most[2] = limits->max_storage_buffers_per_shader_stage;
	storage_textures_most[0] = limits->max_storage_textures_in_vertex_stage;
	storage_textures_most[1] = limits->max_storage_textures_in_fragment_stage;
	storage_textures_most[2] = limits->max_storage_textures_per_shader_stage;

	/* Looks at each stage for a kind of slot it has too few of. */
	name = NULL;
	for (stage = 0; stage < WEBGPU_STAGE_COUNT; stage++) {
		if (slots->uniform_buffers[stage] > limits->max_uniform_buffers_per_shader_stage)
			name = "maxUniformBuffersPerShaderStage";
		else if (slots->storage_buffers[stage] > storage_buffers_most[stage])
			name = "the storage buffers of a shader stage";
		else if (slots->samplers[stage] > limits->max_samplers_per_shader_stage)
			name = "maxSamplersPerShaderStage";
		else if (slots->sampled_textures[stage] > limits->max_sampled_textures_per_shader_stage)
			name = "maxSampledTexturesPerShaderStage";
		else if (slots->storage_textures[stage] > storage_textures_most[stage])
			name = "the storage textures of a shader stage";
	}

	/* The dynamic offsets are limited over the whole layout. */
	if (slots->dynamic_uniform_buffers > limits->max_dynamic_uniform_buffers_per_pipeline_layout)
		name = "maxDynamicUniformBuffersPerPipelineLayout";

	/* The same for those of storage buffers. */
	if (slots->dynamic_storage_buffers > limits->max_dynamic_storage_buffers_per_pipeline_layout)
		name = "maxDynamicStorageBuffersPerPipelineLayout";

	/* Some limit is passed. */
	if (name != NULL) {
		snprintf(text, room, "the bindings take more slots than %s allows", name);
		return EINVAL;
	}

	/* Succeeded: every slot is within the limits. */
	return 0;
}

/* Checks the rules of one entry: its kind, its visibility and what its kind asks for. */
static int
webgpu_layout_entry_check(
	const struct webgpu_layout_entry *entry,
	uint32_t features,
	char *text,
	size_t room)
{
	unsigned int binding;
	int error;

	binding = (unsigned int)entry->binding;

	/* Exactly one of the members is given. */
	if (entry->named != 1 || entry->kind == WEBGPU_BINDING_NONE || entry->kind > WEBGPU_BINDING_EXTERNAL) {
		snprintf(text, room, "binding %u must give exactly one of buffer, sampler, texture, storageTexture and externalTexture", binding);
		return EINVAL;
	}

	/* Only the three stages can see a binding. */
	if ((entry->visibility & ~WEBGPU_STAGES) != 0) {
		snprintf(text, room, "binding %u has an unknown stage in its visibility", binding);
		return EINVAL;
	}

	/* A vertex shader writes nothing. */
	if ((entry->visibility & WEBGPU_STAGE_VERTEX) != 0) {
		/* Not a storage buffer it can write. */
		if (entry->kind == WEBGPU_BINDING_STORAGE) {
			snprintf(text, room, "binding %u: a vertex stage cannot see a storage buffer it can write", binding);
			return EINVAL;
		}

		/* Nor a storage texture it can write. */
		if (entry->kind == WEBGPU_BINDING_STORAGE_TEXTURE && entry->access != WEBGPU_ACCESS_READ_ONLY) {
			snprintf(text, room, "binding %u: a vertex stage can only see a read-only storage texture", binding);
			return EINVAL;
		}
	}

	/* A multisampled texture is a plain 2d one whose values are not filtered. */
	if (entry->kind == WEBGPU_BINDING_TEXTURE && entry->multisampled != 0) {
		/* Only two dimensions have more than one sample. */
		if (entry->dimension != WEBGPU_VIEW_2D) {
			snprintf(text, room, "binding %u: a multisampled texture must be 2d", binding);
			return EINVAL;
		}

		/* A filtered float would need the samples resolved. */
		if (entry->sample == WEBGPU_SAMPLE_FLOAT) {
			snprintf(text, room, "binding %u: a multisampled texture cannot have the sample type float", binding);
			return EINVAL;
		}
	}

	/* A storage texture has rules for its view and its format. */
	if (entry->kind == WEBGPU_BINDING_STORAGE_TEXTURE) {
		error = webgpu_layout_storage_check(entry, features, text, room);
		if (error != 0)
			return error;
	}

	/* Succeeded: the entry keeps the rules. */
	return 0;
}

/* Checks the view and the format of a storage texture entry. */
static int
webgpu_layout_storage_check(
	const struct webgpu_layout_entry *entry,
	uint32_t features,
	char *text,
	size_t room)
{
	unsigned int binding;
	uint32_t abilities;
	uint32_t needed;

	binding = (unsigned int)entry->binding;

	/* A cube cannot be stored into. */
	if (entry->dimension == WEBGPU_VIEW_CUBE || entry->dimension == WEBGPU_VIEW_CUBE_ARRAY) {
		snprintf(text, room, "binding %u: a storage texture cannot be a cube", binding);
		return EINVAL;
	}

	/* Reading and writing at once needs more of a format than one of them. */
	needed = WEBGPU_CAN_STORE;
	if (entry->access == WEBGPU_ACCESS_READ_WRITE)
		needed = WEBGPU_CAN_STORE_BOTH;

	abilities = webgpu_format_abilities((enum webgpu_format)entry->format, features);

	/* bgra8unorm, which its feature lets be stored into, is only written. */
	if (entry->format == WEBGPU_FORMAT_BGRA8UNORM && entry->access != WEBGPU_ACCESS_WRITE_ONLY)
		needed = 0;

	if ((abilities & needed) == 0) {
		snprintf(text, room, "binding %u: the format cannot be a storage texture with this access", binding);
		return EINVAL;
	}

	/* Succeeded: the texture can be stored into. */
	return 0;
}

/* Checks the descriptor of a pipeline layout and lists the group layouts that are kept, in groups. */
static int
webgpu_pipeline_layout_check(
	const struct webgpu_device *device,
	const struct webgpu_pipeline_layout_descriptor *descriptor,
	uint64_t exclusive,
	struct webgpu_group_layout **groups,
	uint32_t *count,
	char *text,
	size_t room)
{
	struct webgpu_layout_slots slots;
	struct webgpu_group_layout *group;
	uint32_t index;
	uint32_t entry;
	int usable;
	int error;

	/* No more sets than the device has. */
	if (descriptor->count > device->limits.max_bind_groups || descriptor->count > WEBGPU_BIND_GROUPS_MOST) {
		snprintf(text, room, "there are more bind group layouts than maxBindGroups allows");
		return EINVAL;
	}

	/* Takes each layout that has entries; an empty one is the same as none. */
	*count = 0;
	for (index = 0; index < WEBGPU_BIND_GROUPS_MOST; index++)
		groups[index] = NULL;

	for (index = 0; index < descriptor->count; index++) {
		group = descriptor->groups[index];
		if (group == NULL)
			continue;

		/* An empty layout stands for no layout. */
		if (group->object.invalid == 0 && group->count == 0)
			continue;

		usable = webgpu_object_usable(&group->object, device);
		if (usable == 0) {
			snprintf(text, room, "bind group layout %u cannot be used: it is invalid or of another device", (unsigned int)index);
			return EINVAL;
		}

		/* The default layout of a pipeline is only for that pipeline. */
		if (group->exclusive != exclusive) {
			snprintf(text, room, "bind group layout %u is the default one of a pipeline", (unsigned int)index);
			return EINVAL;
		}

		groups[index] = group;
		*count = index + 1U;
	}

	/* The sets together do not take more slots than the device has. */
	memset(&slots, 0, sizeof(slots));
	for (index = 0; index < *count; index++) {
		if (groups[index] == NULL)
			continue;

		for (entry = 0; entry < groups[index]->count; entry++)
			webgpu_layout_slots_add(&slots, &groups[index]->entries[entry]);
	}

	error = webgpu_layout_slots_check(&slots, &device->limits, text, room);
	if (error != 0)
		return error;

	/* The immediate data is small and counted in words of four bytes. */
	if (descriptor->immediate_size > device->limits.max_immediate_size) {
		snprintf(text, room, "immediateSize is more than maxImmediateSize allows");
		return EINVAL;
	}

	/* It is counted in words. */
	if (descriptor->immediate_size % 4U != 0) {
		snprintf(text, room, "immediateSize must be a multiple of 4");
		return EINVAL;
	}

	/* Succeeded: the group layouts in groups are those the layout keeps. */
	return 0;
}

/* Raises a validation error that names the object. */
static void
webgpu_layout_refuse(
	struct webgpu_device *device,
	const struct webgpu_object *object,
	const char *refusal)
{
	char name[WEBGPU_NAME_ROOM];

	/* The name, then what was wrong. */
	webgpu_object_name(object, name, sizeof(name));
	webgpu_report(device, WEBGPU_ERROR_VALIDATION, "%s: %s", name, refusal);
}
