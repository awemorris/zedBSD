/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checking one stage of a pipeline, by the rules of WebGPU's "validating
 * GPUProgrammableStage": the module and its entry point, the constants that
 * set overrides, the resources against a pipeline layout, what a device without
 * the core features refuses; and the translation of a stage that passed.  Here
 * too are what compute and render pipelines both ask of their stages: the
 * shape of a value and the buffer sizes a layout leaves to check.
 */

#include "webgpu/stage.h"

#include "webgpu/session.h"
#include "wgsl/check.h"
#include "wgsl/names.h"
#include "wgsl/type.h"

#include <assert.h>
#include <errno.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The room of the decimal number of an override's @id. */
#define WEBGPU_STAGE_ID_ROOM	16U

/* The most bytes of a name that an error tells. */
#define WEBGPU_STAGE_NAME_MOST	64U

/* What a function reached by an entry point calls that a compatibility device refuses, as bits. */
#define WEBGPU_CALLS_DEPTH_LOAD		0x1U	/* textureLoad of a depth texture */
#define WEBGPU_CALLS_FINE_DERIVATIVE	0x2U	/* dpdxFine, dpdyFine or fwidthFine */

static int webgpu_stage_constants(const struct wgsl_validated *validated, const struct wgsl_entry *entry, const struct webgpu_stage_descriptor *descriptor, struct wb_vector *settings, char *text, size_t room);
static uint32_t webgpu_stage_override(const struct wgsl_validated *validated, const char *name, size_t length);
static int webgpu_stage_override_named(const struct wgsl_validated *validated, uint32_t node, const char *name, size_t length);
static int webgpu_stage_value_fits(const struct wgsl_validated *validated, uint32_t node, double value);
static int webgpu_stage_required(const struct wgsl_validated *validated, const struct wgsl_entry *entry, const struct wb_vector *settings, char *text, size_t room);
static int webgpu_stage_need_check(const struct webgpu_need *need, uint32_t stage, const struct webgpu_layout_entry *found, char *text, size_t room);
static int webgpu_stage_texture_fits(const struct webgpu_need *need, const struct webgpu_layout_entry *found);
static int webgpu_stage_samplers_check(const struct webgpu_stage *made, const struct webgpu_pipeline_layout *layout, char *text, size_t room);
static const struct webgpu_layout_entry *webgpu_stage_entry_of(const struct webgpu_pipeline_layout *layout, const struct webgpu_need *need);
static const struct webgpu_need *webgpu_stage_need_of(const struct wb_vector *needs, uint32_t variable);
static int webgpu_stage_compat_check(const struct webgpu_device *device, const struct webgpu_stage *made, char *text, size_t room);
static int webgpu_stage_calls(const struct wgsl_validated *validated, const struct wgsl_entry *entry, uint32_t *found);
static uint32_t webgpu_stage_function_calls(const struct wgsl_validated *validated, uint32_t place);

/*
 * Checks a stage of a pipeline for the shader stage (one WEBGPU_STAGE_* bit)
 * against the device and, unless it is NULL (an "auto" layout), the layout.
 * Made is filled with what the stage needs; the caller releases it with
 * webgpu_stage_release, whatever the status.
 */
