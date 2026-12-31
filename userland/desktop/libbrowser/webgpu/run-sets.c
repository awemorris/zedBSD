/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The descriptors of a run: the Vulkan layouts of each shape (set-form.h),
 * checked against what the GPU binds before any is made, and the descriptor
 * sets of the bind groups.
 *
 * A bind group remembers the sets made with it, by the shape, by the set
 * number and by the ids of the lower groups the set looks into, so that the
 * same combination is bound again without making or writing anything.  It
 * remembers eight; the one used longest ago goes to the retire queue.  A set
 * is written once, when it is made, and is never rewritten while it may be
 * bound.
 *
 * The sets come from pools of 64 that count what they have left, so that a
 * pool is never asked for more than it was made with.
 *
 * A texture is written with its sampler, or with the run's own when the shader
 * only loads from it, in the layout the texture is read in.  A shape with a
 * storage texture of a format that needs StorageImageExtendedFormats is refused
 * where the GPU lacks it.
 */

#include "webgpu/run-internal.h"

#include "webgpu/group.h"
#include "webgpu/set-form.h"
#include "webgpu/texture-object.h"

#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The sets a bind group remembers. */
#define RUN_REMEMBERED		8U

/*
 * One dispatch takes at most one set of each number, and those are the ones a
 * group used last, so none of them goes before the dispatch binds it.
 */
_Static_assert(WEBGPU_FORM_SETS <= RUN_REMEMBERED, "a group remembers every set of one dispatch");

/* The sets of one pool, and the descriptors of each type it starts with. */
#define RUN_POOL_SETS		64U
#define RUN_POOL_DESCRIPTORS	(RUN_POOL_SETS * 8U)

/* The types of descriptor a shape may ask for. */
enum run_type {
	RUN_UNIFORM,
	RUN_UNIFORM_DYNAMIC,
	RUN_STORAGE,
	RUN_STORAGE_DYNAMIC,
	RUN_SAMPLED,		/* a texture with a sampler, or with the run's own */
	RUN_STORAGE_TEXTURE,
	RUN_TYPES
};

/* The Vulkan descriptor type of each; the table is constant. */
static const VkDescriptorType run_types[RUN_TYPES] = {
	VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
	VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,
	VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
	VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC,
	VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
	VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
};

/* One descriptor pool and what it has left. */
struct run_pool {
	struct run_pool *next;
	VkDescriptorPool pool;
	uint32_t sets;
	uint32_t left[RUN_TYPES];
};

/* One descriptor set, remembered by its bind group or waiting to be freed. */
struct run_set {
	struct run_set *next;		/* among those waiting */
	uint64_t form;
	uint64_t others[WEBGPU_FORM_SETS - 1U];	/* the ids of the lower groups the set looks into, else 0 */
	uint32_t number;		/* which set of the shape it is */
	VkDescriptorSet set;
	struct run_pool *pool;
	uint32_t counts[RUN_TYPES];	/* what it took from the pool */
};

/* What a bind group remembers, on the run's list while its object lives. */
struct run_group {
	struct run_group *next, *previous;
	struct webgpu_object *object;
	struct run_set *sets[RUN_REMEMBERED];	/* the one used longest ago first */
	uint32_t count;
};

/* The Vulkan layouts of one shape, on the run's list while the shape lives. */
struct run_form {
	struct run_form *next, *previous;
	struct webgpu_run *run;
	struct webgpu_form *form;
	VkDescriptorSetLayout sets[WEBGPU_FORM_SETS];	/* VK_NULL_HANDLE: the run's empty one */
	uint32_t counts[WEBGPU_FORM_SETS][RUN_TYPES];
	VkPipelineLayout layout;
};

/* Everything this part of a run holds. */
struct webgpu_run_sets {
	struct run_form *forms;
	struct run_group *groups;
	struct run_pool *pools;		/* the newest first */
	struct run_set *waiting;	/* retired, until the set is freed */
	VkDescriptorSetLayout empty;	/* the layout of a set with nothing */
};

