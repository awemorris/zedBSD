/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The default pipeline layout of a pipeline whose layout is "auto": a bind
 * group layout for each group its stages use, with the entries their resources
 * ask for, merged where two stages use one binding.  The group layouts belong
 * to the pipeline, so no other pipeline can share their bind groups.
 */

#include "webgpu/stage.h"

#include "webgpu/format.h"
#include "webgpu/session.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

static int webgpu_layout_default_add(const struct webgpu_device *device, struct wb_vector *groups, const struct webgpu_need *need, uint32_t visibility, char *text, size_t room);
static void webgpu_layout_default_entry(const struct webgpu_need *need, uint32_t visibility, struct webgpu_layout_entry *entry);
static int webgpu_layout_default_merge(struct webgpu_layout_entry *previous, const struct webgpu_layout_entry *entry, uint32_t features);
static int webgpu_layout_default_build(struct webgpu_device *device, uint64_t pipeline, const struct wb_vector *groups, struct webgpu_pipeline_layout **layout, char *text, size_t room);

/*
 * Makes the default layout of a pipeline, whose id is pipeline, from the
 * resources of its stages; visibilities[i] is the WEBGPU_STAGE_* bit of
 * stages[i].  0 with *layout holding the one hold of the pipeline, or EINVAL
 * with a sentence in text, or ENOMEM.
 */
int
webgpu_layout_default(
	struct webgpu_device *device,
	uint64_t pipeline,
	const struct webgpu_stage *stages,
	const uint32_t *visibilities,
	uint32_t count,
	struct webgpu_pipeline_layout **layout,
	char *text,
	size_t room)
{
	struct wb_vector groups[WEBGPU_BIND_GROUPS_MOST];
	const struct webgpu_need *need;
	uint32_t stage;
	uint32_t group;
	size_t index;
	int error;

	*layout = NULL;
	for (group = 0; group < WEBGPU_BIND_GROUPS_MOST; group++)
		wb_vector_init(&groups[group], sizeof(struct webgpu_layout_entry));

	/* The entries each stage asks for, merged by binding. */
	error = 0;
	for (stage = 0; stage < count && error == 0; stage++) {
		for (index = 0; index < stages[stage].needs.count; index++) {
			need = wb_vector_at(&stages[stage].needs, index);
			error = webgpu_layout_default_add(device, groups, need, visibilities[stage], text, room);
			if (error != 0)
				break;
		}
	}

	/* The group layouts and the pipeline layout of them. */
	if (error == 0)
		error = webgpu_layout_default_build(device, pipeline, groups, layout, text, room);

	/* The collected entries are copied by then. */
	for (group = 0; group < WEBGPU_BIND_GROUPS_MOST; group++)
		wb_vector_release(&groups[group]);

	/* Succeeded or refused. */
	return error;
}

/* Adds the entry of one resource to its group, or merges it with the entry of the same binding. */
static int
webgpu_layout_default_add(
	const struct webgpu_device *device,
	struct wb_vector *groups,
	const struct webgpu_need *need,
	uint32_t visibility,
	char *text,
	size_t room)
{
	struct webgpu_layout_entry entry;
	struct webgpu_layout_entry *previous;
	struct wb_vector *group;
	size_t index;
	int error;

	/* A group the device does not have. */
	if (need->group >= device->limits.max_bind_groups || need->group >= WEBGPU_BIND_GROUPS_MOST) {
		snprintf(text, room, "the shader uses group %u, which is not below maxBindGroups", (unsigned int)need->group);
		return EINVAL;
	}

	/* The entry this stage asks for, in the resource's group. */
	webgpu_layout_default_entry(need, visibility, &entry);
	group = &groups[need->group];

	/* Another stage may have the binding already. */
	for (index = 0; index < group->count; index++) {
		previous = wb_vector_at(group, index);
		if (previous->binding != entry.binding)
			continue;

		error = webgpu_layout_default_merge(previous, &entry, device->features);
		if (error != 0) {
			snprintf(text, room, "binding %u of group %u is used differently by the stages", (unsigned int)need->binding, (unsigned int)need->group);
			return error;
		}

		return 0;
	}

	/* The first stage to use the binding. */
	error = wb_vector_push(group, &entry);
	if (error != 0)
		return error;

	/* Succeeded: the binding has its entry. */
	return 0;
}

/* The layout entry a resource asks for. */
static void
webgpu_layout_default_entry(
	const struct webgpu_need *need,
	uint32_t visibility,
	struct webgpu_layout_entry *entry)
{
	/* What every kind has. */
	memset(entry, 0, sizeof(*entry));
	entry->binding = need->binding;
	entry->visibility = visibility;
	entry->kind = need->kind;
	entry->named = 1;