int
webgpu_stage_check(
	struct webgpu_device *device,
	uint32_t stage,
	const struct webgpu_stage_descriptor *descriptor,
	const struct webgpu_pipeline_layout *layout,
	struct webgpu_stage *made,
	char *text,
	size_t room)
{
	struct webgpu_module *module;
	const char *name;
	enum wgsl_shader shader;
	int usable;
	int error;

	/* Nothing is held yet. */
	memset(made, 0, sizeof(*made));
	wb_vector_init(&made->needs, sizeof(struct webgpu_need));
	wb_vector_init(&made->settings, sizeof(struct wgsl_setting));
	wb_vector_init(&made->bindings, sizeof(struct wgsl_binding));

	/* The module must be good and of this device. */
	module = descriptor->module;
	webgpu_module_ready(module);
	usable = webgpu_object_usable(&module->object, device);
	if (usable == 0) {
		snprintf(text, room, "the shader module is invalid or of another device");
		return EINVAL;
	}

	/* The entry point, by its name or the only one of the stage. */
	shader = WGSL_SHADER_COMPUTE;
	if (stage == WEBGPU_STAGE_VERTEX)
		shader = WGSL_SHADER_VERTEX;
	else if (stage == WEBGPU_STAGE_FRAGMENT)
		shader = WGSL_SHADER_FRAGMENT;

	name = NULL;
	if (descriptor->entry_given != 0)
		name = descriptor->text + descriptor->entry;

	made->validated = module->validated;
	made->entry = webgpu_module_entry(module, shader, name, descriptor->entry_length, text, room);
	if (made->entry == NULL)
		return EINVAL;

	/* The resources it uses. */
	error = webgpu_module_needs(module, made->entry, &made->needs);
	if (error != 0)
		return error;

	/* The page's values of the overrides. */
	error = webgpu_stage_constants(made->validated, made->entry, descriptor, &made->settings, text, room);
	if (error != 0)
		return error;

	/* What a device of the compatibility features alone refuses. */
	error = webgpu_stage_compat_check(device, made, text, room);
	if (error != 0)
		return error;

	/* The layout the page gave has all the resources. */
	if (layout != NULL) {
		error = webgpu_stage_layout_check(made, stage, layout, text, room);
		if (error != 0)
			return error;
	}

	/* Succeeded: the stage can be translated. */
	return 0;
}

/*
 * Checks the resources of a stage against a pipeline layout: each has its
 * entry, of the right kind, and a filtering sampler only meets textures that
 * can be filtered.
 */
int
webgpu_stage_layout_check(
	const struct webgpu_stage *made,
	uint32_t stage,
	const struct webgpu_pipeline_layout *layout,
	char *text,
	size_t room)
{
	const struct webgpu_need *need;
	const struct webgpu_layout_entry *found;
	size_t index;
	int error;

	/* Each resource the stage uses. */
	for (index = 0; index < made->needs.count; index++) {
		need = wb_vector_at(&made->needs, index);
		found = webgpu_stage_entry_of(layout, need);
		if (found == NULL) {
			snprintf(text, room, "the layout has no entry for binding %u of group %u", (unsigned int)need->binding, (unsigned int)need->group);
			return EINVAL;
		}

		error = webgpu_stage_need_check(need, stage, found, text, room);
		if (error != 0)
			return error;
	}

	/* The textures and samplers the shader uses together. */
	error = webgpu_stage_samplers_check(made, layout, text, room);
	if (error != 0)
		return error;

	/* Succeeded: the layout serves the stage. */
	return 0;
}

/*
 * Translates a stage that passed into SPIR-V with its constants; flags are
 * WGSL_EMIT_*.  The bindings are kept as they were numbered: by the shape of the
 * pipeline (set-form.c), else by the translation.
 */
int
webgpu_stage_translate(
	struct webgpu_stage *stage,
	uint32_t flags,
	const char **why)
{
	struct wgsl_emit_request request;
	int status;

	/* The rows of the descriptors, which the translation decorates; a shape may have numbered them already. */
	status = 0;
	if (stage->bindings.count == 0U)
		status = wgsl_emit_bindings(stage->validated, stage->entry, &stage->bindings);
	if (status != 0)
		return status;

	/* The module of the entry point with the page's values. */
	memset(&request, 0, sizeof(request));
	request.validated = stage->validated;
	request.entry = stage->entry;
	request.bindings = stage->bindings.items;
	request.binding_count = (uint32_t)stage->bindings.count;
	request.settings = stage->settings.items;
	request.setting_count = (uint32_t)stage->settings.count;
	request.flags = flags;
	status = wgsl_emit(&request, &stage->emitted, why);
	if (status != 0)
		return status;

	/* Succeeded: the words are made. */
	return 0;
}