static int run_sets_make(struct webgpu_run *run);
static uint32_t run_type_of(const struct webgpu_layout_entry *entry);
static int run_extended_format(const struct webgpu_layout_entry *entry);
static void run_count(const struct webgpu_form *form, uint32_t counts[WEBGPU_FORM_SETS][RUN_TYPES]);
static const char *run_limits_check(const VkPhysicalDeviceLimits *limits, const struct webgpu_form *form);
static int run_layouts_make(struct webgpu_run *run, struct run_form *made);
static int run_set_layout(struct webgpu_run *run, const VkDescriptorSetLayoutBinding *bindings, uint32_t count, VkDescriptorSetLayout *layout);
static void run_form_release(void *native);
static int run_group_of(struct webgpu_run *run, struct webgpu_group *group, struct run_group **kept);
static int run_set_take(struct webgpu_run *run, VkDescriptorSetLayout layout, struct run_set *record);
static int run_pool_make(struct webgpu_run *run, const uint32_t *counts, struct run_pool **made);
static VkResult run_pool_allocate(struct webgpu_run *run, struct run_pool *pool, VkDescriptorSetLayout layout, struct run_set *record);
static int run_set_write(struct webgpu_run *run, const struct webgpu_form *form, uint32_t set, struct webgpu_group *const *groups, VkDescriptorSet target);
static int run_image_info(struct webgpu_run *run, const struct webgpu_form_entry *entry, struct webgpu_group *const *groups, VkDescriptorImageInfo *info);
static void run_set_give_up(struct webgpu_run *run, struct run_set *record);

/*
 * Makes the Vulkan layouts of a shape, once: the set layouts and the pipeline
 * layout.  ENOTSUP, with a constant sentence in *why, when the shape asks for
 * more than the GPU binds; nothing is made then.
 */
int
webgpu_run_form_native(
	struct webgpu_run *run,
	struct webgpu_form *form,
	const char **why)
{
	const struct webgpu_form_entry *entry;
	struct run_form *made;
	const char *refusal;
	uint32_t type;
	size_t index;
	int extended;
	int error;

	/* Made before. */
	if (form->native != NULL)
		return 0;

	/* A lost run makes nothing. */
	if (run->device == VK_NULL_HANDLE || run->lost)
		return EIO;

	/* External textures, formats and counts the GPU lacks are refused before anything is made. */
	for (index = 0U; index < form->entries.count; index++) {
		entry = wb_vector_at(&form->entries, index);
		type = run_type_of(&entry->entry);
		if (type == RUN_TYPES) {
			*why = "external textures do not run on the GPU yet";
			return ENOTSUP;
		}
		extended = run_extended_format(&entry->entry);
		if (extended != 0 && run->extended_formats == 0U) {
			*why = "this GPU cannot use a storage texture of this format";
			return ENOTSUP;
		}
	}
	refusal = run_limits_check(&run->limits, form);
	if (refusal != NULL) {
		*why = refusal;
		return ENOTSUP;
	}

	/* The record of the shape. */
	error = run_sets_make(run);
	if (error != 0)
		return error;
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->run = run;
	made->form = form;
	run_count(form, made->counts);

	/* Its layouts. */
	error = run_layouts_make(run, made);
	if (error != 0) {
		*why = "the GPU cannot make the layouts of the pipeline";
		free(made);
		return error;
	}

	/* On the run's list; the shape frees it when it goes. */
	made->next = run->sets->forms;
	if (made->next != NULL)
		made->next->previous = made;
	run->sets->forms = made;
	form->native = made;
	form->release = run_form_release;

	/* Succeeded: the shape has its layouts. */
	return 0;
}

/* The pipeline layout of a shape that has its layouts. */
VkPipelineLayout
webgpu_run_form_layout(
	const struct webgpu_form *form)
{
	const struct run_form *made;

	made = form->native;
	assert(made != NULL);

	/* The layout made with the set layouts. */
	return made->layout;
}

/*
 * Gives the descriptor set of one set of a shape with the bind groups given,
 * one by group index; VK_NULL_HANDLE for a set with nothing.  The set is found
 * again for the same combination, else made and written.
 */
