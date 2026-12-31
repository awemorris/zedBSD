/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * createBindGroup: the rules of WebGPU for the resource of each binding of a
 * bind group layout.
 *
 * What a shader can reach through a group is decided here, so every range of
 * a buffer is checked against the buffer before anything is added to it, and
 * against the limits of the device.
 */

#include "webgpu/group.h"

#include "webgpu/buffer.h"
#include "webgpu/sampler.h"
#include "webgpu/texture-object.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int webgpu_group_make(struct webgpu_device *device, struct webgpu_group *group, struct webgpu_group_layout *layout, const struct webgpu_binding_value *values, uint32_t count, char *text, size_t room);
static int webgpu_group_take(struct webgpu_device *device, const struct webgpu_group_layout *layout, const struct webgpu_binding_value *values, struct webgpu_bound *bound, char *text, size_t room);
static int webgpu_group_bind(struct webgpu_device *device, const struct webgpu_binding_value *value, const struct webgpu_layout_entry *entry, struct webgpu_bound *bound, char *text, size_t room);
static int webgpu_group_bind_buffer(const struct webgpu_device *device, const struct webgpu_binding_value *value, const struct webgpu_layout_entry *entry, struct webgpu_bound *bound, char *text, size_t room);
static int webgpu_group_buffer_check(const struct webgpu_device *device, const struct webgpu_buffer *buffer, const struct webgpu_layout_entry *entry, uint64_t offset, uint64_t size, char *text, size_t room);
static int webgpu_group_bind_sampler(const struct webgpu_device *device, const struct webgpu_binding_value *value, const struct webgpu_layout_entry *entry, struct webgpu_bound *bound, char *text, size_t room);
static int webgpu_group_bind_view(struct webgpu_device *device, const struct webgpu_binding_value *value, const struct webgpu_layout_entry *entry, struct webgpu_bound *bound, char *text, size_t room);
static int webgpu_group_view_check(const struct webgpu_device *device, const struct webgpu_view *view, const struct webgpu_layout_entry *entry, char *text, size_t room);
static int webgpu_group_sampled_check(const struct webgpu_device *device, const struct webgpu_view *view, const struct webgpu_layout_entry *entry, char *text, size_t room);
static int webgpu_group_storage_check(const struct webgpu_view *view, const struct webgpu_layout_entry *entry, char *text, size_t room);
static int webgpu_group_external_check(const struct webgpu_view *view, const struct webgpu_layout_entry *entry, char *text, size_t room);
static int webgpu_group_sample_fits(enum webgpu_sample_type asked, enum webgpu_sample_type given);
static uint32_t webgpu_group_aspects(const struct webgpu_view *view);
static void webgpu_group_drop(struct webgpu_bound *bound, uint32_t count);

/*
 * The createBindGroup of a page: it makes the group, holding its layout and
 * its resources, or raises the error of one that cannot be made.
 */
void
webgpu_group_create(
	struct webgpu_device *device,
	struct webgpu_group *group,
	struct webgpu_group_layout *layout,
	const struct webgpu_binding_value *values,
	uint32_t count,
	const char *label)
{
	char name[WEBGPU_NAME_ROOM];
	char text[WEBGPU_ERROR_ROOM];
	int error;

	assert(group->object.kind == WEBGPU_KIND_GROUP);

	/* The group holds its device and has its number, even when it is refused. */
	webgpu_object_begin(&group->object, device, label);

	/* A lost device makes only invalid objects, and raises nothing. */
	if (device->lost != 0) {
		group->object.invalid = 1;
		return;
	}

	/* The rules of createBindGroup. */
	error = webgpu_group_make(device, group, layout, values, count, text, sizeof(text));
	if (error == 0)
		return;

	/* A group that is refused holds nothing and cannot be used. */
	group->object.invalid = 1;

	/* No memory for what the group keeps. */
	if (error == ENOMEM) {
		webgpu_report_failure(device, ENOMEM, "out of memory");
		return;
	}

	/* The view of a texture that could not be made has raised its own error. */
	if (error == ECANCELED)
		return;

	/* A rule of createBindGroup is broken. */
	webgpu_object_name(&group->object, name, sizeof(name));
	webgpu_report(device, WEBGPU_ERROR_VALIDATION, "%s: %s", name, text);
}