/*
 * Frees what a stage holds; a stage of zeros holds nothing.
 */
void
webgpu_stage_release(
	struct webgpu_stage *stage)
{
	wb_vector_release(&stage->needs);
	wb_vector_release(&stage->settings);
	wb_vector_release(&stage->bindings);
	wgsl_emitted_release(&stage->emitted);
}

/* Matches each constant to an override and checks its value; then each used override without a default has one. */
static int
webgpu_stage_constants(
	const struct wgsl_validated *validated,
	const struct wgsl_entry *entry,
	const struct webgpu_stage_descriptor *descriptor,
	struct wb_vector *settings,
	char *text,
	size_t room)
{
	const struct webgpu_constant *constant;
	struct wgsl_setting setting;
	const char *name;
	uint32_t index;
	uint32_t node;
	int length;
	int fits;
	int error;

	/* Each key names one override of the module, used or not. */
	for (index = 0; index < descriptor->constant_count; index++) {
		constant = &descriptor->constants[index];
		name = descriptor->text + constant->name;
		length = (int)constant->length;
		if (length > (int)WEBGPU_STAGE_NAME_MOST)
			length = (int)WEBGPU_STAGE_NAME_MOST;

		node = webgpu_stage_override(validated, name, constant->length);
		if (node == 0U) {
			snprintf(text, room, "the shader module has no overridable constant \"%.*s\" (one with @id is named by its number)", length, name);
			return EINVAL;
		}

		/* The value converts to the override's type, as a JavaScript number does. */
		fits = webgpu_stage_value_fits(validated, node, constant->value);
		if (fits == 0) {
			snprintf(text, room, "the value of the constant \"%.*s\" does not fit its type", length, name);
			return EINVAL;
		}

		setting.override = node;
		setting.value = constant->value;
		error = wb_vector_push(settings, &setting);
		if (error != 0)
			return error;
	}

	/* The overrides the entry point uses all have a value. */
	error = webgpu_stage_required(validated, entry, settings, text, room);
	if (error != 0)
		return error;

	/* Succeeded: the constants are good. */
	return 0;
}

/* The OVERRIDE node a key names, or 0. */
static uint32_t
webgpu_stage_override(
	const struct wgsl_validated *validated,
	const char *name,
	size_t length)
{
	const struct wgsl_checked *checked;
	const struct wgsl_declared *order;
	uint32_t place;
	uint32_t node;
	int named;

	checked = validated->checked;
	order = checked->names.order;

	/* The overrides stand among the module's declarations. */
	for (place = 0; place < checked->names.order_count; place++) {
		node = order[place].node;
		if (checked->module->nodes[node].kind != WGSL_NODE_OVERRIDE)
			continue;

		named = webgpu_stage_override_named(validated, node, name, length);
		if (named != 0)
			return node;
	}

	/* No override has the key. */
	return 0;
}

/* Whether a key is the identifier of an override: its @id in decimal when it has one, else its name. */
static int
webgpu_stage_override_named(
	const struct wgsl_validated *validated,
	uint32_t node,
	const char *name,
	size_t length)
{
	const struct wgsl_override *override;
	const struct wgsl_module *tree;
	const char *written;
	char number[WEBGPU_STAGE_ID_ROOM];
	size_t written_length;
	size_t index;
	int differs;

	/* An override with an @id is known by the number alone. */
	written = NULL;
	written_length = 0;
	for (index = 0; index < validated->overrides.count; index++) {
		override = wb_vector_at(&validated->overrides, index);
		if (override->node != node)
			continue;

		snprintf(number, sizeof(number), "%u", (unsigned int)override->id);
		written = number;
		written_length = strlen(number);
		break;
	}

	/* The others by their names. */
	if (written == NULL) {
		tree = validated->checked->module;
		written = wgsl_module_text(tree, tree->nodes[node].token, &written_length);
	}

	/* Identifiers are compared byte by byte, as WGSL does. */
	if (written_length != length)
		return 0;

	differs = memcmp(written, name, length);

	/* Succeeded: whether the key is this override's. */
	return differs == 0;
}