int
webgpu_run_set(
	struct webgpu_run *run,
	struct webgpu_form *form,
	uint32_t set,
	struct webgpu_group *const *groups,
	VkDescriptorSet *made)
{
	struct run_form *native;
	struct run_group *kept;
	struct run_set *record;
	uint64_t others[WEBGPU_FORM_SETS - 1U];
	const char *why;
	uint32_t group;
	uint32_t index;
	int differs;
	int error;

	*made = VK_NULL_HANDLE;

	/* A set with nothing is not bound. */
	if (form->first[set] == form->first[set + 1U])
		return 0;

	/* A lost run makes nothing. */
	if (run->lost)
		return EIO;
	error = webgpu_run_form_native(run, form, &why);
	if (error != 0)
		return error;
	native = form->native;

	/* The bind group of the set keeps it, under the lower groups it looks into. */
	error = run_group_of(run, groups[set], &kept);
	if (error != 0)
		return error;
	memset(others, 0, sizeof(others));
	for (group = 0U; group < set; group++) {
		if ((form->sees[set] & (1U << group)) != 0U)
			others[group] = groups[group]->object.id;
	}

	/* The same combination was made before. */
	for (index = 0U; index < kept->count; index++) {
		record = kept->sets[index];
		if (record->form != form->id || record->number != set)
			continue;
		differs = memcmp(record->others, others, sizeof(others));
		if (differs != 0)
			continue;

		/* It becomes the one used last. */
		memmove(&kept->sets[index], &kept->sets[index + 1U], (kept->count - index - 1U) * sizeof(kept->sets[0]));
		kept->sets[kept->count - 1U] = record;

		*made = record->set;
		return 0;
	}

	/* A new set from a pool, written once. */
	record = calloc(1U, sizeof(*record));
	if (record == NULL)
		return ENOMEM;
	record->form = form->id;
	record->number = set;
	memcpy(record->others, others, sizeof(others));
	memcpy(record->counts, native->counts[set], sizeof(record->counts));
	error = run_set_take(run, native->sets[set], record);
	if (error != 0) {
		free(record);
		return error;
	}
	error = run_set_write(run, form, set, groups, record->set);
	if (error != 0) {
		run_set_give_up(run, record);
		return error;
	}

	/* The one used longest ago goes when the group remembers too many. */
	if (kept->count == RUN_REMEMBERED) {
		run_set_give_up(run, kept->sets[0]);
		memmove(&kept->sets[0], &kept->sets[1], (RUN_REMEMBERED - 1U) * sizeof(kept->sets[0]));
		kept->count--;
	}
	kept->sets[kept->count] = record;
	kept->count++;

	/* Succeeded: the set is ready to bind. */
	*made = record->set;
	return 0;
}

/* Sends what a released bind group remembered to the retire queue. */
void
webgpu_run_group_release(
	struct webgpu_run *run,
	struct webgpu_object *object)
{
	struct run_group *kept;
	uint32_t index;

	/* A group never bound has nothing here. */
	kept = object->native;
	if (kept == NULL)
		return;

	/* Each set it remembered. */
	for (index = 0U; index < kept->count; index++)
		run_set_give_up(run, kept->sets[index]);

	/* Off the list. */
	if (kept->previous != NULL) {
		kept->previous->next = kept->next;
	} else {
		run->sets->groups = kept->next;
	}
	if (kept->next != NULL)
		kept->next->previous = kept->previous;
	object->native = NULL;
	free(kept);
}

/* Gives a freed set's room back to its pool (run-retire.c, after it frees the set). */
void
webgpu_run_set_freed(
	struct webgpu_run *run,
	VkDescriptorSet set)
{
	struct run_set **link;
	struct run_set *record;
	uint32_t type;

	/* A set this part did not make is not its business. */
	if (run->sets == NULL)
		return;

	/* The set's record among those waiting gives its room back. */
	for (link = &run->sets->waiting; *link != NULL; link = &(*link)->next) {
		record = *link;
		if (record->set != set)
			continue;

		record->pool->sets++;
		for (type = 0U; type < RUN_TYPES; type++)
			record->pool->left[type] += record->counts[type];
		*link = record->next;
		free(record);
		return;
	}
}

/*
 * Destroys the pools and layouts and frees the records, after the batches are
 * over (webgpu_run_submit_close) and before the device goes.  What is still
 * alive above is left with nothing here.
 */
