/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The attachments a render pipeline draws into, by the rules of WebGPU's
 * "validating GPUFragmentState" (its color targets) and "validating
 * GPUDepthStencilState"; and the shape of the attachments, which a render pass
 * or bundle must have to use the pipeline.
 *
 * Each check returns 0, EINVAL with a sentence in text, or ENOMEM.
 */

#include "webgpu/pipeline.h"

#include "webgpu/format.h"
#include "wgsl/type.h"
#include "wgsl/validate.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

static int webgpu_target_color_check(const struct webgpu_device *device, const struct webgpu_color_target *target, uint32_t index, uint32_t samples, const struct webgpu_stage *fragment, const struct wb_vector *outputs, char *text, size_t room);
static int webgpu_target_blend_check(const struct webgpu_blend_component *component, char *text, size_t room);
static int webgpu_target_output_check(const struct webgpu_color_target *target, const struct webgpu_format_info *info, const struct webgpu_stage *fragment, const struct wgsl_io *output, uint32_t index, char *text, size_t room);
static int webgpu_target_reads_alpha(enum webgpu_blend_factor factor);
static uint64_t webgpu_target_bytes(const struct webgpu_render_descriptor *descriptor, uint32_t count);
static int webgpu_target_alike_check(const struct webgpu_render_descriptor *descriptor, uint32_t count, char *text, size_t room);
static int webgpu_target_blend_equal(const struct webgpu_blend_component *first, const struct webgpu_blend_component *second);
static int webgpu_target_face_default(const struct webgpu_stencil_face *face);

/*
 * Checks the color targets of a pipeline against its fragment stage, which
 * passed webgpu_stage_check; a pipeline without a fragment stage has none.
 */
int
webgpu_target_check(
	const struct webgpu_device *device,
	const struct webgpu_render_descriptor *descriptor,
	const struct webgpu_stage *fragment,
	char *text,
	size_t room)
{
	struct wb_vector outputs;
	const struct wgsl_io *output;
	uint64_t bytes;
	uint32_t count;
	uint32_t index;
	size_t at;
	int error;

	/* A pipeline of no fragment stage draws into no color target. */
	if (fragment == NULL)
		return 0;

	/* The number of the targets, which the list of them also bounds. */
	count = descriptor->target_count;
	if (count > device->limits.max_color_attachments || count > WEBGPU_COLOR_TARGETS_MOST) {
		snprintf(text, room, "there are more color targets than maxColorAttachments");
		return EINVAL;
	}

	/* What the fragment shader gives, each to a location a pass can have. */
	wb_vector_init(&outputs, sizeof(struct wgsl_io));
	error = wgsl_entry_io(fragment->validated, fragment->entry, 1, &outputs);
	for (at = 0; at < outputs.count && error == 0; at++) {
		output = wb_vector_at(&outputs, at);
		if (output->location != WGSL_NO_LOCATION && output->location >= device->limits.max_color_attachments) {
			snprintf(text, room, "the fragment shader's output location %u is not below maxColorAttachments", (unsigned int)output->location);
			error = EINVAL;
		}
	}

	/* Each target that is not null. */
	for (index = 0; index < count && error == 0; index++) {
		if (descriptor->targets[index].format == WEBGPU_FORMAT_NONE)
			continue;

		error = webgpu_target_color_check(device, &descriptor->targets[index], index, descriptor->sample_count, fragment, &outputs, text, room);
	}

	wb_vector_release(&outputs);
	if (error != 0)
		return error;

	/* The bytes a sample of all the targets takes. */
	bytes = webgpu_target_bytes(descriptor, count);
	if (bytes > device->limits.max_color_attachment_bytes_per_sample) {
		snprintf(text, room, "the color targets take more than maxColorAttachmentBytesPerSample");
		return EINVAL;
	}

	/* A compatibility device blends all its targets alike. */
	if ((device->features & WEBGPU_FEATURE_CORE) == 0U) {
		error = webgpu_target_alike_check(descriptor, count, text, room);
		if (error != 0)
			return error;
	}

	/* Succeeded: the targets can be drawn into. */
	return 0;
}

/*
 * Places one more color format, which can be drawn into, after total bytes of
 * a sample: its cost at the next multiple of its alignment.
 */
uint64_t
webgpu_target_cost(
	uint64_t total,
	uint32_t format)
{
	const struct webgpu_format_info *info;

	/* A format drawn into has a cost and an alignment of at least 1. */
	info = webgpu_format_info((enum webgpu_format)format);
	total = (total + info->render_alignment - 1U) / info->render_alignment * info->render_alignment;
	total += info->render_cost;

	/* The bytes so far. */
	return total;
}

/*
 * Checks the depth and stencil state of a pipeline; one without it passes.
 */
