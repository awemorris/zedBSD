/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The attachments of WebGPU's beginRenderPass, by the rules of
 * GPURenderPassDescriptor and of its color and depth-stencil attachments:
 * the views (or the default views of textures given directly), their sizes
 * and sample counts, the clear values turned into values of the formats, that
 * no two attachments overlap, and the usage scope they start.
 *
 * Each view is held through the list of commands, with the texture it is made
 * of, so that a submit can tell whether it may still be used.
 */

#include "webgpu/render-pass.h"

#include "webgpu/device.h"
#include "webgpu/format.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* The most color and resolve attachments of a pass together. */
#define ATTACHMENT_REGIONS_MOST	(2U * WEBGPU_COLOR_TARGETS_MOST)

/* The least magnitude of a double that rounds to an infinite float. */
#define ATTACHMENT_FLOAT_END	0x1.ffffffp127

/* A part of a texture a color or resolve attachment draws into: a level of a layer, or a slice of a level of a 3d one. */
struct webgpu_attachment_region {
	const struct webgpu_texture *texture;
	uint32_t level, layer, slice;
};

static int webgpu_attachment_view(struct webgpu_steps *steps, struct webgpu_object *object, struct webgpu_view **view);
static int webgpu_attachment_renderable(const struct webgpu_view *view);
static int webgpu_attachment_color(struct webgpu_device *device, struct webgpu_steps *steps, const struct webgpu_color_attachment *attachment, uint32_t index, struct webgpu_pass_color *color, char *text, size_t room);
static int webgpu_attachment_resolve(struct webgpu_device *device, struct webgpu_steps *steps, struct webgpu_object *object, uint32_t index, struct webgpu_pass_color *color, char *text, size_t room);
static int webgpu_attachment_clear(enum webgpu_format format, const double *clear, double *converted);
static double webgpu_attachment_clamp(enum webgpu_format format, double value, uint32_t component, int negative);
static int webgpu_attachment_depth(struct webgpu_device *device, struct webgpu_steps *steps, const struct webgpu_depth_attachment *attachment, struct webgpu_pass_depth *depth, char *text, size_t room);
static int webgpu_attachment_ops(const struct webgpu_depth_attachment *attachment, const struct webgpu_format_info *info, int transient, char *text, size_t room);
static int webgpu_attachment_agree(struct webgpu_pass_record *record, const struct webgpu_view *view, uint32_t *samples, char *text, size_t room);
static int webgpu_attachment_fit(struct webgpu_pass_record *record, char *text, size_t room);
static int webgpu_attachment_overlap(const struct webgpu_pass_record *record, char *text, size_t room);
static void webgpu_attachment_region(const struct webgpu_view *view, uint32_t slice, struct webgpu_attachment_region *region);
static int webgpu_attachment_use(struct webgpu_scope *scope, const struct webgpu_view *view, uint32_t aspects, uint16_t use);

/*
 * Checks the attachments of a beginRenderPass and fills the record with them,
 * their size and their shape.  0, EINVAL with a sentence in text, or ENOMEM.
 * The views and textures are kept by the list even when a check fails.
 */