/*
 * Releases what a bind group holds at its last hold.
 */
void
webgpu_group_free(
	struct webgpu_object *object)
{
	struct webgpu_group *group;

	/* The object is the first member of its group. */
	group = (struct webgpu_group *)object;

	/* The resources, then the layout whose entries the bindings point to. */
	webgpu_group_drop(group->bound, group->count);
	if (group->layout != NULL)
		webgpu_object_release(&group->layout->object);

	free(group->bound);
}

/*
 * Checks the layout and the count of the entries, takes each resource and
 * publishes the group.  EINVAL with a sentence in text for a broken rule,
 * ENOMEM without memory, ECANCELED when an error has been raised already; the
 * group then holds nothing.
 */
static int
webgpu_group_make(
	struct webgpu_device *device,
	struct webgpu_group *group,
	struct webgpu_group_layout *layout,
	const struct webgpu_binding_value *values,
	uint32_t count,
	char *text,
	size_t room)
{
	struct webgpu_bound *bound;
	uint32_t dynamic;
	uint32_t place;
	int usable;
	int error;

	/* An invalid layout is one error, without looking at the entries. */
	usable = webgpu_object_usable(&layout->object, device);
	if (usable == 0) {
		snprintf(text, room, "the bind group layout is invalid or of another device");
		return EINVAL;
	}

	/* One entry for each binding of the layout. */
	if (count != layout->count) {
		snprintf(text, room, "there are %u entries and the layout has %u", (unsigned int)count, (unsigned int)layout->count);
		return EINVAL;
	}

	/* A place for each binding, in the order of the layout's entries; a layout with none keeps none. */
	bound = NULL;
	if (count != 0) {
		bound = calloc(count, sizeof(*bound));
		if (bound == NULL)
			return ENOMEM;
	}

	/* The resources taken before one that is refused are let go. */
	error = webgpu_group_take(device, layout, values, bound, text, room);
	if (error != 0) {
		webgpu_group_drop(bound, count);
		free(bound);
		return error;
	}

	/* The dynamic offsets come in the order of the bindings. */
	dynamic = 0;
	for (place = 0; place < count; place++) {
		bound[place].dynamic = UINT32_MAX;
		if (bound[place].entry->dynamic != 0) {
			bound[place].dynamic = dynamic;
			dynamic++;
		}
	}

	/* Publishes the group with its hold of the layout. */
	webgpu_object_hold(&layout->object);
	group->layout = layout;
	group->bound = bound;
	group->count = count;

	/* Succeeded: the group can be bound. */
	return 0;
}

/* Takes each of the layout's number of entries into the place of its binding. */
static int
webgpu_group_take(
	struct webgpu_device *device,
	const struct webgpu_group_layout *layout,
	const struct webgpu_binding_value *values,
	struct webgpu_bound *bound,
	char *text,
	size_t room)
{
	const struct webgpu_layout_entry *entry;
	uint32_t place;
	uint32_t index;
	int error;

	/* Each entry the page gave. */
	for (index = 0; index < layout->count; index++) {
		entry = webgpu_layout_find(layout, values[index].binding);
		if (entry == NULL) {
			snprintf(text, room, "the layout has no binding %u", (unsigned int)values[index].binding);
			return EINVAL;
		}

		/* With as many entries as the layout, one given twice leaves another out. */
		place = (uint32_t)(entry - layout->entries);
		if (bound[place].resource != NULL) {
			snprintf(text, room, "binding %u is given twice", (unsigned int)entry->binding);
			return EINVAL;
		}

		error = webgpu_group_bind(device, &values[index], entry, &bound[place], text, room);
		if (error != 0)
			return error;
	}

	/* Succeeded: every binding has its resource. */
	return 0;
}