/* Whether a number converts to the override's type without a TypeError (WebIDL's conversions). */
static int
webgpu_stage_value_fits(
	const struct wgsl_validated *validated,
	uint32_t node,
	double value)
{
	const struct wgsl_checked *checked;
	const struct wgsl_type *found;
	double whole;
	double low;
	double high;
	double limit;
	int finite;

	checked = validated->checked;
	found = wgsl_type_at(&checked->types, checked->node_types[node]);

	/* Every number is a boolean. */
	if (found->kind == WGSL_TYPE_BOOL)
		return 1;

	/* The others take a finite number only. */
	finite = isfinite(value);
	if (finite == 0)
		return 0;

	/* An integer takes the truncated number when it is in range. */
	if (found->kind == WGSL_TYPE_I32 || found->kind == WGSL_TYPE_U32) {
		low = 0.0;
		high = 4294967295.0;
		if (found->kind == WGSL_TYPE_I32) {
			low = -2147483648.0;
			high = 2147483647.0;
		}

		whole = trunc(value);
		return whole >= low && whole <= high;
	}

	/* A float takes a number that rounds to a finite one of 32 bits. */
	limit = (double)FLT_MAX + ldexp(1.0, 103);

	/* Succeeded: whether the number rounds below infinity. */
	return value > -limit && value < limit;
}

/* Refuses an override that the entry point uses, that has no default and that the page gave no value. */
static int
webgpu_stage_required(
	const struct wgsl_validated *validated,
	const struct wgsl_entry *entry,
	const struct wb_vector *settings,
	char *text,
	size_t room)
{
	const struct wgsl_module *tree;
	const struct wgsl_setting *setting;
	struct wb_vector declarations;
	const uint32_t *nodes;
	const char *name;
	size_t length;
	size_t index;
	size_t given;
	uint32_t node;
	int status;

	/* The variables and overrides the shader reaches. */
	wb_vector_init(&declarations, sizeof(uint32_t));
	status = wgsl_entry_interface(validated, entry, &declarations);
	if (status != 0) {
		wb_vector_release(&declarations);
		return status;
	}

	/* Each override without an initializer must be among the constants. */
	tree = validated->checked->module;
	nodes = declarations.items;
	status = 0;
	for (index = 0; index < declarations.count; index++) {
		node = nodes[index];
		if (tree->nodes[node].kind != WGSL_NODE_OVERRIDE || tree->nodes[node].c != 0U)
			continue;

		for (given = 0; given < settings->count; given++) {
			setting = wb_vector_at(settings, given);
			if (setting->override == node)
				break;
		}

		if (given < settings->count)
			continue;

		name = wgsl_module_text(tree, tree->nodes[node].token, &length);
		if (length > WEBGPU_STAGE_NAME_MOST)
			length = WEBGPU_STAGE_NAME_MOST;

		snprintf(text, room, "the constant \"%.*s\" has no default, so the pipeline must give it", (int)length, name);
		status = EINVAL;
		break;
	}

	wb_vector_release(&declarations);

	/* Succeeded or refused. */
	return status;
}