int
webgpu_depth_check(
	const struct webgpu_device *device,
	const struct webgpu_render_descriptor *descriptor,
	char *text,
	size_t room)
{
	const struct webgpu_depth_stencil *depth;
	const struct webgpu_format_info *info;
	uint32_t abilities;
	int allowed;
	int writes;
	int tests;
	int front;
	int back;
	int needs;

	/* A pipeline without depthStencil. */
	depth = &descriptor->depth;
	if (depth->format == WEBGPU_FORMAT_NONE)
		return 0;

	/* The format is a depth or stencil one of the device. */
	allowed = 0;
	if (depth->format < WEBGPU_FORMAT_COUNT)
		allowed = webgpu_format_allowed((enum webgpu_format)depth->format, device->features);

	if (allowed == 0) {
		snprintf(text, room, "the depthStencil format is not one the device has");
		return EINVAL;
	}

	info = webgpu_format_info((enum webgpu_format)depth->format);
	abilities = webgpu_format_abilities((enum webgpu_format)depth->format, device->features);
	if ((info->aspects & (WEBGPU_ASPECT_DEPTH | WEBGPU_ASPECT_STENCIL)) == 0U || (abilities & WEBGPU_CAN_RENDER) == 0U) {
		snprintf(text, room, "the depthStencil format %s holds no depth and no stencil", info->name);
		return EINVAL;
	}

	/* Writing or testing depth needs a depth aspect. */
	writes = 0;
	if (depth->write_given != 0U && depth->write != 0U)
		writes = 1;

	tests = 0;
	if (depth->compare != WEBGPU_COMPARE_NONE && depth->compare != WEBGPU_COMPARE_ALWAYS)
		tests = 1;

	if ((writes != 0 || tests != 0) && (info->aspects & WEBGPU_ASPECT_DEPTH) == 0U) {
		snprintf(text, room, "depth is written or compared but the format %s has no depth", info->name);
		return EINVAL;
	}

	/* Stencil faces other than the default ones need a stencil aspect. */
	front = webgpu_target_face_default(&depth->front);
	back = webgpu_target_face_default(&depth->back);
	if ((front == 0 || back == 0) && (info->aspects & WEBGPU_ASPECT_STENCIL) == 0U) {
		snprintf(text, room, "stencilFront or stencilBack is set but the format %s has no stencil", info->name);
		return EINVAL;
	}

	/* A format with depth must say whether it writes it, and how it compares it when that matters. */
	if ((info->aspects & WEBGPU_ASPECT_DEPTH) != 0U) {
		if (depth->write_given == 0U) {
			snprintf(text, room, "depthWriteEnabled is needed for the format %s", info->name);
			return EINVAL;
		}

		needs = writes;
		if (depth->front.depth_fail != WEBGPU_STENCIL_KEEP || depth->back.depth_fail != WEBGPU_STENCIL_KEEP)
			needs = 1;

		if (needs != 0 && depth->compare == WEBGPU_COMPARE_NONE) {
			snprintf(text, room, "depthCompare is needed to write depth or to tell a depth failure");
			return EINVAL;
		}
	}

	/* A bias moves triangles only. */
	if (descriptor->topology < WEBGPU_TOPOLOGY_TRIANGLE_LIST &&
	    (depth->bias != 0 || depth->bias_slope != 0.0f || depth->bias_clamp != 0.0f)) {
		snprintf(text, room, "a depth bias is not allowed with points and lines");
		return EINVAL;
	}

	if ((device->features & WEBGPU_FEATURE_CORE) == 0U && depth->bias_clamp != 0.0f) {
		snprintf(text, room, "depthBiasClamp is not allowed on this device");
		return EINVAL;
	}

	/* Succeeded: the state fits the format. */
	return 0;
}

/*
 * The shape of the attachments of a pipeline: its color formats without the
 * nulls at the end, its depth-stencil format and its number of samples.
 */
void
webgpu_target_layout_make(
	const struct webgpu_render_descriptor *descriptor,
	struct webgpu_target_layout *layout)
{
	uint32_t count;
	uint32_t index;

	/* Only a fragment stage has color targets. */
	memset(layout, 0, sizeof(*layout));
	count = 0;
	if (descriptor->fragment_given != 0U)
		count = descriptor->target_count;

	if (count > WEBGPU_COLOR_TARGETS_MOST)
		count = WEBGPU_COLOR_TARGETS_MOST;

	/* The nulls at the end do not count. */
	while (count > 0U && descriptor->targets[count - 1U].format == WEBGPU_FORMAT_NONE)
		count--;

	/* The formats left, the nulls between them as they are. */
	for (index = 0; index < count; index++)
		layout->formats[index] = descriptor->targets[index].format;

	layout->count = count;
	layout->depth = descriptor->depth.format;
	layout->samples = descriptor->sample_count;
}

/*
 * Whether two shapes of attachments are the same, the nulls at the end of
 * their color formats aside.
 */