/* Checks one resource against its entry and takes it into its place. */
static int
webgpu_group_bind(
	struct webgpu_device *device,
	const struct webgpu_binding_value *value,
	const struct webgpu_layout_entry *entry,
	struct webgpu_bound *bound,
	char *text,
	size_t room)
{
	int error;

	/* The kind of the layout's entry says what the resource must be. */
	switch (entry->kind) {
	case WEBGPU_BINDING_UNIFORM:
	case WEBGPU_BINDING_STORAGE:
	case WEBGPU_BINDING_STORAGE_READ:
		error = webgpu_group_bind_buffer(device, value, entry, bound, text, room);
		break;
	case WEBGPU_BINDING_SAMPLER:
		error = webgpu_group_bind_sampler(device, value, entry, bound, text, room);
		break;
	default:
		error = webgpu_group_bind_view(device, value, entry, bound, text, room);
		break;
	}

	if (error != 0)
		return error;

	/* Succeeded: the place names its entry once it holds the resource. */
	bound->entry = entry;
	return 0;
}

/* Takes a buffer and the range of it a binding sees. */
static int
webgpu_group_bind_buffer(
	const struct webgpu_device *device,
	const struct webgpu_binding_value *value,
	const struct webgpu_layout_entry *entry,
	struct webgpu_bound *bound,
	char *text,
	size_t room)
{
	const struct webgpu_buffer *buffer;
	unsigned int binding;
	uint64_t size;
	int usable;
	int error;

	binding = (unsigned int)entry->binding;

	/* A buffer, of this device and valid; a destroyed one is refused only when it is submitted. */
	if (value->resource->kind != WEBGPU_KIND_BUFFER) {
		snprintf(text, room, "binding %u needs a buffer", binding);
		return EINVAL;
	}

	usable = webgpu_object_usable(value->resource, device);
	if (usable == 0) {
		snprintf(text, room, "binding %u: the buffer is invalid or of another device", binding);
		return EINVAL;
	}

	/* The range starts inside the buffer; a size left out is the rest of it. */
	buffer = (const struct webgpu_buffer *)value->resource;
	if (value->offset > buffer->size) {
		snprintf(text, room, "binding %u: the offset is past the end of the buffer", binding);
		return EINVAL;
	}

	size = value->size;
	if (size == UINT64_MAX)
		size = buffer->size - value->offset;

	/* It has bytes and ends inside the buffer. */
	if (size == 0 || size > buffer->size - value->offset) {
		snprintf(text, room, "binding %u: the range is empty or past the end of the buffer", binding);
		return EINVAL;
	}

	/* The rules of the type of the binding. */
	error = webgpu_group_buffer_check(device, buffer, entry, value->offset, size, text, room);
	if (error != 0)
		return error;

	/* The group keeps the buffer. */
	webgpu_object_hold(value->resource);
	bound->resource = value->resource;
	bound->offset = value->offset;
	bound->size = size;

	/* Succeeded. */
	return 0;
}

/* Checks a range of a buffer against the type of its binding and the limits of the device. */
static int
webgpu_group_buffer_check(
	const struct webgpu_device *device,
	const struct webgpu_buffer *buffer,
	const struct webgpu_layout_entry *entry,
	uint64_t offset,
	uint64_t size,
	char *text,
	size_t room)
{
	unsigned int binding;
	uint32_t usage;
	uint32_t alignment;
	uint64_t most;

	binding = (unsigned int)entry->binding;

	/* The layout may ask for a least size; one of zero is compared with the shader at dispatch. */
	if (size < entry->least) {
		snprintf(text, room, "binding %u: the range is smaller than minBindingSize", binding);
		return EINVAL;
	}

	/* A uniform buffer and a storage buffer have their own usage and limits. */
	if (entry->kind == WEBGPU_BINDING_UNIFORM) {
		usage = WEBGPU_BUFFER_UNIFORM;
		most = device->limits.max_uniform_buffer_binding_size;
		alignment = device->limits.min_uniform_buffer_offset_alignment;
	} else {
		usage = WEBGPU_BUFFER_STORAGE;
		most = device->limits.max_storage_buffer_binding_size;
		alignment = device->limits.min_storage_buffer_offset_alignment;
	}

	if ((buffer->usage & usage) == 0) {
		snprintf(text, room, "binding %u: the buffer lacks the usage of the binding", binding);
		return EINVAL;
	}

	if (size > most) {
		snprintf(text, room, "binding %u: the range is larger than the device can bind", binding);
		return EINVAL;
	}

	if (offset % alignment != 0) {
		snprintf(text, room, "binding %u: the offset is not a multiple of %u", binding, (unsigned int)alignment);
		return EINVAL;
	}

	/* A storage buffer is read and written in words. */
	if (entry->kind != WEBGPU_BINDING_UNIFORM && size % 4U != 0) {
		snprintf(text, room, "binding %u: the size of a storage buffer range must be a multiple of 4", binding);
		return EINVAL;
	}

	/* Succeeded: the range can be bound. */
	return 0;
}