/* Checks one resource against its layout entry: the table of "validating shader binding". */
static int
webgpu_stage_need_check(
	const struct webgpu_need *need,
	uint32_t stage,
	const struct webgpu_layout_entry *found,
	char *text,
	size_t room)
{
	const char *wrong;
	int fits;

	/* The stage must see the binding: Vulkan's descriptor set layout takes its stage flags from the visibility. */
	wrong = NULL;
	if ((found->visibility & stage) == 0U) {
		wrong = "is not visible to the stage";
	} else if (found->kind != need->kind) {
		wrong = "is of another kind of resource";
	} else {
		switch (need->kind) {
		case WEBGPU_BINDING_UNIFORM:
		case WEBGPU_BINDING_STORAGE:
		case WEBGPU_BINDING_STORAGE_READ:
			if (found->least != 0U && found->least < need->least)
				wrong = "has a minBindingSize smaller than the shader's variable";
			break;
		case WEBGPU_BINDING_SAMPLER:
			if ((found->sampler == WEBGPU_SAMPLER_BINDING_COMPARISON) != (need->comparison != 0))
				wrong = "is a comparison sampler for one of the two only";
			break;
		case WEBGPU_BINDING_TEXTURE:
			fits = webgpu_stage_texture_fits(need, found);
			if (fits == 0)
				wrong = "has another sample type, view dimension or multisampling";
			break;
		case WEBGPU_BINDING_STORAGE_TEXTURE:
			if (found->format != need->format || found->dimension != need->dimension)
				wrong = "has another format or view dimension";
			else if (found->access == WEBGPU_ACCESS_WRITE_ONLY && need->access != WEBGPU_ACCESS_WRITE_ONLY)
				wrong = "is write-only and the shader reads it";
			else if (found->access == WEBGPU_ACCESS_READ_ONLY && need->access != WEBGPU_ACCESS_READ_ONLY)
				wrong = "is read-only and the shader writes it";
			else if (found->access == WEBGPU_ACCESS_READ_WRITE && need->access == WEBGPU_ACCESS_READ_ONLY)
				wrong = "is read-write and the shader's variable is read-only";
			break;
		default:
			break;
		}
	}

	/* Some rule is broken. */
	if (wrong != NULL) {
		snprintf(text, room, "binding %u of group %u in the layout %s", (unsigned int)need->binding, (unsigned int)need->group, wrong);
		return EINVAL;
	}

	/* Succeeded: the entry serves the resource. */
	return 0;
}

/* Whether the sample type, the view dimension and the multisampling of a texture entry fit the variable. */
static int
webgpu_stage_texture_fits(
	const struct webgpu_need *need,
	const struct webgpu_layout_entry *found)
{
	/* Multisampled on both sides or on neither, and the same view. */
	if ((found->multisampled != 0) != (need->multisampled != 0))
		return 0;

	if (found->dimension != need->dimension)
		return 0;

	/* A depth entry takes depth textures and float ones of the shapes depth textures have. */
	if (found->sample == WEBGPU_SAMPLE_DEPTH) {
		if (need->depth != 0)
			return 1;

		return need->scalar == WEBGPU_SAMPLE_FLOAT && need->dimension != WEBGPU_VIEW_1D && need->dimension != WEBGPU_VIEW_3D;
	}

	/* The other entries take no depth texture. */
	if (need->depth != 0)
		return 0;

	/* A float one, filterable or not, takes f32; the integer ones their own type. */
	if (found->sample == WEBGPU_SAMPLE_FLOAT || found->sample == WEBGPU_SAMPLE_UNFILTERABLE_FLOAT)
		return need->scalar == WEBGPU_SAMPLE_FLOAT;

	/* Succeeded: whether the integer types agree. */
	return need->scalar == found->sample;
}