int
webgpu_pass_attachments(
	struct webgpu_device *device,
	struct webgpu_steps *steps,
	const struct webgpu_render_pass_descriptor *descriptor,
	struct webgpu_pass_record *record,
	char *text,
	size_t room)
{
	uint64_t bytes;
	uint32_t index;
	int any;
	int error;

	/* The number of places for color, which a device has a limit of. */
	if (descriptor->color_count > device->limits.max_color_attachments || descriptor->color_count > WEBGPU_COLOR_TARGETS_MOST) {
		snprintf(text, room, "there are more color attachments than maxColorAttachments");
		return EINVAL;
	}

	/* Each color attachment that is not an empty place, with its resolve target. */
	record->color_count = descriptor->color_count;
	any = 0;
	for (index = 0; index < descriptor->color_count; index++) {
		if (descriptor->colors[index].view == NULL)
			continue;

		/* The attachment, its view and its resolve target. */
		error = webgpu_attachment_color(device, steps, &descriptor->colors[index], index, &record->colors[index], text, room);
		if (error != 0)
			return error;

		any = 1;
	}

	/* The depth-stencil attachment. */
	if (descriptor->depth.view != NULL) {
		error = webgpu_attachment_depth(device, steps, &descriptor->depth, &record->depth, text, room);
		if (error != 0)
			return error;

		any = 1;
	}

	/* A pass draws into something. */
	if (any == 0) {
		snprintf(text, room, "there is no attachment");
		return EINVAL;
	}

	/* One size and one sample count, which make the shape of the pass. */
	error = webgpu_attachment_fit(record, text, room);
	if (error != 0)
		return error;

	/* The bytes a sample of the colors takes. */
	bytes = 0;
	for (index = 0; index < record->targets.count; index++) {
		if (record->targets.formats[index] != WEBGPU_FORMAT_NONE)
			bytes = webgpu_target_cost(bytes, record->targets.formats[index]);
	}

	/* A sample of the colors stays within its limit. */
	if (bytes > device->limits.max_color_attachment_bytes_per_sample) {
		snprintf(text, room, "the color attachments take more than maxColorAttachmentBytesPerSample");
		return EINVAL;
	}

	/* No part of a texture is drawn into twice. */
	error = webgpu_attachment_overlap(record, text, room);
	if (error != 0)
		return error;

	/* Succeeded: the pass can be begun. */
	return 0;
}

/*
 * Makes the usage scope a pass starts with: each color and resolve attachment
 * as an attachment, and each aspect of the depth-stencil one as read only or
 * an attachment.  0, or ENOMEM.
 */
int
webgpu_pass_scope(
	const struct webgpu_pass_record *record,
	struct webgpu_scope **scope)
{
	struct webgpu_attachment_region regions[ATTACHMENT_REGIONS_MOST];
	const struct webgpu_view *views[ATTACHMENT_REGIONS_MOST];
	const struct webgpu_format_info *info;
	const struct webgpu_view *view;
	uint32_t count;
	uint32_t index;
	uint32_t before;
	uint32_t depth_aspect;
	uint32_t stencil_aspect;
	uint16_t use;
	int same;
	int error;

	/* An empty scope. */
	error = webgpu_scope_create(scope);
	if (error != 0)
		return error;

	/* The parts the colors and their resolve targets draw into. */
	count = 0;
	for (index = 0; index < record->color_count; index++) {
		view = record->colors[index].view;
		if (view == NULL)
			continue;

		/* A resolve target is a part of its own. */
		views[count] = view;
		webgpu_attachment_region(view, record->colors[index].slice, &regions[count]);
		count++;
		view = record->colors[index].resolve;
		if (view != NULL) {
			views[count] = view;
			webgpu_attachment_region(view, 0, &regions[count]);
			count++;
		}
	}

	/* The slices of a level of a 3d texture are one part, which is added once. */
	for (index = 0; index < count; index++) {
		same = 0;
		for (before = 0; before < index; before++) {
			if (regions[before].texture == regions[index].texture && regions[before].level == regions[index].level && regions[before].layer == regions[index].layer)
				same = 1;
		}

		/* Already added. */
		if (same != 0)
			continue;

		/* Added as an attachment. */
		error = webgpu_attachment_use(*scope, views[index], 1U, WEBGPU_USE_ATTACHMENT);
		if (error != 0)
			return error;
	}

	/* A record of one aspect has that one; one of two has depth first, then stencil. */
	view = record->depth.view;
	if (view == NULL)
		return 0;

	/* The aspects the view holds. */
	info = webgpu_format_info(view->shape.format);
	depth_aspect = 1U;
	stencil_aspect = 1U;
	if ((info->aspects & WEBGPU_ASPECT_DEPTH) != 0U && (info->aspects & WEBGPU_ASPECT_STENCIL) != 0U)
		stencil_aspect = 2U;