void
webgpu_run_sets_close(
	struct webgpu_run *run)
{
	struct webgpu_run_sets *sets;
	struct run_group *group;
	struct run_form *form;
	struct run_pool *pool;
	struct run_set *record;
	uint32_t index;

	sets = run->sets;
	if (sets == NULL)
		return;

	/* What the groups still alive remember. */
	while (sets->groups != NULL) {
		group = sets->groups;
		sets->groups = group->next;
		for (index = 0U; index < group->count; index++)
			free(group->sets[index]);
		group->object->native = NULL;
		free(group);
	}

	/* And what waited to be freed. */
	while (sets->waiting != NULL) {
		record = sets->waiting;
		sets->waiting = record->next;
		free(record);
	}

	/* The layouts of the shapes still alive. */
	while (sets->forms != NULL) {
		form = sets->forms;
		sets->forms = form->next;
		vkDestroyPipelineLayout(run->device, form->layout, NULL);
		for (index = 0U; index < WEBGPU_FORM_SETS; index++)
			vkDestroyDescriptorSetLayout(run->device, form->sets[index], NULL);
		form->form->native = NULL;
		form->form->release = NULL;
		free(form);
	}
	vkDestroyDescriptorSetLayout(run->device, sets->empty, NULL);

	/* The pools, which free their sets. */
	while (sets->pools != NULL) {
		pool = sets->pools;
		sets->pools = pool->next;
		vkDestroyDescriptorPool(run->device, pool->pool, NULL);
		free(pool);
	}

	free(sets);
	run->sets = NULL;
}

/* Makes the record of this part, with the empty layout, at its first use. */
static int
run_sets_make(
	struct webgpu_run *run)
{
	struct webgpu_run_sets *sets;
	int error;

	/* Made before. */
	if (run->sets != NULL)
		return 0;

	/* The record and its empty layout. */
	sets = calloc(1U, sizeof(*sets));
	if (sets == NULL)
		return ENOMEM;
	error = run_set_layout(run, NULL, 0U, &sets->empty);
	if (error != 0) {
		free(sets);
		return error;
	}

	/* Succeeded: the record is the run's. */
	run->sets = sets;
	return 0;
}

/* The type of the descriptor of a layout entry, or RUN_TYPES for what does not run. */
static uint32_t
run_type_of(
	const struct webgpu_layout_entry *entry)
{
	/* By the member of the entry; the dynamic buffers are types of their own. */
	switch (entry->kind) {
	case WEBGPU_BINDING_UNIFORM:
		if (entry->dynamic != 0U)
			return RUN_UNIFORM_DYNAMIC;
		return RUN_UNIFORM;
	case WEBGPU_BINDING_STORAGE:
	case WEBGPU_BINDING_STORAGE_READ:
		if (entry->dynamic != 0U)
			return RUN_STORAGE_DYNAMIC;
		return RUN_STORAGE;
	case WEBGPU_BINDING_TEXTURE:
		return RUN_SAMPLED;
	case WEBGPU_BINDING_STORAGE_TEXTURE:
		return RUN_STORAGE_TEXTURE;
	default:
		break;
	}

	/* An external texture; a sampler is never an entry of its own. */
	return RUN_TYPES;
}

/* Tells whether a storage texture's format needs StorageImageExtendedFormats in its shader. */
static int
run_extended_format(
	const struct webgpu_layout_entry *entry)
{
	/* Only storage textures declare a format in a shader. */
	if (entry->kind != WEBGPU_BINDING_STORAGE_TEXTURE)
		return 0;

	/* The two-channel 32 bit formats of those WebGPU stores into. */
	if (entry->format == WEBGPU_FORMAT_RG32UINT || entry->format == WEBGPU_FORMAT_RG32SINT || entry->format == WEBGPU_FORMAT_RG32FLOAT)
		return 1;

	/* The others are core. */
	return 0;
}