/* Takes a sampler of the kind the binding asks for. */
static int
webgpu_group_bind_sampler(
	const struct webgpu_device *device,
	const struct webgpu_binding_value *value,
	const struct webgpu_layout_entry *entry,
	struct webgpu_bound *bound,
	char *text,
	size_t room)
{
	const struct webgpu_sampler *sampler;
	unsigned int binding;
	int usable;
	int fits;

	binding = (unsigned int)entry->binding;

	/* A sampler, of this device and valid. */
	if (value->resource->kind != WEBGPU_KIND_SAMPLER) {
		snprintf(text, room, "binding %u needs a sampler", binding);
		return EINVAL;
	}

	usable = webgpu_object_usable(value->resource, device);
	if (usable == 0) {
		snprintf(text, room, "binding %u: the sampler is invalid or of another device", binding);
		return EINVAL;
	}

	/* A filtering binding takes no comparison, a non-filtering one neither, a comparison one only comparisons. */
	sampler = (const struct webgpu_sampler *)value->resource;
	fits = 0;
	switch (entry->sampler) {
	case WEBGPU_SAMPLER_BINDING_FILTERING:
		fits = sampler->comparison == 0;
		break;
	case WEBGPU_SAMPLER_BINDING_NON_FILTERING:
		fits = sampler->comparison == 0 && sampler->filtering == 0;
		break;
	case WEBGPU_SAMPLER_BINDING_COMPARISON:
		fits = sampler->comparison != 0;
		break;
	default:
		break;
	}

	if (fits == 0) {
		snprintf(text, room, "binding %u: the sampler does not fit the type of the binding", binding);
		return EINVAL;
	}

	/* The group keeps the sampler. */
	webgpu_object_hold(value->resource);
	bound->resource = value->resource;

	/* Succeeded. */
	return 0;
}

/* Takes a view, or the view of a texture, that fits a texture, storage texture or external texture binding. */
static int
webgpu_group_bind_view(
	struct webgpu_device *device,
	const struct webgpu_binding_value *value,
	const struct webgpu_layout_entry *entry,
	struct webgpu_bound *bound,
	char *text,
	size_t room)
{
	struct webgpu_view *view;
	unsigned int binding;
	int usable;
	int error;

	binding = (unsigned int)entry->binding;

	/* A texture or a view, of this device and valid. */
	if (value->resource->kind != WEBGPU_KIND_TEXTURE && value->resource->kind != WEBGPU_KIND_VIEW) {
		snprintf(text, room, "binding %u needs a texture or a texture view", binding);
		return EINVAL;
	}

	usable = webgpu_object_usable(value->resource, device);
	if (usable == 0) {
		snprintf(text, room, "binding %u: the texture or view is invalid or of another device", binding);
		return EINVAL;
	}

	/* A texture given directly stands for its default view, which the group then owns. */
	if (value->resource->kind == WEBGPU_KIND_TEXTURE) {
		view = webgpu_texture_view((struct webgpu_texture *)value->resource);
		if (view == NULL)
			return ENOMEM;

		if (view->object.invalid != 0) {
			webgpu_object_release(&view->object);
			return ECANCELED;
		}
	} else {
		view = (struct webgpu_view *)value->resource;
		webgpu_object_hold(&view->object);
	}

	/* The rules of the binding for the view. */
	error = webgpu_group_view_check(device, view, entry, text, room);
	if (error != 0) {
		webgpu_object_release(&view->object);
		return error;
	}

	bound->resource = &view->object;

	/* Succeeded: the group keeps the view. */
	return 0;
}