	/* Each aspect by whether the pass only reads it. */
	if ((info->aspects & WEBGPU_ASPECT_DEPTH) != 0U) {
		use = WEBGPU_USE_ATTACHMENT;
		if (record->depth.depth_read_only != 0U)
			use = WEBGPU_USE_DEPTH_READ;

		error = webgpu_attachment_use(*scope, view, depth_aspect, use);
		if (error != 0)
			return error;
	}

	/* The stencil aspect by its own flag. */
	if ((info->aspects & WEBGPU_ASPECT_STENCIL) != 0U) {
		use = WEBGPU_USE_ATTACHMENT;
		if (record->depth.stencil_read_only != 0U)
			use = WEBGPU_USE_DEPTH_READ;

		error = webgpu_attachment_use(*scope, view, stencil_aspect, use);
		if (error != 0)
			return error;
	}

	/* Succeeded: the pass's attachments are in its scope. */
	return 0;
}

/*
 * The view an attachment names: the object itself, or the default view of a
 * texture given directly.  The list holds the view and its texture.  0, or
 * ENOMEM.
 */
static int
webgpu_attachment_view(
	struct webgpu_steps *steps,
	struct webgpu_object *object,
	struct webgpu_view **view)
{
	struct webgpu_view *made;
	int error;

	/* A texture stands for its default view, whose one hold the list takes over. */
	if (object->kind == WEBGPU_KIND_TEXTURE) {
		made = webgpu_texture_view((struct webgpu_texture *)object);
		if (made == NULL)
			return ENOMEM;

		/* The list holds the view; the hold the page would have had goes. */
		error = webgpu_steps_use(steps, &made->object);
		webgpu_object_release(&made->object);
		if (error != 0)
			return error;

		/* Held by the list now. */
		*view = made;
	} else {
		error = webgpu_steps_use(steps, object);
		if (error != 0)
			return error;

		/* A view, as it is. */
		*view = (struct webgpu_view *)object;
	}