/* Counts the descriptors of each set by type. */
static void
run_count(
	const struct webgpu_form *form,
	uint32_t counts[WEBGPU_FORM_SETS][RUN_TYPES])
{
	const struct webgpu_form_entry *entry;
	uint32_t type;
	size_t index;

	/* Each entry adds one to its set and type. */
	memset(counts, 0, sizeof(counts[0]) * WEBGPU_FORM_SETS);
	for (index = 0U; index < form->entries.count; index++) {
		entry = wb_vector_at(&form->entries, index);
		type = run_type_of(&entry->entry);
		counts[entry->set][type]++;
	}
}

/*
 * What of a shape is more than the GPU binds in one stage or in one pipeline
 * layout, as a sentence for the page; NULL when all of it fits.  A texture
 * with a sampler counts both as a sampler and as a sampled image.
 */
static const char *
run_limits_check(
	const VkPhysicalDeviceLimits *limits,
	const struct webgpu_form *form)
{
	static const char *const pairs = "needs more combinations of a texture and a sampler than this GPU has";
	static const char *const uniforms = "needs more uniform buffers than this GPU has";
	static const char *const storages = "needs more storage buffers than this GPU has";
	static const char *const textures = "needs more storage textures than this GPU has";
	const struct webgpu_form_entry *entry;
	uint32_t counts[WEBGPU_FORM_SETS][RUN_TYPES];
	uint32_t all[RUN_TYPES];
	uint32_t stage[RUN_TYPES];
	uint32_t resources;
	uint32_t bit;
	uint32_t type;
	uint32_t set;
	size_t index;

	/* The pipeline layout in all, the sets together. */
	run_count(form, counts);
	memset(all, 0, sizeof(all));
	for (set = 0U; set < WEBGPU_FORM_SETS; set++) {
		for (type = 0U; type < RUN_TYPES; type++)
			all[type] += counts[set][type];
	}

	/* Each total against what one pipeline layout binds. */
	if (all[RUN_SAMPLED] > limits->maxDescriptorSetSamplers || all[RUN_SAMPLED] > limits->maxDescriptorSetSampledImages)
		return pairs;
	if (all[RUN_UNIFORM] + all[RUN_UNIFORM_DYNAMIC] > limits->maxDescriptorSetUniformBuffers ||
	    all[RUN_UNIFORM_DYNAMIC] > limits->maxDescriptorSetUniformBuffersDynamic)
		return uniforms;
	if (all[RUN_STORAGE] + all[RUN_STORAGE_DYNAMIC] > limits->maxDescriptorSetStorageBuffers ||
	    all[RUN_STORAGE_DYNAMIC] > limits->maxDescriptorSetStorageBuffersDynamic)
		return storages;
	if (all[RUN_STORAGE_TEXTURE] > limits->maxDescriptorSetStorageImages)
		return textures;

	/* Each stage on its own: the descriptors it uses. */
	for (bit = WEBGPU_STAGE_VERTEX; bit <= WEBGPU_STAGE_COMPUTE; bit <<= 1) {
		memset(stage, 0, sizeof(stage));
		resources = 0U;
		for (index = 0U; index < form->entries.count; index++) {
			entry = wb_vector_at(&form->entries, index);
			if ((entry->stages & bit) == 0U)
				continue;
			stage[run_type_of(&entry->entry)]++;
			resources++;
		}

		/* Each against what one stage binds. */
		if (stage[RUN_SAMPLED] > limits->maxPerStageDescriptorSamplers || stage[RUN_SAMPLED] > limits->maxPerStageDescriptorSampledImages)
			return pairs;
		if (stage[RUN_UNIFORM] + stage[RUN_UNIFORM_DYNAMIC] > limits->maxPerStageDescriptorUniformBuffers)
			return uniforms;
		if (stage[RUN_STORAGE] + stage[RUN_STORAGE_DYNAMIC] > limits->maxPerStageDescriptorStorageBuffers)
			return storages;
		if (stage[RUN_STORAGE_TEXTURE] > limits->maxPerStageDescriptorStorageImages)
			return textures;
		if (resources > limits->maxPerStageResources)
			return "needs more resources in one shader stage than this GPU has";
	}

	/* All of it fits. */
	return NULL;
}