/* Checks a view against the kind of its binding, and what a compatibility device adds. */
static int
webgpu_group_view_check(
	const struct webgpu_device *device,
	const struct webgpu_view *view,
	const struct webgpu_layout_entry *entry,
	char *text,
	size_t room)
{
	const struct webgpu_texture *texture;
	unsigned int binding;
	uint32_t layers;
	int error;

	binding = (unsigned int)entry->binding;
	texture = view->texture;

	/* Each kind of binding has its own rules. */
	switch (entry->kind) {
	case WEBGPU_BINDING_TEXTURE:
		error = webgpu_group_sampled_check(device, view, entry, text, room);
		break;
	case WEBGPU_BINDING_STORAGE_TEXTURE:
		error = webgpu_group_storage_check(view, entry, text, room);
		break;
	default:
		error = webgpu_group_external_check(view, entry, text, room);
		break;
	}
	if (error != 0)
		return error;

	/* A core device takes any view that fits. */
	if ((device->features & WEBGPU_FEATURE_CORE) != 0)
		return 0;

	/* A compatibility device binds every layer of a texture; only a 2d one has more than one. */
	layers = 1;
	if (texture->shape.dimension == WEBGPU_DIMENSION_2D)
		layers = texture->shape.size.layers;

	if (view->shape.base_layer != 0 || view->shape.layers != layers) {
		snprintf(text, room, "binding %u: a compatibility device binds every layer of the texture", binding);
		return EINVAL;
	}

	/* And as the one dimension the texture was made for, where it is sampled or stored. */
	if (entry->kind != WEBGPU_BINDING_EXTERNAL && texture->bound_as != WEBGPU_VIEW_DEFAULT && texture->bound_as != view->shape.dimension) {
		snprintf(text, room, "binding %u: the view dimension is not the textureBindingViewDimension of the texture", binding);
		return EINVAL;
	}

	/* Succeeded. */
	return 0;
}

/* Checks the view of a sampled texture binding. */
static int
webgpu_group_sampled_check(
	const struct webgpu_device *device,
	const struct webgpu_view *view,
	const struct webgpu_layout_entry *entry,
	char *text,
	size_t room)
{
	enum webgpu_sample_type given;
	unsigned int binding;
	uint32_t aspects;
	int multisampled;
	int fits;

	binding = (unsigned int)entry->binding;

	if (view->shape.dimension != (enum webgpu_view_dimension)entry->dimension) {
		snprintf(text, room, "binding %u: the view dimension is not that of the layout", binding);
		return EINVAL;
	}

	/* The values the view's aspect is read as; a view of both depth and stencil is read as neither. */
	aspects = webgpu_group_aspects(view);
	given = webgpu_format_sample(view->shape.format, aspects, device->features);
	fits = webgpu_group_sample_fits((enum webgpu_sample_type)entry->sample, given);
	if (fits == 0) {
		snprintf(text, room, "binding %u: the format of the view does not give the sample type of the layout", binding);
		return EINVAL;
	}

	if ((view->shape.usage & WEBGPU_TEXTURE_TEXTURE_BINDING) == 0) {
		snprintf(text, room, "binding %u: the view lacks the TEXTURE_BINDING usage", binding);
		return EINVAL;
	}

	/* A multisampled binding takes only textures of more than one sample, the others only of one. */
	multisampled = view->texture->shape.samples > 1U;
	if (multisampled != (entry->multisampled != 0)) {
		snprintf(text, room, "binding %u: the sample count of the texture does not fit the layout", binding);
		return EINVAL;
	}

	/* Succeeded. */
	return 0;
}