	/* The texture too, which a submit checks. */
	error = webgpu_steps_use(steps, &(*view)->texture->object);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Whether a view can be drawn into: it has RENDER_ATTACHMENT, is 2d, 2d-array
 * or 3d with one level and one layer, and sees every aspect of its texture.
 */
static int
webgpu_attachment_renderable(
	const struct webgpu_view *view)
{
	const struct webgpu_format_info *info;

	/* The usage allows drawing. */
	if ((view->shape.usage & WEBGPU_TEXTURE_RENDER_ATTACHMENT) == 0U)
		return 0;

	/* A 2d, 2d-array or 3d view. */
	if (view->shape.dimension != WEBGPU_VIEW_2D && view->shape.dimension != WEBGPU_VIEW_2D_ARRAY && view->shape.dimension != WEBGPU_VIEW_3D)
		return 0;

	/* One level and one layer. */
	if (view->shape.levels != 1U || view->shape.layers != 1U)
		return 0;

	/* An aspect named alone must be the only one there is. */
	info = webgpu_format_info(view->texture->shape.format);
	if (view->shape.aspect == WEBGPU_ASPECT_DEPTH_ONLY && info->aspects != WEBGPU_ASPECT_DEPTH)
		return 0;

	/* And stencil alone only for a stencil format. */
	if (view->shape.aspect == WEBGPU_ASPECT_STENCIL_ONLY && info->aspects != WEBGPU_ASPECT_STENCIL)
		return 0;

	/* It can. */
	return 1;
}

/* One color attachment: its view, its slice, its ops, its clear value and its resolve target. */
static int
webgpu_attachment_color(
	struct webgpu_device *device,
	struct webgpu_steps *steps,
	const struct webgpu_color_attachment *attachment,
	uint32_t index,
	struct webgpu_pass_color *color,
	char *text,
	size_t room)
{
	const struct webgpu_format_info *info;
	struct webgpu_extent level;
	struct webgpu_view *view;
	uint32_t abilities;
	int usable;
	int renderable;
	int error;

	/* The view, which must be a good one of this device. */
	error = webgpu_attachment_view(steps, attachment->view, &view);
	if (error != 0)
		return error;

	/* A view of another device or an invalid one is refused. */
	usable = webgpu_object_usable(&view->object, device);
	if (usable == 0) {
		snprintf(text, room, "the view of color attachment %u is invalid or of another device", (unsigned int)index);
		return EINVAL;
	}

	/* A color format that can be drawn into, through a view that can. */
	info = webgpu_format_info(view->shape.format);
	abilities = webgpu_format_abilities(view->shape.format, device->features);
	if (info->aspects != WEBGPU_ASPECT_COLOR || (abilities & WEBGPU_CAN_RENDER) == 0U) {
		snprintf(text, room, "the format %s of color attachment %u cannot be drawn into", info->name, (unsigned int)index);
		return EINVAL;
	}

	/* Then the view itself. */
	renderable = webgpu_attachment_renderable(view);
	if (renderable == 0) {
		snprintf(text, room, "the view of color attachment %u cannot be drawn into", (unsigned int)index);
		return EINVAL;
	}

	/* A 3d view draws into one slice of its level. */
	if (view->shape.dimension == WEBGPU_VIEW_3D) {
		webgpu_level_size(&view->texture->shape, view->shape.base_level, 0, &level);
		if (attachment->has_slice == 0U || attachment->slice >= level.layers) {
			snprintf(text, room, "color attachment %u needs a depthSlice within the depth of its level", (unsigned int)index);
			return EINVAL;
		}
	} else if (attachment->has_slice != 0U) {
		snprintf(text, room, "color attachment %u is not 3d and takes no depthSlice", (unsigned int)index);
		return EINVAL;
	}

	/* The ops, and the only ones a transient attachment has. */
	if (attachment->load == WEBGPU_LOAD_NONE || attachment->load > WEBGPU_LOAD_CLEAR || attachment->store == WEBGPU_STORE_NONE || attachment->store > WEBGPU_STORE_DISCARD) {
		snprintf(text, room, "color attachment %u needs a loadOp and a storeOp", (unsigned int)index);
		return EINVAL;
	}

	/* A transient attachment keeps nothing. */
	if ((view->shape.usage & WEBGPU_TEXTURE_TRANSIENT_ATTACHMENT) != 0U && (attachment->load != WEBGPU_LOAD_CLEAR || attachment->store != WEBGPU_STORE_DISCARD)) {
		snprintf(text, room, "color attachment %u is transient and must be cleared and discarded", (unsigned int)index);
		return EINVAL;
	}

	/* The clear value as a value of the format; a load that does not clear has none. */
	if (attachment->load == WEBGPU_LOAD_CLEAR) {
		error = webgpu_attachment_clear(view->shape.format, attachment->clear, color->clear);
		if (error != 0) {
			snprintf(text, room, "the clearValue of color attachment %u cannot be a value of the format %s", (unsigned int)index, info->name);
			return EINVAL;
		}
	}

	/* What the record keeps of it. */
	color->view = view;
	color->slice = attachment->slice;
	color->load = attachment->load;
	color->store = attachment->store;

	/* Where the samples are resolved to. */
	if (attachment->resolve != NULL) {
		error = webgpu_attachment_resolve(device, steps, attachment->resolve, index, color, text, room);
		if (error != 0)
			return error;
	}

	/* Succeeded: the attachment can be drawn into. */
	return 0;
}

/* The resolve target of a color attachment: one sample of the same format and size, from a multisampled attachment. */
static int
webgpu_attachment_resolve(
	struct webgpu_device *device,
	struct webgpu_steps *steps,
	struct webgpu_object *object,
	uint32_t index,
	struct webgpu_pass_color *color,
	char *text,
	size_t room)
{
	const struct webgpu_view *source;
	const struct webgpu_format_info *info;
	struct webgpu_view *view;
	uint32_t abilities;
	int usable;
	int renderable;
	int error;

	/* The target view, kept by the list as the source is. */
	error = webgpu_attachment_view(steps, object, &view);
	if (error != 0)
		return error;

	/* A view of another device or an invalid one is refused. */
	usable = webgpu_object_usable(&view->object, device);
	if (usable == 0) {
		snprintf(text, room, "the resolveTarget of color attachment %u is invalid or of another device", (unsigned int)index);
		return EINVAL;
	}

	/* From more samples to one, which a view of two dimensions can take. */
	source = color->view;
	if (source->texture->shape.samples <= 1U) {
		snprintf(text, room, "color attachment %u has one sample and nothing to resolve", (unsigned int)index);
		return EINVAL;
	}

	/* The samples are resolved into one. */
	if (view->texture->shape.samples != 1U) {
		snprintf(text, room, "the resolveTarget of color attachment %u has more than one sample", (unsigned int)index);
		return EINVAL;
	}

	/* A view of two dimensions that can be drawn into. */
	renderable = webgpu_attachment_renderable(view);
	if (renderable == 0 || view->shape.dimension == WEBGPU_VIEW_3D) {
		snprintf(text, room, "the resolveTarget of color attachment %u cannot be resolved into", (unsigned int)index);
		return EINVAL;
	}

	/* The same size and formats, and a format that resolves. */
	if (view->render.width != source->render.width || view->render.height != source->render.height) {
		snprintf(text, room, "the resolveTarget of color attachment %u is not of its size", (unsigned int)index);
		return EINVAL;
	}

	/* A format that resolves, the same in both. */
	info = webgpu_format_info(view->shape.format);
	abilities = webgpu_format_abilities(view->shape.format, device->features);
	if (view->shape.format != source->shape.format || view->texture->shape.format != source->texture->shape.format) {
		snprintf(text, room, "the resolveTarget of color attachment %u is not of its format", (unsigned int)index);
		return EINVAL;
	}

	/* The format must have a resolve. */
	if ((abilities & WEBGPU_CAN_RESOLVE) == 0U) {
		snprintf(text, room, "the format %s of color attachment %u cannot be resolved", info->name, (unsigned int)index);
		return EINVAL;
	}

	/* A transient target would keep nothing. */
	if ((view->shape.usage & WEBGPU_TEXTURE_TRANSIENT_ATTACHMENT) != 0U) {
		snprintf(text, room, "the resolveTarget of color attachment %u is transient", (unsigned int)index);
		return EINVAL;
	}

	/* Succeeded: the samples go here. */
	color->resolve = view;
	return 0;
}

/*
 * Turns a clearValue into the value of a format: an integer format takes the
 * integer part, which must be in the range of i32 or u32 and is then clamped
 * to the format's; the others take an f32.  0, or EINVAL when the value
 * cannot be one.
 */
static int
webgpu_attachment_clear(
	enum webgpu_format format,
	const double *clear,
	double *converted)
{
	const struct webgpu_format_info *info;
	uint32_t component;
	double value;
	int finite;

	/* All four components are converted, even those the format does not have. */
	info = webgpu_format_info(format);
	for (component = 0; component < 4U; component++) {
		value = clear[component];
		finite = isfinite(value);
		if (finite == 0)
			return EINVAL;

		/* By the kind of value the format holds. */
		if (info->sample == WEBGPU_SAMPLE_SINT) {
			value = trunc(value) + 0.0;	/* -0 is 0 */
			if (value < -2147483648.0 || value > 2147483647.0)
				return EINVAL;

			/* A signed channel. */
			value = webgpu_attachment_clamp(format, value, component, 1);
		} else if (info->sample == WEBGPU_SAMPLE_UINT) {
			value = trunc(value) + 0.0;	/* -0 is 0 */
			if (value < 0.0 || value > 4294967295.0)
				return EINVAL;

			/* An unsigned channel. */
			value = webgpu_attachment_clamp(format, value, component, 0);
		} else {
			if (value >= ATTACHMENT_FLOAT_END || value <= -ATTACHMENT_FLOAT_END)
				return EINVAL;

			/* The f32 nearest to it. */
			value = (double)(float)value;
		}

		/* Kept. */
		converted[component] = value;
	}

	/* Succeeded: the value can be written. */
	return 0;
}

/* Clamps a component to the range an integer format's channel holds; negative says it is signed. */
static double
webgpu_attachment_clamp(
	enum webgpu_format format,
	double value,
	uint32_t component,
	int negative)
{
	const struct webgpu_format_info *info;
	uint32_t bits;
	double least;
	double most;

	/* The bits of a channel; rgb10a2uint's channels are not of one size. */
	info = webgpu_format_info(format);
	bits = (uint32_t)info->block_bytes * 8U / info->components;
	if (format == WEBGPU_FORMAT_RGB10A2UINT) {
		bits = 10U;
		if (component == 3U)
			bits = 2U;
	}

	/* The range of that many bits. */
	least = 0.0;
	most = ldexp(1.0, (int)bits) - 1.0;
	if (negative != 0) {
		least = -ldexp(1.0, (int)bits - 1);
		most = -least - 1.0;
	}

	/* Below or above the range, the end of it. */
	if (value < least)
		return least;

	/* Above the range. */
	if (value > most)
		return most;

	/* In range already. */
	return value;
}

/* The depth-stencil attachment: its view, its clear values and the ops of each aspect. */
static int
webgpu_attachment_depth(
	struct webgpu_device *device,
	struct webgpu_steps *steps,
	const struct webgpu_depth_attachment *attachment,
	struct webgpu_pass_depth *depth,
	char *text,
	size_t room)
{
	const struct webgpu_format_info *info;
	struct webgpu_view *view;
	int transient;
	int usable;
	int renderable;
	int error;

	/* The view, which must be a good one of this device. */
	error = webgpu_attachment_view(steps, attachment->view, &view);
	if (error != 0)
		return error;

	/* A view of another device or an invalid one is refused. */
	usable = webgpu_object_usable(&view->object, device);
	if (usable == 0) {
		snprintf(text, room, "the depthStencilAttachment's view is invalid or of another device");
		return EINVAL;
	}

	/* A depth or stencil format, through a view that can be drawn into. */
	info = webgpu_format_info(view->shape.format);
	if ((info->aspects & (WEBGPU_ASPECT_DEPTH | WEBGPU_ASPECT_STENCIL)) == 0U) {
		snprintf(text, room, "the depthStencilAttachment's format %s holds no depth and no stencil", info->name);
		return EINVAL;
	}

	/* The view can be drawn into. */
	renderable = webgpu_attachment_renderable(view);
	if (renderable == 0) {
		snprintf(text, room, "the depthStencilAttachment's view cannot be drawn into");
		return EINVAL;
	}

	/* The value depth is cleared to. */
	if (attachment->depth_load == WEBGPU_LOAD_CLEAR && (attachment->has_depth == 0U || !(attachment->depth >= 0.0f && attachment->depth <= 1.0f))) {
		snprintf(text, room, "a depthLoadOp of clear needs a depthClearValue from 0 to 1");
		return EINVAL;
	}

	/* The load and store ops by whether the attachment is transient. */
	transient = 0;
	if ((view->shape.usage & WEBGPU_TEXTURE_TRANSIENT_ATTACHMENT) != 0U)
		transient = 1;

	error = webgpu_attachment_ops(attachment, info, transient, text, room);
	if (error != 0)
		return error;

	/* What the backend needs, the stencil's value cut to its 8 bits. */
	depth->view = view;
	depth->depth = attachment->depth;
	depth->stencil = attachment->stencil & 0xffU;
	depth->depth_load = attachment->depth_load;
	depth->depth_store = attachment->depth_store;
	depth->stencil_load = attachment->stencil_load;
	depth->stencil_store = attachment->stencil_store;
	depth->depth_read_only = attachment->depth_read_only;
	depth->stencil_read_only = attachment->stencil_read_only;

	/* Succeeded: the attachment can be used. */
	return 0;
}

/* The load and store ops of each aspect: given for an aspect that is there and written, and only then. */
static int
webgpu_attachment_ops(
	const struct webgpu_depth_attachment *attachment,
	const struct webgpu_format_info *info,
	int transient,
	char *text,
	size_t room)
{
	int depth_written;
	int stencil_written;

	/* Which aspects the pass writes. */
	depth_written = 0;
	if ((info->aspects & WEBGPU_ASPECT_DEPTH) != 0U && attachment->depth_read_only == 0U)
		depth_written = 1;

	/* The stencil aspect likewise. */
	stencil_written = 0;
	if ((info->aspects & WEBGPU_ASPECT_STENCIL) != 0U && attachment->stencil_read_only == 0U)
		stencil_written = 1;

	/* Each aspect written has both ops, each other has none. */
	if (depth_written != 0 && (attachment->depth_load == WEBGPU_LOAD_NONE || attachment->depth_store == WEBGPU_STORE_NONE)) {
		snprintf(text, room, "the depth aspect needs a depthLoadOp and a depthStoreOp");
		return EINVAL;
	}

	/* An aspect that is not written has none. */
	if (depth_written == 0 && (attachment->depth_load != WEBGPU_LOAD_NONE || attachment->depth_store != WEBGPU_STORE_NONE)) {
		snprintf(text, room, "depthLoadOp and depthStoreOp are only for a depth aspect that is written");
		return EINVAL;
	}

	/* The stencil aspect needs both too. */
	if (stencil_written != 0 && (attachment->stencil_load == WEBGPU_LOAD_NONE || attachment->stencil_store == WEBGPU_STORE_NONE)) {
		snprintf(text, room, "the stencil aspect needs a stencilLoadOp and a stencilStoreOp");
		return EINVAL;
	}

	/* And none when it is not written. */
	if (stencil_written == 0 && (attachment->stencil_load != WEBGPU_LOAD_NONE || attachment->stencil_store != WEBGPU_STORE_NONE)) {
		snprintf(text, room, "stencilLoadOp and stencilStoreOp are only for a stencil aspect that is written");
		return EINVAL;
	}

	/* A transient attachment is cleared and discarded on every aspect it has. */
	if (transient != 0) {
		if ((info->aspects & WEBGPU_ASPECT_DEPTH) != 0U && (attachment->depth_load != WEBGPU_LOAD_CLEAR || attachment->depth_store != WEBGPU_STORE_DISCARD)) {
			snprintf(text, room, "a transient depth aspect must be cleared and discarded");
			return EINVAL;
		}

		/* Both aspects of a transient one. */
		if ((info->aspects & WEBGPU_ASPECT_STENCIL) != 0U && (attachment->stencil_load != WEBGPU_LOAD_CLEAR || attachment->stencil_store != WEBGPU_STORE_DISCARD)) {
			snprintf(text, room, "a transient stencil aspect must be cleared and discarded");
			return EINVAL;
		}
	}

	/* Succeeded: the ops fit the aspects. */
	return 0;
}

/* Takes the size and sample count of an attachment into the record, or refuses one that differs. */
static int
webgpu_attachment_agree(
	struct webgpu_pass_record *record,
	const struct webgpu_view *view,
	uint32_t *samples,
	char *text,
	size_t room)
{
	/* The first one decides. */
	if (*samples == 0U) {
		*samples = view->texture->shape.samples;
		record->size = view->render;
		return 0;
	}

	/* The same sample count and the same size. */
	if (view->texture->shape.samples != *samples) {
		snprintf(text, room, "the attachments do not have one sample count");
		return EINVAL;
	}

	/* The same size. */
	if (view->render.width != record->size.width || view->render.height != record->size.height) {
		snprintf(text, room, "the attachments do not have one size");
		return EINVAL;
	}

	/* Succeeded: it agrees. */
	return 0;
}

/* Checks that the attachments agree in size and sample count, and makes the shape of the pass. */
static int
webgpu_attachment_fit(
	struct webgpu_pass_record *record,
	char *text,
	size_t room)
{
	struct webgpu_view *view;
	uint32_t samples;
	uint32_t index;
	int error;

	/* Each color view; the last one sets the count of colors, so the empty places at the end are not counted. */
	samples = 0;
	for (index = 0; index < record->color_count; index++) {
		view = record->colors[index].view;
		if (view == NULL)
			continue;

		/* The depth-stencil view agrees. */
		error = webgpu_attachment_agree(record, view, &samples, text, room);
		if (error != 0)
			return error;

		/* Its format is at its place. */
		record->targets.formats[index] = view->shape.format;
		record->targets.count = index + 1U;
	}

	/* The depth-stencil view must agree too. */
	view = record->depth.view;
	if (view != NULL) {
		error = webgpu_attachment_agree(record, view, &samples, text, room);
		if (error != 0)
			return error;

		/* The depth format of the shape. */
		record->targets.depth = view->shape.format;
	}

	/* The sample count of all of them; the depth of a pass's size is 1. */
	record->targets.samples = samples;
	record->size.layers = 1;

	/* Succeeded: the pass has one shape. */
	return 0;
}

/* Refuses two color or resolve attachments that draw into the same part of a texture. */
static int
webgpu_attachment_overlap(
	const struct webgpu_pass_record *record,
	char *text,
	size_t room)
{
	struct webgpu_attachment_region regions[ATTACHMENT_REGIONS_MOST];
	const struct webgpu_pass_color *color;
	uint32_t count;
	uint32_t index;
	uint32_t before;

	/* The part each one draws into. */
	count = 0;
	for (index = 0; index < record->color_count; index++) {
		color = &record->colors[index];
		if (color->view == NULL)
			continue;

		/* The part of this one. */
		webgpu_attachment_region(color->view, color->slice, &regions[count]);
		count++;
		if (color->resolve != NULL) {
			webgpu_attachment_region(color->resolve, 0, &regions[count]);
			count++;
		}
	}

	/* No two the same. */
	for (index = 1; index < count; index++) {
		for (before = 0; before < index; before++) {
			if (regions[before].texture == regions[index].texture && regions[before].level == regions[index].level &&
			    regions[before].layer == regions[index].layer && regions[before].slice == regions[index].slice) {
				snprintf(text, room, "two attachments draw into the same part of a texture");
				return EINVAL;
			}
		}
	}

	/* Succeeded: no part is drawn into twice. */
	return 0;
}

/* The part of its texture a view that is drawn into names; a 3d view's one layer is the slice. */
static void
webgpu_attachment_region(
	const struct webgpu_view *view,
	uint32_t slice,
	struct webgpu_attachment_region *region)
{
	region->texture = view->texture;
	region->level = view->shape.base_level;
	region->layer = view->shape.base_layer;
	region->slice = 0;
	if (view->shape.dimension == WEBGPU_VIEW_3D) {
		region->layer = 0;
		region->slice = slice;
	}
}

/* Adds some aspects of a view's level and layer to a scope with a use. */
static int
webgpu_attachment_use(
	struct webgpu_scope *scope,
	const struct webgpu_view *view,
	uint32_t aspects,
	uint16_t use)
{
	struct webgpu_conflict conflict;
	struct webgpu_range range;
	struct webgpu_texture *texture;
	int error;

	/* The view's level and layer, of the aspects asked. */
	texture = view->texture;
	webgpu_group_view_range(view, &range);
	range.aspects = aspects;
	error = webgpu_scope_add(scope, texture, &texture->track.shape, &range, use, &conflict);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}