/* Makes the set layouts of a shape and the pipeline layout of them; on a failure nothing is left. */
static int
run_layouts_make(
	struct webgpu_run *run,
	struct run_form *made)
{
	const struct webgpu_form *form;
	const struct webgpu_form_entry *entry;
	VkDescriptorSetLayoutBinding *bindings;
	VkDescriptorSetLayout all[WEBGPU_FORM_SETS];
	VkPipelineLayoutCreateInfo create;
	VkShaderStageFlags stages;
	VkResult result;
	uint32_t set;
	uint32_t index;
	uint32_t count;
	int error;

	/* The bindings of one set at a time, in room for the largest. */
	form = made->form;
	bindings = calloc(form->entries.count + 1U, sizeof(*bindings));
	if (bindings == NULL)
		return ENOMEM;

	error = 0;
	for (set = 0U; set < WEBGPU_FORM_SETS && error == 0; set++) {
		count = form->first[set + 1U] - form->first[set];
		if (count == 0U)
			continue;

		for (index = 0U; index < count; index++) {
			entry = wb_vector_at(&form->entries, form->first[set] + index);

			/* The Vulkan stages of the ones that use it. */
			stages = 0U;
			if ((entry->stages & WEBGPU_STAGE_VERTEX) != 0U)
				stages |= VK_SHADER_STAGE_VERTEX_BIT;
			if ((entry->stages & WEBGPU_STAGE_FRAGMENT) != 0U)
				stages |= VK_SHADER_STAGE_FRAGMENT_BIT;
			if ((entry->stages & WEBGPU_STAGE_COMPUTE) != 0U)
				stages |= VK_SHADER_STAGE_COMPUTE_BIT;
			bindings[index].binding = entry->binding;
			bindings[index].descriptorType = run_types[run_type_of(&entry->entry)];
			bindings[index].descriptorCount = 1U;
			bindings[index].stageFlags = stages;
		}
		error = run_set_layout(run, bindings, count, &made->sets[set]);
	}
	free(bindings);

	/* The pipeline layout, with the empty layout where a set has nothing. */
	if (error == 0) {
		for (set = 0U; set < WEBGPU_FORM_SETS; set++) {
			all[set] = made->sets[set];
			if (all[set] == VK_NULL_HANDLE)
				all[set] = run->sets->empty;
		}
		memset(&create, 0, sizeof(create));
		create.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
		create.setLayoutCount = WEBGPU_FORM_SETS;
		create.pSetLayouts = all;
		result = vkCreatePipelineLayout(run->device, &create, NULL, &made->layout);
		if (result != VK_SUCCESS) {
			made->layout = VK_NULL_HANDLE;
			error = webgpu_run_result(run, result);
		}
	}

	/* A failure destroys what was made; nothing used it. */
	if (error != 0) {
		for (set = 0U; set < WEBGPU_FORM_SETS; set++)
			vkDestroyDescriptorSetLayout(run->device, made->sets[set], NULL);
		return error;
	}

	/* Succeeded: the layouts are made. */
	return 0;
}

/* Makes one descriptor set layout. */
static int
run_set_layout(
	struct webgpu_run *run,
	const VkDescriptorSetLayoutBinding *bindings,
	uint32_t count,
	VkDescriptorSetLayout *layout)
{
	VkDescriptorSetLayoutCreateInfo create;
	VkResult result;
	int error;

	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	create.bindingCount = count;
	create.pBindings = bindings;
	result = vkCreateDescriptorSetLayout(run->device, &create, NULL, layout);
	if (result != VK_SUCCESS) {
		*layout = VK_NULL_HANDLE;
		error = webgpu_run_result(run, result);
		return error;
	}

	/* Succeeded: the layout. */
	return 0;
}

/* Sends a shape's layouts to the retire queue when the shape goes. */
static void
run_form_release(
	void *native)
{
	struct run_form *made;
	struct webgpu_run *run;
	uint32_t set;

	/* Off the list. */
	made = native;
	run = made->run;
	if (made->previous != NULL) {
		made->previous->next = made->next;
	} else {
		run->sets->forms = made->next;
	}
	if (made->next != NULL)
		made->next->previous = made->previous;

	/* The batches in flight may still use them. */
	webgpu_run_retire(run, WEBGPU_RETIRED_PIPELINE_LAYOUT, (uint64_t)made->layout, NULL);
	for (set = 0U; set < WEBGPU_FORM_SETS; set++) {
		if (made->sets[set] != VK_NULL_HANDLE)
			webgpu_run_retire(run, WEBGPU_RETIRED_SET_LAYOUT, (uint64_t)made->sets[set], NULL);
	}
	free(made);
}