int
webgpu_target_layout_equal(
	const struct webgpu_target_layout *first,
	const struct webgpu_target_layout *second)
{
	uint32_t left;
	uint32_t right;
	uint32_t index;

	if (first->depth != second->depth || first->samples != second->samples)
		return 0;

	/* A color format past the count is a null. */
	for (index = 0; index < WEBGPU_COLOR_TARGETS_MOST; index++) {
		left = WEBGPU_FORMAT_NONE;
		if (index < first->count)
			left = first->formats[index];

		right = WEBGPU_FORMAT_NONE;
		if (index < second->count)
			right = second->formats[index];

		if (left != right)
			return 0;
	}

	/* The shapes are the same. */
	return 1;
}

/* One color target: its format, its write mask, its blending and the output it takes. */
static int
webgpu_target_color_check(
	const struct webgpu_device *device,
	const struct webgpu_color_target *target,
	uint32_t index,
	uint32_t samples,
	const struct webgpu_stage *fragment,
	const struct wb_vector *outputs,
	char *text,
	size_t room)
{
	const struct webgpu_format_info *info;
	const struct wgsl_io *output;
	const struct wgsl_io *found;
	uint32_t abilities;
	int allowed;
	int error;
	size_t at;

	/* A color format of the device that can be drawn into. */
	allowed = 0;
	if (target->format < WEBGPU_FORMAT_COUNT)
		allowed = webgpu_format_allowed((enum webgpu_format)target->format, device->features);

	if (allowed == 0) {
		snprintf(text, room, "the format of color target %u is not one the device has", (unsigned int)index);
		return EINVAL;
	}

	info = webgpu_format_info((enum webgpu_format)target->format);
	abilities = webgpu_format_abilities((enum webgpu_format)target->format, device->features);
	if (info->aspects != WEBGPU_ASPECT_COLOR || (abilities & WEBGPU_CAN_RENDER) == 0U) {
		snprintf(text, room, "the format %s of color target %u cannot be drawn into", info->name, (unsigned int)index);
		return EINVAL;
	}

	if (target->write_mask >= 16U) {
		snprintf(text, room, "the writeMask of color target %u has bits that mean nothing", (unsigned int)index);
		return EINVAL;
	}

	/* No attachment with 4 samples can have a format that is not multisampled, and the GPU cannot make the pipeline. */
	if (samples > 1U && (abilities & WEBGPU_CAN_MULTISAMPLE) == 0U) {
		snprintf(text, room, "the format %s of color target %u cannot be multisampled", info->name, (unsigned int)index);
		return EINVAL;
	}

	/* Blending needs a format that blends and components it can use. */
	if (target->blend_given != 0U) {
		if ((abilities & WEBGPU_CAN_BLEND) == 0U) {
			snprintf(text, room, "the format %s of color target %u cannot be blended", info->name, (unsigned int)index);
			return EINVAL;
		}

		error = webgpu_target_blend_check(&target->color, text, room);
		if (error == 0)
			error = webgpu_target_blend_check(&target->alpha, text, room);

		if (error != 0)
			return error;
	}

	/* The output at the target's location, which a written target must have. */
	found = NULL;
	for (at = 0; at < outputs->count; at++) {
		output = wb_vector_at(outputs, at);
		if (output->location == index)
			found = output;
	}

	if (found == NULL && target->write_mask != 0U) {
		snprintf(text, room, "color target %u is written but the fragment shader has no output at location %u", (unsigned int)index, (unsigned int)index);
		return EINVAL;
	}

	if (found == NULL)
		return 0;

	error = webgpu_target_output_check(target, info, fragment, found, index, text, room);
	if (error != 0)
		return error;

	/* Succeeded: the target can be drawn into. */
	return 0;
}

/* A blend component: min and max take both factors one; the second source needs a feature. */
static int
webgpu_target_blend_check(
	const struct webgpu_blend_component *component,
	char *text,
	size_t room)
{
	if ((component->operation == WEBGPU_BLEND_MIN || component->operation == WEBGPU_BLEND_MAX) &&
	    (component->source != WEBGPU_FACTOR_ONE || component->destination != WEBGPU_FACTOR_ONE)) {
		snprintf(text, room, "the blend operations min and max need both factors to be one");
		return EINVAL;
	}

	/* The factors from src1 on read the second source, which "dual-source-blending" gives. */
	if (component->source >= WEBGPU_FACTOR_SRC1 || component->destination >= WEBGPU_FACTOR_SRC1) {
		snprintf(text, room, "the blend factors of the second source need the dual-source-blending feature");
		return EINVAL;
	}

	/* Succeeded: the component can be blended. */
	return 0;
}