	/* What this kind has. */
	switch (need->kind) {
	case WEBGPU_BINDING_UNIFORM:
	case WEBGPU_BINDING_STORAGE:
	case WEBGPU_BINDING_STORAGE_READ:
		entry->least = need->least;
		break;
	case WEBGPU_BINDING_SAMPLER:
		entry->sampler = WEBGPU_SAMPLER_BINDING_FILTERING;
		if (need->comparison != 0)
			entry->sampler = WEBGPU_SAMPLER_BINDING_COMPARISON;
		break;
	case WEBGPU_BINDING_TEXTURE:
		/* A float texture never sampled with a sampler need not be filterable. */
		entry->sample = need->scalar;
		if (need->depth != 0)
			entry->sample = WEBGPU_SAMPLE_DEPTH;
		else if (need->scalar == WEBGPU_SAMPLE_FLOAT && need->sampled == 0)
			entry->sample = WEBGPU_SAMPLE_UNFILTERABLE_FLOAT;

		entry->dimension = need->dimension;
		entry->multisampled = need->multisampled;
		break;
	case WEBGPU_BINDING_STORAGE_TEXTURE:
		entry->access = need->access;
		entry->format = need->format;
		entry->dimension = need->dimension;
		break;
	default:
		break;
	}
}

/* Merges the entry of another stage into one of the same binding: 0 or EINVAL. */
static int
webgpu_layout_default_merge(
	struct webgpu_layout_entry *previous,
	const struct webgpu_layout_entry *entry,
	uint32_t features)
{
	uint32_t abilities;
	int floats;
	int writes;

	/* What must be equal. */
	if (previous->kind != entry->kind || previous->sampler != entry->sampler || previous->dimension != entry->dimension)
		return EINVAL;

	if (previous->multisampled != entry->multisampled || previous->format != entry->format)
		return EINVAL;

	/* A filterable and an unfilterable float merge into filterable. */
	if (previous->sample != entry->sample) {
		floats = (previous->sample == WEBGPU_SAMPLE_FLOAT || previous->sample == WEBGPU_SAMPLE_UNFILTERABLE_FLOAT) &&
			(entry->sample == WEBGPU_SAMPLE_FLOAT || entry->sample == WEBGPU_SAMPLE_UNFILTERABLE_FLOAT);
		if (!floats)
			return EINVAL;

		previous->sample = WEBGPU_SAMPLE_FLOAT;
	}

	/* Write-only and read-write merge into read-write where the format allows it. */
	if (previous->access != entry->access) {
		writes = (previous->access == WEBGPU_ACCESS_WRITE_ONLY && entry->access == WEBGPU_ACCESS_READ_WRITE) ||
			(previous->access == WEBGPU_ACCESS_READ_WRITE && entry->access == WEBGPU_ACCESS_WRITE_ONLY);
		abilities = webgpu_format_abilities((enum webgpu_format)previous->format, features);
		if (!writes || (abilities & WEBGPU_CAN_STORE_BOTH) == 0U)
			return EINVAL;

		previous->access = WEBGPU_ACCESS_READ_WRITE;
	}

	/* The stages add up and a buffer takes the larger size. */
	previous->visibility |= entry->visibility;
	if (entry->least > previous->least)
		previous->least = entry->least;

	/* Succeeded: one entry serves both. */
	return 0;
}

/* Makes the group layouts that have entries, and the pipeline layout of them. */
static int
webgpu_layout_default_build(
	struct webgpu_device *device,
	uint64_t pipeline,
	const struct wb_vector *groups,
	struct webgpu_pipeline_layout **layout,
	char *text,
	size_t room)
{
	struct webgpu_group_layout *made[WEBGPU_BIND_GROUPS_MOST];
	struct webgpu_pipeline_layout_descriptor descriptor;
	struct webgpu_object *object;
	uint32_t group;
	uint32_t count;
	int error;

	/* A group layout of each group used; a set with no entry has none. */
	memset(made, 0, sizeof(made));
	count = 0;
	error = 0;
	for (group = 0; group < WEBGPU_BIND_GROUPS_MOST && error == 0; group++) {
		if (groups[group].count == 0)
			continue;

		object = webgpu_object_make(WEBGPU_KIND_GROUP_LAYOUT);
		if (object == NULL) {
			error = ENOMEM;
			break;
		}

		made[group] = (struct webgpu_group_layout *)object;
		error = webgpu_group_layout_make(device, made[group], groups[group].items, (uint32_t)groups[group].count, pipeline, text, room);
		count = group + 1U;
	}

	/* The pipeline layout holds the group layouts. */
	object = NULL;
	if (error == 0) {
		object = webgpu_object_make(WEBGPU_KIND_PIPELINE_LAYOUT);
		if (object == NULL)
			error = ENOMEM;
	}

	if (error == 0) {
		memset(&descriptor, 0, sizeof(descriptor));
		descriptor.groups = made;
		descriptor.count = count;
		*layout = (struct webgpu_pipeline_layout *)object;
		error = webgpu_pipeline_layout_make(device, *layout, &descriptor, pipeline, text, room);
		if (error != 0) {
			webgpu_object_release(object);
			*layout = NULL;
		}
	}

	/* The maker's holds go; what the pipeline layout keeps stays. */
	for (group = 0; group < WEBGPU_BIND_GROUPS_MOST; group++) {
		if (made[group] != NULL)
			webgpu_object_release(&made[group]->object);
	}

	/* Succeeded or refused. */
	return error;
}