/* The record of a bind group, made at its first use. */
static int
run_group_of(
	struct webgpu_run *run,
	struct webgpu_group *group,
	struct run_group **kept)
{
	struct run_group *made;

	/* A group bound before has its record. */
	made = group->object.native;
	if (made != NULL) {
		*kept = made;
		return 0;
	}

	/* A new one, on the run's list and in the group. */
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->object = &group->object;
	made->next = run->sets->groups;
	if (made->next != NULL)
		made->next->previous = made;
	run->sets->groups = made;
	group->object.native = made;

	/* Succeeded: the group's record. */
	*kept = made;
	return 0;
}

/* Allocates a set from a pool with room for it, else from a new pool. */
static int
run_set_take(
	struct webgpu_run *run,
	VkDescriptorSetLayout layout,
	struct run_set *record)
{
	struct run_pool *pool;
	uint32_t type;
	VkResult result;
	int fits;
	int error;

	/* A pool with room; a pool too fragmented for it is passed over. */
	for (pool = run->sets->pools; pool != NULL; pool = pool->next) {
		fits = pool->sets > 0U;
		for (type = 0U; type < RUN_TYPES; type++) {
			if (pool->left[type] < record->counts[type])
				fits = 0;
		}
		if (!fits)
			continue;

		result = run_pool_allocate(run, pool, layout, record);
		if (result == VK_SUCCESS)
			return 0;
		if (result != VK_ERROR_FRAGMENTED_POOL && result != VK_ERROR_OUT_OF_POOL_MEMORY) {
			error = webgpu_run_result(run, result);
			return error;
		}
	}

	/* A new pool, large enough for this set. */
	error = run_pool_make(run, record->counts, &pool);
	if (error != 0)
		return error;
	result = run_pool_allocate(run, pool, layout, record);
	if (result != VK_SUCCESS) {
		error = webgpu_run_result(run, result);
		return error;
	}

	/* Succeeded: the set is taken. */
	return 0;
}

/* Makes a pool and puts it first on the list. */
static int
run_pool_make(
	struct webgpu_run *run,
	const uint32_t *counts,
	struct run_pool **made)
{
	VkDescriptorPoolSize sizes[RUN_TYPES];
	VkDescriptorPoolCreateInfo create;
	struct run_pool *pool;
	VkResult result;
	uint32_t type;
	int error;

	pool = calloc(1U, sizeof(*pool));
	if (pool == NULL)
		return ENOMEM;

	/* 64 sets of eight of each type, and more of a type when one set asks for more. */
	pool->sets = RUN_POOL_SETS;
	for (type = 0U; type < RUN_TYPES; type++) {
		pool->left[type] = RUN_POOL_DESCRIPTORS;
		if (counts[type] > pool->left[type])
			pool->left[type] = counts[type];
		sizes[type].type = run_types[type];
		sizes[type].descriptorCount = pool->left[type];
	}
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	create.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
	create.maxSets = RUN_POOL_SETS;
	create.poolSizeCount = RUN_TYPES;
	create.pPoolSizes = sizes;
	result = vkCreateDescriptorPool(run->device, &create, NULL, &pool->pool);
	if (result != VK_SUCCESS) {
		free(pool);
		error = webgpu_run_result(run, result);
		return error;
	}

	/* Succeeded: the newest pool is looked at first. */
	pool->next = run->sets->pools;
	run->sets->pools = pool;
	*made = pool;
	return 0;
}

/* Allocates one set from a pool and takes its room. */
static VkResult
run_pool_allocate(
	struct webgpu_run *run,
	struct run_pool *pool,
	VkDescriptorSetLayout layout,
	struct run_set *record)
{
	VkDescriptorSetAllocateInfo allocate;
	VkResult result;
	uint32_t type;

	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocate.descriptorPool = pool->pool;
	allocate.descriptorSetCount = 1U;
	allocate.pSetLayouts = &layout;
	result = vkAllocateDescriptorSets(run->device, &allocate, &record->set);
	if (result != VK_SUCCESS)
		return result;