/* The output of a target's location: its type and components for the format, and an alpha where the blending reads it. */
static int
webgpu_target_output_check(
	const struct webgpu_color_target *target,
	const struct webgpu_format_info *info,
	const struct webgpu_stage *fragment,
	const struct wgsl_io *output,
	uint32_t index,
	char *text,
	size_t room)
{
	uint32_t scalar;
	uint32_t components;
	int fits;
	int source;
	int destination;

	webgpu_stage_value_shape(fragment->validated, output->type, &scalar, &components);

	/* The scalar type by what the format holds. */
	fits = 0;
	if (info->sample == WEBGPU_SAMPLE_SINT) {
		if (scalar == WGSL_TYPE_I32)
			fits = 1;
	} else if (info->sample == WEBGPU_SAMPLE_UINT) {
		if (scalar == WGSL_TYPE_U32)
			fits = 1;
	} else if (scalar == WGSL_TYPE_F32 || scalar == WGSL_TYPE_F16) {
		fits = 1;
	}

	if (fits == 0 || components < info->components) {
		snprintf(text, room, "the fragment shader's output at location %u does not fit the format %s", (unsigned int)index, info->name);
		return EINVAL;
	}

	/* A color factor that reads the source's alpha needs one. */
	if (target->blend_given == 0U)
		return 0;

	source = webgpu_target_reads_alpha(target->color.source);
	destination = webgpu_target_reads_alpha(target->color.destination);
	if ((source != 0 || destination != 0) && components != 4U) {
		snprintf(text, room, "the blending of color target %u reads an alpha that the shader's output does not have", (unsigned int)index);
		return EINVAL;
	}

	/* Succeeded: the output serves the target. */
	return 0;
}

/* Whether a blend factor reads the alpha of a source. */
static int
webgpu_target_reads_alpha(
	enum webgpu_blend_factor factor)
{
	if (factor == WEBGPU_FACTOR_SRC_ALPHA ||
	    factor == WEBGPU_FACTOR_ONE_MINUS_SRC_ALPHA ||
	    factor == WEBGPU_FACTOR_SRC_ALPHA_SATURATED ||
	    factor == WEBGPU_FACTOR_SRC1_ALPHA ||
	    factor == WEBGPU_FACTOR_ONE_MINUS_SRC1_ALPHA)
		return 1;

	/* The other factors do not. */
	return 0;
}

/* The bytes a sample of the targets takes. */
static uint64_t
webgpu_target_bytes(
	const struct webgpu_render_descriptor *descriptor,
	uint32_t count)
{
	uint64_t total;
	uint32_t index;

	/* Each target that is not null, in order. */
	total = 0;
	for (index = 0; index < count; index++) {
		if (descriptor->targets[index].format != WEBGPU_FORMAT_NONE)
			total = webgpu_target_cost(total, descriptor->targets[index].format);
	}

	/* The bytes of a sample. */
	return total;
}

/* A compatibility device: every target that is not null has the same blending and write mask. */
static int
webgpu_target_alike_check(
	const struct webgpu_render_descriptor *descriptor,
	uint32_t count,
	char *text,
	size_t room)
{
	const struct webgpu_color_target *first;
	const struct webgpu_color_target *target;
	uint32_t index;
	int color;
	int alpha;
	int equal;

	/* Each target that is not null against the first one. */
	first = NULL;
	for (index = 0; index < count; index++) {
		target = &descriptor->targets[index];
		if (target->format == WEBGPU_FORMAT_NONE)
			continue;

		if (first == NULL) {
			first = target;
			continue;
		}

		equal = 0;
		if (target->write_mask == first->write_mask && target->blend_given == first->blend_given)
			equal = 1;

		if (equal != 0 && target->blend_given != 0U) {
			color = webgpu_target_blend_equal(&target->color, &first->color);
			alpha = webgpu_target_blend_equal(&target->alpha, &first->alpha);
			if (color == 0 || alpha == 0)
				equal = 0;
		}

		if (equal == 0) {
			snprintf(text, room, "this device needs the same blending and writeMask on every color target");
			return EINVAL;
		}
	}

	/* Succeeded: the targets are blended alike. */
	return 0;
}

/* Whether two blend components are the same. */
static int
webgpu_target_blend_equal(
	const struct webgpu_blend_component *first,
	const struct webgpu_blend_component *second)
{
	if (first->operation != second->operation || first->source != second->source || first->destination != second->destination)
		return 0;

	/* They are the same. */
	return 1;
}

/* Whether a stencil face is the default one. */
static int
webgpu_target_face_default(
	const struct webgpu_stencil_face *face)
{
	if (face->compare != WEBGPU_COMPARE_ALWAYS ||
	    face->fail != WEBGPU_STENCIL_KEEP ||
	    face->depth_fail != WEBGPU_STENCIL_KEEP ||
	    face->pass != WEBGPU_STENCIL_KEEP)
		return 0;

	/* It is. */
	return 1;
}