/* Refuses a filtering sampler used with a texture whose layout entry cannot be filtered. */
static int
webgpu_stage_samplers_check(
	const struct webgpu_stage *made,
	const struct webgpu_pipeline_layout *layout,
	char *text,
	size_t room)
{
	const struct wgsl_pair *pairs;
	const struct webgpu_need *texture;
	const struct webgpu_need *sampler;
	const struct webgpu_layout_entry *texture_entry;
	const struct webgpu_layout_entry *sampler_entry;
	uint32_t count;
	uint32_t index;

	/* Each texture and sampler the entry point uses together. */
	pairs = wgsl_entry_pairs(made->validated, made->entry, &count);
	for (index = 0; index < count; index++) {
		texture = webgpu_stage_need_of(&made->needs, pairs[index].texture);
		sampler = webgpu_stage_need_of(&made->needs, pairs[index].sampler);
		if (texture == NULL || sampler == NULL || sampler->comparison != 0)
			continue;

		if (texture->kind != WEBGPU_BINDING_TEXTURE)
			continue;

		/* Both entries are there, or the layout was refused already. */
		texture_entry = webgpu_stage_entry_of(layout, texture);
		sampler_entry = webgpu_stage_entry_of(layout, sampler);
		assert(texture_entry != NULL);
		assert(sampler_entry != NULL);

		if (sampler_entry->sampler == WEBGPU_SAMPLER_BINDING_FILTERING && texture_entry->sample != WEBGPU_SAMPLE_FLOAT) {
			snprintf(text, room, "binding %u of group %u is used with a filtering sampler but is not filterable float", (unsigned int)texture->binding, (unsigned int)texture->group);
			return EINVAL;
		}
	}

	/* Succeeded: every pair can be sampled. */
	return 0;
}

/* The layout entry of a resource, or NULL. */
static const struct webgpu_layout_entry *
webgpu_stage_entry_of(
	const struct webgpu_pipeline_layout *layout,
	const struct webgpu_need *need)
{
	const struct webgpu_layout_entry *found;

	/* The group must have a layout. */
	if (need->group >= layout->count || layout->groups[need->group] == NULL)
		return NULL;

	found = webgpu_layout_find(layout->groups[need->group], need->binding);

	/* Succeeded: the entry, when there is one. */
	return found;
}

/* The resource of a variable, or NULL. */
static const struct webgpu_need *
webgpu_stage_need_of(
	const struct wb_vector *needs,
	uint32_t variable)
{
	const struct webgpu_need *need;
	size_t index;

	/* The list is short. */
	for (index = 0; index < needs->count; index++) {
		need = wb_vector_at(needs, index);
		if (need->variable == variable)
			return need;
	}

	/* Not a resource. */
	return NULL;
}

/*
 * What a device without the core features refuses: a depth texture with a
 * sampler that does not compare, textureLoad of a depth texture, fine
 * derivatives, and more texture and sampler pairs than the limits.
 */
static int
webgpu_stage_compat_check(
	const struct webgpu_device *device,
	const struct webgpu_stage *made,
	char *text,
	size_t room)
{
	const struct webgpu_need *need;
	const struct webgpu_need *sampler;
	const struct wgsl_pair *pairs;
	uint32_t count;
	uint32_t index;
	uint32_t used;
	uint64_t sum;
	uint64_t numbers;
	uint32_t calls;
	size_t at;
	int error;

	/* A device with the core features has none of these rules. */
	if ((device->features & WEBGPU_FEATURE_CORE) != 0U)
		return 0;

	/* The sum counts each texture once for each sampler, and at least once. */
	pairs = wgsl_entry_pairs(made->validated, made->entry, &count);
	sum = 0;
	for (at = 0; at < made->needs.count; at++) {
		need = wb_vector_at(&made->needs, at);
		if (need->kind != WEBGPU_BINDING_TEXTURE && need->kind != WEBGPU_BINDING_EXTERNAL)
			continue;

		used = 0;
		for (index = 0; index < count; index++) {
			if (pairs[index].texture != need->variable)
				continue;

			used++;

			/* A depth texture may only meet comparison samplers. */
			sampler = webgpu_stage_need_of(&made->needs, pairs[index].sampler);
			if (need->depth != 0 && sampler != NULL && sampler->comparison == 0) {
				snprintf(text, room, "a depth texture is used with a sampler that does not compare, which this device does not allow");
				return EINVAL;
			}
		}

		numbers = used;
		if (numbers == 0U)
			numbers = 1;

		/* An external texture is sampled as three textures for each, and one more. */
		if (need->kind == WEBGPU_BINDING_EXTERNAL)
			numbers = 1U + 3U * numbers;

		sum += numbers;
	}

	if (sum > device->limits.max_sampled_textures_per_shader_stage || sum > device->limits.max_samplers_per_shader_stage) {
		snprintf(text, room, "the shader uses more texture and sampler pairs than the limits allow");
		return EINVAL;
	}

	/* What the functions of the shader call: a depth texture is not loaded from, fine derivatives are not taken. */
	error = webgpu_stage_calls(made->validated, made->entry, &calls);
	if (error != 0)
		return error;

	if ((calls & WEBGPU_CALLS_DEPTH_LOAD) != 0U) {
		snprintf(text, room, "textureLoad of a depth texture is not allowed on this device");
		return EINVAL;
	}

	if ((calls & WEBGPU_CALLS_FINE_DERIVATIVE) != 0U) {
		snprintf(text, room, "dpdxFine, dpdyFine and fwidthFine are not allowed on this device");
		return EINVAL;
	}

	/* Succeeded: the stage is allowed. */
	return 0;
}