	/* The set takes its room from the pool. */
	pool->sets--;
	for (type = 0U; type < RUN_TYPES; type++)
		pool->left[type] -= record->counts[type];
	record->pool = pool;

	/* Succeeded: the set is the record's. */
	return VK_SUCCESS;
}

/* Writes the buffers of one set, each with the range of its binding. */
static int
run_set_write(
	struct webgpu_run *run,
	const struct webgpu_form *form,
	uint32_t set,
	struct webgpu_group *const *groups,
	VkDescriptorSet target)
{
	const struct webgpu_form_entry *entry;
	const struct webgpu_bound *bound;
	VkDescriptorBufferInfo *buffers;
	VkDescriptorImageInfo *images;
	VkWriteDescriptorSet *writes;
	uint32_t count;
	uint32_t index;
	uint32_t type;
	int error;

	count = form->first[set + 1U] - form->first[set];
	buffers = calloc(count, sizeof(*buffers));
	images = calloc(count, sizeof(*images));
	writes = calloc(count, sizeof(*writes));
	error = 0;
	if (buffers == NULL || images == NULL || writes == NULL)
		error = ENOMEM;

	/* One write for each binding. */
	for (index = 0U; index < count && error == 0; index++) {
		entry = wb_vector_at(&form->entries, form->first[set] + index);
		bound = &groups[entry->group]->bound[entry->place];
		type = run_type_of(&entry->entry);
		writes[index].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[index].dstSet = target;
		writes[index].dstBinding = entry->binding;
		writes[index].descriptorCount = 1U;
		writes[index].descriptorType = run_types[type];
		if (type == RUN_SAMPLED || type == RUN_STORAGE_TEXTURE) {
			error = run_image_info(run, entry, groups, &images[index]);
			writes[index].pImageInfo = &images[index];
			continue;
		}
		buffers[index].buffer = webgpu_run_buffer_of(bound->resource);
		buffers[index].offset = bound->offset;
		buffers[index].range = bound->size;
		writes[index].pBufferInfo = &buffers[index];
	}
	if (error == 0)
		vkUpdateDescriptorSets(run->device, count, writes, 0U, NULL);
	free(buffers);
	free(images);
	free(writes);
	if (error != 0)
		return error;

	/* Succeeded: the set is written. */
	return 0;
}

/* Fills the view, layout and sampler of a texture's descriptor. */
static int
run_image_info(
	struct webgpu_run *run,
	const struct webgpu_form_entry *entry,
	struct webgpu_group *const *groups,
	VkDescriptorImageInfo *info)
{
	const struct webgpu_bound *bound;
	const struct webgpu_view *view;
	const struct webgpu_bound *sampled;
	int error;

	/* The view the group holds, read in the texture's one layout. */
	bound = &groups[entry->group]->bound[entry->place];
	view = (const struct webgpu_view *)bound->resource;
	info->imageView = (VkImageView)webgpu_run_handle_of(bound->resource);
	info->imageLayout = run_texture_read_layout(view->texture);
	if (entry->entry.kind == WEBGPU_BINDING_STORAGE_TEXTURE)
		return 0;

	/* The sampler it is paired with, else the run's own. */
	if (entry->sampler_place != UINT32_MAX) {
		sampled = &groups[entry->sampler_group]->bound[entry->sampler_place];
		info->sampler = (VkSampler)webgpu_run_handle_of(sampled->resource);
		return 0;
	}
	error = webgpu_run_plain_sampler(run, &info->sampler);
	if (error != 0)
		return error;

	/* Succeeded: the descriptor is filled. */
	return 0;
}

/* Sends a set to the retire queue; its record gives the room back once it is freed. */
static void
run_set_give_up(
	struct webgpu_run *run,
	struct run_set *record)
{
	/* Waiting first: the retiring may free the set at once. */
	record->next = run->sets->waiting;
	run->sets->waiting = record;
	webgpu_run_retire_set(run, record->pool->pool, record->set);
}