/* Checks the view of a storage texture binding. */
static int
webgpu_group_storage_check(
	const struct webgpu_view *view,
	const struct webgpu_layout_entry *entry,
	char *text,
	size_t room)
{
	unsigned int binding;

	binding = (unsigned int)entry->binding;

	if (view->shape.dimension != (enum webgpu_view_dimension)entry->dimension) {
		snprintf(text, room, "binding %u: the view dimension is not that of the layout", binding);
		return EINVAL;
	}

	if ((uint32_t)view->shape.format != entry->format) {
		snprintf(text, room, "binding %u: the view format is not that of the layout", binding);
		return EINVAL;
	}

	if ((view->shape.usage & WEBGPU_TEXTURE_STORAGE_BINDING) == 0) {
		snprintf(text, room, "binding %u: the view lacks the STORAGE_BINDING usage", binding);
		return EINVAL;
	}

	/* A shader writes one level. */
	if (view->shape.levels != 1U) {
		snprintf(text, room, "binding %u: a storage texture view must have one mip level", binding);
		return EINVAL;
	}

	/* Succeeded. */
	return 0;
}

/* Checks a texture or view bound as an external texture, which is read as one image. */
static int
webgpu_group_external_check(
	const struct webgpu_view *view,
	const struct webgpu_layout_entry *entry,
	char *text,
	size_t room)
{
	unsigned int binding;
	enum webgpu_format format;

	binding = (unsigned int)entry->binding;
	format = view->shape.format;

	if ((view->shape.usage & WEBGPU_TEXTURE_TEXTURE_BINDING) == 0) {
		snprintf(text, room, "binding %u: the view lacks the TEXTURE_BINDING usage", binding);
		return EINVAL;
	}

	/* One 2d level of one sample. */
	if (view->shape.dimension != WEBGPU_VIEW_2D || view->shape.levels != 1U || view->texture->shape.samples != 1U) {
		snprintf(text, room, "binding %u: an external texture must be a 2d view of one level and one sample", binding);
		return EINVAL;
	}

	if (format != WEBGPU_FORMAT_RGBA8UNORM && format != WEBGPU_FORMAT_BGRA8UNORM && format != WEBGPU_FORMAT_RGBA16FLOAT) {
		snprintf(text, room, "binding %u: the format cannot be an external texture", binding);
		return EINVAL;
	}

	/* Succeeded. */
	return 0;
}

/* Tells whether a texture binding of one sample type takes a view read as another. */
static int
webgpu_group_sample_fits(
	enum webgpu_sample_type asked,
	enum webgpu_sample_type given)
{
	/* A view read as nothing fits no binding. */
	if (given == WEBGPU_SAMPLE_NONE)
		return 0;

	if (asked == given)
		return 1;

	/* Values that need not be filtered can be any float, depth included. */
	if (asked == WEBGPU_SAMPLE_UNFILTERABLE_FLOAT && (given == WEBGPU_SAMPLE_FLOAT || given == WEBGPU_SAMPLE_DEPTH))
		return 1;

	return 0;
}

/* The aspects a view reads, as the format's aspect bits. */
static uint32_t
webgpu_group_aspects(
	const struct webgpu_view *view)
{
	const struct webgpu_format_info *info;

	/* One of the two when the view names it. */
	if (view->shape.aspect == WEBGPU_ASPECT_DEPTH_ONLY)
		return WEBGPU_ASPECT_DEPTH;
	if (view->shape.aspect == WEBGPU_ASPECT_STENCIL_ONLY)
		return WEBGPU_ASPECT_STENCIL;

	/* Else every aspect the format has; a valid view's format is in the table. */
	info = webgpu_format_info(view->shape.format);
	assert(info != NULL);
	return info->aspects;
}

/* Lets go of the resources in count places; those not taken are NULL. */
static void
webgpu_group_drop(
	struct webgpu_bound *bound,
	uint32_t count)
{
	uint32_t place;

	/* A group of no binding, or one that was refused, has no places. */
	for (place = 0; place < count; place++) {
		if (bound[place].resource != NULL)
			webgpu_object_release(bound[place].resource);
	}
}