/* Finds what the functions the entry point reaches call, as WEBGPU_CALLS_* bits: 0 or ENOMEM. */
static int
webgpu_stage_calls(
	const struct wgsl_validated *validated,
	const struct wgsl_entry *entry,
	uint32_t *found)
{
	const struct wgsl_checked *checked;
	const struct wgsl_run *run;
	const uint32_t *named;
	uint8_t *reached;
	uint32_t index;
	uint32_t place;
	uint32_t which;

	checked = validated->checked;
	*found = 0U;

	/* By place in the declarations' order: whether the entry point reaches it. */
	reached = calloc((size_t)checked->names.order_count + 1U, 1U);
	if (reached == NULL)
		return ENOMEM;

	/* A declaration comes after all it depends on, so one walk down from the last has each one's users first. */
	reached[validated->positions[entry->function] - 1U] = 1U;
	for (index = checked->names.order_count; index > 0U; index--) {
		place = index - 1U;
		if (reached[place] == 0U)
			continue;

		run = &validated->use_runs[place];
		if (run->count != 0U) {
			named = wb_vector_at(&validated->uses, run->first);
			for (which = 0U; which < run->count; which++)
				reached[validated->positions[named[which]] - 1U] = 1U;
		}

		*found |= webgpu_stage_function_calls(validated, place);
	}

	free(reached);

	/* Succeeded: the calls are told. */
	return 0;
}

/* What a declaration that is a function calls of what a compatibility device refuses, as WEBGPU_CALLS_* bits. */
static uint32_t
webgpu_stage_function_calls(
	const struct wgsl_validated *validated,
	uint32_t place)
{
	const struct wgsl_checked *checked;
	const struct wgsl_module *tree;
	const struct wgsl_declared *declared;
	const struct wgsl_type *type;
	uint32_t node;
	uint32_t target;
	uint32_t argument;
	uint32_t calls;

	checked = validated->checked;
	tree = checked->module;
	declared = &checked->names.order[place];

	/* Only a function has calls. */
	if (tree->nodes[declared->node].kind != WGSL_NODE_FUNCTION)
		return 0U;

	/* Every call of a built-in function. */
	calls = 0U;
	for (node = declared->start; node <= declared->node; node++) {
		if (tree->nodes[node].kind != WGSL_NODE_CALL)
			continue;

		target = checked->names.targets[tree->nodes[node].a];
		if (target == (WGSL_TARGET_PREDECLARED | (uint32_t)WGSL_NAME_DPDX_FINE) ||
		    target == (WGSL_TARGET_PREDECLARED | (uint32_t)WGSL_NAME_DPDY_FINE) ||
		    target == (WGSL_TARGET_PREDECLARED | (uint32_t)WGSL_NAME_FWIDTH_FINE)) {
			calls |= WEBGPU_CALLS_FINE_DERIVATIVE;
			continue;
		}

		if (target != (WGSL_TARGET_PREDECLARED | (uint32_t)WGSL_NAME_TEXTURE_LOAD))
			continue;

		/* The first argument of textureLoad is the texture. */
		argument = tree->nodes[node].b;
		type = wgsl_type_at(&checked->types, checked->node_types[argument]);
		if (type->kind == WGSL_TYPE_REFERENCE)
			type = wgsl_type_at(&checked->types, type->element);

		if (type->kind == WGSL_TYPE_TEXTURE_DEPTH || type->kind == WGSL_TYPE_TEXTURE_DEPTH_MULTISAMPLED)
			calls |= WEBGPU_CALLS_DEPTH_LOAD;
	}

	/* The calls of the function. */
	return calls;
}

/*
 * Tells the scalar type (enum wgsl_type_kind) and the number of components of
 * a value a stage takes or gives: a scalar or a vector.
 */
void
webgpu_stage_value_shape(
	const struct wgsl_validated *validated,
	uint32_t type,
	uint32_t *scalar,
	uint32_t *components)
{
	const struct wgsl_type *found;

	/* The number of a scalar type is its kind. */
	found = wgsl_type_at(&validated->checked->types, type);
	if (found->kind != WGSL_TYPE_VECTOR) {
		*scalar = type;
		*components = 1U;
		return;
	}

	*scalar = found->element;
	*components = found->count;
}

/*
 * Lists the buffer bindings the shaders of a pipeline use whose layout sets no
 * minimum size, each once with the largest size a stage needs.  *list is the
 * caller's to free, NULL when there is none.  0, or ENOMEM.
 */
int
webgpu_stage_requirements(
	const struct webgpu_pipeline_layout *layout,
	const struct webgpu_stage *stages,
	uint32_t stage_count,
	struct webgpu_requirement **list,
	uint32_t *count)
{
	const struct webgpu_group_layout *group;
	const struct webgpu_layout_entry *entry;
	const struct webgpu_need *need;
	struct webgpu_requirement *requirements;
	size_t most;
	size_t index;
	uint32_t stage;
	uint32_t place;
	uint32_t used;
	uint32_t at;

	*list = NULL;
	*count = 0U;

	/* The requirements are never more than the resources of the stages. */
	most = 0;
	for (stage = 0; stage < stage_count; stage++)
		most += stages[stage].needs.count;

	if (most == 0)
		return 0;

	requirements = calloc(most, sizeof(*requirements));
	if (requirements == NULL)
		return ENOMEM;

	/* Each buffer binding of each stage without a minimum in the layout. */
	used = 0U;
	for (stage = 0; stage < stage_count; stage++) {
		for (index = 0; index < stages[stage].needs.count; index++) {
			need = wb_vector_at(&stages[stage].needs, index);
			group = layout->groups[need->group];
			entry = webgpu_layout_find(group, need->binding);
			if ((entry->kind != WEBGPU_BINDING_UNIFORM &&
			     entry->kind != WEBGPU_BINDING_STORAGE &&
			     entry->kind != WEBGPU_BINDING_STORAGE_READ) || entry->least != 0)
				continue;

			/* The other stage may have listed the binding already. */
			place = (uint32_t)(entry - group->entries);
			for (at = 0; at < used; at++) {
				if (requirements[at].group == need->group && requirements[at].place == place)
					break;
			}

			if (at == used) {
				requirements[at].group = need->group;
				requirements[at].place = place;
				used++;
			}

			if (need->least > requirements[at].least)
				requirements[at].least = need->least;
		}
	}

	*list = requirements;
	*count = used;

	/* Succeeded: the list is the caller's. */
	return 0;
}
